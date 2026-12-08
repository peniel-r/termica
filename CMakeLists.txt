cmake_minimum_required(VERSION 3.25)
project(termica VERSION 0.3.0 LANGUAGES C)

# Windows resources and Unix binary sections carry the same bundled fonts.
if(WIN32)
    enable_language(RC)
elseif(UNIX)
    enable_language(ASM)
    if(APPLE)
        enable_language(OBJC)
    endif()
endif()

# Third-party libraries keep their own C standards; termica itself uses C23.

include(FetchContent)
if(POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
endif()

# ---- SDL3 + SDL3_ttf, built from source and linked statically ---------------
# Offline? Point these at local checkouts instead of downloading:
#   -DFETCHCONTENT_SOURCE_DIR_SDL3=C:/src/SDL
#   -DFETCHCONTENT_SOURCE_DIR_SDL3_TTF=C:/src/SDL_ttf
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)  # SDL3_ttf keys off this
set(SDL_STATIC       ON  CACHE BOOL "" FORCE)
set(SDL_SHARED       OFF CACHE BOOL "" FORCE)
set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
set(SDL_TESTS        OFF CACHE BOOL "" FORCE)
set(SDL_INSTALL      OFF CACHE BOOL "" FORCE)

set(SDLTTF_VENDORED  ON  CACHE BOOL "" FORCE)  # bundled FreeType + HarfBuzz
set(SDLTTF_PLUTOSVG  ON  CACHE BOOL "" FORCE)  # SVG rasterization for statusbar banners & emoji
set(SDLTTF_SAMPLES   OFF CACHE BOOL "" FORCE)
set(SDLTTF_INSTALL   OFF CACHE BOOL "" FORCE)

# SDL_ttf disables FreeType's PNG bitmap glyph support in vendored builds
# by default. Noto Color Emoji and similar Unix fonts require it.
if(UNIX)
    set(FT_DISABLE_ZLIB OFF CACHE BOOL "" FORCE)
    set(FT_DISABLE_PNG OFF CACHE BOOL "" FORCE)
    set(FT_REQUIRE_PNG ON CACHE BOOL "" FORCE)
endif()

FetchContent_Declare(SDL3
    GIT_REPOSITORY https://github.com/libsdl-org/SDL.git
    GIT_TAG        release-3.4.20
    GIT_SHALLOW    TRUE)

FetchContent_Declare(SDL3_ttf
    GIT_REPOSITORY https://github.com/libsdl-org/SDL_ttf.git
    GIT_TAG        release-3.2.2
    GIT_SHALLOW    TRUE
    GIT_SUBMODULES_RECURSE TRUE)

FetchContent_MakeAvailable(SDL3)
FetchContent_MakeAvailable(SDL3_ttf)

# ---- tomlc17: the TOML settings parser --------------------------------------
# Upstream ships an amalgamated src/tomlc17.c + tomlc17.h and a Makefile, but
# no CMakeLists.txt, so the library target is declared here.
# Offline? Point this at a local checkout:
#   -DFETCHCONTENT_SOURCE_DIR_TOMLC17=C:/src/tomlc17
FetchContent_Declare(tomlc17
    GIT_REPOSITORY https://github.com/cktan/tomlc17.git
    GIT_TAG        R261116
    GIT_SHALLOW    TRUE)
FetchContent_MakeAvailable(tomlc17)

add_library(tomlc17 STATIC ${tomlc17_SOURCE_DIR}/src/tomlc17.c)
target_include_directories(tomlc17 PUBLIC ${tomlc17_SOURCE_DIR}/src)
# termica's own code stays C99; the library is written for C17 and compiled
# as such on its own target.
set_target_properties(tomlc17 PROPERTIES
    C_STANDARD 17
    C_STANDARD_REQUIRED ON)
if(NOT WIN32)
    target_link_libraries(tomlc17 PUBLIC m)
endif()

# ---- Lua 5.4: embedded configuration and scripting engine ----------------------
# Offline? Point this at a local checkout:
#   -DFETCHCONTENT_SOURCE_DIR_LUA=C:/src/lua
FetchContent_Declare(lua
    GIT_REPOSITORY https://github.com/lua/lua.git
    GIT_TAG        v5.4.7
    GIT_SHALLOW    TRUE)
FetchContent_MakeAvailable(lua)

add_library(lua STATIC
    ${lua_SOURCE_DIR}/lapi.c
    ${lua_SOURCE_DIR}/lcode.c
    ${lua_SOURCE_DIR}/lctype.c
    ${lua_SOURCE_DIR}/ldebug.c
    ${lua_SOURCE_DIR}/ldo.c
    ${lua_SOURCE_DIR}/ldump.c
    ${lua_SOURCE_DIR}/lfunc.c
    ${lua_SOURCE_DIR}/lgc.c
    ${lua_SOURCE_DIR}/llex.c
    ${lua_SOURCE_DIR}/lmem.c
    ${lua_SOURCE_DIR}/lobject.c
    ${lua_SOURCE_DIR}/lopcodes.c
    ${lua_SOURCE_DIR}/lparser.c
    ${lua_SOURCE_DIR}/lstate.c
    ${lua_SOURCE_DIR}/lstring.c
    ${lua_SOURCE_DIR}/ltable.c
    ${lua_SOURCE_DIR}/ltm.c
    ${lua_SOURCE_DIR}/lundump.c
    ${lua_SOURCE_DIR}/lvm.c
    ${lua_SOURCE_DIR}/lzio.c
    ${lua_SOURCE_DIR}/lauxlib.c
    ${lua_SOURCE_DIR}/lbaselib.c
    ${lua_SOURCE_DIR}/lcorolib.c
    ${lua_SOURCE_DIR}/ldblib.c
    ${lua_SOURCE_DIR}/liolib.c
    ${lua_SOURCE_DIR}/lmathlib.c
    ${lua_SOURCE_DIR}/loadlib.c
    ${lua_SOURCE_DIR}/loslib.c
    ${lua_SOURCE_DIR}/lstrlib.c
    ${lua_SOURCE_DIR}/ltablib.c
    ${lua_SOURCE_DIR}/lutf8lib.c
    ${lua_SOURCE_DIR}/linit.c)
target_include_directories(lua PUBLIC ${lua_SOURCE_DIR})
set_target_properties(lua PROPERTIES
    C_STANDARD 99
    C_STANDARD_REQUIRED ON)
if(UNIX AND NOT APPLE)
    target_compile_definitions(lua PRIVATE LUA_USE_LINUX)
    target_link_libraries(lua PUBLIC m dl)
elseif(APPLE)
    target_compile_definitions(lua PRIVATE LUA_USE_MACOSX)
    target_link_libraries(lua PUBLIC m)
endif()

# ---- PCRE2: Unicode-aware regular expressions for scrollback search ----------
set(PCRE2_BUILD_PCRE2_8 ON CACHE BOOL "" FORCE)
set(PCRE2_BUILD_PCRE2_16 OFF CACHE BOOL "" FORCE)
set(PCRE2_BUILD_PCRE2_32 OFF CACHE BOOL "" FORCE)
set(PCRE2_BUILD_PCRE2GREP OFF CACHE BOOL "" FORCE)
set(PCRE2_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(PCRE2_SUPPORT_UNICODE ON CACHE BOOL "" FORCE)
FetchContent_Declare(pcre2
    GIT_REPOSITORY https://github.com/PCRE2Project/pcre2.git
    GIT_TAG pcre2-10.46
    GIT_SHALLOW TRUE)
FetchContent_MakeAvailable(pcre2)

# ---- libghostty-vt -----------------------------------------------------------
# Docs: https://lib.ghostty.org/vt/installing.html
#
# On Windows there is an official prebuilt zip, so no Zig is needed. Everywhere
# else the library is built from source (that does need Zig 0.17) and found
# through CMAKE_PREFIX_PATH / ghostty-vt_DIR.
set(GHOSTTY_VERSION "1.0.1" CACHE STRING "libghostty-vt release version")
if(WIN32 AND CMAKE_SYSTEM_PROCESSOR MATCHES "ARM64|aarch64")
    set(GHOSTTY_ARCH "aarch64" CACHE STRING "libghostty-vt Windows arch")
else()
    set(GHOSTTY_ARCH "x86_64" CACHE STRING "libghostty-vt Windows arch")
endif()

if(WIN32)
    set(ghostty_zip "${CMAKE_BINARY_DIR}/ghostty-vt-${GHOSTTY_VERSION}-${GHOSTTY_ARCH}-windows-gnu.zip")
    set(ghostty_root "${CMAKE_BINARY_DIR}/ghostty-vt-${GHOSTTY_VERSION}-${GHOSTTY_ARCH}-windows-gnu/ghostty-vt-${GHOSTTY_VERSION}-${GHOSTTY_ARCH}-windows-gnu")

    # The checksum of the release we default to. A pinned GHOSTTY_VERSION
    # that we have no checksum for is downloaded unverified (and CMake says
    # so), so bumping the version does not mean editing this file first.
    set(ghostty_hash_args)
    if(GHOSTTY_VERSION STREQUAL "1.0.1")
        set(ghostty_hash_args EXPECTED_HASH SHA256=8e2eb9e1822e85d786b456c8beb86f49d09c318c91f0c2913f91e7ffa12cda29)
    endif()

    if(NOT EXISTS "${ghostty_root}/lib/cmake/ghostty-vt")
        file(DOWNLOAD
            https://release.files.ghostty.org/libghostty-vt/${GHOSTTY_VERSION}/ghostty-vt-${GHOSTTY_VERSION}-${GHOSTTY_ARCH}-windows-gnu.zip
            ${ghostty_zip}
            ${ghostty_hash_args}
            STATUS ghostty_dl_status SHOW_PROGRESS)
        list(GET ghostty_dl_status 0 ghostty_dl_err)
        if(NOT ghostty_dl_err EQUAL 0)
            message(FATAL_ERROR "Failed to download libghostty-vt: ${ghostty_dl_status}")
        endif()
        file(ARCHIVE_EXTRACT INPUT ${ghostty_zip} DESTINATION ${ghostty_root})
    endif()
    list(APPEND CMAKE_PREFIX_PATH ${ghostty_root})
    find_package(ghostty-vt CONFIG REQUIRED)
else()
    # Prefer an installed matching library; otherwise use the official pinned
    # source release. The source build requires Zig 0.17 on PATH.
    find_package(ghostty-vt ${GHOSTTY_VERSION} CONFIG QUIET)
    if(TARGET ghostty-vt::ghostty-vt)
        set(TERMICA_GHOSTTY_TARGET ghostty-vt::ghostty-vt)
    else()
        if(NOT GHOSTTY_VERSION STREQUAL "1.0.1")
            message(FATAL_ERROR "Install ghostty-vt ${GHOSTTY_VERSION} or update the source checksum")
        endif()
        FetchContent_Declare(ghostty
            URL https://release.files.ghostty.org/libghostty-vt/1.0.1/libghostty-vt-1.0.1.tar.gz
            URL_HASH SHA256=333dfce97641ef9b536bb9e08907ad86abaaada50e8f7417b70d9284adef37aa)
        FetchContent_MakeAvailable(ghostty)
        set(TERMICA_GHOSTTY_TARGET ghostty-vt-static)
    endif()
endif()

# ---- ConPTY: conpty.dll + OpenConsole.exe -------------------------------------
# The inbox ConPTY drops Kitty graphics (APC sequences); OpenConsole from the
# Microsoft.Windows.Console.ConPTY package forwards them. pty.c uses it when
# both files sit beside termica.exe (DESIGN.md ADR-004). Both binaries are
# MIT-licensed and signed by Microsoft.
if(WIN32)
    option(TERMICA_BUNDLE_CONPTY
        "Place conpty.dll and OpenConsole.exe beside termica.exe" ON)
endif()
set(TERMICA_CONPTY_FILES)
if(WIN32 AND TERMICA_BUNDLE_CONPTY)
    # Version and checksum move together.
    set(conpty_version "1.25.261109001")
    set(conpty_sha256 "3d77f535df848e44225c2a8912ac844fecb23f3057732b639f3034b587496f09")
    if(GHOSTTY_ARCH STREQUAL "aarch64")
        set(conpty_arch "arm64")
    else()
        set(conpty_arch "x64")
    endif()
    set(conpty_package "${CMAKE_BINARY_DIR}/conpty-${conpty_version}.nupkg")
    set(conpty_root "${CMAKE_BINARY_DIR}/conpty-${conpty_version}")
    set(TERMICA_CONPTY_FILES
        "${conpty_root}/runtimes/win-${conpty_arch}/native/conpty.dll"
        "${conpty_root}/build/native/runtimes/${conpty_arch}/OpenConsole.exe")
    if(NOT EXISTS "${conpty_root}/build/native/runtimes/${conpty_arch}/OpenConsole.exe")
        file(DOWNLOAD
            https://api.nuget.org/v3-flatcontainer/microsoft.windows.console.conpty/${conpty_version}/microsoft.windows.console.conpty.${conpty_version}.nupkg
            ${conpty_package}
            EXPECTED_HASH SHA256=${conpty_sha256}
            STATUS conpty_dl_status SHOW_PROGRESS)
        list(GET conpty_dl_status 0 conpty_dl_err)
        if(NOT conpty_dl_err EQUAL 0)
            message(FATAL_ERROR "Failed to download the ConPTY package: ${conpty_dl_status}")
        endif()
        file(ARCHIVE_EXTRACT INPUT ${conpty_package} DESTINATION ${conpty_root})
    endif()
endif()

# ---- The demo program --------------------------------------------------------
add_executable(termica
    src/main.c
    src/session.c
    src/input.c
    src/render.c
    src/image.c
    src/chrome.c
    src/colors.c
    src/keys.c
    src/term.c
    src/pty.c
    src/embed.c
    src/console.c
    src/settings.c
    src/lua_engine.c
    src/lua_render.c
    src/statusbar.c
    src/resources.c
    src/resources_test.c
    src/font_lookup.c
    src/selftest.c
    src/clipboard.c
    src/config_watch.c
    src/config_test.c
    src/desktop_signal.c
    src/desktop_signal_test.c
    src/diagnostics.c
    src/diagnostics_test.c
    src/hyperlink.c
    src/hyperlink_test.c
    src/search.c
    src/search_test.c
    src/toast.c
    src/ui_settings.c
    src/glyph.c
    src/glyph_atlas_test.c
    src/git.c
    src/cava.c
    src/style.c
    src/glass.c
    src/glass_test.c
    src/panel.c
    src/geometry.c
    src/window.c
    src/app.h
    src/session.h
    src/input.h
    src/render.h
    src/chrome.h
    src/colors.h
    src/keys.h
    src/term.h
    src/pty.h
    src/embed.h
    src/console.h
    src/settings.h
    src/lua_engine.h
    src/lua_render.h
    src/statusbar.h
    src/resources.h
    src/font_lookup.h
    src/clipboard.h
    src/config_watch.h
    src/desktop_signal.h
    src/diagnostics.h
    src/hyperlink.h
    src/search.h
    src/toast.h
    src/ui_settings.h
    src/glyph.h
    src/git.h
    src/cava.h
    src/style.h
    src/glass.h
    src/panel.h
    src/geometry.h
    src/window.h)

if(WIN32)
    # A GUI-subsystem executable: starting termica from Explorer or a
    # shortcut no longer flashes a console window first. src/console.c
    # reclaims the launching console so the diagnostics still show up when
    # it is started from a shell.
    set_target_properties(termica PROPERTIES WIN32_EXECUTABLE TRUE)
elseif(APPLE)
    set_target_properties(termica PROPERTIES MACOSX_BUNDLE TRUE
        MACOSX_BUNDLE_GUI_IDENTIFIER "org.termica.terminal"
        MACOSX_BUNDLE_BUNDLE_NAME "Termica")
endif()

# Lilex Nerd Font, built into the executable. Configured rather
# than checked in so the .rc always points at this checkout.
if(WIN32)
    set(TERMICA_FONT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/assets/fonts")
    configure_file(src/fonts.rc.in
                   "${CMAKE_CURRENT_BINARY_DIR}/termica_fonts.rc" @ONLY)
    target_sources(termica PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/termica_fonts.rc")

    # Executable/window icon from assets/icons.
    set(TERMICA_ICON_DIR "${CMAKE_CURRENT_SOURCE_DIR}/assets/icons")
    configure_file(src/app.rc.in
                   "${CMAKE_CURRENT_BINARY_DIR}/termica_app.rc" @ONLY)
    target_sources(termica PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/termica_app.rc")
    set_source_files_properties("${CMAKE_CURRENT_BINARY_DIR}/termica_app.rc"
        PROPERTIES OBJECT_DEPENDS "${TERMICA_ICON_DIR}/termica.ico")
endif()
if(UNIX)
    set(TERMICA_FONT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/assets/fonts")
    configure_file(src/fonts.S.in "${CMAKE_CURRENT_BINARY_DIR}/termica_fonts.S" @ONLY)
    target_sources(termica PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/termica_fonts.S"
        src/pty_posix.c src/pty_posix_test.c src/git_posix_test.c
        src/font_posix_test.c src/config_watch_posix_test.c src/hyperlink_posix_test.c)
    set_source_files_properties("${CMAKE_CURRENT_BINARY_DIR}/termica_fonts.S"
        PROPERTIES OBJECT_DEPENDS "${TERMICA_FONT_DIR}/LilexNerdFont-Regular.ttf;${TERMICA_FONT_DIR}/LilexNerdFont-Bold.ttf;${TERMICA_FONT_DIR}/LilexNerdFont-Italic.ttf;${TERMICA_FONT_DIR}/LilexNerdFont-BoldItalic.ttf;${TERMICA_FONT_DIR}/SymbolsNerdFontMono-Regular.ttf")
    find_package(Threads REQUIRED)
    target_link_libraries(termica PRIVATE Threads::Threads)
    if(APPLE)
        target_sources(termica PRIVATE src/desktop_signal_mac.m)
        set_source_files_properties(src/desktop_signal_mac.m PROPERTIES COMPILE_OPTIONS "-fblocks")
        target_link_libraries(termica PRIVATE "-framework Cocoa" "-framework UserNotifications" "-framework CoreText" "-framework CoreFoundation")
    else()
        find_package(PkgConfig REQUIRED)
        pkg_check_modules(FONTCONFIG REQUIRED IMPORTED_TARGET fontconfig)
        pkg_check_modules(GIO REQUIRED IMPORTED_TARGET gio-2.0)
        target_link_libraries(termica PRIVATE util PkgConfig::FONTCONFIG PkgConfig::GIO)
    endif()
endif()
target_link_libraries(termica PRIVATE SDL3_ttf::SDL3_ttf SDL3::SDL3)
if(TARGET plutosvg::plutosvg)
    target_include_directories(termica PRIVATE
        $<TARGET_PROPERTY:plutosvg::plutosvg,INTERFACE_INCLUDE_DIRECTORIES>
        $<TARGET_PROPERTY:plutovg::plutovg,INTERFACE_INCLUDE_DIRECTORIES>)
    target_compile_definitions(termica PRIVATE
        TERMICA_HAS_PLUTOSVG=1
        $<TARGET_PROPERTY:plutosvg::plutosvg,INTERFACE_COMPILE_DEFINITIONS>
        $<TARGET_PROPERTY:plutovg::plutovg,INTERFACE_COMPILE_DEFINITIONS>)
endif()
if(UNIX)
    # SDL_ttf merges vendored FreeType into its static archive; retain its
    # PNG/zlib dependencies explicitly for bitmap colour fonts.
    find_package(PNG REQUIRED)
    find_package(ZLIB REQUIRED)
    target_link_libraries(termica PRIVATE PNG::PNG ZLIB::ZLIB)
endif()
if(WIN32)
    target_link_libraries(termica PRIVATE ghostty-vt::ghostty-vt)
else()
    target_link_libraries(termica PRIVATE ${TERMICA_GHOSTTY_TARGET})
endif()
target_link_libraries(termica PRIVATE tomlc17)
target_link_libraries(termica PRIVATE lua)
set_source_files_properties(src/lua_engine.c PROPERTIES
    OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/assets/lua/termica_init.lua")
target_link_libraries(termica PRIVATE pcre2-8-static)
set_target_properties(termica PROPERTIES
    C_STANDARD 23
    C_STANDARD_REQUIRED ON
    C_EXTENSIONS OFF)
# Release packages clear the suffix (CMakePresets.json "release").
set(TERMICA_VERSION_SUFFIX "-dev" CACHE STRING "Appended to the version --version reports")
target_compile_definitions(termica PRIVATE
    TERMICA_VERSION="${PROJECT_VERSION}${TERMICA_VERSION_SUFFIX}"
    TERMICA_GENERATED_REVISION=1)
target_include_directories(termica PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
add_custom_target(termica_build_revision
    COMMAND ${CMAKE_COMMAND}
        "-DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DOUTPUT_FILE=${CMAKE_CURRENT_BINARY_DIR}/termica_build_revision.h"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/BuildRevision.cmake"
    BYPRODUCTS "${CMAKE_CURRENT_BINARY_DIR}/termica_build_revision.h"
    VERBATIM)
add_dependencies(termica termica_build_revision)

if(WIN32)
    # ghostty-vt.dll must sit next to the exe (or on PATH); so must the
    # bundled ConPTY, or images fall back to being dropped.
    add_custom_command(TARGET termica POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_FILE:ghostty-vt::ghostty-vt> $<TARGET_FILE_DIR:termica>
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_FILE_DIR:ghostty-vt::ghostty-vt>/ghostty-vt.pdb" $<TARGET_FILE_DIR:termica>
        VERBATIM)
    if(TERMICA_CONPTY_FILES)
        add_custom_command(TARGET termica POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                ${TERMICA_CONPTY_FILES} $<TARGET_FILE_DIR:termica>
            VERBATIM)
    endif()

    # The release layout, staged by scripts/package.ps1 with
    #   cmake --install <build> --component termica --prefix <dir>
    # Dependencies install nothing into this component.
    install(TARGETS termica RUNTIME DESTINATION . COMPONENT termica)
    install(FILES $<TARGET_FILE:ghostty-vt::ghostty-vt> ${TERMICA_CONPTY_FILES}
        DESTINATION . COMPONENT termica)
    install(FILES scripts/install.ps1 README.md LICENSE THIRD_PARTY_NOTICES.md
        DESTINATION . COMPONENT termica)
    # install.ps1 reads the version from here for Settings > Apps.
    file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/VERSION"
        CONTENT "${PROJECT_VERSION}${TERMICA_VERSION_SUFFIX}\n")
    install(FILES "${CMAKE_CURRENT_BINARY_DIR}/VERSION"
        DESTINATION . COMPONENT termica)
    install(FILES "$<TARGET_FILE_DIR:ghostty-vt::ghostty-vt>/../LICENSE"
        DESTINATION licenses RENAME libghostty-vt.txt COMPONENT termica)
    install(FILES "${sdl3_SOURCE_DIR}/LICENSE.txt"
        DESTINATION licenses RENAME SDL3.txt COMPONENT termica)
    install(FILES "${sdl3_ttf_SOURCE_DIR}/LICENSE.txt"
        DESTINATION licenses RENAME SDL3_ttf.txt COMPONENT termica)
    install(FILES "${sdl3_ttf_SOURCE_DIR}/external/freetype/LICENSE.TXT"
        DESTINATION licenses RENAME FreeType.txt COMPONENT termica)
    install(FILES "${sdl3_ttf_SOURCE_DIR}/external/freetype/docs/FTL.TXT"
        DESTINATION licenses RENAME FreeType-FTL.txt COMPONENT termica)
    install(FILES "${sdl3_ttf_SOURCE_DIR}/external/harfbuzz/COPYING"
        DESTINATION licenses RENAME HarfBuzz.txt COMPONENT termica)
    install(FILES "${pcre2_SOURCE_DIR}/LICENCE.md"
        DESTINATION licenses RENAME PCRE2.txt COMPONENT termica)
    install(FILES "${tomlc17_SOURCE_DIR}/LICENSE"
        DESTINATION licenses RENAME tomlc17.txt COMPONENT termica)
    install(FILES assets/licenses/Lua.txt
        DESTINATION licenses RENAME Lua.txt COMPONENT termica)
    install(FILES assets/fonts/LICENSE.txt
        DESTINATION licenses RENAME fonts.txt COMPONENT termica)
endif()

if(MSVC)
    target_compile_options(termica PRIVATE /W4)
else()
    target_compile_options(termica PRIVATE -Wall -Wextra -pedantic)
endif()

# ---- Sanitizers --------------------------------------------------------------
# -DTERMICA_SANITIZE=ON builds with AddressSanitizer and
# UndefinedBehaviorSanitizer: buffer overflows, use after free, double frees,
# misaligned access and other undefined behaviour are reported at run time.
# LeakSanitizer does not exist for the windows-gnu target, so leaks are not
# reported; the self test and the app free everything they own.
option(TERMICA_SANITIZE "Build with AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
if(TERMICA_SANITIZE)
    target_compile_options(termica PRIVATE
        -fsanitize=address,undefined -fno-omit-frame-pointer -g)
    target_compile_options(tomlc17 PRIVATE
        -fsanitize=address,undefined -fno-omit-frame-pointer -g)
    target_compile_options(lua PRIVATE
        -fsanitize=address,undefined -fno-omit-frame-pointer -g)
    target_link_options(termica PRIVATE -fsanitize=address,undefined)
endif()

if(WIN32)
    target_link_libraries(termica PRIVATE dwmapi comctl32 shell32 ole32 runtimeobject dbghelp)
endif()

if(WIN32)
    add_executable(termica_window_test EXCLUDE_FROM_ALL
        src/window_test.c src/window.c src/geometry.c src/panel.c)
    set_target_properties(termica_window_test PROPERTIES
        C_STANDARD 23
        C_STANDARD_REQUIRED ON
        C_EXTENSIONS OFF)
    target_link_libraries(termica_window_test PRIVATE SDL3::SDL3 dwmapi comctl32)
    if(MSVC)
        target_compile_options(termica_window_test PRIVATE /W4)
    else()
        target_compile_options(termica_window_test PRIVATE -Wall -Wextra -pedantic)
    endif()
endif()
