cmake_minimum_required(VERSION 3.16)
project(spor_sensor_sdk LANGUAGES CXX)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

option(BUILD_SHARED_LIBS "Build shared libraries instead of static libraries" ON)

add_library(spor_sensor src/control.cpp src/profile.cpp src/stream.cpp src/json.cpp src/ui.cpp src/settings.cpp)
add_library(SporSensorSDK::spor_sensor ALIAS spor_sensor)
target_include_directories(spor_sensor PUBLIC
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
    "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>")
target_compile_features(spor_sensor PUBLIC cxx_std_17)
find_package(Threads REQUIRED)
target_link_libraries(spor_sensor PUBLIC Threads::Threads)
if(WIN32)
    target_link_libraries(spor_sensor PUBLIC ws2_32)
    set_target_properties(spor_sensor PROPERTIES WINDOWS_EXPORT_ALL_SYMBOLS ON)
endif()
if(MSVC)
    target_compile_options(spor_sensor PRIVATE /W4 /permissive-)
else()
    target_compile_options(spor_sensor PRIVATE -Wall -Wextra -Wpedantic)
endif()

install(TARGETS spor_sensor
    EXPORT SporSensorSDKTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
install(DIRECTORY include/spor
    DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}"
    FILES_MATCHING PATTERN "*.hpp")

set(SporSensorSDK_INSTALL_CMAKEDIR "${CMAKE_INSTALL_LIBDIR}/cmake/SporSensorSDK")
configure_package_config_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/SporSensorSDKConfig.cmake.in"
    "${CMAKE_CURRENT_BINARY_DIR}/SporSensorSDKConfig.cmake"
    INSTALL_DESTINATION "${SporSensorSDK_INSTALL_CMAKEDIR}")
install(EXPORT SporSensorSDKTargets
    FILE SporSensorSDKTargets.cmake
    NAMESPACE SporSensorSDK::
    DESTINATION "${SporSensorSDK_INSTALL_CMAKEDIR}")
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/SporSensorSDKConfig.cmake"
    DESTINATION "${SporSensorSDK_INSTALL_CMAKEDIR}")

add_executable(sensor_control examples/sensor_control.cpp)
target_link_libraries(sensor_control PRIVATE spor_sensor)
add_executable(profile_stream examples/profile_stream.cpp)
target_link_libraries(profile_stream PRIVATE spor_sensor)
add_executable(decode_capture examples/decode_capture.cpp)
target_link_libraries(decode_capture PRIVATE spor_sensor)
add_executable(sensor_settings examples/sensor_settings.cpp)
target_link_libraries(sensor_settings PRIVATE spor_sensor)
add_executable(configure_sensor examples/configure_sensor.cpp)
target_link_libraries(configure_sensor PRIVATE spor_sensor)

include(CTest)
if(BUILD_TESTING)
    add_executable(json_test tests/json_test.cpp)
    target_link_libraries(json_test PRIVATE spor_sensor)
    add_test(NAME json_codec COMMAND json_test)
    add_executable(ui_transport_test tests/ui_transport_test.cpp)
    target_link_libraries(ui_transport_test PRIVATE spor_sensor)
    add_test(NAME ui_transport COMMAND ui_transport_test)
    add_executable(settings_test tests/settings_test.cpp)
    target_link_libraries(settings_test PRIVATE spor_sensor)
    add_test(NAME settings COMMAND settings_test)
    add_executable(control_codec_test tests/control_codec_test.cpp)
    target_link_libraries(control_codec_test PRIVATE spor_sensor)
    add_test(NAME control_codec COMMAND control_codec_test)
    add_executable(control_transport_test tests/control_transport_test.cpp)
    target_link_libraries(control_transport_test PRIVATE spor_sensor)
    add_test(NAME control_transport COMMAND control_transport_test)
    add_executable(stream_transport_test tests/stream_transport_test.cpp)
    target_link_libraries(stream_transport_test PRIVATE spor_sensor)
    add_test(NAME stream_transport COMMAND stream_transport_test)
    add_executable(profile_test tests/profile_test.cpp)
    target_link_libraries(profile_test PRIVATE spor_sensor)
    add_test(NAME profile_decoder COMMAND profile_test
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/data/profile-invalid-v2.6.0.2.bin"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/data/profile-finite-v2.6.0.2.bin"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/data/profile-brightness-v2.6.0.2.bin")
endif()
