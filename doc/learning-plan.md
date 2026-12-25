# 嵌入式 Linux 应用开发与设备通信学习计划

以 C++ 和 Linux 为核心，建立设备通信与 SDK、高性能图像采集、嵌入式多媒体和工程化能力。围绕 ROCK Pi、OptTrace Link、SWIR 相机与机械滤光轮进行实践。

已有 C/C++、操作系统、Socket、并发、RPC、CMake 和 PyTorch 基础，按需复习。四个阶段按成果推进，不设时间期限。

## 阶段一：设备采集与 Linux I/O

理解数据如何从真实硬件进入应用程序，掌握设备接口、缓冲区与图像数据格式。

### 学习内容

| 技术模块 | 学习要点 |
| --- | --- |
| Linux 设备 I/O | 文件描述符、`poll`、`ioctl`、阻塞与非阻塞、`mmap`、DMA、缓冲区所有权 |
| 设备管理与 USB | `/dev`、sysfs、udev、USB 枚举、端点、传输类型、libusb、V4L2（若设备支持） |
| 串口与控制 | CH341、UART、`termios`、波特率、串口协议、滤光轮控制 |
| 相机与图像 | Pull/Push、回调、触发、RAW、Mono8/12/16、Packed RAW、Stride、曝光、增益、暗场校正 |
| 高速数据采集 | Ring Buffer、Buffer Pool、生产者消费者、数据吞吐与拷贝路径 |

### 项目实践

- 从 [ToupTek 实验 01](ToupTek/01-usb-raw-capture.md) 开始。先在 VMware 里复现枚举、RAW12 取帧和 `poll` 轨迹，再把相同测量口径带到 ROCK Pi。
- [x] 在 VMware 中完成 SWIR 相机枚举、RAW12 单帧落盘与像素校验，捕获 usbfs `poll` 和 URB 提交、回收轨迹。
- [ ] 追踪 ToupTek SDK 取帧流程，确认 usbfs 的 `POLLOUT` 表示可回收已完成的请求，应用持有 `WaitImageV4` 的目标帧缓冲。见[实验 01 的命令与代码解读](ToupTek/01-usb-raw-capture.md#命令与代码解读)。
- [ ] 使用 `lsusb`、`udevadm`、`strace` 等工具梳理 USB 相机及滤光轮接口。
- [x] 在 VMware 中完成 [ToupTek 实验 02](ToupTek/02-exposure-continuous-capture.md)，验证曝光控制、连续取帧、灰度映射，实测帧率、进程 CPU 占用与吞吐量。
- [x] 在 ROCK Pi 4 Plus（RK3399）上[复测采集性能](ToupTek/02-exposure-continuous-capture.md#7-rock-pi-实机复测)，与 VMware 对照帧率、进程 CPU 占用、吞吐量和帧序号。
- **[实验 03 · 高速采集、内存复制与生产者消费者队列](03-capture-and-queues.md)**。用两种相机分别验证应用缓冲和驱动缓冲何时可以复用。
  - [ ] [第一步 · ToupTek 应用层](03-capture-and-queues.md#第一步-touptek-应用层)。使用真实 ToupTek 相机，由主线程连续采集并测量整帧复制开销，再由主线程生产、一个子线程消费，验证缓冲池和有界队列。把帧描述、交接与归还约定独立于 SDK。
  - [ ] [第二步 · IMX307 驱动缓冲队列](03-capture-and-queues.md#第二步-imx307-驱动缓冲队列)。接入 V4L2，复用第一步的采集循环、统计、复制和消费队列。将采集循环移入独立的用户空间线程，对照复制后立即归还和跨线程借用后归还。

### 阶段验收

能解释相机数据到用户空间的完整调用链，正确读取原始像素，并用实测数据说明采集瓶颈。

### 参考资料

- [Linux V4L2 用户空间接口](https://docs.kernel.org/userspace-api/media/v4l/v4l2.html)
- [libusb](https://libusb.info/)
- [Linux DMA-BUF 文档](https://docs.kernel.org/driver-api/dma-buf.html)

## 阶段二：设备通信、SDK 与控制

将已有 C++ 网络开发能力迁移到真实设备，参与统一通信协议与原型机接入。

### 学习内容

| 技术模块 | 学习要点 |
| --- | --- |
| 协议与网络 | OptTrace Link 控制面、批量面、媒体面，以及帧格式、字节序、CRC、对象字典、分段流控、事务号、超时与去重 |
| SDK 与硬件抽象 | HAL、适配器模式、API 设计、RAII、C ABI、Python `ctypes`、跨平台兼容 |
| ARM Linux 构建 | ARM64 与 x86、CMake Toolchain、Sysroot、ELF、ABI、动态库、交叉编译 |
| 设备控制 | FSM、任务调度、资源互斥、滤光轮定位、曝光生效、有效帧确认、采集元数据 |
| 联调与验证 | Wireshark、`tcpdump`、模拟设备与真实硬件测试、协议兼容性 |

### 项目实践

- [ ] 从设置曝光或读取状态入手，跟踪客户端、协议、设备端及相机 SDK 的调用链。
- [ ] 构建并运行现有 SDK 测试，完成 ARM64 编译或部署。
- [ ] 抓取真实设备报文，对照协议文档检查请求与响应。
- [ ] 争取负责原型机接入，包括设备识别、参数读写、采集启停及多波段状态机。
- [ ] 记录第二款设备适配中发现的抽象缺陷，参与 PR 与代码评审。

### 阶段验收

能独立解释并维护一条设备控制链路，完成真实相机与上位机联调，形成可复用的设备适配接口或实际代码贡献。

### 参考资料

- [OptTrace Link](https://github.com/you-iac/OptTrace-link)（公司私有仓库，按授权访问）
- [Aravis](https://github.com/AravisProject/aravis)
- [libcamera](https://github.com/libcamera-org/libcamera)
- [CMake Toolchains](https://cmake.org/cmake/help/latest/manual/cmake-toolchains.7.html)

## 阶段三：嵌入式多媒体与视频传输

掌握从原始相机帧到实时预览的完整数据链路，理解视频编码、传输与资源开销。

### 学习内容

| 技术模块 | 学习要点 |
| --- | --- |
| 多媒体基础 | JPEG、MJPEG、H.264/H.265、I/P/B 帧、GOP、RGB、YUV、NV12、PTS 与时间戳 |
| 处理流水线 | 采集、灰度映射、缩放、格式转换、编码、封包、传输、解码与显示 |
| 多媒体框架 | 优先学习 GStreamer 的 Pipeline、Queue、AppSrc、Caps 和缓冲管理，其次学习 FFmpeg |
| 流媒体协议 | RTSP 会话控制、RTP/RTCP 媒体传输、HTTP 轮询与 MJPEG 流的差别 |
| 性能与加速 | VPU、硬件编解码、DMA-BUF、有界队列、背压、丢帧策略、端到端延迟 |

### 项目实践

- [实验 04 · 图像编解码与 GStreamer 预览基础](04-gstreamer-preview.md)。先用历史 SWIR 图像和模拟视频源做 JPEG 与队列实验，再接入相机。
  - [x] [04-1 像素格式与数据量](04-1-pixel-formats.md)。离线核对 RAW12 的步幅、灰度映射及 GRAY8、RGB888、NV12 预览的字节数。
- [ ] 阅读之前 AI 生成的 HTTP/MJPEG 预览代码，确认实际采集与请求机制。
- [ ] 使用现有相机 SDK 作为数据源，接入 GStreamer 或复用公司已有媒体管线。
- [ ] 完善实时预览，与 OptTrace Link 媒体面或现有上位机联调。
- [ ] 测试帧率、画面延迟、CPU、内存与网络带宽，比较不同预览方案。
- [ ] 验证 RK3399 系统的硬件编码能力，按实际瓶颈决定是否优化。

### 阶段验收

能够解释图像采集、格式转换、编码和网络传输的全过程，完成可运行的预览链路并提供性能测试结果。原始分析数据应保留有效精度，与压缩预览分离。

硬件加速与零拷贝的可用性取决于 SDK、内核、驱动及硬件支持。

### 参考资料

- [GStreamer Tutorials](https://gstreamer.freedesktop.org/documentation/tutorials/index.html)
- [FFmpeg 文档](https://ffmpeg.org/documentation.html)

## 阶段四：工程化、性能优化与可靠性

将已实现的功能组织为可维护、可测试、可部署的设备端软件，形成真实项目成果。

### 学习内容

| 技术模块 | 学习要点 |
| --- | --- |
| 系统服务 | systemd、配置、日志、开机自启、进程守护、Watchdog |
| 性能分析 | GDB、`strace`、`perf`、`pidstat`、火焰图、Wireshark、MTU、吞吐与延迟 |
| 可靠性 | 设备断连与重连、超时、资源回收、状态恢复、本地缓存、补传 |
| 质量与协作 | GoogleTest、集成测试、故障注入、ASan、TSan、Valgrind、Git、PR、CI、版本管理 |
| 优化与复盘 | 减少复制、异步采集、队列与背压、并发控制、形成实测报告 |

### 项目实践

- [ ] 将设备端程序部署为 systemd 服务，补充配置、日志与恢复机制。
- [ ] 测试相机断连、网络中断、重复指令、异常输入与采集/预览并行。
- [ ] 使用性能工具定位真实瓶颈，只对有实测依据的问题进行优化。
- [ ] 审查 AI 生成的关键代码，补充自动化测试，并参与代码维护。
- [ ] 整理架构、接口、测试结果、问题修复及本人贡献，形成可用于求职的项目总结。

### 阶段验收

能够独立理解、调试和维护至少一个实际设备软件模块，提供功能验证、性能与异常测试证据。个人成果以实际完成并验证的工作为准。

### 参考资料

- [systemd](https://systemd.io/)
- [Linux Performance](https://www.brendangregg.com/linuxperf.html)
- 《Linux/UNIX 系统编程手册》
- [Linux 内核官方文档](https://docs.kernel.org/)

## 后续按需拓展

| 方向 | 学习内容 |
| --- | --- |
| 机器人 | ROS 2、DDS |
| 工业软件 | Qt、Modbus、OPC UA |
| 边缘 AI | ONNX Runtime、量化、适配目标平台的推理加速 |
| 其他外设 | GPIO、I2C、SPI、CAN、MIPI CSI |

按岗位需要深入驱动、设备树、BSP、U-Boot、Buildroot/Yocto、STM32 与 FreeRTOS。
