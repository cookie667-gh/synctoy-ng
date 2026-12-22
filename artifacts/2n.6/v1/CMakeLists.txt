cmake_minimum_required(VERSION 3.25)
project(ntfs_lock_probe LANGUAGES CXX)

if(NOT WIN32 OR NOT CMAKE_CXX_COMPILER_ID STREQUAL "MSVC" OR CMAKE_CROSSCOMPILING OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "Use a native Windows MSVC x64 generator.")
endif()

add_executable(ntfs_lock_probe ntfs_lock_probe.cpp)
target_compile_features(ntfs_lock_probe PRIVATE cxx_std_20)
target_compile_definitions(ntfs_lock_probe PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
    UNICODE _UNICODE _WIN32_WINNT=0x0A00)
target_compile_options(ntfs_lock_probe PRIVATE /W4 /permissive- /utf-8)
target_link_libraries(ntfs_lock_probe PRIVATE KtmW32 Ole32 Advapi32)
