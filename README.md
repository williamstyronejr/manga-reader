# Manga Reader

A fast, cross-platform manga library and reader written in C.

Status: shows your library as a grid of covers. Reading and downloading are not
built yet. Used on Linux (Wayland and X11); on Windows and macOS only automated
tests have run so far, on machines without a GPU.

## Use

    manga-reader [library folder]

The library folder is `Manga` in your home folder unless you name another. Each
manga is a folder with chapter folders, or just pages, inside:

    Manga/
      Some Title/
        cover.jpg          optional; otherwise the first page is the cover
        Chapter 1/001.jpg
        Chapter 2/001.jpg

Arrow keys select, Page Up/Down, Space, Home and End scroll, F5 looks for changes.

Not supported yet: WebP pictures, CBZ/ZIP files, and titles in scripts the
built-in font lacks, such as Japanese.

## Build

Needs CMake 3.24+ and a C11 compiler. GLFW is downloaded and built automatically.

    cmake -S . -B build
    cmake --build build --config Release
    ctest --test-dir build -C Release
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
| `src/library_view.c` | The library screen |
| `src/library.c` | Finds manga and loads covers on background threads |
| `src/cover.c` | Decodes pictures, keeps small copies in the cache folder |
| `src/text.c` | Letters, from the built-in font |
| `src/draw.h` | The list of shapes |
| `src/platform.h` | The only OS interface the app sees |
| `src/platform_wayland.c` | Native Wayland window |
| `src/platform_glfw.c` | Window everywhere else, until each gets a native one |
| `src/render_gl.c` | OpenGL renderer, the only file that uses OpenGL |
| `src/render_cpu.c` | CPU renderer; must give the same picture |
| `src/present_*.c`, `src/wayland_shm.c` | Put CPU-drawn pixels in the window |
| `src/fs.c`, `src/thread.h` | Files and threads on every system |
| `tests/` | Drives the library screen without a window |
| `experiments/` | Prototypes, built with `-DMANGA_EXPERIMENTS=ON` |

To move a system to Vulkan, Metal or Direct3D, add a renderer next to
`render_gl.c` and use it from that system's window code. The app does not change.

## Startup time

    ./build/manga-reader --bench-startup

Prints the time from `main()` until the first frame is handed to the OS and, if
the CPU drew it, until the GPU has taken over. Then exits.

Do not make the first frame wait for the GPU where it can be avoided: loading the
driver takes far longer than everything else at startup combined.

The same goes for the disk: the main thread never waits for it. Covers that are
not there yet fade in later.

## Third-party code

[GLFW](https://www.glfw.org), [stb](https://github.com/nothings/stb) and the
[Inter](https://rsms.me/inter/) font; see `third_party/` for the licenses.
