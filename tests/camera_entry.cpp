#include "ICamera.h"

#include <stdexcept>
#include <vector>

void capture(ICamera& camera);

namespace {

// 只提供 ICamera 约定的操作，使用 8 位图像验证采集循环不依赖 RAW12。
class TestCamera final : public ICamera {
public:
    FrameFormat format() const override {
        if (++format_queries_ > 1) throw std::logic_error("同一轮采集不应重复查询格式");
        return {2, 1, 0, PixelFormat::Mono8, 8, 8, 2, 2};
    }

    void start() override { streaming_ = true; }

    Frame acquire(unsigned timeout_ms) override {
        if (!streaming_ || !timeout_ms) throw std::logic_error("取帧前应启动采集并指定超时");
        FrameInfo info;
        info.sequence = count_++;
        return Frame(info, view_of(*pixels_), pixels_->size(), pixels_);
    }

    void stop() override {
        if (!streaming_ || count_ != 100 || format_queries_ != 1)
            throw std::logic_error("预期查询一次格式并连续采集 100 帧");
        streaming_ = false;
    }

    void close() override {
        if (streaming_) throw std::logic_error("关闭前应先停流");
    }

private:
    mutable unsigned format_queries_ = 0;
    bool streaming_ = false;
    unsigned count_ = 0;
    std::shared_ptr<std::vector<std::uint8_t>> pixels_ =
        std::make_shared<std::vector<std::uint8_t>>(2);
};

} // namespace

int main() {
    TestCamera camera;
    capture(camera);
    camera.close();
}
