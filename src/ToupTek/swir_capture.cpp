// 单帧调试路线：从 main() 进入 parse_args()、enumerate_devices()，再跟进 capture()。
// 第一遍跟清楚设备怎样选中、帧缓冲怎样分配、SDK 何时填好像素，以及怎样写出原始字节。
#include "toupcam.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <memory>
#include <numeric>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <sys/stat.h>
#include <thread>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
// 用单调时钟计算采集间隔，避免系统时间调整影响帧率。
using Clock = std::chrono::steady_clock;
constexpr std::string_view target_model = "SWIR1300KMB-UMV";

// 慢速取帧实验：可在 main 入口用 GDB 修改这两个全局变量，再继续运行。
bool g_realtime = false;          // false：队列满时暂停抓帧；true：新帧到达时丢弃积压的旧帧。
unsigned g_frame_delay_ms = 0;    // 默认不主动等待；设为 1000 可模拟每帧处理耗时 1 秒。

enum class Command { List, Info, Capture };
enum class ExposureMode { Current, Auto, Manual };

struct CaptureArgs {
    Command command;
    int frames = 0;
    fs::path output_parent{};
    ExposureMode exposure = ExposureMode::Current;
    unsigned exposure_us = 0;
    bool gray_statistics = true; // CPU 对照实验只关闭逐帧求和，保留末帧 RAW 和 BMP。
    bool frame_log = true;       // 关闭时跳过逐帧格式化和打印，仍写入 frames.csv。
};

// from_chars 返回首个未解析字符的位置。要求完整的正整数，拒绝 0、1x 和溢出。
template <typename T>
T positive_number(std::string_view text, const char* field) {
    T value{};
    const auto end = text.data() + text.size();
    const auto parsed = std::from_chars(text.data(), end, value);
    if (parsed.ec != std::errc{} || parsed.ptr != end || value < 1)
        throw std::runtime_error(std::string(field) + " must be a positive integer");
    return value;
}

// 先校验参数再访问设备。每次最多选择一种曝光方式，省略选项时沿用相机设置。
CaptureArgs parse_args(int argc, char* argv[]) {
    constexpr auto usage = "usage: swir_capture list | info | capture FRAMES OUTPUT_PARENT "
                           "[--exposure MICROSECONDS | --auto-exposure] [--no-gray] [--no-frame-log]";
    if (argc == 2 && std::string_view(argv[1]) == "list") {
        std::cerr << "[info] 参数校验通过，准备列出相机。\n";
        return {Command::List};
    }
    if (argc == 2 && std::string_view(argv[1]) == "info") {
        std::cerr << "[info] 参数校验通过，准备查询曝光参数。\n";
        return {Command::Info};
    }
    if (argc < 4 || std::string_view(argv[1]) != "capture")
        throw std::runtime_error(usage);

    CaptureArgs args{Command::Capture, positive_number<int>(argv[2], "FRAMES"), argv[3]};
    // 两个性能开关可独立使用。拒绝重复选项，避免误把配置错误当成实验结果。
    for (int i = 4; i < argc; ++i) {
        const std::string_view option = argv[i];
        if (option == "--exposure" && args.exposure == ExposureMode::Current && i + 1 < argc) {
            args.exposure = ExposureMode::Manual;
            args.exposure_us = positive_number<unsigned>(argv[++i], "--exposure");
        } else if (option == "--auto-exposure" && args.exposure == ExposureMode::Current) {
            args.exposure = ExposureMode::Auto;
        } else if (option == "--no-gray" && args.gray_statistics) {
            args.gray_statistics = false;
        } else if (option == "--no-frame-log" && args.frame_log) {
            args.frame_log = false;
        } else {
            throw std::runtime_error(usage);
        }
    }
    // 示例：capture 60 captures --exposure 10000 请求固定曝光 10 ms。
    std::cerr << "[info] 参数校验通过，准备采集 " << args.frames
              << " 帧，输出目录为 " << argv[3] << "。\n";
    std::cerr << "[info] 逐帧平均灰度统计" << (args.gray_statistics ? "开启" : "关闭")
              << "，逐帧日志" << (args.frame_log ? "开启" : "关闭") << "。\n";
    return args;
}

// 检查 SDK 返回的 HRESULT。失败时保留调用名称和原始错误码，交给 main() 统一报错。
void check(HRESULT result, const char* operation) {
    if (FAILED(result)) {
        std::ostringstream reason;
        reason << operation << " failed: 0x" << std::hex << static_cast<std::uint32_t>(result);
        // 本实验中缺少 USB 设备节点写权限时，启动采集返回这个错误码。
        if (static_cast<std::uint32_t>(result) == 0x80070005u)
            reason << " (check the USB device node's read/write permissions)";
        throw std::runtime_error(reason.str());
    }
}

// SDK 的曝光时间单位是微秒。info 与手动设置共用设备报告的范围。
struct ExposureRange {
    unsigned min_us, max_us, default_us;
};

ExposureRange read_exposure_range(HToupcam h) {
    ExposureRange range{};
    check(Toupcam_get_ExpTimeRange(h, &range.min_us, &range.max_us, &range.default_us),
          "Toupcam_get_ExpTimeRange");
    std::cerr << "[info] 曝光范围 " << range.min_us << "～" << range.max_us
              << " 微秒，默认 " << range.default_us << " 微秒。\n";
    return range;
}

// info 只读取设置，既不启动采集，也不创建采集目录。
void print_camera_info(HToupcam h, const ToupcamDeviceV2& device) {
    const auto range = read_exposure_range(h);
    int mode = 0;
    unsigned time_us = 0;
    check(Toupcam_get_AutoExpoEnable(h, &mode), "Toupcam_get_AutoExpoEnable");
    check(Toupcam_get_ExpoTime(h, &time_us), "Toupcam_get_ExpoTime");
    std::cerr << "[info] 当前自动曝光模式 " << mode << "，曝光设置 " << time_us << " 微秒。\n";
    std::cout << "model=" << device.model->name << "\nsdk=" << Toupcam_Version()
              << "\nexposure_min_us=" << range.min_us << "\nexposure_max_us=" << range.max_us
              << "\nexposure_default_us=" << range.default_us << "\nauto_exposure_mode=" << mode
              << "\nexposure_us=" << time_us << '\n';
}

// 可选查询失败时保留错误码，避免把初始化值 0 当成实测值。
bool optional_result(HRESULT result, const char* operation) {
    if (SUCCEEDED(result)) return true;
    std::cerr << "[info] " << operation << " 未读到，错误码 0x" << std::hex
              << static_cast<std::uint32_t>(result) << std::dec << "，跳过该值并继续。\n";
    return false;
}

// 一次实验借用相机句柄。先停止数据流，再恢复原模式；原来是手动时也恢复曝光时间。
// 正常退出用 finish() 报告 SDK 错误，异常退出时析构函数尽力清理并保留原异常。
class CaptureSession {
public:
    // capture() 传入 camera.get()。初始化列表只保存句柄，main() 打开相机，CameraPtr 负责关闭。
    // explicit 要求显式构造会话，避免把一个 HToupcam 隐式转换成临时会话。
    explicit CaptureSession(HToupcam h) : h_(h) {}

    // 禁止拷贝构造和拷贝赋值，避免两个对象对同一次采集重复停流、恢复曝光。
    CaptureSession(const CaptureSession&) = delete;
    CaptureSession& operator=(const CaptureSession&) = delete;

    // 启动采集前调用一次。args 指定本次曝光方式，原设置留给 finish() 恢复。
    void configure_exposure(const CaptureArgs& args) {
        // 未指定曝光参数时跳过设置，restore_ 保持 false。
        if (args.exposure == ExposureMode::Current) {
            std::cerr << "[info] 沿用相机当前曝光设置。\n";
            return;
        }
        if (args.exposure == ExposureMode::Manual) {
            // 先核对设备允许的范围（含上下限）。例如 --exposure 100000 表示 100 ms。
            const auto range = read_exposure_range(h_);
            if (args.exposure_us < range.min_us || args.exposure_us > range.max_us)
                throw std::runtime_error("--exposure " + std::to_string(args.exposure_us)
                                         + " 微秒超出上述相机范围");
        }
        // &original_mode_ 是 SDK 写回结果的地址。原来为手动模式时，还要记住固定曝光时间。
        check(Toupcam_get_AutoExpoEnable(h_, &original_mode_), "Toupcam_get_AutoExpoEnable");
        if (original_mode_ == 0)
            check(Toupcam_get_ExpoTime(h_, &original_us_), "Toupcam_get_ExpoTime");

        // 断点：比较本次请求的 mode 和原来的 original_mode_，两者可能相同。
        const int mode = args.exposure == ExposureMode::Auto ? 1 : 0;
        check(Toupcam_put_AutoExpoEnable(h_, mode), "Toupcam_put_AutoExpoEnable");
        // 模式设置成功就标记需要恢复。即使下一步写入曝光时间失败，析构时也会尝试恢复。
        restore_ = true;
        if (mode == 1) {
            std::cerr << "[info] 已启用连续自动曝光。\n";
        } else {
            std::cerr << "[info] 已关闭自动曝光。\n";
            // SDK 接受请求后，capture() 还会回读设置。该值不能证明某一帧已使用新曝光。
            check(Toupcam_put_ExpoTime(h_, args.exposure_us), "Toupcam_put_ExpoTime");
            std::cerr << "[info] SDK 已接受手动曝光请求 " << args.exposure_us << " 微秒。\n";
        }
    }

    // 启动拉取模式。启动成功后，capture() 才进入逐帧读取循环。
    void start() {
        // 两个 nullptr 表示不注册事件回调，主线程调用 WaitImageV4 等待图像。
        const HRESULT start_result = Toupcam_StartPullModeWithCallback(h_, nullptr, nullptr);
        // 断点：查看 SDK 返回码 start_result。若 check 抛出异常，streaming_ 仍为 false。
        check(start_result, "StartPullModeWithCallback");
        streaming_ = true;
    }

    // 在 camera.reset() 关闭句柄之前调用。每一步成功后才清除对应标志。
    // 断点：手动曝光且已启动时两个标志均为 true。清理成功后再次调用会跳过所有 SDK 操作。
    void finish() {
        if (streaming_) {
            check(Toupcam_Stop(h_), "Stop");
            streaming_ = false;
            std::cerr << "[info] 已停止采集。\n";
        }
        // 即使启动失败，也可能已经修改过曝光，因此恢复操作独立于 streaming_ 判断。
        if (restore_) {
            check(Toupcam_put_AutoExpoEnable(h_, original_mode_), "restore Toupcam_put_AutoExpoEnable");
            if (original_mode_ == 0)
                check(Toupcam_put_ExpoTime(h_, original_us_), "restore Toupcam_put_ExpoTime");
            restore_ = false;
            std::cerr << "[info] 已恢复原曝光模式 " << original_mode_ << "。\n";
        }
    }

    // RAII 兜底：取帧等操作抛出异常时，栈展开会触发析构，此时 CameraPtr 仍持有句柄。
    // 捕获清理过程中的异常，让最初的错误继续传给 main()，避免析构时再次抛出。
    ~CaptureSession() {
        try {
            finish();
        } catch (const std::exception& error) {
            std::cerr << "采集清理失败，请检查相机状态：" << error.what() << '\n';
        }
    }

private:
    HToupcam h_;               // 借用的 SDK 句柄，仅在相机关闭前可用于调用 SDK。
    int original_mode_ = 0;    // 修改前的曝光模式：0 手动，1 连续自动，2 单次自动。
    unsigned original_us_ = 0; // 原手动曝光时间（微秒），仅在原模式为 0 且已读取时有效。
    bool restore_ = false;     // true 表示还有曝光设置需要恢复。
    bool streaming_ = false;   // true 表示已成功启动采集，尚未成功停止。
};

// 每帧只保留测量值。arrival_us 以应用收到首帧为零点，SDK 时间戳有独立时基。
struct FrameSample {
    std::int64_t arrival_us;
    std::optional<std::uint64_t> sdk_timestamp_us;
    std::optional<unsigned> sequence;
    std::optional<unsigned> exposure_us;
    std::optional<unsigned> exposure_setting_us;
    std::optional<double> mean_gray; // 未计算时留空，避免与全黑帧的 0 混淆。
    std::string_view sequence_status = "unknown";
    std::optional<unsigned> missing;
};

// 只比较相邻且都有效的 32 位序号。无符号减法兼容 0xffffffff → 0 的自然回绕。
// 大于等于半个计数空间的差值按回退或复位处理，避免误报几十亿个缺号。
void compare_sequence(const FrameSample& previous, FrameSample& current) {
    if (!previous.sequence || !current.sequence) return;
    const std::uint32_t delta = *current.sequence - *previous.sequence;
    if (delta == 0) {
        current.sequence_status = "duplicate";
    } else if (delta >= 0x80000000u) {
        current.sequence_status = "backward";
    } else if (delta == 1) {
        current.sequence_status = "continuous";
        current.missing = 0;
    } else {
        current.sequence_status = "gap";
        current.missing = delta - 1;
    }
}

// 在下一次取帧覆盖 pixels 前统计 RAW12 原值。全白帧的像素和可能超过 32 位。
FrameSample measure_frame(HToupcam h, const ToupcamFrameInfoV3& info, const std::vector<std::uint16_t>& pixels,
                          Clock::duration elapsed, bool gray_statistics) {
    FrameSample sample{};
    sample.arrival_us = std::chrono::duration_cast<std::chrono::microseconds>(elapsed).count();
    if (info.flag & TOUPCAM_FRAMEINFO_FLAG_TIMESTAMP) sample.sdk_timestamp_us = info.timestamp;
    if (info.flag & TOUPCAM_FRAMEINFO_FLAG_SEQ) sample.sequence = info.seq;
    if (info.flag & TOUPCAM_FRAMEINFO_FLAG_EXPOTIME) sample.exposure_us = info.expotime;
    // 自动曝光可能在排队期间改变。查询时的设置与帧自身携带的曝光分列记录。
    unsigned setting_us = 0;
    if (optional_result(Toupcam_get_ExpoTime(h, &setting_us), "Toupcam_get_ExpoTime"))
        sample.exposure_setting_us = setting_us;
    if (gray_statistics) {
        const auto sum = std::accumulate(pixels.begin(), pixels.end(), std::uint64_t{0});
        sample.mean_gray = static_cast<double>(sum) / pixels.size();
    }
    return sample;
}

// 逐帧断点：例如 157 → 160 时，sample.missing 为 2。缺少相邻有效序号时显示 unknown。
void log_frame(const FrameSample& sample, const std::vector<FrameSample>& previous, int count,
               const ToupcamFrameInfoV3& info, std::size_t frame_bytes) {
    std::ostringstream line;
    line << "[info] 已收到第 " << previous.size() + 1 << '/' << count << " 帧，"
         << info.width << " × " << info.height << "，" << frame_bytes << " 字节，"
         << "到达 " << sample.arrival_us << " 微秒";
    if (!previous.empty()) line << "，间隔 " << sample.arrival_us - previous.back().arrival_us << " 微秒";
    if (sample.sequence) line << "，序号 " << *sample.sequence;
    line << "，序号状态 " << sample.sequence_status;
    if (sample.missing.value_or(0) > 0) line << "，缺号 " << *sample.missing;
    if (sample.exposure_us) line << "，帧曝光 " << *sample.exposure_us << " 微秒";
    if (sample.exposure_setting_us) line << "，曝光设置 " << *sample.exposure_setting_us << " 微秒";
    if (sample.mean_gray) line << "，平均灰度 " << std::fixed << std::setprecision(3) << *sample.mean_gray;
    line << '\n';
    std::cerr << line.str();
}

// 计时结束后统一写表。空列表示缺少有效数据，首帧没有帧间隔。
void write_samples(std::ostream& out, const std::vector<FrameSample>& samples) {
    out << "frame,arrival_us,interval_us,sdk_timestamp_us,sequence,sequence_status,"
           "missing_before,exposure_us,exposure_setting_us,mean_gray\n";
    out << std::fixed << std::setprecision(3);
    for (std::size_t i = 0; i < samples.size(); ++i) {
        const auto& sample = samples[i];
        out << i + 1 << ',' << sample.arrival_us << ',';
        if (i > 0) out << sample.arrival_us - samples[i - 1].arrival_us;
        out << ',';
        if (sample.sdk_timestamp_us) out << *sample.sdk_timestamp_us;
        out << ',';
        if (sample.sequence) out << *sample.sequence;
        out << ',' << sample.sequence_status << ',';
        if (sample.missing) out << *sample.missing;
        out << ',';
        if (sample.exposure_us) out << *sample.exposure_us;
        out << ',';
        if (sample.exposure_setting_us) out << *sample.exposure_setting_us;
        out << ',';
        if (sample.mean_gray) out << *sample.mean_gray;
        out << '\n';
    }
}

// 帧号缺口只表示观测到的序号不连续，不能单凭它确定丢失发生在哪一层。
void summarize_samples(std::ostream& meta, const std::vector<FrameSample>& samples) {
    std::uint64_t missing = 0;
    std::size_t gaps = 0, comparable = 0, duplicates = 0, backwards = 0;
    double gray_sum = 0;
    std::int64_t min_us = samples.back().arrival_us, max_us = 0;
    for (std::size_t i = 0; i < samples.size(); ++i) {
        const auto& sample = samples[i];
        if (sample.mean_gray) gray_sum += *sample.mean_gray;
        if (i == 0) continue;
        const auto& previous = samples[i - 1];
        const auto interval = sample.arrival_us - previous.arrival_us;
        min_us = std::min(min_us, interval);
        max_us = std::max(max_us, interval);
        if (previous.sequence && sample.sequence) ++comparable;
        if (sample.sequence_status == "duplicate") ++duplicates;
        if (sample.sequence_status == "backward") ++backwards;
        if (sample.missing.value_or(0) > 0) ++gaps;
        missing += sample.missing.value_or(0);
    }
    meta << std::fixed << std::setprecision(3);
    if (samples.back().mean_gray)
        meta << "mean_gray=" << gray_sum / samples.size() << "\nlast_mean_gray=" << *samples.back().mean_gray << '\n';
    meta << "sequence_pairs=" << comparable << '\n';
    if (comparable > 0)
        meta << "sequence_gaps=" << gaps << "\nmissing_sequences=" << missing
             << "\nsequence_duplicates=" << duplicates << "\nsequence_backwards=" << backwards << '\n';
    if (samples.size() > 1)
        meta << "interval_min_us=" << min_us << "\ninterval_max_us=" << max_us
             << "\ninterval_mean_us=" << static_cast<double>(samples.back().arrival_us) / (samples.size() - 1) << '\n';
}

// 使用采集开始时的本地时间和曝光回读值。自动曝光会动态变化，目录中只标模式。
std::string capture_name(std::time_t start, std::optional<int> mode,
                         std::optional<unsigned> exposure_us, int frames) {
    std::tm local{};
    if (!localtime_r(&start, &local))
        throw std::system_error(errno, std::generic_category(), "localtime_r");

    std::ostringstream name;
    name << std::put_time(&local, "%Y%m%d_%H%M%S");
    if (mode == 0) {
        name << "_Manual";
        // 能整除 1000 时用毫秒，其余保留完整微秒数，避免不同曝光值被舍入成同名。
        if (exposure_us) {
            if (*exposure_us % 1000 == 0)
                name << '_' << *exposure_us / 1000 << "ms";
            else
                name << '_' << *exposure_us << "us";
        }
    } else if (mode == 1 || mode == 2) {
        name << "_Auto";
    } else {
        name << "_Unknown";
    }
    name << '_' << frames << "frames";
    return name.str();
}

// 直接尝试创建私有目录。同秒重名时依次尝试 _1、_2，多个进程也不会共用目录。
fs::path create_run_directory(const fs::path& base) {
    fs::path run = base;
    for (std::size_t suffix = 1; ; ++suffix) {
        if (::mkdir(run.c_str(), 0700) == 0) return run;
        if (errno != EEXIST)
            throw std::system_error(errno, std::generic_category(), "create run directory");
        run = base;
        run += "_" + std::to_string(suffix);
    }
}

// 只为预览映射灰度。每个 RAW12 像素读一次完整的 uint16_t，结果放进独立的 8 位缓冲。
std::vector<std::uint8_t> make_preview(const std::vector<std::uint16_t>& pixels) {
    const auto [min_pixel, max_pixel] = std::minmax_element(pixels.begin(), pixels.end());
    const unsigned low = *min_pixel;
    const unsigned high = *max_pixel;
    std::vector<std::uint8_t> preview(pixels.size());

    // 预览断点：观察 low、high。例：0～141 拉伸到 0～255，中间值按比例四舍五入。
    if (low == high) {
        // 整帧同灰度时没有可拉伸的范围，按 RAW12 满量程取高 8 位，避免除零。
        std::fill(preview.begin(), preview.end(), static_cast<std::uint8_t>(low >> 4));
        std::cerr << "[info] 全帧灰度为 " << low << "，按 RAW12 满量程生成预览。\n";
    } else {
        const unsigned range = high - low;
        for (std::size_t i = 0; i < pixels.size(); ++i) {
            const unsigned scaled = (pixels[i] - low) * 255u;
            preview[i] = static_cast<std::uint8_t>((scaled + range / 2) / range);
        }
        std::cerr << "[info] 已将本帧灰度 " << low << "～" << high << " 拉伸到 0～255。\n";
    }
    return preview;
}

// 8 位 BMP 由文件头、图像信息头、256 项灰度调色板和像素行组成。
// BMP 每行对齐到 4 字节，和 RAW12 原图的行步幅分别计算。
void write_preview_bmp(std::ostream& out, const std::vector<std::uint8_t>& preview,
                       unsigned width, unsigned height) {
    constexpr unsigned pixel_offset = 14 + 40 + 256 * 4;
    const unsigned padding = (4 - width % 4) % 4;
    const std::uint64_t bytes = (std::uint64_t{width} + padding) * height;
    if (bytes > std::numeric_limits<std::uint32_t>::max() - pixel_offset)
        throw std::runtime_error("8-bit BMP exceeds the 32-bit file size limit");

    std::array<std::uint8_t, pixel_offset> header{};
    // BMP 的多字节字段按小端排列。逐字节写入可避开 C++ 结构体的对齐填充。
    auto put_u32 = [&](std::size_t offset, std::uint32_t value) {
        for (unsigned i = 0; i < 4; ++i)
            header[offset + i] = static_cast<std::uint8_t>(value >> (8 * i));
    };
    header[0] = 'B';
    header[1] = 'M';
    put_u32(2, pixel_offset + bytes);
    put_u32(10, pixel_offset);
    put_u32(14, 40);  // BITMAPINFOHEADER 长度
    put_u32(18, width);
    put_u32(22, height);
    header[26] = 1;   // 1 个颜色平面
    header[28] = 8;   // 每像素 8 位，像素值就是调色板索引
    put_u32(34, bytes);
    for (unsigned gray = 0; gray < 256; ++gray) {
        const auto entry = 54 + 4 * gray;
        // 每项顺序为 B、G、R、保留字节。三通道相等时显示为灰色。
        header[entry] = header[entry + 1] = header[entry + 2] = gray;
    }
    out.write(reinterpret_cast<const char*>(header.data()), header.size());

    // 正高度 BMP 从底行开始写，打开后图像方向与原始像素阵列一致。
    for (std::size_t row = height; row > 0; --row) {
        const auto* start = preview.data() + (row - 1) * width;
        out.write(reinterpret_cast<const char*>(start), width);
        out.write("\0\0\0", padding);
    }
}

// 同一帧生成原始数据和预览。文件写入全部在采集计时结束后执行。
fs::path save_frame(const fs::path& base, const std::vector<std::uint16_t>& pixels,
                    unsigned width, unsigned height,
                    const std::string& metadata, const std::vector<FrameSample>& samples) {
    if (!width || !height || std::uint64_t{width} * height != pixels.size())
        throw std::runtime_error("frame dimensions do not match the pixel buffer");
    const auto run = create_run_directory(base);
    try {
        std::cerr << "[info] 已创建本次采集目录 " << run << "。\n";
        // 二进制写入像素缓冲的原始字节。尺寸、像素格式和步幅由伴随的文本文件记录。
        const auto raw_path = run / "frame.raw";
        const auto metadata_path = run / "frame.txt";
        const auto bytes = pixels.size() * sizeof(pixels[0]);
        std::ofstream out;
        out.exceptions(std::ios::failbit | std::ios::badbit);
        out.open(raw_path, std::ios::binary);
        out.write(reinterpret_cast<const char*>(pixels.data()), bytes);
        out.close();
        std::cerr << "[info] 已写入原始像素 " << raw_path << "，共 " << bytes << " 字节。\n";
        const auto preview = make_preview(pixels);
        const auto preview_path = run / "preview.bmp";
        out.open(preview_path, std::ios::binary);
        write_preview_bmp(out, preview, width, height);
        out.close();
        std::cerr << "[info] 已写入 8 位灰度预览 " << preview_path << "，"
                  << width << " × " << height << "。\n";
        out.open(run / "frames.csv");
        write_samples(out, samples);
        out.close();
        std::cerr << "[info] 已写入 frames.csv，共 " << samples.size() << " 条逐帧记录。\n";
        out.open(metadata_path);
        out << metadata;
        out.close();
        std::cerr << "[info] 已写入帧元数据 " << metadata_path << "。\n";
    } catch (...) {
        // 写入失败时清理本次生成的不完整结果，并保留原始异常。
        std::error_code ignored;
        fs::remove(run / "frame.raw", ignored);
        fs::remove(run / "preview.bmp", ignored);
        fs::remove(run / "frame.txt", ignored);
        fs::remove(run / "frames.csv", ignored);
        fs::remove(run, ignored);
        throw;
    }
    return run;
}

// capture() 接管相机。异常退出时，会话先清理采集状态，再由智能指针关闭句柄。
using CameraPtr = std::unique_ptr<Toupcam_t, decltype(&Toupcam_Close)>;

void capture(const ToupcamDeviceV2& device, CameraPtr camera, const CaptureArgs& args) {
    const int count = args.frames;
    const auto& parent = args.output_parent;
    HToupcam h = camera.get();
    // 在启动前固定本次实验参数。断点：比较请求值与 SDK 回读值，便于核对两组实验。
    const int requested_realtime = g_realtime ? 1 : 0;
    const auto frame_delay = std::chrono::milliseconds(g_frame_delay_ms);
    check(Toupcam_put_RealTime(h, requested_realtime), "Toupcam_put_RealTime");
    int realtime = -1;
    check(Toupcam_get_RealTime(h, &realtime), "Toupcam_get_RealTime");
    if (realtime != requested_realtime)
        throw std::runtime_error("实时模式回读不一致，请求 " + std::to_string(requested_realtime)
                                 + "，读到 " + std::to_string(realtime));
    std::cerr << "[info] SDK 已确认" << (realtime ? "实时" : "非实时")
              << "模式，帧间主动等待设置为 " << frame_delay.count() << " 毫秒。\n";
    // 配置连续采集和未打包的 RAW12。高位补零使 12 位有效值落在 16 位容器的低位。
    check(Toupcam_put_Option(h, TOUPCAM_OPTION_TRIGGER, 0), "continuous acquisition");
    std::cerr << "[info] 已设置连续采集。\n";
    check(Toupcam_put_Option(h, TOUPCAM_OPTION_RAW, 1), "RAW mode");
    std::cerr << "[info] 已启用 RAW 模式。\n";
    check(Toupcam_put_Option(h, TOUPCAM_OPTION_PIXEL_FORMAT, TOUPCAM_PIXELFORMAT_RAW12), "RAW12");
    std::cerr << "[info] 已设置像素格式 RAW12。\n";
    check(Toupcam_put_Option(h, TOUPCAM_OPTION_ZERO_PADDING, 0), "high-bit zero padding");
    std::cerr << "[info] 已设置高位补零，有效像素值保存在低位。\n";
    // 用 SDK 返回的格式和最终尺寸确认布局。YYYY 是本实验的单通道 FourCC。
    unsigned fourcc = 0, valid_bits = 0;
    int width = 0, height = 0;
    check(Toupcam_get_RawFormat(h, &fourcc, &valid_bits), "get_RawFormat");
    check(Toupcam_get_FinalSize(h, &width, &height), "get_FinalSize");
    if (fourcc != 0x59595959u /* YYYY */ || valid_bits != 12 || width <= 0 || height <= 0)
        throw std::runtime_error("expected single-channel RAW12 (YYYY) and positive dimensions");
    std::cerr << "[info] SDK 已确认单通道 YYYY，" << width << " × " << height
              << "，有效位深 " << valid_bits << " 位。\n";

    // 应用用 width × height 个 uint16_t 存像素。rowPitch=-1 约定行尾无填充，
    // 所以行步幅是 width × sizeof(uint16_t)，本实验为 2560 字节。
    std::vector<std::uint16_t> pixels;
    if (static_cast<std::size_t>(width) > pixels.max_size() / height)
        throw std::runtime_error("image exceeds the addressable buffer size");
    pixels.resize(static_cast<std::size_t>(width) * height);
    const auto stride = static_cast<std::size_t>(width) * sizeof(pixels[0]);
    const auto frame_bytes = stride * height;
    // 断点 2：停在下面的输出，查看 width、height、valid_bits、stride 和 frame_bytes。
    // 实验记录中的变量值：width=1280，height=1024，valid_bits=12，
    // stride=2560，frame_bytes=2621440。最后两个值分别是每行和整帧的字节数。
    std::cerr << "[info] 已分配帧缓冲 " << frame_bytes << " 字节，每行 " << stride << " 字节。\n";

    CaptureSession session(h);
    session.configure_exposure(args);
    // 曝光断点：比较请求值 args.exposure_us、设置回读 initial_exposure 与每帧的 expotime。
    // 模式 0 为手动，1 为连续自动，2 为单次自动。保留原来的无选项采集路径。
    int auto_exposure = 0;
    unsigned initial_exposure = 0;
    const auto mode_result = Toupcam_get_AutoExpoEnable(h, &auto_exposure);
    const auto time_result = Toupcam_get_ExpoTime(h, &initial_exposure);
    if (args.exposure != ExposureMode::Current) {
        check(mode_result, "Toupcam_get_AutoExpoEnable");
        check(time_result, "Toupcam_get_ExpoTime");
        const int expected = args.exposure == ExposureMode::Manual ? 0 : 1;
        if (auto_exposure != expected)
            throw std::runtime_error("曝光模式回读与请求不一致");
    }
    const bool have_auto_exposure = optional_result(mode_result, "Toupcam_get_AutoExpoEnable");
    const bool have_initial_exposure = optional_result(time_result, "Toupcam_get_ExpoTime");
    if (have_auto_exposure)
        std::cerr << "[info] 自动曝光模式：" << auto_exposure << "。\n";
    if (have_initial_exposure)
        std::cerr << "[info] 采集前曝光设置：" << initial_exposure << " 微秒。\n";

    // 长曝光需要等待完整的积分周期，给传输额外留出 2 秒，最少等待 5 秒。
    const unsigned wait_ms = have_initial_exposure ? std::max(5000u, initial_exposure / 1000 + 2000) : 5000u;
    std::vector<FrameSample> samples;
    // 目录名记录启动时间，帧间隔继续使用单调时钟，避免系统时间调整影响测量。
    const auto start_time = std::time(nullptr);
    session.start();
    std::cerr << "[info] 已启动拉取模式，等待首帧，每帧最多等待 " << wait_ms << " 毫秒。\n";
    ToupcamFrameInfoV4 info{};
    Clock::time_point first_frame, last_frame;
    std::clock_t first_cpu = 0;
    std::clock_t last_cpu = 0;
    for (int i = 0; i < count; ++i) {
        // bStill=0 取实时帧，RAW 模式忽略 bits。
        const HRESULT wait_result = Toupcam_WaitImageV4(
            h, wait_ms, pixels.data(), /* bStill */ 0, /* bits */ 0, /* rowPitch */ -1, &info);
        const auto arrival = Clock::now();
        check(wait_result, "WaitImageV4");
        // 断点 3：停在下面的尺寸检查，查看 info.v3.width、info.v3.height 和 pixels。
        // 此时 SDK 已填好整帧，像素值应在 0..4095。下一次取帧会覆盖同一个缓冲。
        // 调试器示例：info.v3.width=1280，info.v3.height=1024。这里是 SDK 实际返回的帧尺寸。
        if (info.v3.width != static_cast<unsigned>(width) || info.v3.height != static_cast<unsigned>(height))
            throw std::runtime_error("frame dimensions differ from get_FinalSize");
        // 以首帧和末帧到达的时间差计速，跳过首帧之前的启动等待。
        if (i == 0) {
            first_frame = arrival;
            first_cpu = std::clock();
        }
        if (i + 1 == count) {
            last_frame = arrival;
            last_cpu = std::clock();
        }
        auto sample = measure_frame(h, info.v3, pixels, arrival - first_frame, args.gray_statistics);
        if (samples.empty()) {
            if (sample.sequence) sample.sequence_status = "first";
            if (!sample.exposure_us)
                std::cerr << "[info] 首帧未附带曝光时间，CSV 的 exposure_us 留空，曝光设置另列记录。\n";
        } else {
            compare_sequence(samples.back(), sample);
        }
        if (args.frame_log) log_frame(sample, samples, count, info.v3, frame_bytes);
        samples.push_back(sample);

        // 只暂停取帧线程，SDK 其他线程仍可运行。观察下一帧的序号和时间戳，末帧后直接停流。
        if (i + 1 < count && frame_delay.count() > 0) {
            std::cerr << "[info] 主线程等待 " << frame_delay.count() << " 毫秒后再读取下一帧。\n";
            std::this_thread::sleep_for(frame_delay);
            std::cerr << "[info] 等待结束，准备读取第 " << i + 2 << " 帧。\n";
        }
    }
    const double seconds = std::chrono::duration<double>(last_frame - first_frame).count();

    // 结束计时后再查询曝光并关闭相机。最后一帧仍由应用的 pixels 持有。
    unsigned final_exposure = 0;
    const bool have_final_exposure = optional_result(Toupcam_get_ExpoTime(h, &final_exposure), "Toupcam_get_ExpoTime");
    if (have_final_exposure)
        std::cerr << "[info] 采集后曝光设置：" << final_exposure << " 微秒。\n";
    session.finish();
    camera.reset();
    std::cerr << "[info] 已关闭相机，最后一帧仍保留在应用缓冲中。\n";

    // 写出最后一帧和元数据。像素按本机小端字节序保存，写盘在采集计时之外。
    static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__, "this RAW writer targets little-endian Linux");
    std::ostringstream meta;
    meta << "model=" << device.model->name << "\nsdk=" << Toupcam_Version()
         << "\nwidth=" << width << "\nheight=" << height << "\nfourcc=YYYY\npixel_format=RAW12"
         << "\nvalid_bits=" << valid_bits << "\ncontainer_bits=16\nbyte_order=little\nvalid_lsb=0"
         << "\nstride_bytes=" << stride << "\nframe_bytes=" << frame_bytes << "\nframes_received=" << count << '\n';
    meta << "realtime=" << realtime << "\nframe_delay_ms=" << frame_delay.count() << '\n';
    // SDK 通过 flag 标出有效的帧元数据。另行查询的曝光值反映查询当时的相机设置。
    if (info.v3.flag & TOUPCAM_FRAMEINFO_FLAG_SEQ) meta << "last_sequence=" << info.v3.seq << '\n';
    if (info.v3.flag & TOUPCAM_FRAMEINFO_FLAG_EXPOTIME) meta << "last_exposure_us=" << info.v3.expotime << '\n';
    if (have_auto_exposure) meta << "auto_exposure_mode=" << auto_exposure << '\n';
    if (have_initial_exposure) meta << "exposure_before_stream_us=" << initial_exposure << '\n';
    if (have_final_exposure) meta << "exposure_after_capture_us=" << final_exposure << '\n';
    if (args.exposure == ExposureMode::Manual)
        meta << "requested_exposure_us=" << args.exposure_us << '\n';
    meta << "gray_statistics=" << args.gray_statistics << "\nframe_log=" << args.frame_log << '\n';
    summarize_samples(meta, samples);
    // 首末帧之间包含主动等待、曝光查询、灰度统计和日志开销。末帧处理及写盘在计时区间外。
    // N 帧之间有 N-1 个间隔。吞吐只计应用收到的帧负载，CPU 时间涵盖进程内各线程。
    if (count > 1 && seconds > 0) {
        const double fps = (count - 1) / seconds;
        meta << std::fixed << std::setprecision(6) << "interval_s=" << seconds
             << std::setprecision(3) << "\nreceived_fps=" << fps
             << "\npayload_MiB_s=" << fps * frame_bytes / (1024.0 * 1024.0) << '\n';
        if (first_cpu != -1 && last_cpu != -1) {
            // 断点：CPU 时间包含 SDK 线程。用 N-1 个到达间隔分摊，末帧处理已在计时区间外。
            const double cpu_s = static_cast<double>(last_cpu - first_cpu) / CLOCKS_PER_SEC;
            meta << "process_cpu_pct=" << 100.0 * cpu_s / seconds << '\n'
                 << std::setprecision(6) << "process_cpu_s=" << cpu_s << '\n'
                 << "cpu_ms_per_interval=" << 1000.0 * cpu_s / (count - 1) << '\n';
        }
    }
    const auto name = capture_name(start_time,
                                   have_auto_exposure ? std::optional{auto_exposure} : std::nullopt,
                                   have_initial_exposure ? std::optional{initial_exposure} : std::nullopt,
                                   count);
    // 断点 4：停在 save_frame() 调用处。相机已关闭，最后一帧还在应用的 pixels 中。
    // F10 执行保存后查看 run，再用 frame.txt 的步幅和高度核对 frame.raw 的大小。
    // stdout 示例：saved=captures/20261215_163015_Manual_20ms_60frames
    const auto run = save_frame(parent / name, pixels, width, height, meta.str(), samples);
    std::cerr << "[info] 采集完成，结果保存在 " << run << "。\n";
    std::cout << meta.str() << "saved=" << run.string() << '\n';
}

// SDK 要求预留 TOUPCAM_MAX 个位置。返回的列表只包含实际枚举到的设备。
std::vector<ToupcamDeviceV2> enumerate_devices() {
    std::vector<ToupcamDeviceV2> devices(TOUPCAM_MAX);
    const unsigned n = Toupcam_EnumV2(devices.data());
    // 断点 1：停在下面的判断，查看 n。n > 0 时展开 devices 查看 model->name。
    // n=1 表示 SDK 识别了一台设备，还需在循环中核对型号。n=0 时 stderr 会提示检查 lsusb 和访问权限。
    if (!n) throw std::runtime_error("no camera enumerated by ToupCamSDK; check lsusb and device access");
    devices.resize(n);
    std::cerr << "[info] SDK 识别到 " << n << " 台相机。\n";
    return devices;
}

// main() 持有设备列表，选中的元素在 capture() 返回前一直有效。
int main(int argc, char* argv[]) try {
    // 1. 把命令行参数解析为 CaptureArgs。F10 后展开 args，核对命令、帧数、目录和曝光方式。
    // 例：capture 3 captures --exposure 20000 → frames=3，exposure=Manual，exposure_us=20000（20 ms）。
    const auto args = parse_args(argc, argv);

    // 2. 参数校验通过后才调用 SDK 枚举相机。F10 后展开 devices，查看设备数量和各项的 model->name。
    // list 打印全部设备，info 和 capture 还要从列表中选出唯一的目标型号。
    const auto devices = enumerate_devices();
    if (args.command == Command::List) {
        for (std::size_t i = 0; i < devices.size(); ++i) {
            const auto& d = devices[i];
            // stdout 示例：[info] 相机 0，名称 SWIR1300KMB-UMV，型号 SWIR1300KMB-UMV。
            std::cout << "[info] 相机 " << i << "，名称 " << d.displayname
                      << "，型号 " << d.model->name << "。" << std::endl;
        }
        return 0;
    }

    // 采集时只接受唯一一台目标型号，避免选错相机。
    const ToupcamDeviceV2* target = nullptr;
    for (const auto& device : devices) {
        if (device.model->name != target_model) continue;
        if (target) throw std::runtime_error("several SWIR1300KMB-UMV cameras present; connect one for this lab");
        target = &device;
    }
    if (!target) throw std::runtime_error("SWIR1300KMB-UMV missing; use 'list' to check detected models");
    std::cerr << "[info] 已识别到目标相机 " << target->model->name << "，准备打开设备。\n";
    if (args.command == Command::Capture) {
        const bool created = fs::create_directories(args.output_parent);
        std::cerr << "[info] " << (created ? "已创建输出目录 " : "输出目录已存在 ")
                  << args.output_parent << "。\n";
    }
    CameraPtr camera(Toupcam_Open(target->id), Toupcam_Close);
    if (!camera) throw std::runtime_error("Toupcam_Open failed; check device access and other camera clients");
    std::cerr << "[info] 已取得 SDK 相机句柄。\n";
    if (args.command == Command::Info) {
        //打印输出信息
        print_camera_info(camera.get(), *target);
    } else {
        //捕捉画面
        capture(*target, std::move(camera), args);
    }
    return 0;
} catch (const std::exception& error) {
    // 统一把参数、SDK 或写盘错误输出到 stderr，并让 Shell 获得非零退出码。
    std::cerr << error.what() << '\n';
    return 1;
}
