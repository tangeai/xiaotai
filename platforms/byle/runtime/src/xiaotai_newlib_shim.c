/* Newlib reentrant allocator shims for the TiRTC prebuilt library.
 *
 * platforms.o references strndup(), which pulls in _strndup_r -> _malloc_r.
 * The pi32v2 libc does not provide the reentrant variants; route them to the
 * SDK allocator. Weak, so any strong implementation wins. */
#include <stddef.h>
#include <stdlib.h>
#include <reent.h>

__attribute__((weak)) void *_malloc_r(struct _reent *reent, size_t size)
{
    (void)reent;
    return malloc(size);
}

__attribute__((weak)) void _free_r(struct _reent *reent, void *pointer)
{
    (void)reent;
    free(pointer);
}

__attribute__((weak)) void *_realloc_r(struct _reent *reent, void *pointer,
                                       size_t size)
{
    (void)reent;
    return realloc(pointer, size);
}

__attribute__((weak)) void *_calloc_r(struct _reent *reent, size_t count,
                                      size_t size)
{
    (void)reent;
    return calloc(count, size);
}
