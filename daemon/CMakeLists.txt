cmake_minimum_required(VERSION 3.22)
project(servicemoded LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_executable(servicemoded
    src/servicemoded.cpp
)
target_include_directories(servicemoded PRIVATE src)
target_compile_options(servicemoded PRIVATE -Wall -Wextra -Werror -O2 -fno-exceptions -fno-rtti -ffunction-sections -fdata-sections -fvisibility=hidden)
target_link_options(servicemoded PRIVATE -pie -Wl,--gc-sections -Wl,-z,max-page-size=16384)
