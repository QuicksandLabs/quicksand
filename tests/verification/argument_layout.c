#include "argument_layout.h"
#include <assert.h>

#ifndef ARGUMENT_NODES
#define ARGUMENT_NODES 3
#endif

extern bool nondet_bool(void);

int main(void) {
    enum { N = ARGUMENT_NODES };
    ArgumentLayout layouts[N] = {0};
    ArgumentDependency edges[N * N + 1] = {0};
    size_t edge_count = 1;
    bool available[N], reach[N][N] = {{0}};
    size_t queue[N];
    for (size_t i = 0; i < N; ++i) {
        available[i] = nondet_bool();
        layouts[i].enabled = available[i];
        reach[i][i] = true;
    }
    for (size_t i = 0; i < N; ++i)
        for (size_t j = 0; j < N; ++j) {
            if (i == j || !nondet_bool()) continue;
            reach[i][j] = true;
            require_argument_layout(layouts, edges, edge_count++, i, j);
        }
    for (size_t k = 0; k < N; ++k)
        for (size_t i = 0; i < N; ++i)
            for (size_t j = 0; j < N; ++j)
                reach[i][j] |= reach[i][k] && reach[k][j];
    size_t disabled = close_argument_layouts(layouts, edges, N, queue);
    size_t expected = 0;
    for (size_t j = 0; j < N; ++j) {
        bool enabled = true;
        for (size_t i = 0; i < N; ++i)
            if (!available[i] && reach[i][j]) enabled = false;
        assert(enabled == layouts[j].enabled);
        expected += !enabled;
    }
    assert(disabled == expected);
    return 0;
}
