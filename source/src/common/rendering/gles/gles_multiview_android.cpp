/*
** gles_multiview_android.cpp
**
** DoomVR: both eyes in one pass on a standalone headset (GL_OVR_multiview2).
** The scene goes into a two-layer picture, one layer an eye, drawn once:
** the vertex shader places each vertex for each eye (gl_ViewID_OVR). Then
** each layer is copied out for that eye's hand-over, through the same
** present step as before.
**
** OpenGL ES 3 straight from the system, as the GPU timer is: the engine's
** own loader knows OpenGL ES 2 only.
**
**---------------------------------------------------------------------------
**
** Copyright 2026 Game Or Die
**
** SPDX-License-Identifier: GPL-3.0-or-later
**
**---------------------------------------------------------------------------
*/

#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>
#include <EGL/egl.h>
#include <string.h>

int Printf(const char* format, ...);

namespace
{
	typedef void (*FramebufferTextureMultiviewOVR)(GLenum target, GLenum attachment, GLuint texture, GLint level,
	                                               GLint baseViewIndex, GLsizei numViews);
	FramebufferTextureMultiviewOVR gFramebufferTextureMultiview = nullptr;
	int gHave = -1;	// -1 not asked yet, 0 no, 1 yes

	GLuint gColor = 0, gDepth = 0, gFbo = 0, gReadFbo = 0;
	int gW = 0, gH = 0;

	void Free()
	{
		if (gFbo) glDeleteFramebuffers(1, &gFbo);
		if (gReadFbo) glDeleteFramebuffers(1, &gReadFbo);
		if (gColor) glDeleteTextures(1, &gColor);
		if (gDepth) glDeleteTextures(1, &gDepth);
		gFbo = gReadFbo = gColor = gDepth = 0;
		gW = gH = 0;
	}
}

// Whether this GL can draw two views in one pass.
bool DoomVR_MvSupported()
{
	if (gHave < 0)
	{
		const char* ext = (const char*)glGetString(GL_EXTENSIONS);
		gHave = 0;
		if (ext && strstr(ext, "GL_OVR_multiview2"))
		{
			gFramebufferTextureMultiview = (FramebufferTextureMultiviewOVR)eglGetProcAddress("glFramebufferTextureMultiviewOVR");
			gHave = gFramebufferTextureMultiview != nullptr ? 1 : 0;
		}
		GLint maxViews = 0;
		if (gHave) glGetIntegerv(0x9631 /* GL_MAX_VIEWS_OVR */, &maxViews);
		if (maxViews < 2) gHave = 0;
		Printf("DoomVR: both eyes in one pass (GL_OVR_multiview2): %s\n", gHave ? "yes" : "not on this GL - each eye drawn on its own");
	}
	return gHave == 1;
}

// The two-layer scene target at this size, made or remade as needed. False if
// the GL would not make it (the caller then draws each eye on its own).
bool DoomVR_MvEnsure(int w, int h)
{
	if (!DoomVR_MvSupported()) return false;
	if (gFbo && gW == w && gH == h) return true;
	Free();

	GLint oldTex = 0, oldFbo = 0;
	glGetIntegerv(GL_TEXTURE_BINDING_2D_ARRAY, &oldTex);
	glGetIntegerv(GL_FRAMEBUFFER_BINDING, &oldFbo);

	glGenTextures(1, &gColor);
	glBindTexture(GL_TEXTURE_2D_ARRAY, gColor);
	glTexStorage3D(GL_TEXTURE_2D_ARRAY, 1, GL_RGBA8, w, h, 2);
	glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

	glGenTextures(1, &gDepth);
	glBindTexture(GL_TEXTURE_2D_ARRAY, gDepth);
	glTexStorage3D(GL_TEXTURE_2D_ARRAY, 1, GL_DEPTH24_STENCIL8, w, h, 2);

	glGenFramebuffers(1, &gFbo);
	glBindFramebuffer(GL_FRAMEBUFFER, gFbo);
	gFramebufferTextureMultiview(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, gColor, 0, 0, 2);
	gFramebufferTextureMultiview(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, gDepth, 0, 0, 2);
	const GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);

	glGenFramebuffers(1, &gReadFbo);

	glBindTexture(GL_TEXTURE_2D_ARRAY, oldTex);
	glBindFramebuffer(GL_FRAMEBUFFER, oldFbo);

	if (status != GL_FRAMEBUFFER_COMPLETE)
	{
		Printf("DoomVR: the two-layer eye target is not complete (0x%x) - each eye drawn on its own\n", status);
		Free();
		gHave = 0;
		return false;
	}
	gW = w;
	gH = h;
	Printf("DoomVR: both eyes drawn in one pass, %dx%d a layer\n", w, h);
	return true;
}

void DoomVR_MvBind()
{
	glBindFramebuffer(GL_FRAMEBUFFER, gFbo);
}

// One eye's layer into a plain framebuffer (the scene buffer the present step reads).
void DoomVR_MvCopyLayer(int eye, unsigned dstFbo)
{
	if (!gFbo) return;
	glBindFramebuffer(GL_READ_FRAMEBUFFER, gReadFbo);
	glFramebufferTextureLayer(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, gColor, 0, eye);
	glReadBuffer(GL_COLOR_ATTACHMENT0);
	glBindFramebuffer(GL_DRAW_FRAMEBUFFER, dstFbo);
	glBlitFramebuffer(0, 0, gW, gH, 0, 0, gW, gH, GL_COLOR_BUFFER_BIT, GL_NEAREST);
	glBindFramebuffer(GL_FRAMEBUFFER, dstFbo);
}
