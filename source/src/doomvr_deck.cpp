/*
** doomvr_deck.cpp
**
** The Game Or Die Deck link: live game state for our Stream Deck plugin, read
** where the status bar reads it, so mods that add weapons, ammo, keys and items
** come out right with no special cases. The plugin draws its keys from the
** game's own pictures, which it asks for by name ("pic STBAR") and which go to
** it as PNGs made from the player's own data. It may also ask for an action
** from a short fixed list ("do slot 3"); nothing from the link ever reaches the
** console as text.
**
** On by default; Game Or Die Options > Game > Stream Deck turns it
** off, and off means no socket at all. The socket half is in doomvr_deck_net.cpp.
** The protocol: the Game Or Die Deck project, docs/PROTOCOL.md.
**
** Written for Doom VR (Game Or Die).
**
** SPDX-License-Identifier: GPL-3.0-or-later
*/

#include <string>
#include <map>
#include <vector>
#include <stdint.h>

#include "doomvr_headset.h"
#include "d_player.h"
#include "doomstat.h"
#include "c_cvars.h"
#include "c_dispatch.h"
#include "printf.h"
#include "sbar.h"
#include "menustate.h"
#include "g_levellocals.h"
#include "gi.h"
#include "texturemanager.h"
#include "bitmap.h"
#include "i_time.h"
#include "a_weapons.h"
#include "info.h"
#include "version.h"

bool DeckNet_Listen(bool on, int port);
int DeckNet_Poll();
bool DeckNet_ReadLine(std::string& line);
void DeckNet_Send(const std::string& text);
bool DeckNet_Connected();
extern bool automapactive;

CVAR(Bool, vr_streamdeck, true, CVAR_ARCHIVE | CVAR_GLOBALCONFIG)
EXTERN_CVAR(Bool, mus_enabled)
EXTERN_CVAR(Float, snd_musicvolume)
EXTERN_CVAR(Float, snd_sfxvolume)

static const int DECK_PORT = 8510;

// ---- PNG and base64, just enough for the plugin (8-bit RGBA, stored deflate) ----

static uint32_t Crc(const uint8_t* p, size_t n, uint32_t c = 0xffffffffu)
{
	static uint32_t t[256];
	static bool made = false;
	if (!made)
	{
		for (uint32_t i = 0; i < 256; i++)
		{
			uint32_t k = i;
			for (int j = 0; j < 8; j++) k = (k & 1) ? 0xedb88320u ^ (k >> 1) : k >> 1;
			t[i] = k;
		}
		made = true;
	}
	for (size_t i = 0; i < n; i++) c = t[(c ^ p[i]) & 255] ^ (c >> 8);
	return c;
}

static void Be32(std::string& s, uint32_t v)
{
	s += char(v >> 24); s += char(v >> 16); s += char(v >> 8); s += char(v);
}

static void Chunk(std::string& png, const char* kind, const std::string& data)
{
	Be32(png, (uint32_t)data.size());
	std::string body = std::string(kind, 4) + data;
	png += body;
	Be32(png, Crc((const uint8_t*)body.data(), body.size()) ^ 0xffffffffu);
}

static std::string MakePng(const uint8_t* rgba, int w, int h)
{
	std::string raw;
	raw.reserve((size_t)h * (w * 4 + 1));
	for (int y = 0; y < h; y++)
	{
		raw += '\0';
		raw.append((const char*)rgba + (size_t)y * w * 4, (size_t)w * 4);
	}
	std::string z = "\x78\x01";
	uint32_t a = 1, b = 0;
	for (unsigned char c : raw) { a = (a + c) % 65521; b = (b + a) % 65521; }
	for (size_t at = 0; at < raw.size() || at == 0; at += 65535)
	{
		size_t n = raw.size() - at < 65535 ? raw.size() - at : 65535;
		bool last = at + n >= raw.size();
		z += char(last ? 1 : 0);
		z += char(n & 255); z += char(n >> 8); z += char(~n & 255); z += char((~n >> 8) & 255);
		z.append(raw, at, n);
		if (last) break;
	}
	Be32(z, (b << 16) | a);
	std::string ihdr;
	Be32(ihdr, w); Be32(ihdr, h);
	ihdr += char(8); ihdr += char(6); ihdr += char(0); ihdr += char(0); ihdr += char(0);
	std::string png = "\x89PNG\r\n\x1a\n";
	Chunk(png, "IHDR", ihdr);
	Chunk(png, "IDAT", z);
	Chunk(png, "IEND", "");
	return png;
}

static std::string Base64(const std::string& in)
{
	static const char* k = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	std::string out;
	out.reserve((in.size() + 2) / 3 * 4);
	for (size_t i = 0; i < in.size(); i += 3)
	{
		uint32_t v = (uint8_t)in[i] << 16;
		if (i + 1 < in.size()) v |= (uint8_t)in[i + 1] << 8;
		if (i + 2 < in.size()) v |= (uint8_t)in[i + 2];
		out += k[(v >> 18) & 63]; out += k[(v >> 12) & 63];
		out += i + 1 < in.size() ? k[(v >> 6) & 63] : '=';
		out += i + 2 < in.size() ? k[v & 63] : '=';
	}
	return out;
}

// A graphic by name, as the status bar would find it: "pic <name> <png> <x offset> <y offset>".
static std::string PicLine(const std::string& name)
{
	std::string line = "pic\t" + name + "\t";
	FTextureID id = TexMan.CheckForTexture(name.c_str(), ETextureType::Any, FTextureManager::TEXMAN_TryAny);
	FGameTexture* gt = id.isValid() ? TexMan.GetGameTexture(id) : nullptr;
	if (!gt || !gt->GetTexture()) return line + "\n";
	FBitmap bmp = gt->GetTexture()->GetBgraBitmap(nullptr);
	int w = bmp.GetWidth(), h = bmp.GetHeight();
	if (w <= 0 || h <= 0 || w > 8192 || h > 8192) return line + "\n";
	// Sent at the size the game lays it out at (its display size), not the size of a high-resolution
	// replacement behind it, so the plugin can place it with the status bar's own coordinates.
	int tw = (int)(gt->GetDisplayWidth() + 0.5f), th = (int)(gt->GetDisplayHeight() + 0.5f);
	if (tw <= 0 || th <= 0 || tw > 1024 || th > 1024) { tw = w; th = h; }
	std::vector<uint8_t> rgba((size_t)tw * th * 4);
	const uint8_t* px = bmp.GetPixels();
	int pitch = bmp.GetPitch();
	for (int y = 0; y < th; y++)
		for (int x = 0; x < tw; x++)
		{
			int sx = x * w / tw, sy = y * h / th;
			const uint8_t* s = px + (size_t)sy * pitch + (size_t)sx * 4; // BGRA
			uint8_t* d = &rgba[((size_t)y * tw + x) * 4];
			d[0] = s[2]; d[1] = s[1]; d[2] = s[0]; d[3] = s[3];
		}
	return line + Base64(MakePng(rgba.data(), tw, th)) + "\t" + std::to_string((int)gt->GetDisplayLeftOffset(0)) + "\t" + std::to_string((int)gt->GetDisplayTopOffset(0)) + "\n";
}

// ---- What the game is doing ----

static std::string Clean(const char* s)
{
	std::string out = s ? s : "";
	for (char& c : out) if (c == '\t' || c == '\n' || c == '\r') c = ' ';
	return out;
}

static std::string TexName(FTextureID id)
{
	if (!id.isValid()) return "";
	FGameTexture* gt = TexMan.GetGameTexture(id);
	return gt ? Clean(gt->GetName().GetChars()) : "";
}

// A class's picture: its spawn sprite (SHOTA0), or its icon when it has no visible sprite.
static std::string ClassPic(PClassActor* cls)
{
	if (!cls) return "";
	AActor* def = GetDefaultByType(cls);
	if (!def) return "";
	FState* st = def->SpawnState;
	if (st && (unsigned)st->sprite < sprites.Size())
	{
		char name[9] = {};
		memcpy(name, sprites[st->sprite].name, 4);
		if (strcmp(name, "TNT1") != 0)
		{
			name[4] = char('A' + st->Frame);
			name[5] = '0';
			if (TexMan.CheckForTexture(name, ETextureType::Any, FTextureManager::TEXMAN_TryAny).isValid()) return name;
		}
	}
	return TexName(def->TextureIDVar(NAME_Icon));
}

static std::string GameName()
{
	if (gameinfo.gametype & GAME_Heretic) return "heretic";
	if (gameinfo.gametype & GAME_Hexen) return "hexen";
	if (gameinfo.gametype & GAME_Strife) return "strife";
	if (gameinfo.gametype & GAME_Chex) return "chex";
	return "doom";
}

static std::string Mode()
{
	if (menuactive != MENU_Off) return "menu";
	if (gamestate == GS_LEVEL)
	{
		player_t& p = players[consoleplayer];
		if (p.playerstate == PST_DEAD) return "dead";
		return automapactive ? "automap" : "playing";
	}
	if (gamestate == GS_INTERMISSION || gamestate == GS_FINALE) return "intermission";
	return "title";
}

static std::string Pair(int a, int b) { return std::to_string(a) + "/" + std::to_string(b); }

static bool musicMuted = false;

static void Collect(std::map<std::string, std::string>& v)
{
	v["vr"] = DoomVR_Active() ? "1" : "0";
	v["music"] = musicMuted ? "0" : "1";
	v["skill"] = std::to_string((int)G_SkillProperty(SKILLP_ACSReturn));
	if (gamestate != GS_LEVEL || !primaryLevel) return;
	FLevelLocals* lv = primaryLevel;
	v["map"] = Clean(lv->MapName.GetChars());
	v["mapname"] = Clean(lv->LevelName.GetChars());
	v["kills"] = Pair(lv->killed_monsters, lv->total_monsters);
	v["items"] = Pair(lv->found_items, lv->total_items);
	v["secrets"] = Pair(lv->found_secrets, lv->total_secrets);
	v["time"] = std::to_string(lv->maptime / TICRATE);
	v["par"] = lv->partime > 0 ? std::to_string(lv->partime) : "";

	player_t& p = players[consoleplayer];
	AActor* mo = p.mo;
	if (!mo) return;
	v["health"] = std::to_string(p.health > 0 ? p.health : 0);
	AActor* armor = mo->FindInventory(NAME_BasicArmor);
	int armorPts = armor ? armor->IntVar(NAME_Amount) : 0;
	v["armor"] = std::to_string(armorPts);
	if (gameinfo.gametype & GAME_Hexen)
	{
		// Hexen shows its armor class, counted the way its status bar counts it.
		double save = 0;
		static const FName HexenArmor("HexenArmor"), Slots("Slots"), SavePercent("SavePercent");
		AActor* ha = mo->FindInventory(HexenArmor, true);
		if (ha) { double* s = &ha->FloatVar(Slots); for (int i = 0; i < 5; i++) save += s[i]; }
		if (armor && armorPts > 0) save += armor->FloatVar(SavePercent) * 100;
		v["armor"] = std::to_string(int(save) / 5);
	}
	v["armoricon"] = armorPts > 0 && armor ? TexName(armor->TextureIDVar(NAME_Icon)) : "";
	if (gameinfo.gametype & GAME_Hexen)
	{
		FString cls = mo->GetClass()->TypeName.GetChars();
		cls.ToLower();
		v["pclass"] = cls.IndexOf("fighter") >= 0 ? "fighter" : cls.IndexOf("cleric") >= 0 ? "cleric" : cls.IndexOf("mage") >= 0 ? "mage" : "";
	}
	if (StatusBar && (gameinfo.gametype & GAME_DoomChex))
	{
		FGameTexture* face = StatusBar->mugshot.GetFace(&p, "STF", 5);
		v["face"] = face ? Clean(face->GetName().GetChars()) : "";
	}

	// Weapons: the slot in hand, the slots owned, each slot's picture, and every ammo type they use.
	int curSlot = -1, curIndex = -1;
	if (p.ReadyWeapon) p.weapons.LocateWeapon(p.ReadyWeapon->GetClass(), &curSlot, &curIndex);
	v["weapon"] = curSlot >= 0 ? std::to_string(curSlot) : "";
	v["weaponicon"] = p.ReadyWeapon ? ClassPic(p.ReadyWeapon->GetClass()) : "";
	AActor* ammo1 = p.ReadyWeapon ? p.ReadyWeapon->PointerVar<AActor>(NAME_Ammo1) : nullptr;
	v["ammo"] = ammo1 ? Pair(ammo1->IntVar(NAME_Amount), ammo1->IntVar(NAME_MaxAmount)) : "";
	v["ammotype"] = ammo1 ? Clean(ammo1->GetClass()->TypeName.GetChars()) : "";
	std::string slots;
	std::vector<PClassActor*> ammoTypes;
	for (int s = 0; s < NUM_WEAPON_SLOTS; s++)
	{
		PClassActor* shown = nullptr;
		bool owned = false;
		for (int i = 0; i < p.weapons.SlotSize(s); i++)
		{
			PClassActor* w = p.weapons.GetWeapon(s, i);
			if (!w) continue;
			if (!shown) shown = w;
			if (mo->FindInventory(w)) { if (!owned) shown = w; owned = true; }
			AActor* def = GetDefaultByType(w);
			PClassActor* at = def ? def->PointerVar<PClassActor>(NAME_AmmoType1) : nullptr;
			if (at)
			{
				bool have = false;
				for (auto* x : ammoTypes) have |= x == at;
				if (!have) ammoTypes.push_back(at);
			}
		}
		if (owned) slots += char('0' + s);
		v["slot." + std::to_string(s)] = ClassPic(shown);
	}
	v["slots"] = slots;
	for (PClassActor* at : ammoTypes)
	{
		AActor* have = mo->FindInventory(at);
		AActor* def = GetDefaultByType(at);
		int max = have ? have->IntVar(NAME_MaxAmount) : def ? def->IntVar(NAME_MaxAmount) : 0;
		std::string name = Clean(at->TypeName.GetChars());
		v["ammo." + name] = Pair(have ? have->IntVar(NAME_Amount) : 0, max);
		v["ammoicon." + name] = def ? TexName(def->TextureIDVar(NAME_Icon)) : "";
	}

	// Keys, power-ups and the inventory bar, from the player's inventory.
	std::string keys, inv;
	std::map<std::string, std::string> powers;
	static const FName ItemFlags("ItemFlags");
	for (AActor* item = mo->Inventory; item != nullptr; item = item->Inventory)
	{
		std::string cls = Clean(item->GetClass()->TypeName.GetChars());
		if (item->IsKindOf(NAME_Key))
		{
			keys += (keys.empty() ? "" : ",") + cls + "=" + TexName(item->TextureIDVar(NAME_Icon));
		}
		else if (item->IsKindOf(NAME_Powerup))
		{
			int tics = item->IntVar(NAME_EffectTics);
			powers[cls] = item->IsKindOf(NAME_PowerStrength) || tics < 0 ? "-1" : std::to_string((tics + TICRATE - 1) / TICRATE);
			v["powericon." + cls] = TexName(item->TextureIDVar(NAME_Icon));
		}
		else if ((item->IntVar(ItemFlags) & (1 << 3)) && item->IntVar(NAME_Amount) > 0)
		{
			inv += (inv.empty() ? "" : ",") + cls + "=" + TexName(item->TextureIDVar(NAME_Icon)) + "=" + std::to_string(item->IntVar(NAME_Amount));
		}
	}
	v["keys"] = keys;
	v["inv"] = inv;
	AActor* sel = mo->PointerVar<AActor>(NAME_InvSel);
	v["invsel"] = sel ? Clean(sel->GetClass()->TypeName.GetChars()) : "";
	for (auto& pw : powers) v["power." + pw.first] = pw.second;
}

// ---- Actions from the plugin: this list only ----

static bool Word(const std::string& s)
{
	if (s.empty() || s.size() > 64) return false;
	for (char c : s) if (!isalnum((unsigned char)c) && c != '_') return false;
	return true;
}

static void Step(FFloatCVarRef& cv, const std::string& arg)
{
	float f = *cv + (arg == "-" ? -0.05f : 0.05f);
	cv = f < 0 ? 0.f : f > 1 ? 1.f : f;
}

static void DoAction(const std::string& act, const std::string& arg)
{
	if (act == "slot" && arg.size() == 1 && isdigit((unsigned char)arg[0])) AddCommandString(("slot " + arg).c_str());
	else if (act == "weapnext") AddCommandString("weapnext");
	else if (act == "weapprev") AddCommandString("weapprev");
	else if (act == "invuse") AddCommandString(arg.empty() ? "invuse" : Word(arg) ? ("use " + arg).c_str() : "");
	else if (act == "invnext") AddCommandString("invnext");
	else if (act == "invprev") AddCommandString("invprev");
	else if (act == "automap") AddCommandString("togglemap");
	else if (act == "mapzoom") AddCommandString(arg == "out" ? "am_zoom 0.8" : "am_zoom 1.25");
	else if (act == "quicksave") AddCommandString("quicksave");
	else if (act == "quickload") AddCommandString("quickload");
	else if (act == "pause") AddCommandString("pause");
	else if (act == "screenshot") AddCommandString(DoomVR_Active() ? "vr_screenshot" : "screenshot");
	else if (act == "recenter") AddCommandString("vr_recenter");
	else if (act == "observer")
	{
		FBaseCVar* spec = FindCVar("vr_spectator", nullptr);
		if (spec) { UCVarValue val; val.Bool = !spec->GetGenericRep(CVAR_Bool).Bool; spec->SetGenericRep(val, CVAR_Bool); }
	}
	else if (act == "music")
	{
		musicMuted = !musicMuted; // the music only, for streams; sound effects stay
		mus_enabled = !musicMuted;
	}
	else if (act == "musicvol") Step(snd_musicvolume, arg);
	else if (act == "sfxvol") Step(snd_sfxvolume, arg);
	else if (act == "switchgame") AddCommandString("openmenu DoomVRSwitchGame");
}

// ---- Once a frame ----

static std::map<std::string, std::string> sent;
static std::string sentHello, sentMode;
static uint64_t lastSend = 0;
static bool listenFailed = false;

void DoomVR_DeckTick()
{
	if (!DeckNet_Listen(vr_streamdeck, DECK_PORT))
	{
		if (!listenFailed) Printf("Stream Deck link: port %d is taken, link off\n", DECK_PORT);
		listenFailed = true;
		return;
	}
	if (!vr_streamdeck) return;
	int st = DeckNet_Poll();
	if (st < 0) { sent.clear(); sentHello.clear(); return; }
	if (st == 1) { sent.clear(); sentHello.clear(); sentMode.clear(); }

	std::string hello = "hello\t1\tdoomvr\t" + GameName() + "\t" + Clean(GetVersionString()) + "\n";
	if (hello != sentHello)
	{
		DeckNet_Send(hello);
		sentHello = hello;
		sent.clear();
		sentMode.clear();
	}

	std::string line;
	while (DeckNet_ReadLine(line))
	{
		size_t t1 = line.find('\t');
		std::string kind = line.substr(0, t1);
		std::string rest = t1 == std::string::npos ? "" : line.substr(t1 + 1);
		size_t t2 = rest.find('\t');
		std::string a = rest.substr(0, t2), b = t2 == std::string::npos ? "" : rest.substr(t2 + 1);
		if (kind == "pic" && !a.empty() && a.size() <= 32) DeckNet_Send(PicLine(a));
		else if (kind == "do") DoAction(a, b);
		// anything else is ignored
	}

	std::string mode = Mode();
	if (mode != sentMode) { DeckNet_Send("mode\t" + mode + "\n"); sentMode = mode; }

	uint64_t now = I_msTime();
	if (now - lastSend < 50 && !sent.empty()) return; // at most 20 times a second
	lastSend = now;
	std::map<std::string, std::string> v;
	Collect(v);
	std::string out;
	for (auto& kv : v)
	{
		auto it = sent.find(kv.first);
		if (it == sent.end() || it->second != kv.second) out += "v\t" + kv.first + "\t" + kv.second + "\n";
	}
	for (auto& kv : sent)
		if (!v.count(kv.first) && !kv.second.empty()) out += "v\t" + kv.first + "\t\n"; // gone now
	if (!out.empty()) DeckNet_Send(out);
	sent = v;
}
