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
    src/binary/elf_emitter.cpp
    src/binary/pe_emitter.cpp
    src/driver/driver.cpp
)
target_include_directories(nife_core PUBLIC src)

add_executable(nifec src/main.cpp)
target_link_libraries(nifec PRIVATE nife_core)

if(MSVC)
    target_compile_options(nife_core PRIVATE /W4 /permissive- /utf-8)
    target_compile_options(nifec PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(nife_core PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(nifec PRIVATE -Wall -Wextra -Wpedantic)
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(nife_binary_tests tests/unit/binary_tests.cpp)
    target_link_libraries(nife_binary_tests PRIVATE nife_core)
    if(MSVC)
        target_compile_options(nife_binary_tests PRIVATE /W4 /permissive- /utf-8)
    else()
        target_compile_options(nife_binary_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME binary_emitters COMMAND nife_binary_tests)

    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_Interpreter_FOUND)
        add_test(NAME integration
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tests/run_tests.py --nifec $<TARGET_FILE:nifec>)
        set_tests_properties(integration PROPERTIES TIMEOUT 300)
    endif()
endif()
