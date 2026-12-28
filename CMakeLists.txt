cmake_minimum_required(VERSION 3.21)

project(WebKitBrowser VERSION 1.0.0 LANGUAGES CXX)

if(MSVC)
    # Static MSVC runtime for the browser targets (core, WinCairo engine and the native Windows
    # frontend). The WinCairo DLLs themselves use the shared VC++ runtime, so the Windows
    # package also ships the Microsoft VC++ runtime DLLs next to the exe
    # (ci/platforms/windows.sh, ci/platforms/windows.ps1). CMAKE_MSVC_RUNTIME_LIBRARY selects
    # the static runtime; the explicit /MT generator expressions repeat it on the targets
    # because the Ninja browser build used for sccache previously produced a dynamic-CRT
    # exe (MSVCP140/VCRUNTIME140 imports).
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    add_compile_options("$<$<CONFIG:Release>:/MT>" "$<$<CONFIG:Debug>:/MTd>")
endif()

# ------------------------------------------------------------------------------------------------
# WebKit Browser — a Safari-style browser built only on WebKit ports.
#   Unix-like (FreeBSD/OpenBSD/NetBSD, illumos/Solaris/OpenIndiana, other Unix):
#       WPE WebKit 2.54 (wpe-webkit-2.0 + wpe-platform-2.0) with a small in-tree WPEPlatform
#       X11 backend (engine/unix/wpe_x11.cpp) and a raw Xlib + cairo window — no GTK, no Qt,
#       no WebKitGTK, no WPEPlatformGTK.
#   Windows : WebKit WinCairo C API (built from https://github.com/WebKit/WebKit) + SDL3
#             frontend (no Qt)
#   macOS   : WKWebView (system WebKit) + native AppKit frontend (no Qt)
#   iOS     : WKWebView + WKWebExtension (Swift, Xcode project)
#   Android : WPE WebKit through WPEView (Gradle project)
# There is no Chromium/Blink code and no Rust anywhere in this build.
# ------------------------------------------------------------------------------------------------

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

if(APPLE)
    enable_language(OBJCXX)
    set(CMAKE_OBJCXX_STANDARD 17)
    set(CMAKE_OBJCXX_STANDARD_REQUIRED ON)
endif()

option(WB_ENABLE_ASAN "Build with AddressSanitizer (GCC/Clang)" OFF)
option(WB_BUILD_TESTS "Build the shared-core test program when core/tests/core_tests.cpp exists" ON)
option(WB_UNIX_LTO "Link-time optimization for the Unix-like (WPE + X11 + cairo) port" ON)
option(WB_COMPILER_CACHE "Use sccache/ccache as compiler launcher when available" ON)

# Compiler cache for the browser's own C++ sources (core, engine, frontends). This applies only
# to this project's targets, not to the WebKit engine. Makefile and Ninja generators support
# CMAKE_<LANG>_COMPILER_LAUNCHER; the Visual Studio and Xcode generators ignore it. With MSVC
# only sccache is used (it handles MSVC /GL and /LTCG builds); GCC/Clang use sccache or ccache.
if(NOT DEFINED WB_COMPILER_CACHE_LAUNCHER)
    set(WB_COMPILER_CACHE_LAUNCHER "" CACHE INTERNAL "Compiler launcher set by WB_COMPILER_CACHE")
endif()
set(WB_COMPILER_CACHE_PROGRAM "")
if(WB_COMPILER_CACHE AND CMAKE_GENERATOR MATCHES "Makefiles|Ninja")
    # Drop cached find_program results whose executable disappeared (for example a removed ccache).
    if(WB_SCCACHE_PROGRAM AND NOT EXISTS "${WB_SCCACHE_PROGRAM}")
        unset(WB_SCCACHE_PROGRAM CACHE)
    endif()
    if(WB_CCACHE_PROGRAM AND NOT EXISTS "${WB_CCACHE_PROGRAM}")
        unset(WB_CCACHE_PROGRAM CACHE)
    endif()
    find_program(WB_SCCACHE_PROGRAM sccache)
    find_program(WB_CCACHE_PROGRAM ccache)
    if(WB_SCCACHE_PROGRAM)
        set(WB_COMPILER_CACHE_PROGRAM "${WB_SCCACHE_PROGRAM}")
    elseif(NOT MSVC AND WB_CCACHE_PROGRAM)
        set(WB_COMPILER_CACHE_PROGRAM "${WB_CCACHE_PROGRAM}")
    endif()
endif()
if(WB_COMPILER_CACHE_PROGRAM)
    foreach(wb_lang CXX OBJCXX)
        if(NOT DEFINED CMAKE_${wb_lang}_COMPILER_LAUNCHER
            OR CMAKE_${wb_lang}_COMPILER_LAUNCHER STREQUAL ""
            OR CMAKE_${wb_lang}_COMPILER_LAUNCHER STREQUAL "${WB_COMPILER_CACHE_LAUNCHER}")
            set(CMAKE_${wb_lang}_COMPILER_LAUNCHER "${WB_COMPILER_CACHE_PROGRAM}"
                CACHE STRING "Compiler launcher for ${wb_lang}" FORCE)
        endif()
    endforeach()
    set(WB_COMPILER_CACHE_LAUNCHER "${WB_COMPILER_CACHE_PROGRAM}" CACHE INTERNAL
        "Compiler launcher set by WB_COMPILER_CACHE" FORCE)
    message(STATUS "Compiler cache: ${WB_COMPILER_CACHE_PROGRAM}")
else()
    # Option disabled, no cache program found, or an unsupported generator: drop only the
    # launcher this option set earlier and keep a launcher the user set explicitly.
    foreach(wb_lang CXX OBJCXX)
        if(WB_COMPILER_CACHE_LAUNCHER
            AND DEFINED CMAKE_${wb_lang}_COMPILER_LAUNCHER
            AND CMAKE_${wb_lang}_COMPILER_LAUNCHER STREQUAL "${WB_COMPILER_CACHE_LAUNCHER}")
            unset(CMAKE_${wb_lang}_COMPILER_LAUNCHER CACHE)
            unset(CMAKE_${wb_lang}_COMPILER_LAUNCHER)
        endif()
    endforeach()
    set(WB_COMPILER_CACHE_LAUNCHER "" CACHE INTERNAL "Compiler launcher set by WB_COMPILER_CACHE" FORCE)
endif()

if(WB_ENABLE_ASAN AND NOT MSVC)
    add_compile_options(-fsanitize=address -fno-omit-frame-pointer)
    add_link_options(-fsanitize=address)
endif()

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")

# ------------------------------------------------------------------------------------------------
# Embedded JavaScript resources (resources/js/*.js -> core/src/generated/scripts.inc)
# ------------------------------------------------------------------------------------------------
find_package(Python3 COMPONENTS Interpreter REQUIRED)

set(WB_SCRIPTS_INC "${CMAKE_CURRENT_SOURCE_DIR}/core/src/generated/scripts.inc")
file(GLOB WB_JS_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/resources/js/*.js")

add_custom_command(
    OUTPUT "${WB_SCRIPTS_INC}"
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/embed_scripts.py" "${WB_SCRIPTS_INC}"
    DEPENDS ${WB_JS_SOURCES} "${CMAKE_CURRENT_SOURCE_DIR}/tools/embed_scripts.py"
    COMMENT "Embedding resources/js/*.js into core/src/generated/scripts.inc"
    VERBATIM)
add_custom_target(wb_scripts DEPENDS "${WB_SCRIPTS_INC}")

# ------------------------------------------------------------------------------------------------
# Shared, platform-independent browser core
# ------------------------------------------------------------------------------------------------
file(GLOB WB_CORE_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/core/src/*.cpp")

add_library(browser_core STATIC ${WB_CORE_SOURCES})
add_dependencies(browser_core wb_scripts)
target_include_directories(browser_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/core/include")
target_compile_definitions(browser_core PUBLIC
    WB_RESOURCES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/resources")

# ------------------------------------------------------------------------------------------------
# Platform engine (one WebKit port per platform, behind browser::BrowserEngine)
# ------------------------------------------------------------------------------------------------
set(WB_ENGINE_SOURCES "")
set(WB_UNIX_PORT FALSE)

if(WIN32)
    # --- Windows: WebKit Windows port (WinCairo) -------------------------------------------------
    # WinCairo is built from source from upstream https://github.com/WebKit/WebKit
    # (Tools/Scripts/build-webkit --release). Point WEBKIT_WINCAIRO_ROOT at the WebKit build output
    # directory (default layout: <WebKit>/WebKitBuild/Release). Current upstream WebKit copies the
    # public C API headers to WebKit/Headers/WebKit/*.h and puts DLLs in bin/ with import
    # libraries in lib/; older trees used include/WebKit/*.h with bin64/ and lib64/.
    set(WEBKIT_WINCAIRO_ROOT "$ENV{WEBKIT_WINCAIRO_ROOT}" CACHE PATH
        "WinCairo build output directory (contains WebKit/Headers/WebKit or include/WebKit, and lib or lib64/WebKit2.lib)")
    set(WEBKIT_WINCAIRO_INCLUDE_DIR "" CACHE PATH "Directory that contains the WebKit/ header folder")
    set(WEBKIT_WINCAIRO_LIBRARY_DIR "" CACHE PATH "Directory that contains WebKit2.lib")

    find_path(WEBKIT_WINCAIRO_INCLUDE_DIR
        NAMES WebKit/WKBase.h WebKit/WKView.h
        HINTS "${WEBKIT_WINCAIRO_INCLUDE_DIR}" "${WEBKIT_WINCAIRO_ROOT}"
              "${WEBKIT_WINCAIRO_ROOT}/WebKit/Headers"
              "${WEBKIT_WINCAIRO_ROOT}/include"
              "${WEBKIT_WINCAIRO_ROOT}/WebKitBuild/Release/WebKit/Headers"
              "${WEBKIT_WINCAIRO_ROOT}/WebKitBuild/Release/include")
    find_library(WEBKIT_WINCAIRO_WEBKIT2_LIBRARY
        NAMES WebKit2 WebKit2CFLite
        HINTS "${WEBKIT_WINCAIRO_LIBRARY_DIR}" "${WEBKIT_WINCAIRO_ROOT}"
              "${WEBKIT_WINCAIRO_ROOT}/lib" "${WEBKIT_WINCAIRO_ROOT}/lib64"
              "${WEBKIT_WINCAIRO_ROOT}/WebKitBuild/Release/lib"
              "${WEBKIT_WINCAIRO_ROOT}/WebKitBuild/Release/lib64")
    if(NOT WEBKIT_WINCAIRO_INCLUDE_DIR OR NOT WEBKIT_WINCAIRO_WEBKIT2_LIBRARY)
        message(FATAL_ERROR
            "WebKit WinCairo was not found.\n"
            "Build it from upstream https://github.com/WebKit/WebKit first (Tools/Scripts/build-webkit --release)\n"
            "then configure with:\n"
            "  -DWEBKIT_WINCAIRO_ROOT=<path to WebKitBuild/Release>\n"
            "or set -DWEBKIT_WINCAIRO_INCLUDE_DIR=<dir with WebKit/ headers, e.g. WebKit/Headers> and\n"
            "       -DWEBKIT_WINCAIRO_LIBRARY_DIR=<dir with WebKit2.lib>.\n"
            "See docs/build-windows.md.")
    endif()

    set(WB_ENGINE_SOURCES engine/windows/engine_wincairo.cpp)
    add_library(browser_engine STATIC ${WB_ENGINE_SOURCES})
    target_include_directories(browser_engine PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/engine/include")
    target_include_directories(browser_engine PRIVATE "${WEBKIT_WINCAIRO_INCLUDE_DIR}")
    target_compile_definitions(browser_engine PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
    if(MSVC)
        # Speed-optimized Release build for the shared core and the engine: /O2 (includes /Oi /Ot
        # /Oy /Ob2), /Gy /Gw for function/data-level linking and /GL whole-program optimization
        # (linked with /LTCG below). Debug builds do not use these flags.
        set(WB_WIN_RELEASE_OPT
            $<$<CONFIG:Release>:/O2>
            $<$<CONFIG:Release>:/Gy>
            $<$<CONFIG:Release>:/Gw>
            $<$<CONFIG:Release>:/GL>)
        target_compile_options(browser_engine PRIVATE /utf-8 ${WB_WIN_RELEASE_OPT})
        target_compile_options(browser_core PRIVATE ${WB_WIN_RELEASE_OPT})
    endif()
    target_link_libraries(browser_engine PUBLIC
        browser_core
        "${WEBKIT_WINCAIRO_WEBKIT2_LIBRARY}"
        comctl32 urlmon comdlg32)

elseif(APPLE)
    # --- macOS: WKWebView from the system WebKit (AppKit) ----------------------------------------
    set(WB_ENGINE_SOURCES engine/apple/engine_wkwebview.mm)
    add_library(browser_engine STATIC ${WB_ENGINE_SOURCES})
    target_compile_options(browser_engine PRIVATE -O3)
    target_compile_options(browser_core PRIVATE -O3)
    set_source_files_properties(${WB_ENGINE_SOURCES} PROPERTIES COMPILE_OPTIONS "-fobjc-arc;-Wno-deprecated-declarations")
    target_include_directories(browser_engine PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/engine/include")
    target_link_libraries(browser_engine PUBLIC
        browser_core
        "-framework Cocoa"
        "-framework Foundation"
        "-framework WebKit")

else()
    # --- Unix-like (BSD, illumos/Solaris/OpenIndiana, other Unix): WPE WebKit + X11 + cairo ------
    # WPE WebKit 2.54 provides the engine. The in-tree WPEPlatform X11 display backend
    # (engine/unix/wpe_x11.cpp) maps WebKit views to plain X11 windows, and the frontend draws
    # Safari-style old-Safari brushed-metal browser chrome with Xlib + cairo. No GTK, no Qt, no
    # WebKitGTK, no WPEPlatformGTK. EGL is used only by the UI process to initialize the display.
    set(WB_UNIX_PORT TRUE)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(WPEWEBKIT REQUIRED IMPORTED_TARGET wpe-webkit-2.0>=2.54)
    pkg_check_modules(WPEPLATFORM REQUIRED IMPORTED_TARGET wpe-platform-2.0)
    pkg_check_modules(GLIB REQUIRED IMPORTED_TARGET glib-2.0 gio-2.0)
    pkg_check_modules(X11 REQUIRED IMPORTED_TARGET x11)
    pkg_check_modules(CAIROX11 REQUIRED IMPORTED_TARGET cairo-xlib)
    pkg_check_modules(EGL REQUIRED IMPORTED_TARGET egl)
    pkg_check_modules(GLESV2 REQUIRED IMPORTED_TARGET glesv2)
    pkg_check_modules(LIBSOUP REQUIRED IMPORTED_TARGET libsoup-3.0)

    set(WB_ENGINE_SOURCES
        engine/unix/engine_wpe.cpp
        engine/unix/wpe_x11.cpp)
    add_library(browser_engine STATIC ${WB_ENGINE_SOURCES})
    target_include_directories(browser_engine PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/engine/include")
    target_include_directories(browser_engine PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/engine/unix")
    target_compile_definitions(browser_engine PRIVATE WB_UNIX_PORT=1)
    target_link_libraries(browser_engine PUBLIC
        browser_core
        PkgConfig::WPEWEBKIT
        PkgConfig::WPEPLATFORM
        PkgConfig::X11
        PkgConfig::EGL
        PkgConfig::GLESV2)

    # Speed optimizations: -O3 with one section per function/data so the linker still drops
    # unused code (core is static and only a subset is used), no semantic-interposition overhead,
    # optional LTO.
    set(WB_UNIX_OPT_FLAGS -O3 -ffunction-sections -fdata-sections -fno-semantic-interposition)
    if(WB_UNIX_LTO)
        list(APPEND WB_UNIX_OPT_FLAGS -flto)
    endif()
    target_compile_options(browser_core PRIVATE ${WB_UNIX_OPT_FLAGS})
    target_compile_options(browser_engine PRIVATE ${WB_UNIX_OPT_FLAGS})
endif()

# ------------------------------------------------------------------------------------------------
# Application
# ------------------------------------------------------------------------------------------------
if(WIN32)
    # SDL3 frontend (no Qt). SDL3 owns the windows, input, timers and rendering; the browser
    # chrome (Safari-style brushed-metal toolbar, tab strip below the toolbar, panels, dialogs)
    # is drawn with SDL_RenderGeometry and stb_truetype through windows/src/sdl_gdiplus.cpp. The
    # page is an embedded WinCairo WKView parented to the SDL3 window HWND, and one native EDIT
    # control handles the address bar, settings fields and prompts. SDL3 is pinned and linked
    # statically so the Windows package needs no extra DLL.
    enable_language(C)
    include(FetchContent)
    set(SDL_SHARED OFF CACHE BOOL "" FORCE)
    set(SDL_STATIC ON CACHE BOOL "" FORCE)
    set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
    set(SDL_TESTS OFF CACHE BOOL "" FORCE)
    set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(SDL_INSTALL OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(SDL3
        URL https://github.com/libsdl-org/SDL/releases/download/release-3.4.22/SDL3-3.4.22.tar.gz
        URL_HASH SHA256=60311d7eb782ba4db8dcf29c01c25e04071973a464a31dd96016dcdbe3ec9427)
    FetchContent_MakeAvailable(SDL3)

    file(GLOB WB_WINDOWS_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/windows/src/*.cpp")

    add_executable(webkit-browser WIN32 ${WB_WINDOWS_SOURCES})
    target_include_directories(webkit-browser PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/windows/src")
    target_link_libraries(webkit-browser PRIVATE
        browser_core
        browser_engine
        SDL3::SDL3-static
        winhttp comctl32 shell32 ole32 user32 gdi32)
    target_compile_definitions(webkit-browser PRIVATE
        WB_RESOURCES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/resources"
        SDL_MAIN_HANDLED
        UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
    if(MSVC)
        # Speed-optimized Release build (same flags as browser_core/browser_engine above);
        # /LTCG links the /GL objects and drops unused functions and identical code.
        target_compile_options(webkit-browser PRIVATE /utf-8 ${WB_WIN_RELEASE_OPT})
        target_link_options(webkit-browser PRIVATE
            $<$<CONFIG:Release>:/LTCG>
            $<$<CONFIG:Release>:/OPT:REF>
            $<$<CONFIG:Release>:/OPT:ICF>)
    endif()
elseif(APPLE)
    # Native macOS AppKit frontend (no Qt): NSWindow, toolbar, tabs, panels and menus are built
    # with AppKit; pages are rendered by WKWebView through engine/apple/engine_wkwebview.mm.
    set(WB_MACOS_SOURCES
        macos/src/main.mm
        macos/src/app_context.cpp)

    add_executable(webkit-browser ${WB_MACOS_SOURCES})
    target_include_directories(webkit-browser PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/macos/src")
    target_link_libraries(webkit-browser PRIVATE
        browser_core
        browser_engine
        "-framework Cocoa"
        "-framework Foundation"
        "-framework WebKit")
    target_compile_definitions(webkit-browser PRIVATE
        WB_RESOURCES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/resources")
    target_compile_options(webkit-browser PRIVATE -O3)
    set_source_files_properties(macos/src/main.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc;-Wno-deprecated-declarations")
    set_target_properties(webkit-browser PROPERTIES
        MACOSX_BUNDLE TRUE
        MACOSX_BUNDLE_BUNDLE_NAME "GWB"
        MACOSX_BUNDLE_GUI_IDENTIFIER "com.webkitbrowser.macos"
        MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}"
        MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
        MACOSX_BUNDLE_INFO_STRING "GWB — Generic WebKit Browser, an old-Safari-style browser built on WebKit."
        MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/packaging/macos/Info.plist.in")
    add_custom_command(TARGET webkit-browser POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_directory
            "${CMAKE_CURRENT_SOURCE_DIR}/resources"
            "$<TARGET_BUNDLE_CONTENT_DIR:webkit-browser>/Resources/resources"
        COMMENT "Copying browser resources into the app bundle")
else()
    # Lean Unix-like frontend: raw Xlib + cairo Safari-style window (native WM title bar,
    # brushed-metal toolbar, tab strip below it), WPE WebKit pages, no Qt, no GTK. The browser
    # chrome (toolbar, tabs, menus, dialogs) is drawn with cairo directly onto an X11 window;
    # web frames are blitted by the engine.
    file(GLOB WB_UNIX_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/unix/src/*.cpp")
    add_executable(webkit-browser ${WB_UNIX_SOURCES})
    target_include_directories(webkit-browser PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/unix/src")
    target_link_libraries(webkit-browser PRIVATE
        browser_core
        browser_engine
        PkgConfig::GLIB
        PkgConfig::X11
        PkgConfig::CAIROX11
        PkgConfig::LIBSOUP
        PkgConfig::WPEWEBKIT)
    target_compile_definitions(webkit-browser PRIVATE
        WB_RESOURCES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/resources")
    target_compile_options(webkit-browser PRIVATE ${WB_UNIX_OPT_FLAGS})
    target_link_options(webkit-browser PRIVATE -Wl,--gc-sections)
    if(WB_UNIX_LTO)
        target_link_options(webkit-browser PRIVATE -flto)
    endif()
endif()

# ------------------------------------------------------------------------------------------------
# Install and packaging rules
# ------------------------------------------------------------------------------------------------
include(GNUInstallDirs)

if(UNIX AND NOT APPLE)
    install(TARGETS webkit-browser RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
    install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/packaging/unix/webkit-browser.desktop"
        DESTINATION "${CMAKE_INSTALL_DATADIR}/applications")
    install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/packaging/unix/webkit-browser.svg"
        DESTINATION "${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps")
    install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/resources/"
        DESTINATION "${CMAKE_INSTALL_DATADIR}/webkit-browser/resources"
        PATTERN "*.md" EXCLUDE)
elseif(APPLE)
    install(TARGETS webkit-browser BUNDLE DESTINATION ".")
elseif(WIN32)
    install(TARGETS webkit-browser RUNTIME DESTINATION ".")
    install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/resources/content-blocker.json" DESTINATION "resources")
    install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/resources/filters/" DESTINATION "resources/filters" PATTERN "*.md" EXCLUDE)
endif()

# ------------------------------------------------------------------------------------------------
# Shared-core tests (self-contained program in core/tests/core_tests.cpp)
# ------------------------------------------------------------------------------------------------
if(WB_BUILD_TESTS AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/core/tests/core_tests.cpp")
    enable_testing()
    add_executable(core_tests "${CMAKE_CURRENT_SOURCE_DIR}/core/tests/core_tests.cpp")
    target_link_libraries(core_tests PRIVATE browser_core)
    target_include_directories(core_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/core/include")
    target_compile_definitions(core_tests PRIVATE
        WB_RESOURCES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/resources")
    if(MSVC)
        # core_tests links browser_core, which is compiled with /GL in Release; link it with
        # LTCG and the same Release speed flags so the Windows test build matches the app.
        target_compile_options(core_tests PRIVATE /utf-8 ${WB_WIN_RELEASE_OPT})
        target_link_options(core_tests PRIVATE
            $<$<CONFIG:Release>:/LTCG>
            $<$<CONFIG:Release>:/OPT:REF>
            $<$<CONFIG:Release>:/OPT:ICF>)
    endif()
    add_test(NAME core_tests COMMAND core_tests WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
endif()
