// Direct3D 11 for render_test.c. Without a GPU, Windows draws with the processor. If the
// "Graphics Tools" of Windows are installed, this also fails for every wrong use of Direct3D.
#define INITGUID
#include "../src/render_d3d11.h"
#include "render_test.h"

#include <d3d11sdklayers.h>
#include <dxgi.h>
#include <stdio.h>
#include <string.h>

static ID3D11Texture2D *target, *readable;
static ID3D11InfoQueue *messages;

static void print_name(void)
{
    IDXGIDevice *device = NULL;
    IDXGIAdapter *adapter = NULL;
    DXGI_ADAPTER_DESC desc;
    ID3D11Device_QueryInterface(d3d_device(), &IID_IDXGIDevice, (void **)&device);
    if (device && SUCCEEDED(IDXGIDevice_GetAdapter(device, &adapter)) &&
        SUCCEEDED(IDXGIAdapter_GetDesc(adapter, &desc)))
        printf("%ls, feature level %x, %s\n", desc.Description,
               (unsigned)ID3D11Device_GetFeatureLevel(d3d_device()),
               messages ? "checked by Direct3D" : "without the checks of Direct3D");
    if (adapter)
        IDXGIAdapter_Release(adapter);
    if (device)
        IDXGIDevice_Release(device);
}

static bool open_d3d(int width, int height)
{
    if (!d3d_init(D3D_DRIVER_TYPE_HARDWARE, D3D11_CREATE_DEVICE_DEBUG) &&
        !d3d_init(D3D_DRIVER_TYPE_HARDWARE, 0) &&
        !d3d_init(D3D_DRIVER_TYPE_WARP, D3D11_CREATE_DEVICE_DEBUG) &&
        !d3d_init(D3D_DRIVER_TYPE_WARP, 0))
        return false;
    ID3D11Device_QueryInterface(d3d_device(), &IID_ID3D11InfoQueue, (void **)&messages);
    print_name();
    D3D11_TEXTURE2D_DESC desc = {
        .Width = (UINT)width, .Height = (UINT)height, .MipLevels = 1, .ArraySize = 1,
        .Format = DXGI_FORMAT_R8G8B8A8_UNORM, .SampleDesc.Count = 1,
        .BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET};
    if (FAILED(ID3D11Device_CreateTexture2D(d3d_device(), &desc, NULL, &target)))
        return false;
    desc.BindFlags = 0;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    return SUCCEEDED(ID3D11Device_CreateTexture2D(d3d_device(), &desc, NULL, &readable)) &&
           d3d_set_target(target);
}

// Prints what Direct3D has to say. Returns false if something was wrong.
static bool check_messages(void)
{
    bool ok = true;
    if (!messages)
        return ok;
    UINT64 count = ID3D11InfoQueue_GetNumStoredMessages(messages);
    for (UINT64 i = 0; i < count; i++) {
        union {
            D3D11_MESSAGE message;
            char bytes[4096];
        } m;
        SIZE_T size = sizeof m;
        if (FAILED(ID3D11InfoQueue_GetMessage(messages, i, &m.message, &size)) ||
            m.message.Severity > D3D11_MESSAGE_SEVERITY_WARNING)
            continue;
        printf("%.*s\n", (int)m.message.DescriptionByteLength, m.message.pDescription);
        ok = false;
    }
    ID3D11InfoQueue_ClearStoredMessages(messages);
    return ok;
}

static bool read_d3d(uint32_t *pixels)
{
    ID3D11DeviceContext *context;
    D3D11_MAPPED_SUBRESOURCE mapped;
    D3D11_TEXTURE2D_DESC desc;
    ID3D11Texture2D_GetDesc(target, &desc);
    ID3D11Device_GetImmediateContext(d3d_device(), &context);
    ID3D11DeviceContext_CopyResource(context, (ID3D11Resource *)readable,
                                     (ID3D11Resource *)target);
    bool ok = SUCCEEDED(ID3D11DeviceContext_Map(context, (ID3D11Resource *)readable, 0,
                                                D3D11_MAP_READ, 0, &mapped));
    for (UINT y = 0; ok && y < desc.Height; y++) {
        const uint8_t *row = (const uint8_t *)mapped.pData + y * mapped.RowPitch;
        for (UINT x = 0; x < desc.Width; x++, row += 4)
            *pixels++ = (uint32_t)row[3] << 24 | (uint32_t)row[0] << 16 | (uint32_t)row[1] << 8 |
                        row[2];
    }
    if (ok)
        ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)readable, 0);
    ID3D11DeviceContext_Release(context);
    return check_messages() && ok;
}

static void close_d3d(void)
{
    ID3D11Texture2D_Release(target);
    ID3D11Texture2D_Release(readable);
    if (messages)
        ID3D11InfoQueue_Release(messages);
    d3d_shutdown();
}

const TestRenderer test_renderer = {"Direct3D 11", open_d3d, d3d_render, NULL, read_d3d,
                                    close_d3d};
