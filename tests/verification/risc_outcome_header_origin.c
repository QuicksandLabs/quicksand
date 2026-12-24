#include "risc_outcome_header_origin.h"
#include <assert.h>

extern unsigned nondet_unsigned(void);
extern _Bool nondet_bool(void);

enum { N = 3 };

int main(void) {
    bool edges[N][N], reaches[N][N], needed[N], required[N];
    uint8_t seed[N], origins[N], grounded[N];
    for (unsigned i = 0; i < N; ++i) {
        seed[i] = (uint8_t)(nondet_unsigned() & 3);
        origins[i] = seed[i];
        needed[i] = required[i] = nondet_bool();
        for (unsigned j = 0; j < N; ++j) {
            edges[i][j] = nondet_bool();
            reaches[i][j] = i == j || edges[i][j];
        }
    }
    for (unsigned k = 0; k < N; ++k)
        for (unsigned i = 0; i < N; ++i)
            for (unsigned j = 0; j < N; ++j)
                reaches[i][j] |= reaches[i][k] && reaches[k][j];

    for (unsigned pass = 0; pass < N; ++pass)
        for (unsigned i = 0; i < N; ++i)
            for (unsigned j = 0; j < N; ++j)
                if (edges[i][j]) origins[j] = risc_header_join(origins[j], origins[i]);

    for (unsigned i = 0; i < N; ++i) {
        bool used = needed[i];
        uint8_t exact = 0;
        for (unsigned j = 0; j < N; ++j) {
            used |= edges[i][j];
            if (reaches[j][i]) exact |= seed[j];
        }
        assert(exact == origins[i]);
        grounded[i] = risc_header_ground(origins[i], used);
    }
    for (unsigned i = 0; i < N; ++i) origins[i] = grounded[i];
    for (unsigned pass = 0; pass < N; ++pass)
        for (unsigned i = 0; i < N; ++i)
            for (unsigned j = 0; j < N; ++j) {
                if (edges[i][j]) origins[j] = risc_header_join(origins[j], origins[i]);
                if (edges[i][j]) required[i] |= required[j];
            }
    for (unsigned i = 0; i < N; ++i) {
        uint8_t exact = 0;
        bool needs = false;
        for (unsigned j = 0; j < N; ++j) {
            if (reaches[j][i]) exact |= grounded[j];
            if (reaches[i][j]) needs |= needed[j];
        }
        assert(exact == origins[i]);
        assert(needs == required[i]);
        if (risc_header_proven(origins[i]))
            for (unsigned j = 0; j < N; ++j)
                if (reaches[j][i]) assert(!(grounded[j] & OTHER_ORIGIN));
    }
}
