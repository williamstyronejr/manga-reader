// Windows: GDI blit from a plain memory buffer.
#include "present.h"

#include <stdlib.h>

#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3native.h>

static HWND hwnd;
static uint32_t *buffer;
static size_t capacity; // pixels

bool present_init(GLFWwindow *window)
{
    hwnd = glfwGetWin32Window(window);
    return hwnd != NULL;
}

uint32_t *present_acquire(int width, int height, int *stride)
{
    size_t need = (size_t)width * (size_t)height;
    if (need > capacity) {
        free(buffer);
        buffer = malloc(need * sizeof *buffer);
        capacity = buffer ? need : 0;
    }
    *stride = width;
    return buffer;
}

void present_commit(int width, int height)
{
    BITMAPINFO info = {0};
    info.bmiHeader.biSize = sizeof info.bmiHeader;
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height; // negative: top row first
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;

    HDC dc = GetDC(hwnd);
    SetDIBitsToDevice(dc, 0, 0, (DWORD)width, (DWORD)height, 0, 0, 0, (UINT)height,
                      buffer, &info, DIB_RGB_COLORS);
    ReleaseDC(hwnd, dc);
}

void present_shutdown(void)
{
    free(buffer);
    buffer = NULL;
    capacity = 0;
}
