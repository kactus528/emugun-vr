#include "library.h"
#include "libretro.h"
#include <algorithm>
#include <cctype>
#include <dirent.h>
#include <set>
#include <sys/stat.h>

// Adding a system: list its core in cores.txt and add an entry here with the
// libretro device id its light gun uses. Everything else is shared.
const std::vector<CoreInfo>& knownCores() {
    static const std::vector<CoreInfo> cores = {
        // GunCon = RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_LIGHTGUN, 0) in pcsx_rearmed.
        {"pcsx_rearmed", "PlayStation", {"cue", "chd", "pbp", "m3u", "iso", "bin", "img", "ccd"},
         RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_LIGHTGUN, 0)},
        // HD PlayStation renderer (GPU). Same files; chosen at load time by the Renderer setting.
        {"swanstation", "PlayStation", {"cue", "chd", "pbp", "m3u", "iso", "bin", "img", "ccd"},
         RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_LIGHTGUN, 0)},
    };
    return cores;
}

std::string baseName(const std::string& path) {
    size_t s = path.find_last_of('/');
    return s == std::string::npos ? path : path.substr(s + 1);
}

static std::string lower(std::string s) {
    for (auto& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}

static std::string cleanTitle(const std::string& file) {
    std::string t = file;
    size_t dot = t.find_last_of('.');
    if (dot != std::string::npos) t = t.substr(0, dot);
    // Drop "(USA)", "[!]" style tags.
    std::string out;
    int depth = 0;
    for (char c : t) {
        if (c == '(' || c == '[') { ++depth; continue; }
        if (c == ')' || c == ']') { if (depth) --depth; continue; }
        if (!depth) out += (c == '_' ? ' ' : c);
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    while (!out.empty() && out.front() == ' ') out.erase(out.begin());
    return out.empty() ? t : out;
}

static void scanDir(const std::string& dir, int depth, std::vector<std::string>& files) {
    DIR* d = opendir(dir.c_str());
    if (!d) return;
    while (dirent* e = readdir(d)) {
        std::string name = e->d_name;
        if (name == "." || name == "..") continue;
        std::string full = dir + "/" + name;
        struct stat st;
        if (stat(full.c_str(), &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            if (depth < 2) scanDir(full, depth + 1, files);
        } else {
            files.push_back(full);
        }
    }
    closedir(d);
}

std::vector<GameEntry> scanGames(const std::string& dir) {
    std::vector<std::string> files;
    scanDir(dir, 0, files);

    // A .bin/.img that has a .cue next to it (or is referenced by one) is not a separate game,
    // and discs listed in an .m3u are hidden behind the playlist.
    std::set<std::string> stemsWithCue, stemsWithM3u;
    for (auto& f : files) {
        std::string l = lower(f);
        size_t dot = l.find_last_of('.');
        if (dot == std::string::npos) continue;
        std::string ext = l.substr(dot + 1), stem = l.substr(0, dot);
        if (ext == "cue" || ext == "ccd") stemsWithCue.insert(stem);
    }
    bool anyCue = !stemsWithCue.empty();

    std::vector<GameEntry> out;
    for (auto& f : files) {
        std::string l = lower(f);
        size_t dot = l.find_last_of('.');
        if (dot == std::string::npos) continue;
        std::string ext = l.substr(dot + 1), stem = l.substr(0, dot);
        if ((ext == "bin" || ext == "img")) {
            if (stemsWithCue.count(stem)) continue;
            // Multi-track dumps: "Game (Track 1).bin" belongs to "Game.cue".
            if (anyCue && l.find("(track") != std::string::npos) continue;
        }
        for (auto& c : knownCores()) {
            if (std::find(c.exts.begin(), c.exts.end(), ext) == c.exts.end()) continue;
            out.push_back({f, cleanTitle(baseName(f)), c.name, c.gunDevice});
            break;
        }
    }
    (void)stemsWithM3u;
    std::sort(out.begin(), out.end(), [](const GameEntry& a, const GameEntry& b) {
        return lower(a.title) < lower(b.title);
    });
    return out;
}
