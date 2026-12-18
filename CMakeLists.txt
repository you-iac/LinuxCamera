cmake_minimum_required(VERSION 3.16)
project(LinuxCamera LANGUAGES CXX)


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


add_executable(mian
    src/ToupTek/mian.cpp
)
target_include_directories(mian PRIVATE "${toupcam_include_dir}")
target_link_libraries(mian PRIVATE "${toupcam_library}")
target_compile_options(mian PRIVATE -Wall -Wextra -Wpedantic)
target_include_directories(mian PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src/ToupTek/common")