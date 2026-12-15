# 阶段一实验 01 · USB 枚举与 RAW12 采集

**实验结果**　2026-12-15，Ubuntu 虚拟机通过 USB 直通从 SWIR1300KMB-UMV 收到一帧单通道 RAW12。样本 `run-m4aYKV` 含 1,310,720 个像素，灰度范围 0～471。启动曾因 USB 节点缺少写权限失败。补上用户 ACL 后，普通用户完成采集和写盘。

[实验过程](#实验过程) · [故障排查](#启动采集被拒绝) · [实验结论与后续实验](#实验结论与后续实验) · [命令与代码解读](#命令与代码解读) · [术语查询表](#术语查询表)

## 实验背景与目标

相机能被 SDK 枚举，程序也打印了“已打开相机”，但第一次启动采集失败。跟着一帧数据，从系统调用、SDK 返回值和文件字节三个层面回答以下问题。

1. 哪个设备节点需要读写权限？如何确认失败发生在哪一层？
2. 谁打开、配置和关闭相机？应用何时可以读像素？为什么收 60 帧只写一个文件？
3. 如何从两个字节还原一个 RAW12 像素，并在 8 位预览中显示暗部细节？

## 实验环境与数据路径

| 项目 | 实验记录 |
| --- | --- |
| 硬件与系统 | SWIR1300KMB-UMV，VMware USB 直通，Ubuntu x86_64。前期环境记录为 Linux 7.0.0-44 |
| 设备接口 | USB `0547:14e9`，厂商自定义接口，Linux usbfs。采集程序访问本地 USB 节点 |
| 厂商 SDK | ToupCamSDK 2026-05-19，样本记录的运行库版本为 `60.31488.20260519` |
| 构建与调试 | C++17、GCC 15、CMake、Make、VS Code、GDB、strace |
| 查看与复核 | VS Code Hex Editor、Python 3.14.4、Pillow 12.1.1。像素统计只用 Python 标准库 |

```mermaid
flowchart LR
    A["swir_capture"] -->|"配置、启动、等待帧"| S["ToupCamSDK"]
    S <-->|"设备控制和 USB 请求"| U["Linux usbfs"]
    U <-->|"USB 直通"| C["SWIR 相机"]
    S -->|"像素和帧信息"| P["应用缓冲 pixels 与 info"]
    P -->|"最后一帧"| F["frame.raw 与 frame.txt"]
    F -->|"读取并映射灰度"| V["8 位预览"]
```

## 实验过程

按 1～4 节顺序操作。已有本次采集文件时，可直接跳到[核对文件和像素](#核对文件和像素)。

### 1. 确认设备走哪条采集路径

在 Ubuntu 虚拟机里运行：

```bash
lsusb -d 0547:14e9
lsusb -t
lsusb -v -d 0547:14e9
ls -l /dev/video*
```

这一步先判断程序从哪里取帧。虚拟机里 `lsusb` 能看到相机，`/dev/video*` 没出现，ToupCamSDK 的 `Toupcam_EnumV2` 能列出 `SWIR1300KMB-UMV`。本次 `lsusb` 实际输出如下。

```text
Bus 003 Device 003: ID 0547:14e9 Anchor Chips, Inc. USB3.0 Camera
```

```bash
unset usb_node
mapfile -t nodes < <(lsusb -d 0547:14e9 | awk '{sub(/:$/, "", $4); print "/dev/bus/usb/" $2 "/" $4}')
if ((${#nodes[@]} == 1)); then
    usb_node=${nodes[0]}
    udevadm info --query=property --name="$usb_node" | grep -E 'DEVNAME=|ID_VENDOR_ID=|ID_MODEL_ID=|ID_USB_INTERFACES='
    getfacl -cp "$usb_node"
else
    echo "匹配到 ${#nodes[@]} 台设备，请确认连接和型号。"
fi
```

权限故障发生时记录到以下字段。

```text
DEVNAME=/dev/bus/usb/003/003
ID_MODEL_ID=14e9
ID_VENDOR_ID=0547
ID_USB_INTERFACES=:ff0000:
user::rw-
group::rw-
other::r--
```

找到唯一设备并核对节点与 VID/PID 后继续。重新插拔或重新连接虚拟机后要重新定位节点。

### 2. 编译、采一帧、核对像素

虚拟机已经有 `g++`、`strace` 和 Python 3。官方 ToupCamSDK 2026-05-19 的头文件、Linux x64 动态库和手册已放在 `~/.local/opt/toupcam-20260519`。换环境时从[厂商下载中心](https://www.touptekphotonics.com.cn/download/?category=SDK)下载 ToupCamSDK，按压缩包中的目录结构解压。x86_64 用 `linux/x64`，基于 glibc 的 ARM64 用 `linux/arm64/glibc`，可先用 `uname -m` 和 `file` 核对。

构建还需要 CMake 3.16 或更高版本和 Make。Ubuntu 缺少这些工具时，可执行 `sudo apt install cmake make`。用 VS Code 打开项目根目录，按 `Ctrl+Shift+B` 构建调试版。在「运行和调试」选择 **SWIR 单帧采集（GDB）** 并按 `F5`，程序会在 `main()` 停下。

在终端可按以下命令构建用于后续实验的 Release 版本。

```bash
cd ~/workspace/LinuxCamera
cmake -S . -B build -G 'Unix Makefiles' -DCMAKE_BUILD_TYPE=Release
cmake --build build --target swir_capture

./build/swir_capture list
./build/swir_capture capture 1 captures
```

SDK 解压到其他位置时，在首次配置命令末尾加 `-DTOUPCAM_SDK_ROOT=/实际路径`。VS Code 使用 `build/cmake-debug`，同样可先对该目录配置一次 SDK 路径，后续构建会读取缓存。

`list` 逐台显示相机名称和型号。采集时，终端会用 `[info]` 逐步显示目录准备、相机配置、收帧和写盘结果。每次采集会输出一个新的 `saved=captures/run-…`。该目录内，`frame.raw` 保留最后一帧的 SDK 输出字节，`frame.txt` 记录分辨率、像素格式、有效位深、容器位宽、字节序、行步幅及测量结果。

#### 启动采集被拒绝

**故障复现**　普通用户 `opt` 在 VS Code 按 F5，日志节选如下。

```text
[info] 已打开相机 SWIR1300KMB-UMV，可以配置采集参数。
[info] SDK 已确认单通道 YYYY，1280 × 1024，有效位深 12 位。
[info] 已分配帧缓冲 2621440 字节，每行 2560 字节。
[info] 自动曝光模式：未读到。
[info] 采集前曝光时间：未读到。
StartPullModeWithCallback failed: 0x80070005 (check the USB device node's read/write permissions)
```

在项目根目录、完成 Debug 构建后，用第 1 节的同一个 Bash 终端排查。

```bash
id
getfacl -p "${usb_node:?请先完成第 1 节}"
strace -f -e trace=open,openat,openat2 -P "$usb_node" \
    ./build/cmake-debug/swir_capture capture 1 captures
```

当时节点归 `root:root` 所有，`opt` 仅有其他用户的只读权限。系统调用记录中，这一行出现在“已打开相机”之前。

```text
[pid 12201] openat(AT_FDCWD, "/dev/bus/usb/003/003", O_RDWR|O_CLOEXEC) = -1 EACCES (Permission denied)
```

**处理与复测**　若确认当前用户缺少节点读写权限，在同一终端临时授权。随后按 F5 或执行最后一行。

```bash
sudo setfacl -m "u:$USER:rw" "${usb_node:?请先完成第 1 节}"
getfacl -p "$usb_node"
./build/cmake-debug/swir_capture capture 1 captures
```

本次 ACL 新增 `user:opt:rw-`，掩码为 `mask::rw-`。授权随节点销毁而失效。复测日志节选如下。

```text
[info] 自动曝光模式：1。
[info] 采集前曝光时间：10000 微秒。
[info] 已启动拉取模式，开始等待首帧，每帧最多等待 5000 毫秒。
[info] 已收到第 1/1 帧，1280 × 1024，2621440 字节。
[info] 采集后曝光时间：75000 微秒。
[info] 已停止采集。
[info] 已关闭相机，最后一帧仍保留在应用缓冲中。
saved=captures/run-m4aYKV
```

#### 用 GDB 跟一帧

在 [swir_capture.cpp](../../src/ToupTek/swir_capture.cpp) 搜索“断点 1”至“断点 4”，在注释后的可执行语句上按 F9。F5 继续到下一处，F10 执行当前行。

| 停在哪里 | 在“变量”或“监视”中观察 | 验收 |
| --- | --- | --- |
| 1 · 枚举返回 | `n`、`devices[0].model->name`，先确认 `n > 0` | 本次 1 台，型号匹配后 `target` 指向对应元素 |
| 2 · 缓冲分配后 | `valid_bits`、`stride`、`frame_bytes` | 12 位有效，2560 字节/行，2621440 字节/帧 |
| 3 · 等待成功后 | `wait_result`、`info.v3.width`、`info.v3.height`、`pixels[0]` | 尺寸与配置一致，记下最后一帧的首像素 |
| 4 · 保存前 | `camera`、`pixels[0]`，F10 后看 `run` | 相机已关闭，像素仍可读。到本次目录核对文件首像素 |

启动失败时在 `check(start_result, ...)` 停住。若取帧失败，在 `check(wait_result, ...)` 停住。查看十六进制返回值，记录最后一条成功日志。

#### 核对文件和像素

在项目根目录，把 `run` 改成本次终端 `saved=` 后面的路径。下面使用本次样本目录，其他机器需要先采集自己的样本。

```bash
run=captures/run-m4aYKV
ls -l "$run/frame.raw" "$run/frame.txt"
cat "$run/frame.txt"
python3 - "$run" <<'PY'
import struct
import sys
from pathlib import Path

run = Path(sys.argv[1])
meta = dict(line.split('=', 1) for line in (run / 'frame.txt').read_text().splitlines())
width, height, stride = (int(meta[k]) for k in ('width', 'height', 'stride_bytes'))
raw = (run / 'frame.raw').read_bytes()
assert meta['pixel_format'] == 'RAW12' and meta['fourcc'] == 'YYYY'
assert (meta['valid_bits'], meta['container_bits'], meta['valid_lsb']) == ('12', '16', '0')
assert meta['byte_order'] == 'little' and width > 0 and height > 0
assert stride == width * 2
assert len(raw) == stride * height == int(meta['frame_bytes'])
pixels = [value for (value,) in struct.iter_unpack('<H', raw)]
assert max(pixels) <= (1 << int(meta['valid_bits'])) - 1
above = sum(v > 255 for v in pixels)
print(len(raw), len(pixels), min(pixels), max(pixels), above, f'{above / len(pixels):.2%}')
print('first:', pixels[0])
if above:
    first = next(i for i, v in enumerate(pixels) if v > 255)
    for i in (first, pixels.index(max(pixels))):
        print(hex(i * 2), (i % width, i // width), pixels[i])
PY
```

本次实测输出依次给出文件字节数、像素总数、最小值、最大值、超过 255 的数量和占比，随后列出首像素及两个定位点。

```text
2621440 1310720 0 471 413697 31.56%
first: 215
0x3a220 (16, 93) 257
0x100ee2 (113, 411) 471
```

**验收**　全部断言通过，文件与元数据能相互验证。旧实验曾抽查到 `0..114`，本次为 `0..471`，新样本应按有效位深验收。

#### 在 Hex Editor 中定位像素

用 VS Code 安装 Microsoft 的 [Hex Editor](https://marketplace.visualstudio.com/items?itemName=ms-vscode.hexeditor)。在资源管理器中右键 `frame.raw`，选择“打开方式 → Hex Editor”。从文本视图切换时也可用命令面板的 `Reopen With`。本次截图中，文本视图显示乱码和控制字符，十六进制视图能逐字节核对。

```bash
od -Ax -tx1 -N 16 "$run/frame.raw"
od -Ax -tx1 -j 0x10d830 -N 32 "$run/frame.raw"
```

以下为两处截图的字节摘录，已与原文件核对。左列为十六进制地址。

```text
00000000  D7 00 C4 00 CD 00 D9 00 CB 00 CE 00 CE 00 D1 00
0010D830  7E 01 81 01 82 01 8E 01 7A 01 8C 01 91 01 7D 01
0010D840  6B 01 81 01 69 01 7F 01 95 01 66 01 78 01 73 01
```

#### 生成一张可查看的预览

确认上一节布局校验通过，在安装了 Pillow 的同一终端运行。输出放在临时目录，在 VS Code 中打开打印出的 PNG 路径。

```bash
python3 - "$run" <<'PY'
from pathlib import Path
from tempfile import mkdtemp
import sys
from PIL import Image

run = Path(sys.argv[1])
meta = dict(line.split('=', 1) for line in (run / 'frame.txt').read_text().splitlines())
size = int(meta['width']), int(meta['height'])
image = Image.frombytes('I;16', size, (run / 'frame.raw').read_bytes())
low, high = image.getextrema()
scale = 255 / max(1, high - low)
preview = image.convert('I').point(lambda v: (v - low) * scale).convert('L')
path = Path(mkdtemp(prefix='swir-')) / 'preview.png'
preview.save(path)
print(size, (low, high), preview.getextrema(), path)
PY
```

本次样本应得到 `(1280, 1024) (0, 471) (0, 255)`。图像测量继续读取 `frame.raw`。

### 3. 用真实调用解释 `poll`

```bash
strace -f -yy -e trace=openat,ioctl,poll,ppoll,epoll_wait \
    -o build/usb.trace ./build/swir_capture capture 3 captures

grep -m 12 -E 'USBDEVFS_(SUBMITURB|REAPURB)|revents=POLLOUT' build/usb.trace
```

在 `build/usb.trace` 中找到相机节点，确认出现了提交传输请求、`POLLOUT` 就绪和回收请求三个环节。

下图概括一次等待期间可能出现的交互。SDK 后台 USB 请求与主线程等待可以重叠，实际顺序以各线程的轨迹为准。另见 [Linux usbfs 相机异步采集一页图解](Linux_usbfs_相机异步采集_一页图解.pdf)。

```mermaid
sequenceDiagram
    participant A as 采集程序
    participant S as 厂商 SDK
    participant K as Linux usbfs
    A->>S: 启动采集
    S->>K: SUBMITURB 提交传输请求
    A->>S: WaitImageV4 等待完整帧
    loop 多次 USB 请求
        S->>K: poll 等待完成事件
        K-->>S: POLLOUT
        S->>K: REAPURBNDELAY 回收已完成请求
        S->>K: SUBMITURB 继续提交
    end
    S-->>A: 填充应用提供的帧缓冲
```

### 4. 做一组可比较的测量

```bash
./build/swir_capture capture 60 captures
```

计时时单独运行上面的命令。在终端输出或该次的 `frame.txt` 中记录 `interval_s`、`received_fps`、`payload_MiB_s` 和 `process_cpu_pct`，同时记下光照、曝光模式、分辨率、像素格式和样本帧数。

在相同分辨率和格式下，先后对准明暗不同的场景，各做一轮，记录 `exposure_after_capture_us` 和 `received_fps`。自动曝光可能随场景调整，末次查询只代表当时的设置。可以先用这组对照提出一个假设，再在下一课用固定曝光重复测量。

前期独立测量的参考值为 `SWIR1300KMB-UMV`、USB 直通 VMware、`1280 × 1024 RAW12`（16 位容器）、自动曝光开启。正常采集 60 帧的首末帧间隔为 `19.571 s`，收到 `3.015 fps`、`7.536 MiB/s`，进程 CPU 占用 `2.086%`，结束时查询曝光为 `350 ms`。这一轮的光照条件未量化，后续测设备速度时用固定场景和曝光并重新记录。

## 实验结论与后续实验

| 证据等级 | 结论及边界 |
| --- | --- |
| 实机已验证 | VMware 下枚举成功后，Linux 仍可能拒绝读写。补充 ACL 后普通用户可取帧。样本的尺寸、字节数、有效位深和局部像素均已核对 |
| 前期记录 | 已跟踪 usbfs 的提交、就绪、回收过程并完成 60 帧测量。当前工作区未保留原始 `usb.trace`，第 3 节提供复跑方法 |
| 软件验证 | Linux Debug、Release 构建通过。模拟 SDK 验证了双帧覆盖、曝光信息缺失、取帧超时与写盘失败清理 |
| 原理分析 | 应用持有 `pixels`，相机关闭后仍能写文件。系统调用轨迹能说明请求就绪，SDK 内部组帧、复制次数和 DMA 路径仍待确认 |
| 合理推断 | 断点停顿期间相机可能继续出帧。单凭 `last_sequence=157` 无法确认序号起点、排队情况或丢帧数 |

**下一次实验优先固定场景，比较单帧与连续收帧。** 分别运行第 2 节的单帧命令与第 4 节的 60 帧命令，保存各自的目录，再对两个目录重复像素统计。记录曝光设置和灰度范围，观察自动曝光是否趋稳。要判断序号是否跳变，需要另行记录每帧的有效序号与到达时间。

随后固定曝光，对照 VM 与 ROCK Pi / RK3399 的收帧表现，单独测量应用缓冲复制开销。若频繁重插，再验证限定 VID/PID 的 udev 授权规则。ROCK Pi、滤光轮、CH341 和硬件编码均待实机验证。进度见[四阶段学习计划](../learning-plan.md)。

## 命令与代码解读

### 对应第 1 节 · 枚举与权限

| 命令 | 用途和要看的输出 |
| --- | --- |
| `lsusb -d 0547:14e9` | 按 `VID:PID` 筛选设备。记下 `Bus` 和 `Device`，后面用它们定位设备节点。 |
| `lsusb -t` | 按 USB 拓扑显示设备。顺着相同的总线号和设备号找设备行，查看接口类别、绑定的驱动和链路速率。 |
| `lsusb -v -d 0547:14e9` | 查看 USB 描述符。`bInterfaceClass` 表示接口类型，`bEndpointAddress` 和 `Transfer Type` 给出端点方向和传输类型。 |
| `ls -l /dev/video*` | 查看虚拟机里有没有 V4L2 视频节点。有节点时还需要确认它属于哪台设备。 |
| `awk`、`mapfile -t` 和 `if` | `awk` 取第 2 列总线号和第 4 列设备号，去掉冒号并拼成节点路径。`mapfile -t` 将各路径读入 Bash 数组，`if` 只在找到一个节点时继续。 |
| `udevadm info`、`grep -E` | 读取节点属性，再筛出设备路径、VID、PID 和接口类。 |
| `getfacl -cp`、`setfacl -m` | 前者查看访问权限，其中 `-c` 省略文件头，`-p` 保留绝对路径。后者更新权限条目，`u:$USER:rw` 为当前用户授予该节点的读写权限。 |

这里的 `ID_VENDOR_ID=0547` 是厂商 ID，`ID_MODEL_ID=14e9` 是产品 ID。`Bus 003 Device 003` 对应 `/dev/bus/usb/003/003`。先清空旧变量，再判断匹配数，避免重插后继续使用旧地址。

本课先练到能从 `lsusb` 找到节点，再通过 SDK 验证型号。自购 IMX307 到手后，也可先用这些命令识别设备路径，再决定是否走 V4L2。参见 [Linux USB 接口文档](https://docs.kernel.org/driver-api/usb/usb.html) 和 [V4L2 视频采集接口](https://docs.kernel.org/userspace-api/media/v4l/dev-capture.html)。

### 对应第 2 节 · 构建、采集与像素校验

| 命令或选项 | 用途 |
| --- | --- |
| `cmake -S . -B build -G 'Unix Makefiles' -DCMAKE_BUILD_TYPE=Release` | 从当前目录读取项目配置，用 Make 生成 Release 构建规则。配置时核对 SDK 的头文件和目标架构的动态库。 |
| `cmake --build build --target swir_capture` | 构建 `build/swir_capture`。CMake 为目标添加 `toupcam.h` 的搜索目录、`libtoupcam.so` 的链接依赖和运行时加载 SDK 的库搜索路径。 |
| `-DTOUPCAM_SDK_ROOT=/实际路径` | 指定包含 `inc` 和 `linux` 的 SDK 根目录。`uname -m` 查看运行环境的架构，`file` 可查看 SDK 动态库的架构。 |
| `Ctrl+Shift+B`、`F5` | VS Code 使用 `build/cmake-debug` 构建 Debug 版本。按 F5 会先构建，再以 `capture 1 captures` 启动 GDB 调试。 |
| `swir_capture list`、`swir_capture capture 1 captures` | `list` 用 SDK 枚举并显示型号。`capture` 对目标型号采一帧，将 `captures` 用作输出目录的上一级。 |
| `ls -l`、`cat` | 核对本次 `saved=` 目录中两个文件的大小和元数据，避免误读并行采集产生的其他目录。 |
| `python3 - "$run"` | 从标准输入读取随命令提供的脚本，将采集目录作为参数传入。 |

#### 权限故障的证据链

`id` 给出用户及所属组，`getfacl -p` 显示所有者、组和 ACL。`strace -P` 只跟踪指定节点，`-f` 覆盖 SDK 的工作线程。本例中，`O_RDWR` 表示申请读写，Linux 以 `EACCES` 拒绝。SDK 需要发送配置和启停命令，也要接收图像。USB 节点权限与输出文件的读写权限分别由各自的文件系统对象控制。

| 观察层次 | 真实结果 | 能据此判断什么 |
| --- | --- | --- |
| `Toupcam_Open` | 返回非空句柄 | 应用拿到了 SDK 对象。此时底层打开节点的请求已经失败，因此“已打开相机”只能证明句柄检查通过 |
| `Toupcam_put_Option` | 四次检查均通过 | SDK 接受了配置调用。配置何时送达硬件需要额外证据 |
| `Toupcam_get_AutoExpoEnable`、`Toupcam_get_ExpoTime` | GDB 观察到两次均为 `0x8000ffff`，SDK 定义为 `E_UNEXPECTED` | 这两个可选查询失败，程序只记录“未读到”，继续启动。各自的内部失败路径尚未确认 |
| `Toupcam_StartPullModeWithCallback` | `0x80070005`，即 `E_ACCESSDENIED` | 启动失败。结合系统调用、ACL 与授权后复测，定位到节点权限 |

核查依据为本地 SDK 的 `inc/toupcam.h` 和 `doc/hans.html`，可搜索 `E_ACCESSDENIED`、`E_UNEXPECTED` 和接口全名。终端末尾 GDB 进程的 `Done` 只表示调试进程结束。采集成功要核对收帧日志、`saved=` 和实际文件。

#### 从设备信息到相机句柄

按一次 F5，沿下面的成功路径读源码。图中的循环次数由命令行指定。

```mermaid
flowchart TD
    A["main 解析参数并枚举设备"] --> B{"list 命令？"}
    B -->|"是"| C["打印设备列表后退出"]
    B -->|"否"| D["找出唯一目标，调用 capture"]
    D --> E["打开相机，配置 RAW12，查询尺寸"]
    E --> F["分配一帧缓冲，启动拉取模式"]
    F --> G["WaitImageV4 填入 pixels 和 info"]
    G --> H{"已收到指定帧数？"}
    H -->|"否"| G
    H -->|"是"| I["Stop 停止采集，reset 关闭相机"]
    I --> J["save_frame 保存最后一帧和元数据"]
```

先读 `main()` 如何解析命令并用 `Toupcam_EnumV2` 选中设备。再读 `capture()` 如何打开设备、配置 RAW12 并分配 `pixels`。`check()` 保留 SDK 失败的操作名和错误码，`save_frame()` 将最后一帧与元数据写到同一目录。见 [采集代码](../../src/ToupTek/swir_capture.cpp)。

[调试配置](../../.vscode/launch.json) 的 `args` 为 `["capture", "1", "captures"]`。`argv[0]` 是程序名，后面依次是子命令、帧数和输出父目录。`std::from_chars` 必须解析完整的正整数，因此 `0` 和 `1x` 都在枚举前被拒绝。`list` 只枚举并打印设备，采集路径要求唯一匹配目标型号。

| 对象 | 谁创建、谁使用 | 生命周期 |
| --- | --- | --- |
| `devices[i]`、`target` | SDK 填充 `ToupcamDeviceV2` 数组，`main()` 用 `model->name` 匹配，`target` 指向数组元素 | `main()` 内的数组在 `capture()` 返回前一直有效，`device.id` 用于打开设备 |
| `camera`、`h` | `camera` 独占 SDK 资源，`h` 是给 SDK 传参的借用句柄 | `camera.reset()` 或持有者析构时关闭。之后不能再使用旧的 `h` |
| `pixels`、`info` | 应用分配，SDK 在取帧成功时填入像素与帧信息 | 下次取帧复用这两块存储。相机关闭后应用仍能读到最后一帧 |

#### RAII 如何管理相机

```cpp
std::unique_ptr<Toupcam_t, decltype(&Toupcam_Close)>
    camera(Toupcam_Open(device.id), Toupcam_Close);
if (!camera) throw std::runtime_error("Toupcam_Open failed");
HToupcam h = camera.get();
```

SDK 将 `HToupcam` 定义为 `Toupcam_t*`。普通 `unique_ptr<T>` 管理 `T*`，所以这里填写对象类型 `Toupcam_t`。写成 `unique_ptr<HToupcam>` 会要求 `Toupcam_t**`。SDK 分配的资源必须交给 `Toupcam_Close` 释放，默认的 `delete` 不适用。

`decltype(&Toupcam_Close)` 给出删除器的函数指针类型，构造参数中的 `Toupcam_Close` 提供具体函数。`get()` 借出地址，关闭责任仍归 `camera`。正常路径先用 `Toupcam_Stop(h)` 停止采集，再用 `camera.reset()` 提前关闭相机，随后整理元数据、写文件。此时智能指针已空，析构时不会重复关闭。

如果省略 `reset()`，相机会持有到离开作用域。提前返回或异常展开栈时，仍持有句柄的智能指针也会调用删除器。这就是 RAII。写文件时的失败恢复由 `save_frame()` 另行处理，它尝试移除本次不完整的文件和目录，再抛出原异常。

#### 控制配置、检查结果和接收图像

```cpp
check(Toupcam_put_Option(h, TOUPCAM_OPTION_TRIGGER, 0), "continuous acquisition");
```

内层 SDK 调用通过 `h` 指定相机，`TOUPCAM_OPTION_TRIGGER` 指定触发模式，`0` 选择连续视频模式。外层 `check()` 由项目定义，在 Debug 和 Release 都会执行。`"continuous acquisition"` 是失败时拼入错误消息的操作名称。SDK 宏 `FAILED` 判断 `HRESULT` 是否为负，失败时 `check()` 抛出异常，`main()` 输出操作名和十六进制错误码，返回 1。

`Toupcam_StartPullModeWithCallback(h, nullptr, nullptr)` 启动拉取模式，主线程随后调用 `Toupcam_WaitImageV4` 等待帧。`5000` 是每帧的等待上限（毫秒），`pixels.data()` 指向应用分配的内存，`bStill=0` 取实时帧，RAW 模式忽略 `bits`，`rowPitch=-1` 选择无行尾填充的布局，`&info` 接收帧尺寸和元数据。调用成功后应用可读取 `pixels`，下一次取帧会覆盖这块内存。

取帧有三个出口。函数返回值表示调用结果，`pixels` 接收像素，`info.v3` 接收尺寸和可选元数据。应用先检查返回值，再核对尺寸。序号、帧曝光时间等字段还要检查各自的 `flag`。

| 本次 `frame.txt` 字段 | 如何解读 |
| --- | --- |
| `frames_received=1` | F5 指定接收 1 帧。循环成功结束才写元数据 |
| `last_sequence=157` | SDK 为这一帧报告的序号。应用计数从本次循环开始，单个序号无法算出丢了多少帧 |
| `auto_exposure_mode=1` | 连续自动曝光。SDK 中 0 为关闭，2 为单次自动曝光 |
| `exposure_before_stream_us=10000`、`exposure_after_capture_us=75000` | 两次查询时的设置分别为 10 ms、75 ms。本次没有 `last_exposure_us`，不能据此确定这帧的实际曝光时长 |

`capture 60 captures` 使用同一个 `pixels.data()` 接收 60 次，循环结束后才调用一次 `save_frame()`。保存的是应用第 60 次成功收到的图像，其 SDK 序号可以不同于 60。如果以后要异步处理每帧，必须在缓冲被复用之前完成读取或保留独立副本。

#### 从字节还原像素

Python 从 `frame.txt` 读尺寸、步幅和像素位深。校验每行占 `width × 2` 字节、文件大小等于 `stride × height`，并与 `frame_bytes` 一致。`struct.iter_unpack('<H', raw)` 以两个字节为一组读取像素，`<` 表示小端，`H` 表示 16 位无符号整数。本机每行 `1280 × 2 = 2560` 字节，每帧 `2560 × 1024 = 2621440` 字节。像素范围由 `valid_bits` 检查。

文件没有内嵌图像头。以左上角为 `(0, 0)`，像素字节偏移为 `y × stride_bytes + x × 2`。第二行首像素在 `0xA00`。`od -Ax -tx1` 按十六进制显示偏移与单个字节，`-j` 跳过指定字节，`-N` 限定读取长度。

| 偏移 | 文件中的两个字节 | 还原的数值 | 观察 |
| --- | --- | --- | --- |
| `0x000000` | `D7 00` | `0x00D7` = 215 | 首像素 |
| `0x03A220` | `01 01` | `0x0101` = 257 | 第一个超过 255 的像素 |
| `0x100EE2` | `D7 01` | `0x01D7` = 471 | 本帧最大值 |
| `0x10D830` | `7E 01` | `0x017E` = 382 | 截图选中的第一个像素 |
| `0x10D832` | `81 01` | `0x0181` = 385 | 紧邻的下一个像素 |

小端格式下，`7E 01` 等于 `0x7E + 256 × 0x01`。展开 `0x017E` 得到 `0000 0001 0111 1110`。16 位容器里低 12 位有效，最高 **4 位** 补零，因此高字节允许 `00～0F`。整帧可用 `(pixel & 0xF000) == 0` 逐像素检查。截图开头 120 个像素只覆盖 186～225，观察局部不足以确定整帧范围。

#### 从原始灰度到屏幕预览

| 环节 | 表示范围 | 本例 |
| --- | --- | --- |
| RAW8 | 256 个等级，0～255 | 每像素 1 字节，同尺寸紧密排列为 1.25 MiB |
| 本实验 RAW12 | 4096 个等级，0～4095 | 未打包，每像素 2 字节。容器布局取决于 SDK 输出配置 |
| 8 位灰度预览 | 0～255 | 普通 RGB 每通道 8 位，令 R、G、B 相等可得到 256 个中性灰编码。更高位深取决于软件、输出链路和屏幕 |

Pillow 的 `I;16` 读取小端无符号 16 位数据，转换到 `I` 后做线性映射，最后以 `L` 保存 8 位预览。平坦图像的最大值和最小值相同，代码用至少为 1 的分母避免除零。

- **固定映射**　`pixel >> 4` 把满量程映射到 0～255。本帧最大值 471 只显示为 29，画面偏暗。相同映射有利于跨帧比较。
- **自动拉伸**　把本帧最小值 0 和最大值 471 映射到 0 和 255，方便查看细节。逐帧拉伸会改变亮度参照。
- **手动窗口**　例如把 190～210 映射到黑～白，区间外截断。窗口宽度决定对比度，中心决定关注的灰度范围。此项为原理示例。

### 对应第 3 节 · 调用跟踪

`strace -f` 跟踪采集程序及其线程，`-yy` 为文件描述符标注路径，`-e trace=...` 将记录限定在选定的系统调用，`-o` 将日志写入 `build/usb.trace`。`grep -m 12 -E` 显示前 12 条匹配记录。看日志时可按线程号和相机节点把有关的调用串起来。

`USBDEVFS_SUBMITURB` 提交 USB 请求。出现 `POLLOUT` 时，可调用 `USBDEVFS_REAPURBNDELAY` 回收已完成的请求。回收返回 `0` 表示取到一个已完成请求，`EAGAIN` 表示当时没有完成项可取。USB 请求缓冲与 `WaitImageV4` 的应用帧缓冲处于不同层次，单次 USB 请求大小与完整帧大小也应分开读。SDK 内部组帧、复制次数及 DMA 路径需要额外证据。V4L2 采集流中，`POLLIN` 表示已填充的帧缓冲可以用 `VIDIOC_DQBUF` 取出。参见 [Linux usbfs 实现](https://codebrowser.dev/linux/linux/drivers/usb/core/devio.c.html#usbdev_poll) 和 [V4L2 poll 文档](https://docs.kernel.org/userspace-api/media/v4l/func-poll.html)。

### 对应第 4 节 · 测量输出

`swir_capture capture 60 captures` 收到 60 帧后退出，输出文件保存最后一帧。帧间的 `[info]` 输出开销计入测量，末帧提示和写盘发生在计时结束后。

| 字段 | 测量口径 |
| --- | --- |
| `interval_s` | 收到首帧到收到末帧的时间差。 |
| `received_fps` | 应用收帧率，等于 `(帧数 - 1) / 时间差`。 |
| `payload_MiB_s` | 应用层图像负载吞吐，等于收帧率乘每帧大小（MiB）。 |
| `process_cpu_pct` | 采集进程及其 SDK 线程的 CPU 时间除以墙钟时长，100% 对应占满一个逻辑 CPU。 |

## 术语查询表

| 术语或输出 | 本课要理解到什么程度 |
| --- | --- |
| `VID:PID` | **会用。** USB 厂商 ID 和产品 ID，用于筛选设备。 |
| `/dev/bus/usb/003/003`、usbfs | **会定位。** 两个 `003` 对应 `lsusb` 的 `Bus` 和 `Device`。这是 SDK 通过 usbfs 访问的节点，排查权限也看这里。 |
| `V4L2`、`/dev/video*` | **会区分。** V4L2 是 Linux 提供的视频设备接口。应用可通过 `/dev/video0` 等节点向驱动取帧，`*` 是 Shell 通配符。 |
| `Toupcam_EnumV2` | **知道用途。** ToupCamSDK 枚举相机的函数，示例用它拿到型号和设备 ID。 |
| `Vendor Specific Class`、`0xff`、`Driver=[none]` | **会读输出。** 前两项表示同一个厂商自定义接口类别，最后一项表示该接口当前没有绑定内核接口驱动。 |
| `5000M` | **会辨认。** USB 连接协商到 5 Gbit/s，实际图像吞吐看应用测量。 |
| `0x81` Bulk IN、`0x82` Interrupt IN | **供查阅。** `IN` 表示设备到主机。Bulk 适合搬运大块数据，Interrupt 适合按周期调度的短消息。具体载荷需通过协议或抓包确认。 |
| RAW12、`YYYY` | **会读帧格式。** 本实验 `YYYY` 表示单通道，RAW12 像素以小端 16 位容器保存，低 12 位有效。 |
| 行步幅、`rowPitch` | **会用。** 表示相邻两行起点间的字节数。此处每行没有额外填充。 |
| ACL、`EACCES` | **会排查。** ACL 为用户或组指定访问权限，`EACCES` 是系统调用被拒绝的错误。 |
| `HToupcam`、RAII | **会用。** 前者是相机句柄，后者把关闭责任绑定到持有对象的生命周期。 |
| `HRESULT`、`check()` | **会辨认。** SDK 的结果码和项目的失败检查函数。 |
| `frames_received`、`last_sequence` | **会区分。** 本次应用收帧数和最后一帧的 SDK 序号。 |
| 小端、`valid_lsb` | **会用。** 低字节先存，`valid_lsb=0` 表示从最低位开始存有效数据。 |
| 灰度映射、窗口 | **会辨认。** 将原始像素区间转换为预览亮度，窗口指定关注的区间。 |
| URB | **会辨认。** USB 请求块，一次 USB 传输的请求描述。 |
| `poll`、`POLLOUT`、`EAGAIN` | **会读日志。** 此处 `poll` 等待节点就绪，`POLLOUT` 表示可以回收已完成的 USB 请求，非阻塞回收遇到 `EAGAIN` 表示当时没有完成项。 |
