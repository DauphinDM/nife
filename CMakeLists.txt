cmake_minimum_required(VERSION 3.20)
file(STRINGS "${CMAKE_CURRENT_LIST_DIR}/VERSION" NIFE_BASE_VERSION LIMIT_COUNT 1)
if(NOT NIFE_BASE_VERSION MATCHES "^[0-9]+\\.[0-9]+\\.[0-9]+$")
    message(FATAL_ERROR "VERSION must contain a semantic version such as 0.5.0")
endif()
set(NIFE_BUILD_VERSION "" CACHE STRING
    "Build/display version override: root VERSION or <base>-nightly.<YYYYMMDD>")
if(NIFE_BUILD_VERSION STREQUAL "")
    if(DEFINED ENV{NIFE_BUILD_VERSION} AND NOT "$ENV{NIFE_BUILD_VERSION}" STREQUAL "")
        set(NIFE_BUILD_VERSION "$ENV{NIFE_BUILD_VERSION}")
    else()
        set(NIFE_BUILD_VERSION "${NIFE_BASE_VERSION}")
    endif()
endif()
function(_nife_decimal out value)
    string(REGEX REPLACE "^0+" "" _nife_stripped "${value}")
    if(_nife_stripped STREQUAL "")
        set(_nife_stripped "0")
    endif()
    set(${out} "${_nife_stripped}" PARENT_SCOPE)
endfunction()
if(NOT NIFE_BUILD_VERSION STREQUAL NIFE_BASE_VERSION)
    string(FIND "${NIFE_BUILD_VERSION}" "${NIFE_BASE_VERSION}-nightly." _nife_build_version_prefix)
    string(LENGTH "${NIFE_BUILD_VERSION}" _nife_build_version_length)
    string(LENGTH "${NIFE_BASE_VERSION}-nightly." _nife_nightly_prefix_length)
    math(EXPR _nife_nightly_length "${_nife_nightly_prefix_length} + 8")
    if(NOT _nife_build_version_prefix EQUAL 0
       OR NOT _nife_build_version_length EQUAL _nife_nightly_length
       OR NOT NIFE_BUILD_VERSION MATCHES "^[0-9]+\\.[0-9]+\\.[0-9]+-nightly\\.[0-9]+$")
        message(FATAL_ERROR
            "NIFE_BUILD_VERSION must be ${NIFE_BASE_VERSION} or "
            "${NIFE_BASE_VERSION}-nightly.YYYYMMDD, got '${NIFE_BUILD_VERSION}'")
    endif()
    string(SUBSTRING "${NIFE_BUILD_VERSION}" ${_nife_nightly_prefix_length} 8 _nife_nightly_date)
    string(SUBSTRING "${_nife_nightly_date}" 0 4 _nife_year_text)
    string(SUBSTRING "${_nife_nightly_date}" 4 2 _nife_month_text)
    string(SUBSTRING "${_nife_nightly_date}" 6 2 _nife_day_text)
    _nife_decimal(_nife_year "${_nife_year_text}")
    _nife_decimal(_nife_month "${_nife_month_text}")
    _nife_decimal(_nife_day "${_nife_day_text}")
    if(_nife_year LESS 1 OR _nife_month LESS 1 OR _nife_month GREATER 12 OR _nife_day LESS 1)
        message(FATAL_ERROR
            "NIFE_BUILD_VERSION nightly date must be a valid calendar date "
            "YYYYMMDD, got '${NIFE_BUILD_VERSION}'")
    endif()
    if(_nife_month EQUAL 2)
        math(EXPR _nife_mod4 "${_nife_year} % 4")
        math(EXPR _nife_mod100 "${_nife_year} % 100")
        math(EXPR _nife_mod400 "${_nife_year} % 400")
        set(_nife_leap FALSE)
        if(_nife_mod4 EQUAL 0)
            if(NOT _nife_mod100 EQUAL 0)
                set(_nife_leap TRUE)
            elseif(_nife_mod400 EQUAL 0)
                set(_nife_leap TRUE)
            endif()
        endif()
        if(_nife_leap)
            set(_nife_max_day 29)
        else()
            set(_nife_max_day 28)
        endif()
    elseif(_nife_month EQUAL 4 OR _nife_month EQUAL 6
           OR _nife_month EQUAL 9 OR _nife_month EQUAL 11)
        set(_nife_max_day 30)
    else()
        set(_nife_max_day 31)
    endif()
    if(_nife_day GREATER _nife_max_day)
        message(FATAL_ERROR
            "NIFE_BUILD_VERSION nightly date must be a valid calendar date "
            "YYYYMMDD, got '${NIFE_BUILD_VERSION}'")
    endif()
endif()
set(NIFE_VERSION "${NIFE_BUILD_VERSION}")
project(nife VERSION ${NIFE_BASE_VERSION} LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(nife_core STATIC
    src/frontend/lexer.cpp
    src/frontend/parser.cpp
    src/frontend/generics.cpp
    src/frontend/const_eval.cpp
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
target_compile_definitions(nife_core PRIVATE
    NIFE_VERSION="${NIFE_VERSION}"
    NIFE_BASE_VERSION="${NIFE_BASE_VERSION}")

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
include(cmake/Neat.cmake)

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
install(FILES tools/webframe_bridge/generate.py tools/webframe_bridge/client.js
    tools/webframe_bridge/README.md DESTINATION share/nife/webframe/bridge COMPONENT compiler)
install(FILES packaging/webframe/build_bundle.py packaging/webframe/README.md
    DESTINATION share/nife/webframe/bundle COMPONENT compiler)
set(NIFE_NEAT_FILES neat.py runtime.js base.css README.md)
foreach(neat_file IN LISTS NIFE_NEAT_FILES)
    file(GENERATE OUTPUT "$<TARGET_FILE_DIR:nifec>/share/nife/neat/${neat_file}"
        INPUT "${CMAKE_CURRENT_SOURCE_DIR}/tools/neat/${neat_file}")
endforeach()
install(FILES tools/neat/neat.py tools/neat/runtime.js tools/neat/base.css tools/neat/README.md
    DESTINATION share/nife/neat COMPONENT compiler)
install(TARGETS nifeweb
    RUNTIME DESTINATION share/nife/native/${NIFE_WEBFRAME_TARGET} COMPONENT compiler
    LIBRARY DESTINATION share/nife/native/${NIFE_WEBFRAME_TARGET} COMPONENT compiler
)

if(NOT WIN32 AND NOT CMAKE_SYSTEM_NAME STREQUAL "Windows")
    if(DEFINED NIFE_WEBFRAME_WINDOWS_STUB AND NOT DEFINED NIFE_WEBFRAME_WINDOWS)
        set(NIFE_WEBFRAME_WINDOWS "${NIFE_WEBFRAME_WINDOWS_STUB}" CACHE STRING "Cross-build WebView2")
    endif()
    set(NIFE_WEBFRAME_WINDOWS "auto" CACHE STRING "Cross-build WebView2: auto, required/on, or off")
    string(TOLOWER "${NIFE_WEBFRAME_WINDOWS}" _windows_mode)
    if(NOT _windows_mode MATCHES "^(auto|required|on|true|1|off|false|0)$")
        message(FATAL_ERROR "NIFE_WEBFRAME_WINDOWS must be auto, required/on, or off")
    endif()
    if(NOT _windows_mode MATCHES "^(off|false|0)$")
        find_program(NIFE_WEBFRAME_MINGW_CXX
            NAMES x86_64-w64-mingw32-g++ x86_64-w64-mingw32-c++)
        if(NIFE_WEBFRAME_MINGW_CXX)
            set(_cross_dir "${CMAKE_CURRENT_BINARY_DIR}/webview2-cross")
            set(_cross_stage "$<TARGET_FILE_DIR:nifec>/share/nife/native/windows-x64")
            if(NIFE_WEBVIEW2_NUPKG)
                set(_sdk_arg "-DNIFE_WEBVIEW2_NUPKG=${NIFE_WEBVIEW2_NUPKG}")
            endif()
            add_custom_target(nifeweb_windows ALL
                COMMAND "${CMAKE_COMMAND}" -E env
                    "CFLAGS=" "CXXFLAGS=" "CPPFLAGS=" "LDFLAGS="
                    "${CMAKE_COMMAND}" -S "${CMAKE_SOURCE_DIR}" -B "${_cross_dir}"
                    -DCMAKE_SYSTEM_NAME=Windows -DCMAKE_BUILD_TYPE=Release
                    "-DCMAKE_CXX_COMPILER=${NIFE_WEBFRAME_MINGW_CXX}"
                    -DBUILD_TESTING=OFF ${_sdk_arg}
                COMMAND "${CMAKE_COMMAND}" --build "${_cross_dir}" --target nifeweb neatui
                COMMAND "${CMAKE_COMMAND}" -E make_directory "${_cross_stage}"
                COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                    "${_cross_dir}/nifeweb.dll" "${_cross_dir}/neatui.dll"
                    "${_cross_dir}/WebView2Loader.dll" "${_cross_dir}/WebView2-LICENSE.txt" "${_cross_stage}"
                VERBATIM
            )
        elseif(NOT _windows_mode STREQUAL "auto")
            message(FATAL_ERROR "WebFrame cross-build requires MinGW-w64")
        else()
            message(STATUS "WebFrame: MinGW-w64 not found; skipping Windows cross-build")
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
    foreach(test IN ITEMS binary_tests elf_imports pe_imports shared_tests struct_layout_tests struct_abi_tests method_tests enum_match_tests payload_enum_tests pattern_match_tests ownership_tests view_tests generics_tests match_guard_tests error_try_tests enum_method_tests interface_tests generic_method_tests array_tests owned_field_tests container_tests const_eval_tests imports_tests delegate_tests operator_tests closure_tests)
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
    add_test(NAME owned_field_unit COMMAND nife_owned_field_tests)
    add_test(NAME container_unit COMMAND nife_container_tests)
    add_test(NAME const_eval_unit COMMAND nife_const_eval_tests)
    add_test(NAME imports_unit COMMAND nife_imports_tests)
    add_test(NAME delegate_unit COMMAND nife_delegate_tests)
    add_test(NAME operator_unit COMMAND nife_operator_tests)
    add_test(NAME closure_unit COMMAND nife_closure_tests)

    if(TARGET neatui AND TARGET PkgConfig::NIFE_NEAT_GTK)
        add_executable(nife_neat_native_tests tests/neat_native.cpp)
        target_compile_features(nife_neat_native_tests PRIVATE cxx_std_20)
        target_include_directories(nife_neat_native_tests PRIVATE native/neat)
        target_link_libraries(nife_neat_native_tests PRIVATE neatui PkgConfig::NIFE_NEAT_GTK)
        add_test(NAME neat_native COMMAND nife_neat_native_tests "${CMAKE_CURRENT_BINARY_DIR}")
        set_tests_properties(neat_native PROPERTIES TIMEOUT 60 SKIP_RETURN_CODE 77)
    endif()

    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_Interpreter_FOUND)
        add_test(NAME integration
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_tests.py
                    --nifec $<TARGET_FILE:nifec>
                    --expected-version "${NIFE_VERSION}")
        add_test(NAME neat
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/neat.py
                    --nifec $<TARGET_FILE:nifec>
                    --nifeweb-pack $<TARGET_FILE:nifeweb-pack>)
        add_test(NAME applications
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/applications.py --nifec $<TARGET_FILE:nifec>)
        add_test(NAME library_driver
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/library_driver.py
                    --nifec $<TARGET_FILE:nifec> --build-dir "${CMAKE_CURRENT_BINARY_DIR}"
                    --cmake "${CMAKE_COMMAND}" --config "$<CONFIG>")
        add_test(NAME version_identity
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/version_identity.py
                    --nifec $<TARGET_FILE:nifec>
                    --nifeweb-pack $<TARGET_FILE:nifeweb-pack>
                    --expected-version "${NIFE_VERSION}"
                    --cmake "${CMAKE_COMMAND}")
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
            find_program(NIFE_NODE node)
            if(NIFE_NODE)
                add_test(NAME webframe_bridge
                    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/webframe_bridge.py
                        $<TARGET_FILE:nifec>)
            endif()
            if(TARGET nifeweb_windows)
                add_test(NAME webframe_bundle
                    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/webframe_bundle.py
                        --build-dir $<TARGET_FILE_DIR:nifec>)
            endif()
            add_test(NAME webframe_pack
                COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/webframe.py
                        --mode pack --nifec $<TARGET_FILE:nifec>
                        --nifeweb-pack $<TARGET_FILE:nifeweb-pack>
                        --build-dir "$<TARGET_FILE_DIR:nifec>"
                        --expected-version "${NIFE_VERSION}")
            add_test(NAME webframe_abi
                COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/webframe.py
                        --mode abi --nifec $<TARGET_FILE:nifec>
                        --nifeweb-pack $<TARGET_FILE:nifeweb-pack>
                        --build-dir "$<TARGET_FILE_DIR:nifec>"
                        --expected-version "${NIFE_VERSION}")
            add_test(NAME webframe
                COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/webframe.py
                        --mode runtime --nifec $<TARGET_FILE:nifec>
                        --nifeweb-pack $<TARGET_FILE:nifeweb-pack>
                        --build-dir "$<TARGET_FILE_DIR:nifec>"
                        --expected-version "${NIFE_VERSION}")
            add_test(NAME neat_runtime
                COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/neat_runtime.py
                        --nifec $<TARGET_FILE:nifec>
                        --nifeweb-pack $<TARGET_FILE:nifeweb-pack>
                        --build-dir "$<TARGET_FILE_DIR:nifec>")
            set_tests_properties(webframe_pack webframe_abi PROPERTIES TIMEOUT 300 RESOURCE_LOCK wine)
            set_tests_properties(webframe PROPERTIES TIMEOUT 300 RESOURCE_LOCK wine SKIP_RETURN_CODE 77)
            set_tests_properties(neat_runtime PROPERTIES TIMEOUT 180 SKIP_RETURN_CODE 77)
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
