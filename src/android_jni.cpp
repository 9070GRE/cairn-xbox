#include <jni.h>

#include <cstdint>
#include <string>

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

}  // namespace

extern "C" JNIEXPORT jstring JNICALL
Java_org_cairn_xbox_NativeBridge_nativeStatus(JNIEnv* env, jclass /* clazz */) {
    const std::string status =
        "Cairn native core " CAIRN_VERSION " loaded; phase 2 x86 interpreter and HLE kernel ready.";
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
        result = cairn::runFromReader(reader, name, stepBudget);
    }

    const std::string json = cairn::toJson(result);
    return env->NewStringUTF(json.c_str());
}
