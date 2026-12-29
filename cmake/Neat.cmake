# Nife.Neat native UI helper build fragment.
#
# Defines:
#   neatui  shared helper: libneatui.so (Linux GTK 3, optional WebKitGTK embeds)
#           or neatui.dll (Windows Win32, optional WebView2 embeds)
#
# Build-tree artifacts are staged next to nifec under:
#   <nifec-dir>/share/nife/native/linux-x64/libneatui.so
#   <nifec-dir>/share/nife/native/windows-x64/neatui.dll
#
# Install rules (compiler component) are owned here.

include_guard(GLOBAL)

get_filename_component(NIFE_NEAT_SOURCE_DIR
    "${CMAKE_CURRENT_LIST_DIR}/../native/neat" ABSOLUTE)

if(MSVC)
    set(_nife_neat_warning_flags /W4 /permissive- /utf-8)
else()
    set(_nife_neat_warning_flags -Wall -Wextra -Wpedantic)
endif()

set(NIFE_NEAT_USE_WEBVIEW2 OFF)
set(NIFE_NEAT_WEBVIEW2_FILES "")
if(WIN32 OR CMAKE_SYSTEM_NAME STREQUAL "Windows")
    add_library(neatui SHARED
        "${NIFE_NEAT_SOURCE_DIR}/neat_win32.cpp"
        "${NIFE_NEAT_SOURCE_DIR}/neat_doc.cpp"
    )
    target_compile_features(neatui PRIVATE cxx_std_20)
    target_compile_options(neatui PRIVATE ${_nife_neat_warning_flags})
    target_compile_definitions(neatui PRIVATE
        NEATUI_BUILDING_LIBRARY=1
        NIFE_NEAT_HAVE_WEBVIEW2=1
        UNICODE
        _UNICODE
        NOMINMAX
    )
    target_include_directories(neatui PRIVATE "${NIFE_NEAT_SOURCE_DIR}")
    target_link_libraries(neatui PRIVATE comctl32 gdi32 gdiplus)
    if(CMAKE_SIZEOF_VOID_P EQUAL 8 AND COMMAND nife_webview2_sdk)
        nife_webview2_sdk(neatui)
        set(NIFE_NEAT_USE_WEBVIEW2 ON)
        get_target_property(NIFE_NEAT_WEBVIEW2_FILES neatui NIFE_WEBVIEW2_FILES)
        if(NOT NIFE_NEAT_WEBVIEW2_FILES)
            set(NIFE_NEAT_WEBVIEW2_FILES "")
        endif()
    else()
        message(STATUS "Neat: WebView2 SDK unavailable -> embedded <webview> elements will be unavailable")
    endif()
    set_target_properties(neatui PROPERTIES
        OUTPUT_NAME neatui
        PREFIX ""
        CXX_EXTENSIONS OFF
        CXX_VISIBILITY_PRESET hidden
        VISIBILITY_INLINES_HIDDEN YES
    )
    set(NIFE_NEAT_TARGET "windows-x64")
    set(NIFE_NEAT_STAGED_HELPER_NAME "neatui.dll")
    set(NIFE_NEAT_STAGE_DIR "$<TARGET_FILE_DIR:nifec>/share/nife/native/windows-x64")
    if(MINGW AND CMAKE_STRIP)
        # MinGW leaves DWARF sections in DLLs; strip before staging so every app
        # and release that bundles neatui.dll stays small.
        add_custom_command(TARGET neatui POST_BUILD
            COMMAND "${CMAKE_STRIP}" --strip-unneeded "$<TARGET_FILE:neatui>"
            COMMENT "Stripping neatui.dll"
            VERBATIM
        )
    endif()
    add_custom_command(TARGET neatui POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "${NIFE_NEAT_STAGE_DIR}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_FILE:neatui>" ${NIFE_NEAT_WEBVIEW2_FILES} "${NIFE_NEAT_STAGE_DIR}"
        COMMENT "Staging Neat helper to share/nife/native/windows-x64"
        VERBATIM
    )
    install(TARGETS neatui
        RUNTIME DESTINATION share/nife/native/windows-x64 COMPONENT compiler)
else()
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        pkg_check_modules(NIFE_NEAT_GTK QUIET IMPORTED_TARGET gtk+-3.0)
    endif()
    if(TARGET PkgConfig::NIFE_NEAT_GTK)
        add_library(neatui SHARED
            "${NIFE_NEAT_SOURCE_DIR}/neat_gtk.cpp"
            "${NIFE_NEAT_SOURCE_DIR}/neat_doc.cpp"
        )
        target_compile_features(neatui PRIVATE cxx_std_20)
        target_compile_options(neatui PRIVATE ${_nife_neat_warning_flags})
        target_compile_definitions(neatui PRIVATE NEATUI_BUILDING_LIBRARY=1)
        target_include_directories(neatui PRIVATE "${NIFE_NEAT_SOURCE_DIR}")
        target_link_libraries(neatui PRIVATE PkgConfig::NIFE_NEAT_GTK)
        if(PkgConfig_FOUND)
            pkg_check_modules(NIFE_NEAT_WEBKIT QUIET IMPORTED_TARGET webkit2gtk-4.1)
        endif()
        if(TARGET PkgConfig::NIFE_NEAT_WEBKIT)
            target_link_libraries(neatui PRIVATE PkgConfig::NIFE_NEAT_WEBKIT)
            target_compile_definitions(neatui PRIVATE NIFE_NEAT_HAVE_WEBKIT=1)
            message(STATUS "Neat: building native GTK 3 helper with optional WebKitGTK embeds")
        else()
            target_compile_definitions(neatui PRIVATE NIFE_NEAT_HAVE_WEBKIT=0)
            message(STATUS "Neat: building native GTK 3 helper (embedded <webview> unavailable)")
        endif()
        if(CMAKE_CXX_COMPILER_ID MATCHES "^(GNU|Clang)$")
            target_link_options(neatui PRIVATE
                "-Wl,--version-script=${NIFE_NEAT_SOURCE_DIR}/neatui.map"
                "-Wl,--exclude-libs,ALL"
            )
        endif()
        set_target_properties(neatui PROPERTIES
            OUTPUT_NAME neatui
            CXX_EXTENSIONS OFF
            CXX_VISIBILITY_PRESET hidden
            VISIBILITY_INLINES_HIDDEN YES
        )
        set(NIFE_NEAT_TARGET "linux-x64")
        set(NIFE_NEAT_STAGED_HELPER_NAME "libneatui.so")
        set(NIFE_NEAT_STAGE_DIR "$<TARGET_FILE_DIR:nifec>/share/nife/native/linux-x64")
        add_custom_command(TARGET neatui POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory "${NIFE_NEAT_STAGE_DIR}"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "$<TARGET_FILE:neatui>" "${NIFE_NEAT_STAGE_DIR}/libneatui.so"
            COMMENT "Staging Neat helper to share/nife/native/linux-x64"
            VERBATIM
        )
    else()
        message(STATUS "Neat: gtk+-3.0 not found -> building unsupported libneatui.so stub")
        add_library(neatui SHARED "${NIFE_NEAT_SOURCE_DIR}/neat_stub.cpp")
        target_compile_features(neatui PRIVATE cxx_std_20)
        target_compile_options(neatui PRIVATE ${_nife_neat_warning_flags})
        target_compile_definitions(neatui PRIVATE NEATUI_BUILDING_LIBRARY=1)
        target_include_directories(neatui PRIVATE "${NIFE_NEAT_SOURCE_DIR}")
        if(CMAKE_CXX_COMPILER_ID MATCHES "^(GNU|Clang)$")
            target_link_options(neatui PRIVATE
                "-Wl,--version-script=${NIFE_NEAT_SOURCE_DIR}/neatui.map"
                "-Wl,--exclude-libs,ALL"
            )
        endif()
        set_target_properties(neatui PROPERTIES
            OUTPUT_NAME neatui
            CXX_EXTENSIONS OFF
            CXX_VISIBILITY_PRESET hidden
            VISIBILITY_INLINES_HIDDEN YES
        )
        set(NIFE_NEAT_TARGET "linux-x64")
        set(NIFE_NEAT_STAGED_HELPER_NAME "libneatui.so")
        set(NIFE_NEAT_STAGE_DIR "$<TARGET_FILE_DIR:nifec>/share/nife/native/linux-x64")
        add_custom_command(TARGET neatui POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory "${NIFE_NEAT_STAGE_DIR}"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "$<TARGET_FILE:neatui>" "${NIFE_NEAT_STAGE_DIR}/libneatui.so"
            COMMENT "Staging Neat helper to share/nife/native/linux-x64"
            VERBATIM
        )
    endif()
    install(TARGETS neatui
        RUNTIME DESTINATION share/nife/native/linux-x64 COMPONENT compiler
        LIBRARY DESTINATION share/nife/native/linux-x64 COMPONENT compiler)
endif()
