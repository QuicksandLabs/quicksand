#include "runtime.h"
#include <sys/mman.h>
#include <sys/syscall.h>

long __real_linux_call(long id, long a, long b, long c, long d, long e, long f);
void thread_heap_tests(void);

long __wrap_linux_call(long id, long a, long b, long c, long d, long e, long f) {
    if (id == SYS_mmap)
        return (long)mmap((void *)a, (size_t)b, (int)c, (int)d, (int)e, (off_t)f);
    if (id == SYS_munmap) return munmap((void *)a, (size_t)b);
    if (id == SYS_mremap) return (long)mremap((void *)a, (size_t)b, (size_t)c, (int)d);
    return __real_linux_call(id, a, b, c, d, e, f);
}

int main(void) {
    thread_heap_tests();
    return 0;
}
