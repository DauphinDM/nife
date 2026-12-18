cmake_minimum_required(VERSION 3.20)
project(nife LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(nife_core STATIC
    src/frontend/lexer.cpp
    src/frontend/parser.cpp
    src/frontend/sema.cpp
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

add_executable(nifec src/main.cpp)
target_link_libraries(nifec PRIVATE nife_core)
install(TARGETS nifec RUNTIME DESTINATION bin)
install(DIRECTORY lib/ DESTINATION share/nife/lib FILES_MATCHING PATTERN "*.nife")

if(MSVC)
    target_compile_options(nife_core PRIVATE /W4 /permissive- /utf-8)
    target_compile_options(nifec PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(nife_core PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(nifec PRIVATE -Wall -Wextra -Wpedantic)
endif()

function(nife_example name)
    set(sources examples/${name}.nife ${ARGN})
    list(TRANSFORM sources PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/")
    foreach(target IN ITEMS linux-x64 windows-x64)
        set(dir "${CMAKE_CURRENT_BINARY_DIR}/examples/${target}")
        set(output "${dir}/${name}")
        if(target STREQUAL "windows-x64")
            string(APPEND output ".exe")
        endif()
        add_custom_command(OUTPUT "${output}"
            COMMAND ${CMAKE_COMMAND} -E make_directory "${dir}"
            COMMAND nifec --target ${target} -o "${output}" ${sources}
            DEPENDS nifec ${sources}
            VERBATIM)
        list(APPEND outputs "${output}")
    endforeach()
    add_custom_target(example_${name} DEPENDS ${outputs})
    add_dependencies(examples example_${name})
endfunction()

add_custom_target(examples)
nife_example(wc)
nife_example(landscape lib/Graphics.nife)
nife_example(bmp lib/Graphics.nife)
nife_example(preview lib/Graphics.nife lib/Window.nife)
nife_example(crystal lib/Graphics.nife lib/Window.nife lib/OpenGL.nife)
nife_example(vulkan_scene lib/Vulkan.nife lib/Window.nife lib/Graphics.nife)

include(CTest)
option(NIFE_TEST_OPENGL "Exercise the OpenGL example with a headless graphics driver" OFF)
option(NIFE_TEST_VULKAN "Exercise the Vulkan example on an available Vulkan device" OFF)
if(BUILD_TESTING)
    foreach(test IN ITEMS binary_tests elf_imports pe_imports)
        add_executable(nife_${test} tests/unit/${test}.cpp)
        target_link_libraries(nife_${test} PRIVATE nife_core)
        if(MSVC)
            target_compile_options(nife_${test} PRIVATE /W4 /permissive- /utf-8)
        else()
            target_compile_options(nife_${test} PRIVATE -Wall -Wextra -Wpedantic)
        endif()
    endforeach()
    add_test(NAME binary_emitters COMMAND nife_binary_tests)
    add_test(NAME elf_imports COMMAND nife_elf_imports)
    add_test(NAME pe_imports COMMAND nife_pe_imports)

    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_Interpreter_FOUND)
        add_test(NAME integration
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tests/run_tests.py --nifec $<TARGET_FILE:nifec>)
        add_test(NAME applications
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tests/applications.py --nifec $<TARGET_FILE:nifec>)
        add_test(NAME window
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tests/window.py --nifec $<TARGET_FILE:nifec>)
        set_tests_properties(integration applications window PROPERTIES TIMEOUT 300 RESOURCE_LOCK wine)
        set_tests_properties(window PROPERTIES SKIP_RETURN_CODE 77)
        if(NIFE_TEST_OPENGL)
            add_test(NAME opengl
                COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tests/window.py --opengl --nifec $<TARGET_FILE:nifec>)
            set_tests_properties(opengl PROPERTIES TIMEOUT 300 RESOURCE_LOCK wine SKIP_RETURN_CODE 77)
        endif()
        if(NIFE_TEST_VULKAN)
            add_test(NAME vulkan
                COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tests/vulkan.py --nifec $<TARGET_FILE:nifec>)
            set_tests_properties(vulkan PROPERTIES TIMEOUT 300 RESOURCE_LOCK wine SKIP_RETURN_CODE 77)
        endif()
    endif()
endif()
