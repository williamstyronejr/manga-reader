// Metal for render_test.c. To have Metal check what the app does, and end the test if something
// is wrong: MTL_DEBUG_LAYER=1 MTL_SHADER_VALIDATION=1 build/render_test
#include "../src/objc.h"
#include "../src/render_metal.h"
#include "render_test.h"

#include <stdio.h>

static id target;
static int width, height;

static bool open_metal(int w, int h)
{
    if (!metal_init())
        return false;
    void *pool = objc_autoreleasePoolPush();
    width = w;
    height = h;
    printf("%s\n", SEND(const char *)(SEND(id)(metal_device(), NAME("name")), NAME("UTF8String")));
    id descriptor = SEND(id, unsigned long, unsigned long, unsigned long, BOOL)(
        CLASS("MTLTextureDescriptor"),
        NAME("texture2DDescriptorWithPixelFormat:width:height:mipmapped:"), METAL_PIXELS,
        (unsigned long)w, (unsigned long)h, NO);
    SEND(void, unsigned long)(descriptor, NAME("setUsage:"), 1 | 4); // to read and to draw to
    target = SEND(id, id)(metal_device(), NAME("newTextureWithDescriptor:"), descriptor);
    objc_autoreleasePoolPop(pool);
    return target != NULL;
}

static bool render(const DrawList *list)
{
    bool complete = metal_render(list, target);
    metal_finish(NULL, false);
    return complete;
}

static bool read_metal(uint32_t *pixels)
{
    return metal_read(target, width, height, pixels);
}

static void close_metal(void)
{
    RELEASE(target);
    metal_shutdown();
}

const TestRenderer test_renderer = {"Metal", open_metal, render, metal_render_part, read_metal,
                                    close_metal};
