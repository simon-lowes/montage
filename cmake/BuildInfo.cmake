# Writes BuildInfo.cpp (app/BuildInfo.h: Help › About Montage's build line) with the commit Montage is built from, its
# date, the compiler, the build type and the processor; rewritten only when one of them changes, so a build where none
# has changed compiles nothing again. Run at every build (src/app/CMakeLists.txt, montage_build_info):
#   cmake -DSOURCE_DIR=... -DOUTPUT=.../BuildInfo.cpp -DCOMPILER=... -DBUILD_TYPE=... -DARCH=... -P BuildInfo.cmake
# Without git (a source archive), MONTAGE_BUILD_COMMIT and MONTAGE_BUILD_DATE in the environment name them; else they
# are "unknown".
set(commit "$ENV{MONTAGE_BUILD_COMMIT}")
set(date "$ENV{MONTAGE_BUILD_DATE}")
if(commit STREQUAL "")
  find_package(Git QUIET)
  if(GIT_FOUND AND EXISTS "${SOURCE_DIR}/.git")
    execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${SOURCE_DIR}" rev-parse --short=10 HEAD
                    OUTPUT_VARIABLE commit OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
    execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${SOURCE_DIR}" log -1 --format=%cs
                    OUTPUT_VARIABLE date OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
  endif()
endif()
string(LENGTH "${commit}" commit_length)
if(commit_length GREATER 40)
  string(SUBSTRING "${commit}" 0 10 commit)
endif()
foreach(v commit date COMPILER BUILD_TYPE ARCH)
  if("${${v}}" STREQUAL "")
    set(${v} "unknown")
  endif()
  string(REGEX REPLACE "[\"\\\\\n\r]" "" ${v} "${${v}}")
endforeach()
set(text "// Written by cmake/BuildInfo.cmake at build time: not in the repository.
#include \"BuildInfo.h\"

namespace montage::build {

const char* commit() { return \"${commit}\"; }
const char* date() { return \"${date}\"; }
const char* compiler() { return \"${COMPILER}\"; }
const char* type() { return \"${BUILD_TYPE}\"; }
const char* arch() { return \"${ARCH}\"; }

}  // namespace montage::build
")
set(old "")
if(EXISTS "${OUTPUT}")
  file(READ "${OUTPUT}" old)
endif()
if(NOT old STREQUAL text)
  file(WRITE "${OUTPUT}" "${text}")
endif()
