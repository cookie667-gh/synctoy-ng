cmake_minimum_required(VERSION 3.25)

project(synctoy-ng
    VERSION 0.1.0
    LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_executable(synctoy-ng
    src/main.cpp
    src/directory_scanner.cpp
)

target_include_directories(synctoy-ng PRIVATE
    include
)
