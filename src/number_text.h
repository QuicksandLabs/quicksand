#ifndef QS_NUMBER_TEXT_H
#define QS_NUMBER_TEXT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

size_t decimal(char *dest, uint64_t value, bool negative);
size_t real_text(char *dest, double value, bool single);

#endif
