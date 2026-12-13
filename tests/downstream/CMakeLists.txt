# A separate project using LSLRecorder the two supported ways:
#   cmake -S tests/downstream -B build-ds -DCMAKE_PREFIX_PATH="<LSLRecorder prefix>;<liblsl prefix>"
#   cmake -S tests/downstream -B build-ds -DLABRECORDER_SOURCE_DIR=<this repository>
cmake_minimum_required(VERSION 3.28)
project(lslrecorder_downstream CXX)

set(LABRECORDER_SOURCE_DIR "" CACHE PATH "Use this LabRecorder source tree instead of find_package")
if(LABRECORDER_SOURCE_DIR)
    add_subdirectory("${LABRECORDER_SOURCE_DIR}" labrecorder EXCLUDE_FROM_ALL)
else()
    find_package(LSLRecorder REQUIRED)
endif()

add_executable(downstream main.cpp)
target_link_libraries(downstream PRIVATE LSLRecorder::core LSLRecorder::xdf)
