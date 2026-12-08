cmake_minimum_required(VERSION 3.16)

execute_process(
    COMMAND git describe --tags --dirty --always
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    OUTPUT_VARIABLE OASIS_FIRMWARE_VERSION
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET
    RESULT_VARIABLE _oasis_git_result
)
if(NOT _oasis_git_result EQUAL 0 OR OASIS_FIRMWARE_VERSION STREQUAL "")
    set(OASIS_FIRMWARE_VERSION "unknown")
endif()
message(STATUS "OASIS firmware version: ${OASIS_FIRMWARE_VERSION}")
set(PROJECT_VER "${OASIS_FIRMWARE_VERSION}")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(firmware)
