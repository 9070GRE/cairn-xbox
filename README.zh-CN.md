[English](README.md) | [한국어](README.ko.md) | **简体中文** | [日本語](README.ja.md)

# CAIRNX

[![在三星 Galaxy A15 上实测](https://img.shields.io/badge/tested%20on-Galaxy%20A15%20(SM--A155N)-3DDC84?logo=android&logoColor=white)](#测试环境)
[![低配 Android](https://img.shields.io/badge/target-low--end%20Android-brightgreen)](#目前已实现的功能)
[![Original Xbox](https://img.shields.io/badge/platform-original%20Xbox-107C10?logo=xbox&logoColor=white)](#目前已实现的功能)
[![License: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)
[![Languages: EN / KO / ZH / JA](https://img.shields.io/badge/languages-EN%20%7C%20KO%20%7C%20ZH%20%7C%20JA-orange)](#支持的语言)
[![Status: Phase 21](https://img.shields.io/badge/status-phase%2022-green)](#目前已实现的功能)

CAIRNX（原生核心与 CLI 仍叫 `cairn`）是一个面向**低配 Android 手机**的**初代 Xbox（2001）**实验性模拟器——针对内存小、CPU 普通、没有专用模拟硬件的设备。应用采用类似 PPSSPP 的深色 UI、轻量游戏库、简单的 APK 安装方式，支持 4 种语言（English、한국어、简体中文、日本語），应用 ID 为 `org.cairn.xbox`。

> **当前状态：** 第 22 阶段已实现。在第 21 阶段基础上加入 AC'97 PCM Out 总线主控 DMA（`pumpPcmOut` → `AudioBuffer`）与自制 `CAIRNX-AC97-Demo.xbe`。第 14 阶段是外部 **nxdk** `samples/triangle` 的 3D 突破（已在 Galaxy A15 真机确认），第 15 阶段加入了 GPU IRQ/DPC 日志抑制、日志上限、光栅化器热路径提速和 NV2A 寄存器组合器基础。第 16 阶段修复了第 15 阶段在手机上变慢的原因（Android debug APK 的原生库未优化编译 → 对 Android 目标强制 **`-O2`**），并加入**真正的 Early-Z**、**组合器判定缓存**、呈现/滤镜快速路径和 **OpenGL ES 3.0 GPU 呈现器**。第 17 阶段加入 **GLES 3.0 GPU 3D 绘制调用卸载（第一阶段）**：NV2A PGRAPH 的 `CLEAR_SURFACE` 矩形与漫反射/纹理 0 三角形被记录进帧绘制列表并在 GPU 的离屏 FBO 上渲染，失败时自动回退到 CPU 光栅化器。第 18 阶段修复了**第 17 阶段手机帧率下降（Galaxy A15 上 `FPS 3.5`）**：nxdk 调试文字由客户机用每帧约 190–640 个白色 `CLEAR_SURFACE` 子矩形绘制，而第 17 阶段为每个矩形单独发出一次带裁剪的 `glClear`；现在 GPU 3D 渲染器把相邻同状态的 CLEAR **批量合并**为一次四边形绘制（全屏 clear 保持一次快速 `glClear`），相邻同状态三角形也合并为一次绘制，步进线程会把会话锁让给渲染线程。第 19 阶段修复了第 18 阶段 Galaxy A15 截图中 **GPU 3D FBO 画面上下颠倒**的问题（客户机行 0 现在落在 FBO 行 0，与呈现器 v = 0 顶部采样一致），新增 **30 / 60 FPS 上限**设置（视频 / 画质设置），并为 GPU 3D 卸载加入**单级纹理 modulate / replace 寄存器组合器**。

## 第 22 阶段新增内容（在第 21 阶段之上）

- **第 22 阶段（`v0.11.0-dev`）——AC'97 PCM Out 总线主控 DMA、`CAIRNX-AC97-Demo.xbe`**：`McpxApu` 在第 21 阶段寄存器基础上实现了 AC'97 PCM Out 总线主控 DMA 引擎（总线主控块 1，NABM `0xFEC00110..0xFEC0011F`）。`pumpPcmOut(guestMem, audioBuf, maxFrames)` 遍历客户机的 32 项 BDL（`BDBAR + index * 8`：`uint32 physAddr`（忽略低 2 位）+ `uint32 controlLen`（低 16 位 = 16 位样本数——一个立体声帧是两个样本，所以字节数 = 长度 × 2——，bit 31 `IOC` → `SR.BCIS`，bit 30 `BUP` 下溢策略：1 = 填零，0 = 保持最后一个样本）），通过 `GuestMemory` 读取真实的交错 16 位立体声 PCM（仅直接 RAM、`0x80000000` 内核别名与 `0xF0000000` Shadow RAM 别名——DMA 读取绝不经过 MMIO 窗口），按 NAM 主音量 `0x02` × PCM Out 音量 `0x18` 增益并处理两个静音位（bit 15），把 NAM PCM Front DAC Rate `0x2C`（默认 48000 Hz，0 → 48 kHz，钳制 8000–96000）用 2 帧前瞻线性插值重采样到 48 kHz 后写入现有 `AudioBuffer`。寄存器语义已与 xemu `hw/audio/ac97.c` 对照：`CIV`/`LVI`/`PIV` 32 项环、`PICB`（剩余 16 位样本数）、`SR`（`DCH`/`CELV` 只读，`LVBCI`/`BCIS`/`FIFOE` W1C）、`CR`（`RPBM`/`RR`/`LVBIE`/`FEIE`/`IOCE`；RR 复位保留中断使能位）、`GLOB_STA` `GS_POINT` bit 6 = `(BCIS && IOCE) || (LVBCI && LVBIE)`、`RPBM && DCH` 时写 LVI 恢复环形队列，并尊重 `AudioBuffer` 余量（环满时引擎停止推进，不溢出也不空转）。运行时的 60 Hz 虚拟消隐每次泵入 800 帧（`RuntimeSession::step` → `pumpPcmOut`；批量 `runFromReader` 路径无主机缓冲也推进同一引擎），JNI `nativeReadAudio` 调用 `RuntimeSession::pumpAc97Audio(maxFrames)`，让实时的 Android `AudioTrack` 消费在真机上为 DMA 定速。`CairnAudioSubmit`（403）/`CairnAudioTone`（404）与第 21 阶段寄存器保持不变。CRNS 存档仍不含 `McpxApu`；PCM In / Mic In / SPDIF Out 仍仅寄存器。
- **自制 `CAIRNX-AC97-Demo.xbe`（零音频作弊钩子）**（`tools/make_ac97_demo_xbe.py`，24,576 B，Title ID `AC97`）：客户机 x86 代码（仅导入 `DbgPrint` 8 与 `HalReturnToFirmware` 49——绝不调用 `CairnAudioSubmit`/`CairnAudioTone`）用整数定点三角波振荡器在客户机 RAM `0x00A00000` 合成 8 个真实 16 位立体声 48 kHz PCM 缓冲区（各 1024 帧，共 32 KiB）：左 = 8 音旋律 C4 E4 G4 C5 E5 C5 G4 E4（262/330/392/523/659/523/392/330 Hz），右 = 同音 × 3/2（纯五度和声）；在 `0x00A08000` 构建真实的 32 项 BDL（长度 2048 样本 | IOC | BUP），复位并解除 NAM 混音器静音（0x00 复位、0x02 主音量 0x0000、0x18 PCM Out 0x0000、0x2C 0xBB80 = 48000 Hz），编程 NABM PCM Out（`BDBAR = 0x00A08000`、`LVI = 1`、`CR = RPBM | LVBIE | IOCE = 0x15`），随后无限循环：读取 `CIV`（`0xFEC00114`）与 `PICB`（`0xFEC00118`），保持 `LVI = (CIV + 1) & 31`，修改 636 字 NV2A pushbuffer（27 条 CGD1 命令 = 1 次 clear + 26 个三角形：渐变、面板、8 根暗色柱、按 `CIV & 7` 选择的亮色活动柱、按 `clamp((2048 − PICB) >> 8, 0, 7)` 选择的脉冲宽度柱），经 CAIRNX NV2A 提交寄存器 kick 并写 `PCRTC_START`（翻转）——每次翻转完成一帧供第 20 阶段完成帧门控。主机探针（40 次虚拟消隐 × 800 帧 = 捕获 32,000 帧；探针统计为 41 次泵 = 32,800 帧）：全部非静音，峰值 13107 / −13105，RMS 7569 / 7567，每 1024 帧窗的过零音高左 258/328/398/516/656/539/375/352 Hz、右 398/492/586/773/1008/773/586/492 Hz（旋律 + ×3/2 和声，48 kHz），`CIV` 1..31 → 0 走完 32 项环（完成 32 个缓冲，`sourceFramesRead = 32802` = 输出 + 2 帧前瞻，下溢 0、错误读取 0），`SR = 0x0008`（`BCIS`）、`GLOB_STA = 0x140`（`GS_POINT` + codec ready），完成 GPU 帧 40/40（保持 0、失败 0；每帧 CGD1 活动柱 x = `60 + (CIV & 7) × 68`、脉冲 x1 = `60 + (level + 1) × 65`），`audioSubmitCount == 0`、`audioToneCount == 0`，日志 1 行（横幅），重复运行字节一致（音频 FNV-1a `0x70132C4ADE38E5BC`，32,000 帧）。
- **测试**：`cairn_tests` **9,011 项检查**（+2,250：BDL 解析/启动/CIV/PIV/PICB/IOC→BCIS/W1C/BUP 填零与保持最后样本/LVI 恢复/CR 暂停/CR.RR 保留使能、零长度描述符跳过、32 项环回绕循环（40 个描述符）、24 kHz 线性重采样、NAM 静音 × 音量增益（含样本应用）、`AudioBuffer` 余量背压（零溢出）、无效 BDL/缓冲地址与 MMIO 窗口拒绝、内核/Shadow RAM 别名、完整复位，以及上述 `CAIRNX-AC97-Demo.xbe` 端到端主机探针）；逐位一致 `triangle.xbe` 80M FB FNV `0xCD72D7837A8E2902`、RAM FNV `0x5DB455078989F8B9`、82 行日志 `0xCD92A07162DC2D04`；`hello.xbe` 20M FB `0xB31F5AC0E63223DB`；`tools/verify_gpu_batch.py`、`tools/verify_pacing.py`（61/61）、`tools/verify_ui_layout.py` 通过。诚实的限制：合成 60 Hz 虚拟消隐每 500,000 客户机步泵入 800 帧，因此客户机步速不是 48 kHz × 625 步/秒的设备依靠实时 `nativeReadAudio` 泵保持正确音高；仅 PCM Out（无 PCM In/SPDIF 播放/VP 声道/DSP）；`McpxApu` 未纳入 CRNS 存档；Galaxy A15 上的 `CAIRNX-AC97-Demo.xbe` 真机确认待完成。

### 第 21 阶段（之前）

- **第 21 阶段（`v0.10.0-dev`）——消除 XID 日志洪水、缓解 60 FPS 微卡顿、MCPX APU / AC'97 MMIO 基础**：v0.9.0-dev 的 Galaxy A15 日志（`CAIRNX-Input-Demo.xbe`）显示 `[SESSION] showing latest 399 log lines (978218 older lines trimmed)`，全部是 `[XID] CairnXidRead(0x00015800) -> none`，挤掉了所有 `[GPU3D]` 诊断，并用每次轮询的字符串格式化和 `SessionLogBuffer` 首行裁剪拖垮 CPU。现在 `KernelHle::throttleHotLog()` 只在前 3 次输出详细日志，之后仅累加整数计数（每次轮询 0 次 `std::string`/`snprintf` 分配）：每 4096 次折叠输出 `[XID] CairnXidRead summary: 4096 calls folded`，会话结束时输出尾部汇总（`RuntimeSession::finalize` → `flushHotLogSummaries()`）。主机探针（`CAIRNX-Input-Demo.xbe`，按 5,000 步一批共 2,000,000 步）：**XID 行 18,868 → 7（详细 3 + 汇总 4）**，日志排空 + SessionLogBuffer 追加 **7.6 ms → 0.0 ms**；`CairnXidRead` 10,000 次在 flush 前输出 5 行（含尾部共 6 行，≤10）。`CairnAudioSubmit`/`CairnAudioTone` 也在 3 次后折叠（每 60 次汇总）；客户机等待循环中调用的计时/等待钩子（`KeQueryPerformanceCounter`、`KeQueryInterruptTime`、`KeStallExecutionProcessor`、`KeDelayExecutionThread`、`NtWaitForSingleObjectEx`、`NtWaitForMultipleObjectsEx`）同样在 3 次后折叠（每 256 次汇总）。`CairnFramePresent`/`CairnFramePattern` 原本就是 #1/#2 后每 60 次记录。GPU IRQ/DPC 汇总与 `triangle.xbe` 82 行日志哈希 `0xCD92A07162DC2D04` 保持不变。
- **60 FPS 微卡顿**：`PlayerActivity` 改为按**绝对截止时间网格**推进帧节奏（消除每帧 `Thread.sleep` 超时造成的累计漂移）。当呈现本身已在显示管线阻塞（`presentNs * 2 >= frameIntervalNs`，例如 `eglSwapBuffers` 等待 vsync）时不再额外休眠并重新锚定网格；否则只休眠大部分时间，最后 ≤1.2 ms 自旋等待（`presenterPaced`、`spinGuardNs = 1_200_000`，落后超过 1 帧时重新锚定）。`tools/verify_pacing.py` 模型（600 帧，Android 风格 0.8–2.9 ms sleep 超时）：第 20 阶段仅 sleep → **65 帧双 vsync、最大屏幕间隔 33.33 ms**；第 21 阶段 → **0 次漏 vsync、稳定 16.667 ms**。`GlesPresenter.holdLastGpuFrame()` 在相同 GPU 完成帧以相同滤镜/比例已显示在屏幕上时立即返回，不做 `eglMakeCurrent`/GL 绘制/`eglSwapBuffers`，使交换次数减半（50% 保持时 60 → 30 次/秒）。`RuntimeSession::setStepYieldFlag()` 让渲染线程的绘制列表拉取可以每 64 个客户机步中断一次 5,000 步的 `step()` 调用（`android_jni.cpp` 传入 `&g_renderFrameWaiting`）。
- **面向 v1.0.0 的第 21 阶段功能——MCPX APU / AC'97（ACI）MMIO 基础（第一阶段）**：新的 `McpxApu` 设备（`include/cairn/mcpx_apu.hpp`、`src/mcpx_apu.cpp`）接入 `GuestMemory`（`attachApu`）与 `RuntimeSession::apu()`，每次启动重置。地址窗口与寄存器偏移已对照 xboxdevwiki *Memory*/*ACI* 和 xemu 参考实现（`hw/xbox/mcpx/apu/apu_regs.h`、`apu.c`、`aci.c`、`hw/audio/ac97.c`）核对：APU **0xFE800000–0xFE87FFFF**（0x80000；0x20000 字节主寄存器文件，VP 0x20000、GP 0x30000、EP 0x50000 子区域接受访问并读 0）——`NV_PAPU_ISTS` 0x1000（W1C）、`IEN` 0x1004、`FECTL` 0x1100（TRAPPED 置 `FETINTSTS`，由 ISTS & IEN 推导 GINTSTS）、`FENADDR` 0x115C、`FEDECMETH` 0x1300 / `FEDECPARAM` 0x1304、`FEMEMADDR` 0x1324 / `FEMEMDATA` 0x1334（notify 魔写写入客户机内存）、`SECTL` 0x2000、`XGSCNT` 0x200C（每个 60 Hz 虚拟消隐增加 25 APU 帧 = 800 样本）、语音基址 `VPVADDR` 0x202C、`VPSGEADDR` 0x2030、`VPSSLADDR` 0x2034、`GPSADDR` 0x2040、`GPFADDR` 0x2044、`EPSADDR` 0x2048、`EPFADDR` 0x204C、语音列表 0x2054–0x2074、`GPRST` 0xFFFC；ACI **0xFEC00000–0xFEC00FFF**——AC'97 混音器 NAM 0x000–0x0FF（16 位字寄存器；Sigmatel STAC9700 ID 0x8384/0x7600、Extended Audio ID 0x0809、48 kHz 0xBB80、powerdown ready 0x000F、VRA/VRM 速率门控、复位寄存器 0x00）和总线主控 NABM 0x100–0x17F（PCM In 0x100、PCM Out 0x110、Mic In 0x120、SPDIF Out 0x170；BDBAR/CIV/LVI/SR(DCH)/PICB/PIV/CR(RPBM, RR)、GLOB_CNT 0x2C、GLOB_STA 0x30——codec-ready 位 8 恒置、CAS 0x34）。尚无音频合成、VP 语音处理、GP/EP DSP 或 DMA 引擎；现有 `AudioBuffer` / `CairnAudioSubmit` / `CairnAudioTone` 钩子保持不变。
- **测试**：`cairn_tests` **6,761 项检查**（+204：CairnXidRead 10,000 次节流、音频/计时折叠、APU/AC'97 MMIO 读写/复位/codec-ready/FEMEMDATA/IRQ、会话接线、协作式步进让出）；位精确 `triangle.xbe` 80M FB FNV `0xCD72D7837A8E2902`、RAM FNV `0x5DB455078989F8B9`、日志 82 行 `0xCD92A07162DC2D04`；`hello.xbe` 20M `0xB31F5AC0E63223DB`；`tools/verify_pacing.py` 61/61、`tools/verify_ui_layout.py` 通过。如实说明的限制：CRNS 存档尚未包含 `McpxApu` 状态；60 FPS 微卡顿缓解尚待实机确认。

## 第 20 阶段新增内容（在第 19 阶段之上）

- **第 20 阶段（`v0.9.0-dev`）——完成帧同步（消除 60 FPS 闪烁）、Alpha 混合与输入演示**：v0.8.1-dev 在 Galaxy A15 上 GPU 回退为 0，但 60 FPS 时画面闪烁并时而全黑（`FPS 57.9 · 스텝 189550000` 截图为全黑）。根因：`nativeRenderGpuDrawList()` 返回的是步进线程自上次拉取以来记录的 PGRAPH 命令而不是一个完整的客户机帧——30 FPS 的拉取跨越整个 nxdk 帧（约 403 条命令）所以总是完整，而 60 FPS 的拉取（≈客户机帧周期）落在帧中间：只有 clear 的列表显示为黑屏，clear+三角形的列表缺少调试文字，只有文字的列表被画到另一个交替的 FBO 纹理（两次呈现之前）上。现在 `Nv2aPgraph` 将暂存列表设为私有，只在**帧边界**把它提升为完成帧：`PCRTC_START` 扫描输出翻转（`Nv2a2D` 先执行排队的推送缓冲再调用 `notifyFrameBoundary()`——nxdk pbkit / D3D 交换）、PGRAPH `FLIP_INCREMENT_WRITE` / `FLIP_STALL`、`CairnFramePresent`（`RuntimeSession::step`）、尚未见到翻转时的 `NV097_WAIT_FOR_IDLE`（单缓冲自制程序）或客户机停机（`CAIRNX-3D-Demo.xbe` 这类一次性演示）。`renderGpuDrawList()` 只序列化已就绪的帧，没有新帧时返回 0（“保持”）；溢出时丢弃暂存尾部直到下一个边界。`GlesPresenter.holdLastGpuFrame()` 在不旋转纹理的情况下重新呈现上一完整帧，因此 `PlayerActivity` 在 `drawBytes == 0`（以及暂时性 overflow/bufsize）时保持上一完整画面，而不是退回未光栅化的 CPU 帧缓冲。主机验证：`nxdk-sample-triangle.xbe` 3 亿步，以 115k 步/拉取（≈60 Hz）、57.5k（≈120 Hz）、40k、20k、5k 步/拉取及 4 种抖动节奏 → 呈现 1,475 帧，**1,475 帧完整、0 帧部分、0 帧全黑**；`CAIRNX-3D-Demo.xbe` 仍为 856 B。面向 v1.0.0 的第 20 阶段功能：NV097 的 `SET_BLEND_ENABLE`（0x0304）/ `SET_BLEND_FUNC_SFACTOR`（0x0344）/ `DFACTOR`（0x0348）与 11 个 GL 风格因子，在两种 CPU 光栅化器和 GLES 3.0 绘制列表渲染器中实现（CGD1 标志 bit 5 + 保留 u16 中的因子半字节，`glBlendFunc`，FBO alpha 保持不透明，常量颜色因子或组合器 alpha 非顶点 alpha 时以 `blend` -8 回退），以及自行生成的 `CAIRNX-Input-Demo.xbe`（`tools/make_input_demo_xbe.py`）：无限循环读取 `CairnXidRead`（按键、扳机、双摇杆），在渐变背景上通过 GPU 路径绘制 8 个 Alpha 混合的按键/扳机指示灯和 3×3 左右摇杆标记，每帧以 `PCRTC_START` 翻转完成。`cairn_tests` **6,557 项检查**（+251）通过。

### 第 19 阶段（之前）

- **第 19 阶段热修复（`v0.8.1-dev`）——消除 GPU 回退根因**：在主机上复现了 v0.8.0-dev 真机日志的 `[GPU3D] GPU drawlist fallback; using CPU rasteriser`（之后 CPU 11.4 FPS）。当一次渲染拉取跨越两个 nxdk `triangle.xbe` 帧（每帧约 410–646 条命令）时，2 × 646 = 1,292 条命令超过旧的 `kNv2aGpuDrawMaxCommands = 1024` 上限，`failGpuDrawList()` 会让 GPU 卸载在整个会话内失效。现在上限提升到 **4096**（可容纳两帧以上），Java direct `ByteBuffer` 从 256 KiB 起按帧所需增长（最大 3 MiB，最坏 2,605,108 B），`GlesPgraphRenderer` 的 VBO 保持 221 KiB（6,144 顶点 = 1,024 个四边形）并把长的同状态批拆成连续绘制。单条回退日志现在带原因（`overflow` / `bufsize` / `readback` / `combiner` / `texture` / `prim` / `off`），暂时性的 `overflow`/`bufsize` 只用 CPU 显示该帧并保持 GPU 卸载待命（致命 GL/组合器错误仍回退 CPU）。主机复现：旧代码在 `bpr=200`（每次拉取 1M 步）下于第 61 帧 / 61,000,000 步以 `cmds=1024 overflow` 返回 -1；修复后相同节奏与 5 种抖动节奏（150M 步，每次 5k–600k 步）0 次回退、290–318 个 GPU 帧，`CAIRNX-3D-Demo.xbe` 以 856 B（7 条命令 + 1 个纹理）走 GPU 路径。`cairn_tests` **6,557 项检查**（+114）通过。
- **修复上下颠倒（已确认根因）**：第 18 阶段 Galaxy A15 截图中整个 GPU 3D 画面是上下颠倒的。`GlesPgraphRenderer` 的顶点着色器把客户机 `y = 0`（顶部）映射到 NDC `+1`（= FBO 行 `HEIGHT-1`、纹理 `v = 1`），而 `GlesPresenter` 与 CPU 上传帧（行 0 = 客户机顶部）一样在屏幕顶部采样 `v = 0`。现在着色器把客户机 y 映射到 NDC `y / HEIGHT * 2 - 1`，客户机行 `y` 落在 FBO 行 `y`（= 纹理 `v = y / HEIGHT`），三角形裁剪也直接使用客户机裁剪行（用 `glScissor(clipX0, clipY0, w, h)` 取代 `HEIGHT - clipY1`）。剔除保持关闭，绕序变化不会丢三角形；纹理快照仍先上传行 0，因此客户机 `v = 0` 仍采样纹理 `v = 0`。现在 CPU 帧与 GPU FBO 帧采用相同的“左上为原点”布局。约定写在 `nv2a_pgraph.hpp` 的 `nv2aGpuVertexNdcY()` / `nv2aGpuScissorRect()`；`tools/verify_gpu_batch.py` 模拟 FBO 行顺序 + 呈现器 UV 采样，断言 nxdk `triangle.xbe` 风格 RGB 三角形与 `CAIRNX-3D-Demo.xbe` 风格纹理四边形左上仍是左上（若呈现器反转则会失败），静态检查 Java 着色器源码保留这些公式，并回放实际捕获的 `triangle.xbe` / `CAIRNX-3D-Demo.xbe` CGD1 帧。
- **30 / 60 FPS 上限（真正解锁）**：第 18 阶段 A15 日志在 **30 FPS** 上限下为 **8.31 ms/帧**。`视频 / 画质设置` 新增 `帧率上限：30 FPS（默认）` / `60 FPS（更耗电、发热增加）`（SharedPreferences `video_fps_cap`，按游戏档案字段 `fps=`）；渲染循环每帧计算帧间隔（`1e9 / 上限` ns），Auto 跳帧预算也遵循同一上限。默认仍为 30 FPS，用户不切换时行为不变。
- **GPU 3D 卸载第二阶段——单级纹理寄存器组合器**：`PgraphCombinerFastPath`（与第 16 阶段组合器缓存一同缓存）把组合器链分类为 `DiffusePassthrough`（原有）、`TextureReplace`（最终组合器 `D = T0`、`A = B = C = ZERO`，无阶段覆盖 T0）或 `TextureModulate`（最终 `A = T0, B = V0`，或一个通用阶段 `ab = T0 * V0 -> R0` + 最终 `D = R0`）。这些路径记录纹理快照并在 GPU 上以 `uTexMode` 1（顶点色 × 纹素）或 2（仅纹素）执行；CGD1 三角形**标志位 4** 表示 replace（v1 格式其余不变，旧帧继续 modulate）。多级链、C0/C1 因子、点积、mux、输出映射、replace 下覆盖 T0 的阶段，以及纹理阶段 0 为 NONE/关闭的组合器纹理绘制都保持 `None`，照旧回退到基准 CPU 光栅化器。`textureReplace` 是 `planGpuDrawBatches()` 中三角形批次状态的一部分，因此 modulate 与 replace 三角形不会合并。
- **测试与逐位一致**：`cairn_tests` 通过 **6,557 项检查**（+109：第 19 阶段组合器分类、modulate/replace CPU 基准像素、CGD1 标志字节、回退用例、`textureReplace` 批次分割、方向辅助函数）。关闭捕获的 `triangle.xbe` 80M 帧缓冲 FNV `0xCD72D7837A8E2902`、RAM FNV `0x5DB455078989F8B9`、82 行日志 `0xCD92A07162DC2D04`（块缓存 ON/OFF 一致）、`hello.xbe` 20M `0xB31F5AC0E63223DB`、卸载模式帧缓冲 FNV `0xC29A7452CEC88383` 均不变。`tools/verify_gpu_batch.py` 通过全部合成用例、方向检查以及捕获的 `triangle.xbe`（646 条命令 → 13 个批次）与 `CAIRNX-3D-Demo.xbe`（7 条命令 → 3 个批次）帧。`tools/verify_ui_layout.py` 通过（0 重叠）；4 种语言均加入新的 FPS 字符串。

### 第 18 阶段（上一阶段）


- **Galaxy A15 上 `FPS 3.5` 的根因（由实际绘制列表流量确认）**：`triangle.xbe` 主机捕获（80M 步、42 个 GPU 帧）显示命令为 **25,684 条 = CLEAR 25,291 + TRIANGLE 393**，即**每帧 193–646 条（平均 611.5 条）**，其中 99.5% 的 clear 是*子矩形*（`TRIANGLE DEMO / FRAMES: …` 的字形框；全屏 clear 只有 262 个）。第 17 阶段对每条命令单独发起 GL 调用——每个 CLEAR 约 7 次（`glEnable(SCISSOR_TEST)` + `glScissor` + `glColorMask` + `glClearColor`/`glClearDepthf` + `glClear`）→ **每帧约 4,800 次 GL 调用**，而在分块式 GPU（Mali-G57 MC2）上带裁剪的 `glClear` 无法使用 fast clear，会强制分块加载/存储并拆分渲染通道。模拟不是瓶颈：HUD 的步进速度与第 16 阶段相同（约 6.4 M/s），而 3.5 FPS 的帧时间（约 286 ms）正好对应每帧约 600 次子矩形 clear。
- **GPU 3D 执行批处理**（`src/nv2a_gpu_drawlist.cpp` 的 `planGpuDrawBatches()` 由 `GlesPgraphRenderer.java` 原样实现）：
  - **FullClear** —— 覆盖 640×480 整幅、且颜色为完整不透明色（RGB 三通道全部）或仅深度的 CLEAR，仍保持为**一次无裁剪的快速全屏 `glClear`**。
  - **ClearQuads** —— 把 `(clearFlags, channelMask, 颜色, 深度)` 相同的相邻 CLEAR 合并为**一次顶点缓冲绘制**：每个合并的 clear 用 6 个顶点（两个三角形 → 精确的像素矩形 `x0..x1` / `y0..y1`），颜色掩码、深度掩码、深度值与原 clear 完全一致（仅深度 clear 通过 `GL_ALWAYS` + `glDepthMask(true)` + `glColorMask(false,false,false,false)` 写深度），不带裁剪测试、不再逐 clear 修改状态。
  - **Triangles** —— 把渲染状态（裁剪矩形、深度测试/函数/掩码、颜色掩码、纹理索引与过滤）相同的相邻 TRIANGLE 合并为一次绘制，每个三角形 3 个顶点。
  - 批处理计划**从不改变命令顺序**，并跳过 no-op clear/三角形而不打断连续段 → 结果与按流顺序逐条执行完全相同。在捕获的 `triangle.xbe` 运行中，命令在 **42 帧里折叠为 548 个批次 = 每帧 13.0 次绘制调用（最多 15 次）**（对比每帧约 611 条命令）。一个 646 条命令的捕获帧变为全屏 clear 6 + 四边形批次 4（640 个矩形）+ 三角形批次 3 = **13 次绘制调用**。规划成本在主机上约每帧 1.3 µs。
- **渲染/模拟解耦**：`STEP_BATCH` 从 20,000 降到 5,000 步（原生锁持有约 3 ms → 约 0.8 ms）；当渲染线程在 `nativeRenderGpuDrawList()` 中等待时（`g_renderFrameWaiting`），`nativeStepSession()` 会礼让一次，使 30 fps 的绘制列表拉取不再排在整批模拟之后。`GlesPresenter.consumePgraphStatsSummary()` 报告每帧绘制调用数与命令数、GPU 侧 ms/帧，并**每 10 秒一行** `[GPU3D]` 日志写入 logcat 和 App 内运行日志（新增 JNI `nativeAppendLog`，共 **26 个 JNI 符号**；回退提示也写入其中）。
- **语义验证**：`cairn_tests` 通过 **6,083 项检查**（+503：同状态连续段、所有状态分割、全屏快速路径、部分通道掩码、仅深度 clear、clear/三角形顺序、no-op、40 字形 nxdk 风格文本运行，以及对照命令列表检查计划的验证器）。`tools/verify_gpu_batch.py` 用 numpy 模拟批处理执行与基准执行（逐命令带裁剪 clear），确认 7 个合成边界用例和真实捕获的 `triangle.xbe` CGD1 帧（646 条命令 → 13 个批次）的颜色与深度缓冲逐像素一致。
- **CPU 路径保持逐位一致**：捕获 OFF/仅捕获的 `triangle.xbe` 80M 步得到帧缓冲 FNV `0xCD72D7837A8E2902`、RAM FNV `0x5DB455078989F8B9`、82 行日志 `0xCD92A07162DC2D04`；`hello.xbe` 20M `0xB31F5AC0E63223DB`；块缓存 ON/OFF 一致。主机耗时第 17 vs 第 18 阶段（3 次中位数、交替测量、x86-64）：捕获 OFF 2,176.8 vs 2,175.4 ms，卸载 ON 1,641.7 vs 1,577.4 ms（原生运行时未变，批处理位于 GPU 渲染器侧，桌面主机无法计时）。

### 第 17 阶段（上一阶段）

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
| 自制演示 | `CAIRNX-Hello-Test`、`CAIRNX-ColorBar-Test`、`CAIRNX-NV2A-Demo`、`CAIRNX-VFS-Demo.xiso`、`CAIRNX-3D-Demo`、`CAIRNX-Audio-Demo`、`CAIRNX-Bench-Demo`、`CAIRNX-CRT-Demo`、`CAIRNX-SEH-TEB-Demo`、`CAIRNX-C-Homebrew-Demo`、`CAIRNX-Input-Demo`、`CAIRNX-AC97-Demo`（发布页上的 12 个自制资产，全部为合成测试镜像） |
| 第 18 阶段 GPU 3D 卸载（Galaxy A15） | 在真实 Mali-G57 MC2 上确认批处理生效：HUD `FPS 29.6 · 스텝 105990000 · 9.6M/s · 캐시 100%`；`[GPU3D] GLES3D 108 frames, 8.31 ms/frame, 9.0 drawCalls/frame, 416.5 cmds/frame (clear 44296 -> fullClear 454 + quadBatch 289 [43842 quads], tri 681 -> batch 227), 29.8 fps`。截图中整个 GPU 3D 画面**上下颠倒**（第 17 阶段遗留缺陷）→ 第 19 阶段修复（方向已在主机验证，待真机确认） |
| CI | GitHub Actions 的 `desktop-core`（9,011 项检查）与 `android-apk` 在 `main` 上均通过 |
| APK 检查 | zip 完整性、`arm64-v8a` + `armeabi-v7a` 原生库中的全部 **26 个 JNI 符号**、4 种语言区域（EN/KO/ZH/JA）、13 个启动图标 |

> 外部构建的 nxdk 二进制仅作为测试输入，**不会**在本仓库或发布页重新分发。

## 下载与安装

预编译的 debug APK 发布在 [Releases 页面](https://github.com/9070GRE/cairn-xbox/releases)。

**当前 Dev 发布（滚动）：** [`dev` — CAIRNX Dev Builds (Rolling)，最新构建 v0.11.0-dev](https://github.com/9070GRE/cairn-xbox/releases/tag/dev) — `CAIRNX-v0.11.0-dev-debug.apk`（第 22 阶段 · AC'97 PCM Out 总线主控 DMA → AudioBuffer、`CAIRNX-AC97-Demo.xbe`、MCPX APU/AC'97 寄存器基础、消除 XID 日志洪水、60 FPS 帧节奏与保持 fast path、协作式步进让出、完成帧同步、Alpha 混合、CAIRNX-Input-Demo、30/60 FPS 上限、`-O2`）。所有开发构建（v0.1.0-dev → v0.8.1-dev → …）都集中在这一个滚动 Dev 发布中；正式构建将另行集中到 Stable 渠道。

1. 在 Android 手机上打开发布页，下载 **`CAIRNX-v0.11.0-dev-debug.apk`** 和 **`CAIRNX-AC97-Demo.xbe`**。
2. 在通知栏或文件管理器中点击下载好的文件开始安装。
3. 如果 Android 阻止安装，请为所用的浏览器/文件管理器允许 **安装未知应用**，然后再次点击 APK。
4. 从旧版 CAIRNX 升级？先尝试覆盖安装。开发构建使用可能在 CI 之间变化的临时 debug 密钥签名，如果 Android 提示 **“应用未安装”**，请卸载旧 CAIRNX 后重新安装。
5. 打开 CAIRNX，点击 **＋ Add game file**，选择随附的测试 `.xbe` / `.xiso` 文件（或你有权使用的自己的文件——例如自己构建的 nxdk 示例），然后按 **▶ Run**。

> [!NOTE]
> 发布版本是 debug 签名的开发 APK（不是 Play Store 构建；`minSdk` 26，`targetSdk` 37）。不包含任何 Xbox 固件、BIOS 或游戏文件——请通过应用内文件选择器提供你有权使用的 `.xbe` / `.xiso` 文件。

## 目前已实现的功能（第 0–22 阶段）

- **游戏库与文件检查** — 类 PPSSPP 的深色游戏卡片、带持久 URI 权限的 SAF 文件选择器、`.xbe` / `.xiso` 元数据检查、最近文件、4 语言 UI。
- **XBE 加载器与 32 位 x86 解释器** — 64 MiB guest RAM、内核 thunk 修补、ModR/M + SIB、ALU/标志、字符串指令、x87 FPU 子集、SSE（MOVSS/UPS/APS、ADD/SUB/MUL/DIV、SQRT/RSQ/RCP、MIN/MAX、UCOMISS、CVT*、SHUFPS、UNPCK*、LDMXCSR/STMXCSR、fence）、x86 基本块解码缓存（4,096 槽位、自修改代码安全、ON/OFF 开关）与 `PerfStats`。
- **无 BIOS 的 xboxkrnl HLE** — 内存/池/连续内存分配（含 `0x80000000` 内核虚拟地址别名）、事件/互斥体/信号量、计时器、协作式 guest 线程（`PsCreateSystemThreadEx`、`NtWaitForSingleObject`、`PsTerminateSystemThread`）、用 guest ISR/DPC 返回跳板的 DPC/中断投递、文件 I/O + `.xiso` `D:` / 内存 `T:` / `U:` VFS 与主机持久化存档（`HostSaveStore`）、CRNS v2/v3 存档状态、约 100 个真实 xboxkrnl 导出。
- **显示与输入** — 带 **30 / 60 FPS 上限**设置的渲染循环；针对 640×480 帧的 **OpenGL ES 3.0 GPU 呈现器**（纹理上传、缩放、4:3/16:9、Nearest/Bilinear/Sharpen、帧插值由 GLSL ES 3.00 着色器完成）与 **第 17/18/19 阶段 GPU 3D 绘制列表渲染器**（批处理后的 clear — 全屏 `glClear` + 合并的四边形绘制 — 以及批处理后的漫反射/纹理 0 三角形（含单级纹理 modulate/replace 寄存器组合器）渲染到左上原点的离屏 FBO）及自动软件 `SurfaceView`/`Canvas` 回退；三层控制器栈（虚拟触屏、物理 USB/蓝牙手柄、共享原生后端）、带运行日志（含每 10 秒一行 `[GPU3D]` 批次摘要）的快捷菜单、视频/音频/画质设置（0.5x 240p ~ 2.25x 1080p、16:9、跳帧/插帧、FPS 上限 30/60、Nearest/Bilinear/Sharpen）。
- **NV2A 图形** — 2D MMIO 帧缓冲（`PCRTC_START`）、PFIFO DMA 推送器（PRAMIN/RAMHT/DMA 上下文，jump/call/return）、PGRAPH 寄存器窗口 + `FIRE_INTERRUPT` 陷阱、NV2A 顶点程序（VP）解释器、NV097 变换/常量/数组绘制方法、**寄存器组合器基础**、带 Z 缓冲、纹理 0、剔除/背面剔除和 guest 表面回写的 640×480 软件光栅化器。
- **音频** — 48 kHz 立体声 16 位环形缓冲、`CairnAudioSubmit`/`CairnAudioTone` HLE 钩子、Android `AudioTrack` 流，第 21 阶段的 **MCPX APU / AC'97（ACI）MMIO 寄存器基础**与第 22 阶段的 **AC'97 PCM Out 总线主控 DMA 引擎**（`McpxApu::pumpPcmOut`：遍历 32 项 BDL、读取真实客户机 RAM 16 位立体声 PCM、IOC/BUP、CIV/LVI/PIV/PICB/SR、NAM 静音 × 音量增益、48 kHz 重采样 → `AudioBuffer`；每个 60 Hz 虚拟消隐泵入 800 帧，真机上由 `nativeReadAudio` → `pumpAc97Audio` 实时定速）。PCM In / Mic In / SPDIF Out 仍仅寄存器，MCPX APU 的 VP 声道／GP-EP DSP 仍未模拟。
- **Android 应用** — `CAIRNX` 名称、启动图标、4 种语言、26 个 JNI 符号、持久存档与按游戏配置档案；Android 原生库以 `-O2` 构建。

## 从源码构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
./build/cairn_tests          # 9,011 项检查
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
- 没有 ARM64 JIT——`BasicBlockCache` 是解释器之上的预解码块缓存。GLES 3.0 加速呈现以及（第 17–19 阶段）在离屏 640×480 FBO 中执行 NV2A PGRAPH `CLEAR_SURFACE` 矩形、漫反射/旧版纹理 0 三角形以及单级纹理 modulate/replace 寄存器组合器；CPU 光栅化器仍是基准路径和回退（其他寄存器组合器链、线/点、超过 512 px 或不支持的纹理、客户机帧缓冲回读）。GPU 卸载接管一帧时 RAM 中的客户机帧缓冲不会更新，不写客户机 zeta 内存，没有硬件裁剪，GPU 状态不包含在 CRNS 存档中。
- 音频：AC'97 PCM Out 总线主控 DMA 路径（BDL → 客户机 RAM PCM → `AudioBuffer`）已真实工作，但 PCM In、SPDIF 播放、MCPX APU VP 声道／GP-EP DSP 和 DirectSound 尚未模拟，`McpxApu` 尚未纳入 CRNS 存档，虚拟消隐泵按客户机步数运行（真机上由 Android 音频线程的 `nativeReadAudio` 泵实时为 DMA 定速）。也没有 FATX 硬盘栈。
- 第 16–18 阶段的主机基准数字是 **x86-64 桌面上运行 `triangle.xbe` 的测量值**，不是手机测量值。第 18 阶段的批处理已在 Galaxy A15 上确认：HUD `FPS 29.6`、`每帧 9.0 次绘制调用`、30 FPS 上限下 `8.31 ms/帧`（只要 GPU 帧时间低于 16.7 ms，60 FPS 上限设置现在就能以两倍频率呈现）。第 19 阶段的上下颠倒修复、30/60 FPS 上限和单级纹理组合器 GPU 路径只经过主机验证（`cairn_tests` 6,557 项检查、合成与捕获帧的 `verify_gpu_batch.py` 方向检查）和 CI 编译，**Galaxy A15 真机确认仍待进行**（确认 `triangle.xbe` 与 `CAIRNX-3D-Demo.xbe` 方向正确，以及 `[GPU3D]` 日志中的绘制调用数符合预期）。

## 法律声明

CAIRNX 不包含任何 Xbox 固件、BIOS、游戏镜像、资源或专有 SDK 文件。用于验证的 nxdk 示例二进制是第三方开源构建，未在此重新分发。请仅使用你有权使用的软件。本项目为独立项目，与 Microsoft 无关联；Xbox 是 Microsoft 的商标。

项目源码、架构说明和路线图：https://github.com/9070GRE/cairn-xbox
