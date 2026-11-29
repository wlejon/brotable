cmake_minimum_required(VERSION 3.24)
project(brotable_cpp_example LANGUAGES CXX)

find_package(brotable CONFIG REQUIRED)

add_executable(cpp_query main.cpp)
target_link_libraries(cpp_query PRIVATE brotable::brotable)
target_compile_features(cpp_query PRIVATE cxx_std_20)
