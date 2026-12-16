"""从 benchmark_cpu.py 的 runs.csv 生成 CPU 对照图。用法：python3 src/plot_cpu.py 路径/runs.csv"""

import argparse
import csv
import math
import statistics
import sys
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont


def draw_report(rows):
    """每行展示同一组的三轮原始值和均值，横轴按实测范围缩放。"""
    labels = {"A": "基础采集", "B": "加灰度统计", "C": "加逐帧日志", "D": "灰度与日志"}
    groups = {g: [r for r in rows if r["group"] == g] for g in labels}
    if len(rows) != 12 or any(sorted(r["round"] for r in group) != ["1", "2", "3"]
                              for group in groups.values()):
        raise ValueError("需要 A～D 每组各 3 轮完整数据")
    colors = ["#007D79", "#4462C4", "#C55523"]
    ink, muted = "#132F44", "#496278"
    page = Image.new("RGB", (1440, 870), "#F1F5F8")
    draw = ImageDraw.Draw(page)
    font = ImageFont.truetype("NotoSansCJK-Regular.ttc", 24, index=2)

    def label(x, y, text, size=23, color=ink, anchor="lm"):
        draw.text((x, y), text, font=font.font_variant(size=size), fill=color, anchor=anchor)

    draw.rectangle((0, 0, 1440, 108), fill=ink)
    label(44, 52, "实验 02    /    每帧处理任务与 CPU 负载", 34, "white")
    for i, color in enumerate(colors):
        x = 910 + 128*i
        draw.ellipse((x-9, 43, x+9, 61), fill=color, outline="white", width=2)
        label(x+20, 52, f"第 {i+1} 轮", 20, "white")
    label(1390, 52, "◆ 均值", 20, "white", "rm")
    label(44, 148, "SWIR1300KMB-UMV    /    1280 × 1024 RAW12    /    10 ms    /    Release    /    每次 1000 帧", 24, muted)
    for y, key, title, step in [(192, "process_cpu_pct", "进程 CPU 占用率（%）", 1),
                               (504, "cpu_ms_per_interval", "每个取帧间隔的 CPU 时间（ms）", 0.1)]:
        values = [float(r[key]) for r in rows]
        lo = math.floor(min(values)/step)*step - step/2
        hi = math.ceil(max(values)/step)*step + step/2

        def pos(value):
            return 300 + 935 * (value - lo) / (hi - lo)

        draw.rounded_rectangle((30, y, 1410, y+292), radius=14, fill="white")
        label(55, y+35, title, 25)
        label(1370, y+35, "三轮均值", 18, muted, "rm")
        for tick in range(6):
            v = lo + (hi-lo) * tick / 5
            x = pos(v)
            draw.line((x, y+65, x, y+241), fill="#D9E3EB")
            label(x, y+263, f"{v:.2f}", 18, muted, "mm")
        for j, (g, group) in enumerate(groups.items()):
            cy = y+85+j*46
            nums = [float(r[key]) for r in sorted(group, key=lambda r: r["round"])]
            label(55, cy, g + "    " + labels[g])
            draw.line((pos(min(nums)), cy, pos(max(nums)), cy), fill="#9DB1C0", width=3)
            for i, v in enumerate(nums):
                x, yy = pos(v), cy + (i-1)*10
                draw.ellipse((x-6, yy-6, x+6, yy+6), fill=colors[i])
            avg = statistics.mean(nums)
            x = pos(avg)
            draw.polygon([(x-9, cy), (x, cy-9), (x+9, cy), (x, cy+9)], fill=ink, outline="white")
            label(1370, cy, f"{avg:.3f}", 23, ink, "rm")
    label(44, 832, "横轴局部放大，横线连接最小值与最大值。计时从首帧到末帧，共 999 个间隔，逐帧日志写入文件。", 20, muted)
    return page


def main():
    parser = argparse.ArgumentParser(description="绘制四组 CPU 对照实验的三轮分布和均值")
    parser.add_argument("csv", type=Path)
    path = parser.parse_args().csv
    with path.open() as stream:
        rows = list(csv.DictReader(stream))
    print(f"[info] 已读取 {len(rows)} 条记录，正在核对组别和轮次。", file=sys.stderr)
    output = path.with_suffix(".png")
    draw_report(rows).save(output)
    print(f"[info] 已保存 CPU 对照统计图 {output}", file=sys.stderr)
    print(output)


if __name__ == "__main__":
    main()
