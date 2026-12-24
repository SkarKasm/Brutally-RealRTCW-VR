/*
===========================================================================

RealRTCW-VR
Copyright (C) 2026 RealRTCW-VR contributors

This file is part of RealRTCW-VR, a VR port of RealRTCW.

RealRTCW-VR is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

===========================================================================
*/

// gore_draw.h -- voxel gore (cgame cg_gore.cpp / cg_brutalgore.cpp), what the renderer draws of it
//
// Ported from Brutally RealRTCW VR's qcommon/vr_gore.h. A wounded body's skin has holes where its
// voxel body (cgame/gore/gorecore.cpp) was carved: the cgame works out, for each of the model's
// surfaces (all the TIKI's SKD meshes, in the order the renderer walks them), which triangles stay
// whole and which pieces of the others (sub triangles, as barycentric corners of the triangle they
// come from) are left, and the renderer draws just those, skinned as usual (renderergl1
// tr_model.cpp RB_SkelMesh). The wound walls (the flesh) are a separate mesh the cgame poses
// itself, drawn for a second copy of the body with the flesh shader.
//
// It reaches the renderer in refEntity_t.goreDraw (renderercommon/tr_types.h), with goreMode
// saying which of the two this copy of the body is. The drawing stays valid until the frame is
// drawn.

#ifndef VR_GORE_H
#define VR_GORE_H

#define VRG_MAGIC           0x56524758      // "VRGX"
#define VRG_HEAD_MAGIC      0x56524748      // "VRGH": refEntity_t.ragdollMagic of a head (md3 / mdc)
#define VRG_TRAILER_FLOATS  3               // the magic and the address (two 32 bit halves)

#define GORE_DRAW_NONE      0
#define GORE_DRAW_SKIN      1               // the skin with the holes left out
#define GORE_DRAW_FLESH     2               // only the wound walls (and the blood runs on them)
#define GORE_DRAW_SOAK      3               // only the blood soaked into the cloth round them (it darkens what is there)

#define VRG_MAX_SURFS       64              // surfaces of all of a model's meshes (OpenMoHAA: a TIKI can hold several SKD meshes)
#define VRG_SUB_FLOATS      10              // a sub triangle: its triangle, then 3 corners x 3 weights

#define VRG_SUBVERT_FLOATS  4               // a corner: its triangle, then its 3 weights

typedef struct {
	int         numVerts, numTriangles;     // must match the surface drawn, else it's drawn whole
	int         numKeep;                    // < 0: the surface is untouched
	const int   *keep;                      // triangles drawn whole
	int         numSub;
	const float *sub;                       // VRG_SUB_FLOATS each
	int         numSubVerts;                // the same, corners shared: what is drawn
	const float *subVerts;                  // VRG_SUBVERT_FLOATS each
	const int   *subIndexes;                // 3 a sub triangle
} vrGoreSurf_t;

typedef struct vrGoreDraw_s {
	int             numSurfaces;
	vrGoreSurf_t    surf[VRG_MAX_SURFS];

	// the wound walls, posed this frame (the model's space), coloured and lit
	int             numFleshVerts, numFleshIndexes;
	const float     *fleshXyz;              // 3 each
	const float     *fleshNormal;           // 3 each
	const unsigned char *fleshRGBA;         // 4 each
	const int       *fleshIndexes;

	// the soaked cloth, posed likewise: colours to multiply the skin by
	int             numSoakVerts, numSoakIndexes;
	const float     *soakXyz, *soakNormal;
	const unsigned char *soakRGBA;
	const int       *soakIndexes;
} vrGoreDraw_t;

#endif
