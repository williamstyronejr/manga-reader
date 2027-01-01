// Native window for Windows 10 and later.
//
// The first frame is drawn by the CPU, so the window shows up right away. Meanwhile a second
// thread loads the GPU driver; then Direct3D takes over the same window. If there is no
// Direct3D, the CPU goes on drawing.
//
// If the driver crashes or is replaced, Direct3D starts over with a new device. The CPU cannot
// fill in then, because Windows does not show what it draws in a window that Direct3D has used.
// So the last frame stays for a moment, and if the driver does not come back, or keeps
// crashing, the driver of Windows that does without a GPU is used.
#define INITGUID
#include "render_d3d11.h"

#include <d3d11_4.h>
#include <dxgi1_3.h>
#include <shellapi.h>
#include <windowsx.h>

#include "last_frame.h"
#include "platform_internal.h"
#include "present.h"
#include "render_cpu.h"
#include "thread.h"
#include "touch.h"

#include <stdio.h>
#include <stdlib.h>

// How often to redraw while the GPU is loading, which drawing with the CPU slows down.
#define LOADING_FRAME_NS 150000000u
// Between two frames if nothing else sets the pace: with the CPU, and after one that changed
// nothing. A mouse can move a thousand times a second.
#define FRAME_NS 16000000u
// The screen should be done with a frame long before this.
#define LATE_FRAME_NS 100000000u
// How often to look whether the window can be seen again, after the system said it cannot.
#define HIDDEN_NS 500000000u
// Crashes of the driver count together if there is less than this between them.
#define CRASHES_NS 60000000000u

enum {
    TIMER = 1,
    NOTICE = WM_APP, // something has happened to the icon of plat_notify
    GPU_CRASHES = 3, // after more than these, do without the GPU...
    MAX_CRASHES = 6, // ...and after more than these, give up
    GPU_TRIES = 20,  // to open it again, while its driver is being replaced
    GPU_TRY_MS = 100,
    MICROSOFT = 0x1414, NO_GPU = 0x8C, // what the driver that does without a GPU calls itself
    SWAP_CHAIN_FLAGS = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT,
    // These are places on the keyboard, named after the US layout.
    PLACE_V = 0x2F,
    PLACE_MINUS = 0x0C
};

typedef enum { GPU_NONE, GPU_LOADING, GPU_LOADED, GPU_ACTIVE } GpuState;

static struct {
    HWND window;
    bool open; // messages before and after that are not for us
    bool failed;
    int width, height; // in pixels; 0 while minimized
    float scale;
    HANDLE poke;  // event: another thread wants something
    HANDLE timer; // for when the next frame is not due yet
    bool notice;  // there is an icon next to the clock, see plat_notify
    bool resized;
    bool drawing;
    uint64_t next_frame; // not before this, unless the size has changed
    LastFrame last;

    GpuState state;
    Thread loading;
    bool gpu_only;       // the GPU has drawn to the window, so the CPU no longer can
    bool software;       // there is no real GPU behind it
    int crashes;         // one after the other
    uint64_t crashed_at; // the last time
    IDXGIFactory2 *factory;
    IDXGISwapChain2 *chain;
    int chain_width, chain_height;
    uint32_t chain_background;
    HANDLE pace;   // tells when the screen can take another frame
    bool ready;    // it has told
    uint64_t late; // when to go on without that
    bool hidden;   // nobody can see the window

    int x, y; // pointer
    bool inside, pressed;
    bool repeated;        // the last key is being held
    uint64_t ignore_text; // until then, unless another key comes first: see on_char
    wchar_t first_half;   // of a character that takes two messages
} w;

static void fail(const char *message)
{
    fprintf(stderr, "manga-reader: %s\n", message);
    w.failed = true;
    plat_quit();
}

// ---------------------------------------------------------------- GPU

// What it reads of `w` does not change while it runs.
THREAD_FUNCTION(gpu_thread)
{
    (void)arg;
    if (!w.gpu_only)
        return d3d_init(D3D_DRIVER_TYPE_HARDWARE, 0);
    for (int i = 0; i < GPU_TRIES && w.crashes <= GPU_CRASHES; i++) {
        if (d3d_init(D3D_DRIVER_TYPE_HARDWARE, 0))
            return true;
        Sleep(GPU_TRY_MS);
    }
    return d3d_init(D3D_DRIVER_TYPE_WARP, 0);
}

static void gpu_start(void)
{
    if (thread_start(&w.loading, gpu_thread, NULL))
        w.state = GPU_LOADING;
}

// Collects the result of the loading thread, waiting for it if necessary.
static void gpu_finish_loading(void)
{
    DWORD ok = 0;
    WaitForSingleObject(w.loading, INFINITE);
    GetExitCodeThread(w.loading, &ok);
    CloseHandle(w.loading);
    w.state = ok ? GPU_LOADED : GPU_NONE;
    if (!ok && w.gpu_only && !plat.quit)
        fail("the GPU stopped responding");
    else if (!ok && !w.gpu_only)
        fprintf(stderr, "manga-reader: no Direct3D 11, drawing with the CPU instead\n");
    w.next_frame = 0;
    plat.dirty = true;
}

static bool chain_use_buffer(void)
{
    ID3D11Texture2D *buffer = NULL;
    if (FAILED(IDXGISwapChain2_GetBuffer(w.chain, 0, &IID_ID3D11Texture2D, (void **)&buffer)))
        return false;
    bool ok = d3d_set_target(buffer);
    ID3D11Texture2D_Release(buffer);
    w.chain_width = w.width;
    w.chain_height = w.height;
    return ok;
}

static bool chain_resize(void)
{
    if (w.chain_width == w.width && w.chain_height == w.height)
        return true;
    d3d_set_target(NULL);
    return SUCCEEDED(IDXGISwapChain2_ResizeBuffers(w.chain, 0, (UINT)w.width, (UINT)w.height,
                                                   DXGI_FORMAT_UNKNOWN, SWAP_CHAIN_FLAGS)) &&
           chain_use_buffer();
}

static void chain_close(void)
{
    d3d_set_target(NULL);
    if (w.pace)
        CloseHandle(w.pace);
    if (w.chain)
        IDXGISwapChain2_Release(w.chain);
    if (w.factory)
        IDXGIFactory2_Release(w.factory);
    w.pace = NULL;
    w.chain = NULL;
    w.factory = NULL;
}

// Wakes us up if the driver crashes while there is nothing to draw: the window may be empty
// then. Windows can do that since version 1607 of Windows 10; before, the next frame tells.
static void watch_device(void)
{
    ID3D11Device4 *device = NULL;
    DWORD number;
    if (FAILED(ID3D11Device_QueryInterface(d3d_device(), &IID_ID3D11Device4, (void **)&device)))
        return;
    ID3D11Device4_RegisterDeviceRemovedEvent(device, w.poke, &number);
    ID3D11Device4_Release(device);
}

static bool chain_open(void)
{
    IDXGIDevice *device = NULL;
    IDXGIAdapter *adapter = NULL;
    IDXGISwapChain1 *chain = NULL;
    DXGI_ADAPTER_DESC about = {0};
    DXGI_SWAP_CHAIN_DESC1 desc = {
        .Width = (UINT)w.width, .Height = (UINT)w.height,
        .Format = DXGI_FORMAT_R8G8B8A8_UNORM, .SampleDesc.Count = 1,
        .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT | DXGI_USAGE_SHADER_INPUT, // for glass
        .BufferCount = 2,
        .Scaling = DXGI_SCALING_NONE, // while the window is resized, nothing is stretched
        .SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD, .AlphaMode = DXGI_ALPHA_MODE_IGNORE,
        .Flags = SWAP_CHAIN_FLAGS};
    if (SUCCEEDED(ID3D11Device_QueryInterface(d3d_device(), &IID_IDXGIDevice,
                                              (void **)&device)) &&
        SUCCEEDED(IDXGIDevice_GetAdapter(device, &adapter)) &&
        SUCCEEDED(IDXGIAdapter_GetParent(adapter, &IID_IDXGIFactory2, (void **)&w.factory)) &&
        SUCCEEDED(IDXGIFactory2_CreateSwapChainForHwnd(w.factory, (IUnknown *)d3d_device(),
                                                       w.window, &desc, NULL, NULL, &chain))) {
        IDXGIFactory2_MakeWindowAssociation(w.factory, w.window,
                                            DXGI_MWA_NO_WINDOW_CHANGES | DXGI_MWA_NO_ALT_ENTER);
        IDXGISwapChain1_QueryInterface(chain, &IID_IDXGISwapChain2, (void **)&w.chain);
        IDXGISwapChain1_Release(chain);
    }
    if (adapter) {
        IDXGIAdapter_GetDesc(adapter, &about);
        IDXGIAdapter_Release(adapter);
    }
    w.software = about.VendorId == MICROSOFT && about.DeviceId == NO_GPU;
    if (device)
        IDXGIDevice_Release(device);
    if (w.chain && SUCCEEDED(IDXGISwapChain2_SetMaximumFrameLatency(w.chain, 1)))
        w.pace = IDXGISwapChain2_GetFrameLatencyWaitableObject(w.chain);
    if (w.pace && chain_use_buffer())
        return true;
    chain_close();
    return false;
}

// Lets go of the device, and gets another one.
static void gpu_restart(void)
{
    chain_close();
    d3d_shutdown();
    if (plat.app->pictures_lost)
        plat.app->pictures_lost();
    while (image_next_dead_texture()) {} // they are gone with the device
    last_frame_forget(&w.last);
    w.hidden = w.ready = false;
    w.next_frame = 0;
    w.state = GPU_NONE;
    gpu_start();
    if (w.state == GPU_NONE)
        fail("could not start the GPU again");
    plat.dirty = true;
}

static void gpu_crashed(void)
{
    uint64_t now = plat_now_ns();
    w.crashes = now - w.crashed_at < CRASHES_NS ? w.crashes + 1 : 1;
    w.crashed_at = now;
    if (w.crashes > MAX_CRASHES) {
        fail("the GPU stopped responding");
        return;
    }
    fprintf(stderr, "manga-reader: the GPU stopped responding (%08lX), starting it again\n",
            (unsigned long)ID3D11Device_GetDeviceRemovedReason(d3d_device()));
    gpu_restart();
}

// Whether the driver is still there, and the best there is. Not while drawing.
static void gpu_check(void)
{
    if (plat.lose_gpu || FAILED(ID3D11Device_GetDeviceRemovedReason(d3d_device()))) {
        plat.lose_gpu = false;
        gpu_crashed();
    } else if (w.software && !IDXGIFactory2_IsCurrent(w.factory)) {
        fprintf(stderr, "manga-reader: there is another driver for the GPU, starting over\n");
        w.crashes = 0;
        gpu_restart();
    }
}

// Moves the window from CPU to GPU drawing, or to a new device.
static void gpu_take_over(void)
{
    if (chain_open()) {
        watch_device();
        w.state = GPU_ACTIVE;
        w.gpu_only = true;
        w.chain_background = UINT32_MAX;
        return;
    }
    if (w.gpu_only) {
        gpu_crashed();
        return;
    }
    fprintf(stderr, "manga-reader: Direct3D cannot draw to the window, using the CPU\n");
    d3d_shutdown();
    w.state = GPU_NONE;
}

static void gpu_shutdown(void)
{
    if (w.state == GPU_LOADING)
        gpu_finish_loading();
    if (w.state == GPU_ACTIVE)
        chain_close();
    if (w.state == GPU_LOADED || w.state == GPU_ACTIVE)
        d3d_shutdown();
}

// ---------------------------------------------------------------- Drawing

static void present_gpu(bool resized)
{
    if (!chain_resize()) {
        gpu_crashed();
        return;
    }
    // Shows where the window has grown but has no new frame yet.
    uint32_t background = plat.list.background;
    if (background != w.chain_background) {
        DXGI_RGBA color = {(float)(background >> 16 & 255) / 255,
                           (float)(background >> 8 & 255) / 255, (float)(background & 255) / 255,
                           1};
        IDXGISwapChain2_SetBackgroundColor(w.chain, &color);
        w.chain_background = background;
    }
    if (d3d_render(&plat.list)) {
        last_frame_set(&w.last, &plat.list);
    } else {
        last_frame_forget(&w.last);
        plat.dirty = true;
    }
    HRESULT result = IDXGISwapChain2_Present(w.chain, resized ? 0 : 1, 0);
    w.ready = false;
    w.late = plat_now_ns() + LATE_FRAME_NS;
    if (FAILED(result)) {
        gpu_crashed();
    } else if (result == DXGI_STATUS_OCCLUDED) {
        w.hidden = true;
        w.next_frame = plat_now_ns() + HIDDEN_NS;
        last_frame_forget(&w.last);
        plat.dirty = true;
    }
}

static void present_cpu(void)
{
    int stride;
    uint32_t *pixels = present_acquire(w.width, w.height, &stride);
    if (!pixels) {
        fail("could not get a window buffer");
        return;
    }
    cpu_render(&plat.list, pixels, stride);
    present_commit(w.width, w.height);
}

static bool can_draw(void)
{
    return w.width && w.height && !w.drawing && !plat.quit &&
           !(w.gpu_only && w.state == GPU_LOADING);
}

static void draw_frame(void)
{
    uint64_t start = plat_now_ns();
    bool resized = w.resized;
    w.drawing = true;
    plat_build_frame(w.width, w.height, w.scale);
    w.resized = false;
    w.next_frame = w.state == GPU_LOADING ? start + LOADING_FRAME_NS
                   : w.state == GPU_NONE ? start + FRAME_NS : 0;
    if (w.state == GPU_ACTIVE && last_frame_is(&w.last, &plat.list)) {
        w.next_frame = start + FRAME_NS;
        w.drawing = false;
        return;
    }
    bool take_over = w.state == GPU_LOADED;
    if (take_over)
        gpu_take_over();
    if (w.state == GPU_ACTIVE)
        present_gpu(resized);
    else if (!w.gpu_only)
        present_cpu();
    if (take_over && w.state == GPU_ACTIVE)
        present_shutdown(); // frees the CPU frames
    if (plat.app->presented && (w.state == GPU_ACTIVE || !w.gpu_only))
        plat.app->presented(w.state == GPU_ACTIVE, w.state != GPU_LOADING);
    w.drawing = false;
}

static bool should_draw(void)
{
    if (!plat.dirty || !can_draw())
        return false;
    uint64_t now = plat_now_ns();
    if (w.hidden) {
        if (now < w.next_frame)
            return false;
        w.next_frame = now + HIDDEN_NS;
        if (IDXGISwapChain2_Present(w.chain, 0, DXGI_PRESENT_TEST) == DXGI_STATUS_OCCLUDED)
            return false;
        w.hidden = false;
        w.next_frame = 0;
    }
    if (w.state == GPU_ACTIVE && !w.ready)
        w.ready = WaitForSingleObject(w.pace, 0) == WAIT_OBJECT_0 || now >= w.late;
    if (w.state == GPU_ACTIVE && !w.ready)
        return false;
    return w.resized || now >= w.next_frame;
}

static void paste(void)
{
    plat.paste = false;
    // Another program may be busy with it for a moment.
    for (int i = 0; !OpenClipboard(w.window); i++) {
        if (i == 5)
            return;
        Sleep(1);
    }
    HANDLE data = GetClipboardData(CF_UNICODETEXT);
    const wchar_t *wide = data ? GlobalLock(data) : NULL;
    char *text = NULL;
    if (wide) {
        int size = WideCharToMultiByte(CP_UTF8, 0, wide, -1, NULL, 0, NULL, NULL);
        text = size > 0 ? malloc((size_t)size) : NULL;
        if (text)
            WideCharToMultiByte(CP_UTF8, 0, wide, -1, text, size, NULL, NULL);
        GlobalUnlock(data);
    }
    CloseClipboard();
    if (text)
        plat_event((Event){.type = EVENT_PASTE, .text = text});
    free(text);
}

// Does everything that is due now. Returns false if there is no reason to do it again before
// something happens.
static bool take_turn(void)
{
    plat_check_wake();
    if (plat.paste)
        paste();
    if (w.state == GPU_LOADING && WaitForSingleObject(w.loading, 0) == WAIT_OBJECT_0)
        gpu_finish_loading();
    if (w.state == GPU_ACTIVE && !w.drawing && !plat.quit)
        gpu_check();
    if (!should_draw())
        return false;
    draw_frame();
    return true;
}

// ---------------------------------------------------------------- Keys

// wide and large are the parameters of the message.
static int place_of(WPARAM wide, LPARAM large)
{
    // Without the second flag, the key for "mute" would be at the place of the D.
    int place = HIWORD(large) & (0xFF | KF_EXTENDED);
    // Keys that other programs make up may not have any.
    return place & 0xFF ? place : (int)MapVirtualKeyW((UINT)wide, MAPVK_VK_TO_VSC_EX);
}

static bool is_down(int key)
{
    return GetKeyState(key) < 0;
}

static Key translate_key(WPARAM key, int place)
{
    switch (key) {
    case VK_LEFT: return KEY_LEFT;
    case VK_RIGHT: return KEY_RIGHT;
    case VK_UP: return KEY_UP;
    case VK_DOWN: return KEY_DOWN;
    case VK_PRIOR: return KEY_PAGE_UP;
    case VK_SPACE:
    case VK_NEXT: return KEY_PAGE_DOWN;
    case VK_HOME: return KEY_HOME;
    case VK_END: return KEY_END;
    case VK_RETURN: return KEY_ENTER;
    case VK_BACK: return KEY_BACKSPACE;
    case VK_DELETE: return KEY_DELETE;
    case VK_ESCAPE: return KEY_BACK;
    case VK_F1: return KEY_HELP;
    case VK_F5: return KEY_F5;
    case VK_ADD: return KEY_ZOOM_IN;
    case VK_SUBTRACT: return KEY_ZOOM_OUT;
    case VK_NUMPAD0: return KEY_ZOOM_RESET;
    case VK_PROCESSKEY: return KEY_NONE; // an input method has it
    }
    if (key >= VK_NUMPAD1 && key <= VK_NUMPAD9)
        return KEY_NONE;
    switch (place) {
    case 0x02: return KEY_1;
    case 0x03: return KEY_2;
    case 0x04: return KEY_3;
    case 0x0B: return KEY_ZOOM_RESET;
    case PLACE_MINUS: return KEY_ZOOM_OUT;
    case 0x0D: return KEY_ZOOM_IN;
    case 0x13: return KEY_R;
    case 0x14: return KEY_T;
    case 0x18: return KEY_O;
    case 0x1E: return KEY_A;
    case 0x1F: return KEY_S;
    case 0x20: return KEY_D;
    case 0x21: return KEY_F;
    case 0x26: return KEY_L;
    default: return KEY_NONE;
    }
}

static bool types_something(WPARAM key)
{
    return (MapVirtualKeyW((UINT)key, MAPVK_VK_TO_CHAR) & 0xFFFF) >= 0x20;
}

static void on_key(WPARAM wide, LPARAM large)
{
    w.ignore_text = 0;
    w.repeated = HIWORD(large) & KF_REPEAT;
    int place = place_of(wide, large);
    // The right Alt key, which many layouts need to type, comes as both.
    bool control = is_down(VK_CONTROL) && !is_down(VK_MENU);
    // With Ctrl it goes by the letter that is there, not by the place.
    if (control && wide >= 'A' && wide <= 'Z')
        place = (int)"\x1E\x30\x2E\x20\x12\x21\x22\x23\x17\x24\x25\x26\x32"
                     "\x31\x18\x19\x10\x13\x1F\x14\x16\x2F\x11\x2D\x15\x2C"[wide - 'A'];
    if (place == PLACE_V && control && !w.repeated)
        plat_paste();
    Key key = translate_key(wide, place);
    if (key == KEY_HELP && w.repeated)
        return;
    // In some layouts the question mark is where others have the minus.
    if (place == PLACE_MINUS && is_down(VK_SHIFT))
        return;
    if (!key || (plat.text_input && !control && types_something(wide)))
        return;
    bool before = plat.text_input;
    plat_event((Event){.type = EVENT_KEY, .key = key, .control = control});
    if (plat.text_input && !before)
        w.ignore_text = plat_now_ns() + 500000000u;
}

static void on_char(wchar_t c)
{
    wchar_t wide[3] = {c};
    if (IS_HIGH_SURROGATE(c)) {
        w.first_half = c;
        return;
    }
    if (IS_LOW_SURROGATE(c)) {
        if (!w.first_half)
            return;
        wide[0] = w.first_half;
        wide[1] = c;
    }
    w.first_half = 0;
    if (!plat.text_input && c == '?' && !w.repeated)
        plat_event((Event){.type = EVENT_KEY, .key = KEY_HELP});
    if (!plat.text_input || c < 0x20 || c == 0x7F)
        return;
    // The key that has opened the text box is not meant to type something into it.
    if (plat_now_ns() < w.ignore_text) {
        w.ignore_text = 0;
        return;
    }
    char text[8];
    if (WideCharToMultiByte(CP_UTF8, 0, wide, -1, text, sizeof text, NULL, NULL) > 0)
        plat_event((Event){.type = EVENT_TEXT, .text = text});
}

// ---------------------------------------------------------------- Notifications

// Cuts off what there is no room for.
static void to_wide(const char *text, wchar_t *to, int size)
{
    wchar_t wide[1200];
    int length = MultiByteToWideChar(CP_UTF8, 0, text, -1, wide, ARRAYSIZE(wide)) - 1;
    length = length < 0 ? 0 : length;
    if (length >= size) {
        length = size - 2;
        length -= IS_HIGH_SURROGATE(wide[length - 1]); // without its other half
        wide[length++] = 0x2026; // three dots
    }
    memcpy(to, wide, (size_t)length * sizeof *to);
    to[length] = 0;
}

static NOTIFYICONDATAW notice_icon(void)
{
    return (NOTIFYICONDATAW){.cbSize = sizeof(NOTIFYICONDATAW), .hWnd = w.window, .uID = 1};
}

static HICON load_icon(int size) // SM_CXICON or SM_CXSMICON
{
    return LoadImageW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(1), IMAGE_ICON,
                      GetSystemMetrics(size), GetSystemMetrics(size), LR_SHARED);
}

// Windows only takes a message from a program that is installed, or that has an icon next to
// the clock. So there is one, until the user comes back to the window.
void plat_notify(const char *title, const char *text)
{
    if (!w.open)
        return;
    NOTIFYICONDATAW icon = notice_icon();
    icon.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_INFO;
    icon.uCallbackMessage = NOTICE;
    icon.hIcon = load_icon(SM_CXSMICON);
    icon.hBalloonIcon = load_icon(SM_CXICON);
    icon.dwInfoFlags = NIIF_USER | NIIF_LARGE_ICON | NIIF_RESPECT_QUIET_TIME;
    to_wide(plat.app->title, icon.szTip, ARRAYSIZE(icon.szTip));
    to_wide(title, icon.szInfoTitle, ARRAYSIZE(icon.szInfoTitle));
    to_wide(text, icon.szInfo, ARRAYSIZE(icon.szInfo));
    w.notice = Shell_NotifyIconW(w.notice ? NIM_MODIFY : NIM_ADD, &icon);
}

static void remove_notice(void)
{
    NOTIFYICONDATAW icon = notice_icon();
    if (w.notice)
        Shell_NotifyIconW(NIM_DELETE, &icon);
    w.notice = false;
}

static void on_notice(UINT what)
{
    if (what == NIN_BALLOONUSERCLICK || what == WM_LBUTTONUP) {
        if (IsIconic(w.window))
            ShowWindow(w.window, SW_RESTORE);
        SetForegroundWindow(w.window);
        remove_notice();
    } else if (what == NIN_BALLOONTIMEOUT && GetForegroundWindow() == w.window) {
        remove_notice(); // the user is here already
    }
}

// ---------------------------------------------------------------- Messages

static void on_mouse_move(int x, int y)
{
    if (!w.inside) {
        TRACKMOUSEEVENT leave = {.cbSize = sizeof leave, .dwFlags = TME_LEAVE,
                                 .hwndTrack = w.window};
        TrackMouseEvent(&leave);
    } else if (x == w.x && y == w.y) {
        return; // Windows sends these too, for instance when something else has changed
    }
    w.inside = true;
    w.x = x;
    w.y = y;
    plat_event((Event){.type = EVENT_POINTER, .x = (float)x, .y = (float)y});
}

static void on_button(EventType type, LPARAM large)
{
    w.x = GET_X_LPARAM(large);
    w.y = GET_Y_LPARAM(large);
    w.pressed = type == EVENT_CLICK;
    if (w.pressed)
        SetCapture(w.window); // to know when it is let go, wherever that is
    else
        ReleaseCapture();
    plat_event((Event){.type = type, .x = (float)w.x, .y = (float)w.y});
}

// Returns false if this is not about a finger.
static bool on_finger(UINT message, WPARAM wide, LPARAM large)
{
    POINTER_INPUT_TYPE type;
    UINT32 finger = GET_POINTERID_WPARAM(wide);
    if (!GetPointerType(finger, &type) || type != PT_TOUCH)
        return false;
    POINT at = {GET_X_LPARAM(large), GET_Y_LPARAM(large)};
    ScreenToClient(w.window, &at);
    switch (message) {
    case WM_POINTERDOWN:
        touch_down(plat_event, finger, (float)at.x, (float)at.y, w.scale);
        break;
    case WM_POINTERUPDATE:
        touch_move(plat_event, finger, (float)at.x, (float)at.y);
        break;
    case WM_POINTERUP:
        touch_up(plat_event, finger);
        break;
    default:
        touch_cancel(plat_event);
    }
    return true;
}

static void on_size(int width, int height)
{
    w.resized = w.resized || width != w.width || height != w.height;
    w.width = width;
    w.height = height;
    if (!w.resized || !can_draw())
        return;
    // Right now, so that the frame changes together with the border of the window.
    last_frame_forget(&w.last);
    w.hidden = false;
    if (w.state == GPU_ACTIVE && !w.ready)
        WaitForSingleObject(w.pace, 50);
    draw_frame();
}

static LRESULT CALLBACK on_message(HWND window, UINT message, WPARAM wide, LPARAM large)
{
    if (!w.open)
        return DefWindowProcW(window, message, wide, large);
    switch (message) {
    case WM_CLOSE:
        plat_quit();
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        ValidateRect(window, NULL);
        last_frame_forget(&w.last);
        plat.dirty = true;
        return 0;
    case WM_SIZE:
        on_size(wide == SIZE_MINIMIZED ? 0 : LOWORD(large),
                wide == SIZE_MINIMIZED ? 0 : HIWORD(large));
        return 0;
    case WM_DPICHANGED: {
        const RECT *to = (const RECT *)large;
        w.scale = (float)LOWORD(wide) / USER_DEFAULT_SCREEN_DPI;
        w.resized = true;
        plat.dirty = true;
        SetWindowPos(window, NULL, to->left, to->top, to->right - to->left, to->bottom - to->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }

    // While the user moves or resizes the window, or has its menu open, Windows does not
    // return to our loop.
    case WM_ENTERSIZEMOVE:
    case WM_ENTERMENULOOP:
        SetTimer(window, TIMER, USER_TIMER_MINIMUM, NULL);
        return 0;
    case WM_EXITSIZEMOVE:
    case WM_EXITMENULOOP:
        KillTimer(window, TIMER);
        return 0;
    case WM_TIMER:
        take_turn();
        return 0;
    case WM_SYSCOMMAND:
        // Alt alone would open a menu that is not there. With the space bar it is.
        if ((wide & 0xFFF0) == SC_KEYMENU && large != ' ')
            return 0;
        break;

    case WM_MOUSEMOVE:
        on_mouse_move(GET_X_LPARAM(large), GET_Y_LPARAM(large));
        return 0;
    case WM_MOUSELEAVE:
        w.inside = false;
        plat_event((Event){.type = EVENT_POINTER_LEFT});
        return 0;
    case WM_LBUTTONDOWN:
        on_button(EVENT_CLICK, large);
        return 0;
    case WM_LBUTTONUP:
        if (w.pressed)
            on_button(EVENT_RELEASE, large);
        return 0;
    case WM_CAPTURECHANGED: // something else has taken the mouse
        if (w.pressed) {
            w.pressed = false;
            plat_event((Event){.type = EVENT_RELEASE, .x = (float)w.x, .y = (float)w.y});
        }
        return 0;
    case WM_XBUTTONDOWN:
        if (GET_XBUTTON_WPARAM(wide) == XBUTTON1)
            plat_event((Event){.type = EVENT_KEY, .key = KEY_BACK});
        return TRUE;
    case WM_MOUSEWHEEL:
        // Two fingers on a touchpad that move apart come as the wheel with Ctrl, but only this
        // message says so: the key is not down.
        plat_event((Event){.type = EVENT_SCROLL,
                           .amount = (float)-GET_WHEEL_DELTA_WPARAM(wide) * 120 / WHEEL_DELTA,
                           .control = GET_KEYSTATE_WPARAM(wide) & MK_CONTROL});
        return 0;
    case WM_POINTERDOWN:
    case WM_POINTERUPDATE:
    case WM_POINTERUP:
    case WM_POINTERCAPTURECHANGED:
        // Windows makes up a mouse from what is not dealt with here.
        if (on_finger(message, wide, large))
            return 0;
        break;

    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
        on_key(wide, large);
        break;
    case WM_KEYUP:
    case WM_SYSKEYUP: {
        Key key = translate_key(wide, place_of(wide, large));
        if (key)
            plat_event((Event){.type = EVENT_KEY_RELEASE, .key = key});
        break;
    }
    case WM_SETFOCUS:
        remove_notice();
        return 0;
    case NOTICE:
        on_notice(LOWORD(large));
        return 0;
    case WM_KILLFOCUS:
        plat_event((Event){.type = EVENT_KEY_RELEASE, .key = KEY_NONE});
        return 0;
    case WM_CHAR:
        on_char((wchar_t)wide);
        return 0;
    }
    return DefWindowProcW(window, message, wide, large);
}

// ---------------------------------------------------------------- Window

static bool open_window(void)
{
    const DWORD style = WS_OVERLAPPEDWINDOW;
    HINSTANCE program = GetModuleHandleW(NULL);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    WNDCLASSEXW class = {.cbSize = sizeof class, .lpfnWndProc = on_message, .hInstance = program,
                         .hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW),
                         .hIcon = LoadIconW(program, MAKEINTRESOURCEW(1)), // assets/icon.rc
                         .lpszClassName = L"MangaReader"};
    wchar_t title[100];
    if (!RegisterClassExW(&class) ||
        !MultiByteToWideChar(CP_UTF8, 0, plat.app->title, -1, title, ARRAYSIZE(title)))
        return false;
    w.window = CreateWindowExW(0, class.lpszClassName, title, style, CW_USEDEFAULT, CW_USEDEFAULT,
                               CW_USEDEFAULT, CW_USEDEFAULT, NULL, NULL, program, NULL);
    if (!w.window)
        return false;

    // Only now it is known on which screen it is, and how large things are there.
    UINT dpi = GetDpiForWindow(w.window);
    w.scale = (float)dpi / USER_DEFAULT_SCREEN_DPI;
    RECT at, size = {0, 0, MulDiv(plat.app->width, (int)dpi, USER_DEFAULT_SCREEN_DPI),
                     MulDiv(plat.app->height, (int)dpi, USER_DEFAULT_SCREEN_DPI)};
    AdjustWindowRectExForDpi(&size, style, FALSE, 0, dpi);
    MONITORINFO screen = {.cbSize = sizeof screen};
    GetWindowRect(w.window, &at);
    if (GetMonitorInfoW(MonitorFromWindow(w.window, MONITOR_DEFAULTTONEAREST), &screen)) {
        const RECT room = screen.rcWork; // without the taskbar
        LONG width = min(size.right - size.left, room.right - room.left);
        LONG height = min(size.bottom - size.top, room.bottom - room.top);
        SetWindowPos(w.window, NULL, max(room.left, min(at.left, room.right - width)),
                     max(room.top, min(at.top, room.bottom - height)), width, height,
                     SWP_NOZORDER | SWP_NOACTIVATE);
    }
    return true;
}

static void poke(void)
{
    SetEvent(w.poke);
}

// Sleeps until something happens.
static void wait_events(void)
{
    HANDLE handles[4] = {w.poke};
    DWORD count = 1, pace = MAXDWORD;
    int limit = plat_wait_limit();
    DWORD timeout = limit < 0 ? INFINITE : (DWORD)limit;
    if (w.state == GPU_LOADING)
        handles[count++] = w.loading;
    if (plat.dirty && w.width) {
        uint64_t now = plat_now_ns();
        if (w.state == GPU_ACTIVE && !w.ready && !w.hidden) {
            pace = count;
            handles[count++] = w.pace;
            DWORD left = now < w.late ? (DWORD)((w.late - now) / 1000000) + 1 : 0;
            timeout = min(timeout, left);
        } else if (now < w.next_frame && !w.resized) {
            // In units of 100 ns from now on. The timeout below is too coarse for frames.
            LARGE_INTEGER due = {.QuadPart = -(LONGLONG)((w.next_frame - now) / 100 + 1)};
            SetWaitableTimer(w.timer, &due, 0, NULL, NULL, FALSE);
            handles[count++] = w.timer;
        }
    }
    DWORD result = MsgWaitForMultipleObjectsEx(count, handles, timeout, QS_ALLINPUT,
                                               MWMO_INPUTAVAILABLE);
    if (pace != MAXDWORD && result == WAIT_OBJECT_0 + pace)
        w.ready = true; // it only tells once
}

int win32_run(void)
{
    w.poke = CreateEventW(NULL, FALSE, FALSE, NULL);
    w.timer = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                     TIMER_ALL_ACCESS);
    if (!w.timer) // before Windows 10 version 1803
        w.timer = CreateWaitableTimerW(NULL, FALSE, NULL);
    if (!w.poke || !w.timer || !open_window() || !present_init(w.window)) {
        fprintf(stderr, "manga-reader: could not open a window\n");
        return EXIT_FAILURE;
    }
    plat_set_poke(poke);
    if (!plat.app->cpu_only)
        gpu_start();
    RECT inside;
    GetClientRect(w.window, &inside);
    w.width = inside.right;
    w.height = inside.bottom;
    w.resized = plat.dirty = w.open = true;
    ShowWindow(w.window, SW_SHOWDEFAULT); // also draws the first frame, see on_size

    while (!plat.quit) {
        if (!take_turn())
            wait_events();
        MSG message;
        while (!plat.quit && PeekMessageW(&message, NULL, 0, 0, PM_REMOVE)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }

    w.open = false;
    remove_notice();
    plat_set_poke(NULL);
    // Take the window away first: if the GPU is still loading, we have to wait.
    ShowWindow(w.window, SW_HIDE);
    if (w.state != GPU_ACTIVE)
        present_shutdown();
    gpu_shutdown();
    last_frame_free(&w.last);
    DestroyWindow(w.window);
    CloseHandle(w.timer);
    CloseHandle(w.poke);
    // There is nowhere else to read it. (Who measures the time of the start can.)
    if (w.failed && !plat.app->presented)
        MessageBoxW(NULL, L"The graphics driver keeps failing. Please open the app again. What "
                          L"you have read is saved.",
                    L"Manga Reader", MB_ICONERROR);
    return w.failed ? EXIT_FAILURE : EXIT_SUCCESS;
}
