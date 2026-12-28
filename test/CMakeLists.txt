cmake_minimum_required(VERSION 3.14)

project(pgnlibTests LANGUAGES CXX)

include(../cmake/project-is-top-level.cmake)
include(../cmake/folders.cmake)

# ---- Dependencies ----

if(PROJECT_IS_TOP_LEVEL)
  find_package(pgnlib REQUIRED)
  enable_testing()
endif()

find_package(Catch2 REQUIRED)
include(Catch)

# ---- Tests ----

add_executable(pgnlib_test source/pgnlib_test.cpp)
target_link_libraries(
    pgnlib_test PRIVATE
    pgnlib::pgnlib
    Catch2::Catch2WithMain
)
target_compile_features(pgnlib_test PRIVATE cxx_std_20)
target_compile_definitions(pgnlib_test PRIVATE
    PGNLIB_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/pgn"
)

catch_discover_tests(pgnlib_test)

add_executable(pgnlib_reader_test source/reader_test.cpp source/tree_test.cpp)
target_link_libraries(
    pgnlib_reader_test PRIVATE
    pgnlib::pgnlib
    Catch2::Catch2WithMain
)
target_compile_features(pgnlib_reader_test PRIVATE cxx_std_20)
target_compile_definitions(pgnlib_reader_test PRIVATE
    PGNLIB_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/pgn"
)

catch_discover_tests(pgnlib_reader_test)

# ---- Benchmarks (optional) ----

find_package(nanobench QUIET)
if(nanobench_FOUND)
    add_executable(pgnlib_benchmark source/pgnlib_benchmark.cpp)
    target_link_libraries(
        pgnlib_benchmark PRIVATE
        pgnlib::pgnlib
        nanobench::nanobench
    )
    target_compile_features(pgnlib_benchmark PRIVATE cxx_std_20)
    target_compile_definitions(pgnlib_benchmark PRIVATE
        PGNLIB_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/pgn"
    )
endif()

# ---- End-of-file commands ----

add_folders(Test)
