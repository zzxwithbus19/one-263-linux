cmake_minimum_required(VERSION 3.25)
project(mc264 LANGUAGES C CXX)

include(CTest)
find_package(Threads REQUIRED)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# 所有原生可执行文件保持旧布局，C# 界面仍从仓库 build/ 查找核心。
set(MC264_OUTPUT_DIR "${CMAKE_SOURCE_DIR}/build")

if(WIN32)
    # Windows 使用内置 miniz，不要求用户单独安装 zlib。
    add_library(mc264-miniz STATIC
        include/third_party/miniz/miniz.c
        include/third_party/miniz/miniz_tinfl.c
    )
    target_include_directories(mc264-miniz PUBLIC include/third_party/miniz)
    target_compile_definitions(mc264-miniz PRIVATE
        MINIZ_NO_STDIO
        MINIZ_NO_ARCHIVE_APIS
        MINIZ_NO_DEFLATE_APIS
    )
    if(MSVC)
        target_compile_options(mc264-miniz PRIVATE /W3)
        target_compile_definitions(mc264-miniz PRIVATE _CRT_SECURE_NO_WARNINGS)
    endif()
    set(MC264_ZIP_BACKEND mc264-miniz)
else()
    find_package(ZLIB REQUIRED)
    set(MC264_ZIP_BACKEND ZLIB::ZLIB)
endif()

function(mc264_add_executable target source)
    add_executable(${target} ${source})
    target_include_directories(${target} PRIVATE "${CMAKE_SOURCE_DIR}/include")
    target_link_libraries(${target} PRIVATE ${MC264_ZIP_BACKEND} Threads::Threads)
    if(NOT WIN32)
        target_compile_definitions(${target} PRIVATE MC264_WITH_ZLIB)
    endif()
    if(MSVC)
        # CMake 尚未为 MSVC 注册 cxx_std_26；latest 提供本项目使用的 C++26 草案能力。
        target_compile_features(${target} PRIVATE cxx_std_23)
        target_compile_options(${target} PRIVATE /std:c++latest /W4 /EHsc /utf-8 /permissive- /Zc:__cplusplus)
        target_compile_definitions(${target} PRIVATE _CRT_SECURE_NO_WARNINGS)
    else()
        target_compile_options(${target} PRIVATE -std=c++2c -Wall -Wextra -Wpedantic)
    endif()
    set_target_properties(${target} PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${MC264_OUTPUT_DIR}"
        RUNTIME_OUTPUT_DIRECTORY_DEBUG "${MC264_OUTPUT_DIR}"
        RUNTIME_OUTPUT_DIRECTORY_RELEASE "${MC264_OUTPUT_DIR}"
        RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO "${MC264_OUTPUT_DIR}"
    )
endfunction()

mc264_add_executable(mc264-core src/mc264_core.cpp)

if(BUILD_TESTING)
    mc264_add_executable(core-test tests/core_test.cpp)
    mc264_add_executable(downloader-test tests/downloader_test.cpp)

    add_test(NAME core COMMAND $<TARGET_FILE:core-test>)
    set_tests_properties(core PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")

    if(WIN32)
        if(NOT PWSH_EXECUTABLE)
            find_program(PWSH_EXECUTABLE NAMES pwsh pwsh.exe)
        endif()
        if(NOT PWSH_EXECUTABLE)
            message(FATAL_ERROR "Windows 下载器测试需要 pwsh；请设置 PWSH_EXECUTABLE")
        endif()
        add_test(NAME downloader
            COMMAND "${PWSH_EXECUTABLE}" -NoProfile
                    -File "${CMAKE_SOURCE_DIR}/tests/downloader_test.ps1"
                    -Binary $<TARGET_FILE:downloader-test>
        )
    else()
        find_program(BASH_EXECUTABLE NAMES bash REQUIRED)
        add_test(NAME downloader COMMAND "${BASH_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tests/downloader_test.sh")
    endif()
    set_tests_properties(downloader PROPERTIES
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        TIMEOUT 180
    )
endif()
