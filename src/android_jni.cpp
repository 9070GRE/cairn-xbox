#include <jni.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include "cairn/audio.hpp"
#include "cairn/display.hpp"
#include "cairn/input.hpp"
#include "cairn/inspect.hpp"
#include "cairn/reader.hpp"
#include "cairn/runtime.hpp"
#include "cairn/savestate.hpp"
#include "cairn/session_log.hpp"
#include "cairn/video_settings.hpp"
#include "cairn/vfs.hpp"

#ifndef CAIRN_VERSION
#define CAIRN_VERSION "0.1.0-dev"
#endif

namespace {

std::string jstringToStd(JNIEnv* env, jstring value) {
    if (value == nullptr) {
        return {};
    }
    const char* chars = env->GetStringUTFChars(value, nullptr);
    if (chars == nullptr) {
        return {};
    }
    std::string out(chars);
    env->ReleaseStringUTFChars(value, chars);
    return out;
}

// RAII wrapper around a caller-owned Java int[]: validates the length before
// pinning the elements and always releases them, even if a C++ exception is
// thrown while drawing (std::bad_alloc on a low-memory phone, etc.).
class IntArrayElements {
public:
    IntArrayElements(JNIEnv* env, jintArray array, jsize minimumLength)
        : env_(env), array_(array) {
        if (env_ == nullptr || array_ == nullptr) {
            return;
        }
        const jsize length = env_->GetArrayLength(array_);
        if (length < minimumLength) {
            return;
        }
        elements_ = env_->GetIntArrayElements(array_, nullptr);
    }

    ~IntArrayElements() {
        if (env_ != nullptr && array_ != nullptr && elements_ != nullptr) {
            env_->ReleaseIntArrayElements(array_, elements_, 0);
        }
    }

    IntArrayElements(const IntArrayElements&) = delete;
    IntArrayElements& operator=(const IntArrayElements&) = delete;

    jint* data() const noexcept { return elements_; }
    bool valid() const noexcept { return elements_ != nullptr; }

private:
    JNIEnv* env_ = nullptr;
    jintArray array_ = nullptr;
    jint* elements_ = nullptr;
};

// RAII wrapper around a caller-owned Java short[] (used by nativeReadAudio).
// Validates the length before pinning the elements and always releases them
// (copying back the PCM written by C++), even if an exception is thrown.
class ShortArrayElements {
public:
    ShortArrayElements(JNIEnv* env, jshortArray array, jsize minimumLength)
        : env_(env), array_(array) {
        if (env_ == nullptr || array_ == nullptr) {
            return;
        }
        const jsize length = env_->GetArrayLength(array_);
        if (length < minimumLength) {
            return;
        }
        elements_ = env_->GetShortArrayElements(array_, nullptr);
    }

    ~ShortArrayElements() {
        if (env_ != nullptr && array_ != nullptr && elements_ != nullptr) {
            env_->ReleaseShortArrayElements(array_, elements_, 0);
        }
    }

    ShortArrayElements(const ShortArrayElements&) = delete;
    ShortArrayElements& operator=(const ShortArrayElements&) = delete;

    jshort* data() const noexcept { return elements_; }
    bool valid() const noexcept { return elements_ != nullptr; }

private:
    JNIEnv* env_ = nullptr;
    jshortArray array_ = nullptr;
    jshort* elements_ = nullptr;
};

std::string describeException(const std::exception& error) {
    const char* what = error.what();
    return (what != nullptr && what[0] != '\0') ? std::string(what)
                                                 : std::string("std::exception");
}

// Shared controller state fed by VirtualControllerView and physical pads.
cairn::InputState g_inputState;

// Reused 640x480 status framebuffer. Painting is serialized because the JNI
// entry point may be called from any Java thread.
std::mutex g_framebufferMutex;
cairn::Framebuffer g_statusFramebuffer;

// Live progress for the currently executing run / session.
cairn::RunProgress g_runProgress;

// Last finished run metadata, shown on the status frame after execution ends.
std::mutex g_runMetaMutex;
std::string g_lastTitle;
std::string g_lastExitReason;
std::uint32_t g_lastKernelCalls = 0;

// Phase-10 persistent save root (set by PlayerActivity to getFilesDir()/saves).
// Independent from the session lifetime: nativeStartSessionFd picks it up, so
// the host T:/U: files are loaded into the fresh VFS before the guest starts
// stepping. g_saveStore is declared before g_session (and its VFS) so the raw
// VfsSaveHook pointer stays valid until the last session is destroyed.
std::mutex g_saveConfigMutex;
std::string g_saveRootPath;
cairn::HostSaveStore g_saveStore;
bool g_sessionSaveApplied = false;
std::string g_sessionDisplayName;

// Sanitized file-name fallback key (uppercase A-Z 0-9 _ -, max 32 chars, no
// extension) used when an image has no Title ID.
std::string sanitizeProfileKey(const std::string& displayName) {
    std::string base = displayName;
    const std::size_t slash = base.find_last_of("/\\");
    if (slash != std::string::npos) {
        base = base.substr(slash + 1);
    }
    const std::size_t dot = base.find_last_of('.');
    if (dot != std::string::npos && dot > 0) {
        base = base.substr(0, dot);
    }
    std::string out;
    for (const char raw : base) {
        char c = raw;
        if (c >= 'a' && c <= 'z') {
            c = static_cast<char>(c - 'a' + 'A');
        }
        const bool ok = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || c == '_' || c == '-';
        out.push_back(ok ? c : '_');
        if (out.size() >= 32U) {
            break;
        }
    }
    if (out.empty()) {
        out = "GAME";
    }
    return out;
}

// Phase-4 live session state. Lock order (never inverted):
//   g_sessionMutex -> g_framebufferMutex -> g_runMetaMutex
std::mutex g_sessionMutex;
std::unique_ptr<cairn::RuntimeSession> g_session;
// Phase 15: bounded to the newest cairn::SessionLogBuffer::kMaxLines (400)
// lines — older lines are trimmed from the front as new ones arrive.
cairn::SessionLogBuffer g_sessionLogText;

// Guest-driven output framebuffer (kept separate from the diagnostic status
// framebuffer). presentGuestBuffer() fills it from the XID/frame HLE hooks.
cairn::Framebuffer g_guestFramebuffer;

// Active video/quality settings applied from the Android settings dialog.
cairn::VideoSettings g_videoSettings;

// Phase-8 audio ring buffer shared between the guest audio HLE hooks
// (CairnAudioSubmit / CairnAudioTone, producer) and the Android AudioTrack
// thread (consumer, nativeReadAudio). Fixed 48 kHz stereo signed 16-bit PCM,
// 1 second capacity; AudioBuffer is internally synchronized so the guest step
// thread, render thread and Android audio thread can all touch it safely.
cairn::AudioBuffer g_audioBuffer;

// Phase-9 performance snapshot + x86 block cache preference. The stepping
// thread publishes the latest PerfStats into these atomics after every
// nativeStepSession() batch so the render thread's HUD poll can read them via
// nativeGetPerfStats() without blocking on the session lock (lock-free, no
// Java allocations). g_blockCacheEnabled is the quick-menu x86 block cache
// switch (persisted by PlayerActivity in SharedPreferences) and is applied to
// every session when it starts.
std::atomic<jlong> g_perfStepsPerSec{0};
std::atomic<jlong> g_perfCacheHits{0};
std::atomic<jlong> g_perfCacheMisses{0};
std::atomic<jlong> g_perfHitRatePermille{0};
std::atomic<jlong> g_perfInvalidations{0};
std::atomic<jlong> g_perfAudioUnderruns{0};
std::atomic<bool> g_blockCacheEnabled{true};
// Phase 17: remembered GLES 3.0 GPU 3D drawlist offload request. Applied to
// every new session so a session created while the GPU presenter is active
// keeps the offload, and cleared when the GPU path fails or is disabled.
std::atomic<bool> g_gpuDrawOffloadRequested{false};
// Phase 18: true while the cairn-render thread is inside
// nativeRenderGpuDrawList(). The stepping thread yields its session lock
// (see nativeStepSession) instead of queueing the 30 fps drawlist pull behind
// another whole emulation batch.
std::atomic<bool> g_renderFrameWaiting{false};

void clearPerfSnapshot() {
    g_perfStepsPerSec.store(0);
    g_perfCacheHits.store(0);
    g_perfCacheMisses.store(0);
    g_perfHitRatePermille.store(0);
    g_perfInvalidations.store(0);
    g_perfAudioUnderruns.store(0);
}

// Must be called with g_sessionMutex held (g_session->perfStats() takes the
// session's own step mutex last, matching the nativeStepSession lock order).
void publishPerfStatsLocked() {
    if (!g_session) {
        clearPerfSnapshot();
        return;
    }
    const cairn::PerfStats stats = g_session->perfStats();
    g_perfStepsPerSec.store(static_cast<jlong>(stats.stepsPerSecond));
    g_perfCacheHits.store(static_cast<jlong>(stats.cacheHits));
    g_perfCacheMisses.store(static_cast<jlong>(stats.cacheMisses));
    g_perfHitRatePermille.store(static_cast<jlong>(stats.hitRatePermille()));
    g_perfInvalidations.store(static_cast<jlong>(stats.cacheInvalidations));
    g_perfAudioUnderruns.store(static_cast<jlong>(stats.audioUnderruns));
}

void appendNewSessionLogsLocked() {
    if (!g_session) {
        return;
    }
    for (const std::string& line : g_session->drainNewLogs()) {
        g_sessionLogText += line;
        g_sessionLogText += '\n';
    }
}

void storeSessionProgressLocked(bool running) {
    const cairn::RunProgress& p = g_session->progress();
    g_runProgress.running.store(running);
    g_runProgress.steps.store(p.steps.load());
    g_runProgress.eip.store(p.eip.load());
    g_runProgress.eax.store(p.eax.load());
}

void appendSessionLogLine(const std::string& line) {
    std::lock_guard<std::mutex> lock(g_sessionMutex);
    g_sessionLogText += line;
    g_sessionLogText += '\n';
}

}  // namespace

extern "C" JNIEXPORT jstring JNICALL
Java_org_cairn_xbox_NativeBridge_nativeStatus(JNIEnv* env, jclass /* clazz */) {
    try {
        const std::string status =
            "Cairn native core " CAIRN_VERSION
            " loaded; phase 11 x86/x87 CPU expansion (REP/REPE/REPNE CMPS/SCAS, IDIV/DIV, SETcc/CMOVcc, BSF/BSR, BT/BTS/BTR/BTC, SHLD/SHRD, LOOP/JECXZ, XCHG, minimal x87 FPU stack), xboxkrnl runtime expansion (13 new ordinals: MmGetPhysicalAddress, MmQueryAllocationSize, MmIsAddressValid, NtQueryVirtualMemory, KeGetCurrentIrql, KfRaiseIrql, KfLowerIrql, KeQueryInterruptTime, KeStallExecutionProcessor, RtlCompareMemory, RtlEqualString, RtlInitUnicodeString, RtlUnicodeStringToAnsiString, plus the XboxHardwareInfo data export 322), CRNS v2 save states (adds x87 FPU state and HLE IRQL), phase 10 persistent saves (HostSaveStore: atomic root/<TitleID>/T|U directory backend, 16 MiB cap, path-escape rejection), save states (CRNS: sparse 4 KiB guest RAM pages with PackBits RLE, CPU registers + x87, NV2A 2D registers, HLE heap/handles, CRC-32, Title ID check), game profiles (Title ID / file name key), phase 9 x86 basic-block decode cache (BasicBlockCache, SMC-safe page invalidation, hit/miss/invalidation stats), PerfStats profiler, device-RAM auto profile, phase 8 audio output pipeline (48 kHz stereo 16-bit AudioBuffer, CairnAudioSubmit/CairnAudioTone HLE hooks), phase 7 NV2A PGRAPH pushbuffer decoder, NV097 3D state, software 3D rasteriser, live session, D:/T:/U: VFS, XID input, guest framebuffer, and video settings ready.";
        return env->NewStringUTF(status.c_str());
    } catch (...) {
        return env->NewStringUTF("Cairn native core " CAIRN_VERSION " loaded");
    }
}

// Inspects an open file descriptor (owned by Java's ParcelFileDescriptor).
// FdReader duplicates the descriptor and reads only with pread(), so the
// native side never closes the caller's fd and never relies on its file offset.
extern "C" JNIEXPORT jstring JNICALL
Java_org_cairn_xbox_NativeBridge_nativeInspectFd(JNIEnv* env,
                                                 jclass /* clazz */,
                                                 jint fd,
                                                 jlong fileSize,
                                                 jstring displayName) {
    try {
        const std::string name = jstringToStd(env, displayName);
        const std::uint64_t fallbackSize =
            fileSize > 0 ? static_cast<std::uint64_t>(fileSize) : 0ULL;

        cairn::FdReader reader(static_cast<int>(fd), fallbackSize);
        cairn::InspectionResult result;
        if (!reader.isOpen()) {
            result.ok = false;
            result.format = cairn::GameFormat::Error;
            result.displayName = name;
            result.status = "Cannot read file";
            result.error = "Failed to duplicate or stat the file descriptor";
        } else {
            result = cairn::inspectGameFile(reader, name);
        }

        const std::string json = cairn::toJson(result);
        return env->NewStringUTF(json.c_str());
    } catch (...) {
        return env->NewStringUTF("{\"ok\":false,\"format\":\"ERR\",\"error\":\"native inspect failed\"}");
    }
}

// Loads and runs an .xbe or .xiso/.iso game file from an open descriptor with
// the phase-2 x86 interpreter and minimal HLE kernel, returning a JSON run
// result including logs, exit reason, steps, EIP/EAX, and any error message.
// While running, g_runProgress is updated for the SurfaceView render loop.
extern "C" JNIEXPORT jstring JNICALL
Java_org_cairn_xbox_NativeBridge_nativeRunFd(JNIEnv* env,
                                             jclass /* clazz */,
                                             jint fd,
                                             jlong fileSize,
                                             jstring displayName,
                                             jint maxSteps) {
    try {
        const std::string name = jstringToStd(env, displayName);
        const std::uint64_t fallbackSize =
            fileSize > 0 ? static_cast<std::uint64_t>(fileSize) : 0ULL;

        {
            std::lock_guard<std::mutex> lock(g_runMetaMutex);
            g_lastTitle = name;
            g_lastExitReason.clear();
            g_lastKernelCalls = 0;
        }

        cairn::FdReader reader(static_cast<int>(fd), fallbackSize);
        cairn::RunResult result;
        if (!reader.isOpen()) {
            result.ok = false;
            result.loaded = false;
            result.halted = false;
            result.format = "ERR";
            result.displayName = name;
            result.exitReason = "load_error";
            result.error = "Failed to duplicate or stat the file descriptor";
        } else {
            const std::uint64_t stepBudget =
                maxSteps > 0 ? static_cast<std::uint64_t>(maxSteps) : 0ULL;
            result = cairn::runFromReader(reader, name, stepBudget, &g_runProgress);
        }

        {
            std::lock_guard<std::mutex> lock(g_runMetaMutex);
            g_lastTitle = result.title.empty() ? name : result.title;
            g_lastExitReason = result.exitReason;
            g_lastKernelCalls = result.kernelCalls;
        }

        const std::string json = cairn::toJson(result);
        return env->NewStringUTF(json.c_str());
    } catch (...) {
        return env->NewStringUTF("{\"ok\":false,\"exitReason\":\"error\",\"error\":\"native run failed\"}");
    }
}

// Updates the common Xbox gamepad state. Called by the virtual touch pad and
// by the physical USB/Bluetooth pad mapper in PlayerActivity.
extern "C" JNIEXPORT void JNICALL
Java_org_cairn_xbox_NativeBridge_nativeSetGamepadState(JNIEnv* /* env */,
                                                       jclass /* clazz */,
                                                       jint buttons,
                                                       jint lt,
                                                       jint rt,
                                                       jint lx,
                                                       jint ly,
                                                       jint rx,
                                                       jint ry) {
    try {
        cairn::XboxGamepadState state;
        state.buttons = static_cast<std::uint32_t>(buttons) & cairn::kXboxButtonAll;
        state.lt = static_cast<std::int32_t>(lt);
        state.rt = static_cast<std::int32_t>(rt);
        state.lx = static_cast<std::int32_t>(lx);
        state.ly = static_cast<std::int32_t>(ly);
        state.rx = static_cast<std::int32_t>(rx);
        state.ry = static_cast<std::int32_t>(ry);
        g_inputState.setState(state);
    } catch (...) {
    }
}

extern "C" JNIEXPORT void JNICALL
Java_org_cairn_xbox_NativeBridge_nativeResetInput(JNIEnv* /* env */,
                                                  jclass /* clazz */) {
    try {
        g_inputState.reset();
    } catch (...) {
    }
}

extern "C" JNIEXPORT jstring JNICALL
Java_org_cairn_xbox_NativeBridge_nativeGetGamepadSummary(JNIEnv* env,
                                                         jclass /* clazz */) {
    try {
        const std::string summary = g_inputState.summary();
        return env->NewStringUTF(summary.c_str());
    } catch (...) {
        return env->NewStringUTF("none");
    }
}

// Renders the 640x480 phase-3 status frame (engine state + controller
// schematic) into a caller-owned ARGB int array. The caller reuses one array
// and one Bitmap so the render loop performs no per-frame allocations here.
extern "C" JNIEXPORT void JNICALL
Java_org_cairn_xbox_NativeBridge_nativeRenderTestFrame(JNIEnv* env,
                                                       jclass /* clazz */,
                                                       jintArray outArgb,
                                                       jint width,
                                                       jint height,
                                                       jint frameIndex,
                                                       jboolean running,
                                                       jint steps,
                                                       jint eip,
                                                       jint eax) {
    try {
        if (outArgb == nullptr || width <= 0 || height <= 0 || width > 4096 || height > 4096) {
            return;
        }
        const long long needed = static_cast<long long>(width) * static_cast<long long>(height);
        if (needed <= 0) {
            return;
        }
        IntArrayElements elements(env, outArgb, static_cast<jsize>(needed));
        if (!elements.valid()) {
            return;
        }

        cairn::StatusFrameInfo info;
        info.running = running != JNI_FALSE;
        info.steps = steps > 0 ? static_cast<std::uint64_t>(static_cast<std::uint32_t>(steps)) : 0ULL;
        info.eip = static_cast<std::uint32_t>(eip);
        info.eax = static_cast<std::uint32_t>(eax);
        info.frameIndex = frameIndex >= 0 ? static_cast<std::uint64_t>(frameIndex) : 0ULL;
        {
            std::lock_guard<std::mutex> lock(g_runMetaMutex);
            info.title = g_lastTitle;
            info.exitReason = g_lastExitReason;
            info.kernelCalls = g_lastKernelCalls;
        }

        {
            std::lock_guard<std::mutex> lock(g_framebufferMutex);
            cairn::renderStatusFrame(g_statusFramebuffer, info, g_inputState.getState());
            g_statusFramebuffer.copyScaledTo(reinterpret_cast<std::uint32_t*>(elements.data()),
                                             static_cast<int>(width), static_cast<int>(height));
        }
    } catch (const std::exception&) {
        // Never let a C++ exception cross the JNI boundary.
    } catch (...) {
    }
}

// Copies {running ? 1 : 0, steps, eip, eax} into a preallocated long[4].
extern "C" JNIEXPORT void JNICALL
Java_org_cairn_xbox_NativeBridge_nativeGetRunProgress(JNIEnv* env,
                                                      jclass /* clazz */,
                                                      jlongArray out) {
    try {
        if (out == nullptr || env->GetArrayLength(out) < 4) {
            return;
        }
        jlong values[4] = {};
        values[0] = g_runProgress.running.load() ? 1 : 0;
        values[1] = static_cast<jlong>(g_runProgress.steps.load());
        values[2] = static_cast<jlong>(g_runProgress.eip.load());
        values[3] = static_cast<jlong>(g_runProgress.eax.load());
        env->SetLongArrayRegion(out, 0, 4, values);
    } catch (...) {
    }
}

// --- Phase 4: live RuntimeSession, XID input HLE, guest framebuffer, video ---

// Loads an .xbe or .xiso/.iso game file into a live RuntimeSession. The file
// descriptor is only read during this call (sections are copied into guest
// RAM), so Java may close it as soon as start returns. Returns true if the
// image loaded and the session is running.
extern "C" JNIEXPORT jboolean JNICALL
Java_org_cairn_xbox_NativeBridge_nativeStartSessionFd(JNIEnv* env,
                                                      jclass /* clazz */,
                                                      jint fd,
                                                      jlong fileSize,
                                                      jstring displayName) {
    try {
        const std::string name = jstringToStd(env, displayName);
        const std::uint64_t fallbackSize =
            fileSize > 0 ? static_cast<std::uint64_t>(fileSize) : 0ULL;
        // The session takes ownership of the FdReader so guest D:\ file I/O
        // can keep reading the mounted .xiso after this call returns (Java
        // closes the ParcelFileDescriptor right away).
        auto reader = std::make_unique<cairn::FdReader>(static_cast<int>(fd), fallbackSize);

        std::lock_guard<std::mutex> sessionLock(g_sessionMutex);
        if (g_session && g_session->isRunning()) {
            g_session->stop();
            appendNewSessionLogsLocked();
        }
        g_session.reset();
        g_sessionLogText.clear();
        {
            std::lock_guard<std::mutex> fbLock(g_framebufferMutex);
            g_guestFramebuffer.setGuestActive(false);
            g_guestFramebuffer.setFrameInterpolation(g_videoSettings.frameInterp);
            g_guestFramebuffer.clear(0xFF000000u);
        }
        {
            std::lock_guard<std::mutex> metaLock(g_runMetaMutex);
            g_lastTitle = name;
            g_lastExitReason.clear();
            g_lastKernelCalls = 0;
        }
        g_runProgress.running.store(false);
        g_runProgress.steps.store(0);
        g_runProgress.eip.store(0);
        g_runProgress.eax.store(0);

        if (!reader->isOpen()) {
            g_sessionLogText = "[SESSION] load_error: failed to duplicate or stat the file descriptor\n";
            std::lock_guard<std::mutex> metaLock(g_runMetaMutex);
            g_lastExitReason = "load_error";
            return JNI_FALSE;
        }

        auto session = std::make_unique<cairn::RuntimeSession>();
        session->attachInput(&g_inputState);
        session->attachFramebuffer(&g_guestFramebuffer);
        // Phase 8: fresh audio ring for every session (mute/volume prefs kept).
        g_audioBuffer.reset();
        session->attachAudio(&g_audioBuffer);
        // Phase 9: apply the persisted x86 block cache preference (default ON).
        session->setBlockCacheEnabled(g_blockCacheEnabled.load());
        clearPerfSnapshot();
        std::string error;
        if (!session->startOwned(std::move(reader), name, &error)) {
            g_sessionLogText = "[SESSION] load_error: " +
                               (error.empty() ? std::string("failed to load image") : error) + "\n";
            std::lock_guard<std::mutex> metaLock(g_runMetaMutex);
            g_lastTitle = name;
            g_lastExitReason = session->result().exitReason.empty()
                                   ? std::string("load_error")
                                   : session->result().exitReason;
            g_lastKernelCalls = 0;
            return JNI_FALSE;
        }

        {
            std::lock_guard<std::mutex> metaLock(g_runMetaMutex);
            g_lastTitle = session->result().title.empty() ? name : session->result().title;
            g_lastExitReason.clear();
            g_lastKernelCalls = 0;
        }
        // Phase 10: persistent T:/U: saves. When a save root was configured
        // (nativeSetSaveRoot), load the host save directory for this Title ID
        // into the fresh VFS and attach the store as the VFS save hook before
        // the guest starts stepping.
        g_sessionDisplayName = name;
        g_sessionSaveApplied = false;
        {
            std::string rootPath;
            {
                std::lock_guard<std::mutex> cfgLock(g_saveConfigMutex);
                rootPath = g_saveRootPath;
            }
            if (!rootPath.empty()) {
                std::string key = session->result().titleId;
                if (key.empty()) {
                    key = sanitizeProfileKey(name);
                }
                if (g_saveStore.setSaveRoot(rootPath, key)) {
                    std::string loadError;
                    const std::size_t loaded = g_saveStore.loadInto(session->vfs(), &loadError);
                    session->vfs().setSaveHook(&g_saveStore);
                    g_sessionSaveApplied = true;
                    g_sessionLogText += "[SAVE] host saves root=" + g_saveStore.rootPath() +
                                        " key=" + g_saveStore.titleId() +
                                        " loaded=" + std::to_string(loaded) + "\n";
                    if (!loadError.empty()) {
                        g_sessionLogText += "[SAVE] some host saves were skipped: " + loadError + "\n";
                    }
                } else {
                    g_sessionLogText += "[SAVE] save root rejected: " + g_saveStore.lastError() + "\n";
                }
            }
        }
        // Phase 17: apply the remembered GPU drawlist offload request before
        // the stepping thread starts using the session.
        session->setGpuDrawOffload(g_gpuDrawOffloadRequested.load(std::memory_order_relaxed));
        // Phase 21: let the render thread's drawlist pull interrupt a long
        // nativeStepSession() batch within 64 guest steps instead of waiting
        // for the whole 5,000-step batch to finish (lock-hold jitter).
        session->setStepYieldFlag(&g_renderFrameWaiting);
        g_runProgress.running.store(true);
        g_runProgress.steps.store(0);
        g_runProgress.eip.store(session->progress().eip.load());
        g_runProgress.eax.store(0);
        g_session = std::move(session);
        clearPerfSnapshot();
        return JNI_TRUE;
    } catch (const std::exception& ex) {
        g_runProgress.running.store(false);
        try {
            appendSessionLogLine("[SESSION] runtime error: " + describeException(ex));
        } catch (...) {
        }
        return JNI_FALSE;
    } catch (...) {
        g_runProgress.running.store(false);
        try {
            appendSessionLogLine("[SESSION] runtime error: unknown exception");
        } catch (...) {
        }
        return JNI_FALSE;
    }
}

// Advances the live session by up to maxSteps guest steps. Returns true while
// the session is still running. outProgress (length >= 4) receives
// {running ? 1 : 0, steps, eip, eax}; a length >= 5 also receives kernelCalls.
extern "C" JNIEXPORT jboolean JNICALL
Java_org_cairn_xbox_NativeBridge_nativeStepSession(JNIEnv* env,
                                                   jclass /* clazz */,
                                                   jint maxSteps,
                                                   jlongArray outProgress) {
    try {
        // Phase 18: when the render thread is waiting for this frame's drawlist
        // (or any other frame pull), step aside for one call instead of
        // blocking it behind a whole emulation batch. Progress is unchanged.
        if (g_renderFrameWaiting.load(std::memory_order_acquire)) {
            const bool running = g_runProgress.running.load();
            if (outProgress != nullptr) {
                const jsize length = env->GetArrayLength(outProgress);
                if (length >= 4) {
                    jlong values[5] = {
                        running ? 1 : 0,
                        static_cast<jlong>(g_runProgress.steps.load()),
                        static_cast<jlong>(g_runProgress.eip.load()),
                        static_cast<jlong>(g_runProgress.eax.load()),
                        0,
                    };
                    env->SetLongArrayRegion(outProgress, 0, length >= 5 ? 5 : 4, values);
                }
            }
            std::this_thread::yield();
            return running ? JNI_TRUE : JNI_FALSE;
        }
        bool running = false;
        std::uint64_t steps = 0;
        std::uint64_t kernelCalls = 0;
        std::uint32_t eip = 0;
        std::uint32_t eax = 0;
        {
            std::lock_guard<std::mutex> sessionLock(g_sessionMutex);
            if (g_session) {
                const bool wasRunning = g_session->isRunning();
                {
                    std::lock_guard<std::mutex> fbLock(g_framebufferMutex);
                    running = g_session->step(maxSteps > 0 ? static_cast<std::uint32_t>(maxSteps) : 1U);
                }
                appendNewSessionLogsLocked();
                const cairn::RunProgress& p = g_session->progress();
                steps = p.steps.load();
                eip = p.eip.load();
                eax = p.eax.load();
                const cairn::RunResult& r = g_session->result();
                kernelCalls = r.kernelCalls;
                storeSessionProgressLocked(running);
                publishPerfStatsLocked();
                if (wasRunning && !running) {
                    std::lock_guard<std::mutex> metaLock(g_runMetaMutex);
                    g_lastExitReason = r.exitReason;
                    g_lastKernelCalls = static_cast<std::uint32_t>(r.kernelCalls);
                    std::string summary = "[SESSION] exit=" + r.exitReason +
                                          " steps=" + std::to_string(r.steps);
                    if (!r.error.empty()) {
                        summary += " error=" + r.error;
                    }
                    g_sessionLogText += summary;
                    g_sessionLogText += '\n';
                }
            }
        }
        if (outProgress != nullptr) {
            const jsize length = env->GetArrayLength(outProgress);
            if (length >= 4) {
                jlong values[5] = {
                    running ? 1 : 0,
                    static_cast<jlong>(steps),
                    static_cast<jlong>(eip),
                    static_cast<jlong>(eax),
                    static_cast<jlong>(kernelCalls),
                };
                env->SetLongArrayRegion(outProgress, 0, length >= 5 ? 5 : 4, values);
            }
        }
        return running ? JNI_TRUE : JNI_FALSE;
    } catch (const std::exception& ex) {
        // A C++ exception must never cross the JNI boundary (it would abort
        // the whole app). Stop the session and report the error in the log.
        try {
            std::lock_guard<std::mutex> sessionLock(g_sessionMutex);
            if (g_session) {
                g_session->stop();
                appendNewSessionLogsLocked();
            }
            g_runProgress.running.store(false);
            g_sessionLogText += "[SESSION] runtime error: " + describeException(ex);
            g_sessionLogText += '\n';
            {
                std::lock_guard<std::mutex> metaLock(g_runMetaMutex);
                g_lastExitReason = "runtime_error";
            }
        } catch (...) {
        }
        return JNI_FALSE;
    } catch (...) {
        try {
            std::lock_guard<std::mutex> sessionLock(g_sessionMutex);
            if (g_session) {
                g_session->stop();
                appendNewSessionLogsLocked();
            }
            g_runProgress.running.store(false);
            g_sessionLogText += "[SESSION] runtime error: unknown exception\n";
            {
                std::lock_guard<std::mutex> metaLock(g_runMetaMutex);
                g_lastExitReason = "runtime_error";
            }
        } catch (...) {
        }
        return JNI_FALSE;
    }
}

// Safely stops the live session (called on Exit / onDestroy / surface loss).
extern "C" JNIEXPORT void JNICALL
Java_org_cairn_xbox_NativeBridge_nativeStopSession(JNIEnv* /* env */,
                                                   jclass /* clazz */) {
    try {
        std::lock_guard<std::mutex> sessionLock(g_sessionMutex);
        if (!g_session) {
            return;
        }
        const bool wasRunning = g_session->isRunning();
        g_session->stop();
        appendNewSessionLogsLocked();
        publishPerfStatsLocked();
        const cairn::RunResult& r = g_session->result();
        g_runProgress.running.store(false);
        g_runProgress.steps.store(r.steps);
        g_runProgress.eip.store(r.eip);
        g_runProgress.eax.store(r.eax);
        if (wasRunning) {
            std::lock_guard<std::mutex> metaLock(g_runMetaMutex);
            g_lastExitReason = r.exitReason;
            g_lastKernelCalls = static_cast<std::uint32_t>(r.kernelCalls);
            g_sessionLogText += "[SESSION] exit=" + r.exitReason +
                                " steps=" + std::to_string(r.steps) + "\n";
        }
    } catch (...) {
    }
}

// Phase 18: appends one diagnostic line from the Java side (e.g. the periodic
// GPU 3D batch summary or a GPU->CPU fallback notice) to the in-app session
// log shown by the logs dialog. Session-independent and never throws.
extern "C" JNIEXPORT void JNICALL
Java_org_cairn_xbox_NativeBridge_nativeAppendLog(JNIEnv* env,
                                                 jclass /* clazz */,
                                                 jstring line) {
    try {
        if (line == nullptr) {
            return;
        }
        const std::string text = jstringToStd(env, line);
        if (text.empty()) {
            return;
        }
        appendSessionLogLine(text);
    } catch (...) {
    }
}

// Returns the accumulated DbgPrint/[HLE]/[XID]/[FB]/[SESSION] log text.
extern "C" JNIEXPORT jstring JNICALL
Java_org_cairn_xbox_NativeBridge_nativeGetSessionLog(JNIEnv* env,
                                                     jclass /* clazz */) {
    try {
        std::string text;
        {
            std::lock_guard<std::mutex> sessionLock(g_sessionMutex);
            text = g_sessionLogText;
        }
        return env->NewStringUTF(text.c_str());
    } catch (...) {
        return env->NewStringUTF("");
    }
}

// Applies the video/quality settings from the Android dialog. The internal
// software framebuffers stay 640x480; the Java side reallocates the output
// pixel array / Bitmap only when the selected target size actually changes.
extern "C" JNIEXPORT void JNICALL
Java_org_cairn_xbox_NativeBridge_nativeApplyVideoSettings(JNIEnv* /* env */,
                                                          jclass /* clazz */,
                                                          jint scalePreset,
                                                          jint renderer,
                                                          jint frameSkip,
                                                          jboolean frameInterp,
                                                          jint filterMode,
                                                          jboolean widescreen) {
    try {
        const cairn::VideoSettings settings = cairn::videoSettingsFromInts(
            static_cast<int>(scalePreset), static_cast<int>(renderer), static_cast<int>(frameSkip),
            frameInterp != JNI_FALSE, static_cast<int>(filterMode), widescreen != JNI_FALSE);
        std::lock_guard<std::mutex> fbLock(g_framebufferMutex);
        g_videoSettings = settings;
        g_statusFramebuffer.setFrameInterpolation(settings.frameInterp);
        g_guestFramebuffer.setFrameInterpolation(settings.frameInterp);
    } catch (...) {
    }
}

// Renders one display frame into the caller-reused ARGB array (width x height):
// the guest framebuffer when guest output is active, otherwise the live status
// screen, followed by frame interpolation (when enabled) and the selected
// Nearest / Bilinear / Sharpen output filter.
extern "C" JNIEXPORT void JNICALL
Java_org_cairn_xbox_NativeBridge_nativeRenderFrame(JNIEnv* env,
                                                   jclass /* clazz */,
                                                   jintArray outArgb,
                                                   jint width,
                                                   jint height,
                                                   jlong frameIndex) {
    try {
        if (outArgb == nullptr || width <= 0 || height <= 0 || width > 4096 || height > 4096) {
            return;
        }
        const long long needed = static_cast<long long>(width) * static_cast<long long>(height);
        if (needed <= 0) {
            return;
        }
        IntArrayElements elements(env, outArgb, static_cast<jsize>(needed));
        if (!elements.valid()) {
            return;
        }
        {
            // Lock order: g_sessionMutex -> g_framebufferMutex -> g_runMetaMutex
            // (RuntimeSession::syncFramebuffer takes its internal step mutex
            // last, matching nativeStepSession).
            std::lock_guard<std::mutex> sessionLock(g_sessionMutex);
            std::lock_guard<std::mutex> fbLock(g_framebufferMutex);
            const cairn::VideoSettings settings = g_videoSettings;
            if (g_session) {
                // Render-time NV2A 2D pull: if the guest enabled PCRTC_START
                // (0xFD600800), copy the latest guest framebuffer from guest
                // RAM into g_guestFramebuffer now (30 fps), never per step.
                (void)g_session->syncFramebuffer();
            }
            const cairn::Framebuffer* source = &g_statusFramebuffer;
            if (g_guestFramebuffer.guestActive()) {
                source = &g_guestFramebuffer;
            } else {
                cairn::StatusFrameInfo info;
                info.running = g_runProgress.running.load();
                info.steps = g_runProgress.steps.load();
                info.eip = g_runProgress.eip.load();
                info.eax = g_runProgress.eax.load();
                info.frameIndex = frameIndex >= 0 ? static_cast<std::uint64_t>(frameIndex) : 0ULL;
                info.video = settings;
                {
                    std::lock_guard<std::mutex> metaLock(g_runMetaMutex);
                    info.title = g_lastTitle;
                    info.exitReason = g_lastExitReason;
                    info.kernelCalls = g_lastKernelCalls;
                }
                cairn::renderStatusFrame(g_statusFramebuffer, info, g_inputState.getState());
                if (settings.frameInterp) {
                    g_statusFramebuffer.blendWithPrevious();
                }
            }
            source->copyScaledToFiltered(reinterpret_cast<std::uint32_t*>(elements.data()),
                                         static_cast<int>(width), static_cast<int>(height),
                                         settings.filter);
        }
    } catch (const std::exception&) {
        // Never let a C++ exception cross the JNI boundary.
    } catch (...) {
    }
}

// Phase 16: pulls the raw 640x480 source frame (guest framebuffer when active,
// otherwise the live status screen) into a caller-owned direct ByteBuffer
// (ARGB_8888 words, native byte order) for the OpenGL ES 3.0 GPU presenter.
// No scaling, filtering or frame interpolation is done here: the GPU presenter
// applies the selected filter, aspect ratio and optional interpolation in its
// GLSL ES 3.00 shader. Returns 1 when the frame is the guest framebuffer, 0
// for the status screen, or -1 on invalid arguments / failure.
extern "C" JNIEXPORT jint JNICALL
Java_org_cairn_xbox_NativeBridge_nativeRenderSourceFrame(JNIEnv* env,
                                                         jclass /* clazz */,
                                                         jobject outRgba,
                                                         jint width,
                                                         jint height,
                                                         jlong frameIndex) {
    try {
        if (outRgba == nullptr || width != cairn::kFramebufferWidth ||
            height != cairn::kFramebufferHeight) {
            return -1;
        }
        const jlong needed = static_cast<jlong>(width) * static_cast<jlong>(height) * 4LL;
        void* raw = env->GetDirectBufferAddress(outRgba);
        const jlong capacity = env->GetDirectBufferCapacity(outRgba);
        if (raw == nullptr || capacity < needed) {
            return -1;
        }
        std::uint32_t* dst = static_cast<std::uint32_t*>(raw);
        int guestActive = 0;
        {
            // Lock order matches nativeRenderFrame: g_sessionMutex ->
            // g_framebufferMutex -> g_runMetaMutex.
            std::lock_guard<std::mutex> sessionLock(g_sessionMutex);
            std::lock_guard<std::mutex> fbLock(g_framebufferMutex);
            const cairn::VideoSettings settings = g_videoSettings;
            // The GPU presenter performs frame interpolation in its shader, so
            // keep the CPU framebuffers' own blending off while pulling.
            g_guestFramebuffer.setFrameInterpolation(false);
            g_statusFramebuffer.setFrameInterpolation(false);
            if (g_session) {
                (void)g_session->syncFramebuffer();
            }
            const cairn::Framebuffer* source = &g_statusFramebuffer;
            if (g_guestFramebuffer.guestActive()) {
                source = &g_guestFramebuffer;
                guestActive = 1;
            } else {
                cairn::StatusFrameInfo info;
                info.running = g_runProgress.running.load();
                info.steps = g_runProgress.steps.load();
                info.eip = g_runProgress.eip.load();
                info.eax = g_runProgress.eax.load();
                info.frameIndex = frameIndex >= 0 ? static_cast<std::uint64_t>(frameIndex) : 0ULL;
                info.video = settings;
                {
                    std::lock_guard<std::mutex> metaLock(g_runMetaMutex);
                    info.title = g_lastTitle;
                    info.exitReason = g_lastExitReason;
                    info.kernelCalls = g_lastKernelCalls;
                }
                cairn::renderStatusFrame(g_statusFramebuffer, info, g_inputState.getState());
            }
            const std::size_t srcStride = source->stridePixels();
            for (int y = 0; y < height; ++y) {
                std::memcpy(dst + static_cast<std::size_t>(y) * static_cast<std::size_t>(width),
                            source->data() + static_cast<std::size_t>(y) * srcStride,
                            static_cast<std::size_t>(width) * sizeof(std::uint32_t));
            }
            // Restore the software path's CPU interpolation setting.
            g_guestFramebuffer.setFrameInterpolation(settings.frameInterp);
            g_statusFramebuffer.setFrameInterpolation(settings.frameInterp);
        }
        return guestActive;
    } catch (...) {
        return -1;
    }
}

// Phase 17: enables/disables the GLES 3.0 GPU 3D drawlist offload (drawlist
// capture + CPU-rasteriser skip in Nv2aPgraph) for the live session and
// remembers the request for the next session. Disabling restores the
// authoritative CPU rasteriser path on the next sync.
extern "C" JNIEXPORT void JNICALL
Java_org_cairn_xbox_NativeBridge_nativeSetGpuDrawOffload(JNIEnv* /* env */,
                                                         jclass /* clazz */,
                                                         jboolean enabled) {
    const bool on = enabled == JNI_TRUE;
    g_gpuDrawOffloadRequested.store(on, std::memory_order_relaxed);
    try {
        std::lock_guard<std::mutex> sessionLock(g_sessionMutex);
        if (g_session) {
            g_session->setGpuDrawOffload(on);
        }
    } catch (...) {
        // Never let a C++ exception cross the JNI boundary.
    }
}

// Phase 17: executes the queued PGRAPH pushbuffers into the frame drawlist
// (CPU rasterisation skipped while offload is enabled), serialises it as the
// little-endian "CGD1" stream into the caller-owned direct ByteBuffer, and
// resets the list. Returns bytes written (> 0), 0 when no PGRAPH command was
// captured this frame (present the software/2D source instead), or a negative
// GpuDrawPullResult code (Phase 19 hotfix): -2 overflow and -3 bufsize are
// transient (offload stays armed; bufsize keeps the frame list so the caller
// can grow its buffer and retry), -4 readback / -5 combiner / -6 texture /
// -7 prim are fatal (offload switched off), -1 is "off" (not armed / invalid
// arguments). nv2aGpuDrawPullReason() names each code for the [GPU3D] log line.
extern "C" JNIEXPORT jint JNICALL
Java_org_cairn_xbox_NativeBridge_nativeRenderGpuDrawList(JNIEnv* env,
                                                         jclass /* clazz */,
                                                         jobject outDrawList,
                                                         jint capacityBytes) {
    try {
        if (outDrawList == nullptr || capacityBytes < 20) {
            return -1;
        }
        void* raw = env->GetDirectBufferAddress(outDrawList);
        const jlong capacity = env->GetDirectBufferCapacity(outDrawList);
        if (raw == nullptr || capacity < static_cast<jlong>(capacityBytes)) {
            return -1;
        }
        // Phase 18: tell the stepping thread to yield the session lock to us.
        struct RenderWaitGuard {
            RenderWaitGuard() noexcept {
                g_renderFrameWaiting.store(true, std::memory_order_release);
            }
            ~RenderWaitGuard() noexcept {
                g_renderFrameWaiting.store(false, std::memory_order_release);
            }
        } renderWaitGuard;
        std::lock_guard<std::mutex> sessionLock(g_sessionMutex);
        if (!g_session) {
            return -1;
        }
        return static_cast<jint>(g_session->renderGpuDrawList(
            static_cast<std::byte*>(raw), static_cast<std::size_t>(capacityBytes)));
    } catch (const std::exception&) {
        return -1;
    } catch (...) {
        return -1;
    }
}

// --- Phase 8: audio output pipeline ---------------------------------------

// Reads up to `frames` interleaved stereo 16-bit frames from the global
// 48 kHz AudioBuffer into the caller-reused short[] (length >= frames * 2).
// Any shortfall is filled with silence and counted as an underrun. Returns
// the number of real buffered frames read (0 when only silence was produced
// or the arguments are invalid). Performs no Java allocations.
extern "C" JNIEXPORT jint JNICALL
Java_org_cairn_xbox_NativeBridge_nativeReadAudio(JNIEnv* env,
                                                 jclass /* clazz */,
                                                 jshortArray outInterleavedStereo,
                                                 jint frames) {
    try {
        if (outInterleavedStereo == nullptr || frames <= 0 ||
            frames > static_cast<jint>(cairn::AudioBuffer::kMaxCapacityFrames)) {
            return 0;
        }
        const jsize needed = static_cast<jsize>(frames) * 2;
        ShortArrayElements elements(env, outInterleavedStereo, needed);
        if (!elements.valid()) {
            return 0;
        }
        static_assert(sizeof(jshort) == sizeof(int16_t), "jshort must be 16-bit");
        // Phase 22: real-time AudioTrack consumption paces the AC'97 PCM Out
        // bus-master DMA. pumpAc97Audio() returns 0 immediately when no
        // session is attached or the guest has not started PCM Out (CR.RPBM).
        {
            std::lock_guard<std::mutex> sessionLock(g_sessionMutex);
            if (g_session) {
                (void)g_session->pumpAc97Audio(static_cast<std::size_t>(frames));
            }
        }
        const std::size_t real = g_audioBuffer.readSamples(
            reinterpret_cast<int16_t*>(elements.data()), static_cast<std::size_t>(frames));
        return static_cast<jint>(real);
    } catch (...) {
        return 0;
    }
}

// Applies the quick-menu audio settings: muted flag and volume 0..100 %
// (clamped), effective immediately on the next nativeReadAudio().
extern "C" JNIEXPORT void JNICALL
Java_org_cairn_xbox_NativeBridge_nativeSetAudioSettings(JNIEnv* /* env */,
                                                        jclass /* clazz */,
                                                        jboolean muted,
                                                        jint volumePercent) {
    try {
        int percent = static_cast<int>(volumePercent);
        if (percent < 0) {
            percent = 0;
        } else if (percent > 100) {
            percent = 100;
        }
        g_audioBuffer.setMuted(muted != JNI_FALSE);
        g_audioBuffer.setVolume(static_cast<float>(percent) / 100.0f);
    } catch (...) {
    }
}

// Clears the audio ring buffer and its statistics (keeps mute/volume prefs).
extern "C" JNIEXPORT void JNICALL
Java_org_cairn_xbox_NativeBridge_nativeResetAudio(JNIEnv* /* env */,
                                                  jclass /* clazz */) {
    try {
        g_audioBuffer.reset();
    } catch (...) {
    }
}

// --- Phase 9: performance profile + x86 basic-block decode cache -----------

// Copies {stepsPerSec, cacheHits, cacheMisses, hitRatePermille, invalidations,
// audioUnderruns} into a caller-reused preallocated long[6]. Lock-free and
// allocation-free: it only reads the atomics published by the stepping thread
// (no session lock), so the 30 fps render loop can poll it for the HUD.
extern "C" JNIEXPORT void JNICALL
Java_org_cairn_xbox_NativeBridge_nativeGetPerfStats(JNIEnv* env,
                                                    jclass /* clazz */,
                                                    jlongArray out) {
    try {
        if (out == nullptr || env->GetArrayLength(out) < 6) {
            return;
        }
        jlong values[6] = {
            g_perfStepsPerSec.load(),
            g_perfCacheHits.load(),
            g_perfCacheMisses.load(),
            g_perfHitRatePermille.load(),
            g_perfInvalidations.load(),
            g_perfAudioUnderruns.load(),
        };
        env->SetLongArrayRegion(out, 0, 6, values);
    } catch (...) {
    }
}

// Turns the x86 basic-block decode cache ON/OFF for the running session (and
// remembers the choice for the next nativeStartSessionFd). Fully reversible:
// with OFF every instruction is decoded on the fly and results are identical.
extern "C" JNIEXPORT void JNICALL
Java_org_cairn_xbox_NativeBridge_nativeSetBlockCacheEnabled(JNIEnv* /* env */,
                                                            jclass /* clazz */,
                                                            jboolean enabled) {
    try {
        const bool on = enabled != JNI_FALSE;
        g_blockCacheEnabled.store(on);
        std::lock_guard<std::mutex> sessionLock(g_sessionMutex);
        if (g_session) {
            g_session->setBlockCacheEnabled(on);
            publishPerfStatsLocked();
        }
    } catch (...) {
    }
}

// --- Phase 10: persistent T:/U: saves and save states ----------------------

// Sets the host directory that backs persistent T:/U: saves
// (PlayerActivity passes getFilesDir()/saves). Session-independent: the next
// nativeStartSessionFd creates <root>/<TitleID>/T and U, imports persisted
// files into the fresh VFS and attaches the store as the VFS save hook. When
// a session is already loaded and has not been wired yet, it is applied now.
// Passing an empty path detaches persistence from the current session.
extern "C" JNIEXPORT void JNICALL
Java_org_cairn_xbox_NativeBridge_nativeSetSaveRoot(JNIEnv* env,
                                                   jclass /* clazz */,
                                                   jstring path) {
    try {
        const std::string root = jstringToStd(env, path);
        {
            std::lock_guard<std::mutex> cfgLock(g_saveConfigMutex);
            g_saveRootPath = root;
        }
        std::lock_guard<std::mutex> sessionLock(g_sessionMutex);
        if (!g_session || !g_session->isLoaded()) {
            return;
        }
        if (root.empty()) {
            g_session->vfs().setSaveHook(nullptr);
            g_saveStore.reset();
            g_sessionSaveApplied = false;
            g_sessionLogText += "[SAVE] host save root cleared\n";
            return;
        }
        if (g_sessionSaveApplied) {
            return;  // already wired by nativeStartSessionFd
        }
        std::string key = g_session->result().titleId;
        if (key.empty()) {
            key = sanitizeProfileKey(g_sessionDisplayName);
        }
        if (!g_saveStore.setSaveRoot(root, key)) {
            g_sessionLogText += "[SAVE] save root rejected: " + g_saveStore.lastError() + "\n";
            return;
        }
        std::string loadError;
        const std::size_t loaded = g_saveStore.loadInto(g_session->vfs(), &loadError);
        g_session->vfs().setSaveHook(&g_saveStore);
        g_sessionSaveApplied = true;
        g_sessionLogText += "[SAVE] host saves root=" + g_saveStore.rootPath() +
                            " key=" + g_saveStore.titleId() +
                            " loaded=" + std::to_string(loaded) + "\n";
        if (!loadError.empty()) {
            g_sessionLogText += "[SAVE] some host saves were skipped: " + loadError + "\n";
        }
    } catch (...) {
    }
}

// Saves the complete live session state to filePath (CRNS v1, see
// cairn/savestate.hpp). Written atomically (temp file + rename) so a crash
// never leaves a half-written state. Returns true only when the file landed.
extern "C" JNIEXPORT jboolean JNICALL
Java_org_cairn_xbox_NativeBridge_nativeSaveState(JNIEnv* env,
                                                 jclass /* clazz */,
                                                 jstring filePath) {
    try {
        const std::string path = jstringToStd(env, filePath);
        if (path.empty()) {
            return JNI_FALSE;
        }
        std::lock_guard<std::mutex> sessionLock(g_sessionMutex);
        if (!g_session || !g_session->isLoaded()) {
            g_sessionLogText += "[STATE] save failed: no active session\n";
            return JNI_FALSE;
        }
        std::vector<std::uint8_t> bytes;
        std::string error;
        if (!g_session->saveState(bytes, &error)) {
            g_sessionLogText += "[STATE] save failed: " +
                                (error.empty() ? std::string("unknown error") : error) + "\n";
            return JNI_FALSE;
        }
        namespace fs = std::filesystem;
        std::error_code ec;
        const fs::path target(path);
        if (target.has_parent_path()) {
            fs::create_directories(target.parent_path(), ec);
            if (ec) {
                g_sessionLogText += "[STATE] save failed: cannot create directory: " + ec.message() + "\n";
                return JNI_FALSE;
            }
        }
        fs::path temp = target;
        temp += ".tmp";
        {
            std::ofstream out(temp, std::ios::binary | std::ios::trunc);
            if (!out) {
                g_sessionLogText += "[STATE] save failed: cannot open temporary state file\n";
                return JNI_FALSE;
            }
            out.write(reinterpret_cast<const char*>(bytes.data()),
                      static_cast<std::streamsize>(bytes.size()));
            out.flush();
            if (!out.good()) {
                out.close();
                fs::remove(temp, ec);
                g_sessionLogText += "[STATE] save failed: write error\n";
                return JNI_FALSE;
            }
        }
        fs::rename(temp, target, ec);
        if (ec) {
            std::error_code removeError;
            fs::remove(temp, removeError);
            g_sessionLogText += "[STATE] save failed: rename error: " + ec.message() + "\n";
            return JNI_FALSE;
        }
        g_sessionLogText += "[STATE] saved " + std::to_string(bytes.size()) + " bytes -> " + path +
                            " (title=" + g_session->result().titleId + ")\n";
        return JNI_TRUE;
    } catch (const std::exception& ex) {
        try {
            appendSessionLogLine("[STATE] save failed: " + describeException(ex));
        } catch (...) {
        }
        return JNI_FALSE;
    } catch (...) {
        try {
            appendSessionLogLine("[STATE] save failed: unknown exception");
        } catch (...) {
        }
        return JNI_FALSE;
    }
}

// Loads a save state file (CRNS v1) into the live session. A corrupt, foreign
// or oversized file is rejected without changing the session. On success the
// session is re-armed for stepping (the Java run loop is restarted by
// PlayerActivity after this returns true).
extern "C" JNIEXPORT jboolean JNICALL
Java_org_cairn_xbox_NativeBridge_nativeLoadState(JNIEnv* env,
                                                 jclass /* clazz */,
                                                 jstring filePath) {
    try {
        const std::string path = jstringToStd(env, filePath);
        if (path.empty()) {
            return JNI_FALSE;
        }
        namespace fs = std::filesystem;
        std::error_code ec;
        const fs::path target(path);
        if (!fs::exists(target, ec) || ec) {
            std::lock_guard<std::mutex> sessionLock(g_sessionMutex);
            g_sessionLogText += "[STATE] load failed: file not found: " + path + "\n";
            return JNI_FALSE;
        }
        const std::uintmax_t fileSize = fs::file_size(target, ec);
        if (ec || fileSize > cairn::kSaveStateMaxBytes) {
            std::lock_guard<std::mutex> sessionLock(g_sessionMutex);
            g_sessionLogText += "[STATE] load failed: file too large or unreadable\n";
            return JNI_FALSE;
        }
        std::vector<std::uint8_t> bytes(static_cast<std::size_t>(fileSize));
        {
            std::ifstream in(target, std::ios::binary);
            if (!in) {
                std::lock_guard<std::mutex> sessionLock(g_sessionMutex);
                g_sessionLogText += "[STATE] load failed: cannot open state file\n";
                return JNI_FALSE;
            }
            if (fileSize > 0) {
                in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(fileSize));
                if (!in || in.gcount() != static_cast<std::streamsize>(fileSize)) {
                    std::lock_guard<std::mutex> sessionLock(g_sessionMutex);
                    g_sessionLogText += "[STATE] load failed: read error\n";
                    return JNI_FALSE;
                }
            }
        }
        std::lock_guard<std::mutex> sessionLock(g_sessionMutex);
        if (!g_session || !g_session->isLoaded()) {
            g_sessionLogText += "[STATE] load failed: no active session\n";
            return JNI_FALSE;
        }
        std::string error;
        if (!g_session->loadState(std::span<const std::uint8_t>(bytes.data(), bytes.size()), &error)) {
            g_sessionLogText += "[STATE] load failed: " +
                                (error.empty() ? std::string("unknown error") : error) + "\n";
            return JNI_FALSE;
        }
        const cairn::RunProgress& progress = g_session->progress();
        g_runProgress.running.store(true);
        g_runProgress.steps.store(progress.steps.load());
        g_runProgress.eip.store(progress.eip.load());
        g_runProgress.eax.store(progress.eax.load());
        {
            std::lock_guard<std::mutex> metaLock(g_runMetaMutex);
            g_lastExitReason.clear();
            g_lastKernelCalls = static_cast<std::uint32_t>(g_session->result().kernelCalls);
        }
        publishPerfStatsLocked();
        g_sessionLogText += "[STATE] loaded " + std::to_string(bytes.size()) + " bytes from " + path +
                            " (steps=" + std::to_string(g_session->executedSteps()) + ")\n";
        return JNI_TRUE;
    } catch (const std::exception& ex) {
        try {
            appendSessionLogLine("[STATE] load failed: " + describeException(ex));
        } catch (...) {
        }
        return JNI_FALSE;
    } catch (...) {
        try {
            appendSessionLogLine("[STATE] load failed: unknown exception");
        } catch (...) {
        }
        return JNI_FALSE;
    }
}
