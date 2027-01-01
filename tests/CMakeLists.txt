# Qt Test's console output does not reach ctest on Windows, so there each run also writes its results to a file
# (<test>-ctest.txt), which the packaging workflow prints when a test fails.
function(montage_test_command name out)
  if(WIN32)
    set(${out} ${name} -o ${name}-ctest.txt,txt -o -,txt PARENT_SCOPE)
  else()
    set(${out} ${name} PARENT_SCOPE)
  endif()
endfunction()

function(montage_test name)
  add_executable(${name} ${name}.cpp)
  target_link_libraries(${name} PRIVATE montage_engine Qt6::Test)
  set_target_properties(${name} PROPERTIES AUTOMOC ON)
  montage_copy_runtime(${name})
  montage_test_command(${name} command)
  add_test(NAME ${name} COMMAND ${command})
  set_tests_properties(${name} PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 300)
endfunction()

montage_test(test_core)
montage_test(test_render)
target_link_libraries(test_render PRIVATE Qt6::Network)  # (free ports for the remote review stream)
if(MONTAGE_HAVE_WEBRTC AND TARGET juice)
  # libjuice's own TURN server (built with libdatachannel) as the relay a user runs, for the live review's TURN test
  target_link_libraries(test_render PRIVATE juice)
  target_compile_definitions(test_render PRIVATE MONTAGE_TEST_TURN)
endif()
if(MONTAGE_HAVE_WEBRTC AND TARGET datachannel)
  # libdatachannel as a WHIP sender of the test's own, which writes its RTP and RTCP by hand
  target_link_libraries(test_render PRIVATE datachannel)
  target_compile_definitions(test_render PRIVATE MONTAGE_TEST_RTC)
endif()
# (The DCP tests alone take minutes on a slow container: 317 s in the nightly build's in October 2026.) Qt 6.4's
# watchdog stops a run 300 s after it starts, whichever function it is in, so the run is given as long as ctest gives it.
# (In CI in November 2026 the run took 641 s on Linux, with the browser review tests through a relay, and 614 s on macOS.)
set_tests_properties(test_render PROPERTIES TIMEOUT 1500 ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QTEST_FUNCTION_TIMEOUT=1500000;MONTAGE_TEST_PART=rest")
# The live review, relay, WHIP and live package tests run as a part of their own (test_render.cpp's main): they wait in
# real time on relays, players and the lifetimes they are given, at little work. Run as one, test_render came to 1441 s
# on macOS on main in December 2026, and to over 1500 on a slower runner; each part comes to about half.
# The GPU tests are a part of their own too: on a Windows runner, whose Direct3D device is a renderer on the processor
# (a million splats take it 43 s, a video's depth over two minutes), the rest with them came to 1551 s in December 2026.
foreach(part review gpu)
  if(WIN32)
    add_test(NAME test_render_${part} COMMAND test_render -o test_render_${part}-ctest.txt,txt -o -,txt)
  else()
    add_test(NAME test_render_${part} COMMAND test_render)
  endif()
  set_tests_properties(test_render_${part} PROPERTIES TIMEOUT 1500 ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QTEST_FUNCTION_TIMEOUT=1500000;MONTAGE_TEST_PART=${part}")
endforeach()
montage_test(test_media)
target_link_libraries(test_media PRIVATE Qt6::Network)  # (a free port for the capture tests)
target_sources(test_media PRIVATE FileAge.cpp)  # (makeOlder: folders' times set back, Windows too)
if(TARGET OpenEXR::OpenEXR)
  target_link_libraries(test_media PRIVATE OpenEXR::OpenEXR)  # (writing multi-part files)
endif()
# Several minutes of real encoding, decoding and model runs: slow CI runners need more than the default (macOS
# runners took 846 s on main in October 2026, and over 900 s on a slower one; a learned effect's training test adds a
# few minutes more).
set_tests_properties(test_media PROPERTIES TIMEOUT 2100)
target_compile_definitions(test_media PRIVATE MONTAGE_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data"
                           MONTAGE_TEST_TOOLS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tools"
                           MONTAGE_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
if(TARGET montage-python)
  add_dependencies(test_media montage-python)  # (scripts run in Montage's own Python)
  target_compile_definitions(test_media PRIVATE MONTAGE_TEST_EMBEDDED_PYTHON="$<TARGET_FILE:montage-python>")
endif()
# What an export is said to come to, before and while it is made: its size and the time left.
montage_test(test_export_estimate)
# The GPU compositor's shaders: that Direct3D's compiler takes them (compiled with it on Windows), and that they build and
# run on the graphics device there is.
montage_test(test_gpu_shaders)
target_compile_definitions(test_gpu_shaders PRIVATE MONTAGE_SHADER_DIR="${PROJECT_SOURCE_DIR}/src/render/shaders")
if(WIN32)
  target_sources(test_gpu_shaders PRIVATE Direct3DCompile.cpp)
endif()
# The build's checked fetch (cmake/FetchVerified.cmake, as the HDR VMAF models are fetched), over file:// links.
add_test(NAME cmake_fetch_verified COMMAND ${CMAKE_COMMAND} -DMODULE=${PROJECT_SOURCE_DIR}/cmake/FetchVerified.cmake
         -DWORK=${CMAKE_CURRENT_BINARY_DIR}/fetch-verified -P ${CMAKE_CURRENT_SOURCE_DIR}/tools/fetch_verified_test.cmake)
# Footage as people bring it (tests/Footage.h makes it): variable frame rates, phones held sideways, screen recordings...
montage_test(test_footage)
set_tests_properties(test_footage PROPERTIES TIMEOUT 900)
# The live paths' newer parts: ST 2110's narrow pacing and kernel-bypass sending, other makers' streams, ADM-OSC,
# WHEP playback and MXL flows.
montage_test(test_live)
set_tests_properties(test_live PROPERTIES RUN_SERIAL TRUE)  # (it times senders that need the processor to themselves)
target_link_libraries(test_live PRIVATE Qt6::Network)  # (this computer's addresses, and a socket to send from)
# What a Media over QUIC peer can make the other end hold: against one of the test's own, on picoquic itself.
montage_test(test_moq)
if(MONTAGE_HAVE_MOQ)
  target_link_libraries(test_moq PRIVATE Qt6::Network picoquic-core)
  target_compile_definitions(test_moq PRIVATE MONTAGE_TEST_MOQ)
endif()
target_compile_definitions(test_core PRIVATE MONTAGE_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data")
target_compile_definitions(test_render PRIVATE MONTAGE_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data")
# hls.js (Apache-2.0) and dash.js (BSD-3-Clause), test tools only (never shipped): test_render plays streaming packages
# through them in a headless browser. Fetched once; without them (offline) that test skips.
option(MONTAGE_TEST_STREAMING_PLAYERS "Fetch hls.js and dash.js for the streaming playback test" ON)
if(MONTAGE_TEST_STREAMING_PLAYERS)
  set(players ${CMAKE_BINARY_DIR}/streaming-players)
  foreach(pkg "hls.js|1.5.20|3791f532701590ec10ecb4a2abf6ea63c65ae9ce91de4cc6f6553ba4629605ce|dist/hls.min.js"
              "dashjs|4.7.4|62a9c283837fc4600e35d54cac7dfd73361e779ea657e894f8d7cae5d3ba78ed|dist/dash.all.min.js")
    string(REPLACE "|" ";" pkg "${pkg}")
    list(GET pkg 0 name)
    list(GET pkg 1 version)
    list(GET pkg 2 hash)
    list(GET pkg 3 file)
    get_filename_component(leaf ${file} NAME)
    if(NOT EXISTS ${players}/${leaf})
      # (the hash checked here, not by file(DOWNLOAD), so a wrong file skips the test instead of stopping the configure)
      file(DOWNLOAD https://registry.npmjs.org/${name}/-/${name}-${version}.tgz ${players}/${name}.tgz STATUS got TLS_VERIFY ON)
      list(GET got 0 code)
      if(code EQUAL 0)
        file(SHA256 ${players}/${name}.tgz got_hash)
        if(NOT got_hash STREQUAL hash)
          set(code 1)
          set(got "SHA-256 ${got_hash}, not ${hash}")
        endif()
      endif()
      if(code EQUAL 0)
        file(ARCHIVE_EXTRACT INPUT ${players}/${name}.tgz DESTINATION ${players}/${name} PATTERNS package/${file})
        file(COPY ${players}/${name}/package/${file} DESTINATION ${players})
        file(REMOVE_RECURSE ${players}/${name} ${players}/${name}.tgz)
      else()
        message(STATUS "${name} ${version} not fetched (${got}): the streaming playback test will skip")
      endif()
    endif()
  endforeach()
  if(EXISTS ${players}/hls.min.js AND EXISTS ${players}/dash.all.min.js)
    target_compile_definitions(test_render PRIVATE MONTAGE_TEST_STREAMING_PLAYERS="${players}")
  endif()
endif()
if(MONTAGE_WITH_FDL)
  target_compile_definitions(test_render PRIVATE MONTAGE_TEST_FDL_DIR="${ascfdl_SOURCE_DIR}/resources/FDL")
endif()
if(MONTAGE_WITH_VMAF)
  # libvmaf's own `vmaf` program, built from the same sources (a test tool, never shipped): test_render checks that
  # Montage's VMAF is the one it measures.
  set(vmaf_tools ${vmaf_SOURCE_DIR}/libvmaf/tools)
  add_executable(montage_test_vmaf ${vmaf_tools}/vmaf.c ${vmaf_tools}/cli_parse.c ${vmaf_tools}/y4m_input.c
                 ${vmaf_tools}/vidinput.c ${vmaf_tools}/yuv_input.c)
  target_link_libraries(montage_test_vmaf PRIVATE montage_vmaf)
  target_include_directories(montage_test_vmaf PRIVATE ${PROJECT_SOURCE_DIR}/third_party/libvmaf ${vmaf_tools})
  target_compile_definitions(montage_test_vmaf PRIVATE OC_NEW_STYLE_INCLUDES $<$<NOT:$<BOOL:${WIN32}>>:HAVE_STRSEP>
                             $<IF:$<BOOL:${APPLE}>,_DARWIN_C_SOURCE,_GNU_SOURCE>)
  set_target_properties(montage_test_vmaf PROPERTIES C_STANDARD 11 AUTOMOC OFF)
  if(NOT MSVC)
    target_compile_options(montage_test_vmaf PRIVATE -w)
  endif()
  add_dependencies(test_render montage_test_vmaf)
  target_compile_definitions(test_render PRIVATE MONTAGE_TEST_VMAF_TOOL="$<TARGET_FILE:montage_test_vmaf>")
endif()

if(MONTAGE_BUILD_APP)
  add_executable(test_app test_app.cpp)
  target_link_libraries(test_app PRIVATE montage_ui Qt6::Test)
  set_target_properties(test_app PROPERTIES AUTOMOC ON)
  montage_copy_runtime(test_app)
  montage_test_command(test_app command)
  add_test(NAME test_app COMMAND ${command})
  # A function that hangs is stopped by Qt's watchdog after its default 300 s, which names it in the log before ctest's
  # own limit would stop the whole run without saying where (aHungFunctionIsNamed). (The longest function took 62 s
  # here in November 2026, a minute of wall-clock time by design; the longest that works the processor, 36 s.)
  # Run in three parts, each its own process with its own limit (test_app.cpp's main): as one, test_app came to 914 s
  # on a Windows runner in December 2026, and its second half alone to 924 s two weeks later, past this limit.
  set_tests_properties(test_app PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen;MONTAGE_NO_PLUGIN_SCAN=1;MONTAGE_NO_RECOVERY_PROMPT=1;MONTAGE_RECOVERY_DIR=${CMAKE_CURRENT_BINARY_DIR}/recovery-test;MONTAGE_TEST_PART=first" TIMEOUT 900)  # (414 s on a macOS runner in November 2026)
  foreach(part second third)
    if(WIN32)
      add_test(NAME test_app_${part} COMMAND test_app -o test_app_${part}-ctest.txt,txt -o -,txt)
    else()
      add_test(NAME test_app_${part} COMMAND test_app)
    endif()
    set_tests_properties(test_app_${part} PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen;MONTAGE_NO_PLUGIN_SCAN=1;MONTAGE_NO_RECOVERY_PROMPT=1;MONTAGE_RECOVERY_DIR=${CMAKE_CURRENT_BINARY_DIR}/recovery-test-${part};MONTAGE_TEST_PART=${part}" TIMEOUT 900)
  endforeach()
  add_dependencies(test_app montage_test_plugins montage_test_sidechain montage_test_ofx montage-plugin-probe montage-pluginhost montage-cli)
  target_compile_definitions(test_app PRIVATE
    MONTAGE_CLI="$<TARGET_FILE:montage-cli>"
    MONTAGE_TEST_CLAP_DIR="${CMAKE_CURRENT_BINARY_DIR}/clap"
    MONTAGE_TEST_OFX_DIR="${CMAKE_CURRENT_BINARY_DIR}/ofx"
    MONTAGE_PLUGIN_PROBE="$<TARGET_FILE:montage-plugin-probe>"
    MONTAGE_PLUGIN_HOST="$<TARGET_FILE:montage-pluginhost>"
    MONTAGE_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data"
    MONTAGE_SOURCE_DIR="${PROJECT_SOURCE_DIR}")

  # Every dialog on a small laptop's screen, in the languages whose words run longest.
  add_executable(test_dialogs test_dialogs.cpp)
  target_link_libraries(test_dialogs PRIVATE montage_ui Qt6::Test)
  set_target_properties(test_dialogs PROPERTIES AUTOMOC ON)
  montage_copy_runtime(test_dialogs)
  montage_test_command(test_dialogs command)
  add_test(NAME test_dialogs COMMAND ${command})
  set_tests_properties(test_dialogs PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QTEST_FUNCTION_TIMEOUT=900000;MONTAGE_NO_PLUGIN_SCAN=1;MONTAGE_NO_RECOVERY_PROMPT=1" TIMEOUT 1200)
  target_compile_definitions(test_dialogs PRIVATE MONTAGE_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data" MONTAGE_SOURCE_DIR="${PROJECT_SOURCE_DIR}")

  # The manual's pictures (docs/manual/pictures): made with --write, checked here to still show Montage as it is.
  add_executable(manual_pictures manual_pictures.cpp)
  target_link_libraries(manual_pictures PRIVATE montage_ui)
  target_compile_definitions(manual_pictures PRIVATE MONTAGE_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
  montage_copy_runtime(manual_pictures)
  add_test(NAME manual_pictures COMMAND manual_pictures --check)
  set_tests_properties(manual_pictures PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen;MONTAGE_NO_PLUGIN_SCAN=1;MONTAGE_NO_RECOVERY_PROMPT=1" TIMEOUT 600)
  # (each holds the whole application again: without its debug information, a tenth of the size)
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    foreach(whole test_dialogs manual_pictures)
      target_link_options(${whole} PRIVATE -Wl,--strip-debug)
    endforeach()
  endif()
  # Qt's lupdate, to check it finds every tr() text (everyTranslatableTextIsFound).
  find_program(MONTAGE_TEST_LUPDATE_BIN NAMES lupdate-qt6 lupdate
    HINTS "${QT6_INSTALL_PREFIX}/${QT6_INSTALL_BINS}" "${QT6_INSTALL_PREFIX}/${QT6_INSTALL_LIBEXECS}" /usr/lib/qt6/bin)
  if(MONTAGE_TEST_LUPDATE_BIN)
    set_property(TEST test_app test_app_second test_app_third APPEND PROPERTY ENVIRONMENT "MONTAGE_TEST_LUPDATE=${MONTAGE_TEST_LUPDATE_BIN}")
  endif()
endif()

# ---- Audio plugins: test CLAP plugins built as loadable *.clap modules ----
enable_language(C)
function(montage_test_clap target output dir source)
  add_library(${target} MODULE ${source})
  target_include_directories(${target} PRIVATE ${PROJECT_SOURCE_DIR}/third_party/clap/include)
  set_target_properties(${target} PROPERTIES PREFIX "" SUFFIX ".clap" OUTPUT_NAME ${output}
    LIBRARY_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/clap/${dir}
    C_VISIBILITY_PRESET hidden)
endfunction()
montage_test_clap(montage_test_plugins MontageTestPlugins good plugins/test_clap_plugins.c)
montage_test_clap(montage_test_hang MontageTestHang hang plugins/test_clap_misbehaving.c)
target_compile_definitions(montage_test_hang PRIVATE MONTAGE_TEST_HANG)
montage_test_clap(montage_test_crash MontageTestCrash crash plugins/test_clap_misbehaving.c)
target_compile_definitions(montage_test_crash PRIVATE MONTAGE_TEST_CRASH)
montage_test_clap(montage_test_latency MontageTestLatency latency plugins/test_clap_latency.c)
# (the same plug-in under ids of 300 bytes that differ in their last byte: long ids blamed and blocked whole)
montage_test_clap(montage_test_long_a MontageTestLongA longa plugins/test_clap_latency.c)
target_compile_definitions(montage_test_long_a PRIVATE MONTAGE_TEST_LONG_ID="a")
montage_test_clap(montage_test_long_b MontageTestLongB longb plugins/test_clap_latency.c)
target_compile_definitions(montage_test_long_b PRIVATE MONTAGE_TEST_LONG_ID="b")
montage_test_clap(montage_test_convolver MontageTestConvolver convolver plugins/test_clap_convolver.c)
montage_test_clap(montage_test_sidechain MontageTestSidechain sidechain plugins/test_clap_sidechain.c)
if(NOT WIN32 AND NOT APPLE)
  target_link_libraries(montage_test_sidechain PRIVATE m)
endif()

# ---- Video plugins: test OpenFX plugins built as *.ofx.bundle folders ----
if(WIN32)
  set(MONTAGE_OFX_ARCH Win64)
elseif(APPLE)
  set(MONTAGE_OFX_ARCH MacOS)
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64|ARM64")
  set(MONTAGE_OFX_ARCH Linux-aarch64)
else()
  set(MONTAGE_OFX_ARCH Linux-x86-64)
endif()
function(montage_test_ofx target output dir)
  add_library(${target} MODULE plugins/test_ofx_plugins.c)
  target_include_directories(${target} PRIVATE ${PROJECT_SOURCE_DIR}/third_party/openfx/include)
  set_target_properties(${target} PROPERTIES PREFIX "" SUFFIX ".ofx" OUTPUT_NAME ${output}
    LIBRARY_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/ofx/${dir}/${output}.ofx.bundle/Contents/${MONTAGE_OFX_ARCH}
    C_VISIBILITY_PRESET hidden)
endfunction()
montage_test_ofx(montage_test_ofx MontageTestOfx good)
# Test Invert's OpenGL render and OpenGL on-screen controls (Linux: the OpenGL calls come from libGL).
find_package(OpenGL QUIET)
if(TARGET OpenGL::GL AND UNIX AND NOT APPLE)
  target_compile_definitions(montage_test_ofx PRIVATE MONTAGE_TEST_OFX_GL)
  target_link_libraries(montage_test_ofx PRIVATE OpenGL::GL ${CMAKE_DL_LIBS})
  # ...and its OpenCL render, through a stand-in OpenCL library with one GPU device (tests/plugins/fake_opencl.c).
  target_compile_definitions(montage_test_ofx PRIVATE MONTAGE_TEST_OFX_CL)
  add_library(montage_fake_opencl MODULE plugins/fake_opencl.c)
  set_target_properties(montage_fake_opencl PROPERTIES C_VISIBILITY_PRESET hidden
    LIBRARY_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/opencl)
  add_dependencies(test_render montage_fake_opencl)
  target_compile_definitions(test_render PRIVATE MONTAGE_TEST_OPENCL_LIBRARY="$<TARGET_FILE:montage_fake_opencl>")
endif()
montage_test_ofx(montage_test_ofx_crash MontageTestOfxCrash crash)
target_compile_definitions(montage_test_ofx_crash PRIVATE MONTAGE_TEST_OFX_CRASH)
# (a second binary of the same plug-ins under ids of their own, whose load action misbehaves on request)
montage_test_ofx(montage_test_ofx_second MontageTestOfxSecond second)
target_compile_definitions(montage_test_ofx_second PRIVATE MONTAGE_TEST_OFX_SECOND)
# (on-screen controls and OpenGL renders, in the render tests the GPU job runs)
add_dependencies(test_render montage_test_ofx montage-plugin-probe montage-pluginhost)
target_compile_definitions(test_render PRIVATE MONTAGE_TEST_OFX_DIR="${CMAKE_CURRENT_BINARY_DIR}/ofx"
  MONTAGE_PLUGIN_PROBE="$<TARGET_FILE:montage-plugin-probe>"
  MONTAGE_PLUGIN_HOST="$<TARGET_FILE:montage-pluginhost>")

montage_test(test_plugins)
target_link_libraries(test_plugins PRIVATE Qt6::Network)  # (the hardware self-test's stand-in Tangent hub)
target_sources(test_plugins PRIVATE Priority.cpp)  # (threads' and children's priorities, said the system's way)
add_dependencies(test_plugins montage_test_plugins montage_test_hang montage_test_crash montage_test_latency montage_test_sidechain
  montage_test_convolver montage-plugin-probe montage-pluginhost montage_test_ofx montage_test_ofx_crash)
target_compile_definitions(test_plugins PRIVATE
  MONTAGE_TEST_CLAP_DIR="${CMAKE_CURRENT_BINARY_DIR}/clap"
  MONTAGE_TEST_OFX_DIR="${CMAKE_CURRENT_BINARY_DIR}/ofx"
  MONTAGE_PLUGIN_PROBE="$<TARGET_FILE:montage-plugin-probe>"
  MONTAGE_PLUGIN_HOST="$<TARGET_FILE:montage-pluginhost>")
add_dependencies(test_plugins montage_test_long_a montage_test_long_b montage_test_ofx_second)
if(APPLE)
  # An Audio Unit with a key input, registered in the test's own process.
  target_sources(test_plugins PRIVATE plugins/test_au_ducker.cpp)
endif()

if(TARGET PkgConfig::LILV)
  # An LV2 gain with latency, as a bundle (shared module + Turtle files).
  set(LV2_BUNDLE ${CMAKE_CURRENT_BINARY_DIR}/lv2/montage-gain.lv2)
  add_library(montage_test_lv2 MODULE plugins/test_lv2_gain.c)
  target_include_directories(montage_test_lv2 PRIVATE $<TARGET_PROPERTY:PkgConfig::LILV,INTERFACE_INCLUDE_DIRECTORIES>)
  set_target_properties(montage_test_lv2 PROPERTIES PREFIX "" OUTPUT_NAME montage_test_lv2_gain
    LIBRARY_OUTPUT_DIRECTORY ${LV2_BUNDLE} C_VISIBILITY_PRESET hidden)
  if(NOT WIN32)
    target_link_libraries(montage_test_lv2 PRIVATE m)
  endif()
  configure_file(plugins/lv2/manifest.ttl.in ${LV2_BUNDLE}/manifest.ttl @ONLY)
  configure_file(plugins/lv2/gain.ttl ${LV2_BUNDLE}/gain.ttl COPYONLY)
  add_dependencies(test_plugins montage_test_lv2)
  target_compile_definitions(test_plugins PRIVATE MONTAGE_TEST_LV2_BUNDLE="${LV2_BUNDLE}")
endif()

if(MONTAGE_WITH_VST3)
  # A VST3 gain written against the SDK interfaces, built as one .vst3 file.
  set(VST3SDK ${PROJECT_SOURCE_DIR}/third_party/vst3sdk)
  add_library(montage_test_vst3 MODULE plugins/test_vst3_gain.cpp
    ${VST3SDK}/pluginterfaces/base/funknown.cpp
    ${VST3SDK}/pluginterfaces/base/coreiids.cpp
    ${VST3SDK}/public.sdk/source/vst/vstinitiids.cpp)
  target_include_directories(montage_test_vst3 PRIVATE ${VST3SDK})
  if(APPLE)
    target_link_libraries(montage_test_vst3 PRIVATE "-framework CoreFoundation")  # FUID::generate
  endif()
  target_compile_options(montage_test_vst3 PRIVATE $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-w>)
  set_target_properties(montage_test_vst3 PROPERTIES PREFIX "" SUFFIX ".vst3" OUTPUT_NAME MontageTestVst3
    LIBRARY_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/vst3
    CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
  add_dependencies(test_plugins montage_test_vst3)
  target_compile_definitions(test_plugins PRIVATE MONTAGE_TEST_VST3_DIR="${CMAKE_CURRENT_BINARY_DIR}/vst3")
endif()

# ---- Reference output: a stand-in NDI Runtime, named and placed as NDI_RUNTIME_DIR_V6 has it ----
add_library(montage_fake_ndi MODULE plugins/fake_ndi.c)
target_include_directories(montage_fake_ndi PRIVATE ${PROJECT_SOURCE_DIR}/third_party/ndi/include)
if(WIN32)
  set_target_properties(montage_fake_ndi PROPERTIES PREFIX "" OUTPUT_NAME "Processing.NDI.Lib.x64" SUFFIX ".dll")
elseif(APPLE)
  set_target_properties(montage_fake_ndi PROPERTIES PREFIX "lib" OUTPUT_NAME "ndi" SUFFIX ".dylib")
else()
  set_target_properties(montage_fake_ndi PROPERTIES PREFIX "lib" OUTPUT_NAME "ndi" SUFFIX ".so.6")
endif()
set_target_properties(montage_fake_ndi PROPERTIES C_VISIBILITY_PRESET hidden
  LIBRARY_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/ndi RUNTIME_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/ndi)
add_dependencies(test_render montage_fake_ndi)
target_compile_definitions(test_render PRIVATE MONTAGE_TEST_NDI_DIR="${CMAKE_CURRENT_BINARY_DIR}/ndi"
  MONTAGE_TEST_NDI_LIBRARY="$<TARGET_FILE:montage_fake_ndi>")

# ---- Reference output and capture: a stand-in DeckLink card (tests/plugins/fake_decklink.cpp), loaded as the Desktop
# Video driver's library is on Linux and macOS (MONTAGE_DECKLINK_LIBRARY names it), and registered for the user as the
# driver's COM class on Windows.
if(APPLE)
  add_library(montage_fake_decklink MODULE plugins/fake_decklink.cpp)
  target_include_directories(montage_fake_decklink PRIVATE ${PROJECT_SOURCE_DIR}/third_party/decklink/mac)
  target_link_libraries(montage_fake_decklink PRIVATE "-framework CoreFoundation")
elseif(WIN32)
  add_library(montage_fake_decklink MODULE plugins/fake_decklink.cpp plugins/fake_decklink.def)
  target_include_directories(montage_fake_decklink PRIVATE ${PROJECT_SOURCE_DIR}/third_party/decklink/win)
  target_link_libraries(montage_fake_decklink PRIVATE ole32 oleaut32 advapi32)
else()
  add_library(montage_fake_decklink MODULE plugins/fake_decklink.cpp)
  target_include_directories(montage_fake_decklink PRIVATE ${PROJECT_SOURCE_DIR}/third_party/decklink/linux)
endif()
target_link_libraries(montage_fake_decklink PRIVATE Threads::Threads)
set_target_properties(montage_fake_decklink PROPERTIES CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON
  LIBRARY_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/decklink RUNTIME_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/decklink)
add_dependencies(test_render montage_fake_decklink)
target_compile_definitions(test_render PRIVATE MONTAGE_TEST_DECKLINK_LIBRARY="$<TARGET_FILE:montage_fake_decklink>")

# A stand-in for a display probe's spot-reading program (tests/tools/probe_standin.cpp), which the probe calibration
# tests run as Montage runs the real one: a separate program, never linked into Montage.
add_executable(montage_test_probe tools/probe_standin.cpp)
set_target_properties(montage_test_probe PROPERTIES AUTOMOC OFF)
add_dependencies(test_render montage_test_probe)
target_compile_definitions(test_render PRIVATE MONTAGE_TEST_PROBE="$<TARGET_FILE:montage_test_probe>")
if(TARGET test_app)
  add_dependencies(test_app montage_test_probe)
  target_compile_definitions(test_app PRIVATE MONTAGE_TEST_PROBE="$<TARGET_FILE:montage_test_probe>")
endif()

# A stand-in for gphoto2 (tests/tools/gphoto2_standin.cpp), which the tethered capture tests run as Montage runs the
# real one: a separate program, never linked into Montage.
add_executable(montage_test_gphoto2 tools/gphoto2_standin.cpp)
set_target_properties(montage_test_gphoto2 PROPERTIES AUTOMOC OFF)
if(TARGET test_app)
  add_dependencies(test_app montage_test_gphoto2)
  target_compile_definitions(test_app PRIVATE MONTAGE_TEST_GPHOTO2="$<TARGET_FILE:montage_test_gphoto2>")
endif()

# The three largest test programs are each one source of 30,000 to 57,000 lines, and compiling one with full debug
# information takes up to 6.4 GB (test_media, December 2026). Built at once, with the other jobs Ninja runs beside them,
# they used up the 16 GB of a CI runner, which then lost contact mid-build. Their debug information is line tables only
# (a failure's backtrace still names file and line), which takes test_media to 4.0 GB and each about 40% less time, and
# with Ninja two of them are compiled at a time; everything else still builds beside them. (Other generators ignore job
# pools.)
set_property(GLOBAL APPEND PROPERTY JOB_POOLS montage_large_tests=2)
foreach(large test_media test_render test_app)
  if(TARGET ${large})
    set_property(TARGET ${large} PROPERTY JOB_POOL_COMPILE montage_large_tests)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
      target_compile_options(${large} PRIVATE $<$<CONFIG:RelWithDebInfo>:-g1>)
    endif()
  endif()
endforeach()
# The network listeners' audit (test_core's everyListenerBoundAndGuarded) connects to them.
target_link_libraries(test_core PRIVATE Qt6::Network)
# The readers the fuzz targets feed (tests/fuzz/FuzzReaders.cpp), read again in test_core and test_media from the inputs
# fuzzing found them failing on (tests/data/fuzz/<target>/): fuzzRegressionsReadSafely.
foreach(t test_core test_media)
  target_sources(${t} PRIVATE fuzz/FuzzReaders.cpp)
  target_include_directories(${t} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/fuzz)
endforeach()
target_compile_definitions(test_core PRIVATE MONTAGE_FUZZ_TARGETS_LIST="${CMAKE_CURRENT_SOURCE_DIR}/fuzz/targets.cmake")
# The fuzz targets (tests/fuzz, MONTAGE_FUZZ).
if(MONTAGE_FUZZ)
  add_subdirectory(fuzz)
endif()
# The stand-in plug-ins and libraries (tests/plugins) are other people's code to Montage, and some fail on purpose
# (tests/plugins/test_fault.h): with MONTAGE_SANITIZE they are built without the sanitizers, so that what catches their
# faults is Montage's own guard, as with a real plug-in.
if(MONTAGE_SANITIZE)
  get_property(montage_test_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
  foreach(t ${montage_test_targets})
    get_target_property(type ${t} TYPE)
    if(type STREQUAL "MODULE_LIBRARY")
      foreach(p COMPILE_OPTIONS LINK_OPTIONS)
        get_target_property(o ${t} ${p})
        if(o)
          list(FILTER o EXCLUDE REGEX "sanitize")
          set_property(TARGET ${t} PROPERTY ${p} ${o})
        endif()
      endforeach()
    endif()
  endforeach()
endif()

add_executable(ideas_dump ${CMAKE_SOURCE_DIR}/web/engine/parity/ideas_dump.cpp)
target_include_directories(ideas_dump PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(ideas_dump PRIVATE montage_engine Qt6::Core)
target_compile_definitions(ideas_dump PRIVATE MONTAGE_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data")
montage_copy_runtime(ideas_dump)
add_test(NAME ideas_parity_native
  COMMAND ${CMAKE_COMMAND}
    -DDUMP=$<TARGET_FILE:ideas_dump>
    -DEXPECTED=${CMAKE_CURRENT_SOURCE_DIR}/data/ideas/expected-ideas.json
    -DFIXTURES=${CMAKE_CURRENT_SOURCE_DIR}/data/ideas
    -P ${CMAKE_SOURCE_DIR}/web/engine/parity/compare_ideas.cmake)
set_tests_properties(ideas_parity_native PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
