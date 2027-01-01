// Calling the frameworks of macOS from C, through the Objective-C runtime, so that the project
// stays pure C.
#ifndef OBJC_H
#define OBJC_H

#include <objc/message.h>
#include <objc/runtime.h>

// objc_msgSend must be called through a pointer of the method's exact type:
// SEND(what it returns, types of the arguments...)(object, NAME("method:"), arguments...)
#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))objc_msgSend)
// The same for methods that return a struct of more than two numbers, such as a rectangle.
#ifdef __x86_64__
#define SEND_FOR_STRUCT(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))objc_msgSend_stret)
#else
#define SEND_FOR_STRUCT SEND
#endif

#define NAME(name) sel_registerName(name)
#define CLASS(name) ((id)objc_getClass(name))
#define NEW(class) SEND(id)(CLASS(class), NAME("new"))

static inline void objc_release_all(id *first, int count) // and forgets them; some may be NULL
{
    for (int i = 0; i < count; i++) {
        if (first[i])
            SEND(void)(first[i], NAME("release"));
        first[i] = NULL;
    }
}
#define RELEASE(thing) objc_release_all(&(thing), 1)

// What methods return without "new", "alloc" or "copy" in their name lives until the pool is
// popped, unless it is retained.
extern void *objc_autoreleasePoolPush(void);
extern void objc_autoreleasePoolPop(void *pool);

#endif
