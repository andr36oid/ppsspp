#include <jni.h>
#include <sys/stat.h>
#include <unistd.h>
#include <cerrno>
#include <cstdio>
#include <cstring>
extern "C" void __llvm_profile_set_filename(const char *);
extern "C" int __llvm_profile_dump(void);
static char profile_path[384];
static char setup_error[256];
static bool initialized;
static bool dumped;
#define NO_PROFILE __attribute__((no_profile_instrument_function))
NO_PROFILE static bool make_dir(const char *path) {
    if (mkdir(path, 0700) == 0 || errno == EEXIST) return true;
    std::snprintf(setup_error, sizeof(setup_error), "mkdir failed: %s", std::strerror(errno));
    return false;
}
__attribute__((constructor(200))) NO_PROFILE static void profile_init() {
    char path[320];
    unsigned user = static_cast<unsigned>(getuid()) / 100000U;
    std::snprintf(path, sizeof(path), "/data/user/%u/org.ppsspp.ppsspp.pgo/files", user);
    if (!make_dir(path)) { __llvm_profile_set_filename("/dev/null"); return; }
    std::snprintf(path, sizeof(path), "/data/user/%u/org.ppsspp.ppsspp.pgo/files/ppsspp-pgo", user);
    if (!make_dir(path)) { __llvm_profile_set_filename("/dev/null"); return; }
    std::snprintf(profile_path, sizeof(profile_path), "%s/core-%%m-%%p.profraw", path);
    __llvm_profile_set_filename(profile_path);
    initialized = true;
}
extern "C" JNIEXPORT jstring JNICALL NO_PROFILE
Java_org_ppsspp_ppsspp_PgoReceiver_dumpProfile(JNIEnv *env, jclass) {
    char result[512];
    if (!initialized) {
        std::snprintf(result, sizeof(result), "ERROR profile setup: %s", setup_error);
    } else if (dumped) {
        std::snprintf(result, sizeof(result), "ERROR already dumped this process; restart before another training session");
    } else {
        int rc = __llvm_profile_dump();
        if (rc == 0) {
            dumped = true;
            std::snprintf(result, sizeof(result), "OK pid=%u directory=/data/user/%u/org.ppsspp.ppsspp.pgo/files/ppsspp-pgo", static_cast<unsigned>(getpid()), static_cast<unsigned>(getuid()) / 100000U);
        } else {
            std::snprintf(result, sizeof(result), "ERROR __llvm_profile_dump returned %d", rc);
        }
    }
    return env->NewStringUTF(result);
}
