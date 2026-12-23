#pragma once

#include "../../ICamera.h"
#include "toupcam.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace swir {

// 检查 SDK 返回的 HRESULT。失败时保留调用名称和原始错误码，交给 main() 统一报错。
inline void check(HRESULT result, const char* operation) {
    if (FAILED(result)) {
        std::ostringstream reason;
        reason << operation << " failed: 0x" << std::hex << static_cast<std::uint32_t>(result);
        // 本实验中缺少 USB 设备节点写权限时，启动采集返回这个错误码。
        if (static_cast<std::uint32_t>(result) == 0x80070005u)
            reason << " (check the USB device node's read/write permissions)";
        throw std::runtime_error(reason.str());
    }
}

// 可选查询失败时保留错误码，避免把初始化值 0 当成实测值。
inline bool optional_result(HRESULT result, const char* operation) {
    if (SUCCEEDED(result)) return true;
    std::cerr << "[info] " << operation << " 未读到，错误码 0x" << std::hex
              << static_cast<std::uint32_t>(result) << std::dec << "，跳过该值并继续。\n";
    return false;
}

// 按型号精确匹配，避免多台同型号相机时误选。返回设备记录的副本，列表销毁后仍可用。
// id 和 displayname 随结构体复制，SDK 保证 model 指向的常量在进程内一直有效。
inline ToupcamDeviceV2 select_device(const std::vector<ToupcamDeviceV2>& devices,
                                     std::string_view model_name) {
    const ToupcamDeviceV2* target = nullptr;
    for (const auto& device : devices) {
        if (!device.model || !device.model->name || device.model->name != model_name) continue;
        if (target)
            throw std::runtime_error("several " + std::string(model_name) +
                                     " cameras present; connect one for this lab");
        target = &device;
    }
    if (!target)
        throw std::runtime_error(std::string(model_name) + " missing; use 'list' to check detected models");
    std::cerr << "[info] 已识别到目标相机 " << target->model->name << "。\n";
    return *target;
}

// 数值与 Toupcam_get_AutoExpoEnable 返回的模式一致，便于记录和恢复原设置。
enum class ExposureMode {
    Manual = 0, // 手动曝光，由应用指定曝光时间。
    Auto = 1,   // 连续自动曝光，相机持续调整曝光。
    Once = 2    // 单次自动曝光，相机执行一次自动曝光调节。
};

// 单线程拉取。实验决定取多少帧、是否复制和写盘，Camera 不创建工作线程或保存帧队列。
// configure_raw12() 后可通过 ICamera 取帧，也可用 make_buffer()/wait_frame() 自管接收内存。
class Camera : public ICamera {
public:
    // 默认关注低三位（0x07）。v3.flag 由 SDK 按相机型号和本帧实际情况返回。
    static constexpr unsigned frame_info_mask = TOUPCAM_FRAMEINFO_FLAG_SEQ |
                                                TOUPCAM_FRAMEINFO_FLAG_TIMESTAMP |
                                                TOUPCAM_FRAMEINFO_FLAG_EXPOTIME;

    // 枚举不依赖已打开的相机，可在构造前调用 swir::Camera::enumerate_devices()。
    // SDK 填充最多 TOUPCAM_MAX 条记录，调用者用 devices.size() 取数量。
    // 未发现相机时返回空列表，由各实验决定是否退出或重新枚举。
    static std::vector<ToupcamDeviceV2> enumerate_devices() {
        std::cerr << "[info] 准备枚举相机。\n";
        std::vector<ToupcamDeviceV2> devices(TOUPCAM_MAX);
        const unsigned n = Toupcam_EnumV2(devices.data());
        // 断点 1：查看 n。若 n > 0，展开 devices[0]，比较显示名、id 和 model->name。
        devices.resize(n);
        std::cerr << "[info] SDK 识别到 " << n << " 台相机。\n";
        return devices;
    }

    // 默认按 SDK 本次的枚举顺序选择第一台，不限定型号。委托给下面的构造函数打开。
    Camera() : Camera(first_device()) {}

    // 使用枚举得到的设备 ID 打开指定相机。Open 返回指针，没有 HRESULT 错误码。
    explicit Camera(const ToupcamDeviceV2& device) {
        if (!device.id[0]) throw std::invalid_argument("打开相机需要有效的设备 ID，请重新枚举");
        std::cerr << "[info] 准备打开相机 " << device.displayname << "。\n";
        camera_.reset(Toupcam_Open(device.id));
        // 建议断点：检查 camera_.get()。取得句柄后仍需配置并启动采集。
        if (!camera_) throw std::runtime_error("Toupcam_Open 返回空句柄，请检查设备权限及占用情况");
        std::cerr << "[info] 已取得 SDK 相机句柄。\n";
    }

    Camera(const Camera&) = delete;
    Camera& operator=(const Camera&) = delete;

    // 正常路径显式 close() 可收到停流或恢复曝光的错误。异常路径保留最初的异常。
    ~Camera() override {
        try {
            close();
        } catch (const std::exception& error) {
            std::cerr << "相机清理失败，将释放句柄，请检查设备状态：" << error.what() << '\n';
        }
    }

    static const char* sdk_version() { return Toupcam_Version(); }
    bool is_open() const { return camera_ != nullptr; }
    bool is_streaming() const { return streaming_; }

    // 以下查询无需启动采集。曝光单位均为微秒。
    ExposureRange exposure_range() const {
        ExposureRange range{};
        check(Toupcam_get_ExpTimeRange(handle(), &range.min_us, &range.max_us, &range.default_us),
              "Toupcam_get_ExpTimeRange");
        std::cerr << "[info] 曝光范围 " << range.min_us << "～" << range.max_us
                  << " 微秒，默认 " << range.default_us << " 微秒。\n";
        return range;
    }

    ExposureMode exposure_mode() const {
        int mode = 0;
        check(Toupcam_get_AutoExpoEnable(handle(), &mode), "Toupcam_get_AutoExpoEnable");
        return static_cast<ExposureMode>(mode);
    }

    // 当前设置与帧自身的 exposure_us 可能不同。可选的逐帧查询失败时返回空值。
    unsigned exposure_setting_us() const {
        unsigned value = 0;
        check(Toupcam_get_ExpoTime(handle(), &value), "Toupcam_get_ExpoTime");
        return value;
    }

    std::optional<unsigned> try_exposure_setting_us() const {
        unsigned value = 0;
        if (!optional_result(Toupcam_get_ExpoTime(handle(), &value), "Toupcam_get_ExpoTime"))
            return std::nullopt;
        return value;
    }

    // 显式指定手动曝光后，启动或重启采集都保留该设置。
    void set_manual_exposure(unsigned time_us) {
        const auto range = exposure_range();
        if (time_us < range.min_us || time_us > range.max_us)
            throw std::out_of_range("请求曝光 " + std::to_string(time_us) + " 微秒超出相机范围");
        set_mode(ExposureMode::Manual);
        check(Toupcam_put_ExpoTime(handle(), time_us), "Toupcam_put_ExpoTime");
        const auto setting = exposure_setting_us();
        exposure_configured_ = true;
        std::cerr << "[info] 手动曝光请求 " << time_us << " 微秒，回读 " << setting << " 微秒。\n";
    }

    void set_auto_exposure() {
        set_mode(ExposureMode::Auto);
        exposure_configured_ = true;
        std::cerr << "[info] 已启用连续自动曝光。\n";
    }

    // SDK 模式 0 为非实时，1 为实时，2 为软实时。保留原始查询结果。
    int realtime_mode() const {
        int mode = 0;
        check(Toupcam_get_RealTime(handle(), &mode), "Toupcam_get_RealTime");
        return mode;
    }

    void set_realtime(bool enabled) {
        require_stopped();
        check(Toupcam_put_RealTime(handle(), enabled), "Toupcam_put_RealTime");
        const int actual = realtime_mode();
        if (actual != enabled)
            throw std::runtime_error("实时模式回读不一致，请求 " + std::to_string(enabled)
                                     + "，读到 " + std::to_string(actual));
        std::cerr << "[info] SDK 已确认" << (enabled ? "实时" : "非实时") << "模式。\n";
    }

    // 设置连续采集。任一步失败都使旧布局失效，防止用过期尺寸启动或分配缓冲。
    FrameFormat configure_raw12() {
        require_stopped();
        format_.reset();
        receive_buffer_.reset();
        const auto h = handle();
        check(Toupcam_put_Option(h, TOUPCAM_OPTION_TRIGGER, 0), "Toupcam_put_Option(TRIGGER)");
        std::cerr << "[info] 已设置连续采集。\n";
        check(Toupcam_put_Option(h, TOUPCAM_OPTION_RAW, 1), "Toupcam_put_Option(RAW)");
        std::cerr << "[info] 已启用 RAW 模式。\n";
        check(Toupcam_put_Option(h, TOUPCAM_OPTION_PIXEL_FORMAT, TOUPCAM_PIXELFORMAT_RAW12),
              "Toupcam_put_Option(PIXEL_FORMAT RAW12)");
        std::cerr << "[info] 已设置非打包 RAW12。\n";
        check(Toupcam_put_Option(h, TOUPCAM_OPTION_ZERO_PADDING, 0), "Toupcam_put_Option(ZERO_PADDING)");
        std::cerr << "[info] 已设置高位补零，有效像素值位于低 12 位。\n";

        unsigned fourcc = 0, bits = 0;
        int width = 0, height = 0;
        check(Toupcam_get_RawFormat(h, &fourcc, &bits), "Toupcam_get_RawFormat");
        check(Toupcam_get_FinalSize(h, &width, &height), "Toupcam_get_FinalSize");
        if (fourcc != 0x59595959u /* YYYY */ || bits != 12 || width <= 0 || height <= 0)
            throw std::runtime_error("请检查相机格式，要求单通道 YYYY、12 位有效数据和正的宽高");
        if (static_cast<std::size_t>(width) > std::vector<std::uint16_t>().max_size() / height)
            throw std::length_error("图像尺寸超出帧缓冲容量");
        // 此处已确认非打包 RAW12，WaitImageV4 使用 rowPitch=-1，每行无额外填充。
        const auto stride = static_cast<std::size_t>(width) * sizeof(std::uint16_t);
        format_ = FrameFormat{static_cast<unsigned>(width), static_cast<unsigned>(height),
                              fourcc, PixelFormat::Mono12In16, bits, 16, stride, stride * height};
        std::cerr << "[info] SDK 已确认单通道 YYYY，" << width << " × " << height
                  << "，有效位深 " << bits << " 位，每行 " << format_->stride_bytes() << " 字节。\n";
        return *format_;
    }

    // 查询已确认的布局。返回副本，关闭相机后调用者仍可用它解释像素。
    FrameFormat format() const override { return configured_format(); }

    // 在循环外分配一次。调用者也可以准备多块同样大小的缓冲轮换使用。
    std::vector<std::uint16_t> make_buffer() const {
        const auto& layout = configured_format();
        std::vector<std::uint16_t> pixels(layout.frame_bytes() / sizeof(std::uint16_t));
        std::cerr << "[info] 已分配帧缓冲 " << layout.frame_bytes() << " 字节。\n";
        return pixels;
    }

    // 空回调表示由调用者主动等待图像。启动成功后才修改 streaming_。
    void start() override {
        require_stopped();
        if (!format_) throw std::logic_error("启动前请先调用 configure_raw12()");
        // 在启动前最后决定默认值，允许调用者在配置 RAW12 前后指定曝光。
        if (!exposure_configured_) {
            std::cerr << "[info] 未指定曝光，准备启用连续自动曝光。\n";
            set_auto_exposure();
        }
        check(Toupcam_StartPullModeWithCallback(handle(), nullptr, nullptr),
              "Toupcam_StartPullModeWithCallback");
        streaming_ = true;
        received_ = 0;
        std::cerr << "[info] 已启动拉取模式。\n";
    }

    // 上一帧已释放时复用同一块接收内存。仍有消费者持帧时改用新缓冲，避免覆盖。
    Frame acquire(unsigned timeout_ms) override {
        if (!streaming_) throw std::logic_error("请先调用 start() 再取帧");
        if (!receive_buffer_ || receive_buffer_.use_count() != 1)
            receive_buffer_ = std::make_shared<std::vector<std::uint16_t>>(make_buffer());
        const auto info = wait_frame(*receive_buffer_, timeout_ms);
        // 建议断点：观察 pixels.data 和 pixels.bytes_used，视图与接收缓冲共用地址。
        const auto pixels = view_of(*receive_buffer_);
        return Frame(info, pixels, configured_format().buffer_bytes, receive_buffer_);
    }

    // 只取一帧。timeout_ms 为 0 时立即尝试读取。性能实验可关闭逐帧日志。
    // 再次传入同一 pixels 会覆盖上一帧，异步处理时须先交接缓冲区所有权或复制。
    FrameInfo wait_frame(std::vector<std::uint16_t>& pixels, unsigned timeout_ms, bool log_frame = true) {
        if (!streaming_) throw std::logic_error("请先调用 start() 再取帧");
        const auto& layout = configured_format();
        if (pixels.size() != layout.frame_bytes() / sizeof(std::uint16_t))
            throw std::invalid_argument("帧缓冲大小不匹配，请按当前格式重新分配");
        if (log_frame)
            std::cerr << "[info] 等待第 " << received_ + 1 << " 帧，最多等待 " << timeout_ms << " 毫秒。\n";
        ToupcamFrameInfoV4 info{};
        // bStill=0 取视频帧，RAW 模式忽略 bits。记录返回时刻，排除后续日志耗时。
        const HRESULT result = Toupcam_WaitImageV4(handle(), timeout_ms, pixels.data(), 0, 0, -1, &info);
        FrameInfo frame{};
        frame.arrival = std::chrono::steady_clock::now();
        check(result, "Toupcam_WaitImageV4");
        // 建议断点：比较 info.v3.width、layout.width，查看 pixels[0] 是否在 0～4095。
        const auto& v3 = info.v3;
        if (v3.width != layout.width || v3.height != layout.height)
            throw std::runtime_error("Toupcam_WaitImageV4 返回的尺寸与 Toupcam_get_FinalSize 不一致");
        // 建议断点：比较 v3.flag 和 valid。返回 3 时即使 expotime 非零也不能当作帧曝光。
        const unsigned valid = v3.flag & frame_info_mask;
        if (valid & TOUPCAM_FRAMEINFO_FLAG_SEQ) frame.sequence = v3.seq;
        if (valid & TOUPCAM_FRAMEINFO_FLAG_TIMESTAMP) frame.device_timestamp_us = v3.timestamp;
        if (valid & TOUPCAM_FRAMEINFO_FLAG_EXPOTIME) {
            frame.exposure_us = v3.expotime;
        } else {
            // 当前设置可能已在排队期间变化，与帧自身携带的曝光分开记录。
            frame.exposure_setting_us = try_exposure_setting_us();
        }
        ++received_;
        if (log_frame) {
            std::cerr << "[info] 已收到第 " << received_ << " 帧，SDK flag=" << v3.flag << "，";
            if (frame.sequence) std::cerr << "SDK 序号 " << *frame.sequence;
            else std::cerr << "SDK 未提供序号，跳过序号比较并继续";
            if (!frame.device_timestamp_us) std::cerr << "，无设备时间戳";
            if (!frame.exposure_us) std::cerr << "，无帧曝光";
            std::cerr << "，" << v3.width << " × " << v3.height
                      << "，" << layout.frame_bytes() << " 字节。\n";
        }
        return frame;
    }

    // 停流后保留配置，允许再次 start()。失败时保留状态，便于调用者重试。
    void stop() override {
        if (!streaming_) return;
        check(Toupcam_Stop(handle()), "Toupcam_Stop");
        streaming_ = false;
        std::cerr << "[info] 已停止采集。\n";
    }

    // 恢复首次修改之前的模式。只有原来为手动模式时才恢复固定曝光时间。
    void restore_exposure() {
        if (!original_mode_) return;
        check(Toupcam_put_AutoExpoEnable(handle(), static_cast<int>(*original_mode_)),
              "restore Toupcam_put_AutoExpoEnable");
        if (*original_mode_ == ExposureMode::Manual)
            check(Toupcam_put_ExpoTime(handle(), original_us_), "restore Toupcam_put_ExpoTime");
        original_mode_.reset();
        exposure_configured_ = false;
        std::cerr << "[info] 已恢复原曝光设置。\n";
    }

    // 可以重复关闭。Toupcam_Close 返回 void，reset 后句柄失效，调用者的像素仍可读。
    void close() override {
        if (!is_open()) return;
        stop();
        restore_exposure();
        camera_.reset();
        receive_buffer_.reset();
        format_.reset();
        std::cerr << "[info] 已释放 SDK 相机句柄。\n";
    }

private:
    // 采集中不允许重新配置，内部直接引用已确认的布局，避免每帧复制。
    const FrameFormat& configured_format() const {
        if (!format_) throw std::logic_error("请先打开相机并调用 configure_raw12()");
        return *format_;
    }

    // 按值返回设备记录，避免引用局部列表中的元素。没有设备时不调用 Toupcam_Open。
    static ToupcamDeviceV2 first_device() {
        const auto devices = enumerate_devices();
        if (devices.empty())
            throw std::runtime_error("Toupcam_EnumV2 未发现相机，请检查 lsusb 和设备访问权限");
        std::cerr << "[info] 默认选择第 1 台相机 " << devices.front().displayname << "。\n";
        return devices.front();
    }

    HToupcam handle() const {
        if (!is_open()) throw std::logic_error("相机句柄已释放");
        return camera_.get();
    }

    void require_stopped() const {
        if (streaming_) throw std::logic_error("请先调用 stop() 停止采集");
    }

    // 只做一次快照。修改模式成功后立即登记恢复责任，后续写入时间失败时也能清理。
    void set_mode(ExposureMode requested) {
        auto previous = original_mode_;
        if (!previous) {
            previous = exposure_mode();
            if (*previous == ExposureMode::Manual) original_us_ = exposure_setting_us();
        }
        check(Toupcam_put_AutoExpoEnable(handle(), static_cast<int>(requested)), "Toupcam_put_AutoExpoEnable");
        original_mode_ = previous;
        // 原模式用于关闭时恢复。新配置需等模式和曝光设置均成功后才算完成。
        exposure_configured_ = false;
        if (exposure_mode() != requested) throw std::runtime_error("曝光模式回读与请求不一致");
    }

    std::unique_ptr<Toupcam_t, decltype(&Toupcam_Close)> camera_{nullptr, Toupcam_Close};
    bool streaming_ = false;
    std::uint64_t received_ = 0; // 本轮成功交给调用者的帧数，与 SDK 的帧序号独立。
    std::optional<FrameFormat> format_;
    std::shared_ptr<std::vector<std::uint16_t>> receive_buffer_;
    bool exposure_configured_ = false;
    std::optional<ExposureMode> original_mode_;
    unsigned original_us_ = 0;
};

// 兼容已有实验中的 swir::enumerate_devices() 调用。
inline std::vector<ToupcamDeviceV2> enumerate_devices() {
    return Camera::enumerate_devices();
}

} // namespace swir
