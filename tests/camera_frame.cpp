#include "ICamera.h"

#include <cstring>
#include <iostream>
#include <utility>

static_assert(!std::is_copy_constructible_v<Frame>);
static_assert(std::is_nothrow_move_constructible_v<Frame>);

// Release 构建也执行所有检查。
void require(bool ok, const char* reason) {
    if (!ok) throw std::runtime_error(reason);
}

int main() try {
    // 一行 3 个 Mono8 像素，另有 1 字节填充。步幅不由像素数推算。
    const FrameFormat mono{3, 2, 0, PixelFormat::Mono8, 8, 8, 4, 8};
    auto bytes = std::make_shared<std::vector<std::uint8_t>>(8, 42);
    const auto view = view_of(*bytes);
    require(view.bytes_used == 8 && static_cast<const void*>(view.data) == bytes->data(),
            "8 位数据的地址或长度错误");
    Frame image({}, view, mono.buffer_bytes, bytes);
    require(mono.stride_bytes() == 4 && image.view().data[mono.stride_bytes()] == std::byte{42},
            "带填充的行布局错误");
    require(!image.info.sequence, "序号缺失时不应默认为 0");

    // 移交整帧后释放原始容器句柄，消费者仍然可以读取未截断的 12 位像素。
    const FrameFormat raw{2, 1, 0, PixelFormat::Mono12In16, 12, 16, 4, 4};
    auto words = std::make_shared<std::vector<std::uint16_t>>(2, 4095);
    const auto original = words->data();
    FrameInfo info;
    info.sequence = 0;
    Frame source(info, view_of(*words), raw.buffer_bytes, words);
    Frame received = std::move(source);
    words.reset();
    require(!source.view().data && source.view().bytes_used == 0, "已移交的帧仍暴露数据");
    require(received.info.sequence == 0 && received.view().bytes_used == 4 &&
            static_cast<const void*>(received.view().data) == original, "帧交接改变了地址、长度或序号");
    std::uint16_t value = 0;
    std::memcpy(&value, received.view().data + sizeof(value), sizeof(value));
    require(value == 4095, "像素有效位丢失");

    // 只暴露本帧的有效字节，不把缓冲容量当成实际长度。
    const FrameFormat compressed{3, 2, 0, PixelFormat::MJPEG, 8, 0, 0, 8};
    Frame partial({}, {view.data, 6}, compressed.buffer_bytes, bytes);
    require(partial.view().bytes_used == 6 && compressed.buffer_bytes == 8, "帧长度错误");
    for (auto invalid : {FrameView{}, FrameView{view.data, 9}, FrameView{nullptr, 6}}) {
        try {
            Frame bad({}, invalid, compressed.buffer_bytes, bytes);
            throw std::runtime_error("未拒绝无效帧");
        } catch (const std::invalid_argument&) {}
    }
    std::cout << "字节视图、帧布局、元数据和生命周期检查通过。\n";
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
