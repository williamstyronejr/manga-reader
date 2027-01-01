// Draws a DrawList with Direct3D 11, for Windows. Works with any GPU that can do Direct3D 10.
#ifndef RENDER_D3D11_H
#define RENDER_D3D11_H

#include <stdbool.h>

#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#include <windows.h>
#include <d3d11.h>

#include "draw.h"

// Loads the driver and gets everything ready. Needs no window: safe to call on a loading
// thread, as long as only the drawing thread calls anything below. flags: of
// D3D11CreateDevice. Returns false if there is no such device; then nothing is left behind.
bool d3d_init(D3D_DRIVER_TYPE type, UINT flags);
ID3D11Device *d3d_device(void); // still belongs to the renderer

// Where to draw from now on: DXGI_FORMAT_R8G8B8A8_UNORM, and usable both as a target and in
// shaders. NULL lets go of the last one, which a window needs before it changes its size.
bool d3d_set_target(ID3D11Texture2D *target);

// Copies new pictures to the GPU, a few per frame so that scrolling stays smooth. The target
// must have the size of the list. Returns false if some had to wait and another frame should
// follow.
bool d3d_render(const DrawList *list);

void d3d_shutdown(void); // does nothing if there was no d3d_init

#endif
