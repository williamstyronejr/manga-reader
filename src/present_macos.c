// macOS: wraps the pixels in a CGImage and hands it to the view's CALayer.
// Calls the Objective-C runtime directly so the project stays pure C.
#include "present.h"

#include <stdlib.h>

#include <CoreGraphics/CoreGraphics.h>
#include <objc/message.h>
#include <objc/runtime.h>

#define GLFW_EXPOSE_NATIVE_COCOA
#include <GLFW/glfw3native.h>

static id layer;
static CGColorSpaceRef color_space;
static uint32_t *buffer;
static size_t capacity; // pixels

// objc_msgSend must be called through a pointer of the method's exact type.
#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))objc_msgSend)

bool present_init(GLFWwindow *window)
{
    id view = glfwGetCocoaView(window);
    if (!view)
        return false;
    SEND(void, BOOL)(view, sel_registerName("setWantsLayer:"), YES);
    layer = SEND(id)(view, sel_registerName("layer"));
    color_space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    return layer && color_space;
}

uint32_t *present_acquire(int width, int height, int *stride)
{
    size_t need = (size_t)width * (size_t)height;
    if (need > capacity) {
        free(buffer);
        buffer = malloc(need * sizeof *buffer);
        capacity = buffer ? need : 0;
    }
    *stride = width;
    return buffer;
}

void present_commit(int width, int height)
{
    CGContextRef context = CGBitmapContextCreate(
        buffer, (size_t)width, (size_t)height, 8, (size_t)width * 4, color_space,
        (uint32_t)kCGImageAlphaNoneSkipFirst | (uint32_t)kCGBitmapByteOrder32Little);
    if (!context)
        return;
    // Copies the pixels, so the buffer can be reused right away.
    CGImageRef image = CGBitmapContextCreateImage(context);
    CGContextRelease(context);
    // The layer stretches its contents to its bounds, which maps physical pixels 1:1.
    SEND(void, id)(layer, sel_registerName("setContents:"), (id)image);
    CGImageRelease(image);
}

void present_shutdown(void)
{
    CGColorSpaceRelease(color_space);
    free(buffer);
    buffer = NULL;
    capacity = 0;
}
