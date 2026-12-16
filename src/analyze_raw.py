"""离线分析 swir_capture 保存的 RAW12。依赖 Pillow，Linux 中文字体可用 fonts-noto-cjk。

默认：python3 src/analyze_raw.py 自动选择项目 captures/ 下最新的 frame.raw。
指定：python3 src/analyze_raw.py captures/20261216_110045_Manual_50ms_10frames/frame.raw
可一次传入多个 RAW 文件或采集目录，每张图写入对应目录的 <文件名>_analysis.png。
"""

import argparse
import math
import sys
from collections import Counter
from datetime import datetime
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont, ImageOps


def info(message):
    print(f"[info] {message}", file=sys.stderr, flush=True)


def latest_raw(directory):
    """按采集开始时间排序。同秒采集用 RAW 写入时间区分，生成 PNG 不会改变顺序。"""
    def capture_time(path):
        modified = path.stat().st_mtime_ns
        try:
            started = datetime.strptime(path.parent.name[:15], "%Y%m%d_%H%M%S")
        except ValueError:
            # 兼容实验 01 的 run-XXXXXX 目录，名称中没有采集时间。
            started = datetime.fromtimestamp(modified // 1_000_000_000)
        return started, modified

    info(f"正在查找 {directory} 下最新的采集记录。")
    files = (p for p in directory.glob("*/frame.raw") if p.is_file())
    latest = max(files, key=capture_time, default=None)
    if latest is None:
        raise FileNotFoundError(f"在 {directory} 的采集子目录中未找到 frame.raw")
    return latest


def read_raw(path):
    """按同名 txt 读取小端、低 12 位有效的单通道数据，跳过每行的填充字节。"""
    sidecar = path.with_suffix(".txt")
    meta = {}
    if sidecar.exists():
        info(f"读取帧元数据 {sidecar}")
        for line in sidecar.read_text(encoding="utf-8").splitlines():
            key, sep, value = line.partition("=")
            if sep:
                meta[key.strip()] = value.strip()
        expected = {"fourcc": "YYYY", "pixel_format": "RAW12", "valid_bits": "12",
                    "container_bits": "16", "byte_order": "little", "valid_lsb": "0"}
        for key, value in expected.items():
            if meta.get(key) != value:
                raise ValueError(f"要求 {key}={value}，实际为 {meta.get(key, '缺失')}")
        width, height, stride = (int(meta[k]) for k in ("width", "height", "stride_bytes"))
    else:
        info("没有同名 txt，按本实验默认布局解析：1280 × 1024，RAW12，小端 16 位容器，低位有效。")
        width, height, stride = 1280, 1024, 2560

    size = path.stat().st_size
    if min(width, height) <= 0 or stride < width * 2:
        raise ValueError(f"尺寸或行步幅无效：{width} × {height}，每行 {stride} 字节")
    if size != stride * height or int(meta.get("frame_bytes", size)) != size:
        raise ValueError(f"文件与帧布局不一致：实际 {size} 字节，步幅 × 高度 = {stride * height}")
    raw = Image.frombytes("I", (width, height), path.read_bytes(), "raw", "I;16", stride, 1)
    info(f"已读取 {width} × {height} 像素，每行 {stride} 字节。")
    return raw, meta


def analyze(values):
    """先按原始灰度计数，再计算整帧总体标准差。这里的波动也包含场景纹理。"""
    counts = Counter(values)
    low, high = min(counts), max(counts)
    if high > 4095:
        raise ValueError(f"像素最大值 {high} 超出 RAW12 范围，请检查字节序和有效位位置")
    total = len(values)
    mean = sum(gray * n for gray, n in counts.items()) / total
    std = math.sqrt(sum((gray - mean) ** 2 * n for gray, n in counts.items()) / total)
    info(f"灰度范围 {low}～{high}，平均灰度 {mean:.3f}，空间标准差 {std:.3f}。")
    return counts, mean, std


def render(raw, meta, values, counts, mean, std):
    """固定映射用于比较曝光，逐帧拉伸用于查看细节。两者都不修改原始数据。"""
    low, high = min(counts), max(counts)
    total = len(values)
    page = Image.new("RGB", (1440, 1160), "#f4f7fa")
    draw = ImageDraw.Draw(page)
    ink, muted, teal, orange = "#102b40", "#455f73", "#087d83", "#da602e"
    try:
        font = ImageFont.truetype("NotoSansCJK-Regular.ttc", 22, index=2)
        chinese = True
    except OSError:
        info("未找到 Noto Sans CJK 中文字体，使用英文图表。")
        font = ImageFont.truetype("DejaVuSans.ttf", 22)
        chinese = False

    def label(x, y, text, size=22, color=ink, anchor="lm"):
        draw.text((x, y), text, fill=color, font=font.font_variant(size=size), anchor=anchor)

    def tr(zh, en):
        return zh if chinese else en

    draw.rectangle((0, 0, 1440, 96), fill=ink)
    label(48, 48, tr("RAW12   /   单帧灰度分析", "RAW12   /   Frame analysis"), 33, "white")
    exposure = ""
    if "requested_exposure_us" in meta:
        exposure = tr("手动请求 ", "Manual request ") + f"{int(meta['requested_exposure_us']) / 1000:g} ms"
    elif meta.get("auto_exposure_mode") in ("1", "2"):
        exposure = tr("自动曝光", "Auto exposure")
    details = [meta.get("model"), f"{raw.width} × {raw.height}", exposure]
    if "last_sequence" in meta:
        details.append("SEQ " + meta["last_sequence"])
    label(1392, 48, "    /    ".join(filter(None, details)), 21, "#bce6ea", "rm")

    stats = [(tr("最小值", "Min"), low), (tr("最大值", "Max"), high),
             (tr("平均灰度", "Mean"), f"{mean:.3f}"), (tr("空间标准差", "Spatial SD"), f"{std:.3f}"),
             (tr("零值占比", "Zero"), f"{counts[0] / total:.4%}"),
             (tr("满量程占比", "At 4095"), f"{counts[4095] / total:.4%}")]
    for i, (name, value) in enumerate(stats):
        label(48 + 228*i, 137, name, 20, muted)
        label(48 + 228*i, 179, str(value), 33)

    # 与 C++ 预览使用相同的四舍五入规则。整帧同值时回退到固定映射，避免除零。
    fixed = bytes(v >> 4 for v in range(4096))
    span = high - low
    stretch = fixed if not span else bytes(
        max(0, min(255, ((v - low) * 255 + span // 2) // span)) for v in range(4096))
    right = tr("逐帧拉伸", "Frame stretch") + f"    {low} – {high}"
    if not span:
        right = tr("恒定灰度，沿用固定映射", "Constant frame, fixed scale")
    for x, title, table in [(48, tr("固定映射", "Fixed scale") + "    0 – 4095", fixed),
                            (736, right, stretch)]:
        label(x, 243, title, 24)
        pixels = bytes(map(table.__getitem__, values))
        view = Image.frombytes("L", raw.size, pixels)
        view = ImageOps.contain(view, (656, 525))
        page.paste(view, (x + (656 - view.width)//2, 270 + (525 - view.height)//2))

    # 横轴从 0 起，按峰值灰度自适应分组，避免暗帧全部挤在左边。纵轴是每组像素数。
    step = max(1, (high + 256) // 256)
    bins = [0] * 256
    for value, n in counts.items():
        bins[value // step] += n
    label(48, 840, tr("原始灰度直方图", "RAW histogram"), 26)
    label(1392, 840, tr(f"每组 {step} 个灰度级    /    纵轴为像素数", f"{step} DN per bin    /    Pixel count"), 20, muted, "rm")
    peak = max(bins)
    for fraction in (0, 0.5, 1):
        y = 1080 - round(192 * fraction)
        draw.line((112, y, 1392, y), fill="#c9d6df")
        label(100, y, str(round(peak * fraction)), 17, muted, "rm")
    for i, n in enumerate(bins):
        if n:
            x = 112 + i * 5
            draw.rectangle((x, 1080 - max(1, round(n * 192 / peak)), x + 4, 1079), fill=teal)
    for i in range(0, 257, 32):
        label(112 + i*5, 1110, str(min(i*step, 256*step-1)), 18, muted, "mm")
    x = 112 + round(mean * 1280 / (256 * step))
    draw.line((x, 878, x, 1080), fill=orange, width=3)
    label(462, 840, tr("均值 ", "Mean ") + f"{mean:.3f}", 21, orange)
    return page


def main():
    parser = argparse.ArgumentParser(description="从 SWIR RAW12 生成灰度分析 PNG（同名结果会更新）")
    parser.add_argument("inputs", nargs="*", type=Path, help="一个或多个 .raw 文件或采集目录，默认分析项目 captures/ 下最新一帧")
    inputs = parser.parse_args().inputs
    if not inputs:
        try:
            inputs = [latest_raw(Path(__file__).resolve().parents[1] / "captures")]
        except OSError as error:
            print(f"[error] {error}", file=sys.stderr)
            return 1
    failed = False
    for path in inputs:
        if path.is_dir():
            path = path / "frame.raw"
        try:
            if path.suffix.lower() != ".raw":
                raise ValueError("请输入 .raw 文件或包含 frame.raw 的目录")
            info(f"开始分析 {path}")
            raw, meta = read_raw(path)
            # Pillow 的 I 模式已解码为本机 32 位整数，复用同一份像素做统计和预览。
            values = memoryview(raw.tobytes()).cast("I")
            report = render(raw, meta, values, *analyze(values))
            output = path.with_name(path.stem + "_analysis.png")
            report.save(output)
            info(f"已写入分析图 {output}")
            print(output)
        except (OSError, KeyError, ValueError) as error:
            print(f"[error] {path}：{error}", file=sys.stderr)
            failed = True
    return int(failed)


if __name__ == "__main__":
    sys.exit(main())
