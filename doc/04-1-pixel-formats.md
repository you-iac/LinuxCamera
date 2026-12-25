# 实验 04-1 · 像素格式与数据量

[返回实验计划](04-gstreamer-preview.md) · [命令与代码解读](#命令与代码解读) · [术语查询表](#术语查询表)

**目标**　拿到一帧字节后，能按 `FrameFormat` 找到任意像素，解释 RAW12 映射到 GRAY8 时丢失了什么，并用文件长度核对四种布局。

**复现范围**　以下步骤记录本地实验。运行命令需要配套的 `pixel_formats`、`gray8_test` 构建目标和 VS Code 调试配置，本次文档提交未包含这些改动。没有配套代码时，可用下表手算灰度值，再运行 [04-3 的独立单帧示例](04-3-gstreamer-basics.md#3-亲手跟踪一帧图像)。

**准备**　Linux、CMake、支持 C++17 的编译器。在仓库根目录的同一个 Bash 终端操作。前两步用内置样本，无需相机、厂商 SDK 或 GStreamer。第三步需要[实验 02](ToupTek/02-exposure-continuous-capture.md) 的一对 `frame.txt` 和 `frame.raw`。

## 1 构建并运行小图

先看内置的 4 × 2 样本。试着预测每个像素右移 4 位后的值，再核对程序输出。

| 行 | 第 0 列 | 第 1 列 | 第 2 列 | 第 3 列 | 行尾填充 |
|---|---|---|---|---|---|
| 0 | 0 | 15 | 16 | 31 | `FF FF` |
| 1 | 256 | 271 | 2048 | 4095 | `FF FF` |

```bash
cmake -S . -B build/lab04 -DBUILD_TOUPTEK=OFF -DCMAKE_BUILD_TYPE=Debug
cmake --build build/lab04 --target pixel_formats gray8_test
run=$(mktemp -d build/lab04/run-XXXXXX)
build/lab04/pixel_formats "$run/tiny"
```

**预期**　原帧共 20 字节。终端输出 `GRAY8 像素 0 0 1 1 16 16 128 255`。

## 2 跟踪一行像素

在 Linux 环境安装 GDB 和 VS Code 的 C/C++ 扩展后，可以直接从这里开始调试。

1. 用 VS Code 打开仓库根目录，按 **Ctrl+Shift+D**，选择 **实验 04-1 像素单步调试（GDB）**，按 **F5**。程序会自动构建，停在 `src/preview/gray8.h` 第一次读取 `low` 的位置。
2. 按三次 **F10**，依次查看左侧「变量」中的 `low`、`high`、`raw12`。黄色箭头指向下一条待执行的语句。
3. 在 `if (raw12 > 4095)` 左侧单击加断点。按 **F5** 逐个查看后续像素。想直接看第二行第一个像素，可右键该断点，选择「编辑断点」，条件填 `y == 1 && x == 0`。
4. 对照下表，按 **F10** 执行完写入语句后展开 `gray`，检查对应位置。取消手动断点，按 **F5** 运行到结束。

| 坐标 (x, y) | low | high | raw12 | 预览值 |
|---|---:|---:|---:|---:|
| (1, 0) | 15 | 0 | 15 | 0 |
| (2, 0) | 16 | 0 | 16 | 1 |
| (0, 1) | 0 | 1 | 256 | 16 |

如已完成第一步，可在原终端查看第一步生成的文件。

```bash
od -An -tu1 -v "$run/tiny/preview.gray8"
od -An -tu1 -v "$run/tiny/preview.rgb"
od -An -tu1 -v "$run/tiny/preview.nv12"
```

**验收**　RGB888 中每个灰度值连续出现三次。NV12 前 8 个字节与 GRAY8 相同，末尾 4 个字节都是 128。能指出第二行首像素在原帧和预览中的偏移，并解释 256 和 271 为什么变成了同一个值。

## 3 核对真实 SWIR 帧

本例使用 SWIR1300KMB-UMV、10 ms 曝光的历史末帧。`captures/` 不随仓库提交，若本地目录不同，请将 `capture` 改为已有采集目录。

```bash
capture=captures/20261216_112428_Manual_10ms_1000frames
head -n 12 "$capture/frame.txt"
build/lab04/pixel_formats "$run/swir" "$capture"
wc -c "$capture/frame.raw" "$run/swir"/preview.*
od -An -tx1 -N 4 "$capture/frame.raw"
od -An -tu1 -N 2 "$run/swir/preview.gray8"
```

**验收**　对照 1280 × 1024、原帧步幅 2560 字节的实测文件长度。该末帧的前四个字节为 `02 01 dd 00`，前两个预览值为 `16 13`。其他画面的像素值会不同。

| 文件 | 布局 | 计算 | 字节数 |
|---|---|---:|---:|
| `frame.raw` | RAW12，16 位容器 | 2560 × 1024 | 2,621,440 |
| `preview.gray8` | GRAY8 | 1280 × 1024 | 1,310,720 |
| `preview.rgb` | RGB888 | 1280 × 1024 × 3 | 3,932,160 |
| `preview.nv12` | NV12 | 1280 × 1024 + 1280 × 512 | 1,966,080 |

## 4 检查异常输入

```bash
(cd build/lab04 && ctest -R '^gray8$' -V)
```

**验收**　发现并通过 1 项测试。打开 `tests/gray8.cpp`，找出容量足够但末行少一个字节的例子，说明为什么处理函数应在读像素前拒绝它。

## 命令与代码解读

### 1 从字节到预览

`BUILD_TOUPTEK=OFF` 跳过厂商 SDK。`mktemp` 为本轮创建独立目录。程序用法为 `pixel_formats 新输出目录 [采集目录]`，省略采集目录就使用内置小图。已有输出目录会被拒绝，重跑时重新生成 `run`。

```mermaid
flowchart LR
    F[FrameFormat] --> M[make_gray8]
    D[原始像素 data] -->|只读| M
    D --> A[原始数据分析]
    I[帧信息 info] --> A
    M --> G[独立 GRAY8]
    G --> R[RGB888]
    G --> N[NV12]
```

实验入口 `src/preview/pixel_formats.cpp` 用 `std::vector<std::uint8_t>` 保存字节。`view_of(data)` 只借用地址和有效长度，须在原帧释放前完成读取。每帧的序号、时间戳和曝光跟着 `info` 保留，像素转换只读格式和字节。

| 数据来源 | 调用方式 |
|---|---|
| 当前仓库的 [Frame](../src/ICamera.h) | `make_gray8(format, frame.view())` |
| 本实验的字节数组 | `make_gray8(format, view_of(data))` |
| 拟接入的新版结构体 | 若 `frame.data` 是只含本帧有效字节的 vector，且保留了 `view_of`，可用 `make_gray8(format, view_of(frame.data))`。接口同步后再核对。 |

### 2 找到像素再取高八位

本地的 `.vscode/launch.json` 通过 `.vscode/tasks.json` 自动编译 Debug 版本。首次暂停用的是一次性断点。每次启动都会为小图分配独立的 `build/lab04/step-XXXXXX/tiny` 输出路径，实际目录见运行日志。

本实验的 RAW12 用小端 16 位容器存放，低 12 位有效。当前 `FrameFormat` 没有字节序和有效位起点字段，离线入口先核对 `frame.txt` 中的 `byte_order=little` 和 `valid_lsb=0`。接入其他相机时也需先确认这两项，打包 RAW12 需要单独解包。

坐标从零开始，字节偏移为 `y × stride + 2 × x`。小图第二行从偏移 10 开始，偏移 8、9 是填充。紧密排列的 GRAY8 用 `y × width + x`，第二行从偏移 4 开始。

以第二行第一个像素为例，`00 01` 还原为 `0 + 1 × 256 = 256`。固定映射 `raw12 >> 4` 舍弃最低 4 位，256～271 全部变成 16，无法从预览恢复原值。光谱分析保留原始字节及布局。Mono8 输入只需跳过填充，无须右移。

`od -An -tu1 -v` 按十进制列出全部字节。RGB888 把同一灰度写入 R、G、B。这里的 NV12 用全范围 Y，每个 2 × 2 区域共享一对中性色度值 U、V，各为 128，因此要求偶数宽高。两种布局都不会给单色相机增加颜色信息。

### 3 用文件长度复核

`head` 查看采集布局，`wc -c` 统计字节，`od -tx1 -N 4` 查看开头四个十六进制字节。实验 02 只把末帧写到 RAW 文件，包含每行填充，大小为步幅乘高度。三种预览均无文件头和额外填充。下一步 JPEG 对照可直接使用 `preview.gray8`。

### 4 保护原始帧

`ctest -R '^gray8$' -V` 只运行灰度转换测试并显示结果。缓冲容量表示最多能存多少，`bytes_used` 表示本帧实际能读多少。测试中三列两行、步幅 7，读完末行像素至少需要 `7 + 3 × 2 = 13` 字节。容量为 14 但有效长度只有 12 时必须拒绝。

## 术语查询表

| 名称 | 本实验中的含义 | 要求 |
|---|---|---|
| FrameFormat / FrameView | 描述像素布局 / 借用原帧地址与有效字节数 | 会用 |
| stride | 相邻两行起点之间的字节距离 | 会用 |
| Mono12In16 / RAW12 | 每个样本占两个字节，只有 12 位有效 | 会用 |
| Mono8 / GRAY8 | 每个灰度值占一个字节 | 会用 |
| RGB888 / NV12 | 三个颜色分量逐像素排列 / Y 平面后接交错 UV 平面 | 会辨认 |
