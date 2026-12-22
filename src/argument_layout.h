#ifndef QS_ARGUMENT_LAYOUT_H
#define QS_ARGUMENT_LAYOUT_H

#include <stdbool.h>
#include <stddef.h>

typedef struct {
    size_t dependent, next;
} ArgumentDependency;

typedef struct {
    size_t head;
    bool enabled;
} ArgumentLayout;

static inline void require_argument_layout(ArgumentLayout *layouts, ArgumentDependency *edges,
                                          size_t edge, size_t required, size_t dependent) {
    edges[edge] = (ArgumentDependency){dependent, layouts[required].head};
    layouts[required].head = edge;
}

static inline size_t close_argument_layouts(ArgumentLayout *layouts, const ArgumentDependency *edges,
                                            size_t count, size_t *queue) {
    size_t begin = 0, end = 0;
    for (size_t j = 0; j < count; ++j)
        if (!layouts[j].enabled) queue[end++] = j;
    while (begin < end) {
        ArgumentLayout *layout = layouts + queue[begin++];
        for (size_t e = layout->head; e; e = edges[e].next) {
            size_t j = edges[e].dependent;
            if (!layouts[j].enabled) continue;
            layouts[j].enabled = false;
            queue[end++] = j;
        }
    }
    return end;
}

#endif
