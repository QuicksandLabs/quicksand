#ifndef QS_TEXT_KEY_TRANSFER_H
#define QS_TEXT_KEY_TRANSFER_H
#include <stddef.h>

/* Called only after insertion capacity has been acquired. The source
 * owner becomes empty while the receiving cell receives its former
 * header, independent of the text length or encoding. */
static inline unsigned char *take_text_key(unsigned char **source) {
    unsigned char *header = *source;
    *source = NULL;
    return header;
}

#endif
