#include "layout_components.h"
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>

extern uint64_t nondet_uint64_t(void);

static void check_graph(uint64_t edges, uint64_t bad) {
    enum { N = 3 };
    int parents[N + 1] = {0};
    bool reachable[N + 1][N + 1] = {{false}};
    bool blocked[N + 1] = {false};
    unsigned bit = 0;
    for (int i = 1; i <= N; ++i) {
        reachable[i][i] = true;
        for (int j = i + 1; j <= N; ++j, ++bit)
            if ((edges >> bit) & 1) {
                link_dependency(parents, i, j);
                reachable[i][j] = reachable[j][i] = true;
            }
    }
    for (int k = 1; k <= N; ++k)
        for (int i = 1; i <= N; ++i)
            for (int j = 1; j <= N; ++j)
                reachable[i][j] |= reachable[i][k] && reachable[k][j];
    for (int i = 1; i <= N; ++i)
        blocked[dependency_root(parents, i)] |= ((bad >> i) & 1) != 0;
    for (int i = 1; i <= N; ++i) {
        bool expected = false;
        for (int j = 1; j <= N; ++j) {
            assert((dependency_root(parents, i) == dependency_root(parents, j)) == reachable[i][j]);
            expected |= reachable[i][j] && ((bad >> j) & 1);
        }
        assert(blocked[dependency_root(parents, i)] == expected);
    }
}

int main(void) {
    // Every undirected graph on three vertices is instantiated explicitly;
    // the rejecting vertices are still symbolic in each graph.
    uint64_t bad = nondet_uint64_t();
    switch (nondet_uint64_t() & 7) {
    case 0: check_graph(0, bad); break;
    case 1: check_graph(1, bad); break;
    case 2: check_graph(2, bad); break;
    case 3: check_graph(3, bad); break;
    case 4: check_graph(4, bad); break;
    case 5: check_graph(5, bad); break;
    case 6: check_graph(6, bad); break;
    case 7: check_graph(7, bad); break;
    }
}
