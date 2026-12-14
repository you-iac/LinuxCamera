// 单帧调试路线：从 main() 的枚举开始，在 capture() 搜索「断点 2」到「断点 4」。
// 第一遍跟清楚设备怎样选中、帧缓冲怎样分配、SDK 何时填好像素，以及怎样写出原始字节。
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
        out.open(metadata_path);
        out << metadata;
        out.close();
        std::cerr << "[info] 已写入帧元数据 " << metadata_path << "。\n";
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
    // 准备输出位置并打开相机。unique_ptr 在异常退出时也会调用 Toupcam_Close。
    const bool created = fs::create_directories(parent);
    // 首次运行示例：[info] 已创建输出目录 "captures"。
    std::cerr << "[info] " << (created ? "已创建输出目录 " : "输出目录已存在 ")
              << parent << "。\n";
    std::unique_ptr<Toupcam_t, decltype(&Toupcam_Close)> camera(Toupcam_Open(device.id), Toupcam_Close);
    if (!camera) throw std::runtime_error("Toupcam_Open failed; check device access and other camera clients");
    // camera 持有相机并负责关闭，h 供后续 SDK 调用使用。
    HToupcam h = camera.get();
    std::cerr << "[info] 已打开相机 " << device.model->name << "，可以配置采集参数。\n";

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
    // 读出当前曝光设置用于记录。相机和 SDK 继续按当前模式控制曝光。
    int auto_exposure = 0;
    unsigned initial_exposure = 0;
    // SDK 的模式值：0 表示关闭自动曝光，1 表示连续自动曝光，2 表示单次自动曝光。
    const bool have_auto_exposure = SUCCEEDED(Toupcam_get_AutoExpoEnable(h, &auto_exposure));
    std::cerr << "[info] 自动曝光模式："
              << (have_auto_exposure ? std::to_string(auto_exposure) : "未读到") << "。\n";
    const bool have_initial_exposure = SUCCEEDED(Toupcam_get_ExpoTime(h, &initial_exposure));
    std::cerr << "[info] 采集前曝光时间："
              << (have_initial_exposure ? std::to_string(initial_exposure) + " 微秒" : "未读到") << "。\n";

    // 两个 nullptr 表示不注册事件回调。启动之后由主线程等待并取出完整帧。
    // 要排查启动失败，可停在 check() 调用处，以十六进制查看 start_result。
    const HRESULT start_result = Toupcam_StartPullModeWithCallback(h, nullptr, nullptr);
    check(start_result, "StartPullModeWithCallback");
    // stderr 示例：StartPullModeWithCallback failed: 0x80070005 (check the USB device node's read/write permissions)
    // 本实验曾在 USB 节点缺少写权限时看到此输出，说明已走到 SDK 启动采集这一步。
    std::cerr << "[info] 已启动拉取模式，开始等待首帧，每帧最多等待 5000 毫秒。\n";
    ToupcamFrameInfoV4 info{};
    Clock::time_point first_frame, last_frame;
    std::clock_t first_cpu = 0;
    std::clock_t last_cpu = 0;
    for (int i = 0; i < count; ++i) {
        // 每次最多等 5000 ms，bStill=0 取实时帧，RAW 模式忽略 bits。
        const HRESULT wait_result = Toupcam_WaitImageV4(
            h, 5000, pixels.data(), /* bStill */ 0, /* bits */ 0, /* rowPitch */ -1, &info);
        check(wait_result, "WaitImageV4");
        // 断点 3：停在下面的尺寸检查，查看 info.v3.width、info.v3.height 和 pixels。
        // 此时 SDK 已填好整帧，像素值应在 0..4095。下一次取帧会覆盖同一个缓冲。
        // 调试器示例：info.v3.width=1280，info.v3.height=1024。这里是 SDK 实际返回的帧尺寸。
        if (info.v3.width != static_cast<unsigned>(width) || info.v3.height != static_cast<unsigned>(height))
            throw std::runtime_error("frame dimensions differ from get_FinalSize");
        // 以首帧和末帧到达的时间差计速，跳过首帧之前的启动等待。
        if (i == 0) {
            first_frame = Clock::now();
            first_cpu = std::clock();
        }
        if (i + 1 == count) {
            last_frame = Clock::now();
            last_cpu = std::clock();
        }
        // 单帧采集示例：[info] 已收到第 1/1 帧，1280 × 1024，2621440 字节。
        std::cerr << "[info] 已收到第 " << i + 1 << '/' << count << " 帧，"
                  << info.v3.width << " × " << info.v3.height << "，" << frame_bytes << " 字节。\n";
    }
    const double seconds = std::chrono::duration<double>(last_frame - first_frame).count();

    // 结束计时后再查询曝光并关闭相机。最后一帧仍由应用的 pixels 持有。
    unsigned final_exposure = 0;
    const bool have_final_exposure = SUCCEEDED(Toupcam_get_ExpoTime(h, &final_exposure));
    std::cerr << "[info] 采集后曝光时间："
              << (have_final_exposure ? std::to_string(final_exposure) + " 微秒" : "未读到") << "。\n";
    check(Toupcam_Stop(h), "Stop");
    std::cerr << "[info] 已停止采集。\n";
    camera.reset();
    std::cerr << "[info] 已关闭相机，最后一帧仍保留在应用缓冲中。\n";

    // 写出最后一帧和元数据。像素按本机小端字节序保存，写盘在采集计时之外。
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
    // 断点 4：停在 save_frame() 调用处。相机已关闭，最后一帧还在应用的 pixels 中。
    // F10 执行保存后查看 run，再用 frame.txt 的步幅和高度核对 frame.raw 的大小。
    // stdout 示例：saved=captures/run-a1B2c3。后缀每次生成，该目录里有 frame.raw 和 frame.txt。
    const auto run = save_frame(parent, pixels, meta.str());
    std::cerr << "[info] 采集完成，结果保存在 " << run << "。\n";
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
        // string_view 借用 argv[2] 的字符。from_chars 解析整数，parsed.ptr 指向首个未解析字符。
        const std::string_view n = argv[2];
        const auto end = n.data() + n.size();
        const auto parsed = std::from_chars(n.data(), end, frames);
        if (parsed.ec != std::errc{} || parsed.ptr != end || frames < 1)
            throw std::runtime_error("FRAMES must be a positive integer");
    }
    // 参数解析示例：
    //   swir_capture list                    → [info] 参数校验通过，准备列出相机。
    //   swir_capture capture 1 captures      → [info] 参数校验通过，准备采集 1 帧，输出目录为 captures。
    //   swir_capture capture                 → stderr: usage: swir_capture list | swir_capture capture FRAMES OUTPUT_PARENT
    //   swir_capture capture 0 captures      → stderr: FRAMES must be a positive integer（帧数小于 1）。
    //   swir_capture capture 1x captures     → stderr: FRAMES must be a positive integer（parsed.ptr 指向 x）。
    // 中文进度提示写到 stderr，设备列表和采集结果写到 stdout。
    if (list) {
        std::cerr << "[info] 参数校验通过，准备列出相机。\n";
    } else {
        std::cerr << "[info] 参数校验通过，准备采集 " << frames
                  << " 帧，输出目录为 " << argv[3] << "。\n";
    }

    // 2. 由 SDK 枚举设备。采集时只接受唯一一台目标型号，避免选错相机。
    ToupcamDeviceV2 devices[TOUPCAM_MAX]{};
    const unsigned n = Toupcam_EnumV2(devices);
    // 断点 1：停在下面的判断，查看 n。n > 0 时展开 devices 查看 model->name。
    // n=1 表示 SDK 识别了一台设备，还需在循环中核对型号。n=0 时 stderr 会提示检查 lsusb 和访问权限。
    if (!n) throw std::runtime_error("no camera enumerated by ToupCamSDK; check lsusb and device access");
    std::cerr << "[info] SDK 识别到 " << n << " 台相机。\n";
    const ToupcamDeviceV2* target = nullptr;
    for (unsigned i = 0; i < n; ++i) {
        const auto& d = devices[i];
        if (list) {
            // stdout 示例：[info] 相机 0，名称 SWIR1300KMB-UMV，型号 SWIR1300KMB-UMV。
            std::cout << "[info] 相机 " << i << "，名称 " << d.displayname
                      << "，型号 " << d.model->name << "。" << std::endl;
        }
        if (!list && d.model->name == target_model) {
            if (target) throw std::runtime_error("several SWIR1300KMB-UMV cameras present; connect one for this lab");
            target = &d;
        }
    }
    // 3. 把匹配到的设备、帧数和输出目录交给采集函数。
    if (!list) {
        if (!target) throw std::runtime_error("SWIR1300KMB-UMV missing; use 'list' to check detected models");
        // 例如「[info] 已识别到目标相机 SWIR1300KMB-UMV，准备打开设备。」
        // 走到这里表示 SDK 枚举结果中有且仅有一台目标型号，相机将在 capture() 中打开。
        std::cerr << "[info] 已识别到目标相机 " << target->model->name << "，准备打开设备。\n";
        capture(*target, frames, argv[3]);
    }
    return 0;
} catch (const std::exception& error) {
    // 统一把参数、SDK 或写盘错误输出到 stderr，并让 Shell 获得非零退出码。
    std::cerr << error.what() << '\n';
    return 1;
}
