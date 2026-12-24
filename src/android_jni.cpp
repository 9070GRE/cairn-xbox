#include <jni.h>

#include <cstdint>
#include <mutex>
#include <string>

#include "cairn/display.hpp"
#include "cairn/input.hpp"
#include "cairn/inspect.hpp"
#include "cairn/reader.hpp"
#include "cairn/runtime.hpp"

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

}  // namespace

extern "C" JNIEXPORT jstring JNICALL
Java_org_cairn_xbox_NativeBridge_nativeStatus(JNIEnv* env, jclass /* clazz */) {
    const std::string status =
        "Cairn native core " CAIRN_VERSION
        " loaded; phase 3 display, input backend, and virtual controller ready.";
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
