#ifndef QS_TEXT_HEADER_TRANSFER_H
#define QS_TEXT_HEADER_TRANSFER_H
#include <stddef.h>

/* Called only after insertion capacity has been acquired. The source
 * owner becomes empty while the receiving cell receives its former
 * header, independent of the text length or encoding. */
static inline unsigned char *take_text_header(unsigned char **source) {
    unsigned char *header = *source;
    *source = NULL;
    return header;
}

/* Exchange two statically distinct owner locations. The caller releases
 * the previous destination exactly once, after committing the new owner. */
static inline unsigned char *exchange_text_header(unsigned char **destination, unsigned char **source) {
    unsigned char *previous = *destination;
    *destination = take_text_header(source);
    return previous;
}

#endif
