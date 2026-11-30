/*
** hw_drawinfo.cpp
**
** Basic scene draw info management class
**
**---------------------------------------------------------------------------
**
** Copyright 2000-2018 Christoph Oelckers
** Copyright 2017-2025 GZDoom Maintainers and Contributors
** Copyright 2025-2026 UZDoom Maintainers and Contributors
**
** SPDX-License-Identifier: GPL-3.0-or-later
**
**---------------------------------------------------------------------------
**
*/

#include "a_sharedglobal.h"
#include "r_utility.h"
#include "r_sky.h"
#include "d_player.h"
#include "g_levellocals.h"
#include "hw_fakeflat.h"
#include "hw_portal.h"
#include "hw_renderstate.h"
#include "hw_drawinfo.h"
#include "po_man.h"
#include "models.h"
#include "hw_clock.h"
#include "hw_cvars.h"
#include "hw_viewpointbuffer.h"
#include "flatvertices.h"
#include "hw_lightbuffer.h"
#include "hw_bonebuffer.h"
#include "hw_vrmodes.h"
#include "hw_clipper.h"
#include "doomvr_headset.h"

int DoomVR_HandsToDraw(AActor** fist);
#include "v_palette.h"
#include "v_draw.h"
#include "a_corona.h"
#include "texturemanager.h"
#include "actorinlines.h"
#include "g_levellocals.h"
#ifdef __ANDROID__
#include <chrono>
void DoomVR_PerfAdd(int slot, double ms);	// doomvr_headset.cpp: the headset's performance line
#endif

EXTERN_CVAR(Float, r_visibility)
EXTERN_CVAR(Float, vr_crosshair_size)
EXTERN_CVAR(Float, vr_crosshair_alpha)
CVAR(Bool, gl_bandedswlight, false, CVAR_ARCHIVE)
CVAR(Bool, gl_sort_textures, false, CVAR_ARCHIVE | CVAR_GLOBALCONFIG)
CVAR(Bool, gl_no_skyclear, false, CVAR_ARCHIVE | CVAR_GLOBALCONFIG)
CVAR(Int, gl_enhanced_nv_stealth, 3, CVAR_ARCHIVE | CVAR_GLOBALCONFIG)

CVAR(Bool, gl_texture, true, 0)
CVAR(Float, gl_mask_threshold, 0.5f, CVAR_ARCHIVE | CVAR_GLOBALCONFIG)
CVAR(Float, gl_mask_sprite_threshold, 0.5f, CVAR_ARCHIVE | CVAR_GLOBALCONFIG)

CVAR(Bool, gl_coronas, true, CVAR_ARCHIVE);

sector_t * hw_FakeFlat(sector_t * sec, sector_t * dest, area_t in_area, bool back);

//==========================================================================
//
//
//
//==========================================================================

class FDrawInfoList
{
public:
	TDeletingArray<HWDrawInfo *> mList;

	HWDrawInfo * GetNew();
	void Release(HWDrawInfo *);
};


FDrawInfoList di_list;

//==========================================================================
//
// Try to reuse the lists as often as possible as they contain resources that
// are expensive to create and delete.
//
// Note: If multithreading gets used, this class needs synchronization.
//
//==========================================================================

HWDrawInfo *FDrawInfoList::GetNew()
{
	if (mList.Size() > 0)
	{
		HWDrawInfo *di;
		mList.Pop(di);
		return di;
	}
	return new HWDrawInfo();
}

void FDrawInfoList::Release(HWDrawInfo * di)
{
	di->ClearBuffers();
	di->Level = nullptr;
	mList.Push(di);
}

//==========================================================================
//
// Sets up a new drawinfo struct
//
//==========================================================================

HWDrawInfo *HWDrawInfo::StartDrawInfo(FLevelLocals *lev, HWDrawInfo *parent, FRenderViewpoint &parentvp, HWViewpointUniforms *uniforms)
{
	HWDrawInfo *di = di_list.GetNew();
	di->Level = lev;
	di->StartScene(parentvp, uniforms);
	return di;
}


//==========================================================================
//
//
//
//==========================================================================

static Clipper staticClipper;		// Since all scenes are processed sequentially we only need one clipper.
static Clipper staticVClipper;		// Another clipper to clip vertically (used if (VPSF_ALLOWOUTOFBOUNDS & camera->viewpos->Flags)).
static Clipper staticRClipper;		// Another clipper for radar (doesn't actually clip. Changes SSECMF_DRAWN setting).
static HWDrawInfo * gl_drawinfo;	// This is a linked list of all active DrawInfos and needed to free the memory arena after the last one goes out of scope.

void HWDrawInfo::StartScene(FRenderViewpoint &parentvp, HWViewpointUniforms *uniforms)
{
	staticClipper.Clear();
	staticVClipper.Clear();
	staticRClipper.Clear();
	mClipper = &staticClipper;
	vClipper = &staticVClipper;
	rClipper = &staticRClipper;
	rClipper->amRadar = true;

	Viewpoint = parentvp;
	lightmode = getRealLightmode(Level, true);

	if (uniforms)
	{
		VPUniforms = *uniforms;
		// The clip planes will never be inherited from the parent drawinfo.
		VPUniforms.mClipLine.X = -1000001.f;
		VPUniforms.mClipHeight = 0;
		VPUniforms.mClipHeightDirection = 0.f;
	}
	else
	{
		VPUniforms.mProjectionMatrix.loadIdentity();
		VPUniforms.mViewMatrix.loadIdentity();
		VPUniforms.mNormalViewMatrix.loadIdentity();
		VPUniforms.mStereo = 0;
		ProjectionMatrix2.loadIdentity();
		VPUniforms.mViewHeight = viewheight;
		int fogmode = Viewpoint.bDoOrtho && (lightmode == ELightMode::ZDoomSoftware) ? 2 : gl_fogmode; // Force radial if Ortho and ZDoomSoftware
		if (lightmode == ELightMode::Build)
		{
			VPUniforms.mGlobVis = 1 / 64.f;
			VPUniforms.mPalLightLevels = 32 | (static_cast<int>(fogmode) << 8) | ((int)lightmode << 16);
		}
		else
		{
			VPUniforms.mGlobVis = (float)R_GetGlobVis(r_viewwindow, r_visibility) / 32.f;
			VPUniforms.mPalLightLevels = static_cast<int>(gl_bandedswlight) | (static_cast<int>(fogmode) << 8) | ((int)lightmode << 16);
		}
		VPUniforms.mClipLine.X = -10000000.0f;
		VPUniforms.mShadowmapFilter = gl_shadowmap_filter;
		VPUniforms.mLightBlendMode = (level.info ? (int)level.info->lightblendmode : 0);
		VPUniforms.mThickFogDistance = Level->thickfogdistance;
		VPUniforms.mThickFogMultiplier = Level->thickfogmultiplier;
	}
	mClipper->SetViewpoint(Viewpoint);
	vClipper->SetViewpoint(Viewpoint);
	rClipper->SetViewpoint(Viewpoint);

	ClearBuffers();

	for (int i = 0; i < GLDL_TYPES; i++) drawlists[i].Reset();
	hudsprites.Clear();
//	Coronas.Clear();
	vpIndex = 0;

	// Fullbright information needs to be propagated from the main view.
	if (outer != nullptr) FullbrightFlags = outer->FullbrightFlags;
	else FullbrightFlags = 0;

	outer = gl_drawinfo;
	gl_drawinfo = this;

}

//==========================================================================
//
//
//
//==========================================================================

HWDrawInfo *HWDrawInfo::EndDrawInfo()
{
	assert(this == gl_drawinfo);
	for (int i = 0; i < GLDL_TYPES; i++) drawlists[i].Reset();
	gl_drawinfo = outer;
	di_list.Release(this);
	if (gl_drawinfo == nullptr)
		ResetRenderDataAllocator();
	return gl_drawinfo;
}


//==========================================================================
//
//
//
//==========================================================================

void HWDrawInfo::ClearBuffers()
{
	otherFloorPlanes.Clear();
	otherCeilingPlanes.Clear();
	floodFloorSegs.Clear();
	floodCeilingSegs.Clear();

	// clear all the lists that might not have been cleared already
	MissingUpperTextures.Clear();
	MissingLowerTextures.Clear();
	MissingUpperSegs.Clear();
	MissingLowerSegs.Clear();
	SubsectorHacks.Clear();
	//CeilingStacks.Clear();
	//FloorStacks.Clear();
	HandledSubsectors.Clear();
	spriteindex = 0;

	if (Level)
	{
		CurrentMapSections.Resize(Level->NumMapSections);
		CurrentMapSections.Zero();

		section_renderflags.Resize(Level->sections.allSections.Size());
		ss_renderflags.Resize(Level->subsectors.Size());
		no_renderflags.Resize(Level->subsectors.Size());

		memset(&section_renderflags[0], 0, Level->sections.allSections.Size() * sizeof(section_renderflags[0]));
		memset(&ss_renderflags[0], 0, Level->subsectors.Size() * sizeof(ss_renderflags[0]));
		memset(&no_renderflags[0], 0, Level->nodes.Size() * sizeof(no_renderflags[0]));
	}

	Decals[0].Clear();
	Decals[1].Clear();

	mClipPortal = nullptr;
	mCurrentPortal = nullptr;
}

//==========================================================================
//
//
//
//==========================================================================

void HWDrawInfo::UpdateCurrentMapSection()
{
	int mapsection = Level->PointInRenderSubsector(Viewpoint.Pos)->mapsection;
	if (Viewpoint.bDoOob || Viewpoint.bDoOrtho)
		mapsection = Level->PointInRenderSubsector(Viewpoint.OffPos)->mapsection;
	CurrentMapSections.Set(mapsection);
}


//-----------------------------------------------------------------------------
//
// Sets the area the camera is in
//
//-----------------------------------------------------------------------------

void HWDrawInfo::SetViewArea()
{
	auto &vp = Viewpoint;
	// The render_sector is better suited to represent the current position in GL
	vp.sector = Level->PointInRenderSubsector(vp.Pos)->render_sector;
	if (Viewpoint.bDoOob)
		vp.sector = Level->PointInRenderSubsector(vp.camera->Pos())->render_sector;

	// Get the heightsec state from the render sector, not the current one!
	if (vp.sector->GetHeightSec())
	{
		in_area = vp.Pos.Z <= vp.sector->heightsec->floorplane.ZatPoint(vp.Pos) ? area_below :
			(vp.Pos.Z > vp.sector->heightsec->ceilingplane.ZatPoint(vp.Pos) &&
				!(vp.sector->heightsec->MoreFlags&SECMF_FAKEFLOORONLY)) ? area_above : area_normal;
	}
	else
	{
		in_area = Level->HasHeightSecs ? area_default : area_normal;	// depends on exposed lower sectors, if map contains heightsecs.
	}
}

//-----------------------------------------------------------------------------
//
//
//
//-----------------------------------------------------------------------------

int HWDrawInfo::SetFullbrightFlags(player_t *player)
{
	FullbrightFlags = 0;

	// check for special colormaps
	player_t * cplayer = player? player->camera->player : nullptr;
	if (cplayer)
	{
		int cm = CM_DEFAULT;
		if (cplayer->extralight == INT_MIN)
		{
			cm = static_cast<int>(CM_FIRSTSPECIALCOLORMAP) + static_cast<int>(REALINVERSECOLORMAP);
			Viewpoint.extralight = 0;
			FullbrightFlags = Fullbright;
			// This does never set stealth vision.
		}
		else if (cplayer->fixedcolormap != NOFIXEDCOLORMAP)
		{
			cm = CM_FIRSTSPECIALCOLORMAP + cplayer->fixedcolormap;
			FullbrightFlags = Fullbright;
			if (gl_enhanced_nv_stealth > 2) FullbrightFlags |= StealthVision;
		}
		else if (cplayer->fixedlightlevel != -1 || cplayer->bForceFullbright)
		{
			EFullbrightMode fbmode = cplayer->GetFullbrightMode();
			if (fbmode != FBMODE_NONE)
			{
				FullbrightFlags = Fullbright;
				if (fbmode == FBMODE_TORCH)
				{
					FullbrightFlags |= StealthVision * (gl_enhanced_nv_stealth > 1);
				}
				else
				{
					FullbrightFlags |= Nightvision * (fbmode == FBMODE_NIGHTVISION);
					FullbrightFlags |= StealthVision * (gl_enhanced_nv_stealth > 0);
				}
			}
		}
		return cm;
	}
	else
	{
		return CM_DEFAULT;
	}
}

//-----------------------------------------------------------------------------
//
// R_FrustumAngle
//
//-----------------------------------------------------------------------------

angle_t OoBFrustumAngle(FRenderViewpoint* Viewpoint)
{
	// If pitch is larger than this you can look all around at an FOV of 90 degrees
	if (fabs(Viewpoint->HWAngles.Pitch.Degrees()) > 89.0)  return 0xffffffff;
	int aspMult = AspectMultiplier(r_viewwindow.WidescreenRatio); // 48 == square window
	double absPitch = fabs(Viewpoint->HWAngles.Pitch.Degrees());
	 // Smaller aspect ratios still clip too much. Need a better solution
	if (aspMult > 36 && absPitch > 30.0)  return 0xffffffff;
	else if (aspMult > 40 && absPitch > 25.0)  return 0xffffffff;
	else if (aspMult > 45 && absPitch > 20.0)  return 0xffffffff;
	else if (aspMult > 47 && absPitch > 10.0) return 0xffffffff;

	double xratio = r_viewwindow.FocalTangent / Viewpoint->PitchCos;
	double floatangle = 0.05 + atan ( xratio ) * 48.0 / aspMult; // this is radians
	angle_t a1 = DAngle::fromRad(floatangle).BAMs();

	if (a1 >= ANGLE_90) return 0xffffffff;
	return a1;
}

angle_t HWDrawInfo::FrustumAngle()
{
	// DoomVR: the estimate below is fitted to a monitor's field of view. A
	// headset eye is wider, lopsided and can roll, so it would cut the edges
	// off; nothing is clipped behind the viewer instead.
	if (DoomVR_Active()) return 0xffffffff;

	if (Viewpoint.bDoOob)
	{
		return OoBFrustumAngle(&Viewpoint);
	}
	else
	{
		float tilt = fabs(Viewpoint.HWAngles.Pitch.Degrees());

		// If the pitch is larger than this you can look all around at a FOV of 90°
		if (tilt > 46.0f) return 0xffffffff;

		// ok, this is a gross hack that barely works...
		// but at least it doesn't overestimate too much...
		double floatangle = 2.0 + (45.0 + ((tilt / 1.9)))*Viewpoint.FieldOfView.Degrees() * 48.0 / AspectMultiplier(r_viewwindow.WidescreenRatio) / 90.0;
		angle_t a1 = DAngle::fromDeg(floatangle).BAMs();
		if (a1 >= ANGLE_180) return 0xffffffff;
		return a1;
	}
}

//-----------------------------------------------------------------------------
//
// Setup the modelview matrix
//
//-----------------------------------------------------------------------------

void HWDrawInfo::SetViewMatrix(const FRotator &angles, float vx, float vy, float vz, bool mirror, bool planemirror)
{
	float mult = mirror ? -1.f : 1.f;
	float planemult = planemirror ? -Level->info->pixelstretch : Level->info->pixelstretch;

	VPUniforms.mViewMatrix.loadIdentity();
	VPUniforms.mViewMatrix.rotate(angles.Roll.Degrees(), 0.0f, 0.0f, 1.0f);
	VPUniforms.mViewMatrix.rotate(angles.Pitch.Degrees(), 1.0f, 0.0f, 0.0f);
	VPUniforms.mViewMatrix.rotate(angles.Yaw.Degrees(), 0.0f, mult, 0.0f);
	VPUniforms.mViewMatrix.translate(vx * mult, -vz * planemult, -vy);
	VPUniforms.mViewMatrix.scale(-mult, planemult, 1);
}


//-----------------------------------------------------------------------------
//
// SetupView
// Setup the view rotation matrix for the given viewpoint
//
//-----------------------------------------------------------------------------
void HWDrawInfo::SetupView(FRenderState &state, float vx, float vy, float vz, bool mirror, bool planemirror)
{
	auto &vp = Viewpoint;
	vp.SetViewAngle(r_viewwindow);
	SetViewMatrix(vp.HWAngles, vx, vy, vz, mirror, planemirror);
	SetCameraPos(vp.Pos);
	VPUniforms.CalcDependencies();
	vpIndex = screen->mViewpoints->SetViewpoint(state, &VPUniforms);
}

//-----------------------------------------------------------------------------
//
//
//
//-----------------------------------------------------------------------------

HWPortal * HWDrawInfo::FindPortal(const void * src)
{
	int i = Portals.Size() - 1;

	while (i >= 0 && Portals[i] && Portals[i]->GetSource() != src) i--;
	return i >= 0 ? Portals[i] : nullptr;
}

//-----------------------------------------------------------------------------
//
//
//
//-----------------------------------------------------------------------------

HWDecal *HWDrawInfo::AddDecal(bool onmirror)
{
	auto decal = (HWDecal*)RenderDataAllocator.Alloc(sizeof(HWDecal));
	Decals[onmirror ? 1 : 0].Push(decal);
	return decal;
}

//-----------------------------------------------------------------------------
//
// CreateScene
//
// creates the draw lists for the current scene
//
//-----------------------------------------------------------------------------

void HWDrawInfo::CreateScene(bool drawpsprites)
{
	const auto &vp = Viewpoint;
	angle_t a1 = FrustumAngle(); // horizontally clip the back of the viewport
	mClipper->SafeAddClipRangeRealAngles(vp.Angles.Yaw.BAMs() + a1, vp.Angles.Yaw.BAMs() - a1);
	Viewpoint.FrustAngle = a1;
	if (Viewpoint.bDoOob) // No need for vertical clipper if viewpoint not allowed out of bounds
	{
		double a2 = 20.0 + 0.5*Viewpoint.FieldOfView.Degrees(); // FrustumPitch for vertical clipping
		if (a2 > 179.0) a2 = 179.0;
		double pitchmult = !!(portalState.PlaneMirrorFlag & 1) ? -1.0 : 1.0;
		vClipper->SafeAddClipRangeDegPitches(pitchmult * vp.HWAngles.Pitch.Degrees() - a2, pitchmult * vp.HWAngles.Pitch.Degrees() + a2); // clip the suplex range
		Viewpoint.PitchSin *= pitchmult;
	}

	// reset the portal manager
	portalState.StartFrame();

	ProcessAll.Clock();

	// clip the scene and fill the drawlists
	screen->mVertexData->Map();
	screen->mLights->Map();
	screen->mBones->Map();

	RenderBSP(Level->HeadNode(), drawpsprites);

	// And now the crappy hacks that have to be done to avoid rendering anomalies.
	// These cannot be multithreaded when the time comes because all these depend
	// on the global 'validcount' variable.

	HandleMissingTextures(in_area);	// Missing upper/lower textures
	HandleHackedSubsectors();	// open sector hacks for deep water
	PrepareUnhandledMissingTextures();
	DispatchRenderHacks();
	screen->mLights->Unmap();
	screen->mBones->Unmap();
	screen->mVertexData->Unmap();

	ProcessAll.Unclock();

}

//-----------------------------------------------------------------------------
//
// RenderScene
//
// Draws the current draw lists for the non GLSL renderer
//
//-----------------------------------------------------------------------------

void HWDrawInfo::RenderScene(FRenderState &state)
{
	const auto &vp = Viewpoint;
	RenderAll.Clock();

	state.SetDepthMask(true);

	state.EnableFog(true);
	state.SetRenderStyle(STYLE_Source);

	if (gl_sort_textures)
	{
		drawlists[GLDL_PLAINWALLS].SortWalls();
		drawlists[GLDL_PLAINFLATS].SortFlats();
		drawlists[GLDL_MASKEDWALLS].SortWalls();
		drawlists[GLDL_MASKEDFLATS].SortFlats();
		drawlists[GLDL_MASKEDWALLSOFS].SortWalls();
	}

	// Part 1: solid geometry. This is set up so that there are no transparent parts
	state.SetDepthFunc(DF_Less);
	state.AlphaFunc(Alpha_GEqual, 0.f);
	state.ClearDepthBias();

	state.EnableTexture(gl_texture);
	state.EnableBrightmap(true);
	drawlists[GLDL_PLAINWALLS].DrawWalls(this, state, false);
	drawlists[GLDL_PLAINFLATS].DrawFlats(this, state, false);


	// Part 2: masked geometry. This is set up so that only pixels with alpha>gl_mask_threshold will show
	state.AlphaFunc(Alpha_GEqual, gl_mask_threshold);
	drawlists[GLDL_MASKEDWALLS].DrawWalls(this, state, false);
	drawlists[GLDL_MASKEDFLATS].DrawFlats(this, state, false);

	// Part 3: masked geometry with polygon offset. This list is empty most of the time so only waste time on it when in use.
	if (drawlists[GLDL_MASKEDWALLSOFS].Size() > 0)
	{
		state.SetDepthBias(-1, -128);
		drawlists[GLDL_MASKEDWALLSOFS].DrawWalls(this, state, false);
		state.ClearDepthBias();
	}

	screen->mBones->Map();
	drawlists[GLDL_MODELS].Draw(this, state, false);
	screen->mBones->Unmap();

	state.SetRenderStyle(STYLE_Translucent);

	// Part 4: Draw decals (not a real pass)
	state.SetDepthFunc(DF_LEqual);
	DrawDecals(state, Decals[0]);

	RenderAll.Unclock();
}

//-----------------------------------------------------------------------------
//
// RenderTranslucent
//
//-----------------------------------------------------------------------------

void HWDrawInfo::RenderTranslucent(FRenderState &state)
{
	RenderAll.Clock();

	// final pass: translucent stuff
	state.AlphaFunc(Alpha_GEqual, gl_mask_sprite_threshold);
	state.SetRenderStyle(STYLE_Translucent);

	state.EnableBrightmap(true);
	drawlists[GLDL_TRANSLUCENTBORDER].Draw(this, state, true);
	state.SetDepthMask(false);

	drawlists[GLDL_TRANSLUCENT].DrawSorted(this, state);
	state.EnableBrightmap(false);


	state.AlphaFunc(Alpha_GEqual, 0.5f);
	state.SetDepthMask(true);

	RenderAll.Unclock();
}


//-----------------------------------------------------------------------------
//
// RenderTranslucent
//
//-----------------------------------------------------------------------------

void HWDrawInfo::RenderPortal(HWPortal *p, FRenderState &state, bool usestencil)
{
	auto gp = static_cast<HWPortal *>(p);
	gp->SetupStencil(this, state, usestencil);
	auto new_di = StartDrawInfo(this->Level, this, Viewpoint, &VPUniforms);
	new_di->mCurrentPortal = gp;
	state.SetLightIndex(-1);
	gp->DrawContents(new_di, state);
	new_di->EndDrawInfo();
	state.SetVertexBuffer(screen->mVertexData);
	screen->mViewpoints->Bind(state, vpIndex);
	gp->RemoveStencil(this, state, usestencil);

}

void HWDrawInfo::DrawCorona(FRenderState& state, ACorona* corona, double dist)
{
#if 0
	spriteframe_t* sprframe = &SpriteFrames[sprites[corona->sprite].spriteframes + (size_t)corona->SpawnState->GetFrame()];
	FTextureID patch = sprframe->Texture[0];
	if (!patch.isValid()) return;
	auto tex = TexMan.GetGameTexture(patch, false);
	if (!tex || !tex->isValid()) return;

	// Project the corona sprite center
	FVector4 worldPos((float)corona->X(), (float)corona->Z(), (float)corona->Y(), 1.0f);
	FVector4 viewPos, clipPos;
	VPUniforms.mViewMatrix.multMatrixPoint(&worldPos[0], &viewPos[0]);
	VPUniforms.mProjectionMatrix.multMatrixPoint(&viewPos[0], &clipPos[0]);
	if (clipPos.W < -1.0f) return; // clip z nearest
	float halfViewportWidth = screen->GetWidth() * 0.5f;
	float halfViewportHeight = screen->GetHeight() * 0.5f;
	float invW = 1.0f / clipPos.W;
	float screenX = halfViewportWidth + clipPos.X * invW * halfViewportWidth;
	float screenY = halfViewportHeight - clipPos.Y * invW * halfViewportHeight;

	float alpha = corona->CoronaFade * float(corona->Alpha);

	// distance-based fade - looks better IMO
	float distNearFadeStart = float(corona->RenderRadius()) * 0.1f;
	float distFarFadeStart = float(corona->RenderRadius()) * 0.5f;
	float distFade = 1.0f;

	if (float(dist) < distNearFadeStart)
		distFade -= abs(((float(dist) - distNearFadeStart) / distNearFadeStart));
	else if (float(dist) >= distFarFadeStart)
		distFade -= (float(dist) - distFarFadeStart) / distFarFadeStart;

	alpha *= distFade;

	state.SetColorAlpha(0xffffff, alpha, 0);
	if (isSoftwareLighting()) state.SetSoftLightLevel(255);
	else state.SetNoSoftLightLevel();

	state.SetLightIndex(-1);
	state.SetRenderStyle(corona->RenderStyle);
	state.SetTextureMode(corona->RenderStyle);

	state.SetMaterial(tex, UF_Sprite, CTF_Expand, CLAMP_XY_NOMIP, 0, 0);

	float scale = screen->GetHeight() / 1000.0f;
	float tileWidth = corona->Scale.X * tex->GetDisplayWidth() * scale;
	float tileHeight = corona->Scale.Y * tex->GetDisplayHeight() * scale;
	float x0 = screenX - tileWidth, y0 = screenY - tileHeight;
	float x1 = screenX + tileWidth, y1 = screenY + tileHeight;

	float u0 = 0.0f, v0 = 0.0f;
	float u1 = 1.0f, v1 = 1.0f;

	auto vert = screen->mVertexData->AllocVertices(4);
	auto vp = vert.first;
	unsigned int vertexindex = vert.second;

	vp[0].Set(x0, y0, 1.0f, u0, v0);
	vp[1].Set(x1, y0, 1.0f, u1, v0);
	vp[2].Set(x0, y1, 1.0f, u0, v1);
	vp[3].Set(x1, y1, 1.0f, u1, v1);

	state.Draw(DT_TriangleStrip, vertexindex, 4);
#endif
}

//==========================================================================
//
// TraceCallbackForDitherTransparency
// Toggles dither flag on anything that occludes the actor's
// position from viewpoint.
//
//==========================================================================

static ETraceStatus TraceCallbackForDitherTransparency(FTraceResults& res, void* userdata)
{
	BitArray* CurMapSections = (BitArray*)userdata;
	double bf, bc;

	switch(res.HitType)
	{
	case TRACE_HitWall:
		{
			sector_t* linesec = res.Line->sidedef[res.Side]->sector;
			if (linesec->subsectorcount > 0 && (*CurMapSections)[linesec->subsectors[0]->mapsection])
			{
				bf = res.Line->sidedef[res.Side]->sector->floorplane.ZatPoint(res.HitPos.XY());
				bc = res.Line->sidedef[res.Side]->sector->ceilingplane.ZatPoint(res.HitPos.XY());
				if (res.Line->sidedef[!res.Side])
				{
					// Two sided line! So let's find out if mid, top, or bottom texture needs dithered transparency
					bf = max(bf, res.Line->sidedef[!res.Side]->sector->floorplane.ZatPoint(res.HitPos.XY()));
					bc = min(bc, res.Line->sidedef[!res.Side]->sector->ceilingplane.ZatPoint(res.HitPos.XY()));
					if (res.HitPos.Z <= bf) res.Line->sidedef[res.Side]->Flags |= WALLF_DITHERTRANS_BOTTOM;
					else if (res.HitPos.Z < bc) res.Line->sidedef[res.Side]->Flags |= WALLF_DITHERTRANS_MID;
					else res.Line->sidedef[res.Side]->Flags |= WALLF_DITHERTRANS_TOP;

					res.Line->sidedef[res.Side]->dithertranscount = max<int>(1, res.Line->sidedef[!res.Side]->sector->e->XFloor.ffloors.Size());
				}
				else if ((res.HitPos.Z <= bc) && (res.HitPos.Z >= bf))
				{
					res.Line->sidedef[res.Side]->Flags |= WALLF_DITHERTRANS_MID;
					res.Line->sidedef[res.Side]->dithertranscount = 1;
				}
			}
		}
		break;
	case TRACE_HitFloor:
		if (res.Sector->subsectorcount > 0 && (*CurMapSections)[res.Sector->subsectors[0]->mapsection] && res.HitVector.dot(res.Sector->floorplane.Normal()) < 0.0)
		{
			if (res.HitPos.Z == res.Sector->floorplane.ZatPoint(res.HitPos))
			{
				res.Sector->floorplane.dithertransflag = true;
			}
			else if (res.Sector->e->XFloor.ffloors.Size()) // Maybe it was 3D floors
			{
				F3DFloor *rover;
				int kk;
				for (kk = 0; kk < (int)res.Sector->e->XFloor.ffloors.Size(); kk++)
				{
					rover = res.Sector->e->XFloor.ffloors[kk];
					if ((rover->flags&(FF_EXISTS | FF_RENDERPLANES | FF_THISINSIDE)) == (FF_EXISTS | FF_RENDERPLANES))
					{
						if (res.HitPos.Z == rover->top.plane->ZatPoint(res.HitPos))
						{
							rover->top.plane->dithertransflag = true;
							break; // Out of for loop
						}
					}
				}
			}
		}
		break;
	case TRACE_HitCeiling:
		if (res.Sector->subsectorcount > 0 && (*CurMapSections)[res.Sector->subsectors[0]->mapsection] && res.HitVector.dot(res.Sector->ceilingplane.Normal()) < 0.0)
		{
			if (res.HitPos.Z == res.Sector->ceilingplane.ZatPoint(res.HitPos))
			{
				res.Sector->ceilingplane.dithertransflag = true;
			}
			else if (res.Sector->e->XFloor.ffloors.Size()) // Maybe it was 3D floors
			{
				F3DFloor *rover;
				int kk;
				for (kk = 0; kk < (int)res.Sector->e->XFloor.ffloors.Size(); kk++)
				{
					rover = res.Sector->e->XFloor.ffloors[kk];
					if ((rover->flags&(FF_EXISTS | FF_RENDERPLANES | FF_THISINSIDE)) == (FF_EXISTS | FF_RENDERPLANES))
					{
						if (res.HitPos.Z == rover->bottom.plane->ZatPoint(res.HitPos))
						{
							rover->bottom.plane->dithertransflag = true;
							break; // Out of for loop
						}
					}
				}
			}
		}
		break;
	case TRACE_HitActor:
	default:
		break;
	}

	return TRACE_ContinueOutOfBounds;
}


void HWDrawInfo::SetDitherTransFlags(AActor* actor)
{
	// This should really be moved to a shader and have the GPU do some shape-tracing.
	if (actor && actor->Sector)
	{
		FTraceResults results;
		double horix = Viewpoint.Sin * actor->radius;
		double horiy = Viewpoint.Cos * actor->radius;
		DVector3 actorpos = actor->Pos();
		DVector3 vvec = actorpos - Viewpoint.Pos;
		if (Viewpoint.bDoOrtho)
		{
			vvec = 5.0 * Viewpoint.camera->ViewPos->Offset.Length() * Viewpoint.ViewVector3D; // Should be 4.0? (since zNear is behind screen by 3*dist in VREyeInfo::GetProjection())
		}
		double distance = vvec.Length() - actor->radius;
		DVector3 campos = actorpos - vvec;
		sector_t* startsec;

		vvec = vvec.Unit();
		campos.X -= horix; campos.Y += horiy; campos.Z += actor->Height * 0.25;
		for (int iter = 0; iter < 3; iter++)
		{
			startsec = Level->PointInRenderSubsector(campos)->sector;
			Trace(campos, startsec, vvec, distance,
				  0, 0, actor, results, TRACE_PortalRestrict, TraceCallbackForDitherTransparency, &CurrentMapSections);
			campos.Z += actor->Height * 0.5;
			Trace(campos, startsec, vvec, distance,
				  0, 0, actor, results, TRACE_PortalRestrict, TraceCallbackForDitherTransparency, &CurrentMapSections);
			campos.Z -= actor->Height * 0.5;
			campos.X += horix; campos.Y -= horiy;
		}

		// Tracers don't work on 3D floors when you are starting in the same sector (standing under them, for example)
		if (actor->Sector->e->XFloor.ffloors.Size()) // 3D floor
		{
			F3DFloor *rover;
			for (int kk = 0; kk < (int)actor->Sector->e->XFloor.ffloors.Size(); kk++)
			{
				rover = actor->Sector->e->XFloor.ffloors[kk];
				rover->top.plane->dithertransflag = true;
				rover->bottom.plane->dithertransflag = true;
			}
		}
	}
}

static ETraceStatus CheckForViewpointActor(FTraceResults& res, void* userdata)
{
	FRenderViewpoint* data = (FRenderViewpoint*)userdata;
	if (res.HitType == TRACE_HitActor && res.Actor && res.Actor == data->ViewActor)
	{
		return TRACE_Skip;
	}

	return TRACE_Stop;
}


void HWDrawInfo::DrawCoronas(FRenderState& state)
{
	state.EnableDepthTest(false);
	state.SetDepthMask(false);

	HWViewpointUniforms vp = VPUniforms;
	vp.mViewMatrix.loadIdentity();
	vp.mProjectionMatrix = VRMode::GetVRMode(true)->GetHUDSpriteProjection();
	screen->mViewpoints->SetViewpoint(state, &vp);

	float timeElapsed = (screen->FrameTime - LastFrameTime) / 1000.0f;
	LastFrameTime = screen->FrameTime;

#if 0
	for (ACorona* corona : Coronas)
	{
		auto cPos = corona->Vec3Offset(0., 0., corona->Height * 0.5);
		DVector3 direction = Viewpoint.Pos - cPos;
		double dist = direction.Length();

		// skip coronas that are too far
		if (dist > corona->RenderRadius())
			continue;

		static const float fadeSpeed = 9.0f;

		direction.MakeUnit();
		FTraceResults results;
		if (!Trace(cPos, corona->Sector, direction, dist, MF_SOLID, ML_BLOCKEVERYTHING, corona, results, 0, CheckForViewpointActor, &Viewpoint))
		{
			corona->CoronaFade = std::min(corona->CoronaFade + timeElapsed * fadeSpeed, 1.0f);
		}
		else
		{
			corona->CoronaFade = std::max(corona->CoronaFade - timeElapsed * fadeSpeed, 0.0f);
		}

		if (corona->CoronaFade > 0.0f)
			DrawCorona(state, corona, dist);
	}
#endif

	state.SetTextureMode(TM_NORMAL);
	screen->mViewpoints->Bind(state, vpIndex);
	state.EnableDepthTest(true);
	state.SetDepthMask(true);
}


//-----------------------------------------------------------------------------
//
// Draws player sprites and color blend
//
//-----------------------------------------------------------------------------


void HWDrawInfo::EndDrawScene(sector_t * viewsector, FRenderState &state)
{
	state.EnableFog(false);
#ifdef __ANDROID__
	// DoomVR: a standalone headset's performance line splits this pass.
	auto perfNow = []() { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); };
	double perfT = perfNow();
	auto perfMark = [&](int slot) { const double t = perfNow(); ::DoomVR_PerfAdd(slot, t - perfT); perfT = t; };
#else
	auto perfMark = [](int) {};
#endif

	// DoomVR: the red dot crosshair - drawn in the world through this eye's
	// own view, here in the scene pass while the scene's own depth is still
	// bound (DrawEndScene2D runs after post-processing, into a target with a
	// depth buffer of its own), so whatever is nearer hides it; the weapon,
	// drawn later, covers it. A disc facing the eye, pulled a little off the
	// surface so it does not sink into it, with a dark rim so it shows on red
	// and on dark walls alike. Its size grows with the square root of the
	// distance: a fixed angle (the first build) read as a big disc on a far
	// monster and a speck on a near wall, because two eyes judge its real
	// size from its depth. Between 0.25 and 1.2
	// degrees across, times vr_crosshair_size.
	{
		double hx, hy, hz;
		if (DoomVR_GetCrosshairPoint(hx, hy, hz))
		{
			const FVector3 eyeP((float)Viewpoint.Pos.X, (float)Viewpoint.Pos.Z, (float)Viewpoint.Pos.Y);
			FVector3 p((float)hx, (float)hz, (float)hy);
			FVector3 toEye = eyeP - p;
			const float dist = toEye.Length();
			if (dist > 8.f)
			{
				toEye /= dist;
				const float r = std::clamp(0.072f * sqrtf(dist), dist * 0.0021f, dist * 0.0105f) * float(vr_crosshair_size);
				// Toward the eye by more than the rim's radius, so an angled wall
				// cannot cut into the disc. Along the eye's own line of sight, so
				// the dot does not move; 2% nearer is not seen as depth.
				p += toEye * std::max(dist * 0.02f, r * 2.2f);
				// The eye's right and up, in world terms. The view matrix is
				// R * T * S with S = (-1, pixelstretch, 1) (SetViewMatrix): its rows
				// are the eye's axes with S folded in, so undo S once to get the
				// axes and once more to go back to the world - or the disc comes
				// out 1.2 times taller than wide.
				const float* m = VPUniforms.mViewMatrix.get();
				const float ps = float(Level->info->pixelstretch);
				auto eyeAxis = [ps](float a, float b, float c)
				{
					const float len = FVector3(a, b / ps, c).Length();
					return FVector3(a / len, b / (ps * ps * len), c / len);
				};
				const FVector3 right = eyeAxis(m[0], m[4], m[8]), up = eyeAxis(m[1], m[5], m[9]);
				screen->mViewpoints->SetViewpoint(state, &VPUniforms);
				state.SetVertexBuffer(screen->mVertexData);
				state.EnableDepthTest(true);
				state.SetDepthFunc(DF_LEqual);
				state.SetLightIndex(-1);
				state.SetNoSoftLightLevel();
				state.EnableTexture(false);
				state.SetRenderStyle(STYLE_Translucent);
				auto disc = [&](float radius)
				{
					constexpr int kSegs = 20;
					auto v = screen->mVertexData->AllocVertices(kSegs + 2);
					v.first[0].Set(p.X, p.Y, p.Z, 0.f, 0.f);
					for (int i = 0; i <= kSegs; ++i)
					{
						const float a = 6.2831853f * i / kSegs;
						const FVector3 q = p + right * (cosf(a) * radius) + up * (sinf(a) * radius);
						v.first[i + 1].Set(q.X, q.Y, q.Z, 0.f, 0.f);
					}
					screen->mVertexData->UploadLate(v.second, kSegs + 2);
					state.Draw(DT_TriangleFan, v.second, kSegs + 2);
				};
				// Tested against the scene's depth but not written to it: the rim
				// and the dot lie in one plane, and with depth writes the dot lost
				// slices of itself to the rim drawn a moment before.
				state.SetDepthMask(false);
				// See-through by vr_crosshair_alpha (solid, it was too bright);
				// the rim keeps its share of it.
				const float dotAlpha = float(vr_crosshair_alpha);
				state.SetColor(0.f, 0.f, 0.f, 0.7f * dotAlpha);
				disc(r * 1.45f);
				state.SetColor(1.f, 0.08f, 0.05f, dotAlpha);
				disc(r);
				state.SetDepthMask(true);
				state.EnableTexture(true);
				state.ResetColor();
			}
		}
	}

	/*if (gl_coronas && Coronas.Size() > 0)
	{
		DrawCoronas(state);
	}*/

	perfMark(12);	// the dot
	// [BB] HUD models need to be rendered here.
	const bool renderHUDModel = IsHUDModelForPlayerAvailable(players[consoleplayer].camera->player);
	// DoomVR: Game Or Die Hands, drawn with the gun, over the world.
	AActor* vrFist = nullptr;
	const int vrHandBits = DoomVR_HandsToDraw(&vrFist);
	if (renderHUDModel || vrHandBits)
	{
		// [BB] The HUD model should be drawn over everything else already drawn.
		state.Clear(CT_Depth);
		if (renderHUDModel)
		{
			screen->mBones->Map();
			DrawPlayerSprites(true, state);
			screen->mBones->Unmap();
		}
		perfMark(13);	// the 3D guns
		if (vrHandBits) DrawVRHands(state, vrHandBits, vrFist);
		perfMark(14);	// the hands
	}
	// DoomVR: the wrist HUD (physical play), on the other hand's wrist.
	DrawVRWrist(state);
	perfMark(15);
	DrawVRHolsters(state);
	perfMark(16);
	// DoomVR: the weapon wheel, over everything.
	DrawVRWheel(state);
	perfMark(17);

	state.EnableStencil(false);
	state.SetViewport(screen->mScreenViewport.left, screen->mScreenViewport.top, screen->mScreenViewport.width, screen->mScreenViewport.height);

	// Restore standard rendering state
	state.SetRenderStyle(STYLE_Translucent);
	state.ResetColor();
	state.EnableTexture(true);
	state.SetScissor(0, 0, -1, -1);
}

void HWDrawInfo::DrawEndScene2D(sector_t * viewsector, FRenderState &state)
{
#ifdef __ANDROID__
	auto perfNow = []() { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); };
	double perfT = perfNow();
	auto perfMark = [&](int slot) { const double t = perfNow(); ::DoomVR_PerfAdd(slot, t - perfT); perfT = t; };
#else
	auto perfMark = [](int) {};
#endif
	const bool renderHUDModel = IsHUDModelForPlayerAvailable(players[consoleplayer].camera->player);
	auto vrmode = VRMode::GetVRMode(true);

	HWViewpointUniforms vp = VPUniforms;
	vp.mViewMatrix.loadIdentity();
	vp.mProjectionMatrix = vrmode->GetHUDSpriteProjection();

	// DoomVR: in a headset the weapon is held in the right hand - and an
	// off-hand weapon's sprites in the left, drawn after it with the left
	// hand's placement. The layout factors are the ones
	// HUDSprite::GetWeaponRect uses, at unit weapon scale.
	const float vrw = float(viewwidth), vrh = float(viewheight);
	const float vrsx = vrw / (240.0f * r_viewwindow.WidescreenRatio);
	const float vrsy = (SCREENHEIGHT * vrw) / (SCREENWIDTH * 240.0f);
	float vrm[16];
	// Each hand's weapon's tuned fit (the in-headset tuner).
	DoomVR_WeaponTune vrTune[2];
	if (auto vrpl = players[consoleplayer].camera ? players[consoleplayer].camera->player : nullptr)
	{
		if (vrpl->ReadyWeapon) vrTune[0] = DoomVR_GetTune(vrpl->ReadyWeapon->GetClass()->TypeName, true);
		if (vrpl->OffhandWeapon) vrTune[1] = DoomVR_GetTune(vrpl->OffhandWeapon->GetClass()->TypeName, true);
	}
	// Both eyes in one pass (multiview): each eye's matrix, the pair to the
	// shader; the drawing eye is the middle one again after.
	const bool vrOnePass = DoomVR_OnePass();
	auto weaponMatrix = [&](HWViewpointUniforms& u, int hand) -> bool
	{
		if (!vrOnePass)
		{
			if (!DoomVR_WeaponMatrix(viewwindowx + vrw / 2, viewwindowy + vrh / 2, vrsx, vrsy, vrm, hand, &vrTune[hand])) return false;
			u.mProjectionMatrix.loadMatrix(vrm);
			return true;
		}
		float m1[16];
		DoomVR_SetDrawingEye(0);
		bool ok = DoomVR_WeaponMatrix(viewwindowx + vrw / 2, viewwindowy + vrh / 2, vrsx, vrsy, vrm, hand, &vrTune[hand]);
		DoomVR_SetDrawingEye(1);
		ok = ok && DoomVR_WeaponMatrix(viewwindowx + vrw / 2, viewwindowy + vrh / 2, vrsx, vrsy, m1, hand, &vrTune[hand]);
		DoomVR_SetDrawingEye(2);
		if (!ok) return false;
		VSMatrix e0, e1;
		e0.loadMatrix(vrm);
		e1.loadMatrix(m1);
		u.mProjectionMatrix = e0;
		u.SetStereo(e0, e1);
		return true;
	};
	const bool vrHands = weaponMatrix(vp, 0);

	screen->mViewpoints->SetViewpoint(state, &vp);
	state.EnableDepthTest(false);
	state.EnableMultisampling(false);

	DrawPlayerSprites(false, state, vrHands ? 0 : -1);
	HWViewpointUniforms vpLeft = vp;
	if (vrHands && weaponMatrix(vpLeft, 1))
	{
		screen->mViewpoints->SetViewpoint(state, &vpLeft);
		DrawPlayerSprites(false, state, 1);
		screen->mViewpoints->SetViewpoint(state, &vp);
	}
	perfMark(18);	// the weapon sprites

	// DoomVR: the screen blend - a hit's red, a pickup's flash, the radiation
	// suit's green - over the whole of this eye, in front of the weapon as on
	// a monitor. The flat game draws it on the 2D layer (V_DrawBlend), which
	// in a headset is the HUD panel: it showed as a red box in the middle of
	// the view. Drawn in screen space, like the weapon, on a 0..1 square that
	// is exactly this eye's viewport.
	if (DoomVR_BlendInScene())
	{
		PalEntry modulateColor;
		const FVector4 blend = V_CalcBlend(viewsector, &modulateColor);
		if (modulateColor != 0xffffffff || blend.W > 0)
		{
			HWViewpointUniforms bvp = VPUniforms;
			bvp.mViewMatrix.loadIdentity();
			bvp.mProjectionMatrix.loadIdentity();
			bvp.mProjectionMatrix.ortho(0.f, 1.f, 1.f, 0.f, -1.f, 1.f);
			screen->mViewpoints->SetViewpoint(state, &bvp);
			state.SetNoSoftLightLevel();
			state.EnableTexture(false);
			auto square = [&]()
			{
				auto v = screen->mVertexData->AllocVertices(4);
				v.first[0].Set(0.f, 0.f, 0.f, 0.f, 0.f);
				v.first[1].Set(1.f, 0.f, 0.f, 1.f, 0.f);
				v.first[2].Set(0.f, 1.f, 0.f, 0.f, 1.f);
				v.first[3].Set(1.f, 1.f, 0.f, 1.f, 1.f);
				screen->mVertexData->UploadLate(v.second, 4);
				state.Draw(DT_TriangleStrip, v.second, 4);
			};
			if (modulateColor != 0xffffffff)
			{
				state.SetRenderStyle(STYLE_Multiply);
				state.SetColor(modulateColor.r / 255.f, modulateColor.g / 255.f, modulateColor.b / 255.f, 1.f);
				square();
			}
			if (blend.W > 0)
			{
				state.SetRenderStyle(STYLE_Translucent);
				state.SetColor(blend.X / 255.f, blend.Y / 255.f, blend.Z / 255.f, blend.W);
				square();
			}
			state.EnableTexture(true);
		}
	}

	// DoomVR: the wall fade - black over this eye as far as the head is past
	// a wall (set in hw_entrypoint.cpp), in front of everything, weapon too.
	if (const float fade = DoomVR_EyeFade(); fade > 0)
	{
		HWViewpointUniforms fvp = VPUniforms;
		fvp.mViewMatrix.loadIdentity();
		fvp.mProjectionMatrix.loadIdentity();
		fvp.mProjectionMatrix.ortho(0.f, 1.f, 1.f, 0.f, -1.f, 1.f);
		screen->mViewpoints->SetViewpoint(state, &fvp);
		state.SetNoSoftLightLevel();
		state.EnableTexture(false);
		state.SetRenderStyle(STYLE_Translucent);
		state.SetColor(0.f, 0.f, 0.f, fade);
		auto v = screen->mVertexData->AllocVertices(4);
		v.first[0].Set(0.f, 0.f, 0.f, 0.f, 0.f);
		v.first[1].Set(1.f, 0.f, 0.f, 1.f, 0.f);
		v.first[2].Set(0.f, 1.f, 0.f, 0.f, 1.f);
		v.first[3].Set(1.f, 1.f, 0.f, 1.f, 1.f);
		screen->mVertexData->UploadLate(v.second, 4);
		state.Draw(DT_TriangleStrip, v.second, 4);
		state.EnableTexture(true);
	}

	// DoomVR: the comfort vignette - the edge of the view darkened while the
	// sticks move or turn the player. No per-vertex colour here, so the soft
	// edge is six rings, each a little darker than the one inside it, and a
	// last dark one out past the edge of any lens. The rings are ANGLES around
	// straight ahead, drawn through this eye's own projection, so both eyes
	// darken the same directions and the two circles fuse into one. (Drawn
	// round the middle of each eye's IMAGE, as first built, they sat apart:
	// a headset's eye views are lopsided, each wider outward than inward -
	// a Quest 3's are.)
	{
		float inner = 0, maxAlpha = 0;
		const float level = DoomVR_ComfortVignette(inner, maxAlpha);
		if (level > 0)
		{
			HWViewpointUniforms cvp = VPUniforms;	// this eye's projection, as it is
			cvp.mViewMatrix.loadIdentity();			// looking straight ahead from the eye
			if (vrOnePass)
			{
				// One pass: each eye's own projection, straight ahead from that eye.
				float pm[16];
				VSMatrix p0, p1;
				DoomVR_EyeProjection(0, screen->GetZNear(), screen->GetZFar(), pm);
				p0.loadMatrix(pm);
				DoomVR_EyeProjection(1, screen->GetZNear(), screen->GetZFar(), pm);
				p1.loadMatrix(pm);
				cvp.mProjectionMatrix = p0;
				cvp.SetStereo(p0, p1);
			}
			screen->mViewpoints->SetViewpoint(state, &cvp);
			state.SetNoSoftLightLevel();
			state.EnableTexture(false);
			state.SetRenderStyle(STYLE_Translucent);
			// inner is the clear middle's radius in degrees; the fade reaches
			// full at 50 degrees, and the last ring runs on to 85, past any lens.
			constexpr int kRings = 6, kSegs = 48;
			constexpr float kEdgeDeg = 50.f, kFarDeg = 85.f, kDist = 100.f;
			auto ring = [&](float deg0, float deg1, float alpha)
			{
				const float t0 = tanf(deg0 * 0.017453293f) * kDist, t1 = tanf(deg1 * 0.017453293f) * kDist;
				state.SetColor(0.f, 0.f, 0.f, alpha);
				auto v = screen->mVertexData->AllocVertices(2 * (kSegs + 1));
				for (int i = 0; i <= kSegs; ++i)
				{
					const float a = 6.2831853f * i / kSegs, c = cosf(a), s = sinf(a);
					v.first[2 * i].Set(c * t0, s * t0, -kDist, 0.f, 0.f);
					v.first[2 * i + 1].Set(c * t1, s * t1, -kDist, 0.f, 0.f);
				}
				screen->mVertexData->UploadLate(v.second, 2 * (kSegs + 1));
				state.Draw(DT_TriangleStrip, v.second, 2 * (kSegs + 1));
			};
			for (int k = 0; k < kRings; ++k)
				ring(inner + (kEdgeDeg - inner) * k / kRings, inner + (kEdgeDeg - inner) * (k + 1) / kRings,
				     maxAlpha * level * float(k + 1) / kRings);
			ring(kEdgeDeg, kFarDeg, maxAlpha * level);
			state.EnableTexture(true);
		}
	}

	state.SetNoSoftLightLevel();
	perfMark(19);	// the blend, the fade, the vignette

	// Restore standard rendering state
	state.SetRenderStyle(STYLE_Translucent);
	state.ResetColor();
	state.EnableTexture(true);
	state.SetScissor(0, 0, -1, -1);
}

//-----------------------------------------------------------------------------
//
// sets 3D viewport and initial state
//
//-----------------------------------------------------------------------------

void HWDrawInfo::Set3DViewport(FRenderState &state)
{
	// Always clear all buffers with scissor test disabled.
	// This is faster on newer hardware because it allows the GPU to skip
	// reading from slower memory where the full buffers are stored.
	state.SetScissor(0, 0, -1, -1);
	state.Clear(CT_Color | CT_Depth | CT_Stencil);

	const auto &bounds = screen->mSceneViewport;
	state.SetViewport(bounds.left, bounds.top, bounds.width, bounds.height);
	state.SetScissor(bounds.left, bounds.top, bounds.width, bounds.height);
	state.EnableMultisampling(true);
	state.EnableDepthTest(true);
	state.EnableStencil(true);
	state.SetStencil(0, SOP_Keep, SF_AllOn);
}

//-----------------------------------------------------------------------------
//
// gl_drawscene - this function renders the scene from the current
// viewpoint, including mirrors and skyboxes and other portals
// It is assumed that the HWPortal::EndFrame returns with the
// stencil, z-buffer and the projection matrix intact!
//
//-----------------------------------------------------------------------------

void HWDrawInfo::DrawScene(int drawmode)
{
	static int recursion = 0;
	static int ssao_portals_available = 0;
	auto& vp = Viewpoint;

	bool applySSAO = false;
	if (drawmode == DM_MAINVIEW)
	{
		ssao_portals_available = gl_ssao_portals;
		applySSAO = true;
		if (r_dithertransparency && vp.bDoOob)
		{
			vp.camera->tracer ? SetDitherTransFlags(vp.camera->tracer) : SetDitherTransFlags(players[consoleplayer].mo);
		}
	}
	else if (drawmode == DM_OFFSCREEN)
	{
		ssao_portals_available = 0;
	}
	else if (drawmode == DM_PORTAL && ssao_portals_available > 0)
	{
		applySSAO = (mCurrentPortal->AllowSSAO() || Level->flags3&LEVEL3_SKYBOXAO);
		ssao_portals_available--;
	}

	if (vp.camera != nullptr)
	{
		ActorRenderFlags savedflags = vp.camera->renderflags;
		CreateScene(drawmode == DM_MAINVIEW);
		vp.camera->renderflags = savedflags;
	}
	else
	{
		CreateScene(false);
	}
	auto& RenderState = *screen->RenderState();

	RenderState.SetDepthMask(true);
	if (!gl_no_skyclear) portalState.RenderFirstSkyPortal(recursion, this, RenderState);

	RenderScene(RenderState);

	if (applySSAO && RenderState.GetPassType() == GBUFFER_PASS)
	{
		screen->AmbientOccludeScene(VPUniforms.mProjectionMatrix.get()[5]);
		screen->mViewpoints->Bind(RenderState, vpIndex);
	}

	// Handle all portals after rendering the opaque objects but before
	// doing all translucent stuff
	recursion++;
	portalState.EndFrame(this, RenderState);
	recursion--;
	RenderTranslucent(RenderState);
}


//-----------------------------------------------------------------------------
//
// R_RenderView - renders one view - either the screen or a camera texture
//
//-----------------------------------------------------------------------------

void HWDrawInfo::ProcessScene(bool toscreen)
{
	portalState.BeginScene();

	int mapsection = Level->PointInRenderSubsector(Viewpoint.Pos)->mapsection;
	if (Viewpoint.bDoOob || Viewpoint.bDoOrtho)
		mapsection = Level->PointInRenderSubsector(Viewpoint.OffPos)->mapsection;
	CurrentMapSections.Set(mapsection);
	DrawScene(toscreen ? DM_MAINVIEW : DM_OFFSCREEN);

}

//==========================================================================
//
//
//
//==========================================================================

void HWDrawInfo::AddSubsectorToPortal(FSectorPortalGroup *ptg, subsector_t *sub)
{
	auto portal = FindPortal(ptg);
	if (!portal)
	{
		portal = new HWSectorStackPortal(&portalState, ptg);
		Portals.Push(portal);
	}
	auto ptl = static_cast<HWSectorStackPortal*>(portal);
	ptl->AddSubsector(sub);
}
