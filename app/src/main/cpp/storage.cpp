#include "storage.h"
#include "library.h"
#include "log.h"
#include <algorithm>
#include <android/native_activity.h>
#include <cctype>
#include <dirent.h>
#include <sys/stat.h>

namespace storage {

static ANativeActivity* g_act = nullptr;
static JNIEnv* g_env = nullptr;

void init(ANativeActivity* activity, JNIEnv* env) {
    g_act = activity;
    g_env = env;
}

static void clearException() {
    if (g_env && g_env->ExceptionCheck()) {
        g_env->ExceptionDescribe();
        g_env->ExceptionClear();
    }
}

bool hasPermission() {
    if (!g_env) return false;
    jobject act = g_act->clazz;
    jclass cls = g_env->GetObjectClass(act);
    jmethodID check = g_env->GetMethodID(cls, "checkSelfPermission", "(Ljava/lang/String;)I");
    clearException();
    if (!check) return canList(kRoot);
    jstring perm = g_env->NewStringUTF("android.permission.READ_EXTERNAL_STORAGE");
    jint r = g_env->CallIntMethod(act, check, perm);
    clearException();
    g_env->DeleteLocalRef(perm);
    g_env->DeleteLocalRef(cls);
    return r == 0 /* PERMISSION_GRANTED */;
}

void requestPermission() {
    if (!g_env || hasPermission()) return;
    jobject act = g_act->clazz;
    jclass cls = g_env->GetObjectClass(act);
    jmethodID req = g_env->GetMethodID(cls, "requestPermissions", "([Ljava/lang/String;I)V");
    clearException();
    if (!req) return;
    jclass strCls = g_env->FindClass("java/lang/String");
    jobjectArray arr = g_env->NewObjectArray(2, strCls, nullptr);
    jstring r = g_env->NewStringUTF("android.permission.READ_EXTERNAL_STORAGE");
    jstring w = g_env->NewStringUTF("android.permission.WRITE_EXTERNAL_STORAGE");
    g_env->SetObjectArrayElement(arr, 0, r);
    g_env->SetObjectArrayElement(arr, 1, w);
    g_env->CallVoidMethod(act, req, arr, (jint)1);
    clearException();
    g_env->DeleteLocalRef(r);
    g_env->DeleteLocalRef(w);
    g_env->DeleteLocalRef(arr);
    g_env->DeleteLocalRef(strCls);
    g_env->DeleteLocalRef(cls);
    LOGI("requested storage permission");
}

bool canList(const std::string& dir) {
    DIR* d = opendir(dir.c_str());
    if (!d) return false;
    closedir(d);
    return true;
}

static std::string lower(std::string s) {
    for (auto& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}

std::vector<std::string> listSubdirs(const std::string& dir) {
    std::vector<std::string> out;
    DIR* d = opendir(dir.c_str());
    if (!d) return out;
    while (dirent* e = readdir(d)) {
        std::string n = e->d_name;
        if (n.empty() || n[0] == '.') continue;
        struct stat st;
        if (stat((dir + "/" + n).c_str(), &st) == 0 && S_ISDIR(st.st_mode)) out.push_back(n);
    }
    closedir(d);
    std::sort(out.begin(), out.end(), [](const std::string& a, const std::string& b) { return lower(a) < lower(b); });
    return out;
}

std::string parent(const std::string& dir) {
    size_t s = dir.find_last_of('/');
    if (s == std::string::npos || s == 0) return "/";
    return dir.substr(0, s);
}

int countGameFiles(const std::string& dir) {
    GunMarks none;
    int n = 0;
    for (auto& g : scanGames(dir, "", none)) n += g.gunGame ? 1 : 0;
    return n;
}

int countBiosFiles(const std::string& dir) {
    int n = 0;
    DIR* d = opendir(dir.c_str());
    if (!d) return 0;
    while (dirent* e = readdir(d)) {
        std::string l = lower(e->d_name);
        if (l.size() > 4 && l.substr(l.size() - 4) == ".bin" && (l.rfind("scph", 0) == 0 || l.rfind("psx", 0) == 0 || l.rfind("bios_cd", 0) == 0 || l == "sega_101.bin" || l == "mpr-17933.bin"))
            ++n;
    }
    closedir(d);
    return n;
}

}  // namespace storage
