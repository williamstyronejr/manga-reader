cmake_minimum_required(VERSION 3.24)
project(manga_reader VERSION 0.1.0 LANGUAGES C)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
# Static CRT on Windows: one self-contained exe, fewer DLLs to load at startup.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# Compiled in, without the parts we do not use. Only one thread touches it.
add_library(sqlite3 STATIC third_party/sqlite/sqlite3.c)
target_include_directories(sqlite3 SYSTEM PUBLIC third_party/sqlite)
target_compile_definitions(sqlite3 PRIVATE
  SQLITE_THREADSAFE=2 SQLITE_DQS=0 SQLITE_DEFAULT_MEMSTATUS=0 SQLITE_OMIT_LOAD_EXTENSION
  SQLITE_OMIT_DEPRECATED SQLITE_OMIT_SHARED_CACHE)
if(MSVC)
  target_compile_options(sqlite3 PRIVATE /W0)
else()
  target_compile_options(sqlite3 PRIVATE -w)
endif()

# The decoding half of libwebp, as listed in its makefile.unix, plus lossless_avx2.c.
file(GLOB webp_sources CONFIGURE_DEPENDS third_party/libwebp/src/*/*.c)
add_library(webpdecoder STATIC ${webp_sources})
target_include_directories(webpdecoder SYSTEM
  PRIVATE third_party/libwebp PUBLIC third_party/libwebp/src)
# For its locks: pictures are decoded on several threads at once.
target_compile_definitions(webpdecoder PRIVATE WEBP_USE_THREAD)
target_compile_options(webpdecoder PRIVATE $<IF:$<C_COMPILER_ID:MSVC>,/W0,-w>)

# The decoding half of libjpeg-turbo. Its own build cannot be part of another one, so
# config/ has what that would make; the rest is as it came.
set(jpeg ${CMAKE_CURRENT_SOURCE_DIR}/third_party/libjpeg-turbo)
file(GLOB jpeg_sources CONFIGURE_DEPENDS ${jpeg}/src/wrapper/*.c)
foreach(name jaricom jcomapi jdapimin jdarith jdatasrc jdhuff jdinput jdlhuff jdmarker
             jdmaster jdphuff jerror jmemmgr jmemnobs)
  list(APPEND jpeg_sources ${jpeg}/src/${name}.c)
endforeach()
# The parts that make it fast exist once for each kind of processor. For Intel and AMD they
# are in assembly, which takes NASM. Without it, pictures take about twice as long.
set(jpeg_processor ${CMAKE_SYSTEM_PROCESSOR})
if(MSVC AND CMAKE_C_COMPILER_ARCHITECTURE_ID)
  set(jpeg_processor ${CMAKE_C_COMPILER_ARCHITECTURE_ID})
elseif(APPLE AND CMAKE_OSX_ARCHITECTURES)
  set(jpeg_processor "${CMAKE_OSX_ARCHITECTURES}")
endif()
set(jpeg_simd)
if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
elseif(jpeg_processor MATCHES "^(x86_64|AMD64|amd64|x64)$")
  find_program(NASM nasm DOC "Assembler for the fast parts of libjpeg-turbo")
  if(NASM)
    set(jpeg_simd X86_64)
    if(WIN32)
      set(nasm_flags -fwin64 -DWIN64)
    elseif(APPLE)
      set(nasm_flags -fmacho64 -DMACHO -DPIC)
    else()
      set(nasm_flags -felf64 -DELF -DPIC)
    endif()
    file(GLOB jpeg_includes CONFIGURE_DEPENDS ${jpeg}/simd/nasm/*.inc ${jpeg}/simd/x86_64/*ext-*.asm)
    file(GLOB jpeg_assembly CONFIGURE_DEPENDS ${jpeg}/simd/x86_64/*.asm)
    list(FILTER jpeg_assembly EXCLUDE REGEX "ext-[a-z0-9]+\\.asm$") # parts of others
    file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/jpeg)
    # Not as a language of CMake, which Visual Studio has trouble with.
    foreach(file ${jpeg_assembly})
      get_filename_component(name ${file} NAME_WE)
      set(object ${CMAKE_CURRENT_BINARY_DIR}/jpeg/${name}${CMAKE_C_OUTPUT_EXTENSION})
      add_custom_command(OUTPUT ${object}
        COMMAND ${NASM} ${nasm_flags} -D__x86_64__ -I${jpeg}/simd/nasm/ -I${jpeg}/simd/x86_64/
                -o ${object} ${file}
        DEPENDS ${file} ${jpeg_includes} VERBATIM)
      set_source_files_properties(${object} PROPERTIES EXTERNAL_OBJECT ON GENERATED ON)
      list(APPEND jpeg_sources ${object})
    endforeach()
  endif()
elseif(jpeg_processor MATCHES "^(aarch64|arm64|ARM64)$")
  set(jpeg_simd ARM64)
  file(GLOB jpeg_neon CONFIGURE_DEPENDS ${jpeg}/simd/arm/*.c ${jpeg}/simd/arm/aarch64/*.c)
  list(FILTER jpeg_neon EXCLUDE REGEX "ext-neon\\.c$")
  list(APPEND jpeg_sources ${jpeg_neon})
endif()
if(jpeg_simd)
  message(STATUS "JPEG pictures: fast, with the parts for ${jpeg_simd}")
  list(APPEND jpeg_sources ${jpeg}/simd/jsimd.c)
else()
  message(STATUS "JPEG pictures: slower than possible. On Intel and AMD, install NASM")
endif()
add_library(jpegdecoder STATIC ${jpeg_sources})
target_include_directories(jpegdecoder SYSTEM PUBLIC ${jpeg}/config ${jpeg}/src
  PRIVATE ${jpeg}/simd ${jpeg}/simd/arm)
target_compile_definitions(jpegdecoder PRIVATE NO_GETENV
  $<$<BOOL:${jpeg_simd}>:JPEG_SIMD=${jpeg_simd}> $<$<BOOL:${MSVC}>:_CRT_SECURE_NO_WARNINGS>)
target_compile_options(jpegdecoder PRIVATE $<IF:$<C_COMPILER_ID:MSVC>,/W0,-w>)

# Everything that does not need a window; shared with the tests.
set(app_sources
  src/app.c
  src/book.c
  src/chapter.c
  src/config.c
  src/cover.c
  src/detail_view.c
  src/download.c
  src/draw.c
  src/extractor.c
  src/extractor_mangadex.c
  src/fetch.c
  src/fs.c
  src/glass_layers.c
  src/json.c
  src/language.c
  src/last_frame.c
  src/library.c
  src/library_view.c
  src/names.c
  src/news.c
  src/recent.c
  src/offer.c
  src/online.c
  src/picture.c
  src/pool.c
  src/publications.c
  src/reader_view.c
  src/remove.c
  src/render_cpu.c
  src/search.c
  src/search_view.c
  src/settings.c
  src/settings_view.c
  src/shortcuts.c
  src/sidebar.c
  src/store.c
  src/tags.c
  src/tags_view.c
  src/text.c
  src/textbox.c
  src/theme.c
  src/touch.c
  src/trash.c
  src/ui.c
  src/updates.c
  src/zip.c
  ${CMAKE_CURRENT_BINARY_DIR}/font.c ${CMAKE_CURRENT_BINARY_DIR}/heading_font.c
  ${CMAKE_CURRENT_BINARY_DIR}/icon_font.c)
add_executable(manga-reader
  src/main.c src/platform.c src/render_gpu.c src/screenshot.c src/system_font.c
  ${app_sources})
# How to get things from the web.
add_library(http STATIC $<IF:$<BOOL:${WIN32}>,src/http_win32.c,src/http_curl.c>)
target_compile_definitions(http PRIVATE APP_VERSION="${PROJECT_VERSION}")
if(WIN32)
  target_link_libraries(http PUBLIC winhttp)
  if(MSVC)
    target_compile_options(http PRIVATE /W4)
    # Not loaded before the first download.
    target_link_libraries(http PUBLIC delayimp)
    target_link_options(http INTERFACE /DELAYLOAD:winhttp.dll)
  endif()
else()
  # Only for its headers; the library is loaded at runtime.
  find_package(CURL REQUIRED)
  target_include_directories(http PRIVATE ${CURL_INCLUDE_DIRS})
  target_link_libraries(http PUBLIC ${CMAKE_DL_LIBS})
  target_compile_options(http PRIVATE -Wall -Wextra -Wshadow)
endif()
target_link_libraries(manga-reader PRIVATE http)
target_link_libraries(manga-reader PRIVATE sqlite3 webpdecoder jpegdecoder)
target_include_directories(manga-reader SYSTEM PRIVATE third_party/stb)

# These files become part of the program: nothing to find and open at startup.
function(embed name file)
  set(input ${CMAKE_CURRENT_SOURCE_DIR}/${file})
  set(output ${CMAKE_CURRENT_BINARY_DIR}/${name}.c)
  add_custom_command(
    OUTPUT ${output}
    COMMAND ${CMAKE_COMMAND} -DINPUT=${input} -DOUTPUT=${output} -DNAME=${name}_data
            -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed.cmake
    DEPENDS ${input} cmake/embed.cmake VERBATIM)
endfunction()
embed(font third_party/inter/Inter-Medium.ttf)
embed(heading_font third_party/inter/InterDisplay-SemiBold.ttf)
embed(icon_font third_party/lucide/icons.ttf)

set(THREADS_PREFER_PTHREAD_FLAG ON)
find_package(Threads REQUIRED)
target_link_libraries(manga-reader PRIVATE Threads::Threads)

if(WIN32)
  # The shaders become part of the program, as the bytecode that Direct3D takes.
  file(GLOB fxc_folders "C:/Program Files (x86)/Windows Kits/10/bin/10.*/x64")
  list(SORT fxc_folders COMPARE NATURAL ORDER DESCENDING)
  find_program(FXC fxc HINTS ${fxc_folders} DOC "Compiler for shaders, part of the Windows SDK")
  if(NOT FXC)
    message(FATAL_ERROR "fxc.exe is required. It comes with the Windows SDK")
  endif()
  set(shader_dir ${CMAKE_CURRENT_BINARY_DIR}/shaders)
  file(MAKE_DIRECTORY ${shader_dir})
  set(shaders)
  foreach(shader shape_vertex:vs_4_0 shape_pixel:ps_4_0 copy_vertex:vs_4_0 copy_pixel:ps_4_0)
    string(REPLACE ":" ";" shader ${shader})
    list(GET shader 0 name)
    list(GET shader 1 profile)
    add_custom_command(OUTPUT ${shader_dir}/${name}.h
      COMMAND ${FXC} /nologo /O3 /WX /T ${profile} /E ${name} /Vn ${name}
              /Fh ${shader_dir}/${name}.h ${CMAKE_CURRENT_SOURCE_DIR}/src/render_d3d11.hlsl
      DEPENDS src/render_d3d11.hlsl VERBATIM)
    list(APPEND shaders ${shader_dir}/${name}.h)
  endforeach()

  enable_language(RC) # for the icon and the name
  target_sources(manga-reader PRIVATE
    src/platform_win32.c src/present_win32.c src/render_d3d11.c ${shaders} assets/icon.rc)
  target_include_directories(manga-reader PRIVATE ${shader_dir})
  target_link_libraries(manga-reader PRIVATE gdi32 shell32)
  target_compile_definitions(manga-reader PRIVATE APP_MAJOR=${PROJECT_VERSION_MAJOR}
    APP_MINOR=${PROJECT_VERSION_MINOR} APP_PATCH=${PROJECT_VERSION_PATCH})
  # GUI subsystem (no console window) while keeping a standard main().
  set_target_properties(manga-reader PROPERTIES WIN32_EXECUTABLE ON)
  if(MSVC)
    target_link_options(manga-reader PRIVATE /ENTRY:mainCRTStartup)
  endif()
elseif(APPLE)
  # The shaders become part of the program as text, because only Xcode could compile them here.
  set(metal_source ${CMAKE_CURRENT_BINARY_DIR}/metal_source.c)
  add_custom_command(
    OUTPUT ${metal_source}
    COMMAND ${CMAKE_COMMAND} -DINPUT=${CMAKE_CURRENT_SOURCE_DIR}/src/render_metal.metal
            -DOUTPUT=${metal_source} -DNAME=metal_source
            -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed.cmake
    DEPENDS src/render_metal.metal cmake/embed.cmake VERBATIM)
  set(metal_libraries "-framework Metal" "-framework CoreGraphics" "-framework CoreFoundation"
    "-framework Foundation" objc)

  embed(app_icon assets/icon-mac.png)
  target_sources(manga-reader PRIVATE
    src/glass_macos.c src/platform_macos.c src/present_macos.c src/render_metal.c ${metal_source}
    ${CMAKE_CURRENT_BINARY_DIR}/app_icon.c)
  target_link_libraries(manga-reader PRIVATE
    "-framework AppKit" "-framework QuartzCore" ${metal_libraries})
else()
  find_package(PkgConfig REQUIRED)
  # EGL is only needed for its headers; the library is loaded at runtime.
  pkg_check_modules(EGL REQUIRED egl)
  # The same goes for those that know keyboard layouts, and fonts.
  pkg_check_modules(XKBCOMMON REQUIRED xkbcommon)
  pkg_check_modules(FONTCONFIG REQUIRED fontconfig)
  # As well as for pictures of the mouse cursor.
  pkg_check_modules(WAYLAND_CURSOR REQUIRED wayland-cursor)
  pkg_check_modules(WAYLAND REQUIRED IMPORTED_TARGET wayland-client wayland-egl)
  pkg_get_variable(WAYLAND_PROTOCOLS wayland-protocols pkgdatadir)
  pkg_get_variable(WAYLAND_SCANNER wayland-scanner wayland_scanner)
  if(NOT WAYLAND_PROTOCOLS OR NOT WAYLAND_SCANNER)
    message(FATAL_ERROR "wayland-protocols and wayland-scanner are required")
  endif()

  # For X11 as well, only the headers.
  pkg_check_modules(X11 REQUIRED x11 xi)

  # Wayland extensions are described in XML and compiled to C.
  set(protocol_dir ${CMAKE_CURRENT_BINARY_DIR}/protocols)
  file(MAKE_DIRECTORY ${protocol_dir})
  foreach(protocol
      stable/xdg-shell/xdg-shell
      stable/viewporter/viewporter
      staging/fractional-scale/fractional-scale-v1
      staging/cursor-shape/cursor-shape-v1
      unstable/pointer-gestures/pointer-gestures-unstable-v1
      unstable/tablet/tablet-unstable-v2 # cursor-shape refers to it
      unstable/xdg-decoration/xdg-decoration-unstable-v1)
    get_filename_component(name ${protocol} NAME)
    set(xml ${WAYLAND_PROTOCOLS}/${protocol}.xml)
    add_custom_command(
      OUTPUT ${protocol_dir}/${name}.c ${protocol_dir}/${name}.h
      COMMAND ${WAYLAND_SCANNER} private-code ${xml} ${protocol_dir}/${name}.c
      COMMAND ${WAYLAND_SCANNER} client-header ${xml} ${protocol_dir}/${name}.h
      DEPENDS ${xml} VERBATIM)
    target_sources(manga-reader PRIVATE ${protocol_dir}/${name}.c ${protocol_dir}/${name}.h)
  endforeach()

  target_sources(manga-reader PRIVATE
    src/gnome_settings.c src/gpu_egl.c src/linux_keys.c src/platform_wayland.c
    src/platform_x11.c src/render_gl.c src/wayland_cursor.c src/wayland_frame.c
    src/wayland_shm.c src/wayland_text.c)
  target_include_directories(manga-reader SYSTEM PRIVATE third_party/glad)
  target_include_directories(manga-reader PRIVATE ${protocol_dir} ${EGL_INCLUDE_DIRS}
    ${XKBCOMMON_INCLUDE_DIRS} ${FONTCONFIG_INCLUDE_DIRS} ${WAYLAND_CURSOR_INCLUDE_DIRS}
    ${X11_INCLUDE_DIRS})
  target_link_libraries(manga-reader PRIVATE PkgConfig::WAYLAND ${CMAKE_DL_LIBS})

  # The launcher, the taskbar and so on find the icon through these. The file belongs to the
  # window because it is called like its app id, and like its class on X11.
  include(GNUInstallDirs)
  install(FILES assets/manga-reader.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
  install(FILES assets/icon.svg RENAME manga-reader.svg
    DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)
endif()
if(UNIX)
  target_link_libraries(manga-reader PRIVATE m)
endif()
install(TARGETS manga-reader)

if(MSVC)
  target_compile_options(manga-reader PRIVATE /W4)
  target_compile_definitions(manga-reader PRIVATE _CRT_SECURE_NO_WARNINGS)
else()
  target_compile_options(manga-reader PRIVATE -Wall -Wextra -Wshadow)
endif()

option(MANGA_EXPERIMENTS "Build the prototypes in experiments/" OFF)
if(MANGA_EXPERIMENTS)
  add_executable(demo_sources experiments/demo_sources.c src/chapter.c src/fs.c src/offer.c
    src/picture.c src/pool.c src/store.c src/zip.c)
  target_include_directories(demo_sources SYSTEM PRIVATE third_party/stb)
  target_link_libraries(demo_sources PRIVATE Threads::Threads sqlite3 webpdecoder jpegdecoder)
  if(UNIX)
    target_link_libraries(demo_sources PRIVATE m)
  endif()
endif()

enable_testing()
add_executable(app_test tests/app_test.c ${app_sources})
target_include_directories(app_test SYSTEM PRIVATE third_party/stb)
target_link_libraries(app_test PRIVATE Threads::Threads sqlite3 webpdecoder jpegdecoder)
if(UNIX)
  target_link_libraries(app_test PRIVATE m)
endif()
if(APPLE) # for the trash
  target_link_libraries(app_test PRIVATE "-framework Foundation" objc)
endif()
if(MSVC)
  target_compile_options(app_test PRIVATE /W4)
  target_compile_definitions(app_test PRIVATE _CRT_SECURE_NO_WARNINGS)
else()
  target_compile_options(app_test PRIVATE -Wall -Wextra -Wshadow)
endif()
add_test(NAME app COMMAND app_test)
if(WIN32) # opens a window
  add_test(NAME recovery COMMAND manga-reader --bench-recovery)
  set_tests_properties(recovery PROPERTIES PASS_REGULAR_EXPRESSION "done" TIMEOUT 60)
endif()
add_executable(http_test tests/http_test.c)
target_link_libraries(http_test PRIVATE http Threads::Threads)
if(MSVC)
  target_compile_definitions(http_test PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()
# Shows what the fonts of this system have; not a test, because they differ.
add_executable(font_test tests/font_test.c src/system_font.c src/fs.c)
target_include_directories(font_test SYSTEM PRIVATE third_party/stb)
if(MSVC)
  target_compile_options(font_test PRIVATE /W4)
  target_compile_definitions(font_test PRIVATE _CRT_SECURE_NO_WARNINGS)
else()
  target_compile_options(font_test PRIVATE -Wall -Wextra -Wshadow)
  target_link_libraries(font_test PRIVATE m ${CMAKE_DL_LIBS})
  target_include_directories(font_test PRIVATE ${FONTCONFIG_INCLUDE_DIRS})
endif()
# Compares the renderers; not a test, because it needs a driver.
add_executable(render_test tests/render_test.c src/draw.c src/render_cpu.c src/render_gpu.c)
if(WIN32)
  target_sources(render_test PRIVATE tests/render_test_d3d11.c src/render_d3d11.c ${shaders})
  target_include_directories(render_test PRIVATE ${shader_dir})
elseif(APPLE)
  target_sources(render_test PRIVATE tests/render_test_metal.c src/render_metal.c ${metal_source})
  target_link_libraries(render_test PRIVATE ${metal_libraries})
else()
  target_sources(render_test PRIVATE tests/render_test_gl.c src/render_gl.c)
  target_include_directories(render_test SYSTEM PRIVATE third_party/glad ${EGL_INCLUDE_DIRS})
  target_link_libraries(render_test PRIVATE ${EGL_LINK_LIBRARIES})
endif()
if(MSVC)
  target_compile_options(render_test PRIVATE /W4)
  target_compile_definitions(render_test PRIVATE _CRT_SECURE_NO_WARNINGS)
else()
  target_compile_options(render_test PRIVATE -Wall -Wextra -Wshadow)
endif()
if(UNIX)
  target_link_libraries(render_test PRIVATE m)
endif()
