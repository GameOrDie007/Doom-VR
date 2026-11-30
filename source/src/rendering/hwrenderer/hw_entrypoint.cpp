/*
** hw_entrypoint.cpp
**
** manages the rendering of the player's view
**
**---------------------------------------------------------------------------
**
** Copyright 2004-2016 Christoph Oelckers
** Copyright 2017-2025 GZDoom Maintainers and Contributors
** Copyright 2025-2026 UZDoom Maintainers and Contributors
**
** SPDX-License-Identifier: GPL-3.0-or-later
**
**---------------------------------------------------------------------------
**
*/

#include "gi.h"
#include "a_dynlight.h"
#include "m_png.h"
#include "doomstat.h"
#include "r_data/r_interpolate.h"
#include "r_utility.h"
#include "d_player.h"
#include "i_time.h"
#include "swrenderer/r_swscene.h"
#include "swrenderer/r_renderer.h"
#include "hw_dynlightdata.h"
#include "hw_clock.h"
#include "flatvertices.h"
#include "v_palette.h"
#include "d_main.h"
#include "g_cvars.h"
#include "v_draw.h"

#include "hw_lightbuffer.h"
#include "hw_bonebuffer.h"
#include "hw_cvars.h"
#include "hwrenderer/data/hw_viewpointbuffer.h"
#include "hwrenderer/scene/hw_fakeflat.h"
#include "hwrenderer/scene/hw_clipper.h"
#include "hwrenderer/scene/hw_portal.h"
#include "hw_vrmodes.h"
#include "doomvr_headset.h"
#include "p_trace.h"
#include "p_local.h"
#include "menustate.h"
#include "doomstat.h"

EXTERN_CVAR(Bool, cl_capfps)
CVAR(Bool, vr_debug_dottrack, false, 0)	// DoomVR: a desk test, logs the red dot's direction every frame
extern bool NoInterpolateView;

static SWSceneDrawer *swdrawer;

void CleanSWDrawer()
{
	if (swdrawer) delete swdrawer;
	swdrawer = nullptr;
}

#include "g_levellocals.h"
#include "a_dynlight.h"


void CollectLights(FLevelLocals* Level)
{
	IShadowMap* sm = &screen->mShadowMap;
	int lightindex = 0;

	// Todo: this should go through the blockmap in a spiral pattern around the player so that closer lights are preferred.
	for (auto light = Level->lights; light; light = light->next)
	{
		IShadowMap::LightsProcessed++;
		if (light->shadowmapped && light->IsActive() && lightindex < 1024)
		{
			IShadowMap::LightsShadowmapped++;

			light->mShadowmapIndex = lightindex;
			sm->SetLight(lightindex, (float)light->X(), (float)light->Y(), (float)light->Z(), light->GetRadius());
			lightindex++;
		}
		else
		{
			light->mShadowmapIndex = 1024;
		}

	}

	for (; lightindex < 1024; lightindex++)
	{
		sm->SetLight(lightindex, 0, 0, 0, 0);
	}
}


//-----------------------------------------------------------------------------
//
// Renders one viewpoint in a scene
//
//-----------------------------------------------------------------------------

sector_t* RenderViewpoint(FRenderViewpoint& mainvp, AActor* camera, IntRect* bounds, float fov, float ratio, float fovratio, bool mainview, bool toscreen)
{
	auto& RenderState = *screen->RenderState();

	R_SetupFrame(mainvp, r_viewwindow, camera);

	if (mainview && toscreen && !(camera->Level->flags3 & LEVEL3_NOSHADOWMAP) && camera->Level->HasDynamicLights && gl_light_shadowmap && screen->allowSSBO() && (screen->hwcaps & RFL_SHADER_STORAGE_BUFFER))
	{
		screen->SetAABBTree(camera->Level->aabbTree);
		screen->mShadowMap.SetCollectLights([=] {
			CollectLights(camera->Level);
		});
		screen->UpdateShadowMap();
	}
	else
	{
		// null all references to the level if we do not need a shadowmap. This will shortcut all internal calculations without further checks.
		screen->SetAABBTree(nullptr);
		screen->mShadowMap.SetCollectLights(nullptr);
	}

	screen->SetLevelMesh(camera->Level->levelMesh);

	// Update the attenuation flag of all light defaults for each viewpoint.
	// This function will only do something if the setting differs.
	FLightDefaults::SetAttenuationForLevel(!!(camera->Level->flags3 & LEVEL3_ATTENUATE));

	// Render (potentially) multiple views for stereo 3d
	// Fixme. The view offsetting should be done with a static table and not require setup of the entire render state for the mode.
	auto vrmode = VRMode::GetVRMode(mainview && toscreen);
	const int eyeCount = vrmode->mEyeCount;
	// DoomVR: the red dot crosshair's point - where the weapon's shot would
	// land now - found once a frame for both eyes to draw; hidden under a
	// menu, in photo mode, on the automap and from any camera but the
	// player's own.
	if (mainview && toscreen)
	{
		DVector3 dot;
		const bool show = DoomVR_Active() && menuactive == MENU_Off && !automapactive && !DoomVR_PhotoMode() &&
			camera == players[consoleplayer].mo && DoomVR_CrosshairShot(dot, mainvp.Angles.Yaw, mainvp.Pos);
		DoomVR_SetCrosshairPoint(show, dot.X, dot.Y, dot.Z);
		// A desk test: every frame, the drawn body yaw and the dot's direction
		// from the drawn place - in a smooth turn the gap must stay steady.
		if (vr_debug_dottrack && show)
			Printf(PRINT_NONOTIFY, "DOTTRACK %.3f %.3f\n", mainvp.Angles.Yaw.Normalized360().Degrees(),
			       (DVector2(dot.X, dot.Y) - mainvp.Pos.XY()).Angle().Normalized360().Degrees());
		if (vr_debug_dottrack && show)
			Printf(PRINT_NONOTIFY, "DOTAT %.1f %.1f %.1f\n", dot.X, dot.Y, dot.Z);
	}
	/*
		DoomVR: both eyes in one pass (GL_OVR_multiview2), where the GL has
		it. The level is walked, sorted and drawn ONCE, from a middle eye half
		way between the two, into a two-layer picture; the shader moves each
		vertex on to each real eye (HWViewpointUniforms::mEyeClip). On a
		standalone headset the processor, not the graphics chip, is what
		misses frames (Steam Frame, 30 Nov 2026: 1 frame in 4 late, 26%
		reprojected), and drawing every eye on its own did all its work twice.
	*/
	const bool vrOnePass = eyeCount == 2 && vrmode->mEyes[0].mHeadsetEye && DoomVR_MultiviewFrame();
	const int passes = vrOnePass ? 1 : eyeCount;
	DoomVR_SetOnePass(vrOnePass);
	screen->FirstEye();
	for (int eye_ix = 0; eye_ix < passes; ++eye_ix)
	{
		const auto& eye = vrmode->mEyes[eye_ix];
		screen->SetViewportRects(bounds);

		if (mainview) // Bind the scene frame buffer and turn on draw buffers used by ssao
		{
			bool useSSAO = (gl_ssao != 0);
			screen->SetSceneRenderTarget(useSSAO);
			RenderState.SetPassType(useSSAO ? GBUFFER_PASS : NORMAL_PASS);
			RenderState.EnableDrawBuffers(RenderState.GetPassDrawBufferCount(), true);
		}

		auto di = HWDrawInfo::StartDrawInfo(mainvp.ViewLevel, nullptr, mainvp, nullptr);
		auto& vp = di->Viewpoint;
		VSMatrix vrEyeView[2];

		if (eye.mHeadsetEye)
		{
			const int headsetEye = vrOnePass ? 2 : eye.mHeadsetEye - 1;
			DoomVR_SetDrawingEye(headsetEye);

			// DoomVR: this eye looks where the head looks, from where the eye
			// is. Only this eye's copy of the viewpoint changes; the player's
			// own angles still drive aim and movement.
			auto applyEye = [&](FRenderViewpoint& v, int e)
			{
				const DoomVR_EyeView ev = DoomVR_GetEyeView(e, v.Angles.Yaw.Degrees(), v.TicFrac);
				v.Angles.Yaw += DAngle::fromDeg(ev.yaw);
				v.Angles.Roll = DAngle::fromDeg(ev.roll);
				v.HWAngles.Roll = FAngle::fromDeg((float)ev.roll);

				// The head's pitch is a real rotation of the eye and goes to the
				// view matrix as it is. The playsim angle is the one whose
				// pixel-stretched equivalent that is - R_SetupFrame's correction
				// run backwards - because culling and sprites work from it.
				v.HWAngles.Pitch = FAngle::fromDeg((float)ev.pitch);
				const double stretch = v.ViewLevel->info->pixelstretch;
				v.Angles.Pitch = DAngle::fromRad(atan(tan(ev.pitch * (M_PI / 180.0)) / stretch));

				v.Pos += DVector3(ev.dx, ev.dy, ev.dz);
			};

			// DoomVR: the wall fade. From the body's eye point to this eye: a
			// wall, floor or ceiling in between means the head is in it or
			// past it, and the eye fades to black over the next 6 units
			// (15 cm) rather than showing the map from inside.
			auto wallFade = [&](const DVector3& at) -> float
			{
				if (!DoomVR_WallFadeEnabled() || mainvp.sector == nullptr) return 0;
				const DVector3 from = mainvp.Pos;
				const DVector3 d = at - from;
				const double dist = d.Length();
				if (dist > 0.5)
				{
					FTraceResults tr;
					if (Trace(from, mainvp.sector, d / dist, dist, ActorFlags::FromInt(0), 0, nullptr, tr) &&
					    (tr.HitType == TRACE_HitWall || tr.HitType == TRACE_HitFloor || tr.HitType == TRACE_HitCeiling))
						return float((dist - tr.Distance + 1.0) / 6.0);
				}
				return 0;
			};

			float fade = 0;
			if (vrOnePass)
			{
				// Each real eye's own view matrix, as SetupView would make it,
				// for the shader's move from the middle eye; the fade is the
				// deeper eye's, over both.
				for (int e = 0; e < 2; ++e)
				{
					FRenderViewpoint eyeVp = vp;
					applyEye(eyeVp, e);
					eyeVp.SetViewAngle(r_viewwindow);
					di->SetViewMatrix(eyeVp.HWAngles, eyeVp.Pos.X, eyeVp.Pos.Y, eyeVp.Pos.Z, false, false);
					vrEyeView[e] = di->VPUniforms.mViewMatrix;
					fade = std::max(fade, wallFade(eyeVp.Pos));
				}
				applyEye(vp, 2);
			}
			else
			{
				applyEye(vp, headsetEye);
				fade = wallFade(vp.Pos);
			}
			DoomVR_SetEyeFade(fade);
		}
		else DoomVR_SetEyeFade(0);

		di->Set3DViewport(RenderState);
		di->SetViewArea();
		auto cm = di->SetFullbrightFlags(mainview ? vp.camera->player : nullptr);
		float flash = 1.f;

		// Only used by the GLES2 renderer
		RenderState.SetSpecialColormap(cm, flash);

		di->Viewpoint.FieldOfView = DAngle::fromDeg(fov);	// Set the real FOV for the current scene (it's not necessarily the same as the global setting in r_viewpoint)

		// Stereo mode specific perspective projection
		float inv_iso_dist = 1.0f;
		bool iso_ortho = (camera->ViewPos != NULL) && (camera->ViewPos->Flags & VPSF_ORTHOGRAPHIC);
		if (iso_ortho && (camera->ViewPos->Offset.Length() > 0)) inv_iso_dist = 1.0/camera->ViewPos->Offset.Length();
		di->VPUniforms.mProjectionMatrix = eye.GetProjection(fov, ratio, fovratio * inv_iso_dist, iso_ortho);
		di->ProjectionMatrix2 = eye.GetProjection(fov, ratio, fovratio, false); // Regular ol' perspective projection matrix

		// Stereo mode specific viewpoint adjustment
		vp.Pos += eye.GetViewShift(vp.HWAngles.Yaw.Degrees());

		// DoomVR, one pass: each eye's clip matrix from the middle eye's view
		// space - its own projection after its own place and turn relative to
		// the middle eye (a rigid move, so it holds through portals and
		// mirrors, whose views are the middle eye's moved).
		if (vrOnePass)
		{
			FRenderViewpoint cv = vp;
			cv.SetViewAngle(r_viewwindow);
			di->SetViewMatrix(cv.HWAngles, cv.Pos.X, cv.Pos.Y, cv.Pos.Z, false, false);
			VSMatrix middleInverse;
			di->VPUniforms.mViewMatrix.inverseMatrix(middleInverse);
			VSMatrix clip[2];
			for (int e = 0; e < 2; ++e)
			{
				float pm[16];
				DoomVR_EyeProjection(e, screen->GetZNear(), screen->GetZFar(), pm);
				clip[e].loadMatrix(pm);
				VSMatrix fromMiddle = vrEyeView[e];
				fromMiddle.multMatrix(middleInverse);
				clip[e].multMatrix(fromMiddle);
			}
			di->VPUniforms.SetStereo(clip[0], clip[1]);
		}
		di->SetupView(RenderState, vp.Pos.X, vp.Pos.Y, vp.Pos.Z, false, false);

		di->ProcessScene(toscreen);

		if (mainview)
		{
			PostProcess.Clock();
			if (toscreen) di->EndDrawScene(mainvp.sector, RenderState); // do not call this for camera textures.

			if (RenderState.GetPassType() == GBUFFER_PASS) // Turn off ssao draw buffers
			{
				RenderState.SetPassType(NORMAL_PASS);
				RenderState.EnableDrawBuffers(1);
			}

			screen->PostProcessScene(false, cm, flash, [&]() { di->DrawEndScene2D(mainvp.sector, RenderState); });
			PostProcess.Unclock();
		}
		// Reset colormap so 2D drawing isn't affected
		RenderState.SetSpecialColormap(CM_DEFAULT, 1);

		di->EndDrawInfo();
		if (passes - eye_ix > 1)
			screen->NextEye(eyeCount);
	}
	DoomVR_SetOnePass(false);

	return mainvp.sector;
}

void DoWriteSavePic(FileWriter* file, ESSType ssformat, uint8_t* scr, int width, int height, sector_t* viewsector, bool upsidedown)
{
	PalEntry palette[256];
	PalEntry modulateColor;
	auto blend = V_CalcBlend(viewsector, &modulateColor);
	int pixelsize = 1;
	// Apply the screen blend, because the renderer does not provide this.
	if (ssformat == SS_RGB)
	{
		int numbytes = width * height * 3;
		pixelsize = 3;
		if (modulateColor != 0xffffffff)
		{
			float r = modulateColor.r / 255.f;
			float g = modulateColor.g / 255.f;
			float b = modulateColor.b / 255.f;
			for (int i = 0; i < numbytes; i += 3)
			{
				scr[i] = uint8_t(scr[i] * r);
				scr[i + 1] = uint8_t(scr[i + 1] * g);
				scr[i + 2] = uint8_t(scr[i + 2] * b);
			}
		}
		float iblendfac = 1.f - blend.W;
		blend.X *= blend.W;
		blend.Y *= blend.W;
		blend.Z *= blend.W;
		for (int i = 0; i < numbytes; i += 3)
		{
			scr[i] = uint8_t(scr[i] * iblendfac + blend.X);
			scr[i + 1] = uint8_t(scr[i + 1] * iblendfac + blend.Y);
			scr[i + 2] = uint8_t(scr[i + 2] * iblendfac + blend.Z);
		}
	}
	else
	{
		// Apply the screen blend to the palette. The colormap related parts get skipped here because these are already part of the image.
		DoBlending(GPalette.BaseColors, palette, 256, uint8_t(blend.X), uint8_t(blend.Y), uint8_t(blend.Z), uint8_t(blend.W * 255));
	}

	int pitch = width * pixelsize;
	if (upsidedown)
	{
		scr += ((height - 1) * width * pixelsize);
		pitch *= -1;
	}

	M_CreatePNG(file, scr, ssformat == SS_PAL ? palette : nullptr, ssformat, width, height, pitch, vid_gamma);
}

//===========================================================================
//
// Render the view to a savegame picture
//
//===========================================================================

void WriteSavePic(player_t* player, FileWriter* file, int width, int height)
{
	if (!V_IsHardwareRenderer())
	{
		SWRenderer->WriteSavePic(player, file, width, height);
	}
	else
	{
		IntRect bounds;
		bounds.left = 0;
		bounds.top = 0;
		bounds.width = width;
		bounds.height = height;
		auto& RenderState = *screen->RenderState();

		// we must be sure the GPU finished reading from the buffer before we fill it with new data.
		screen->WaitForCommands(false);

		// Switch to render buffers dimensioned for the savepic
		screen->SetSaveBuffers(true);
		screen->ImageTransitionScene(true);

		hw_postprocess.SetTonemapMode(level.info ? level.info->tonemap : ETonemapMode::None);
		hw_ClearFakeFlat();
		screen->mVertexData->Reset();
		RenderState.SetVertexBuffer(screen->mVertexData);
		screen->mLights->Clear();
		screen->mBones->Clear();
		screen->mViewpoints->Clear();

		// This shouldn't overwrite the global viewpoint even for a short time.
		FRenderViewpoint savevp;
		sector_t* viewsector = RenderViewpoint(savevp, players[consoleplayer].camera, &bounds, r_viewpoint.FieldOfView.Degrees(), 1.6f, 1.6f, true, false);
		RenderState.EnableStencil(false);
		RenderState.SetNoSoftLightLevel();

		TArray<uint8_t> scr(width * height * 3, true);
		screen->CopyScreenToBuffer(width, height, scr.Data());

		DoWriteSavePic(file, SS_RGB, scr.Data(), width, height, viewsector, screen->FlipSavePic());

		// Switch back the screen render buffers
		screen->SetViewportRects(nullptr);
		screen->SetSaveBuffers(false);
	}
}

//===========================================================================
//
// Renders the main view
//
//===========================================================================

static void CheckTimer(FRenderState &state, uint64_t ShaderStartTime)
{
	// if firstFrame is not yet initialized, initialize it to current time
	// if we're going to overflow a float (after ~4.6 hours, or 24 bits), re-init to regain precision
	if ((state.firstFrame == 0) || (screen->FrameTime - state.firstFrame >= 1 << 24) || ShaderStartTime >= state.firstFrame)
		state.firstFrame = screen->FrameTime - 1;
}


sector_t* RenderView(player_t* player)
{
	auto RenderState = screen->RenderState();
	RenderState->SetVertexBuffer(screen->mVertexData);
	screen->mVertexData->Reset();
	hw_postprocess.SetTonemapMode(level.info ? level.info->tonemap : ETonemapMode::None);

	if (level.flags3 & LEVEL3_NOAMBIENTOCCLUSION)
	{
		hw_postprocess.SetNoAmbientOcclusion();
	}

	sector_t* retsec;
	if (!V_IsHardwareRenderer())
	{
		screen->SetActiveRenderTarget();	// only relevant for Vulkan

		if (!swdrawer) swdrawer = new SWSceneDrawer;
		retsec = swdrawer->RenderView(player);
	}
	else
	{
		hw_ClearFakeFlat();

		iter_dlightf = iter_dlight = draw_dlight = draw_dlightf = 0;

		checkBenchActive();

		// reset statistics counters
		ResetProfilingData();

		// Get this before everything else
		if (cl_capfps || r_NoInterpolate) r_viewpoint.TicFrac = 1.;
		else r_viewpoint.TicFrac = I_GetTimeFrac();

		screen->mLights->Clear();
		screen->mBones->Clear();
		screen->mViewpoints->Clear();

		// NoInterpolateView should have no bearing on camera textures, but needs to be preserved for the main view below.
		bool saved_niv = NoInterpolateView;
		NoInterpolateView = false;

		// Shader start time does not need to be handled per level. Just use the one from the camera to render from.
		if (player->camera)
			CheckTimer(*RenderState, player->camera->Level->ShaderStartTime);

		// Draw all canvases that changed
		for (FCanvas* canvas : AllCanvases)
		{
			if (canvas->Tex && canvas->Tex->CheckNeedsUpdate())
			{
				screen->RenderTextureView(canvas->Tex, [=](IntRect& bounds)
					{
						screen->SetViewportRects(&bounds);
						Draw2D(&canvas->Drawer, *screen->RenderState(), 0, 0, canvas->Tex->GetWidth(), canvas->Tex->GetHeight());
						canvas->Drawer.Clear();
					});
				canvas->Tex->SetUpdated(true);
			}
		}

		// prepare all camera textures that have been used in the last frame.
		// This must be done for all levels, not just the primary one!
		for (auto Level : AllLevels())
		{
			Level->canvasTextureInfo.UpdateAll([&](AActor* camera, FCanvasTexture* camtex, double fov)
				{
					screen->RenderTextureView(camtex, [=](IntRect& bounds)
						{
							FRenderViewpoint texvp;
							float ratio = camtex->aspectRatio / Level->info->pixelstretch;
							RenderViewpoint(texvp, camera, &bounds, fov, ratio, ratio, false, false);
						});
				});
		}
		NoInterpolateView = saved_niv;

		// now render the main view
		float fovratio;
		float ratio = r_viewwindow.WidescreenRatio;
		if (r_viewwindow.WidescreenRatio >= 1.3f)
		{
			fovratio = 1.333333f;
		}
		else
		{
			fovratio = ratio;
		}

		screen->ImageTransitionScene(true); // Only relevant for Vulkan.

		retsec = RenderViewpoint(r_viewpoint, player->camera, NULL, r_viewpoint.FieldOfView.Degrees(), ratio, fovratio, true, true);
	}
	All.Unclock();
	return retsec;
}
