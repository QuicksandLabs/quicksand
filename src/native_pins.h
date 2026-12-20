#ifndef QS_NATIVE_PINS_H
#define QS_NATIVE_PINS_H

#include "compiler.h"

enum { PIN_BX = 8, PIN_STATE, PIN_RESULT, PIN_COUNT, EXPLICIT_RELEASE = 1 << 16 };

static inline unsigned pin_index(const Instruction *op) {
    return (op->imm >> 8) & 255;
}

static inline unsigned physical_register(unsigned pin) {
    static const uint8_t numbers[PIN_COUNT] = {7, 8, 9, 10, 11, 5, 14, 15, 3, 12, 13};
    return numbers[pin];
}

static inline bool pin_type(Type type) {
    return integer(type) || unqualified(type) == BOOL;
}

static inline bool uses_pin(const Instance *fn, unsigned index) {
    return fn->pin_slots && fn->pin_slots[index];
}

bool register_token(Token *t);
const char *pin_name(const Instruction *op);
unsigned lower_pins(Instance *body);
void preserve_pins(Encoder *e, unsigned pins, bool restore);

#endif
