import json
import re
import shutil
import subprocess

from support import CompilerCase, ROOT


class LeafFrames(CompilerCase):
    def code(self, name, *args):
        asm = self.command("build", "--asm", *args).stdout.decode()
        return re.split(r"(?m)^\S+:$", asm.split(name + ":\n", 1)[1], 1)[0]

    def leaf(self, name):
        text = self.code(name)
        if not re.search(r"<rt_stack_probe(?:_scalar)?>", text):
            stack = self.command("stack").stdout.decode()
            self.assertRegex(stack, rf"(?m)^{re.escape(name)}: .*statically bounded stack guard")
        self.assertNotRegex(text, r"\bcall\b")
        self.assertNotRegex(text, r"<rt_(?:enter|leave|reserve|drop|copy)")
        return text

    def scalar_entries(self, names, lowering):
        # These tests deliberately enter the compiler's private native ABI.
        # Read the actual selected result layout; exercise each return path
        # directly without treating an internal entry as a public C interface.
        declarations = ["typedef struct { unsigned status; uint64_t bits; } RegisterResult;",
                        '_Static_assert(sizeof(RegisterResult) == 16 && offsetof(RegisterResult, bits) == 8, "register result ABI");']
        for name in names:
            pattern = rb"(?:call |noinline )" + name.encode() + rb", typed argument frame ABI[^\n]*, register scalar result"
            match = re.search(pattern + rb"(?:, ([12])-word register arguments)?", lowering)
            if match:
                words = int(match[1]) if match[1] else 0
                signature = ", ".join(["uint64_t"] * words) if words else "Value *"
                arguments = ", ".join(f"packet[{j}]" for j in range(words)) if words else "args"
                unpack = "    const uint64_t *packet = (const uint64_t *)(const void *)args;\n" if words else ""
                declarations.append(f"""extern RegisterResult {name}(State *, Value *, {signature});
static int call_{name}(State *s, Value *out, Value *args) {{
{unpack}    RegisterResult r = {name}(s, 0, {arguments});
    if (!r.status && out) out->bits = r.bits;
    return (int)r.status;
}}""")
            else:
                declarations.append(f"extern int {name}(State *, Value *, Value *);\n#define call_{name} {name}")
        return "\n".join(declarations)

    def test_register_only_constant_span_leaf_exact_pointer_count_abi(self):
        if not shutil.which("cc"):
            self.skipTest("a C compiler is unavailable")
        modes=(("identity","int8","[:]"),("prefix","int16","[:3]"),
               ("suffix","int64","[2:]"),("middle","int","[1:4]"),
               ("empty","uint16","[9:2]"))
        source="\n".join(f"noinline {name}({ty} ...xs) {{ return xs{bounds} }}" for name,ty,bounds in modes)+"\n"
        source+="\n".join(f"print({name}(),{name}(0,1,2,3,4,5,6,7))" for name,_,_ in modes)+"\n"
        self.source(source)
        lowering=self.command("lower").stdout
        self.assertEqual(lowering.count(b"register-only constant span leaf"),10)
        names=[name for name,_,_ in modes]
        entries={}
        for name in names:
            body=self.leaf(name)
            self.assertNotRegex(body,r"\b(?:push|pop)\b")
            self.assertNotIn("[rsp",body)
            self.assertNotIn("[rbx",body)
            entries[name]=int(body.split()[0],16)
        self.native_entries(entries)
        (self.work / "call_span.S").write_text("""
.text
.globl call_span
.type call_span,@function
call_span:
    push %rbx
    mov %rcx,%rbx
    mov %rdx,%rcx
    mov %rsi,%rdx
    xor %esi,%esi
    call *%r8
    mov %rdx,(%rbx)
    mov %rcx,8(%rbx)
    pop %rbx
    ret
.section .note.GNU-stack,"",@progbits
""")
        declarations="\n".join(f"extern void {name}(void);" for name in names)
        (self.work / "span.c").write_text("""
#include "runtime.h"
#include <assert.h>
typedef struct { unsigned char *data; uint64_t length; } Span;
extern unsigned call_span(State *, void *, uint64_t, Span *, void (*)(void));
""" + declarations + """
static unsigned minimum(unsigned a,unsigned b) { return a < b ? a : b; }
int main(void) {
    _Alignas(8) unsigned char data[8*8]={0};
    void (*entries[])(void)={identity,prefix,suffix,middle,empty};
    unsigned starts[]={0,0,2,1,9}, ends[]={8,3,8,4,2}, widths[]={1,2,8,4,2};
    for (unsigned f=0; f<5; ++f) for (unsigned n=0; n<=8; ++n) {
        State state={.stack_limit=MAX_STACK};
        Span out={0};
        unsigned first=minimum(starts[f],n), end=minimum(ends[f],n);
        unsigned count=end > first ? end-first : 0;
        assert(call_span(&state,data,n,&out,entries[f])==OK);
        assert(out.length==count && out.data==data+(count?first*widths[f]:0));
        assert(!state.stack && !state.heap && !state.problem);
    }
    return 0;
}
""")
        subprocess.run(["cc","-std=c17","-O2","-Wall","-Wextra","-Werror",
                        "-I",ROOT/"src","-I",ROOT/"runtime","code.S","call_span.S","span.c","-o","span"],
                        cwd=self.work,check=True,timeout=15)
        subprocess.run([self.work/"span"],check=True,timeout=5)

    def test_native_stack_guards_and_tail_failures(self):
        if not shutil.which("cc"):
            self.skipTest("a C compiler is unavailable")
        source = """kernel(list(int) xs, int k) { return xs[k] }
pinned(list(int) xs, int k) {
    r12d int i = k
    r13d int n = 0
    return xs[i] + n
}
staged(list(int) xs, int k) {
    ebx int i = k
    return xs[i]
}
xs = [37]
for i in -1..2 {
    match kernel(xs,i) { ok(x) => print(x) panic(e) => print(e) }
    match pinned(xs,i) { ok(x) => print(x) panic(e) => print(e) }
    match staged(xs,i) { ok(x) => print(x) panic(e) => print(e) }
}
"""
        names = ["kernel", "pinned", "staged"]
        for threaded in (False, True):
            with self.subTest(threaded=threaded):
                trigger = "t = thread.start(kernel,xs,0,stack=64KiB)\nprint(join(t))\n"
                self.source(source + (trigger if threaded else ""))
                report = self.command("stack").stdout.decode()
                sizes = dict(re.findall(r"(?m)^(\w+): frame (\d+) bytes", report))
                budgets = ", ".join(sizes[name] for name in names)
                lowering = self.command("lower").stdout
                packed = [int(f"call {name}, typed argument frame ABI, packed list arguments".encode() in lowering)
                          for name in names]
                self.assertEqual(packed, [0, 0, 0] if threaded else [1, 1, 1])
                layouts = ", ".join(map(str, packed))
                self.native_entries({name: int(self.leaf(name).split()[0], 16) for name in names})
                (self.work / "guards.c").write_text("""
#include "runtime.h"
#include <assert.h>
""" + self.scalar_entries(names, lowering) + """
int main(void) {
    Entry entries[] = {call_kernel, call_pinned, call_staged};
    size_t sizes[] = {""" + budgets + """};
    unsigned lines[] = {1, 5, 9};
    bool packed[] = {""" + layouts + """};
    int32_t data[] = {37};
    for (unsigned j = 0; j < 3; ++j) {
        size_t size = sizes[j];
        size_t bounds[] = {0, 1, size-1, size, size+1, MAX_STACK, UINT64_MAX};
        for (unsigned framed = 0; framed < 2; ++framed)
        for (unsigned k = 0; k < sizeof(bounds) / sizeof(*bounds); ++k) {
            size_t limit = bounds[k];
            size_t ceiling = framed || limit ? limit : MAX_STACK;
            size_t used[] = {0, 1, ceiling, ceiling+1, ceiling-size, ceiling-size+1, UINT64_MAX};
            for (unsigned n = 0; n < sizeof(used) / sizeof(*used); ++n)
            for (unsigned index = 0; index < 2; ++index) {
                Frame f = {.stack_limit = limit};
                State s = {.stack = used[n], .stack_limit = framed ? 1 : limit, .frame = framed ? &f : 0};
                Value out = {0}, args[2] = {
                    {.bits = (uintptr_t)data, .length = 1, .stride = sizeof(*data)}, {.bits = index}
                };
                size_t total;
                bool exhausted = __builtin_add_overflow(used[n], size, &total) || total > ceiling;
                uint64_t packet[] = {(uintptr_t)data, 1, index};
                int status = entries[j](&s, &out, packed[j] ? (Value *)(void *)packet : args);
                if (exhausted) assert(status == PANIC && s.problem == P_STACK && !out.bits);
                else if (index) assert(status == PANIC && s.problem == P_INDEX && s.line == lines[j] && !out.bits);
                else assert(status == OK && !s.problem && out.bits == 37);
                assert(s.stack == used[n] && s.frame == (framed ? &f : 0) && f.stack_limit == limit);
                assert(!s.heap && data[0] == 37 && args[1].bits == index);
            }
        }
    }
    return 0;
}
""")
                flags = ["-DQS_THREADS"] if threaded else []
                subprocess.run(["cc", "-std=c17", "-O2", "-Wall", "-Wextra", "-Werror", *flags,
                                "-I", ROOT / "src", "-I", ROOT / "runtime", "code.S", "guards.c", "-o", "guards"],
                               cwd=self.work, check=True, timeout=15)
                subprocess.run([self.work / "guards"], check=True, timeout=5)

    def test_native_full_frame_register_and_plain_product_results(self):
        if not shutil.which("cc"):
            self.skipTest("a C compiler is unavailable")
        self.source("""
noinline compute(int n, int divisor) heap(4096) {
    text = "x"*n
    return text.len()+floordiv(n,divisor)
}
noinline pair(int n) heap(0,static) { return n,n+1 }
print(compute(7,2),pair(9),[1])
match compute(7,0) { panic(e) => print(e) }
match compute(100000,1) { err(e) => print(e) }
match pair(2147483647) { panic(e) => print(e) }
""")
        lower = self.command("lower").stdout
        self.assertIn(b"noinline compute, typed argument frame ABI, register scalar result", lower)
        self.assertIn(b"noinline pair, typed argument frame ABI, native word result packet", lower)
        self.command("build", "--no-cache")
        image = (self.work / "main").read_bytes()
        self.command("build", "-j4")
        self.assertEqual(image, (self.work / "main").read_bytes())
        self.assertEqual(self.command("run").stdout, b"10 (9, 10) [1]\nDivisionByZero\nOutOfMemory\nIntegerOverflow\n")
        compute, pair = self.code("compute"), self.code("pair")
        self.assertIn("mov rdx, r13", compute)
        self.assertIn("mov qword [r13+8]", pair)
        for code in (compute,pair):
            self.assertNotIn("<rt_enter>", code)
            self.assertNotIn("<rt_result>", code)
        self.native_entries({"compute": int(compute.split()[0], 16), "pair": int(pair.split()[0], 16)})
        (self.work / "packets.c").write_text("""
#include "runtime.h"
#include <assert.h>
#include <stddef.h>
#include <limits.h>
typedef struct { unsigned status; uint64_t bits; } NativeResult;
_Static_assert(sizeof(NativeResult) == 16 && offsetof(NativeResult,bits) == 8, "register result");
extern NativeResult compute(State *, void *, const uint64_t *);
extern int pair(State *, uint64_t *, const uint64_t *);
int main(void) {
    State s = {.limit=MAX_HEAP,.stack_limit=MAX_STACK};
    uint64_t args[]={7,2};
    NativeResult a=compute(&s,0,args);
    assert(a.status==OK && a.bits==10 && !s.stack && !s.heap && !s.frame);
    args[1]=0;
    a=compute(&s,0,args);
    assert(a.status==PANIC && s.problem==P_ZERO && !s.stack && !s.heap && !s.frame);
    s=(State){.limit=MAX_HEAP,.stack_limit=MAX_STACK};
    args[0]=100000; args[1]=1;
    a=compute(&s,0,args);
    assert(a.status==ERROR && s.problem==E_MEMORY && !s.stack && !s.heap && !s.frame);
    s=(State){.limit=MAX_HEAP,.stack_limit=MAX_STACK};
    uint64_t out[]={11,12,13,14}, n=9;
    assert(pair(&s,out+1,&n)==OK && out[0]==11 && out[1]==9 && out[2]==10 && out[3]==14);
    n=INT_MAX;
    assert(pair(&s,out+1,&n)==PANIC && s.problem==P_OVERFLOW);
    assert(out[0]==11 && out[1]==9 && out[2]==10 && out[3]==14 && !s.stack && !s.heap && !s.frame);
}
""")
        subprocess.run(["cc", "-std=c17", "-O2", "-Wall", "-Wextra", "-Werror",
                        "-I", ROOT / "src", "-I", ROOT / "runtime", "code.S", "packets.c", "-o", "packets"],
                       cwd=self.work, check=True, timeout=15)
        subprocess.run([self.work / "packets"], check=True, timeout=5)

    def test_managed_argument_full_frame_register_result(self):
        self.source("""
noinline measure(list(int) xs, int index) heap(0,static) { return xs[index]+xs.len() }
noinline length(str text, int n) heap(4096) { tmp = "x"*n; return text.len()+tmp.len() }
xs = [37,42]
print(measure(xs,0), length("abc",2),xs)
match measure(xs,2) { panic(e) => print(e) }
match length("abc",100000) { err(e) => print(e) }
print(measure(xs,1),length("a",3))
""")
        report = self.command("lower").stdout
        for name in (b"measure",b"length"):
            self.assertRegex(report, rb"noinline " + name + rb", typed argument frame ABI[^\n]*, register scalar result")
            code = self.code(name.decode())
            self.assertIn("mov rdx, r13", code)
            self.assertNotIn("<rt_result>", code)
        self.command("build", "--no-cache")
        image = (self.work / "main").read_bytes()
        self.command("build", "-j4")
        self.assertEqual(image, (self.work / "main").read_bytes())
        self.assertEqual(self.command("run").stdout, b"39 5 [37, 42]\nOutOfBounds\nOutOfMemory\n44 4\n")
        if not shutil.which("cc"):
            return
        self.native_entries({name: int(self.code(name).split()[0],16) for name in ("measure","length")})
        (self.work / "managed.c").write_text("""
#include "runtime.h"
#include <assert.h>
#include <stddef.h>
#include <string.h>
typedef struct { unsigned status; uint64_t bits; } NativeResult;
_Static_assert(sizeof(NativeResult)==16 && offsetof(NativeResult,bits)==8,"register result");
extern NativeResult measure(State *, void *, const uint64_t *);
extern NativeResult length(State *, void *, const uint64_t *);
int main(void) {
    State s = {.limit=MAX_HEAP,.stack_limit=MAX_STACK};
    int32_t xs[]={37,42};
    uint64_t packet[]={(uintptr_t)xs,2,0};
    NativeResult r=measure(&s,0,packet);
    assert(r.status==OK && r.bits==39 && !s.stack && !s.heap && !s.frame);
    packet[2]=2;
    r=measure(&s,0,packet);
    assert(r.status==PANIC && s.problem==P_INDEX && !s.stack && !s.heap && !s.frame);
    assert(xs[0]==37 && xs[1]==42 && packet[0]==(uintptr_t)xs && packet[1]==2);
    s=(State){.limit=MAX_HEAP,.stack_limit=MAX_STACK};
    struct { size_t length; unsigned char text[4]; } text={3,"abc"};
    uint64_t args[]={(uintptr_t)&text,2};
    r=length(&s,0,args);
    assert(r.status==OK && r.bits==5 && !s.stack && !s.heap && !s.frame);
    args[1]=100000;
    r=length(&s,0,args);
    assert(r.status==ERROR && s.problem==E_MEMORY && !s.stack && !s.heap && !s.frame);
    assert(text.length==3 && !memcmp(text.text,"abc",4) && args[0]==(uintptr_t)&text);
}
""")
        subprocess.run(["cc", "-std=c17", "-O2", "-Wall", "-Wextra", "-Werror",
                        "-I", ROOT / "src", "-I", ROOT / "runtime", "code.S", "managed.c", "-o", "managed"],
                       cwd=self.work, check=True, timeout=15)
        subprocess.run([self.work / "managed"], check=True, timeout=5)

    def test_legacy_argument_packet_does_not_require_legacy_scalar_result(self):
        self.source("""
struct Bag { list(str) items; int n }
noinline score(Bag item,int n) heap(0,static) { return item.items.len()+floordiv(item.n,n) }
b=Bag(["ab","cd"],20)
print(score(b,2),b)
match score(b,0) { panic(e) => print(e) }
print(score(b,4))
""")
        lower=self.command("lower").stdout
        self.assertIn(b"noinline score, register scalar result",lower)
        self.assertNotIn(b"noinline score, typed argument frame ABI",lower)
        code=self.code("score")
        self.assertIn("mov rdx, r13",code)
        self.assertNotIn("<rt_result>",code)
        self.command("build","--no-cache")
        image=(self.work/"main").read_bytes()
        self.command("build","-j4")
        self.assertEqual(image,(self.work/"main").read_bytes())
        self.assertEqual(self.command("run").stdout,b"12 Bag(items=[ab, cd], n=20)\nDivisionByZero\n7\n")
        if not shutil.which("cc"):
            return
        self.native_entries({"score":int(self.code("score").split()[0],16)})
        (self.work/"legacy_input.c").write_text("""
#include "runtime.h"
#include <assert.h>
#include <stddef.h>
#include <string.h>
typedef struct { unsigned status; uint64_t bits; } NativeResult;
_Static_assert(sizeof(NativeResult)==16 && offsetof(NativeResult,bits)==8,"register result");
extern NativeResult score(State *, void *, const Value *);
int main(void) {
    State s={.limit=MAX_HEAP,.stack_limit=MAX_STACK};
    Value cells[2]={0}, args[]={
        {.bits=(uintptr_t)cells,.length=2,.stride=sizeof(Value)}, {.bits=20}, {.bits=2}
    };
    Value saved[3];
    memcpy(saved,args,sizeof args);
    NativeResult r=score(&s,0,args);
    assert(r.status==OK && r.bits==12 && !s.stack && !s.heap && !s.frame);
    assert(!memcmp(saved,args,sizeof args));
    args[2].bits=0;
    r=score(&s,0,args);
    assert(r.status==PANIC && s.problem==P_ZERO && !s.stack && !s.heap && !s.frame);
    assert(!memcmp(saved,args,2*sizeof(Value)) && !args[2].bits);
}
""")
        subprocess.run(["cc","-std=c17","-O2","-Wall","-Wextra","-Werror",
                        "-I", ROOT/"src","-I",ROOT/"runtime","code.S","legacy_input.c","-o","legacy_input"],
                       cwd=self.work,check=True,timeout=15)
        subprocess.run([self.work/"legacy_input"],check=True,timeout=5)

    def test_native_explicit_text_copy_result_entry(self):
        if not shutil.which("cc"):
            self.skipTest("a C compiler is unavailable")
        self.source("""
noinline cut(str a, str b, int end) {
    text = a+b
    return copy(text[1:end])
}
print(cut("abc","def",5))
""")
        self.assertIn(b"noinline cut, typed argument frame ABI, whole-text result",
                      self.command("lower").stdout)
        listing = self.command("build", "--asm", "--no-cache").stdout.decode()
        entry = int(self.code("cut").split()[0], 16)
        drop = int(re.search(r"call 0x([0-9a-f]+) <rt_drop_unique_whole_text>", listing)[1], 16)
        self.assertIn("rt_move_unique_whole_text",listing)
        self.native_entries({"cut": entry, "drop_text": drop})
        (self.work / "slice.c").write_text("""
#include "runtime.h"
#include <assert.h>
#include <string.h>
extern int cut(State *, unsigned char **, const uint64_t *);
extern void drop_text(unsigned char **);
int main(void) {
    struct { size_t length; unsigned char text[4]; } a = {3, "abc"}, b = {3, "def"};
    uint64_t args[] = {(uintptr_t)&a,(uintptr_t)&b,5};
    State state = {.limit = MAX_HEAP, .stack_limit = MAX_STACK};
    unsigned char *out = NULL;
    assert(cut(&state, &out, args) == OK);
    assert(out && whole_text_length(out) == 4);
    assert(!memcmp(whole_text_chars(out), "bcde", 4));
    unsigned char *held = out;
    size_t used = state.heap;
    args[2] = (uint64_t)-1;
    assert(cut(&state, &out, args) == PANIC && state.problem == P_INDEX);
    assert(out == held && whole_text_length(out) == 4 && state.heap == used);
    assert(!state.stack && !state.frame);
    drop_text(&out);
    assert(!out && !state.heap);
    return 0;
}
""")
        subprocess.run(["cc", "-std=c17", "-O2", "-Wall", "-Wextra", "-Werror",
                        "-I", ROOT / "src", "-I", ROOT / "runtime", "code.S", "slice.c", "-o", "slice"],
                       cwd=self.work, check=True, timeout=15)
        subprocess.run([self.work / "slice"], check=True, timeout=5)

    def test_native_borrowed_text_span_entry(self):
        if not shutil.which("cc"):
            self.skipTest("a C compiler is unavailable")
        self.source("""
noinline count_text(str text) { return text.len() }
run(int n) {
    text = "abcde"
    print(count_text(text),count_text(text[1:n]))
}
run(4)
""")
        self.assertIn(b"noinline count_text, typed argument frame ABI, 16-byte borrowed text span",
                      self.command("lower").stdout)
        self.native_entries({"count_text": int(self.leaf("count_text").split()[0], 16)})
        (self.work / "span.c").write_text("""
#include "runtime.h"
#include <assert.h>
""" + self.scalar_entries(["count_text"], self.command("lower").stdout) + """
int main(void) {
    unsigned char data[] = {'a','b',0,'c','d'};
    for (unsigned j = 0; j <= sizeof(data); ++j) {
        State state = {.stack_limit = MAX_STACK};
        Value out = {0};
        uint64_t words[] = {(uintptr_t)(j ? data : 0), j};
        assert(call_count_text(&state,&out,(Value *)(void *)words) == OK);
        assert(out.bits == j && !state.problem && !state.heap && !state.stack);
    }
    return 0;
}
""")
        subprocess.run(["cc", "-std=c17", "-O2", "-Wall", "-Wextra", "-Werror",
                        "-I", ROOT / "src", "-I", ROOT / "runtime", "code.S", "span.c", "-o", "span"],
                       cwd=self.work, check=True, timeout=15)
        subprocess.run([self.work / "span"], check=True, timeout=5)

    def test_native_borrowed_span_static_and_dynamic_stride_words(self):
        if not shutil.which("cc"):
            self.skipTest("a C compiler is unavailable")
        for mixed in (False, True):
            with self.subTest(mixed=mixed):
                # The private entry is called below with arbitrary indices.
                # Keep that input unconstrained at the actual source call.
                self.source("""noinline access_at(list(int) values, int index) { return values[index] }
values = [3,10,19]
index = read_int(stdin)
print(access_at(values[:],index))
""" + ("print(access_at(values,index))\n" if mixed else ""))
                report = self.command("lower").stdout
                self.assertIn(b"packed list arguments", report)
                self.assertNotIn(b"packed dynamic length/stride", report)
                self.native_entries({"access_at": int(self.leaf("access_at").split()[0], 16)})
                (self.work / "span.c").write_text("""
#include "runtime.h"
#include "argument_layout.h"
#include <assert.h>
""" + self.scalar_entries(["access_at"], report) + """
int main(void) {
    int32_t values[] = {3,10,19};
    for (unsigned j = 0; j <= 3; ++j) {
        State state = {.stack_limit = MAX_STACK};
        Value out = {0};
        uint64_t words[] = {(uintptr_t)values, 3, j};
        int status = call_access_at(&state,&out,(Value *)(void *)words);
        if (j == 3) assert(status == PANIC && state.problem == P_INDEX && !out.bits);
        else assert(status == OK && !state.problem && out.bits == (uint64_t)values[j]);
        assert(!state.stack && !state.heap && values[0] == 3 && values[1] == 10 && values[2] == 19);
    }
    return 0;
}
""")
                subprocess.run(["cc", "-std=c17", "-O2", "-Wall", "-Wextra", "-Werror",
                                "-I", ROOT / "src", "-I", ROOT / "runtime", "code.S", "span.c", "-o", "span"],
                               cwd=self.work, check=True, timeout=15)
                subprocess.run([self.work / "span"], check=True, timeout=5)

    def test_borrowed_storage_and_view_strides(self):
        self.output("""first(list(int) xs, int k) { return xs[k] }
walk(list(int) xs) {
    total = 0
    for x in xs { total += x }
    return total
}
read(str name, int k) { return name[k] }
xs = [2, 6, 8, 11, 18]
saved = xs[:]
print(first(xs[:], 2), walk(xs[:]), read("fast", 3))
match first(xs[1:3], 2) { panic(e) => print(e) }
xs[0] = 900
print(first(xs, 0), walk(saved), xs, saved)
""", '8 45 116\nOutOfBounds\n900 45 [900, 6, 8, 11, 18] [2, 6, 8, 11, 18]\n')
        for name in ("first", "walk", "read"):
            text = self.leaf(name)
            self.assertIn("[rbx", text)
            self.assertNotIn("rep movs", text)
        listing=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_snapshot_unique_span>",listing)
        self.assertNotIn(b"<rt_view_packed>",listing)
        self.assertNotIn(b"<rt_copy_slice>",listing)

    def test_pins_spills_and_error_continuation(self):
        self.output("""offset(list(int) xs, int k) {
    r12d int index = k + 1
    r13d int delta = k + 2
    return xs[index] + delta
}
local(list(int) xs, int k) {
    r12d int index = k
    ebx int delta = k + 2
    r13d int extra = 10
    return xs[index] + delta + extra
}
xs = [3, 10, 19]
for k in -1..3 {
    match offset(xs, k) { ok(n) => print(n) panic(e) => print(e) }
    match local(xs, k) { ok(n) => print(n) panic(e) => print(e) }
}
print(xs)
""", "4\nOutOfBounds\n12\n15\n22\n23\nOutOfBounds\n33\nOutOfBounds\nOutOfBounds\n[3, 10, 19]\n")
        self.assertNotIn("rep movs", self.leaf("offset"))
        self.assertNotIn("rep movsq", self.leaf("local"))
        self.assertIn(b"call local, typed argument frame ABI, packed list arguments", self.command("lower").stdout)

    def test_stack_budget_just_below_and_at_each_call(self):
        source = """sum2(int a, int b) { return a+b }
run(int b) stack(LIMIT) { return sum2(5,b) }
match run(11) { ok(x) => print(x) panic(e) => print(e) }
print(sum2(11,1))
"""
        self.source(source.replace("LIMIT", "4096"))
        report = self.command("stack").stdout.decode()
        sizes = {name: int(n) for name, n in re.findall(r"(?m)^(\w+): frame (\d+) bytes", report)}
        boundary = sizes["sum2"] + sizes["run"]
        for extra in (0, -1, 1, -16):
            with self.subTest(extra=extra):
                result = "StackOverflow" if extra < 0 else "16"
                self.output(source.replace("LIMIT", str(boundary + extra)), result + "\n12\n")
                self.leaf("sum2")
                self.assertIn("<rt_reserve>", self.code("run"))

    def test_argument_drops_keep_volatile_counters_only_in_leaf_frames(self):
        source = """lines(str text) {
    total = 0
    for c in text { if c == 10 { total += 1 } }
    return total
}
limited(str text) stack(4096) {
    total = 0
    for c in text { if c == 10 { total += 1 } }
    return total
}
guarded(list(int) xs, int k) {
    assert k != 1
    return xs[k]
}
protected(list(int) xs, int k) {
    match guarded(xs,k) { ok(x) => return x panic(_) => return -1 }
}
test "count input" {
    assert lines("a\\nb\\nc") == 2
    assert limited("a\\nb\\nc") == 2
    assert protected([1,2],1) == -1
}
text = "a\\nb\\nc"
print(lines(text), limited(text), lines(""), limited(""))
for k in 0..2 {
    match guarded([7,8],k) { ok(n) => print(n) panic(e) => print(e) }
    print(protected([7,8],k))
}
"""
        self.output(source, "2 2 0 0\n7\n7\nAssertionFailed\n-1\nOutOfBounds\n-1\n")
        code = self.leaf("lines")
        self.assertNotRegex(code, r"push (?:rbp|r14|r15)\b")
        self.assertRegex(self.leaf("guarded"), r"<rt_fail_code(?:_only)?>")
        self.assertIn("<rt_reserve>", self.code("limited"))
        self.assertIn("<rt_catch_discard>", self.code("protected"))
        self.command("test")
        self.command("cover", "--format=json")
        self.assertEqual(code, self.leaf("lines"))

    def test_mutable_value_arguments_do_not_change_caller(self):
        names = "abcdefghijklmnop"
        params = ", ".join("int " + name for name in names)
        args = ", ".join(map(str, range(len(names))))
        updates = "\n".join(f"{name} += {n}" for n, name in enumerate(names))
        source = f"""work({params}) {{
{updates}
return {" + ".join(names)}
}}
x = [1]
print(work({args}), work({args}), x)
"""
        self.output(source, "240 240 [1]\n")
        self.assertNotIn("rep movsq", self.leaf("work"))
        self.assertIn(b"call work, scalar register ABI", self.command("lower").stdout)

    def test_custom_limits_allocating_and_modifying_bodies_keep_frames(self):
        self.output("""bounded(list(int) xs) heap(0) { return xs[0] }
edit(list(int) xs) { xs[0] += 2; return xs[0] }
grow(list(int) xs) { xs.append(7); return xs.len() }
box(list(int) xs) { return xs }
xs = [5]
print(bounded(xs), edit(copy(xs)), grow(copy(xs)), box(xs), xs)
""", "5 7 2 [5] [5]\n")
        bounded = self.code("bounded")
        self.assertIn("<rt_reserve>", bounded)
        self.assertIn("<rt_leave_empty>", bounded)
        self.assertNotIn("<rt_enter>", bounded)
        self.assertNotIn("<rt_stack_probe>", bounded)
        for name in ("edit", "grow", "box"):
            text = self.code(name)
            self.assertIn("<rt_leave_plain>", text)
            self.assertNotIn("<rt_leave>", text)
            self.assertIn("<rt_enter>", text)
            self.assertNotIn("<rt_stack_probe>", text)

    def test_workers_keep_owned_arguments_alive(self):
        source = """entry(list(int) xs, int i) {
    return xs[i] * 10 + xs.len()
}
for i in 0..32 {
    src = [i, i+1, i+2, i+3]
    t = thread.start(entry, src[:], 2, stack = 64KiB)
    src[1] = 40
    print(join(t), src[1])
}
"""
        self.output(source, "".join(f"{(i+2)*10+4} 40\n" for i in range(33)))
        self.leaf("entry")

    def test_coverage_and_profile_cache_with_borrowed_arguments(self):
        source = """item(list(int) xs) target(v3,default) { return xs[0] }
test "singleton" { assert item([13]) == 13 }
test "empty" {
    match item([]) { ok(x) => assert false panic(e) => print(e) }
}
print(item([9]))
"""
        self.source(source)
        self.command("build", "-j1")
        path = self.work / "main"
        raw = path.read_bytes()
        before = self.code("item", "-j4")
        self.assertIn("<rt_stack_probe>", before)
        report = json.loads(self.command("cover", "--format=json").stdout)
        entries = [r for r in report["coverage"] if r["kind"] == "instance" and r["name"] == "item"]
        self.assertEqual(sum(r["hits"] for r in entries), 2)
        self.assertEqual(self.code("item", "-j2", "--no-cache"), before)
        self.assertEqual(path.read_bytes(), raw)
        self.assertEqual(subprocess.check_output([path], timeout=5), b"9\n")
