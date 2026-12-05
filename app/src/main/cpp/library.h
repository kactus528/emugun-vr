// Scans the games folder and maps file types to libretro cores.
#pragma once
#include <string>
#include <vector>

struct GameEntry {
    std::string path;
    std::string title;  // cleaned-up file name
    std::string core;   // libretro core name, e.g. "pcsx_rearmed"
    unsigned gunDevice; // libretro device id for a light gun on this core
};

struct CoreInfo {
    const char* name;
    const char* system;
    std::vector<std::string> exts;
    unsigned gunDevice;
};

const std::vector<CoreInfo>& knownCores();
std::vector<GameEntry> scanGames(const std::string& dir);
std::string baseName(const std::string& path);
