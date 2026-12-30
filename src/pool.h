// Strings that are all freed together, and growing arrays.
#ifndef POOL_H
#define POOL_H

#include <stdbool.h>
#include <stddef.h>

typedef struct Pool Pool; // NULL is an empty one

// These return NULL if out of memory.
const char *pool_text(Pool **pool, const char *text);
const char *pool_print(Pool **pool, const char *format, ...);
void pool_free(Pool *pool);

// Makes room for one more in an array that has grown only like this. `array` is
// the address of the pointer to it.
bool array_grow(void *array, int count, size_t size);

#endif
