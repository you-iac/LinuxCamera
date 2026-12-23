#include "ToupTek/common/camera.h"

#include <iostream>
#include <stdexcept>

// 用厂商头文件声明的接口模拟相机。初始为手动曝光，便于核对关闭后的恢复值。
namespace {
Toupcam_t device{};
int mode = 0;
unsigned setting = 12000;
unsigned flags = 3;
unsigned reads = 0;
bool fail_read = false;
bool fail_auto = false;
bool fail_start = false;
bool streaming = false;

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}
} // namespace

HToupcam Toupcam_Open(const char*) { return &device; }
void Toupcam_Close(HToupcam) {}
HRESULT Toupcam_put_Option(HToupcam, unsigned, int) { return 0; }
HRESULT Toupcam_get_RawFormat(HToupcam, unsigned* code, unsigned* bits) {
    *code = 0x59595959;
    *bits = 12;
    return 0;
}
HRESULT Toupcam_get_FinalSize(HToupcam, int* width, int* height) {
    *width = 2;
    *height = 1;
    return 0;
}
HRESULT Toupcam_get_ExpTimeRange(HToupcam, unsigned* low, unsigned* high, unsigned* initial) {
    *low = 10;
    *high = 50000;
    *initial = 10000;
    return 0;
}
HRESULT Toupcam_get_AutoExpoEnable(HToupcam, int* value) { *value = mode; return 0; }
HRESULT Toupcam_put_AutoExpoEnable(HToupcam, int value) {
    if (fail_auto && value == 1) return -1;
    mode = value;
    return 0;
}
HRESULT Toupcam_get_ExpoTime(HToupcam, unsigned* value) {
    ++reads;
    *value = setting;
    return fail_read ? -1 : 0;
}
HRESULT Toupcam_put_ExpoTime(HToupcam, unsigned value) { setting = value; return 0; }
HRESULT Toupcam_StartPullModeWithCallback(HToupcam, PTOUPCAM_EVENT_CALLBACK, void*) {
    if (fail_start) return -1;
    streaming = true;
    return 0;
}
HRESULT Toupcam_Stop(HToupcam) { streaming = false; return 0; }
HRESULT Toupcam_WaitImageV4(HToupcam, unsigned, void*, int, int, int, ToupcamFrameInfoV4* info) {
    info->v3.width = 2;
    info->v3.height = 1;
    info->v3.flag = flags;
    info->v3.seq = 0;
    info->v3.timestamp = 42;
    info->v3.expotime = 9000; // 故意保留非零值，只有曝光有效位为 1 时才允许读取。
    return 0;
}

int main() try {
    static_assert(swir::Camera::frame_info_mask == 7);
    const ToupcamDeviceV2 camera_info{"Test", "fake-id", nullptr};
    {
        swir::Camera camera(camera_info);
        camera.configure_raw12();
        camera.start();
        require(mode == 1 && streaming, "未配置曝光时应启动连续自动曝光");
        setting = 7500;
        const auto partial = camera.acquire(5000).info;
        require(partial.sequence == 0 && partial.device_timestamp_us == 42 && !partial.exposure_us,
                "flag=3 只能使用序号和时间戳");
        require(partial.exposure_setting_us == 7500, "缺帧曝光时应单独记录当前设置");

        const auto before = reads;
        for (unsigned mask : {7u, 15u}) {
            flags = mask;
            const auto full = camera.acquire(5000).info;
            require(full.sequence == 0 && full.device_timestamp_us == 42 && full.exposure_us == 9000,
                    "额外标志位不应影响低三位的解析");
            require(!full.exposure_setting_us && reads == before, "有帧曝光时不应额外访问设备");
        }
        flags = 0;
        fail_read = true;
        const auto missing = camera.acquire(5000).info;
        require(!missing.sequence && !missing.device_timestamp_us && !missing.exposure_us &&
                !missing.exposure_setting_us && camera.is_streaming(), "可选查询失败后应保留空值并继续");
        fail_read = false;
        flags = 3;
        require(camera.acquire(5000).info.exposure_setting_us == 7500, "曝光查询未恢复");
        camera.close();
        require(!streaming && mode == 0 && setting == 12000, "未恢复初始曝光");
    }
    {
        swir::Camera camera(camera_info);
        camera.configure_raw12();
        camera.set_manual_exposure(10000);
        camera.start();
        require(mode == 0 && setting == 10000, "默认曝光覆盖了手动设置");
        camera.stop();
        camera.start();
        require(mode == 0 && setting == 10000, "重启丢失手动设置");
        camera.restore_exposure();
        camera.stop();
        camera.start();
        require(mode == 1, "恢复后应重新应用默认自动曝光");
    }
    for (bool reject_auto : {true, false}) {
        swir::Camera camera(camera_info);
        camera.configure_raw12();
        fail_auto = reject_auto;
        fail_start = !reject_auto;
        bool failed = false;
        try { camera.start(); } catch (const std::runtime_error&) { failed = true; }
        require(failed && !camera.is_streaming() && !streaming, "曝光或启动失败不应进入采集状态");
        camera.close();
        require(mode == 0 && setting == 12000, "启动失败后应恢复原设置");
    }
    std::cout << "SWIR 曝光检查通过。\n";
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
