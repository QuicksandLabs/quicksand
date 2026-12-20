#include "server_frames.h"
#include <errno.h>
#include <stdlib.h>
#include <strings.h>
#include <unistd.h>

enum { HEADER = 8192, INPUT_MAX = HEADER + MESSAGE_BYTES + 1 };

bool read_input(Input *input) {
    if (input->start) {
        input->end -= input->start;
        memmove(input->data, input->data + input->start, input->end);
        input->start = 0;
    }
    if (input->end == input->capacity) {
        size_t size = input->capacity ? input->capacity * 2 : 16384;
        if (size > INPUT_MAX) size = INPUT_MAX;
        if (size == input->capacity) return false;
        char *data = realloc(input->data, size);
        if (!data) return false;
        input->data = data;
        input->capacity = size;
    }
    ssize_t n = read(STDIN_FILENO, input->data + input->end, input->capacity - input->end);
    if (n < 0) return errno == EINTR || errno == EAGAIN;
    if (!n) input->eof = true;
    input->end += (size_t)n;
    return true;
}

static bool parse_header(Input *input, const char *data, size_t size) {
    while (input->scan + 1 < size) {
        size_t pos = input->scan;
        if (pos >= HEADER - 1) return false;
        if (data[pos] == '\r' && data[pos + 1] == '\n') {
            const char *line = data + input->header, *end = data + pos;
            input->scan = input->header = pos + 2;
            if (line == end) {
                input->ready = true;
                return input->length != 0;
            }
            const char *colon = memchr(line, ':', (size_t)(end - line));
            if (!colon || colon == line) return false;
            if (colon - line != 14 || strncasecmp(line, "Content-Length", 14)) continue;
            if (input->length) return false;
            const char *value = colon + 1;
            while (value < end && (*value == ' ' || *value == '\t')) ++value;
            while (value < end && (*value >= '0' && *value <= '9')) {
                input->length = input->length * 10 + (size_t)(*value++ - '0');
                if (input->length > MESSAGE_BYTES) return false;
            }
            while (value < end && (*value == ' ' || *value == '\t')) ++value;
            if (value != end || !input->length) return false;
        } else {
            if ((unsigned char)data[pos] < 32 && data[pos] != '\t') return false;
            ++input->scan;
        }
    }
    return size < HEADER && !input->eof;
}

bool next_frame(Input *input, Frame *frame) {
    *frame = (Frame){0};
    if (input->start == input->end) return true;
    const char *data = input->data + input->start;
    size_t size = input->end - input->start;
    if (input->transport == AUTO)
        input->transport = *data == 'C' || *data == 'c' ? LSP : JSON_LINES;
    if (input->transport == LSP) {
        if (!input->ready && !parse_header(input, data, size)) return false;
        if (!input->ready) return true;
        if (input->header + input->length > size) return !input->eof;
        *frame = (Frame){data + input->header, input->length};
        input->start += input->header + input->length;
    } else {
        const char *newline = memchr(data + input->scan, '\n', size - input->scan);
        if (!newline && !input->eof) {
            input->scan = size;
            return size <= MESSAGE_BYTES;
        }
        size_t length = newline ? (size_t)(newline - data) : size;
        if (length > MESSAGE_BYTES) return false;
        *frame = (Frame){data, length};
        input->start += length + (newline != NULL);
    }
    input->header = input->length = input->scan = 0;
    input->ready = false;
    return true;
}
