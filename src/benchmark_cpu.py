"""在项目根目录运行 python3 src/benchmark_cpu.py。使用真实相机，按轮次交错采集。"""

import csv
import subprocess
import sys
from datetime import datetime
from pathlib import Path

# 同一份二进制，单独控制灰度计算和日志。每轮改变顺序，减小时间漂移的影响。
GROUPS = {"A": ["--no-gray", "--no-frame-log"], "B": ["--no-frame-log"],
          "C": ["--no-gray"], "D": []}
FIELDS = ("gray_statistics frame_log frames_received requested_exposure_us interval_s "
          "process_cpu_s process_cpu_pct cpu_ms_per_interval received_fps payload_MiB_s "
          "sequence_gaps missing_sequences sequence_duplicates sequence_backwards").split()


def capture(root, run, group):
    log = root / f"{run}-{group}.log"
    cmd = ["./build/swir_capture", "capture", "1000", str(root), "--exposure", "10000", *GROUPS[group]]
    print(f"[info] 第 {run} 轮 {group} 组，等待 1000 帧，每帧最多等待 5000 毫秒，日志 {log}", file=sys.stderr, flush=True)
    with log.open("w") as out:
        result = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=out, text=True)
    if result.returncode:
        raise RuntimeError(log.read_text()[-700:])
    meta = dict(line.split("=", 1) for line in result.stdout.splitlines())
    folder = Path(meta["saved"])
    with (folder / "frames.csv").open() as stream:
        rows = list(csv.DictReader(stream))
    gray, verbose = group in "BD", group in "CD"
    expected = dict(frame_delay_ms="0", realtime="0", auto_exposure_mode="0",
                    width="1280", height="1024", pixel_format="RAW12", frames_received="1000",
                    gray_statistics=str(int(gray)), frame_log=str(int(verbose)), sequence_pairs="999")
    if (any(meta.get(k) != v for k, v in expected.items()) or len(rows) != 1000
            or any(bool(r["mean_gray"]) != gray or r["exposure_setting_us"] != "10000" for r in rows)
            or log.read_text().count("已收到第 ") != (1000 if verbose else 0)
            or (folder / "frame.raw").stat().st_size != 2621440):
        raise ValueError(f"采集条件或结果不符，请检查 {folder} 和 {log}")
    print(f"[info] {group} 组已核对，CPU {meta['process_cpu_pct']}%，{meta['received_fps']} FPS", file=sys.stderr)
    return [run, group, folder.name, *(meta[k] for k in FIELDS)]


def main():
    root = Path("captures") / datetime.now().strftime("cpu_%Y%m%d_%H%M%S")
    root.mkdir(parents=True)
    print(f"[info] 已创建实验目录 {root}", file=sys.stderr)
    with (root / "runs.csv").open("w", newline="") as out:
        writer = csv.writer(out, lineterminator="\n")
        writer.writerow(["round", "group", "folder", *FIELDS])
        for run, order in enumerate(("ABCD", "DCBA", "BDAC"), 1):
            for group in order:
                writer.writerow(capture(root, run, group))
                out.flush()
    print(root / "runs.csv")


if __name__ == "__main__":
    main()
