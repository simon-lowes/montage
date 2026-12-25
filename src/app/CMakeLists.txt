# UI library: every panel except main.cpp, so individual files can be
# compiled (and unit tested) without linking the whole application.
file(GLOB MONTAGE_UI_SOURCES CONFIGURE_DEPENDS
  ${CMAKE_CURRENT_SOURCE_DIR}/*.cpp ${CMAKE_CURRENT_SOURCE_DIR}/*.h)
list(FILTER MONTAGE_UI_SOURCES EXCLUDE REGEX ".*/main\\.cpp$")

add_library(montage_ui STATIC ${MONTAGE_UI_SOURCES})
target_link_libraries(montage_ui PUBLIC montage_engine Qt6::Widgets Qt6::Multimedia Qt6::Concurrent Qt6::Network)
target_include_directories(montage_ui PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/.. ${CMAKE_CURRENT_SOURCE_DIR})
set_target_properties(montage_ui PROPERTIES AUTOMOC ON)
# Help › Licences…: Montage's licence and the third-party notices, built in (LicencesDialog).
qt_add_resources(montage_ui "licences" PREFIX "/montage/licences" BASE "${PROJECT_SOURCE_DIR}"
  FILES ${PROJECT_SOURCE_DIR}/LICENSE ${PROJECT_SOURCE_DIR}/LICENSE-EXCEPTION ${PROJECT_SOURCE_DIR}/THIRD_PARTY_NOTICES.md)
# The arrows of number boxes and lists (Theme.cpp's style sheet).
qt_add_resources(montage_ui "theme" PREFIX "/montage/theme" BASE "${PROJECT_SOURCE_DIR}/src/resources/theme"
  FILES ${PROJECT_SOURCE_DIR}/src/resources/theme/up.png ${PROJECT_SOURCE_DIR}/src/resources/theme/up@2x.png
        ${PROJECT_SOURCE_DIR}/src/resources/theme/down.png ${PROJECT_SOURCE_DIR}/src/resources/theme/down@2x.png
        ${PROJECT_SOURCE_DIR}/src/resources/theme/up-off.png ${PROJECT_SOURCE_DIR}/src/resources/theme/up-off@2x.png
        ${PROJECT_SOURCE_DIR}/src/resources/theme/down-off.png ${PROJECT_SOURCE_DIR}/src/resources/theme/down-off@2x.png)
# Help › Getting started in Simple mode (GettingStarted.h), and the release notes and known issues (HelpManual.h): the
# pages in docs, built in.
qt_add_resources(montage_ui "docs" PREFIX "/montage/docs" BASE "${PROJECT_SOURCE_DIR}/docs"
  FILES ${PROJECT_SOURCE_DIR}/docs/getting-started.md ${PROJECT_SOURCE_DIR}/docs/release-notes.md
        ${PROJECT_SOURCE_DIR}/docs/known-issues.md)
# Help › Manual (HelpManual.h): every page of docs/manual and its pictures, built in.
file(GLOB MONTAGE_MANUAL_PAGES CONFIGURE_DEPENDS ${PROJECT_SOURCE_DIR}/docs/manual/*.md
     ${PROJECT_SOURCE_DIR}/docs/manual/pictures/*.jpg)
qt_add_resources(montage_ui "manual" PREFIX "/montage/manual" BASE "${PROJECT_SOURCE_DIR}/docs/manual"
  FILES ${MONTAGE_MANUAL_PAGES})
# Help › About Montage's build line (BuildInfo.h): cmake/BuildInfo.cmake writes BuildInfo.cpp at every build, changed
# only when the commit, compiler, build type or processor is.
set(MONTAGE_BUILD_INFO ${CMAKE_CURRENT_BINARY_DIR}/BuildInfo.cpp)
set(MONTAGE_BUILD_INFO_ARGS -DSOURCE_DIR=${PROJECT_SOURCE_DIR} -DOUTPUT=${MONTAGE_BUILD_INFO}
    "-DCOMPILER=${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}" -DARCH=${CMAKE_SYSTEM_PROCESSOR})
execute_process(COMMAND ${CMAKE_COMMAND} ${MONTAGE_BUILD_INFO_ARGS} -DBUILD_TYPE=${CMAKE_BUILD_TYPE}
                -P ${PROJECT_SOURCE_DIR}/cmake/BuildInfo.cmake)
add_custom_target(montage_build_info
  COMMAND ${CMAKE_COMMAND} ${MONTAGE_BUILD_INFO_ARGS} -DBUILD_TYPE=$<CONFIG> -P ${PROJECT_SOURCE_DIR}/cmake/BuildInfo.cmake
  BYPRODUCTS ${MONTAGE_BUILD_INFO} VERBATIM)
target_sources(montage_ui PRIVATE ${MONTAGE_BUILD_INFO})
add_dependencies(montage_ui montage_build_info)
# Window › Language: the translations in translations/montage_<language>.ts (edited in Qt Linguist), built in as .qm
# files when Qt's lrelease is found, each with how far it is done (cmake/TranslationStatus.cmake).
# `cmake --build build --target montage_lupdate` brings every .ts file up to date with the tr() strings in the source
# (a new language: an empty translations/montage_<language>.ts first; see translations/README.md).
file(GLOB MONTAGE_TS_FILES CONFIGURE_DEPENDS ${PROJECT_SOURCE_DIR}/translations/montage_*.ts)
find_package(Qt6 QUIET COMPONENTS LinguistTools)
if(TARGET Qt6::lrelease)
  set(MONTAGE_LRELEASE $<TARGET_FILE:Qt6::lrelease>)
  set(MONTAGE_LUPDATE $<TARGET_FILE:Qt6::lupdate>)
else()
  set(_qt_bins "${QT6_INSTALL_PREFIX}/${QT6_INSTALL_BINS}" "${QT6_INSTALL_PREFIX}/${QT6_INSTALL_LIBEXECS}" /usr/lib/qt6/bin)
  find_program(MONTAGE_LRELEASE NAMES lrelease-qt6 lrelease HINTS ${_qt_bins})
  find_program(MONTAGE_LUPDATE NAMES lupdate-qt6 lupdate HINTS ${_qt_bins})
endif()
if(MONTAGE_LRELEASE AND MONTAGE_TS_FILES)
  set(_qm_files)
  file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/i18n)
  foreach(ts ${MONTAGE_TS_FILES})
    get_filename_component(_name ${ts} NAME_WE)
    set(qm ${CMAKE_CURRENT_BINARY_DIR}/i18n/${_name}.qm)
    set(status ${CMAKE_CURRENT_BINARY_DIR}/i18n/${_name}.status)
    add_custom_command(OUTPUT ${qm} COMMAND ${MONTAGE_LRELEASE} -silent ${ts} -qm ${qm} DEPENDS ${ts} VERBATIM)
    add_custom_command(OUTPUT ${status} COMMAND ${CMAKE_COMMAND} -DTS=${ts} -DOUT=${status} -P ${PROJECT_SOURCE_DIR}/cmake/TranslationStatus.cmake
      DEPENDS ${ts} ${PROJECT_SOURCE_DIR}/cmake/TranslationStatus.cmake VERBATIM)
    list(APPEND _qm_files ${qm} ${status})
  endforeach()
  qt_add_resources(montage_ui "translations" PREFIX "/montage/i18n" BASE "${CMAKE_CURRENT_BINARY_DIR}/i18n" FILES ${_qm_files})
  list(LENGTH MONTAGE_TS_FILES _ts_count)
  message(STATUS "Translations: ${_ts_count}")
elseif(MONTAGE_TS_FILES)
  message(STATUS "Translations: off (Qt's lrelease was not found; Montage is in English)")
endif()
if(MONTAGE_LUPDATE)
  add_custom_target(montage_lupdate
    COMMAND ${MONTAGE_LUPDATE} -silent -locations none -no-obsolete ${PROJECT_SOURCE_DIR}/src -ts ${MONTAGE_TS_FILES}
    WORKING_DIRECTORY ${PROJECT_SOURCE_DIR} VERBATIM)
endif()
target_compile_options(montage_ui PRIVATE
  $<$<CXX_COMPILER_ID:GNU,Clang>:-Wall -Wextra -Wno-unused-parameter>)
# The HDR viewer (HdrSurface.h): Qt's RHI and its HDR swap chain information, from Qt 6.7 (a private module, which
# Qt 6.9 and later only load when asked for by name). Older Qt builds show HDR tone mapped to SDR, as before.
if(Qt6_VERSION VERSION_GREATER_EQUAL 6.7)
  if(NOT TARGET Qt6::GuiPrivate)
    set(QT_NO_PRIVATE_MODULE_WARNING ON)
    find_package(Qt6 QUIET COMPONENTS GuiPrivate)
  endif()
  if(TARGET Qt6::GuiPrivate)
    target_link_libraries(montage_ui PRIVATE Qt6::GuiPrivate)
    target_compile_definitions(montage_ui PUBLIC MONTAGE_HDR_VIEWER)
    if(WIN32)
      target_link_libraries(montage_ui PRIVATE dxgi)  # the viewer's own display, asked directly
    endif()
    message(STATUS "HDR viewer: on (Qt ${Qt6_VERSION})")
    # Linux: the surface described to the Wayland compositor through its colour management (WaylandColor.h), the
    # client code generated by wayland-scanner from wayland-protocols' color-management-v1 (1.41 or later; found by
    # pkg-config, or its data directory given as MONTAGE_WAYLAND_PROTOCOLS_DIR). Without them Qt's own handling is
    # used from Qt 6.10.2 (no mastering light, nothing read back), and before that HDR is shown tone mapped to SDR.
    # MONTAGE_WAYLAND_BINDING=OFF leaves Montage's binding out where it could be built, for Qt's own handling.
    if(UNIX AND NOT APPLE)
      set(MONTAGE_WAYLAND_PROTOCOLS_DIR "" CACHE PATH "wayland-protocols' data directory (1.41 or later), if pkg-config does not find it")
      option(MONTAGE_WAYLAND_BINDING "The HDR viewer's own binding of Wayland's colour management; off, Qt's own is used (Qt 6.10.2 or later)" ON)
      pkg_check_modules(WAYLAND_CLIENT QUIET IMPORTED_TARGET GLOBAL wayland-client)
      pkg_check_modules(WAYLAND_SCANNER QUIET wayland-scanner)
      set(_wp_dir "${MONTAGE_WAYLAND_PROTOCOLS_DIR}")
      if(NOT _wp_dir)
        pkg_check_modules(WAYLAND_PROTOCOLS QUIET wayland-protocols>=1.41)
        if(WAYLAND_PROTOCOLS_FOUND)
          pkg_get_variable(_wp_dir wayland-protocols pkgdatadir)
        endif()
      endif()
      set(_cm_xml "${_wp_dir}/staging/color-management/color-management-v1.xml")
      set(_scanner "")
      if(WAYLAND_SCANNER_FOUND)
        pkg_get_variable(_scanner wayland-scanner wayland_scanner)
      endif()
      if(NOT _scanner)
        find_program(MONTAGE_WAYLAND_SCANNER wayland-scanner)
        set(_scanner "${MONTAGE_WAYLAND_SCANNER}")
      endif()
      if(NOT MONTAGE_WAYLAND_BINDING)
        if(Qt6_VERSION VERSION_GREATER_EQUAL 6.10.2)
          message(STATUS "HDR viewer on Wayland: Qt's colour management (Montage's binding is switched off)")
        else()
          message(STATUS "HDR viewer on Wayland: off (Montage's binding is switched off, and Qt ${Qt6_VERSION} has none: it needs 6.10.2 or later)")
        endif()
      elseif(WAYLAND_CLIENT_FOUND AND _scanner AND _wp_dir AND EXISTS "${_cm_xml}")
        set(_gen ${CMAKE_CURRENT_BINARY_DIR}/wayland)
        file(MAKE_DIRECTORY ${_gen})
        add_custom_command(OUTPUT ${_gen}/color-management-v1-client-protocol.h
          COMMAND ${_scanner} client-header ${_cm_xml} ${_gen}/color-management-v1-client-protocol.h
          DEPENDS ${_cm_xml} VERBATIM)
        add_custom_command(OUTPUT ${_gen}/color-management-v1-protocol.c
          COMMAND ${_scanner} private-code ${_cm_xml} ${_gen}/color-management-v1-protocol.c
          DEPENDS ${_cm_xml} VERBATIM)
        target_sources(montage_ui PRIVATE ${_gen}/color-management-v1-client-protocol.h ${_gen}/color-management-v1-protocol.c)
        target_include_directories(montage_ui PRIVATE ${_gen})
        target_link_libraries(montage_ui PRIVATE PkgConfig::WAYLAND_CLIENT)
        target_compile_definitions(montage_ui PRIVATE MONTAGE_WAYLAND_COLOR)
        message(STATUS "HDR viewer on Wayland: colour management (${_cm_xml})")
      elseif(Qt6_VERSION VERSION_GREATER_EQUAL 6.10.2)
        message(STATUS "HDR viewer on Wayland: Qt's colour management (wayland-client, wayland-scanner or wayland-protocols 1.41 not found)")
      else()
        message(STATUS "HDR viewer on Wayland: off (wayland-client, wayland-scanner or wayland-protocols 1.41 not found)")
      endif()
    endif()
  else()
    message(STATUS "HDR viewer: off (Qt's private GUI module was not found)")
  endif()
else()
  message(STATUS "HDR viewer: off (Qt ${Qt6_VERSION}; it needs 6.7 or later)")
endif()

set(MONTAGE_PACKAGING_DIR ${PROJECT_SOURCE_DIR}/packaging)
set(MONTAGE_APP_SOURCES main.cpp ${MONTAGE_PACKAGING_DIR}/montage.qrc)
if(APPLE)
  set(MONTAGE_ICNS ${MONTAGE_PACKAGING_DIR}/macos/Montage.icns)
  set_source_files_properties(${MONTAGE_ICNS} PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
  list(APPEND MONTAGE_APP_SOURCES ${MONTAGE_ICNS})
elseif(WIN32)
  configure_file(${MONTAGE_PACKAGING_DIR}/windows/montage.rc.in ${CMAKE_CURRENT_BINARY_DIR}/montage.rc @ONLY)
  list(APPEND MONTAGE_APP_SOURCES ${CMAKE_CURRENT_BINARY_DIR}/montage.rc)
endif()

add_executable(montage ${MONTAGE_APP_SOURCES})
target_link_libraries(montage PRIVATE montage_ui)
montage_copy_runtime(montage)
set_target_properties(montage PROPERTIES
  AUTOMOC ON
  AUTORCC ON
  # A Montage.app bundle on macOS, a windowed (no console) montage.exe on Windows.
  MACOSX_BUNDLE ON
  WIN32_EXECUTABLE ON
  MACOSX_BUNDLE_INFO_PLIST ${MONTAGE_PACKAGING_DIR}/macos/Info.plist.in
  MACOSX_BUNDLE_BUNDLE_NAME Montage
  MACOSX_BUNDLE_GUI_IDENTIFIER com.simonlowes.montage
  MACOSX_BUNDLE_ICON_FILE Montage.icns
  MACOSX_BUNDLE_SHORT_VERSION_STRING ${PROJECT_VERSION}
  MACOSX_BUNDLE_BUNDLE_VERSION ${PROJECT_VERSION})
if(APPLE)
  set_target_properties(montage PROPERTIES OUTPUT_NAME Montage)
endif()
install(TARGETS montage RUNTIME DESTINATION bin BUNDLE DESTINATION .)
