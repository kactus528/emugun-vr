#include "library.h"
#include "libretro.h"
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fstream>
#include <set>
#include <sstream>
#include <sys/stat.h>

// ---- systems and guns ---------------------------------------------------------

const char* systemName(System s) {
    switch (s) {
    case System::PS1: return "PlayStation";
    case System::SegaCD: return "Sega CD";
    case System::Genesis: return "Genesis";
    case System::MasterSystem: return "Master System";
    case System::NES: return "NES";
    case System::Saturn: return "Saturn";
    default: return "?";
    }
}

const char* systemShort(System s) {
    switch (s) {
    case System::PS1: return "PS1";
    case System::SegaCD: return "SCD";
    case System::Genesis: return "MD";
    case System::MasterSystem: return "SMS";
    case System::NES: return "NES";
    case System::Saturn: return "SAT";
    default: return "?";
    }
}

const char* gunName(Gun g) {
    switch (g) {
    case Gun::GunCon: return "GunCon";
    case Gun::Justifier: return "Justifier";
    case Gun::Zapper: return "Zapper";
    case Gun::Phaser: return "Light Phaser";
    case Gun::Menacer: return "Menacer";
    case Gun::Justifiers: return "Justifier";
    case Gun::VirtuaGun: return "Virtua Gun";
    default: return "?";
    }
}

std::vector<Gun> gunsFor(System s) {
    switch (s) {
    case System::PS1: return {Gun::GunCon, Gun::Justifier};
    case System::SegaCD:
    case System::Genesis: return {Gun::Menacer, Gun::Justifiers};
    case System::MasterSystem: return {Gun::Phaser};
    case System::NES: return {Gun::Zapper};
    case System::Saturn: return {Gun::VirtuaGun};
    default: return {Gun::GunCon};
    }
}

Gun defaultGun(System s) { return gunsFor(s).front(); }

// Device ids as each core defines them.
static constexpr unsigned kPsGunCon = RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_LIGHTGUN, 0);
static constexpr unsigned kPsJustifier = RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_LIGHTGUN, 1);  // PCSX ReARMed
static constexpr unsigned kMdPad3 = RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_JOYPAD, 0);         // Genesis Plus GX
static constexpr unsigned kMsPad = RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_JOYPAD, 2);
static constexpr unsigned kPhaser = RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_LIGHTGUN, 0);
static constexpr unsigned kMenacer = RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_LIGHTGUN, 1);
static constexpr unsigned kJustifiers = RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_LIGHTGUN, 2);
static constexpr unsigned kZapper = RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_MOUSE, 0);          // FCEUmm
static constexpr unsigned kNesAuto = RETRO_DEVICE_JOYPAD;
static constexpr unsigned kSsVirtuaGun = RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_LIGHTGUN, 0);   // Beetle Saturn
static constexpr unsigned kSsPad = RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_JOYPAD, 0);

void resolveCore(GameEntry& g, bool hd) {
    g.twoGuns = false;
    switch (g.system) {
    case System::PS1:
        // The HD core only emulates the GunCon, so Justifier games always use Classic.
        g.core = (hd && g.gun == Gun::GunCon) ? "swanstation" : "pcsx_rearmed";
        g.gunDevice = g.gun == Gun::Justifier ? kPsJustifier : kPsGunCon;
        g.padDevice = RETRO_DEVICE_NONE;
        g.gunPort = 0;
        g.twoGuns = true;
        if (g.gunPort2) {  // e.g. Policenauts with its GunCon patch: pad in port 1, gun in port 2
            g.padDevice = RETRO_DEVICE_JOYPAD;
            g.gunPort = 1;
            g.twoGuns = false;
        }
        break;
    case System::SegaCD:
    case System::Genesis:
        g.core = "genesis_plus_gx";
        g.gunDevice = g.gun == Gun::Justifiers ? kJustifiers : kMenacer;
        g.padDevice = kMdPad3;
        g.gunPort = 1;  // Menacer / Justifier plug into port 2
        break;
    case System::MasterSystem:
        g.core = "genesis_plus_gx";
        g.gunDevice = kPhaser;
        g.padDevice = kMsPad;
        g.gunPort = 0;
        break;
    case System::NES:
        g.core = "fceumm";
        g.gunDevice = kZapper;
        g.padDevice = kNesAuto;
        g.gunPort = 1;  // the Zapper goes in port 2
        break;
    case System::Saturn:
        g.core = "mednafen_saturn";
        g.gunDevice = kSsVirtuaGun;
        g.padDevice = kSsPad;
        g.gunPort = g.gunPort2 ? 1 : 0;  // Policenauts and Die Hard Trilogy want the gun in port 2
        g.twoGuns = !g.gunPort2;
        break;
    default:
        break;
    }
}

// ---- built-in light gun list -----------------------------------------------------

struct DbEntry {
    const char* system;
    const char* gun;
    const char* title;
    const char* keys;
    const char* crcs;
    const char* flags;  // optional: "pad" (also uses a gamepad), "port2" (gun in controller port 2)
};
static const DbEntry kDb[] = {
#include "gundb.inc"
};

static System sysFromCode(const std::string& s) {
    if (s == "ps1") return System::PS1;
    if (s == "scd") return System::SegaCD;
    if (s == "md") return System::Genesis;
    if (s == "sms") return System::MasterSystem;
    if (s == "sat") return System::Saturn;
    return System::NES;
}

static Gun gunFromCode(const std::string& s) {
    if (s == "guncon") return Gun::GunCon;
    if (s == "justifier") return Gun::Justifier;
    if (s == "zapper") return Gun::Zapper;
    if (s == "phaser") return Gun::Phaser;
    if (s == "menacer") return Gun::Menacer;
    if (s == "virtuagun") return Gun::VirtuaGun;
    return Gun::Justifiers;
}

static std::string lower(std::string s) {
    for (auto& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}

// Must match norm() in tools/gen_gundb.py.
std::string normTitle(const std::string& in) {
    std::string s = lower(in), out;
    int depth = 0;
    for (char c : s) {
        if (c == '(' || c == '[') { ++depth; out += ' '; continue; }
        if (c == ')' || c == ']') { if (depth) --depth; out += ' '; continue; }
        if (depth) continue;
        if (c == '&') out += " and ";
        else if (c == '\'') continue;
        else if (std::isalnum((unsigned char)c)) out += c;
        else out += ' ';
    }
    std::string r;
    bool sp = false;
    for (char c : out) {
        if (c == ' ') { sp = !r.empty(); continue; }
        if (sp) r += ' ';
        sp = false;
        r += c;
    }
    if (r.size() > 4 && r.compare(r.size() - 4, 4, " the") == 0) r = "the " + r.substr(0, r.size() - 4);
    if (r.rfind("the ", 0) == 0) r = r.substr(4);
    return r;
}

static std::vector<std::string> split(const char* s) {
    std::vector<std::string> v;
    std::string cur;
    for (const char* p = s; *p; ++p) {
        if (*p == '|') { v.push_back(cur); cur.clear(); }
        else cur += *p;
    }
    if (!cur.empty()) v.push_back(cur);
    return v;
}

struct Db {
    std::map<std::pair<int, std::string>, int> byKey;  // (system, title key) -> entry
    std::map<std::pair<int, uint32_t>, int> byCrc;     // (system, crc32) -> entry
    Db() {
        for (int i = 0; i < (int)(sizeof(kDb) / sizeof(kDb[0])); ++i) {
            int sys = (int)sysFromCode(kDb[i].system);
            for (auto& k : split(kDb[i].keys)) byKey[{sys, k}] = i;
            for (auto& c : split(kDb[i].crcs)) byCrc[{sys, (uint32_t)std::stoul(c, nullptr, 16)}] = i;
        }
    }
};
static const Db& db() {
    static Db d;
    return d;
}

// ---- helpers ------------------------------------------------------------------

std::string baseName(const std::string& path) {
    size_t s = path.find_last_of('/');
    return s == std::string::npos ? path : path.substr(s + 1);
}

static std::string dirOf(const std::string& p) {
    size_t s = p.find_last_of('/');
    return s == std::string::npos ? "." : p.substr(0, s);
}

static std::string extOf(const std::string& p) {
    std::string b = baseName(p);
    size_t d = b.find_last_of('.');
    return d == std::string::npos ? "" : lower(b.substr(d + 1));
}

static std::string stripExt(const std::string& b) {
    size_t d = b.find_last_of('.');
    return d == std::string::npos ? b : b.substr(0, d);
}

static std::string cleanTitle(const std::string& file) {
    std::string t = stripExt(file), out;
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

static uint32_t crc32(const uint8_t* d, size_t n, uint32_t crc = 0) {
    static uint32_t table[256];
    static bool init = false;
    if (!init) {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
        init = true;
    }
    crc = ~crc;
    for (size_t i = 0; i < n; ++i) crc = table[(crc ^ d[i]) & 0xFF] ^ (crc >> 8);
    return ~crc;
}

static bool readFile(const std::string& p, std::vector<uint8_t>& out, size_t maxBytes) {
    FILE* f = std::fopen(p.c_str(), "rb");
    if (!f) return false;
    std::fseek(f, 0, SEEK_END);
    long n = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    if (n < 0 || (size_t)n > maxBytes) { std::fclose(f); return false; }
    out.resize((size_t)n);
    bool ok = std::fread(out.data(), 1, out.size(), f) == out.size();
    std::fclose(f);
    return ok;
}

// For sheets/playlists, find the file that actually holds the disc data.
static std::string dataFile(const std::string& path, int depth = 0) {
    std::string ext = extOf(path);
    if (depth > 2) return path;
    if (ext == "cue") {
        std::ifstream f(path);
        std::string line;
        while (std::getline(f, line)) {
            size_t q1 = line.find('"');
            if (lower(line).find("file") == std::string::npos || q1 == std::string::npos) continue;
            size_t q2 = line.find('"', q1 + 1);
            if (q2 == std::string::npos) continue;
            return dirOf(path) + "/" + line.substr(q1 + 1, q2 - q1 - 1);
        }
    } else if (ext == "ccd") {
        return stripExt(path) + ".img";
    } else if (ext == "m3u") {
        std::ifstream f(path);
        std::string line;
        while (std::getline(f, line)) {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
            if (line.empty() || line[0] == '#') continue;
            return dataFile(line[0] == '/' ? line : dirOf(path) + "/" + line, depth + 1);
        }
    }
    return path;
}

// Sega CD discs start with "SEGADISCSYSTEM" (offset 0 for 2048-byte sectors, 16 for raw 2352).
static bool isSegaCdDisc(const std::string& path) {
    std::string f = dataFile(path);
    std::string e = extOf(f);
    if (e == "chd" || e == "pbp") return false;  // compressed: decided by title / folder name
    FILE* fp = std::fopen(f.c_str(), "rb");
    if (!fp) return false;
    char buf[64] = {};
    size_t n = std::fread(buf, 1, sizeof(buf), fp);
    std::fclose(fp);
    for (size_t off : {0u, 16u})
        if (n >= off + 14 && std::memcmp(buf + off, "SEGADISCSYSTEM", 14) == 0) return true;
    return false;
}

// The game title from a Saturn disc header ("" if it isn't a Saturn disc).
static std::string saturnTitle(const std::string& path) {
    std::string f = dataFile(path);
    std::string e = extOf(f);
    if (e == "chd" || e == "pbp" || e == "m3u") return "";
    FILE* fp = std::fopen(f.c_str(), "rb");
    if (!fp) return "";
    char buf[256] = {};
    size_t n = std::fread(buf, 1, sizeof(buf), fp);
    std::fclose(fp);
    for (size_t off : {0u, 16u})
        if (n >= off + 0x60 + 112 && std::memcmp(buf + off, "SEGA SEGASATURN", 15) == 0) {
            std::string t(buf + off + 0x60, 112);
            for (char& c : t) if ((unsigned char)c < 32 || (unsigned char)c > 126) c = ' ';
            return t.find_first_not_of(' ') == std::string::npos ? "saturn" : t;
        }
    return "";
}

// Finds a game by normalised title. Besides an exact match it accepts extra words after the
// title ("policenauts english v1 0", "virtua cop disc 1"), taking the longest title that fits.
static int lookupTitle(const Db& d, int sys, const std::string& key) {
    if (key.empty()) return -1;
    auto it = d.byKey.find({sys, key});
    if (it != d.byKey.end()) return it->second;
    int best = -1;
    size_t bestLen = 0;
    for (auto& kv : d.byKey) {
        if (kv.first.first != sys) continue;
        const std::string& k = kv.first.second;
        if (k.size() < 5 || k.size() <= bestLen || key.size() <= k.size()) continue;
        if (key.compare(0, k.size(), k) == 0 && key[k.size()] == ' ') {
            best = kv.second;
            bestLen = k.size();
        }
    }
    return best;
}

static bool folderSaysSaturn(const std::string& path) {
    std::string d = lower(dirOf(path));
    for (const char* k : {"saturn", "segasaturn"})
        if (d.find(k) != std::string::npos) return true;
    return false;
}

static bool folderSaysSegaCd(const std::string& path) {
    std::string d = lower(dirOf(path));
    for (const char* k : {"segacd", "sega cd", "sega-cd", "megacd", "mega cd", "mega-cd", "scd"})
        if (d.find(k) != std::string::npos) return true;
    return false;
}

static bool looksLikeGenesisRom(const std::vector<uint8_t>& d) {
    return d.size() > 0x110 && (std::memcmp(&d[0x100], "SEGA", 4) == 0 || std::memcmp(&d[0x101], "SEGA", 4) == 0);
}

// ---- marks --------------------------------------------------------------------

void GunMarks::load(const std::string& file) {
    marks.clear();
    std::ifstream f(file);
    std::string line;
    while (std::getline(f, line)) {
        size_t tab = line.find('\t');
        if (tab == std::string::npos) continue;
        int g = std::atoi(line.c_str() + tab + 1);
        if (g >= 0 && g < (int)Gun::Count) marks[line.substr(0, tab)] = (Gun)g;
    }
}

void GunMarks::save(const std::string& file) const {
    FILE* f = std::fopen(file.c_str(), "w");
    if (!f) return;
    for (auto& m : marks) std::fprintf(f, "%s\t%d\n", m.first.c_str(), (int)m.second);
    std::fclose(f);
}

// ---- scanning -----------------------------------------------------------------

static void scanDir(const std::string& dir, int depth, std::vector<std::string>& files) {
    DIR* d = opendir(dir.c_str());
    if (!d) return;
    while (dirent* e = readdir(d)) {
        std::string name = e->d_name;
        if (name.empty() || name[0] == '.') continue;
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

struct CacheRec {
    long long size, mtime;
    int system;  // -1 = not a game
    int db;      // database entry or -1
};

// The cache remembers database entry numbers, so it's only valid for the same database.
static std::string cacheHeader() {
    return "#emugun-scan 4 " + std::to_string(sizeof(kDb) / sizeof(kDb[0]));
}

static std::map<std::string, CacheRec> loadCache(const std::string& file) {
    std::map<std::string, CacheRec> c;
    std::ifstream f(file);
    std::string line;
    if (!std::getline(f, line) || line != cacheHeader()) return c;
    while (std::getline(f, line)) {
        // path \t size \t mtime \t system \t db
        std::vector<std::string> p;
        std::stringstream ss(line);
        std::string item;
        while (std::getline(ss, item, '\t')) p.push_back(item);
        if (p.size() != 5) continue;
        c[p[0]] = {std::atoll(p[1].c_str()), std::atoll(p[2].c_str()), std::atoi(p[3].c_str()), std::atoi(p[4].c_str())};
    }
    return c;
}

// Works out the system and database entry for one file. Returns system -1 if it isn't a game we run.
static CacheRec identify(const std::string& path, const std::set<std::string>& cueStems) {
    CacheRec r{0, 0, -1, -1};
    std::string ext = extOf(path);
    std::string key = normTitle(cleanTitle(baseName(path)));
    const Db& d = db();
    std::string headerKey;  // title read from the disc itself (Saturn)
    auto byTitle = [&](System s) {
        for (const std::string& k : {key, headerKey}) {
            int t = lookupTitle(d, (int)s, k);
            if (t >= 0) return t;
        }
        // Discs kept in their own folder: ".../Policenauts/disc1.cue"
        return lookupTitle(d, (int)s, normTitle(cleanTitle(baseName(dirOf(path)))));
    };
    auto byCrc = [&](System s, const std::vector<uint8_t>& data) {
        uint32_t c = crc32(data.data(), data.size());
        auto it = d.byCrc.find({(int)s, c});
        if (it != d.byCrc.end()) return it->second;
        // iNES files: the database may list the checksum without the 16-byte header.
        if (data.size() > 16 && std::memcmp(data.data(), "NES\x1a", 4) == 0) {
            it = d.byCrc.find({(int)s, crc32(data.data() + 16, data.size() - 16)});
            if (it != d.byCrc.end()) return it->second;
        }
        int t = byTitle(s);
        return t;
    };

    if (ext == "nes" || ext == "unf" || ext == "unif") {
        std::vector<uint8_t> data;
        r.system = (int)System::NES;
        r.db = readFile(path, data, 4u << 20) ? byCrc(System::NES, data) : byTitle(System::NES);
    } else if (ext == "sms") {
        std::vector<uint8_t> data;
        r.system = (int)System::MasterSystem;
        r.db = readFile(path, data, 4u << 20) ? byCrc(System::MasterSystem, data) : byTitle(System::MasterSystem);
    } else if (ext == "md" || ext == "gen" || ext == "smd") {
        std::vector<uint8_t> data;
        r.system = (int)System::Genesis;
        r.db = readFile(path, data, 8u << 20) ? byCrc(System::Genesis, data) : byTitle(System::Genesis);
    } else if (ext == "bin") {
        // A .bin is either a disc track (with a .cue next to it) or a Genesis cartridge.
        std::string stem = lower(stripExt(path));
        if (cueStems.count(stem) || lower(path).find("(track") != std::string::npos) return r;
        headerKey = normTitle(saturnTitle(path));
        if (!headerKey.empty()) {  // a Saturn disc image without its .cue
            r.system = (int)System::Saturn;
            r.db = byTitle(System::Saturn);
            return r;
        }
        std::vector<uint8_t> data;
        if (readFile(path, data, 8u << 20) && looksLikeGenesisRom(data)) {
            r.system = (int)System::Genesis;
            r.db = byCrc(System::Genesis, data);
        }
    } else if (ext == "mdf") {
        headerKey = normTitle(saturnTitle(path));
        if (!headerKey.empty()) {
            r.system = (int)System::Saturn;
            r.db = byTitle(System::Saturn);
        }
    } else if (ext == "cue" || ext == "chd" || ext == "iso" || ext == "ccd" || ext == "m3u" || ext == "pbp" ||
               ext == "img") {
        if (ext != "cue" && ext != "m3u" && cueStems.count(lower(stripExt(path)))) return r;  // a .cue's track
        if (ext != "pbp") headerKey = normTitle(saturnTitle(path));
        if (ext != "pbp" && (!headerKey.empty() || (ext == "chd" && folderSaysSaturn(path)) ||
                             (ext == "chd" && byTitle(System::PS1) < 0 && byTitle(System::Saturn) >= 0))) {
            r.system = (int)System::Saturn;
            r.db = byTitle(System::Saturn);
            return r;
        }
        bool scd = ext != "pbp" && (isSegaCdDisc(path) || ((ext == "chd") && folderSaysSegaCd(path)));
        if (!scd && byTitle(System::PS1) < 0 && byTitle(System::SegaCD) >= 0 && (ext == "chd")) scd = true;
        r.system = (int)(scd ? System::SegaCD : System::PS1);
        r.db = byTitle(scd ? System::SegaCD : System::PS1);
    }
    return r;
}

// "Policenauts (Japan) (Disc 1).cue", "(Disc 2)", ... in one folder become one entry (unless an
// .m3u playlist already covers them). The discs are handed to the emulator as a playlist.
// Accepts "(Disc 2)", "(Disc 2 of 3)", "Disc 2", "Disc2", "CD2", "(CD 2)", "Disk 2", "(D2)", "[D2]".
static int discNumber(const std::string& file, std::string& rest) {
    std::string l = lower(stripExt(file));
    for (size_t p = 0; p + 3 < l.size(); ++p) {
        if ((l[p] != '(' && l[p] != '[') || l[p + 1] != 'd' || !std::isdigit((unsigned char)l[p + 2])) continue;
        size_t end = p + 2;
        while (end < l.size() && std::isdigit((unsigned char)l[end])) ++end;
        if (end >= l.size() || (l[end] != ')' && l[end] != ']')) continue;
        int n = std::atoi(l.c_str() + p + 2);
        if (n <= 0) continue;
        rest = l.substr(0, p) + "#" + l.substr(end + 1);
        return n;
    }
    for (size_t p = 0; p + 1 < l.size(); ++p) {  // "_d2_", " d2 ", "-d2" (d + number, not inside a word)
        if (l[p] != 'd' || !std::isdigit((unsigned char)l[p + 1])) continue;
        if (p > 0 && std::isalnum((unsigned char)l[p - 1])) continue;
        size_t end = p + 1;
        while (end < l.size() && std::isdigit((unsigned char)l[end])) ++end;
        if (end < l.size() && std::isalnum((unsigned char)l[end])) continue;
        int n = std::atoi(l.c_str() + p + 1);
        if (n <= 0 || n > 9) continue;
        rest = l.substr(0, p) + "#" + l.substr(end);
        return n;
    }
    for (const char* word : {"disc", "disk", "cd"}) {
        size_t w = std::strlen(word);
        for (size_t p = l.find(word); p != std::string::npos; p = l.find(word, p + 1)) {
            if (p > 0 && std::isalnum((unsigned char)l[p - 1])) continue;
            size_t q = p + w;
            while (q < l.size() && (l[q] == ' ' || l[q] == '_' || l[q] == '-')) ++q;
            if (q >= l.size() || !std::isdigit((unsigned char)l[q])) continue;
            int n = std::atoi(l.c_str() + q);
            size_t end = q;
            while (end < l.size() && std::isdigit((unsigned char)l[end])) ++end;
            if (end < l.size() && std::isalpha((unsigned char)l[end])) continue;
            size_t start = p;
            if (start > 0 && l[start - 1] == '(') {  // "(Disc 2 of 3)": drop the whole bracket
                --start;
                size_t close = l.find(')', end);
                if (close != std::string::npos) end = close + 1;
            }
            if (n <= 0) continue;
            rest = l.substr(0, start) + "#" + l.substr(end);
            return n;
        }
    }
    return 0;
}

// Each disc may sit in its own folder ("(D1)Policenauts/", "(D2)Policenauts/"): then discs are
// grouped by the folder above, with the disc number taken out of the folder name.
static std::string discGroupDir(const std::string& path) {
    std::string dir = dirOf(path), fr;
    if (discNumber(baseName(dir) + ".x", fr) > 0) return dirOf(dir) + "/" + fr;
    return dir;
}

// Disc number from the file name, or else from its folder ("(D2)Policenauts/POLICENAUTS.cue").
static int discNumberPath(const std::string& path, std::string& key) {
    std::string rest;
    int n = discNumber(baseName(path), rest);
    if (n > 0) {
        key = discGroupDir(path) + "/" + rest;
        return n;
    }
    std::string dir = dirOf(path), fr;
    n = discNumber(baseName(dir) + ".x", fr);
    // one folder per disc: whatever the file inside is called, it's that disc
    if (n > 0) key = dirOf(dir) + "/" + fr + "/." + extOf(path);
    return n;
}

std::string discDataFile(const std::string& path) { return dataFile(path); }

int discNumberOf(const std::string& path) {
    std::string key;
    return discNumberPath(path, key);
}

std::vector<std::string> siblingDiscs(const std::string& path) {
    std::string want;
    if (discNumberPath(path, want) <= 0) return {};
    std::vector<std::pair<int, std::string>> found;
    std::string ext = extOf(path), dir = dirOf(path), fr;
    auto scan = [&](const std::string& folder) {
        DIR* d = opendir(folder.c_str());
        if (!d) return;
        while (dirent* e = readdir(d)) {
            std::string n = e->d_name, key;
            if (n.empty() || n[0] == '.' || extOf(n) != ext) continue;
            int k = discNumberPath(folder + "/" + n, key);
            if (k > 0 && key == want) found.push_back({k, folder + "/" + n});
        }
        closedir(d);
    };
    if (discNumber(baseName(dir) + ".x", fr) > 0) {  // one folder per disc: search the sibling folders
        std::string parent = dirOf(dir);
        if (DIR* d = opendir(parent.c_str())) {
            while (dirent* e = readdir(d)) {
                std::string n = e->d_name;
                if (!n.empty() && n[0] != '.') scan(parent + "/" + n);
            }
            closedir(d);
        }
    } else {
        scan(dir);
    }
    std::sort(found.begin(), found.end());
    std::vector<std::string> out;
    for (auto& f : found)
        if (out.empty() || out.back() != f.second) out.push_back(f.second);
    return out.size() > 1 ? out : std::vector<std::string>{};
}

std::string saveBaseName(const std::string& path) {
    std::string b = baseName(path), rest;
    // "(Track 1)" belongs to the same game too (a disc's data track picked instead of its .cue).
    std::string lb = lower(b);
    size_t tp = lb.find("(track ");
    if (tp != std::string::npos) {
        size_t close = lb.find(')', tp);
        if (close != std::string::npos) {
            size_t from = tp > 0 && b[tp - 1] == ' ' ? tp - 1 : tp;
            b = b.substr(0, from) + b.substr(close + 1);
        }
    }
    if (!discNumber(b, rest)) {
        std::string dir = path.find('/') != std::string::npos ? dirOf(path) : "", fr;
        if (dir.empty() || discNumber(baseName(dir) + ".x", fr) <= 0) return stripExt(b);
        rest = fr;  // "(D2)Policenauts/POLICENAUTS.cue": the folder names the game
    }
    std::string out;
    for (char c : rest) if (c != '#') out += c;
    // tidy what the disc number leaves behind: "policenauts  [en]" / "pn_" / "game ()"
    std::string t;
    for (size_t i = 0; i < out.size(); ++i) {
        if (out[i] == ' ' && (t.empty() || t.back() == ' ')) continue;
        t += out[i];
    }
    while (!t.empty() && (t.back() == ' ' || t.back() == '_' || t.back() == '-')) t.pop_back();
    return t.empty() ? stripExt(b) : t;
}

static std::string stripDisc(const std::string& title) {
    std::string rest;
    if (!discNumber(title + ".x", rest)) return title;
    size_t cut = rest.find('#');
    // Keep the original capitalisation of the part before the disc number.
    std::string out = title.substr(0, cut);
    while (!out.empty() && (out.back() == ' ' || out.back() == '-' || out.back() == '_' || out.back() == '(')) out.pop_back();
    return out.empty() ? title : out;
}

void groupDiscs(std::vector<GameEntry>& games) {
    std::map<std::string, std::vector<std::pair<int, size_t>>> groups;
    for (size_t i = 0; i < games.size(); ++i) {
        std::string key;
        int n = discNumberPath(games[i].path, key);
        if (n > 0) groups[key + "#" + std::to_string((int)games[i].system)].push_back({n, i});
    }
    std::vector<bool> drop(games.size(), false);
    for (auto& kv : groups) {
        auto& v = kv.second;
        if (v.size() < 2) continue;
        std::sort(v.begin(), v.end());
        GameEntry& first = games[v[0].second];
        first.discs.clear();
        for (auto& d : v) {
            first.discs.push_back(games[d.second].path);
            if (d.second != v[0].second) {
                drop[d.second] = true;
                if (games[d.second].gunGame) first.gunGame = true;
            }
        }
        first.title = stripDisc(first.title);
    }
    std::vector<GameEntry> kept;
    for (size_t i = 0; i < games.size(); ++i)
        if (!drop[i]) kept.push_back(std::move(games[i]));
    games.swap(kept);
}

std::vector<GameEntry> scanGames(const std::string& dir, const std::string& cacheFile, const GunMarks& marks) {
    std::vector<std::string> files;
    scanDir(dir, 0, files);
    std::set<std::string> cueStems;
    for (auto& f : files) {
        std::string e = extOf(f);
        if (e == "cue" || e == "ccd") cueStems.insert(lower(stripExt(f)));
        if (e == "cue") {  // every track file a .cue names is part of that disc, not a game of its own
            std::ifstream in(f);
            std::string line;
            while (std::getline(in, line)) {
                size_t q1 = line.find('"'), q2 = q1 == std::string::npos ? q1 : line.find('"', q1 + 1);
                if (q2 == std::string::npos || lower(line).find("file") == std::string::npos) continue;
                cueStems.insert(lower(stripExt(dirOf(f) + "/" + line.substr(q1 + 1, q2 - q1 - 1))));
            }
        }
    }
    // Discs listed in an .m3u playlist are shown once, through the playlist.
    std::set<std::string> inPlaylist;
    for (auto& f : files)
        if (extOf(f) == "m3u") {
            std::ifstream in(f);
            std::string line;
            while (std::getline(in, line)) {
                while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
                if (!line.empty() && line[0] != '#') inPlaylist.insert(line[0] == '/' ? line : dirOf(f) + "/" + line);
            }
        }

    auto cache = loadCache(cacheFile);
    std::map<std::string, CacheRec> newCache;
    std::vector<GameEntry> out;
    for (auto& f : files) {
        if (inPlaylist.count(f)) continue;
        struct stat st;
        if (stat(f.c_str(), &st) != 0) continue;
        CacheRec rec;
        auto it = cache.find(f);
        if (it != cache.end() && it->second.size == (long long)st.st_size && it->second.mtime == (long long)st.st_mtime) {
            rec = it->second;
        } else {
            rec = identify(f, cueStems);
            rec.size = st.st_size;
            rec.mtime = st.st_mtime;
        }
        newCache[f] = rec;
        if (rec.system < 0) continue;

        GameEntry g;
        g.path = f;
        g.system = (System)rec.system;
        if (rec.db >= 0) {
            const DbEntry& e = kDb[rec.db];
            g.gunGame = true;
            g.gun = gunFromCode(e.gun);
            g.title = e.title;
            std::string fl = e.flags ? e.flags : "";
            g.padGame = fl.find("pad") != std::string::npos;
            g.gunPort2 = fl.find("port2") != std::string::npos;
            // Keep disc numbers etc. from the file name visible.
            std::string fn = baseName(f);
            size_t disc = lower(fn).find("(disc");
            if (disc != std::string::npos) g.title += " " + fn.substr(disc, fn.find(')', disc) - disc + 1);
        } else {
            g.gun = defaultGun(g.system);
            g.title = cleanTitle(baseName(f));
        }
        auto m = marks.marks.find(f);
        if (m != marks.marks.end()) {
            g.marked = true;
            g.gunGame = true;
            auto guns = gunsFor(g.system);
            if (std::find(guns.begin(), guns.end(), m->second) != guns.end()) g.gun = m->second;
        }
        out.push_back(g);
    }

    if (FILE* cf = cacheFile.empty() ? nullptr : std::fopen(cacheFile.c_str(), "w")) {
        std::fprintf(cf, "%s\n", cacheHeader().c_str());
        for (auto& c : newCache)
            std::fprintf(cf, "%s\t%lld\t%lld\t%d\t%d\n", c.first.c_str(), c.second.size, c.second.mtime, c.second.system,
                         c.second.db);
        std::fclose(cf);
    }

    std::sort(out.begin(), out.end(), [](const GameEntry& a, const GameEntry& b) {
        if (a.system != b.system) return a.system < b.system;
        return lower(a.title) < lower(b.title);
    });
    return out;
}

// ---- content fingerprint ----------------------------------------------------

uint64_t contentHash(const std::string& path, uint64_t& dataSize) {
    std::string f = dataFile(path);
    dataSize = 0;
    FILE* fp = std::fopen(f.c_str(), "rb");
    if (!fp) return 0;
    std::fseek(fp, 0, SEEK_END);
    dataSize = (uint64_t)std::ftell(fp);
    std::fseek(fp, 0, SEEK_SET);
    uint64_t h = 1469598103934665603ull ^ dataSize;
    std::vector<uint8_t> buf(1 << 16);
    size_t total = 0;
    while (total < (8u << 20)) {
        size_t n = std::fread(buf.data(), 1, buf.size(), fp);
        if (!n) break;
        for (size_t i = 0; i < n; ++i) h = (h ^ buf[i]) * 1099511628211ull;
        total += n;
    }
    std::fclose(fp);
    return h;
}
