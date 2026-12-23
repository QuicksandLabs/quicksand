#define QS_TASK_WORD_PACKETS
#define rt_scheduler_open rt_scheduler_open_words
#define rt_scheduler_close rt_scheduler_close_words
#define rt_task_spawn rt_task_spawn_mixed
#define rt_task_await rt_task_await_mixed
#include "tasks_impl.h"
