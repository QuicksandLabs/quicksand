#include "notebook.h"
#include "trial.h"
#include "cache.h"
#include "pipeline.h"
#include "query_data.h"
#include "server_json.h"
#include "unicode.h"
#include <errno.h>
#include <sys/stat.h>

enum { BUNDLE_OUTPUT = 1 << 20 };

static const char *display(Buffer data) {
    Buffer out = {0};
    const char digits[] = "0123456789abcdef";
    for (size_t i = 0; i < data.size;) {
        uint32_t u;
        size_t n = decode_utf8(data.data + i, data.size - i, &u);
        if (!n || (u < 32 && u != '\n' && u != '\t') || (u >= 127 && u < 160) ||
            u == 0x61c || (u >= 0x200b && u <= 0x200f) || (u >= 0x2028 && u <= 0x202e) ||
            (u >= 0x2066 && u <= 0x2069)) {
            unsigned byte = data.data[i++];
            char escaped[] = {'\\', 'x', digits[byte >> 4], digits[byte & 15]};
            append(&out, escaped, sizeof(escaped));
        } else {
            append(&out, data.data + i, n);
            i += n;
        }
    }
    return q_finish(&out);
}

static const char *source_digest(Source *source) {
    return digest_hex(digest(source->bytes, source->length));
}

static Buffer bundle_text(Program *p, const char *output) {
    Buffer data = {0};
    q_write(&data, "{\"version\":1,\"source_digest\":");
    json_quote(&data, source_digest(&p->root->source));
    q_write(&data, ",\"compiler_digest\":");
    json_quote(&data, compiler_identity(p, false));
    q_write(&data, format(",\"target\":{\"platform\":\"linux-amd64\",\"level\":%u,\"cpu\":\"%s\","
                          "\"explicit\":%s%s},\"proof_budget\":%u,\"written_budget\":%u,\"seeds\":[],\"inputs\":[",
                          p->cpu, machine_name(p->model), p->explicit_target ? "true" : "false",
                          p->numa_target ? ",\"numa\":true" : "", p->proof_budget, p->written_budget));
    for (Module *m = p->modules; m; m = m->next) {
        if (m != p->modules) append(&data, ",", 1);
        const char *leaf = strrchr(m->source.path, '/');
        q_write(&data, "{\"file\":");
        json_quote(&data, leaf ? leaf + 1 : m->source.path);
        q_write(&data, ",\"digest\":");
        json_quote(&data, source_digest(&m->source));
        append(&data, "}", 1);
    }
    q_write(&data, "],\"output_digest\":");
    json_quote(&data, digest_hex(digest(output, strlen(output))));
    q_write(&data, ",\"output\":");
    json_quote(&data, output);
    q_write(&data, "}\n");
    return data;
}

int notebook_capture(Program *program, Buffer image, const char *bundle) {
    struct stat st;
    if (!lstat(bundle, &st) || errno != ENOENT) fatal("notebook output bundle path already exists or is inaccessible");
    Buffer output = {0};
    int status = program->trials ? run_trial_capture(program, image, &output, BUNDLE_OUTPUT) :
                                  run_capture(image, &output, BUNDLE_OUTPUT);
    if ((output.size && fwrite(output.data, 1, output.size, stdout) != output.size) || fflush(stdout))
        fatal("cannot write notebook output");
    if (!status) write_new(bundle, bundle_text(program, display(output)), NULL, (Buffer){0});
    return status;
}

static const char *recorded_text(Program *p, Source *source, Source *bundle) {
    JsonDoc doc;
    if (!json_parse(&doc, bundle->bytes, bundle->length)) {
        json_free(&doc);
        fatal("invalid notebook output bundle");
    }
    const char *key = json_string(doc.root, "source_digest");
    const char *output = json_string(doc.root, "output");
    const Json *target = json_get(doc.root, "target");
    const Json *fixed = json_get(target, "explicit");
    const Json *numa = json_get(target, "numa");
    const char *cpu = json_string(target, "cpu");
    bool valid = key && output && strlen(output) <= 4 * BUNDLE_OUTPUT && (!numa || numa->type == JSON_BOOL) &&
                 json_number(target, "level", &p->cpu) && p->cpu >= 1 && p->cpu <= 4 &&
                 cpu && (p->model = machine_model(cpu)) != UINT32_MAX && fixed && fixed->type == JSON_BOOL &&
                 json_number(doc.root, "proof_budget", &p->proof_budget) && p->proof_budget <= MAX_PROOF_BUDGET &&
                 json_number(doc.root, "written_budget", &p->written_budget) &&
                 (p->written_budget == p->proof_budget ||
                  (p->proof_budget == DEFAULT_PROOF_BUDGET && p->written_budget == DEFAULT_WRITTEN_BUDGET));
    const char *result = NULL;
    if (valid && !strcmp(key, source_digest(source))) {
        p->explicit_target = fixed->number != 0;
        p->numa_target = numa && numa->number;
        result = slice(output, strlen(output));
    }
    json_free(&doc);
    return result;
}

static bool inputs(Program *p, Source *source) {
    p->no_cache = true;
    p->jobs = 1;
    Failure *failure = allocate(sizeof(Failure));
    Failure *previous = catch_errors(failure);
    if (setjmp(failure->resume)) {
        catch_errors(previous);
        return false;
    }
    p->root = parse(p, source->path, NULL);
    catch_errors(previous);
    return true;
}

const char *notebook_record(Source *source, const char *path) {
    Source bundle = read_source(path);
    Program *p = allocate(sizeof(Program));
    const char *text = recorded_text(p, source, &bundle);
    if (!text || !inputs(p, source)) return NULL;
    Buffer expected = bundle_text(p, text);
    if (bundle.length != expected.size || memcmp(bundle.bytes, expected.data, expected.size)) return NULL;
    return text;
}
