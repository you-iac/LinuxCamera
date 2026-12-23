#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <stdexcept>
#include <type_traits>
#include <vector>

// 公共格式描述内存中的排列。设备适配器负责从 SDK 或驱动的格式码转换。
enum class PixelFormat {
    Unknown, Mono8, Mono12In16, Mono12Packed, Mono16, YUYV, RGB888, MJPEG
};

struct FrameFormat {
    unsigned width = 0;
    unsigned height = 0;
    unsigned fourcc = 0;  // 设备原始格式码，供保存和排查使用。
    PixelFormat pixel_format = PixelFormat::Unknown;
    unsigned valid_bits = 0;     // 单分量有效位数，例如 12。
    unsigned storage_bits = 0;   // 每像素平均存储位数，变长压缩格式填 0。
    std::size_t row_stride_bytes = 0; // 相邻两行的字节距离，含行尾填充。
    std::size_t buffer_bytes = 0;     // 接收缓冲容量需求，可能大于本帧有效长度。

    // 保留原有布局查询接口。复制本帧时使用 FrameView::bytes_used。
    std::size_t stride_bytes() const { return row_stride_bytes; }
    std::size_t frame_bytes() const { return buffer_bytes; }
};

struct FrameInfo {
    // 用主机单调时钟统计收帧间隔。设备时间戳仅在同一时钟域内比较。
    std::chrono::steady_clock::time_point arrival{};
    std::optional<std::uint32_t> sequence; // 0 是有效序号，缺失时为空。
    std::optional<std::uint64_t> device_timestamp_us;
    std::optional<unsigned> exposure_us;         // 仅记录本帧携带的曝光时间。
    std::optional<unsigned> exposure_setting_us; // 缺少帧曝光时回读的当前设置，可能对应后续帧。
};

// 只读字节视图。它借用原始内存，不能单独延长缓冲区的生命周期。
struct FrameView {
    const std::byte* data = nullptr;
    std::size_t bytes_used = 0;
};

// 类型 T 只影响字节数。保留原始位模式，不转换像素，也不复制图像。
template<class T>
FrameView view_of(const std::vector<T>& pixels) {
    static_assert(std::is_trivially_copyable_v<T>, "像素元素必须可以按字节复制");
    return {reinterpret_cast<const std::byte*>(pixels.data()), pixels.size() * sizeof(T)};
}

// 禁止从临时 vector 借用地址，避免离开当前表达式后地址失效。
template<class T>
FrameView view_of(const std::vector<T>&&) = delete;

// 图像布局由本轮采集保存。Frame 只持有逐帧信息和图像内存，容量仅用于构造时校验。
class Frame {
public:
    Frame(FrameInfo metadata, FrameView pixels, std::size_t buffer_bytes,
          const std::shared_ptr<const void>& owner)
        : info(metadata), data_(owner, pixels.data), size_(pixels.bytes_used) {
        if (!owner || !data_ || !size_ || size_ > buffer_bytes)
            throw std::invalid_argument("请检查帧缓冲的持有者、有效地址、字节数与容量");
    }

    Frame(Frame&&) noexcept = default;
    Frame& operator=(Frame&&) noexcept = default;
    Frame(const Frame&) = delete;
    Frame& operator=(const Frame&) = delete;

    // 消费者持有 Frame 期间可以读取视图，释放后不再使用该地址。
    FrameView view() const & { return {data_.get(), data_ ? size_ : 0}; }
    FrameView view() const && = delete;

    FrameInfo info;

private:
    std::shared_ptr<const std::byte> data_;
    std::size_t size_;
};

struct ExposureRange {
    unsigned min_us;
    unsigned max_us;
    unsigned default_us;
};

// 选择设备和协商格式由具体相机完成。应用层只依赖公共布局、取帧和启停接口。
class ICamera {
public:
    virtual ~ICamera() = default;
    // 启动前保存本轮格式，直至这批帧处理完毕。重新配置后再次查询。
    virtual FrameFormat format() const = 0;
    virtual void start() = 0;
    virtual Frame acquire(unsigned timeout_ms) = 0;
    virtual void stop() = 0;
    virtual void close() = 0;
};
