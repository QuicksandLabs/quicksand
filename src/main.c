#include "pipeline.h"
#include "incremental.h"
#include "query.h"
#include "server.h"
#include "work.h"
#include "build_diff.h"
#include "explicit.h"
#include "artifact.h"
#include "listing.h"
#include "proof.h"
#include "principal.h"
#include "generic.h"
#include "context.h"
#include "lean.h"
#include "notebook.h"
#include "doc.h"
#include "coverage.h"
#include "trial.h"
#include "sim_settings.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static bool equal(const char *a, const char *b) {
    return !strcmp(a, b);
}

static void usage(void) {
    puts("qs build|run|check|lint|test|lower|layout|bounds|stack|fmt [file.q] [-Werror] [-j workers] [--timings] [--no-cache]\n"
         "   [--target=x86-64-v1|x86-64-v2|x86-64-v3|x86-64-v4|armv8.2-a|rv64gc] [--proof-budget steps]\n"
         "   [--cpu=generic|zen5|alderlake|icelake] [--numa]\n"
         "   build [-o output] [--asm|--layout|--build-record] [--lib shared|archive]   fmt [--check]\n"
         "   qs build --diff [previous..last|REV..REV] [file.q]   local build outcomes\n"
         "   qs explicit [file.q|directory] [--level 1..5] [--constraints|--observed] [--diff|--out DIR|--write]\n"
         "   qs query [--file file.q] [--format table|json|csv|text] [--no-update] SQL [parameters...]\n"
         "   qs serve [--json|--lsp|--daemon] [--root directory] [--file file.q] [-j workers]\n"
         "   qs watch [build options]\n"
         "   qs work graph [--root directory] [--format json|text]\n"
         "   qs notebook tangle file.q.md [-o file.q]   qs notebook run file.q.md [--fresh] [--bundle file]\n"
         "   qs notebook file.q.md [--json|--interactive]   qs notebook run file.q.md --cell name [--plan] [--allow effects]\n"
         "   qs notebook import file.ipynb   qs notebook export file.q.md [--html|--ipynb] [--bundle file] [-o path]\n"
         "   qs test [file.q] [--examples] [--cases n] [--seed n|--fresh-seed|--replay id]\n"
         "   qs fuzz [file.q] [test-name] [--cases n] [--budget time] [--search guided|random] [--report]\n"
         "   qs sim [file.q] [test-name] [(settings)] [--check-determinism] [--report]\n"
         "   qs cover [file.q] [--examples] [--format text|json]\n"
         "   qs doc [file.q] [-o directory]   qs doc file.q.md [-o file.html]\n"
         "   qs build|check|test [member] [--root directory] [--affected --since REV]\n"
         "   qs lower|build|run|check|test [file.q] --inference-all   report analysis without execution\n"
         "   qs check [file.q] [--patch[=file]|--interleave N]\n"
         "   qs prove [--status|--show|--assumptions] [NAME] [--file ENTRY]\n"
         "   qs prove --find PATTERN [--file ENTRY]\n"
         "   qs lean [--export|--check|--conform|--vacuity|--assumptions] [NAME] [--file ENTRY]\n"
         "   qs verify [--compiler] FILE [--file ENTRY] [--evidence BUNDLE]\n"
         "   qs cache clean\n"
         "   qs hints [cpu|size|mem] [file.q]\n"
         "   qs lower --forms [--target=x86-64-vN|aarch64|riscv64]\n"
         "   qs lower --principal FUNCTION [SOURCE.q]\n"
         "   qs check --check-principal FUNCTION [SOURCE.q]\n"
         "Quicksand 0.1 development compiler, Linux amd64, aarch64 and riscv64, unverified, panic=result\n"
         "Default target x86-64-v3 (AVX2, BMI1/2, FMA, LZCNT, MOVBE).\n"
         "Supported subset includes typed functions, scalar arithmetic, strings,\n"
         "packed primitive lists, slices, loops, comprehensions, outcome matching,\n"
         "records, unions, dynamic calls, linear resources, contracts and local imports.");
}

static char *default_output(char *path) {
    size_t n = strlen(path);
    if (n > 2 && equal(path + n - 2, ".q")) return slice(path, n - 2);
    if (notebook_path(path)) return slice(path, n - 5);
    return format("%s.out", path);
}

static void check_output(Program *program, const char *path) {
    struct stat dest, st;
    if (!lstat(path, &dest)) {
        if (!S_ISREG(dest.st_mode)) fatal("refusing to overwrite non-regular file '%s'", path);
        for (Module *m = program->modules; m; m = m->next) {
            if (!stat(m->source.path, &st) && st.st_ino == dest.st_ino && st.st_dev == dest.st_dev)
                fatal("output would overwrite a source file");
        }
    }
}

static char *library_output(char *path, bool shared) {
    char *base = default_output(path);
    char *name = strrchr(base, '/');
    name = name ? name + 1 : base;
    return format("%.*s%s%s.%s", (int)(name - base), base, !strncmp(name, "lib", 3) ? "" : "lib",
                  name, shared ? "so" : "a");
}

unsigned worker_count(int argc, char **argv, int *index) {
    const char *count = argv[*index] + 2;
    if (!*count && *index + 1 < argc) {
        *index += 1;
        count = argv[*index];
    }
    if (!*count || strspn(count, "0123456789") != strlen(count)) fatal("expected a worker count from 1 to 256");
    unsigned long n = strtoul(count, NULL, 10);
    if (!n || n > 256) fatal("expected a worker count from 1 to 256");
    return (unsigned)n;
}

static bool patch_name(const char *path) {
    if (*path == '-') return equal(path, "-");
    const char *ext = strrchr(path, '.');
    if ((ext && equal(ext, ".q")) || notebook_path(path)) return false;
    struct stat st;
    return stat(path, &st) || !S_ISDIR(st.st_mode);
}

static int compile(Program *program, int argc, char **argv) {
    if (argc < 2 || equal(argv[1], "--help") || equal(argv[1], "-h") || equal(argv[1], "help")) {
        usage();
        return argc < 2;
    }
    const char *command = argv[1];
    const char *processor = NULL;
    bool document = equal(command, "doc");
    if (document) {
        for (int i = 2; i < argc; ++i)
            if (notebook_path(argv[i])) return notebook_exchange(argc, argv, true);
    }
    NotebookRun run_options = {0};
    bool notebook = equal(command, "notebook");
    if (notebook) {
        if (argc >= 3 && (equal(argv[2], "import") || equal(argv[2], "export")))
            return notebook_exchange(argc, argv, false);
        if (argc >= 3 && notebook_path(argv[2]) &&
            ((argc == 3 && isatty(STDIN_FILENO) && isatty(STDOUT_FILENO)) ||
             (argc == 4 && equal(argv[3], "--interactive")))) {
            select_target(program, NULL);
            if (program->arch != ARCH_AMD64) fatal("the interactive notebook requires an amd64 target");
            return notebook_editor(program, argv[2]);
        }
        if (argc >= 3 && (equal(argv[2], "run") || equal(argv[2], "tangle"))) {
            ++argv;
            --argc;
            command = argv[1];
        } else {
            command = "run";
            run_options.plan = true;
        }
    }
    bool tangle = notebook && equal(command, "tangle");
    program->notebook_tests = notebook && !tangle;
    if (equal(command, "work")) return work_graph(program, argc, argv);
    if (equal(command, "serve")) {
        select_target(program, NULL);
        return serve(program, argc, argv);
    }
    if (equal(command, "watch")) return watch(program, argc, argv, compile);
    if (equal(command, "cache")) {
        if (argc != 3 || !equal(argv[2], "clean")) fatal("expected qs cache clean");
        cache_clean();
        return 0;
    }
    if (equal(command, "--version") || equal(command, "version")) {
        puts("qs 0.1-dev linux-amd64 unverified");
        return 0;
    }
    bool verify = equal(command, "verify"), compiler_proof = false;
    const char *candidate_path = NULL, *evidence = NULL;
    bool prove = equal(command, "prove");
    bool lean = program->lean_model = equal(command, "lean");
    const char *proof_mode = NULL, *selector = NULL, *principal = NULL, *principal_check = NULL;
    bool fmt = equal(command, "fmt") || tangle;
    bool annotate = equal(command, "explicit");
    ExplicitOptions explicit_options = {0};
    WorkOptions work = {0};
    bool dry_run = false, shared = false;
    unsigned interleave = 0;
    bool build = equal(command, "build"), assembly = false, file_layout = false, record = false;
    bool simulation = equal(command, "sim");
    bool fuzzing = equal(command, "fuzz") || simulation;
    bool covering = equal(command, "cover") || fuzzing;
    if (fuzzing) {
        program->trial_options = allocate(sizeof(TrialOptions));
        program->trial_options->sim = simulation;
        program->trial_options->fuzz = true;
        program->trial_options->guided = !simulation;
    }
    bool testing = equal(command, "test") || covering || program->notebook_tests;
    bool hint = equal(command, "hints");
    const char *topic = NULL;
    bool layout = equal(command, "layout");
    bool lower = lean || prove || hint || layout || equal(command, "lower") || equal(command, "bounds") || equal(command, "stack");
    bool forms = false, inference_report = false, inference_all = false;
    bool check = equal(command, "check") || equal(command, "lint");
    program->querying = equal(command, "query");
    program->proof_report = prove || program->querying;
    if (!fmt && !build && !verify && !annotate && !document && !testing &&
        !lower && !check && !program->querying && !equal(command, "run"))
        fatal("unknown command '%s', see qs --help", command);
    program->testing = testing;
    program->proof_budget = DEFAULT_PROOF_BUDGET;
    program->written_budget = DEFAULT_WRITTEN_BUDGET;
    bool jobs_set = false, model_set = false;
    bool update = true;
    const char *mode = NULL, *sql = NULL, *patch = NULL, *review = NULL;
    const char **params = program->querying ? allocate((size_t)argc * sizeof(*params)) : NULL;
    int param_count = 0;
    char *path = NULL, *output = NULL;
    for (int i = 2; i < argc; ++i) {
        char *arg = argv[i];
        if (program->notebook_tests && notebook_option(&run_options, argc, argv, &i)) continue;
        if (testing && !notebook && trial_option(program, arg, i + 1 < argc ? argv[i + 1] : NULL, &i)) continue;
        if (annotate && explicit_option(&explicit_options, argc, argv, &i)) continue;
        if (!verify && work_option(program, &work, argc, argv, &i)) {
            if (annotate && (work.affected || work.since)) fatal("explicit requires a single source selection");
            continue;
        }
        if (prove && equal(arg, "--find")) {
            if (proof_mode || selector) fatal("expected one proof report mode");
            if (++i == argc || !*argv[i] || !strncmp(argv[i], "--", 2)) fatal("expected a lemma search pattern");
            proof_mode = arg;
            selector = argv[i];
        } else if (prove && (equal(arg, "--show") || equal(arg, "--assumptions") || equal(arg, "--status"))) {
            if (proof_mode) fatal("expected one proof report mode");
            proof_mode = arg;
        } else if (lean && (equal(arg, "--export") || equal(arg, "--check") ||
                            equal(arg, "--conform") || equal(arg, "--vacuity") || equal(arg, "--assumptions"))) {
            if (proof_mode) fatal("expected one Lean operation");
            proof_mode = arg;
        } else if (verify && equal(arg, "--compiler")) {
            if (compiler_proof) fatal("duplicate --compiler");
            compiler_proof = true;
        } else if (verify && equal(arg, "--evidence")) {
            if (evidence || ++i == argc || !*argv[i]) fatal("expected one proof bundle");
            evidence = argv[i];
        } else if ((verify || prove || lean || (testing && !notebook)) && equal(arg, "--file")) {
            if (path || ++i == argc || !*argv[i]) fatal("expected one source entry");
            path = argv[i];
        } else if ((equal(command, "test") || covering) && equal(arg, "--examples")) {
            if (program->examples) fatal("duplicate --examples");
            program->examples = true;
        } else if (equal(arg, "--no-type-seed")) {
            program->skip_type_seed = true;
        } else if (equal(arg, "--require-algebraic-result")) {
            program->require_algebraic_result = true;
            program->explain_type_seed = true;
        } else if ((equal(command, "lower") || build || check || (testing && !covering) || equal(command, "run")) &&
                   (equal(arg, "--inference") || equal(arg, "--inference-all"))) {
            inference_report = true;
            inference_all = equal(arg, "--inference-all");
            program->explain_type_seed = true;
        } else if ((build || check || equal(command, "run")) && equal(arg, "--check-principal")) {
            if (principal_check || ++i == argc || !*argv[i] || argv[i][0] == '-')
                fatal("expected one function name after --check-principal");
            principal_check = argv[i];
        } else if (equal(command, "lower") && equal(arg, "--principal")) {
            if (principal || ++i == argc || !*argv[i] || argv[i][0] == '-')
                fatal("expected one function name after --principal");
            principal = argv[i];
        } else if (equal(command, "lower") && equal(arg, "--forms")) {
            if (forms) fatal("duplicate --forms");
            forms = true;
        } else if (build && (equal(arg, "--asm") || equal(arg, "--layout") || equal(arg, "--build-record"))) {
            if (work.listing) fatal("expected only one of --asm, --layout and --build-record");
            work.listing = arg;
            assembly = equal(arg, "--asm");
            file_layout = equal(arg, "--layout");
            record = equal(arg, "--build-record");
        } else if (build && (equal(arg, "--diff") || !strncmp(arg, "--diff=", 7))) {
            if (review || (arg[6] && !arg[7])) fatal("expected one build comparison");
            review = arg[6] ? arg + 7 : "";
            if (!*review && i + 1 < argc && argv[i + 1][0] != '-' && build_range(argv[i + 1])) review = argv[++i];
        } else if (equal(command, "check") && (equal(arg, "--interleave") || !strncmp(arg, "--interleave=", 13))) {
            if (interleave) fatal("duplicate --interleave");
            const char *value = arg[12] ? arg + 13 : i + 1 < argc ? argv[++i] : "";
            unsigned long n = strspn(value, "0123456789") == strlen(value) ? strtoul(value, NULL, 10) : 0;
            if (!n || n > 1000000) fatal("--interleave expects a schedule limit from 1 to 1000000");
            interleave = (unsigned)n;
            program->no_cache = true;
        } else if (equal(command, "check") && (equal(arg, "--patch") || !strncmp(arg, "--patch=", 8))) {
            if (patch || (arg[7] && !arg[8])) fatal("expected one patch");
            if (arg[7]) patch = arg + 8;
            else patch = i + 1 < argc && patch_name(argv[i + 1]) ? argv[++i] : "-";
        } else if (hint && (equal(arg, "cpu") || equal(arg, "size") || equal(arg, "mem"))) {
            if (topic) fatal("expected one hint topic");
            topic = arg;
        } else if (program->querying && equal(arg, "--no-update")) {
            update = false;
        } else if (program->querying && equal(arg, "--file")) {
            if (path || ++i == argc || !*argv[i]) fatal("expected one query entry file");
            path = argv[i];
        } else if (covering && (equal(arg, "--format") || !strncmp(arg, "--format=", 9))) {
            if (mode) fatal("duplicate coverage format");
            if (arg[8] == '=') mode = arg + 9;
            else if (++i < argc) mode = argv[i];
            if (!mode || (!equal(mode, "text") && !equal(mode, "json"))) fatal("expected coverage format text or json");
        } else if (program->querying && (equal(arg, "--format") || !strncmp(arg, "--format=", 9))) {
            if (mode) fatal("duplicate query format");
            if (arg[8] == '=') mode = arg + 9;
            else if (++i < argc) mode = argv[i];
            if (!mode || !*mode) fatal("expected a query format");
        } else if (program->querying && sql && equal(arg, "--")) {
            while (++i < argc) params[param_count++] = argv[i];
        } else if (equal(arg, "-o") || equal(arg, "--out")) {
            if ((!build && !tangle && !document) || output || ++i >= argc || !*argv[i]) fatal("expected one output path");
            output = argv[i];
        } else if (equal(arg, "--lib")) {
            if ((!build && !annotate && !prove && !hint) || program->library || ++i == argc ||
                (!equal(argv[i], "shared") && !equal(argv[i], "archive")))
                fatal("expected build --lib shared or build --lib archive");
            program->library = true;
            shared = equal(argv[i], "shared");
        } else if (equal(arg, "--numa")) {
            if (program->numa_target) fatal("duplicate NUMA target");
            program->numa_target = true;
        } else if (equal(arg, "--cpu") || !strncmp(arg, "--cpu=", 6)) {
            if (model_set) fatal("duplicate CPU model");
            model_set = true;
            const char *model = arg[5] == '=' ? arg + 6 : ++i < argc ? argv[i] : "";
            program->model = machine_model(model);
            if (program->model == UINT32_MAX) fatal("unknown CPU model '%s'", model);
        } else if (equal(arg, "--target") || !strncmp(arg, "--target=", 9)) {
            if (processor) fatal("duplicate CPU target");
            if (arg[8] == '=') processor = arg + 9;
            else {
                if (++i == argc) fatal("expected CPU target");
                processor = argv[i];
            }
        } else if (equal(arg, "--timings")) program->timings = true;
        else if (equal(arg, "--no-cache")) program->no_cache = true;
        else if (!strncmp(arg, "-j", 2)) {
            if (jobs_set) fatal("duplicate worker count");
            program->jobs = worker_count(argc, argv, &i);
            jobs_set = true;
        } else if (equal(arg, "--proof-budget")) {
            if (++i == argc || !*argv[i] || strspn(argv[i], "0123456789") != strlen(argv[i]))
                fatal("expected an unsigned proof budget");
            unsigned long budget = strtoul(argv[i], NULL, 10);
            if (budget > MAX_PROOF_BUDGET) fatal("proof budget exceeds %u steps", MAX_PROOF_BUDGET);
            program->proof_budget = program->written_budget = (unsigned)budget;
        } else if (equal(arg, "-Werror")) program->warnings_as_errors = true;
        else if (fmt && !tangle && equal(arg, "--check")) dry_run = true;
        else if (equal(arg, "--verified") || equal(arg, "--evidence"))
            fatal("verified builds require a closed binary proof, no output written");
        else if (equal(arg, "--panic=result")) continue;
        else if (program->querying && sql && strncmp(arg, "--", 2)) params[param_count++] = arg;
        else if (arg[0] == '-') fatal("unsupported option '%s'", arg);
        else if (verify) {
            if (candidate_path) fatal("expected one artifact");
            candidate_path = arg;
        } else if ((prove || lean) && !strchr(arg, '/') && (strlen(arg) < 2 || !equal(arg + strlen(arg) - 2, ".q"))) {
            if (selector) fatal("expected one proof selector");
            selector = arg;
        } else if (simulation && arg[0] == '(') {
            sim_options(program->trial_options, arg);
        } else if (fuzzing && (strlen(arg) < 2 || !equal(arg + strlen(arg) - 2, ".q")) &&
                   !strchr(arg, '/')) {
            if (program->trial_options->name || !*arg) fatal("expected one test name");
            program->trial_options->name = arg;
        } else if (program->querying) sql = arg;
        else if (path) fatal("expected a single entry file");
        else path = arg;
    }
    if (principal && forms) fatal("--principal cannot be combined with --forms");
    if (inference_report && (forms || principal || review || patch || interleave || notebook))
        fatal("--inference needs its own analysis report");
    if (program->require_algebraic_result && program->skip_type_seed)
        fatal("--require-algebraic-result conflicts with --no-type-seed");
    if (principal || principal_check || program->skip_type_seed || inference_report || program->require_algebraic_result)
        program->no_cache = true;
    if (notebook && (!path || !notebook_path(path))) fatal("expected a .q.md notebook");
    if (interleave && patch) fatal("--interleave and --patch require separate checks");
    if (program->trial_options && program->trial_options->replay && program->no_cache)
        fatal("--replay requires the authenticated project cache");
    if (run_options.json && !run_options.plan) fatal("--json requires --plan");
    if (run_options.bundle && (run_options.plan || run_options.cell))
        fatal("output bundles require a fresh run of the entire notebook");
    if (run_options.plan || run_options.cell || run_options.expect || run_options.restricted || run_options.bundle)
        program->no_cache = true;
    select_target(program, processor);
    if (program->arch != ARCH_AMD64 && (notebook || covering))
        fatal("notebook and coverage execution require an amd64 target");
    if (forms) {
        native_forms(program);
        if (!path) return 0;
    }
    Buffer candidate = {0};
    if (verify) {
        candidate = verification_input(program, candidate_path, compiler_proof);
        shared = program->artifact.kind == SHARED_LIBRARY;
    }
    if (prove) {
        if (!proof_mode) proof_mode = "--status";
        if (!selector && !path && !program->library && equal(proof_mode, "--assumptions")) {
            struct stat state;
            if (stat("main.q", &state) && errno == ENOENT) return show_proofs(program, proof_mode, NULL);
        }
        program->no_cache = true;
    }
    if (lean) {
        if (!proof_mode) proof_mode = "--export";
        program->proof_report = !equal(proof_mode, "--conform");
        if ((!program->proof_report || equal(proof_mode, "--vacuity")) && selector) {
            program->conformance = allocate(sizeof(Conformance));
            program->conformance->selector = selector;
        }
        if (equal(proof_mode, "--check") && program->no_cache) fatal("lean --check needs the model cache");
    }
    if (review && *review && !path)
        path = program->library ? "lib.q" : "main.q";
    if (!verify && !annotate && (!program->querying || path || work.affected || work.since)) {
        work.inference = inference_report ? (inference_all ? "--inference-all" : "--inference") : NULL;
        bool batch = (build || check || testing) && !covering && !program->trial_options && !notebook && !program->library &&
                     !output && !review && !patch && !interleave && !watching();
        int selected = work_select(program, &work, command, &path, batch);
        if (selected >= 0) return selected;
        if (selected == WORK_CHECK) {
            check = true;
            build = false;
        }
    }
    if (!path && !program->querying) path = program->library ? "lib.q" : "main.q";
    if (annotate) {
        if (program->work_root && *path != '/') path = work_join(program->work_root, path);
        return explicit_source(program, path, &explicit_options);
    }
    struct stat st;
    if (path && !stat(path, &st) && S_ISDIR(st.st_mode)) path = format("%s/%s.q", path, program->library ? "lib" : "main");
    if (covering) return cover_program(program, path, mode);
    if (document) {
        document_program(program, path, output ? output : "docs");
        return 0;
    }
    if (patch) check_patch(path, patch, !program->no_cache, program->work_root);
    if (review) {
        if (work.listing) fatal("cannot combine --diff and %s", work.listing);
        if (output) fatal("build --diff cannot write an output");
        build_diff(program, path, shared, review);
        return 0;
    }
    Buffer image = {0}, declarations = {0};
    if (program->querying) {
        if (!sql || !*sql) fatal("expected a read-only SQL query");
        query_run(program, path, update, sql, mode, param_count, params);
        return 0;
    }
    if (program->library && !output) output = library_output(path, shared);
    if (program->library) program->artifact.kind = shared ? SHARED_LIBRARY : STATIC_ARCHIVE;
    else if (!fmt && !check && !lower) program->artifact.kind = EXECUTABLE;
    if (!fmt) {
        const char *kind = lean ? "lean" : program->notebook_tests ? "notebook" :
                           program->examples ? "test-examples" : testing ? "test" :
                           check ? "check" : lower ? "inspect" : "executable";
        if (program->library) {
            const char *base = strrchr(output, '/');
            kind = format("library-%s-%s", shared ? "shared" : "archive", base ? base + 1 : output);
        }
        cache_open(program, path, kind);
        program->recording = build && (record || program->cache);
    }
    uint64_t before = nanos();
    if (lower || work.listing || patch || program->trial_options || watching() ||
        !restore_result(program, &image, &declarations)) {
        begin_incremental(program);
        program->root = parse(program, path, NULL);
        program->parsing_ns = nanos() - before;
        if (program->notebook_tests) {
            int result = notebook_select(program, &run_options);
            if (result >= 0) return result;
        }
    }
    if (fmt) {
        Source *input = &program->root->source;
        if (tangle) {
            notebook_tangle(input, output);
            return 0;
        }
        Buffer result = formatted(input);
        if (result.size == input->length && (!result.size || !memcmp(result.data, input->bytes, result.size))) return 0;
        if (dry_run) {
            puts(path);
            return 1;
        }
        if (stat(path, &st)) fatal("cannot read permissions for '%s'", path);
        write_buffer(path, result, st.st_mode & 0777);
        return 0;
    }
    if (principal) {
        principal_type(program, principal);
        return 0;
    }
    if (principal_check) program->principal_function = principal_select(program, principal_check);
    if (!program->cache_hit) {
        before = nanos();
        trial_replay_select(program);
        analyze(program);
        if (program->principal_function && !program->principal_function->specializations)
            error(program->principal_function->name, "--check-principal requires a concrete use");
        program->analysis_ns = nanos() - before;
        if (program->notebook_tests) notebook_guard(program, &run_options);
    }
    if (inference_report) {
        unsigned count = 0;
        for (Instance *i = program->instances; i; i = i->next) {
            if ((!i->retained && !i->superseded) || i->function->implicit || i->function->test ||
                (!inference_all && i->function->name->source != &program->root->source)) continue;
            ++count;
            printf("%s: %s result %s\n", i->function->name->text,
                   i->seed_result ? (i->recursive ? "recursive seed" : "algebraic") : "checked", type_string(i->result));
            if (inference_all) {
                Token *name = i->function->name;
                printf("  inference instance: %s:%u:%u\t%s(", name->source->path, name->line, name->column, name->text);
                for (int j = 0; j < i->function->count; ++j) {
                    printf("%s%s", j ? ", " : "", type_string(i->args[j]));
                    uint32_t shape = parameter_shape(i, j);
                    if (shape) printf("[%u]", shape);
                }
                printf(")\t%s\n", context_key(i));
            }
            if (!i->seed_result && i->principal_gap)
                printf("  inference gap: %s\n", i->principal_gap);
        }
        if (inference_all) printf("inference report complete: %u instances\n", count);
        finish_incremental(program);
        return 0;
    }
    bool audit = assembly || file_layout || verify;
#ifdef QS_AUDIT_NATIVE
    audit = true;
#endif
    if (audit) {
        program->listing = allocate(sizeof(Listing));
        program->listing->layout = file_layout;
    }
    if (verify) {
        if (program->library) library_header(program, candidate_path);
        image = program->library ? library_file(program, shared) : executable(program);
        check_listing(program, image, false);
        compare_image(program, candidate, image, evidence);
    }
    if (check) {
        if (interleave) explore_atomics(program, interleave);
        else if (!program->cache_hit && !patch) save_result(program, image, declarations);
        return 0;
    }
    if (lean) return lean_export(program, proof_mode, selector);
    if (prove) return show_proofs(program, proof_mode, selector);
    if (lower) {
        if (hint) hints(program, topic);
        else if (layout) layout_report(program);
        else if (equal(command, "bounds")) bounds(program);
        else if (equal(command, "stack")) stack_report(program);
        else inspect(program);
        finish_incremental(program);
        return 0;
    }
    if (program->library) {
        char *end = strrchr(output, '.');
        if (!end || !equal(end, shared ? ".so" : ".a")) fatal("expected library output ending in %s", shared ? ".so" : ".a");
        char *header = format("%.*s.h", (int)(end - output), output);
        check_output(program, output);
        check_output(program, header);
        if (!program->cache_hit) {
            declarations = library_header(program, output);
            before = nanos();
            image = library_file(program, shared);
            program->encoding_ns = nanos() - before;
            if (audit) check_listing(program, image, assembly);
            if (file_layout) print_layout(program, image);
            if (program->recording) build_capture(program, image, declarations, shared);
            save_result(program, image, declarations);
        }
        write_library(output, image, header, declarations);
    } else {
        if (!program->cache_hit) {
            before = nanos();
            image = executable(program);
            program->encoding_ns = nanos() - before;
            if (audit) check_listing(program, image, assembly);
            if (file_layout) print_layout(program, image);
            if (program->recording) build_capture(program, image, declarations, false);
            if (program->trials) finish_incremental(program);
            else save_result(program, image, declarations);
        }
        if (!build) {
            report_times(program);
            program->timings = false;
            finish_pool(program);
            if (!program->trials) cache_close(program);
            if (run_options.bundle) return notebook_capture(program, image, run_options.bundle);
            if (program->trials) return run_trials(program, image, false);
            return run(image);
        }
        if (!output) output = default_output(path);
        check_output(program, output);
        write_buffer(output, image, 0755);
    }
    if (record) print_build_record(program);
    if (program->recording) build_publish(program, path);
    fprintf(stderr, "qs: %s is an unverified Linux %s development build\n", output, platform_name(program->arch));
    return 0;
}

int main(int argc, char **argv) {
    if (atexit(release_all)) return 1;
    Program *program = allocate(sizeof(Program));
    program->start_ns = nanos();
    program->jobs = available_jobs();
    Failure *failure = allocate(sizeof(Failure));
    catch_errors(failure);
    if (setjmp(failure->resume)) {
        catch_errors(NULL);
        finish_pool(program);
        cache_close(program);
        error(failure->location.source ? &failure->location : NULL, "%s", failure->message);
    }
    int result = compile(program, argc, argv);
    catch_errors(NULL);
    report_times(program);
    finish_pool(program);
    cache_close(program);
    return result;
}
