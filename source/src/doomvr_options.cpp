/*
** doomvr_options.cpp - Game Or Die Options in Doom VR: the big settings on
** seven short pages, opened from the main menu.
**
** The menu itself - its pages, its look, its buttons - is the house's, the same
** files every Game Or Die port uses (src/gdo). This gives it Doom VR's rows and
** puts its picture on the menu screen. The settings stay where they always
** were, in the engine's own cvars: every row reads its cvar as it is drawn, so
** the console, Doom's own Options and this menu never disagree, and nothing is
** written to a settings.ini.
**
** The small settings are one row away, in Doom's own menus: VR Fine-Tuning
** (DoomVROptions in menudef.zzdoomvr). Every setting is in one place only.
**
** SPDX-License-Identifier: GPL-3.0-or-later
*/

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>
#include "i_time.h"
#include "menu.h"
#include "c_dispatch.h"
#include "c_cvars.h"
#include "printf.h"
#include "gi.h"
#include "bitmap.h"
#include "v_draw.h"
#include "v_video.h"
#include "texturemanager.h"
#include "vm.h"
#include "common/rendering/hwrenderer/data/doomvr_headset.h"
#include "gdo/gdo.h"
extern "C"
{
#include "gdo/gdo_internal.h"
}

bool DoomVR_HasModKeys();	// doomvr_switchgame.cpp
bool DeckNet_Connected();	// doomvr_deck_net.cpp (PC only)

namespace
{
	const char* const kMenu = "DoomVRGameOrDieMenu";	// zscript/doomvr/options.zs

	bool gQuiet = true;		// the menu is taking the cvars in, not changing them
	bool gChanged = false;	// the last press changed a setting

	// --- the cvars, by name: a row whose cvar this build has not is not shown ---

	float GetF(const char* name)
	{
		FBaseCVar* c = FindCVar(name, nullptr);
		return c ? c->GetGenericRep(CVAR_Float).Float : 0.f;
	}

	int GetI(const char* name)
	{
		return int(lround(GetF(name)));
	}

	void SetF(const char* name, float v)
	{
		if (gQuiet) return;
		if (FBaseCVar* c = FindCVar(name, nullptr))
		{
			UCVarValue u;
			u.Float = v;
			c->SetGenericRep(u, CVAR_Float);
			gChanged = true;
		}
	}

	void SetI(const char* name, int v)
	{
		if (gQuiet) return;
		if (FBaseCVar* c = FindCVar(name, nullptr))
		{
			UCVarValue u;
			u.Int = v;
			c->SetGenericRep(u, CVAR_Int);
			gChanged = true;
		}
	}

	int Hundredths(const char* name) { return int(lround(GetF(name) * 100.f)); }

	void Page(const char* menu)
	{
		if (!gQuiet) M_SetMenu(menu, -1);
	}

	const char* Open() { return "Open"; }

	bool StyledHands()
	{
		return gameinfo.gametype == GAME_Doom || gameinfo.gametype == GAME_Heretic;	// doomvr_hands.cpp, StyleSet
	}

	constexpr int kSnap[] = { 0, 15, 30, 45, 90 };
	constexpr float kBuzz[] = { 0.f, 0.35f, 0.7f, 1.f };

	// --- the rows ----------------------------------------------------------------

	struct Row
	{
		gdo_entry e;
		int (*get)();			// the cvar, as the row counts it; null: an action
		const char* cvar;		// for the desk check, and to leave out what this build has not
		bool (*shown)();		// null: always
	};

	const Row kRows[] =
	{
		// VR
		{ { "VR", GDO_ACTION, "Recenter", nullptr, 0, nullptr, "Face forward, the way you will play, then choose this. Or hold both grips, any time.",
			[](int) { C_DoCommand("vr_recenter"); gdo_note("Recentered."); }, nullptr }, nullptr, nullptr, nullptr },
		{ { "VR", GDO_CHOICE, "Turning", "vr.turning", 0, "Smooth|Snap 15|Snap 30|Snap 45|Snap 90", "How the stick turns you. Snap turns in steps, which is easier on the stomach.",
			[](int v) { SetI("vr_snap_turn", kSnap[clamp(v, 0, 4)]); }, nullptr },
			[] { int v = GetI("vr_snap_turn"), at = 0; for (int i = 1; i < 5; ++i) if (v >= kSnap[i]) at = i; return at; }, "vr_snap_turn", nullptr },
		{ { "VR", GDO_SLIDER, "Turn speed", "vr.turnspeed", 120, "30 360 15", "How fast smooth turning turns, in degrees a second.",
			[](int v) { SetF("vr_turn_speed", float(v)); }, nullptr }, [] { return GetI("vr_turn_speed"); }, "vr_turn_speed", [] { return GetI("vr_snap_turn") == 0; } },
		{ { "VR", GDO_CHOICE, "Walk toward", "vr.walk", 0, "Where you look|Where your hand points", "Where pushing the walking stick forward takes you.",
			[](int v) { SetI("vr_move_follows", v); }, nullptr }, [] { return GetI("vr_move_follows") != 0 ? 1 : 0; }, "vr_move_follows", nullptr },
		{ { "VR", GDO_SLIDER, "Walking speed", "vr.walkspeed", 50, "25 100 5 %", "100 is Doom's own running speed. Hold the walking stick in to run.",
			[](int v) { SetF("vr_move_speed", v / 100.f); }, nullptr }, [] { return Hundredths("vr_move_speed"); }, "vr_move_speed", nullptr },
		{ { "VR", GDO_SLIDER, "Eye height", "vr.height", 0, "-50 50 5 cm", "Raises or lowers you in the game. Recenter first: that alone is right for most people.",
			[](int v) { SetF("vr_height_adjust", v / 100.f); }, nullptr }, [] { return Hundredths("vr_height_adjust"); }, "vr_height_adjust", nullptr },
		{ { "VR", GDO_CHOICE, "Comfort vignette", "vr.vignette", 0, "Off|Light|Strong", "Darkens the edges while you move, if moving makes you feel sick.",
			[](int v) { SetI("vr_comfort_vignette", v); }, nullptr }, [] { return clamp(GetI("vr_comfort_vignette"), 0, 2); }, "vr_comfort_vignette", nullptr },
		{ { "VR", GDO_ACTION, "Fine-tuning", nullptr, 0, nullptr, "The small settings: head bob, room-scale, shots, the weapon wheel, HUD distance and more.",
			[](int) { Page("DoomVROptions"); }, Open }, nullptr, nullptr, nullptr },

		// Hands and Weapons
		{ { "Hands and Weapons", GDO_CHOICE, "Holsters", "hands.holsters", 1, "Off|Hip|Shoulder rig", "Reach for your pistol and squeeze the grip. Hip: it is on your hip. Shoulder rig: under your other arm.",
			[](int v) { SetI("vr_phys_holsters", v); }, nullptr }, [] { return clamp(GetI("vr_phys_holsters"), 0, 2); }, "vr_phys_holsters", nullptr },
		{ { "Hands and Weapons", GDO_TOGGLE, "Left-handed (the Leftorium)", "hands.left", 0, nullptr, "The gun goes in your left hand and the left trigger fires. The sticks stay as they are.",
			[](int v) { SetI("vr_control_scheme", v ? 10 : 0); }, nullptr }, [] { return GetI("vr_control_scheme") >= 10 ? 1 : 0; }, "vr_control_scheme", nullptr },
		{ { "Hands and Weapons", GDO_CHOICE, "Hands", "hands.style", 1, "Off|Classic marine|Slayer armor|Game Or Die", "Your own hands, holding the 3D guns. In the Modern VR style, which you pick in Switch Game.",
			[](int v) { SetI("vr_hands", v > 0); if (v > 0) SetI("vr_hands_style", v - 1); }, nullptr },
			[] { return GetI("vr_hands") ? 1 + clamp(GetI("vr_hands_style"), 0, 2) : 0; }, "vr_hands", StyledHands },
		{ { "Hands and Weapons", GDO_TOGGLE, "Hands", "hands.on", 1, nullptr, "Your own hands, holding the 3D guns. In the Modern VR style, which you pick in Switch Game.",
			[](int v) { SetI("vr_hands", v); }, nullptr }, [] { return GetI("vr_hands") ? 1 : 0; }, "vr_hands", [] { return !StyledHands(); } },
		{ { "Hands and Weapons", GDO_CHOICE, "Two hands on long guns", "hands.two", 1, "Off|Both hands|Gun stock", "Grip the gun's front with your other hand to aim with both. Gun stock: for a real stock at your shoulder.",
			[](int v) { SetI("vr_phys_twohand", v > 0); if (v > 0) SetI("vr_phys_twohand_stock", v == 2); }, nullptr },
			[] { return GetI("vr_phys_twohand") ? 1 + (GetI("vr_phys_twohand_stock") ? 1 : 0) : 0; }, "vr_phys_twohand", nullptr },
		{ { "Hands and Weapons", GDO_TOGGLE, "Swing to strike", "hands.swing", 1, nullptr, "Swing your arm to punch, saw or slash. The trigger works too.",
			[](int v) { SetI("vr_phys_melee", v); }, nullptr }, [] { return GetI("vr_phys_melee") ? 1 : 0; }, "vr_phys_melee", nullptr },
		{ { "Hands and Weapons", GDO_TOGGLE, "Red dot", "hands.dot", 1, nullptr, "A dot where your shot will land.",
			[](int v) { SetI("vr_crosshair", v); }, nullptr }, [] { return GetI("vr_crosshair") ? 1 : 0; }, "vr_crosshair", nullptr },
		{ { "Hands and Weapons", GDO_CHOICE, "Health and ammo on your wrist", "hands.wrist", 3, "Off|Watch|Wrist end|Both", "Watch: turn your free wrist. Wrist end: health on your free hand, ammo on your gun hand.",
			[](int v) { SetI("vr_phys_wrist", v > 0); if (v > 0) SetI("vr_phys_wrist_place", v - 1); }, nullptr },
			[] { return GetI("vr_phys_wrist") ? 1 + clamp(GetI("vr_phys_wrist_place"), 0, 2) : 0; }, "vr_phys_wrist", nullptr },

		// Graphics
		{ { "Graphics", GDO_CHOICE, "HUD style", "graphics.hud", 1, "Status bar|Corners|None", "The game's own status bar (look down to see it), small numbers in the corners, or nothing.",
			[](int v) { SetI("screenblocks", 10 + v); }, nullptr }, [] { return clamp(GetI("screenblocks") - 10, 0, 2); }, "screenblocks", nullptr },
		{ { "Graphics", GDO_SLIDER, "HUD size", "graphics.hudsize", 180, "80 300 10 cm", "How wide the HUD is.",
			[](int v) { SetF("vr_hud_width", v / 100.f); }, nullptr }, [] { return Hundredths("vr_hud_width"); }, "vr_hud_width", nullptr },
		{ { "Graphics", GDO_SLIDER, "Menu size", "graphics.menusize", 240, "120 400 10 cm", "How wide this menu screen is.",
			[](int v) { SetF("vr_panel_width", v / 100.f); }, nullptr }, [] { return Hundredths("vr_panel_width"); }, "vr_panel_width", nullptr },
		{ { "Graphics", GDO_CHOICE, "Weapon detail", "graphics.detail", 0, "Standard|Fine", "Fine: more detail on the 3D guns. It shows after Switch Game or a restart.",
			[](int v) { SetI("vr_weapon_detail", v); }, nullptr }, [] { return GetI("vr_weapon_detail") != 0 ? 1 : 0; }, "vr_weapon_detail", nullptr },

		// Controls
		{ { "Controls", GDO_ACTION, "Buttons", nullptr, 0, nullptr, "What every button does, and how to change it.",
			[](int) { Page("CustomizeControls"); }, Open }, nullptr, nullptr, nullptr },
		{ { "Controls", GDO_CHOICE, "Vibration", "controls.vibration", 3, "Off|Light|Normal|Strong", "The controllers shake when you fire and when you are hit.",
			[](int v) { SetI("vr_haptics", v > 0); if (v > 0) SetF("vr_haptics_strength", kBuzz[clamp(v, 1, 3)]); }, nullptr },
			[] { const float s = GetF("vr_haptics_strength"); return !GetI("vr_haptics") ? 0 : s < 0.525f ? 1 : s < 0.85f ? 2 : 3; }, "vr_haptics", nullptr },
		{ { "Controls", GDO_TOGGLE, "Swap sticks", "controls.swap", 0, nullptr, "Walk with the right stick and turn with the left.",
			[](int v) { SetI("vr_swap_sticks", v); }, nullptr }, [] { return GetI("vr_swap_sticks") ? 1 : 0; }, "vr_swap_sticks", nullptr },
		{ { "Controls", GDO_TOGGLE, "Point at menus", "controls.point", 1, nullptr, "Hold the grip on your gun hand and point at a menu. The trigger clicks.",
			[](int v) { SetI("vr_menu_pointer", v); }, nullptr }, [] { return GetI("vr_menu_pointer") ? 1 : 0; }, "vr_menu_pointer", nullptr },
		{ { "Controls", GDO_ACTION, "This mod's own buttons", nullptr, 0, nullptr, "Buttons for what this mod adds, such as its shop or its skills.",
			[](int) { Page("DoomVRModKeys"); }, Open }, nullptr, nullptr, DoomVR_HasModKeys },

		// Sound
		{ { "Sound", GDO_SLIDER, "Volume", "sound.master", 100, "0 100 5 %", "Everything.",
			[](int v) { SetF("snd_mastervolume", v / 100.f); }, nullptr }, [] { return Hundredths("snd_mastervolume"); }, "snd_mastervolume", nullptr },
		{ { "Sound", GDO_SLIDER, "Effects", "sound.effects", 100, "0 100 5 %", "Guns, monsters and doors.",
			[](int v) { SetF("snd_sfxvolume", v / 100.f); }, nullptr }, [] { return Hundredths("snd_sfxvolume"); }, "snd_sfxvolume", nullptr },
		{ { "Sound", GDO_SLIDER, "Music", "sound.music", 100, "0 100 5 %", "The music alone.",
			[](int v) { SetF("snd_musicvolume", v / 100.f); }, nullptr }, [] { return Hundredths("snd_musicvolume"); }, "snd_musicvolume", nullptr },

		// Game Tome
		{ { "Game Tome", GDO_ACTION, "Open the book", nullptr, 0, nullptr, "The game's manual, as a real book in your hands. B or Y closes it.",
			[](int) { C_DoCommand("vr_game_manual"); }, nullptr }, nullptr, nullptr, nullptr },
		{ { "Game Tome", GDO_TOGGLE, "Both palms up opens it", "tome.palms", 1, nullptr, "Any time in the game: hold your hands together, palms up, like an open book, and look at them.",
			[](int v) { SetI("vr_tome_gesture", v); }, nullptr }, [] { return GetI("vr_tome_gesture") ? 1 : 0; }, "vr_tome_gesture", nullptr },

		// Game
		{ { "Game", GDO_ACTION, "Cheats", nullptr, 0, nullptr, "God mode, every weapon, walk through walls and more. Single player only.",
			[](int) { Page("DoomVRCheats"); }, Open }, nullptr, nullptr, nullptr },
#ifndef __ANDROID__
		{ { "Game", GDO_TOGGLE, "Steady desktop view", "game.steady", 1, nullptr, "For streams and recordings: the monitor follows your turns, not every wobble of your head.",
			[](int v) { SetI("vr_spectator", v); }, nullptr }, [] { return GetI("vr_spectator") ? 1 : 0; }, "vr_spectator", nullptr },
		{ { "Game", GDO_TOGGLE, "Stream Deck", "game.deck", 1, nullptr, "Live health, ammo and keys on a Stream Deck, with the Game Or Die Deck plugin. This PC only.",
			[](int v) { SetI("vr_streamdeck", v); }, nullptr }, [] { return GetI("vr_streamdeck") ? 1 : 0; }, "vr_streamdeck",
			[] { return !GetI("vr_streamdeck") || DeckNet_Connected(); } },	// only with the plugin running (or its link switched off)
#endif
	};
	constexpr int kRowCount = int(sizeof(kRows) / sizeof(kRows[0]));

	const Row* RowOf(const gdo_entry* e)
	{
		for (const Row& r : kRows) if (&r.e == e) return &r;
		return nullptr;
	}

	int Shown(const gdo_entry* e)
	{
		const Row* r = RowOf(e);
		if (r == nullptr) return 1;
		if (r->cvar && FindCVar(r->cvar, nullptr) == nullptr) return 0;
		return r->shown == nullptr || r->shown() ? 1 : 0;
	}

	void Log(const char* line)
	{
		if (strncmp(line, "settings:", 9) != 0)	// it keeps no file here
			Printf(PrintFlag(PRINT_HIGH | PRINT_NONOTIFY), "DoomVR: %s\n", line);
	}

	// Every row's value from its cvar, whoever changed it last.
	void Sync()
	{
		gQuiet = true;
		for (const Row& r : kRows)
			if (r.get) gdo_set_int(r.e.key, r.get());
		gQuiet = false;
		const bool xy = DoomVR_MenuOnXY();
		gdo_set_buttons(xy ? "X" : nullptr, xy ? "Y" : nullptr);
	}

	void Start()
	{
		static bool started = false;
		if (!started)
		{
			started = true;
			gQuiet = true;
			gdo_host h = {};
			h.game = "Doom VR";
			h.platform = DoomVR_Active() ? GDO_PLAT_VR : GDO_PLAT_PC;
			h.log = Log;
			h.shown = Shown;
			gdo_init(&h);
			gdo_set_int("options.hint", 0);	// it is a row of the main menu: nothing to point out
			gdo_page_after("Hands and Weapons", "VR");
			gdo_page_after("Game Tome", "Sound");
			for (const Row& r : kRows) gdo_add(&r.e);
			Sync();
			gQuiet = true;
			gdo_start();
			gQuiet = false;
		}
		gdo_set_platform(DoomVR_Active() ? GDO_PLAT_VR : GDO_PLAT_PC, DoomVR_Active() ? "Menu" : "Esc");
	}

	const char* gAsked = nullptr;	// the page vr_options was asked for

	// --- the picture -------------------------------------------------------------

	// A picture of its own, as large as the menu screen: the lettering is drawn at
	// the size it shows, not stretched. Repainted only when something on it changed.
	class OptionsPicture : public FTexture
	{
		std::vector<uint32_t> mPixels;
	public:
		OptionsPicture()
		{
			Resize(4, 4);
			bTranslucent = 1;
			Masked = true;
		}
		void Resize(int w, int h)
		{
			SetSize(w, h);
			mPixels.assign(size_t(w) * h, 0u);
		}
		uint32_t* Pixels() { return mPixels.data(); }
		FBitmap GetBgraBitmap(const PalEntry*, int* trans) override
		{
			if (trans) *trans = 1;
			return FBitmap(reinterpret_cast<uint8_t*>(mPixels.data()), Width * 4, Width, Height);
		}
		bool DetermineTranslucency() override { return true; }
	};

	const char* const kPictures[2] = { "DoomVROptionsPicture1", "DoomVROptionsPicture2" };
	int gPicture = 0;
	int gW = 0, gH = 0;		// the picture's size, and the menu screen's
	uint64_t gPainted = 0;

	uint64_t Hash(const void* data, size_t n, uint64_t h)
	{
		const uint8_t* p = static_cast<const uint8_t*>(data);
		for (size_t i = 0; i < n; ++i) h = (h ^ p[i]) * 1099511628211ull;
		return h;
	}

	void Paint()
	{
		static gdo_ops ops;
		const int sw = twod->GetWidth(), sh = twod->GetHeight();
		const int h = std::min(sh, 1440), w = int(int64_t(sw) * h / std::max(sh, 1));
		if (w <= 0 || h <= 0 || gdo_draw(w, h, &ops) == 0) return;
		// The first rectangle darkens the whole screen; the engine has done that
		// already, and without it what is around the frame stays clear.
		if (ops.op[0].text < 0 && ops.op[0].w == w && ops.op[0].h == h) ops.op[0].w = ops.op[0].h = 0;
		uint64_t now = Hash(ops.op, sizeof(gdo_op) * ops.count, 14695981039346656037ull);
		now = Hash(ops.text, size_t(ops.used), now) ^ (uint64_t(w) << 32) ^ uint64_t(h);
		FGameTexture* tex = TexMan.FindGameTexture(kPictures[gPicture], ETextureType::Override);
		if (tex == nullptr) return;
		if (now != gPainted || w != gW || h != gH || tex->GetTexture()->GetWidth() != w)
		{
			gPicture ^= 1;
			tex = TexMan.FindGameTexture(kPictures[gPicture], ETextureType::Override);
			auto pic = static_cast<OptionsPicture*>(tex->GetTexture());
			pic->Resize(w, h);
			tex->SetSize(w, h);
			const double t0 = I_msTimeF();
			gdo_paint(&ops, pic->Pixels(), w, h, w, GDO_XRGB);
			if (gPainted == 0) Printf(PRINT_NONOTIFY, "DoomVR: options: picture %dx%d, painted in %.1f ms\n", w, h, I_msTimeF() - t0);
			tex->CleanHardwareData();
			gPainted = now;
			gW = w;
			gH = h;
		}
		DrawTexture(twod, tex, 0., 0., DTA_DestWidth, sw, DTA_DestHeight, sh, DTA_Masked, true, TAG_DONE);
	}

	// --- its buttons -------------------------------------------------------------

	enum { NOTHING, MOVED, CHANGED, CHOSEN, BACK, CLOSED };	// options.zs plays the sound

	int Press(unsigned bit)
	{
		static char before[64];
		snprintf(before, sizeof(before), "%s", gdo_open_page());
		gChanged = false;
		Sync();
		gdo_frame(0);
		const gdo_view* v = gdo_view_now();
		const int at = v->focus == 1 ? gdo_nth_selectable(v->page, v->sel) : -1;
		const bool onSlider = at >= 0 && gdo_entry_at(at)->kind == GDO_SLIDER;
		gdo_frame(bit);
		if (gdo_is_open()) gdo_frame(0);
		if (!gdo_is_open()) return CLOSED;
		if (gChanged) return CHANGED;
		if (bit == GDO_OK) return onSlider ? NOTHING : CHOSEN;	// (a slider goes left and right)
		return bit == GDO_BACK ? BACK : MOVED;
	}
}

// The two pictures, made with the engine's other special textures
// (FTextureManager::AddTextures), which also owns them.
FTexture* DoomVR_NewOptionsPicture()
{
	return new OptionsPicture;
}

struct DoomVRGdo;	// (the script's name for these)

DEFINE_ACTION_FUNCTION(_DoomVRGdo, Opened)
{
	PARAM_PROLOGUE;
	Start();
	if (gdo_is_open()) gdo_close();
	Sync();
	gdo_open_on(gAsked);
	gAsked = nullptr;
	gdo_frame(0);
	return 0;
}

DEFINE_ACTION_FUNCTION(_DoomVRGdo, Key)
{
	PARAM_PROLOGUE;
	PARAM_INT(mkey);
	PARAM_BOOL(fromcontroller);
	unsigned bit = 0;
	switch (mkey)
	{
	case MKEY_Up: bit = GDO_UP; break;
	case MKEY_Down: bit = GDO_DOWN; break;
	case MKEY_Left: bit = GDO_LEFT; break;
	case MKEY_Right: bit = GDO_RIGHT; break;
	case MKEY_Enter: bit = GDO_OK; break;
	case MKEY_Back: bit = fromcontroller ? GDO_BACK : GDO_CLOSE; break;	// B goes back a step; Esc closes
	case MKEY_Clear: bit = fromcontroller ? 0 : GDO_BACK; break;			// Backspace
	}
	ACTION_RETURN_INT(bit ? Press(bit) : NOTHING);
}

DEFINE_ACTION_FUNCTION(_DoomVRGdo, Pointer)
{
	PARAM_PROLOGUE;
	PARAM_INT(x);
	PARAM_INT(y);
	PARAM_INT(buttons);
	PARAM_INT(wheel);
	const int sw = std::max(twod->GetWidth(), 1), sh = std::max(twod->GetHeight(), 1);
	gChanged = false;
	Sync();
	gdo_mouse(x < 0 ? -1 : x * gW / sw, y < 0 ? -1 : y * gH / sh, unsigned(buttons), wheel);
	ACTION_RETURN_INT(!gdo_is_open() ? CLOSED : gChanged ? CHANGED : buttons ? CHOSEN : NOTHING);
}

DEFINE_ACTION_FUNCTION(_DoomVRGdo, Paint)
{
	PARAM_PROLOGUE;
	if (gdo_is_open())
	{
		Sync();
		gdo_frame(0);
		Paint();
	}
	return 0;
}

// vr_options [page]: the menu, on that page.
CCMD(vr_options)
{
	static FString page;
	page = "";
	for (int i = 1; i < argv.argc(); ++i) page.AppendFormat("%s%s", i > 1 ? " " : "", argv[i]);
	gAsked = argv.argc() > 1 ? page.GetChars() : nullptr;
	M_StartControlPanel(true);
	M_SetMenu(kMenu, -1);
}

// The desk's check, through the menu's own buttons: every row of every page is
// moved one step and back, and its cvar must follow both times.
CCMD(vr_options_check)
{
	Start();
	if (gdo_is_open()) gdo_close();
	int rows = 0, bad = 0, actions = 0;
	const int pages = gdo_page_count();
	for (int p = 0; p < pages; ++p)
	{
		const FString page = gdo_page_name(p);
		Sync();
		gdo_open_on(page.GetChars());
		gdo_frame(0);
		Press(GDO_RIGHT);	// into its rows
		const int n = gdo_selectable_count(p);
		Printf("DoomVR: options check: page %d \"%s\", %d row(s)\n", p + 1, page.GetChars(), n);
		for (int i = 0; i < n; ++i)
		{
			const gdo_entry* e = gdo_entry_at(gdo_nth_selectable(p, gdo_view_now()->sel));
			const Row* r = RowOf(e);
			char a[96], b[96], c[96];
			if (r == nullptr || gdo_view_now()->sel != i) { ++bad; Printf("  FAIL: row %d is not where it should be\n", i + 1); }
			else if (r->get == nullptr) { ++actions; Printf("  %s: chosen, not changed\n", e->label); }
			else
			{
				++rows;
				const float raw0 = GetF(r->cvar);
				const int v0 = r->get();
				snprintf(a, sizeof(a), "%s", gdo_value_text(e, c, sizeof(c)));
				Press(GDO_RIGHT);
				int back = GDO_LEFT;
				if (r->get() == v0) { Press(GDO_LEFT); back = GDO_RIGHT; }	// (a slider at its top)
				const int v1 = r->get();
				const float raw1 = GetF(r->cvar);
				snprintf(b, sizeof(b), "%s", gdo_value_text(e, c, sizeof(c)));
				Press(back);
				const bool good = v1 != v0 && r->get() == v0 && gdo_value(e) == v0;
				if (!good) ++bad;
				Printf("  %s: %s: %s -> %s and back, %s %g -> %g -> %g\n", good ? "ok" : "FAIL", e->label, a, b, r->cvar, raw0, raw1, GetF(r->cvar));
			}
			Press(GDO_DOWN);
		}
		gdo_close();
		gdo_frame(0);
	}
	Printf("DoomVR: options check: %d page(s), %d setting(s), %d action(s), %d wrong\n", pages, rows, actions, bad);
}
