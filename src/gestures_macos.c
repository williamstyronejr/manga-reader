// Teaches the view of GLFW one more message. Calls the Objective-C runtime directly so the
// project stays pure C, as present_macos.c does.
#include "gestures_macos.h"

#include <CoreGraphics/CoreGraphics.h>
#include <objc/message.h>
#include <objc/runtime.h>

#define GLFW_EXPOSE_NATIVE_COCOA
#include <GLFW/glfw3native.h>

static void (*on_zoom)(float factor);

// - (void)magnifyWithEvent:(NSEvent *)event
static void magnify(id self, SEL name, id event)
{
    (void)self, (void)name;
    // How much larger it gets by this event alone: 0.1 is a tenth.
    CGFloat more = ((CGFloat(*)(id, SEL))objc_msgSend)(event, sel_registerName("magnification"));
    if (more > -1)
        on_zoom((float)(1 + more));
}

void gestures_listen(GLFWwindow *window, void (*zoomed)(float factor))
{
    id view = glfwGetCocoaView(window);
    if (!view)
        return;
    on_zoom = zoomed;
    class_addMethod(object_getClass(view), sel_registerName("magnifyWithEvent:"), (IMP)magnify,
                    "v@:@");
}
