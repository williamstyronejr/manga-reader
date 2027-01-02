# Manga Reader

A fast, cross-platform manga library and reader written in C.

Status: shows your library as a grid of covers, the chapters of each manga, and
their pages. Manga from MangaDex can be read right away or downloaded. Used on Linux (Wayland and X11), macOS and
Windows.

## Download

Get the app from the [latest release](https://github.com/williamstyronejr/manga-reader/releases/latest):

- **Windows**: [manga-reader-windows-x64.exe](https://github.com/williamstyronejr/manga-reader/releases/latest/download/manga-reader-windows-x64.exe).
  Open it; there is nothing to install. Windows may warn that it does not know the app, because
  it is not signed: click "More info", then "Run anyway".
- **Linux**: [manga-reader-linux-x86_64.AppImage](https://github.com/williamstyronejr/manga-reader/releases/latest/download/manga-reader-linux-x86_64.AppImage).
  Allow it to run with `chmod +x`, and open it. It needs a system from 2022 or later, such as
  Ubuntu 22.04, Debian 12 or Fedora 36.

To have the app in the launcher on Linux, unpack the
[archive](https://github.com/williamstyronejr/manga-reader/releases/latest/download/manga-reader-linux-x86_64.tar.gz)
instead:

    mkdir -p ~/.local
    tar -xzf manga-reader-linux-x86_64.tar.gz -C ~/.local --strip-components=1

For macOS there is no download yet; see [Build](#build).

## Use

    manga-reader [library folder]

The library folder is `Manga` in your home folder. To use another, for example on a larger
disk, press `S` in the library, or "Settings", and type or paste its path. The app
remembers it; one named on the command line only counts until the app is closed. Each
manga is a folder with chapters, or just pages, inside. A chapter is a folder or a CBZ
file:

    Manga/
      Some Title/
        cover.jpg          optional; otherwise the first page is the cover
        Chapter 1/001.jpg
        Chapter 2/001.jpg
        Chapter 3.cbz

CBZ files are ZIP files with pictures inside, and `.zip` works too. They are read as they
are, without unpacking them to the disk. Those with a password cannot be read, and neither
can CBR and CB7 files, unless they are ZIP files with the wrong name, as some are.

Or get some from the web: press `F` in the library, or "Search", and type a name. What you have
shows at once, and what [MangaDex](https://mangadex.org) has when you stop typing. Click
a manga to read all about it, and "Add to library" to do that. An address copied from
your browser works too: press Ctrl+V.

Many manga have several titles: the Japanese one, and more than one translation. The app
keeps all that the site has, so the search finds what is in your library by any of them. For
manga that were there before, open them and press F5 once to get their titles. If you add
one with a title that something in your library has too, the app asks whether it is the
same. It never decides that by the title alone, because different manga can share one. If
it is the same, the site becomes a source of the manga that you have, and its folder keeps
its name.

The other titles are listed below the name of the manga. Click them, or press `T`, to choose
which one the app shows, also in the library. This does not rename the folder either, and the
search still finds the manga by all of them.

Then click a chapter to read it. It does not have to be downloaded: pages that are not on
disk come from the website, those next to the one you are at first. To have a chapter without
the internet too, click the arrow at the end of its row, or select it and press `D`.
"Download all" gets all of them, one after the other. A download that was stopped goes on
where it was when you start it again.

- A chapter that is on disk is always read from there. If the copy turns out to be damaged, or
  is gone, the app gets what is missing from the website and says so; "Download again" in the
  reader replaces the copy. This takes a manga that is linked to a website, so your own files
  only have that if you [add one](#languages-and-sources).
- What you read online is kept for a while, so that going back, or downloading the chapter
  after all, does not load it again. This takes up to 512 MB in the cache folder. When there is
  more, the chapters go that you read the longest time ago.
- While you wait for a page, downloads do too.
- If a page cannot be loaded, "Try again" or F5 tries once more.
- The name of the site and of the team that translated the chapter are next to the title of
  the manga at the top of the reader.

Close the app whenever you like: what is still to be downloaded goes on the next time it
runs. So do chapters that failed because the site could not be reached. With two windows
open, only the first does that.

The app looks for new chapters of all manga in your library when you open it, and twice a day
while it stays open. If there are any that you do not have, a panel in the corner says so until
you close it, with its cross or with Escape in the library. Click a manga in it to open it, or
"Download" to get all of them. The library shows how many are new on the cover, until you
open the manga. While you read, the panel waits.

- What the app finds later on, while it stays open, also shows up as a notification of your
  system, so you see it with the window hidden. On Linux this needs `notify-send` (the package
  `libnotify`). On Windows a click on it brings the window back. Nothing is looked for while the
  app is closed; it catches up the next time you open it.
- Only chapters in the language that you read the manga in count. Those that you have on disk or
  have read do not, and neither do those that a site only links to elsewhere.
- F5 in the library looks right away. If the site cannot be reached, the app tries again after 15
  minutes.
- "Look for new chapters" in the settings switches this off. "Download new chapters" gets them
  without asking.

Choosing another library folder moves no files. To take your manga along, move the folder
yourself first and choose it after that: what you have read, sources and choices are kept.
Downloads that are not finished wait until their folder is chosen again.

Manga that MangaDex rates as erotica are left out of the results. The button at the top
right of the search shows them, and the app remembers that.

To delete a chapter from the disk, move the pointer over it and click the trash can. "Delete" above the
chapters does the same with the whole manga. Or select one with the arrow keys and press
the Delete key. The files go to the trash of your system, so you can put them back from
there and press F5; the space on the disk is only free once you empty it. On a network
drive Windows has no Recycle Bin and asks before it deletes for good. What you have read,
sources and choices are kept, in case you add the manga again.

The bar on the left leads to the library, the search, the tags and the settings. In narrow
windows it only shows small icons, and while you read it is not there.

Click a tag above the chapters of a manga to see everything in your library that has it.
"Tags" in the bar, or `T` in the library, lists all of them with the number of manga each. The
tags come from the websites that a manga is linked to, so one that is only on disk has none.

The page of a manga says whether it is ongoing, completed, on hiatus or cancelled, if it is
linked to a website. That is about the original, not the translation: one that is completed may
still get chapters in your language. In the library, those that are completed say so below the
cover. "All 12 chapters" there means that you have the whole story on disk: it is completed, and
every chapter from the first to the last is there, with all extras that the website lists in your
language. The app keeps this up to date when it looks for new chapters. Not every manga on
MangaDex says which chapter is its last; without that it just says "Completed".

The row at the top of the library has the manga that you read last. A click there goes right to
the page where you stopped, or to the next chapter if you had finished one. Manga of which you
have read everything, on disk and online, are not in it.

Click a manga to see its chapters, and a chapter to read it. Escape, Backspace or
the back button of the mouse go back.

| | Library and chapters | Reader |
| --- | --- | --- |
| Arrow keys | select | left and right turn the page, up and down scroll |
| Enter | open | |
| Page Up/Down, Space, wheel | scroll | scroll, then turn the page |
| Home, End | first, last | first, last page |
| Click | open | next page; on the third where reading starts, the previous one |
| Ctrl + wheel, two fingers, `+` `-` `0` | | zoom; drag to move around |
| `1` `2` `3` | | single page, dual pages, or one long strip |
| `D` | chapters: download the one that is selected | direction: left to right, or right to left |
| `F`, Ctrl+F | library: search | |
| `S` | library: settings; chapters: choose the source, or find one | dual pages: move on by one, if the wrong two are together |
| `L` | choose the language | choose a chapter |
| `O` | chapters: list them from the first to the last, or the other way around | |
| `T` | library: all tags; chapters: choose the title to show | |
| `?`, F1 | | show or hide the list of these keys |
| Delete | move to the trash, after asking | |
| F5 | look for changes, also on the websites: for all manga, or the one that is open | try again to load what could not be loaded |
| Ctrl+V | add the manga whose address was copied | |

On a touch screen, lists and pages follow the finger and glide on after a flick. In the
reader, swipe to the side to turn the page, or tap the left or right third of it; a tap in the
middle shows and hides the buttons. Rest the finger on a chapter for a moment and lift it to
get the buttons in its row. This works on Windows and Linux.

In the reader, move two fingers apart or together to zoom, on a touch screen or a touchpad.
On X11, a touchpad can do that since version 21.1 of the X server. On a touch screen, moving
both fingers also moves the page.

The buttons of the reader appear when the pointer moves. At the top right, they change the
view and the direction, which apply to all manga and are remembered. A click on the name of
the chapter, or `L`, lists all chapters to go to another one. At the bottom, drag the knob to
go to any page; the buttons at its ends open the chapter before and the next one.
Changing the view also resets the zoom, so that the page fits again.
Scrolling goes in steps, or evenly for as long as an arrow key is held if "Smooth
scrolling" is switched on in the settings (`S` in the library).

Only the pages around the one you are reading are loaded, and they take about 256 MB at
most. Switch off "Limit pages in memory" in the settings to keep the whole chapter instead.
Most pages take 5 to 15 MB, so that is 200 to 600 MB for a chapter of 40; long strips take up
to 200 MB per page. Leave the limit on if your PC has 8 GB of memory or less.

With right to left, the left arrow key goes on to the next page. In the dual view,
wide pages are shown alone. The strip has every page of the chapter below the other.

The app remembers the page in every chapter. "Continue" next to the chapters, or
Enter, goes on from there. A chapter counts as read once you reach its end; `R`, or
the button that shows up in its row, changes that by hand.

Chapters are sorted by number. Click "Number" above the list, or press `O`, to have the last
one at the top. This only changes the list, not the order in which chapters follow each other.

After the last page comes the next chapter. Pages much taller than wide (webtoons)
fill the width and scroll in every view.

### Colors and layout

Choose a theme in the settings: Dark, Light, Glass, Light Glass, Black, Sepia, Forest or Rose. A
small picture of each shows what the app would look like.
To change single colors and some of the layout, write what should be different into the file
`config` in the config folder (see [below](#what-is-kept-where)). For example:

    theme = Forest
    accent = #f0a35e
    corner-radius = 14
    cover-size = 200
    sidebar-side = right

The app takes changes as soon as the file is saved. It says what is wrong with a line that
it does not understand, and uses the rest. It never changes the file. To start from one with
all options in it, explained and commented out, choose "Make this file" in the settings, or
run `manga-reader --show-config`.

With `panel-style = glass`, menus, questions, messages, the sidebar and the bar while reading
are made of glass, which shows what is behind it, blurred. It looks much like the one of Apple
but is drawn by the app, so it is the same on every system. `glass-tint` says how much its
color hides.

With `panel-style = apple-glass`, or one of the themes Apple Glass and Light Apple Glass, it is
the real one, which macOS 26 and later draw. These two options are only for that:

    panel-style = apple-glass
    apple-glass-style = clear     # or regular, which hides more
    apple-glass-tint = 30         # how much its color hides, in percent

Everywhere else, without a GPU, and in pictures from `--screenshot`, the app draws its own glass
instead.

`background`, `text` and `accent` are enough for a theme, because the other colors follow
them. A file with such lines in the folder `themes`, next to `config`, is a theme too: it
shows up in the settings with the name of the file, and `theme = NAME` chooses it. What
`config` says goes on top of the theme.

An AI that can edit files and run programs can do all of this for you. Tell it what you want,
and to start with `manga-reader --show-config`, which also tells it about these:

    manga-reader --check-config                              # mistakes, and text that is hard to read
    manga-reader --screenshot shot.png --screen settings     # what it looks like, without a window

A screenshot shows your library, or the folder that is named after it. It saves nothing else and
does not go on with downloads. On Windows these commands print nothing in a terminal unless
their output goes to a file or another program, as in `manga-reader --show-config | more`.

### Languages and sources

A manga can be linked to several websites, its sources. To add one, open the manga and
choose "Search for another" from its Source menu, or "Add from copied link". If all it
has is on disk, there is "Find more chapters" instead.

If a source turns out to be another manga, choose "Remove a source" from the same menu, which
also shows what each site calls it. Its chapters, titles and tags go, and downloads from there
stop. What you have read stays, and so does everything on disk, such as chapters that you have
downloaded from there.

- The language to read in is chosen in the library or the settings. A manga can have its
  own, which is chosen above its chapters.
- The list shows the chapters on disk together with those that the sources have in
  that language. The same chapter on several sites is one entry; what tells is the
  number. Folders and files are matched by the number in their name; what is in brackets,
  such as the year, does not count.
- Each manga has one preferred source. Chapters it lacks come from the others. A
  single chapter can be set to another source, or another team, by clicking the name
  of the site in its row.
- Some manga count their chapters from 1 again in every volume. Where the site says
  so, chapters are told apart by volume too, and called "Vol. 2 Chapter 1".
- Chapters that a site only links to elsewhere are left out.
- Chapters on disk keep the source they were downloaded from.
- Tags of all sources are put together.

To try it with made-up websites, build with `-DMANGA_EXPERIMENTS=ON` and run
`demo_sources <library folder>`.

Pages can be JPEG, PNG, WebP, BMP or GIF; of moving pictures only the first image of
a GIF is shown.

Letters that the built-in font lacks, such as Japanese, come from the fonts of the
system. They are only looked for once such a letter shows up. If none of them has it, a
box is drawn; on Linux, `noto-fonts-cjk` or a similar package helps.

Not supported yet: moving WebP pictures, CBZ files outside of the folder of a manga,
scripts that join their letters or run from right to left, such as Arabic, and input
methods (to type Japanese) on Wayland. Pasting such text into the search works.

## Build

Needs CMake 3.24+ and a C11 compiler.

    cmake -S . -B build
    cmake --build build --config Release
    ctest --test-dir build -C Release
    ./build/manga-reader              # Windows (MSVC): build\Release\manga-reader.exe

On Linux, this puts the app and its icon where the launcher of the desktop finds them, here for
only you; without `--prefix` it is for everyone, and needs `sudo`:

    cmake --install build --prefix ~/.local

Linux also needs the development packages of Wayland, X11 and some others:

- Arch: `wayland wayland-protocols libglvnd libxkbcommon libx11 libxi curl fontconfig`
- Debian/Ubuntu: `libwayland-dev wayland-protocols libegl-dev libxkbcommon-dev libx11-dev
  libxi-dev libcurl4-openssl-dev libfontconfig-dev`

On computers with an Intel or AMD processor, also install [NASM](https://nasm.us) (the
package `nasm`). It is optional: without it, JPEG pages take longer to load. The first
command above tells whether it was found; run it again after installing NASM later.

Windows needs the Windows SDK, which Visual Studio installs along with its C++ tools. The app
runs on Windows 10 and later, but reaching MangaDex takes Windows 11, because the site only
accepts TLS 1.3.

macOS needs the command line tools of Xcode (`xcode-select --install`).

### Releases

Every push builds the downloads; they are at the bottom of its page under
[Actions](https://github.com/williamstyronejr/manga-reader/actions), for those who are signed in
to GitHub. To make a release, set the version in `CMakeLists.txt`, and once that is on `main`,
push a tag with the same one:

    git tag v0.1.0
    git push origin v0.1.0

Some minutes later there is a draft under
[Releases](https://github.com/williamstyronejr/manga-reader/releases), which only you see. Try
its files, then edit it and click "Publish release".

## How drawing works

The app never draws pixels. It fills a list of shapes (`src/draw.h`), and a
renderer turns that list into a picture.

| System | Window | First frame | After that |
| --- | --- | --- | --- |
| Wayland | native | CPU | OpenGL once the driver has loaded |
| Windows | native | CPU | Direct3D 11 once the driver has loaded |
| macOS | native | CPU | Metal once the driver has loaded |
| X11 | native | CPU | OpenGL once the driver has loaded |

On Wayland, this takes a compositor that offers fractional scaling, which GNOME does since
version 44. On older ones the app uses X11. GNOME leaves title bars to the programs, so
the app draws one there, with the buttons that are chosen in the settings of GNOME. On macOS
the app draws below the title bar, up to the top edge of the window, except while reading.

If the graphics driver of Windows crashes or is replaced, the app gets a new device and loads
the pictures again that were on the old one. If that keeps happening, it goes on with the
driver of Windows that needs no GPU.

Without OpenGL 3.3, Direct3D 11 or Metal everything is drawn by the CPU. `--cpu` forces that.

| File | Role |
| --- | --- |
| `src/app.c` | Switches between the screens |
| `src/library_view.c` | The library screen, also with only the manga that have a tag |
| `src/tags_view.c` | The screen with all tags |
| `src/detail_view.c` | The screen with the chapters of a manga |
| `src/reader_view.c` | The screen that shows pages |
| `src/shortcuts.c` | The list of keys in the reader |
| `src/sidebar.c` | The bar on the left, to get from one screen to another |
| `src/search_view.c` | The search screen |
| `src/settings_view.c` | The settings screen |
| `src/touch.c` | Tells taps, scrolling and flicks of a finger, and pinches of two, apart |
| `src/textbox.c` | One line of text to type in |
| `src/ui.c` | What the screens share: animation, scrolling, buttons, menus, shadows |
| `src/library.c` | Finds manga and loads covers on background threads |
| `src/names.c` | By which titles the manga in the library are known, to search them and to recognize them on websites |
| `src/tags.c` | Which manga in the library have which tags |
| `src/store.c` | The database: progress, sources, titles, tags, choices, downloads to come. Extractors hand over what they find with `store_sync` |
| `src/download.c` | Looks up manga and downloads chapters on background threads |
| `src/online.c` | Loads the pages of the chapter that is read online, and keeps them in the cache folder for a while |
| `src/fetch.c` | What these two share: getting pages into a folder, and telling the site how that went |
| `src/updates.c` | Finds out twice a day which manga have more chapters now, on a background thread |
| `src/recent.c` | The row at the top of the library, to go on reading |
| `src/news.c` | The panel that tells about new chapters |
| `src/publications.c` | Which manga are completed, and of which everything is there |
| `src/remove.c` | Deletes manga and chapters on a background thread, once no download is busy there |
| `src/trash.c` | The trash of each system |
| `src/search.c` | Searches a website and loads the covers of what it finds, on background threads |
| `src/extractor.h` | What every website needs; `src/extractor.c` has the list of them |
| `src/extractor_mangadex.c` | MangaDex |
| `src/http_curl.c`, `src/http_win32.c` | Gets things from the web, on Linux and macOS, and on Windows |
| `src/json.c` | Reads JSON |
| `src/offer.c` | Chapters on websites: matching and choosing them |
| `src/language.c` | Names of languages |
| `src/config.c` | The files with colors and layout: reading, checking, explaining and watching them. A new option is one line in its table |
| `src/theme.c` | What they set, and the themes that are built in |
| `src/screenshot.c` | Draws a screen into a picture file |
| `src/settings.c` | What the user has chosen, kept in the config folder |
| `src/book.c` | Lists chapters and loads pages of the open manga in the background |
| `src/chapter.c` | What a chapter on disk is: a folder or a ZIP file |
| `src/zip.c` | Reads files inside of ZIP files |
| `src/cover.c` | Makes covers, keeps small copies in the cache folder |
| `src/picture.c` | Decodes picture files, right into the pixels that the renderers take |
| `src/text.c` | Letters and icons, from the built-in fonts and those of the system |
| `src/system_font.c` | Finds fonts of the system that have a letter |
| `src/draw.h` | The list of shapes |
| `src/last_frame.c` | Tells whether a frame would look like the last one, so that it need not be drawn |
| `src/platform.h` | The only OS interface the app sees |
| `src/platform_wayland.c` | Native Wayland window |
| `src/wayland_frame.c` | The title bar, the shadow and the edges of that, where the compositor draws none |
| `src/wayland_cursor.c` | The mouse cursor for that |
| `src/gnome_settings.c` | Asks GNOME which buttons and which cursor the user wants |
| `src/wayland_text.c` | What the keys type, for that |
| `src/platform_x11.c` | Native X11 window |
| `src/gpu_egl.c` | Loads OpenGL on another thread, for the two of Linux |
| `src/linux_keys.c` | What the keys mean, for the two of Linux |
| `src/platform_win32.c` | Native window on Windows |
| `src/platform_macos.c` | Native window on macOS |
| `src/objc.h` | Calls the frameworks of macOS from C |
| `src/glass_layers.c` | Cuts a frame into what is below and on top of glass, if the system draws the glass |
| `src/glass_macos.c` | The glass of macOS 26 and later |
| `src/render_gpu.c` | What all renderers for the GPU share: the order of things, and when to copy pictures to it |
| `src/render_gl.c` | OpenGL renderer, the only file that uses OpenGL |
| `src/render_d3d11.c`, `src/render_d3d11.hlsl` | Direct3D 11 renderer, the only files that use Direct3D, apart from what shows the result in the window |
| `src/render_metal.c`, `src/render_metal.metal` | Metal renderer, the only files that use Metal, apart from what shows the result in the window |
| `src/render_cpu.c` | CPU renderer; must give the same picture. `build/render_test` compares them, if there is a driver |
| `src/present_*.c`, `src/wayland_shm.c` | Put CPU-drawn pixels in the window |
| `src/fs.c`, `src/thread.h` | Files and threads on every system |
| `assets/` | The icon of the app: change `icon.svg`, then run `make.py` |
| `packaging/` | Makes the downloads for Linux, and the text that every release starts with |
| `tests/` | Drives the screens without a window |
| `experiments/` | Prototypes, built with `-DMANGA_EXPERIMENTS=ON` |

To move a system to Vulkan, add a renderer next to `render_gl.c`, with the
steps that `render_gpu.h` asks for, and use it from that system's window code. The app does not
change. For `render_test`, describe it as `tests/render_test_gl.c` does. The window code should
also skip frames that change nothing, as `platform_wayland.c` does with `last_frame.c`.

### Icons

They are letters of a font, `third_party/lucide/icons.ttf`, which only has those that the app
uses. For another one, look up its code in `font/info.json` of the npm package `lucide-static`
(0.468.0), make the file again from the font next to that, with all codes that are in `Icon` in
`src/text.h` and the new one, and add it there:

    pyftsubset lucide.ttf --unicodes=E105,E154,... --no-hinting --notdef-outline --output-file=icons.ttf

The font for titles is made with the same program from `InterDisplay-SemiBold.ttf` of Inter 4.1:
`--unicodes='*' --layout-features='' --no-layout-closure --no-hinting --notdef-outline`.

## What is kept where

| | Linux | macOS | Windows |
| --- | --- | --- | --- |
| Reading progress, sources, titles, tags, new chapters, downloads to come (`library.db`) | `~/.local/share/manga-reader` | `~/Library/Application Support/manga-reader` | `%LOCALAPPDATA%\manga-reader` |
| Settings (`settings.txt`) | `~/.config/manga-reader` | the same | `%APPDATA%\manga-reader` |
| Colors and layout, written by you (`config`, `themes`) | the same as above | the same | the same |
| Covers, and pages that were read online (`pages`), safe to delete | `~/.cache/manga-reader` | `~/Library/Caches/manga-reader` | `%LOCALAPPDATA%\manga-reader\cache` |

Progress belongs to the names of folders and files, so it is lost when a manga or a
chapter is renamed, or a chapter folder is made into a CBZ file. The library folder
itself can be moved or renamed: a library that is not known yet takes over from one
whose folder is gone, if it has most of the same manga. The layout of the database is at
the top of `src/store.c`, together with the rules for changing it.

## Adding a website

An extractor is one file with four functions: is this a link to a manga here, what is
there of this manga, where are the pages of this chapter, and which manga have these
words in their title. `src/extractor.h`
describes them, `src/extractor_mangadex.c` is an example. Requests, retries, limits,
files and the database are taken care of. Then add it to the list in
`src/extractor.c`. If the site can tell for many manga at once whether they have changed, a fifth
function, `find_marks`, saves asking for each when looking for new chapters.

## Startup time

    ./build/manga-reader --bench-startup

Prints the time from `main()` until the first frame is handed to the OS and, if
the CPU drew it, until the GPU has taken over. Then exits.

On Windows, `--bench-recovery` acts as if the graphics driver crashed five times in a row, and
prints how long it takes each time until the window is drawn again. To have it really crash,
run `dxcap -forcetdr` as administrator, which comes with the "Graphics Tools" of Windows, or
switch the graphics card off and on in the Device Manager.

Do not make the first frame wait for the GPU where it can be avoided: loading the
driver takes far longer than everything else at startup combined.

Libraries that are not always needed, such as libcurl, are loaded when they are.

The same goes for the disk: the main thread never waits for it. Covers that are
not there yet fade in later, and the database is only opened with the first manga.

## Third-party code

[glad](https://github.com/Dav1dde/glad),
[stb](https://github.com/nothings/stb),
[SQLite](https://sqlite.org) 3.55.0 (public domain), the decoder of
[libwebp](https://developers.google.com/speed/webp) 1.6.0, that of
[libjpeg-turbo](https://libjpeg-turbo.org) 3.2.2 and the
[Inter](https://rsms.me/inter/) font, and icons of [Lucide](https://lucide.dev); see `third_party/` for the licenses. This software is
based in part on the work of the Independent JPEG Group.
