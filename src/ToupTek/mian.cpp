#include"camera.h"

#include <iostream>

int main() try {
    swir::Camera camera;
    std::cout << "SDK Version: " << camera.sdk_version() << std::endl;

    // 先确认 RAW12 格式和实际分辨率，再按每像素 16 位分配接收缓冲区。
    camera.configure_raw12();
    auto pixels = camera.make_buffer();
    camera.start();

    // 等待一帧，最多 5000 毫秒。取帧后可在 stop() 处观察 pixels 和 frame_info。
    swir::FrameInfo frame_info = camera.wait_frame(pixels, 5000, true);
    camera.stop();
    if (frame_info.sequence) {
        std::cout << "帧序号：" << *frame_info.sequence << '\n';
    }

    if (frame_info.sdk_timestamp_us) {
        std::cout << "时间戳：" << *frame_info.sdk_timestamp_us << " us\n";
    }

    if (frame_info.exposure_us) {
        std::cout << "曝光时间：" << *frame_info.exposure_us << " us\n";
    }
    std::cout << "Frame Pixels: " << pixels.size() << std::endl;
    return 0;
} catch (const std::exception& error) {
    std::cerr << "采集失败：" << error.what() << '\n';
    return 1;
}
