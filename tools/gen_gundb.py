#!/usr/bin/env python3
"""Generate app/src/main/cpp/gundb.inc: the built-in list of light gun games.

Titles and gun types come from public game lists (e.g. Wikipedia's "List of light-gun games").
Cartridge checksums and disc names/serials are looked up in libretro-database DAT files
(No-Intro / Redump), passed as arguments:  gen_gundb.py <libretro-database dir> <out.inc>
"""
import os, re, sys

# system, gun, [titles/aliases] [, flags]
#   gun: guncon | justifier (PS1 Konami Hyperblaster) | zapper | phaser | menacer | justifiers (Sega)
#        | virtuagun (Saturn Virtua Gun / Stunner)
#   flags: "pad" = the game also needs a gamepad; "port2" = the gun must be in controller port 2
GAMES = [
    # ---- PlayStation ----
    ("ps1", "justifier", ["Area 51"]),
    ("ps1", "justifier", ["Crypt Killer"]),
    ("ps1", "justifier", ["Die Hard Trilogy"]),
    ("ps1", "guncon",    ["Die Hard Trilogy 2 - Viva Las Vegas", "Die Hard Trilogy 2"]),
    ("ps1", "guncon",    ["Elemental Gearbolt"]),
    ("ps1", "guncon",    ["Extreme Ghostbusters - The Ultimate Invasion"]),
    ("ps1", "guncon",    ["Ghoul Panic", "Oh! Bakyuuun"]),
    ("ps1", "guncon",    ["Gunbare! Game Tengoku - The Game Paradise 2", "Gunbare! Game Tengoku 2"]),
    ("ps1", "guncon",    ["Simple 1500 Series Vol. 24 - The Gun Shooting", "The Gun Shooting"]),
    ("ps1", "guncon",    ["Simple 1500 Series Vol. 63 - The Gun Shooting 2", "The Gun Shooting 2"]),
    ("ps1", "guncon",    ["Gunfighter - The Legend of Jesse James"]),
    ("ps1", "guncon",    ["Guntu - Western Front June, 1944 - Tetsu no Kioku", "Guntu - Western Front June, 1944"]),
    ("ps1", "guncon",    ["Judge Dredd"]),
    ("ps1", "justifier", ["Lethal Enforcers I & II", "Lethal Enforcers 1 & 2"]),
    ("ps1", "guncon",    ["Maximum Force"]),
    ("ps1", "justifier", ["Mighty Hits"]),
    ("ps1", "guncon",    ["Mighty Hits Special"]),
    ("ps1", "guncon",    ["Moorhuhn 2 - Die Jagd Geht Weiter", "Moorhuhn 3 - ...Es Gibt Huhn!", "Moorhen 3 - Chicken Chase", "Moorhuhn X"]),
    ("ps1", "guncon",    ["Point Blank", "Gun Bullet"]),
    ("ps1", "guncon",    ["Point Blank 2", "Gun Bullet 2"]),
    ("ps1", "guncon",    ["Point Blank 3"]),
    ("ps1", "justifier", ["Project - Horned Owl", "Project Horned Owl"]),
    ("ps1", "guncon",    ["Puffy no P.S. I Love You", "Puffy - P.S. I Love You"]),
    ("ps1", "guncon",    ["Rescue Shot", "Rescue Shot Bubibo"]),
    ("ps1", "guncon",    ["Resident Evil - Survivor", "Biohazard - Gun Survivor"]),
    ("ps1", "justifier", ["Star Wars - Rebel Assault II - The Hidden Empire"]),
    ("ps1", "guncon",    ["Time Crisis"]),
    ("ps1", "guncon",    ["Time Crisis - Project Titan"]),
    ("ps1", "guncon",    ["Cellophanes"]),
    # ---- NES ----
    ("nes", "zapper", ["Adventures of Bayou Billy, The", "The Adventures of Bayou Billy", "Mad City"]),
    ("nes", "zapper", ["Baby Boomer"]),
    ("nes", "zapper", ["Barker Bill's Trick Shooting"]),
    ("nes", "zapper", ["Chiller"]),
    ("nes", "zapper", ["Crime Busters"]),
    ("nes", "zapper", ["Day Dreamin' Davey"]),
    ("nes", "zapper", ["Duck Hunt"]),
    ("nes", "zapper", ["Freedom Force"]),
    ("nes", "zapper", ["Gotcha! - The Sport!", "Gotcha! The Sport!"]),
    ("nes", "zapper", ["Gumshoe"]),
    ("nes", "zapper", ["Hogan's Alley"]),
    ("nes", "zapper", ["Laser Invasion", "Gun Sight"]),
    ("nes", "zapper", ["Lone Ranger, The", "The Lone Ranger"]),
    ("nes", "zapper", ["Mechanized Attack"]),
    ("nes", "zapper", ["Operation Wolf"]),
    ("nes", "zapper", ["Shooting Range"]),
    ("nes", "zapper", ["Strike Wolf"]),
    ("nes", "zapper", ["Super Mario Bros. + Duck Hunt", "Super Mario Bros. + Duck Hunt + World Class Track Meet"]),
    ("nes", "zapper", ["To the Earth"]),
    ("nes", "zapper", ["Track & Field II"]),
    ("nes", "zapper", ["Wild Gunman"]),
    # ---- Master System ----
    ("sms", "phaser", ["Assault City"]),
    ("sms", "phaser", ["Gangster Town"]),
    ("sms", "phaser", ["Hang-On & Safari Hunt", "Safari Hunt"]),
    ("sms", "phaser", ["Laser Ghost"]),
    ("sms", "phaser", ["Marksman Shooting & Trap Shooting", "Marksman Shooting & Trap Shooting & Safari Hunt", "Trap Shooting"]),
    ("sms", "phaser", ["Missile Defense 3-D"]),
    ("sms", "phaser", ["Operation Wolf"]),
    ("sms", "phaser", ["Rambo III"]),
    ("sms", "phaser", ["Rescue Mission"]),
    ("sms", "phaser", ["Shooting Gallery"]),
    ("sms", "phaser", ["Space Gun"]),
    ("sms", "phaser", ["Wanted"]),
    # ---- Genesis / Mega Drive ----
    ("md", "menacer",    ["Body Count"]),
    ("md", "justifiers", ["Lethal Enforcers"]),
    ("md", "justifiers", ["Lethal Enforcers II - Gun Fighters", "Lethal Enforcers II - The Western"]),
    ("md", "menacer",    ["Menacer 6-Game Cartridge", "Menacer 6-in-1 Game Pack"]),
    ("md", "menacer",    ["T2 - The Arcade Game", "Terminator 2 - The Arcade Game"]),
    # ---- Sega CD / Mega-CD ----
    ("scd", "menacer",    ["Corpse Killer"]),
    ("scd", "menacer",    ["Crime Patrol"]),
    ("scd", "justifiers", ["Lethal Enforcers"]),
    ("scd", "justifiers", ["Lethal Enforcers II - Gun Fighters", "Lethal Enforcers II - The Western"]),
    ("scd", "menacer",    ["Mad Dog McCree"]),
    ("scd", "menacer",    ["Mad Dog II - The Lost Gold"]),
    ("scd", "justifiers", ["Snatcher"]),
    ("scd", "menacer",    ["Who Shot Johnny Rock?"]),
    # ---- Saturn ----
    ("sat", "virtuagun", ["Area 51"]),
    ("sat", "virtuagun", ["Chaos Control Remix"]),
    ("sat", "virtuagun", ["Crypt Killer"]),
    ("sat", "virtuagun", ["Death Crimson"]),
    ("sat", "virtuagun", ["Die Hard Trilogy"], "pad,port2"),
    ("sat", "virtuagun", ["GunBlaze-S"]),
    ("sat", "virtuagun", ["House of the Dead, The", "The House of the Dead"]),
    ("sat", "virtuagun", ["Maximum Force"]),
    ("sat", "virtuagun", ["Mechanical Violator Hakaider - Last Judgement"]),
    ("sat", "virtuagun", ["Mighty Hits"]),
    ("sat", "virtuagun", ["Policenauts"], "pad,port2"),
    ("sat", "virtuagun", ["Scud - The Disposable Assassin"]),
    ("sat", "virtuagun", ["Virtua Cop"]),
    ("sat", "virtuagun", ["Virtua Cop 2"]),
]

DATS = {
    "nes": "metadat/no-intro/Nintendo - Nintendo Entertainment System.dat",
    "sms": "metadat/no-intro/Sega - Master System - Mark III.dat",
    "md":  "metadat/no-intro/Sega - Mega Drive - Genesis.dat",
    "ps1": "metadat/redump/Sony - PlayStation.dat",
    "scd": "metadat/redump/Sega - Mega-CD - Sega CD.dat",
    "sat": "metadat/redump/Sega - Saturn.dat",
}

def norm(s):
    """Must match normTitle() in library.cpp."""
    s = s.lower()
    s = re.sub(r"\([^)]*\)|\[[^\]]*\]", " ", s)
    s = s.replace("&", " and ")
    s = s.replace("'", "")
    s = re.sub(r"[^a-z0-9]+", " ", s).strip()
    if s.endswith(" the"): s = "the " + s[:-4]
    if s.startswith("the "): s = s[4:]
    return re.sub(r"\s+", " ", s)

def parse_dat(path):
    games = []
    txt = open(path, encoding="utf-8", errors="replace").read()
    for m in re.finditer(r'game \(\s*name "([^"]*)"(.*?)\n\)', txt, re.S):
        name, body = m.group(1), m.group(2)
        crcs = re.findall(r"crc ([0-9A-Fa-f]{8})", body)
        serial = re.findall(r'serial "([^"]*)"', body)
        games.append((name, [c.upper() for c in crcs], serial))
    return games

def main():
    db, out = sys.argv[1], sys.argv[2]
    dats = {k: parse_dat(os.path.join(db, v)) for k, v in DATS.items()}
    lines = ["// Generated by tools/gen_gundb.py - do not edit by hand.",
             "// { system, gun, display title, title keys (normalised, '|' separated), crc32s ('|' separated), flags }"]
    report = []
    for entry in GAMES:
        system, gun, titles = entry[:3]
        flags = entry[3] if len(entry) > 3 else ""
        keys = sorted({norm(t) for t in titles})
        crcs, matched = set(), set()
        for name, gcrcs, serials in dats[system]:
            if norm(name) in keys:
                matched.add(name)
                if system in ("nes", "sms", "md"):
                    crcs.update(gcrcs)
        report.append(f"{system:4} {gun:10} {titles[0]:45} matches={len(matched):3} crcs={len(crcs)}")
        disp = titles[0]
        if disp.endswith(", The"): disp = "The " + disp[:-5]
        lines.append('{"%s", "%s", "%s", "%s", "%s", "%s"},' % (system, gun, disp.replace('"', '\\"'), "|".join(keys), "|".join(sorted(crcs)), flags))
    open(out, "w").write("\n".join(lines) + "\n")
    print("\n".join(report))

main()
