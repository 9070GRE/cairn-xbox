[English](README.md) | [한국어](README.ko.md) | **简体中文** | [日本語](README.ja.md)

# CAIRNX

[![在三星 Galaxy A15 上实测](https://img.shields.io/badge/tested%20on-Galaxy%20A15%20(SM--A155N)-3DDC84?logo=android&logoColor=white)](#测试环境)
[![低配 Android](https://img.shields.io/badge/target-low--end%20Android-brightgreen)](#目前已实现的功能)
[![Original Xbox](https://img.shields.io/badge/platform-original%20Xbox-107C10?logo=xbox&logoColor=white)](#目前已实现的功能)
[![License: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)
[![Languages: EN / KO / ZH / JA](https://img.shields.io/badge/languages-EN%20%7C%20KO%20%7C%20ZH%20%7C%20JA-orange)](#支持的语言)
[![Status: Phase 16](https://img.shields.io/badge/status-phase%2017-green)](#目前已实现的功能)

CAIRNX（原生核心与 CLI 仍叫 `cairn`）是一个面向**低配 Android 手机**的**初代 Xbox（2001）**实验性模拟器——针对内存小、CPU 普通、没有专用模拟硬件的设备。应用采用类似 PPSSPP 的深色 UI、轻量游戏库、简单的 APK 安装方式，支持 4 种语言（English、한국어、简体中文、日本語），应用 ID 为 `org.cairn.xbox`。

> **当前状态：** 第 16 阶段已实现。第 14 阶段是外部 **nxdk** `samples/triangle` 的 3D 突破（已在 Galaxy A15 真机确认），第 15 阶段加入了 GPU IRQ/DPC 日志抑制、日志上限、光栅化热路径提速和 NV2A 寄存器组合器基础。第 16 阶段修复了第 15 阶段在手机上变慢的原因（Android debug APK 的原生库没有开启优化——现对 Android 强制 **`-O2`**），并加入**真正的 Early-Z**、**组合器判定缓存**、对齐的 guest 写入、精简的呈现/滤镜快速路径，以及真正的 **OpenGL ES 3.0 GPU 呈现器**（纹理上传、缩放、4:3/16:9 比例、Nearest/Bilinear/Sharpen 滤镜与帧插值由 GLSL ES 3.00 着色器在 GPU 上完成，失败时自动回退软件路径）。第 17 阶段加入 **GLES 3.0 GPU 3D 绘制调用卸载（第一阶段）**：NV2A PGRAPH 的 `CLEAR_SURFACE` 矩形与漫反射/纹理 0 三角形被记录进帧绘制列表并在 GPU 的离屏 FBO 上渲染，非直通寄存器组合器链、线/点、列表溢出和客户机帧缓冲回读会自动回退到基准 CPU 光栅化器。

## 第 17 阶段新增内容（在第 16 阶段之上）

- **`Nv2aPgraph` GPU 3D 绘制列表捕获**（`include/cairn/nv2a_pgraph.hpp`、`src/nv2a_gpu_drawlist.cpp`）：开启 GPU 卸载捕获后，每条 `CLEAR_SURFACE`（全屏或子矩形——nxdk 调试文字由客户机以白色 clear 矩形绘制，因此记录每条 clear 可在不用 CPU 叠加层的情况下保留 `TRIANGLE DEMO / FRAMES: …` 文字）以及每条漫反射/旧版纹理 0 三角形都会连同 CPU 光栅化器使用的状态一起记录（屏幕空间顶点 + RGBA + UV、深度测试/函数/掩码、RGB 颜色掩码、裁剪矩形、可选的纹理 0 快照）。捕获关闭（默认）时什么都不记录，所有像素/哈希不变；捕获 ON + 卸载 OFF 时 CPU 光栅化器仍运行，输出与捕获 OFF 逐位相同。
- **`RuntimeSession::renderGpuDrawList()`**：卸载开启时在不做 CPU 光栅化的情况下执行排队的 PGRAPH 推送缓冲，把帧绘制列表序列化为小端 `CGD1` 流（头部、纹理快照、CLEAR/TRIANGLE 命令）并重置。命令超过上限（1,024 条）、不支持的绘制（非直通的寄存器组合器链、线/点、无法快照的纹理）或客户机读取颜色表面（`GuestMemory` 读取监视）时返回 `-1`，关闭卸载并恢复 CPU 路径。
- **Android GLES 3.0 GPU 3D 渲染器**（`GlesPgraphRenderer.java`、`GlesPresenter.drawGpuFrame()`、`PlayerActivity`、JNI `nativeSetGpuDrawOffload` / `nativeRenderGpuDrawList` — **25 个 JNI 符号**）：在同一个 `cairn-render` EGL/GLES 3.0 上下文中，GLSL ES 3.00 着色器把记录的命令画进离屏 640×480 FBO（RGBA8 颜色 = 呈现器当前帧纹理，DEPTH_COMPONENT24 渲染缓冲）：clear 使用 `glScissor` + `glClear`/`glClearColor`/`glClearDepthf`，三角形使用 `glEnable(GL_DEPTH_TEST)`/`glDepthFunc`/`glDepthMask`/`glColorMask` + `glBufferSubData`/`glDrawArrays`（可选纹理 0 采样）。结果继续走现有第 16 阶段呈现器着色器（Nearest/Bilinear/Sharpen、4:3/16:9、50:50 帧插值）。任何着色器/FBO/GL 错误或绘制列表失败只关闭 3D 卸载（所有 GL 调用都有 `try/catch`），并回退到 CPU 光栅化器 + 第 16 阶段软件帧呈现器——应用不会崩溃。
- **主机验证**（x86-64，`triangle.xbe` 80,000,000 步，每 500k 步 sync，3 次）：捕获 OFF 中位 1,723.1 ms，捕获 ON（仅记录）1,737.5 ms（约 +0.8 %），卸载 ON **1,177.7 ms**（跳过 CPU 光栅化，主机总时间约 −32 %）；捕获 OFF 与仅捕获的帧缓冲 FNV `0xCD72D7837A8E2902`、RAM FNV `0x5DB455078989F8B9` 相同。绘制列表在 42 个 GPU 帧中记录 25,684 条命令（25,291 条 clear + 393 个三角形），0 次回退；`hello.xbe` 20M 步不变（仅 2D → 绘制列表为空 → 软件路径）。
- **测试**：`cairn_tests` **5,580 项检查**通过（保留 5,391 + 新增 189：绘制列表记录/状态、子矩形 clear、卸载跳过 + 读取监视、`CGD1` 序列化、纹理快照、不支持回退、上限溢出和 `RuntimeSession` API）。

### 第 16 阶段（之前）

- **第 15 阶段在手机上变慢的根本原因：Android debug APK 的原生代码是在未优化的情况下编译的。** 第 15 阶段 APK 的 `arm64-v8a` `libcairn_android.so` 呈现未优化的 `-O0` 调用模式——`rasterizeCombinedTriangle` 1,013 条指令 / 43 次 `BL`，`registerCombinerIsDiffusePassthrough` 11 次 `BL`（优化后的 ARM64 构建约为 610 条指令 / 7 次 `BL` 和 71 条指令 / 0 次 `BL`）——而所有主机基准测试都用 `-O2` 编译。现在 `CMakeLists.txt` 对 Android 的 `cairn_core` / `cairn_android` 目标强制 **`-O2`**。同一 `triangle.xbe` 80,000,000 步的主机代理测试：未优化构建 **58,216 ms → 3,355 ms**（约 17 倍），帧缓冲/RAM 哈希逐位相同。
- **真正的 Early-Z**（`src/nv2a_combiner.cpp`、`src/nv2a_pgraph.cpp`）：深度测试（通过时连同深度写入）现在在漫反射插值、纹理采样、寄存器组合器求值和 `floatToByte` **之前**执行，被遮挡的像素跳过全部着色计算；只有启用深度测试时才插值 Z。输出逐位不变。
- **组合器判定缓存**：`registerCombinerEnabled()` / `registerCombinerIsDiffusePassthrough()` 只在 `processMethod()` 或 `reset()` 写入组合器寄存器时（脏标志）重新计算，不再每个三角形重扫全部 8 个阶段。
- **热循环加固**：每行颜色/深度/guest 指针本地化、不变量外提、去掉 alpha 转换（输出 alpha 恒为 0xFF），guest 颜色表面使用对齐的 32 位写入替代逐像素 `std::memcpy`（未对齐行保留 memcpy 回退）。
- **精简呈现路径**：当扫描输出为 640×480 时，`Nv2a2D::flushToFramebuffer()` 直接把 XRGB8888 → 不透明 ARGB 转换写入显示帧缓冲（单次遍历，无 scratch 复制）；`Framebuffer::presentGuestBuffer()` / `copyScaledTo()` / `copyScaledToFiltered()` 对 1:1 复制走快速路径，并预先计算列映射以替代逐像素 64 位除法（输出逐位相同）。
- **OpenGL ES 3.0 GPU 呈现器**（`GlesPresenter.java`、`PlayerActivity`、`NativeBridge.nativeRenderSourceFrame`）：当渲染器设置为 **OpenGL ES 3.0** 时，640×480 帧经 JNI 拉取到直接 `ByteBuffer`，用 `glTexSubImage2D` 上传，并由 GLSL ES 3.00 着色器在 **GPU 上完成缩放、4:3 / 16:9 比例适配、Nearest / Bilinear / Sharpen 滤镜以及 50:50 帧插值**。在现有 `SurfaceView` 上创建 EGL + GLES 3.0 上下文；选择 Vulkan / OpenGL ES 2.0 或任何 EGL/GLES 初始化、绘制失败时自动回退到软件 `SurfaceView` / `Canvas` 呈现器（所有 GL/EGL 代码都捕获异常，不会崩溃）。诚实的范围：**仅加速呈现**——x86 解释器和 NV2A PGRAPH 光栅化器（draw call、顶点程序、组合器）仍在 CPU 上运行，guest 3D draw call 尚未交给 GLES。
- **主机基准测试**（x86-64 桌面，`triangle.xbe` 80,000,000 步，块缓存 ON，3 次中位数——不是手机测量值）：

  | 构建 | 总时间 | 步进时间 | 速度 | 帧缓冲 FNV | RAM FNV |
  |---|---:|---:|---:|---|---|
  | 第 15 阶段（`0d6cb82`） | 3,389.9 ms | 3,389.9 ms | 23.60 M steps/s | `0xCD72D7837A8E2902` | `0x5DB455078989F8B9` |
  | 第 16 阶段 | **3,365.5 ms** | **3,365.5 ms** | **23.77 M steps/s** | `0xCD72D7837A8E2902` | `0x5DB455078989F8B9` |

  在 `-O2` 下编译器已经把大部分逐像素工作外提，因此桌面差距很小（另一组交错测量：3,459.1 → 3,355.4 ms，−3.0%）。块缓存 ON/OFF 仍逐位相同（相同哈希、相同 82 行日志、日志哈希 `0xCD92A07162DC2D04`）。第 16 阶段的主要收益是上面的 Android `-O2` 构建，以及 GPU 呈现器把每帧的缩放/滤镜/Bitmap/Canvas 工作从手机 CPU 移走。
- **测试**：`cairn_tests` 共 **5,391 项检查**通过（原有 5,193 + Early-Z、组合器缓存、对齐/未对齐 guest 写入、呈现/滤镜快速路径、flush 插值新增 198）。

## 测试环境

| 项目 | 内容 |
|---|---|
| 设备 | 三星 Galaxy A15（SM-A155N） |
| SoC | MediaTek Helio G99（2× Cortex-A76 + 6× Cortex-A55） |
| RAM | 6 GB |
| Android | Android 17 · One UI 9 |
| 真实 nxdk `samples/triangle`（`triangle.xbe`） | 在 Galaxy A15 上渲染出 RGB Gouraud 三角形 + 深蓝背景 + `TRIANGLE DEMO / FRAMES: …` 文字（截图 `downloads/CAIRNX-nxdk-triangle-first-boot.png`，640×480；像素探针：左下 `(244,5,6)` 红、顶部 `(5,244,6)` 绿、右下 `(5,5,245)` 蓝、背景 `(16,16,96)`）——无硬编码：顶点程序、变换常量、顶点数组与 `DRAW_ARRAYS` 都来自 guest 二进制 |
| 真实 nxdk `samples/hello`（`hello.xbe`） | CRT + guest 线程 + `XVideoSetMode` + `debugPrint` 渲染出 23 行 `Hello nxdk!`（截图 `downloads/CAIRNX-nxdk-hello-first-boot.png`） |
| 自制演示 | `CAIRNX-Hello-Test`、`CAIRNX-ColorBar-Test`、`CAIRNX-NV2A-Demo`、`CAIRNX-VFS-Demo.xiso`、`CAIRNX-3D-Demo`、`CAIRNX-Audio-Demo`、`CAIRNX-Bench-Demo`、`CAIRNX-CRT-Demo`、`CAIRNX-SEH-TEB-Demo`、`CAIRNX-C-Homebrew-Demo`（发布页上的 10 个自制资产，全部为合成测试镜像） |
| CI | GitHub Actions 的 `desktop-core`（5,580 项检查）与 `android-apk` 在 `main` 上均通过 |
| APK 检查 | zip 完整性、`arm64-v8a` + `armeabi-v7a` 原生库中的全部 **25 个 JNI 符号**、4 种语言区域（EN/KO/ZH/JA）、13 个启动图标 |

> 外部构建的 nxdk 二进制仅作为测试输入，**不会**在本仓库或发布页重新分发。

## 下载与安装

预编译的 debug APK 发布在 [Releases 页面](https://github.com/9070GRE/cairn-xbox/releases)。

**当前 Dev 发布（滚动）：** [`dev` — CAIRNX Dev Builds (Rolling)，最新构建 v0.6.0-dev](https://github.com/9070GRE/cairn-xbox/releases/tag/dev) — `CAIRNX-v0.6.0-dev-debug.apk`（Phase 16 · `-O2`、Early-Z 与 GLES 3.0 呈现器）。所有开发构建（v0.6.0-dev 之前的 v0.1.0-dev 到 v0.6.0-dev 乃至后续）都集中在这一个滚动 Dev 发布中；正式构建将另行集中到 Stable 渠道。

1. 在 Android 手机上打开发布页，下载 **`CAIRNX-v0.6.0-dev-debug.apk`**。
2. 在通知栏或文件管理器中点击下载好的文件开始安装。
3. 如果 Android 阻止安装，请为所用的浏览器/文件管理器允许 **安装未知应用**，然后再次点击 APK。
4. 从旧版 CAIRNX 升级？先尝试覆盖安装。开发构建使用可能在 CI 之间变化的临时 debug 密钥签名，如果 Android 提示 **“应用未安装”**，请卸载旧 CAIRNX 后重新安装。
5. 打开 CAIRNX，点击 **＋ Add game file**，选择随附的测试 `.xbe` / `.xiso` 文件（或你有权使用的自己的文件——例如自己构建的 nxdk 示例），然后按 **▶ Run**。

> [!NOTE]
> 发布版本是 debug 签名的开发 APK（不是 Play Store 构建；`minSdk` 26，`targetSdk` 37）。不包含任何 Xbox 固件、BIOS 或游戏文件——请通过应用内文件选择器提供你有权使用的 `.xbe` / `.xiso` 文件。

## 目前已实现的功能（第 0–17 阶段）

- **游戏库与文件检查** — 类 PPSSPP 的深色游戏卡片、带持久 URI 权限的 SAF 文件选择器、`.xbe` / `.xiso` 元数据检查、最近文件、4 语言 UI。
- **XBE 加载器与 32 位 x86 解释器** — 64 MiB guest RAM、内核 thunk 修补、ModR/M + SIB、ALU/标志、字符串指令、x87 FPU 子集、SSE（MOVSS/UPS/APS、ADD/SUB/MUL/DIV、SQRT/RSQ/RCP、MIN/MAX、UCOMISS、CVT*、SHUFPS、UNPCK*、LDMXCSR/STMXCSR、fence）、x86 基本块解码缓存（4,096 槽位、自修改代码安全、ON/OFF 开关）与 `PerfStats`。
- **无 BIOS 的 xboxkrnl HLE** — 内存/池/连续内存分配（含 `0x80000000` 内核虚拟地址别名）、事件/互斥体/信号量、计时器、协作式 guest 线程（`PsCreateSystemThreadEx`、`NtWaitForSingleObject`、`PsTerminateSystemThread`）、用 guest ISR/DPC 返回跳板的 DPC/中断投递、文件 I/O + `.xiso` `D:` / 内存 `T:` / `U:` VFS 与主机持久化存档（`HostSaveStore`）、CRNS v2/v3 存档状态、约 100 个真实 xboxkrnl 导出。
- **显示与输入** — 30 fps 渲染循环；针对 640×480 帧的 **OpenGL ES 3.0 GPU 呈现器**（纹理上传、缩放、4:3/16:9、Nearest/Bilinear/Sharpen、帧插值由 GLSL ES 3.00 着色器完成）与 **第 17 阶段 GPU 3D 绘制列表渲染器**（clear + 漫反射/纹理 0 三角形渲染到离屏 FBO）及自动软件 `SurfaceView`/`Canvas` 回退；三层控制器栈（虚拟触屏、物理 USB/蓝牙手柄、共享原生后端）、带运行日志的快捷菜单、视频/音频/画质设置（0.5x 240p ~ 2.25x 1080p、16:9、跳帧/插帧、Nearest/Bilinear/Sharpen）。
- **NV2A 图形** — 2D MMIO 帧缓冲（`PCRTC_START`）、PFIFO DMA 推送器（PRAMIN/RAMHT/DMA 上下文，jump/call/return）、PGRAPH 寄存器窗口 + `FIRE_INTERRUPT` 陷阱、NV2A 顶点程序（VP）解释器、NV097 变换/常量/数组绘制方法、**寄存器组合器基础**、带 Z 缓冲、纹理 0、剔除/背面剔除和 guest 表面回写的 640×480 软件光栅化器。
- **音频** — 48 kHz 立体声 16 位环形缓冲、`CairnAudioSubmit`/`CairnAudioTone` HLE 钩子、Android `AudioTrack` 流。
- **Android 应用** — `CAIRNX` 名称、启动图标、4 种语言、25 个 JNI 符号、持久存档与按游戏配置档案；Android 原生库以 `-O2` 构建。

## 从源码构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
./build/cairn_tests          # 5,580 项检查
./build/cairn --inspect my.xbe
./build/cairn --run my.xbe --max-steps 20000000
```

Android debug APK 由 GitHub Actions（`desktop-core` + `android-apk`）构建，工作流文件由仓库所有者维护。

## 支持的语言

应用 UI 跟随设备语言：**English · 한국어 · 简体中文 · 日本語**。本 README 也通过页面顶部链接提供同样 4 种语言版本。

## 诚实的限制

- **零售 Xbox 游戏无法启动。** 不宣称任何游戏兼容性、速度或完整启动支持。
- VP 解释器没有分支/宏调用/上下文写入；顶点数组只支持 `F` 和 `S32K`；没有几何裁剪。
- 寄存器组合器是逐像素 CPU 求值器（无着色器编译/缓存）：只采样纹理槽 0（`t0`），`t1`–`t3` 保持 `PS_TEXTUREMODES_NONE`，`v1`（高光）为 0，尚未实现混合/Alpha 测试/模板/雾效阶段。
- 深度/模板只在主机表面，不写回 guest zeta 内存；GPU 状态和 guest 线程未纳入 CRNS 存档状态。
- 没有 ARM64 JIT——`BasicBlockCache` 是解释器之上的预解码块缓存。GLES 3.0 加速呈现以及（第 17 阶段第一阶段）在离屏 640×480 FBO 中执行 NV2A PGRAPH `CLEAR_SURFACE` 矩形和漫反射/旧版纹理 0 三角形；CPU 光栅化器仍是基准路径和回退（非直通寄存器组合器链、线/点、超过 512 px 或不支持的纹理、客户机帧缓冲回读）。GPU 卸载接管一帧时 RAM 中的客户机帧缓冲不会更新，不写客户机 zeta 内存，没有硬件裁剪，GPU 状态不包含在 CRNS 存档中。
- 音频只有 CAIRNX 自己的管线；未模拟真实 MCPX APU DSP、AC'97 编解码器和 DirectSound，也没有 FATX 硬盘栈。
- 第 16/17 阶段的主机基准数字是 **x86-64 桌面上运行 `triangle.xbe` 的测量值**，不是手机测量值。第 17 阶段的 GPU 3D 绘制列表路径已在主机验证（绘制列表状态/序列化测试，以及用 Python 重放捕获的 `triangle.xbe` 帧，确认 `TRIANGLE DEMO / FRAMES:` 文字和渐变在 GPU clear/三角形顺序下依然保留）并在 CI 中编译；Galaxy A15 实机 FPS/驱动表现仍需在设备上确认。

## 法律声明

CAIRNX 不包含任何 Xbox 固件、BIOS、游戏镜像、资源或专有 SDK 文件。用于验证的 nxdk 示例二进制是第三方开源构建，未在此重新分发。请仅使用你有权使用的软件。本项目为独立项目，与 Microsoft 无关联；Xbox 是 Microsoft 的商标。

项目源码、架构说明和路线图：https://github.com/9070GRE/cairn-xbox
