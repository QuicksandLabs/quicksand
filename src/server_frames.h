#ifndef QS_SERVER_FRAMES_H
#define QS_SERVER_FRAMES_H

#include "server_workspace.h"

typedef enum {
    AUTO, JSON_LINES, LSP, DAEMON
} Transport;

typedef struct {
    Transport transport;
    char *data;
    size_t start, end, scan, capacity, header, length;
    bool ready, eof;
} Input;

typedef struct {
    const char *data;
    size_t length;
} Frame;

bool read_input(Input *input);
bool next_frame(Input *input, Frame *frame);

#endif
