# Copyright 2026 Ib Helmer Nielsen
# SPDX-License-Identifier: Apache-2.0
cmake_minimum_required(VERSION 3.16)
project(cross_espnow VERSION 0.1.0 LANGUAGES CXX)
include(GNUInstallDirs)
include(CTest)
find_package(Threads REQUIRED)
add_library(cross_espnow STATIC src/frame.cpp src/raw.cpp src/serial.cpp)
add_library(cross_espnow::cross_espnow ALIAS cross_espnow)
target_compile_features(cross_espnow PUBLIC cxx_std_17)
target_include_directories(cross_espnow PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
target_link_libraries(cross_espnow PUBLIC Threads::Threads)
if(MSVC)
    target_compile_options(cross_espnow PRIVATE /W4 /permissive-)
else()
    target_compile_options(cross_espnow PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_executable(espnow-cli examples/espnow_cli.cpp)
target_link_libraries(espnow-cli PRIVATE cross_espnow)
if(BUILD_TESTING)
    add_executable(test_codec tests/test_codec.cpp)
    target_link_libraries(test_codec PRIVATE cross_espnow)
    add_test(NAME codec COMMAND test_codec)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        add_executable(test_serial tests/test_serial.cpp)
        target_link_libraries(test_serial PRIVATE cross_espnow)
        add_test(NAME serial COMMAND test_serial)
        set_tests_properties(serial PROPERTIES TIMEOUT 15)
    endif()
endif()
install(TARGETS cross_espnow espnow-cli EXPORT cross_espnowTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR} RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
include(CMakePackageConfigHelpers)
write_basic_package_version_file("${CMAKE_CURRENT_BINARY_DIR}/cross_espnowConfigVersion.cmake"
    VERSION ${PROJECT_VERSION} COMPATIBILITY SameMajorVersion)
configure_package_config_file(cmake/cross_espnowConfig.cmake.in
    "${CMAKE_CURRENT_BINARY_DIR}/cross_espnowConfig.cmake"
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/cross_espnow)
install(EXPORT cross_espnowTargets NAMESPACE cross_espnow:: DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/cross_espnow)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/cross_espnowConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/cross_espnowConfigVersion.cmake"
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/cross_espnow)
install(FILES LICENSE NOTICE DESTINATION ${CMAKE_INSTALL_DATADIR}/cross_espnow)
