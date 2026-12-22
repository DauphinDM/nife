# Nife.WebFrame native helper build fragment (phase 1).
#
# Included by the root CMakeLists.txt once WP5 wires it in:
#   include(cmake/WebFrame.cmake)
#
# Defines:
#   nifeweb_pack  static C++20 library (NWPK v1 codec, no GTK dependency)
#   nifeweb       shared helper: libnifeweb.so (Linux WebKitGTK 4.1 + GTK 3)
#                 or nifeweb.dll (Windows WebView2)
#
# Build-tree artifacts are staged next to nifec under:
#   <nifec-dir>/share/nife/native/linux-x64/libnifeweb.so
#   <nifec-dir>/share/nife/native/windows-x64/nifeweb.dll
#
# Install rules (compiler component) are owned by root CMake integration.

include_guard(GLOBAL)

option(NIFE_WEBFRAME_REQUIRE_WEBKITGTK
    "Require WebKitGTK 4.1 and GTK 3 for libnifeweb (fail instead of building the unsupported stub)"
    OFF)

get_filename_component(NIFE_WEBFRAME_SOURCE_DIR
    "${CMAKE_CURRENT_LIST_DIR}/../native/webframe" ABSOLUTE)

if(MSVC)
    set(_nife_webframe_warning_flags /W4 /permissive- /utf-8)
else()
    set(_nife_webframe_warning_flags -Wall -Wextra -Wpedantic)
endif()

# Shared read-only asset pack codec. WP4's nifeweb-pack executable and the
# Linux helper link this target; it has no GTK/WebKit dependency.
add_library(nifeweb_pack STATIC
    "${NIFE_WEBFRAME_SOURCE_DIR}/nifeweb_pack.cpp"
)
target_include_directories(nifeweb_pack PUBLIC "${NIFE_WEBFRAME_SOURCE_DIR}")
target_compile_features(nifeweb_pack PUBLIC cxx_std_20)
target_compile_options(nifeweb_pack PRIVATE ${_nife_webframe_warning_flags})
set_target_properties(nifeweb_pack PROPERTIES
    CXX_EXTENSIONS OFF
    POSITION_INDEPENDENT_CODE ON
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN YES
)

set(NIFE_WEBFRAME_USE_WEBKITGTK OFF)
if(WIN32 OR CMAKE_SYSTEM_NAME STREQUAL "Windows")
    include("${NIFE_WEBFRAME_SOURCE_DIR}/windows/backend.cmake")
else()
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        pkg_check_modules(NIFEWEB_WEBKITGTK QUIET IMPORTED_TARGET
            webkit2gtk-4.1 gtk+-3.0)
    endif()
    if(TARGET PkgConfig::NIFEWEB_WEBKITGTK)
        set(NIFE_WEBFRAME_USE_WEBKITGTK ON)
        message(STATUS "WebFrame: building Linux WebKitGTK 4.1 + GTK 3 backend")
    else()
        if(NIFE_WEBFRAME_REQUIRE_WEBKITGTK)
            message(FATAL_ERROR
                "NIFE_WEBFRAME_REQUIRE_WEBKITGTK=ON but pkg-config could not find "
                "webkit2gtk-4.1 and gtk+-3.0; install WebKitGTK 4.1 and GTK 3 "
                "development packages or configure without NIFE_WEBFRAME_REQUIRE_WEBKITGTK")
        endif()
        message(STATUS "WebFrame: webkit2gtk-4.1/gtk+-3.0 not found -> building unsupported libnifeweb.so stub")
    endif()
endif()

if(NIFE_WEBFRAME_USE_WEBKITGTK)
    add_library(nifeweb SHARED
        "${NIFE_WEBFRAME_SOURCE_DIR}/linux/nifeweb_linux.cpp"
    )
    target_compile_features(nifeweb PRIVATE cxx_std_20)
    target_compile_options(nifeweb PRIVATE ${_nife_webframe_warning_flags})
    target_link_libraries(nifeweb PRIVATE
        nifeweb_pack
        PkgConfig::NIFEWEB_WEBKITGTK
    )
    if(CMAKE_CXX_COMPILER_ID MATCHES "^(GNU|Clang)$")
        target_link_options(nifeweb PRIVATE
            "-Wl,--version-script=${NIFE_WEBFRAME_SOURCE_DIR}/nifeweb.map"
            "-Wl,--exclude-libs,ALL"
        )
    endif()
elseif(WIN32)
    add_library(nifeweb SHARED)
    target_compile_features(nifeweb PRIVATE cxx_std_20)
    target_compile_definitions(nifeweb PRIVATE NIFEWEB_BUILDING_LIBRARY=1)
    target_link_libraries(nifeweb PRIVATE nifeweb_pack)
    nife_webview2(nifeweb)
    get_target_property(_webview2_files nifeweb NIFE_WEBVIEW2_FILES)
    install(FILES ${_webview2_files} DESTINATION share/nife/native/windows-x64 COMPONENT compiler)
    if(MINGW)
        target_link_options(nifeweb PRIVATE -static -Wl,--exclude-all-symbols -Wl,-s)
    endif()
else()
    add_library(nifeweb SHARED
        "${NIFE_WEBFRAME_SOURCE_DIR}/windows/nifeweb_windows_stub.cpp"
    )
    target_compile_features(nifeweb PRIVATE cxx_std_20)
    target_compile_options(nifeweb PRIVATE ${_nife_webframe_warning_flags})
    target_compile_definitions(nifeweb PRIVATE NIFEWEB_BUILDING_LIBRARY=1)
    if(CMAKE_CXX_COMPILER_ID MATCHES "^(GNU|Clang)$")
        target_link_options(nifeweb PRIVATE
            "-Wl,--version-script=${NIFE_WEBFRAME_SOURCE_DIR}/nifeweb.map"
            "-Wl,--exclude-libs,ALL"
        )
    endif()
endif()

target_include_directories(nifeweb PRIVATE "${NIFE_WEBFRAME_SOURCE_DIR}")
set_target_properties(nifeweb PROPERTIES
    OUTPUT_NAME nifeweb
    CXX_EXTENSIONS OFF
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN YES
)
if(WIN32 OR CMAKE_SYSTEM_NAME STREQUAL "Windows")
    set_target_properties(nifeweb PROPERTIES PREFIX "")
    set(NIFE_WEBFRAME_TARGET "windows-x64")
    set(NIFE_WEBFRAME_STAGED_HELPER_NAME "nifeweb.dll")
else()
    set(NIFE_WEBFRAME_TARGET "linux-x64")
    set(NIFE_WEBFRAME_STAGED_HELPER_NAME "libnifeweb.so")
endif()

# Stage build-tree copy next to nifec's share/nife/lib layout so tests and
# nifec discovery can find the helper without installing. Use nifec's target
# directory so multi-config generators stage beside <config>/nifec.
set(NIFE_WEBFRAME_STAGE_DIR
    "$<TARGET_FILE_DIR:nifec>/share/nife/native/${NIFE_WEBFRAME_TARGET}")
set(NIFE_WEBFRAME_STAGED_HELPER
    "${NIFE_WEBFRAME_STAGE_DIR}/${NIFE_WEBFRAME_STAGED_HELPER_NAME}")
if(WIN32)
    add_custom_command(TARGET nifeweb POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "${NIFE_WEBFRAME_STAGE_DIR}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${_webview2_files} "${NIFE_WEBFRAME_STAGE_DIR}"
        VERBATIM)
endif()
add_custom_command(TARGET nifeweb POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "${NIFE_WEBFRAME_STAGE_DIR}"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE:nifeweb>" "${NIFE_WEBFRAME_STAGED_HELPER}"
    COMMENT "Staging WebFrame helper to share/nife/native/${NIFE_WEBFRAME_TARGET}"
    VERBATIM
)
