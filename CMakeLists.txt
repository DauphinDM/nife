cmake_minimum_required(VERSION 3.20)
file(STRINGS "${CMAKE_CURRENT_LIST_DIR}/VERSION" NIFE_VERSION LIMIT_COUNT 1)
if(NOT NIFE_VERSION MATCHES "^[0-9]+\\.[0-9]+\\.[0-9]+$")
    message(FATAL_ERROR "VERSION must contain a semantic version such as 0.5.0")
endif()
project(nife VERSION ${NIFE_VERSION} LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(nife_core STATIC
    src/frontend/lexer.cpp
    src/frontend/parser.cpp
    src/frontend/generics.cpp
    src/frontend/sema.cpp
    src/frontend/ownership.cpp
    src/codegen/x64.cpp
    src/codegen/codegen.cpp
    src/codegen/float.cpp
    src/codegen/runtime_args.cpp
    src/codegen/runtime_io.cpp
    src/codegen/runtime_memory.cpp
    src/codegen/runtime_math.cpp
    src/binary/elf_emitter.cpp
    src/binary/pe_emitter.cpp
    src/driver/driver.cpp
)
target_include_directories(nife_core PUBLIC src)
target_compile_definitions(nife_core PRIVATE NIFE_VERSION="${NIFE_VERSION}")

add_executable(nifec src/main.cpp)
target_link_libraries(nifec PRIVATE nife_core)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_CXX_COMPILER_ID MATCHES "^(GNU|Clang)$")
    target_link_options(nifec PRIVATE -static-libstdc++ -static-libgcc)
endif()
install(TARGETS nifec RUNTIME DESTINATION bin COMPONENT compiler)
include(cmake/Libraries.cmake)
install(DIRECTORY examples/ DESTINATION share/nife/examples FILES_MATCHING PATTERN "*.nife")
install(DIRECTORY shaders/ DESTINATION share/nife/shaders FILES_MATCHING PATTERN "*.vert" PATTERN "*.frag")
install(FILES
    engine/gameplay.nife
    engine/Native.cs
    engine/NifeEngine.csproj
    engine/Plugin.cs
    engine/Program.cs
    engine/Renderer.cs
    engine/Simulation.cs
    engine/README.md
    DESTINATION share/nife/engine)
install(FILES README.md DESTINATION share/doc/nife)
install(FILES lib/README.md DESTINATION share/doc/nife/lib)
install(FILES examples/README.md DESTINATION share/doc/nife/examples)
install(FILES src/README.md DESTINATION share/doc/nife/src)
install(FILES tests/README.md DESTINATION share/doc/nife/tests)
install(FILES engine/README.md DESTINATION share/doc/nife/engine)
install(DIRECTORY plans/ DESTINATION share/doc/nife/plans FILES_MATCHING PATTERN "*.md")

if(MSVC)
    set(nife_warning_flags /W4 /permissive- /utf-8)
else()
    set(nife_warning_flags -Wall -Wextra -Wpedantic)
endif()
target_compile_options(nife_core PRIVATE ${nife_warning_flags})
target_compile_options(nifec PRIVATE ${nife_warning_flags})

include(cmake/WebFrame.cmake)
include(cmake/InstallationManager.cmake)

add_executable(nifeweb-pack
    tools/webframe/main.cpp
    tools/webframe/manifest.cpp
    tools/webframe/scaffold.cpp
)
target_include_directories(nifeweb-pack PRIVATE
    "${NIFE_WEBFRAME_SOURCE_DIR}"
    tools/webframe
)
target_link_libraries(nifeweb-pack PRIVATE nifeweb_pack)
target_compile_options(nifeweb-pack PRIVATE ${nife_warning_flags})
target_compile_definitions(nifeweb-pack PRIVATE NIFEWEB_PACK_VERSION="${NIFE_VERSION}")
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_CXX_COMPILER_ID MATCHES "^(GNU|Clang)$")
    target_link_options(nifeweb-pack PRIVATE -static-libstdc++ -static-libgcc)
endif()
install(TARGETS nifeweb-pack RUNTIME DESTINATION bin COMPONENT compiler)
install(TARGETS nifeweb
    RUNTIME DESTINATION share/nife/native/${NIFE_WEBFRAME_TARGET} COMPONENT compiler
    LIBRARY DESTINATION share/nife/native/${NIFE_WEBFRAME_TARGET} COMPONENT compiler
)

# Optional cross-target Windows unsupported helper stub for build-tree staging
# tests and cross-compiled scaffolds on non-Windows hosts. Values:
#   auto (default) build when MinGW-w64 is found, otherwise skip with status
#   required/on    fail configure when MinGW-w64 is missing
#   off            never build the cross stub
if(NOT WIN32 AND NOT CMAKE_SYSTEM_NAME STREQUAL "Windows")
    set(NIFE_WEBFRAME_WINDOWS_STUB "auto" CACHE STRING
        "Build the cross-target Windows nifeweb.dll stub: auto, required/on, or off")
    set(_nife_windows_stub_mode "${NIFE_WEBFRAME_WINDOWS_STUB}")
    string(TOLOWER "${_nife_windows_stub_mode}" _nife_windows_stub_mode)
    if(_nife_windows_stub_mode STREQUAL "required" OR _nife_windows_stub_mode STREQUAL "on" OR
       _nife_windows_stub_mode STREQUAL "true" OR _nife_windows_stub_mode STREQUAL "1")
        set(_nife_windows_stub_required ON)
    elseif(_nife_windows_stub_mode STREQUAL "auto")
        set(_nife_windows_stub_required OFF)
    elseif(_nife_windows_stub_mode STREQUAL "off" OR _nife_windows_stub_mode STREQUAL "false" OR
           _nife_windows_stub_mode STREQUAL "0")
        set(_nife_windows_stub_required OFF)
        set(_nife_windows_stub_disabled ON)
    else()
        message(FATAL_ERROR
            "NIFE_WEBFRAME_WINDOWS_STUB must be auto, required/on, or off (got '${NIFE_WEBFRAME_WINDOWS_STUB}')")
    endif()
    if(NOT _nife_windows_stub_disabled)
        find_program(NIFE_WEBFRAME_MINGW_CXX
            NAMES x86_64-w64-mingw32-g++ x86_64-w64-mingw32-c++)
        if(NIFE_WEBFRAME_MINGW_CXX)
            get_property(_nife_windows_stub_multi_config GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
            if(_nife_windows_stub_multi_config)
                set(_nife_windows_stub_build_dir
                    "${CMAKE_CURRENT_BINARY_DIR}/nifeweb-windows-stub/$<CONFIG>")
            else()
                set(_nife_windows_stub_build_dir
                    "${CMAKE_CURRENT_BINARY_DIR}/nifeweb-windows-stub")
            endif()
            set(_nife_windows_stub_build
                "${_nife_windows_stub_build_dir}/nifeweb.dll")
            set(_nife_windows_stub_stage_dir
                "$<TARGET_FILE_DIR:nifec>/share/nife/native/windows-x64")
            set(_nife_windows_stub_output
                "${_nife_windows_stub_stage_dir}/nifeweb.dll")
            add_custom_command(
                OUTPUT "${_nife_windows_stub_build}"
                COMMAND "${CMAKE_COMMAND}" -E make_directory
                    "${_nife_windows_stub_build_dir}"
                    "${_nife_windows_stub_stage_dir}"
                COMMAND "${NIFE_WEBFRAME_MINGW_CXX}"
                    -std=c++20 -O2 -shared
                    -DNIFEWEB_BUILDING_LIBRARY=1
                    -Wall -Wextra -Wpedantic
                    -static-libstdc++ -static-libgcc
                    -Wl,--exclude-all-symbols -Wl,-s
                    -I "${NIFE_WEBFRAME_SOURCE_DIR}"
                    "${NIFE_WEBFRAME_SOURCE_DIR}/windows/nifeweb_windows_stub.cpp"
                    -o "${_nife_windows_stub_build}"
                COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                    "${_nife_windows_stub_build}"
                    "${_nife_windows_stub_output}"
                DEPENDS
                    "${NIFE_WEBFRAME_SOURCE_DIR}/windows/nifeweb_windows_stub.cpp"
                    "${NIFE_WEBFRAME_SOURCE_DIR}/nifeweb.h"
                COMMENT "Building WebFrame Windows unsupported helper stub (MinGW)"
                VERBATIM
            )
            add_custom_target(nifeweb_windows_stub ALL DEPENDS "${_nife_windows_stub_build}")
            message(STATUS "WebFrame: staging cross-target Windows stub to share/nife/native/windows-x64/nifeweb.dll")
        elseif(_nife_windows_stub_required)
            message(FATAL_ERROR
                "NIFE_WEBFRAME_WINDOWS_STUB=${NIFE_WEBFRAME_WINDOWS_STUB} but no x86_64-w64-mingw32-g++/c++ was found")
        else()
            message(STATUS "WebFrame: MinGW-w64 not found; skipping cross-target Windows nifeweb.dll stub")
        endif()
    endif()
endif()

function(nife_example name)
    set(source "${CMAKE_CURRENT_SOURCE_DIR}/examples/${name}.nife")
    foreach(target IN ITEMS linux-x64 windows-x64)
        set(dir "${CMAKE_CURRENT_BINARY_DIR}/examples/${target}")
        set(output "${dir}/${name}")
        if(target STREQUAL "windows-x64")
            string(APPEND output ".exe")
        endif()
        add_custom_command(OUTPUT "${output}"
            COMMAND ${CMAKE_COMMAND} -E make_directory "${dir}"
            COMMAND nifec --target ${target} -o "${output}" "${source}"
            DEPENDS nifec "${source}" ${nife_library_sources}
            VERBATIM)
        list(APPEND outputs "${output}")
    endforeach()
    add_custom_target(example_${name} DEPENDS ${outputs})
    add_dependencies(examples example_${name})
endfunction()

add_custom_target(examples)
nife_example(wc)
nife_example(codec)
nife_example(stats)
nife_example(terrain)
nife_example(tone)
nife_example(generics)
nife_example(landscape)
nife_example(bmp)
nife_example(preview)
nife_example(crystal)
nife_example(vulkan_scene)

set(engine_linux_plugin "${CMAKE_CURRENT_BINARY_DIR}/engine/linux-x64/libgameplay.so")
set(engine_windows_plugin "${CMAKE_CURRENT_BINARY_DIR}/engine/windows-x64/gameplay.dll")
add_custom_command(OUTPUT "${engine_linux_plugin}" "${engine_windows_plugin}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/engine/linux-x64" "${CMAKE_CURRENT_BINARY_DIR}/engine/windows-x64"
    COMMAND nifec --target linux-x64 --shared -o "${engine_linux_plugin}" "${CMAKE_CURRENT_SOURCE_DIR}/engine/gameplay.nife"
    COMMAND nifec --target windows-x64 --shared -o "${engine_windows_plugin}" "${CMAKE_CURRENT_SOURCE_DIR}/engine/gameplay.nife"
    DEPENDS nifec "${CMAKE_CURRENT_SOURCE_DIR}/engine/gameplay.nife"
    VERBATIM)
add_custom_target(engine_plugin DEPENDS "${engine_linux_plugin}" "${engine_windows_plugin}")
add_dependencies(examples engine_plugin)

find_program(DOTNET_EXECUTABLE dotnet)
if(DOTNET_EXECUTABLE)
    set(engine_host_dir "${CMAKE_CURRENT_BINARY_DIR}/engine/host")
    add_custom_command(OUTPUT "${engine_host_dir}/NifeEngine.dll"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${engine_host_dir}"
        COMMAND "${DOTNET_EXECUTABLE}" publish "${CMAKE_CURRENT_SOURCE_DIR}/engine/NifeEngine.csproj"
                -c Release -o "${engine_host_dir}"
                --artifacts-path "${CMAKE_CURRENT_BINARY_DIR}/engine/artifacts"
                --nologo -v q
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/engine/NifeEngine.csproj"
                "${CMAKE_CURRENT_SOURCE_DIR}/engine/Program.cs"
                "${CMAKE_CURRENT_SOURCE_DIR}/engine/Plugin.cs"
                "${CMAKE_CURRENT_SOURCE_DIR}/engine/Simulation.cs"
                "${CMAKE_CURRENT_SOURCE_DIR}/engine/Native.cs"
                "${CMAKE_CURRENT_SOURCE_DIR}/engine/Renderer.cs"
        VERBATIM)
    add_custom_target(engine_host DEPENDS "${engine_host_dir}/NifeEngine.dll")
endif()

include(CTest)
option(NIFE_TEST_OPENGL "Exercise the OpenGL example with a headless graphics driver" OFF)
option(NIFE_TEST_VULKAN "Exercise the Vulkan example on an available Vulkan device" OFF)
if(BUILD_TESTING)
    foreach(test IN ITEMS binary_tests elf_imports pe_imports shared_tests struct_layout_tests struct_abi_tests method_tests enum_match_tests payload_enum_tests pattern_match_tests ownership_tests view_tests generics_tests match_guard_tests error_try_tests enum_method_tests interface_tests generic_method_tests array_tests)
        add_executable(nife_${test} tests/unit/${test}.cpp)
        target_link_libraries(nife_${test} PRIVATE nife_core)
        target_compile_options(nife_${test} PRIVATE ${nife_warning_flags})
    endforeach()
    add_test(NAME binary_emitters COMMAND nife_binary_tests)
    add_test(NAME elf_imports COMMAND nife_elf_imports)
    add_test(NAME pe_imports COMMAND nife_pe_imports)
    add_test(NAME shared_emitters COMMAND nife_shared_tests)
    add_test(NAME struct_layout COMMAND nife_struct_layout_tests)
    add_test(NAME struct_abi_unit COMMAND nife_struct_abi_tests)
    add_test(NAME method_unit COMMAND nife_method_tests)
    add_test(NAME enum_match_unit COMMAND nife_enum_match_tests)
    add_test(NAME payload_enum_unit COMMAND nife_payload_enum_tests)
    add_test(NAME pattern_match_unit COMMAND nife_pattern_match_tests)
    add_test(NAME ownership_unit COMMAND nife_ownership_tests)
    add_test(NAME view_unit COMMAND nife_view_tests)
    add_test(NAME generics_unit COMMAND nife_generics_tests)
    add_test(NAME match_guard_unit COMMAND nife_match_guard_tests)
    add_test(NAME error_try_unit COMMAND nife_error_try_tests)
    add_test(NAME enum_method_unit COMMAND nife_enum_method_tests)
    add_test(NAME interface_unit COMMAND nife_interface_tests)
    add_test(NAME generic_method_unit COMMAND nife_generic_method_tests)
    add_test(NAME array_unit COMMAND nife_array_tests)

    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_Interpreter_FOUND)
        add_test(NAME integration
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_tests.py --nifec $<TARGET_FILE:nifec>)
        add_test(NAME applications
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/applications.py --nifec $<TARGET_FILE:nifec>)
        add_test(NAME library_driver
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/library_driver.py
                    --nifec $<TARGET_FILE:nifec> --build-dir "${CMAKE_CURRENT_BINARY_DIR}"
                    --cmake "${CMAKE_COMMAND}" --config "$<CONFIG>")
        add_test(NAME libraries
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/libraries.py --nifec $<TARGET_FILE:nifec>)
        add_test(NAME window
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/window.py --nifec $<TARGET_FILE:nifec>)
        add_test(NAME engine
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/engine.py --nifec $<TARGET_FILE:nifec>)
        add_test(NAME struct_interop
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/struct_abi.py --nifec $<TARGET_FILE:nifec>)
        set_tests_properties(libraries window engine struct_interop PROPERTIES TIMEOUT 480 RESOURCE_LOCK wine)
        set_tests_properties(integration PROPERTIES TIMEOUT 600 RESOURCE_LOCK wine)
        set_tests_properties(applications PROPERTIES TIMEOUT 900 RESOURCE_LOCK wine)
        set_tests_properties(window engine struct_interop PROPERTIES SKIP_RETURN_CODE 77)
        if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_HOST_SYSTEM_NAME STREQUAL "Linux")
            add_test(NAME webframe_pack
                COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/webframe.py
                        --mode pack --nifec $<TARGET_FILE:nifec>
                        --nifeweb-pack $<TARGET_FILE:nifeweb-pack>
                        --build-dir "$<TARGET_FILE_DIR:nifec>")
            add_test(NAME webframe_abi
                COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/webframe.py
                        --mode abi --nifec $<TARGET_FILE:nifec>
                        --nifeweb-pack $<TARGET_FILE:nifeweb-pack>
                        --build-dir "$<TARGET_FILE_DIR:nifec>")
            add_test(NAME webframe
                COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/webframe.py
                        --mode runtime --nifec $<TARGET_FILE:nifec>
                        --nifeweb-pack $<TARGET_FILE:nifeweb-pack>
                        --build-dir "$<TARGET_FILE_DIR:nifec>")
            set_tests_properties(webframe_pack webframe_abi PROPERTIES TIMEOUT 300 RESOURCE_LOCK wine)
            set_tests_properties(webframe PROPERTIES TIMEOUT 300 RESOURCE_LOCK wine SKIP_RETURN_CODE 77)
        endif()
        if(NIFE_TEST_OPENGL)
            add_test(NAME opengl
                COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/window.py --opengl --nifec $<TARGET_FILE:nifec>)
            set_tests_properties(opengl PROPERTIES TIMEOUT 300 RESOURCE_LOCK wine SKIP_RETURN_CODE 77)
        endif()
        if(NIFE_TEST_VULKAN)
            add_test(NAME vulkan
                COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/vulkan.py --nifec $<TARGET_FILE:nifec>)
            set_tests_properties(vulkan PROPERTIES TIMEOUT 300 RESOURCE_LOCK wine SKIP_RETURN_CODE 77)
        endif()
    endif()
endif()
