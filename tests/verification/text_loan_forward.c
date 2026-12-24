#include "text_loan_flow.h"
#include <assert.h>

#ifndef LOAN_DAG
#define LOAN_DAG 5
#endif
extern unsigned nondet_unsigned(void);

int main(void) {
    int targets[LOAN_DAG+2]={0};
    bool falls[LOAN_DAG+2]={0}, uses[LOAN_DAG+2]={0}, reads[LOAN_DAG+2]={0};
    for (int pc=1; pc<=LOAN_DAG; ++pc) {
        int next=(int)(nondet_unsigned() % (LOAN_DAG+1-pc));
        if (next) targets[pc]=pc+next;
        falls[pc]=(nondet_unsigned()&1)!=0;
        uses[pc]=(nondet_unsigned()&1)!=0;
    }
    text_loan_forward_reads(targets,falls,uses,reads,LOAN_DAG);
    assert(!reads[LOAN_DAG+1]);
    for (int start=1; start<=LOAN_DAG; ++start) {
        bool live[LOAN_DAG+2]={0}, found=false;
        live[start]=true;
        for (int pc=start; pc<=LOAN_DAG; ++pc) {
            if (!live[pc]) continue;
            if (uses[pc]) found=true;
            if (falls[pc]) live[pc+1]=true;
            if (targets[pc]) live[targets[pc]]=true;
        }
        assert(reads[start]==found);
    }
    bool overwrite=(nondet_unsigned()&1)!=0;
    TextLoanStep branches[11]={0};
    TextLoanState branch_states[11]={0};
    uint64_t branch_live[11]={0};
    bool branch_harmful[11]={0}, branch_future[11]={0};
    branches[1]=(TextLoanStep){.falls=true,.owner_event=TEXT_OWNER_DEFINED};
    branches[2]=(TextLoanStep){.falls=true,.make=1,.kills=1,.source_owner=true,.direct_use=true};
    branches[3]=(TextLoanStep){.falls=true,.target=7};
    branches[4]=(TextLoanStep){.falls=true,.owner_event=TEXT_OWNER_DROPPED};
    branches[5]=(TextLoanStep){.falls=true,.make=overwrite?1:0,.kills=overwrite?1:0};
    branches[6]=(TextLoanStep){.target=8};
    branches[7]=(TextLoanStep){.falls=true};
    branches[8]=(TextLoanStep){.falls=true,.uses=1};
    branches[9]=(TextLoanStep){.owner_event=TEXT_OWNER_DROPPED};
    bool safe=text_loan_origin_flow(branches,9,branch_states,branch_live,branch_harmful,branch_future);
    assert(safe==overwrite && branch_harmful[4]!=overwrite);
    assert(branch_states[8].live_origins==1 && branch_states[8].owner==1);
    assert(branch_states[8].dead_origins==(overwrite?0:1));

    TextLoanStep alias[8]={0};
    TextLoanState alias_states[8]={0};
    uint64_t alias_live[8]={0};
    bool alias_harmful[8]={0}, alias_future[8]={0};
    alias[1]=(TextLoanStep){.falls=true,.owner_event=TEXT_OWNER_DEFINED};
    alias[2]=(TextLoanStep){.falls=true,.make=1,.kills=1,.source_owner=true};
    alias[3]=(TextLoanStep){.falls=true,.uses=1,.make=2,.kills=2,.sources=1};
    alias[4]=(TextLoanStep){.falls=true,.owner_event=TEXT_OWNER_DROPPED};
    alias[5]=(TextLoanStep){.falls=true,.kills=1};
    alias[6]=(TextLoanStep){.uses=2};
    assert(!text_loan_origin_flow(alias,6,alias_states,alias_live,alias_harmful,alias_future));
    assert(alias_harmful[4] && alias_states[6].dead_origins==2);

    bool later_use=(nondet_unsigned()&1)!=0;
    TextLoanStep grow[6]={0};
    TextLoanState grow_states[6]={0};
    uint64_t grow_live[6]={0};
    bool grow_harmful[6]={0}, grow_future[6]={0};
    grow[1]=(TextLoanStep){.falls=true,.owner_event=TEXT_OWNER_DEFINED};
    grow[2]=(TextLoanStep){.falls=true,.make=1,.kills=1,.source_owner=true};
    grow[3]=(TextLoanStep){.falls=true,.uses=1,.owner_event=TEXT_OWNER_DEFINED,.consuming_growth=true};
    grow[4]=(TextLoanStep){.uses=later_use?1:0};
    assert(text_loan_origin_flow(grow,4,grow_states,grow_live,grow_harmful,grow_future)==!later_use);
    assert(grow_states[4].dead_origins==1 && grow_states[4].owner==2);
}
