[English](README.md) | [한국어](README.ko.md) | **简体中文** | [日本語](README.ja.md)

# CAIRNX

[![在三星 Galaxy A15 上实测](https://img.shields.io/badge/tested%20on-Galaxy%20A15%20(SM--A155N)-3DDC84?logo=android&logoColor=white)](#测试环境)
[![低配 Android](https://img.shields.io/badge/target-low--end%20Android-brightgreen)](#目前已实现的功能)
[![Original Xbox](https://img.shields.io/badge/platform-original%20Xbox-107C10?logo=xbox&logoColor=white)](#目前已实现的功能)
[![License: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)
[![Languages: EN / KO / ZH / JA](https://img.shields.io/badge/languages-EN%20%7C%20KO%20%7C%20ZH%20%7C%20JA-orange)](#支持的语言)
[![Status: Phase 15 · v0.5.0-dev](https://img.shields.io/badge/status-phase%2015%20%C2%B7%20v0.5.0--dev-yellow)](#目前已实现的功能)

CAIRNX（原生核心与 CLI 仍叫 `cairn`）是一个面向**低配 Android 手机**的**初代 Xbox（2001）**实验性模拟器——针对内存小、CPU 普通、没有专用模拟硬件的设备。应用采用类似 PPSSPP 的深色 UI、轻量游戏库、简单的 APK 安装方式，支持 4 种语言（English、한국어、简体中文、日本語），应用 ID 为 `org.cairn.xbox`。

> **当前状态：** 第 15 阶段已实现（`v0.5.0-dev` 预发布系列）。第 14 阶段是真正的外部 **nxdk** `samples/triangle` 3D 突破——RGB Gouraud 三角形完全由 guest 自己上传的顶点程序、变换常量、顶点数组和 `DRAW_ARRAYS` 数据包渲染，并在 Galaxy A15 真机上确认。第 15 阶段解决真机日志暴露的问题：**GPU IRQ/DPC 重复日志抑制与日志上限**、**光栅化热路径提速**、**NV2A 寄存器组合器基础**（nxdk pbkit 示例实际设置的状态）。

## 第 15 阶段新增内容

- **重复日志抑制**（`KernelHle::throttleRepeatLog`）：曾在真机上刷屏的事件——`[HLE] GPU IRQ -> ISR`、`[HLE] GPU IRQ -> DPC`、`[HLE] KeInsertQueueDpc`、`[HLE] NtPulseEvent`、`[HLE] NtWaitForSingleObject ... blocked on event (idle)`——每类只原样记录前 **3** 次；之后只计数，每折叠 **100** 次输出 1 行摘要：
  `[HLE] GPU IRQ/DPC summary: isr=N dpc=N queued=N pulse=N waits=N`（会话结束时再输出一次剩余计数摘要）。
  真实 `nxdk` `triangle.xbe` 运行 80,000,000 步：实时会话日志从 **2,048+ 行降到 82 行**（真机粘贴的 2,050 行日志按同样规则约剩 82 行，减少约 96%），IRQ/DPC 次数（896 ISR / 896 DPC）完全不变。
- **日志环形上限**：`KernelHle` 只保留最新的 400 行（最旧的行被淘汰，`droppedLogs` 统计淘汰数，序列号保证 `drainNewLogs()` 精确）。Android JNI 会话日志改用新的 `SessionLogBuffer`（`include/cairn/session_log.hpp`），上限 400 行并带 `[SESSION] showing latest 399 log lines (N older lines trimmed)` 表头——长时间运行日志也不会无限增长。
- **光栅化热路径**（`nv2a_pgraph.cpp`、`guest_memory.cpp`、`nv2a.cpp`）：新增 `GuestMemory::ramWritePointer()/ramReadPointer()/notifyRamWrite()`；`drawTriangle` 每个三角形只解析一次 guest 表面指针，把逐像素的深度/颜色掩码/写入内联；`CLEAR_SURFACE` 使用整行填充；`clearGuestColor` 复用一个行缓冲；`flushToFramebuffer` 在普通主存上用一次 `memcpy` 复制扫描输出。
- **主机基准测试**（x86-64 桌面，`triangle.xbe` 80,000,000 步，块缓存 ON，3 次中位数——不是手机测量值）：

  | 版本 | 总耗时 | 步进耗时 | 速度 | 帧缓冲 FNV | RAM FNV |
  |---|---:|---:|---:|---|---|
  | 第 14 阶段（`ac29d9b`） | 4,366.1 ms | 4,269.9 ms | 18.59 M steps/s | `0xCD72D7837A8E2902` | `0x5DB455078989F8B9` |
  | 第 15 阶段 | **3,418.3 ms** | **3,313.3 ms** | **24.14 M steps/s** | `0xCD72D7837A8E2902` | `0x5DB455078989F8B9` |

  → 帧缓冲、RAM、EIP/寄存器与 PGRAPH 统计逐位相同的前提下，**总耗时 −21.7% / 每秒步数 +29.8%**。块缓存 ON/OFF 仍逐位相同（相同哈希、82 行日志、日志哈希 `0xCD92A07162DC2D04`）。
- **NV2A 寄存器组合器基础**（`src/nv2a_combiner.cpp`）：解析并保存 NV097 `SET_COMBINER_COLOR_ICW` / `ALPHA_ICW` / `COLOR_OCW` / `ALPHA_OCW`（各 8 级）、`SET_COMBINER_FACTOR0`/`FACTOR1`、`SET_COMBINER_CONTROL`、`SET_COMBINER_SPECULAR_FOG_CW0`/`CW1`（最终组合器）、`SET_SPECULAR_FOG_FACTOR`、`SET_SHADER_STAGE_PROGRAM`、`SET_SHADER_OTHER_STAGE_INPUT`。`runRegisterCombiner()` 按 NV_register_combiners 模型（xemu `psh.c` 语义）求值：通用级 A×B（RGB 可点积）、C×D、相加或由 `r0.a` 选择的 mux、输入/输出映射、±1 钳制、AB/CD/SUM 目标（含 blue→alpha）；最终组合器 `rgb = D + mix(C, B, A)`、`a = G`，并支持 `V1R0_SUM` 与 `EF_PROD`。真实 nxdk `triangle.xbe` 设置的 pbkit 默认状态（1 个清零丢弃级 + 最终组合器直通 V0）会被识别为漫反射直通并走快速路径。
- **测试**：`cairn_tests` 共 **5,193 项检查**通过（原有 4,671 + 日志抑制、日志环、`SessionLogBuffer`、寄存器组合器新增 522）。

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
| CI | GitHub Actions 的 `desktop-core`（5,193 项检查）与 `android-apk` 在 `main` 上均通过 |
| APK 检查 | zip 完整性、`arm64-v8a` + `armeabi-v7a` 原生库中的全部 **22 个 JNI 符号**、4 种语言区域（EN/KO/ZH/JA）、13 个启动图标 |

> 外部构建的 nxdk 二进制仅作为测试输入，**不会**在本仓库或发布页重新分发。

## 下载与安装

预编译的 debug APK 发布在 [Releases 页面](https://github.com/9070GRE/cairn-xbox/releases)。

**当前预发布：** [`v0.5.0-dev` — CAIRNX-v0.5.0-dev-debug.apk](https://github.com/9070GRE/cairn-xbox/releases/tag/v0.5.0-dev)（Phase 14 · Real nxdk 3D Triangle Verified Build）。

1. 在 Android 手机上打开发布页，下载 **`CAIRNX-v0.5.0-dev-debug.apk`**。
2. 在通知栏或文件管理器中点击下载好的文件开始安装。
3. 如果 Android 阻止安装，请为所用的浏览器/文件管理器允许 **安装未知应用**，然后再次点击 APK。
4. 从旧版 CAIRNX 升级？先尝试覆盖安装。开发构建使用可能在 CI 之间变化的临时 debug 密钥签名，如果 Android 提示 **“应用未安装”**，请卸载旧 CAIRNX 后重新安装。
5. 打开 CAIRNX，点击 **＋ Add game file**，选择随附的测试 `.xbe` / `.xiso` 文件（或你有权使用的自己的文件——例如自己构建的 nxdk 示例），然后按 **▶ Run**。

> [!NOTE]
> 发布版本是 debug 签名的开发 APK（不是 Play Store 构建；`minSdk` 26，`targetSdk` 37）。不包含任何 Xbox 固件、BIOS 或游戏文件——请通过应用内文件选择器提供你有权使用的 `.xbe` / `.xiso` 文件。

## 目前已实现的功能（第 0–15 阶段）

- **游戏库与文件检查** — 类 PPSSPP 的深色游戏卡片、带持久 URI 权限的 SAF 文件选择器、`.xbe` / `.xiso` 元数据检查、最近文件、4 语言 UI。
- **XBE 加载器与 32 位 x86 解释器** — 64 MiB guest RAM、内核 thunk 修补、ModR/M + SIB、ALU/标志、字符串指令、x87 FPU 子集、SSE（MOVSS/UPS/APS、ADD/SUB/MUL/DIV、SQRT/RSQ/RCP、MIN/MAX、UCOMISS、CVT*、SHUFPS、UNPCK*、LDMXCSR/STMXCSR、fence）、x86 基本块解码缓存（4,096 槽位、自修改代码安全、ON/OFF 开关）与 `PerfStats`。
- **无 BIOS 的 xboxkrnl HLE** — 内存/池/连续内存分配（含 `0x80000000` 内核虚拟地址别名）、事件/互斥体/信号量、计时器、协作式 guest 线程（`PsCreateSystemThreadEx`、`NtWaitForSingleObject`、`PsTerminateSystemThread`）、用 guest ISR/DPC 返回跳板的 DPC/中断投递、文件 I/O + `.xiso` `D:` / 内存 `T:` / `U:` VFS 与主机持久化存档（`HostSaveStore`）、CRNS v2/v3 存档状态、约 100 个真实 xboxkrnl 导出。
- **显示与输入** — 30 fps `SurfaceView` 循环、三层控制器栈（虚拟触屏、物理 USB/蓝牙手柄、共享原生后端）、带运行日志的快捷菜单、视频/音频/画质设置（0.5x 240p ~ 2.25x 1080p、16:9、跳帧/插帧、Nearest/Bilinear/Sharpen）。
- **NV2A 图形** — 2D MMIO 帧缓冲（`PCRTC_START`）、PFIFO DMA 推送器（PRAMIN/RAMHT/DMA 上下文，jump/call/return）、PGRAPH 寄存器窗口 + `FIRE_INTERRUPT` 陷阱、NV2A 顶点程序（VP）解释器、NV097 变换/常量/数组绘制方法、**寄存器组合器基础**、带 Z 缓冲、纹理 0、剔除/背面剔除和 guest 表面回写的 640×480 软件光栅化器。
- **音频** — 48 kHz 立体声 16 位环形缓冲、`CairnAudioSubmit`/`CairnAudioTone` HLE 钩子、Android `AudioTrack` 流。
- **Android 应用** — `CAIRNX` 名称、启动图标、4 种语言、22 个 JNI 符号、持久存档与按游戏配置档案。

## 从源码构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
./build/cairn_tests          # 5,193 项检查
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
- 没有硬件 draw call 或 ARM64 JIT——`BasicBlockCache` 是解释器之上的预解码块缓存，输出仍走 32 位软件帧缓冲。
- 音频只有 CAIRNX 自己的管线；未模拟真实 MCPX APU DSP、AC'97 编解码器和 DirectSound，也没有 FATX 硬盘栈。
- 第 15 阶段的速度提升数字是 **x86-64 桌面主机上运行 `triangle.xbe` 的测量值**，不是手机测量值。

## 法律声明

CAIRNX 不包含任何 Xbox 固件、BIOS、游戏镜像、资源或专有 SDK 文件。用于验证的 nxdk 示例二进制是第三方开源构建，未在此重新分发。请仅使用你有权使用的软件。本项目为独立项目，与 Microsoft 无关联；Xbox 是 Microsoft 的商标。

项目源码、架构说明和路线图：https://github.com/9070GRE/cairn-xbox
