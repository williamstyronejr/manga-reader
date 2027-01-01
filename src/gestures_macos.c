// Teaches the view of GLFW one more message.
#include "gestures_macos.h"
#include "objc.h"

#include <CoreGraphics/CoreGraphics.h>

static void (*on_zoom)(float factor);

// - (void)magnifyWithEvent:(NSEvent *)event
static void magnify(id self, SEL name, id event)
{
    (void)self, (void)name;
    // How much larger it gets by this event alone: 0.1 is a tenth.
    CGFloat more = SEND(CGFloat)(event, NAME("magnification"));
    if (more > -1)
        on_zoom((float)(1 + more));
}

void gestures_listen(void *view, void (*zoomed)(float factor))
{
    if (!view)
        return;
    on_zoom = zoomed;
    class_addMethod(object_getClass((id)view), NAME("magnifyWithEvent:"), (IMP)magnify, "v@:@");
}
