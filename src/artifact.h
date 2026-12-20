#ifndef QS_ARTIFACT_H
#define QS_ARTIFACT_H

#include "compiler.h"

typedef struct {
    size_t offset;
    const char *message;
} ImageError;

typedef struct {
    Instance *instances;
    const struct ForeignExport *exports;
    unsigned count;
    Type (*storage)(Type);
} ImageSource;

ArtifactKind check_image(Buffer file, Artifact wanted, unsigned cpu, const ImageSource *source, ImageError *failure);
ImageSource image_source(Program *p);
Buffer checked_output(Program *p, Buffer file, const ImageSource *source);
Buffer verification_input(Program *p, const char *path, bool compiler);
_Noreturn void compare_image(Program *p, Buffer candidate, Buffer expected, const char *evidence);

static inline Buffer checked_image(Program *p, Buffer file) {
    return checked_output(p, file, NULL);
}

#endif
