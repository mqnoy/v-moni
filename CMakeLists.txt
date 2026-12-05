cmake_minimum_required(VERSION 3.24)
project(vmoni VERSION 0.3.0 LANGUAGES C CXX)

if(APPLE)
    enable_language(OBJCXX)
endif()

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(VMONI_BUILD_TESTS "Build Catch2 unit tests" ON)
option(VMONI_BUILD_APP "Build vmoni GUI application" ON)

find_package(nlohmann_json CONFIG REQUIRED)

# --- Core library (Pure C++20, zero GUI/OS dependencies) ---
file(GLOB_RECURSE VMONI_CORE_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/core/*.cpp"
)

add_library(vmoni_core STATIC ${VMONI_CORE_SOURCES})
target_include_directories(vmoni_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(vmoni_core PUBLIC nlohmann_json::nlohmann_json)
if(MSVC)
    target_compile_options(vmoni_core PRIVATE /W4 /permissive-)
else()
    target_compile_options(vmoni_core PRIVATE -Wall -Wextra -Wpedantic)
endif()

# --- Platform library (Linux/NixOS, Windows, macOS) ---
if(UNIX AND NOT APPLE)
    file(GLOB_RECURSE VMONI_PLATFORM_SOURCES CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/src/platform/linux/*.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/platform/linux/*.c"
    )
    list(FILTER VMONI_PLATFORM_SOURCES EXCLUDE REGEX "vkms_daemon\\.cpp$")

    add_executable(vmoni-vkmsd "${CMAKE_CURRENT_SOURCE_DIR}/src/platform/linux/vkms_daemon.cpp")
    install(TARGETS vmoni-vkmsd RUNTIME DESTINATION bin)
elseif(WIN32)
    file(GLOB_RECURSE VMONI_PLATFORM_SOURCES CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/src/platform/windows/*.cpp"
    )
elseif(APPLE)
    file(GLOB_RECURSE VMONI_PLATFORM_SOURCES CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/src/platform/macos/*.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/platform/macos/*.mm"
    )
endif()

if(VMONI_PLATFORM_SOURCES)
    add_library(vmoni_platform STATIC ${VMONI_PLATFORM_SOURCES})
    target_include_directories(vmoni_platform PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(vmoni_platform PUBLIC vmoni_core)

    if(UNIX AND NOT APPLE)
        find_package(PkgConfig QUIET)
        if(PkgConfig_FOUND)
            pkg_check_modules(WAYLAND_SERVER QUIET wayland-server)
            pkg_search_module(WLROOTS QUIET wlroots-0.20 wlroots-0.19 wlroots-0.18 wlroots)
            pkg_check_modules(XKBCOMMON QUIET xkbcommon)
            pkg_check_modules(PIXMAN QUIET pixman-1)
            pkg_check_modules(LIBDRM QUIET libdrm)
            pkg_check_modules(GIO QUIET gio-2.0)
            pkg_check_modules(PIPEWIRE QUIET libpipewire-0.3)
            pkg_check_modules(WAYLAND_PROTOCOLS QUIET wayland-protocols)
            find_program(WAYLAND_SCANNER_EXECUTABLE wayland-scanner)

            if(WAYLAND_SERVER_FOUND)
                target_compile_definitions(vmoni_platform PRIVATE VMONI_HAS_WAYLAND=1)
                target_include_directories(vmoni_platform PRIVATE ${WAYLAND_SERVER_INCLUDE_DIRS})
                target_link_directories(vmoni_platform PRIVATE ${WAYLAND_SERVER_LIBRARY_DIRS})
                target_link_libraries(vmoni_platform PRIVATE ${WAYLAND_SERVER_LIBRARIES})
            endif()
            if(WLROOTS_FOUND AND WAYLAND_PROTOCOLS_FOUND AND WAYLAND_SCANNER_EXECUTABLE)
                pkg_get_variable(WAYLAND_PROTOCOLS_DIR wayland-protocols pkgdatadir)
                set(XDG_SHELL_XML "${WAYLAND_PROTOCOLS_DIR}/stable/xdg-shell/xdg-shell.xml")
                set(XDG_SHELL_HEADER "${CMAKE_CURRENT_BINARY_DIR}/generated/xdg-shell-protocol.h")
                file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/generated")
                add_custom_command(
                    OUTPUT "${XDG_SHELL_HEADER}"
                    COMMAND "${WAYLAND_SCANNER_EXECUTABLE}" server-header "${XDG_SHELL_XML}" "${XDG_SHELL_HEADER}"
                    DEPENDS "${XDG_SHELL_XML}"
                    COMMENT "Generating xdg-shell-protocol.h"
                )
                target_sources(vmoni_platform PRIVATE "${XDG_SHELL_HEADER}")
                target_include_directories(vmoni_platform PRIVATE
                    "${CMAKE_CURRENT_BINARY_DIR}/generated"
                    ${WLROOTS_INCLUDE_DIRS}
                    ${XKBCOMMON_INCLUDE_DIRS}
                    ${PIXMAN_INCLUDE_DIRS}
                )
                target_link_directories(vmoni_platform PRIVATE
                    ${WLROOTS_LIBRARY_DIRS}
                    ${XKBCOMMON_LIBRARY_DIRS}
                    ${PIXMAN_LIBRARY_DIRS}
                )
                target_compile_definitions(vmoni_platform PRIVATE VMONI_HAS_WLROOTS=1 WLR_USE_UNSTABLE=1)
                target_link_libraries(vmoni_platform PRIVATE
                    ${WLROOTS_LIBRARIES}
                    ${XKBCOMMON_LIBRARIES}
                    ${PIXMAN_LIBRARIES}
                )
            endif()
            if(LIBDRM_FOUND)
                target_compile_definitions(vmoni_platform PRIVATE VMONI_HAS_LIBDRM=1)
                target_include_directories(vmoni_platform PRIVATE ${LIBDRM_INCLUDE_DIRS})
                target_link_directories(vmoni_platform PRIVATE ${LIBDRM_LIBRARY_DIRS})
                target_link_libraries(vmoni_platform PRIVATE ${LIBDRM_LIBRARIES})
            endif()
            if(GIO_FOUND AND PIPEWIRE_FOUND)
                target_compile_definitions(vmoni_platform PRIVATE VMONI_HAS_GNOME_PIPEWIRE=1)
                target_include_directories(vmoni_platform PRIVATE ${GIO_INCLUDE_DIRS} ${PIPEWIRE_INCLUDE_DIRS})
                target_link_directories(vmoni_platform PRIVATE ${GIO_LIBRARY_DIRS} ${PIPEWIRE_LIBRARY_DIRS})
                target_link_libraries(vmoni_platform PRIVATE ${GIO_LIBRARIES} ${PIPEWIRE_LIBRARIES})
            endif()
        endif()
    elseif(WIN32)
        target_link_libraries(vmoni_platform PRIVATE d3d11 dxgi user32 gdi32 advapi32 setupapi shell32)
    elseif(APPLE)
        target_link_libraries(vmoni_platform PRIVATE
            "-framework CoreGraphics"
            "-framework CoreFoundation"
            "-framework AppKit"
            "-framework ApplicationServices"
            "-framework Metal"
            "-framework IOSurface"
            "-framework ScreenCaptureKit"
        )
    endif()
endif()

# --- GUI Application (SDL3 + Dear ImGui) ---
if(VMONI_BUILD_APP AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/main.cpp")
    find_package(SDL3 CONFIG REQUIRED)

    file(GLOB_RECURSE VMONI_UI_SOURCES CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/src/ui/*.cpp"
    )

    add_executable(vmoni
        "${CMAKE_CURRENT_SOURCE_DIR}/src/main.cpp"
        ${VMONI_UI_SOURCES}
    )
    target_include_directories(vmoni PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(vmoni PRIVATE vmoni_core SDL3::SDL3)
    if(TARGET vmoni_platform)
        target_link_libraries(vmoni PRIVATE vmoni_platform)
    endif()

    if(UNIX AND NOT APPLE)
        find_package(PkgConfig QUIET)
        if(PkgConfig_FOUND)
            pkg_check_modules(VMONI_EGL QUIET egl)
            pkg_check_modules(VMONI_GL QUIET gl)
            pkg_check_modules(VMONI_DRM QUIET libdrm)
            if(VMONI_EGL_FOUND AND VMONI_GL_FOUND)
                target_compile_definitions(vmoni PRIVATE VMONI_HAS_EGL_DMABUF=1)
                target_include_directories(vmoni PRIVATE
                    ${VMONI_EGL_INCLUDE_DIRS}
                    ${VMONI_GL_INCLUDE_DIRS}
                    ${VMONI_DRM_INCLUDE_DIRS}
                )
                target_link_libraries(vmoni PRIVATE ${VMONI_EGL_LIBRARIES} ${VMONI_GL_LIBRARIES})
            endif()
        endif()
    endif()

    # Locate Dear ImGui (explicit source dir for NixOS/SDL3 bindings, vcpkg config, or system)
    set(VMONI_IMGUI_SRC_DIR "" CACHE PATH "Path to Dear ImGui source directory containing backends/imgui_impl_sdl3.cpp")
    if(NOT VMONI_IMGUI_SRC_DIR AND DEFINED ENV{VMONI_IMGUI_SRC_DIR})
        set(VMONI_IMGUI_SRC_DIR "$ENV{VMONI_IMGUI_SRC_DIR}")
    endif()

    if(VMONI_IMGUI_SRC_DIR AND EXISTS "${VMONI_IMGUI_SRC_DIR}/backends/imgui_impl_sdl3.cpp")
        add_library(vmoni_imgui STATIC
            "${VMONI_IMGUI_SRC_DIR}/imgui.cpp"
            "${VMONI_IMGUI_SRC_DIR}/imgui_draw.cpp"
            "${VMONI_IMGUI_SRC_DIR}/imgui_tables.cpp"
            "${VMONI_IMGUI_SRC_DIR}/imgui_widgets.cpp"
            "${VMONI_IMGUI_SRC_DIR}/backends/imgui_impl_sdl3.cpp"
            "${VMONI_IMGUI_SRC_DIR}/backends/imgui_impl_sdlrenderer3.cpp"
        )
        target_include_directories(vmoni_imgui PUBLIC
            "${VMONI_IMGUI_SRC_DIR}"
            "${VMONI_IMGUI_SRC_DIR}/backends"
        )
        target_link_libraries(vmoni_imgui PUBLIC SDL3::SDL3)
        target_link_libraries(vmoni PRIVATE vmoni_imgui)
        target_compile_definitions(vmoni PRIVATE VMONI_HAS_IMGUI=1)
    else()
        find_package(imgui CONFIG QUIET)
        if(imgui_FOUND)
            target_link_libraries(vmoni PRIVATE imgui::imgui)
            target_compile_definitions(vmoni PRIVATE VMONI_HAS_IMGUI=1)
        else()
            find_path(IMGUI_INCLUDE_DIR imgui.h)
            find_library(IMGUI_LIBRARY NAMES imgui)
            if(IMGUI_INCLUDE_DIR AND IMGUI_LIBRARY)
                target_include_directories(vmoni PRIVATE ${IMGUI_INCLUDE_DIR})
                target_link_libraries(vmoni PRIVATE ${IMGUI_LIBRARY})
                target_compile_definitions(vmoni PRIVATE VMONI_HAS_IMGUI=1)
            endif()
        endif()
    endif()

    install(TARGETS vmoni RUNTIME DESTINATION bin)
endif()

# --- Unit Tests (Catch2 v3) ---
if(VMONI_BUILD_TESTS)
    enable_testing()
    file(GLOB_RECURSE VMONI_TEST_SOURCES CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/*.cpp"
    )
    if(VMONI_TEST_SOURCES)
        find_package(Catch2 3 CONFIG REQUIRED)
        add_executable(vmoni_tests ${VMONI_TEST_SOURCES})
        target_include_directories(vmoni_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
        target_link_libraries(vmoni_tests PRIVATE vmoni_core Catch2::Catch2WithMain)
        include(CTest)
        include(Catch)
        catch_discover_tests(vmoni_tests)
    endif()
endif()
