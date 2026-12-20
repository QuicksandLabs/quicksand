#include "compiler.h"
#include "cpu.h"
#include "notebook.h"
#include "unicode.h"
#include <immintrin.h>
#include <string.h>

enum { RECENT = 1024 };

typedef struct {
    Source *source;
    unsigned pos, limit, line, column, depth;
    bool newline;
    Tokens tokens;
    uint32_t recent[RECENT];
} Scanner;

static bool letter(unsigned char c) {
    return (unsigned)((c | 32) - 'a') < 26;
}

static bool decimal(unsigned char c) {
    return (unsigned)(c - '0') < 10;
}

static Token location(Scanner *s) {
    return (Token){.source = s->source, .start = s->pos, .line = s->line,
                   .column = s->column, .newline = s->newline};
}

static unsigned char peek(Scanner *s, unsigned offset) {
    return s->pos + offset < s->limit ?
           (unsigned char)s->source->bytes[s->pos + offset] : 0;
}

static bool starts(Scanner *s, const char *p) {
    size_t n = strlen(p);
    return n <= s->limit - s->pos && !memcmp(s->source->bytes + s->pos, p, n);
}

static void advance(Scanner *s) {
    unsigned char c = peek(s, 0);
    if (!c) {
        Token t = location(s);
        error(&t, "unexpected end of input");
    }
    ++s->pos;
    if (c == '\n') {
        ++s->line;
        s->column = 1;
    } else if ((c & 192) != 128) {
        ++s->column;
    }
}

static void skip(Scanner *s, size_t n) {
    while (n--) advance(s);
}

static char *spelling(Scanner *s, Token t) {
    const char *bytes = s->source->bytes + t.start;
    if (!t.length) return slice("", 0);
    unsigned key = (unsigned char)bytes[0] * 131u + (unsigned char)bytes[t.length - 1] + t.length * 31u;
    uint32_t *entry = s->recent + (key & (RECENT - 1));
    if (*entry) {
        Token *prior = &s->tokens.data[*entry - 1];
        if (prior->length == t.length && !memcmp(prior->text, bytes, t.length)) return prior->text;
    }
    *entry = (uint32_t)s->tokens.count + 1;
    return slice(bytes, t.length);
}

static void emit(Scanner *s, Token t, TokenKind kind, Buffer *value) {
    Tokens *v = &s->tokens;
    if (v->count == MAX_TOKENS) error(&t, "too many tokens in one module");
    if (v->count == v->capacity) {
        size_t cap = v->capacity ? v->capacity * 2 : 256;
        v->data = resize_array(v->data, v->count * sizeof(Token), v->capacity * sizeof(Token), cap * sizeof(Token));
        v->capacity = cap;
    }
    t.end = s->pos;
    t.kind = kind;
    t.length = value ? value->size : t.end - t.start;
    t.text = value ? slice((char *)value->data, t.length) : spelling(s, t);
    v->data[v->count++] = t;
    s->newline = false;
}

static int digit(unsigned char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return 16;
}

static void digits(Scanner *s, int base) {
    while (true) {
        if (digit(peek(s, 0)) >= base) {
            Token t = location(s);
            error(&t, "expected a base-%d digit", base);
        }
        advance(s);
        if (peek(s, 0) == '_') advance(s);
        else if (digit(peek(s, 0)) >= base) break;
    }
}

static void number(Scanner *s, Token t) {
    TokenKind kind = NUMBER;
    unsigned char suffix = peek(s, 2);
    int base = starts(s, "0x") && (!letter(suffix) || digit(suffix) < 16) ? 16 :
               starts(s, "0o") && !letter(suffix) ? 8 :
               starts(s, "0b") && decimal(suffix) ? 2 : 10;
    if (base != 10) skip(s, 2);
    digits(s, base);
    bool field = s->tokens.count && is(&s->tokens.data[s->tokens.count - 1], ".");
    if (!field && base == 10 && peek(s, 0) == '.' && decimal(peek(s, 1))) {
        kind = REAL;
        advance(s);
        digits(s, 10);
    }
    if (base == 10 && (peek(s, 0) == 'e' || peek(s, 0) == 'E') &&
        (decimal(peek(s, 1)) || peek(s, 1) == '+' || peek(s, 1) == '-')) {
        kind = REAL;
        advance(s);
        if (peek(s, 0) == '+' || peek(s, 0) == '-') advance(s);
        digits(s, 10);
    }
    if (decimal(peek(s, 0))) error(&t, "invalid base-%d digit", base);
    emit(s, t, kind, NULL);
}

static void escape(Scanner *s, Buffer *b, bool character) {
    Token t = location(s);
    advance(s);
    unsigned char c = peek(s, 0);
    if (!c) error(&t, "incomplete escape");
    advance(s);
    switch (c) {
    case '\'': if (!character) error(&t, "invalid string escape"); break;
    case '\\': case '"': break;
    case 'n': c = '\n'; break;
    case 'r': c = '\r'; break;
    case 't': c = '\t'; break;
    case '0': c = 0; break;
    case 'x':
        if (digit(peek(s, 0)) == 16 || digit(peek(s, 1)) == 16)
            error(&t, "expected two hexadecimal digits");
        c = digit(peek(s, 0)) * 16 + digit(peek(s, 1));
        skip(s, 2);
        break;
    case 'u': {
        if (peek(s, 0) != '{') error(&t, "expected '{' after Unicode escape");
        advance(s);
        unsigned u = 0;
        if (digit(peek(s, 0)) == 16) error(&t, "empty Unicode escape");
        while (digit(peek(s, 0)) != 16) {
            u = u * 16 + digit(peek(s, 0));
            if (u > 0x10ffff) error(&t, "invalid Unicode scalar");
            advance(s);
        }
        if (peek(s, 0) != '}' || (u >= 0xd800 && u <= 0xdfff))
            error(&t, "invalid Unicode scalar");
        advance(s);
        if (character && u > 255) error(&t, "character must fit one byte");
        if (!character) {
            unsigned char bytes[4];
            size_t n = encode_utf8(bytes, u);
            append(b, bytes, n);
            return;
        }
        c = u;
        break;
    }
    default: error(&t, "invalid escape");
    }
    append(b, &c, 1);
}

static void scan(Scanner *s, Token *hole);

static void quoted(Scanner *s, Token opener, bool interpolate) {
    if (interpolate) advance(s);
    bool character = peek(s, 0) == '\'';
    bool multiline = starts(s, "\"\"\"");
    const char *end = character ? "'" : multiline ? "\"\"\"" : "\"";
    skip(s, strlen(end));
    Token part = opener;
    Buffer b = {0};
    while (!starts(s, end)) {
        unsigned char c = peek(s, 0);
        if (!c || (!multiline && (c == '\n' || c == '\r')))
            error(&opener, "unterminated literal");
        if (c == '\\') {
            escape(s, &b, character);
        } else if (interpolate && (c == '{' || c == '}')) {
            if (c == peek(s, 1)) {
                append(&b, &c, 1);
                skip(s, 2);
            } else if (c == '}') {
                Token t = location(s);
                error(&t, "use '}}' for a literal brace");
            } else {
                Token t = location(s);
                advance(s);
                emit(s, part, PART, &b);
                if (++s->depth > MAX_DEPTH) error(&t, "interpolation nesting too deep");
                scan(s, &t);
                --s->depth;
                part = location(s);
                b = (Buffer){0};
            }
        } else {
            if (character && c >= 194 && c <= 195) {
                c = ((c & 3) << 6) | (peek(s, 1) & 63);
                advance(s);
            }
            append(&b, &c, 1);
            advance(s);
        }
    }
    skip(s, strlen(end));
    if (character && b.size != 1) error(&opener, "character must fit one byte");
    emit(s, part, character ? CHARACTER : interpolate ? TAIL : STRING, &b);
}

static void block_comment(Scanner *s, Token t) {
    skip(s, 2);
    unsigned depth = 1;
    while (depth) {
        if (starts(s, "/*")) {
            ++depth;
            skip(s, 2);
        } else if (starts(s, "*/")) {
            --depth;
            skip(s, 2);
        } else {
            if (!peek(s, 0)) error(&t, "unterminated block comment");
            if (peek(s, 0) == '\n') s->newline = true;
            advance(s);
        }
    }
}

static size_t operator_length(Scanner *s, unsigned char first) {
    unsigned char second = peek(s, 1);
    if (second == '=' && strchr("+-*/%&|^!=<>", first)) return 2;
    if (second == '>' && (first == '-' || first == '=')) return 2;
    if (second != first) return 1;
    if (first == '.') return peek(s, 2) == '.' ? 3 : 2;
    if (first == '<' || first == '>') return peek(s, 2) == '=' ? 3 : 2;
    return strchr("+-&|?", first) ? 2 : 1;
}

static void scan(Scanner *s, Token *hole) {
    int braces = 0;
    while (s->pos < s->limit) {
        Token t = location(s);
        unsigned char c = peek(s, 0);
        if (c == ' ' || (c >= '\t' && c <= '\r')) {
            if (c == '\n') s->newline = true;
            advance(s);
        } else if (c == '/' && peek(s, 1) == '/') {
            while (peek(s, 0) && peek(s, 0) != '\n') advance(s);
        } else if (c == '/' && peek(s, 1) == '*') {
            block_comment(s, t);
        } else if ((c == 'f' && peek(s, 1) == '"') || c == '\'' || c == '"') {
            quoted(s, t, c == 'f');
        } else if (letter(c) || c == '_') {
            while (++s->pos < s->limit) {
                c = (unsigned char)s->source->bytes[s->pos];
                if (!letter(c) && !decimal(c) && c != '_') break;
            }
            s->column += s->pos - t.start;
            emit(s, t, NAME, NULL);
        } else if (decimal(c)) {
            number(s, t);
        } else if (c == '}' && hole && !braces) {
            advance(s);
            emit(s, t, HOLE, NULL);
            return;
        } else {
            if (c >= 128) unsupported(&t, "non-ASCII identifiers");
            if (!strchr("+-*/%&|^~!=<>()[]{}.,;:?#", c)) error(&t, "invalid token");
            if (c == '{') ++braces;
            if (c == '}') --braces;
            skip(s, operator_length(s, c));
            emit(s, t, SYMBOL, NULL);
        }
    }
    if (hole) error(hole, "unterminated interpolation");
}

static __attribute__((target("avx2"))) size_t ascii_prefix(const char *p, size_t size) {
    size_t i = 0;
    __m256i cr = _mm256_set1_epi8('\r');
    __m256i nul = _mm256_setzero_si256();
    for (; size - i >= 32; i += 32) {
        __m256i x = _mm256_loadu_si256((const __m256i *)(const void *)(p + i));
        __m256i special = _mm256_or_si256(_mm256_cmpeq_epi8(x, cr), _mm256_cmpeq_epi8(x, nul));
        unsigned mask = (unsigned)_mm256_movemask_epi8(_mm256_or_si256(x, special));
        if (mask) return i + (unsigned)__builtin_ctz(mask);
    }
    return i;
}

static bool bidi_control(const unsigned char *p, size_t width) {
    if (width == 2) return p[0] == 0xd8 && p[1] == 0x9c;
    if (width != 3 || p[0] != 0xe2) return false;
    if (p[1] == 0x80) return p[2] == 0x8e || p[2] == 0x8f || (p[2] >= 0xaa && p[2] <= 0xae);
    return p[1] == 0x81 && p[2] >= 0xa6 && p[2] <= 0xa9;
}

static _Noreturn void bad_source(Scanner *s, size_t offset, const char *message) {
    skip(s, offset);
    Token t = location(s);
    error(&t, "%s", message);
}

static void validate_source(Scanner *s) {
    const unsigned char *bytes = (const unsigned char *)s->source->bytes;
    size_t size = s->source->length;
    bool wide = size >= 1024 && cpu_level() >= 3;
    for (size_t i = 0; i < size;) {
        if (wide && size - i >= 32 && bytes[i] < 128) {
            i += ascii_prefix((const char *)bytes + i, size - i);
            if (i == size) break;
        }
        unsigned char c = bytes[i];
        if (!c) bad_source(s, i, "NUL byte in source");
        if (c == '\r' && (i + 1 == size || bytes[i + 1] != '\n')) bad_source(s, i, "expected LF or CRLF");
        if (c < 128) {
            ++i;
            continue;
        }
        size_t n = scalar_width(bytes + i, size - i);
        if (!n) bad_source(s, i, "invalid UTF-8");
        if (bidi_control(bytes + i, n)) bad_source(s, i, "bidirectional control character must be escaped");
        i += n;
    }
}

void notebook_open(Source *source) {
    Scanner s = {.source = source, .limit = (unsigned)source->length, .line = 1, .column = 1};
    validate_source(&s);
    notebook_read(source);
}

Tokens lex(Source *source) {
    Scanner s = {.source = source, .limit = (unsigned)source->length, .line = 1, .column = 1};
    validate_source(&s);
    if (notebook_path(source->path)) notebook_read(source);
    if (source->book) {
        for (unsigned i = 0; i < source->book->count; ++i) {
            NotebookCell *cell = source->book->cells + i;
            s.pos = cell->start;
            s.limit = cell->end;
            s.line = cell->line;
            s.column = 1;
            s.newline = true;
            scan(&s, NULL);
        }
    } else scan(&s, NULL);
    emit(&s, location(&s), END, NULL);
    return s.tokens;
}
