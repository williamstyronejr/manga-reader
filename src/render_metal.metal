// The shaders of render_metal.c, which compiles them when the app starts. They do the same as
// those in render_gl.c, where the glass is explained, and as render_cpu.c.
#include <metal_stdlib>
using namespace metal;

struct Frame {
    float2 origin; // the pixel of the window that the target begins with
    float2 size;   // of the target
    float2 view;   // size of the window
    float2 unused;
    float4 glass;  // size and mipmap level of a cell, width of the lens and the line
};

struct Shape { // the Quad of draw.h
    packed_float4 rect;
    float radius;
    uint color;
    int kind;
    packed_float2 glyph;
    uint unused[3];
};

struct Corner {
    float4 position [[position]];
    float4 rect [[flat]];
    float4 fill [[flat]];
    float2 glyph [[flat]];
    float radius [[flat]];
    int kind [[flat]];
};

constexpr sampler filtered(address::clamp_to_edge, filter::linear, mip_filter::linear);

vertex Corner shape_vertex(uint id [[vertex_id]], uint number [[instance_id]],
                           const device Shape *shapes [[buffer(0)]],
                           constant Frame &frame [[buffer(1)]])
{
    Shape s = shapes[number];
    float4 rect = float4(s.rect);
    float2 side = float2(float(id & 1), float(id >> 1));
    float2 p = rect.xy - 1.0 + side * (rect.zw + 2.0) - frame.origin; // room for smooth edges
    Corner c;
    c.rect = rect;
    c.fill = unpack_unorm4x8_to_float(s.color).zyxw; // 0xAARRGGBB begins with blue in memory
    c.glyph = float2(s.glyph);
    c.radius = s.radius;
    c.kind = s.kind;
    c.position = float4(p.x / frame.size.x * 2.0 - 1.0, 1.0 - p.y / frame.size.y * 2.0, 0.0, 1.0);
    return c;
}

static float3 look(texture2d<float> behind, float2 view, float2 at, float mipmap)
{
    return behind.sample(filtered, at / view, level(mipmap)).rgb;
}

// place: pixel of the window; pos: the same from the middle of the glass; q and d: see below
static float3 through_glass(Corner c, texture2d<float> behind, constant Frame &frame,
                            float2 place, float2 pos, float2 q, float d)
{
    const float weights[5] = {0.0625, 0.25, 0.375, 0.25, 0.0625};
    const float3 brightness = float3(0.2126, 0.7152, 0.0722);
    float2 at = place;
    if (c.glyph.x != 0.0) // mirrored at that edge
        at.x -= 2.0 * (pos.x - c.glyph.x * c.rect.z * 0.5);
    float3 blurred = float3(0.0);
    for (int y = 0; y < 5; y++)
        for (int x = 0; x < 5; x++)
            blurred += weights[x] * weights[y] *
                       look(behind, frame.view,
                            at + float2(float(x - 2), float(y - 2)) * frame.glass.x, frame.glass.y);
    float gray = dot(blurred, brightness);
    float3 color = saturate(gray + (blurred - gray) * 1.5);
    float2 side = float2(pos.x < 0.0 ? -1.0 : 1.0, pos.y < 0.0 ? -1.0 : 1.0);
    float2 normal = q.x > q.y ? float2(side.x, 0.0) : float2(0.0, side.y);
    if (q.x > 0.0 && q.y > 0.0)
        normal = normalize(q) * side;
    float lens = saturate(1.0 + d / frame.glass.z);
    lens *= lens;
    if (c.glyph.x == 0.0)
        color = mix(color, look(behind, frame.view,
                                place - normal * lens * frame.glass.z * 2.0, 0.0), lens * 0.5);
    color = mix(color, c.fill.rgb, c.fill.a);
    float light = dot(normal, float2(-0.4472, -0.8944));
    float edge = saturate(1.0 + d / frame.glass.w);
    bool dark = dot(c.fill.rgb, brightness) < 0.5;
    float shine = edge * (dark ? 0.12 + 0.4 * light * light : 0.14 + 0.1 * abs(light));
    return mix(color, float3(dark ? 1.0 : 0.0), shine);
}

fragment float4 shape_fragment(Corner c [[stage_in]], constant Frame &frame [[buffer(0)]],
                               texture2d<float> picture [[texture(0)]],
                               texture2d<float> atlas [[texture(1)]],
                               texture2d<float> behind [[texture(2)]])
{
    float2 place = c.position.xy + frame.origin;
    float2 at = place - c.rect.xy; // from the corner of the shape
    float2 pos = at - c.rect.zw * 0.5;
    float2 q = abs(pos) - c.rect.zw * 0.5 + c.radius;
    float d = length(max(q, float2(0.0))) + min(max(q.x, q.y), 0.0) - c.radius; // to its edge
    float cover = saturate(0.5 - d);
    // Always, because which mipmap it is follows from the pixels next to this one.
    float3 color = picture.sample(filtered, at / c.rect.zw).rgb;
    if (c.kind == 3)
        return float4(through_glass(c, behind, frame, place, pos, q, d), c.glyph.y * cover);
    if (c.kind == 2)
        cover *= atlas.read(uint2(max(c.glyph + at, float2(0.0)))).r;
    return float4(c.kind == 1 ? color : c.fill.rgb, c.fill.a * cover);
}

// One triangle that covers everything, to copy the window at another size.
struct Copy {
    float4 position [[position]];
    float2 at;
};

vertex Copy copy_vertex(uint id [[vertex_id]])
{
    Copy c;
    c.at = float2(float((id << 1) & 2), float(id & 2));
    c.position = float4(c.at.x * 2.0 - 1.0, 1.0 - c.at.y * 2.0, 0.0, 1.0);
    return c;
}

fragment float4 copy_fragment(Copy c [[stage_in]], texture2d<float> picture [[texture(0)]])
{
    return picture.sample(filtered, c.at, level(0.0));
}
