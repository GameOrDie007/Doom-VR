/*
** doomvr_switchgame.cpp
**
** Switch Game: every game the install has a launcher for, from inside the
** headset.
**
** Written for Doom VR from UZDoom's own dynamic
** menu interface (M_CreateMenus, CreateOptionMenuItemCommand,
** CreateListMenuItemText as the episode menu uses it).
**
** SPDX-License-Identifier: GPL-3.0-or-later
*/

#include <algorithm>
#include <cctype>
#include <chrono>
#include <string>
#include <vector>
#include "menu.h"
#include "c_dispatch.h"
#include "cmdlib.h"
#include "printf.h"
#include "fs_findfile.h"
#include "fs_filesystem.h"
#include "utf8.h"
#include "c_cvars.h"
#include "v_font.h"
#include "m_argv.h"
#include "c_bind.h"
#include "gamestate.h"
#include "doomstat.h"
#include "doomvr_mywads.h"

bool DoomVR_ModernFits(const char* file, const std::vector<std::string>& tags);	// doomvr_build.cpp

// The game being played, as Switch Game labels it: each launcher sets it, and
// the page opens on that row (zscript/doomvr/gameselect.zs).
CVAR(String, vr_current_game, "", 0)

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

/*
	The list is the .bat launchers in <install>\launchers\, not a scan for
	games: a launcher carries the IWAD, the mods and their load order and any
	switches that game needs, so switching lands in exactly what
	double-clicking that launcher does. The label is the file's name.
*/
static FString LaunchersDir()
{
	return progdir + "launchers/";
}

// The group a launcher says it belongs to - "rem DoomVR-group: Doom II" in
// its first lines, written by setup. A launcher without one is "Other".
static std::string LauncherGroup(const std::string& name)
{
	FString path = LaunchersDir() + name.c_str() + ".bat";
	FILE* f = fopen(path.GetChars(), "r");
	std::string group = "Other";
	if (f == nullptr) return group;
	char line[512];
	for (int n = 0; n < 6 && fgets(line, sizeof(line), f); ++n)
	{
		const char* tag = strstr(line, "DoomVR-group:");
		if (tag == nullptr) continue;
		std::string g = tag + 13;
		while (!g.empty() && (g.back() == '\n' || g.back() == '\r' || g.back() == ' ')) g.pop_back();
		while (!g.empty() && g.front() == ' ') g.erase(g.begin());
		if (!g.empty()) group = g;
		break;
	}
	fclose(f);
	return group;
}

/*
	My WADs: the player's own WADs and pk3s, in <install>\My WADs\. Each file
	is a row of its own in Switch Game and a piece in Build Your Own Game, on
	the game it was made for:
	  - in a folder named after a launcher (My WADs\Heretic\x.wad), that one;
	  - else by its maps: E1M1-style names on Doom, MAP01-style on Doom II
	    (also a pk3's maps\*.wad); a file with no maps (a gameplay mod) on
	    Doom II;
	  - the game's first launcher the install has: the original, then its
	    2024 re-release, then Freedoom.
	It plays as that launcher plus -file <the file>, with its own name as the
	game being played (+vr_current_game) and that game's manual in the Game
	Tome (+vr_book_game). An IWAD is not a WAD to add: it is left out.
*/
CVAR(String, vr_book_game, "", CVAR_NOSAVE)

static FString MyWadsDir() { return progdir + "My WADs/"; }

// A file that only sits at the top of a mod: the sign that a folder, or one
// folder inside an archive, is where the mod itself starts.
static bool IsModRootFile(const char* name)
{
	static const char* const kRoot[] = { "DECORATE", "ZSCRIPT", "MAPINFO", "ZMAPINFO", "KEYCONF", "GAMEINFO", "MENUDEF", "LOADACS", "SNDINFO" };
	for (const char* r : kRoot)
	{
		const size_t n = strlen(r);
		if (strnicmp(name, r, n) == 0 && (name[n] == 0 || name[n] == '.')) return true;
	}
	return false;
}

static bool IsModDir(const std::string& dir)
{
	std::vector<FileSys::FileListEntry> found;
	if (!FileSys::ScanDirectory(found, dir.c_str(), "*", true)) return false;
	for (auto& f : found) if (!f.isDirectory && IsModRootFile(f.FileName.c_str())) return true;
	return false;
}

// "X-Extras" beside "X": its add-on, loaded with it. Any other "X-Something"
// beside "X" (DoomRPG-RLArsenal: it needs another mod) is left for the player
// to add; a release's folder carries a dozen of those.
static bool IsAddOnOf(const std::string& name, const std::string& base)
{
	return name.size() > base.size() + 1 && name[base.size()] == '-' && strnicmp(name.c_str(), base.c_str(), base.size()) == 0;
}
static bool IsExtrasOf(const std::string& name, const std::string& base)
{
	return IsAddOnOf(name, base) && stricmp(name.c_str() + base.size() + 1, "Extras") == 0;
}

static bool LauncherExists(const std::string& name)
{
	return !name.empty() && FileExists(LaunchersDir() + name.c_str() + ".bat");
}

/*
	Saves by game. The engine keeps them by the kind of game and the IWAD's
	file name, so two versions of one game (Heretic and Heretic (2025), Doom II
	and Doom II (2024)) shared a list, and the other version's saves did not
	load. A save now carries the game's own name ("DoomVR Game", g_game.cpp)
	and only that game lists it. One with no name (saved before this), or whose
	game is no longer here (renamed, built again under another name), still
	shows: a save must never look lost.
*/
bool DoomVR_SaveIsThisGames(const FString& game)
{
	if (game.IsEmpty() || strlen(*vr_current_game) == 0 || game.CompareNoCase(*vr_current_game) == 0) return true;
	if (LauncherExists(game.GetChars())) return false;
	// The player's own (My WADs) have no launcher: looked up once a game.
	static FString askedIn;
	static std::vector<DoomVRMyWad> mine;
	if (askedIn.Compare(*vr_current_game) != 0) { mine = DoomVR_MyWads(); askedIn = *vr_current_game; }
	for (auto& w : mine) if (game.CompareNoCase(w.label.c_str()) == 0) return false;
	return true;
}

// The rotating autosaves and quicksaves, one set a game: by number alone, the
// other version's were written over.
FString DoomVR_SlotName(const char* kind, int slot)
{
	FString name = FStringf("%s%02d", kind, slot);
	if (strlen(*vr_current_game) > 0) name << ' ' << *vr_current_game;
	// A dot would pass for the file's extension, and the save would never list.
	name.ReplaceChars("./\\:*?\"<>|", '_');
	return name;
}

// Its maps - "doom1" (ExMy), "doom2" (MAPxx), "" (none) or "iwad" - and what
// it brings of its own (DoomVRMyWad::tags), from its directory alone.
static std::string MyWadScan(const std::string& path, std::vector<std::string>& tags, std::vector<std::string>* unpack = nullptr)
{
	const bool isDir = DirExists(path.c_str());
	if (!isDir)
	{
		FILE* f = fopen(path.c_str(), "rb");
		if (f == nullptr) return "";
		char head[4] = {};
		const bool iwad = fread(head, 1, 4, f) == 4 && memcmp(head, "IWAD", 4) == 0;
		fclose(f);
		if (iwad) return "iwad";
	}
	auto res = isDir ? FResourceFile::OpenDirectory(path.c_str()) : FResourceFile::OpenResourceFile(path.c_str(), true);
	if (res == nullptr) return "";
	// A mod zipped one folder too high (a release's folder, GitHub's zip) has
	// nothing at its top for the game to read: it loads, does nothing, and the
	// player gets the plain game. Its real top is one folder down.
	std::vector<std::string> inner;
	if (!isDir)
	{
		// The folders nearest the top that hold such a file: one down, or two
		// in a zip that wraps everything in one more folder (GitHub's). A
		// folder the game itself reads (filter\, actors\...) is the mod's own.
		static const char* const kGameFolders[] = { "acs", "actors", "brightmaps", "filter", "flats", "fonts", "graphics", "hires", "maps", "materials", "models",
			"music", "patches", "scripts", "shaders", "sounds", "sprites", "textures", "voices", "voxels", "zscript" };
		bool top = false;
		int nearest = 3;
		for (uint32_t i = 0; i < res->EntryCountU() && !top; ++i)
		{
			const char* full = res->getName(i);
			if (full == nullptr) continue;
			const char* slash = strrchr(full, '/');
			if (slash == nullptr) { top = IsModRootFile(full); continue; }
			if (!IsModRootFile(slash + 1)) continue;
			const std::string folder(full, slash - full);
			const int depth = 1 + int(std::count(folder.begin(), folder.end(), '/'));
			const std::string first = folder.substr(0, folder.find('/'));
			if (depth > nearest || std::any_of(std::begin(kGameFolders), std::end(kGameFolders), [&](const char* g) { return stricmp(g, first.c_str()) == 0; })) continue;
			if (depth < nearest) { inner.clear(); nearest = depth; }
			if (std::find(inner.begin(), inner.end(), folder) == inner.end()) inner.push_back(folder);
		}
		if (top) inner.clear();
		std::sort(inner.begin(), inner.end());
		std::vector<std::string> kept;
		for (auto& n : inner)
		{
			const bool addOn = std::any_of(inner.begin(), inner.end(), [&](const std::string& b) { return IsAddOnOf(n, b); });
			const bool extras = std::any_of(inner.begin(), inner.end(), [&](const std::string& b) { return IsExtrasOf(n, b); });
			if (!addOn || extras) kept.push_back(n);
		}
		inner = kept;
		if (unpack != nullptr) *unpack = inner;
	}
	static const char* const kMonsters[] = {
		"POSS", "SPOS", "CPOS", "TROO", "SARG", "HEAD", "SKUL", "BOSS", "BOS2", "PAIN", "SKEL", "FATT", "BSPI", "CYBR", "SPID", "VILE", "SSWV", "KEEN",
		"IMPX", "KNIG", "WZRD", "MUMM", "BEAS", "CLNK", "SNKE", "MNTR", "SRCR", "SOR2",
		"ETTN", "CENT", "DEMN", "DEM2", "SERP", "WRTH", "BISH", "FDMN", "ICEY", "SORC", "KORX", "DRAG" };
	static const char* const kWeapons[] = { "PISG", "SHTG", "SHT2", "CHGG", "MISG", "PLSG", "BFGG", "SAWG" };
	auto isOne = [](const char* n, const char* const* list, size_t count) {
		for (size_t i = 0; i < count; ++i) if (strnicmp(n, list[i], 4) == 0) return true;
		return false;
	};
	auto tag = [&tags](const char* t) { if (std::find(tags.begin(), tags.end(), t) == tags.end()) tags.push_back(t); };
	std::string kind;
	std::vector<std::string> monsters;
	bool inSprites = false;
	for (uint32_t i = 0; i < res->EntryCountU(); ++i)
	{
		const char* full = res->getName(i);
		if (full == nullptr) continue;
		if (!inner.empty())
		{
			const char* in = nullptr;
			for (auto& n : inner)
				if (strnicmp(full, n.c_str(), n.size()) == 0 && full[n.size()] == '/') in = full + n.size() + 1;
			if (in == nullptr) continue;
			full = in;
		}
		const char* slash = strrchr(full, '/');
		const char* base = slash ? slash + 1 : full;
		// A sprite: between a WAD's S_START and S_END, or under a pk3's sprites\.
		if (!stricmp(full, "S_START") || !stricmp(full, "SS_START")) { inSprites = true; continue; }
		if (!stricmp(full, "S_END") || !stricmp(full, "SS_END")) { inSprites = false; continue; }
		const bool sprite = (inSprites && slash == nullptr) || strnicmp(full, "sprites/", 8) == 0;
		if (sprite && strlen(base) >= 4)
		{
			if (isOne(base, kMonsters, countof(kMonsters)) && std::none_of(monsters.begin(), monsters.end(), [&](const std::string& m) { return strnicmp(m.c_str(), base, 4) == 0; }))
				monsters.push_back(std::string(base, 4));
			if (isOne(base, kWeapons, countof(kWeapons))) tag("ownweapons");
		}
		if (!strnicmp(full, "DECORATE", 8) || !strnicmp(full, "ZSCRIPT", 7) || !strnicmp(full, "DEHACKED", 8)) tag("ownactors");
		// A mod Doom VR has its own guns for (FitPack): known by its own script files.
		if (!stricmp(full, "zscript/system/zeventhandlers.zsc") || !stricmp(full, "zscript/player/zweaponsbase.zsc")) tag("fit:doominfinite");
		// MyHouse (myhouse.pk3): its own WADs inside, its Smooth guns replace Doom's.
		if (!stricmp(full, "mirrorvile.wad") || !stricmp(full, "house.wad")) tag("fit:myhouse");
		if (!strnicmp(full, "TEXTURE1", 8) || !strnicmp(full, "TEXTURE2", 8) || !strnicmp(full, "TEXTURES", 8) || !stricmp(full, "P_START") || !stricmp(full, "PP_START") || !stricmp(full, "TX_START")
		    || !strnicmp(full, "patches/", 8) || !strnicmp(full, "flats/", 6) || !strnicmp(full, "textures/", 9)) tag("owntextures");
		if ((slash == nullptr && (!strnicmp(full, "D_", 2) || !stricmp(full, "MUSINFO"))) || !strnicmp(full, "music/", 6)) tag("ownmusic");
		if ((slash == nullptr && (!strnicmp(full, "DS", 2) || !stricmp(full, "SNDINFO"))) || !strnicmp(full, "sounds/", 7)) tag("ownsounds");
		// Its maps: a WAD's map lumps, a pk3's maps\<name>.wad.
		if (!kind.empty()) continue;
		const char* n = full;
		if (strnicmp(n, "maps/", 5) == 0) n += 5;
		else if (slash != nullptr) continue;
		if ((n[0] == 'E' || n[0] == 'e') && isdigit((unsigned char)n[1]) && (n[2] == 'M' || n[2] == 'm') && isdigit((unsigned char)n[3]) && (n[4] == 0 || n[4] == '.'))
			kind = "doom1";
		else if (strnicmp(n, "MAP", 3) == 0 && isdigit((unsigned char)n[3]) && isdigit((unsigned char)n[4]) && (n[5] == 0 || n[5] == '.'))
			kind = "doom2";
	}
	delete res;
	if (monsters.size() >= 3) tag("ownmonsters");
	else if (!monsters.empty()) tag("somemonsters");
	if (kind.empty() && std::find(tags.begin(), tags.end(), "ownactors") != tags.end()) tag("gameplay");
	return kind;
}

/*
	Games the game finds itself: an original game's IWAD put in wads\ or My
	WADs\ after Setup ran - on a headset, copied there straight from a PC,
	where no Setup runs - gets the launcher Setup would have written for it:
	the game, with its Modern VR style from Build Your Own Game's catalogue on
	Setup's own rules, and a place in Build Your Own Game. Only the games Setup
	plays from one IWAD alone. Setup run again rewrites these launchers with
	everything it makes from the games (hands' skins, held weapons, covers).

	Which game an IWAD is: the lumps UZDoom's own iwadinfo.txt names for it.
*/
struct FoundGame { const char* name; const char* group; const char* tags; };

static const FoundGame* IwadGame(const std::string& path)
{
	FILE* f = fopen(path.c_str(), "rb");
	if (f == nullptr) return nullptr;
	char head[4] = {};
	const bool iwad = fread(head, 1, 4, f) == 4 && memcmp(head, "IWAD", 4) == 0;
	fclose(f);
	if (!iwad) return nullptr;
	auto res = FResourceFile::OpenResourceFile(path.c_str(), true);
	if (res == nullptr) return nullptr;
	std::vector<std::string> lumps;
	for (uint32_t i = 0; i < res->EntryCountU(); ++i)
	{
		const char* n = res->getName(i);
		if (n == nullptr || strchr(n, '/') != nullptr) continue;
		std::string u = n;
		const size_t dot = u.find('.');
		if (dot != std::string::npos) u.resize(dot);
		for (auto& c : u) c = char(toupper((unsigned char)c));
		lumps.push_back(u);
	}
	delete res;
	auto in = [&lumps](std::initializer_list<const char*> names) {
		for (const char* n : names) if (std::find(lumps.begin(), lumps.end(), n) == lumps.end()) return false;
		return true;
	};
	// A game in Doom's own format: Doom 64's remaster (DOOM64.WAD) is an IWAD
	// with MAP01 too, but its maps are packed whole and it has no PNAMES.
	if (!in({ "PNAMES", "LINEDEFS" })) return nullptr;
	static const FoundGame kDoom = { "Doom", "Doom", "doom doom1" }, kDoom2 = { "Doom II", "Doom II", "doom doom2" },
		kTnt = { "Final Doom - TNT", "Final Doom", "doom finaldoom" }, kPlutonia = { "Final Doom - Plutonia", "Final Doom", "doom finaldoom" },
		kHeretic = { "Heretic", "Heretic", "heretic" }, kHexen = { "Hexen", "Hexen", "hexen" },
		kStrife = { "Strife", "Strife", "" }, kSve = { "Strife - Veteran Edition", "Strife", "" };
	// The free games are Setup's own (it fetches them), and the shareware and
	// add-on IWADs are not games of their own here.
	for (const char* free : { "FREEDOOM", "FREEDM", "HACX-R", "HACX-E", "BLASPHEM", "CYCLA1", "SQU-IWAD", "SQU-SWE1" })
		if (in({ free })) return nullptr;
	if (in({ "MAP35", "I_RELB", "FXAA_F" })) return &kSve;
	if (in({ "MAP01", "MAP33", "ENDSTRF" })) return &kStrife;
	if (in({ "TITLE", "MAP01", "MAP40", "WINNOWR" })) return &kHexen;
	if (in({ "E1M1", "E2M1", "TITLE", "MUS_E1M1" })) return &kHeretic;
	if (in({ "MAP01", "REDTNT2" })) return &kTnt;
	if (in({ "MAP01", "CAMO1" })) return &kPlutonia;
	if (in({ "MAP01" }) && !in({ "TITLE" })) return &kDoom2;
	if (in({ "E1M1", "E2M1", "E3M1" }) && !in({ "TITLE" })) return &kDoom;
	return nullptr;
}

static void AddFoundGames()
{
	struct Where { FString dir; const char* ref; bool deep; };
	const Where where[] = { { progdir + "wads/", "wads", false }, { MyWadsDir(), "My WADs", true } };
	std::vector<std::string> done;
	for (auto& w : where)
	{
		std::vector<FileSys::FileListEntry> found;
		if (!FileSys::ScanDirectory(found, w.dir.GetChars(), "*", !w.deep)) continue;
		std::sort(found.begin(), found.end(), [](const auto& a, const auto& b) { return stricmp(a.FilePathRel.c_str(), b.FilePathRel.c_str()) < 0; });
		for (auto& f : found)
		{
			if (f.isDirectory) continue;
			const size_t dot = f.FileName.find_last_of('.');
			if (dot == std::string::npos || stricmp(f.FileName.c_str() + dot, ".wad") != 0) continue;
			const FoundGame* g = IwadGame(f.FilePath);
			if (g == nullptr || LauncherExists(g->name)) continue;
			if (std::find(done.begin(), done.end(), g->name) != done.end()) continue;
			done.push_back(g->name);
			std::string rel = f.FilePathRel;
			for (auto& c : rel) if (c == '/') c = '\\';
			const std::string file = std::string("%~dp0..\\") + w.ref + "\\" + rel;
			std::vector<std::string> tags;
			for (const char* t = g->tags; *t; )
			{
				const char* e = strchr(t, ' ');
				if (e == nullptr) e = t + strlen(t);
				if (e > t) tags.emplace_back(t, e);
				t = *e ? e + 1 : e;
			}
			std::string launch = "-iwad \"" + file + "\"";
			const std::string own = launch;
			const auto modern = DoomVR_ModernForTags(tags);
			for (auto& m : modern) launch += " -modern \"" + m + "\"";
			// Setup's LauncherText, word for word but the line saying who wrote it.
			FString bat;
			bat.Format("@echo off\r\n"
			           "rem DoomVR - %s. Written by Doom VR, which found %s\\%s; SETUP.bat run again rewrites this.\r\n"
			           "rem DoomVR-group: %s\r\n"
			           "pushd \"%%~dp0..\"\r\n"
			           "if exist \"log-doomvr.txt\" move /y \"log-doomvr.txt\" \"log-doomvr.prev.txt\" >nul\r\n"
			           "if exist \"log-doomvr-shutdown.txt\" move /y \"log-doomvr-shutdown.txt\" \"log-doomvr-shutdown.prev.txt\" >nul\r\n"
			           ".\\uzdoom.exe %s -config \"%%~dp0..\\doomvr.ini\" +vid_preferbackend 0 +vid_fullscreen 1 +vr_mode 20 +vr_current_game \"%s\" +logfile doomvr -file %%*\r\n",
			           g->name, w.ref, rel.c_str(), g->group, launch.c_str(), g->name);
			const FString path = LaunchersDir() + g->name + ".bat";
			FILE* o = fopen(path.GetChars(), "wb");
			const bool wrote = o != nullptr && fwrite(bat.GetChars(), 1, bat.Len(), o) == bat.Len();
			if (o != nullptr) fclose(o);
			if (!wrote) { Printf("DoomVR: found %s (%s\\%s) but could not write its launcher\n", g->name, w.ref, rel.c_str()); continue; }
			const bool base = strcmp(g->group, "Strife") != 0 && DoomVR_AddBuildBase(g->name, tags, own);
			Printf(PrintFlag(PRINT_HIGH | PRINT_NONOTIFY), "DoomVR: found %s in %s\\%s - wrote its launcher (%u Modern add-ons)%s\n",
			       g->name, w.ref, rel.c_str(), unsigned(modern.size()), base ? ", and it is in Build Your Own Game" : "");
		}
	}
}

std::vector<DoomVRMyWad> DoomVR_MyWads()
{
	std::vector<DoomVRMyWad> out;
	std::vector<FileSys::FileListEntry> found;
	if (!FileSys::ScanDirectory(found, MyWadsDir().GetChars(), "*", false)) return out;
	std::sort(found.begin(), found.end(), [](const auto& a, const auto& b) { return stricmp(a.FilePathRel.c_str(), b.FilePathRel.c_str()) < 0; });
	// A mod left as a folder is one row, the folder itself: the game reads a
	// folder as it reads a pk3. What is inside it is the mod's own, not rows -
	// its maps\*.wad used to come up, and played as the plain game.
	auto relOf = [](const FileSys::FileListEntry& f) { std::string r = f.FilePathRel; for (auto& c : r) if (c == '\\') c = '/'; return r; };
	auto parentOf = [](const std::string& rel) { const size_t s = rel.find_last_of('/'); return s == std::string::npos ? std::string() : rel.substr(0, s); };
	auto nameOf = [](const std::string& rel) { const size_t s = rel.find_last_of('/'); return s == std::string::npos ? rel : rel.substr(s + 1); };
	std::vector<std::string> modDirs;
	auto inMod = [&](const std::string& rel) {
		return std::any_of(modDirs.begin(), modDirs.end(), [&](const std::string& d) { return rel.compare(0, d.size() + 1, d + "/") == 0; });
	};
	for (auto& f : found)
		if (f.isDirectory && !inMod(relOf(f)) && IsModDir(f.FilePath)) modDirs.push_back(relOf(f));
	for (auto& f : found)
	{
		const std::string fileRel = relOf(f);
		if (inMod(fileRel)) continue;
		const bool isMod = f.isDirectory && std::find(modDirs.begin(), modDirs.end(), fileRel) != modDirs.end();
		if (f.isDirectory && !isMod) continue;
		std::string ext;
		if (!isMod)
		{
			ext = f.FileName.substr(f.FileName.find_last_of('.') == std::string::npos ? f.FileName.size() : f.FileName.find_last_of('.'));
			for (auto& c : ext) c = char(tolower((unsigned char)c));
			if (ext != ".wad" && ext != ".pk3" && ext != ".pk7" && ext != ".zip") continue;
		}
		DoomVRMyWad w;
		w.path = f.FilePath;
		if (isMod)
		{
			// Beside its base mod, an add-on folder is not a game of its own.
			const std::string name = nameOf(fileRel), parent = parentOf(fileRel);
			if (std::any_of(modDirs.begin(), modDirs.end(), [&](const std::string& d) { return parentOf(d) == parent && IsAddOnOf(name, nameOf(d)); })) continue;
			for (auto& g : found)
			{
				const std::string rel = relOf(g);
				if (g.isDirectory && parentOf(rel) == parent && IsExtrasOf(nameOf(rel), name) && std::find(modDirs.begin(), modDirs.end(), rel) != modDirs.end())
					w.more.push_back(g.FilePath);
			}
		}
		const std::string kind = MyWadScan(w.path, w.tags, &w.unpack);
		for (auto& m : w.more)
		{
			std::vector<std::string> extra;
			MyWadScan(m, extra);
			for (auto& t : extra) if (std::find(w.tags.begin(), w.tags.end(), t) == w.tags.end()) w.tags.push_back(t);
		}
		if (kind == "iwad")
		{
			// Said once a run: this list is read several times while the menus are built.
			static std::vector<std::string> said;
			if (std::find(said.begin(), said.end(), f.FilePathRel) == said.end())
			{
				said.push_back(f.FilePathRel);
				Printf("DoomVR: My WADs: %s is a game's IWAD, not a WAD to add - an original game gets its own row instead\n", f.FilePathRel.c_str());
			}
			continue;
		}
		w.maps = !kind.empty();
		w.kind = kind == "doom1" ? "doom1" : "doom2";
		// Its folder, when that is a launcher's name.
		std::string rel = f.FilePathRel;
		for (auto& c : rel) if (c == '\\') c = '/';
		const size_t slash = rel.find('/');
		if (slash != std::string::npos && LauncherExists(rel.substr(0, slash))) w.launcher = rel.substr(0, slash);
		else
		{
			static const char* const kDoom1[] = { "Doom", "Doom (2024 re-release)", "Freedoom Phase 1" };
			static const char* const kDoom2[] = { "Doom II", "Doom II (2024 re-release)", "Freedoom Phase 2" };
			for (const char* n : (w.kind == "doom1" ? kDoom1 : kDoom2)) if (LauncherExists(n)) { w.launcher = n; break; }
		}
		if (w.launcher.empty()) { Printf("DoomVR: My WADs: no game here to play %s on - left out\n", f.FilePathRel.c_str()); continue; }
		// Its name, unless a launcher or another of these already has it.
		std::string label = f.FileName.substr(0, f.FileName.size() - ext.size());
		std::string tryLabel = label;
		for (int n = 2; LauncherExists(tryLabel) || std::any_of(out.begin(), out.end(), [&](const DoomVRMyWad& o) { return stricmp(o.label.c_str(), tryLabel.c_str()) == 0; }); ++n)
			tryLabel = label + " (" + std::to_string(n) + ")";
		w.label = tryLabel;
		out.push_back(w);
	}
	return out;
}

std::vector<std::string> DoomVR_MyWadFiles(const DoomVRMyWad& w)
{
	std::vector<std::string> files;
	if (w.unpack.empty())
	{
		files.push_back(w.path);
		files.insert(files.end(), w.more.begin(), w.more.end());
		return files;
	}
	// Beside My WADs, not in it: never a row, never in a save backup.
	const std::string root = std::string((progdir + "My WADs unpacked/").GetChars()) + w.label + "/";
	const std::string mark = root.substr(0, root.size() - 1) + ".txt";
	long size = 0;
	if (FILE* a = fopen(w.path.c_str(), "rb")) { fseek(a, 0, SEEK_END); size = ftell(a); fclose(a); }
	long done = -1;
	if (FILE* m = fopen(mark.c_str(), "rb")) { if (fscanf(m, "%ld", &done) != 1) done = -1; fclose(m); }
	for (auto& n : w.unpack) files.push_back(root + n);
	if (done == size) return files;
	auto res = FResourceFile::OpenResourceFile(w.path.c_str(), true);
	if (res == nullptr) { files.assign(1, w.path); return files; }
	Printf(PrintFlag(PRINT_HIGH | PRINT_NONOTIFY), "DoomVR: My WADs: %s has the mod one folder down; unpacking it\n", w.label.c_str());
	bool ok = true;
	for (uint32_t i = 0; i < res->EntryCountU() && ok; ++i)
	{
		const char* full = res->getName(i);
		if (full == nullptr) continue;
		if (std::none_of(w.unpack.begin(), w.unpack.end(), [&](const std::string& n) { return strnicmp(full, n.c_str(), n.size()) == 0 && full[n.size()] == '/'; })) continue;
		const std::string out = root + full;
		CreatePath(out.substr(0, out.find_last_of('/')).c_str());
		auto data = res->Read(i);
		FILE* o = fopen(out.c_str(), "wb");
		ok = o != nullptr;
		if (o != nullptr) { ok = fwrite(data.data(), 1, data.size(), o) == data.size(); fclose(o); }
	}
	delete res;
	if (!ok) { Printf("DoomVR: My WADs: could not unpack %s\n", w.label.c_str()); files.assign(1, w.path); return files; }
	if (FILE* m = fopen(mark.c_str(), "wb")) { fprintf(m, "%ld\n", size); fclose(m); }
	return files;
}

static const DoomVRMyWad* FindMyWad(const std::vector<DoomVRMyWad>& all, const char* label)
{
	for (auto& w : all) if (stricmp(w.label.c_str(), label) == 0) return &w;
	return nullptr;
}

static std::vector<std::string> FindLaunchers()
{
	std::vector<FileSys::FileListEntry> found;
	std::vector<std::string> names;
	if (FileSys::ScanDirectory(found, LaunchersDir().GetChars(), "*.bat", true))
	{
		for (auto& f : found)
		{
			if (f.isDirectory) continue;
			std::string n = f.FileName;
			if (n.size() > 4) n.resize(n.size() - 4);
			names.push_back(n);
		}
	}
	std::sort(names.begin(), names.end(), [](const std::string& a, const std::string& b) {
		return stricmp(a.c_str(), b.c_str()) < 0;
	});
	return names;
}

/*
	Our rows on the main menu itself: Switch Game and Multiplayer just above
	Quit, Game Or Die Options right under Options. Added here, after every
	MENUDEF is parsed, because a mod that brings its own main menu replaces
	the whole definition and a row written in MENUDEF would vanish with it.

	It is a text row in the menu's own font and colors, like the text rows
	Heretic and Hexen already use; what is below moves down one line to make
	room. A main menu with no Quit row (a mod's own design) is left alone: false,
	and the rows go under Options instead.

	A mod's menu with no room at the bottom for one more row (Brutal Doom's:
	its rows already reach the bottom in the re-release's taller font, Quit
	half cut off) is drawn smaller, all of it - the logo too - by the same
	amount and still centered, until its last row fits; the same for a row too
	long for its right edge. A menu that had room is left exactly as it was.
*/
static bool AddToMainMenu(FName menuName, FName ours = "DoomVRSwitchGame", const char* label = "Switch Game", int hotkey = 'w', FName under = NAME_None)
{
	DMenuDescriptor** menu = MenuDescriptors.CheckKey(menuName);
	if (menu == nullptr || *menu == nullptr || !(*menu)->IsKindOf(RUNTIME_CLASS(DListMenuDescriptor))) return false;
	auto ld = static_cast<DListMenuDescriptor*>(*menu);

	const FName quitMenu("QuitMenu");
	int quit = -1, at = -1;		// at: the row ours takes the place of
	for (unsigned i = 0; i < ld->mItems.Size(); ++i)
	{
		if (ld->mItems[i]->mAction == ours) return true; // already there
		if (ld->mItems[i]->mAction == quitMenu) quit = int(i);
		if (under != NAME_None && ld->mItems[i]->mAction == under) at = int(i) + 1;
	}
	if (quit < 0 || ld->mFont == nullptr) return false;
	if (at < 0 || at > quit) at = quit;

	const double x = ld->mItems[at]->mXpos, y = ld->mItems[at]->mYpos, foot0 = ld->mItems[quit]->mYpos;
	const int step = ld->mLinespacing > 0 ? ld->mLinespacing : 16;
	const int height = ld->mVirtHeight > 0 ? ld->mVirtHeight : 200;
	const int over = int(ceil(x)) + ld->mFont->StringWidth(label) + 4 - (ld->mVirtWidth > 0 ? ld->mVirtWidth : 320);
	const bool room = foot0 + 2 * step <= height && over <= 0;

	for (unsigned i = unsigned(at); i < ld->mItems.Size(); ++i)
		if (ld->mItems[i]->mYpos >= y) ld->mItems[i]->mYpos += step;
	DMenuItemBase* it = CreateListMenuItemText(x, y, step, hotkey, label, ld->mFont,
	                                           ld->mFontColor, ld->mFontColor2, ours, 0);
	ld->mItems.Insert(unsigned(at), it);
	GC::WriteBarrier(ld, it);
	if (ld->mSelectedItem >= at) ++ld->mSelectedItem;
	if (room) return true;

	// No room: the menu's own size, or the 320x200 of a "clean" one, becomes a
	// taller one of the same shape - its lowest row's foot a little above the
	// bottom - with the rows moved right by half the width it gained.
	const bool clean = ld->mVirtWidth <= 0 || ld->mVirtHeight <= 0;
	const int w0 = clean ? 320 : ld->mVirtWidth, h0 = clean ? 200 : ld->mVirtHeight;
	double foot = 0;
	for (auto item : ld->mItems)
		if (item->mAction != NAME_None && item->mYpos + ld->mFont->GetHeight() > foot) foot = item->mYpos + ld->mFont->GetHeight();
	// Too long: half of what the width gains is on that side.
	const int need = foot0 + 2 * step <= height ? h0 : (std::max)(int(ceil(foot)) + 4, h0);
	const int w = (std::max)(int(ceil(double(w0) * need / h0)), over > 0 ? w0 + 2 * over : 0);
	const int h = int(ceil(double(h0) * w / w0));
	if (h <= h0) return true;
	const double dx = (w - w0) / 2., dy = (h - need) / 2.;
	for (auto item : ld->mItems) { item->mXpos += dx; item->mYpos += dy; }
	if (ld->mWLeft > 0) ld->mWLeft += int(dx);
	if (ld->mWRight > 0) ld->mWRight += int(dx);
	ld->mVirtWidth = w;
	ld->mVirtHeight = h;
	Printf(PrintFlag(PRINT_HIGH | PRINT_NONOTIFY), "DoomVR: %s drawn at %d%% to fit %s\n", menuName.GetChars(), int(100. * h0 / h + 0.5), label);
	return true;
}

// A main menu that could not take our rows: first in Doom's Options, where a
// player of that mod can still reach them.
static void AddToOptions(FName ours, const char* label)
{
	for (FName name : { FName("OptionsMenu"), FName("OptionsMenuSimple") })
	{
		DMenuDescriptor** menu = MenuDescriptors.CheckKey(name);
		if (menu == nullptr || *menu == nullptr || !(*menu)->IsKindOf(RUNTIME_CLASS(DOptionMenuDescriptor))) continue;
		auto options = static_cast<DOptionMenuDescriptor*>(*menu);
		auto row = CreateOptionMenuItemSubmenu(label, ours, 0);
		options->mItems.Insert(0, row);
		GC::WriteBarrier(options, row);
	}
}

/*
	The picker Doom VR starts with: the Doom VR shortcut
	passes +vr_open_picker 1, and Switch Game opens as soon as the title is up,
	on Doom, the original, every time. The
	game played last is noted once play has begun in it - a level, not the
	title's demos - for the log.
*/
CVAR(String, vr_last_game, "", CVAR_ARCHIVE | CVAR_GLOBALCONFIG)
CVAR(Bool, vr_open_picker, false, 0)

void DoomVR_SwitchGameTick()
{
	if (gamestate == GS_LEVEL && !demoplayback && strlen(*vr_current_game) > 0 && stricmp(*vr_last_game, *vr_current_game) != 0)
		vr_last_game = *vr_current_game;
	if (vr_open_picker && menuactive == MENU_Off && (gamestate == GS_DEMOSCREEN || gamestate == GS_TITLELEVEL || gamestate == GS_LEVEL))
	{
		vr_open_picker = false;
		M_StartControlPanel(false);
		M_SetMenu("DoomVRSwitchGame");
		Printf(PrintFlag(PRINT_HIGH | PRINT_NONOTIFY), "DoomVR: the game picker is up (last played: %s)\n", strlen(*vr_last_game) ? *vr_last_game : "none yet");
	}
}

void DoomVR_BuildBuildMenu();

/*
	A mod's own keys, in the menu. A mod like DoomRPG does everything through
	keys it names in KEYCONF (its menu, its shop, its skills) and a player in a
	headset has no keyboard: without this the mod runs and looks like the plain
	game. The page lists what the mod names; a row closes the menu and does it.
	A held key (+user1) cannot be a row: it still takes a button, in Customize
	Controls. A My WADs game also gets the page on the main menu, where its
	player will look; the games we ship keep the main menu they were tested with.
*/
CCMD(vr_modkey)
{
	if (argv.argc() < 3) { Printf("vr_modkey <section> <row>\n"); return; }
	const unsigned s = unsigned(atoi(argv[1])), a = unsigned(atoi(argv[2]));
	if (s >= KeySections.Size() || a >= KeySections[s].mActions.Size()) return;
	M_ClearMenus();
	AddCommandString(KeySections[s].mActions[a].mAction.GetChars());
}

static bool gModKeys = false;

// Game Or Die Options has a row for the page, on Controls, in a game with one.
bool DoomVR_HasModKeys()
{
	return gModKeys;
}

static void DoomVR_BuildModKeysMenu()
{
	gModKeys = false;
	DMenuDescriptor** menu = MenuDescriptors.CheckKey("DoomVRModKeys");
	if (menu == nullptr || *menu == nullptr || !(*menu)->IsKindOf(RUNTIME_CLASS(DOptionMenuDescriptor))) return;
	auto desc = static_cast<DOptionMenuDescriptor*>(*menu);
	desc->mItems.Clear();
	int rows = 0;
	bool held = false;
	FString first;
	for (unsigned s = 0; s < KeySections.Size(); ++s)
	{
		bool header = false;
		for (unsigned a = 0; a < KeySections[s].mActions.Size(); ++a)
		{
			auto& act = KeySections[s].mActions[a];
			if (act.mAction[0] == '+') { held = true; continue; }
			if (!header)
			{
				if (rows > 0) desc->mItems.Push(CreateOptionMenuItemStaticText(" "));
				desc->mItems.Push(CreateOptionMenuItemStaticText(KeySections[s].mTitle.GetChars(), 1));
				if (first.IsEmpty()) first = KeySections[s].mTitle;
				header = true;
			}
			FString cmd;
			cmd.Format("vr_modkey %u %u", s, a);
			desc->mItems.Push(CreateOptionMenuItemCommand(act.mTitle.GetChars(), cmd.GetChars(), true));
			++rows;
		}
	}
	if (held)
	{
		desc->mItems.Push(CreateOptionMenuItemStaticText(" "));
		desc->mItems.Push(CreateOptionMenuItemStaticText("Keys you hold down go on a button: Customize Controls"));
	}
	gModKeys = rows > 0;
	if (rows == 0) return;
	bool myWad = false;
	for (int i = 1; i < Args->NumArgs(); ++i) if (stricmp(Args->GetArg(i), "+vr_book_game") == 0) myWad = true;
	if (myWad)
	{
		// Its own name on the row: "Doom RPG", as the player knows it.
		AddToMainMenu("MainMenu", "DoomVRModKeys", first.GetChars(), 'k');
		AddToMainMenu("MainMenuTextOnly", "DoomVRModKeys", first.GetChars(), 'k');
	}
	Printf(PrintFlag(PRINT_HIGH | PRINT_NONOTIFY), "DoomVR: this game's own keys: %d rows, under \"%s\"\n", rows, first.GetChars());
}

// Called from M_CreateMenus, after every MENUDEF has been parsed - so a mod
// that brings its own menus cannot leave this page empty.
// The simple Options menu (UZDoom's own, m_simpleoptions) by default: the full
// one is one row away inside it, and the full list overwhelms in a headset.
// Switched on once per ini, so a player who then turns it off keeps it off.
EXTERN_CVAR(Bool, m_simpleoptions)
CVAR(Bool, vr_simple_options_set, false, CVAR_ARCHIVE | CVAR_GLOBALCONFIG)

void DoomVR_BuildMultiplayerMenus();	// doomvr_multiplayer.cpp

void DoomVR_BuildSwitchGameMenu()
{
	if (!vr_simple_options_set)
	{
		m_simpleoptions = true;
		vr_simple_options_set = true;
	}
	const bool switchRow = AddToMainMenu("MainMenu");
	AddToMainMenu("MainMenuTextOnly");
	AddToMainMenu("MainMenu", "DoomVRMultiplayer", "Multiplayer", 'm');
	AddToMainMenu("MainMenuTextOnly", "DoomVRMultiplayer", "Multiplayer", 'm');
	DoomVR_BuildMultiplayerMenus();
	DoomVR_BuildModKeysMenu();
	const bool optionsRow = AddToMainMenu("MainMenu", "DoomVRGameOrDieMenu", "Game Or Die Options", 'd', "OptionsMenu");
	AddToMainMenu("MainMenuTextOnly", "DoomVRGameOrDieMenu", "Game Or Die Options", 'd', "OptionsMenu");
	if (!switchRow) AddToOptions("DoomVRSwitchGame", "Switch Game");
	if (!optionsRow) AddToOptions("DoomVRGameOrDieMenu", "Game Or Die Options");
	if (!switchRow || !optionsRow)
		Printf(PrintFlag(PRINT_HIGH | PRINT_NONOTIFY), "DoomVR: this game's own main menu has no Quit row: Game Or Die Options and Switch Game are under Options\n");
	AddFoundGames();	// before Build Your Own Game reads the catalogue, and before the list
	DoomVR_BuildBuildMenu();

	DMenuDescriptor** menu = MenuDescriptors.CheckKey("DoomVRSwitchGame");
	if (menu == nullptr || *menu == nullptr || !(*menu)->IsKindOf(RUNTIME_CLASS(DOptionMenuDescriptor))) return;
	auto desc = static_cast<DOptionMenuDescriptor*>(*menu);
	// The page's own rows (the style, its restart) go to the bottom, below
	// every game: at the top of the picker a point or a stick nudge changed the
	// style by accident.
	// Moved once every row is in, in place: no allocation while a row is out
	// of the menu's own list, which the garbage collector sees.
	struct StyleRowsLast
	{
		DOptionMenuDescriptor* d; unsigned n;
		~StyleRowsLast()
		{
			if (n == 0) return;
			d->mItems.Push(CreateOptionMenuItemStaticText(" "));
			// Build Your Own Game, for whoever wants it; the builds made there are
			// the first group at the top.
			if (FileExists(LaunchersDir() + "_build.txt"))
				d->mItems.Push(CreateOptionMenuItemSubmenu("Build your own game...", "DoomVRBuild", 0));
			for (unsigned i = 0; i < n; ++i) d->mItems.Push(d->mItems[i]);
			d->mItems.Delete(0, n);
			FString last;
			for (unsigned i = d->mItems.Size() - n; i < d->mItems.Size(); ++i)
				if (d->mItems[i]->mAction != NAME_None) last.AppendFormat(" %s", d->mItems[i]->mAction.GetChars());
			Printf(PrintFlag(PRINT_HIGH | PRINT_NONOTIFY), "DoomVR: Switch Game ends with its own rows:%s\n", last.GetChars());
		}
	} styleLast{ desc, desc->mItems.Size() };

	const auto names = FindLaunchers();
	if (names.empty())
	{
		desc->mItems.Push(CreateOptionMenuItemStaticText("No launchers found in the launchers folder."));
		desc->mItems.Push(CreateOptionMenuItemStaticText("Run SETUP.bat to write one per game."));
		return;
	}
	// Grouped by game, in this order; any other group after them, "Other"
	// last. Each group's rows stay in name order.
	static const char* const kOrder[] = {
		"Your builds", "Doom", "Doom II", "Final Doom", "Doom 64 and PlayStation", "Heretic", "Hexen", "Strife",
		"Megawads", "Gameplay mods", "Total conversions", "Free games", "My WADs",
	};
	std::vector<std::pair<std::string, std::string>> rows; // group, name
	for (auto& n : names) rows.emplace_back(LauncherGroup(n), n);
	// The player's own (My WADs, above); the folder made the first time, so
	// there is one to find.
	if (!DirExists(MyWadsDir().GetChars()))
	{
		CreatePath(MyWadsDir().GetChars());
		if (FILE* f = fopen((MyWadsDir() + "Put your WADs here.txt").GetChars(), "wb"))
		{
			fputs("Put your own WAD and pk3 files in this folder. Each one shows up in Doom VR's game picker\r\n"
			      "under My WADs, and in Build Your Own Game.\r\n\r\n"
			      "Doom VR plays a WAD with E1M1-style maps on Doom, and anything else on Doom II.\r\n"
			      "For another game, put the file in a folder named after that game in the picker,\r\n"
			      "for example \"My WADs\\Heretic\" or \"My WADs\\Final Doom - Plutonia\".\r\n\r\n"
			      "Your own copies of the original games (DOOM.WAD, DOOM2.WAD, TNT.WAD, PLUTONIA.WAD,\r\n"
			      "HERETIC.WAD, HEXEN.WAD, STRIFE1.WAD) can go here or in the wads folder: each one\r\n"
			      "becomes its own game in the picker.\r\n", f);
			fclose(f);
		}
	}
	const auto mine = DoomVR_MyWads();
	for (auto& w : mine) rows.emplace_back("My WADs", w.label);
	auto rank = [](const std::string& g) {
		for (int i = 0; i < int(countof(kOrder)); ++i) if (g == kOrder[i]) return i;
		return g == "Other" ? 1000 : 500;
	};
	// The group's own game first in its group (the picker opens on
	// Doom): a row the group is named for, or that carries
	// the group's name - "Doom" and "Doom - SIGIL" before "Brutal Doom".
	auto own = [](const std::pair<std::string, std::string>& r) {
		return strnicmp(r.second.c_str(), r.first.c_str(), r.first.size()) == 0 || strnicmp(r.first.c_str(), r.second.c_str(), r.second.size()) == 0;
	};
	std::stable_sort(rows.begin(), rows.end(), [&](const auto& a, const auto& b) {
		const int ra = rank(a.first), rb = rank(b.first);
		if (ra != rb) return ra < rb;
		if (ra == 500) { const int c = stricmp(a.first.c_str(), b.first.c_str()); if (c != 0) return c < 0; }
		return own(a) && !own(b);
	});
	std::string current, first;
	int groups = 0;
	for (auto& r : rows)
	{
		if (first.empty()) first = r.second;
		if (r.first != current)
		{
			if (!current.empty()) desc->mItems.Push(CreateOptionMenuItemStaticText(" "));
			desc->mItems.Push(CreateOptionMenuItemStaticText(r.first.c_str(), 1));
			current = r.first;
			++groups;
		}
		FString cmd;
		cmd.Format("vr_switchgame \"%s\"", r.second.c_str());
		desc->mItems.Push(CreateOptionMenuItemCommand(r.second.c_str(), cmd.GetChars(), true));
	}
	// None yet: where to put them, at the end of the list.
	if (mine.empty())
	{
		desc->mItems.Push(CreateOptionMenuItemStaticText(" "));
		desc->mItems.Push(CreateOptionMenuItemStaticText("My WADs", 1));
		desc->mItems.Push(CreateOptionMenuItemStaticText("Put your own WADs in the My WADs folder"));
		desc->mItems.Push(CreateOptionMenuItemStaticText("(in Doom VR's game folder) to see them here."));
	}
	Printf(PrintFlag(PRINT_HIGH | PRINT_NONOTIFY), "DoomVR: Switch Game lists %u launchers in %d groups, %s first; My WADs: %u\n", unsigned(names.size()), groups, first.c_str(), unsigned(mine.size()));
}

// The game being played again, from its launcher: after changing the style,
// which is read only when a game starts.
CCMD(vr_restartgame)
{
	if (strlen(*vr_current_game) == 0) { Printf("vr_restartgame: this game was not started from a launcher\n"); return; }
	FString cmd;
	cmd.Format("vr_switchgame \"%s\" again", *vr_current_game);
	AddCommandString(cmd.GetChars());
}

/*
	Start the chosen launcher once this process is gone, then leave.

	- A headset session cannot be rebuilt inside the process that owns the
	  graphics context it was made for, so the game restarts as a new process.
	  The successor waits a few seconds first, so this one has released the
	  session before the next one asks for it.
	- The quit is queued, not run here: this runs from a menu item, and a quit
	  thrown through the script VM's frames has crashed a switch before. The
	  delayed-command queue runs it from the game's own ticker instead.
*/
#ifdef _WIN32
static FString gPredecessorNote;
static double SteadyMs()
{
	using namespace std::chrono;
	return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
}
#endif

// Started by Switch Game (DOOMVR_WAIT_PID names the game that started us):
// wait, up to 20 seconds, for it to be gone before this one reaches for the
// headset. Called first thing in startup, before the log is open; what
// happened is printed once it is (DoomVR_ReportPredecessor). The times are
// on the same clock as log-doomvr-shutdown.txt.
void DoomVR_WaitForPredecessor()
{
#ifdef _WIN32
	wchar_t buf[32] = {};
	if (GetEnvironmentVariableW(L"DOOMVR_WAIT_PID", buf, 32) == 0) return;
	SetEnvironmentVariableW(L"DOOMVR_WAIT_PID", nullptr);	// not for our own children
	const DWORD pid = wcstoul(buf, nullptr, 10);
	const double start = SteadyMs();
	HANDLE h = pid ? OpenProcess(SYNCHRONIZE, FALSE, pid) : nullptr;
	if (h == nullptr)
	{
		gPredecessorNote.Format("DoomVR: the previous game (pid %lu) had already closed (at %.1f ms)\n", pid, start);
		return;
	}
	const DWORD r = WaitForSingleObject(h, 20000);
	CloseHandle(h);
	const double end = SteadyMs();
	if (r == WAIT_OBJECT_0)
		gPredecessorNote.Format("DoomVR: waited %.0f ms for the previous game (pid %lu) to close (%.1f to %.1f ms)\n", end - start, pid, start, end);
	else
		gPredecessorNote.Format("DoomVR: the previous game (pid %lu) was STILL running after %.0f ms - starting anyway (%.1f ms)\n", pid, end - start, end);
#endif
}

void DoomVR_ReportPredecessor()
{
#ifdef _WIN32
	if (gPredecessorNote.IsNotEmpty()) Printf("%s", gPredecessorNote.GetChars());
	gPredecessorNote = "";
#endif
}

// A desk test of Switch Game, never for play: DOOMVR_TEST_CHAIN="A|B|C" (launcher
// names) makes each game, once started, wait about 8 seconds and switch to the
// next, handing the rest of the list on in its environment; the last one
// quits. Inert unless the variable is set.
void DoomVR_TestChainStart()
{
#ifdef _WIN32
	if (GetEnvironmentVariableW(L"DOOMVR_TEST_CHAIN", nullptr, 0) == 0) return;
	Printf(PrintFlag(PRINT_HIGH | PRINT_NONOTIFY), "DoomVR: TEST chain running (DOOMVR_TEST_CHAIN)\n");
	AddCommandString("wait 300; vr_debug_chain_next");
#endif
}

CCMD(vr_debug_chain_next)
{
#ifdef _WIN32
	wchar_t buf[2048] = {};
	const DWORD n = GetEnvironmentVariableW(L"DOOMVR_TEST_CHAIN", buf, 2048);
	std::wstring rest(buf, n < 2048 ? n : 0);
	if (rest.empty()) { Printf(PrintFlag(PRINT_HIGH | PRINT_NONOTIFY), "DoomVR: TEST chain done - quitting\n"); AddCommandString("quit"); return; }
	const size_t bar = rest.find(L'|');
	const std::wstring next = rest.substr(0, bar);
	rest = bar == std::wstring::npos ? std::wstring() : rest.substr(bar + 1);
	// An empty variable is the last game's cue to quit; set it to a single
	// '|' is not needed - a set-but-empty value reads as length 0 as well.
	SetEnvironmentVariableW(L"DOOMVR_TEST_CHAIN", rest.empty() ? L" " : rest.c_str());
	FString name = FString(next.c_str());
	name.StripLeftRight();
	if (name.IsEmpty()) { Printf(PrintFlag(PRINT_HIGH | PRINT_NONOTIFY), "DoomVR: TEST chain done - quitting\n"); AddCommandString("quit"); return; }
	Printf(PrintFlag(PRINT_HIGH | PRINT_NONOTIFY), "DoomVR: TEST chain -> %s\n", name.GetChars());
	FString cmd;
	cmd.Format("vr_switchgame \"%s\"", name.GetChars());
	AddCommandString(cmd.GetChars());
#endif
}

/*
	Switching in the same process: leaving the headset for the runtime's
	home between games looks janky. The engine's own
	restart reloads a game's files without closing the window, so the
	graphics context and the headset session stay up: the chosen launcher's
	command line becomes this process's, and the engine restarts into it
	while the headset shows black (DoomVR_RestartFrame) instead of the
	runtime's own screen. The launcher is read, not run: its uzdoom.exe line,
	%~dp0 as the launchers folder, without the -config and +logfile the
	running game already has and without the %* for extra files. Off
	(vr_switch_inprocess 0), the game restarts as a new process as before.
*/
CVAR(Bool, vr_switch_inprocess, true, CVAR_ARCHIVE | CVAR_GLOBALCONFIG)
EXTERN_FARG(config);
EXTERN_FARG(deh);
EXTERN_FARG(bex);
EXTERN_FARG(exec);
EXTERN_FARG(playdemo);
EXTERN_FARG(file);
EXTERN_FARG(optfile);
EXTERN_CVAR(Int, vr_mode)
extern bool wantToRestart;
void DoomVR_ForgetGame();	// doomvr_headset.cpp: the VR side's game-bound state, before the restart

static bool LauncherArgs(const FString& bat, TArray<FString>& out)
{
	FILE* f = fopen(bat.GetChars(), "rb");
	if (!f) return false;
	FString line;
	char buf[4096];
	while (fgets(buf, sizeof(buf), f))
	{
		FString l = buf;
		FString low = l;
		low.ToLower();
		const ptrdiff_t at = low.IndexOf("uzdoom.exe");
		if (at < 0 || low.IndexOf("rem ") == 0) continue;
		line = l.Mid(at + 10);
		if (line.Len() > 0 && line[0] == '"') line = line.Mid(1);	// the end of a quoted path to the exe
		break;
	}
	fclose(f);
	if (line.IsEmpty()) return false;
	FString dir = LaunchersDir();
#ifndef __ANDROID__
	dir.Substitute("/", "\\");
#endif
	line.Substitute("%~dp0", dir.GetChars());
	line.Substitute("%*", "");
	line.StripRight();
	// Split on spaces outside quotes; the quotes go.
	TArray<FString> words;
	FString cur;
	bool quoted = false, any = false;
	for (const char* c = line.GetChars(); *c; ++c)
	{
		if (*c == '"') { quoted = !quoted; any = true; continue; }
		if (!quoted && (*c == ' ' || *c == '\t' || *c == '\r' || *c == '\n'))
		{
			if (any) { words.Push(cur); cur = ""; any = false; }
			continue;
		}
		cur += *c;
		any = true;
	}
	if (any) words.Push(cur);
	for (unsigned i = 0; i < words.Size(); ++i)
	{
		if (words[i].CompareNoCase("-config") == 0 || words[i].CompareNoCase("+logfile") == 0) { ++i; continue; }
#ifdef __ANDROID__
		// A launcher written on the PC names its files with backslashes; Linux wants slashes.
		words[i].Substitute("\\", "/");
		// And picks the PC's video backend; a headset has one renderer, chosen
		// by the app (the cvar would only print "requires a restart").
		if (words[i].CompareNoCase("+vid_preferbackend") == 0) { ++i; continue; }
#endif
		out.Push(words[i]);
	}
	return out.Size() > 0;
}

/*
	Game Or Die's own 3D guns for a mod whose guns are its own: a pack made by
	tools/replacer-guns.py from the mod's class and sprite names only, holding
	our Doom guns (doomvr-weapons-doom-b.pk3, kept for it) on its weapons.
	Loaded after the mod. Empty when there is none, or it is not installed.
*/
static FString FitPack(const DoomVRMyWad& my)
{
	static const struct { const char* tag; const char* pack; } kFits[] = {
		{ "fit:doominfinite", "doomvr-weapons-doominfinite-b.pk3" },
		{ "fit:myhouse", "doomvr-weapons-myhouse-b.pk3" },
	};
	for (auto& f : kFits)
	{
		if (std::find(my.tags.begin(), my.tags.end(), f.tag) == my.tags.end()) continue;
		FString path = progdir + "mods/" + f.pack;
		if (FileExists(path)) return path;
	}
	return "";
}

CCMD(vr_switchgame)
{
	if (argv.argc() < 2) { Printf("vr_switchgame <launcher name>\n"); return; }
	FString bat = LaunchersDir() + argv[1] + ".bat";
	// One of the player's own (My WADs): its game's launcher, and the file.
	std::vector<DoomVRMyWad> mine;
	const DoomVRMyWad* my = nullptr;
	if (!FileExists(bat))
	{
		mine = DoomVR_MyWads();
		my = FindMyWad(mine, argv[1]);
		if (my != nullptr) bat = LaunchersDir() + my->launcher.c_str() + ".bat";
	}
	if (!FileExists(bat)) { Printf("vr_switchgame: no launcher %s\n", bat.GetChars()); return; }
	// The Game Tome's book: the game's own, unless a My WADs file names another.
	vr_book_game = "";

	if (argv.argc() < 3 && stricmp(argv[1], *vr_current_game) == 0 && gamestate != GS_STARTUP)
	{
		// Already this game (Continue on the picker): just back to it.
		M_ClearMenus();
		return;
	}
	vr_open_picker = false;
	TArray<FString> launch;
	if (vr_switch_inprocess && LauncherArgs(bat, launch))
	{
		TArray<FString> args;
		args.Push(Args->GetArg(0));
		if (const char* cfg = Args->CheckValue(FArg_config)) { args.Push("-config"); args.Push(cfg); }
		FString shown;
		FString dropped;
		for (unsigned i = 0; i < launch.Size(); ++i)
		{
			// A My WADs file keeps only the Modern add-ons that fit what it brings
			// (and our Doom guns' models, when we have its guns: FitPack).
			if (my != nullptr && launch[i].CompareNoCase("-modern") == 0 && i + 1 < launch.Size() && !DoomVR_ModernFits(launch[i + 1].GetChars(), my->tags)
			    && !(!FitPack(*my).IsEmpty() && ExtractFileBase(launch[i + 1].GetChars(), true).CompareNoCase("doomvr-weapons-doom-b.pk3") == 0))
			{
				dropped.AppendFormat(" %s", ExtractFileBase(launch[i + 1].GetChars(), true).GetChars());
				++i;
				continue;
			}
			args.Push(launch[i]);
			shown.AppendFormat(" %s", launch[i].GetChars());
		}
		// A game whose own guns take the Doom ones' places (MyHouse, MeatGrinder,
		// the Brutal family) gets our Doom guns and its pack naming its weapons,
		// when its launcher has neither: a Build Your Own Game launcher made
		// before setup wrote them into the catalogue showed the flat guns.
		{
			static const struct { const char* file; const char* pack; } kGunFits[] = {
				{ "myhouse.pk3", "doomvr-weapons-myhouse-b.pk3" },
				{ "meatgrinderV2C.pk3", "doomvr-weapons-meatgrinder-b.pk3" },
				{ "brutalv21.pk3", "doomvr-weapons-brutaldoom-b.pk3" },
				{ "PB-0_3_1-alpha.pk3", "doomvr-weapons-projectbrutality-b.pk3" },
				{ "bd64gamev2.pk3", "doomvr-weapons-brutaldoom64-b.pk3" },
			};
			auto loads = [&](const char* name) {
				for (auto& a : args) if (ExtractFileBase(a.GetChars(), true).CompareNoCase(name) == 0) return true;
				return false;
			};
			for (auto& f : kGunFits)
			{
				if (!loads(f.file) || loads(f.pack)) continue;
				FString guns = progdir + "mods/doomvr-weapons-doom-b.pk3", pack = progdir + "mods/" + f.pack;
				if (!FileExists(guns) || !FileExists(pack)) continue;
				// Before a launcher's empty trailing -file (its %*).
				const bool tail = args.Size() > 0 && args.Last().CompareNoCase("-file") == 0;
				if (tail) args.Pop();
				if (!loads("doomvr-weapons-doom-b.pk3")) { args.Push("-modern"); args.Push(guns); shown.AppendFormat(" -modern %s", guns.GetChars()); }
				args.Push("-modern"); args.Push(pack); shown.AppendFormat(" -modern %s", pack.GetChars());
				if (tail) args.Push("-file");
				Printf(PrintFlag(PRINT_HIGH | PRINT_NONOTIFY), "DoomVR: %s gets Game Or Die's 3D guns (%s)\n", f.file, f.pack);
				break;
			}
		}
		if (my != nullptr)
		{
			FString brings;
			for (auto& t : my->tags) brings.AppendFormat(" %s", t.c_str());
			Printf(PrintFlag(PRINT_HIGH | PRINT_NONOTIFY), "DoomVR: My WADs: %s on %s; it brings:%s; Modern add-ons left out:%s\n",
			       my->label.c_str(), my->launcher.c_str(), brings.IsEmpty() ? " nothing of its own" : brings.GetChars(), dropped.IsEmpty() ? " none" : dropped.GetChars());
			for (auto& file : DoomVR_MyWadFiles(*my))
			{
				args.Push("-file");
				args.Push(file.c_str());
				shown.AppendFormat(" -file %s", file.c_str());
			}
			if (FString fit = FitPack(*my); !fit.IsEmpty())
			{
				// Its models are our Doom guns' (doomvr-weapons-doom-b.pk3): loaded
				// here too when this game's launcher does not load them.
				bool haveModels = false;
				for (auto& a : args) if (ExtractFileBase(a.GetChars(), true).CompareNoCase("doomvr-weapons-doom-b.pk3") == 0) haveModels = true;
				FString models = progdir + "mods/doomvr-weapons-doom-b.pk3";
				if (!haveModels && FileExists(models))
				{
					args.Push("-file");
					args.Push(models);
					shown.AppendFormat(" -file %s", models.GetChars());
				}
				args.Push("-file");
				args.Push(fit);
				shown.AppendFormat(" -file %s", fit.GetChars());
				Printf(PrintFlag(PRINT_HIGH | PRINT_NONOTIFY), "DoomVR: My WADs: %s gets Game Or Die's 3D guns (%s)\n", my->label.c_str(), ExtractFileBase(fit.GetChars(), true).GetChars());
			}
			for (const char* a : { "+vr_current_game", my->label.c_str(), "+vr_book_game", my->launcher.c_str() })
			{
				args.Push(a);
				shown.AppendFormat(" %s", a);
			}
		}
		// Every launcher asks for the headset (+vr_mode 20); a game played on
		// the monitor stays on the monitor.
		if (vr_mode != 20) { args.Push("+vr_mode"); args.Push(FStringf("%d", *vr_mode)); }
		*Args = FArgs(int(args.Size()), args.Data());
		// As D_DoomInit does at the first start: each kind of file argument
		// gathered under one switch. Without it only the first -file counted -
		// Brutal Doom 64 started with its game and without its maps.
		Args->CollectFiles(FArg_deh, ".deh");
		Args->CollectFiles(FArg_bex, ".bex");
		Args->CollectFiles(FArg_exec, ".cfg");
		Args->CollectFiles(FArg_playdemo, ".lmp");
		Args->CollectFiles(FArg_file, nullptr);
		Args->CollectFiles(FArg_optfile, nullptr);
		Printf(PrintFlag(PRINT_HIGH | PRINT_NONOTIFY), "DoomVR: switching to %s in this process:%s\n", argv[1], shown.GetChars());
		DoomVR_ForgetGame();
		wantToRestart = true;
		return;
	}

#ifdef _WIN32
	FString winBat = bat;
	winBat.Substitute("/", "\\");
	// Start in the install folder, so a launcher that expects to find the
	// game beside it, or in the folder above, finds it either way.
	FString dir = progdir;
	dir.Substitute("/", "\\");
	FString line;
	// A My WADs file goes on the end, where the launcher's -file %* takes it.
	FString extra;
	if (my != nullptr)
	{
		for (auto& file : DoomVR_MyWadFiles(*my))
		{
			FString p = file.c_str();
			p.Substitute("/", "\\");
			extra.AppendFormat(" \"%s\"", p.GetChars());
		}
		extra.AppendFormat(" +vr_current_game \"%s\" +vr_book_game \"%s\"", my->label.c_str(), my->launcher.c_str());
	}
	line.Format("cmd.exe /c \"ping -n 4 127.0.0.1 >nul & call \"%s\"%s\"", winBat.GetChars(), extra.GetChars());
	// The successor waits for THIS process to be gone before it starts
	// (DoomVR_WaitForPredecessor): the few seconds above are not always
	// enough, and two processes holding the headset and the graphics card at
	// once froze a whole PC for three and a half minutes (Build Your Own
	// Game on Virtual Desktop).
	SetEnvironmentVariableW(L"DOOMVR_WAIT_PID", std::to_wstring(GetCurrentProcessId()).c_str());
	Printf(PrintFlag(PRINT_HIGH | PRINT_NONOTIFY), "DoomVR: relaunch line: %s (in %s)\n", line.GetChars(), dir.GetChars());

	std::wstring wline = WideString(line.GetChars());
	std::wstring wdir = WideString(dir.GetChars());
	STARTUPINFOW si = { sizeof(si) };
	PROCESS_INFORMATION pi = {};
	if (!CreateProcessW(nullptr, &wline[0], nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
	                    nullptr, wdir.c_str(), &si, &pi))
	{
		Printf("vr_switchgame: could not start %s (error %lu)\n", bat.GetChars(), GetLastError());
		return;
	}
	CloseHandle(pi.hThread);
	CloseHandle(pi.hProcess);
	Printf(PrintFlag(PRINT_HIGH | PRINT_NONOTIFY), "DoomVR: switching to %s\n", argv[1]);
	AddCommandString("wait 1; quit");
#else
	Printf("vr_switchgame: not built for this platform\n");
#endif
}
