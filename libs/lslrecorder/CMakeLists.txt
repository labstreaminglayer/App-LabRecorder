# LSLRecorder::core - pure C++20 recording library (MIT). Must never link Qt or GPL/LGPL code.

# ponytail: static until Phase 4 adds install(EXPORT) for downstream find_package(LSLRecorder).
add_library(lslrecorder STATIC
    src/config.cpp
    src/path_resolver.cpp
    src/recording_session.cpp
    src/remote_control.cpp
    src/stream_selector.cpp
)
add_library(LSLRecorder::core ALIAS lslrecorder)
target_include_directories(lslrecorder PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)
target_link_libraries(lslrecorder PUBLIC LSL::lsl Threads::Threads)
if(WIN32)
    target_link_libraries(lslrecorder PRIVATE ws2_32)
endif()
target_compile_features(lslrecorder PUBLIC cxx_std_20)
set_target_properties(lslrecorder PROPERTIES POSITION_INDEPENDENT_CODE ON)
