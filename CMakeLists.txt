cmake_minimum_required(VERSION 3.24)
project(brotable VERSION 0.1.0 LANGUAGES C CXX)

include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/bro_deps.cmake)
include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(MSVC)
    add_compile_options(/MP /permissive- /utf-8)
endif()

option(BROTABLE_BUILD_TESTS "Build the brotable test suite" ${PROJECT_IS_TOP_LEVEL})
option(BROTABLE_BUILD_BENCH "Build the brotable benchmark" ${PROJECT_IS_TOP_LEVEL})
option(BROTABLE_BUILD_SHARED "Build the shared brotable library" OFF)
option(BROTABLE_INSTALL "Enable CMake install targets" ${PROJECT_IS_TOP_LEVEL})
# The bronze JavaScript API (bro.table), on by default only when brotable is
# the top-level project: a library consuming brotable then never needs bronze
# checked out. bro forces it ON.
option(BROTABLE_ENABLE_API "Build the bronze JavaScript API (bro.table)" ${PROJECT_IS_TOP_LEVEL})

set(_brotable_brass_from_dep OFF)
if(NOT TARGET brass::brass AND NOT TARGET brass)
    find_package(brass CONFIG QUIET)
endif()
if(NOT TARGET brass::brass AND NOT TARGET brass)
    bro_dependency(brass GITHUB wlejon/brass
        OPTIONS BRASS_INSTALL=${BROTABLE_INSTALL} BRASS_BUILD_TESTS=OFF BRASS_BUILD_TOOLS=OFF)
    set(_brotable_brass_from_dep ON)
endif()

if(TARGET brass::brass)
    set(_brotable_brass_target brass::brass)
else()
    set(_brotable_brass_target brass)
endif()

if(BROTABLE_ENABLE_API)
    # bronze, the runtime the api binds, and brokernel's api, whose
    # KernelBuffers bro.table packs columns into: an outer project's targets,
    # else ../<name>, else the head of its main (cmake/bro_deps.cmake).
    bro_dependency(bronze GITHUB wlejon/bronze TARGET bronze_runtime_shared
                   OPTIONS BRONZE_BUILD_SHARED_RUNTIME=ON BRONZE_BUILD_TESTS=OFF)
    bro_dependency(brokernel GITHUB wlejon/brokernel TARGET brokernel_api
                   OPTIONS BROKERNEL_ENABLE_API=ON BROKERNEL_BUILD_TESTS=OFF
                           BROKERNEL_BUILD_BENCH=OFF BROKERNEL_BUILD_TOOLS=OFF)
endif()

set(BROTABLE_SOURCES
    src/table_chunk.cpp
    src/table_index.cpp
    src/table_range_index.cpp
    src/table_spatial_index.cpp
    src/table_io_index.cpp
    src/table_io.cpp
    src/table_io_bundle.cpp
    src/table_codec.cpp
    src/table_ingest_csv.cpp
    src/table_parquet_common.cpp
    src/table_ingest_parquet.cpp
    src/table_export_parquet.cpp
    src/table_reactive.cpp
    src/table_timeline.cpp
    src/table_graph.cpp
    src/table_stream.cpp
    src/table_arrow.cpp
    src/table_arrow_ipc.cpp
    src/table_bulk_pack.cpp
    src/table.cpp
    src/brotable_c.cpp
    src/brotable_c_ext.cpp
    src/query_ir.cpp
    src/query_eval.cpp
    src/query_jit_agg.cpp
    src/query_jit.cpp
    src/query_jit_fuse.cpp
    src/query_jit_simd.cpp
    src/query_groupby.cpp
    src/query_window.cpp
    src/query_materialize.cpp
    src/query_exec.cpp
)

add_library(brotable STATIC ${BROTABLE_SOURCES})
add_library(brotable::brotable ALIAS brotable)
target_include_directories(brotable
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
)
target_link_libraries(brotable PUBLIC ${_brotable_brass_target})
if(APPLE)
    target_link_libraries(brotable PUBLIC $<$<LINK_LANGUAGE:C>:-lc++>)
elseif(UNIX)
    target_link_libraries(brotable PUBLIC $<$<LINK_LANGUAGE:C>:-lstdc++>)
endif()
target_compile_features(brotable PUBLIC cxx_std_20)

if(BROTABLE_ENABLE_API)
    add_subdirectory(src/api)
endif()

if(BROTABLE_BUILD_SHARED)
    add_library(brotable_shared SHARED ${BROTABLE_SOURCES})
    add_library(brotable::shared ALIAS brotable_shared)
    set_target_properties(brotable_shared PROPERTIES
        OUTPUT_NAME brotable
        EXPORT_NAME shared
        MACOSX_RPATH ON
        VERSION ${PROJECT_VERSION}
        SOVERSION ${PROJECT_VERSION_MAJOR}
    )
    target_include_directories(brotable_shared
        PUBLIC
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
            $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
        PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_compile_definitions(brotable_shared PRIVATE BROTABLE_BUILDING_SHARED)
    if(WIN32)
        target_compile_definitions(brotable_shared PUBLIC BROTABLE_SHARED)
    endif()
    target_link_libraries(brotable_shared PRIVATE ${_brotable_brass_target})
    target_compile_features(brotable_shared PUBLIC cxx_std_20)
endif()

if(BROTABLE_INSTALL)
    set(_brotable_install_targets brotable)
    if(BROTABLE_BUILD_SHARED)
        list(APPEND _brotable_install_targets brotable_shared)
    endif()

    install(TARGETS ${_brotable_install_targets}
        EXPORT brotableTargets
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    )

    # api.h is brotable_api's, which needs bronze's headers; the installed
    # library is the engine alone.
    install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/include/brotable"
        DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}"
        PATTERN "api.h" EXCLUDE)

    install(EXPORT brotableTargets
        FILE brotableTargets.cmake
        NAMESPACE brotable::
        DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/brotable")

    configure_package_config_file(
        "${CMAKE_CURRENT_SOURCE_DIR}/cmake/brotableConfig.cmake.in"
        "${CMAKE_CURRENT_BINARY_DIR}/brotableConfig.cmake"
        INSTALL_DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/brotable")

    write_basic_package_version_file(
        "${CMAKE_CURRENT_BINARY_DIR}/brotableConfigVersion.cmake"
        VERSION ${PROJECT_VERSION}
        COMPATIBILITY SameMajorVersion)

    install(FILES
        "${CMAKE_CURRENT_BINARY_DIR}/brotableConfig.cmake"
        "${CMAKE_CURRENT_BINARY_DIR}/brotableConfigVersion.cmake"
        DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/brotable")

    if(IS_ABSOLUTE "${CMAKE_INSTALL_LIBDIR}")
        set(BROTABLE_PC_PREFIX "${CMAKE_INSTALL_PREFIX}")
        set(BROTABLE_PC_LIBDIR "${CMAKE_INSTALL_LIBDIR}")
    else()
        # Any absolute root works for the relative walk ("/" is not one on Windows).
        set(_bt_pc_root "${PROJECT_BINARY_DIR}/pc-root")
        file(RELATIVE_PATH _bt_pc_rel "${_bt_pc_root}/${CMAKE_INSTALL_LIBDIR}/pkgconfig" "${_bt_pc_root}")
        string(REGEX REPLACE "/$" "" _bt_pc_rel "${_bt_pc_rel}")
        set(BROTABLE_PC_PREFIX "\${pcfiledir}/${_bt_pc_rel}")
        set(BROTABLE_PC_LIBDIR "\${prefix}/${CMAKE_INSTALL_LIBDIR}")
    endif()
    if(IS_ABSOLUTE "${CMAKE_INSTALL_INCLUDEDIR}")
        set(BROTABLE_PC_INCLUDEDIR "${CMAKE_INSTALL_INCLUDEDIR}")
    else()
        set(BROTABLE_PC_INCLUDEDIR "\${prefix}/${CMAKE_INSTALL_INCLUDEDIR}")
    endif()
    set(BROTABLE_PC_LIBS_PRIVATE "")
    if(APPLE)
        set(BROTABLE_PC_LIBS_PRIVATE "-lc++")
    elseif(UNIX)
        set(BROTABLE_PC_LIBS_PRIVATE "-lstdc++ -lm")
    endif()

    configure_file(
        "${CMAKE_CURRENT_SOURCE_DIR}/cmake/brotable.pc.in"
        "${CMAKE_CURRENT_BINARY_DIR}/brotable.pc"
        @ONLY)
    install(FILES "${CMAKE_CURRENT_BINARY_DIR}/brotable.pc"
        DESTINATION "${CMAKE_INSTALL_LIBDIR}/pkgconfig")

    if(_brotable_brass_from_dep)
        set(_brotable_brass_bin_dir "${FETCHCONTENT_BASE_DIR}/brass-build")
        install(CODE "if(NOT CMAKE_INSTALL_LOCAL_ONLY AND EXISTS \"${_brotable_brass_bin_dir}/cmake_install.cmake\")\n  include(\"${_brotable_brass_bin_dir}/cmake_install.cmake\")\nendif()")
    endif()
endif()

if(BROTABLE_BUILD_TESTS OR BROTABLE_BUILD_BENCH)
    enable_testing()
    add_subdirectory(tests)
endif()
