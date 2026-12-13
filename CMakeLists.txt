# =============================================================================
# LabRecorder - CMakeLists.txt
# =============================================================================
# Record and write LabStreamingLayer streams to an XDF file.
# =============================================================================

cmake_minimum_required(VERSION 3.28)

# CMP0177: install() DESTINATION paths are normalized (CMake 3.31+)
if(POLICY CMP0177)
    cmake_policy(SET CMP0177 NEW)
endif()

# Without this, binaries need the macOS version of the build machine. 12.0 is Qt 6.8's minimum.
set(CMAKE_OSX_DEPLOYMENT_TARGET "12.0" CACHE STRING "Minimum macOS version")

# Keep the fallback current when tagging releases: source archives have no .git.
include(cmake/ProjectVersion.cmake)
labrecorder_version_from_git(LABRECORDER_VERSION LABRECORDER_VERSION_FULL FALLBACK "1.18.0")

project(LabRecorder
    VERSION ${LABRECORDER_VERSION}
    DESCRIPTION "Record and write LabStreamingLayer streams to an XDF file"
    HOMEPAGE_URL "https://github.com/labstreaminglayer/App-LabRecorder/"
    LANGUAGES C CXX
)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# =============================================================================
# Build Options
# =============================================================================
# Off when this project is added to another one with add_subdirectory or FetchContent.
option(LABRECORDER_BUILD_GUI "Build the GUI application (requires Qt6)" ${PROJECT_IS_TOP_LEVEL})
option(LABRECORDER_INSTALL_DEV
    "Also install LSLRecorder::core and ::xdf (headers, static libraries, CMake package) for find_package(LSLRecorder)" OFF)

# =============================================================================
# LSL Discovery Options
# =============================================================================
# Priority 1: Build from local source (for parallel liblsl development)
set(LSL_SOURCE_DIR "" CACHE PATH "Path to liblsl source directory")

# Priority 2: Use explicit installation path
set(LSL_INSTALL_ROOT "" CACHE PATH "Path to installed liblsl")

# Priority 3: System installation (searched automatically)

# Priority 4: Fetch from GitHub if not found
option(LSL_FETCH_IF_MISSING "Fetch liblsl from GitHub if not found locally" ON)
set(LSL_FETCH_REF "v1.18.0.b11" CACHE STRING "liblsl git ref to fetch (tag, branch, or commit)")

# =============================================================================
# Find/Fetch liblsl
# =============================================================================
if(LSL_SOURCE_DIR)
    # Priority 1: Build from local source (parallel development)
    if(NOT EXISTS "${LSL_SOURCE_DIR}/CMakeLists.txt")
        message(FATAL_ERROR "LSL_SOURCE_DIR set to '${LSL_SOURCE_DIR}' but no CMakeLists.txt found there")
    endif()
    message(STATUS "Using local liblsl source: ${LSL_SOURCE_DIR}")
    add_subdirectory("${LSL_SOURCE_DIR}" liblsl_bin EXCLUDE_FROM_ALL)
    if(NOT TARGET LSL::lsl)
        add_library(LSL::lsl ALIAS lsl)
    endif()
    set(LSL_FOUND TRUE)
    include("${LSL_SOURCE_DIR}/cmake/LSLCMake.cmake")
else()
    # Priority 2 & 3: Try to find installed liblsl
    set(_lsl_hints)
    if(LSL_INSTALL_ROOT)
        list(APPEND _lsl_hints "${LSL_INSTALL_ROOT}")
    endif()
    # Common development layout hints (including CLion cmake-build-* directories)
    string(TOLOWER "${CMAKE_BUILD_TYPE}" _build_type_lower)
    if(NOT _build_type_lower)
        set(_build_type_lower "release")
    endif()
    if(MSVC)
        set(_clion_build_dir "cmake-build-${_build_type_lower}-visual-studio")
    else()
        set(_clion_build_dir "cmake-build-${_build_type_lower}")
    endif()
    foreach(_root IN ITEMS "../liblsl" "../../LSL/liblsl")
        foreach(_build IN ITEMS "build" "${_clion_build_dir}")
            list(APPEND _lsl_hints "${CMAKE_CURRENT_LIST_DIR}/${_root}/${_build}/install")
        endforeach()
    endforeach()

    set(_lsl_suffixes
        share/LSL
        lib/cmake/LSL
        cmake
        Frameworks/lsl.framework/Resources/CMake  # macOS framework layout
    )

    # First try: Search only in hints (prefer local builds over system)
    find_package(LSL QUIET
        HINTS ${_lsl_hints}
        PATH_SUFFIXES ${_lsl_suffixes}
        NO_DEFAULT_PATH
    )

    # Second try: Search system paths if not found in hints
    if(NOT LSL_FOUND)
        find_package(LSL QUIET
            PATH_SUFFIXES ${_lsl_suffixes}
        )
    endif()

    if(LSL_FOUND)
        message(STATUS "Found installed liblsl: ${LSL_DIR}")
        include("${LSL_DIR}/LSLCMake.cmake")
    elseif(LSL_FETCH_IF_MISSING)
        # Priority 4: Fetch from GitHub
        message(STATUS "liblsl not found locally, fetching ${LSL_FETCH_REF} from GitHub...")
        include(FetchContent)
        # Disable liblsl extras we don't need
        set(LSL_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
        set(LSL_BUILD_TESTING OFF CACHE BOOL "" FORCE)
        # EXCLUDE_FROM_ALL prevents liblsl's install rules from running
        FetchContent_Declare(liblsl
            GIT_REPOSITORY https://github.com/sccn/liblsl.git
            GIT_TAG ${LSL_FETCH_REF}
            GIT_SHALLOW ON
            EXCLUDE_FROM_ALL
        )
        FetchContent_MakeAvailable(liblsl)
        if(NOT TARGET LSL::lsl)
            add_library(LSL::lsl ALIAS lsl)
        endif()
        set(LSL_FOUND TRUE)
        include("${liblsl_SOURCE_DIR}/cmake/LSLCMake.cmake")
        message(STATUS "liblsl fetched and configured")
    else()
        message(FATAL_ERROR
            "liblsl not found. Options:\n"
            "  1. Set LSL_SOURCE_DIR to liblsl source directory\n"
            "  2. Set LSL_INSTALL_ROOT to installed liblsl location\n"
            "  3. Install liblsl system-wide\n"
            "  4. Enable LSL_FETCH_IF_MISSING=ON to auto-fetch from GitHub"
        )
    endif()
endif()

# =============================================================================
# Qt6 (for GUI build only)
# =============================================================================
# AUTOMOC/AUTOUIC/AUTORCC are enabled per GUI target below so Qt tooling never touches
# liblslrecorder, xdfwriter or LabRecorderCLI.
if(LABRECORDER_BUILD_GUI)
    find_package(Qt6 REQUIRED COMPONENTS Core Widgets)

    # macOS: Work around deprecated AGL framework issue in some Qt6 builds
    if(APPLE AND TARGET WrapOpenGL::WrapOpenGL)
        get_target_property(_wrap_gl_libs WrapOpenGL::WrapOpenGL INTERFACE_LINK_LIBRARIES)
        if(_wrap_gl_libs)
            list(FILTER _wrap_gl_libs EXCLUDE REGEX ".*AGL.*")
            set_target_properties(WrapOpenGL::WrapOpenGL PROPERTIES INTERFACE_LINK_LIBRARIES "${_wrap_gl_libs}")
        endif()
    endif()
endif()

# =============================================================================
# Common Dependencies
# =============================================================================
find_package(Threads REQUIRED)

# =============================================================================
# RPATH Configuration (must be set before targets are created)
# =============================================================================
LSL_configure_rpath()
if(UNIX AND NOT APPLE)
    # The packages install liblsl privately, so it can't clash with a liblsl package (#143).
    include(GNUInstallDirs)
    list(APPEND CMAKE_INSTALL_RPATH "$ORIGIN/../${CMAKE_INSTALL_LIBDIR}/${PROJECT_NAME}")
endif()

# =============================================================================
# Targets
# =============================================================================

# xdfwriter library
add_subdirectory(xdfwriter)

# liblslrecorder core library (pure C++20, no Qt)
add_subdirectory(libs/lslrecorder)
add_subdirectory(libs/writer_xdf)

# GUI application
if(LABRECORDER_BUILD_GUI)
    qt_add_executable(${PROJECT_NAME} MACOSX_BUNDLE WIN32
        src/main.cpp
        src/mainwindow.cpp
        src/mainwindow.h
        src/mainwindow.ui
        res/LabRecorder.qrc
    )
    if(WIN32)
        target_sources(${PROJECT_NAME} PRIVATE res/LabRecorder.rc)
    elseif(APPLE)
        target_sources(${PROJECT_NAME} PRIVATE res/LabRecorder.icns)
        set_source_files_properties(res/LabRecorder.icns PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
    endif()

    target_link_libraries(${PROJECT_NAME} PRIVATE
        LSLRecorder::xdf
        Qt6::Core
        Qt6::Widgets
        Threads::Threads
        LSL::lsl
    )

    # Build explicitly with --target teststreamselection; uses the actual GUI code.
    add_executable(teststreamselection EXCLUDE_FROM_ALL
        src/test_stream_selection.cpp
        src/mainwindow.cpp
        src/mainwindow.h
        src/mainwindow.ui
    )
    target_link_libraries(teststreamselection PRIVATE
        LSLRecorder::xdf Qt6::Core Qt6::Widgets Threads::Threads LSL::lsl
    )
    set_target_properties(${PROJECT_NAME} teststreamselection PROPERTIES
        AUTOMOC ON AUTOUIC ON AUTORCC ON
    )

    # macOS bundle configuration
    if(APPLE)
        set(MACOSX_BUNDLE_GUI_IDENTIFIER "com.labstreaminglayer.${PROJECT_NAME}")
        set(MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}")
        set(MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}")
        set(MACOSX_BUNDLE_ICON_FILE LabRecorder.icns)
    endif()
endif()

# CLI application
add_executable(${PROJECT_NAME}CLI
    src/clirecorder.cpp
    src/cli_options.cpp
)
target_link_libraries(${PROJECT_NAME}CLI PRIVATE
    LSLRecorder::xdf
    Threads::Threads
    LSL::lsl
)

# =============================================================================
# Tests (pure C++, no Qt): ctest --test-dir build -C Release
# =============================================================================
if(PROJECT_IS_TOP_LEVEL)
    enable_testing()
    foreach(_test IN ITEMS path_resolver config remote_control)
        add_executable(test_${_test} tests/unit/test_${_test}.cpp)
        target_link_libraries(test_${_test} PRIVATE LSLRecorder::core)
        add_test(NAME ${_test} COMMAND test_${_test})
    endforeach()
    add_executable(test_cli_options tests/unit/test_cli_options.cpp src/cli_options.cpp)
    target_link_libraries(test_cli_options PRIVATE LSLRecorder::core)
    target_include_directories(test_cli_options PRIVATE src)
    add_test(NAME cli_options COMMAND test_cli_options)
    add_executable(test_xdf_writer tests/writer/test_xdf_writer.cpp)
    target_link_libraries(test_xdf_writer PRIVATE LSLRecorder::xdf)
    target_include_directories(test_xdf_writer PRIVATE tests/unit)
    add_test(NAME xdf_writer COMMAND test_xdf_writer)
    # Real liblsl outlets in-process; recording_session takes ~15 s.
    foreach(_test IN ITEMS recording_session stream_selector)
        add_executable(test_${_test} tests/session/test_${_test}.cpp)
        target_link_libraries(test_${_test} PRIVATE LSLRecorder::core)
        target_include_directories(test_${_test} PRIVATE tests/unit)
        add_test(NAME ${_test} COMMAND test_${_test})
        set_tests_properties(${_test} PROPERTIES TIMEOUT 120)
        if(WIN32)
            set_tests_properties(${_test} PROPERTIES
                ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:LSL::lsl>")
        endif()
    endforeach()
endif()

# =============================================================================
# Copy config file to build directory for testing
# =============================================================================
if(LABRECORDER_BUILD_GUI)
    add_custom_command(TARGET ${PROJECT_NAME} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/${PROJECT_NAME}.cfg"
            "$<TARGET_FILE_DIR:${PROJECT_NAME}>"
    )
endif()
add_custom_command(TARGET ${PROJECT_NAME}CLI POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_CURRENT_SOURCE_DIR}/${PROJECT_NAME}.cfg"
        "$<TARGET_FILE_DIR:${PROJECT_NAME}CLI>"
)

# Installing and packaging the applications is for a top-level build only.
if(PROJECT_IS_TOP_LEVEL)
# =============================================================================
# Installation
# =============================================================================
include(GNUInstallDirs)

# Platform-specific install directories
if(WIN32)
    set(INSTALL_BINDIR ".")
    set(INSTALL_LIBDIR ".")
    set(INSTALL_DATADIR ".")
elseif(APPLE)
    set(INSTALL_BINDIR ".")
    set(INSTALL_LIBDIR ".")
    set(INSTALL_DATADIR ".")
else()
    # Linux: use standard FHS layout
    set(INSTALL_BINDIR "${CMAKE_INSTALL_BINDIR}")
    set(INSTALL_LIBDIR "${CMAKE_INSTALL_LIBDIR}/${PROJECT_NAME}")
    set(INSTALL_DATADIR "${CMAKE_INSTALL_DATADIR}/${PROJECT_NAME}")
endif()

# =============================================================================
# find_package(LSLRecorder) for other C++ projects
# =============================================================================
if(LABRECORDER_INSTALL_DEV)
    get_target_property(_lsl_imported LSL::lsl IMPORTED)
    if(NOT _lsl_imported)
        message(FATAL_ERROR "LABRECORDER_INSTALL_DEV needs an installed liblsl (set LSL_INSTALL_ROOT); "
            "the package refers to it with find_package(LSL)")
    endif()
    set(_cmake_dest "${CMAKE_INSTALL_LIBDIR}/cmake/LSLRecorder")
    set_target_properties(lslrecorder PROPERTIES EXPORT_NAME core)
    set_target_properties(lslrecorder_xdf PROPERTIES EXPORT_NAME xdf)
    install(TARGETS lslrecorder lslrecorder_xdf xdfwriter EXPORT LSLRecorderTargets
        ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
        LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}"
        RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
    )
    install(DIRECTORY libs/lslrecorder/include/ libs/writer_xdf/include/
        DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
    install(EXPORT LSLRecorderTargets NAMESPACE LSLRecorder:: DESTINATION "${_cmake_dest}")
    # xdfwriter is linked privately but static, so its Boost dependencies reach the consumer.
    set(LSLRECORDER_BOOST_COMPONENTS "")
    if(LABRECORDER_XDFZ)
        set(LSLRECORDER_BOOST_COMPONENTS iostreams)
        if(WIN32)
            list(APPEND LSLRECORDER_BOOST_COMPONENTS zlib)
        endif()
    endif()
    set(LSLRECORDER_NEEDS_BOOST ${LABRECORDER_XDFZ})
    if(LABRECORDER_BOOST_TYPE_CONVERSIONS)
        set(LSLRECORDER_NEEDS_BOOST ON)
    endif()
    include(CMakePackageConfigHelpers)
    configure_package_config_file(cmake/LSLRecorderConfig.cmake.in
        "${CMAKE_CURRENT_BINARY_DIR}/LSLRecorderConfig.cmake" INSTALL_DESTINATION "${_cmake_dest}")
    write_basic_package_version_file("${CMAKE_CURRENT_BINARY_DIR}/LSLRecorderConfigVersion.cmake"
        VERSION ${PROJECT_VERSION} COMPATIBILITY SameMajorVersion)
    install(FILES "${CMAKE_CURRENT_BINARY_DIR}/LSLRecorderConfig.cmake"
        "${CMAKE_CURRENT_BINARY_DIR}/LSLRecorderConfigVersion.cmake" DESTINATION "${_cmake_dest}")
endif()

# Install CLI
install(TARGETS ${PROJECT_NAME}CLI
    RUNTIME DESTINATION "${INSTALL_BINDIR}"
)

# Install GUI
if(LABRECORDER_BUILD_GUI)
    install(TARGETS ${PROJECT_NAME}
        RUNTIME DESTINATION "${INSTALL_BINDIR}"
        BUNDLE DESTINATION "${INSTALL_BINDIR}"
    )
    if(UNIX AND NOT APPLE)
        install(FILES res/LabRecorder.desktop DESTINATION "${CMAKE_INSTALL_DATADIR}/applications")
        install(FILES res/LabRecorder.png DESTINATION "${CMAKE_INSTALL_DATADIR}/icons/hicolor/256x256/apps")
    endif()
endif()

# Install auxiliary files
set(_config_dest "${INSTALL_DATADIR}")
if(APPLE AND LABRECORDER_BUILD_GUI)
    set(_config_dest "${INSTALL_BINDIR}/${PROJECT_NAME}.app/Contents/MacOS")
endif()
install(FILES
    ${PROJECT_NAME}.cfg
    LICENSE
    README.md
    DESTINATION "${_config_dest}"
)

# =============================================================================
# Bundle liblsl with the application
# =============================================================================
if(APPLE)
    # macOS: Install framework to GUI bundle and CLI Frameworks directory
    if(LABRECORDER_BUILD_GUI)
        LSL_install_liblsl(
            FRAMEWORK_DESTINATION "${INSTALL_BINDIR}/${PROJECT_NAME}.app/Contents/Frameworks"
        )
    endif()
    LSL_install_liblsl(FRAMEWORK_DESTINATION "Frameworks")
else()
    # Windows/Linux: Single install location for all targets
    LSL_install_liblsl(DESTINATION "${INSTALL_LIBDIR}")
endif()

# =============================================================================
# Qt Deployment
# =============================================================================
if(LABRECORDER_BUILD_GUI)
    LSL_deploy_qt(TARGET "${PROJECT_NAME}" DESTINATION "${INSTALL_BINDIR}")
endif()

# =============================================================================
# MinGW Runtime Deployment
# =============================================================================
LSL_install_mingw_runtime(DESTINATION "${INSTALL_BINDIR}")

# =============================================================================
# macOS: Code Sign
# =============================================================================
if(APPLE)
    if(LABRECORDER_BUILD_GUI)
        LSL_codesign(
            TARGET "${PROJECT_NAME}"
            DESTINATION "${INSTALL_BINDIR}"
            ENTITLEMENTS "${CMAKE_CURRENT_SOURCE_DIR}/app.entitlements"
            BUNDLE
        )
    endif()

    LSL_codesign(
        TARGET "${PROJECT_NAME}CLI"
        DESTINATION "${INSTALL_BINDIR}"
        ENTITLEMENTS "${CMAKE_CURRENT_SOURCE_DIR}/app.entitlements"
        FRAMEWORK "Frameworks/lsl.framework"
    )
endif()

# =============================================================================
# CPack Configuration
# =============================================================================
LSL_get_target_arch()
LSL_get_os_name()

set(CPACK_PACKAGE_NAME "${PROJECT_NAME}")
set(CPACK_PACKAGE_VERSION "${LABRECORDER_VERSION_FULL}")
set(CPACK_PACKAGE_VENDOR "Labstreaminglayer")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "${PROJECT_DESCRIPTION}")
set(CPACK_PACKAGE_HOMEPAGE_URL "${PROJECT_HOMEPAGE_URL}")
set(CPACK_RESOURCE_FILE_LICENSE "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE")
set(CPACK_RESOURCE_FILE_README "${CMAKE_CURRENT_SOURCE_DIR}/README.md")
set(CPACK_PACKAGE_FILE_NAME "${PROJECT_NAME}-${LABRECORDER_VERSION_FULL}-${LSL_OS}_${LSL_ARCH}")
set(CPACK_STRIP_FILES ON)

if(WIN32)
    set(CPACK_GENERATOR ZIP)
    set(CPACK_WIX_UPGRADE_GUID "ee28a351-3b27-4c2b-8b48-259c87d1b1b4")
elseif(APPLE)
    set(CPACK_GENERATOR TGZ)
    set(CPACK_DMG_VOLUME_NAME "${PROJECT_NAME}")
else()
    set(CPACK_GENERATOR DEB TGZ)
    # Debian prereleases must sort before the corresponding stable release.
    string(REGEX REPLACE
        "^([0-9]+\\.[0-9]+\\.[0-9]+)[.-]?((alpha|beta|rc|a|b)[0-9]+)$"
        "\\1~\\2" CPACK_DEBIAN_PACKAGE_VERSION "${LABRECORDER_VERSION_FULL}")
    set(CPACK_DEBIAN_PACKAGE_MAINTAINER "LabStreamingLayer Developers")
    set(CPACK_DEBIAN_PACKAGE_SECTION "science")
    set(CPACK_DEBIAN_PACKAGE_PRIORITY "optional")
    set(CPACK_DEBIAN_FILE_NAME "${CPACK_PACKAGE_FILE_NAME}.deb")
    # Dependencies come from the libraries the binaries link, so the package must be built
    # against the distribution's own Qt (#143).
    set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
    if(LABRECORDER_BUILD_GUI)
        # Loaded at run time, so dpkg-shlibdeps can't see them; Ubuntu 22.04 doesn't pull them in.
        set(CPACK_DEBIAN_PACKAGE_DEPENDS "qt6-qpa-plugins")
    endif()
    set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS_PRIVATE_DIRS "${CMAKE_INSTALL_PREFIX}/${INSTALL_LIBDIR}")
endif()

include(CPack)
endif() # PROJECT_IS_TOP_LEVEL
