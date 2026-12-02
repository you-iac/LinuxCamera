// Linux 上的 ToupCamSDK 采集示例。先读 main() 看入口，再读 capture() 跟一帧数据。
#include "toupcam.h"

#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace fs = std::filesystem;
// 用单调时钟计算采集间隔，避免系统时间调整影响帧率。
using Clock = std::chrono::steady_clock;
constexpr std::string_view target_model = "SWIR1300KMB-UMV";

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

// 将最后一帧和它的解读参数写到同一个目录，返回该目录路径。
fs::path save_frame(const fs::path& parent, const std::vector<std::uint16_t>& pixels,
                    const std::string& metadata) {
    // mkdtemp 创建唯一目录，重复或并行运行时各自使用自己的输出路径。
    std::string pattern = (parent / "run-XXXXXX").string();
    if (!mkdtemp(pattern.data()))
        throw std::system_error(errno, std::generic_category(), "create run directory");
    fs::path run = pattern;
    try {
        // 二进制写入像素缓冲的原始字节。尺寸、像素格式和步幅由伴随的文本文件记录。
        std::ofstream out;
        out.exceptions(std::ios::failbit | std::ios::badbit);
        out.open(run / "frame.raw", std::ios::binary);
        out.write(reinterpret_cast<const char*>(pixels.data()), pixels.size() * sizeof(pixels[0]));
        out.close();
        out.open(run / "frame.txt");
        out << metadata;
        out.close();
    } catch (...) {
        // 写入失败时清理本次生成的不完整结果，并保留原始异常。
        std::error_code ignored;
        fs::remove(run / "frame.raw", ignored);
        fs::remove(run / "frame.txt", ignored);
        fs::remove(run, ignored);
        throw;
    }
    return run;
}

// 打开已由 SDK 枚举确认的相机，取 count 帧并用最后一帧生成一份实验记录。
void capture(const ToupcamDeviceV2& device, int count, const fs::path& parent) {
    // 1. 准备输出位置并打开相机。unique_ptr 在异常退出时也会调用 Toupcam_Close。
    fs::create_directories(parent);
    std::unique_ptr<Toupcam_t, decltype(&Toupcam_Close)> camera(Toupcam_Open(device.id), Toupcam_Close);
    if (!camera) throw std::runtime_error("Toupcam_Open failed; check device access and other camera clients");
    HToupcam h = camera.get();

    // 2. 配置连续采集和未打包的 RAW12。高位补零使 12 位有效值落在 16 位容器的低位。
    check(Toupcam_put_Option(h, TOUPCAM_OPTION_TRIGGER, 0), "continuous acquisition");
    check(Toupcam_put_Option(h, TOUPCAM_OPTION_RAW, 1), "RAW mode");
    check(Toupcam_put_Option(h, TOUPCAM_OPTION_PIXEL_FORMAT, TOUPCAM_PIXELFORMAT_RAW12), "RAW12");
    check(Toupcam_put_Option(h, TOUPCAM_OPTION_ZERO_PADDING, 0), "high-bit zero padding");
    // 用 SDK 返回的格式和最终尺寸确认布局。YYYY 是本实验的单通道 FourCC。
    unsigned fourcc = 0, valid_bits = 0;
    int width = 0, height = 0;
    check(Toupcam_get_RawFormat(h, &fourcc, &valid_bits), "get_RawFormat");
    check(Toupcam_get_FinalSize(h, &width, &height), "get_FinalSize");
    if (fourcc != 0x59595959u /* YYYY */ || valid_bits != 12 || width <= 0 || height <= 0)
        throw std::runtime_error("expected single-channel RAW12 (YYYY) and positive dimensions");

    // 3. 由应用分配一帧缓冲并计算步幅。取帧时使用 rowPitch=-1，行尾无对齐填充。
    // RAW12 每个像素占一个 uint16_t，stride 是相邻两行起点之间的字节数。
    std::vector<std::uint16_t> pixels;
    if (static_cast<std::size_t>(width) > pixels.max_size() / height)
        throw std::runtime_error("image exceeds the addressable buffer size");
    pixels.resize(static_cast<std::size_t>(width) * height);
    const auto stride = static_cast<std::size_t>(width) * sizeof(pixels[0]);
    const auto frame_bytes = stride * height;
    // 读出当前曝光设置用于记录。相机和 SDK 继续按当前模式控制曝光。
    int auto_exposure = 0;
    unsigned initial_exposure = 0;
    const bool have_auto_exposure = SUCCEEDED(Toupcam_get_AutoExpoEnable(h, &auto_exposure));
    const bool have_initial_exposure = SUCCEEDED(Toupcam_get_ExpoTime(h, &initial_exposure));

    // 4. 启动拉取模式。两个 nullptr 表示此处没有注册事件回调，由主线程等待取帧。
    check(Toupcam_StartPullModeWithCallback(h, nullptr, nullptr), "StartPullModeWithCallback");
    ToupcamFrameInfoV4 info{};
    Clock::time_point first_frame;
    std::clock_t first_cpu = 0;
    for (int i = 0; i < count; ++i) {
        // 每次最多等 5000 ms。bStill=0 取实时帧，RAW 模式忽略 bits 参数。
        // 成功返回后 pixels 含有一帧像素，下一次调用会在同一块内存写入新帧。
        check(Toupcam_WaitImageV4(h, 5000, pixels.data(), 0, 0, -1, &info), "WaitImageV4");
        if (info.v3.width != static_cast<unsigned>(width) || info.v3.height != static_cast<unsigned>(height))
            throw std::runtime_error("frame dimensions differ from get_FinalSize");
        // 以首帧和末帧到达的时间差计速，跳过首帧之前的启动等待。
        if (i == 0) {
            first_frame = Clock::now();
            first_cpu = std::clock();
        }
    }
    const double seconds = std::chrono::duration<double>(Clock::now() - first_frame).count();
    const auto last_cpu = std::clock();

    // 5. 结束计时后再查询曝光并关闭相机。最后一帧仍由应用的 pixels 持有。
    unsigned final_exposure = 0;
    const bool have_final_exposure = SUCCEEDED(Toupcam_get_ExpoTime(h, &final_exposure));
    check(Toupcam_Stop(h), "Stop");
    camera.reset();

    // 6. 写出最后一帧和元数据。像素按本机小端字节序保存，写盘在采集计时之外。
    static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__, "this RAW writer targets little-endian Linux");
    std::ostringstream meta;
    meta << "model=" << device.model->name << "\nsdk=" << Toupcam_Version()
         << "\nwidth=" << width << "\nheight=" << height << "\nfourcc=YYYY\npixel_format=RAW12"
         << "\nvalid_bits=" << valid_bits << "\ncontainer_bits=16\nbyte_order=little\nvalid_lsb=0"
         << "\nstride_bytes=" << stride << "\nframe_bytes=" << frame_bytes << "\nframes_received=" << count << '\n';
    // SDK 通过 flag 标出有效的帧元数据。另行查询的曝光值反映查询当时的相机设置。
    if (info.v3.flag & TOUPCAM_FRAMEINFO_FLAG_SEQ) meta << "last_sequence=" << info.v3.seq << '\n';
    if (info.v3.flag & TOUPCAM_FRAMEINFO_FLAG_EXPOTIME) meta << "last_exposure_us=" << info.v3.expotime << '\n';
    if (have_auto_exposure) meta << "auto_exposure_mode=" << auto_exposure << '\n';
    if (have_initial_exposure) meta << "exposure_before_stream_us=" << initial_exposure << '\n';
    if (have_final_exposure) meta << "exposure_after_capture_us=" << final_exposure << '\n';
    // N 帧之间有 N-1 个间隔。吞吐只计应用收到的帧负载，CPU 时间涵盖进程内各线程。
    if (count > 1 && seconds > 0) {
        const double fps = (count - 1) / seconds;
        meta << std::fixed << std::setprecision(3) << "interval_s=" << seconds << "\nreceived_fps=" << fps
             << "\npayload_MiB_s=" << fps * frame_bytes / (1024.0 * 1024.0) << '\n';
        if (first_cpu != -1 && last_cpu != -1)
            meta << "process_cpu_pct=" << 100.0 * (last_cpu - first_cpu) / CLOCKS_PER_SEC / seconds << '\n';
    }
    const auto run = save_frame(parent, pixels, meta.str());
    std::cout << meta.str() << "saved=" << run.string() << '\n';
}

// 程序入口。list 用于确认 SDK 识别结果，capture 用于实际取帧。
int main(int argc, char* argv[]) try {
    // 1. 先校验命令形式和正整数帧数，再访问相机。
    const bool list = argc == 2 && std::string_view(argv[1]) == "list";
    int frames = 0;
    if (!list) {
        if (argc != 4 || std::string_view(argv[1]) != "capture")
            throw std::runtime_error("usage: swir_capture list | swir_capture capture FRAMES OUTPUT_PARENT");
        const std::string_view n = argv[2];
        const auto end = n.data() + n.size();
        const auto parsed = std::from_chars(n.data(), end, frames);
        if (parsed.ec != std::errc{} || parsed.ptr != end || frames < 1)
            throw std::runtime_error("FRAMES must be a positive integer");
    }

    // 2. 由 SDK 枚举设备。采集时只接受唯一一台目标型号，避免选错相机。
    ToupcamDeviceV2 devices[TOUPCAM_MAX]{};
    const unsigned n = Toupcam_EnumV2(devices);
    if (!n) throw std::runtime_error("no camera enumerated by ToupCamSDK; check lsusb and device access");
    const ToupcamDeviceV2* target = nullptr;
    for (unsigned i = 0; i < n; ++i) {
        const auto& d = devices[i];
        if (list) std::cout << i << "  " << d.displayname << "  model=" << d.model->name << '\n';
        if (!list && d.model->name == target_model) {
            if (target) throw std::runtime_error("several SWIR1300KMB-UMV cameras present; connect one for this lab");
            target = &d;
        }
    }
    // 3. 把匹配到的设备、帧数和输出目录交给采集函数。
    if (!list) {
        if (!target) throw std::runtime_error("SWIR1300KMB-UMV missing; use 'list' to check detected models");
        capture(*target, frames, argv[3]);
    }
    return 0;
} catch (const std::exception& error) {
    // 统一把参数、SDK 或写盘错误输出到 stderr，并让 Shell 获得非零退出码。
    std::cerr << error.what() << '\n';
    return 1;
}
