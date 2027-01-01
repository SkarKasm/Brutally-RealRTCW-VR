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

// cg_gore.h -- voxel gore: the C side's view of cg_gore.cpp (gore/gorecore.cpp underneath)
//
// Everything is in a model's own space and units. Poses are 12 floats a bone, the way the
// renderer takes them (refEntity_t.ragdollBones): a 3x3 matrix by rows, then the translation.
// Handles are small integers, 0 means none.

#ifndef CG_GORE_H
#define CG_GORE_H

#include "../qcommon/vr_gore.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
	int     cells;          // voxels it took out (0: it missed the body)
	int     boneCells;      // of them bone
	int     exited;         // it came out the other side
	float   length;         // how far it went through the body
	float   entry[3], exit[3];      // where it went in and stopped / came out (the pose it was shot in)
	int     bone;                   // the bone it was taken in through
	float   restEntry[3], restExit[3], restDir[3];     // the same in the rest pose (Gore_RestToPose)
} goreShot_t;

#define GORE_DETAILS    3

// one blood: the flesh, the runs, the soaked cloth, what is in the air and what is on the ground
#define GORE_BLOOD_R    0.27f
#define GORE_BLOOD_G    0.012f
#define GORE_BLOOD_B    0.009f

void        Gore_Shutdown( void );      // frees everything (a new level)
void        Gore_NewFrame( void );      // once a frame: wounds are worked out again one body a frame

// the bones that go in bodies and heads: models/vr_gore/skeleton.obj's text (NULL: bone rods and a
// skull shell, as before). Before any model is loaded. Returns how many bones it has.
int         Gore_SetSkeleton( const char *text, int size );

// the organs that go in with them: models/brutalgore/organs.obj's text (NULL: none), in the
// skeleton's space. After Gore_SetSkeleton, before any model is loaded. Returns how many.
int         Gore_SetOrgans( const char *text, int size );

// may a round that goes through a skull leave a hole in it (1), or is the skull always whole (0)
void        Gore_SkullOpens( int on );

// a skeletal model: its .mds file, the pose its voxel body is made in, its bones' parents,
// flags (1: a tag) and names (32 chars each). cell: voxel size in model units.
int         Gore_LoadModel( const void *mds, int size, const float *restPose, int numBones,
							const int *parents, const int *flags, const char *names, float cell );

// OpenMoHAA: one model unit in metres (RTCW's inch, 0.0254, until it is set). Before any model.
void        Gore_SetUnits( float metresPerUnit );

// a skeletal model as plain arrays (OpenMoHAA's SKD meshes): surfaces in the order the renderer
// numbers them, each vertex's weights weights[weightFirst[v]] to weights[weightFirst[v + 1] - 1],
// bone indexes into restPose / parents / flags / names
typedef struct {
	int     bone;
	float   weight;
	float   offset[3];      // in that bone's space
} goreWeight_t;

typedef struct {
	int                 numVerts, numTriangles;
	const int           *triangles;     // 3 each
	const float         *normals;       // 3 each, in the space of the vertex's first bone
	const int           *weightFirst;   // numVerts + 1
	const goreWeight_t  *weights;
	int                 gear;           // worn, not him (a helmet, a pack, pouches): no flesh in it, no
										// holes cut in it, and it goes with the bone it hangs on
} goreSurface_t;

void        Gore_SpreadRest( float *pose, int numBones, const int *parents, const char *names );
int         Gore_LoadMesh( const goreSurface_t *surfaces, int numSurfaces, const float *restPose, int numBones,
						   const int *parents, const int *flags, const char *names, float cell );

// The same on a thread of its own (a third of a second's work): a job, 0 if it can't be done. The
// arrays are copied first. Gore_LoadDone: 0 not yet (wait: until it is), else the model, or -1.
int         Gore_LoadMeshBegin( const goreSurface_t *surfaces, int numSurfaces, const float *restPose, int numBones,
								const int *parents, const int *flags, const char *names, float cell );
int         Gore_LoadDone( int job, int wait );

// on: wounds are worked out on another thread, and drawn a frame or few later, so no shot holds
// a frame up. Off (as it starts): there and then, one body a frame (Gore_NewFrame).
void        Gore_Async( int on );

// a head (.md3 / .mdc): rigid, one bone (pose: 12 floats of the identity), a skull in it
int         Gore_LoadHead( const void *data, int size, float cell );
void        Gore_ModelCentre( int model, float out[3] );

int         Gore_NewBody( int model );      // a fresh copy of the model's voxel body
void        Gore_FreeBody( int body );
int         Gore_BodyModel( int body );
int         Gore_BodiesInUse( void );

// a bullet through body at point along dir (both in the pose it was drawn in)
int         Gore_Shot( int body, const float *pose, const float point[3], const float dir[3],
					   float radiusIn, float radiusOut, float energy, goreShot_t *out );
// where a shot meets the skin and leaves again, as Gore_Shot, opening nothing. 0: it missed
int         Gore_Probe( int body, const float *pose, const float point[3], const float dir[3], goreShot_t *out );

// as Gore_Shot, a pistol's or submachine gun's round: through bones as well, but it never comes out
int         Gore_ShotSmall( int body, const float *pose, const float point[3], const float dir[3],
							float radius, float energy, goreShot_t *out );

// A blast from origin (the pose's space): flesh torn off him round the one place it caught him, ragged,
// up to depth (metres) deep, with a few splinters close by, and never the bones under it. Cells taken;
// at: that place (the pose's space).
int         Gore_Blast( int body, const float *pose, const float origin[3], float depth, unsigned seed );
int         Gore_BlastAt( int body, const float *pose, const float origin[3], float depth, unsigned seed, float at[3] );

// the limbs (and the neck) shot nearly through where they were hit: what still held is cut, for
// Gore_Sever to take them off. How many.
int         Gore_WeakLimbs( int body );

// Points on the skin at the edge of what has been torn or shot out of him (rest pose), the way out
// of him there, and none nearer another than it must be: up to max, those with the wound above them
// (the way gravity pulls, model space) before the others. For blood to run from (Gore_Bleed).
int         Gore_WoundEdges( int body, const float *pose, const float down[3], float points[][3], float outs[][3], int max, unsigned seed );

// How finely he is drawn: 0 all of it, up to GORE_DETAILS - 1 for a body a long way off.
void        Gore_SetDetail( int body, int detail );
void        Gore_SetTime( int ms );         // the game's clock (blood soaking into cloth)
int         Gore_DrawnTris( int body );     // how many triangles its last draw had

// the parts shot clean off the body: each becomes a body of its own (written to pieces, with
// its middle and its main bone in the rest pose), and is taken off this one. Returns how many.
int         Gore_Sever( int body, int *pieces, float centres[][3], int *bones, int max );

// a limb cut clean through between two bones' joints (t: how far from the first), all of it
// within radius of that line (units): a blast or a heavy round taking it off. Cells cut.
int         Gore_Chop( int body, int from, int to, float t, float radius );

// the bone a point of the pose is nearest (the one Gore_Shot / Gore_Slice would take it in through)
int         Gore_NearBone( int body, const float *pose, const float point[3] );

// a blade into body at point along dir (the pose it was drawn in). limbRadius 0: a slit where it
// went in, reach its half length (units), turned by roll. limbRadius over 0: a cut across the limb
// there, as far as reach from where the blade met it; blows close by carry on in the same cut, and
// *through is set once nothing holds the limb on (Gore_Sever then takes it off). Cells cut.
int         Gore_Slice( int body, const float *pose, const float point[3], const float dir[3],
						float limbRadius, float reach, float roll, goreShot_t *out, int *through );

// where a point of the rest pose is in pose (the bone it moves with)
void        Gore_RestToPose( int body, const float *pose, int bone, const float in[3], float out[3] );

// the bone a point of the rest pose moves with (the limb it's nearest)
int         Gore_RestBone( int body, const float in[3] );

// the skin nearest a point of the rest pose, of what faces hint's way (their dot over minDot):
// where it is and which way it faces there. How far off it was (units), under 0 if there's none
// (anchor, if given: that spot of the skin itself, to follow it as it bends, Gore_AnchorPose)
typedef struct {
	int     surf, tri;      // surf under 0: none
	float   bary[3];
} goreAnchor_t;
float       Gore_RestSurface( int body, const float in[3], const float hint[3], float minDot,
							  float out[3], float normal[3], goreAnchor_t *anchor );

// where an anchored spot of the skin is in pose, which way the skin faces there, and where a
// direction along the skin in the rest pose (restDir) points now. 0 if it can't be told
// (a rigid head, no anchor): place it by its bone then.
int         Gore_AnchorPose( int body, const float *pose, const goreAnchor_t *anchor, const float restDir[3],
							 float at[3], float normal[3], float dir[3] );

// blood running down the body from its wounds, after TTWVR by KUPOkinz (gore/bloodruns.cpp).
// unit: game units to one of TTWVR's (40 / 70); maxLive: runs bleeding on a body at once;
// countScale: how many runs a wound starts (1 as TTWVR)
void        Gore_RunsSettings( float unit, int maxLive, float countScale );
// a wound at a point of the rest pose (hint: the way out of the skin there): size in TTWVR's
// measure (2.4 a bullet), kind 0 a bullet, 1 a heavy hit, 2 a stab. The runs it started.
int         Gore_Bleed( int body, const float *pose, const float restPoint[3], const float restHint[3],
						float size, int kind, unsigned seed );
// once a frame, before Gore_Draw: the runs move on (down: the world's down in the model's space)
// and are made ready to draw with the flesh. Drops that fell off the body: 6 floats each (where,
// how fast, model space), how many.
int         Gore_RunsFrame( int body, const float *pose, const float down[3], int timeMs, float *drips, int maxDrips );
int         Gore_RunsCount( int body, int *live );
// a point of the pose (model space) in the rest pose, by the bone it's nearest
int         Gore_PoseToRest( int body, const float *pose, const float in[3], float out[3] );

// the body's holes and flesh to draw it in pose; light: ambient and directed colour (0..255)
// and the direction it comes from, in the model's space. Valid until the next call for it.
const vrGoreDraw_t *Gore_Draw( int body, const float *pose, const float ambient[3],
							   const float directed[3], const float lightDir[3] );

#ifdef __cplusplus
}
#endif

#endif
