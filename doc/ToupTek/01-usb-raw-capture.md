# 阶段一实验 01 · USB 枚举与 RAW12 采集

用一台 `SWIR1300KMB-UMV` 完成三件事：从 USB 枚举找到设备节点，保存一帧能正确解释像素的 RAW，再用 `strace` 解释 `poll` 等待的事件。

边做边查时，可跳到文末的 [命令与代码解读](#命令与代码解读) 和 [术语查询表](#术语查询表)。

## 1. 确认设备走哪条采集路径

在 Ubuntu 虚拟机里运行：

```bash
lsusb -d 0547:14e9
lsusb -t
lsusb -v -d 0547:14e9
ls -l /dev/video*
```

这一步先判断程序从哪里取帧。虚拟机里 `lsusb` 能看到相机，`/dev/video*` 没出现，ToupCamSDK 的 `Toupcam_EnumV2` 能列出 `SWIR1300KMB-UMV`。本实验随后走 **采集程序 → ToupCamSDK → `/dev/bus/usb/003/002` → 相机**。

```bash
mapfile -t nodes < <(lsusb -d 0547:14e9 | awk '{sub(/:$/, "", $4); print "/dev/bus/usb/" $2 "/" $4}')
if ((${#nodes[@]} == 1)); then
    usb_node=${nodes[0]}
    udevadm info --query=property --name="$usb_node" | grep -E 'DEVNAME=|ID_VENDOR_ID=|ID_MODEL_ID=|ID_USB_INTERFACES='
    getfacl -cp "$usb_node"
fi
```
输出
```
DEVNAME=/dev/bus/usb/003/003
ID_MODEL_ID=14e9    #厂商ID
ID_VENDOR_ID=0547   #设备ID
ID_USB_INTERFACES=:ff0000:  #接口
user::rw-   #设备访问权限
group::rw-
other::r--
```

本次节点为 `/dev/bus/usb/003/003`。拔插后设备号可能变化，重新执行上面的命令。普通用户只有读权限时，实测 SDK 仍能枚举相机，但启动采集返回 `0x80070005`。遇到这个错误，且已确认 `usb_node` 指向本次目标设备时，在同一终端执行 `sudo setfacl -m "u:$USER:rw" "$usb_node"`，再以普通用户运行采集。临时权限随节点销毁而失效，本机的当前节点已为 `opt` 授权。

## 2. 编译、采一帧、核对像素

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

```bash
run=$(ls -td captures/run-*/ | head -n 1)
cat "$run/frame.txt"
python3 - "$run" <<'PY'
import struct
import sys
from pathlib import Path

run = Path(sys.argv[1])
meta = dict(line.split('=', 1) for line in (run / 'frame.txt').read_text().splitlines())
width, height, stride = (int(meta[k]) for k in ('width', 'height', 'stride_bytes'))
raw = (run / 'frame.raw').read_bytes()
assert stride == width * 2
assert len(raw) == stride * height == int(meta['frame_bytes'])
pixels = [value for (value,) in struct.iter_unpack('<H', raw)]
assert max(pixels) <= (1 << int(meta['valid_bits'])) - 1
print(f'{len(raw)} bytes, pixel range {min(pixels)}..{max(pixels)}')
PY
```

多终端同时采集时，用本次 `saved=` 输出的路径设置 `run`。

本机输出为 `1280 × 1024`、单通道 RAW12，行步幅 `2560` 字节，每帧 `2621440` 字节（2.5 MiB）。像素最大值应不超过 `4095`。本机第一帧抽查范围为 `0..114`，实际亮度随场景和曝光变化。

## 3. 用真实调用解释 `poll`

```bash
strace -f -yy -e trace=openat,ioctl,poll,ppoll,epoll_wait \
    -o build/usb.trace ./build/swir_capture capture 3 captures

grep -m 12 -E 'USBDEVFS_(SUBMITURB|REAPURB)|revents=POLLOUT' build/usb.trace
```

在 `build/usb.trace` 中找到相机节点，确认出现了提交传输请求、`POLLOUT` 就绪和回收请求三个环节。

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

## 4. 做一组可比较的测量

```bash
./build/swir_capture capture 60 captures
```

计时时单独运行上面的命令。在终端输出或该次的 `frame.txt` 中记录 `interval_s`、`received_fps`、`payload_MiB_s` 和 `process_cpu_pct`，同时记下光照、曝光模式、分辨率、像素格式和样本帧数。

在相同分辨率和格式下，先后对准明暗不同的场景，各做一轮，记录 `exposure_after_capture_us` 和 `received_fps`。自动曝光可能随场景调整，末次查询只代表当时的设置。可以先用这组对照提出一个假设，再在下一课用固定曝光重复测量。

本机参考值为 `SWIR1300KMB-UMV`、USB 直通 VMware、`1280 × 1024 RAW12`（16 位容器）、自动曝光开启。正常采集 60 帧的首末帧间隔为 `19.571 s`，收到 `3.015 fps`、`7.536 MiB/s`，进程 CPU 占用 `2.086%`，结束时查询曝光为 `350 ms`。这一轮的光照条件未量化，后续测设备速度时用固定场景和曝光并重新记录。

## 本机验证与后续练习

- 已在 VMware 的 Ubuntu x86_64、Linux 7.0.0-44 下完成 USB 直通枚举、SDK 型号识别、权限故障复现、C++17 构建、单帧取样、连续采集及 USB 跟踪。结果只适用于本次虚拟机和相机设置。ROCK Pi / RK3399、CH341、滤光轮及硬件编码仍待实机验证。
- 第一课的验收是独立复现单帧结果，解释 `POLLOUT` 和 `EAGAIN`，并写下本次受控测量的设置和结果。完成后按[四阶段学习计划](../learning-plan.md)继续。
- 阶段一接下来比较固定曝光下的 VM 与 ROCK Pi 收帧表现，并测应用缓冲区复制开销。阶段二从读写曝光入手，再接滤光轮和多波段状态机。阶段三把同一采集源接入预览链路。阶段四验证重连、资源回收和部署。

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

本课先练到能从 `lsusb` 找到节点，再通过 SDK 验证型号。自购 IMX307 到手后，也可先用这些命令识别设备路径，再决定是否走 V4L2。参见 [Linux USB 接口文档](https://docs.kernel.org/driver-api/usb/usb.html) 和 [V4L2 视频采集接口](https://docs.kernel.org/userspace-api/media/v4l/dev-capture.html)。

### 对应第 2 节 · 构建、采集与像素校验

| 命令或选项 | 用途 |
| --- | --- |
| `cmake -S . -B build -G 'Unix Makefiles' -DCMAKE_BUILD_TYPE=Release` | 从当前目录读取项目配置，用 Make 生成 Release 构建规则。配置时核对 SDK 的头文件和目标架构的动态库。 |
| `cmake --build build --target swir_capture` | 构建 `build/swir_capture`。CMake 为目标添加 `toupcam.h` 的搜索目录、`libtoupcam.so` 的链接依赖和运行时加载 SDK 的库搜索路径。 |
| `-DTOUPCAM_SDK_ROOT=/实际路径` | 指定包含 `inc` 和 `linux` 的 SDK 根目录。`uname -m` 查看运行环境的架构，`file` 可查看 SDK 动态库的架构。 |
| `Ctrl+Shift+B`、`F5` | VS Code 使用 `build/cmake-debug` 构建 Debug 版本。按 F5 会先构建，再以 `capture 1 captures` 启动 GDB 调试。 |
| `swir_capture list`、`swir_capture capture 1 captures` | `list` 用 SDK 枚举并显示型号。`capture` 对目标型号采一帧，将 `captures` 用作输出目录的上一级。 |
| `ls -td`、`head -n 1`、`cat` | 按目录修改时间从新到旧排列，取第一个结果，再显示该次采集的元数据。 |
| `python3 - "$run"` | 从标准输入读取随命令提供的脚本，将采集目录作为参数传入。 |

先读 `main()` 如何解析命令并用 `Toupcam_EnumV2` 选中设备。再读 `capture()` 如何打开设备、配置 RAW12 并分配 `pixels`。`check()` 保留 SDK 失败的操作名和错误码，`save_frame()` 将最后一帧与元数据写到同一目录。见 [采集代码](../../src/ToupTek/swir_capture.cpp)。

`Toupcam_StartPullModeWithCallback(h, nullptr, nullptr)` 启动拉取模式，主线程随后调用 `Toupcam_WaitImageV4` 等待帧。`5000` 是每帧的等待上限（毫秒），`pixels.data()` 指向应用分配的内存，`bStill=0` 取实时帧，RAW 模式忽略 `bits`，`rowPitch=-1` 选择无行尾填充的布局，`&info` 接收帧尺寸和元数据。调用成功后应用可读取 `pixels`，下一次取帧会覆盖这块内存。

Python 从 `frame.txt` 读尺寸、步幅和像素位深。校验每行占 `width × 2` 字节、文件大小等于 `stride × height`，并与 `frame_bytes` 一致。`struct.iter_unpack('<H', raw)` 以两个字节为一组读取像素，`<` 表示小端，`H` 表示 16 位无符号整数。本机每行 `1280 × 2 = 2560` 字节，每帧 `2560 × 1024 = 2621440` 字节。像素范围由 `valid_bits` 检查。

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
| `/dev/bus/usb/003/002`、usbfs | **会定位。** `003` 和 `002` 对应 `lsusb` 的 `Bus` 和 `Device`。这是 SDK 通过 usbfs 访问的节点，排查权限也看这里。 |
| `V4L2`、`/dev/video*` | **会区分。** V4L2 是 Linux 提供的视频设备接口。应用可通过 `/dev/video0` 等节点向驱动取帧，`*` 是 Shell 通配符。 |
| `Toupcam_EnumV2` | **知道用途。** ToupCamSDK 枚举相机的函数，示例用它拿到型号和设备 ID。 |
| `Vendor Specific Class`、`0xff`、`Driver=[none]` | **会读输出。** 前两项表示同一个厂商自定义接口类别，最后一项表示该接口当前没有绑定内核接口驱动。 |
| `5000M` | **会辨认。** USB 连接协商到 5 Gbit/s，实际图像吞吐看应用测量。 |
| `0x81` Bulk IN、`0x82` Interrupt IN | **供查阅。** `IN` 表示设备到主机。Bulk 适合搬运大块数据，Interrupt 适合按周期调度的短消息。具体载荷需通过协议或抓包确认。 |
| RAW12、`YYYY` | **会读帧格式。** 本实验 `YYYY` 表示单通道，RAW12 像素以小端 16 位容器保存，低 12 位有效。 |
| 行步幅、`rowPitch` | **会用。** 表示相邻两行起点间的字节数。此处每行没有额外填充。 |
| URB | **会辨认。** USB 请求块，一次 USB 传输的请求描述。 |
| `poll`、`POLLOUT`、`EAGAIN` | **会读日志。** 此处 `poll` 等待节点就绪，`POLLOUT` 表示可以回收已完成的 USB 请求，非阻塞回收遇到 `EAGAIN` 表示当时没有完成项。 |
