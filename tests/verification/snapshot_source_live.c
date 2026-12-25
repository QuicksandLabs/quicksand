#include "snapshot_graph.h"
#include <assert.h>

extern unsigned nondet_unsigned(void);

int main(void) {
    // Every generation and failure-edge state is symbolic, including
    // paths whose failure cleanup must not pollute a later formation.
    enum { LIVE_NODES=4, LIVE_STATES=8 };
    SnapshotNode live_graph[LIVE_NODES]={
        {.next=1,.branch=2}, {.next=3,.branch=0}, {.next=3,.branch=-1}, {.next=-1,.branch=-1}
    };
    unsigned char events[LIVE_NODES], live_seen[LIVE_STATES];
    size_t live_queue[LIVE_STATES];
    uint16_t live_reach[LIVE_STATES]={0};
    for(unsigned j=0;j<LIVE_NODES;++j)
        events[j]=(unsigned char)(nondet_unsigned()%3 | ((nondet_unsigned()&1)*SNAPSHOT_FAILURE_EDGE));
    bool entry=(nondet_unsigned()&1)!=0;
    for(unsigned state=0;state<LIVE_STATES;++state) {
        unsigned pc=state/2;
        bool before=(state&1)!=0;
        unsigned event=events[pc]&3u;
        bool normal=event==SNAPSHOT_KEEP?before:event==SNAPSHOT_DEFINE;
        int next=live_graph[pc].next, fail=live_graph[pc].branch;
        if(next>=0) live_reach[state]|=(uint16_t)(1u<<((unsigned)next*2+normal));
        if(fail>=0) live_reach[state]|=(uint16_t)(1u<<((unsigned)fail*2+
            ((events[pc]&SNAPSHOT_FAILURE_EDGE)?before:normal)));
    }
    for(unsigned k=0;k<LIVE_STATES;++k)
        for(unsigned j=0;j<LIVE_STATES;++j)
            if(live_reach[j]&(1u<<k)) live_reach[j]|=live_reach[k];
    bool expected=(live_reach[entry]&(1u<<7)) && !(live_reach[entry]&(1u<<6));
    assert(snapshot_source_live_at(live_graph,events,LIVE_NODES,3,entry,live_seen,live_queue)==expected);
    return 0;
}
