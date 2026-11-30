/*
** hw_viewpointuniforms.h
**
**
**
**---------------------------------------------------------------------------
**
** Copyright 2017-2025 GZDoom Maintainers and Contributors
** Copyright 2025-2026 UZDoom Maintainers and Contributors
**
** SPDX-License-Identifier: GPL-3.0-or-later
**
**---------------------------------------------------------------------------
**
*/

#pragma once

#include "matrix.h"

struct HWDrawInfo;

enum class ELightBlendMode : uint8_t
{
	CLAMP = 0,
	CLAMP_COLOR = 1,
	NOCLAMP = 2,

	DEFAULT = CLAMP,
};

struct HWViewpointUniforms
{
	VSMatrix mProjectionMatrix;
	VSMatrix mViewMatrix;
	VSMatrix mNormalViewMatrix;
	FVector4 mCameraPos;
	FVector4 mClipLine;

	float mGlobVis = 1.f;
	int mPalLightLevels = 0;
	int mViewHeight = 0;
	float mClipHeight = 0.f;
	float mClipHeightDirection = 0.f;
	int mShadowmapFilter = 1;

	int mLightBlendMode = 0;

	float mThickFogDistance = -1.f;
	float mThickFogMultiplier = 30.f;

	// DoomVR: both eyes in one pass (multiview, GLES only - after everything
	// the GL and Vulkan uniform blocks read, so their layouts are untouched).
	// With mStereo set, eye e's clip position is mEyeClip[e] * (view matrix *
	// world position), for as long as the projection is still mStereoRef: a
	// copy that puts its own projection in (a 2D overlay) draws the same in
	// both eyes through that, unless it sets its own pair.
	int mStereo = 0;
	VSMatrix mStereoRef;
	VSMatrix mEyeClip[2];

	void SetStereo(const VSMatrix& eye0, const VSMatrix& eye1)
	{
		mStereo = 1;
		mStereoRef = mProjectionMatrix;
		mEyeClip[0] = eye0;
		mEyeClip[1] = eye1;
	}

	void CalcDependencies()
	{
		mNormalViewMatrix.computeNormalMatrix(mViewMatrix);
	}
};
