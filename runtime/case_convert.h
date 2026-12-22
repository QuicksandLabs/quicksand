/* Deliberately included twice with different representations. Both
   Unicode case engines follow precisely the same scalar mapping algorithm;
   the generic ABI retains its existing code and native calls use spans. */
static bool CASE_SIGMA(CASE_SOURCE source, int64_t at, size_t width, bool wide) {
    for (int64_t next = at + (int64_t)width; next < source.length;) {
        uint32_t scalar;
        size_t step = CASE_DECODE(source, next, wide, &scalar);
        if (!step) return true;
        if (!ignorable_scalar(scalar)) return !cased_scalar(scalar);
        next += (int64_t)step;
    }
    return true;
}

static size_t CASE_CONVERT(CASE_SOURCE source, bool upper, bool wide, unsigned char *out) {
    size_t produced = 0;
    bool prev_cased = false;
    for (int64_t at = 0; at < source.length;) {
        uint32_t scalar;
        size_t width = CASE_DECODE(source, at, wide, &scalar);
        if (!width) {
            if (out) {
                if (wide) store_unit16(out + produced * 2, CASE_WIDE_UNIT(source, at));
                else out[produced] = CASE_UNIT(source, at);
            }
            ++produced;
            ++at;
            prev_cased = false;
            continue;
        }
        uint32_t mapped[3] = {scalar, 0, 0};
        unsigned count = 1;
        if (scalar < 128) {
            if (upper && scalar >= 'a' && scalar <= 'z') mapped[0] = scalar - 32;
            else if (!upper && scalar >= 'A' && scalar <= 'Z') mapped[0] = scalar + 32;
        } else if (!upper && scalar == 0x03A3 && prev_cased && CASE_SIGMA(source, at, width, wide)) {
            mapped[0] = 0x03C2;
        } else {
            const CaseMapping *mapping = case_mapping(upper, scalar);
            if (mapping) {
                mapped[0] = mapping->to[0];
                mapped[1] = mapping->to[1];
                mapped[2] = mapping->to[2];
                count = mapping->to[2] ? 3 : mapping->to[1] ? 2 : 1;
            }
        }
        if (!ignorable_scalar(scalar)) prev_cased = cased_scalar(scalar);
        for (unsigned i = 0; i < count; ++i) {
            if (wide) produced += encode_utf16(out ? out + produced * 2 : NULL, mapped[i]);
            else produced += encode_utf8(out ? out + produced : NULL, mapped[i]);
        }
        at += (int64_t)width;
    }
    return produced;
}

#undef CASE_SIGMA
#undef CASE_CONVERT
#undef CASE_DECODE
#undef CASE_SOURCE
#undef CASE_UNIT
#undef CASE_WIDE_UNIT
