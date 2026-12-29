// Finds games, works out which system each one is for, and recognises light gun games.
#pragma once
#include <cstdint>
#include <map>
#include <string>
#include <vector>

enum class System { PS1, SegaCD, Genesis, MasterSystem, NES, Saturn, Count };
enum class Gun { GunCon, Justifier, Zapper, Phaser, Menacer, Justifiers, VirtuaGun, Count };

const char* systemName(System s);       // "PlayStation"
const char* systemShort(System s);      // "PS1"
const char* gunName(Gun g);             // "GunCon"
std::vector<Gun> gunsFor(System s);     // guns that system's core can emulate
Gun defaultGun(System s);

struct GameEntry {
    std::string path;
    std::string title;      // display title (database title when recognised)
    System system = System::PS1;
    Gun gun = Gun::GunCon;
    bool gunGame = false;   // in the built-in light gun list (or marked by the player)
    bool marked = false;    // player marked it as a gun game / chose its gun
    bool padGame = false;   // also needs a gamepad (e.g. Policenauts: adventure parts on the pad)
    bool gunPort2 = false;  // the game only reads the gun from controller port 2
    std::vector<std::string> discs;  // multi-disc game found as separate "(Disc N)" files, in order
    // Filled in when loading:
    std::string core;       // libretro core name
    unsigned gunDevice = 0; // libretro device id for the gun
    unsigned padDevice = 0; // device for the other port (none / pad / auto)
    int gunPort = 0;        // port the gun plugs into
    bool twoGuns = false;   // system supports a second gun on the other port
};

// Sets core / device ids / ports for the entry's system and gun. hd = use the HD PS1 core.
// Save-file name for a game: the file name without extension, and without "(Disc N)", so every
// disc of a multi-disc game shares one save (the game expects disc 1's save on disc 2).
std::string saveBaseName(const std::string& path);
// "(Disc N)" number in a file name (0 if none), and the other discs of the same game in its folder
// (same extension), in disc order; empty if fewer than two.
int discNumberOf(const std::string& path);
std::string discDataFile(const std::string& path);  // the file a .cue/.ccd/.m3u points to
std::vector<std::string> siblingDiscs(const std::string& path);

void resolveCore(GameEntry& g, bool hd);

// Player overrides: games marked as gun games, and chosen gun types. Persisted as a text file.
struct GunMarks {
    std::map<std::string, Gun> marks;  // path -> gun
    void load(const std::string& file);
    void save(const std::string& file) const;
};

// Scans a folder (2 levels deep). Results are cached by path/size/date so big folders are quick.
std::vector<GameEntry> scanGames(const std::string& dir, const std::string& cacheFile, const GunMarks& marks);
// Merges the separate discs of a game ("(Disc 1)", "(D2)" folders...) into one entry with `discs`.
// Run once over the games of all folders together.
void groupDiscs(std::vector<GameEntry>& games);

std::string baseName(const std::string& path);
uint64_t contentHash(const std::string& path, uint64_t& dataSize);
std::string normTitle(const std::string& s);
