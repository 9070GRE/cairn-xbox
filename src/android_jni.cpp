#include <jni.h>

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>

#include "cairn/display.hpp"
#include "cairn/input.hpp"
#include "cairn/inspect.hpp"
#include "cairn/reader.hpp"
#include "cairn/runtime.hpp"
#include "cairn/video_settings.hpp"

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

// Shared controller state fed by VirtualControllerView and physical pads.
cairn::InputState g_inputState;

// Reused 640x480 status framebuffer. Painting is serialized because the JNI
// entry point may be called from any Java thread.
std::mutex g_framebufferMutex;
cairn::Framebuffer g_statusFramebuffer;

// Live progress for the currently executing nativeRunFd call.
cairn::RunProgress g_runProgress;

// Last finished run metadata, shown on the status frame after execution ends.
std::mutex g_runMetaMutex;
std::string g_lastTitle;
std::string g_lastExitReason;
std::uint32_t g_lastKernelCalls = 0;

// Phase-4 live session state. Lock order (never inverted):
//   g_sessionMutex -> g_framebufferMutex -> g_runMetaMutex
std::mutex g_sessionMutex;
std::unique_ptr<cairn::RuntimeSession> g_session;
std::string g_sessionLogText;

// Guest-driven output framebuffer (kept separate from the diagnostic status
// framebuffer). presentGuestBuffer() fills it from the XID/frame HLE hooks.
cairn::Framebuffer g_guestFramebuffer;

// Active video/quality settings applied from the Android settings dialog.
cairn::VideoSettings g_videoSettings;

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

}  // namespace

extern "C" JNIEXPORT jstring JNICALL
Java_org_cairn_xbox_NativeBridge_nativeStatus(JNIEnv* env, jclass /* clazz */) {
    const std::string status =
        "Cairn native core " CAIRN_VERSION
        " loaded; phase 4 live session, XID input, guest framebuffer, and video settings ready.";
    return env->NewStringUTF(status.c_str());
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
    cairn::XboxGamepadState state;
    state.buttons = static_cast<std::uint32_t>(buttons) & cairn::kXboxButtonAll;
    state.lt = static_cast<std::int32_t>(lt);
    state.rt = static_cast<std::int32_t>(rt);
    state.lx = static_cast<std::int32_t>(lx);
    state.ly = static_cast<std::int32_t>(ly);
    state.rx = static_cast<std::int32_t>(rx);
    state.ry = static_cast<std::int32_t>(ry);
    g_inputState.setState(state);
}

extern "C" JNIEXPORT void JNICALL
Java_org_cairn_xbox_NativeBridge_nativeResetInput(JNIEnv* /* env */,
                                                  jclass /* clazz */) {
    g_inputState.reset();
}

extern "C" JNIEXPORT jstring JNICALL
Java_org_cairn_xbox_NativeBridge_nativeGetGamepadSummary(JNIEnv* env,
                                                         jclass /* clazz */) {
    const std::string summary = g_inputState.summary();
    return env->NewStringUTF(summary.c_str());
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
    if (outArgb == nullptr || width <= 0 || height <= 0 || width > 4096 || height > 4096) {
        return;
    }
    const jsize length = env->GetArrayLength(outArgb);
    const long long needed = static_cast<long long>(width) * static_cast<long long>(height);
    if (needed <= 0 || static_cast<long long>(length) < needed) {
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

    jint* elements = env->GetIntArrayElements(outArgb, nullptr);
    if (elements == nullptr) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(g_framebufferMutex);
        cairn::renderStatusFrame(g_statusFramebuffer, info, g_inputState.getState());
        g_statusFramebuffer.copyScaledTo(reinterpret_cast<std::uint32_t*>(elements),
                                         static_cast<int>(width), static_cast<int>(height));
    }
    env->ReleaseIntArrayElements(outArgb, elements, 0);
}

// Copies {running ? 1 : 0, steps, eip, eax} into a preallocated long[4].
extern "C" JNIEXPORT void JNICALL
Java_org_cairn_xbox_NativeBridge_nativeGetRunProgress(JNIEnv* env,
                                                      jclass /* clazz */,
                                                      jlongArray out) {
    if (out == nullptr || env->GetArrayLength(out) < 4) {
        return;
    }
    jlong values[4] = {};
    values[0] = g_runProgress.running.load() ? 1 : 0;
    values[1] = static_cast<jlong>(g_runProgress.steps.load());
    values[2] = static_cast<jlong>(g_runProgress.eip.load());
    values[3] = static_cast<jlong>(g_runProgress.eax.load());
    env->SetLongArrayRegion(out, 0, 4, values);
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
    const std::string name = jstringToStd(env, displayName);
    const std::uint64_t fallbackSize =
        fileSize > 0 ? static_cast<std::uint64_t>(fileSize) : 0ULL;
    cairn::FdReader reader(static_cast<int>(fd), fallbackSize);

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

    if (!reader.isOpen()) {
        g_sessionLogText = "[SESSION] load_error: failed to duplicate or stat the file descriptor\n";
        std::lock_guard<std::mutex> metaLock(g_runMetaMutex);
        g_lastExitReason = "load_error";
        return JNI_FALSE;
    }

    auto session = std::make_unique<cairn::RuntimeSession>();
    session->attachInput(&g_inputState);
    session->attachFramebuffer(&g_guestFramebuffer);
    std::string error;
    if (!session->start(reader, name, &error)) {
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
    g_runProgress.running.store(true);
    g_runProgress.steps.store(0);
    g_runProgress.eip.store(session->progress().eip.load());
    g_runProgress.eax.store(0);
    g_session = std::move(session);
    return JNI_TRUE;
}

// Advances the live session by up to maxSteps guest steps. Returns true while
// the session is still running. outProgress (length >= 4) receives
// {running ? 1 : 0, steps, eip, eax}; a length >= 5 also receives kernelCalls.
extern "C" JNIEXPORT jboolean JNICALL
Java_org_cairn_xbox_NativeBridge_nativeStepSession(JNIEnv* env,
                                                   jclass /* clazz */,
                                                   jint maxSteps,
                                                   jlongArray outProgress) {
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
}

// Safely stops the live session (called on Exit / onDestroy / surface loss).
extern "C" JNIEXPORT void JNICALL
Java_org_cairn_xbox_NativeBridge_nativeStopSession(JNIEnv* /* env */,
                                                   jclass /* clazz */) {
    std::lock_guard<std::mutex> sessionLock(g_sessionMutex);
    if (!g_session) {
        return;
    }
    const bool wasRunning = g_session->isRunning();
    g_session->stop();
    appendNewSessionLogsLocked();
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
}

// Returns the accumulated DbgPrint/[HLE]/[XID]/[FB]/[SESSION] log text.
extern "C" JNIEXPORT jstring JNICALL
Java_org_cairn_xbox_NativeBridge_nativeGetSessionLog(JNIEnv* env,
                                                     jclass /* clazz */) {
    std::string text;
    {
        std::lock_guard<std::mutex> sessionLock(g_sessionMutex);
        text = g_sessionLogText;
    }
    return env->NewStringUTF(text.c_str());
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
    const cairn::VideoSettings settings = cairn::videoSettingsFromInts(
        static_cast<int>(scalePreset), static_cast<int>(renderer), static_cast<int>(frameSkip),
        frameInterp != JNI_FALSE, static_cast<int>(filterMode), widescreen != JNI_FALSE);
    std::lock_guard<std::mutex> fbLock(g_framebufferMutex);
    g_videoSettings = settings;
    g_statusFramebuffer.setFrameInterpolation(settings.frameInterp);
    g_guestFramebuffer.setFrameInterpolation(settings.frameInterp);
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
    if (outArgb == nullptr || width <= 0 || height <= 0 || width > 4096 || height > 4096) {
        return;
    }
    const jsize length = env->GetArrayLength(outArgb);
    const long long needed = static_cast<long long>(width) * static_cast<long long>(height);
    if (needed <= 0 || static_cast<long long>(length) < needed) {
        return;
    }
    jint* elements = env->GetIntArrayElements(outArgb, nullptr);
    if (elements == nullptr) {
        return;
    }
    {
        std::lock_guard<std::mutex> fbLock(g_framebufferMutex);
        const cairn::VideoSettings settings = g_videoSettings;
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
        source->copyScaledToFiltered(reinterpret_cast<std::uint32_t*>(elements),
                                     static_cast<int>(width), static_cast<int>(height),
                                     settings.filter);
    }
    env->ReleaseIntArrayElements(outArgb, elements, 0);
}
