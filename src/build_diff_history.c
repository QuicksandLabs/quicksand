#include "build_diff_data.h"
#include "amd64.h"
#include <stdlib.h>

static const unsigned char record_tag[4] = {'Q', 'S', 'B', 2};
static const unsigned char history_tag[4] = {'Q', 'S', 'H', 1};

enum {
    NATIVE_ROW = 1, SAME_SUBJECT = 2, SAME_FILE = 4, SAME_SITE = 8, INSTANCE_ROW = 16, EMITTED_CODE = 32,
    ROW_MASK = NATIVE_ROW | SAME_SUBJECT | SAME_FILE | SAME_SITE | INSTANCE_ROW | EMITTED_CODE
};

bool build_matches(Buffer bytes, Digest input) {
    return bytes.size >= sizeof(record_tag) + sizeof(input) && !memcmp(bytes.data, record_tag, sizeof(record_tag)) &&
           !memcmp(bytes.data + sizeof(record_tag), &input, sizeof(input));
}

const char *build_path(BuildWriter *writer, const char *path) {
    return strncmp(path, writer->entry, writer->prefix) ? path : path + writer->prefix;
}

static Digest fingerprint(BuildWriter *writer, bool shared) {
    Program *p = writer->program;
    Module *modules[MAX_FILES];
    unsigned count = 0;
    for (Module *m = p->modules; m; m = m->next) {
        unsigned i = count++;
        while (i && strcmp(modules[i - 1]->source.path, m->source.path) > 0) {
            modules[i] = modules[i - 1];
            --i;
        }
        modules[i] = m;
    }
    Hash hash = hash_start();
    hash_string(&hash, compiler_identity(p, false));
    hash_string(&hash, build_path(writer, writer->entry));
    hash_bytes(&hash, &p->arch, sizeof(p->arch));
    hash_bytes(&hash, &p->cpu, sizeof(p->cpu));
    hash_bytes(&hash, &p->explicit_target, sizeof(p->explicit_target));
    hash_bytes(&hash, &p->model, sizeof(p->model));
    hash_bytes(&hash, &p->numa_target, sizeof(p->numa_target));
    hash_bytes(&hash, &p->proof_budget, sizeof(p->proof_budget));
    hash_bytes(&hash, &p->library, sizeof(p->library));
    hash_bytes(&hash, &shared, sizeof(shared));
    for (unsigned i = 0; i < count; ++i) {
        Module *m = modules[i];
        hash_string(&hash, build_path(writer, m->source.path));
        Digest key = p->cache || p->querying ? m->fingerprint : digest(m->source.bytes, m->source.length);
        hash_bytes(&hash, &key, sizeof(key));
    }
    return hash_end(&hash);
}

static void number(BuildWriter *writer, uint64_t value) {
    Buffer *body = &writer->body;
    if (value < 128 && body->size < body->capacity) body->data[body->size++] = (unsigned char)value;
    else put_number(body, value);
}

static bool put_field(BuildWriter *writer, const char *text) {
    size_t length = strlen(text);
    if (length > BUILD_FIELD_BYTES || length + 32 > BUILD_RECORD_BYTES - writer->body.size) {
        writer->full = true;
        return false;
    }
    if (length <= 128) {
        unsigned index = (unsigned)(q_hash_text(text) % BUILD_ATOMS);
        const char *old = writer->atoms[index];
        if (old && (old == text || !strcmp(old, text))) {
            number(writer, index + 1);
            return true;
        }
        writer->atoms[index] = text;
        number(writer, index + BUILD_ATOMS + 1);
    } else number(writer, 0);
    put_blob(&writer->body, text, length);
    return true;
}

static bool begin_row(BuildWriter *writer, const char *subject, Token *site, unsigned kind, unsigned rows) {
    if (writer->full) return false;
    if (writer->count + rows > BUILD_RECORD_ROWS || writer->body.size + 128 > BUILD_RECORD_BYTES ||
        memory_reserved() > (1500u << 20)) {
        writer->full = true;
        return false;
    }
    const char *file = site && site->source ? build_path(writer, site->source->path) : "";
    bool repeat_subject = writer->subject && !strcmp(subject, writer->subject);
    bool repeat_file = writer->file && !strcmp(file, writer->file);
    unsigned line = site ? site->line : 0, column = site ? site->column : 0;
    bool repeat_site = repeat_file && writer->line == line && writer->column == column;
    if (repeat_subject) kind |= SAME_SUBJECT;
    if (repeat_file) kind |= SAME_FILE;
    if (repeat_site) kind |= SAME_SITE;
    number(writer, kind);
    if ((!repeat_subject && !put_field(writer, subject)) || (!repeat_file && !put_field(writer, file))) return false;
    if (!repeat_site) {
        number(writer, line);
        number(writer, column);
    }
    writer->subject = subject;
    writer->file = file;
    writer->line = line;
    writer->column = column;
    writer->count += rows;
    return true;
}

void build_fact(BuildWriter *writer, const char *subject, const char *key, const char *value, Token *site, bool native) {
    if (begin_row(writer, subject, site, native ? NATIVE_ROW : 0, 1) && put_field(writer, key)) put_field(writer, value);
}

void build_instance(BuildWriter *writer, const char *subject, Instance *instance, const char *result) {
    Encoder *part = instance->fragment;
    RiscSize *sizes = writer->program->risc;
    RiscSize *native = sizes && instance->retained ? sizes + instance->ordinal : NULL;
    unsigned rows = BUILD_FIXED_ROWS + (part || native ? BUILD_NATIVE_ROWS : 0);
    unsigned kind = INSTANCE_ROW | (part || native ? EMITTED_CODE : 0);
    if (!begin_row(writer, subject, instance->function->name, kind, rows) ||
        !put_field(writer, result)) return;
    if (writer->body.size + 64 > BUILD_RECORD_BYTES) {
        writer->full = true;
        return;
    }
    number(writer, plain_reasons(instance));
    number(writer, instance->effects);
    number(writer, instance->direct_effects);
    number(writer, instance->reachable);
    number(writer, native ? native->frame : frame_size(instance));
    number(writer, native ? native->peak : instance->stack_bound);
    if (part || native) {
        number(writer, native ? native->code : part->code.size);
        number(writer, native ? 0 : part->features);
    }
}

void build_capture(Program *program, Buffer image, Buffer header, bool shared) {
    BuildWriter writer = {.program = program, .entry = program->root->source.path};
    const char *slash = strrchr(writer.entry, '/');
    writer.prefix = slash ? (size_t)(slash + 1 - writer.entry) : 0;
    if (image.size) compiler_identity(program, true);
    Digest input = fingerprint(&writer, shared);
    append(&writer.body, record_tag, sizeof(record_tag));
    append(&writer.body, &input, sizeof(input));
    uint32_t count = 0;
    append(&writer.body, &count, sizeof(count));
    put_number(&writer.body, image.size != 0);
    build_outcomes(&writer, shared, image, header);
    count = writer.full ? UINT32_MAX : writer.count;
    memcpy(writer.body.data + sizeof(record_tag) + sizeof(input), &count, sizeof(count));
    if (writer.full) writer.body.size = sizeof(record_tag) + sizeof(input) + sizeof(count) + 1;
    program->build_record = writer.body;
    if (image.size && program->cache) {
        Digest scope = cache_key(program, "build-record");
        Hash key = hash_start();
        hash_bytes(&key, &scope, sizeof(scope));
        hash_bytes(&key, &input, sizeof(input));
        program->build_record_key = hash_end(&key);
        cache_store(program, program->build_record_key, writer.body);
    }
}

static bool tagged(Reader *reader_in, const unsigned char tag[4]) {
    const unsigned char *bytes = take_bytes(reader_in, 4);
    return bytes && !memcmp(bytes, tag, 4);
}

static const char *read_field(Reader *r, const char **atoms) {
    unsigned code = (unsigned)read_number(r, 2 * BUILD_ATOMS);
    if (code && code <= BUILD_ATOMS) {
        if (atoms[code - 1]) return atoms[code - 1];
        r->invalid = true;
        return "";
    }
    size_t length = (size_t)read_number(r, BUILD_FIELD_BYTES);
    const unsigned char *bytes = take_bytes(r, length);
    if (!bytes || memchr(bytes, 0, length)) {
        r->invalid = true;
        return "";
    }
    const char *value = slice((const char *)bytes, length);
    if (code) atoms[code - BUILD_ATOMS - 1] = value;
    return value;
}

bool read_build_report(Buffer bytes, BuildReport *report) {
    if (!bytes.size || bytes.size > BUILD_RECORD_BYTES) return false;
    Reader r = reader(bytes);
    if (!tagged(&r, record_tag)) return false;
    const unsigned char *input = take_bytes(&r, sizeof(Digest));
    const unsigned char *length = take_bytes(&r, sizeof(uint32_t));
    if (!input || !length) return false;
    uint32_t count;
    memcpy(&count, length, sizeof(count));
    *report = (BuildReport){.emitted = read_number(&r, 1) != 0};
    memcpy(&report->input, input, sizeof(Digest));
    if (count == UINT32_MAX) {
        report->full = true;
        return finished(&r);
    }
    if (r.invalid || !count || count > BUILD_RECORD_ROWS || count > r.left) return false;
    const char *atoms[BUILD_ATOMS] = {0};
    report->facts = allocate((size_t)count * sizeof(BuildFact));
    report->count = count;
    for (unsigned i = 0; i < count; ++i) {
        BuildFact *row = report->facts + i;
        unsigned mask = (unsigned)read_number(&r, ROW_MASK);
        if (r.invalid || (!i && mask > NATIVE_ROW) || (!report->emitted && (mask & (NATIVE_ROW | EMITTED_CODE))) ||
            ((mask & SAME_SITE) && !(mask & SAME_FILE)) || ((mask & EMITTED_CODE) && !(mask & INSTANCE_ROW)))
            return false;
        row->native = (mask & NATIVE_ROW) != 0;
        row->subject = mask & SAME_SUBJECT ? row[-1].subject : read_field(&r, atoms);
        row->file = mask & SAME_FILE ? row[-1].file : read_field(&r, atoms);
        row->line = mask & SAME_SITE ? row[-1].line : (unsigned)read_number(&r, MAX_SOURCE + 1);
        row->column = mask & SAME_SITE ? row[-1].column : (unsigned)read_number(&r, MAX_SOURCE + 1);
        if (mask & INSTANCE_ROW) {
            bool fragment = (mask & EMITTED_CODE) != 0;
            unsigned rows = BUILD_FIXED_ROWS + (fragment ? BUILD_NATIVE_ROWS : 0);
            if (row->native || rows > count - i) return false;
            row->value = read_field(&r, atoms);
            if (!build_unpack_instance(&r, row, fragment)) return false;
            i += rows - 1;
        } else {
            row->field = read_field(&r, atoms);
            row->value = read_field(&r, atoms);
        }
        if (r.invalid || !*row->subject || !*row->field || !*row->value) return false;
    }
    return finished(&r);
}

static Digest history_key(const char *path) {
    Hash hash = hash_start();
    hash_string(&hash, "quicksand/build-history/1");
    char *canonical = realpath(path, NULL);
    hash_string(&hash, canonical ? canonical : path);
    free(canonical);
    return hash_end(&hash);
}

BuildHistory build_history(Program *program, const char *path) {
    if (!program->cache) return (BuildHistory){0};
    Reader r = reader(cache_load(program, history_key(path)));
    if (!tagged(&r, history_tag)) return (BuildHistory){0};
    BuildHistory history = {0};
    if (r.left != sizeof(Digest) && r.left != 2 * sizeof(Digest)) return history;
    Digest key;
    memcpy(&key, take_bytes(&r, sizeof(key)), sizeof(key));
    history.last = cache_load(program, key);
    if (r.left) {
        memcpy(&key, take_bytes(&r, sizeof(key)), sizeof(key));
        history.previous = cache_load(program, key);
    }
    return history;
}

void build_publish(Program *program, const char *path) {
    if (!program->cache) return;
    Digest key = history_key(path);
    Reader r = reader(cache_load(program, key));
    bool valid = tagged(&r, history_tag) && (r.left == sizeof(Digest) || r.left == 2 * sizeof(Digest));
    if (valid && !memcmp(r.data, &program->build_record_key, sizeof(Digest))) return;
    Buffer out = {0};
    append(&out, history_tag, sizeof(history_tag));
    append(&out, &program->build_record_key, sizeof(Digest));
    if (valid) append(&out, r.data, sizeof(Digest));
    cache_store(program, key, out);
}
