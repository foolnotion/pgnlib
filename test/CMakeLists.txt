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

# The memory test replaces the global allocation functions and measures what the
# library allocates through them.  A shared pgnlib is a separate module that,
# on some platforms (Windows), allocates through its own runtime and escapes the
# replacement, so only a static pgnlib is measured; the test itself asserts that
# the interception took place.
get_target_property(pgnlib_linkage pgnlib::pgnlib TYPE)
if(pgnlib_linkage STREQUAL STATIC_LIBRARY)
  add_executable(pgnlib_tree_memory_test source/tree_memory_test.cpp)
  target_link_libraries(
      pgnlib_tree_memory_test PRIVATE
      pgnlib::pgnlib
      Catch2::Catch2WithMain
  )
  target_compile_features(pgnlib_tree_memory_test PRIVATE cxx_std_20)

  catch_discover_tests(pgnlib_tree_memory_test)
else()
  message(STATUS "pgnlib is ${pgnlib_linkage}: pgnlib_tree_memory_test skipped")
endif()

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
