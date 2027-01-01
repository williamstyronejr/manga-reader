// The shaders of render_d3d11.c; compiled to bytecode while the app is built. They do the same
// as those in render_gl.c, where the glass is explained, and as render_cpu.c.

cbuffer Frame : register(b0)
{
    float2 view;
    float2 unused;
    float4 glass; // size and mipmap level of a cell, width of the lens and the line
};

Texture2D picture : register(t0);
Texture2D atlas : register(t1);
Texture2D behind : register(t2);
SamplerState filtered : register(s0);

struct Shape
{
    float4 rect : RECT;
    float radius : RADIUS;
    float4 color : COLOR;
    int kind : KIND;
    float2 glyph : GLYPH;
};

struct Corner
{
    float4 position : SV_Position;
    float2 pos : POS;
    float2 place : PLACE;
    nointerpolation float2 half_size : HALF_SIZE;
    nointerpolation float corner : CORNER;
    nointerpolation float4 fill : FILL;
    nointerpolation int what : WHAT;
    nointerpolation float2 letter : LETTER;
};

Corner shape_vertex(Shape s, uint id : SV_VertexID)
{
    float2 side = float2(id & 1, id >> 1);
    float2 p = s.rect.xy - 1.0 + side * (s.rect.zw + 2.0); // room for smooth edges
    Corner c;
    c.half_size = s.rect.zw * 0.5;
    c.corner = s.radius;
    c.fill = s.color.zyxw; // 0xAARRGGBB begins with blue in memory
    c.what = s.kind;
    c.letter = s.glyph;
    c.pos = p - s.rect.xy - c.half_size;
    c.place = p;
    c.position = float4(p.x / view.x * 2.0 - 1.0, 1.0 - p.y / view.y * 2.0, 0.0, 1.0);
    return c;
}

float3 look(float2 at, float level) // at a pixel of the window
{
    return behind.SampleLevel(filtered, at / view, level).rgb;
}

float3 through_glass(Corner c, float2 q, float d)
{
    static const float weights[5] = {0.0625, 0.25, 0.375, 0.25, 0.0625};
    static const float3 brightness = float3(0.2126, 0.7152, 0.0722);
    float2 at = c.place;
    if (c.letter.x != 0.0) // mirrored at that edge
        at.x -= 2.0 * (c.pos.x - c.letter.x * c.half_size.x);
    float3 blurred = 0.0;
    for (int y = 0; y < 5; y++)
        for (int x = 0; x < 5; x++)
            blurred += weights[x] * weights[y] *
                       look(at + float2(x - 2, y - 2) * glass.x, glass.y);
    float gray = dot(blurred, brightness);
    float3 color = saturate(gray + (blurred - gray) * 1.5);
    float2 side = float2(c.pos.x < 0.0 ? -1.0 : 1.0, c.pos.y < 0.0 ? -1.0 : 1.0);
    float2 normal = q.x > q.y ? float2(side.x, 0.0) : float2(0.0, side.y);
    if (q.x > 0.0 && q.y > 0.0)
        normal = normalize(q) * side;
    float lens = saturate(1.0 + d / glass.z);
    lens *= lens;
    if (c.letter.x == 0.0)
        color = lerp(color, look(c.place - normal * lens * glass.z * 2.0, 0.0), lens * 0.5);
    color = lerp(color, c.fill.rgb, c.fill.a);
    float light = dot(normal, float2(-0.4472, -0.8944));
    float edge = saturate(1.0 + d / glass.w);
    bool dark = dot(c.fill.rgb, brightness) < 0.5;
    float shine = edge * (dark ? 0.12 + 0.4 * light * light : 0.14 + 0.1 * abs(light));
    return lerp(color, dark ? 1.0 : 0.0, shine);
}

float4 shape_pixel(Corner c) : SV_Target
{
    float2 q = abs(c.pos) - c.half_size + c.corner;
    float d = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - c.corner;
    float cover = saturate(0.5 - d);
    float2 at = c.pos + c.half_size;
    // Pictures begin with blue too, but the GPU takes that for red.
    float3 color = picture.Sample(filtered, at / (c.half_size * 2.0)).bgr;
    if (c.what == 3)
        return float4(through_glass(c, q, d), c.letter.y * cover);
    if (c.what == 2)
        cover *= atlas.Load(int3(c.letter + at, 0)).r;
    return float4(c.what == 1 ? color : c.fill.rgb, c.fill.a * cover);
}

// One triangle that covers everything, to copy the window at another size.
struct Copy
{
    float4 position : SV_Position;
    float2 at : AT;
};

Copy copy_vertex(uint id : SV_VertexID)
{
    Copy c;
    c.at = float2((id << 1) & 2, id & 2);
    c.position = float4(c.at.x * 2.0 - 1.0, 1.0 - c.at.y * 2.0, 0.0, 1.0);
    return c;
}

float4 copy_pixel(Copy c) : SV_Target
{
    return picture.SampleLevel(filtered, c.at, 0.0);
}
