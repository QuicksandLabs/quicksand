import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import shlex
import shutil
import statistics
import subprocess
import tempfile
import time
from dataclasses import dataclass

ROOT = Path(__file__).resolve().parents[2]


@dataclass(frozen=True)
class Case:
    source: str
    expected: bytes
    stdin: bytes | None = None
    reference_source: str | None = None


def workloads(size):
    even = size // 2
    even_sum = even * (even + 1)
    filtered = (3 * even_sum) & 0x7fffffff
    collection = 4 * even_sum
    loops = max(1, size // 32)
    blocks, tail = divmod(size, 8)
    selected = 3 * blocks + min(tail, 2)
    index_total = 12 * blocks * blocks - blocks + 8 * blocks * min(tail, 2) + sum(range(1, min(tail, 2) + 1))
    checksum = (index_total * 1664525 + selected * 1013904223) & 0x7fffffff
    text_chunks = max(1, size // 4)
    header_values = ",".join(str(j) for j in range(1, loops + 1))
    typed_total = sum(j * (2 if j & 3 == 0 else 3 if j & 3 == 1 else 1)
                      for j in range(1, loops + 1))
    branch_view_peak_source = """
noinline join(str a,str b) {return a+b}
noinline choose(str a,str b,bool flag) {
    left=join(a,b)
    right=join(b,a)
    view=left[1:]
    if flag {view=right[2:]}
    return copy(view)
}
n=read_int(stdin)
flag=read_int(stdin)==1
a="a"*n
b="b"*n
result=choose(a,b,flag)
print(result.len())
"""
    return {
        "native-copy-from-borrowed-argument": Case("""
noinline measure(list(int) xs,int n) {
    y=copy(xs)
    y[0]=n
    return y.sum()
}
n=read_int(stdin)
values=[1,2,3,4,5,6,7,8]
int64 total=0
for i in 1..n { total+=measure(values,i) }
print(total)
""", f"{loops*(loops+1)//2+35*loops}\n".encode(), f"{loops}\n".encode()),
        "native-branch-selected-list-owner": Case("""
noinline pick(bool choose) {
    a=[1,2]
    b=a
    if choose { b.append(3); return sum(b) }
    else { return sum(a) }
}
n=read_int(stdin)
int64 total=0
for i in 1..n { total+=pick(i%2==0) }
print(total)
""", f"{3*loops+3*(loops//2)}\n".encode(), f"{loops}\n".encode()),
        "native-deferred-whole-text-rebind": Case("""
noinline int err panic work(int i) {
    first=str(i)
    saved=first
    n=first.len()+saved.len()
    first=str(i+1)
    return n+saved.len()+first.len()
}
int64 err panic run(int n) {
    int64 total=0
    for i in 1..n { total+=work(i) }
    return total
}
print(run(read_int(stdin)))
""", f"{sum(3*len(str(j))+len(str(j+1)) for j in range(1,loops+1))}\n".encode(), f"{loops}\n".encode()),
        "native-returned-owner-text-transforms": Case("""
noinline make(str a,str b) {return a+b}
noinline relay(str a,str b) {return make(a,b)}
noinline work(int i) {
    text=relay(str(i),"xyz")
    upper=text.upper()
    reversed=text.reversed()
    wide=utf16(text)
    return text.len()+upper.len()+reversed.len()+wide.len()
}
n=read_int(stdin)
int64 total=0
for i in 1..n {total+=work(i)}
print(total)
""", f"{sum(4*(len(str(i))+3) for i in range(1,loops+1))}\n".encode(), f"{loops}\n".encode()),
        "native-mixed-origin-pieces": Case(f"""
noinline work(int n,bool dynamic) {{
    mut str text="xa,b,cy"
    if dynamic {{text=str(n)+",b,cx"}}
    let view=text[1:-1]
    let pieces=view.split(",")
    return pieces.len()+pieces[0].len()+pieces[-1].len()
}}
int64 total=0
for i in 1..{loops} {{total+=work(i,i%2==0)}}
print(total)
""", f"{sum(5 if j%2 else 4+max(0,len(str(j))-1) for j in range(1,loops+1))}\n".encode(), b""),
        "native-piece-rebind-origins": Case("""
noinline work(int i) {
    source=str(i)+",x"
    other=str(i+1)+",y"
    parts=source.split(",")
    old=parts[0]
    parts=other.split(",")
    return old.len()+parts[0].len()
}
n=read_int(stdin)
int64 total=0
for i in 1..n {total+=work(i)}
print(total)
""", f"{sum(len(str(j))+len(str(j+1)) for j in range(1,loops+1))}\n".encode(), f"{loops}\n".encode()),
        "native-returned-piece-span-call": Case("""
noinline parts(str text) {return text.split(",")}
noinline measure(str text) {return text.len()}
noinline work(int i) {
    source=str(i)+",x"
    p=parts(source)
    return measure(p[0])+parts(source)[1].len()
}
n=read_int(stdin)
int64 total=0
for i in 1..n {total+=work(i)}
print(total)
""", f"{sum(len(str(j))+1 for j in range(1,loops+1))}\n".encode(), f"{loops}\n".encode()),
        "native-inline-owned-packet-transfer": Case("""
generic T
inline T identity(T x) {return x}
inline joined(str a,str b) {return a+b}
noinline work(int i) {
    a=identity(joined(str(i),"abc"))
    b=identity([i,2,3])
    return a.len()+b.sum()
}
n=read_int(stdin)
int64 total=0
for i in 1..n {total+=work(i)}
print(total)
""", f"{sum(len(str(j))+j+8 for j in range(1,loops+1))}\n".encode(), f"{loops}\n".encode()),
        "native-shared-source-piece-results": Case("""
noinline parts(utf16 text) {return text.split(utf16(","))}
noinline measure(utf16 text) {return text.len()}
noinline work(int i) {
    source=utf16(str(i)+",x")
    p=parts(source)
    q=parts(source)
    return measure(p[0])+measure(q[1])
}
n=read_int(stdin)
int64 total=0
for i in 1..n {total+=work(i)}
print(total)
""", f"{sum(len(str(j))+1 for j in range(1,loops+1))}\n".encode(), f"{loops}\n".encode()),
        "native-piece-span-call": Case("""
noinline measure(str text) {return text.len()}
noinline work(int i) {
    source=str(i)+",x"
    parts=source.split(",")
    return measure(parts[0])
}
n=read_int(stdin)
int64 total=0
for i in 1..n {total+=work(i)}
print(total)
""", f"{sum(len(str(j)) for j in range(1,loops+1))}\n".encode(), f"{loops}\n".encode()),
        "native-independent-piece-result": Case("""
noinline piece(int n) {
    source=str(n)+",x"
    parts=source.split(",")
    return copy(parts[0])
}
n=read_int(stdin)
int64 total=0
for i in 1..n {total+=piece(i).len()}
print(total)
""", f"{sum(len(str(j)) for j in range(1,loops+1))}\n".encode(), f"{loops}\n".encode()),
        "native-staged-text-view": Case("""
noinline work(int i) {
    first=str(i)+"x"
    saved=first
    return first.len()+saved[1:].len()
}
n=read_int(stdin)
int64 total=0
for i in 1..n {total+=work(i)}
print(total)
""", f"{sum(2*len(str(j))+1 for j in range(1,loops+1))}\n".encode(), f"{loops}\n".encode()),
        "native-multiple-self-join": Case("""
noinline work(int i) {
    text=str(i)+"x"
    saved=copy(text)
    text=text+text+":"+text
    return text.len()+saved.len()
}
n=read_int(stdin)
int64 total=0
for i in 1..n {total+=work(i)}
print(total)
""", f"{sum(4*(len(str(i))+1)+1 for i in range(1,loops+1))}\n".encode(), f"{loops}\n".encode()),
        "native-last-alias-self-extension": Case("""
noinline work(int i) {
    initial=str(i)
    text=initial
    saved=copy(text)
    text+=initial
    return saved.len()+text.len()
}
n=read_int(stdin)
int64 total=0
for i in 1..n {total+=work(i)}
print(total)
""", f"{sum(3*len(str(j)) for j in range(1,loops+1))}\n".encode(), f"{loops}\n".encode()),
        "native-staged-list-read-calls": Case("""
noinline measure(list(int) xs) { return xs.sum() }
noinline combine(list(int) xs,int other) { return xs.sum()+other }
noinline work(int i) {
    values=[i,i+1]
    return combine(values,measure(values))
}
n=read_int(stdin)
int64 total=0
for i in 1..n { total+=work(i) }
print(total)
""", f"{2*loops*(loops+1)+2*loops}\n".encode(), f"{loops}\n".encode()),
        "native-owned-copy-relay": Case("""
noinline edit(copy list(int) xs) { xs[0]+=1; return xs }
noinline relay(list(int) xs) { return edit(xs) }
noinline top(list(int) xs) { return relay(xs) }
noinline work(int i) {
    a=[i,i+1]
    b=top(a)
    return b.sum()+a.sum()
}
n=read_int(stdin)
int64 total=0
for i in 1..n { total+=work(i) }
print(total)
""", f"{2*loops*(loops+1)+3*loops}\n".encode(), f"{loops}\n".encode()),
        "native-managed-sibling-tail-generations": Case("""
struct Bad { str text; list(int) seen }
noinline str err(Bad | OutOfMemory) panic left(list(int) xs,str s,int n) {
    if n==0 { return err(Bad(s+"!",xs)) }
    xs[0]+=1
    become right(n-1,s+"",xs)
}
noinline str err(Bad | OutOfMemory) panic right(int n,str s,list(int) xs) {
    if n==0 { return s+"?" }
    xs[1]+=1
    become left(xs,s+"",n-1)
}
show(int n) heap(128) {
    match left([1,2],"s",n) {
        ok(v)=>print("ok",v)
        err(Bad b)=>print(b.text,b.seen)
        err(_)=>print("other")
    }
}
n=read_int(stdin)
show(2*n)
show(2*n+1)
""", f"s! [{loops+1}, {loops+2}]\nok s?\n".encode(), f"{loops}\n".encode()),
        "native-fixed-rest-borrowed-result": Case("""
noinline trim(int ...xs) { return xs[1:] }
noinline iteration(int i) {
    int a[3]=[i,i+1,i+2]
    return trim(0,...a,i+3).sum()
}
n=read_int(stdin)
int64 total=0
for i in 1..n { total+=iteration(i) }
print(total)
""", f"{2*loops*(loops+1)+6*loops}\n".encode(), f"{loops}\n".encode()),
        "native-mixed-rest-borrowed-owner": Case("""
noinline trim(int ...xs) { return xs[1:] }
noinline iteration(int i) {
    a=[i,i+1,i+2,i+3]
    b=trim(0,...a,i+4)
    return b.sum()+a[0]
}
n=read_int(stdin)
int64 total=0
for i in 1..n { total+=iteration(i) }
print(total)
""", f"{3*loops*(loops+1)+10*loops}\n".encode(), f"{loops}\n".encode()),
        "native-mixed-rest-snapshot-result": Case("""
noinline trim(int ...xs) { return xs[1:] }
noinline iteration(int i) {
    a=[i,i+1,i+2,i+3]
    v=a[1:3]
    a[1]=i+10
    b=trim(0,...v,i+4)
    return b.sum()+a[1]
}
n=read_int(stdin)
int64 total=0
for i in 1..n { total+=iteration(i) }
print(total)
""", f"{2*loops*(loops+1)+17*loops}\n".encode(), f"{loops}\n".encode()),
        "native-prefixed-rest-borrowed-result": Case("""
noinline trim(int lo,int hi,int ...xs) { return xs[lo:hi] }
noinline iteration(int i) { return trim(1,3,i,i+1,i+2,i+3).sum()+trim(0,0).len() }
n=read_int(stdin)
int64 total=0
for i in 1..n { total+=iteration(i) }
print(total)
""", f"{loops*(loops+1)+3*loops}\n".encode(), f"{loops}\n".encode()),
        "native-rest-borrowed-result": Case("""
noinline trim(int ...xs) { return xs[1:] }
noinline iteration(int i) { return trim(i,i+1,i+2).sum() }
n=read_int(stdin)
int64 total=0
for i in 1..n { total+=iteration(i) }
print(total)
""", f"{loops*(loops+1)+3*loops}\n".encode(), f"{loops}\n".encode()),
        "native-inline-expanded-borrowed-list": Case("""
inline total(list(int) xs) {
    answer=0
    for x in xs[:] { answer+=x }
    return answer
}
noinline outer(list(int) xs) {
    result=0
    peel(2) interleave(3) for x in xs { result+=x+total(xs) }
    return result
}
n=read_int(stdin)
int64 result=0
for i in 1..n { result+=outer([i,i+1,i+2,i+3,i+4,i+5]) }
print(result)
""", f"{21*loops*(loops+1)+105*loops}\n".encode(), f"{loops}\n".encode()),
        "native-copy-owner-followed-by-slices": Case("""
noinline consume(list(int) xs) { xs.append(99); return xs.len() }
noinline scan(list(int) xs) { return xs.sum() }
noinline iteration(int i) {
    values=[i+j for j in 1..4]
    return consume(copy(values))+scan(values[1:])+scan(values[-2:])
}
n=read_int(stdin)
int64 total=0
for i in 1..n { total+=iteration(i) }
print(total)
""", f"{5*loops*(loops+1)//2+21*loops}\n".encode(), f"{loops}\n".encode()),
        "native-mutating-slice-parameter": Case("""
noinline edit(list(int) xs,int n) {
    xs[0]=n
    xs.append(n+1)
    return xs
}
noinline iteration(int i) {
    a=[i,i+1,i+2,i+3]
    b=edit(a[1:3],i+4)
    return a[0]+b[0]+b[-1]+b.len()
}
n=read_int(stdin)
int64 total=0
for i in 1..n { total+=iteration(i) }
print(total)
""", f"{3*loops*(loops+1)//2+12*loops}\n".encode(), f"{loops}\n".encode()),
        "native-last-use-list-parameter": Case("""
noinline edit(list(int) xs,int n) {
    xs[0]=n
    xs.append(n+1)
    return xs
}
noinline iteration(int i) {
    a=[i,i+1,i+2]
    b=edit(a,i+3)
    return b[0]+b[-1]+b.len()
}
n=read_int(stdin)
int64 total=0
for i in 1..n { total+=iteration(i) }
print(total)
""", f"{loops*(loops+1)+11*loops}\n".encode(), f"{loops}\n".encode()),
        "native-explicit-copy-parameter": Case("""
noinline edit(copy list(int) xs,int n) {
    xs[0]=n
    xs.append(n+1)
    return xs
}
noinline iteration(int i) {
    a=[i,i+1,i+2]
    b=edit(a,i+3)
    return b[0]+b[-1]+b.len()+a[0]
}
n=read_int(stdin)
int64 total=0
for i in 1..n { total+=iteration(i) }
print(total)
""", f"{3*loops*(loops+1)//2+11*loops}\n".encode(), f"{loops}\n".encode()),
        "native-fixed-heap-returned-range": Case("""
noinline make(int n) heap(32, static) {
    int xs[4]=[n,n+1,n+2,n+3]
    return xs[1:]
}
n=read_int(stdin)
int64 total=0
for i in 1..n {
    xs=make(i)
    total+=xs[0]+xs.len()
}
print(total)
""", f"{loops*(loops+1)//2+4*loops}\n".encode(), f"{loops}\n".encode()),
        "native-rebound-parameter-subviews": Case("""
noinline trim(list(int) xs, int rounds) heap(0, static) {
    let original=xs
    for i in 0..rounds { xs=xs[1:] }
    return original.len(), xs.len(), xs[0]
}
n=read_int(stdin)
xs=[i for i in 1..n]
print(trim(xs,floordiv(n,2)))
""", f"({size}, {size-size//2-1}, {size//2+2})\n".encode(), f"{size}\n".encode()),
        "native-allocation-scope": Case("""
noinline region(int n) {
    apply (alloc = pool(1024)) {
        xs=[n,n+1,n+2]
        return sum(xs)
    }
}
n=read_int(stdin)
int64 total=0
for i in 0..n {total+=region(i)}
print(total)
""", f"{3*(loops+1)*(loops+2)//2}\n".encode(), f"{loops}\n".encode()),
        "native-linked-node-scope": Case("""
struct Node { int value; Node *? next; Node *? prev; links next <-> prev }
noinline visit(int n) heap(2KiB) {
    mut result = (int64)0
    for i in 0..n {
        apply (alloc = pool(512)) {
            let a = new Node{i}
            let b = new Node{i+1}
            a->next = b
            result += a->value+b->value
        }
    }
    return result
}
print(visit(read_int(stdin)))
""", f"{(loops+1)**2}\n".encode(), f"{loops}\n".encode()),
        "native-managed-node-scope": Case("""
struct Node { str label; Node *? next; Node *? prev; links next <-> prev }
noinline visit(int n) {
    nodes = arena()
    int64 total = 0
    for i in 1..n {
        p = new(nodes) Node{str(i)}
        total += (int64)p->label.len()
    }
    return total
}
print(visit(read_int(stdin)))
""", f"{sum(len(str(i)) for i in range(1, loops+1))}\n".encode(), f"{loops}\n".encode()),
        "native-dead-failure-duty": Case("""
linear(close,fail=rollback) struct Ticket { int id }
close(Ticket ticket) { _ = destruct ticket }
rollback(Ticket ticket) { _ = destruct ticket; panic("unexpected cleanup") }
noinline visit(int n) {
    t=Ticket(n)
    close(t)
    return n+1
}
n=read_int(stdin)
int64 total=0
for i in 1..n { total+=(int64)visit(i) }
print(total)
""", f"{loops*(loops+3)//2}\n".encode(), f"{loops}\n".encode()),
        "native-typed-task-outcome": Case("""
struct Bad { int code }
noinline worker(int n) {
    if n%2==0 {return err(Bad(n))}
    return n
}
int64 total=0
n=read_int(stdin)
apply(sched=Scheduler()) {
    for i in 1..n {
        a=spawn worker(i)
        match await a {ok(v)=>total+=(int64)v err(Bad b)=>total+=(int64)b.code}
    }
}
print(total)
""", f"{loops*(loops+1)//2}\n".encode(), f"{loops}\n".encode()),
        "native-owned-typed-task-outcome": Case("""
struct Bad { str message; int code }
noinline worker(int n) {
    if n%2==0 {return err(Bad(str(n),n))}
    return n
}
int64 total=0
n=read_int(stdin)
apply(sched=Scheduler()) {
    for i in 1..n {
        a=spawn worker(i)
        match await a {ok(v)=>total+=(int64)v err(Bad b)=>total+=(int64)b.code+(int64)b.message.len() err(_)=>total-=1}
    }
}
print(total)
""", f"{loops*(loops+1)//2+sum(len(str(j)) for j in range(2,loops+1,2))}\n".encode(),
             f"{loops}\n".encode(), reference_source="""
struct Bad { int code }
noinline worker(int n) {
    if n%2==0 {return err(Bad(n))}
    return n
}
int64 total=0
n=read_int(stdin)
apply(sched=Scheduler()) {
    for i in 1..n {
        a=spawn worker(i)
        match await a {ok(v)=>total+=(int64)v err(Bad b)=>total+=(int64)b.code+(int64)str(b.code).len() err(_)=>total-=1}
    }
}
print(total)
"""),
        "native-owned-list-outcome": Case("""
struct Bad { list(int) data; int code }
noinline worker(int n) {
    if n%2==0 {return err(Bad([n,n+1,n+2],n))}
    return n
}
int64 total=0
n=read_int(stdin)
apply(sched=Scheduler()) {
    for i in 1..n {
        a=spawn worker(i)
        match await a {ok(v)=>total+=(int64)v err(Bad b)=>total+=(int64)sum(b.data)+(int64)b.code err(_)=>total-=1}
    }
}
print(total)
""", f"{loops*(loops+1)//2+3*(loops//2)*(loops//2+2)}\n".encode(),
             f"{loops}\n".encode(), reference_source="""
struct Bad { int code }
noinline worker(int n) {
    if n%2==0 {return err(Bad(n))}
    return n
}
int64 total=0
n=read_int(stdin)
apply(sched=Scheduler()) {
    for i in 1..n {
        a=spawn worker(i)
        match await a {ok(v)=>total+=(int64)v err(Bad b)=>{data=[b.code,b.code+1,b.code+2];total+=(int64)sum(data)+(int64)b.code} err(_)=>total-=1}
    }
}
print(total)
"""),
        "native-owned-header-list-outcome": Case("""
struct Bad { list(str) names; int code }
noinline worker(int n) {
    if n%2==0 {return err(Bad([str(n),str(n+1)],n))}
    return n
}
int64 total=0
n=read_int(stdin)
apply(sched=Scheduler()) {
    for i in 1..n {
        a=spawn worker(i)
        match await a {ok(v)=>total+=(int64)v err(Bad b)=>total+=(int64)b.code+(int64)b.names[0].len()+(int64)b.names[1].len() err(_)=>total-=1}
    }
}
print(total)
""", f"{loops*(loops+1)//2+sum(len(str(j))+len(str(j+1)) for j in range(2,loops+1,2))}\n".encode(),
             f"{loops}\n".encode(), reference_source="""
struct Bad { int code }
noinline worker(int n) {
    if n%2==0 {return err(Bad(n))}
    return n
}
int64 total=0
n=read_int(stdin)
apply(sched=Scheduler()) {
    for i in 1..n {
        a=spawn worker(i)
        match await a {ok(v)=>total+=(int64)v err(Bad b)=>{names=[str(b.code),str(b.code+1)];total+=(int64)b.code+(int64)names[0].len()+(int64)names[1].len()} err(_)=>total-=1}
    }
}
print(total)
"""),
        "native-owned-nested-outcome": Case("""
struct Bad { list(list(int)) numbers; int code }
noinline worker(int n) {
    if n%2==0 {return err(Bad([[n,n+1],[n+2,n+3]],n))}
    return n
}
int64 total=0
n=read_int(stdin)
apply(sched=Scheduler()) {
    for i in 1..n {
        a=spawn worker(i)
        match await a {ok(v)=>total+=(int64)v err(Bad b)=>total+=(int64)sum(b.numbers[0])+(int64)sum(b.numbers[1])+(int64)b.code err(_)=>total-=1}
    }
}
print(total)
""", f"{loops*(loops+1)//2+4*(loops//2)**2+10*(loops//2)}\n".encode(),
             f"{loops}\n".encode(), reference_source="""
struct Bad { int code }
noinline worker(int n) {
    if n%2==0 {return err(Bad(n))}
    return n
}
int64 total=0
n=read_int(stdin)
apply(sched=Scheduler()) {
    for i in 1..n {
        a=spawn worker(i)
        match await a {ok(v)=>total+=(int64)v err(Bad b)=>{numbers=[[b.code,b.code+1],[b.code+2,b.code+3]];total+=(int64)sum(numbers[0])+(int64)sum(numbers[1])+(int64)b.code} err(_)=>total-=1}
    }
}
print(total)
"""),
        "native-static-typed-task-outcome": Case("""
struct Bad { str message; int code }
noinline worker(int n) {
    if n%2==0 {return err(Bad("failure",n))}
    return n
}
int64 total=0
n=read_int(stdin)
apply(sched=Scheduler()) {
    for i in 1..n {
        a=spawn worker(i)
        match await a {ok(v)=>total+=(int64)v err(Bad b)=>total+=(int64)b.code+(int64)b.message.len()}
    }
}
print(total)
""", f"{loops*(loops+1)//2+7*(loops//2)}\n".encode(), f"{loops}\n".encode(),
             reference_source="""
struct Bad { int code }
noinline worker(int n) {
    if n%2==0 {return err(Bad(n))}
    return n
}
int64 total=0
n=read_int(stdin)
apply(sched=Scheduler()) {
    for i in 1..n {
        a=spawn worker(i)
        match await a {ok(v)=>total+=(int64)v err(Bad b)=>total+=(int64)b.code+7}
    }
}
print(total)
"""),
        "native-typed-linear-cleanup": Case("""
linear(close,fail=rollback) struct Ticket {int id}
struct Cleanup {int code}
close(Ticket t) {_=destruct t}
rollback(Ticket t) {id=destruct t;panic(Cleanup(id))}
noinline visit(int n) {
    t=Ticket(n)
    if n%2==0 {return err("original")}
    close(t)
    return n
}
int64 total=0
n=read_int(stdin)
for i in 1..n {
    match visit(i) {ok(v)=>total+=(int64)v panic(Cleanup c)=>total+=(int64)c.code err(_)=>total-=1}
}
print(total)
""", f"{loops*(loops+1)//2}\n".encode(), f"{loops}\n".encode(), reference_source="""
linear(close,fail=rollback) struct Ticket {int id}
close(Ticket t) {_=destruct t}
rollback(Ticket t) {_=destruct t;panic("cleanup")}
noinline visit(int n) {
    t=Ticket(n)
    if n%2==0 {return err("original")}
    close(t)
    return n
}
int64 total=0
n=read_int(stdin)
for i in 1..n {
    match visit(i) {ok(v)=>total+=(int64)v panic(_)=>total+=(int64)i err(_)=>total-=1}
}
print(total)
"""),
        "native-cfg-snapshot-copy": Case(f"""
xs=[1,2,3,4]
int64 total=0
for i in 1..{loops} {{
    v=xs[1:]
    xs[1]=i
    total+=(int64)v[0]
}}
print(total,xs[1])
""", f"{2+loops*(loops-1)//2} {loops}\n".encode()),
        "native-cfg-snapshot-borrow": Case(f"""
xs=[1,2,3,4]
int64 total=0
for i in 1..{loops} {{
    v=xs[1:]
    total+=(int64)v[0]
    xs[1]=i
}}
print(total,xs[1])
""", f"{2+loops*(loops-1)//2} {loops}\n".encode()),
        "native-local-snapshot-copy": Case(f"""
noinline snapshot(int n) {{
    xs=[1,2,3]
    old=xs[:]
    xs[1]=n
    return (int64)old[1]+(int64)xs[1]
}}
int64 total=0
for i in 1..{loops} {{ total+=snapshot(i) }}
print(total)
""", f"{2*loops+loops*(loops+1)//2}\n".encode()),
        "native-local-snapshot-borrow": Case(f"""
noinline snapshot(int n) {{
    xs=[1,n,3]
    view=xs[1:]
    return (int64)view[0]+(int64)view[1]
}}
int64 total=0
for i in 1..{loops} {{ total+=snapshot(i) }}
print(total)
""", f"{3*loops+loops*(loops+1)//2}\n".encode()),
        "native-snapshot-copy": Case(f"""
noinline snapshot(int n) {{
    xs=[1,2,3]
    p=&xs[1]
    old=xs[:]
    *p=n
    return (int64)old[1]+(int64)*p
}}
int64 total=0
for i in 1..{loops} {{ total+=snapshot(i) }}
print(total)
""", f"{2*loops+loops*(loops+1)//2}\n".encode()),
        "native-snapshot-borrow": Case(f"""
noinline snapshot(int n) {{
    xs=[n,2,3]
    p=&xs[1]
    view=xs[1:]
    return (int64)view[0]+(int64)*p+(int64)xs[0]
}}
int64 total=0
for i in 1..{loops} {{ total+=snapshot(i) }}
print(total)
""", f"{4*loops+loops*(loops+1)//2}\n".encode()),
        "native-scalar-pointer": Case(f"""
noinline inc(int *p) {{ *p+=1; return *p }}
xs=[0,1,2,3]
p=&xs[2]
int64 total=0
for i in 1..{loops} {{ total+=(int64)inc(p) }}
print(*p,total,xs[2])
""", f"{loops+2} {2*loops+loops*(loops+1)//2} {loops+2}\n".encode()),
        "native-fixed-pointer": Case(f"""
noinline inc(int *p) {{ *p+=1; return *p }}
int xs[4]=[0,1,2,3]
p=&xs[2]
int64 total=0
for i in 1..{loops} {{ total+=(int64)inc(p) }}
print(*p,total,xs[2])
""", f"{loops+2} {2*loops+loops*(loops+1)//2} {loops+2}\n".encode()),
        **{f"native-row-snapshot-{layout}": Case(f"""
struct Row {{ int x; int y }}
noinline snapshot(int n) {{
    {layout} xs=[Row(1,2),Row(3,4),Row(5,6)]
    old=xs[1:]
    xs[1].x=n
    return (int64)old[0].x+(int64)xs[1].x
}}
int64 total=0
for i in 1..{loops} {{ total+=snapshot(i) }}
print(total)
""", f"{3*loops+loops*(loops+1)//2}\n".encode())
           for layout in ("aos", "soa", "aosoa(4)")},
        **{f"native-row-slice-last-use-{layout}": Case(f"""
struct Row {{ int x; int y }}
noinline view(int n) {{
    {layout} xs=[Row(1,2),Row(n,4),Row(5,6)]
    v=xs[1:]
    return (int64)v[0].x+(int64)v[1].y
}}
int64 total=0
for i in 1..{loops} {{ total+=view(i) }}
print(total)
""", f"{6*loops+loops*(loops+1)//2}\n".encode())
           for layout in ("aos","soa","aosoa(4)")},
        **{("native-row-slice-borrow" if layout == "aos" else f"native-row-slice-borrow-{layout}"): Case(f"""
struct Row {{ int x; int y }}
noinline view(int n) {{
    {layout} xs=[Row(1,2),Row(n,4),Row(5,6)]
    v=xs[1:]
    return (int64)v[0].x+(int64)v[1].y+(int64)xs[0].x
}}
int64 total=0
for i in 1..{loops} {{ total+=view(i) }}
print(total)
""", f"{7*loops+loops*(loops+1)//2}\n".encode())
           for layout in ("aos","soa","aosoa(4)")},
        "native-row-print-loan": Case(f"""
struct Row {{ int x; int y }}
noinline show(int n) {{
    soa xs=[Row(n,2),Row(3,4)]
    print(xs,xs[0])
}}
for i in 1..{max(1,size//4096)} {{ show(i) }}
""", "".join(f"[Row(x={i}, y=2), Row(x=3, y=4)] Row(x={i}, y=2)\n"
              for i in range(1,max(1,size//4096)+1)).encode()),
        "native-row-stable-sort": Case(f"""
struct Row {{ int key; int id }}
soa xs=[Row((i*5)%11,i) for i in 1..{max(2,size//256)}]
xs.sort(key = (p) {{ return p.key }})
int64 total=0
for i in 0..{max(2,size//256)-1} {{ total+=(int64)xs[i].id*(int64)(i+1) }}
print(total,xs.len())
""", f"{sum(row_id*(j+1) for j,row_id in enumerate(sorted(range(1,max(2,size//256)+1),key=lambda k:(k*5)%11)))} {max(2,size//256)}\n".encode()),
        **{f"native-row-mutation-{layout}": Case(f"""
struct Pair {{ int x; int y }}
noinline change(int n) {{
    {layout} xs=[Pair(1,2),Pair(3,4)]
    xs.insert(1,Pair(n,6))
    a=xs.remove(0)
    b=xs.pop()
    ys=copy(xs)
    ys.append(Pair(n+1,7))
    xs.extend(ys)
    return (int64)xs[0].x+(int64)xs[-1].x+(int64)a.x+(int64)b.x+(int64)ys.len()
}}
int64 total=0
for i in 1..{loops} {{ total+=change(i) }}
print(total)
""", f"{loops*(loops+1)+7*loops}\n".encode())
           for layout in ("aos", "soa", "aosoa(4)")},
        **{f"native-row-owner-{layout}": Case(f"""
struct Row {{ int x; int y; uint16 z }}
{layout} xs=[Row(0,1,0)]
for i in 1..{loops} {{ xs.append(Row(i,i*2,(uint16)(i & 65535))) }}
xs.reverse()
int64 total=0
for i in 0..{loops} {{ total+=(int64)xs[i].y }}
print(total,xs[0].x,xs.len())
""", f"{1+loops*(loops+1)} {loops} {loops+1}\n".encode())
           for layout in ("aos", "soa", "aosoa(4)")},
        **{f"native-row-pointer-{layout}": Case(f"""
struct Pair {{ int x; int y }}
noinline inc(int *p) {{ *p+=1; return *p }}
{layout} xs=[Pair(0,1),Pair(2,3)]
p=&xs[1].x
int64 total=0
for i in 1..{loops} {{ total+=(int64)inc(p) }}
print(*p,total,xs[1].x)
""", f"{loops+2} {2*loops+loops*(loops+1)//2} {loops+2}\n".encode())
           for layout in ("aos", "soa", "aosoa(4)")},
        **{f"native-record-pointer-{layout}": Case(f"""
struct Pair {{ int x; int y }}
struct Outer {{ int8 id; Pair pos; uint16 z }}
noinline adjust(Pair *p) {{p->x+=p->y; return p->x}}
{layout} xs=[Outer(1,Pair(2,3),4),Outer(2,Pair(5,2),3)]
p=&xs[1].pos
int64 total=0
for i in 1..{loops} {{ total+=(int64)adjust(p) }}
print(*p,total,xs[1].pos.x)
""", f"Pair(x={5+2*loops}, y=2) {5*loops+loops*(loops+1)} {5+2*loops}\n".encode())
           for layout in ("aos", "soa", "aosoa(4)")},
        "native-whole-row-pointer": Case(f"""
struct Pair {{ int x; int y }}
noinline adjust(Pair *p) {{p->x+=p->y; return p->x}}
aos xs=[Pair(2,3),Pair(5,2)]
p=&xs[1]
int64 total=0
for i in 1..{loops} {{ total+=(int64)adjust(p) }}
print(*p,total,xs[1].x)
""", f"Pair(x={5+2*loops}, y=2) {5*loops+loops*(loops+1)} {5+2*loops}\n".encode()),
        **{f"native-integer-table-{kind}": Case(f"""
{kind}(int,int64) d={kind}(int,int64)()
for i in 1..{loops} {{d[i]=(int64)i*2}}
int64 total=0
for i in 1..{loops} {{total+=d[i] ?? -1}}
print(total,d.len(),1 in d)
""",f"{loops*(loops+1)} {loops} true\n".encode())
           for kind in ("dict","FlatDict")},
        **{f"native-integer-set-{kind}": Case(f"""
{kind}(int) s={kind}(int)()
for i in 1..{loops} {{s.add(i)}}
int64 total=0
for i in 1..{loops} {{if i in s {{total+=(int64)i}}}}
print(total,s.len())
""", f"{loops*(loops+1)//2} {loops}\n".encode())
           for kind in ("set","FlatSet")},
        "native-table-copy-update": Case(f"""
dict(int,int64) a={{}}
dict(int,int64) b={{}}
for i in 1..{loops} {{a[i]=(int64)i}}
for i in {loops//2+1}..{loops+loops//2} {{b[i]=(int64)i*2}}
old=copy(a)
a.update(b)
int64 total=0
int64 before=0
for k,v in a.items() {{total+=v}}
for k,v in old.items() {{before+=v}}
print(total,before,a.len(),old.len())
""", f"{(loops+loops//2)*(loops+loops//2+1)-(loops//2)*(loops//2+1)//2} {loops*(loops+1)//2} {loops+loops//2} {loops}\n".encode()),
        "native-set-union": Case(f"""
set(int) a=set()
set(int) b=set()
for i in 1..{loops} {{a.add(i)}}
for i in {loops//2+1}..{loops+loops//2} {{b.add(i)}}
u=a.union(b)
int64 total=0
for k in u {{total+=(int64)k}}
print(u.len(),total,a.len(),b.len())
""", f"{loops+loops//2} {(loops+loops//2)*(loops+loops//2+1)//2} {loops} {loops}\n".encode()),
        "native-static-text-table": Case(f"""
dict(str,int64) d={{"alpha":0,"beta":0}}
for i in 1..{loops} {{d["alpha"]=(int64)i;d["beta"]=(int64)i*2}}
int64 total=0
for i in 1..{loops} {{total+=(d["alpha"] ?? 0)+(d["beta"] ?? 0)}}
print(total,d.len(),d["alpha"],d["beta"])
""", f"{3*loops*loops} 2 {loops} {2*loops}\n".encode()),
        "native-static-wide-table": Case(f"""
dict(utf16,int64) d={{utf16("hé😀"):0,utf16("βeta"):0}}
for i in 1..{loops} {{d[utf16("hé😀")]=(int64)i;d[utf16("βeta")]=(int64)i*2}}
int64 total=0
for i in 1..{loops} {{total+=(d[utf16("hé😀")] ?? 0)+(d[utf16("βeta")] ?? 0)}}
print(total,d.len(),d[utf16("hé😀")],d[utf16("βeta")])
""", f"{3*loops*loops} 2 {loops} {2*loops}\n".encode()),
        **{f"native-owned-text-table-{kind}": Case(f"""
dict({kind},int64) d={{}}
for i in 1..{loops} {{d[{key}]=(int64)i*2}}
int64 total=0
for i in 1..{loops} {{total+=d[{key}] ?? -1}}
print(total,d.len())
""", f"{loops*(loops+1)} {loops}\n".encode())
           for kind,key in (("str","str(i)"),("utf16","utf16(str(i))"))},
        **{f"native-static-text-item-table-{kind}": Case(f"""
dict(int,{kind}) d={{1:"one",2:"two"}}
for i in 1..{loops} {{d[1]="three";d[2]="four"}}
int64 total=0
for i in 1..{loops} {{total+=d[1].len()+d[2].len()}}
print(total,d.len(),d[1],d[2])
""", f"{9*loops} 2 three four\n".encode())
           for kind in ("str","utf16")},
        "native-static-item-collect": Case(f"""
d={{1:"alpha",2:"beta",3:"gamma"}}
int64 total=0
for i in 1..{loops} {{total+=d.values().join("|").len()}}
print(total,d.len())
""", f"{16*loops} 3\n".encode()),
        **{f"native-owned-text-item-table-{kind}": Case(f"""
dict(int,{kind}) d={{}}
for i in 1..{loops} {{d[i]={item}}}
int64 total=0
for i in 1..{loops} {{total+=d[i].len()}}
print(total,d.len())
""", f"{sum(len(str(i)) for i in range(1,loops+1))} {loops}\n".encode())
           for kind,item in (("str","str(i)"),("utf16","utf16(str(i))"))},
        "native-owned-item-pop": Case(f"""
dict(int,str) d={{}}
for i in 1..{loops} {{d[i]=str(i)}}
int64 total=0
for i in 1..{loops} {{value=d.pop(i);total+=value.len()}}
print(total,d.len())
""", f"{sum(len(str(i)) for i in range(1,loops+1))} 0\n".encode()),
        "native-static-table-copy": Case(f"""
d={{"alpha":1,"beta":2,"gamma":3}}
int64 total=0
for i in 1..{loops} {{
    e=copy(d)
    e["alpha"]=i
    total+=e["alpha"]??0
}}
print(total,d["alpha"])
""", f"{loops*(loops+1)//2} 1\n".encode()),
        "native-static-key-collect": Case(f"""
d={{"alpha":1,"beta":2,"gamma":3}}
int64 total=0
for i in 1..{loops} {{total+=d.keys().join("|").len()}}
print(total,d.len())
""", f"{16*loops} 3\n".encode()),
        "native-table-column-collect": Case(f"""
dict(int64,int64) d={{}}
for i in 1..{loops} {{d[(int64)i]=(int64)i*2}}
keys=d.keys()
vals=d.values()
print(keys.sum(),vals.sum(),d.len())
""",f"{loops*(loops+1)//2} {loops*(loops+1)} {loops}\n".encode()),
        "native-table-borrowed-call": Case(f"""
noinline lookup(dict(int,int64) d,int key) {{return d[key]??-1}}
dict(int,int64) d={{}}
for i in 1..{loops} {{d[i]=(int64)i*2}}
int64 total=0
for i in 1..{loops} {{total+=lookup(d,i)}}
print(total,d.len())
""",f"{loops*(loops+1)} {loops}\n".encode()),
        "native-table-forwarded-call": Case(f"""
noinline lookup(dict(int,int) d,int key) {{return d[key]??0}}
noinline forward(dict(int,int) d,int key) {{return lookup(d,key)+d.len()}}
d={{0:2,1:3,2:4,3:5}}
int64 total=0
for i in 1..{loops} {{total+=(int64)forward(d,i & 3)}}
print(total,d.len())
""",f"{sum(2+(i&3)+4 for i in range(1,loops+1))} 4\n".encode()),
        "native-table-owned-result-call": Case(f"""
noinline make(int n) {{d={{1:n,2:n+1}};return d}}
noinline forward(int n) {{return make(n)}}
int64 total=0
for i in 1..{loops} {{
    d=forward(i)
    d[2]=i*2
    total+=(int64)(d[1]??0)+(int64)(d[2]??0)
}}
print(total)
""",f"{3*loops*(loops+1)//2}\n".encode()),
        "native-table-copy-call": Case(f"""
noinline duplicate(dict(int,int) src,int value) {{d=copy(src);d[1]=value;return d}}
src={{1:2,2:3}}
int64 total=0
for i in 1..{loops} {{d=duplicate(src,i);total+=(int64)(d[1]??0)}}
print(total,src[1]??0)
""",f"{loops*(loops+1)//2} 2\n".encode()),
        "native-text-key-table-borrow-call": Case(f"""
noinline lookup(dict(str,int) d) {{return d["alpha"]??0}}
d={{"alpha":2,"beta":3}}
int64 total=0
for i in 1..{loops} {{total+=(int64)lookup(d)}}
print(total,d.len())
""",f"{2*loops} 2\n".encode()),
        "native-text-item-table-borrow-call": Case(f"""
noinline itemlen(dict(int,str) d,int key) {{return d[key].len()}}
dict(int,str) d={{}}
d[1]=str(read_int(stdin))
d[2]=str(read_int(stdin))
int64 total=0
for i in 1..{loops} {{total+=(int64)itemlen(d,(i&1)+1)}}
print(total,d.len())
""",f"{3*(loops//2)+5*((loops+1)//2)} 2\n".encode(),b"123\n12345\n"),
        "native-table-text-query-call": Case(f"""
noinline lookup(dict(str,int) d,str key) {{return d[key]??0}}
d={{"1":2,"2":3}}
int64 total=0
for i in 1..{loops} {{total+=(int64)lookup(d,str((i&1)+1))}}
print(total,d.len())
""",f"{2*(loops//2)+3*((loops+1)//2)} 2\n".encode()),
        "native-text-key-table-result-call": Case(f"""
noinline make(int n) {{dict(str,int) d={{}};d[str(n)]=n+1;return d}}
noinline forward(int n) {{return make(n)}}
int64 total=0
for i in 1..{loops} {{
    d=forward(i)
    total+=(int64)(d[str(i)]??0)
}}
print(total)
""",f"{loops*(loops+3)//2}\n".encode()),
        "native-text-item-table-result-call": Case(f"""
noinline make(int n) {{dict(int,str) d={{}};d[1]=str(n);return d}}
noinline forward(int n) {{return make(n)}}
int64 total=0
for i in 1..{loops} {{
    d=forward(i)
    total+=(int64)d[1].len()
}}
print(total)
""",f"{sum(len(str(i)) for i in range(1,loops+1))}\n".encode()),
        "native-table-static-alias": Case(f"""
dict(int,int64) d={{}}
for i in 1..{loops} {{d[i]=(int64)i*2}}
a=d
b=a
int64 total=0
for i in 1..{loops} {{total+=b[i] ?? -1}}
print(total,a.len(),d.len())
""",f"{loops*(loops+1)} {loops} {loops}\n".encode()),
        "native-typed-outcomes": Case(f"""
struct BadOffset {{ int offset }}
struct RetryLater {{ int delay }}
noinline int err(BadOffset | RetryLater) choose(int n) {{
    if (n & 3)==0 {{return err(BadOffset(n))}}
    if (n & 3)==1 {{return err(RetryLater(n))}}
    return n
}}
int64 total=0
for j in 1..{loops} {{
    v=match choose(j) {{
        ok(x) => x
        err(BadOffset e) => e.offset*2
        err(RetryLater e) => e.delay*3
    }}
    total += (int64)v
}}
print(total)
""", f"{typed_total}\n".encode(), reference_source=f"""
struct ManualResult {{ int tag; int payload }}
noinline ManualResult choose(int n) {{
    if (n & 3)==0 {{return ManualResult(1,n)}}
    if (n & 3)==1 {{return ManualResult(2,n)}}
    return ManualResult(0,n)
}}
int64 total=0
for j in 1..{loops} {{
    r=choose(j)
    v=r.payload*2 if r.tag==1 else r.payload*3 if r.tag==2 else r.payload
    total += (int64)v
}}
print(total)
"""),
        "native-owned-header-list": Case(f"""
list(str) xs=[]
for i in 1..{loops} {{ xs.append(str(i)) }}
print(xs.len())
print(xs.join(","))
""", f"{loops}\n{header_values}\n".encode()),
        "native-static-header-list": Case(f"""
list(str) xs=[]
for i in 1..{loops} {{ xs.append("abc") }}
print(xs.len())
print(xs.join(","))
""", (f"{loops}\n" + ",".join(["abc"]*loops) + "\n").encode()),
        "native-unique-text-edit": Case(f"""
text=read_line(stdin)
tainted int total=0
for i in 1..{loops} {{
    text[0]=(uint8)(65+(i&1))
    total+=text[0]
}}
print(total)
""",f"{65*loops+(loops+1)//2}\n".encode(),b"abc\n"),
        "native-unique-wide-edit": Case(f"""
text=utf16(read_line(stdin))
tainted int total=0
for i in 1..{loops} {{
    text[0]=(uint16)(65+(i&1))
    total+=text[0]
}}
print(total)
""",f"{65*loops+(loops+1)//2}\n".encode(),b"abc\n"),
        "native-flat-mixed-record-call": Case(f"""
dataclass Packet {{ int flag; tainted str text; list(int) xs }}
noinline measure(Packet p) {{return p.flag+p.text.len()+p.xs[1]}}
noinline relay(Packet p) {{return measure(p)}}
run() {{
    p=Packet(7,read_line(stdin),[2,3,5])
    tainted int64 total=0
    for i in 1..{loops} {{total+=relay(p)}}
    print(total,p.text,p.xs[0])
}}
run()
""",f"{13*loops} abc 2\n".encode(),b"abc\n"),
        "native-static-product-call": Case(f"""
dataclass Data {{ int flag; str_view raw; utf16 wide }}
noinline measure(Data p) {{return p.flag+p.raw.len()+p.wide.len()}}
noinline relay(Data p) {{return measure(p)}}
run() {{
    raw="xabc"
    p=Data(7,raw[1:],utf16("é𐐨"))
    int64 total=0
    for i in 1..{loops} {{total+=relay(p)}}
    print(total,raw)
}}
run()
""",f"{13*loops} xabc\n".encode(),reference_source=f"""
noinline measure(int flag,str_view raw,utf16 wide) {{return flag+raw.len()+wide.len()}}
noinline relay(int flag,str_view raw,utf16 wide) {{return measure(flag,raw,wide)}}
run() {{
    raw="xabc"
    v=raw[1:]
    wide=utf16("é𐐨")
    int64 total=0
    for i in 1..{loops} {{total+=relay(7,v,wide)}}
    print(total,raw)
}}
run()
"""),
        "native-flat-wide-view-record-call": Case(f"""
dataclass Data {{ tainted str_view raw; tainted utf16_view wide }}
dataclass Packet {{ int flag; Data data }}
noinline measure(Packet p) {{return p.flag+p.data.raw.len()+p.data.wide.len()+p.data.wide[0]}}
noinline relay(Packet p) {{return measure(p)}}
run() {{
    raw=read_line(stdin)
    wide=utf16(read_line(stdin))
    p=Packet(7,Data(raw[1:],wide[1:]))
    tainted int64 total=0
    for i in 1..{loops} {{total+=relay(p)}}
    print(total,raw,wide)
}}
run()
""",f"{110*loops} xabc yabc\n".encode(),b"xabc\nyabc\n"),
        "native-flat-packed-list-product-result": Case(f"""
dataclass Pair {{ int n; list(int) values }}
noinline make(int n) {{return Pair(n,[n,n+1,n+2])}}
noinline relay(int n) {{return make(n)}}
tainted int64 total=0
for i in 1..{loops} {{p=relay(i&1);total+=p.n+p.values.sum()}}
print(total)
""",f"{3*loops+4*((loops+1)//2)}\n".encode()),
        "native-flat-mixed-list-product-result": Case(f"""
dataclass Inner {{ list(int) values; str name }}
dataclass Outer {{ int n; Inner item; list(uint8) small; tainted str text }}
noinline make(int n,tainted str text) {{return Outer(n,Inner([n,n+1],"ok"),[(uint8)n,(uint8)9],copy(text))}}
noinline relay(int n,tainted str text) {{return make(n,text)}}
noinline measure(Outer p) {{return p.n+p.item.values.sum()+p.item.name.len()+p.small.len()+p.text.len()}}
run() {{
    text=read_line(stdin)
    tainted int64 total=0
    for i in 1..{loops} {{p=relay(i&1,text);total+=measure(p)}}
    print(total,text)
}}
run()
""",f"{8*loops+3*((loops+1)//2)} abc\n".encode(),b"abc\n"),
        "native-flat-owned-product-result": Case(f"""
dataclass Pair {{ int n; tainted str text }}
noinline make(int n,tainted str text) {{return Pair(n,copy(text))}}
noinline relay(int n,tainted str text) {{return make(n,text)}}
run() {{
    text=read_line(stdin)
    tainted int64 total=0
    for i in 1..{loops} {{p=relay(i&1,text);total+=p.n+p.text.len()}}
    print(total,text)
}}
run()
""",f"{3*loops+(loops+1)//2} abc\n".encode(),b"abc\n"),
        "native-flat-mixed-owned-product-result": Case(f"""
dataclass Label {{ int n; tainted str raw; utf16 static_text; tainted utf16 wide }}
noinline make(int n,tainted str text) {{return Label(n,copy(text),utf16("β"),utf16(text))}}
noinline relay(int n,tainted str text) {{return make(n,text)}}
run() {{
    text=read_line(stdin)
    tainted int64 total=0
    for i in 1..{loops} {{p=relay(i&1,text);total+=p.n+p.raw.len()+p.static_text.len()+p.wide.len()}}
    print(total,text)
}}
run()
""",f"{7*loops+(loops+1)//2} abc\n".encode(),b"abc\n"),
        "native-flat-static-product-result": Case(f"""
dataclass Pair {{ int n; str text }}
noinline make(int n) {{if n>0 {{return Pair(n,"abc")}};return Pair(n,"xy")}}
noinline relay(int n) {{return make(n)}}
tainted int64 total=0
for i in 1..{loops} {{p=relay(i&1);total+=p.n+p.text.len()}}
print(total)
""",f"{4*((loops+1)//2)+2*(loops//2)}\n".encode()),
        "native-flat-nested-static-product-result": Case(f"""
dataclass Inner {{ int n; str text }}
dataclass Label {{ Inner inside; utf16 wide; bool ok; double value }}
noinline make(int n) {{if n>0 {{return Label(Inner(n,"yes"),utf16("αβ"),true,2.5)}};return Label(Inner(n,"no"),utf16("Ω"),false,0.5)}}
noinline relay(int n) {{return make(n)}}
noinline measure(Label p) {{return p.inside.n+p.inside.text.len()+p.wide.len()}}
tainted int64 total=0
for i in 1..{loops} {{p=relay(i&1);total+=measure(p)}}
print(total)
""",f"{6*((loops+1)//2)+3*(loops//2)}\n".encode()),
        "native-multi-borrowed-view-result": Case(f"""
noinline choose(tainted str a,tainted str b,tainted bool left) {{if left {{return a[1:]}}; return b[1:]}}
a=read_line(stdin)
b=read_line(stdin)
tainted int64 total=0
for i in 1..{loops} {{v=choose(a,b,(i&1)==0);total+=v.len()+v[0]}}
print(total)
""",f"{100*(loops//2)+103*((loops+1)//2)}\n".encode(),b"xabc\nydef\n"),
        "native-multi-borrowed-wide-view-result": Case(f"""
noinline choose(tainted utf16 a,tainted utf16 b,tainted bool left) {{if left {{return a[1:]}}; return b[1:]}}
a=utf16(read_line(stdin))
b=utf16(read_line(stdin))
tainted int64 total=0
for i in 1..{loops} {{v=choose(a,b,(i&1)==0);total+=v.len()+v[0]}}
print(total)
""",f"{100*(loops//2)+103*((loops+1)//2)}\n".encode(),b"xabc\nydef\n"),
        "native-caller-piece-result-split": Case(f"""
noinline parts(tainted str text) {{return text[1:].split(",")}}
noinline relay(tainted str text) {{return parts(text)}}
text=read_line(stdin)
tainted int64 total=0
for i in 1..{loops} {{
    p=relay(text)
    total+=p.len()+p[0].len()+p[1].len()
}}
print(total)
""",f"{8*loops}\n".encode(),b"xabc,def\n"),
        "native-caller-piece-result-lines16": Case(f"""
noinline parts(tainted utf16 text) {{return text[1:].lines()}}
noinline relay(tainted utf16 text) {{return parts(text)}}
text=utf16(read_line(stdin))+utf16("\\ndef")
tainted int64 total=0
for i in 1..{loops} {{
    p=relay(text)
    total+=p.len()+p[0].len()+p[1].len()
}}
print(total)
""",f"{8*loops}\n".encode(),b"xabc\n"),
        "native-multi-caller-piece-result-split": Case(f"""
noinline choose(tainted str a,tainted str b,bool left) {{if left {{return a[1:].split(",")}};return b[1:].split(",")}}
noinline relay(tainted str a,tainted str b,bool left) {{return choose(a,b,left)}}
a=read_line(stdin)
b=read_line(stdin)
tainted int64 total=0
for i in 1..{loops} {{
    p=relay(a,b,(i&1)==0)
    total+=p.len()+p[0].len()+p[1].len()
}}
print(total)
""",f"{8*(loops//2)+5*((loops+1)//2)}\n".encode(),b"xabc,def\nyq,rs\n"),
        "native-multi-caller-piece-result-lines16": Case(f"""
noinline choose(tainted utf16 a,tainted utf16 b,bool left) {{if left {{return a[1:].lines()}};return b[1:].lines()}}
noinline relay(tainted utf16 a,tainted utf16 b,bool left) {{return choose(a,b,left)}}
a=utf16(read_line(stdin))+utf16("\\ndef")
b=utf16(read_line(stdin))+utf16("\\nrs")
tainted int64 total=0
for i in 1..{loops} {{
    p=relay(a,b,(i&1)==0)
    total+=p.len()+p[0].len()+p[1].len()
}}
print(total)
""",f"{8*(loops//2)+5*((loops+1)//2)}\n".encode(),b"xabc\nyq\n"),
        "native-parameter-piece-list": Case(f"""
noinline measure(tainted str text) {{
    p=text.split(",")
    return p.len()+p[0].len()+p[1].len()
}}
text=read_line(stdin)
tainted int64 total=0
for i in 1..{loops} {{total+=measure(text)}}
print(total,text)
""",f"{8*loops} abc,def\n".encode(),b"abc,def\n"),
        "native-parameter-wide-piece-list": Case(f"""
noinline measure(tainted utf16 text) {{
    p=text.lines()
    return p.len()+p[0].len()+p[1].len()
}}
text=utf16(read_line(stdin))+utf16("\\ndef")
view=text[1:]
tainted int64 total=0
for i in 1..{loops} {{total+=measure(view)}}
print(total,text)
""",f"{8*loops} xabc\ndef\n".encode(),b"xabc\n"),
        "native-static-piece-result-split": Case(f"""
noinline parts(int n) {{return "xabc,def"[n:].split(",")}}
noinline relay(int n) {{return parts(n)}}
int64 total=0
for i in 1..{loops} {{
    p=relay(1)
    total+=p.len()+p[0].len()+p[1].len()
}}
print(total)
""",f"{8*loops}\n".encode()),
        "native-static-piece-result-lines16": Case(f"""
noinline parts(int n) {{return utf16("xabc\\ndef\\n")[n:].lines()}}
noinline relay(int n) {{return parts(n)}}
int64 total=0
for i in 1..{loops} {{
    p=relay(1)
    total+=p.len()+p[0].len()+p[1].len()
}}
print(total)
""",f"{8*loops}\n".encode()),
        "native-borrowed-result-split": Case(f"""
noinline suffix(tainted str text,int n) {{return text[n:]}}
text=read_line(stdin)
tainted int total=0
for i in 1..{loops} {{
    parts=suffix(text,1).split(",")
    total+=parts.len()+parts[0].len()+parts[-1].len()
}}
print(total)
""",f"{8*loops}\n".encode(),b"xabc,def\n"),
        "native-borrowed-result-lines16": Case(f"""
noinline suffix(tainted utf16 text,int n) {{return text[n:]}}
text=utf16(read_line(stdin))
tainted int total=0
for i in 1..{loops} {{
    parts=suffix(text,1).lines()
    total+=parts.len()+parts[0].len()+parts[-1].len()
}}
print(total)
""",f"{5*loops}\n".encode(),"xA\u0085B\u2028C\n".encode()),
        "native-borrowed-view-result": Case(f"""
noinline suffix(tainted str text,int n) {{ return text[n:] }}
text=read_line(stdin)
tainted int64 total=0
for i in 1..{loops} {{
    view=suffix(text,i&1)
    total+=view.len()+view[0]
}}
print(total)
""",f"{103*loops}\n".encode(),b"abcdef\n"),
        "native-borrowed-wide-view-result": Case(f"""
noinline suffix(tainted utf16 text,int n) {{ return text[n:] }}
text=utf16(read_line(stdin))
tainted int64 total=0
for i in 1..{loops} {{
    view=suffix(text,i&1)
    total+=view.len()+view[0]
}}
print(total)
""",f"{103*loops}\n".encode(),b"abcdef\n"),
        "native-static-view-result": Case(f"""
noinline suffix(int n) {{ return "abcdef"[n:] }}
n=read_int(stdin)
tainted int64 total=0
for i in 1..{loops} {{
    view=suffix(n+(i&1))
    total+=view.len()+view[0]
}}
print(total)
""",f"{103*loops}\n".encode(),b"1\n"),
        "native-static-wide-view-result": Case(f"""
noinline suffix(int n) {{ return utf16("abcdef")[n:] }}
n=read_int(stdin)
tainted int64 total=0
for i in 1..{loops} {{
    view=suffix(n+(i&1))
    total+=view.len()+view[0]
}}
print(total)
""",f"{103*loops}\n".encode(),b"1\n"),
        "native-static-result-split": Case(f"""
noinline body(int n) {{ return "xa,b,cy"[n:-1] }}
n=read_int(stdin)
tainted int total=0
for i in 1..{loops} {{
    parts=body(n).split(",")
    total+=parts.len()+parts[0].len()+parts[-1].len()
}}
print(total)
""",f"{5*loops}\n".encode(),b"1\n"),
        "native-static-result-lines16": Case(f"""
noinline body(int n) {{ return utf16("xA\\u{{0085}}B\\u{{2028}}Cy")[n:-1] }}
n=read_int(stdin)
tainted int total=0
for i in 1..{loops} {{
    parts=body(n).lines()
    total+=parts.len()+parts[0].len()+parts[-1].len()
}}
print(total)
""",f"{5*loops}\n".encode(),b"1\n"),
        "native-cfg-view-loop": Case(f"""
n=read_int(stdin)
text=read_line(stdin)
view=text[1:-1]
tainted int total=0
for i in 1..n {{ total+=view.len()+view[0] }}
print(total)
""",f"{100*loops}\n".encode(),f"{loops}\nxabcy\n".encode()),
        "native-whole-piece-copy": Case(f"""
text=read_line(stdin)
parts=text.split(",")
tainted int total=0
for i in 1..{loops} {{
    saved=copy(parts[0])
    total+=saved.len()
}}
print(total)
""",f"{3*loops}\n".encode(),b"abc,def\n"),
        "native-whole-wide-piece-transcode": Case(f"""
text=utf16(read_line(stdin))
parts=text.lines()
tainted int total=0
for i in 1..{loops} {{
    owned=utf8(parts[0])
    total+=owned.len()
}}
print(total)
""",f"{2*loops}\n".encode(),"é\u0085β\n".encode()),
        "native-view-piece-copy": Case(f"""
text=read_line(stdin)
view=text[1:-1]
parts=view.split(",")
tainted int total=0
for i in 1..{loops} {{
    saved=copy(parts[0])
    total+=saved.len()
}}
print(total)
""",f"{3*loops}\n".encode(),b"xabc,defy\n"),
        "native-wide-view-piece-transcode": Case(f"""
text=utf16(read_line(stdin))
view=text[1:-1]
parts=view.lines()
tainted int total=0
for i in 1..{loops} {{
    owned=utf8(parts[0])
    total+=owned.len()
}}
print(total)
""",f"{2*loops}\n".encode(),"xé\u0085βy\n".encode()),
        "native-record-source-copy": Case(f"""
dataclass Payload {{ tainted str text }}
value=Payload(read_line(stdin))
tainted int total=0
for i in 1..{loops} {{
    owned=copy(value.text)
    total+=owned.len()
}}
print(total)
""",f"{4*loops}\n".encode(),b"abcd\n"),
        "native-borrowed-long-view-join": Case(f"""
text="abcdefghabcdefghabcdefghabcdefghabcdefghabcdefghabcdefghabcdefgh,abcdefghabcdefghabcdefghabcdefghabcdefghabcdefghabcdefghabcdefgh"
parts=text.split(",")
int total=0
for i in 1..{loops} {{
    joined=parts.join("/")
    total+=joined.len()
}}
print(total)
""",f"{129*loops}\n".encode()),
        "native-utf8-span-join-repeated": Case(f"""
text=utf8(read_line(stdin))
first=text[1:-1]
view=first[:-1]
parts=view.split("ab")
tainted int total=0
for i in 1..{loops} {{
    joined=parts.join("ab")
    total+=joined.len()
}}
print(total)
""",f"{8*loops}\n".encode(),"x😀abMabz\n".encode()),
        "native-utf8-validation-repeat": Case(f"""
tainted int total=0
for i in 1..{loops} {{
    text=utf8(read_line(stdin))
    total+=text.len()
}}
print(total)
""",f"{4*loops}\n".encode(),"abé\n".encode()*loops),
        "native-local-span-split": Case(f"""
text=read_line(stdin)
tainted int total=0
for i in 1..{loops} {{
    view=text[1:-1]
    parts=view.split(",")
    total+=parts.len()+parts[0].len()+parts[-1].len()
}}
print(total)
""",f"{5*loops}\n".encode(),b"xa,b,cy\n"),
        "native-local-span-lines16": Case(f"""
text=utf16(read_line(stdin))
tainted int total=0
for i in 1..{loops} {{
    view=text[1:-1]
    parts=view.lines()
    total+=parts.len()+parts[0].len()+parts[-1].len()
}}
print(total)
""",f"{5*loops}\n".encode(),"xA\u0085B\u2028Cy\n".encode()),
        "native-literal-span-split": Case(f"""
n=read_int(stdin)
text="xa,b,cy"
int total=0
for i in 1..{loops} {{
    view=text[n:-1]
    parts=view.split(",")
    total+=parts.len()+parts[0].len()+parts[-1].len()
}}
print(total)
""",f"{5*loops}\n".encode(),b"1\n"),
        "native-literal-span-lines16": Case(f"""
n=read_int(stdin)
text=utf16("xA\\u{{0085}}B\\u{{2028}}Cy")
int total=0
for i in 1..{loops} {{
    view=text[n:-1]
    parts=view.lines()
    total+=parts.len()+parts[0].len()+parts[-1].len()
}}
print(total)
""",f"{5*loops}\n".encode(),b"1\n"),
        "native-borrowed-input-split": Case(f"""
text=read_line(stdin,max={4*text_chunks})
parts=text.split(",")
alias=parts
print(parts.len(),alias[0],alias[-2])
""", f"{2*text_chunks+1} a b\n".encode(), b"a,b,"*text_chunks+b"\n"),
        "native-borrowed-input-join": Case(f"""
text=read_line(stdin,max={4*text_chunks})
parts=text.split(",")
result=parts.join("/")
print(result.len(),result[0],result[-1])
""", f"{4*text_chunks} 97 47\n".encode(), b"a,b,"*text_chunks+b"\n"),
        "native-borrowed-view-join-repeated": Case(f"""
text="a,b,c"
parts=text.split(",")
int total=0
for i in 1..{loops} {{
    joined=parts.join("/")
    total+=joined.len()
}}
print(total)
""",f"{5*loops}\n".encode()),
        "native-retained-view-join-repeated": Case(f"""
text=read_line(stdin)
view=text[1:-1]
parts=view.split(",")
tainted int total=0
for i in 1..{loops} {{
    joined=parts.join("/")
    total+=joined.len()
}}
print(total)
""",f"{5*loops}\n".encode(),b"xa,b,cy\n"),
        "native-borrowed-input-lines16": Case(f"""
text=utf16(read_line(stdin,max={6*text_chunks}))
parts=text.lines()
print(parts.len(),utf8(parts[0]),utf8(parts[-1]))
""", f"{2*text_chunks} a b\n".encode(), "a\u0085b\u0085".encode()*text_chunks+b"\n"),
        "unique-whole-text-calls": Case(f"""
noinline work(int n) {{
    text=str(n)
    joined=text+":"+text
    joined+=joined
    return joined.len()
}}
n=read_int(stdin)
int64 total=0
for i in 1..n {{ total+=work(i) }}
print(total)
""", f"{sum((4*(j+1)+2)*max(0,min(size,10**(j+1)-1)-10**j+1) for j in range(len(str(size))))}\n".encode(), f"{size}\n".encode()),
        "unique-scalar-alias-calls": Case("""
noinline work(int n) {
    xs=[n,2,3]
    ys=xs
    zs=ys
    return xs[0]+ys[1]+zs.sum()
}
n=read_int(stdin)
int64 total=0
for i in 1..n { total+=work(i) }
print(total)
""", f"{size*(size+8)}\n".encode(), f"{size}\n".encode()),
        "unique-scalar-mutation": Case("""
n=read_int(stdin)
list(int64) values=[]
for i in 1..n { values.append((int64)i) }
for i in 0..values.len()-1 { values[i]+=1 }
print(values.len(),values.sum())
""", f"{size} {size*(size+3)//2}\n".encode(), f"{size}\n".encode()),
        "native-view-list-iteration": Case("""
n=read_int(stdin)
text="12,34,"*n+"56"
parts=text.split(",")
int total=0
for part in parts { total+=int.parse(part) }
print(total)
""", f"{46*text_chunks+56}\n".encode(), f"{text_chunks}\n".encode()),
        "native-view-list-split": Case("""
n=read_int(stdin)
text="a,b,"*n
parts=text.split(",")
print(parts.len(),parts[0],parts[-2])
""", f"{2*text_chunks+1} a b\n".encode(), f"{text_chunks}\n".encode()),
        "native-view-list-join": Case("""
n=read_int(stdin)
text="a,b,"*n
parts=text.split(",")
result=parts.join("/")
print(result.len(),result[0],result[-1])
""", f"{4*text_chunks} 97 47\n".encode(), f"{text_chunks}\n".encode()),
        "native-view-list-lines": Case("""
n=read_int(stdin)
text=utf16("a\\nb\\n"*n)
parts=text.lines()
print(parts.len(),utf8(parts[0]),utf8(parts[-1]))
""", f"{2*text_chunks} a b\n".encode(), f"{text_chunks}\n".encode()),
        "builtin-failure-code-spans": Case(f"""
noinline divide(int n) {{ return 10%n }}
int64 total=0
for i in 1..{loops} {{
    match divide(0) {{ok(v)=>total+=v panic(e)=>total+=e.len()}}
}}
print(total)
""",f"{14*loops}\n".encode()),
        "owned-failure-headers": Case(f"""
noinline failure(int n) {{ if n>0 {{err("value="+str(n))}}; return n }}
int64 total=0
for i in 1..{loops} {{
    match failure(i) {{err(e)=>total+=e.len()}}
}}
print(total)
""", f"{6*loops+sum(loops-10**d+1 for d in range(len(str(loops))))}\n".encode()),
        "static-failure-headers": Case(f"""
noinline failure(int n) {{ if n<0 {{panic("reason")}}; return n }}
int64 total=0
for i in 1..{loops} {{
    match failure(-i) {{panic(e)=>total+=e.len()}}
}}
print(total)
""", f"{6*loops}\n".encode()),
        "static-argument-failure-headers": Case(f"""
noinline failure(str msg) {{ panic(msg) }}
int64 total=0
for i in 1..{loops} {{
    match failure("reason") {{panic(e)=>total+=e.len()}}
    match failure("retry") {{panic(e)=>total+=e.len()}}
}}
print(total)
""", f"{11*loops}\n".encode()),
        "static-rest-calls": Case(f"""
noinline choose(..kw opts) {{ return opts.value ?? 7 }}
noinline pair(...args) {{ return args.0+args.1 }}
int64 total=0
for i in 1..{size} {{
    total+=pair(i,choose(value=1))
    total+=choose()
}}
print(total)
""", f"{size*(size+1)//2+8*size}\n".encode()),
        "copy-scalar-call": Case(f"""
noinline plus(copy int x) {{ return x+1 }}
int64 total=0
for i in 1..{size} {{ total+=plus(i) }}
print(total)
""", f"{size*(size+3)//2}\n".encode()),
        "copy-plain-aggregate": Case(f"""
struct Sample {{ int a; int b; int c; int d; int e }}
noinline shift(copy Sample item,int n) {{
    item.a+=n
    return item.a+item.b+item.c+item.d+item.e
}}
row=Sample(1,2,3,4,5)
int64 total=0
for i in 1..{size} {{ total+=shift(row,i & 255) }}
print(total,row.a)
""", f"{15*size+(size//256)*32640+sum(range(1,size%256+1))} 1\n".encode()),
        "fixed-array-local-frames": Case(f"""
work(int n) {{
    int values[9] = [1,2,3,4,5,6,7,8,9]
    int64 total = 0
    for i in 1..n {{
        at = i & 7
        values[at] = i & 255
        total += values[at] + values[-1]
    }}
    return total
}}
print(work({size}))
""", f"{size * 9 + (size // 256) * 32640 + sum(range(1, size % 256 + 1))}\n".encode()),
        "fixed-array-inline-loop": Case(f"""
inline inspect(int values[5]) {{
    return values[0]+values.sum()+values.count(values[2])
}}
inline sample(int index) {{
    base=index & 255
    int values[5]=[base,base+1,base+2,base+3,base+4]
    return inspect(values)
}}
int64 total=0
for i in 1..{size} {{ total += sample(i) }}
print(total)
""", f"{6 * ((size // 256) * 32640 + (size % 256) * (size % 256 + 1) // 2) + 11 * size}\n".encode()),
        "fixed-array-readonly-loop-copy": Case(f"""
work(int n) {{
    mut int64 total=0
    for i in 1..n {{
        let int values[3]=[i & 255,2,3]
        let saved=values
        total += saved[0]+values.sum()
    }}
    return total
}}
print(work({size}))
""", f"{2 * ((size // 256) * 32640 + (size % 256) * (size % 256 + 1) // 2) + 5 * size}\n".encode()),
        "fixed-array-call-frames": Case(f"""
work(int x) {{
    int values[5] = [x,x+1,x+2,x+3,x+4]
    values[2] = x+1
    return values[0]+values[2]+values[4]
}}
int64 total=0
for i in 1..{loops} {{ total += work(i) }}
print(total)
""", f"{3 * loops * (loops + 1) // 2 + 5 * loops}\n".encode()),
        "fixed-array-reduction-frames": Case(f"""
work(int x) {{
    int values[5] = [x,x+1,x+2,x+3,x+4]
    return values.sum() + values.count(x)
}}
int64 total=0
for i in 1..{loops} {{ total += work(i) }}
print(total)
""", f"{5 * loops * (loops + 1) // 2 + 11 * loops}\n".encode()),
        "fixed-array-borrow-frames": Case(f"""
noinline inspect(int values[5]) {{ return values[0]+values.sum() }}
work(int x) {{
    int values[5] = [x,x+1,x+2,x+3,x+4]
    return inspect(values)
}}
int64 total=0
for i in 1..{loops} {{ total += work(i) }}
print(total)
""", f"{6 * loops * (loops + 1) // 2 + 10 * loops}\n".encode()),
        "fixed-array-borrow-search": Case(f"""
noinline inspect(int values[5]) {{ return values[0]+values.sum()+values.count(values[2]) }}
work(int x) {{
    int values[5] = [x,x+1,x+2,x+3,x+4]
    return inspect(values)
}}
int64 total=0
for i in 1..{loops} {{ total += work(i) }}
print(total)
""", f"{6 * loops * (loops + 1) // 2 + 11 * loops}\n".encode()),
        "fixed-array-compare-frames": Case(f"""
noinline before(int a[5], int b[5]) {{ return a != b }}
work(int x) {{
    int a[5] = [x,x+1,x+2,x+3,x+4]
    int b[5] = [x,x+1,x+2,x+3,x+5]
    return before(a,b)
}}
int total=0
for i in 1..{loops} {{ if work(i) {{ total++ }} }}
print(total)
""", f"{loops}\n".encode()),
        "task-scalar-packets": Case(f"""
noinline worker(int a,int b) {{return a+b}}
int64 total=0
apply (sched=Scheduler()) {{
    for i in 1..{loops} {{
        a=spawn worker(i,1)
        b=spawn worker(i,2)
        total+=await a+await b
    }}
}}
print(total)
""", f"{loops*(loops+1)+3*loops}\n".encode()),
        "task-scalar-threaded": Case(f"""
noinline worker(int a,int b) {{return a+b}}
int64 total=0
apply (sched=Scheduler(threads=3)) {{
    for i in 1..{max(1,loops//4)} {{
        a=spawn worker(i,1)
        b=spawn worker(i,2)
        total+=await a+await b
    }}
}}
print(total)
""", f"{max(1,loops//4)*(max(1,loops//4)+4)}\n".encode()),
        "task-mixed-packets": Case(f"""
noinline worker(int a,int b) {{return a+b}}
noinline label(str input) {{return input+"!"}}
int64 total=0
apply (sched=Scheduler()) {{
    for i in 1..{loops} {{
        text=spawn label("abc")
        a=spawn worker(i,1)
        b=spawn worker(i,2)
        total+=await a+(await text).len()+await b
    }}
}}
print(total)
""", f"{loops*(loops+1)+7*loops}\n".encode()),
        "task-reason-threaded": Case(f"""
noinline literal(int n) {{ if n<0 {{panic("static detail")}}; return n }}
noinline divide(int n,int d) {{return floordiv(n,d)}}
int64 total=0
apply (sched=Scheduler(threads=3)) {{
    for i in 1..{max(1,loops//4)} {{
        a=spawn literal(-1)
        b=spawn divide(i,0)
        match await a {{panic(e)=>total+=e.len()}}
        match await b {{panic(e)=>total+=e.len()}}
    }}
}}
print(total)
""", f"{(13+14)*max(1,loops//4)}\n".encode()),
        "task-reason-codes": Case(f"""
noinline divide(int n,int d) {{return floordiv(n,d)}}
noinline detail(int n) {{if n<0 {{panic("worker detail")}}; return n}}
int64 total=0
apply (sched=Scheduler()) {{
    for i in 1..{loops} {{
        a=spawn divide(i,0)
        b=spawn detail(-1)
        match await a {{panic(e)=>total+=e.len()}}
        match await b {{panic(e)=>total+=e.len()}}
    }}
}}
print(total)
""", f"{(14+13)*loops}\n".encode()),
        "task-void-packets": Case(f"""
noinline check(int n) {{ if n<0 {{panic("negative")}} }}
apply (sched=Scheduler()) {{
    for i in 1..{loops} {{
        a=spawn check(i)
        b=spawn check(i+1)
        await a
        await b
    }}
}}
print({loops})
""", f"{loops}\n".encode()),
        "task-managed-packets": Case(f"""
noinline worker(str input) {{return input}}
int64 total=0
apply (sched=Scheduler()) {{
    for i in 1..{loops} {{
        a=spawn worker("abc")
        b=spawn worker("defg")
        total+=(await a).len()+(await b).len()
    }}
}}
print(total)
""", f"{7*loops}\n".encode()),
        **{
            ("task-product-packets" if workers == 1 else "task-product-threaded"): Case(f"""
struct Pair {{ int a; float b }}
noinline work(Pair p,int d) {{ return p.a+d,p.b*2.0,true,d,9 }}
int64 total=0
apply (sched=Scheduler(threads={workers})) {{
    for i in 1..{loops} {{
        a=spawn work(Pair(i,1.5),2)
        b=spawn work(Pair(i*2,2.5),3)
        x,xf,ok,dx,nx=await a
        y,yf,ok2,dy,ny=await b
        assert ok && ok2
        total+=(int64)x+(int64)y+(int64)(xf+yf)+dx+dy+nx+ny
    }}
}}
print(total)
""", f"{3*loops*(loops+1)//2+36*loops}\n".encode())
            for workers in (1,3)
        },
        "quantity-scale-frames": Case(f"""
noinline floor_it(int64(ms) t) {{ return (int64)t.to(s,floor) }}
int64 total=0
for i in 1..{size} {{ total+=floor_it(i*1ms) }}
print(total)
""", f"{1000*(size//1000)*(size//1000-1)//2+(size//1000)*(size%1000+1)}\n".encode()),
        "quantity-parse-frames": Case(f"""
noinline parse(tainted str input) {{ return int(ms).parse(input) }}
line=read_line(stdin)
int64(ms) total=0ms
for i in 1..{size} {{ total += parse(line) }}
print(total)
""", f"{250*size}ms\n".encode(), b"+250ms\n"),
        "filter-fixed": Case(f"""
n = {size}
wrap int total = sum((wrap int)i * 1664525 + 1013904223 for i in 1..n if (i & 7) < 3)
print(total & 2147483647)
""", f"{checksum}\n".encode()),
        "filter-stdin": Case("""
n = int.parse(read_line(stdin))
wrap int total = sum((wrap int)i * 1664525 + 1013904223 for i in 1..n if (i & 7) < 3)
print(total & 2147483647)
""", f"{checksum}\n".encode(), f"{size}\n".encode()),
        "materialize-stdin": Case("""
n = int.parse(read_line(stdin))
values = list((wrap int)i * 1664525 + 1013904223 for i in 1..n if (i & 7) < 3)
print(values.sum() & 2147483647)
""", f"{checksum}\n".encode(), f"{size}\n".encode()),
        "typed-read-materialize": Case("""
n = read_int(stdin)
values = list((wrap int)i * 1664525 + 1013904223 for i in 1..n if (i & 7) < 3)
print(values.sum() & 2147483647)
""", f"{checksum}\n".encode(), f"{size}\n".encode()),
        "whole-line-parse": Case(f"""
consume() {{
    int64 total = 0
    for i in 1..{loops} {{ total += int.parse(read_line(stdin)) }}
    print(total)
}}
consume()
""", f"{12345 * loops}\n".encode(), b"12345\n" * loops),
        "whole-copy-parse": Case(f"""
consume() {{
    int64 total = 0
    for i in 1..{loops} {{
        first = read_line(stdin)
        saved = first
        total += int.parse(first)
        first = read_line(stdin)
        total += int.parse(saved) + int.parse(first)
    }}
    print(total)
}}
consume()
""", f"{24683 * loops}\n".encode(), b"12345\n-7\n" * loops),
        "static-text-select": Case(f"""
scan() heap(0) {{
    int64 total = 0
    for i in 1..{loops} {{
        text = "41"
        if (i & 1) == 0 {{ text = "7" }}
        saved = text
        text = "9"
        total += int.parse(saved) + text.len()
    }}
    print(total)
}}
scan()
""", f"{42 * (loops - loops // 2) + 8 * (loops // 2)}\n".encode()),
        "whole-text-compare": Case(f"""
consume() {{
    int64 total = 0
    for i in 1..{loops} {{
        a = read_line(stdin)
        b = read_line(stdin)
        if a < b {{ total += 1 }}
        if a != b {{ total += 2 }}
        if a <= b {{ total += 4 }}
        if a.startswith("a") {{ total += 8 }}
        if b.endswith("a") {{ total += 16 }}
    }}
    print(total)
}}
consume()
""", f"{31 * loops}\n".encode(), b"alpha\nbeta\n" * loops),
        "whole-byte-count": Case(f"""
scan(int n) {{
    text = read_line(stdin)
    tainted int64 total = 0
    for i in 1..n {{ total += text.count("a") }}
    print(total)
}}
scan({loops})
""", f"{64 * loops}\n".encode(), b"abc" * 64 + b"\n"),
        "whole-text-search": Case(f"""
scan(int n) {{
    text = read_line(stdin)
    first = read_line(stdin)
    second = read_line(stdin)
    tainted int64 total = 0
    for i in 1..n {{
        needle = first
        if i % 2 == 0 {{ needle = second }}
        total += text.count(needle) + (text.index(needle) ?? -1)
        if needle in text {{ total += 1 }}
    }}
    print(total)
}}
scan({loops})
""", f"{((loops + 1) // 2) * (('ababa' * 64).count('aba') + 1) - loops // 2}\n".encode(),
            b"ababa" * 64 + b"\naba\nababaabababaabababaabababaabababaX\n"),
        "native-text-repeat-frames": Case(f"""
noinline repeat_text(str text, int n) {{
    let triple=text*3
    mut grown=triple+"!"
    grown *= n
    return triple.len()+grown.len()
}}
int64 total=0
for i in 1..{loops} {{ total += repeat_text("abc",(i & 3)+1) }}
print(total)
""", f"{loops * 9 + 10 * ((loops // 4) * 10 + sum((i & 3) + 1 for i in range(1, loops % 4 + 1)))}\n".encode()),
        "native-move-repeat-frames": Case(f"""
noinline repeat_text(str text, int n) {{
    let source=text+"!"
    return source*n
}}
int64 total=0
for i in 1..{loops} {{ total += repeat_text("abc",i & 3).len() }}
print(total)
""", f"{4 * ((loops // 4) * 6 + sum(i & 3 for i in range(1, loops % 4 + 1)))}\n".encode()),
        "native-owned-repeat-frames": Case(f"""
noinline repeat_text(str text, int n) {{
    let source=text+"!"
    let repeated=source*n
    let doubled=repeated*n
    return source.len()+repeated.len()+doubled.len()
}}
int64 total=0
for i in 1..{loops} {{ total += repeat_text("abc",i & 3) }}
print(total)
""", f"{4 * (loops + (loops // 4) * 20 + sum((i & 3) + (i & 3)**2 for i in range(1, loops % 4 + 1)))}\n".encode()),
        "whole-text-growth": Case(f"""
consume() {{
    tainted int64 total = 0
    for i in 1..{loops} {{
        a = read_line(stdin)
        b = read_line(stdin)
        combined = a + b
        saved = copy(combined)
        combined += "!"
        combined += combined
        total += combined.len() + saved.len()
    }}
    print(total)
}}
consume()
""", f"{35 * loops}\n".encode(), b"sample\nvalue\n" * loops),
        "handled-integer": Case(f"""
consume() {{
    int64 total = 0
    for i in 1..{loops * 2} {{
        match read_int(stdin) {{
            ok(n) => total += n
            err(InvalidInteger _) => total += 1
        }}
    }}
    print(total)
}}
consume()
""", f"{43 * loops}\n".encode(), b"42\ninvalid\n" * loops),
        "scalar-list-loan-then-mutate": Case(f"""
noinline work(int n) {{
    mut xs=[n,2,3]
    let loan=xs
    let old=loan.sum()
    xs.append(4)
    xs[1]=9
    xs.append(5)
    return (int64)old+(int64)xs.sum()
}}
int64 total=0
for i in 1..{loops} {{ total+=work(i) }}
print(total)
""", f"{loops*(loops+1)+26*loops}\n".encode()),
        "owned-scalar-list": Case(f"""
scan(int n) {{
    xs = [i for i in 1..n]
    int64 total = 0
    for x in xs {{ total += x }}
    print(total, xs.len())
}}
scan({loops})
""", f"{loops * (loops + 1) // 2} {loops}\n".encode()),
        "slice-loop": Case(f"""
scan(list(int) values) {{
    int64 total = 0
    for i in 1..{loops} {{
        lo = i % 3
        part = values[lo:lo+4]
        total += part.len() + values[1:5].len()
    }}
    print(total)
}}
scan([1,2,3,4,5,6,7,8])
""", f"{8 * loops}\n".encode()),
        "contiguous-slices": Case(f"""
scan(int n) {{
    values = [i for i in 1..64]
    int64 total = 0
    for i in 1..n {{
        start = i % 8
        part = values[start:start+16]
        total += part.sum() + part.len()
    }}
    print(total)
}}
scan({loops})
""", f"{sum(152 + 16 * (i % 8) for i in range(1, loops + 1))}\n".encode()),
        "slice-output": Case(f"""
show(int n) {{
    values = [i % 1234 - 617 for i in 1..n]
    part = values[1:n-1]
    print(part)
}}
show({loops})
""", ("[" + ", ".join(str(i % 1234 - 617) for i in range(2, loops)) + "]\n").encode()),
        "contiguous-slice-mutation": Case(f"""
scan(int n) {{
    values = [i for i in 1..64]
    int64 total = 0
    for i in 1..n {{
        start = i % 8
        part = values[start:start+16]
        snapshot = copy(part)
        part[0] = 0
        part.append(5)
        total += part.sum() + snapshot.sum() + values[start]
    }}
    print(total)
}}
scan({loops})
""", f"{sum(2 * (136 + 16 * (i % 8)) + 5 for i in range(1, loops + 1))}\n".encode()),
        "nested-contiguous-slices": Case(f"""
scan(int n) {{
    values = [i for i in 1..64]
    int64 total = 0
    for i in 1..n {{
        start = i % 8
        part = values[start:start+12]
        inner = part[2:10]
        total += inner.sum() + inner.len()
    }}
    print(total)
}}
scan({loops})
""", f"{sum(sum(range(i % 8 + 3, i % 8 + 11)) + 8 for i in range(1, loops + 1))}\n".encode()),
        "contiguous-window-output": Case(f"""
show(int n) {{
    values = [i % 1234 - 617 for i in 1..n]
    part = values[1:]
    print(part)
}}
show({loops})
""", ("[" + ", ".join(str(i % 1234 - 617) for i in range(2, loops + 1)) + "]\n").encode()),
        "dynamic-slices": Case(f"""
scan(int n) {{
    values = [i for i in 1..64]
    int64 total = 0
    for i in 1..n {{
        start = i % 8
        step = 2 + i % 2
        part = values[start:start+16-step]
        inner = part[2:]
        total += inner.sum() + inner.len()
    }}
    print(total)
}}
scan({loops})
""", f"{sum(sum(range(i % 8 + 3, i % 8 + 17 - (2 + i % 2))) + 14 - (2 + i % 2) for i in range(1, loops + 1))}\n".encode()),
        "dynamic-slice-mutation": Case(f"""
scan(int n) {{
    values = [i for i in 1..64]
    int64 total = 0
    for i in 1..n {{
        start = i % 8
        step = 2 + i % 2
        part = values[start:start+16-step]
        snapshot = copy(part)
        part[0] = 0
        part.append(5)
        total += part.sum() + snapshot.sum() + values[start]
    }}
    print(total)
}}
scan({loops})
""", f"{sum(2 * sum(range(i % 8 + 1, i % 8 + 17 - (2 + i % 2))) + 5 for i in range(1, loops + 1))}\n".encode()),
        "scalar-list-compare": Case(f"""
scan(int n) {{
    values = [i % 7 for i in 1..64]
    other = [i % 7 for i in 1..64]
    int64 total = 0
    for i in 1..n {{
        start = i % 8
        step = 2 + i % 2
        a = values[start:start+16-step]
        b = other[start:start+16-step]
        c = other[start+1:start+17-step]
        if a == b {{ total += a.len() }}
        if a != c {{ total += 1 }}
    }}
    print(total)
}}
scan({loops})
""", f"{sum(len(a) + (a != c) for i in range(1, loops+1) for a,c in [([j%7 for j in range(i%8+1,i%8+17-(2+i%2))], [j%7 for j in range(i%8+2,i%8+18-(2+i%2))])])}\n".encode()),
        "native-borrowed-mixed-rest-slices": Case(f"""
noinline combine(int ...xs) {{ return (int64)xs.sum() }}
noinline measure(list(int) values,int seed) heap(0) {{
    return combine(seed,...values[:3],...values[-1:],...values[:0],seed+1)
}}
values=[1,2,3,4,5]
int64 total=0
for i in 1..{loops} {{ total+=measure(values,i) }}
print(total)
""", f"{loops*(loops+1)+12*loops}\n".encode()),
        "native-nested-bounded-list-format": Case(f"""
noinline measure(list(int) xs,int n) heap(0, static) {{
    a=f"{{n}}: {{xs[1:3]}}"
    return f"label: {{a}}!".len()
}}
xs=[1,2,3,4,5]
int64 total=0
for i in 1..{loops} {{ total+=measure(xs,i%10) }}
print(total)
""", f"{17*loops}\n".encode()),
        "native-bounded-list-format-arg": Case(f"""
noinline measure(list(int) xs,int start) {{
    return f"{{xs[start:3]}}".len()
}}
xs=[1,2,3,4,5]
int64 total=0
for i in 1..{loops} {{ total+=measure(xs,i%3) }}
print(total)
""", f"{9*loops-3*(3*(loops//3)+(loops%3)*(loops%3+1)//2)}\n".encode()),
        "native-fixed-scalar-list-format": Case(f"""
noinline measure(int n) {{
    int vals[4]=[n%5,n%5+1,n%5+2,n%5+3]
    return f"v={{vals}}".len()
}}
int64 total=0
for i in 1..{loops} {{ total+=measure(i) }}
print(total)
""", f"{14*loops}\n".encode()),
        "native-dead-scalar-range-move": Case(f"""
noinline take(int n) {{
    xs=[i+n for i in 0..64]
    return xs[2:]
}}
int64 total=0
for i in 1..{loops} {{
    xs=take(i)
    total+=(int64)xs[0]+xs[-1]+xs.len()
}}
print(total)
""", f"{loops*(loops+1)+129*loops}\n".encode()),
        "native-local-product-scalar-range": Case(f"""
dataclass Pair {{ list(int) a; list(int) b }}
noinline make(int n) {{
    xs=[n,n+1,n+2,n+3]
    prefix=xs[:2]
    xs[0]=99
    return Pair(xs,prefix)
}}
noinline relay(int n) {{return make(n)}}
int64 total=0
for i in 1..{loops} {{
    p=relay(i)
    total+=(int64)p.a[0]+p.a[-1]+p.b[0]+p.b[-1]
}}
print(total)
""", f"{3*loops*(loops+1)//2+103*loops}\n".encode()),
        "native-unrolled-unique-scalar-range": Case(f"""
noinline items(int n) {{
    xs=[i+n for i in 0..16]
    return xs[2:]
}}
noinline scan(int n) {{
    xs=items(n)
    int64 total=0
    unroll(4) for x in xs {{ total+=(int64)x }}
    return total
}}
int64 total=0
for i in 1..{loops} {{ total+=scan(i) }}
print(total)
""", f"{15*loops*(loops+1)//2+135*loops}\n".encode()),
        "native-multiorigin-borrowed-range": Case(f"""
noinline tail(list(int) a,list(int) b,bool flag) {{
    window=a[:]
    if flag {{ window=b[:] }}
    return window[1:]
}}
a=[i for i in 1..64]
b=[i+64 for i in 1..64]
int64 total=0
for i in 1..{loops} {{
    saved=tail(a,b,i%2==0)
    total+=(int64)saved[0]+saved[-1]+saved.len()
}}
print(total)
""", f"{129*loops+128*(loops//2)}\n".encode()),
        "native-fixed-scalar-sort": Case(f"""
noinline scan(int n) {{
    int values[9]=[n+4,n-1,n,n+3,n-2,n,n+10,n+2,n-3]
    values.sort()
    return (int64)values[0]+values[4]+values[-1]
}}
int64 total=0
for i in 1..{loops} {{ total+=scan(i) }}
print(total)
""", f"{3*loops*(loops+1)//2+7*loops}\n".encode()),
        "native-fixed-scalar-reverse": Case(f"""
noinline scan(int n) {{
    int values[17]=[n,n+1,n+2,n+3,n+4,n+5,n+6,n+7,n+8,n+9,n+10,n+11,n+12,n+13,n+14,n+15,n+16]
    values.reverse()
    return (int64)values[0]+values[8]+values[-1]
}}
int64 total=0
for i in 1..{loops} {{ total+=scan(i) }}
print(total)
""", f"{3*loops*(loops+1)//2+24*loops}\n".encode()),
        "native-dynamic-fixed-range-copy": Case(f"""
noinline scan(int n,int start) {{
    int values[12]=[n,n+1,n+2,n+3,n+4,n+5,n+6,n+7,n+8,n+9,n+10,n+11]
    int saved[8]=values[start:start+8]
    values[2]=99
    return (int64)saved.sum()+values[2]
}}
int64 total=0
for i in 1..{loops} {{ total+=scan(i,i%3) }}
print(total)
""", f"{4*loops*(loops+1)+8*(3*(loops//3)+(loops%3)*(loops%3+1)//2)+127*loops}\n".encode()),
        "native-fixed-scalar-range-copy": Case(f"""
noinline scan(int n) {{
    int values[8]=[n,n+1,n+2,n+3,n+4,n+5,n+6,n+7]
    int saved[4]=values[2:6]
    values[2]=99
    return (int64)saved.sum()+values[2]
}}
int64 total=0
for i in 1..{loops} {{ total+=scan(i) }}
print(total)
""", f"{2*loops*(loops+1)+113*loops}\n".encode()),
        "native-nested-borrowed-scalar-range": Case(f"""
noinline tail(list(int) values,int start) {{ return values[start:][1:] }}
values=[i for i in 1..64]
int64 total=0
for i in 1..{loops} {{
    saved=tail(values,i%8)
    total+=(int64)saved[0]+saved[-1]+saved.len()
}}
print(total)
""", f"{129*loops}\n".encode()),
        "native-borrowed-scalar-slice-mutation": Case(f"""
noinline edit(list(int) values,int seed) {{
    window=values[1:]
    window[0]=seed%16
    return (int64)values[1]+window[0]+window[-1]
}}
values=[i for i in 1..64]
int64 total=0
for i in 1..{loops} {{ total+=edit(values,i) }}
print(total,values[1])
""", f"{sum(66+i%16 for i in range(1,loops+1))} 2\n".encode()),
        "native-slice-of-unique-result": Case(f"""
noinline make(int n) {{ return [n,n+1,n+2,n+3] }}
noinline relay(int n) {{ return make(n) }}
noinline scan(int n) {{
    xs=relay(n)
    past=xs[1:]
    xs[1]=44
    return (int64)past[0]+past[-1]+xs[1]
}}
int64 total=0
for i in 1..{loops} {{ total+=scan(i) }}
print(total)
""", f"{loops*(loops+1)+48*loops}\n".encode()),
        "native-returned-borrowed-scalar-range": Case(f"""
noinline tail(list(int) xs,int start) {{ return xs[start:] }}
noinline relay(list(int) xs,int start) {{ return tail(xs,start) }}
values=[i for i in 1..64]
int64 total=0
for i in 1..{loops} {{
    saved=relay(values,i%8)
    saved[0]=i%16
    total+=(int64)saved[0]+saved[-1]+saved.len()
}}
print(total,values[0])
""", f"{sum(i%16+128-i%8 for i in range(1,loops+1))} 1\n".encode()),
        "native-scalar-alias-failure-diamond": Case(f"""
noinline inspect(list(int) values,int missing) {{
    return (int64)values.sum()+missing
}}
noinline scan(int seed) {{
    xs=[seed,seed+1,seed+2,seed+3]
    xs.extend(xs[:2])
    return inspect(xs, xs.index(-1) ?? 7)
}}
int64 total=0
for i in 1..{loops} {{ total+=scan(i) }}
print(total)
""", f"{3*loops*(loops+1)+14*loops}\n".encode()),
        "native-scalar-repeated-range-rebind": Case(f"""
scan(int n) {{
    xs=[i for i in 1..64]
    int64 total=0
    for i in 1..n {{
        xs.extend(xs[:2])
        xs=xs[2:]
        total+=(int64)xs[0]
    }}
    print(total,xs.len())
}}
scan({loops})
""", f"{(loops//32)*1024+(loops%32)*((loops%32)+2)} 64\n".encode()),
        "native-pinned-whole-text-call": Case("""
noinline join(str a,str b) {return a+b}
noinline relay(str a,str b) {return join(a,b)}
noinline work(int i) {
    temp0 int keep=i
    saved3 int other=i%7
    text=relay("alpha","beta")
    saved=copy(text)
    text+="!"
    return text.len()+saved.len()+keep+other
}
n=read_int(stdin)
int64 total=0
for i in 1..n {total+=work(i)}
print(total)
""", f"{sum(19+i+i%7 for i in range(1,loops+1))}\n".encode(), f"{loops}\n".encode()),
        "native-pinned-scalar-snapshot-growth": Case(f"""
scan(int n) {{
    values=[i for i in 1..64]
    past=values[:]
    temp0 int tally=0
    for i in 1..n {{
        values.append(i)
        if i%2==0 {{ tally+=1 }}
    }}
    print(values.len(),values[-1],past.sum(),tally)
}}
scan({loops})
""", f"{64+loops} {loops} 2080 {loops//2}\n".encode()),
        "native-pinned-scalar-snapshot-borrow": Case(f"""
scan(int n) {{
    values=[i for i in 1..64]
    ebx int keep=17
    int64 total=0
    for i in 1..n {{
        start=i%8
        window=values[start:start+16]
        total+=(int64)window.sum()
    }}
    print(total,keep)
}}
scan({loops})
""", f"{sum(136+16*(i%8) for i in range(1,loops+1))} 17\n".encode()),
        "native-inline-scalar-snapshot": Case(f"""
inline build(int n) {{ return [i for i in 1..n] }}
noinline scan(int n) {{
    xs=build(n)
    a=xs[1:]
    b=xs[:]
    a[0]=99
    b[-1]=77
    print(xs[1],a[0],a.len(),a[-1],b[-1],xs[-1])
}}
scan({max(3, loops)})
""", f"2 99 {max(3,loops)-1} {max(3,loops)} 77 {max(3,loops)}\n".encode()),
        "native-unrolled-scalar-snapshot": Case(f"""
scan(int n) {{
    xs=[i for i in 1..n]
    int64 total=0
    unroll(4) for item in xs[1:] {{ total+=(int64)item }}
    print(total,xs.len())
}}
scan({loops})
""", f"{loops*(loops+1)//2-1} {loops}\n".encode()),
        "native-scalar-self-range-move": Case(f"""
scan(int n) {{
    values=[i for i in 1..64]
    int64 total=0
    for i in 1..n {{
        values=values[:]
        total+=(int64)values[i%64]
    }}
    print(total)
}}
scan({loops})
""", f"{(loops//64)*2080 + (loops%64)*((loops%64)+3)//2}\n".encode()),
        "native-scalar-alias-range-rebind": Case(f"""
noinline scan(int seed) {{
    xs=[seed,seed+1,seed+2,seed+3]
    v=xs
    v=v[1:]
    v[0]=99
    return (int64)xs[0]+(int64)v.sum()
}}
int64 total=0
for i in 1..{loops} {{ total+=scan(i) }}
print(total)
""", f"{3*loops*(loops+1)//2 + 104*loops}\n".encode()),
        "scalar-list-extend-sort": Case(f"""
scan(int n) {{
    values = [64-i for i in 1..64]
    int64 total = 0
    for i in 1..n {{
        start = i % 8
        step = 2 + i % 2
        part = values[start:start+16-step]
        part.extend(part)
        part.sort()
        total += part[0] + part[-1] + part.len()
    }}
    print(total)
}}
scan({loops})
""", f"{sum(min(seq) + max(seq) + 2 * len(seq) for i in range(1, loops+1) for seq in [[64-j for j in range(i % 8 + 1, i % 8 + 17 - (2+i%2))]])}\n".encode()),
        "scalar-list-mutations": Case(f"""
scan(int n) {{
    values = [i for i in 1..64]
    int64 total = 0
    for i in 1..n {{
        start = i % 8
        step = 2 + i % 2
        part = values[start:start+16-step]
        part.insert(1, 99)
        removed = part.remove(-2)
        popped = part.pop()
        part.reverse()
        total += removed + popped + part.sum() + part[0] + values[start]
    }}
    print(total)
}}
scan({loops})
""", f"{sum(sum(seq) + 99 + seq[-3] + i % 8 + 1 for i in range(1, loops + 1) for seq in [[j for j in range(i % 8 + 1, i % 8 + 17 - (2 + i % 2))]])}\n".encode()),
        "scalar-list-extrema": Case(f"""
scan(int n) {{
    values = [i % 7 - 3 for i in 1..64]
    int64 total = 0
    for i in 1..n {{
        start = i % 8
        step = 2 + i % 2
        part = values[start:start+16-step]
        total += (part.min() ?? 0) + (part.max() ?? 0)
    }}
    print(total)
}}
scan({loops})
""", f"{sum(min(seq) + max(seq) for i in range(1, loops + 1) for seq in [[j % 7 - 3 for j in range(i % 8 + 1, i % 8 + 17 - (2 + i % 2))]])}\n".encode()),
        "scalar-list-search": Case(f"""
scan(int n) {{
    values = [i % 7 for i in 1..64]
    int64 total = 0
    for i in 1..n {{
        start = i % 8
        step = 2 + i % 2
        part = values[start:start+16-step]
        needle = i % 7
        total += part.count(needle) + (part.index(needle) ?? -1)
        if needle in part {{ total += 1 }}
    }}
    print(total)
}}
scan({loops})
""", f"{sum((seq.count(i % 7) + seq.index(i % 7) + 1 if i % 7 in seq else -1) for i in range(1, loops + 1) for seq in [[j % 7 for j in range(i % 8 + 1, i % 8 + 17 - (2 + i % 2))]])}\n".encode()),
        "typed-frame-input": Case(f"""
collect() stack(4096) {{
    int64 total = 0
    for i in 1..{loops} {{
        a = read_int(stdin)
        b = read_int(stdin)
        c = read_int(stdin)
        d = read_int(stdin)
        e = read_int(stdin)
        f = read_int(stdin)
        g = read_int(stdin)
        h = read_int(stdin)
        total += a+b+c+d+e+f+g+h
    }}
    print(total)
}}
collect()
""", f"{36 * loops}\n".encode(), b"1\n2\n3\n4\n5\n6\n7\n8\n" * loops),
        "filtered-sum": Case(f"""
scan() heap(0, static) {{
    wrap int total = sum((wrap int)n * 3 for n in 1..{size} if n % 2 == 0)
    print(total & 2147483647)
}}
scan()
""", f"{filtered}\n".encode()),
        "chain-quantifier": Case(f"""
scan() heap(0, static) {{
    total = sum((int64)v for n, v in ((n, n * 4) for n in 1..{size} if n % 2 == 0))
    found = some v in (n * 2 for n in 1..{size} if n % 2 == 0): v == {even * 4}
    print(total, found)
}}
scan()
""", f"{collection} {'true' if even else 'false'}\n".encode()),
        "bounded-loop": Case(f"""
scan() heap(0, static) {{
    int64 total = 0
    for x in (n * 3 for n in 1..{size} if n % 2 == 0) bound({max(1, even)}) {{
        total += x
    }}
    print(total)
}}
scan()
""", f"{3 * even_sum}\n".encode()),
        "materialized-list": Case(f"""
values = list(n * 4 for n in 1..{size} if n % 2 == 0)
print(values.len(), sum((int64)v for v in values))
""", f"{even} {collection}\n".encode()),
        "collection-comprehensions": Case(f"""
a = {{n for n in (x for x in 1..{loops})}}
b = {{n: n * 2 for n in (x for x in 1..{loops})}}
print(a.len(), b.len(), b[{loops}])
""", f"{loops} {loops} {loops * 2}\n".encode()),
        "stored-list-cursor": Case(f"""
noinline count(list(int) xs, int k) {{
    g = (x * k for x in xs if x > 0)
    wrap int64 total = 0
    for x in g {{ total += (wrap int64)x }}
    return total
}}
xs = [i for i in 1..{size}]
print(count(xs,2))
""", f"{size * (size + 1)}\n".encode()),
        "stored-cursor": Case(f"""
scan() heap(0, static) {{
    g = (n * 4 for n in 1..{size} if n % 2 == 0)
    int64 total = g.next() ?? 0
    for n in g {{ total += n }}
    print(total, g.next() ?? -1)
}}
scan()
""", f"{collection} -1\n".encode()),
        "owned-text-slice-result-frames": Case(f"""
noinline cut(str a, str b, int hi) {{
    text = a+b
    return copy(text[1:hi])
}}
noinline relay(str a, str b, int hi) {{ return cut(a,b,hi) }}
noinline measure(str text) {{ return text.len() }}
run(int n) {{
    wrap int total = 0
    for i in 1..{loops} {{ total += (wrap int)measure(relay("abc","def",n)) }}
    print(total & 2147483647)
}}
run(5)
""", f"{(4 * loops) & 0x7fffffff}\n".encode()),
        "native-unique-text-result-call": Case(f"""
noinline decorate(int n) {{return "value="+str(n)}}
noinline forward(int n) {{return decorate(n)}}
noinline length(str text) {{return text.len()}}
int64 total=0
for i in 1..{loops} {{total+=(int64)length(forward(i))}}
print(total)
""",f"{sum(6+len(str(i)) for i in range(1,loops+1))}\n".encode()),
        "native-text-generation-borrow": Case(f"""
noinline consume(int n) {{
    text=read_line(stdin)
    text += "abc"
    tainted wrap int total=0
    for i in 1..n {{
        first=text[1:4]
        second=first[1:]
        total+=(tainted wrap int)(second.count("b")+second.len())
    }}
    text += "!"
    print(total & 2147483647,text)
}}
consume({size})
""",f"{(3*size)&2147483647} xyabc!\n".encode(),b"xy\n"),
        "owned-text-slice-frames": Case(f"""
consume() {{
    text = read_line(stdin)
    tainted wrap int total = 0
    for i in 1..{size} {{
        first = text[1:4]
        second = first[1:3]
        total += (tainted wrap int)(second.count("c") + second.len())
    }}
    print(total & 2147483647, text)
}}
consume()
""", f"{(3 * size) & 0x7fffffff} abcabc\n".encode(), b"abcabc\n"),
        "native-wide-transcode-frames": Case(f"""
consume() {{
    text = read_line(stdin)
    tainted wrap int total = 0
    for i in 1..{loops} {{
        wide = utf16(text)
        copy = wide
        narrow = str(copy)
        total += (tainted wrap int)(wide.len() + narrow.len())
    }}
    print(total & 2147483647, text)
}}
consume()
""", f"{(11 * loops) & 0x7fffffff} hé𐐨\n".encode(), "hé𐐨\n".encode()),
        "native-replacement-frames": Case(f"""
noinline transform(tainted str text, str query, str replacement) {{
    return text.replace(query,replacement)
}}
consume() {{
    line = read_line(stdin)
    tainted wrap int total = 0
    for i in 1..{loops} {{
        changed = transform(line,"aba","xy")
        total += (tainted wrap int)(changed.len() + changed.count("xy"))
    }}
    print(total & 2147483647)
}}
consume()
""", f"{(6 * loops) & 0x7fffffff}\n".encode(), b"abaaba\n"),
        "native-wide-replacement-frames": Case(f"""
noinline transform(tainted utf16 text, tainted utf16 query, tainted utf16 replacement) {{
    return text.replace(query,replacement)
}}
consume() {{
    text = utf16(read_line(stdin))
    query = text[1:3]
    replacement = text[3:4]
    tainted wrap int total = 0
    for i in 1..{loops} {{
        changed = transform(text,query,replacement)
        total += (tainted wrap int)(changed.len() + changed.count(utf16("b")))
    }}
    print(total & 2147483647)
}}
consume()
""", f"{(7 * loops) & 0x7fffffff}\n".encode(), "a𐐨b𐐨\n".encode()),
        "native-trim-owner-epochs": Case("""
noinline visit(int n) {
    mut growable(utf8) text=utf8(" "+str(n)+" ")
    let saved=copy(text.strip())
    text+="!"
    return saved.len()+str(text).strip().len()
}
int64 total=0
n=read_int(stdin)
for i in 1..n {total+=(int64)visit(i)}
print(total)
""",f"{sum(2*len(str(i))+2 for i in range(1,loops+1))}\n".encode(),f"{loops}\n".encode()),
        "native-view-last-use-growth": Case("""
noinline visit(int n) {
    mut growable(str) text=str(n)+str(n+1)
    let view=text[:2]
    text+=view
    return text.len()
}
int64 total=0
n=read_int(stdin)
for i in 1..n {total+=(int64)visit(i)}
print(total)
""",f"{sum(len(str(i))+len(str(i+1))+2 for i in range(1,loops+1))}\n".encode(),f"{loops}\n".encode()),
        "native-branch-view-copy": Case("""
noinline join(str a,str b) {return a+b}
noinline visit(str a,str b,bool flag) {
    left=join(a,b)
    right=join(b,a)
    view=left[1:]
    if flag {view=right[2:]}
    return copy(view)
}
int64 total=0
n=read_int(stdin)
for i in 1..n {total+=(int64)visit(str(i),"abcdefgh",(i & 1)==1).len()}
print(total)
""",f"{sum(len(str(i))+8-1-(i & 1) for i in range(1,loops+1))}\n".encode(),f"{loops}\n".encode()),
        "native-branch-view-peak-left": Case(branch_view_peak_source, f"{2*size-1}\n".encode(), f"{size}\n0\n".encode()),
        "native-branch-view-peak-right": Case(branch_view_peak_source, f"{2*size-2}\n".encode(), f"{size}\n1\n".encode()),
        "native-trim-frames": Case(f"""
noinline clean(tainted str line) {{ return copy(utf16(line).strip()) }}
noinline measure(tainted utf16 text) {{ return text.strip(utf16("xy")).len() }}
consume() {{
    line = read_line(stdin)
    wide = utf16(line)
    tainted wrap int total = 0
    for i in 1..{loops} {{
        saved = clean(line)
        total += (tainted wrap int)(saved.len() + measure(wide.strip()))
    }}
    print(total & 2147483647)
}}
consume()
""", f"{(8 * loops) & 0x7fffffff}\n".encode(), " xé𐐨y　\n".encode()),
        "native-validation-frames": Case(f"""
noinline measure(tainted str text) {{
    valid = utf8(text)
    return valid.len() + valid.count(utf8("é"))
}}
consume() {{
    line = read_line(stdin)
    tainted wrap int total = 0
    for i in 1..{loops} {{ total += (tainted wrap int)measure(line) }}
    print(total & 2147483647)
}}
consume()
""", f"{(11 * loops) & 0x7fffffff}\n".encode(), "hé𐐨é\n".encode()),
        "native-length-only-pop-argument-snapshot": Case(f"""
noinline observe(list(int) values,int last) heap(0,static) {{
    return values.len()+values[-1]+last
}}
values=[10,20]
int64 total=0
for i in 1..{loops} {{
    values.append(i&3)
    total+=observe(values,values.pop())
}}
print(total,values)
""",f"{3*loops+2*((loops//4)*6+sum(i&3 for i in range(1,loops%4+1)))} [10, 20]\n".encode()),
        "native-resource-borrowed-register-result": Case(f"""
noinline score(list(int) values,str label,int index) heap(0,static) {{
    return values[index]+label.len()
}}
xs=[11,13,17,19]
int64 total=0
for i in 1..{loops} {{ total += score(xs,"abc",i&3) }}
print(total)
""",f"{(loops//4)*72+sum((11,13,17,19)[i&3]+3 for i in range(1,loops%4+1))}\n".encode()),
        "native-legacy-argument-register-result": Case(f"""
struct Bag {{ list(str) values; int n }}
noinline score(Bag item,int index) heap(0,static) {{
    return item.values.len()+item.n*(index&3)
}}
bag=Bag(["one","two"],7)
int64 total=0
for i in 1..{loops} {{ total += score(bag,i) }}
print(total)
""",f"{2*loops+7*((loops//4)*6+sum(i&3 for i in range(1,loops%4+1)))}\n".encode()),
        "reverse-iterator": Case(f"""
noinline scan(list(int) xs, int repeats) heap(0) {{
    int64 total = 0
    for i in 1..repeats {{
        for x in xs.reverse_iter() {{ total += x }}
    }}
    return total
}}
print(scan([1,2,3,4,5,6,7,8], {loops}))
""", f"{36 * loops}\n".encode(), None, f"""
noinline scan(list(int) xs, int repeats) heap(0) {{
    int64 total = 0
    for i in 1..repeats {{
        offset = xs.len()
        while offset > 0 {{
            offset -= 1
            total += xs[offset]
        }}
    }}
    return total
}}
print(scan([1,2,3,4,5,6,7,8], {loops}))
"""),
        "native-byte-reversal": Case(f"""
noinline reverse(str text) {{ return text.reversed() }}
consume() {{
    line = "abcabcxy"
    wrap int total = 0
    for i in 1..{loops} {{
        part = reverse(line)
        total += (wrap int)(part.len() + part.count("a"))
    }}
    print(total & 2147483647)
}}
consume()
""", f"{(10 * loops) & 0x7fffffff}\n".encode(), None, f"""
noinline reverse(str text) {{
    growable(str) result = ""
    for i in 1..text.len() {{
        start = text.len() - i
        result += text[start:start+1]
    }}
    return result
}}
consume() {{
    line = "abcabcxy"
    wrap int total = 0
    for i in 1..{loops} {{
        part = reverse(line)
        total += (wrap int)(part.len() + part.count("a"))
    }}
    print(total & 2147483647)
}}
consume()
"""),
        "native-text-index-frames": Case(f"""
noinline at(tainted str text, int i) {{ return text[i] }}
noinline wideat(tainted utf16 text, int i) {{ return text[i] }}
consume() {{
    line = read_line(stdin)
    wide = utf16(line)
    tainted wrap int total = 0
    for i in 1..{size} {{
        total += (tainted wrap int)at(line,1) + (tainted wrap int)wideat(wide,1)
    }}
    print(total & 2147483647)
}}
consume()
""", f"{(428 * size) & 0x7fffffff}\n".encode(), "hé𐐨\n".encode()),
        "native-text-cursor": Case(f"""
noinline bytesum(tainted str text) {{
    tainted wrap int total = 0
    for c in text {{ total += (tainted wrap int)c }}
    return total
}}
noinline widesum(tainted utf16 text) {{
    tainted wrap int total = 0
    for c in text {{ total += (tainted wrap int)c }}
    return total
}}
consume() {{
    line = read_line(stdin)
    wide = utf16(line)
    tainted wrap int total = 0
    for i in 1..{loops} {{
        total += bytesum(line) + widesum(wide)
    }}
    print(total & 2147483647)
}}
consume()
""", f"{((sum(b'abcdefghijklmnop') * 2) * loops) & 0x7fffffff}\n".encode(), b"abcdefghijklmnop\n"),
        "native-text-edit": Case(f"""
noinline edit(str a, str b, int repeats) {{
    mutable(str) text = a + b
    mutable(utf16) wide = utf16(text)
    for i in 1..repeats {{
        text[1] = 90
        wide[-1] = 89
        text[1] = 98
        wide[-1] = 99
    }}
    print(text)
    print(wide)
}}
edit("a","bc",{loops})
""", b"abc\nabc\n", None),
        "native-case-frames": Case(f"""
noinline title(tainted utf16 text) {{ return text.upper() }}
noinline fold(tainted utf8 text) {{ return text.lower() }}
consume() {{
    line = read_line(stdin)
    wide = utf16(line)
    narrow = utf8(wide)
    tainted wrap int total = 0
    for i in 1..{loops} {{
        total += (tainted wrap int)(title(wide).len() + fold(narrow).len())
    }}
    print(total & 2147483647)
}}
consume()
""", f"{(16 * loops) & 0x7fffffff}\n".encode(), "ΟΣß𐐨\n".encode()),
        "native-wide-predicate-frames": Case(f"""
noinline measure(tainted utf16 text, utf16 needle) {{
    tainted wrap int result = (tainted wrap int)text.count(needle)
    result += (tainted wrap int)(text.index(needle) ?? -1)
    if text.startswith(needle) {{ result += 1 }}
    if needle in text {{ result += 1 }}
    if text != needle {{ result += 1 }}
    return result
}}
consume() {{
    text = utf16(read_line(stdin))
    tainted wrap int total = 0
    for i in 1..{loops} {{ total += measure(text,utf16("é𐐨")) }}
    print(total & 2147483647)
}}
consume()
""", f"{(5 * loops) & 0x7fffffff}\n".encode(), "é𐐨é𐐨é\n".encode()),
        "native-wide-slice-frames": Case(f"""
noinline cut(tainted str line) {{
    return copy(utf16(line)[1:4])
}}
noinline measure(tainted utf16 text) {{
    return text.len() + text.count(utf16("𐐨"))
}}
consume() {{
    line = read_line(stdin)
    source = utf16(line)
    tainted wrap int total = 0
    for i in 1..{loops} {{
        saved = cut(line)
        total += (tainted wrap int)(measure(saved) + measure(source[1:4]))
    }}
    print(total & 2147483647)
}}
consume()
""", f"{(8 * loops) & 0x7fffffff}\n".encode(), "aé𐐨b\n".encode()),
        "native-wide-call-frames": Case(f"""
noinline widen(tainted str text) {{ return utf16(text) }}
noinline narrow(tainted utf16 text) {{ return str(text) }}
noinline length(tainted utf16 text) {{ return text.len() }}
consume() {{
    text = read_line(stdin)
    tainted wrap int total = 0
    for i in 1..{loops} {{
        wide = widen(text)
        total += (tainted wrap int)(length(wide) + narrow(wide).len())
    }}
    print(total & 2147483647, text)
}}
consume()
""", f"{(11 * loops) & 0x7fffffff} hé𐐨\n".encode(), "hé𐐨\n".encode()),
        "native-wide-join-frames": Case(f"""
consume() {{
    text = read_line(stdin)
    wide = utf16(text)
    tainted wrap int total = 0
    for i in 1..{loops} {{
        joined = wide + utf16("x") + wide
        total += (tainted wrap int)joined.len()
    }}
    print(total & 2147483647, text)
}}
consume()
""", f"{(9 * loops) & 0x7fffffff} hé𐐨\n".encode(), "hé𐐨\n".encode()),
        "native-fixed-interpolation-frames": Case(f"""
run(int n) heap(0) {{
    wrap int total = 0
    for i in 1..{size} {{
        label = f"#{{n}}"
        total += (wrap int)label.len()
    }}
    print(total & 2147483647)
}}
run(42)
""", f"{(3 * size) & 0x7fffffff}\n".encode()),
        "native-modular-power-frames": Case(f"""
noinline power(uint64 base, uint64 exponent, uint64 modulus) {{ return pow_mod(base,exponent,modulus) }}
uint64 total = 0
for i in 1..{loops} {{ total += power((uint64)((i & 1)+2),10,97) }}
print(total)
""", f"{pow(2,10,97)*(loops//2)+pow(3,10,97)*((loops+1)//2)}\n".encode()),
        "native-interpolation-frames": Case(f"""
noinline render(int n, str prefix) {{ return f"{{prefix}}={{n}}!" }}
run(int n) {{
    wrap int total = 0
    for i in 1..{loops} {{ total += (wrap int)render(n,"id").len() }}
    print(total & 2147483647)
}}
run(42)
""", f"{(6 * loops) & 0x7fffffff}\n".encode()),
        "scalar-format-header-frames": Case(f"""
noinline render(int n) {{ return str(n) }}
consume() {{
    wrap int total = 0
    for i in 1..{loops} {{ total += (wrap int)render(42).len() }}
    print(total & 2147483647)
}}
consume()
""", f"{(2 * loops) & 0x7fffffff}\n".encode()),
        "native-branch-subview-frames": Case(f"""
noinline join(utf8 a, utf8 b) {{ return a+b }}
noinline measure(utf8 a, utf8 b, int n) {{
    text = join(a,b)
    match text[:n] {{ err(_) => {{ return text.len() }} ok(value) => {{ return value.len()+text.len() }} }}
}}
int64 total = 0
for i in 1..{loops} {{ total += measure("hé","llo",(i & 1)+2) }}
print(total)
""", f"{(loops // 2)*15 + (loops % 2)*9}\n".encode()),
        "legacy-aggregate-scalar-sum": Case(f"""
struct Bag {{ list(int) xs; list(int) ys }}
noinline measure(Bag b) {{ return sum(b.xs)+sum(b.ys) }}
run() {{
    b=Bag([i for i in 1..32],[i for i in 1..16])
    int64 total=0
    for i in 1..{loops} {{ total+=measure(b) }}
    print(total)
}}
run()
""",f"{664*loops}\n".encode()),
        "legacy-aggregate-scalar-split": Case(f"""
struct Bag {{ list(int) xs; list(int) ys }}
noinline measure(Bag b) {{ return sum(b.xs,split 4)+sum(b.ys,split 7) }}
run() {{
    b=Bag([i for i in 1..32],[i for i in 1..16])
    int64 total=0
    for i in 1..{loops} {{ total+=measure(b) }}
    print(total)
}}
run()
""",f"{664*loops}\n".encode()),
        "legacy-aggregate-scalar-search": Case(f"""
struct Bag {{ list(int) xs; list(int) ys }}
noinline measure(Bag b,int n) {{
    a=(b.xs.index(n) ?? -1)+b.xs.count(n)
    c=(b.xs.min() ?? 0)+(b.xs.max() ?? 0)
    return a+c+(1 if n in b.xs else 0)+(1 if b.xs!=b.ys else 0)
}}
run() {{
    b=Bag([i for i in 1..32],[i for i in 1..16])
    int64 total=0
    for i in 1..{loops} {{ total+=measure(b,(i & 31)+1) }}
    print(total)
}}
run()
""",f"{35*loops+(loops//32)*528+sum((i&31)+1 for i in range(1,loops%32+1))}\n".encode()),
        "native-scalar-rest-pack": Case(f"""
noinline total(int ...xs) {{ return xs.sum() }}
noinline measure(int n) heap(0,static) {{ return total(n,n+1,n+2,n+3,n+4) }}
int64 result=0
for i in 1..{loops} {{ result+=measure(i & 63) }}
print(result)
""", f"{10*loops+5*((loops//64)*2016+sum(i&63 for i in range(1,loops%64+1)))}\n".encode()),
        "native-pointer-component-isolation": Case(f"""
noinline inc(int *p) {{ *p+=1; return *p }}
noinline dec(int *p) {{ *p-=1; return *p }}
noinline raw(int n) {{
    int xs[2]=[n,n+1]
    p=&xs[0]
    result=inc(p)
    return result+xs[1]
}}
noinline legacy(list(int) ys) {{
    p=&ys[0]
    return dec(p)
}}
ys=[10,20]
print(legacy(ys))
int64 result=0
for i in 1..{loops} {{ result+=raw(i & 63) }}
print(result)
""", f"9\n{2*loops+2*((loops//64)*2016+sum(i&63 for i in range(1,loops%64+1)))}\n".encode()),
        "native-mixed-scalar-rest-pack": Case(f"""
noinline total(int ...xs) {{ return xs.sum() }}
noinline measure(list(int) xs,int n) heap(0) {{
    return total(n,...xs[:4],n+1,...xs[-3:],...xs[:0])
}}
xs=[i for i in 1..16]
int64 result=0
for i in 1..{loops} {{ result+=measure(xs,i & 63) }}
print(result)
""", f"{56*loops+2*((loops//64)*2016+sum(i&63 for i in range(1,loops%64+1)))}\n".encode()),
        "native-static-header-index": Case(f"""
noinline measure(int n) {{
    xs = ["a","bb","ccc","dddd"]
    tainted wrap int total=0
    for i in 1..n {{ total+=(tainted wrap int)(xs[i & 3].len()) }}
    total+=(tainted wrap int)xs.len()
    return total & 2147483647
}}
print(measure({loops}))
""",f"{10*(loops//4)+sum((i&3)+1 for i in range(1,loops%4+1))+4}\n".encode()),
        "native-header-list-byte-sort": Case(f"""
noinline measure(int n) {{
    xs=["z","bb","a","eee","dd","ccc","ffffff"]
    tainted wrap int total=0
    for i in 1..n {{
        xs.sort()
        total+=(tainted wrap int)(xs[0].len())
        xs.reverse()
    }}
    return total & 2147483647
}}
print(measure({loops}))
""",f"{loops}\n".encode()),
        "native-header-list-wide-sort": Case(f"""
noinline measure(int n) {{
    list(utf16) xs=["Ā","ÿ","é","𐐨","abc","b","ĉ"]
    tainted wrap int total=0
    for i in 1..n {{
        xs.sort()
        total+=(tainted wrap int)(xs[0].len())
        xs.reverse()
    }}
    return total & 2147483647
}}
print(measure({loops}))
""",f"{3*loops}\n".encode()),
        "native-header-list-byte-search": Case(f"""
noinline measure(int n,str q) {{
    xs=["a","xx","bb","xx","z","c","d"]
    tainted wrap int total=0
    for i in 1..n {{
        total+=(tainted wrap int)(xs.count(q)+xs.index(q)+(1 if q in xs else 0))
    }}
    return total & 2147483647
}}
print(measure({loops},"xx"))
""",f"{4*loops}\n".encode()),
        "native-header-list-wide-search": Case(f"""
noinline measure(int n,utf16 q) {{
    list(utf16) xs=["é","𐐨","β","𐐨","z","ĉ","δ"]
    tainted wrap int total=0
    for i in 1..n {{
        total+=(tainted wrap int)(xs.count(q)+xs.index(q)+(1 if q in xs else 0))
    }}
    return total & 2147483647
}}
print(measure({loops},utf16("𐐨")))
""",f"{4*loops}\n".encode()),
        "native-thread-unique-text-results": Case(f"""
noinline worker(int n) {{return "x"*n}}
int64 total=0
for i in 1..{min(64,loops)} {{
    t=thread.start(worker,40000+i)
    text=join(t)
    total+=text.len()
}}
print(total)
""", f"{sum(40000+i for i in range(1,min(64,loops)+1))}\n".encode()),
        "native-thread-task-unique-text-results": Case(f"""
noinline worker(int n) {{return "value"+str(n)}}
int64 total=0
apply (sched=Scheduler(threads=3)) {{
    for i in 1..{min(64,loops)} {{
        a=spawn worker(i)
        b=thread.start(worker,i+1)
        x=await a
        y=join(b)
        total+=(int64)x.len()+y.len()
    }}
}}
print(total)
""", f"{sum(10+len(str(i))+len(str(i+1)) for i in range(1,min(64,loops)+1))}\n".encode()),
        "native-thread-static-text-results": Case(f"""
noinline identity(str s) {{return s}}
noinline measure(str s) {{return s.len()}}
int64 total=0
apply (sched=Scheduler(threads=3)) {{
    for i in 1..{min(64,loops)} {{
        a=spawn identity("alpha")
        b=thread.start(identity,"beta")
        x=await a
        y=join(b)
        c=thread.start(measure,x)
        total+=(int64)join(c)+y.len()+identity("gamma").len()
    }}
}}
print(total)
""", f"{14*min(64,loops)}\n".encode()),
        "task-mixed-unique-text-results": Case(f"""
noinline owned(int n) {{return "value"+str(n)}}
noinline scalar(int n) {{return n+1}}
int64 total=0
apply (sched=Scheduler()) {{
    for i in 1..{loops} {{
        a=spawn owned(i)
        b=spawn scalar(i)
        x=await a
        total+=(int64)x.len()+await b
    }}
}}
print(total)
""", f"{sum(6+len(str(i))+i for i in range(1,loops+1))}\n".encode()),
        "task-unique-text-results": Case(f"""
noinline worker(int n) {{return "value"+str(n)}}
int64 total=0
apply (sched=Scheduler()) {{
    for i in 1..{loops} {{
        a=spawn worker(i)
        b=spawn worker(i+1)
        x=await a
        y=await b
        total+=(int64)x.len()+y.len()
    }}
}}
print(total)
""", f"{sum(10+len(str(i))+len(str(i+1)) for i in range(1,loops+1))}\n".encode()),
        "task-static-text-arguments": Case(f"""
noinline worker(str s,int n) {{return s.len()+n}}
int64 total=0
apply (sched=Scheduler()) {{
    for i in 1..{loops} {{
        a=spawn worker("alpha",i)
        b=spawn worker("beta",i)
        total+=(int64)(await a)+await b
    }}
}}
print(total)
""", f"{loops*(loops+1)+9*loops}\n".encode()),
        "native-thread-static-text-arguments": Case(f"""
noinline worker(str s,int n) {{return s.len()+n}}
int64 total=0
apply (sched=Scheduler(threads=3)) {{
    for i in 1..{min(64,loops)} {{
        a=spawn worker("alpha",i)
        b=thread.start(worker,"beta",i)
        total+=(int64)(await a)+join(b)+worker("gamma",i)
    }}
}}
print(total)
""", f"{sum(3*i+14 for i in range(1,min(64,loops)+1))}\n".encode()),
        "native-direct-worker-packets": Case(f"""
noinline worker(int n) {{return n*n}}
int64 total=0
apply (sched=Scheduler(threads=3)) {{
    for i in 1..{min(64,loops)} {{
        a=spawn worker(i)
        b=thread.start(worker,i+1)
        total+=(int64)worker(i+2)+await a+join(b)
    }}
}}
print(total)
""", f"{sum(i*i+(i+1)**2+(i+2)**2 for i in range(1,min(64,loops)+1))}\n".encode()),
        "native-shared-worker-packets": Case(f"""
struct Pair {{ int a; int b }}
noinline worker(Pair p,int n) {{ return p.a+n,p.b+n }}
int64 total=0
apply (sched=Scheduler(threads=3)) {{
    for i in 1..{min(64,loops)} {{
        a=spawn worker(Pair(1,2),i)
        b=thread.start(worker,Pair(3,4),i)
        x,y=await a
        z,w=join(b)
        total+=(int64)x+y+z+w
    }}
}}
print(total)
""", f"{sum(10+4*i for i in range(1,min(64,loops)+1))}\n".encode()),
        "native-thread-options": Case(f"""
noinline worker(int n) {{return n*n}}
int64 total=0
for i in 1..{min(64,loops)} {{
    name="worker-"+str(i)
    handle=thread.start(worker,i,name=name[0:7],stack=128KiB)
    total+=join(handle)
}}
print(total)
""", f"{sum(i*i for i in range(1,min(64,loops)+1))}\n".encode()),
        "native-thread-products": Case(f"""
struct Packet {{ int a; int b; int c; int d; int e; int f; int g; int h }}
noinline worker(Packet p, int n) {{ return p.a+n,p.b+n,p.c+n,p.d+n,p.e+n,p.f+n,p.g+n,p.h+n }}
int64 total=0
for i in 1..{min(64,loops)} {{
    handle=thread.start(worker,Packet(1,2,3,4,5,6,7,8),i)
    a,b,c,d,e,f,g,h=join(handle)
    total+=(int64)a+b+c+d+e+f+g+h
}}
print(total)
""", f"{sum(36+8*i for i in range(1,min(64,loops)+1))}\n".encode()),
        "native-thread-mixed-products": Case(f"""
struct Pair {{ int a; int b }}
noinline worker(Pair p,int n) {{ return p.a+n,p.b+n }}
noinline managed(str s) {{ return s+"!" }}
int64 total=0
for i in 1..{min(64,loops)} {{
    a=thread.start(worker,Pair(1,2),i)
    b=thread.start(managed,"x")
    x,y=join(a)
    total+=(int64)x+y+join(b).len()
}}
print(total)
""", f"{sum(5+2*i for i in range(1,min(64,loops)+1))}\n".encode()),
        "native-thread-rest-mixed-span": Case(f"""
noinline worker(int ...xs) {{return xs.sum()}}
int64 total=0
for i in 1..{min(64,loops)} {{
    a=[i,i+1,i+2]
    t=thread.start(worker,i,...a[:2],i+3)
    a[0]=i+10
    total+=join(t)+a[0]
}}
print(total)
""", f"{sum(5*i+14 for i in range(1,min(64,loops)+1))}\n".encode()),
        "native-thread-rest-caller-borrow": Case(f"""
noinline worker(int ...xs) {{return xs.sum()}}
noinline read_list(list(int) ys) {{
    int64 total=0
    for i in 1..{min(64,loops)} {{
        t=thread.start(worker,i,...ys[:2],i+3)
        total+=join(t)
    }}
    return total
}}
a=[7,8,9]
print(read_list(a),a[0])
""", f"{sum(2*i+18 for i in range(1,min(64,loops)+1))} 7\n".encode()),
        "native-thread-direct-slice-span": Case(f"""
noinline worker(list(int) xs,int j) {{return 10*xs[j]+xs.len()}}
int64 total=0
for i in 1..{min(64,loops)} {{
    a=[i,i+1,i+2,i+3]
    t=thread.start(worker,a[:],2,stack=64KiB)
    a[2]=99
    total+=join(t)+a[2]
}}
print(total)
""", f"{sum(10*i+123 for i in range(1,min(64,loops)+1))}\n".encode()),
        "native-thread-fixed-slice-span": Case(f"""
noinline worker(list(int) xs,int j) {{return 10*xs[j]+xs.len()}}
int64 total=0
for i in 1..{min(64,loops)} {{
    int a[4]=[i,i+1,i+2,i+3]
    t=thread.start(worker,a[:],2,stack=64KiB)
    a[2]=99
    total+=join(t)+a[2]
}}
print(total)
""", f"{sum(10*i+123 for i in range(1,min(64,loops)+1))}\n".encode()),
        "native-parallel-scalar-captures": Case(f"""
noinline work(int n,int factor,int offset) {{
    int64 total=10
    par for det(grain=16) i in 1..n reduce(+) {{total+=(int64)i*factor+offset}}
    return total
}}
print(work({size},3,5))
""",f"{10+3*size*(size+1)//2+5*size}\n".encode()),
        "native-parallel-read-span-reduction": Case(f"""
noinline reduce_pair(list(int) a,list(int) b,int factor) {{
    int64 total=7
    par for det(grain=64) i in 0..a.len()-1 reduce(+) {{total+=((int64)a[i]+b[i])*factor}}
    return total
}}
a=[i%17 for i in 1..{size}]
b=[i%11 for i in 1..{size}]
print(reduce_pair(a,b,3))
""",f"{7+3*((size//17)*136+sum(range(1,size%17+1))+(size//11)*55+sum(range(1,size%11+1)))}\n".encode()),
        "parallel-array-captures": Case(f"""
list(int) xs=[0 for i in 0..{size+4095}]
par for i in 0..{size+4095} {{xs[i]=i}}
print(xs[0],xs[-1])
""",f"0 {size+4095}\n".encode()),
        "native-parallel-fixed-output": Case(f"""
int xs[{4096+min(size,65536)}]
par for i in 0..{4095+min(size,65536)} {{xs[i]=i%17}}
print(xs[0],xs[-1],xs.sum())
""",f"0 {(4095+min(size,65536))%17} {((4096+min(size,65536))//17)*136+sum(range((4096+min(size,65536))%17))}\n".encode()),
        "native-parallel-fixed-output-view": Case(f"""
int xs[{4096+min(size,65536)}]
par for i in 0..{4095+min(size,65536)} {{xs[i]=i%17}}
print(xs[1:4])
""",b"[1, 2, 3]\n"),
        "native-parallel-disjoint-read-write": Case(f"""
a=[i%17 for i in 0..{size+4095}]
b=[i%11 for i in 0..{size+4095}]
out=[0 for i in 0..{size+4095}]
par for i in 0..{size+4095} {{out[i]=a[i]*2+b[i]}}
print(out[0],out[-1])
""",f"0 {2*((size+4095)%17)+(size+4095)%11}\n".encode()),
        "native-single-chunk-snapshot-output": Case(f"""
noinline work(int i) {{
    int xs[4]=[i,i+1,i+2,i+3]
    y=xs[:]
    par for j in 0..3 {{y[j]+=3}}
    return y.sum()+xs[0]
}}
int64 total=0
for i in 1..{loops} {{ total+=work(i) }}
print(total)
""",f"{5*loops*(loops+1)//2+18*loops}\n".encode()),
        "native-parallel-owned-list-result": Case(f"""
noinline scale(list(int) a,int factor) {{
    out=[0 for x in a]
    par for (i=0;i<a.len();i++) {{out[i]=a[i]*factor}}
    return out
}}
a=[i%17 for i in 1..{size}]
b=scale(a,3)
print(b[0],b[-1],b.sum(),a[0])
""",f"3 {3*(size%17)} {3*((size//17)*136+sum(range(1,size%17+1)))} 1\n".encode()),
        "native-parallel-independent-snapshot-capture": Case(f"""
x=[i%17 for i in 0..{size+4095}]
y=x[:]
par for i in 0..{size+4095} {{x[i]+=y[i]}}
print(x[1],y[1],x[-1],y[-1])
""",f"2 1 {2*((size+4095)%17)} {(size+4095)%17}\n".encode()),
        "native-parallel-first-touch-fixed-output": Case(f"""
int xs[{8192+min(size,65536)}]
par for first_touch i in 0..{8191+min(size,65536)} {{if i%2==0 {{xs[i]=i%17}}}}
print(xs[1],xs[2],xs[-1],xs[4096])
""",f"0 2 {((8191+min(size,65536))%17) if (8191+min(size,65536))%2==0 else 0} {4096%17}\n".encode()),
        "parallel-mixed-scalar-array": Case(f"""
noinline work(int n,int factor) {{
    int64 total=10
    par for det(grain=16) i in 1..n reduce(+) {{total+=(int64)i*factor}}
    return total
}}
list(int) xs=[0 for i in 0..{size+4095}]
par for i in 0..{size+4095} {{xs[i]=i}}
print(work({size},3),xs[-1])
""",f"{10+3*size*(size+1)//2} {size+4095}\n".encode()),
        "native-thread-borrow-relays": Case(f"""
noinline worker(list(int) items) {{return items}}
noinline start(list(int) rows) {{return thread.start(worker, rows[:])}}
noinline helper(list(int) rows) {{return start(rows[1:])}}
noinline fork_worker(int ...inputs) {{return helper(inputs)}}
noinline run_one(int i) {{return fork_worker(i,i+1,i+2,i+3,i+4)}}
int64 total=0
for i in 1..{min(64,loops)} {{
    t=run_one(i)
    xs=join(t)
    total+=xs.len()+xs[0]+xs[-1]
}}
print(total)
""",f"{sum(2*i+9 for i in range(1,min(64,loops)+1))}\n".encode()),
        "native-thread-fixed-source-last-use": Case(f"""
noinline worker(list(int) xs) {{return xs.sum()}}
noinline fork(int n) {{
    int a[{min(65536,8192+size)}]
    a[2]=n
    a[3]=n+1
    return thread.start(worker,a[2:4])
}}
int64 total=0
for i in 1..{min(64,loops)} {{
    t=fork(i)
    total+=join(t)
}}
print(total)
""",f"{sum(2*i+1 for i in range(1,min(64,loops)+1))}\n".encode()),
        "native-thread-whole-fixed-result": Case(f"""
noinline worker(list(int) xs) {{return xs[1:]}}
noinline fork(int n) {{
    int a[4]=[n,n+1,n+2,n+3]
    return thread.start(worker,a)
}}
int64 total=0
for i in 1..{min(64,loops)} {{
    t=fork(i)
    xs=join(t)
    total+=xs.len()+xs[0]+xs[-1]
}}
print(total)
""",f"{sum(2*i+7 for i in range(1,min(64,loops)+1))}\n".encode()),
        "native-thread-taken-subrange-result": Case(f"""
noinline worker(list(int) xs) {{return xs[1:-1]}}
a=[i%17 for i in 0..{size-1}]
int64 total=0
for i in 1..{min(64,loops)} {{
    t=thread.start(worker,a[:])
    xs=join(t)
    total+=xs.len()+xs[0]+xs[-1]
}}
print(total,a[0])
""",f"{min(64,loops)*(size-2+1+(size-2)%17)} 0\n".encode()),
        "native-thread-taken-slice-result": Case(f"""
noinline worker(int prefix,list(int) xs,int suffix) {{
    xs[0]+=prefix
    xs[-1]+=suffix
    return xs
}}
a=[i%17 for i in 0..{size-1}]
int64 total=0
for i in 1..{min(64,loops)} {{
    t=thread.start(worker,3,a[:],7)
    xs=join(t)
    total+=xs.len()+xs[0]+xs[-1]
}}
print(total,a[0])
""",f"{min(64,loops)*(size+3+7+(size-1)%17)} 0\n".encode()),
        "native-thread-taken-rest-result": Case(f"""
noinline worker(int ...xs) {{return xs}}
noinline read_list(list(int) ys) {{
    int64 total=0
    for i in 1..{min(64,loops)} {{
        t=thread.start(worker,i,...ys[:2],i+3)
        xs=join(t)
        total+=xs[0]+xs[-1]+xs.len()
    }}
    return total
}}
a=[7,8,9]
print(read_list(a),a[0])
""",f"{sum(2*i+7 for i in range(1,min(64,loops)+1))} 7\n".encode()),
        "native-thread-owned-list-result": Case(f"""
noinline worker(int n) {{return [i%17 for i in 0..n-1]}}
int64 total=0
for i in 1..{min(64,loops)} {{
    t=thread.start(worker,{size}+i)
    xs=join(t)
    total+=xs.len()
}}
print(total)
""", f"{sum(size+i for i in range(1,min(64,loops)+1))}\n".encode()),
        "native-thread-rest-span": Case(f"""
noinline worker(int prefix,int ...xs) {{return prefix+xs.sum()}}
int64 total=0
for i in 1..{min(64,loops)} {{
    t=thread.start(worker,i,i+1,i+2,i+3)
    total+=join(t)
}}
print(total)
""", f"{sum(4*i+6 for i in range(1,min(64,loops)+1))}\n".encode()),
        "native-thread-local-handles": Case(f"""
noinline worker(int x) {{return x*x}}
int total=0
for i in 1..{min(64,loops)} {{
    handle=thread.start(worker,i)
    moved=handle
    total+=join(moved)
}}
print(total)
""",f"{sum(i*i for i in range(1,min(64,loops)+1))}\n".encode()),
        "native-thread-call-handles": Case(f"""
noinline worker(int x) {{return x*x}}
noinline fork(int x) {{return thread.start(worker,x)}}
noinline relay(h) {{return h}}
noinline finish(h) {{return join(h)}}
int total=0
for i in 1..{min(64,loops)} {{total+=finish(relay(fork(i)))}}
print(total)
""",f"{sum(i*i for i in range(1,min(64,loops)+1))}\n".encode()),
        "native-thread-call-handles-mixed": Case(f"""
noinline worker(int x) {{return x*x}}
noinline fork(int x) {{return thread.start(worker,x)}}
noinline relay(h) {{return h}}
noinline finish(h) {{return join(h)}}
noinline task(int x) {{return x+3}}
int total=0
apply (sched=Scheduler(threads=3)) {{
    for i in 1..{min(64,loops)} {{
        h=fork(i)
        t=spawn task(i)
        total+=finish(relay(h))+await t
    }}
}}
print(total)
""",f"{sum(i*i+i+3 for i in range(1,min(64,loops)+1))}\n".encode()),
        "principal-thread-worker-result": Case(f"""
worker(int x) {{return x*x}}
fork(int x) {{return thread.start(worker,x)}}
relay(int x) {{return fork(x)}}
finish(h) {{return join(h)}}
int total=0
for i in 1..{min(64,loops)} {{total+=finish(relay(i))}}
print(total)
""",f"{sum(i*i for i in range(1,min(64,loops)+1))}\n".encode()),
        "principal-partial-variant-join": Case(f"""
generic T
union Maybe {{ Present(T value); Missing() }}
generic T
noinline maybe(T value,bool present) {{ if present {{return Present(value)}}; return Missing() }}
int64 total=0
for i in 1..{loops} {{ match maybe(i,(i&1)!=0) {{ Present(n)=>total+=(int64)n Missing()=>{{}} }} }}
print(total)
""", f"{((loops+1)//2)**2}\n".encode(), reference_source=f"""
generic T
union Maybe {{ Present(T value); Missing() }}
generic T
noinline Maybe(T) maybe(T value,bool present) {{ if present {{return Present(value)}}; return Missing() }}
int64 total=0
for i in 1..{loops} {{ match maybe(i,(i&1)!=0) {{ Present(n)=>total+=(int64)n Missing()=>{{}} }} }}
print(total)
"""),
        "principal-positional-builtin-spread": Case(f"""
noinline quotient(...args) {{return floordiv(...args)}}
noinline measure(int n) {{
    wrap int total=0
    for i in 1..n {{total+=(wrap int)quotient(i & 7,3)}}
    return total & 2147483647
}}
print(measure({loops}))
""",f"{sum((i&7)//3 for i in range(1,loops+1))}\n".encode()),
        "principal-default-context-closure": Case(f"""
fixed() {{return 7}}
noinline make(int base) {{
    return (int x=rand()+base) {{return x}}
}}
noinline measure(int n) {{
    f=make(2)
    wrap int total=0
    apply (rand=fixed) {{
        for i in 1..n {{total+=(wrap int)f()}}
    }}
    return total & 2147483647
}}
print(measure({loops}))
""",f"{9*loops}\n".encode()),
        "principal-nested-closure-capture": Case(f"""
noinline make(int offset) {{
    inner=(int x){{return x+offset}}
    middle=(int x){{return inner(x)*2}}
    return (int x){{return middle(x)+inner(x)}}
}}
noinline measure(int n) {{
    f=make(2)
    wrap int total=0
    for i in 1..n {{total+=(wrap int)f(i & 7)}}
    return total & 2147483647
}}
print(measure({loops}))
""",f"{sum(3*((i&7)+2) for i in range(1,loops+1))}\n".encode()),
        "principal-dynamic-property-default": Case(f"""
dyn class Reader {{ read(int pos=1) {{return pos}} }}
class Local extends Reader {{ read(int pos=3) {{return pos}} }}
interface Measure {{ int get value() }}
class A {{int x;get value(){{return x}}}}
class B {{get value(){{return 9}}}}
noinline measure(dyn Reader r,list(dyn Measure) ms,int n) {{
    wrap int total=0
    for i in 1..n {{
        total+=(wrap int)(r.read()+ms[i & 1].value)
    }}
    return total & 2147483647
}}
a=A(3)
b=B()
print(measure(Local(),[a,b],{loops}))
""",f"{10*((loops+1)//2)+4*(loops//2)}\n".encode()),
        "native-header-list-mutate-live-loan": Case(f"""
noinline measure(int n) {{
    wrap int total=0
    for i in 1..n {{
        xs=[str(i & 7),str((i+1) & 7)]
        before=xs[0]
        xs.append(str((i+2) & 7))
        xs.insert(0,str((i+3) & 7))
        xs[0]=str((i+4) & 7)
        xs.reverse()
        total+=(wrap int)(before.len()+xs.len())
    }}
    return total & 2147483647
}}
print(measure({loops}))
""",f"{5*loops}\n".encode()),
        "native-header-list-remove-temporary-loan": Case(f"""
noinline measure(int n) {{
    wrap int total=0
    for i in 1..n {{
        xs=[str(i & 7),str((i+1) & 7)]
        before=xs[0]
        total+=(wrap int)(xs.remove(0).len()+before.len())
    }}
    return total & 2147483647
}}
print(measure({loops}))
""",f"{2*loops}\n".encode()),
        "native-header-list-remove-live-loan": Case(f"""
noinline measure(int n) {{
    wrap int total=0
    for i in 1..n {{
        xs=[str(i & 7),str((i+1) & 7)]
        before=xs[0]
        removed=xs.remove(i & 1)
        total+=(wrap int)(before.len()+removed.len()+xs.len())
    }}
    return total & 2147483647
}}
print(measure({loops}))
""",f"{3*loops}\n".encode()),
        "native-header-list-clone": Case("""
noinline visit(int n) {
    mut xs=[str(n),str(n+1)]
    let copied=copy(xs)
    xs[0]=str(n+9)
    let a=xs[0].len()
    let b=copied[0].len()
    let c=copied[1].len()
    return a+b+c
}
int64 total=0
n=read_int(stdin)
for i in 1..n {total+=(int64)visit(i)}
print(total)
""",f"{sum(len(str(i+9))+len(str(i))+len(str(i+1)) for i in range(1,loops+1))}\n".encode(),f"{loops}\n".encode()),
        "native-streaming-scalar-snapshot": Case("""
noinline measure(int n) {
    xs=[1,2,3,4]
    ys=xs[:]
    stream(ys[0],n)
    stream(xs[-1],n+1)
    return sum(xs)+sum(ys)
}
int64 total=0
n=read_int(stdin)
for i in 1..n {total+=(int64)measure(i)}
print(total)
""",f"{loops*(loops+1)+16*loops}\n".encode(),f"{loops}\n".encode()),
        "native-nested-chained-borrow": Case("""
noinline measure(int n) {
    xs=[[n,n+1],[n+2,n+3],[n+4,n+5],[n+6,n+7]]
    ys=xs[1:]
    zs=ys[1:]
    return sum(zs[0])+sum(xs[0])
}
int64 total=0
n=read_int(stdin)
for i in 1..n {total+=(int64)measure(i)}
print(total)
""",f"{2*loops*(loops+1)+10*loops}\n".encode(),f"{loops}\n".encode()),
        "native-nested-chained-snapshot": Case("""
noinline measure(int n) {
    xs=[[n,n+1],[n+2,n+3],[n+4,n+5]]
    ys=xs[1:]
    zs=ys[1:]
    zs[0][0]=n+9
    return sum(zs[0])+sum(ys[0])+sum(xs[0])
}
int64 total=0
n=read_int(stdin)
for i in 1..n {total+=(int64)measure(i)}
print(total)
""",f"{3*loops*(loops+1)+20*loops}\n".encode(),f"{loops}\n".encode()),
        "native-nested-child-borrow": Case("""
noinline measure(int n) {
    xs=[[n,n+1,n+2],[n+3,n+4]]
    ys=xs[0][1:]
    return sum(ys)+sum(xs[1])
}
int64 total=0
n=read_int(stdin)
for i in 1..n {total+=(int64)measure(i)}
print(total)
""",f"{2*loops*(loops+1)+10*loops}\n".encode(),f"{loops}\n".encode()),
        "native-nested-contiguous-borrow": Case("""
noinline measure(int n) {
    xs=[[n,n+1],[n+2,n+3]]
    ys=xs[1:]
    return sum(ys[0])+sum(xs[0])
}
int64 total=0
n=read_int(stdin)
for i in 1..n {total+=(int64)measure(i)}
print(total)
""",f"{2*loops*(loops+1)+6*loops}\n".encode(),f"{loops}\n".encode()),
        "native-nested-child-snapshot": Case("""
noinline measure(int n) {
    a=[[n,n+1],[n+2,n+3],[n+4,n+5],[n+6,n+7]]
    b=a[:]
    c=b[0][:]
    b[-1][0]=n+9
    b[0].extend(b[0])
    c[1]=n+10
    return sum(a[0])+sum(b[0])+sum(c)+b[-1][0]
}
int64 total=0
n=read_int(stdin)
for i in 1..n {total+=(int64)measure(i)}
print(total)
""",f"{9*loops*(loops+1)//2+22*loops}\n".encode(),f"{loops}\n".encode()),
        "native-nested-scalar-cross-owner-extension": Case("""
noinline measure(int n,int destination,int source) {
    xs=[[n,n+1],[n+2]]
    ys=[[n+3],[n+4,n+5]]
    xs[destination].extend(ys[source])
    return sum(xs[0])+sum(xs[1])+sum(ys[0])+sum(ys[1])
}
int64 total=0
n=read_int(stdin)
for i in 1..n {total+=(int64)measure(i,i&1,(i>>1)&1)}
print(total)
""",f"{sum(6*i+15+(2*i+9 if (i>>1)&1 else i+3) for i in range(1,loops+1))}\n".encode(),f"{loops}\n".encode()),
        "native-nested-scalar-dynamic-extension": Case("""
noinline measure(int n,int destination,int source) {
    xs=[[n,n+1],[n+2]]
    xs[destination].extend(xs[source])
    return sum(xs[0])+sum(xs[1])
}
int64 total=0
n=read_int(stdin)
for i in 1..n {total+=(int64)measure(i,i&1,(i>>1)&1)}
print(total)
""",f"{sum(3*i+3+(i+2 if (i>>1)&1 else 2*i+1) for i in range(1,loops+1))}\n".encode(),f"{loops}\n".encode()),
        "native-nested-scalar-disjoint-extension": Case("""
noinline measure(int n) {
    xs=[[n,n+1],[n+2]]
    xs[0].extend(xs[1])
    return sum(xs[0])+xs[1][0]
}
int64 total=0
n=read_int(stdin)
for i in 1..n {total+=(int64)measure(i)}
print(total)
""",f"{2*loops*(loops+1)+5*loops}\n".encode(),f"{loops}\n".encode()),
        "native-nested-scalar-self-extension": Case("""
noinline measure(int n) {
    xs=[[n,n+1],[n+2]]
    xs[0].extend(xs[0])
    return sum(xs[0])+xs[1][0]
}
int64 total=0
n=read_int(stdin)
for i in 1..n {total+=(int64)measure(i)}
print(total)
""",f"{5*loops*(loops+1)//2+4*loops}\n".encode(),f"{loops}\n".encode()),
        "native-nested-scalar-path-mutation": Case(f"""
noinline measure(int n) {{
    xs=[[1,2],[3,4],[5]]
    tainted wrap int total=0
    for i in 1..n {{
        xs[1][0]=i & 7
        xs[-1].append(i & 7)
        total+=(tainted wrap int)xs[1][0]
    }}
    total+=(tainted wrap int)xs[-1].len()
    return total & 2147483647
}}
print(measure({loops}))
""",f"{sum(i&7 for i in range(1,loops+1))+loops+1}\n".encode()),
        "native-nested-scalar-list-snapshot": Case("""
noinline measure(int n) {
    xs=[[n,n+1],[n+2,n+3],[n+4,n+5],[n+6,n+7]]
    ys=xs[1:3]
    ys.reverse()
    return sum(ys[0])+sum(xs[1])
}
int64 total=0
n=read_int(stdin)
for i in 1..n {total+=(int64)measure(i)}
print(total)
""",f"{2*loops*(loops+1)+14*loops}\n".encode(),f"{loops}\n".encode()),
        "native-nested-scalar-list-clone": Case("""
noinline visit(int n) {
    mut xs=[[n,n+1],[n+2,n+3]]
    let ys=copy(xs)
    xs[0]=[n+10]
    return sum(ys[0])+sum(xs[0])
}
int64 total=0
n=read_int(stdin)
for i in 1..n {total+=(int64)visit(i)}
print(total)
""",f"{3*loops*(loops+1)//2+11*loops}\n".encode(),f"{loops}\n".encode()),
        "native-nested-scalar-list-mutation": Case(f"""
noinline measure(int n) {{
    xs=[[1,2],[3,4],[5]]
    tainted wrap int total=0
    for i in 1..n {{
        xs[1]=[i & 7,2]
        xs.insert(1,[3,4])
        total+=(tainted wrap int)(xs.remove(1)[0]+xs[1][0])
        xs.reverse()
        xs.reverse()
    }}
    total+=(tainted wrap int)xs.len()
    return total & 2147483647
}}
print(measure({loops}))
""",f"{sum(3+(i&7) for i in range(1,loops+1))+3}\n".encode()),
        "native-nested-scalar-list-read": Case(f"""
noinline measure(int n) {{
    xs=[[1,2],[3,4,5]]
    tainted wrap int total=0
    for i in 1..n {{ total+=(tainted wrap int)xs[i & 1][1] }}
    total+=(tainted wrap int)xs.len()
    return total & 2147483647
}}
print(measure({loops}))
""",f"{2*loops+2*((loops+1)//2)+2}\n".encode()),
        "native-nested-scalar-list-named-owners": Case(f"""
noinline measure(int n) {{
    tainted wrap int total=0
    for i in 1..n {{
        first=[i & 7,(i+1) & 7]
        second=[(i+2) & 7,(i+3) & 7]
        xs=[first,second]
        total+=(tainted wrap int)(xs[i & 1].len()+xs[i & 1][1])
    }}
    return total & 2147483647
}}
print(measure({loops}))
""",f"{sum(2+((i+1+2*(i&1))&7) for i in range(1,loops+1))}\n".encode()),
        "native-nested-scalar-list-owners": Case(f"""
noinline measure(int n) {{
    tainted wrap int total=0
    for i in 1..n {{
        xs=[[i & 7,(i+1) & 7],[(i+2) & 7,(i+3) & 7]]
        total+=(tainted wrap int)(xs[i & 1].len()+xs[i & 1][1])
    }}
    return total & 2147483647
}}
print(measure({loops}))
""",f"{sum(2+((i+1+2*(i&1))&7) for i in range(1,loops+1))}\n".encode()),
        "native-static-header-insert": Case(f"""
noinline measure(int n) {{
    tainted wrap int total=0
    for i in 1..n {{
        xs=["a","cc"]
        xs.insert(i & 1,"bbb")
        total+=(tainted wrap int)(xs[i & 1].len()+xs.len())
    }}
    return total & 2147483647
}}
print(measure({loops}))
""",f"{6*loops}\n".encode()),
        "native-owned-header-insert": Case(f"""
noinline measure(int n) {{
    tainted wrap int total=0
    for i in 1..n {{
        xs=[str(i & 7),str((i+1) & 7)]
        xs.insert(i & 1,str((i+2) & 7))
        total+=(tainted wrap int)(xs[i & 1].len()+xs.len())
    }}
    return total & 2147483647
}}
print(measure({loops}))
""",f"{4*loops}\n".encode()),
        "native-static-header-take": Case(f"""
noinline measure(int n) {{
    tainted wrap int total=0
    for i in 1..n {{
        xs=["a","bb","ccc"]
        first=xs.remove(i & 1)
        last=xs.pop()
        total+=(tainted wrap int)(first.len()+last.len()+xs.len())
    }}
    return total & 2147483647
}}
print(measure({loops}))
""",f"{5*loops+(loops+1)//2}\n".encode()),
        "native-owned-header-take": Case(f"""
noinline measure(int n) {{
    tainted wrap int total=0
    for i in 1..n {{
        xs=[str(i & 7),str((i+1) & 7),str((i+2) & 7)]
        first=xs.remove(i & 1)
        last=xs.pop()
        total+=(tainted wrap int)(first.len()+last.len()+xs.len())
    }}
    return total & 2147483647
}}
print(measure({loops}))
""",f"{3*loops}\n".encode()),
        "native-static-header-mutation": Case(f"""
noinline measure(int n) {{
    xs = ["a","bb","ccc","dddd"]
    tainted wrap int total=0
    for i in 1..n {{
        xs[i & 3]="abc"
        total+=(tainted wrap int)xs[i & 3].len()
    }}
    total+=(tainted wrap int)xs.len()
    return total & 2147483647
}}
print(measure({loops}))
""",f"{3*loops+4}\n".encode()),
        "native-owned-header-mutation": Case(f"""
noinline measure(int n) {{
    xs = [read_line(stdin),read_line(stdin),read_line(stdin),read_line(stdin)]
    tainted wrap int total=0
    for i in 1..n {{
        xs[i & 3]=str(i & 7)
        total+=(tainted wrap int)xs[i & 3].len()
    }}
    total+=(tainted wrap int)xs.len()
    return total & 2147483647
}}
print(measure({loops}))
""",f"{loops+4}\n".encode(),b"a\nb\nc\nd\n"),
        "native-owned-header-alias": Case(f"""
noinline measure(int n) {{
    xs = [read_line(stdin),read_line(stdin),read_line(stdin),read_line(stdin)]
    tainted wrap int total=0
    for i in 1..n {{
        first=xs[i & 3]
        second=first
        total+=(tainted wrap int)(second.len()+first.count("a"))
    }}
    total+=(tainted wrap int)xs.len()
    return total & 2147483647
}}
print(measure({loops}))
""",f"{11*(loops//4)+sum((i&3)+1 for i in range(1,loops%4+1))+4}\n".encode(),b"a\nbb\nccc\ndddd\n"),
        "native-owned-header-index": Case(f"""
noinline measure(int n) {{
    xs = [read_line(stdin),read_line(stdin),read_line(stdin),read_line(stdin)]
    tainted wrap int total=0
    for i in 1..n {{ total+=(tainted wrap int)(xs[i & 3].len()) }}
    total+=(tainted wrap int)xs.len()
    return total & 2147483647
}}
print(measure({loops}))
""",f"{10*(loops//4)+sum((i&3)+1 for i in range(1,loops%4+1))+4}\n".encode(),b"a\nbb\nccc\ndddd\n"),
        "legacy-aggregate-local-replacement": Case(f"""
struct Bag {{ str text; str query; str replacement }}
noinline measure(Bag b) {{
    result=b.text.replace(b.query,b.replacement)
    return result.len()+result.count(b.replacement)
}}
b=Bag("ababab","ab","x")
int64 total=0
for i in 1..{loops} {{ total+=measure(b) }}
print(total)
""",f"{6*loops}\n".encode()),
        "legacy-aggregate-text-replacement": Case(f"""
struct Bag {{ str text; str query; str replacement }}
noinline change(Bag b) {{
    return Bag(b.text.replace(b.query,b.replacement),b.query,b.replacement)
}}
b=Bag("ababab","ab","x")
int64 total=0
for i in 1..{loops} {{
    result=change(b)
    total+=result.text.len()
}}
print(total)
""",f"{3*loops}\n".encode()),
        "legacy-aggregate-wide-replacement": Case(f"""
struct Bag {{ utf16 text; utf16 query; utf16 replacement }}
noinline change(Bag b) {{
    return Bag(b.text.replace(b.query,b.replacement),b.query,b.replacement)
}}
b=Bag("a𐐨b𐐨","𐐨","é")
int64 total=0
for i in 1..{loops} {{
    result=change(b)
    total+=result.text.len()
}}
print(total)
""",f"{4*loops}\n".encode()),
        "legacy-aggregate-text-predicates": Case(f"""
struct Bag {{ str text; str query }}
noinline measure(Bag b) {{
    return b.text.count(b.query)+(b.text.index(b.query) ?? 0)+(1 if b.text.startswith(b.query) else 0)+(1 if b.text.endswith(b.query) else 0)+(1 if b.query in b.text else 0)+(1 if b.text>b.query else 0)
}}
b=Bag("abab" * 32,"ab")
int64 total=0
for i in 1..{loops} {{ total+=measure(b) }}
print(total)
""",f"{68*loops}\n".encode()),
        "legacy-aggregate-wide-predicates": Case(f"""
struct Bag {{ utf16 text; utf16 query }}
noinline measure(Bag b) {{
    return b.text.count(b.query)+(b.text.index(b.query) ?? 0)+(1 if b.text.startswith(b.query) else 0)+(1 if b.text.endswith(b.query) else 0)+(1 if b.query in b.text else 0)+(1 if b.text>b.query else 0)
}}
b=Bag("é😀é" * 32,"é")
int64 total=0
for i in 1..{loops} {{ total+=measure(b) }}
print(total)
""",f"{68*loops}\n".encode()),
        "legacy-aggregate-text-validation": Case(f"""
struct Bag {{ str text }}
noinline measure(Bag b) {{ return utf8(b.text).len() }}
b=Bag("hé" * 32)
int64 total=0
for i in 1..{loops} {{ total+=measure(b) }}
print(total)
""",f"{96*loops}\n".encode()),
        "native-dead-text-alias-frames": Case(f"""
noinline join(str a, str b) {{ return a+b }}
noinline measure(str a, str b) {{
    first = join(a,b)
    saved = first
    saved = "literal"
    return first.len()+saved.len()
}}
int64 total = 0
for i in 1..{loops} {{ total += measure("abc","defg") }}
print(total)
""", f"{14*loops}\n".encode()),
        "native-multiple-owner-subview-frames": Case(f"""
noinline join(str a, str b) {{ return a+b }}
noinline measure(str a, str b, bool flag) {{
    left = join(a,b)
    right = join(b,a)
    view = left[1:]
    if flag {{ view = right[2:] }}
    return view.len()+left.len()+right.len()
}}
int64 total = 0
for i in 1..{loops} {{ total += measure("abc","defg",(i & 1)==1) }}
print(total)
""", f"{20*(loops//2)+19*((loops+1)//2)}\n".encode()),
        "native-call-result-subview-frames": Case(f"""
noinline join(str a, str b) {{ return a+b }}
noinline measure(str a, str b, int n) {{ return join(a,b)[:n][1:].len() }}
int64 total = 0
for i in 1..{loops} {{ total += measure("abc","def",(i & 3)+2) }}
print(total)
""", f"{(loops // 4)*10 + sum((i & 3)+1 for i in range(1, loops % 4+1))}\n".encode()),
        "borrowed-text-subview-frames": Case(f"""
noinline parse_number(tainted str text) {{ return int.parse(text) }}
noinline relay(tainted str text) {{ return parse_number(text[1:3]) }}
consume() {{
    text = read_line(stdin)
    wrap int total = 0
    for i in 1..{size} {{ total += (wrap int)relay(text) }}
    print(total & 2147483647)
}}
consume()
""", f"{(42 * size) & 0x7fffffff}\n".encode(), b"x42y\n"),
        "borrowed-text-parse-frames": Case(f"""
noinline parse_number(tainted str text) {{ return int.parse(text) }}
consume() {{
    text = read_line(stdin)
    window = text[1:3]
    wrap int total = 0
    for i in 1..{size} {{ total += (wrap int)parse_number(window) }}
    print(total & 2147483647)
}}
consume()
""", f"{(42 * size) & 0x7fffffff}\n".encode(), b"x42y\n"),
        "borrowed-text-predicate-frames": Case(f"""
noinline measure(str text, str query) {{ return text.count(query) + text.len() }}
noinline relay(str text, str query) {{ return measure(text,query) }}
consume() {{
    n = read_int(stdin)
    text = "z" + str(n) + "abababz"
    window = text[3:9]
    wrap int total = 0
    for i in 1..{size} {{ total += (wrap int)relay(window,"ab") }}
    print(total & 2147483647)
}}
consume()
""", f"{(9 * size) & 0x7fffffff}\n".encode(), b"12\n"),
        "borrowed-text-join-frames": Case(f"""
noinline decorate(str text) {{ return "[" + text + "]" }}
consume() {{
    n = read_int(stdin)
    text = "x" + str(n) + "y"
    window = text[1:3]
    wrap int total = 0
    for i in 1..{loops} {{ total += (wrap int)decorate(window).len() }}
    print(total & 2147483647)
}}
consume()
""", f"{(4 * loops) & 0x7fffffff}\n".encode(), b"42\n"),
        "whole-text-argument-frames": Case(f"""
noinline length(tainted str text) {{ return text.len() }}
noinline parse_number(tainted str text) {{ return int.parse(text) }}
consume() {{
    text = read_line(stdin)
    wrap int total = 0
    for i in 1..{size} {{ total += (wrap int)parse_number(text) }}
    print(total & 2147483647, length(text))
}}
consume()
""", f"{(size * 42) & 0x7fffffff} 2\n".encode(), b"42\n"),
        "borrowed-static-subview-frames": Case(f"""
noinline measure(list(int) values, int k) {{ return values[k] + values.len() }}
noinline relay(list(int) values, int k) {{
    window = values[2:6]
    return measure(window,k)
}}
consume() {{
    n = read_int(stdin)
    xs = [n,n+1,n+2,n+3,n+4,n+5,n+6,n+7]
    wrap int total = 0
    for i in 1..{size} {{ total += (wrap int)relay(xs, i & 3) }}
    print(total & 2147483647)
}}
consume()
""", f"{(70 * (size // 4) + sum((17, 18, 19, 16)[:size % 4])) & 0x7fffffff}\n".encode(), b"10\n"),
        "borrowed-dynamic-subview-frames": Case(f"""
noinline measure(list(int) values, int k) {{ return values[k] + values.len() }}
noinline relay(list(int) values, int step, int k) {{
    window = values[step:step+4]
    return measure(window,k)
}}
consume() {{
    n = read_int(stdin)
    step = read_int(stdin)
    xs = [n,n+1,n+2,n+3,n+4,n+5,n+6,n+7]
    wrap int total = 0
    for i in 1..{size} {{ total += (wrap int)relay(xs,step,i & 3) }}
    print(total & 2147483647)
}}
consume()
""", f"{(70 * (size // 4) + sum((17, 18, 19, 16)[:size % 4])) & 0x7fffffff}\n".encode(), b"10\n2\n"),
        "borrowed-static-window-frames": Case(f"""
noinline measure(list(int) values, int k) {{ return values[k] + values.len() }}
noinline relay(list(int) values, int k) {{ return measure(values,k) }}
consume() {{
    n = read_int(stdin)
    xs = [n,n+1,n+2,n+3,n+4,n+5,n+6,n+7]
    window = xs[2:6]
    wrap int total = 0
    for i in 1..{size} {{ total += (wrap int)relay(window, i & 3) }}
    print(total & 2147483647)
}}
consume()
""", f"{(70 * (size // 4) + sum((17, 18, 19, 16)[:size % 4])) & 0x7fffffff}\n".encode(), b"10\n"),
        "borrowed-dynamic-window-frames": Case(f"""
noinline measure(list(int) values, int k) {{ return values[k] + values.len() }}
noinline relay(list(int) values, int k) {{ return measure(values,k) }}
consume() {{
    n = read_int(stdin)
    step = read_int(stdin)
    xs = [n,n+1,n+2,n+3,n+4,n+5,n+6,n+7]
    window = xs[step:step+4]
    wrap int total = 0
    for i in 1..{size} {{ total += (wrap int)relay(window, i & 3) }}
    print(total & 2147483647)
}}
consume()
""", f"{(70 * (size // 4) + sum((17, 18, 19, 16)[:size % 4])) & 0x7fffffff}\n".encode(), b"10\n2\n"),
        "borrowed-contiguous-span-frames": Case(f"""
noinline measure(list(int) values, int k) {{ return values[k] + values.len() }}
noinline relay(list(int) values, int k) {{ return measure(values,k) }}
consume() {{
    n = read_int(stdin)
    xs = [n,n+1,n+2,n+3,n+4,n+5]
    window = xs[1:5]
    wrap int total = 0
    for i in 1..{size} {{ total += (wrap int)relay(window, i & 3) }}
    print(total & 2147483647)
}}
consume()
""", f"{(66 * (size // 4) + sum((16, 17, 18, 15)[:size % 4])) & 0x7fffffff}\n".encode(), b"10\n"),
        "packed-list-result-frames": Case(f"""
noinline make(int n) {{ return [n,n+1,n+2] }}
noinline relay(int n) {{ return make(n) }}
noinline measure(list(int) values) {{ return values.sum() }}
consume() {{
    n = read_int(stdin)
    wrap int total = 0
    for i in 1..{loops} {{ total += (wrap int)measure(relay(n)) }}
    print(total & 2147483647)
}}
consume()
""", f"{9 * loops & 0x7fffffff}\n".encode(), b"2\n"),
        "packed-list-forwarding-frames": Case(f"""
noinline measure(list(int) xs, int k) {{ return xs[k] + xs.len() }}
noinline relay(list(int) xs, int k) {{ return measure(xs,k) }}
noinline outer(list(int) xs, int k) {{ return relay(xs,k) + 1 }}
consume() {{
    n = read_int(stdin)
    xs = [n,n+1,n+2,n+3]
    wrap int total = 0
    for i in 1..{size} {{ total += (wrap int)outer(xs, i & 3) }}
    print(total & 2147483647)
}}
consume()
""", f"{(66 * (size // 4) + sum((16, 17, 18, 15)[:size % 4])) & 0x7fffffff}\n".encode(), b"10\n"),
        "packed-list-argument-frames": Case(f"""
noinline measure(list(int) xs, int k) {{ return xs[k] + xs.len() }}
consume() {{
    n = read_int(stdin)
    xs = [n,n+1,n+2,n+3]
    wrap int total = 0
    for i in 1..{size} {{ total += (wrap int)measure(xs, i & 3) }}
    print(total & 2147483647)
}}
consume()
""", f"{(62 * (size // 4) + sum((15, 16, 17, 14)[:size % 4])) & 0x7fffffff}\n".encode(), b"10\n"),
        "packed-list-argument-reduction": Case(f"""
noinline measure(list(int) xs, int needle) {{ return xs.sum() + xs.count(needle) }}
consume() {{
    n = read_int(stdin)
    xs = [n-1,n,n+1,n,n+2]
    wrap int total = 0
    for i in 1..{loops} {{ total += (wrap int)measure(xs, n) }}
    print(total & 2147483647)
}}
consume()
""", f"{14 * loops & 0x7fffffff}\n".encode(), b"2\n"),
        "whole-text-leaf-frames": Case(f"""
noinline measure(tainted str text, int expected) {{ return text.len() == expected }}
consume() {{
    text = read_line(stdin)
    wrap int total = 0
    for i in 1..{size} {{ if measure(text, 2) {{ total += 1 }} }}
    print(total)
}}
consume()
""", f"{size}\n".encode(), b"42\n"),
        "whole-text-static-relay-result-frames": Case(f"""
noinline str leaf(str msg) {{return msg}}
noinline str relay1(str msg) {{return leaf(msg)}}
noinline str relay2(str msg) {{return relay1(msg)}}
int64 total=0
for i in 1..{loops} {{ total+=relay2("alpha").len()+relay1("beta").len() }}
print(total)
""",f"{9*loops}\n".encode()),
        "whole-text-static-argument-result-frames": Case(f"""
noinline str choose(str a,str b,bool first) {{ if first {{return a}}; return b }}
int64 total=0
for i in 1..{loops} {{ total+=choose("alpha","beta",(i & 1)==0).len() }}
print(total)
""",f"{5*(loops//2)+4*(loops-loops//2)}\n".encode()),
        "whole-text-static-result-frames": Case(f"""
noinline choose(bool first) {{ if first {{ return "alpha" }} return "beta" }}
noinline relay(bool first) {{ return choose(first) }}
consume() {{
    wrap int total = 0
    for i in 1..{size} {{ total += (wrap int)relay(i % 2 == 0).len() }}
    print(total)
}}
consume()
""", f"{(5 * (size // 2) + 4 * (size - size // 2)) & 0x7fffffff}\n".encode()),
        "whole-text-result-frames": Case(f"""
noinline line() {{ return read_line(stdin) }}
noinline relay() {{ return line() }}
consume() {{
    int64 total = 0
    for i in 1..{loops} {{ total += int.parse(relay()) }}
    print(total)
}}
consume()
""", f"{42 * loops}\n".encode(), b"42\n" * loops),
        "whole-text-join-frames": Case(f"""
noinline measure(tainted str first, str middle, str last) {{
    text = first + middle + last
    saved = copy(text)
    text += ":" + first
    if text.startswith(saved) && text.endswith(first) {{ return 1 }}
    return 0
}}
consume() {{
    text = read_line(stdin)
    wrap int total = 0
    for i in 1..{loops} {{ total += (wrap int)measure(text, "-", "suffix") }}
    print(total)
}}
consume()
""", f"{loops}\n".encode(), b"prefix\n"),
        "whole-text-forwarding-frames": Case(f"""
noinline parse_number(tainted str text) {{ return int.parse(text) }}
noinline relay(tainted str text) {{ return parse_number(text) }}
noinline measure(tainted str text) {{ return relay(text) + 1 }}
consume() {{
    text = read_line(stdin)
    wrap int total = 0
    for i in 1..{size} {{ total += (wrap int)measure(text) }}
    print(total & 2147483647)
}}
consume()
""", f"{(size * 43) & 0x7fffffff}\n".encode(), b"42\n"),
        "whole-text-predicate-frames": Case(f"""
noinline classify(tainted str text, str query) {{
    if text.startswith(query) && query in text && text.count(query) == 2 {{ return 1 }}
    return 0
}}
consume() {{
    text = read_line(stdin)
    wrap int total = 0
    for i in 1..{size} {{ total += (wrap int)classify(text, "ab") }}
    print(total)
}}
consume()
""", f"{size}\n".encode(), b"ababa\n"),
        "typed-argument-frames": Case(f"""
noinline measure(wrap int n) {{
    values = [n,n+1]
    return values.sum()
}}
consume() {{
    marker = read_line(stdin)
    wrap int total = 0
    for i in 1..{loops} {{ total += measure((wrap int)i) }}
    print(total & 2147483647, marker)
}}
consume()
""", f"{(loops * (loops + 2)) & 0x7fffffff} ok\n".encode(), b"ok\n"),
        "aggregate-memory-forward": Case(f"""
struct Triple {{ wrap int64 a; wrap int64 b; wrap int64 c }}
noinline combine(wrap int64 n) {{ return Triple(n*31, n, n*2) }}
noinline relay(wrap int64 n) {{ return combine(n) }}
consume() {{
    marker = read_line(stdin)
    wrap int64 total = 0
    for i in 1..{size} {{
        item = relay((wrap int64)i)
        total += item.a+item.b+item.c
    }}
    print(total & 2147483647, marker)
}}
consume()
""", f"{(17 * size * (size + 1)) & 0x7fffffff} ok\n".encode(), b"ok\n"),
        "aggregate-memory-results": Case(f"""
struct Triple {{ wrap int64 a; wrap int64 b; wrap int64 c }}
noinline combine(wrap int64 n) {{ return Triple(n*31, n, n*2) }}
consume() {{
    marker = read_line(stdin)
    wrap int64 total = 0
    for i in 1..{size} {{
        item = combine((wrap int64)i)
        total += item.a+item.b+item.c
    }}
    print(total & 2147483647, marker)
}}
consume()
""", f"{(17 * size * (size + 1)) & 0x7fffffff} ok\n".encode(), b"ok\n"),
        "aggregate-mixed-results": Case(f"""
struct Mixed {{ float a; wrap int b; double c }}
noinline combine(wrap int n) {{ return Mixed((float)n, n, (double)n * 0.5) }}
consume() {{
    marker = read_line(stdin)
    wrap int total = 0
    for i in 1..{size} {{
        item = combine((wrap int)i)
        total += (wrap int)item.a + item.b + (wrap int)(item.c * 2.0)
    }}
    print(total & 2147483647, marker)
}}
consume()
""", f"{(3 * size * (size + 1) // 2) & 0x7fffffff} ok\n".encode(), b"ok\n"),
        "aggregate-register-results": Case(f"""
struct Pair {{ wrap int a; wrap int b }}
noinline combine(wrap int n) {{ return Pair(n*31, n) }}
consume() {{
    marker = read_line(stdin)
    wrap int total = 0
    for i in 1..{size} {{
        item = combine((wrap int)i)
        total += item.a+item.b
    }}
    print(total & 2147483647, marker)
}}
consume()
""", f"{(16 * size * (size + 1)) & 0x7fffffff} ok\n".encode(), b"ok\n"),
        "aggregate-register-calls": Case(f"""
struct Pair {{ wrap int a; wrap int b }}
noinline combine(Pair item) {{ return item.a * 31 + item.b }}
consume() {{
    marker = read_line(stdin)
    wrap int total = 0
    for i in 1..{size} {{ total += combine(Pair((wrap int)i, (wrap int)i)) }}
    print(total & 2147483647, marker)
}}
consume()
""", f"{(16 * size * (size + 1)) & 0x7fffffff} ok\n".encode(), b"ok\n"),
        "mixed-scalar-calls": Case(f"""
noinline combine(wrap int a, wrap int b) {{ return a * 31 + b }}
consume() {{
    marker = read_line(stdin)
    wrap int total = 0
    for i in 1..{size} {{ total += combine((wrap int)i, (wrap int)i) }}
    print(total & 2147483647, marker)
}}
consume()
""", f"{(16 * size * (size + 1)) & 0x7fffffff} ok\n".encode(), b"ok\n"),
        "callback-defaults": Case(f"""
run(int offset) {{
    call = (int v, fn(int) -> int panic f = (x) {{ return x + offset }}) {{ return f(v) }}
    int64 total = 0
    for i in 1..{size} {{ total += call(i) }}
    return total
}}
print(run(7))
""", f"{size * (size + 1) // 2 + 7 * size}\n".encode()),
        "scalar-output": Case(f"""
show(list(int) values) {{
    for i in 1..{loops} {{
        value = values[i % 3]
        print(value + i, value < 0, value / 2.0)
    }}
}}
show([3,-7,11])
""", "".join(
            f"{(3, -7, 11)[i % 3] + i} {'true' if i % 3 == 1 else 'false'} {(3, -7, 11)[i % 3] / 2.0}\n"
            for i in range(1, loops + 1)).encode()),
        "packed-list-output": Case(f"""
show(int n) {{
    values = [i % 1234 - 617 for i in 1..n]
    print(values)
}}
show({loops})
""", ("[" + ", ".join(str(i % 1234 - 617) for i in range(1, loops + 1)) + "]\n").encode()),
        "mixed-list-output": Case(f"""
show(int n) {{
    list(int8) low = []
    list(uint16) high = []
    list(bool) flags = []
    for i in 1..n {{
        low.append((int8)(i % 101 - 50))
        high.append((uint16)(i % 1009))
        flags.append(i % 2 == 0)
    }}
    list(float) readings = [1.25, -0.5, 2.75]
    print(low, high, flags, readings, sep="|")
}}
show({loops})
""", ("[" + ", ".join(str(i % 101 - 50) for i in range(1, loops + 1)) + "]|["
      + ", ".join(str(i % 1009) for i in range(1, loops + 1)) + "]|["
      + ", ".join("true" if i % 2 == 0 else "false" for i in range(1, loops + 1))
      + "]|[1.25, -0.5, 2.75]\n").encode()),
        "unicode-methods": Case(f"""
int count = 0
for i in 1..{loops} {{
    utf16 text = "\\u{{a0}}Café\\u{{2028}}déjà\\u{{2003}}"
    count += text.strip().upper().lines().len()
}}
print(count)
""", f"{2 * loops}\n".encode()),
    }


def checked(command, cwd, expected=None, data=None):
    start = time.perf_counter_ns()
    env = dict(os.environ, XDG_CACHE_HOME=str(cwd / 'cache'), XDG_STATE_HOME=str(cwd / 'state'))
    result = subprocess.run(command, cwd=cwd, env=env, input=data, capture_output=True, timeout=120)
    elapsed = (time.perf_counter_ns() - start) / 1e6
    if result.returncode or (expected is not None and result.stdout != expected):
        raise RuntimeError(f"{shlex.join(map(str, command))}: exit {result.returncode}, "
                           f"expected {expected!r}, got {result.stdout[:512]!r}: "
                           f"{result.stderr.decode(errors='replace')[:1000]}")
    return elapsed


def peak_rss(timer, label, command, cwd, expected=None, data=None):
    if not timer:
        return None
    path = cwd / f"{label}.rss"
    checked([timer, "-f", "%M", "-o", path, *command], cwd, expected, data)
    value = int(path.read_text().strip())
    return value if value > 0 else None


def summarize(samples):
    ordered = sorted(samples)
    quartiles = statistics.quantiles(ordered, n=4, method="inclusive") if len(ordered) > 1 else [0, 0, 0]
    return {"median": statistics.median(ordered), "iqr": quartiles[2] - quartiles[0]}


def paired_ratios(reference, candidate):
    if len(reference) != len(candidate) or not reference or any(value <= 0 for value in reference):
        raise ValueError("paired trials require equal nonempty positive reference samples")
    return summarize([actual / baseline for baseline, actual in zip(reference, candidate)])


def round_robin(compilers, repeat, trial):
    for i in range(repeat):
        order = compilers if i % 2 == 0 else list(reversed(compilers))
        for label, _ in order:
            yield label, trial(label)


def measure_case(compilers, case, root, repeat, timer, target, alternative_reference=False):
    directories = {label: root / label for label, _ in compilers}
    paths, cold, warm, runtime, metrics = {}, {}, {}, {}, {}
    for label, compiler in compilers:
        work = directories[label]
        work.mkdir(parents=True)
        source = case.reference_source if label == "reference" and alternative_reference and case.reference_source is not None else case.source
        (work / "main.q").write_text(source, encoding="utf-8")
        paths[label] = work / "image"
        base = [compiler, "build", f"--target={target}", "-o", paths[label]]
        cold[label] = [*base, "--no-cache", "-j1"]
        warm[label] = [*base, "-j4"]
        runtime[label] = [paths[label]]
        metrics[label] = {}
        checked(cold[label], work)
        expected_image = paths[label].read_bytes()
        checked(warm[label], work)
        checked(warm[label], work)
        if paths[label].read_bytes() != expected_image:
            raise AssertionError(f"{label}: unchanged warm and cold binary bytes differ")
        checked(runtime[label], work, case.expected, case.stdin)
        metrics[label]["binary_bytes"] = len(expected_image)
        metrics[label]["binary_sha256"] = hashlib.sha256(expected_image).hexdigest()
    phases = [
        ("cold_compile_ms", cold, None), ("warm_compile_ms", warm, None),
        ("runtime_ms", runtime, case.expected)
    ]
    for name, commands, expected in phases:
        samples = {label: [] for label, _ in compilers}
        for label, value in round_robin(
                compilers, repeat, lambda key: checked(commands[key], directories[key], expected, case.stdin if expected is not None else None)):
            samples[label].append(value)
        for label, values in samples.items():
            metrics[label][name] = {**summarize(values), "samples": values}
        if "reference" in samples and "candidate" in samples:
            metrics["candidate"][name]["paired_ratio"] = paired_ratios(samples["reference"], samples["candidate"])
    for label, _ in compilers:
        work = directories[label]
        metrics[label]["compile_peak_rss_kib"] = peak_rss(timer, "compile", cold[label], work)
        metrics[label]["peak_rss_kib"] = peak_rss(timer, "runtime", runtime[label], work, case.expected, case.stdin)
    return metrics


def value(metrics, key):
    result = metrics[key]
    return result["median"] if isinstance(result, dict) else result


def regressions(metrics, budgets):
    failures = []
    for key, allowance in budgets.items():
        if allowance is None:
            continue
        baseline = value(metrics["reference"], key)
        actual = value(metrics["candidate"], key)
        if baseline is None or actual is None:
            failures.append(f"{key}: requested budget but a measurement is unavailable")
        elif actual > baseline * (1 + allowance / 100):
            failures.append(f"{key}: {actual:g} exceeds {baseline:g} + {allowance:g}%")
    return failures


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--compiler", type=Path, default=ROOT / "qs")
    parser.add_argument("--reference", type=Path)
    parser.add_argument("--alternative-reference-source", action="store_true", help="use an independently equivalent program for new features unavailable in the reference compiler")
    parser.add_argument("--case", action="append", choices=workloads(2))
    parser.add_argument("--size", action="append", type=int)
    parser.add_argument("--repeat", type=int, default=7)
    parser.add_argument("--target", default="v3", choices=("v1", "v2", "v3", "v4"))
    parser.add_argument("--json", type=Path)
    parser.add_argument("--max-runtime-growth", type=float)
    parser.add_argument("--max-compile-growth", type=float)
    parser.add_argument("--max-rss-growth", type=float)
    parser.add_argument("--max-binary-growth", type=float)
    args = parser.parse_args()
    sizes = args.size or [20000, 2000000]
    if args.repeat < 1 or any(not 1 <= n <= 8000000 for n in sizes):
        parser.error("repeat must be positive and each size must be 1–8000000")
    budgets = {"runtime_ms": args.max_runtime_growth, "cold_compile_ms": args.max_compile_growth,
               "peak_rss_kib": args.max_rss_growth, "binary_bytes": args.max_binary_growth}
    if any(limit is not None and (not args.reference or not 0 <= limit < float("inf"))
           for limit in budgets.values()):
        parser.error("budgets need --reference and a finite nonnegative percentage")
    compilers = [("candidate", args.compiler.resolve())]
    if args.reference:
        compilers.insert(0, ("reference", args.reference.resolve()))
    timer = shutil.which("time")
    report = {"platform": platform.platform(), "machine": platform.machine(),
              "cpus": sorted(os.sched_getaffinity(0)), "target": args.target, "repeat": args.repeat,
              "compilers": dict((label, str(path)) for label, path in compilers),
              "alternative_reference_source": args.alternative_reference_source, "cases": {}}
    failed = False
    with tempfile.TemporaryDirectory() as scratch:
        for size in dict.fromkeys(sizes):
            selected = workloads(size)
            for name in dict.fromkeys(args.case or selected):
                key = f"{name}:{size}"
                metrics = measure_case(compilers, selected[name], Path(scratch) / key,
                                       args.repeat, timer, args.target, args.alternative_reference_source)
                report["cases"][key] = metrics
                for label, row in metrics.items():
                    print(f"{key:32} {label:9} {value(row, 'runtime_ms'):9.3f} ms run "
                          f"{value(row, 'cold_compile_ms'):9.3f} ms cold "
                          f"{value(row, 'warm_compile_ms'):9.3f} ms warm "
                          f"{str(row['peak_rss_kib'] or '-'):>7} KiB RSS "
                          f"{row['binary_bytes']:7} bytes", flush=True)
                if args.reference:
                    for failure in regressions(metrics, budgets):
                        print(f"{key}: {failure}", flush=True)
                        failed = True
    if args.json:
        args.json.write_text(json.dumps(report, indent=2, sort_keys=True) + "\n")
    return int(failed)


if __name__ == "__main__":
    raise SystemExit(main())
