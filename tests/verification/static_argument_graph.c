#include "text_origin.h"
#include <assert.h>

extern bool nondet_bool(void);

int main(void) {
    enum { N=3 };
    bool edge[N][N]={0}, direct[N][N]={0}, literal[N][N]={0}, forwarded[N][N]={0};
    bool reach[N][N]={0}, cyclic[N]={0}, processed[N]={0};
    uint64_t accepted[N]={1,1,1}, expected[N]={0}, next[N]={0};
    size_t pending[N]={0}, queue[N]={0}, begin=0,end=0;
    for (size_t i=0;i<N;++i)
        for (size_t j=0;j<N;++j) {
            edge[i][j]=reach[i][j]=nondet_bool();
            direct[i][j]=nondet_bool();
            literal[i][j]=nondet_bool();
            forwarded[i][j]=nondet_bool();
            if (edge[i][j]) ++pending[j];
        }
    for (size_t j=0;j<N;++j)
        if (!pending[j]) {
            accepted[j]=static_argument_finish(accepted[j],false);
            queue[end++]=j;
        }
    while (begin<end) {
        size_t i=queue[begin++];
        assert(!processed[i]);
        processed[i]=true;
        for (size_t j=0;j<N;++j) if (edge[i][j]) {
            uint64_t origin=literal[i][j] || (forwarded[i][j] && accepted[i]);
            accepted[j]=static_argument_intersection(accepted[j],origin,direct[i][j]);
            assert(pending[j]>0);
            if (static_argument_arrived(&pending[j])) {
                assert(end<N);
                queue[end++]=j;
            }
        }
    }
    for (size_t j=0;j<N;++j) if (pending[j]) accepted[j]=0;
    // Independent transitive closure: a node depending on a cycle
    // cannot have all its incoming premises processed.
    for (size_t k=0;k<N;++k)
        for (size_t i=0;i<N;++i)
            for (size_t j=0;j<N;++j)
                reach[i][j] |= reach[i][k] && reach[k][j];
    for (size_t j=0;j<N;++j) {
        for (size_t i=0;i<N;++i) cyclic[j] |= reach[i][i] && (i==j || reach[i][j]);
        assert(processed[j] != cyclic[j]);
    }
    // Grounded simultaneous propagation through acyclic predecessors.
    // No source arguments may be assumed in a component with no caller.
    for (size_t step=0;step<N;++step) {
        for (size_t j=0;j<N;++j) {
            bool all=true, seen=false;
            for (size_t i=0;i<N;++i) if (edge[i][j]) {
                seen=true;
                all &= direct[i][j] && (literal[i][j] || (forwarded[i][j] && expected[i]));
            }
            next[j]=!cyclic[j] && seen && all;
        }
        for (size_t j=0;j<N;++j) expected[j]=next[j];
    }
    for (size_t j=0;j<N;++j) assert(accepted[j]==expected[j]);
    return 0;
}
