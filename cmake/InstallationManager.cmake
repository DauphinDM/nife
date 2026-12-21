include_guard(GLOBAL)

get_filename_component(NIFE_INSTALLATION_MANAGER_SOURCE_DIR
    "${CMAKE_CURRENT_LIST_DIR}/../native/installer" ABSOLUTE)

if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    message(STATUS "InstallationManager: non-Linux target -> skipping nifeinstall helper")
    return()
endif()

find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
    pkg_check_modules(MANAGER QUIET IMPORTED_TARGET libcurl>=7.85 libarchive glib-2.0 json-c>=0.15)
endif()
if(NOT MANAGER_FOUND)
    message(STATUS "InstallationManager: missing libcurl, libarchive, GLib or json-c; skipping helper")
    return()
endif()
find_package(Threads REQUIRED)

add_library(nifeinstall SHARED
    "${NIFE_INSTALLATION_MANAGER_SOURCE_DIR}/nifeinstall.cpp"
)
target_include_directories(nifeinstall PRIVATE
    "${NIFE_INSTALLATION_MANAGER_SOURCE_DIR}")
target_compile_features(nifeinstall PRIVATE cxx_std_20)
target_compile_options(nifeinstall PRIVATE -Wall -Wextra -Wpedantic)
target_link_libraries(nifeinstall PRIVATE
    PkgConfig::MANAGER
    Threads::Threads
)
set_target_properties(nifeinstall PROPERTIES
    OUTPUT_NAME nifeinstall
    PREFIX "lib"
    CXX_EXTENSIONS OFF
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN YES
)
if(CMAKE_CXX_COMPILER_ID MATCHES "^(GNU|Clang)$")
    target_link_options(nifeinstall PRIVATE
        "-Wl,--version-script=${NIFE_INSTALLATION_MANAGER_SOURCE_DIR}/nifeinstall.map"
        "-Wl,--exclude-libs,ALL"
    )
endif()

set(NIFE_INSTALLATION_MANAGER_STAGE_DIR
    "$<TARGET_FILE_DIR:nifec>/share/nife/native/linux-x64")
set(NIFE_INSTALLATION_MANAGER_STAGED_HELPER
    "${NIFE_INSTALLATION_MANAGER_STAGE_DIR}/libnifeinstall.so")
add_custom_command(TARGET nifeinstall POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "${NIFE_INSTALLATION_MANAGER_STAGE_DIR}"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE:nifeinstall>" "${NIFE_INSTALLATION_MANAGER_STAGED_HELPER}"
    COMMENT "Staging Installation Manager helper to share/nife/native/linux-x64"
    VERBATIM
)

install(TARGETS nifeinstall
    LIBRARY DESTINATION share/nife/native/linux-x64 COMPONENT manager EXCLUDE_FROM_ALL
)
