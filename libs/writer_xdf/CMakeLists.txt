# LSLRecorder::xdf - XDF backend for lslrecorder::IDataWriter (MIT). Must never link Qt.

# ponytail: static until Phase 4 adds install(EXPORT) for downstream find_package(LSLRecorder).
add_library(lslrecorder_xdf STATIC src/xdf_writer.cpp)
add_library(LSLRecorder::xdf ALIAS lslrecorder_xdf)
target_include_directories(lslrecorder_xdf PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)
target_link_libraries(lslrecorder_xdf PUBLIC LSLRecorder::core PRIVATE xdfwriter)
set_target_properties(lslrecorder_xdf PROPERTIES POSITION_INDEPENDENT_CODE ON)
