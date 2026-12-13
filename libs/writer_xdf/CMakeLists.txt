# LSLRecorder::xdf - XDF backend for lslrecorder::IDataWriter (MIT). Must never link Qt.

# Static, so applications need no extra runtime library; LABRECORDER_INSTALL_DEV installs it.
add_library(lslrecorder_xdf STATIC src/xdf_writer.cpp)
add_library(LSLRecorder::xdf ALIAS lslrecorder_xdf)
target_include_directories(lslrecorder_xdf PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)
target_link_libraries(lslrecorder_xdf PUBLIC LSLRecorder::core PRIVATE xdfwriter)
set_target_properties(lslrecorder_xdf PROPERTIES POSITION_INDEPENDENT_CODE ON)
