#include "text_loan.h"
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
}
