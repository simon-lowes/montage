# Fuzz targets for every reader of files from outside (MONTAGE_FUZZ): fuzz_<name> feeds what it is given to one reader
# as a file of that reader's kind (FuzzReaders.cpp). Built with Clang it is a libFuzzer target (-fsanitize=fuzzer,
# Montage's code compiled with libFuzzer's coverage counters); with another compiler it is linked with
# StandaloneDriver.cpp, which takes libFuzzer's command line, replays a corpus and mutates it, led by the coverage
# GCC's -fsanitize-coverage=trace-pc gives of Montage's code. run-fuzz.sh runs every target for a fixed time, seeded
# from tests/data and seeds/ (seeds.txt); what a run finds is kept in tests/data/fuzz/<target>/, which test_core and
# test_media read as ordinary tests.

if(NOT MONTAGE_FUZZ_LIBFUZZER)
  if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    # Montage's engine reports each basic block it runs to the driver. Programs without the driver (the tests) take the
    # no-op in the stub library, which is built without the coverage calls.
    add_library(montage_fuzz_coverage_stub STATIC CoverageStub.cpp)
    set_target_properties(montage_fuzz_coverage_stub PROPERTIES AUTOMOC OFF)
    target_compile_options(montage_engine PRIVATE -fsanitize-coverage=trace-pc)
    target_link_libraries(montage_engine INTERFACE montage_fuzz_coverage_stub)
  endif()
endif()

include(${CMAKE_CURRENT_SOURCE_DIR}/targets.cmake)  # MONTAGE_FUZZ_TARGETS
# One program holding every reader (each linked separately, they would take gigabytes), named once for each target by
# a link to it: fuzz_<name> runs that reader, as its name says (FuzzTarget.cpp).
add_executable(montage_fuzz FuzzTarget.cpp FuzzReaders.cpp)
target_include_directories(montage_fuzz PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(montage_fuzz PRIVATE montage_engine)
set_target_properties(montage_fuzz PROPERTIES AUTOMOC OFF)
if(MONTAGE_FUZZ_LIBFUZZER)
  target_link_options(montage_fuzz PRIVATE -fsanitize=fuzzer)
else()
  target_sources(montage_fuzz PRIVATE StandaloneDriver.cpp)
endif()
foreach(name ${MONTAGE_FUZZ_TARGETS})
  add_custom_command(TARGET montage_fuzz POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E create_symlink $<TARGET_FILE_NAME:montage_fuzz> $<TARGET_FILE_DIR:montage_fuzz>/fuzz_${name})
endforeach()
# The first input for each target, written with Montage's own writers (run-fuzz.sh runs it first).
add_executable(montage_fuzz_seeds SeedWriter.cpp)
target_include_directories(montage_fuzz_seeds PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(montage_fuzz_seeds PRIVATE montage_engine)
target_compile_definitions(montage_fuzz_seeds PRIVATE MONTAGE_TEST_DATA_DIR="${PROJECT_SOURCE_DIR}/tests/data")
set_target_properties(montage_fuzz_seeds PROPERTIES AUTOMOC OFF)
add_dependencies(montage_fuzz montage_fuzz_seeds)
