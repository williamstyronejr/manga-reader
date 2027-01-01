#include "render_d3d11.h"
#include "render_gpu.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

// Made from render_d3d11.hlsl.
#include "shape_vertex.h"
#include "shape_pixel.h"
#include "copy_vertex.h"
#include "copy_pixel.h"

enum { PICTURE, ATLAS, BEHIND }; // where the shaders look for them

typedef struct {
    float width, height, unused[2];
    GlassSize glass;
} Frame;

// A texture that can be drawn to as well.
typedef struct {
    ID3D11RenderTargetView *target;
    ID3D11ShaderResourceView *view;
    int width, height;
} Canvas;

static struct {
    ID3D11Device *device;
    ID3D11DeviceContext *context;
    ID3D11VertexShader *shape_vertex, *copy_vertex;
    ID3D11PixelShader *shape_pixel, *copy_pixel;
    ID3D11InputLayout *layout;
    ID3D11BlendState *blend;
    ID3D11RasterizerState *both_sides;
    ID3D11SamplerState *sampler;
    ID3D11Buffer *frame, *quads;
    int quads_capacity;
    Canvas target;
    Canvas behind; // what is behind glass, at half the size of the target
    ID3D11Texture2D *atlas;
    ID3D11ShaderResourceView *atlas_view;
    int atlas_size;
    ID3D11ShaderResourceView **pictures; // number 1 is the first; NULL where one is gone
    uint32_t picture_count;
} r;

#define RELEASE(thing)                                                                     \
    do {                                                                                   \
        if (thing)                                                                         \
            IUnknown_Release((IUnknown *)(thing));                                         \
        (thing) = NULL;                                                                    \
    } while (0)

static bool make_shaders(void)
{
    static const D3D11_INPUT_ELEMENT_DESC fields[] = {
#define FIELD(name, format, field)                                                         \
    {name, 0, format, 0, offsetof(Quad, field), D3D11_INPUT_PER_INSTANCE_DATA, 1}
        FIELD("RECT", DXGI_FORMAT_R32G32B32A32_FLOAT, x),
        FIELD("RADIUS", DXGI_FORMAT_R32_FLOAT, radius),
        FIELD("COLOR", DXGI_FORMAT_R8G8B8A8_UNORM, color),
        FIELD("KIND", DXGI_FORMAT_R32_SINT, kind),
        FIELD("GLYPH", DXGI_FORMAT_R32G32_FLOAT, u),
#undef FIELD
    };
    ID3D11Device *d = r.device;
    return SUCCEEDED(ID3D11Device_CreateVertexShader(d, shape_vertex, sizeof shape_vertex, NULL,
                                                     &r.shape_vertex)) &&
           SUCCEEDED(ID3D11Device_CreatePixelShader(d, shape_pixel, sizeof shape_pixel, NULL,
                                                    &r.shape_pixel)) &&
           SUCCEEDED(ID3D11Device_CreateVertexShader(d, copy_vertex, sizeof copy_vertex, NULL,
                                                     &r.copy_vertex)) &&
           SUCCEEDED(ID3D11Device_CreatePixelShader(d, copy_pixel, sizeof copy_pixel, NULL,
                                                    &r.copy_pixel)) &&
           SUCCEEDED(ID3D11Device_CreateInputLayout(d, fields, ARRAYSIZE(fields), shape_vertex,
                                                    sizeof shape_vertex, &r.layout));
}

static bool make_states(void)
{
    // Keep the window itself opaque: only colors are blended, not its alpha.
    D3D11_BLEND_DESC blend = {.RenderTarget[0] = {
        .BlendEnable = TRUE,
        .SrcBlend = D3D11_BLEND_SRC_ALPHA, .DestBlend = D3D11_BLEND_INV_SRC_ALPHA,
        .BlendOp = D3D11_BLEND_OP_ADD,
        .SrcBlendAlpha = D3D11_BLEND_ZERO, .DestBlendAlpha = D3D11_BLEND_ONE,
        .BlendOpAlpha = D3D11_BLEND_OP_ADD,
        .RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL}};
    D3D11_RASTERIZER_DESC both_sides = {.FillMode = D3D11_FILL_SOLID, .CullMode = D3D11_CULL_NONE,
                                        .DepthClipEnable = TRUE};
    D3D11_SAMPLER_DESC sampler = {
        .Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR, .AddressU = D3D11_TEXTURE_ADDRESS_CLAMP,
        .AddressV = D3D11_TEXTURE_ADDRESS_CLAMP, .AddressW = D3D11_TEXTURE_ADDRESS_CLAMP,
        .ComparisonFunc = D3D11_COMPARISON_NEVER, .MaxLOD = D3D11_FLOAT32_MAX};
    D3D11_BUFFER_DESC frame = {.ByteWidth = sizeof(Frame), .Usage = D3D11_USAGE_DEFAULT,
                               .BindFlags = D3D11_BIND_CONSTANT_BUFFER};
    return SUCCEEDED(ID3D11Device_CreateBlendState(r.device, &blend, &r.blend)) &&
           SUCCEEDED(ID3D11Device_CreateRasterizerState(r.device, &both_sides, &r.both_sides)) &&
           SUCCEEDED(ID3D11Device_CreateSamplerState(r.device, &sampler, &r.sampler)) &&
           SUCCEEDED(ID3D11Device_CreateBuffer(r.device, &frame, NULL, &r.frame));
}

bool d3d_init(D3D_DRIVER_TYPE type, UINT flags)
{
    // Loaded at runtime: the first frame does not need it.
    HMODULE library = LoadLibraryExW(L"d3d11.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    PFN_D3D11_CREATE_DEVICE create =
        library ? (PFN_D3D11_CREATE_DEVICE)(void *)GetProcAddress(library, "D3D11CreateDevice")
                : NULL;
    static const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1,
                                               D3D_FEATURE_LEVEL_10_0};
    if (!create || FAILED(create(NULL, type, NULL, flags, levels, ARRAYSIZE(levels),
                                 D3D11_SDK_VERSION, &r.device, NULL, &r.context)))
        return false;
    if (make_shaders() && make_states())
        return true;
    d3d_shutdown();
    return false;
}

ID3D11Device *d3d_device(void)
{
    return r.device;
}

static void free_canvas(Canvas *canvas)
{
    RELEASE(canvas->target);
    RELEASE(canvas->view);
    *canvas = (Canvas){0};
}

static bool make_canvas(Canvas *canvas, ID3D11Texture2D *texture)
{
    D3D11_TEXTURE2D_DESC desc;
    ID3D11Texture2D_GetDesc(texture, &desc);
    ID3D11Resource *resource = (ID3D11Resource *)texture;
    *canvas = (Canvas){.width = (int)desc.Width, .height = (int)desc.Height};
    if (SUCCEEDED(ID3D11Device_CreateRenderTargetView(r.device, resource, NULL,
                                                      &canvas->target)) &&
        SUCCEEDED(ID3D11Device_CreateShaderResourceView(r.device, resource, NULL, &canvas->view)))
        return true;
    free_canvas(canvas);
    return false;
}

bool d3d_set_target(ID3D11Texture2D *target)
{
    ID3D11DeviceContext_ClearState(r.context);
    free_canvas(&r.target);
    if (target)
        return make_canvas(&r.target, target);
    ID3D11DeviceContext_Flush(r.context); // otherwise it may still be held on to
    return true;
}

// With mipmaps, which are filled later.
static ID3D11Texture2D *new_mipmapped(int width, int height)
{
    D3D11_TEXTURE2D_DESC desc = {
        .Width = (UINT)width, .Height = (UINT)height, .ArraySize = 1,
        .Format = DXGI_FORMAT_R8G8B8A8_UNORM, .SampleDesc.Count = 1,
        .BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET,
        .MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS};
    ID3D11Texture2D *texture = NULL;
    ID3D11Device_CreateTexture2D(r.device, &desc, NULL, &texture);
    return texture;
}

static void take_glyphs(const GlyphAtlas *atlas)
{
    if (atlas->size != r.atlas_size) { // new, or larger than before
        RELEASE(r.atlas_view);
        RELEASE(r.atlas);
        r.atlas_size = 0;
        D3D11_TEXTURE2D_DESC desc = {
            .Width = (UINT)atlas->size, .Height = (UINT)atlas->size, .MipLevels = 1,
            .ArraySize = 1, .Format = DXGI_FORMAT_R8_UNORM, .SampleDesc.Count = 1,
            .BindFlags = D3D11_BIND_SHADER_RESOURCE};
        D3D11_SUBRESOURCE_DATA data = {.pSysMem = atlas->pixels,
                                       .SysMemPitch = (UINT)atlas->size};
        if (SUCCEEDED(ID3D11Device_CreateTexture2D(r.device, &desc, &data, &r.atlas)) &&
            SUCCEEDED(ID3D11Device_CreateShaderResourceView(r.device, (ID3D11Resource *)r.atlas,
                                                            NULL, &r.atlas_view)))
            r.atlas_size = atlas->size;
    } else if (atlas->dirty_top < atlas->dirty_bottom) {
        D3D11_BOX rows = {0, (UINT)atlas->dirty_top, 0, (UINT)atlas->size,
                          (UINT)atlas->dirty_bottom, 1};
        ID3D11DeviceContext_UpdateSubresource(
            r.context, (ID3D11Resource *)r.atlas, 0, &rows,
            atlas->pixels + (size_t)atlas->dirty_top * (size_t)atlas->size, (UINT)atlas->size, 0);
    }
    ID3D11DeviceContext_PSSetShaderResources(r.context, ATLAS, 1, &r.atlas_view);
}

static uint32_t new_texture(const Image *image)
{
    uint32_t place = 0;
    while (place < r.picture_count && r.pictures[place])
        place++;
    if (place == r.picture_count) {
        uint32_t count = r.picture_count ? r.picture_count * 2 : 64;
        ID3D11ShaderResourceView **more = realloc(r.pictures, count * sizeof *more);
        if (!more)
            return 0;
        memset(more + r.picture_count, 0, (count - r.picture_count) * sizeof *more);
        r.pictures = more;
        r.picture_count = count;
    }
    ID3D11Texture2D *texture = new_mipmapped(image->width, image->height);
    if (!texture)
        return 0;
    ID3D11ShaderResourceView *view = NULL;
    ID3D11Device_CreateShaderResourceView(r.device, (ID3D11Resource *)texture, NULL, &view);
    if (view) {
        ID3D11DeviceContext_UpdateSubresource(r.context, (ID3D11Resource *)texture, 0, NULL,
                                              image->pixels, (UINT)image->width * 4, 0);
        ID3D11DeviceContext_GenerateMips(r.context, view);
    }
    RELEASE(texture); // the view keeps it
    r.pictures[place] = view;
    return view ? place + 1 : 0;
}

static void free_texture(uint32_t texture)
{
    RELEASE(r.pictures[texture - 1]);
}

static void draw_quads(int first, int count, uint32_t texture)
{
    if (texture)
        ID3D11DeviceContext_PSSetShaderResources(r.context, PICTURE, 1, &r.pictures[texture - 1]);
    ID3D11DeviceContext_DrawInstanced(r.context, 4, (UINT)count, 0, (UINT)first);
}

static void draw_to(const Canvas *canvas)
{
    D3D11_VIEWPORT all = {.Width = (float)canvas->width, .Height = (float)canvas->height,
                          .MaxDepth = 1};
    ID3D11DeviceContext_OMSetRenderTargets(r.context, 1, &canvas->target, NULL);
    ID3D11DeviceContext_RSSetViewports(r.context, 1, &all);
}

static void use_shape_shaders(void)
{
    ID3D11DeviceContext_IASetInputLayout(r.context, r.layout);
    ID3D11DeviceContext_VSSetShader(r.context, r.shape_vertex, NULL, 0);
    ID3D11DeviceContext_PSSetShader(r.context, r.shape_pixel, NULL, 0);
    ID3D11DeviceContext_OMSetBlendState(r.context, r.blend, NULL, 0xFFFFFFFF);
}

static void copy_behind(const DrawList *list)
{
    int w = (list->width + 1) / 2, h = (list->height + 1) / 2;
    if (w != r.behind.width || h != r.behind.height) {
        free_canvas(&r.behind);
        ID3D11Texture2D *texture = new_mipmapped(w, h);
        bool ok = texture && make_canvas(&r.behind, texture);
        RELEASE(texture);
        if (!ok)
            return;
    }
    // Nothing can be drawn to while shaders may look at it.
    ID3D11ShaderResourceView *none = NULL;
    ID3D11DeviceContext_PSSetShaderResources(r.context, BEHIND, 1, &none);
    draw_to(&r.behind);
    ID3D11DeviceContext_PSSetShaderResources(r.context, PICTURE, 1, &r.target.view);
    ID3D11DeviceContext_IASetInputLayout(r.context, NULL); // it only needs to count to three
    ID3D11DeviceContext_VSSetShader(r.context, r.copy_vertex, NULL, 0);
    ID3D11DeviceContext_PSSetShader(r.context, r.copy_pixel, NULL, 0);
    ID3D11DeviceContext_OMSetBlendState(r.context, NULL, NULL, 0xFFFFFFFF);
    ID3D11DeviceContext_Draw(r.context, 3, 0);

    ID3D11DeviceContext_PSSetShaderResources(r.context, PICTURE, 1, &none);
    draw_to(&r.target);
    use_shape_shaders();
    ID3D11DeviceContext_GenerateMips(r.context, r.behind.view);
    ID3D11DeviceContext_PSSetShaderResources(r.context, BEHIND, 1, &r.behind.view);
}

static bool take_quads(const DrawList *list)
{
    if (list->count > r.quads_capacity) {
        RELEASE(r.quads);
        r.quads_capacity = 0;
        D3D11_BUFFER_DESC desc = {.ByteWidth = (UINT)((size_t)list->capacity * sizeof(Quad)),
                                  .Usage = D3D11_USAGE_DYNAMIC,
                                  .BindFlags = D3D11_BIND_VERTEX_BUFFER,
                                  .CPUAccessFlags = D3D11_CPU_ACCESS_WRITE};
        if (FAILED(ID3D11Device_CreateBuffer(r.device, &desc, NULL, &r.quads)))
            return false;
        r.quads_capacity = list->capacity;
    }
    D3D11_MAPPED_SUBRESOURCE mapped;
    if (!list->count)
        return true;
    if (FAILED(ID3D11DeviceContext_Map(r.context, (ID3D11Resource *)r.quads, 0,
                                       D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
        return false;
    memcpy(mapped.pData, list->quads, (size_t)list->count * sizeof *list->quads);
    ID3D11DeviceContext_Unmap(r.context, (ID3D11Resource *)r.quads, 0);
    return true;
}

bool d3d_render(const DrawList *list)
{
    static const GpuSteps steps = {take_glyphs, new_texture, free_texture, draw_quads,
                                   copy_behind};
    if (!r.target.target || !take_quads(list))
        return true; // trying again right away would not help
    Frame frame = {.width = (float)list->width, .height = (float)list->height,
                   .glass = gpu_glass_size(list->scale)};
    ID3D11DeviceContext_UpdateSubresource(r.context, (ID3D11Resource *)r.frame, 0, NULL, &frame,
                                          0, 0);
    const float background[] = {(float)(list->background >> 16 & 255) / 255,
                                (float)(list->background >> 8 & 255) / 255,
                                (float)(list->background & 255) / 255, 1};
    ID3D11DeviceContext_ClearRenderTargetView(r.context, r.target.target, background);

    // All of it each time: showing a frame in a window takes the target away.
    const UINT step = sizeof(Quad), start = 0;
    draw_to(&r.target);
    use_shape_shaders();
    ID3D11DeviceContext_IASetPrimitiveTopology(r.context, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    ID3D11DeviceContext_IASetVertexBuffers(r.context, 0, 1, &r.quads, &step, &start);
    ID3D11DeviceContext_RSSetState(r.context, r.both_sides);
    ID3D11DeviceContext_VSSetConstantBuffers(r.context, 0, 1, &r.frame);
    ID3D11DeviceContext_PSSetConstantBuffers(r.context, 0, 1, &r.frame);
    ID3D11DeviceContext_PSSetSamplers(r.context, 0, 1, &r.sampler);
    return gpu_draw(&steps, list);
}

void d3d_shutdown(void)
{
    if (r.context)
        ID3D11DeviceContext_ClearState(r.context);
    for (uint32_t i = 0; i < r.picture_count; i++)
        RELEASE(r.pictures[i]);
    free(r.pictures);
    free_canvas(&r.target);
    free_canvas(&r.behind);
    RELEASE(r.atlas_view);
    RELEASE(r.atlas);
    RELEASE(r.quads);
    RELEASE(r.frame);
    RELEASE(r.sampler);
    RELEASE(r.both_sides);
    RELEASE(r.blend);
    RELEASE(r.layout);
    RELEASE(r.copy_pixel);
    RELEASE(r.copy_vertex);
    RELEASE(r.shape_pixel);
    RELEASE(r.shape_vertex);
    RELEASE(r.context);
    RELEASE(r.device);
    memset(&r, 0, sizeof r);
}
