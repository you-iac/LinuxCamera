cmake_minimum_required(VERSION 3.16)
project(LinuxCamera LANGUAGES CXX)

include(CTest)
if(BUILD_TESTING)
    add_executable(camera_frame_test tests/camera_frame.cpp)
    target_compile_features(camera_frame_test PRIVATE cxx_std_17)
    target_include_directories(camera_frame_test PRIVATE src)
    add_test(NAME camera_frame COMMAND camera_frame_test)

    # 用模拟相机验证同一个采集函数，无需厂商头文件和动态库。
    add_executable(camera_entry_test tests/camera_entry.cpp src/mian.cpp)
    target_compile_definitions(camera_entry_test PRIVATE CAMERA_CAPTURE_TEST)
    target_compile_features(camera_entry_test PRIVATE cxx_std_17)
    target_include_directories(camera_entry_test PRIVATE src)
    add_test(NAME camera_entry COMMAND camera_entry_test)
    set_tests_properties(camera_entry PROPERTIES
        PASS_REGULAR_EXPRESSION "帧序号：99" FAIL_REGULAR_EXPRESSION "采集失败")
endif()

option(BUILD_TOUPTEK "Build the ToupCamSDK examples" ON)
if(NOT BUILD_TOUPTEK)
    return()
endif()

#设置SK库根目录 并且其名称为 TOUPCAM_SDK_ROOT
set(TOUPCAM_SDK_ROOT "$ENV{HOME}/.local/opt/toupcam-20260519" CACHE PATH
    "Directory containing the Linux ToupCamSDK")
#判断系统
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
    set(toupcam_library_dir "linux/x64")
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64)$")
    set(toupcam_library_dir "linux/arm64/glibc")
else()
    message(FATAL_ERROR "Unsupported ToupCamSDK architecture: ${CMAKE_SYSTEM_PROCESSOR}")
endif()

#设置头文件和库
set(toupcam_include_dir "${TOUPCAM_SDK_ROOT}/inc")
set(toupcam_library "${TOUPCAM_SDK_ROOT}/${toupcam_library_dir}/libtoupcam.so")
if(NOT EXISTS "${toupcam_include_dir}/toupcam.h" OR NOT EXISTS "${toupcam_library}")
    message(FATAL_ERROR
        "ToupCamSDK files were not found. Set -DTOUPCAM_SDK_ROOT=/path/to/sdk.\n"
        "Expected header: ${toupcam_include_dir}/toupcam.h\n"
        "Expected library: ${toupcam_library}")
endif()


if(BUILD_TESTING)
    # 测试提供模拟 SDK 函数，只使用厂商头文件，不打开真实相机。
    add_executable(swir_exposure_test tests/swir_exposure.cpp)
    target_compile_features(swir_exposure_test PRIVATE cxx_std_17)
    target_include_directories(swir_exposure_test PRIVATE src "${toupcam_include_dir}")
    add_test(NAME swir_exposure COMMAND swir_exposure_test)
endif()

add_executable(swir_capture
    src/ToupTek/swir_capture.cpp
)
set_target_properties(swir_capture PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED YES
    CXX_EXTENSIONS NO
)
target_include_directories(swir_capture PRIVATE "${toupcam_include_dir}")
target_link_libraries(swir_capture PRIVATE "${toupcam_library}")
target_compile_options(swir_capture PRIVATE -Wall -Wextra -Wpedantic -Werror)


add_executable(mian src/mian.cpp)
target_compile_features(mian PRIVATE cxx_std_17)
target_include_directories(mian PRIVATE "${toupcam_include_dir}")
target_link_libraries(mian PRIVATE "${toupcam_library}")
target_compile_options(mian PRIVATE -Wall -Wextra -Wpedantic)
