# GStreamer 理论入门 · 从一帧灰度图到实时预览

[实验 04 计划](04-gstreamer-preview.md) · [管线与格式](#1-一帧图像经过哪些模块) · [单帧实验](#3-亲手跟踪一帧图像) · [内存与线程](#4-谁持有这一帧) · [预览架构](#7-接回相机和上位机) · [命令与代码解读](#命令与代码解读) · [术语查询表](#术语查询表)

相机已经交给我们一帧 RAW12。上一节解决了怎样读出像素，这一节关注连续采集时的三个问题。编码器怎样知道输入是什么格式？提交一帧后，谁还能读这块内存？浏览器跟不上时，采集是否会被拖慢？

**学习目标**　能沿着一帧图像说清数据、内存和时间信息如何流动，能判断该在哪里转换格式、何时归还缓冲，以及在哪里丢弃过期预览帧。

**准备**　阅读原理无需设备。第 3 节的离线实验需要 Linux、Bash、GStreamer 1.x 命令行工具及下文列出的元素。在同一终端运行即可，无需相机、厂商 SDK、桌面环境或历史采集文件。使用支持 Mermaid 的 Markdown 预览可以看到图解。

## 1 一帧图像经过哪些模块

GStreamer 是基于插件的多媒体处理框架。应用程序选择数据源、处理方式和输出目标，GStreamer 负责把这些模块连接起来，协调数据传递、运行状态和时钟，并把运行消息交给应用程序。

以 SWIR 实时预览为例，下面是拟接入的分工。相机配置和取帧仍归应用程序负责，预览分支单独生成 GRAY8。原始分支保留有效位深、存储格式、行步幅、有效字节数和逐帧信息，供落盘和光谱分析使用。

```mermaid
flowchart TD
    SDK["ToupTek SDK"] --> C["ICamera 取帧"]
    C --> F["RAW12 原始帧与帧信息"]
    F --> R["保存原始数据与光谱分析"]
    F --> G["独立的 GRAY8 预览"]
    subgraph P["GStreamer 管线"]
        A["appsrc"] --> Q["queue"] --> J["jpegenc"] --> S["appsink"]
    end
    G --> A
    S --> H["应用程序发送 HTTP / MJPEG"]
    H --> B["浏览器解码与显示"]
```

### Element 与 Pipeline

**Element** 是执行具体工作的元素。**Pipeline** 是管理整条处理链路的顶层容器。它统一协调元素状态和同步，还为应用程序提供消息总线。插件可以提供一种或多种元素，机器上能创建哪些元素取决于已安装的插件。

| 角色 | 常见元素 | 在这条链路中的工作 |
|---|---|---|
| Source 数据源 | `videotestsrc`、`v4l2src`、`filesrc`、`appsrc` | 生成测试画面，从设备、文件或应用程序取得数据 |
| 处理元素 | `videoconvert`、`videoscale`、`jpegenc`、`jpegdec`、`x264enc` | 转换像素格式、缩放、编码或解码 |
| Sink 输出端 | `autovideosink`、`filesink`、`appsink` | 显示画面、保存文件或把结果交给应用程序 |

同一份预览可以有不同的去向。下图列出三条可单独搭建的管线，省略了具体格式和参数。

```mermaid
flowchart LR
    A1[appsrc] --> V1[videoconvert] --> D1[autovideosink]
    A2[appsrc] --> J2[jpegenc] --> F2[filesink]
    A3[appsrc] --> J3[jpegenc] --> D3[jpegdec] --> V3[videoconvert] --> S3[autovideosink]
```

第一条直接显示，第二条保存单帧 JPEG，第三条让画面经历一次有损编解码再显示。想定位画质损失，比较第一条和第三条时应使用同一份输入。

参考 [GStreamer 基础概念](https://gstreamer.freedesktop.org/documentation/application-development/introduction/basics.html)。

## 2 模块怎样约定数据格式

### Pad 决定数据从哪里进出

Pad 是元素的端口。数据从上游的 **Source Pad** 流向下游的 **Sink Pad**。中间的编码器同时具有输入端口和输出端口，两个端口的媒体类型可以完全不同。

```mermaid
flowchart LR
    subgraph A["appsrc"]
        AS["src 输出"]
    end
    subgraph J["jpegenc"]
        JI["sink 输入"] --> E["JPEG 编码"] --> JO["src 输出"]
    end
    subgraph F["filesink"]
        FI["sink 输入"]
    end
    AS -->|"video/x-raw · GRAY8"| JI
    JO -->|"image/jpeg"| FI
```

### Caps 决定这些字节怎样解释

Caps 是媒体类型及相关属性的描述。一个端口可以声明多种能力，协商完成后，连接上使用一组具体格式。以 1280 × 1024、假设每秒 60 帧的灰度视频为例，协商结果可写成下面的形式。

```text
video/x-raw,format=GRAY8,width=1280,height=1024,framerate=60/1
```

对照项目中的 [ICamera.h](../src/ICamera.h)，可以把描述一轮采集的布局与描述某一帧的数据分开理解。

| 项目中的信息 | GStreamer 中的对应信息 | 需要注意 |
|---|---|---|
| `FrameFormat.width`、`height` | Caps 的 `width`、`height` | 表示像素尺寸 |
| `pixel_format`、`valid_bits`、`storage_bits` | 原始视频 Caps 的 `format` 及其格式定义 | 要核对通道、位深、打包方式和字节序 |
| `row_stride_bytes` | `GstVideoInfo` 的默认布局、`GstVideoMeta` 中的实际平面偏移和步幅 | 有额外填充时应确认下游是否接受该布局，必要时重新排布 |
| `buffer_bytes`、`FrameView.bytes_used` | 分配容量、`GstBuffer` 中可用的数据长度 | 只能交付有效数据，压缩后长度还可能逐帧变化 |
| `FrameInfo` | 时间字段及约定的附加元数据 | 相机序号和曝光需要应用程序明确保留 |

**格式协商和格式转换是两个操作。** 假设其他约束都相容，上游能输出 GRAY8、RGB、NV12，下游能接收 NV12、I420，双方就可以选择 NV12。若上游只输出 RGB，下游只接受 NV12，就需要能完成转换的元素。只写一个 NV12 格式约束不会改变内存里的像素。

本项目的非打包 RAW12 每像素占两字节，直接声明为 GRAY8 会让下游读错像素。先按实际步幅读取低 12 位有效值，再右移 4 位生成独立预览。`jpegenc` 支持 GRAY8，这条 JPEG 路径可以直接使用它。

参考 [Pad 与 Caps](https://gstreamer.freedesktop.org/documentation/application-development/basics/pads.html)、[视频元数据](https://gstreamer.freedesktop.org/documentation/video/gstvideometa.html) 和 [jpegenc 支持的输入格式](https://gstreamer.freedesktop.org/documentation/jpeg/jpegenc.html)。

## 3 亲手跟踪一帧图像

我们沿用实验 04-1 的 4 × 2 小图。此处从已经生成的 GRAY8 开始，这样测到的像素差异只来自后续编解码。

```text
RAW12 低 12 位有效          GRAY8 固定映射
   0    15    16    31         0     0     1     1
 256   271  2048  4095        16    16   128   255
```

### 3.1 检查环境并准备输入

```bash
gst-launch-1.0 --version
for element in filesrc rawvideoparse jpegenc jpegdec filesink queue; do
    gst-inspect-1.0 "$element" >/dev/null && printf '%s OK\n' "$element"
done
run=$(mktemp -d)
printf '\x00\x00\x01\x01\x10\x10\x80\xff' > "$run/input.gray8"
od -An -tu1 -v "$run/input.gray8"
```

**预期**　看到六个元素的 `OK` 和八个灰度值 `0 0 1 1 16 16 128 255`。若有元素缺失，先补齐对应插件。

### 3.2 编码并观察两个端口

```bash
for q in 50 70 90; do
    gst-launch-1.0 -v filesrc location="$run/input.gray8" ! \
        rawvideoparse format=gray8 width=4 height=2 framerate=1/1 ! \
        jpegenc quality="$q" ! filesink location="$run/$q.jpg"
done
od -An -tx1 -N 4 "$run/70.jpg"
```

**预期**　每条管线都收到 EOS。查找 `GstJpegEnc` 的两条 Caps 日志，输入端应为 `video/x-raw`、`GRAY8`，输出端应为 `image/jpeg`。本机生成的 JPEG 前四个字节为 `ff d8 ff e0`。

### 3.3 解码并逐像素对照

```bash
for q in 50 70 90; do
    gst-launch-1.0 -q filesrc location="$run/$q.jpg" ! jpegdec ! \
        video/x-raw,format=GRAY8 ! filesink location="$run/$q.gray8"
    wc -c "$run/$q.jpg" "$run/$q.gray8"
    od -An -tu1 -v "$run/$q.gray8"
done
```

**验收**　每次解码都得到 8 字节。将两行像素分别与编码前的 GRAY8 对照，解释为什么恢复了尺寸和像素格式，数值却有差异。

下表记录 x86_64 Linux、GStreamer 1.28.2 的一轮软件编解码结果。每档各处理同一张 4 × 2 GRAY8 图像一次，只核对文件长度与像素值。复测时，同一输入在质量参数 50 下也出现过 355 字节，部分解码像素随之变化。原因尚未定位，验收时以协商格式、解码长度及与本轮输入的对照为准。

| JPEG 质量参数 | 编码字节数 | 解码第 0 行 | 解码第 1 行 |
|---:|---:|---|---|
| 50 | 354 | `11 0 0 21` | `5 48 143 255` |
| 70 | 361 | `0 0 11 0` | `26 11 121 255` |
| 90 | 378 | `0 0 0 0` | `26 6 132 254` |

**为什么压缩后反而更大？** 这张图只有 8 字节，JPEG 的文件头、量化表等开销已超过像素本身。换成[实验 02](ToupTek/02-exposure-continuous-capture.md) 的 SWIR1300KMB-UMV 历史末帧，曝光 10 ms、1280 × 1024，固定映射后的 GRAY8 为 1,310,720 字节。相同软件环境下单帧编码一次，质量参数 70 时得到 38,184 字节。这个比例只代表这幅画面。

两次精度损失发生在不同位置。RAW12 到 GRAY8 已经让 256 和 271 都变成了 16。JPEG 再对预览做有损压缩。解码器只能还原近似的预览像素，无法恢复传感器原值。

## 4 谁持有这一帧

### GstBuffer 与内存所有权

`GstBuffer` 是管线传递数据的基本单元。原始视频常用一个 Buffer 携带一帧图像。对于压缩码流，还需要根据具体封装判断一个 Buffer 是否包含完整的一帧。

```mermaid
flowchart TD
    B["GstBuffer"] --> M["一个或多个 GstMemory"]
    B --> T["PTS、DTS、Duration"]
    B --> V["GstMeta 附加元数据"]
    M --> P["像素或压缩码流"]
    V --> L["GstVideoMeta 平面偏移与步幅"]
    B --> R["引用计数"]
```

这与[实验 03 的缓冲区交接](03-capture-and-queues.md)有关。`tee` 可以把一路数据分给多个下游。只读分支在布局兼容时可以共享底层内存。某个分支需要写入、转换格式或换用另一类内存时，仍可能分配新缓冲并复制。引用计数本身不能保证零拷贝。

### AppSrc 与 AppSink

使用厂商 SDK 采集时，应用程序通过 `appsrc` 提交 Buffer。它有自己的内部队列，由流处理线程取出数据向下游传递。需要让自己的 HTTP 服务发送 JPEG 时，可以从 `appsink` 拉取 `GstSample`，再取得其中的 Buffer 和 Caps。

**提交成功只说明输入已被接受。** 假设把自己的预览内存包装成 Buffer，下面是一种会造成画面错乱的复用顺序。

```mermaid
sequenceDiagram
    participant C as 采集线程
    participant P as 预览缓冲
    participant A as appsrc
    participant E as 编码器
    C->>P: 写入第 1 帧
    C->>A: 提交引用这块内存的 Buffer
    A-->>C: 接受成功
    C->>P: 提前写入第 2 帧
    A->>E: 交付第 1 帧的 Buffer
    E->>P: 按第 1 帧读取
    Note over P,E: 此时内存可能已经是第 2 帧
```

接入时可以选择两条路线。

| 方案 | 何时可以复用应用缓冲 | 代价或约束 |
|---|---|---|
| 复制到 GStreamer 自己的内存 | 完成复制后即可复用源缓冲 | 多一次整帧复制，所有权容易追踪 |
| 包装应用持有的内存 | 确认最后一个使用者释放这块内存后，再通过释放回调归还 | 缓冲可能长时间在途，缓冲池要能应对慢消费者 |

注意区分两块内存。如果灰度映射已经写入独立的预览数组，编码器只借用这个数组。原始 RAW12 可以在映射完成、保存和分析等所有原始数据使用者也读完之后归还。

参考 [GstBuffer](https://gstreamer.freedesktop.org/documentation/gstreamer/gstbuffer.html)、[GstAppSrc](https://gstreamer.freedesktop.org/documentation/applib/gstappsrc.html) 和 [GstAppSink](https://gstreamer.freedesktop.org/documentation/applib/gstappsink.html)。

## 5 编码器跟不上时怎么办

在典型的推送式管线中，多个元素可能在同一流处理线程上依次执行。若下游发送阻塞，这次推送就可能迟迟无法返回。`queue` 在输出端创建新的流处理线程，使两边能在队列还有余量时分别推进。

```mermaid
flowchart TB
    subgraph U["没有显式 queue 的一种执行方式"]
        direction LR
        A["读取"] --> B["转换"] --> C["编码"] --> D["发送"]
    end
    subgraph V["在编码前加入 queue"]
        direction LR
        E["线程 A · 读取与转换"] --> Q["有界队列"] --> F["线程 B · 编码与发送"]
    end
```

实际线程数还取决于各元素的内部实现。`appsrc` 和 `appsink` 也有内部队列。只限制中间一个 `queue` 的长度，无法保证整条链路的延迟有上限。

### 三种队满策略

假设相机每秒到达 60 帧，编码器每秒只能处理 30 帧。队列可以吸收短暂波动，持续过载时总会填满。以下是容量为两帧的推演，正在编码的第 1 帧不占队列位置。

```text
第 4 帧到达前

上游推送       队尾    队首       正在编码
   #4   ───▶  [ #3  |  #2 ]  ───▶    #1
```

| 策略 | 第 4 帧到达时 | 队列中的消费顺序 | 第 1 帧完成后接着编码 |
|---|---|---|---|
| `leaky=no` | 推送线程等待空位 | 2 → 3 | 第 2 帧 |
| `leaky=upstream` | 丢弃新来的第 4 帧 | 2 → 3 | 第 2 帧 |
| `leaky=downstream` | 丢弃最旧的第 2 帧，让第 4 帧入队 | 3 → 4 | 第 3 帧 |

**背压**指下游处理慢，导致上游也不得不放慢或等待。GStreamer 的队列可按缓冲数量、字节数和时长限制，任一启用的上限先达到都会影响后续推送。

- **实时预览**优先考虑在编码前丢弃旧的原始预览帧，减少无效编码和积压。JPEG 各帧独立，慢连接也可跳过完整的旧 JPEG。H.264 可能依赖其他参考帧，随意丢弃已编码数据可能使后续画面无法正常解码。
- **原始采集**要核对实际收帧数和相机序号。阻塞应用队列仍可能让 SDK 内部缓冲溢出，应用没有主动丢帧并不能证明采集完整。

参考 [queue 的限制与丢弃策略](https://gstreamer.freedesktop.org/documentation/coreelements/queue.html)。

## 6 视频如何按时播放和停止

### 时间戳与 Clock

接收端可能同时收到几帧数据。它需要知道每帧应在什么时候显示。`PTS` 描述预定呈现时间，`DTS` 描述预定解码时间，`Duration` 描述持续时间。需要重排的视频中，解码顺序可能与显示顺序不同。

以从零开始、固定 25 FPS 的理想视频为例，每帧持续 40 ms。

```text
时间       0 ms        40 ms       80 ms      120 ms      160 ms
           ├───────────┼───────────┼───────────┼───────────┤
画面       │   第 0 帧  │   第 1 帧  │   第 2 帧  │   第 3 帧  │
PTS        0           40          80          120
```

管线通过时钟和基准时间得到运行时间。开启同步的输出端会结合时间段信息，把时间戳映射到播放时间轴。相机设备时间、主机单调时钟、管线运行时间各有起点，接入时需要确认单位与时钟域。第 3 节只处理单帧，不测播放延迟。

### 状态机和消息总线

```mermaid
stateDiagram-v2
    [*] --> NULL
    NULL --> READY
    READY --> PAUSED
    PAUSED --> PLAYING
    PLAYING --> PAUSED
    PAUSED --> READY
    READY --> NULL
```

| 状态 | 典型行为 |
|---|---|
| `NULL` | 初始状态，或停机后释放运行资源 |
| `READY` | 准备设备等可跨流使用的资源 |
| `PAUSED` | 准备流。文件源通常可以预先送出数据，实时源通常要到 PLAYING 才产生数据 |
| `PLAYING` | 持续处理或播放 |

应用可以直接请求进入 `PLAYING`。GStreamer 会经过中间状态，部分转换异步完成。应用通过 **Bus 消息总线** 接收通知，决定继续运行、收尾还是报告错误。

```mermaid
sequenceDiagram
    participant App as 应用程序
    participant Pipe as Pipeline
    participant Bus as 消息总线
    App->>Pipe: 请求 PLAYING
    Pipe->>Bus: STATE_CHANGED
    Bus-->>App: 报告状态变化
    alt 正常结束
        App->>Pipe: 停止提交并通知 appsrc 输入结束
        Pipe->>Bus: 下游完成收尾后报告 EOS
    else 处理失败
        Pipe->>Bus: ERROR 与调试信息
    end
    Bus-->>App: 应用取得结束或错误消息
    App->>Pipe: 请求 NULL 并清理资源
```

图中描述计划中的 `appsrc` 接入。第 3 节使用的文件源会在读完后自动发出结束事件。实际程序还应处理 `WARNING`，记录产生错误的元素、错误信息和调试详情，并为关停等待设置上限。

**像素走 Pad，状态和错误走 Bus。** 应用接收错误消息后负责决定是否停止采集、释放缓冲或重新启动设备。

参考 [时钟与同步](https://gstreamer.freedesktop.org/documentation/application-development/advanced/clocks.html)、[元素状态](https://gstreamer.freedesktop.org/documentation/application-development/basics/elements.html) 和 [Bus](https://gstreamer.freedesktop.org/documentation/application-development/basics/bus.html)。

## 7 接回相机和上位机

下面是拟议的接入架构。SWIR 与 IMX307 由各自适配器报告实际格式，预览分支据此转换，编码器的输入格式由协商结果决定。图中列出两条可选路线，初次接入优先跑通 JPEG。

```mermaid
flowchart TD
    T["ToupTek SDK"] --> C["ICamera"]
    V["IMX307 / V4L2"] --> C
    C --> F["Frame 与 FrameFormat"]
    F --> R["原始数据与元信息保存"]
    F --> P["按实际格式生成预览"]
    P --> A["appsrc"]
    A --> Q["有界预览队列"]
    Q --> J["JPEG 编码"]
    J --> S["appsink"]
    S --> H["HTTP / MJPEG 服务"]
    H --> B["浏览器"]
    Q --> X["按编码器要求转换格式"]
    X --> E["H.264 编码"]
    E --> L["RTP 封包与 RTSP 会话管理"]
    L --> U["上位机播放器"]
```

同时输出两路时，需要在分叉处使用 `tee` 等分流机制，并为各分支分别安排队列。队列满时阻塞仍可能影响其他分支。对照[原有 MJPEG 预览流程图](MJPEG预览改进前后流程图.pdf)，同一帧 JPEG 可以供多个客户端共享，各连接分别负责网络发送。

**建议的学习顺序**

1. 用测试视频源显示图像，再插入格式转换元素，观察上下游的 Caps。
2. 复现单帧 JPEG 编解码，核对编码字节数和解码误差。
3. 引入慢消费者，对照等待与丢旧帧策略，记录输入帧数、输出帧数和延迟变化。
4. 接入 C++ 的 `appsrc` 和 `appsink`，先验证复制路径，再测量缓冲持有时间，决定是否共享内存。

**验收问题**　如果显示滞后但相机帧率正常，先查哪些队列？如果灰度图每行错开几个像素，该查实际步幅还是编码质量？如果 `appsrc` 提交成功后马上覆盖数组，哪个下游元素可能读错帧？

本篇仅验证 Linux 离线软件管线。连续采集、上位机联调、ROCK Pi 4 Plus（RK3399）硬件编码、DMA-BUF 和零拷贝能力仍需分别验证。

## 命令与代码解读

### 第 1 至 2 节　读懂管线

在 `gst-launch-1.0` 的管线描述中，`!` 连接相邻元素，`属性名=值` 配置元素。`video/x-raw,format=GRAY8` 是格式约束。`framerate=60/1` 表示约定每秒 60 帧，不能据此推断相机或编码器的实际吞吐。

### 第 3 节　单帧实验

| 操作 | 用途与参数 |
|---|---|
| 3.1 检查插件 | `gst-inspect-1.0` 查询本机元素。`mktemp -d` 为本轮建立临时目录，`printf` 直接写入 8 个字节。 |
| 3.2 解析帧 | `filesrc` 只提供文件字节。`rawvideoparse` 按 4 × 2、GRAY8 解释无文件头的原始数据，`1/1` 为单帧示例指定时间基准。 |
| 3.2 编码与保存 | `-v` 显示协商结果。`jpegenc quality` 调整 JPEG 质量参数，`filesink location` 指定输出文件。 |
| 3.3 解码与核对 | `jpegdec` 解码，后续约束要求输出 GRAY8。`-q` 减少管线日志。`wc -c` 统计字节，`od -tu1` 按十进制显示单字节，`-tx1 -N 4` 取开头四个十六进制字节。 |

### 第 4 至 7 节　接入时要核对的接口

- `gst_app_src_push_buffer()` 接管传入的 Buffer 引用。若使用 `push-buffer` 信号，其引用规则不同，应用仍需释放自己持有的引用。两种方式都要保证所引用的像素内存在下游读取期间有效。
- `gst_app_sink_pull_sample()` 取回样本。处理完成后释放样本。需要异步保留内部数据时，先获取独立引用或复制所需字节。
- `queue max-size-buffers=2 max-size-bytes=0 max-size-time=0` 只启用两个 Buffer 的数量限制。第 5 节假设一个 Buffer 对应一张原始预览图。`leaky` 的方向决定队满时丢新还是丢旧。
- `gst_element_set_state()` 发起状态切换。处理 `STATE_CHANGED` 时要核对消息来源，单个元素的状态变化不代表整条管线已经就绪。

## 术语查询表

| 术语 | 在本项目中的含义 | 当前要求 |
|---|---|---|
| Pipeline / Element | 管理整条媒体链路的容器 / 承担一项工作的元素 | 会用 |
| Source / Sink | 产生数据的起点 / 消费数据的终点 | 会用 |
| Pad / Caps | 元素的连接端口 / 可支持或已协商的媒体格式 | 会用 |
| GstBuffer / GstMemory | 携带时间和元数据的传输单元 / 实际数据内存 | 会用 |
| GstVideoInfo / GstVideoMeta | 默认视频布局 / 具体缓冲的平面布局等元数据 | 会辨认 |
| queue / 背压 | 解耦上下游的队列 / 下游变慢引起上游等待 | 会用 |
| appsrc / appsink | 从应用程序送入数据 / 将结果交回应用程序 | 会用 |
| GstSample | 从 appsink 取得的样本，可同时取得 Buffer 与 Caps | 会辨认 |
| tee | 将同一路数据分给多个分支 | 会辨认 |
| PTS / DTS / Duration | 预定呈现时间 / 预定解码时间 / 持续时间 | 会辨认 |
| Clock / Bus / EOS | 同步时钟 / 消息总线 / 数据流结束 | 会辨认 |
| JPEG / MJPEG / H.264 | 单张图像压缩 / 连续独立 JPEG 帧 / 可使用帧间参考的视频编码 | 会辨认 |
| RTP / RTSP | 实时媒体传输 / 流媒体会话控制 | 供查阅 |
| GstBufferPool / DMA-BUF | 可复用的缓冲池 / Linux 跨设备共享缓冲的机制 | 供查阅 |
