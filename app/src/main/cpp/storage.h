// Headset storage access: permission prompt and folder listing for the in-VR folder picker.
#pragma once
#include <jni.h>
#include <string>
#include <vector>

struct ANativeActivity;

namespace storage {

constexpr const char* kRoot = "/storage/emulated/0";

void init(ANativeActivity* activity, JNIEnv* env);
bool hasPermission();
void requestPermission();  // shows the system prompt (or does nothing if already granted)

std::vector<std::string> listSubdirs(const std::string& dir);  // sorted names, no hidden dirs
bool canList(const std::string& dir);
std::string parent(const std::string& dir);
int countGameFiles(const std::string& dir);
int countBiosFiles(const std::string& dir);

}  // namespace storage
