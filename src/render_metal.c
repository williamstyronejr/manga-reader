#include "render_metal.h"
#include "objc.h"
#include "render_gpu.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Made from render_metal.metal.
extern const unsigned char metal_source[];
extern const unsigned metal_source_size;

// Of Metal. There are no headers of it for C.
extern id MTLCreateSystemDefaultDevice(void);

typedef unsigned long Number; // NSUInteger
typedef struct {
    Number x, y, z;
} Origin;
typedef struct {
    Number width, height, depth;
} Size;
typedef struct {
    Origin origin;
    Size size;
} Region;
typedef struct {
    double red, green, blue, alpha;
} ClearColor;

enum { ONE_BYTE = 10 };                                    // MTLPixelFormatR8Unorm
enum { MEMORY_SHARED = 0, MEMORY_PRIVATE = 2 };            // MTLStorageMode, MTLResourceOptions
enum { READ = 1, DRAW_TO = 4 };                            // MTLTextureUsage
enum { ZERO = 0, ONE = 1, ALPHA = 4, ONE_MINUS_ALPHA = 5 }; // MTLBlendFactor
enum { UNKNOWN_BEFORE = 0, KEEP_BEFORE = 1, CLEAR = 2 };   // MTLLoadAction
enum { STORE = 1 };                                        // MTLStoreAction
enum { TRIANGLE = 3, TRIANGLE_STRIP = 4 };                 // MTLPrimitiveType
enum { MAX_SIDE = 16384 };                                 // of a texture, on every Mac

enum { PICTURE, ATLAS, BEHIND }; // where the shaders look for them

typedef struct { // as in the shaders
    float origin[2], size[2], view[2], unused[2];
    GlassSize glass;
} Frame;
_Static_assert(sizeof(Quad) == 48 && offsetof(Quad, color) == 20 && offsetof(Quad, u) == 28,
               "The shaders expect this");

static struct {
    id device, queue;
    id shapes, shapes_alone, copy; // pipelines; the second one draws without a background
    id nothing;                    // a texture, where there is no other
    id atlas;
    int atlas_size;
    id behind; // what is behind glass, at half the size of the window
    int behind_w, behind_h;
    id part; // see metal_render_part
    int part_w, part_h;
    id readable; // a buffer, see metal_read
    Number readable_bytes;
    id *pictures; // number 1 is the first; NULL where one is gone
    uint32_t picture_count;

    // Only while a frame is described:
    id uploads;  // command buffer, done before the other. NULL if there is nothing to do
    id copier;   // encoder of that
    id commands; // command buffer
    id encoder;  // of that; lives in the pool
    id target, pipeline, quads;
    Frame frame;
} r;

// ---------------------------------------------------------------- Setup

static id text_of(const char *text)
{
    return SEND(id, const char *)(CLASS("NSString"), NAME("stringWithUTF8String:"), text);
}

static void print_error(const char *what, id error)
{
    id text = error ? SEND(id)(error, NAME("localizedDescription")) : NULL;
    fprintf(stderr, "manga-reader: Metal: %s: %s\n", what,
            text ? SEND(const char *)(text, NAME("UTF8String")) : "unknown error");
}

static id new_function(id library, const char *name)
{
    return SEND(id, id)(library, NAME("newFunctionWithName:"), text_of(name));
}

static id new_pipeline(id library, const char *vertex, const char *fragment, bool blend,
                       Number alpha_factor)
{
    id parts[3] = {new_function(library, vertex), new_function(library, fragment),
                   NEW("MTLRenderPipelineDescriptor")};
    id pipeline = NULL, error = NULL;
    if (parts[0] && parts[1] && parts[2]) {
        SEND(void, id)(parts[2], NAME("setVertexFunction:"), parts[0]);
        SEND(void, id)(parts[2], NAME("setFragmentFunction:"), parts[1]);
        id color = SEND(id, Number)(SEND(id)(parts[2], NAME("colorAttachments")),
                                    NAME("objectAtIndexedSubscript:"), 0);
        SEND(void, Number)(color, NAME("setPixelFormat:"), METAL_PIXELS);
        SEND(void, BOOL)(color, NAME("setBlendingEnabled:"), blend ? YES : NO);
        SEND(void, Number)(color, NAME("setSourceRGBBlendFactor:"), ALPHA);
        SEND(void, Number)(color, NAME("setDestinationRGBBlendFactor:"), ONE_MINUS_ALPHA);
        SEND(void, Number)(color, NAME("setSourceAlphaBlendFactor:"), alpha_factor);
        SEND(void, Number)(color, NAME("setDestinationAlphaBlendFactor:"),
                           alpha_factor == ZERO ? ONE : ONE_MINUS_ALPHA);
        pipeline = SEND(id, id, id *)(r.device, NAME("newRenderPipelineStateWithDescriptor:error:"),
                                      parts[2], &error);
    }
    if (!pipeline)
        print_error(fragment, error);
    objc_release_all(parts, 3);
    return pipeline;
}

static bool make_pipelines(void)
{
    id error = NULL;
    id source = SEND(id, const void *, Number, Number)(
        SEND(id)(CLASS("NSString"), NAME("alloc")), NAME("initWithBytes:length:encoding:"),
        metal_source, metal_source_size, 4); // NSUTF8StringEncoding
    id library = SEND(id, id, id, id *)(r.device, NAME("newLibraryWithSource:options:error:"),
                                        source, NULL, &error);
    RELEASE(source);
    if (!library) {
        print_error("shaders", error);
        return false;
    }
    // Keeps the window itself opaque: only colors are blended, not its alpha.
    r.shapes = new_pipeline(library, "shape_vertex", "shape_fragment", true, ZERO);
    r.shapes_alone = new_pipeline(library, "shape_vertex", "shape_fragment", true, ONE);
    r.copy = new_pipeline(library, "copy_vertex", "copy_fragment", false, ONE);
    RELEASE(library);
    return r.shapes && r.shapes_alone && r.copy;
}

static id new_empty_texture(Number format, int width, int height, bool mipmaps, Number usage,
                            bool is_private)
{
    if (width > MAX_SIDE || height > MAX_SIDE)
        return NULL; // Metal would end the program
    id descriptor = SEND(id, Number, Number, Number, BOOL)(
        CLASS("MTLTextureDescriptor"),
        NAME("texture2DDescriptorWithPixelFormat:width:height:mipmapped:"), format, (Number)width,
        (Number)height, mipmaps ? YES : NO);
    SEND(void, Number)(descriptor, NAME("setUsage:"), usage);
    if (is_private) // otherwise whatever is best for this Mac
        SEND(void, Number)(descriptor, NAME("setStorageMode:"), MEMORY_PRIVATE);
    return SEND(id, id)(r.device, NAME("newTextureWithDescriptor:"), descriptor);
}

// Only for a texture that the GPU is not using yet.
static void fill(id texture, int width, int height, const void *pixels, int bytes_per_row)
{
    Region all = {{0, 0, 0}, {(Number)width, (Number)height, 1}};
    SEND(void, Region, Number, const void *, Number)(
        texture, NAME("replaceRegion:mipmapLevel:withBytes:bytesPerRow:"), all, 0, pixels,
        (Number)bytes_per_row);
}

bool metal_init(void)
{
    void *pool = objc_autoreleasePoolPush();
    r.device = MTLCreateSystemDefaultDevice();
    bool ok = false;
    if (r.device) {
        r.queue = SEND(id)(r.device, NAME("newCommandQueue"));
        r.nothing = new_empty_texture(METAL_PIXELS, 1, 1, false, READ, false);
        ok = r.queue && r.nothing && make_pipelines();
    }
    if (ok)
        fill(r.nothing, 1, 1, &(uint32_t){0}, 4);
    else
        metal_shutdown();
    objc_autoreleasePoolPop(pool);
    return ok;
}

id metal_device(void)
{
    return r.device;
}

// ---------------------------------------------------------------- Copying to the GPU

static id copier(void)
{
    if (!r.uploads) {
        r.uploads = SEND(id)(SEND(id)(r.queue, NAME("commandBuffer")), NAME("retain"));
        r.copier = SEND(id)(SEND(id)(r.uploads, NAME("blitCommandEncoder")), NAME("retain"));
    }
    return r.copier;
}

static void finish_uploads(void)
{
    if (r.copier)
        SEND(void)(r.copier, NAME("endEncoding"));
    if (r.uploads)
        SEND(void)(r.uploads, NAME("commit"));
    RELEASE(r.copier);
    RELEASE(r.uploads);
}

static void take_glyphs(const GlyphAtlas *atlas)
{
    int size = atlas->size;
    if (size != r.atlas_size) { // new, or larger than before
        RELEASE(r.atlas);
        r.atlas = new_empty_texture(ONE_BYTE, size, size, false, READ, false);
        r.atlas_size = r.atlas ? size : 0;
        if (r.atlas)
            fill(r.atlas, size, size, atlas->pixels, size);
    } else if (atlas->dirty_top < atlas->dirty_bottom) {
        // The GPU may still be drawing the last frame, so it has to do this itself, after that.
        Number row = (Number)size, rows = (Number)(atlas->dirty_bottom - atlas->dirty_top);
        id buffer = SEND(id, const void *, Number, Number)(
            r.device, NAME("newBufferWithBytes:length:options:"),
            atlas->pixels + (Number)atlas->dirty_top * row, row * rows, MEMORY_SHARED);
        if (buffer)
            SEND(void, id, Number, Number, Number, Size, id, Number, Number, Origin)(
                copier(),
                NAME("copyFromBuffer:sourceOffset:sourceBytesPerRow:sourceBytesPerImage:sourceSize:"
                     "toTexture:destinationSlice:destinationLevel:destinationOrigin:"),
                buffer, 0, row, row * rows, (Size){row, rows, 1}, r.atlas, 0, 0,
                (Origin){0, (Number)atlas->dirty_top, 0});
        RELEASE(buffer);
    }
    SEND(void, id, Number)(r.encoder, NAME("setFragmentTexture:atIndex:"),
                           r.atlas ? r.atlas : r.nothing, ATLAS);
}

static uint32_t new_texture(const Image *image)
{
    uint32_t place = 0;
    while (place < r.picture_count && r.pictures[place])
        place++;
    if (place == r.picture_count) {
        uint32_t count = r.picture_count ? r.picture_count * 2 : 64;
        id *more = realloc(r.pictures, count * sizeof *more);
        if (!more)
            return 0;
        memset(more + r.picture_count, 0, (count - r.picture_count) * sizeof *more);
        r.pictures = more;
        r.picture_count = count;
    }
    bool mipmaps = image->width > 1 || image->height > 1;
    id texture = new_empty_texture(METAL_PIXELS, image->width, image->height, mipmaps, READ, false);
    if (!texture)
        return 0;
    fill(texture, image->width, image->height, image->pixels, image->width * 4);
    if (mipmaps)
        SEND(void, id)(copier(), NAME("generateMipmapsForTexture:"), texture);
    r.pictures[place] = texture;
    return place + 1;
}

static void free_texture(uint32_t texture)
{
    RELEASE(r.pictures[texture - 1]); // frames that are not done yet keep it
}

// ---------------------------------------------------------------- Drawing

static void begin_pass(id target, Number before, ClearColor color)
{
    id pass = SEND(id)(CLASS("MTLRenderPassDescriptor"), NAME("renderPassDescriptor"));
    id to = SEND(id, Number)(SEND(id)(pass, NAME("colorAttachments")),
                             NAME("objectAtIndexedSubscript:"), 0);
    SEND(void, id)(to, NAME("setTexture:"), target);
    SEND(void, Number)(to, NAME("setLoadAction:"), before);
    SEND(void, Number)(to, NAME("setStoreAction:"), STORE);
    SEND(void, ClearColor)(to, NAME("setClearColor:"), color);
    r.encoder = SEND(id, id)(r.commands, NAME("renderCommandEncoderWithDescriptor:"), pass);
}

static void end_pass(void)
{
    SEND(void)(r.encoder, NAME("endEncoding"));
    r.encoder = NULL;
}

static void use_texture(id texture, Number place)
{
    SEND(void, id, Number)(r.encoder, NAME("setFragmentTexture:atIndex:"),
                           texture ? texture : r.nothing, place);
}

// Nothing is left of this when a pass ends.
static void prepare_shapes(void)
{
    SEND(void, id)(r.encoder, NAME("setRenderPipelineState:"), r.pipeline);
    SEND(void, id, Number, Number)(r.encoder, NAME("setVertexBuffer:offset:atIndex:"), r.quads, 0,
                                   0);
    SEND(void, const void *, Number, Number)(r.encoder, NAME("setVertexBytes:length:atIndex:"),
                                             &r.frame, sizeof r.frame, 1);
    SEND(void, const void *, Number, Number)(r.encoder, NAME("setFragmentBytes:length:atIndex:"),
                                             &r.frame, sizeof r.frame, 0);
    use_texture(NULL, PICTURE);
    use_texture(r.atlas, ATLAS);
    use_texture(r.behind, BEHIND);
}

static void draw(Number type, int corners, int count)
{
    SEND(void, Number, Number, Number, Number)(
        r.encoder, NAME("drawPrimitives:vertexStart:vertexCount:instanceCount:"), type, 0,
        (Number)corners, (Number)count);
}

static void draw_quads(int first, int count, uint32_t texture)
{
    if (texture)
        use_texture(r.pictures[texture - 1], PICTURE);
    SEND(void, Number, Number)(r.encoder, NAME("setVertexBufferOffset:atIndex:"),
                               (Number)first * sizeof(Quad), 0);
    draw(TRIANGLE_STRIP, 4, count);
}

static void copy_behind(const DrawList *list)
{
    int w = (list->width + 1) / 2, h = (list->height + 1) / 2;
    if (!r.behind || w != r.behind_w || h != r.behind_h) {
        RELEASE(r.behind);
        r.behind = new_empty_texture(METAL_PIXELS, w, h, true, READ | DRAW_TO, true);
        r.behind_w = w;
        r.behind_h = h;
        if (!r.behind)
            return;
    }
    end_pass();
    begin_pass(r.behind, UNKNOWN_BEFORE, (ClearColor){0});
    SEND(void, id)(r.encoder, NAME("setRenderPipelineState:"), r.copy);
    use_texture(r.target, PICTURE);
    draw(TRIANGLE, 3, 1);
    end_pass();
    if (w > 1 || h > 1) {
        id mipmaps = SEND(id)(r.commands, NAME("blitCommandEncoder"));
        SEND(void, id)(mipmaps, NAME("generateMipmapsForTexture:"), r.behind);
        SEND(void)(mipmaps, NAME("endEncoding"));
    }
    begin_pass(r.target, KEEP_BEFORE, (ClearColor){0});
    prepare_shapes();
}

// Describes all of it in r.commands. The part of the window that begins at x, y.
static bool render(const DrawList *list, id target, int x, int y, int w, int h, id pipeline,
                   ClearColor background)
{
    static const GpuSteps steps = {take_glyphs, new_texture, free_texture, draw_quads,
                                   copy_behind};
    r.commands = SEND(id)(SEND(id)(r.queue, NAME("commandBuffer")), NAME("retain"));
    // A new one each time, because the GPU may not be done with the one before.
    r.quads = !list->count ? NULL
                           : SEND(id, const void *, Number, Number)(
                                 r.device, NAME("newBufferWithBytes:length:options:"), list->quads,
                                 (Number)list->count * sizeof *list->quads, MEMORY_SHARED);
    r.target = target;
    r.pipeline = pipeline;
    r.frame = (Frame){.origin = {(float)x, (float)y}, .size = {(float)w, (float)h},
                      .view = {(float)list->width, (float)list->height},
                      .glass = gpu_glass_size(list->scale)};
    begin_pass(target, CLEAR, background);
    bool complete = true;
    if (r.encoder && (r.quads || !list->count)) {
        prepare_shapes();
        complete = gpu_draw(&steps, list);
    }
    if (r.encoder)
        end_pass();
    RELEASE(r.quads);
    r.target = r.pipeline = NULL;
    finish_uploads();
    return complete;
}

bool metal_render(const DrawList *list, id target)
{
    void *pool = objc_autoreleasePoolPush();
    ClearColor background = {(list->background >> 16 & 255) / 255.0,
                             (list->background >> 8 & 255) / 255.0,
                             (list->background & 255) / 255.0, 1};
    bool complete = render(list, target, 0, 0, list->width, list->height, r.shapes, background);
    objc_autoreleasePoolPop(pool);
    return complete;
}

void metal_finish(id drawable, bool with_views)
{
    if (drawable && !with_views)
        SEND(void, id)(r.commands, NAME("presentDrawable:"), drawable);
    SEND(void)(r.commands, NAME("commit"));
    if (drawable && with_views) {
        SEND(void)(r.commands, NAME("waitUntilScheduled"));
        SEND(void)(drawable, NAME("present"));
    }
    RELEASE(r.commands);
}

bool metal_read(id texture, int w, int h, uint32_t *pixels)
{
    Number row = (Number)w * 4, rows = (Number)h;
    if (row * rows > r.readable_bytes) {
        RELEASE(r.readable);
        r.readable = SEND(id, Number, Number)(r.device, NAME("newBufferWithLength:options:"),
                                              row * rows, MEMORY_SHARED);
        r.readable_bytes = r.readable ? row * rows : 0;
    }
    if (!r.readable)
        return false;
    void *pool = objc_autoreleasePoolPush();
    id commands = SEND(id)(r.queue, NAME("commandBuffer"));
    id reader = SEND(id)(commands, NAME("blitCommandEncoder"));
    SEND(void, id, Number, Number, Origin, Size, id, Number, Number, Number)(
        reader,
        NAME("copyFromTexture:sourceSlice:sourceLevel:sourceOrigin:sourceSize:toBuffer:"
             "destinationOffset:destinationBytesPerRow:destinationBytesPerImage:"),
        texture, 0, 0, (Origin){0, 0, 0}, (Size){(Number)w, rows, 1}, r.readable, 0, row,
        row * rows);
    SEND(void)(reader, NAME("endEncoding"));
    SEND(void)(commands, NAME("commit"));
    SEND(void)(commands, NAME("waitUntilCompleted"));
    bool ok = !SEND(id)(commands, NAME("error"));
    if (ok)
        memcpy(pixels, SEND(const void *)(r.readable, NAME("contents")), row * rows);
    objc_autoreleasePoolPop(pool);
    return ok;
}

bool metal_render_part(const DrawList *list, int x, int y, int w, int h, uint32_t *pixels)
{
    void *pool = objc_autoreleasePoolPush();
    if (!r.part || w > r.part_w || h > r.part_h) {
        RELEASE(r.part);
        r.part_w = w > r.part_w ? w : r.part_w;
        r.part_h = h > r.part_h ? h : r.part_h;
        r.part = new_empty_texture(METAL_PIXELS, r.part_w, r.part_h, false, READ | DRAW_TO, true);
    }
    bool complete = true; // if it fails, trying again right away would not help
    bool ok = r.part != NULL;
    if (ok) {
        complete = render(list, r.part, x, y, r.part_w, r.part_h, r.shapes_alone, (ClearColor){0});
        metal_finish(NULL, false);
        ok = metal_read(r.part, w, h, pixels);
    }
    objc_autoreleasePoolPop(pool);
    if (!ok)
        memset(pixels, 0, (size_t)w * (size_t)h * sizeof *pixels);
    return complete;
}

void metal_shutdown(void)
{
    for (uint32_t i = 0; i < r.picture_count; i++)
        RELEASE(r.pictures[i]);
    free(r.pictures);
    id things[] = {r.readable, r.part, r.behind, r.atlas, r.nothing, r.copy, r.shapes_alone,
                   r.shapes, r.queue, r.device};
    objc_release_all(things, sizeof things / sizeof *things);
    memset(&r, 0, sizeof r);
}
