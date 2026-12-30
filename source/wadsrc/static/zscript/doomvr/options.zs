/*
** options.zs - Game Or Die Options on the menu screen: hands the menu's keys
** and pointer to doomvr_options.cpp and shows the picture it paints.
**
** SPDX-License-Identifier: GPL-3.0-or-later
*/

struct DoomVRGdo native ui
{
	enum EHappened { NOTHING, MOVED, CHANGED, CHOSEN, WENT_BACK, CLOSED };

	native static void Opened();
	native static int Key(int mkey, bool fromcontroller);
	native static int Pointer(int x, int y, int buttons, int wheel);
	native static void Paint();
}

class DoomVRGameOrDieMenu : GenericMenu
{
	int held;	// the mouse's buttons

	override void Init(Menu parent)
	{
		Super.Init(parent);
		DoomVRGdo.Opened();
	}

	private void After(int what)
	{
		if (what == DoomVRGdo.CLOSED)
		{
			Super.MenuEvent(MKEY_Back, true);
			return;
		}
		if (what == DoomVRGdo.MOVED) MenuSound("menu/cursor");
		else if (what == DoomVRGdo.CHANGED) MenuSound("menu/change");
		else if (what == DoomVRGdo.CHOSEN) MenuSound("menu/choose");
		else if (what == DoomVRGdo.WENT_BACK) MenuSound("menu/backup");
	}

	override bool MenuEvent(int mkey, bool fromcontroller)
	{
		After(DoomVRGdo.Key(mkey, fromcontroller));
		return true;
	}

	// The VR controllers' menu button (KEY_VR_MENU, and the Steam Frame's) does
	// nothing in the engine's menus; here it closes, as the corner says.
	const VR_MENU = 0x1CF;
	const FRAME_MENU = 0x1E7;

	override bool OnInputEvent(InputEvent ev)
	{
		if (ev.type == InputEvent.Type_KeyDown && (ev.KeyScan == VR_MENU || ev.KeyScan == FRAME_MENU))
		{
			After(DoomVRGdo.Key(MKEY_Back, false));
			return true;
		}
		return Super.OnInputEvent(ev);
	}

	override bool OnUIEvent(UIEvent ev)
	{
		int wheel = 0;
		switch (ev.type)
		{
		case UIEvent.Type_LButtonDown: held |= 1; break;
		case UIEvent.Type_LButtonUp: held &= ~1; break;
		case UIEvent.Type_RButtonDown: held |= 2; break;
		case UIEvent.Type_RButtonUp: held &= ~2; break;
		case UIEvent.Type_WheelUp: wheel = 1; break;
		case UIEvent.Type_WheelDown: wheel = -1; break;
		case UIEvent.Type_MouseMove: break;
		default: return false;
		}
		After(DoomVRGdo.Pointer(ev.MouseX, ev.MouseY, held, wheel));
		return true;
	}

	override void Drawer()
	{
		DoomVRGdo.Paint();
	}
}
