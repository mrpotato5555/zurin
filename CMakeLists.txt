cmake_minimum_required(VERSION 3.16)
project(zurin 
    VERSION 0.1.0
    LANGUAGES C
    DESCRIPTION "Modular Wayland compositor with Dwindle tiling"
)

# Default to /usr prefix if not specified (standard for system components)
if(CMAKE_INSTALL_PREFIX_INITIALIZED_TO_DEFAULT)
    set(CMAKE_INSTALL_PREFIX "/usr" CACHE PATH "Default install prefix" FORCE)
endif()

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Options
option(ENABLE_XWAYLAND "Enable XWayland support" ON)
option(DEBUG_MODE "Enable debug logging" OFF)

# Find required packages
find_package(PkgConfig REQUIRED)
pkg_check_modules(WAYLAND_SERVER REQUIRED wayland-server)
pkg_check_modules(WLROOTS REQUIRED wlroots-0.19)
pkg_check_modules(PIXMAN REQUIRED pixman-1)
pkg_check_modules(XKBCOMMON REQUIRED xkbcommon)
pkg_check_modules(LIBINPUT REQUIRED libinput)
pkg_check_modules(PIPEWIRE REQUIRED libpipewire-0.3)
pkg_check_modules(ELOGIND libelogind)
if(ELOGIND_FOUND)
    set(SDBUS_LIBRARIES ${ELOGIND_LIBRARIES})
    set(SDBUS_INCLUDE_DIRS ${ELOGIND_INCLUDE_DIRS})
    add_compile_definitions(HAVE_ELOGIND)
else()
    pkg_check_modules(BASU libbasu)
    if(BASU_FOUND)
        set(SDBUS_LIBRARIES ${BASU_LIBRARIES})
        set(SDBUS_INCLUDE_DIRS ${BASU_INCLUDE_DIRS})
        add_compile_definitions(HAVE_BASU)
    else()
        pkg_check_modules(SYSTEMD libsystemd)
        if(SYSTEMD_FOUND)
            set(SDBUS_LIBRARIES ${SYSTEMD_LIBRARIES})
            set(SDBUS_INCLUDE_DIRS ${SYSTEMD_INCLUDE_DIRS})
            add_compile_definitions(HAVE_SYSTEMD)
        else()
            message(WARNING "No sd-bus implementation found (elogind, basu, systemd). Portal features may be disabled.")
        endif()
    endif()
endif()


# Find wayland-scanner
pkg_get_variable(WAYLAND_SCANNER wayland-scanner wayland_scanner)
pkg_get_variable(WAYLAND_PROTOCOLS_DIR wayland-protocols pkgdatadir)

# Protocol generation function
function(generate_protocol name xml_path type)
    set(output_header "${CMAKE_SOURCE_DIR}/include/protocols/${name}.h")
    
    if(type STREQUAL "server")
        set(scanner_type "server-header")
    else()
        set(scanner_type "enum-header")
    endif()
    
    add_custom_command(
        OUTPUT ${output_header}
        COMMAND ${WAYLAND_SCANNER} ${scanner_type} ${xml_path} ${output_header}
        DEPENDS ${xml_path}
        VERBATIM
    )
    set(PROTOCOL_HEADERS ${PROTOCOL_HEADERS} ${output_header} PARENT_SCOPE)
endfunction()

# Generate protocol headers
file(MAKE_DIRECTORY ${CMAKE_SOURCE_DIR}/include/protocols)

generate_protocol(cursor-shape-v1-protocol 
    "${WAYLAND_PROTOCOLS_DIR}/staging/cursor-shape/cursor-shape-v1.xml" 
    enum)

generate_protocol(pointer-constraints-unstable-v1-protocol 
    "${WAYLAND_PROTOCOLS_DIR}/unstable/pointer-constraints/pointer-constraints-unstable-v1.xml" 
    enum)

generate_protocol(wlr-layer-shell-unstable-v1-protocol 
    "${CMAKE_SOURCE_DIR}/protocols/wlr-layer-shell-unstable-v1.xml" 
    enum)

generate_protocol(wlr-output-power-management-unstable-v1-protocol 
    "${CMAKE_SOURCE_DIR}/protocols/wlr-output-power-management-unstable-v1.xml" 
    server)

generate_protocol(xdg-shell-protocol 
    "${WAYLAND_PROTOCOLS_DIR}/stable/xdg-shell/xdg-shell.xml" 
    server)

# Custom target for protocols
add_custom_target(protocols ALL DEPENDS ${PROTOCOL_HEADERS})

# Source files
set(SOURCES
    src/main.c
    src/actions.c
    src/input.c
    src/screenshot.c
    src/monitor.c
    src/layers.c
    src/window.c
    src/globals.c
    src/client.c
    src/wallpaper.c
    src/util.c
    src/toml/toml.c
    src/toml/config.c
    src/layout/dwindle.c
    src/portal/portal.c
    src/portal/screencast.c
    src/portal/dbus_interfaces.c
    src/ipc.c
    src/inject.c
)

# Option for building zbus client
option(BUILD_ZBUS "Build zbus IPC client" ON)
message(STATUS "  Zbus: ${BUILD_ZBUS}")

# Create executable
add_executable(zurin ${SOURCES})
add_dependencies(zurin protocols)

# Include directories
target_include_directories(zurin PRIVATE
    ${CMAKE_SOURCE_DIR}
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/include/protocols
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/src/toml
    ${CMAKE_SOURCE_DIR}/src/layout
    ${WAYLAND_SERVER_INCLUDE_DIRS}
    ${WLROOTS_INCLUDE_DIRS}
    ${XKBCOMMON_INCLUDE_DIRS}
    ${LIBINPUT_INCLUDE_DIRS}
    ${PIPEWIRE_INCLUDE_DIRS}
    ${SDBUS_INCLUDE_DIRS}
)

# Compile definitions
target_compile_definitions(zurin PRIVATE
    WLR_USE_UNSTABLE
    _POSIX_C_SOURCE=200809L
    VERSION="${PROJECT_VERSION}"
)

if(DEBUG_MODE)
    target_compile_definitions(zurin PRIVATE DEBUG)
    target_compile_options(zurin PRIVATE -O0 -g)
else()
    target_compile_options(zurin PRIVATE -O2)
endif()

if(ENABLE_XWAYLAND)
    pkg_check_modules(XCB REQUIRED xcb xcb-icccm xcb-shape)
    target_compile_definitions(zurin PRIVATE XWAYLAND)
    target_include_directories(zurin PRIVATE ${XCB_INCLUDE_DIRS})
    target_link_libraries(zurin PRIVATE ${XCB_LIBRARIES})
endif()

# Compiler warnings
target_compile_options(zurin PRIVATE
    -Wall
    -Wextra
    -Wno-unused-parameter
)

# Link libraries
target_link_libraries(zurin PRIVATE
    ${WAYLAND_SERVER_LIBRARIES}
    ${WLROOTS_LIBRARIES}
    ${PIXMAN_LIBRARIES}
    ${XKBCOMMON_LIBRARIES}
    ${LIBINPUT_LIBRARIES}
    ${PIPEWIRE_LIBRARIES}
    ${SDBUS_LIBRARIES}
    m
)

# Link directories
target_link_directories(zurin PRIVATE
    ${WAYLAND_SERVER_LIBRARY_DIRS}
    ${WLROOTS_LIBRARY_DIRS}
    ${XKBCOMMON_LIBRARY_DIRS}
    ${LIBINPUT_LIBRARY_DIRS}
)

# Install
install(TARGETS zurin RUNTIME DESTINATION bin)

# Build zbus IPC client
if(BUILD_ZBUS)
    add_executable(zbus src/clients/zbus.c)
    target_compile_options(zbus PRIVATE -Wall -Wextra)
    install(TARGETS zbus RUNTIME DESTINATION bin)
endif()

# Build zbg wallpaper client
pkg_check_modules(WAYLAND_CLIENT REQUIRED wayland-client)

# Generate client-side protocol code for zbg
set(ZBG_PROTOCOL_DIR ${CMAKE_BINARY_DIR}/protocols)
file(MAKE_DIRECTORY ${ZBG_PROTOCOL_DIR})

add_custom_command(
    OUTPUT ${ZBG_PROTOCOL_DIR}/wlr-layer-shell-unstable-v1-protocol.c
    COMMAND ${WAYLAND_SCANNER} private-code
        ${CMAKE_SOURCE_DIR}/protocols/wlr-layer-shell-unstable-v1.xml
        ${ZBG_PROTOCOL_DIR}/wlr-layer-shell-unstable-v1-protocol.c
    DEPENDS ${CMAKE_SOURCE_DIR}/protocols/wlr-layer-shell-unstable-v1.xml
)

add_custom_command(
    OUTPUT ${ZBG_PROTOCOL_DIR}/wlr-layer-shell-unstable-v1-protocol.h
    COMMAND ${WAYLAND_SCANNER} client-header
        ${CMAKE_SOURCE_DIR}/protocols/wlr-layer-shell-unstable-v1.xml
        ${ZBG_PROTOCOL_DIR}/wlr-layer-shell-unstable-v1-protocol.h
    DEPENDS ${CMAKE_SOURCE_DIR}/protocols/wlr-layer-shell-unstable-v1.xml
)

add_custom_command(
    OUTPUT ${ZBG_PROTOCOL_DIR}/xdg-shell-protocol.c
    COMMAND ${WAYLAND_SCANNER} private-code
        ${WAYLAND_PROTOCOLS_DIR}/stable/xdg-shell/xdg-shell.xml
        ${ZBG_PROTOCOL_DIR}/xdg-shell-protocol.c
    DEPENDS ${WAYLAND_PROTOCOLS_DIR}/stable/xdg-shell/xdg-shell.xml
)

add_custom_command(
    OUTPUT ${ZBG_PROTOCOL_DIR}/xdg-shell-protocol.h
    COMMAND ${WAYLAND_SCANNER} client-header
        ${WAYLAND_PROTOCOLS_DIR}/stable/xdg-shell/xdg-shell.xml
        ${ZBG_PROTOCOL_DIR}/xdg-shell-protocol.h
    DEPENDS ${WAYLAND_PROTOCOLS_DIR}/stable/xdg-shell/xdg-shell.xml
)

# Create a target for zbg protocol headers
add_custom_target(zbg_protocols DEPENDS
    ${ZBG_PROTOCOL_DIR}/wlr-layer-shell-unstable-v1-protocol.h
    ${ZBG_PROTOCOL_DIR}/wlr-layer-shell-unstable-v1-protocol.c
    ${ZBG_PROTOCOL_DIR}/xdg-shell-protocol.h
    ${ZBG_PROTOCOL_DIR}/xdg-shell-protocol.c
)

add_executable(zbg
    src/clients/zbg.c
    ${ZBG_PROTOCOL_DIR}/wlr-layer-shell-unstable-v1-protocol.c
    ${ZBG_PROTOCOL_DIR}/xdg-shell-protocol.c
)

add_dependencies(zbg zbg_protocols)

target_include_directories(zbg PRIVATE
    ${ZBG_PROTOCOL_DIR}
    ${WAYLAND_CLIENT_INCLUDE_DIRS}
    ${CMAKE_SOURCE_DIR}/include
)

target_link_libraries(zbg PRIVATE
    ${WAYLAND_CLIENT_LIBRARIES}
    rt
    m
)

target_compile_definitions(zbg PRIVATE _POSIX_C_SOURCE=200809L)
target_compile_options(zbg PRIVATE -Wall -Wextra)

install(TARGETS zbg RUNTIME DESTINATION bin)

# Install portal configuration
install(FILES extra/zurin.portal DESTINATION share/xdg-desktop-portal/portals)
install(FILES extra/zurin-portals.conf DESTINATION share/xdg-desktop-portal)

# Tests: headless config validation (no display or wlroots backend needed).
option(ZURIN_BUILD_TESTS "Build the zurin test suite" ON)
if(ZURIN_BUILD_TESTS)
    enable_testing()
    add_test(NAME config_validate
             COMMAND zurin -t -c ${CMAKE_SOURCE_DIR}/tests/config-validate.toml)
endif()

# Summary
message(STATUS "")
message(STATUS "Zurin ${PROJECT_VERSION}")
message(STATUS "  XWayland: ${ENABLE_XWAYLAND}")
message(STATUS "  Debug: ${DEBUG_MODE}")
message(STATUS "  Zbus: ${BUILD_ZBUS}")
message(STATUS "")
