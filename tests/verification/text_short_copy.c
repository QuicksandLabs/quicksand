#include "text_short_copy.h"
#include <assert.h>

extern size_t nondet_size_t(void);

int main(void) {
    unsigned char source[16], destination[18];
    for (size_t j = 0; j < sizeof(source); ++j) source[j] = (unsigned char)(j + 1);
    for (size_t j = 0; j < sizeof(destination); ++j) destination[j] = 0xa5;
    size_t bytes = nondet_size_t() % 18;
    assert(copy_short_text(destination + 1, source, bytes) == (bytes <= sizeof(source)));
    for (size_t j = 0; j < sizeof(destination); ++j) {
        bool written = bytes <= sizeof(source) && j > 0 && j <= bytes;
        assert(destination[j] == (written ? source[j - 1] : 0xa5));
    }
    return 0;
}
