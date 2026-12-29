# Manga Reader

A fast, cross-platform manga library and reader written in C.

Status: opens a window with empty placeholder cards. Tested on Linux (Wayland and
X11); the Windows and macOS code has not been run yet. The library view, reader
and downloader are not built yet.

## Build

Needs CMake 3.24+ and a C11 compiler. GLFW is downloaded and built automatically.

    cmake -S . -B build
    cmake --build build --config Release
    ./build/manga-reader              # Windows (MSVC): build\Release\manga-reader.exe

Linux also needs the Wayland and X11 development packages:

- Arch: `wayland wayland-protocols libglvnd libxkbcommon libx11 libxrandr libxinerama
  libxcursor libxi`
- Debian/Ubuntu: `libwayland-dev wayland-protocols libegl-dev libxkbcommon-dev xorg-dev`

## How drawing works

The app never draws pixels. It fills a list of shapes (`src/draw.h`), and a
renderer turns that list into a picture.

| System | Window | First frame | After that |
| --- | --- | --- | --- |
| Wayland (Hyprland, KDE, Sway, ...) | native | CPU | OpenGL once the driver has loaded |
| Wayland (GNOME) | GLFW | OpenGL | OpenGL |
| X11, Windows, macOS | GLFW | OpenGL | OpenGL |

Without OpenGL 3.3 (virtual machines, remote desktops) everything is drawn by the
CPU. `--cpu` forces that.

| File | Role |
| --- | --- |
| `src/main.c` | The app |
| `src/draw.h` | The list of shapes |
| `src/platform.h` | The only OS interface the app sees |
| `src/platform_wayland.c` | Native Wayland window |
| `src/platform_glfw.c` | Window everywhere else, until each gets a native one |
| `src/render_gl.c` | OpenGL renderer, the only file that uses OpenGL |
| `src/render_cpu.c` | CPU renderer; must give the same picture |
| `src/present_*.c`, `src/wayland_shm.c` | Put CPU-drawn pixels in the window |
| `experiments/` | Prototypes, built with `-DMANGA_EXPERIMENTS=ON` |

To move a system to Vulkan, Metal or Direct3D, add a renderer next to
`render_gl.c` and use it from that system's window code. The app does not change.

## Startup time

    ./build/manga-reader --bench-startup

Prints the time from `main()` until the first frame is handed to the OS and, if
the CPU drew it, until the GPU has taken over. Then exits.

Do not make the first frame wait for the GPU where it can be avoided: loading the
driver takes far longer than everything else at startup combined.
