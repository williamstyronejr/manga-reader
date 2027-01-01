// macOS: wraps the pixels in a CGImage and hands it to the view's CALayer.
#include "objc.h"
#include "present.h"

#include <stdlib.h>

#include <CoreGraphics/CoreGraphics.h>

static id layer;
static CGColorSpaceRef color_space;
static uint32_t *buffer;
static size_t capacity; // pixels

bool present_init(NativeWindow window)
{
    id view = (id)window.window;
    if (!view)
        return false;
    SEND(void, BOOL)(view, NAME("setWantsLayer:"), YES);
    layer = SEND(id)(view, NAME("layer"));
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
    SEND(void, id)(layer, NAME("setContents:"), (id)image);
    CGImageRelease(image);
}

void present_shutdown(void)
{
    CGColorSpaceRelease(color_space);
    free(buffer);
    buffer = NULL;
    capacity = 0;
}
