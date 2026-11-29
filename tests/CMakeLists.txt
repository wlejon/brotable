if(BROTABLE_BUILD_TESTS)
    add_executable(brotable_test test_table.cpp)
    target_link_libraries(brotable_test PRIVATE brotable::brotable)
    add_test(NAME brotable_test COMMAND brotable_test)

    add_executable(brotable_advanced_test test_table_advanced.cpp)
    target_link_libraries(brotable_advanced_test PRIVATE brotable::brotable)
    add_test(NAME brotable_advanced_test COMMAND brotable_advanced_test)

    add_executable(brotable_production_test
        test_table_production.cpp
        test_table_production_ext.cpp
    )
    target_link_libraries(brotable_production_test PRIVATE brotable::brotable)
    add_test(NAME brotable_production_test COMMAND brotable_production_test)

    add_executable(brotable_m2_test test_table_m2.cpp)
    target_link_libraries(brotable_m2_test PRIVATE brotable::brotable)
    add_test(NAME brotable_m2_test COMMAND brotable_m2_test)

    add_executable(brotable_timeline_test test_timeline.cpp)
    target_link_libraries(brotable_timeline_test PRIVATE brotable::brotable)
    add_test(NAME brotable_timeline_test COMMAND brotable_timeline_test)

    add_executable(brotable_graph_test test_graph.cpp)
    target_link_libraries(brotable_graph_test PRIVATE brotable::brotable)
    add_test(NAME brotable_graph_test COMMAND brotable_graph_test)

    add_executable(brotable_window_test test_window.cpp)
    target_link_libraries(brotable_window_test PRIVATE brotable::brotable)
    add_test(NAME brotable_window_test COMMAND brotable_window_test)

    add_executable(brotable_stream_test test_stream.cpp)
    target_link_libraries(brotable_stream_test PRIVATE brotable::brotable)
    add_test(NAME brotable_stream_test COMMAND brotable_stream_test)

    add_executable(brotable_arrow_test test_arrow.cpp)
    target_link_libraries(brotable_arrow_test PRIVATE brotable::brotable)
    add_test(NAME brotable_arrow_test COMMAND brotable_arrow_test)

    add_executable(brotable_arrow_ipc_test test_arrow_ipc.cpp)
    target_link_libraries(brotable_arrow_ipc_test PRIVATE brotable::brotable)
    add_test(NAME brotable_arrow_ipc_test COMMAND brotable_arrow_ipc_test)

    add_library(brotable_c_headers_check STATIC test_c_headers.c)
    target_link_libraries(brotable_c_headers_check PRIVATE brotable::brotable)
    set_target_properties(brotable_c_headers_check PROPERTIES
        C_STANDARD 11
        C_STANDARD_REQUIRED ON
        C_EXTENSIONS OFF
    )
    if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(brotable_c_headers_check PRIVATE -std=c11 -Wall -Wextra -Werror)
    endif()

    add_executable(brotable_c_api_test test_c_api.c)
    target_link_libraries(brotable_c_api_test PRIVATE brotable::brotable)
    set_target_properties(brotable_c_api_test PROPERTIES
        C_STANDARD 11
        C_STANDARD_REQUIRED ON
        C_EXTENSIONS OFF
    )
    if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(brotable_c_api_test PRIVATE -std=c11 -Wall -Wextra)
    endif()
    if(UNIX AND NOT APPLE)
        target_link_libraries(brotable_c_api_test PRIVATE m)
    endif()
    add_test(NAME brotable_c_api_test COMMAND brotable_c_api_test)
endif()

if(BROTABLE_BUILD_BENCH)
    add_executable(brotable_bench bench_table.cpp)
    target_link_libraries(brotable_bench PRIVATE brotable::brotable)
endif()
