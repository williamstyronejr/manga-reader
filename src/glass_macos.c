// Calls the Objective-C runtime directly so the project stays pure C, as present_macos.c does.
#include "glass_macos.h"

#include <CoreGraphics/CoreGraphics.h>
#include <objc/message.h>
#include <objc/runtime.h>

#define GLFW_EXPOSE_NATIVE_COCOA
#include <GLFW/glfw3native.h>

// objc_msgSend must be called through a pointer of the method's exact type.
#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))objc_msgSend)
#define NAME(name) sel_registerName(name)
#define NEW(class) SEND(id)((id)objc_getClass(class), NAME("new"))

typedef struct {
    id glass; // an NSGlassEffectView
    id view;  // what is on top of it
    id layer; // of that view, has the pixels
    bool shown, empty;
    CGRect glass_frame, view_frame;
    CGFloat radius, opacity;
    uint32_t color;
    float tint;
    SystemGlass style;
} Piece;

static struct {
    id host; // covers the window and holds all of the above
    CGSize size;
    CGFloat pixels_per_point;
    CGColorSpaceRef color_space;
    SystemGlass style;
    float tint;
    id pool;
    Piece pieces[MAX_GLASS_LAYERS];
    int shown;
} m;

// - (NSView *)hitTest:(NSPoint)point
static id hit_nothing(id self, SEL name, CGPoint point)
{
    (void)self, (void)name, (void)point;
    return NULL; // clicks go to the view of GLFW, as if there was only that
}

bool glass_available(void)
{
    return objc_getClass("NSGlassEffectView") != NULL;
}

static bool make_host(GLFWwindow *window)
{
    id content = glfwGetCocoaView(window);
    Class class = objc_allocateClassPair(objc_getClass("NSView"), "MangaReaderGlassHost", 0);
    if (!content || !class)
        return false;
    class_addMethod(class, NAME("hitTest:"), (IMP)hit_nothing, "@@:{CGPoint=dd}");
    objc_registerClassPair(class);
    m.host = SEND(id)((id)class, NAME("new"));
    if (!m.host)
        return false;
    SEND(void, BOOL)(m.host, NAME("setWantsLayer:"), YES);
    // In front of whatever layer the system makes for OpenGL.
    SEND(void, CGFloat)(SEND(id)(m.host, NAME("layer")), NAME("setZPosition:"), 1000);
    SEND(void, id)(content, NAME("addSubview:"), m.host);

    // OpenGL draws in the colors of the screen, so what is on top has to do that too.
    id space = SEND(id)(glfwGetCocoaWindow(window), NAME("colorSpace"));
    CGColorSpaceRef found = space ? SEND(CGColorSpaceRef)(space, NAME("CGColorSpace")) : NULL;
    m.color_space = found ? CGColorSpaceRetain(found)
                          : CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    return m.color_space != NULL;
}

static bool make_piece(Piece *p)
{
    *p = (Piece){.glass = NEW("NSGlassEffectView"), .view = NEW("NSView"), .layer = NEW("CALayer"),
                 .empty = true, .radius = -1, .opacity = 1, .tint = -1};
    if (!p->glass || !p->view || !p->layer)
        return false;
    // In this order the layer is ours, and the system leaves its contents alone.
    SEND(void, id)(p->view, NAME("setLayer:"), p->layer);
    SEND(void, BOOL)(p->view, NAME("setWantsLayer:"), YES);
    SEND(void, id)(m.host, NAME("addSubview:"), p->glass);
    SEND(void, id)(m.host, NAME("addSubview:"), p->view);
    p->shown = true;
    return true;
}

static void set_hidden(Piece *p, bool hidden)
{
    if (p->shown == !hidden)
        return;
    SEND(void, BOOL)(p->glass, NAME("setHidden:"), hidden ? YES : NO);
    SEND(void, BOOL)(p->view, NAME("setHidden:"), hidden ? YES : NO);
    p->shown = !hidden;
}

// From pixels with the origin at the top to points with the origin at the bottom.
static CGRect to_points(float x, float y, float w, float h)
{
    CGFloat s = m.pixels_per_point;
    return CGRectMake(x / s, m.size.height - (y + h) / s, w / s, h / s);
}

static void set_frame(id view, CGRect *now, CGRect frame)
{
    if (CGRectEqualToRect(*now, frame))
        return;
    *now = frame;
    SEND(void, CGRect)(view, NAME("setFrame:"), frame);
}

static void begin_changes(void)
{
    m.pool = NEW("NSAutoreleasePool");
    id transaction = (id)objc_getClass("CATransaction");
    SEND(void)(transaction, NAME("begin"));
    SEND(void, BOOL)(transaction, NAME("setDisableActions:"), YES); // no animation of its own
}

static void end_changes(void)
{
    SEND(void)((id)objc_getClass("CATransaction"), NAME("commit"));
    SEND(void)(m.pool, NAME("drain"));
    m.pool = NULL;
}

bool glass_begin(GLFWwindow *window, const DrawList *list)
{
    static bool failed;
    int width, height;
    glfwGetWindowSize(window, &width, &height);
    if (failed || width <= 0 || height <= 0)
        return false;
    begin_changes();
    if (!m.host && !make_host(window)) {
        failed = true;
        end_changes();
        return false;
    }
    m.pixels_per_point = (CGFloat)list->width / width;
    m.style = list->system_glass;
    m.tint = list->system_tint;
    if (m.size.width != width || m.size.height != height) {
        m.size = CGSizeMake(width, height);
        SEND(void, CGRect)(m.host, NAME("setFrame:"), CGRectMake(0, 0, width, height));
    }
    return true;
}

// Without an appearance of its own, the glass would follow the system, not the theme.
static void set_color(Piece *p, uint32_t color)
{
    CGFloat red = (CGFloat)(color >> 16 & 255) / 255, green = (CGFloat)(color >> 8 & 255) / 255,
            blue = (CGFloat)(color & 255) / 255;
    bool dark = red * 0.2126 + green * 0.7152 + blue * 0.0722 < 0.5;
    CFStringRef name = dark ? CFSTR("NSAppearanceNameDarkAqua") : CFSTR("NSAppearanceNameAqua");
    id appearance = SEND(id, id)((id)objc_getClass("NSAppearance"), NAME("appearanceNamed:"),
                                 (id)name);
    SEND(void, id)(p->glass, NAME("setAppearance:"), appearance);
    id tint = m.tint <= 0 ? NULL
                          : SEND(id, CGFloat, CGFloat, CGFloat, CGFloat)(
                                (id)objc_getClass("NSColor"),
                                NAME("colorWithSRGBRed:green:blue:alpha:"), red, green, blue,
                                (CGFloat)m.tint);
    SEND(void, id)(p->glass, NAME("setTintColor:"), tint);
    p->color = color;
    p->tint = m.tint;
}

static void set_glass(Piece *p, const Quad *q)
{
    set_frame(p->glass, &p->glass_frame, to_points(q->x, q->y, q->w, q->h));
    CGFloat radius = q->radius / m.pixels_per_point, opacity = q->v;
    if (radius != p->radius)
        SEND(void, CGFloat)(p->glass, NAME("setCornerRadius:"), radius);
    if (opacity != p->opacity)
        SEND(void, CGFloat)(p->glass, NAME("setAlphaValue:"), opacity);
    p->radius = radius;
    p->opacity = opacity;
    if ((q->color & 0xFFFFFF) != p->color || m.tint != p->tint)
        set_color(p, q->color & 0xFFFFFF);
    if (m.style != p->style) { // the first version of macOS 26 may not have it
        if (SEND(BOOL, SEL)(p->glass, NAME("respondsToSelector:"), NAME("setStyle:")))
            SEND(void, long)(p->glass, NAME("setStyle:"), m.style == SYSTEM_GLASS_CLEAR);
        p->style = m.style;
    }
}

static void set_pixels(Piece *p, const uint32_t *pixels, int width, int height)
{
    CGContextRef context = CGBitmapContextCreate(
        (void *)pixels, (size_t)width, (size_t)height, 8, (size_t)width * 4, m.color_space,
        (uint32_t)kCGImageAlphaPremultipliedFirst | (uint32_t)kCGBitmapByteOrder32Little);
    // Copies the pixels, so the buffer can be reused right away.
    CGImageRef image = context ? CGBitmapContextCreateImage(context) : NULL;
    CGContextRelease(context);
    SEND(void, id)(p->layer, NAME("setContents:"), (id)image);
    CGImageRelease(image);
    p->empty = !image;
}

void glass_put(int index, const GlassLayer *layer, const uint32_t *pixels)
{
    Piece *p = &m.pieces[index];
    if (!p->layer && !make_piece(p))
        return;
    set_hidden(p, false);
    set_glass(p, &layer->glass);
    if (layer->w > 0)
        set_frame(p->view, &p->view_frame,
                  to_points((float)layer->x, (float)layer->y, (float)layer->w, (float)layer->h));
    if (pixels) {
        set_pixels(p, pixels, layer->w, layer->h);
    } else if (layer->w <= 0 && !p->empty) {
        SEND(void, id)(p->layer, NAME("setContents:"), NULL);
        p->empty = true;
    }
}

void glass_end(int count)
{
    for (int i = count; i < MAX_GLASS_LAYERS; i++)
        if (m.pieces[i].layer)
            set_hidden(&m.pieces[i], true);
    m.shown = count;
    end_changes();
}

void glass_hide(void)
{
    if (!m.shown)
        return;
    begin_changes();
    glass_end(0);
}
