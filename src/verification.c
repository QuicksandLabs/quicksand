#include "artifact.h"
#include "unit.h"
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

ImageSource image_source(Program *p) {
    return (ImageSource){p->instances, p->exports, (unsigned)p->instance_count, unit_storage};
}

static Buffer read_artifact(const char *path) {
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) fatal("cannot open '%s' for offline verification: %s", path, strerror(errno));
    struct stat before, after;
    if (fstat(fd, &before) || !S_ISREG(before.st_mode) || before.st_size < 0 || before.st_size > (128u << 20)) {
        close(fd);
        fatal("expected a regular artifact of at most 128 MiB: %s", path);
    }
    size_t size = (size_t)before.st_size;
    Buffer bytes = {.data = allocate(size), .size = size};
    size_t pos = 0;
    while (pos < size) {
        ssize_t n = read(fd, bytes.data + pos, size - pos);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        pos += (size_t)n;
    }
    bool same = pos == size && !fstat(fd, &after) && after.st_size == before.st_size &&
                after.st_ctim.tv_sec == before.st_ctim.tv_sec && after.st_ctim.tv_nsec == before.st_ctim.tv_nsec;
    if (close(fd) || !same) fatal("cannot read a stable artifact '%s' at file offset 0x%zx", path, pos);
    return bytes;
}

Buffer verification_input(Program *p, const char *path, bool compiler) {
    if (!path) fatal("expected qs verify FILE [--file ENTRY] [--evidence BUNDLE]");
    Buffer image = read_artifact(path);
    if (compiler)
        fatal("unverified compiler %s: no independent host binary proof kernel",
              digest_hex(digest(image.data, image.size)));
    ImageError error;
    ArtifactKind kind = check_image(image, (Artifact){.arch = p->arch}, p->cpu, NULL, &error);
    if (!kind) fatal("invalid artifact at file offset 0x%zx: %s", error.offset, error.message);
    p->library = kind != EXECUTABLE;
    p->artifact.kind = kind;
    p->no_cache = true;
    return image;
}

_Noreturn void compare_image(Program *p, Buffer candidate, Buffer expected, const char *evidence) {
    ImageSource source = image_source(p);
    ImageError error;
    if (!check_image(candidate, p->artifact, p->cpu, &source, &error))
        fatal("artifact and build disagree at file offset 0x%zx: %s", error.offset, error.message);
    size_t n = candidate.size < expected.size ? candidate.size : expected.size;
    size_t pos = 0;
    while (pos < n && candidate.data[pos] == expected.data[pos]) ++pos;
    if (pos < n || expected.size != candidate.size)
        fatal("artifact differs from clean build at file offset 0x%zx", pos);
    const char *hash = digest_hex(digest(candidate.data, candidate.size));
    if (evidence)
        fatal("unverified %s: bytes match, cannot replay '%s' without an independent proof kernel", hash, evidence);
    fatal("unverified %s: bytes match, missing compiler release and program proofs", hash);
}
