#include "ICamera.h"
#ifndef CAMERA_CAPTURE_TEST
#include "ToupTek/common/camera.h"
#endif

#include <iostream>

// 应用层只通过公共接口取帧。每轮结束时释放 Frame，下一轮可复用接收缓冲。
void capture(ICamera& camera) {
    const auto format = camera.format();
    camera.start();

    FrameInfo frame_info;
    constexpr unsigned count = 100;
    std::cerr << "[info] 准备连续采集 " << count << " 帧，每帧最多等待 5000 毫秒。\n";
    for (unsigned i = 0; i < count; ++i) {
        auto frame = camera.acquire(5000);
        // 建议断点：观察 frame.view() 的首地址和有效字节数。不要在帧释放后使用视图。
        frame_info = frame.info;
        if (frame_info.sequence)
            std::cout << "帧序号：" << *frame_info.sequence << '\n';
        if (frame_info.device_timestamp_us)
            std::cout << "时间戳：" << *frame_info.device_timestamp_us << " us\n";
        if (frame_info.exposure_us)
            std::cout << "帧曝光时间：" << *frame_info.exposure_us << " us\n";
        else if (frame_info.exposure_setting_us)
            std::cout << "当前曝光设置（帧未附带曝光）：" << *frame_info.exposure_setting_us << " us\n";
        std::cout << "Frame Pixels: " << std::size_t{format.width} * format.height << '\n';

    }
    camera.stop();


}

// 模拟相机测试复用上面的采集函数，测试程序有自己的 main()。
#ifndef CAMERA_CAPTURE_TEST
int main() try {
    // 默认构造时枚举并打开第一台相机，设备专属操作在这里完成。
    swir::Camera camera;
    std::cout << "SDK Version: " << swir::Camera::sdk_version() << std::endl;
    camera.configure_raw12();

    // 建议断点：观察 camera.is_streaming()。进入 capture 后通过基类引用启动和取帧。
    capture(camera);
    camera.close();
    return 0;
} catch (const std::exception& error) {
    std::cerr << "采集失败：" << error.what() << '\n';
    return 1;
}
#endif
