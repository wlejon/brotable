add_library(brotable_api STATIC
    api.cpp
    access.cpp
    native_table_query.cpp
    native_table_ext.cpp
    native_table_io.cpp
    native_table_kernel.cpp
    native_table_gpu_pack.cpp
    native_table_advanced.cpp
    native_table_stream_arrow.cpp
)

target_include_directories(brotable_api PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})

target_link_libraries(brotable_api PUBLIC
    brotable
    brokernel_api
    bronze_runtime_shared
)

target_compile_features(brotable_api PUBLIC cxx_std_20)
