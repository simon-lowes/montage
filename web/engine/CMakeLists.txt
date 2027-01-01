cmake_minimum_required(VERSION 3.21)
project(montage_web LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

get_filename_component(MONTAGE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)

find_package(Qt6 REQUIRED COMPONENTS Core Gui)

set(LIBERATION_TTF "${MONTAGE_ROOT}/src/resources/fonts/LiberationSans-Regular.ttf")
set(LIBERATION_CPP "${CMAKE_CURRENT_BINARY_DIR}/LiberationSansFont.cpp")
add_custom_command(
  OUTPUT "${LIBERATION_CPP}"
  COMMAND "${CMAKE_COMMAND}" "-DIN_FILE=${LIBERATION_TTF}" "-DOUT_FILE=${LIBERATION_CPP}" -P "${CMAKE_CURRENT_SOURCE_DIR}/embed_font.cmake"
  DEPENDS "${LIBERATION_TTF}" "${CMAKE_CURRENT_SOURCE_DIR}/embed_font.cmake"
)

add_library(montage_web_headless STATIC
  HeadlessGui.cpp
  "${LIBERATION_CPP}"
)
set_target_properties(montage_web_headless PROPERTIES AUTOMOC ON)
target_compile_definitions(montage_web_headless PRIVATE QT_STATICPLUGIN)
target_include_directories(montage_web_headless PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}"
  "${Qt6Gui_PRIVATE_INCLUDE_DIRS}"
)
target_link_libraries(montage_web_headless PUBLIC Qt6::Core Qt6::Gui)

include("${CMAKE_CURRENT_SOURCE_DIR}/engine-sources.cmake")
list(TRANSFORM MONTAGE_WEB_ENGINE_SOURCES PREPEND "${MONTAGE_ROOT}/src/")

add_library(montage_web_core STATIC
  ${MONTAGE_WEB_ENGINE_SOURCES}
  Unavailable.cpp
  WebMedia.cpp
  Resample.cpp
  WebMediaReader.cpp
  Session.cpp
)
target_include_directories(montage_web_core PUBLIC
  "${MONTAGE_ROOT}/src"
  "${MONTAGE_ROOT}/src/core"
  "${CMAKE_CURRENT_SOURCE_DIR}"
)
target_link_libraries(montage_web_core PUBLIC Qt6::Core Qt6::Gui montage_web_headless)

set(MONTAGE_WEB_QT_LINK_FLAGS
  -sINITIAL_MEMORY=50MB
  -sMAXIMUM_MEMORY=4GB
  -sMAX_WEBGL_VERSION=2
  -sFETCH=1
  -sWASM_BIGINT=1
  -sSTACK_SIZE=5MB
  -sALLOW_MEMORY_GROWTH=1
  -sASYNCIFY_IMPORTS=qt_asyncify_suspend_js,qt_asyncify_resume_js
  -sERROR_ON_UNDEFINED_SYMBOLS=1
  --bind
)

add_executable(montage_web Bindings.cpp)
target_link_libraries(montage_web PRIVATE montage_web_core)
target_compile_options(montage_web PRIVATE $<$<CONFIG:Release>:-Oz>)
target_link_options(montage_web PRIVATE
  $<$<CONFIG:Release>:-Oz>
  ${MONTAGE_WEB_QT_LINK_FLAGS}
  -sDYNAMIC_EXECUTION=0
  -sMODULARIZE=1
  -sEXPORT_NAME=MontageEngine
  -sENVIRONMENT=web,worker,node
  --no-entry
)

add_executable(engine_tests tests/engine_tests.cpp)
target_link_libraries(engine_tests PRIVATE montage_web_core)
target_link_options(engine_tests PRIVATE
  ${MONTAGE_WEB_QT_LINK_FLAGS}
  -sMODULARIZE=0
  -sENVIRONMENT=node
  -sEXIT_RUNTIME=1
)

add_executable(ideas_dump parity/ideas_dump.cpp)
target_include_directories(ideas_dump PRIVATE "${MONTAGE_ROOT}/tests")
target_compile_definitions(ideas_dump PRIVATE MONTAGE_TEST_DATA_DIR="/data")
target_link_libraries(ideas_dump PRIVATE montage_web_core)
target_link_options(ideas_dump PRIVATE
  ${MONTAGE_WEB_QT_LINK_FLAGS}
  "--embed-file=${MONTAGE_ROOT}/tests/data/ideas@/data/ideas"
  -sMODULARIZE=0
  -sENVIRONMENT=node
  -sEXIT_RUNTIME=1
)
