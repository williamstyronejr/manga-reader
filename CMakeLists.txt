cmake_minimum_required(VERSION 3.24)
project(manga_reader VERSION 0.1.0 LANGUAGES C)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
# Static CRT on Windows: one self-contained exe, fewer DLLs to load at startup.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# GLFW is temporary: only src/platform_glfw.c and src/present_*.c use it, plus
# the OpenGL function loader (glad) that ships with it.
include(FetchContent)
set(BUILD_SHARED_LIBS OFF)
set(USE_MSVC_RUNTIME_LIBRARY_DLL OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_DOCS OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(GLFW_INSTALL OFF CACHE BOOL "" FORCE)
FetchContent_Declare(glfw
  URL https://github.com/glfw/glfw/releases/download/3.5.1/glfw-3.5.1.zip
  URL_HASH SHA256=ea79bc5feffc254c87291980c2d0bce9acebb68c4983b79f961dcd2cb8a611a0)
FetchContent_MakeAvailable(glfw)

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

# Everything that does not need a window; shared with the tests.
set(app_sources
  src/app.c
  src/book.c
  src/chapter.c
  src/cover.c
  src/detail_view.c
  src/download.c
  src/draw.c
  src/extractor.c
  src/extractor_mangadex.c
  src/fs.c
  src/json.c
  src/language.c
  src/library.c
  src/library_view.c
  src/names.c
  src/offer.c
  src/picture.c
  src/pool.c
  src/reader_view.c
  src/remove.c
  src/render_cpu.c
  src/search.c
  src/search_view.c
  src/settings.c
  src/settings_view.c
  src/store.c
  src/text.c
  src/textbox.c
  src/trash.c
  src/ui.c
  src/zip.c
  ${CMAKE_CURRENT_BINARY_DIR}/font.c)
add_executable(manga-reader
  src/main.c src/platform.c src/platform_glfw.c src/render_gl.c src/system_font.c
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
target_link_libraries(manga-reader PRIVATE glfw sqlite3 webpdecoder)
target_compile_definitions(manga-reader PRIVATE GLFW_INCLUDE_NONE)
target_include_directories(manga-reader SYSTEM PRIVATE
  third_party/stb
  ${glfw_SOURCE_DIR}/deps)

# The font becomes part of the program: no file to find and open at startup.
set(font ${CMAKE_CURRENT_SOURCE_DIR}/third_party/inter/Inter-Medium.ttf)
add_custom_command(
  OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/font.c
  COMMAND ${CMAKE_COMMAND} -DINPUT=${font} -DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/font.c
          -DNAME=font_data -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed.cmake
  DEPENDS ${font} cmake/embed.cmake VERBATIM)

set(THREADS_PREFER_PTHREAD_FLAG ON)
find_package(Threads REQUIRED)
target_link_libraries(manga-reader PRIVATE Threads::Threads)

if(WIN32)
  target_sources(manga-reader PRIVATE src/present_win32.c)
  target_link_libraries(manga-reader PRIVATE gdi32)
  # GUI subsystem (no console window) while keeping a standard main().
  set_target_properties(manga-reader PROPERTIES WIN32_EXECUTABLE ON)
  if(MSVC)
    target_link_options(manga-reader PRIVATE /ENTRY:mainCRTStartup)
  endif()
elseif(APPLE)
  target_sources(manga-reader PRIVATE src/present_macos.c)
  target_link_libraries(manga-reader PRIVATE
    "-framework CoreGraphics" "-framework QuartzCore" "-framework Foundation" objc)
else()
  find_package(PkgConfig REQUIRED)
  # EGL is only needed for its headers; the library is loaded at runtime.
  pkg_check_modules(EGL REQUIRED egl)
  # The same goes for those that know keyboard layouts, and fonts.
  pkg_check_modules(XKBCOMMON REQUIRED xkbcommon)
  pkg_check_modules(FONTCONFIG REQUIRED fontconfig)
  pkg_check_modules(WAYLAND REQUIRED IMPORTED_TARGET wayland-client wayland-egl)
  pkg_get_variable(WAYLAND_PROTOCOLS wayland-protocols pkgdatadir)
  pkg_get_variable(WAYLAND_SCANNER wayland-scanner wayland_scanner)
  if(NOT WAYLAND_PROTOCOLS OR NOT WAYLAND_SCANNER)
    message(FATAL_ERROR "wayland-protocols and wayland-scanner are required")
  endif()

  # Wayland extensions are described in XML and compiled to C.
  set(protocol_dir ${CMAKE_CURRENT_BINARY_DIR}/protocols)
  file(MAKE_DIRECTORY ${protocol_dir})
  foreach(protocol
      stable/xdg-shell/xdg-shell
      stable/viewporter/viewporter
      staging/fractional-scale/fractional-scale-v1
      staging/cursor-shape/cursor-shape-v1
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
    src/platform_wayland.c src/present_unix.c src/wayland_shm.c src/wayland_text.c)
  target_compile_definitions(manga-reader PRIVATE HAVE_WAYLAND_BACKEND
    # GLFW 3.5 exports a symbol of this name too; rename ours.
    wp_fractional_scale_manager_v1_interface=app_fractional_scale_manager_v1_interface)
  target_include_directories(manga-reader PRIVATE ${protocol_dir} ${EGL_INCLUDE_DIRS}
    ${XKBCOMMON_INCLUDE_DIRS} ${FONTCONFIG_INCLUDE_DIRS})
  target_link_libraries(manga-reader PRIVATE PkgConfig::WAYLAND ${CMAKE_DL_LIBS})
endif()
if(UNIX)
  target_link_libraries(manga-reader PRIVATE m)
endif()

if(MSVC)
  target_compile_options(manga-reader PRIVATE /W4)
  target_compile_definitions(manga-reader PRIVATE _CRT_SECURE_NO_WARNINGS)
else()
  target_compile_options(manga-reader PRIVATE -Wall -Wextra -Wshadow)
endif()

option(MANGA_EXPERIMENTS "Build the prototypes in experiments/" OFF)
if(MANGA_EXPERIMENTS)
  add_executable(demo_sources experiments/demo_sources.c src/fs.c src/offer.c src/pool.c src/store.c)
  target_link_libraries(demo_sources PRIVATE Threads::Threads sqlite3)
  if(UNIX)
    target_link_libraries(demo_sources PRIVATE m)
  endif()
  get_target_property(present_sources manga-reader SOURCES)
  list(FILTER present_sources INCLUDE REGEX "present_|wayland_shm")
  get_target_property(present_libraries manga-reader LINK_LIBRARIES)
  add_executable(gpu_ui experiments/gpu_ui.c ${present_sources})
  target_compile_definitions(gpu_ui PRIVATE GLFW_INCLUDE_NONE)
  target_include_directories(gpu_ui SYSTEM PRIVATE ${glfw_SOURCE_DIR}/deps)
  target_link_libraries(gpu_ui PRIVATE ${present_libraries})
  if(UNIX)
    target_link_libraries(gpu_ui PRIVATE m)
  endif()
  if(NOT MSVC)
    target_compile_options(gpu_ui PRIVATE -Wall -Wextra)
  endif()
endif()

enable_testing()
add_executable(app_test tests/app_test.c ${app_sources})
target_include_directories(app_test SYSTEM PRIVATE third_party/stb)
target_link_libraries(app_test PRIVATE Threads::Threads sqlite3 webpdecoder)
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
