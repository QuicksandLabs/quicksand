#ifndef QS_DOC_H
#define QS_DOC_H

#include "compiler.h"

void doc_declaration(struct Documentation *docs, Token *first, Token *end, Token *name,
                     Token *owner, Function *function);
void document_program(Program *program, char *path, const char *output);
void html_text(Buffer *out, const char *bytes, size_t length);
void publish_html(const char *output, Buffer *pages, size_t count);

static inline char *html_name(size_t index) {
    return index ? format("module-%zu.html", index) : "index.html";
}

#endif
