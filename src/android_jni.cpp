#include <jni.h>

#include <string>

#ifndef CAIRN_VERSION
#define CAIRN_VERSION "0.1.0-dev"
#endif

extern "C" JNIEXPORT jstring JNICALL
Java_org_cairn_xbox_NativeBridge_nativeStatus(JNIEnv* env, jclass /* clazz */) {
    const std::string status = "Cairn native core " CAIRN_VERSION " loaded; Xbox boot is not implemented.";
    return env->NewStringUTF(status.c_str());
}
