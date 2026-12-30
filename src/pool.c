#include "pool.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct Pool {
    struct Pool *next;
    size_t used, size;
    char text[];
};

static char *take(Pool **pool, size_t size)
{
    Pool *block = *pool;
    if (!block || block->size - block->used < size) {
        size_t room = size > 4000 ? size : 4000;
        block = malloc(sizeof *block + room);
        if (!block)
            return NULL;
        *block = (Pool){.next = *pool, .size = room};
        *pool = block;
    }
    block->used += size;
    return block->text + block->used - size;
}

const char *pool_text(Pool **pool, const char *text)
{
    size_t size = strlen(text) + 1;
    char *copy = take(pool, size);
    return copy ? memcpy(copy, text, size) : NULL;
}

const char *pool_print(Pool **pool, const char *format, ...)
{
    va_list list;
    va_start(list, format);
    int length = vsnprintf(NULL, 0, format, list);
    va_end(list);
    char *text = length >= 0 ? take(pool, (size_t)length + 1) : NULL;
    if (!text)
        return NULL;
    va_start(list, format);
    vsnprintf(text, (size_t)length + 1, format, list);
    va_end(list);
    return text;
}

void pool_free(Pool *pool)
{
    while (pool) {
        Pool *next = pool->next;
        free(pool);
        pool = next;
    }
}

bool array_grow(void *array, int count, size_t size)
{
    if (count & (count - 1))
        return true; // it only gets full at powers of two
    void *old;
    memcpy(&old, array, sizeof old);
    void *grown = realloc(old, (count ? (size_t)count * 2 : 1) * size);
    if (grown)
        memcpy(array, &grown, sizeof grown);
    return grown != NULL;
}
