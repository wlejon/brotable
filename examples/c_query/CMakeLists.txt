cmake_minimum_required(VERSION 3.24)
project(brotable_c_example LANGUAGES C)

find_package(brotable CONFIG REQUIRED)

add_executable(c_query main.c)
if(TARGET brotable::shared)
    target_link_libraries(c_query PRIVATE brotable::shared)
else()
    target_link_libraries(c_query PRIVATE brotable::brotable)
endif()
set_target_properties(c_query PROPERTIES
    C_STANDARD 11
    C_STANDARD_REQUIRED ON
    C_EXTENSIONS OFF
)
