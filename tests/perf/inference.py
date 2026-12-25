import argparse
from pathlib import Path
import random
import statistics
import sys
import subprocess
import tempfile
import time


def workloads(scale):
    return {
        "repeated scalar calls": "id(x) { return x }\n" +
        "\n".join(f"print(id({n}))" for n in range(900 * scale)),
        "runtime branch": "pick(flag, a, b) { return a if flag else b }\n"
        "flag = int.parse(read_line(stdin)) != 0\n" +
        "\n".join(f"print(pick(flag, {n}, {n + 1}))" for n in range(500 * scale)),
        "record projections": "get(row) { return row.id }\n" +
        "\n".join(f"class Item{n} {{ int id; bool valid }}\nprint(get(Item{n}({n}, true)))"
                  for n in range(min(48 * scale, 60))),
        "nested generic constructors": "generic T\nstruct Box { T item }\n"
        "generic T\nstruct Envelope { Box(T) content; T key }\n"
        "generic T\nstruct Pair { T first; T second }\n"
        "make(box,key) { return Envelope(box,key) }\n"
        "pair(x) { return Pair(1,x) }\n" +
        "\n".join(f"print(make(Box({n}), {n}).content.item, pair({n}).first)"
                  for n in range(180 * scale)),
        "open generic tables": "generic K,V\ndict(K,V) err singleton(K key,V value) {mut dict(K,V) out=dict(K,V)(); out[key]=value; return out}\n"
        "generic K,V\nlookup(dict(K,V) items,K key,V fallback) {return items[key] ?? fallback}\n" +
        "\n".join(f"print(lookup(singleton({n},{n+1}),{n},0))" for n in range(180*scale)),
        "fixed generic parameters": "generic T,N\nfirst(T xs[N]) { return xs[0] }\n"
        "generic N\nlength(int xs[N], n=N) { return n }\n"
        "call(int n) { return first([n,n+1,n+2]),length([n,n+1,n+2]) }\n" +
        "\n".join(f"print(call({n}))" for n in range(180 * scale)),
        "lexical lambda defaults": "make(int offset) { return (int x,y=offset+x) { return x+y } }\n"
        "inspect(int offset) { let next=(int x,step=offset) { return x+step }; let id=(x) { return x }; "
        "return next(3),next(3,step=7),id(1),id(true),make(offset)(2) }\n" +
        "\n".join(f"print(inspect({n}))" for n in range(180 * scale)),
        "higher-order callable applications": "use(f) { return f(2)+1, 0 if f(true) else 1 }\n"
        "apply_one(f,x) { return f(x) }\n"
        "make(int offset) { return (int x,step=offset+x) {return x+step} }\n"
        "run(int offset) { let identity=(x) {return x}; return use(identity),apply_one(make(offset),3) }\n" +
        "\n".join(f"print(run({n}))" for n in range(180 * scale)),
        "dependent fixed locals": "generic N\npad(str[N] text) { char bytes[N+1]=text; return bytes,N }\n"
        "generic N\nscratch(int xs[N]) { int values[floordiv(N*2,2)]=xs; return values[0],sizeof values }\n" +
        '\n'.join(f'print(pad("item{n}"),scratch([{n}, {n+1}, {n+2}]))' for n in range(180 * scale)),
        "fixed text capacities": 'generic N\ndescribe(str[N] text) { return N,text.len(),sizeof text }\n'
        'generic N\nwide(utf16[N] text) { return N,text.len() }\n'
        'generic N\nstruct Label { str[N] text }\n'
        'generic N\ncapacity(Label(N) item) { return N }\n' +
        '\n'.join(f'print(describe("item{n}"),wide("A𐐨"),capacity(Label("item{n}")))' for n in range(180 * scale)),
        "size-generic records": "generic T,N\nstruct Packet { T items[N] }\n"
        "generic T,N\nlength(Packet(T,N) p) { return N }\n"
        "generic T,N\nfirst(Packet(T,N) p) { return p.items[0] }\n"
        "make(int n) { return Packet([n,n+1,n+2]) }\n" +
        "\n".join(f"print(length(make({n})), first(make({n})))" for n in range(160 * scale)),
        "typed rest and tuple spreads": "rest(int ...xs) { return xs.sum() }\n"
        "combine(int a, int b, int c) { return a+b+c }\n"
        "relay(list(int) xs) { return rest(3,...xs,7) }\n"
        "pair(int x, int y) { let values=(x,y); return combine(1,...values) }\n" +
        "\n".join(f"print(relay([{n},{n+1}]),pair({n},{n+1}))" for n in range(180 * scale)),
        "implicit and named output bindings": "relay(value) { item=value; other,flag=(item,true); return other if flag else item }\n"
        "(int lo,int hi) bounds(int n) { lo=0; if n>0 { hi=n; return }; hi=0 }\n" +
        "\n".join(f"print(relay({n}),bounds({n}))" for n in range(180 * scale)),
        "task result constraints": "identity(x) { return x }\n"
        "pair(int n) { a=spawn identity(n); b=spawn identity(true); return await a,await b }\n"
        "apply (sched=Scheduler()) {\n" +
        "\n".join(f"print(pair({n}))" for n in range(120 * scale)) + "\n}",
        "computed named tuple spreads": "options(int n) { return (step=n,value=2) }\n"
        "combine(int value,int step=9) { return value*10+step }\n"
        "forward(opts) { return combine(...opts,value=7) }\n"
        "run(int n) { let pair=options(n); return pair.step,forward(pair),combine(...options(n),value=8) }\n" +
        "\n".join(f"print(run({n}))" for n in range(180 * scale)),
        "chains of named calls": "id(x) { return x }\n" +
        "\n".join(f"relay{n}(x) {{ return id(id(x)) }}\nprint(relay{n}({n}))"
                  for n in range(180 * scale)),
        "immutable local bindings": "pick(flag, a, b) { let x = a if flag else b; let y = x; return y }\n"
        "flag = int.parse(read_line(stdin)) != 0\n" +
        "\n".join(f"print(pick(flag, {n}, {n + 1}))" for n in range(500 * scale)),
        "early and final returns": "pick(flag, a, b) { if flag { return a }; return b }\n"
        "flag = int.parse(read_line(stdin)) != 0\n" +
        "\n".join(f"print(pick(flag, {n}, {n + 1}))" for n in range(500 * scale)),
        "mutual recursion": "pick(flag, x) { if flag { return x }; return relay(true, x) }\n"
        "relay(flag, x) { return pick(flag, x) }\n"
        "flag = int.parse(read_line(stdin)) != 0\n" +
        "\n".join(f"print(pick(flag, {n}))" for n in range(350 * scale)),
        "imported positional calls": '#import "helper.q" as helper\n'
        "pick(flag, a, b) { return helper.select(flag, a, b) }\n"
        "flag = int.parse(read_line(stdin)) != 0\n" +
        "\n".join(f"print(pick(flag, {n}, {n + 1}))" for n in range(350 * scale)),
        "mutable local stores": "pick(flag, a, b) { mut x = a; if flag { x = b }; return x }\n"
        "flag = int.parse(read_line(stdin)) != 0\n" +
        "\n".join(f"print(pick(flag, {n}, {n + 1}))" for n in range(400 * scale)),
        "annotated scalar storage": "pick(bool flag, int a, int b) { mut int x = a; if flag { x = b }; return x }\n"
        "flag = int.parse(read_line(stdin)) != 0\n" +
        "\n".join(f"print(pick(flag, {n}, {n + 1}))" for n in range(400 * scale)),
        "large flat constraint graph": "grow(bool skip, wrap int x) { if !skip {\n" +
        "\n".join(f"x += {n}" for n in range(721 * scale)) + "\n}; return x }\nprint(grow(true,3),grow(false,7))",
        "many instantiated call constraints": "\n".join(
            [f"noinline step{n}(int x) {{ return x+{n} }}" for n in range(min(1024 * scale, 2048))] +
            ["main() {", "x=0"] + [f"x += step{n}(0)" for n in range(min(1024 * scale, 2048))] + ["print(x)", "}"]),
        "many distinct functions": "\n".join(f"choose{n}(flag, a, b) {{ return a if flag else b }}\n"
                                               f"print(choose{n}(true, {n}, {n + 1}))"
                                               for n in range(180 * scale)),
    }


def composite_recursion_workloads(scale):
    templates = (
        ("recursive list inputs", "int panic ", """
{fn}(list(int) xs,int n) {{
    if n > 0 {{ return xs[n-1] + {fn}(xs,n-1) }}
    return 0
}}
print({fn}([1,2,3],3))
"""),
        ("recursive text results", "str err panic ", """
{fn}(str text,int n) {{
    if n > 0 {{ return text + {fn}(text,n-1) }}
    return ""
}}
print({fn}("ab",3))
"""),
        ("recursive collection results", "list(int) err panic ", """
{fn}(list(int) xs,int n) {{
    if n > 0 {{
        mut tail = {fn}(xs,n-1)
        tail.append(xs[n-1])
        return tail
    }}
    let list(int) empty = []
    return empty
}}
print({fn}([1,2,3],3))
"""),
    )
    result = {}
    for name, annotation, template in templates:
        inferred, explicit = [], []
        for index in range(60 * scale):
            function = "recursive" + str(index)
            source = template.format(fn=function).lstrip()
            inferred.append(source)
            explicit.append(annotation + source)
        result[name] = ("\n".join(explicit), "\n".join(inferred))
    prefix = "int panic plus(int x) { return x+1 }\nbool positive(int x) { return x>0 }\n"
    explicit, inferred = [prefix], [prefix]
    for index in range(32*scale):
        fn = f"callable_recursive{index}"
        body = (f"{fn}(int n,T x,fn(T) -> U panic f) {{ if n>0 {{ return {fn}(n-1,x,f) }}; return f(x) }}\n"
                f"print({fn}(3,7,plus),{fn}(2,-1,positive))\n")
        explicit.append("generic T,U\nU panic " + body)
        inferred.append("generic T,U\n" + body)
    result["recursive callable results"] = ("\n".join(explicit), "\n".join(inferred))
    prefix = "generic K,V\ndict(K,V) err singleton(K key,V value) {mut dict(K,V) out=dict(K,V)(); out[key]=value; return out}\n"
    explicit, inferred = [prefix], [prefix]
    for index in range(32*scale):
        fn=f"table_recursive{index}"
        body=(f"{fn}(int n,K key,V value) {{if n>0 {{return {fn}(n-1,key,value)}}; return singleton(key,value)}}\n"
              f"print({fn}(3,7,8)[7]??0,{fn}(2,1,true)[1]??false)\n")
        explicit.append("generic K,V\ndict(K,V) err panic " + body)
        inferred.append("generic K,V\n" + body)
    result["recursive generic table results"] = ("\n".join(explicit), "\n".join(inferred))
    return result


def compare(qs, reference, work, repeats, scale, composite=False, allow_code_change=False):
    rng = random.Random(781991)
    source = work / "main.q"
    (work / "helper.q").write_text("select(flag, a, b) { return a if flag else b }\n")
    cases = composite_recursion_workloads(scale) if composite else workloads(scale)
    for name, text in cases.items():
        texts = text if composite else (text, text)
        times = ([], [])
        images = {}
        for trial in range(repeats + 3):
            order = [0, 1]
            rng.shuffle(order)
            for mode in order:
                compiler = qs if mode or reference is None else reference
                options = ["--no-type-seed"] if not mode and reference is None else []
                image = work / f"image-{mode}"
                source.write_text(texts[mode] + "\n")
                start = time.monotonic_ns()
                result = subprocess.run([compiler, "build", "--no-cache", "-j1", *options, source, "-o", image],
                                        cwd=work, capture_output=True, timeout=60)
                elapsed = (time.monotonic_ns() - start) / 1e6
                if result.returncode:
                    raise SystemExit(result.stderr.decode())
                output = image.read_bytes()
                if mode not in images:
                    images[mode] = output
                elif output != images[mode]:
                    raise SystemExit(f"{name}: non-deterministic artifact in mode {mode}")
                if trial >= 3:
                    times[mode].append(elapsed)
        if images[0] != images[1]:
            if not allow_code_change:
                raise SystemExit(f"{name}: executable bytes differ between inference modes")
            # Cross-version optimization may legitimately change code. Preserve
            # strict byte identity for same-compiler inference comparisons,
            # and verify both observed branch inputs before reporting changes.
            for data in (b"0\n", b"1\n"):
                outputs = [subprocess.run([work / f"image-{mode}"], input=data, cwd=work,
                                          capture_output=True, timeout=10) for mode in (0, 1)]
                if any(out.returncode for out in outputs) or outputs[0].stdout != outputs[1].stdout or outputs[0].stderr != outputs[1].stderr:
                    raise SystemExit(f"{name}: changed executable behavior for input {data!r}")
            binary = f"{len(images[0])} → {len(images[1])} bytes, output parity"
        else:
            binary = f"{len(images[0])} identical bytes"
        before, after = (statistics.median(t) for t in times)
        ranges = " / ".join(f"{min(t):.2f}–{max(t):.2f}" for t in times)
        print(f"{name}: {before:.2f} → {after:.2f} ms ({(after / before - 1) * 100:+.1f}%), "
              f"range {ranges} ms, {binary}")


def callable_contract_workloads(scale):
    # Distinct closures exercise per-instantiation generic callback constraints,
    # including two result types and defaulted callable arguments.
    calls = []
    for n in range(min(48 * scale, 60)):
        body = f"x+{n}" if n % 2 == 0 else f"x>{n}"
        calls.append(f"print(apply({n}, (int x) {{ return {body} }}))")
    calls.extend(f"print(apply({n}, shift))" for n in range(60 * scale))
    direct = ("generic T,U\napply(T x, fn(T) -> U panic f) { return f(x) }\n"
              "int panic shift(int x,int by=3) { return x+by }\n" + "\n".join(calls))
    nested = ("generic T\nchain(list(fn(T) -> T panic) fs, fn(T) -> T panic last, T x) {\n"
              "mut list(fn(T) -> T panic) stages=[]; for f in fs { stages.append(f) }; stages.append(last); mut v=x; "
              "for f in stages { v=f(v) }; return v }\n"
              "inc(int n) { return n+1 }\nflip(bool b) { return !b }\n"
              "let list(fn(int) -> int panic) ints=[inc]\n"
              "let list(fn(bool) -> bool panic) flags=[flip]\n" +
              "\n".join(f"print(chain(ints,inc,{n}),chain(flags,flip,true))" for n in range(180*scale)))
    return {"open callable specializations": ("apply", direct), "generic callable list contracts": ("chain", nested)}


def table_contract_workloads(scale):
    sets = ("generic T\ncombine(set(T) a,set(T) b) { return a.union(b).intersection(a).difference(b) }\n" +
            "\n".join(f'print(combine({{{n},{n+1}}},{{{n+1},{n+2}}}),combine({{"a","b"}},{{"b","c"}}))'
                      for n in range(120 * scale)))
    dictionaries = ("generic K,V\nedit(dict(K,V) source,dict(K,V) more,K key,V fallback) {\n"
                    "mut dict(K,V) result=source; result.update(more); let output=result.pop(key)??fallback; "
                    "result.clear(); return output,result.len() }\n" +
                    "\n".join(f'print(edit({{{n}:{n+1}}},{{{n+1}:{n+2}}},{n+1},0),'
                              'edit({"a":true},{"b":false},"b",true))'
                              for n in range(120 * scale)))
    nested = ("generic T\nread(dict(T,list(T)) d,T key) { return d[key] }\n" +
              "\n".join(f'print(read({{{n}:[{n},{n+1}]}},{n}),read({{"a":["x","y"]}},"a"))'
                        for n in range(120 * scale)))
    return {"generic set algebra": ("combine", sets), "generic table mutation": ("edit", dictionaries),
            "shared key and nested item": ("read", nested)}


def membership_contract_workloads(scale):
    ranges = ("inside(x,lo,hi) { return x in lo..hi }\n"
              "outside(int n) { return n not in 1..4 }\n" +
              "\n".join(f"print(inside({n},1,4),inside({n}.5,1.0,4.0),outside({n}))"
                        for n in range(180*scale)))
    nominal = ("dataclass Grid { int w; int h\n"
               "contains((int,int) p) { return p.0 in 0..w-1 && p.1 in 0..h-1 } }\n"
               "has(c,x) { return x in c }\n" +
               "\n".join(f"print(has(Grid(4,3),({n},1)),has([1,2,3],{n}))" for n in range(180*scale)))
    generators = ("invoice(int n) { let rows=(\"line \"+str(x) for x in 1..n); "
                  "for row in rows { print(row) } }\n" +
                  "\n".join(f"invoice({n%4+1})" for n in range(180*scale)))
    return {"interval membership": ("inside", ranges), "nominal membership": ("has", nominal),
            "stored string generators": ("invoice", generators)}


def compare_callable_contracts(qs, reference, work, repeats, scale, contract_workloads=callable_contract_workloads):
    rng = random.Random(891277)
    source = work / "main.q"
    for name, (function, text) in contract_workloads(scale).items():
        source.write_text(text + "\n")
        modes = [("ordinary", qs, []), ("principal", qs, ["--check-principal", function])]
        if reference is not None:
            modes.insert(0, ("previous ordinary", reference, []))
        images, times = {}, {mode: [] for mode, _, _ in modes}
        for trial in range(repeats + 3):
            order = list(modes); rng.shuffle(order)
            for mode, compiler, options in order:
                image = work / (mode.replace(" ", "-") + ".bin")
                start = time.monotonic_ns()
                result = subprocess.run([compiler, "build", "--no-cache", "-j1", *options, source, "-o", image],
                                        cwd=work, capture_output=True, timeout=60)
                elapsed = (time.monotonic_ns() - start) / 1e6
                if result.returncode: raise SystemExit(result.stderr.decode())
                binary = image.read_bytes()
                if mode in images and binary != images[mode]: raise SystemExit(f"{name}: nondeterministic {mode} image")
                images[mode] = binary
                if trial >= 3: times[mode].append(elapsed)
        if images["ordinary"] != images["principal"]:
            raise SystemExit(f"{name}: principal checking changed executable bytes")
        outputs = [subprocess.run([work / (mode.replace(" ", "-") + ".bin")], cwd=work,
                                  capture_output=True, timeout=10) for mode, _, _ in modes]
        if any(out.returncode or out.stdout != outputs[0].stdout or out.stderr != outputs[0].stderr for out in outputs):
            raise SystemExit(f"{name}: executable behavior differs")
        medians = ", ".join(f"{mode}: {statistics.median(times[mode]):.2f} ms "
                            f"({min(times[mode]):.2f}–{max(times[mode]):.2f})" for mode, _, _ in modes)
        reference_bytes = ""
        if reference is not None:
            previous = images["previous ordinary"]
            reference_bytes = "; previous image identical" if previous == images["ordinary"] else \
                f"; previous image {len(previous)} bytes"
        print(f"{name}: {medians}; {len(images['ordinary'])} byte-identical ordinary/principal image, output parity{reference_bytes}")


def compare_examples(qs, reference, work):
    tests = Path(__file__).resolve().parents[1]
    sys.path.insert(0, str(tests))
    from example_checks import directives

    count = {}
    seeded = {}
    for source in sorted((tests / "examples").rglob("*.q")):
        targets, _ = directives(source.read_text(encoding="utf-8"))
        for target in targets:
            images = []
            for compiler, mode in ((reference, []) if reference else (qs, ["--no-type-seed"]), (qs, [])):
                binary = work / "example-image"
                target_option = [] if target == "x86-64" else [f"--target={target}"]
                command = [compiler, "build", "--no-cache", "-j1", *target_option, *mode, source, "-o", binary]
                result = subprocess.run(command, cwd=work, capture_output=True, timeout=60)
                if result.returncode:
                    if not images and "Requires principal recursive seed" in source.read_text(encoding="utf-8") and                             b"recursive result is unresolved" in result.stderr:
                        images.append(None)
                        continue
                    raise SystemExit(f"{source.name} ({target}): {result.stderr.decode(errors='replace')}")
                images.append(binary.read_bytes())
            if images[0] is None:
                seeded[target] = seeded.get(target, 0) + 1
                continue
            if images[0] != images[1]:
                raise SystemExit(f"{source.name} ({target}): emitted bytes differ between inference modes")
            count[target] = count.get(target, 0) + 1
    result = ", ".join(f"{target}: {n}" for target, n in sorted(count.items()))
    print(f"{sum(count.values())} byte-identical example builds ({result})")
    if seeded:
        print(f"{sum(seeded.values())} additional example builds requiring recursive principal inference")


def main():
    cli = argparse.ArgumentParser(description="Compare two compiler binaries on the same host")
    cli.add_argument("--qs", type=Path, default=Path(__file__).resolve().parents[2] / "qs")
    cli.add_argument("--reference-qs", type=Path, help="Baseline compiler; without this, compare with recursion seeding disabled")
    cli.add_argument("--allow-code-change", action="store_true", help="Cross-version comparisons only: permit code changes with matching execution")
    modes = cli.add_mutually_exclusive_group()
    modes.add_argument("--examples", action="store_true", help="Compare actual examples instead of timing workloads")
    modes.add_argument("--callable-contracts", action="store_true", help="Compare ordinary compilation and checked open generic callable contracts")
    modes.add_argument("--table-contracts", action="store_true", help="Compare ordinary compilation and checked open generic table contracts")
    modes.add_argument("--membership-contracts", action="store_true", help="Compare membership and stored string generator inference")
    modes.add_argument("--composite-recursion", action="store_true",
                       help="Compare composite recursive inference with explicit result annotations")
    cli.add_argument("--repeats", type=int, default=11)
    cli.add_argument("--scale", type=int, choices=(1, 2, 4), default=1)
    args = cli.parse_args()
    if args.allow_code_change and (not args.reference_qs or args.examples):
        cli.error("--allow-code-change requires --reference-qs and executable host workloads")
    if not 3 <= args.repeats <= 100:
        cli.error("--repeats must be 3 through 100")
    with tempfile.TemporaryDirectory(prefix="qs-inference-", dir="/tmp") as name:
        reference = args.reference_qs.resolve() if args.reference_qs else None
        if args.examples:
            compare_examples(args.qs.resolve(), reference, Path(name))
        elif args.callable_contracts or args.table_contracts or args.membership_contracts:
            selected = membership_contract_workloads if args.membership_contracts else table_contract_workloads if args.table_contracts else callable_contract_workloads
            compare_callable_contracts(args.qs.resolve(), reference, Path(name), args.repeats, args.scale, selected)
        else:
            compare(args.qs.resolve(), reference, Path(name), args.repeats, args.scale, args.composite_recursion, args.allow_code_change)


if __name__ == "__main__":
    main()
