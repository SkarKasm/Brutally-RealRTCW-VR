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

// cg_gore.cpp -- voxel gore: bullets carve each body's own voxel copy of itself (gore/gorecore.cpp)
//
// Each skeletal model is read from its .mds file once, put in one pose (the rest pose) and
// filled with voxels, its bones inside it as rods. A body that gets shot takes a copy of
// that. A shot is taken into the rest pose through the bone it hit nearest and carves a
// tube there (out the other side if it has the energy), so wounds stay put on the body
// whatever it does afterwards. From the voxels come what the renderer draws (vr_gore.h):
// the skin with the holes left out, and the wound walls (the flesh), each vertex moving
// with its own bone. A part shot clean off (once the body is dead) becomes a body of its own.
//
// gorecore works in metres, everything here in the model's units: METRES converts. RTCW's
// units are inches; OpenMoHAA's are smaller (Gore_SetUnits), so lengths that are really
// sizes of things (bone rods, grids) are given in inches and converted with INCH.
// Like cg_physics.cpp, a plain C interface (cg_gore.h) and nothing of the cgame's.

#include "cg_gore.h"
#include "../gore/gorecore.h"
#include "../gore/bloodruns.h"

#include <vector>
#include <thread>
#include <mutex>
#include <condition_variable>
#include <functional>
#include <deque>
#include <atomic>
#include <unordered_map>
#include <algorithm>
#include <memory>
#include <string>
#include <string.h>
#include <stdio.h>
#include <math.h>
#include <stdlib.h>

using gore::V3;

extern "C" {
static V3 TriNearest( V3 p, V3 a, V3 b, V3 c );
}

namespace {

float METRES = 0.0254f;             // a model unit in metres (RTCW: an inch; Gore_SetUnits)
const float INCH = 0.0254f;         // an inch in metres, for sizes given in inches
const int MAX_MODELS = 64;
const int MAX_BODIES = 36;          // bodies and the pieces shot off them
const int MAX_BONES = 128;

// --------------------------------------------------------------------------- the .mds file

#pragma pack(push, 4)
struct MdsHeader { int ident, version; char name[64]; float lodScale, lodBias; int numFrames, numBones, ofsFrames, ofsBones, torsoParent, numSurfaces, ofsSurfaces, numTags, ofsTags, ofsEnd; };
struct MdsSurface { int ident; char name[64], shader[64]; int shaderIndex, minLod, ofsHeader, numVerts, ofsVerts, numTriangles, ofsTriangles, ofsCollapseMap, numBoneReferences, ofsBoneReferences, ofsEnd; };
struct MdsWeight { int boneIndex; float boneWeight; float offset[3]; };
struct MdsVertex { float normal[3]; float texCoords[2]; int numWeights, fixedParent; float fixedDist; MdsWeight weights[1]; };
// heads: .md3, or .mdc (md3 with frames stored as small offsets from a few full ones)
struct Md3Header { int ident, version; char name[64]; int flags, numFrames, numTags, numSurfaces, numSkins, ofsFrames, ofsTags, ofsSurfaces, ofsEnd; };
struct Md3Surface { int ident; char name[64]; int flags, numFrames, numShaders, numVerts, numTriangles, ofsTriangles, ofsShaders, ofsSt, ofsXyzNormals, ofsEnd; };
struct MdcHeader { int ident, version; char name[64]; int flags, numFrames, numTags, numSurfaces, numSkins, ofsFrames, ofsTagNames, ofsTags, ofsSurfaces, ofsEnd; };
struct MdcSurface { int ident; char name[64]; int flags, numCompFrames, numBaseFrames, numShaders, numVerts, numTriangles, ofsTriangles, ofsShaders, ofsSt, ofsXyzNormals, ofsXyzCompressed, ofsFrameBaseFrames, ofsFrameCompFrames, ofsEnd; };
struct Md3XyzNormal { short xyz[3]; short normal; };
#pragma pack(pop)

// --------------------------------------------------------------------------- poses

struct Xf { float m[9]; float t[3]; };          // p = m p' + t (m by rows)

Xf PoseBone( const float *pose, int b ) {
	Xf x;
	memcpy( x.m, pose + b * 12, sizeof( x.m ) );
	memcpy( x.t, pose + b * 12 + 9, sizeof( x.t ) );
	return x;
}

Xf Inverse( const Xf &a ) {
	const float *m = a.m;
	float det = m[0] * ( m[4] * m[8] - m[5] * m[7] ) - m[1] * ( m[3] * m[8] - m[5] * m[6] ) + m[2] * ( m[3] * m[7] - m[4] * m[6] );
	float id = fabsf( det ) > 1e-12f ? 1.0f / det : 0.0f;
	Xf r;
	r.m[0] = ( m[4] * m[8] - m[5] * m[7] ) * id;
	r.m[1] = ( m[2] * m[7] - m[1] * m[8] ) * id;
	r.m[2] = ( m[1] * m[5] - m[2] * m[4] ) * id;
	r.m[3] = ( m[5] * m[6] - m[3] * m[8] ) * id;
	r.m[4] = ( m[0] * m[8] - m[2] * m[6] ) * id;
	r.m[5] = ( m[2] * m[3] - m[0] * m[5] ) * id;
	r.m[6] = ( m[3] * m[7] - m[4] * m[6] ) * id;
	r.m[7] = ( m[1] * m[6] - m[0] * m[7] ) * id;
	r.m[8] = ( m[0] * m[4] - m[1] * m[3] ) * id;
	for ( int i = 0; i < 3; i++ ) {
		r.t[i] = -( r.m[i * 3] * a.t[0] + r.m[i * 3 + 1] * a.t[1] + r.m[i * 3 + 2] * a.t[2] );
	}
	return r;
}

Xf Mul( const Xf &a, const Xf &b ) {        // a after b
	Xf r;
	for ( int i = 0; i < 3; i++ ) {
		for ( int j = 0; j < 3; j++ ) {
			r.m[i * 3 + j] = a.m[i * 3] * b.m[j] + a.m[i * 3 + 1] * b.m[3 + j] + a.m[i * 3 + 2] * b.m[6 + j];
		}
		r.t[i] = a.m[i * 3] * b.t[0] + a.m[i * 3 + 1] * b.t[1] + a.m[i * 3 + 2] * b.t[2] + a.t[i];
	}
	return r;
}

V3 Point( const Xf &x, V3 p ) {
	return { x.m[0] * p.x + x.m[1] * p.y + x.m[2] * p.z + x.t[0],
			 x.m[3] * p.x + x.m[4] * p.y + x.m[5] * p.z + x.t[1],
			 x.m[6] * p.x + x.m[7] * p.y + x.m[8] * p.z + x.t[2] };
}

V3 Dir( const Xf &x, V3 p ) {
	return { x.m[0] * p.x + x.m[1] * p.y + x.m[2] * p.z,
			 x.m[3] * p.x + x.m[4] * p.y + x.m[5] * p.z,
			 x.m[6] * p.x + x.m[7] * p.y + x.m[8] * p.z };
}

V3 ToV3( const float *f ) { return { f[0], f[1], f[2] }; }

float SegDist( V3 p, V3 a, V3 b, float *tOut = nullptr ) {
	V3 ab = b - a;
	float l2 = gore::dot( ab, ab );
	float t = l2 > 1e-12f ? gore::dot( p - a, ab ) / l2 : 0.0f;
	t = t < 0 ? 0 : ( t > 1 ? 1 : t );
	if ( tOut ) {
		*tOut = t;
	}
	return gore::len( p - ( a + ab * t ) );
}

// how thick the bone in the limb from this bone to its child is (inches)
float BoneRadius( const char *name ) {
	static const struct { const char *part; float r; } bones[] = {
		{ "Spine", 0.7f }, { "Pelvis", 1.2f }, { "Neck", 0.45f }, { "Clavicle", 0.3f }, { "UpperArm", 0.42f },
		{ "Forearm", 0.35f }, { "Thigh", 0.55f }, { "Calf", 0.45f }, { "Foot", 0.3f },
	};
	for ( auto &b : bones ) {
		if ( strstr( name, b.part ) ) {
			return b.r;
		}
	}
	return 0;
}

// --------------------------------------------------------------------------- models and bodies

struct Surf {
	int numVerts = 0, numTris = 0;
	std::vector<V3> xyz, nrm;       // rest pose, metres
	std::vector<int> tri;
	// what each vertex hangs on (skeletal models): vertex v's weights are wts[wFirst[v]] to wts[wFirst[v + 1] - 1]
	struct Wt { int bone; float w; V3 off; };
	std::vector<int> wFirst;
	std::vector<Wt> wts;
	bool gear = false;              // worn: not flesh, never cut
	std::vector<uint8_t> mainBone;  // gear: the bone each triangle hangs on
};

struct Model {
	bool head = false;              // a rigid head: one bone, a skull shell, brains
	int headBone = -1, leftOf = -1, rightOf = -1;   // his head, and a bone on each side of him
	int numBones = 0;
	std::vector<Xf> rest, restInv;
	std::vector<int> parents, flags;
	std::vector<int8_t> side;       // -1 left, 1 right, 0 the middle (by the Biped name)
	std::vector<Surf> surfs;
	gore::VoxelBody vb;
	std::vector<uint8_t> island;    // filled voxels not joined to the body from the start (a flap, a pouch)
	// the blood runs' view of the skin (bloodruns.h): all the surfaces as one mesh, built the
	// first time it bleeds. triBase / vertBase: where each surface's own start in it
	std::unique_ptr<blood::Topology> topo;
	std::vector<int> triBase, vertBase;
	// the skin's vertices by where they are in the rest pose (FleshWeights): built the first
	// time a body of it is shot. SKIN_GRID metres a side, each vertex as its surface and number
	std::vector<std::vector<std::pair<int, int>>> skinGrid;
	std::vector<std::vector<std::vector<int>>> vertTris;     // surface, vertex: the triangles it is a corner of (BuildSkinGrid)
	int sgx = 0, sgy = 0, sgz = 0;
	V3 sgOrigin { 0, 0, 0 };
	// where a limb can be shot through: each cell of one in a slice of it (1 up), and what each
	// slice has in it to begin with
	struct Slice { int from, to; float t; int cells, bone; };
	std::vector<Slice> slices;          // [0] unused
	std::vector<uint8_t> sliceOf;
	// the skeleton itself (Gore_SetSkeleton), fitted to him: what is seen of his bones. The voxels
	// only say what stops a round and what is broken: a centimetre each, a skull of them is a lump.
	struct BoneVert { V3 p, n; uint8_t bone[2]; uint8_t organ; float w; float rgb[3]; };    // rest pose, metres; w: bone[0]'s share
	std::vector<BoneVert> boneV;
	std::vector<int> boneT;
	std::vector<V3> partMid;            // the middle of each bone's flesh, and its voxels (Gore_Blast)
	std::vector<int> partNum;
};

// what a vertex of the wound walls hangs on: up to four bones, as the skin round it does
struct FleshWt { uint8_t bone[4]; float w[4]; 	int surf, v[3];             // the skin it lies under: a triangle's corners, where on it (b),
	float b[3], at[3], hold;    // that point in the rest pose, and how far it is held to it (0: not)
};

// a body's blood runs (TTWVR's, bloodruns.cpp): the runs, the skin as posed for them, and the
// ribbons they're drawn as (added to the flesh: lit as the body is, vr_goreflesh)
struct BodyRuns {
	blood::Bleeder bleeder;
	std::vector<V3> posed;
	std::vector<float> posedFor;            // the pose posed was worked out for
	std::vector<uint8_t> alive;             // the triangles still there (not shot away)
	int aliveFor = -1;                      // Body::rebuilds alive was worked out for
	int lastTime = -1;
	float acc = 0;
	std::vector<float> rxyz, rnrm;          // the ribbons, model space
	std::vector<unsigned char> rrgba;
	std::vector<int> ridx;
	bool built = false;
	int builtFor = 0;                       // Body::carves it was built for
	explicit BodyRuns( uint32_t seed ) : bleeder( seed ) {}
};

int rebuildsLeft = 1;               // wounds worked out again this frame (Gore_NewFrame)
bool skullOpens = true;             // Gore_SkullOpens

// the model's own loose parts, so they're never taken for pieces shot off (or crumbs)
void MarkIslands( Model &m ) {
	gore::VoxelBody vb = m.vb;
	std::vector<gore::Piece> pcs = vb.pieces( 1 );
	m.island.assign( vb.state.size(), 0 );
	for ( size_t c = 0; c < vb.state.size(); c++ ) {
		int l = vb.labels()[c];
		if ( l >= 0 && !pcs[l].isMain ) {
			m.island[c] = 1;
		}
	}
}

// One step of cutting a triangle up round its wounds (Refiner::Run), in the order they were
// taken: how many steps it and those under it are, and which of the parts kept are theirs.
struct SkinNode { int size, emitAt, emitN; bool whole; };  // whole: all of it stays (one piece)

struct Job;

struct Body {
	int model = 0;
	std::shared_ptr<Job> job;       // its wounds being worked out on the other thread
	std::shared_ptr<Body> shadow;   // the copy they are worked out on (it keeps what BuildSkin keeps)
	std::vector<float> hurt;            // what each slice has been hit with (1: off)
	std::vector<int> left, leftBone;    // what is left of each of its limbs' slices (Model::slices)
	std::vector<uint8_t> lost;          // bones gone with a part shot off; a piece: all but its own
	std::unordered_map<uint64_t, int> wtSeen;   // FleshWeights: the walls' vertexes it has done before
	std::vector<FleshWt> wtKept;
	std::vector<V3> wtAt;
	std::vector<uint8_t> wtBone;
	bool piece = false;
	int sliceBone = -1;             // a knife's cut part way through a limb (Gore_Slice): its bone,
	float sliceAlong = 0;           // and how far along it
	gore::VoxelBody vb;
	std::vector<unsigned short> carvedBlocks;   // CountCarved: how many carved voxels in each block
	int cbx = 0, cby = 0, cbz = 0;
	bool dirty = true;
	std::vector<std::vector<int>> keep;
	std::vector<std::vector<float>> sub;
	// what keep and sub were last worked out from (the voxels as they were), and each
	// triangle's own share of them: a shot changes a few voxels, and only the triangles near
	// those are worked out again (BuildSkin)
	std::vector<uint8_t> seen;
	std::vector<std::vector<unsigned char>> triKeep;
	std::vector<std::vector<std::vector<float>>> triSub;
	std::vector<std::vector<std::vector<SkinNode>>> triTree;    // how each was cut up (Refiner)
	mutable std::vector<uint8_t> stays;     // CellStays' answer for each cell: 0 not asked yet, 1 stays, 2 gone
	gore::Mesh flesh;               // the wound walls, rest pose (metres)
	std::vector<FleshWt> fleshWt;   // and what each of its vertices hangs on (FleshWeights)
	// the lip: a strip of flesh hanging from the skin's cut edge down past the wound walls
	// (BuildLips), each piece of edge as two points of a skin triangle (barycentric) and the
	// third corner of the part of it the edge is on (which way the skin is)
	struct Lip { int surf, tri; float b[3][3]; };
	std::vector<Lip> lips;
	// the same pieces of skin with their corners shared (what the renderer draws): each vertex a
	// triangle and where on it, each piece three of those
	std::vector<std::vector<float>> subV;
	std::vector<std::vector<int>> subI;
	// the walls and the bones, all of them (0) and coarser for further off (BuildViews): which
	// vertexes, and the triangles between those
	struct View { std::vector<int> fv, fi, bv, bt; };
	View view[GORE_DETAILS];
	int detail = 0;
	// blood soaked into the cloth round the wounds (BuildSoak): points of the skin, how far each
	// is from the nearest cut edge (metres) and when that was cut
	struct Soak { int surf, tri; float b[3], dist; int born; };
	std::vector<Soak> soakV;
	std::vector<int> soakI;
	std::unordered_map<uint64_t, int> edgeBorn;
	std::vector<float> sxyz, snrm;
	std::vector<unsigned char> srgba;
	int soakUntil = 0, soakNext = 0;    // still spreading until then; its colours next worked out
	int carves = 0;                     // times its voxels have changed (the runs look again)
	std::vector<uint8_t> boneGone;      // the skeleton's triangles that went with a part shot off
	// the way each round went through him (rest pose, metres): what of the skeleton is in it is cut
	// out (BonesShown), and the corners that makes: boneV's from Model::boneV.size() up
	struct Bore { V3 a, d; float len, r0, r1; unsigned seed; };
	std::vector<Bore> bores;
	std::vector<Model::BoneVert> boneX;
	const Model::BoneVert &BoneAt( const Model &m, int i ) const {
		return i < (int)m.boneV.size() ? m.boneV[i] : boneX[i - m.boneV.size()];
	}
	std::vector<int> boneV, boneT;      // what shows of the skeleton: Model::boneV used, triangles of those
	std::vector<float> fxyz, fnrm;
	std::vector<unsigned char> frgba;
	std::vector<int> fidx;
	std::vector<int> fidxNow;     // those of them drawn in this pose (Gore_Draw)
	size_t fidxKey[3] = { 0, 0, 0 };   // what fidx was made for: rebuilds, wall indexes, lips
	vrGoreDraw_t draw;
	// what draw was worked out for: the same again (the other eye, a body lying still) is reused
	bool drawValid = false;
	std::vector<float> drawPose;
	float drawLight[9] = {};
	int rebuilds = 0;               // times Rebuild has worked out its skin
	std::unique_ptr<BodyRuns> runs;
	int fleshVerts = 0, fleshIndexes = 0;   // the flesh alone (the draw adds the runs to it)
	std::vector<float> cxyz, cnrm;          // flesh and runs together
	std::vector<unsigned char> crgba;
	std::vector<int> cidx;
};

std::atomic<int> goreNow { 0 };      // Gore_SetTime

std::unique_ptr<Model> models[MAX_MODELS + 1];
std::unique_ptr<Body> bodies[MAX_BODIES + 1];

Model *GetModel( int h ) { return h > 0 && h <= MAX_MODELS ? models[h].get() : nullptr; }
Body *GetBody( int h ) { return h > 0 && h <= MAX_BODIES ? bodies[h].get() : nullptr; }

int NewBodySlot() {
	for ( int i = 1; i <= MAX_BODIES; i++ ) {
		if ( !bodies[i] ) {
			return i;
		}
	}
	return 0;
}

// --------------------------------------------------------------------------- the skin's holes

// Is skin still there whose point a cell in from it is in cell x y z: that voxel is body.
// The answer for a cell outside the body takes a look all round it, and is asked over and over
// (every part a triangle is cut into asks at its corners), so it is kept (stays) until a voxel
// near it changes (BuildSkin).
bool CellStays( const Body &b, int x, int y, int z, bool cache = true ) {
	const gore::VoxelBody &vb = b.vb;
	uint8_t *known = nullptr;
	if ( vb.in( x, y, z ) ) {
		const int i = vb.id( x, y, z );
		uint8_t s = vb.state[i];
		if ( s == gore::BONE && vb.noBone && x > 0 && y > 0 && z > 0 && x < vb.nx - 1 && y < vb.ny - 1 && z < vb.nz - 1 ) {
			// (bare bone holds no skin: scraps of it were left all over a skull with its face blown off)
			const int step[3] = { 1, vb.nx, vb.nx * vb.ny };
			for ( int k = 0; k < 3; k++ ) {
				if ( vb.state[i - step[k]] == gore::CARVED || vb.state[i + step[k]] == gore::CARVED ) {
					return false;
				}
			}
			return true;
		}
		if ( s == gore::SOLID || s == gore::BONE ) {
			return true;
		}
		if ( s == gore::CARVED ) {
			return false;
		}
		known = cache ? &b.stays[i] : nullptr;
		if ( known && *known ) {
			return *known == 1;
		}
	}
	bool stays = !b.piece;      // nothing near: the body keeps it, a piece doesn't
	// outside the body (a thin part, under a cell across): the nearest voxel that isn't
	for ( int r = 1; r <= 2; r++ ) {
		float best = 1e9f;
		int found = -1;
		for ( int dz = -r; dz <= r; dz++ ) {
			for ( int dy = -r; dy <= r; dy++ ) {
				for ( int dx = -r; dx <= r; dx++ ) {
					int X = x + dx, Y = y + dy, Z = z + dz;
					if ( !vb.in( X, Y, Z ) ) {
						continue;
					}
					uint8_t s = vb.state[vb.id( X, Y, Z )];
					if ( s == gore::EMPTY ) {
						continue;
					}
					float d = (float)( dx * dx + dy * dy + dz * dz );
					if ( d < best ) {
						best = d;
						found = s;
					}
				}
			}
		}
		if ( found >= 0 ) {
			stays = found != gore::CARVED;
			break;
		}
	}
	if ( known ) {
		*known = stays ? 1 : 2;
	}
	return stays;
}

// is the skin at p (rest, metres, facing n) still there
bool SkinStays( const Body &b, V3 p, V3 n, bool cache = true ) {
	const gore::VoxelBody &vb = b.vb;
	V3 q = p - n * ( vb.cell * 1.1f );     // a cell in: the cloth opens no wider than the wound under it
	return CellStays( b, (int)floorf( ( q.x - vb.origin.x ) / vb.cell ), (int)floorf( ( q.y - vb.origin.y ) / vb.cell ),
					  (int)floorf( ( q.z - vb.origin.z ) / vb.cell ), cache );
}

/*
Is the skin gone at every point of the triangle P (N: which way it faces at its corners): at
every cell a point a cell in from it can be in. Over a limb that has come off, say: told at
once, where cutting the triangle down to the size of a cell to find nothing left of it was a
tenth of a second's freeze.

Those points make a sheet a cell under the triangle: the triangle Q of its corners' own, bent
by no more than the way it faces differs from corner to corner (d: SkinStays goes in along
the corners' directions blended and made unit length, which is within d + d*d/5 of the same
blend of them left as it is). So every cell whose middle is within that, and half a cell's
diagonal, of Q is asked: more than the sheet touches, never fewer.
*/
bool AllGone( const Body &b, const V3 *P, const V3 *N ) {
	const gore::VoxelBody &vb = b.vb;
	const float cell = vb.cell, in = cell * 1.1f;
	const float d = std::max( gore::len( N[0] - N[1] ), std::max( gore::len( N[1] - N[2] ), gore::len( N[2] - N[0] ) ) );
	if ( d > 0.7f || gore::dot( N[0], N[0] ) < 0.98f || gore::dot( N[1], N[1] ) < 0.98f || gore::dot( N[2], N[2] ) < 0.98f ) {
		return false;       // (facing every way: asked the long way)
	}
	const V3 Q[3] = { P[0] - N[0] * in, P[1] - N[1] * in, P[2] - N[2] * in };
	const float bend = in * ( d + 0.2f * d * d ) + cell * 0.03f, reach = bend + cell * 0.87f;
	const float o[3] = { vb.origin.x, vb.origin.y, vb.origin.z };
	const float mn[3] = { std::min( Q[0].x, std::min( Q[1].x, Q[2].x ) ), std::min( Q[0].y, std::min( Q[1].y, Q[2].y ) ), std::min( Q[0].z, std::min( Q[1].z, Q[2].z ) ) };
	const float mx[3] = { std::max( Q[0].x, std::max( Q[1].x, Q[2].x ) ), std::max( Q[0].y, std::max( Q[1].y, Q[2].y ) ), std::max( Q[0].z, std::max( Q[1].z, Q[2].z ) ) };
	const int n[3] = { vb.nx, vb.ny, vb.nz };
	int lo[3], hi[3];
	for ( int k = 0; k < 3; k++ ) {
		lo[k] = (int)floorf( ( mn[k] - bend - o[k] ) / cell );
		hi[k] = (int)floorf( ( mx[k] + bend - o[k] ) / cell );
		if ( lo[k] < 0 || hi[k] >= n[k] ) {
			return false;       // (off the grid: asked the long way)
		}
	}
	for ( int z = lo[2]; z <= hi[2]; z++ ) {
		for ( int y = lo[1]; y <= hi[1]; y++ ) {
			for ( int x = lo[0]; x <= hi[0]; x++ ) {
				const V3 c = vb.centre( x, y, z );
				if ( gore::len( c - TriNearest( c, Q[0], Q[1], Q[2] ) ) <= reach && CellStays( b, x, y, z ) ) {
					return false;
				}
			}
		}
	}
	return true;
}

// Where the wounds are, to ask whether there is one in a box (Near): the carved voxels counted
// by blocks of CARVED_BLOCK cells a side. A body with a few bullet holes has a few dozen blocks
// with anything in them, found by going down its rows for the carved ones, so this costs next
// to nothing, where a table of sums over the whole grid (a million cells) cost more than
// everything else a shot did.
const int CARVED_BLOCK = 4;

void CountCarved( Body &b ) {
	const gore::VoxelBody &vb = b.vb;
	b.cbx = ( vb.nx + CARVED_BLOCK - 1 ) / CARVED_BLOCK;
	b.cby = ( vb.ny + CARVED_BLOCK - 1 ) / CARVED_BLOCK;
	b.cbz = ( vb.nz + CARVED_BLOCK - 1 ) / CARVED_BLOCK;
	b.carvedBlocks.assign( (size_t)b.cbx * b.cby * b.cbz, 0 );
	for ( int z = 0; z < vb.nz; z++ ) {
		for ( int y = 0; y < vb.ny; y++ ) {
			const uint8_t *row = &vb.state[vb.id( 0, y, z )], *end = row + vb.nx, *p = row;
			unsigned short *blocks = &b.carvedBlocks[( (size_t)( z / CARVED_BLOCK ) * b.cby + y / CARVED_BLOCK ) * b.cbx];
			while ( p < end && ( p = (const uint8_t *)memchr( p, gore::CARVED, end - p ) ) != nullptr ) {
				blocks[( p - row ) / CARVED_BLOCK]++;
				p++;
			}
		}
	}
}

// is there a wound (or a cut) within r of c: a carved voxel among those the box round c reaches
bool Near( const Body &b, V3 c, float r ) {
	const gore::VoxelBody &vb = b.vb;
	int lo[3], hi[3];
	float cc[3] = { c.x, c.y, c.z }, o[3] = { vb.origin.x, vb.origin.y, vb.origin.z };
	int n[3] = { vb.nx, vb.ny, vb.nz };
	for ( int k = 0; k < 3; k++ ) {
		lo[k] = std::max( 0, (int)floorf( ( cc[k] - r - o[k] ) / vb.cell ) );
		hi[k] = std::min( n[k], (int)floorf( ( cc[k] + r - o[k] ) / vb.cell ) + 1 );
		if ( lo[k] >= hi[k] ) {
			return false;
		}
	}
	const int B = CARVED_BLOCK;
	for ( int bz = lo[2] / B; bz <= ( hi[2] - 1 ) / B; bz++ ) {
		for ( int by = lo[1] / B; by <= ( hi[1] - 1 ) / B; by++ ) {
			for ( int bx = lo[0] / B; bx <= ( hi[0] - 1 ) / B; bx++ ) {
				if ( !b.carvedBlocks[( (size_t)bz * b.cby + by ) * b.cbx + bx] ) {
					continue;
				}
				// the part of this block inside the box: all of it, or its cells looked at
				int x0 = std::max( lo[0], bx * B ), x1 = std::min( hi[0], bx * B + B );
				int y0 = std::max( lo[1], by * B ), y1 = std::min( hi[1], by * B + B );
				int z0 = std::max( lo[2], bz * B ), z1 = std::min( hi[2], bz * B + B );
				if ( x0 == bx * B && y0 == by * B && z0 == bz * B && x1 == std::min( n[0], bx * B + B ) &&
					 y1 == std::min( n[1], by * B + B ) && z1 == std::min( n[2], bz * B + B ) ) {
					return true;
				}
				for ( int z = z0; z < z1; z++ ) {
					for ( int y = y0; y < y1; y++ ) {
						if ( memchr( &vb.state[vb.id( x0, y, z )], gore::CARVED, x1 - x0 ) ) {
							return true;
						}
					}
				}
			}
		}
	}
	return false;
}

// The voxels that changed since the skin was last worked out: which they are, a bit for each
// of a block's 64 (blocks as CountCarved's), and the box round them all; and seen brought up
// to date. false: none did.
struct Changed {
	std::vector<uint64_t> block;
	int lo[3], hi[3];       // cells, hi past the last
};

inline int BlockBit( int x, int y, int z ) {
	return ( x % CARVED_BLOCK ) + CARVED_BLOCK * ( ( y % CARVED_BLOCK ) + CARVED_BLOCK * ( z % CARVED_BLOCK ) );
}

bool FindChanged( Body &b, Changed &ch ) {
	const gore::VoxelBody &vb = b.vb;
	const size_t slice = (size_t)vb.nx * vb.ny;
	ch.block.assign( b.carvedBlocks.size(), 0 );
	for ( int k = 0; k < 3; k++ ) {
		ch.lo[k] = 1 << 30;
		ch.hi[k] = -1;
	}
	for ( int z = 0; z < vb.nz; z++ ) {
		if ( !memcmp( &vb.state[z * slice], &b.seen[z * slice], slice ) ) {
			continue;
		}
		for ( int y = 0; y < vb.ny; y++ ) {
			const uint8_t *now = &vb.state[vb.id( 0, y, z )];
			uint8_t *was = &b.seen[vb.id( 0, y, z )];
			if ( !memcmp( now, was, vb.nx ) ) {
				continue;
			}
			int x0 = 0, x1 = vb.nx - 1;
			while ( now[x0] == was[x0] ) {
				x0++;
			}
			while ( now[x1] == was[x1] ) {
				x1--;
			}
			uint64_t *blocks = &ch.block[( (size_t)( z / CARVED_BLOCK ) * b.cby + y / CARVED_BLOCK ) * b.cbx];
			for ( int x = x0; x <= x1; x++ ) {
				if ( now[x] != was[x] ) {
					was[x] = now[x];
					blocks[x / CARVED_BLOCK] |= (uint64_t)1 << BlockBit( x, y, z );
				}
			}
			ch.lo[0] = std::min( ch.lo[0], x0 );
			ch.hi[0] = std::max( ch.hi[0], x1 + 1 );
			ch.lo[1] = std::min( ch.lo[1], y );
			ch.hi[1] = std::max( ch.hi[1], y + 1 );
			ch.lo[2] = std::min( ch.lo[2], z );
			ch.hi[2] = std::max( ch.hi[2], z + 1 );
		}
	}
	return ch.hi[0] >= 0;
}

// did any voxel within r of the triangle P's box change
bool NearChanged( const Body &b, const Changed &ch, const V3 *P, float r ) {
	const gore::VoxelBody &vb = b.vb;
	int lo[3], hi[3];
	const float o[3] = { vb.origin.x, vb.origin.y, vb.origin.z };
	const float mn[3] = { std::min( P[0].x, std::min( P[1].x, P[2].x ) ), std::min( P[0].y, std::min( P[1].y, P[2].y ) ), std::min( P[0].z, std::min( P[1].z, P[2].z ) ) };
	const float mx[3] = { std::max( P[0].x, std::max( P[1].x, P[2].x ) ), std::max( P[0].y, std::max( P[1].y, P[2].y ) ), std::max( P[0].z, std::max( P[1].z, P[2].z ) ) };
	for ( int k = 0; k < 3; k++ ) {
		lo[k] = std::max( ch.lo[k], (int)floorf( ( mn[k] - r - o[k] ) / vb.cell ) );
		hi[k] = std::min( ch.hi[k], (int)floorf( ( mx[k] + r - o[k] ) / vb.cell ) + 1 );
		if ( lo[k] >= hi[k] ) {
			return false;       // (nowhere near any of it: nearly every triangle)
		}
	}
	const int B = CARVED_BLOCK;
	for ( int bz = lo[2] / B; bz <= ( hi[2] - 1 ) / B; bz++ ) {
		for ( int by = lo[1] / B; by <= ( hi[1] - 1 ) / B; by++ ) {
			for ( int bx = lo[0] / B; bx <= ( hi[0] - 1 ) / B; bx++ ) {
				const uint64_t changed = ch.block[( (size_t)bz * b.cby + by ) * b.cbx + bx];
				if ( !changed ) {
					continue;
				}
				// the cells of this block inside the box
				int x0 = std::max( lo[0], bx * B ), x1 = std::min( hi[0], bx * B + B );
				int y0 = std::max( lo[1], by * B ), y1 = std::min( hi[1], by * B + B );
				int z0 = std::max( lo[2], bz * B ), z1 = std::min( hi[2], bz * B + B );
				const uint64_t row = ( ( (uint64_t)1 << ( x1 - x0 ) ) - 1 ) << ( x0 - bx * B );
				uint64_t box = 0;
				for ( int z = z0; z < z1; z++ ) {
					for ( int y = y0; y < y1; y++ ) {
						box |= row << BlockBit( 0, y, z );
					}
				}
				if ( changed & box ) {
					return true;
				}
			}
		}
	}
	return false;
}

// Cuts a triangle of the skin up round the wounds under it, finer and finer, and keeps the
// parts with body still under them. How it went is kept (tree, with out), and the next time
// any part of it no changed voxel can reach is taken over as it was, with all under it: a new
// hole in a triangle that has ten already is worked out round the new one only.
struct Refiner {
	const Body *b;
	const V3 *X, *N;        // the triangle's corners
	float cell;
	const Changed *ch;      // what changed since oldTree and oldOut were made
	const std::vector<SkinNode> *oldTree;
	const std::vector<float> *oldOut;
	std::vector<SkinNode> *tree;
	std::vector<float> *out;
	int tri;

	// How far outside a part (the box round its corners) a voxel can be and still count for it,
	// or for anything it is cut into. SkinStays looks two cells round a point 1.1 cells in from
	// one on it: 3.2 cells. Near looks round the middle of it, or of a part of it, as far as
	// that part's corners and half a cell: no part's corner is further from its middle than
	// two thirds of its longest side, and none has a longer side than the whole.
	static float Reach( const V3 *P, float cell ) {
		float side = std::max( gore::len( P[1] - P[2] ), std::max( gore::len( P[2] - P[0] ), gore::len( P[0] - P[1] ) ) );
		return std::max( 3.2f * cell, side * 0.67f + 0.6f * cell );
	}

	void Done( int me ) {
		( *tree )[me].size = (int)tree->size() - me;
		( *tree )[me].emitN = (int)( out->size() / 10 ) - ( *tree )[me].emitAt;
	}

	V3 At( const float *w, const V3 *v ) const { return v[0] * w[0] + v[1] * w[1] + v[2] * w[2]; }

	void Emit( float B[3][3] ) {
		out->push_back( (float)tri );
		for ( int k = 0; k < 3; k++ ) {
			for ( int j = 0; j < 3; j++ ) {
				out->push_back( B[k][j] );
			}
		}
	}

	// returns 1 if the whole node stays (only asked of the top), else emits what stays.
	// old: this same part in oldTree, or -1 (it wasn't cut this far before)
	int Run( float B[3][3], int depth, int old ) {
		V3 P[3], Nn[3];
		for ( int k = 0; k < 3; k++ ) {
			P[k] = At( B[k], X );
		}
		V3 c = ( P[0] + P[1] + P[2] ) * ( 1.0f / 3 );
		float rad = std::max( gore::len( P[0] - c ), std::max( gore::len( P[1] - c ), gore::len( P[2] - c ) ) );
		const int me = (int)tree->size(), emitAt = (int)( out->size() / 10 );
		if ( old >= 0 && depth > 0 && !NearChanged( *b, *ch, P, Reach( P, cell ) ) ) {
			// nothing under it changed: as it was, and all it was cut into
			const SkinNode o = ( *oldTree )[old];
			for ( int i = 0; i < o.size; i++ ) {
				SkinNode n = ( *oldTree )[old + i];
				n.emitAt += emitAt - o.emitAt;
				tree->push_back( n );
			}
			out->insert( out->end(), oldOut->begin() + (size_t)o.emitAt * 10, oldOut->begin() + (size_t)( o.emitAt + o.emitN ) * 10 );
			return 0;
		}
		tree->push_back( SkinNode{ 1, emitAt, 0, false } );
		for ( int k = 0; k < 3; k++ ) {
			Nn[k] = gore::norm( At( B[k], N ) );
		}
		V3 nc = gore::norm( Nn[0] + Nn[1] + Nn[2] );
		bool kc = SkinStays( *b, c, nc );
		bool k0 = SkinStays( *b, P[0], Nn[0] ), k1 = SkinStays( *b, P[1], Nn[1] ), k2 = SkinStays( *b, P[2], Nn[2] );
		bool same = k0 == kc && k1 == kc && k2 == kc;
		if ( same && !Near( *b, c, rad + cell * 0.5f ) ) {
			if ( !kc ) {
				return 0;
			}
			if ( depth == 0 ) {
				return 1;
			}
			Emit( B );
			Done( me );
			( *tree )[me].whole = true;
			return 0;
		}
		if ( same && !kc && AllGone( *b, P, Nn ) ) {
			return 0;       // nothing of it stays, however fine it were cut
		}
		float e[3] = { gore::len( P[1] - P[2] ), gore::len( P[2] - P[0] ), gore::len( P[0] - P[1] ) };
		int longest = e[0] > e[1] ? ( e[0] > e[2] ? 0 : 2 ) : ( e[1] > e[2] ? 1 : 2 );
		if ( e[longest] < cell || depth >= 10 ) {
			if ( kc ) {
				Emit( B );
				Done( me );
				( *tree )[me].whole = true;
			}
			return 0;
		}
		// split the longest edge (between the other two corners)
		int i = ( longest + 1 ) % 3, j = ( longest + 2 ) % 3;
		float M[3], C1[3][3], C2[3][3];
		for ( int k = 0; k < 3; k++ ) {
			M[k] = ( B[i][k] + B[j][k] ) * 0.5f;
		}
		memcpy( C1, B, sizeof( C1 ) );
		memcpy( C2, B, sizeof( C2 ) );
		memcpy( C1[j], M, sizeof( M ) );
		memcpy( C2[i], M, sizeof( M ) );
		// (the same two parts it was cut into before, if it was: where it is cut is its shape's)
		const bool had = old >= 0 && ( *oldTree )[old].size > 1;
		const int old1 = had ? old + 1 : -1, old2 = had ? old1 + ( *oldTree )[old1].size : -1;
		const int me1 = (int)tree->size();
		Run( C1, depth + 1, old1 );
		const int me2 = (int)tree->size();
		Run( C2, depth + 1, old2 );
		if ( ( *tree )[me1].whole && ( *tree )[me2].whole ) {
			// both halves stay: one piece again, not two (a blasted body's skin was forty thousand
			// scraps, nearly all of them side by side with nothing cut between them)
			tree->resize( me + 1 );
			out->resize( (size_t)emitAt * 10 );
			if ( depth == 0 ) {
				return 1;
			}
			Emit( B );
			Done( me );
			( *tree )[me].whole = true;
			return 0;
		}
		Done( me );
		return 0;
	}
};

// does any cell within r of the triangle X's box lie in the box of cells lo..hi
bool ReachesBox( const gore::VoxelBody &vb, const V3 *X, float r, const int *lo, const int *hi ) {
	const float o[3] = { vb.origin.x, vb.origin.y, vb.origin.z };
	const float mn[3] = { std::min( X[0].x, std::min( X[1].x, X[2].x ) ), std::min( X[0].y, std::min( X[1].y, X[2].y ) ), std::min( X[0].z, std::min( X[1].z, X[2].z ) ) };
	const float mx[3] = { std::max( X[0].x, std::max( X[1].x, X[2].x ) ), std::max( X[0].y, std::max( X[1].y, X[2].y ) ), std::max( X[0].z, std::max( X[1].z, X[2].z ) ) };
	for ( int k = 0; k < 3; k++ ) {
		if ( (int)floorf( ( mx[k] + r - o[k] ) / vb.cell ) < lo[k] || (int)floorf( ( mn[k] - r - o[k] ) / vb.cell ) > hi[k] ) {
			return false;
		}
	}
	return true;
}

/*
Which of the skin's triangles stay whole (keep), and what is left of the others (sub), by the
voxels under them. A triangle's answer depends only on the voxels close to it, so after the
first time only those near a voxel that changed since are asked again, and of those only the
parts the change can reach (Refiner): a shot is worked out round its own hole, not the whole
body's thousands of triangles cut finer and finer round every wound it has. (That was most of
a frame for every bullet that hit, more the more wounds he had.)
*/
void BuildSkin( Body &b, const Model &m ) {
	const float cell = b.vb.cell;
	Changed ch;
	std::vector<float> out;
	std::vector<SkinNode> tree;
	// a piece shot off: the box round what there is of it (cells). Nearly all the body's skin
	// is nowhere near that, and gone: told by the box, not by asking after every bit of it.
	int pieceLo[3] = { 1 << 30, 1 << 30, 1 << 30 }, pieceHi[3] = { -1, -1, -1 };
	if ( b.piece ) {
		const gore::VoxelBody &vb = b.vb;
		for ( int z = 0; z < vb.nz; z++ ) {
			for ( int y = 0; y < vb.ny; y++ ) {
				const uint8_t *row = &vb.state[vb.id( 0, y, z )];
				int x0 = 0, x1 = vb.nx - 1;
				while ( x0 <= x1 && row[x0] != gore::SOLID && row[x0] != gore::BONE ) {
					x0++;
				}
				if ( x0 > x1 ) {
					continue;
				}
				while ( row[x1] != gore::SOLID && row[x1] != gore::BONE ) {
					x1--;
				}
				pieceLo[0] = std::min( pieceLo[0], x0 );
				pieceHi[0] = std::max( pieceHi[0], x1 );
				pieceLo[1] = std::min( pieceLo[1], y );
				pieceHi[1] = std::max( pieceHi[1], y );
				pieceLo[2] = std::min( pieceLo[2], z );
				pieceHi[2] = std::max( pieceHi[2], z );
			}
		}
	}
	bool all = b.seen.size() != b.vb.state.size() || b.triKeep.size() != m.surfs.size();

	if ( all ) {
		b.seen = b.vb.state;
		b.stays.assign( b.vb.state.size(), 0 );
		b.triKeep.assign( m.surfs.size(), std::vector<unsigned char>() );
		b.triSub.assign( m.surfs.size(), std::vector<std::vector<float>>() );
		b.triTree.assign( m.surfs.size(), std::vector<std::vector<SkinNode>>() );
		for ( size_t s = 0; s < m.surfs.size(); s++ ) {
			b.triKeep[s].assign( m.surfs[s].numTris, 0 );
			b.triSub[s].assign( m.surfs[s].numTris, std::vector<float>() );
			b.triTree[s].assign( m.surfs[s].numTris, std::vector<SkinNode>() );
		}
	} else {
		if ( !FindChanged( b, ch ) && b.keep.size() == m.surfs.size() ) {
			return;     // nothing did: as it was
		}
		// what CellStays said of the cells within its reach (two) of a changed one: to be asked again
		const gore::VoxelBody &vb = b.vb;
		const int x0 = std::max( 0, ch.lo[0] - 2 ), x1 = std::min( vb.nx, ch.hi[0] + 2 );
		for ( int z = std::max( 0, ch.lo[2] - 2 ); z < std::min( vb.nz, ch.hi[2] + 2 ); z++ ) {
			for ( int y = std::max( 0, ch.lo[1] - 2 ); y < std::min( vb.ny, ch.hi[1] + 2 ); y++ ) {
				if ( x1 > x0 ) {
					memset( &b.stays[vb.id( x0, y, z )], 0, x1 - x0 );
				}
			}
		}
	}
	b.keep.assign( m.surfs.size(), std::vector<int>() );
	b.sub.assign( m.surfs.size(), std::vector<float>() );
	for ( size_t s = 0; s < m.surfs.size(); s++ ) {
		const Surf &sf = m.surfs[s];
		Refiner r;
		r.b = &b;
		r.cell = cell;
		r.ch = &ch;
		r.tree = &tree;
		r.out = &out;
		if ( sf.gear ) {        // whole, on whichever part of him has the bone it hangs on
			for ( int t = 0; t < sf.numTris; t++ ) {
				const int bn = sf.mainBone[t];
				if ( bn >= (int)b.lost.size() || !b.lost[bn] ) {
					b.keep[s].push_back( t );
				}
			}
			continue;
		}
		for ( int t = 0; t < sf.numTris; t++ ) {
			std::vector<float> &pieces = b.triSub[s][t];
			std::vector<SkinNode> &cuts = b.triTree[s][t];
			V3 X[3], N[3];
			for ( int k = 0; k < 3; k++ ) {
				X[k] = sf.xyz[sf.tri[t * 3 + k]];
				N[k] = sf.nrm[sf.tri[t * 3 + k]];
			}
			V3 c = ( X[0] + X[1] + X[2] ) * ( 1.0f / 3 );
			float rad = std::max( gore::len( X[0] - c ), std::max( gore::len( X[1] - c ), gore::len( X[2] - c ) ) );
			if ( all || NearChanged( b, ch, X, Refiner::Reach( X, cell ) ) ) {
				out.clear();
				tree.clear();
				if ( !b.piece && !Near( b, c, rad + 3.2f * cell ) ) {
					// nowhere near a wound: it stays, told without asking after the voxels under
					// its corners (SkinStays could only say yes). A piece shot off is asked the
					// long way: its skin goes where there's no voxel at all.
					b.triKeep[s][t] = 1;
				} else if ( b.piece && !ReachesBox( b.vb, X, 3.2f * cell, pieceLo, pieceHi ) ) {
					// a piece, and nothing of it within SkinStays' reach of this: gone
					b.triKeep[s][t] = 0;
				} else {
					float B[3][3] = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
					r.X = X;
					r.N = N;
					r.tri = t;
					r.oldTree = &cuts;
					r.oldOut = &pieces;
					b.triKeep[s][t] = (unsigned char)r.Run( B, 0, all || cuts.empty() ? -1 : 0 );
				}
				pieces.assign( out.begin(), out.end() );
				cuts.assign( tree.begin(), tree.end() );
			}
			if ( b.triKeep[s][t] ) {
				b.keep[s].push_back( t );
			} else {
				b.sub[s].insert( b.sub[s].end(), pieces.begin(), pieces.end() );
			}
		}
	}
}

/*
What the wound walls hang on. Each vertex of them once moved with one bone alone (the voxel's,
the bone of the skin nearest it), where the skin round the hole is blended between two or
three: at a shoulder, a hip, an elbow, the spine, wherever the body bends. So as he moved the
walls slid out from under the skin's cut edge (gaps you could see through), and where the
voxels on one side of a tunnel went with one bone and those on the other side with the next,
the walls between them were pulled out of the body as he bent (an arm raised, a knee up, a
body on its back). Now each takes the blend of the skin vertices nearest it, as the renderer
blends the skin itself, so the walls stay inside the skin they were cut from.

Only skin that hangs on the voxel's own bone, or a bone next to it, counts: in the rest pose
an arm can lie close to the side, and a wound in the side must not go with the arm.
*/
const float SKIN_GRID = 1.0f * INCH;

void BuildSkinGrid( Model &m ) {
	V3 mn { 1e9f, 1e9f, 1e9f }, mx { -1e9f, -1e9f, -1e9f };
	for ( const Surf &sf : m.surfs ) {
		for ( const V3 &p : sf.xyz ) {
			mn = { std::min( mn.x, p.x ), std::min( mn.y, p.y ), std::min( mn.z, p.z ) };
			mx = { std::max( mx.x, p.x ), std::max( mx.y, p.y ), std::max( mx.z, p.z ) };
		}
	}
	if ( mn.x > mx.x ) {
		m.sgx = 0;
		return;
	}
	m.sgOrigin = mn;
	m.sgx = (int)( ( mx.x - mn.x ) / SKIN_GRID ) + 1;
	m.sgy = (int)( ( mx.y - mn.y ) / SKIN_GRID ) + 1;
	m.sgz = (int)( ( mx.z - mn.z ) / SKIN_GRID ) + 1;
	m.skinGrid.assign( (size_t)m.sgx * m.sgy * m.sgz, std::vector<std::pair<int, int>>() );
	for ( size_t s = 0; s < m.surfs.size(); s++ ) {
		const Surf &sf = m.surfs[s];
		if ( (int)sf.wFirst.size() != sf.numVerts + 1 || sf.gear ) {
			continue;       // (no weights: a head; or not him)
		}
		for ( int v = 0; v < sf.numVerts; v++ ) {
			const V3 p = sf.xyz[v];
			int x = (int)( ( p.x - mn.x ) / SKIN_GRID ), y = (int)( ( p.y - mn.y ) / SKIN_GRID ), z = (int)( ( p.z - mn.z ) / SKIN_GRID );
			m.skinGrid[( (size_t)z * m.sgy + y ) * m.sgx + x].push_back( { (int)s, v } );
		}
	}
	m.vertTris.assign( m.surfs.size(), std::vector<std::vector<int>>() );
	for ( size_t s = 0; s < m.surfs.size(); s++ ) {
		m.vertTris[s].resize( m.surfs[s].numVerts );
		for ( int t = 0; t < m.surfs[s].numTris * 3; t++ ) {
			m.vertTris[s][m.surfs[s].tri[t]].push_back( t / 3 );
		}
	}
}

// is bone a the same as b or next to it in the skeleton
static bool BoneNear( const Model &m, int a, int b ) {
	if ( a == b ) {
		return true;
	}
	if ( a < 0 || b < 0 || a >= m.numBones || b >= m.numBones ) {
		return false;
	}
	return m.parents[a] == b || m.parents[b] == a;
}

// how far apart two bones are in the skeleton: 0 the same, 1 parent and child, 2 siblings or
// grandparent, more for anything else (up to 3: "far")
static int BoneDist( const Model &m, int a, int b ) {
	if ( a == b ) {
		return 0;
	}
	if ( a < 0 || b < 0 || a >= m.numBones || b >= m.numBones ) {
		return 3;
	}
	const int pa = m.parents[a], pb = m.parents[b];
	if ( pa == b || pb == a ) {
		return 1;
	}
	// (the two thighs, or the two collarbones, hang from the same bone but sit on either side
	// of the body: a wound wall joining them stretched into a sheet across his legs)
	if ( (int)m.side.size() > std::max( a, b ) && m.side[a] && m.side[b] && m.side[a] != m.side[b] ) {
		return 3;
	}
	if ( ( pa >= 0 && pa == pb ) || ( pa >= 0 && pa < m.numBones && m.parents[pa] == b ) ||
		 ( pb >= 0 && pb < m.numBones && m.parents[pb] == a ) ) {
		return 2;
	}
	return 3;
}

void FleshWeights( Body &b, Model &m ) {
	const gore::Mesh &f = b.flesh;
	b.fleshWt.resize( f.pos.size() );
	const bool blend = !m.head && m.numBones > 1;
	if ( b.wtKept.size() > 60000 && b.wtKept.size() > f.pos.size() * 3 ) {      // (mostly holes long since shot wider)
		b.wtSeen.clear();
		b.wtKept.clear();
		b.wtAt.clear();
		b.wtBone.clear();
	}
	if ( blend && m.skinGrid.empty() ) {
		BuildSkinGrid( m );
	}
	const int K = 6;                // the skin vertices it takes the blend of
	const int MAX_RING = 8;         // looked for no further than this (SKIN_GRID each)
	struct Cand { float d2; int s, v; };
	std::vector<Cand> cand;
	float acc[MAX_BONES];
	std::vector<int> used;
	for ( size_t i = 0; i < f.pos.size(); i++ ) {
		FleshWt &fw = b.fleshWt[i];
		const int own = f.bone[i] < m.numBones ? f.bone[i] : 0;
		memset( &fw, 0, sizeof( fw ) );
		fw.bone[0] = (uint8_t)own;
		fw.w[0] = 1;
		if ( !blend || m.sgx <= 0 ) {
			continue;
		}
		const V3 p = f.pos[i];
		// done before, and nothing about it has changed: a shot moves only the vertexes round its
		// own hole, and working out the rest again was most of a tenth of a second by the thirtieth
		uint32_t bits[3];
		memcpy( bits, &p, sizeof( bits ) );
		const uint64_t key = ( (uint64_t)bits[0] * 0x9E3779B97F4A7C15ull ) ^ ( (uint64_t)bits[1] * 0xC2B2AE3D27D4EB4Full ) ^
							 ( (uint64_t)bits[2] * 0x165667B19E3779F9ull );
		{
			auto was = b.wtSeen.find( key );
			if ( was != b.wtSeen.end() && !memcmp( &b.wtAt[was->second], &p, sizeof( p ) ) && b.wtBone[was->second] == own ) {
				fw = b.wtKept[was->second];
				continue;
			}
		}
		struct Keep {
			Body &b; const FleshWt &fw; uint64_t key; V3 p; int own;
			~Keep() {
				b.wtSeen[key] = (int)b.wtKept.size();
				b.wtKept.push_back( fw );
				b.wtAt.push_back( p );
				b.wtBone.push_back( (uint8_t)own );
			}
		} keepIt { b, fw, key, p, own };
		const int cx = (int)floorf( ( p.x - m.sgOrigin.x ) / SKIN_GRID ), cy = (int)floorf( ( p.y - m.sgOrigin.y ) / SKIN_GRID ),
				  cz = (int)floorf( ( p.z - m.sgOrigin.z ) / SKIN_GRID );
		cand.clear();
		for ( int r = 0; r <= MAX_RING; r++ ) {
			// the shell of cells r from its own
			for ( int z = cz - r; z <= cz + r; z++ ) {
				for ( int y = cy - r; y <= cy + r; y++ ) {
					for ( int x = cx - r; x <= cx + r; x++ ) {
						if ( std::max( abs( x - cx ), std::max( abs( y - cy ), abs( z - cz ) ) ) != r ) {
							continue;
						}
						if ( x < 0 || y < 0 || z < 0 || x >= m.sgx || y >= m.sgy || z >= m.sgz ) {
							continue;
						}
						for ( const auto &sv : m.skinGrid[( (size_t)z * m.sgy + y ) * m.sgx + x] ) {
							const Surf &sf = m.surfs[sv.first];
							// its own bone among those it hangs on, or its main one next to it
							bool ok = false;
							float best = -1;
							int main = -1;
							for ( int k = sf.wFirst[sv.second]; k < sf.wFirst[sv.second + 1]; k++ ) {
								if ( sf.wts[k].bone == own ) {
									ok = true;
								}
								if ( sf.wts[k].w > best ) {
									best = sf.wts[k].w;
									main = sf.wts[k].bone;
								}
							}
							if ( !ok && !BoneNear( m, main, own ) ) {
								continue;
							}
							const V3 d = sf.xyz[sv.second] - p;
							cand.push_back( { gore::dot( d, d ), sv.first, sv.second } );
						}
					}
				}
			}
			// enough, and none further in the rings not yet looked at can be nearer
			if ( (int)cand.size() >= K ) {
				std::partial_sort( cand.begin(), cand.begin() + K, cand.end(), []( const Cand &a, const Cand &c ) { return a.d2 < c.d2; } );
				const float reach = r * SKIN_GRID;
				if ( cand[K - 1].d2 <= reach * reach ) {
					break;
				}
			}
		}
		if ( cand.empty() ) {
			continue;       // nothing near: its own bone, as before
		}
		const int n = std::min( K, (int)cand.size() );
		if ( n < K ) {
			std::sort( cand.begin(), cand.end(), []( const Cand &a, const Cand &c ) { return a.d2 < c.d2; } );
		}
		// the point of the skin it lies under. Its own blend of bones is never quite the skin's
		// there, and by as much as they differ the wall came out through the cloth: so near the
		// skin it is moved by that much (Gore_Draw), all of it to 3 cm in, none from 6
		{
			float bd = 1e9f;
			for ( int c = 0; c < n; c++ ) {
				const Surf &sf = m.surfs[cand[c].s];
				for ( int t : m.vertTris[cand[c].s][cand[c].v] ) {
					const int *tv = &sf.tri[t * 3];
					const V3 A = sf.xyz[tv[0]], B = sf.xyz[tv[1]], C = sf.xyz[tv[2]], q = TriNearest( p, A, B, C );
					const float d = gore::len( q - p );
					if ( d >= bd ) {
						continue;
					}
					const V3 e0 = B - A, e1 = C - A, e2 = q - A;
					const float d00 = gore::dot( e0, e0 ), d01 = gore::dot( e0, e1 ), d11 = gore::dot( e1, e1 ),
								d20 = gore::dot( e2, e0 ), d21 = gore::dot( e2, e1 ), den = d00 * d11 - d01 * d01;
					if ( fabsf( den ) < 1e-14f ) {
						continue;
					}
					bd = d;
					fw.surf = cand[c].s;
					fw.b[1] = ( d11 * d20 - d01 * d21 ) / den;
					fw.b[2] = ( d00 * d21 - d01 * d20 ) / den;
					fw.b[0] = 1 - fw.b[1] - fw.b[2];
					memcpy( fw.v, tv, sizeof( fw.v ) );
					const V3 qu = q * ( 1.0f / METRES );
					memcpy( fw.at, &qu, sizeof( fw.at ) );
				}
			}
			fw.hold = std::max( 0.0f, std::min( 1.0f, ( 0.06f - bd ) / 0.03f ) );
		}
		used.clear();
		const float soft = ( 0.3f * INCH ) * ( 0.3f * INCH );
		for ( int c = 0; c < n; c++ ) {
			const Surf &sf = m.surfs[cand[c].s];
			const float wv = 1.0f / ( cand[c].d2 + soft );
			for ( int k = sf.wFirst[cand[c].v]; k < sf.wFirst[cand[c].v + 1]; k++ ) {
				const int bn = sf.wts[k].bone;
				// (a bone far from its own in the skeleton, an arm's next to the hip it rests
				// against in the base pose: it would drag the flesh across the gap as he moves)
				if ( BoneDist( m, bn, own ) > 2 ) {
					continue;
				}
				if ( std::find( used.begin(), used.end(), bn ) == used.end() ) {
					used.push_back( bn );
					acc[bn] = 0;
				}
				acc[bn] += wv * sf.wts[k].w;
			}
		}
		// the four that count most, made to add up to one
		std::sort( used.begin(), used.end(), [&]( int a, int c ) { return acc[a] > acc[c]; } );
		float sum = 0;
		const int nb = std::min( 4, (int)used.size() );
		for ( int k = 0; k < nb; k++ ) {
			sum += acc[used[k]];
		}
		if ( sum <= 0 ) {
			continue;
		}
		for ( int k = 0; k < 4; k++ ) {
			fw.bone[k] = k < nb ? (uint8_t)used[k] : 0;
			fw.w[k] = k < nb ? acc[used[k]] / sum : 0;
		}
	}
}

/*
The lip. However close the wound walls and the collar come, there is a thin shell between them
and the skin (the voxels are a centimetre; the skin is smooth), and a look into a hole at a slant,
above all near the edge of a limb as it turns away, went in under the skin's cut edge, along
that shell and out through the skin from inside: the uniform's inside, or nothing at all, where
the walls should be. So each piece of the skin's cut edge has a strip of raw flesh hanging from
it straight in, LIP_CELLS deep (past the collar, into the walls): a look under the edge meets it.

An edge of what is left of a triangle is a cut edge when the skin just beyond it (in the
triangle, away from the part it bounds) is gone. Edges are taken a cell at a time.
*/
const float LIP_CELLS = 2.5f;

void BuildLips( Body &b, const Model &m ) {
	b.lips.clear();
	if ( m.head ) {
		return;     // (heads: their own wounds, cg_vrextras.c; their holes are cut the same way though)
	}
	const float cell = b.vb.cell;
	for ( size_t s = 0; s < m.surfs.size() && s < b.keep.size(); s++ ) {
		const Surf &sf = m.surfs[s];
		if ( sf.gear ) {
			continue;
		}
		auto piece = [&]( int t, const float B[3][3] ) {
			V3 X[3], N[3];
			for ( int k = 0; k < 3; k++ ) {
				X[k] = sf.xyz[sf.tri[t * 3 + k]];
				N[k] = sf.nrm[sf.tri[t * 3 + k]];
			}
			V3 face = gore::cross( X[1] - X[0], X[2] - X[0] );
			if ( gore::dot( face, face ) < 1e-14f ) {
				return;
			}
			face = gore::norm( face );
			V3 P[3];
			for ( int k = 0; k < 3; k++ ) {
				P[k] = X[0] * B[k][0] + X[1] * B[k][1] + X[2] * B[k][2];
			}
			for ( int k = 0; k < 3; k++ ) {
				const int k1 = ( k + 1 ) % 3, k2 = ( k + 2 ) % 3;
				const V3 e = P[k1] - P[k];
				const float el = gore::len( e );
				if ( el < 1e-6f ) {
					continue;
				}
				V3 out = gore::norm( gore::cross( e, face ) );
				if ( gore::dot( out, P[k2] - P[k] ) > 0 ) {
					out = out * -1.0f;
				}
				const int n = std::max( 1, std::min( 12, (int)ceilf( el / cell ) ) );
				for ( int j = 0; j < n; j++ ) {
					const float t0 = (float)j / n, t1 = (float)( j + 1 ) / n, tm = ( t0 + t1 ) * 0.5f;
					float bm[3];
					for ( int q = 0; q < 3; q++ ) {
						bm[q] = B[k][q] + ( B[k1][q] - B[k][q] ) * tm;
					}
					const V3 M = X[0] * bm[0] + X[1] * bm[1] + X[2] * bm[2];
					const V3 Nm = gore::norm( N[0] * bm[0] + N[1] * bm[1] + N[2] * bm[2] );
					if ( SkinStays( b, M + out * ( cell * 0.35f ), Nm ) ) {
						continue;
					}
					Body::Lip l;
					l.surf = (int)s;
					l.tri = t;
					for ( int q = 0; q < 3; q++ ) {
						l.b[0][q] = B[k][q] + ( B[k1][q] - B[k][q] ) * t0;
						l.b[1][q] = B[k][q] + ( B[k1][q] - B[k][q] ) * t1;
						l.b[2][q] = B[k2][q];
					}
					b.lips.push_back( l );
				}
			}
		};
		// what is left of the triangles cut round the wounds
		const std::vector<float> &sub = b.sub[s];
		for ( size_t i = 0; i + VRG_SUB_FLOATS <= sub.size(); i += VRG_SUB_FLOATS ) {
			float B[3][3];
			memcpy( B, &sub[i + 1], sizeof( B ) );
			piece( (int)sub[i], B );
		}
		// and those kept whole beside them
		static const float I[3][3] = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
		if ( (int)b.keep[s].size() == sf.numTris && !b.piece ) {
			continue;       // (untouched)
		}
		for ( int t : b.keep[s] ) {
			V3 X0 = sf.xyz[sf.tri[t * 3]], X1 = sf.xyz[sf.tri[t * 3 + 1]], X2 = sf.xyz[sf.tri[t * 3 + 2]];
			V3 c = ( X0 + X1 + X2 ) * ( 1.0f / 3 );
			float rad = std::max( gore::len( X0 - c ), std::max( gore::len( X1 - c ), gore::len( X2 - c ) ) );
			if ( !b.piece && !Near( b, c, rad + 3.2f * cell ) ) {
				continue;
			}
			piece( t, I );
		}
	}
}

int BoneCell( const gore::VoxelBody &vb, V3 p ) {
	const int x = (int)floorf( ( p.x - vb.origin.x ) / vb.cell ), y = (int)floorf( ( p.y - vb.origin.y ) / vb.cell ), z = (int)floorf( ( p.z - vb.origin.z ) / vb.cell );
	return x >= 0 && y >= 0 && z >= 0 && x < vb.nx && y < vb.ny && z < vb.nz ? vb.id( x, y, z ) : -1;
}

void BonesShown( Body &b, const Model &m );
void BuildViews( Body &b, const Model &m );
void BuildSoak( Body &b, const Model &m );

void Rebuild( Body &b ) {
	Model *m = GetModel( b.model );
	if ( !m ) {
		return;
	}
	CountCarved( b );
	BuildSkin( b, *m );
	b.flesh = b.vb.remesh( true );
	FleshWeights( b, *m );
	BuildLips( b, *m );
	BonesShown( b, *m );
	BuildViews( b, *m );
	BuildSoak( b, *m );
	b.dirty = false;
	b.rebuilds++;
}


// A bullet's way through the skeleton, cut out of its triangles exactly (the voxels are a centimetre:
// a hole of theirs in a skull is a missing tooth of a jigsaw): what lies in an eight sided tube
// round the way it went, its sides a little uneven as bone chips. The tube's own wall is put in from
// where it goes into a bone to where it comes out, raw marrow, so the bone is thick and not a shell.
struct BoreCut {
	static const int SIDES = 8;
	const Body::Bore &h;
	V3 n[SIDES];
	float r[SIDES];
	struct Rim { Model::BoneVert a, b; float t, facing; };
	std::vector<Rim> rims;
	explicit BoreCut( const Body::Bore &hole ) : h( hole ) {
		const V3 up = fabsf( h.d.z ) < 0.8f ? V3 { 0, 0, 1 } : V3 { 1, 0, 0 }, u = gore::norm( gore::cross( up, h.d ) ), v = gore::cross( h.d, u );
		unsigned rnd = h.seed * 747796405u + 1;
		for ( int k = 0; k < SIDES; k++ ) {
			const float a = ( k + 0.5f ) * 6.2831853f / SIDES;
			rnd = rnd * 1664525u + 1013904223u;
			n[k] = u * cosf( a ) + v * sinf( a );
			r[k] = 0.85f + 0.35f * ( ( rnd >> 8 ) / 16777216.0f );
		}
	}
	float Along( V3 p ) const { return gore::dot( p - h.a, h.d ); }
	float Wide( V3 p ) const { return h.r0 + ( h.r1 - h.r0 ) * std::max( 0.0f, std::min( 1.0f, Along( p ) / std::max( h.len, 0.01f ) ) ); }
	// how far outside side k p is (the last two: before its start, past its end)
	float Out( int k, V3 p ) const {
		return k < SIDES ? gore::dot( p - h.a, n[k] ) - r[k] * Wide( p ) : k == SIDES ? -Along( p ) - 0.02f : Along( p ) - h.len;
	}
	static Model::BoneVert Mix( const Model::BoneVert &a, const Model::BoneVert &b, float f ) {
		Model::BoneVert o = f < 0.5f ? a : b;       // (which bones it hangs on: the nearer's)
		o.p = a.p + ( b.p - a.p ) * f;
		o.n = gore::norm( a.n + ( b.n - a.n ) * f );
		for ( int k = 0; k < 3; k++ ) {
			o.rgb[k] = a.rgb[k] + ( b.rgb[k] - a.rgb[k] ) * f;
		}
		return o;
	}
	typedef std::vector<Model::BoneVert> Poly;
	// q less the tube, in triangles added to out; false: none of it was in it
	bool Cut( const Model::BoneVert *q, Poly &out ) {
		Poly in( q, q + 3 ), next, off;
		std::vector<Poly> parts;
		for ( int k = 0; k < SIDES + 2; k++ ) {
			next.clear();
			off.clear();
			for ( size_t i = 0; i < in.size(); i++ ) {
				const Model::BoneVert &a = in[i], &b = in[( i + 1 ) % in.size()];
				const float da = Out( k, a.p ), db = Out( k, b.p );
				( da > 0 ? off : next ).push_back( a );
				if ( ( da > 0 ) != ( db > 0 ) ) {
					const Model::BoneVert m = Mix( a, b, da / ( da - db ) );
					off.push_back( m );
					next.push_back( m );
				}
			}
			if ( next.size() < 3 ) {
				return false;
			}
			if ( off.size() >= 3 ) {
				parts.push_back( off );
			}
			in.swap( next );
		}
		for ( const Poly &p : parts ) {
			for ( size_t i = 1; i + 1 < p.size(); i++ ) {
				out.insert( out.end(), { p[0], p[i], p[i + 1] } );
			}
		}
		const V3 flat = gore::cross( q[1].p - q[0].p, q[2].p - q[0].p );
		for ( size_t i = 0; i < in.size(); i++ ) {
			const Model::BoneVert &a = in[i], &b = in[( i + 1 ) % in.size()];
			for ( int k = 0; k < SIDES; k++ ) {
				if ( fabsf( Out( k, a.p ) ) < 2e-5f && fabsf( Out( k, b.p ) ) < 2e-5f && gore::len( a.p - b.p ) > 1e-5f ) {
					rims.push_back( { a, b, Along( ( a.p + b.p ) * 0.5f ), gore::dot( gore::norm( flat ), h.d ) } );
					break;
				}
			}
		}
		return true;
	}
	void Walls( Poly &out ) const {
		for ( const Rim &in : rims ) {
			if ( in.facing > -0.1f ) {
				continue;       // (where it comes out, or along its side)
			}
			float to = 0.05f;
			for ( const Rim &o : rims ) {
				if ( o.facing > 0.1f && o.t > in.t + 0.001f && o.t - in.t < to ) {
					to = o.t - in.t;
				}
			}
			if ( to >= 0.05f ) {
				to = 0.004f;
			}
			Model::BoneVert q[4] = { in.a, in.b, in.b, in.a };
			q[2].p = q[2].p + h.d * to;
			q[3].p = q[3].p + h.d * to;
			for ( int k = 0; k < 4; k++ ) {
				const V3 c = h.a + h.d * Along( q[k].p );
				static const float marrow[2][3] = { { 0.50f, 0.20f, 0.15f }, { 0.26f, 0.03f, 0.025f } };
				q[k].n = gore::norm( c - q[k].p );
				memcpy( q[k].rgb, marrow[k >= 2], sizeof( q[k].rgb ) );
			}
			out.insert( out.end(), { q[0], q[1], q[2], q[0], q[2], q[3] } );
		}
	}
};

// The skeleton in him: a round goes through it (BoreCut), a blast doesn't mark it, and a limb that
// comes off takes its bones along (Gore_Sever, boneGone). What is more than six cells from any wound
// can't be seen from outside, and isn't sent to be drawn.
void BonesShown( Body &b, const Model &m ) {
	const gore::VoxelBody &vb = b.vb;
	const int R = 6;
	b.boneV.clear();
	b.boneT.clear();
	b.boneX.clear();
	if ( m.boneT.empty() ) {
		return;
	}
	std::vector<uint8_t> open( vb.state.size() ), next( vb.state.size() );
	for ( size_t i = 0; i < open.size(); i++ ) {
		open[i] = vb.state[i] == gore::CARVED;
	}
	const int stride[3] = { 1, vb.nx, vb.nx * vb.ny }, dim[3] = { vb.nx, vb.ny, vb.nz };
	for ( int k = 0; k < 3; k++ ) {     // grown by R, an axis at a time
		const int u = ( k + 1 ) % 3, w = ( k + 2 ) % 3;
		for ( int q = 0; q < dim[w]; q++ ) {
			for ( int r = 0; r < dim[u]; r++ ) {
				const size_t row = (size_t)q * stride[w] + (size_t)r * stride[u];
				int since = R + 1;
				for ( int x = 0; x < dim[k]; x++ ) {
					since = open[row + (size_t)x * stride[k]] ? 0 : since + 1;
					next[row + (size_t)x * stride[k]] = since <= R;
				}
				since = R + 1;
				for ( int x = dim[k] - 1; x >= 0; x-- ) {
					since = open[row + (size_t)x * stride[k]] ? 0 : since + 1;
					next[row + (size_t)x * stride[k]] |= since <= R;
				}
			}
		}
		open.swap( next );
	}
	std::vector<int> now( m.boneV.size(), -1 );
	std::vector<BoreCut> cuts( b.bores.begin(), b.bores.end() );
	// (a skull is all of it or nothing: with its crown left out the brain stood bare)
	bool skull = false;
	for ( size_t t = 0; t + 2 < m.boneT.size() && !skull; t += 3 ) {
		const Model::BoneVert &v = m.boneV[m.boneT[t]];
		const int i = v.bone[0] == m.headBone ? BoneCell( vb, v.p ) : -1;
		skull = i >= 0 && open[i];
	}
	for ( size_t t = 0; t + 2 < m.boneT.size(); t += 3 ) {
		const int *q = &m.boneT[t];
		if ( t / 3 < b.boneGone.size() && b.boneGone[t / 3] ) {
			continue;
		}
		const V3 mid = ( m.boneV[q[0]].p + m.boneV[q[1]].p + m.boneV[q[2]].p ) * ( 1.0f / 3 );
		const int i = BoneCell( vb, mid );
		if ( i < 0 || !( open[i] || ( skull && m.boneV[q[0]].bone[0] == m.headBone && !m.boneV[q[0]].organ ) ) ) {
			continue;
		}
		// an organ and a bone alike have the holes shot in them (a blast lays them bare, no more: Gore_Blast)
		if ( !cuts.empty() ) {
			Model::BoneVert c[3] = { m.boneV[q[0]], m.boneV[q[1]], m.boneV[q[2]] };
			const float rad = std::max( gore::len( c[0].p - mid ), std::max( gore::len( c[1].p - mid ), gore::len( c[2].p - mid ) ) );
			BoreCut::Poly left( c, c + 3 ), next;
			bool any = false;
			for ( BoreCut &h : cuts ) {
				const float t = h.Along( mid );
				if ( t < -rad - 0.03f || t > h.h.len + rad || gore::len( mid - ( h.h.a + h.h.d * t ) ) > rad + 1.4f * std::max( h.h.r0, h.h.r1 ) ) {
					continue;
				}
				next.clear();
				bool hit = false;
				for ( size_t i = 0; i + 2 < left.size(); i += 3 ) {
					if ( h.Cut( &left[i], next ) ) {
						hit = true;
					} else {
						next.insert( next.end(), left.begin() + i, left.begin() + i + 3 );
					}
				}
				if ( hit ) {
					any = true;
					left.swap( next );
				}
			}
			if ( any ) {
				for ( const Model::BoneVert &v : left ) {
					b.boneT.push_back( (int)b.boneV.size() );
					b.boneV.push_back( (int)( m.boneV.size() + b.boneX.size() ) );
					b.boneX.push_back( v );
				}
				continue;
			}
		}
		for ( int k = 0; k < 3; k++ ) {
			if ( now[q[k]] < 0 ) {
				now[q[k]] = (int)b.boneV.size();
				b.boneV.push_back( q[k] );
			}
			b.boneT.push_back( now[q[k]] );
		}
	}
	BoreCut::Poly walls;
	for ( const BoreCut &h : cuts ) {
		h.Walls( walls );
	}
	for ( const Model::BoneVert &v : walls ) {
		b.boneT.push_back( (int)b.boneV.size() );
		b.boneV.push_back( (int)( m.boneV.size() + b.boneX.size() ) );
		b.boneX.push_back( v );
	}
}

// --------------------------------------------------------------------------- how much is drawn
// A blasted body is a hundred thousand triangles, and the renderer lights and sends every one of
// them each frame: three of them lying about held the game at a few frames a second for as long as
// they were in sight. Further off a coarser copy does: the vertexes in one small cube of him are
// drawn as one of them. And what is drawn close up shares its corners.

float ViewCell( int detail ) {
	static const float size[GORE_DETAILS] = { 0, 0.022f, 0.045f };      // metres
	return size[detail];
}

void BuildViews( Body &b, const Model &m ) {
	const gore::Mesh &f = b.flesh;
	auto Key = []( V3 p, float c, int with ) {
		return ( (uint64_t)( (int)floorf( p.x / c ) & 0xffff ) << 40 ) | ( (uint64_t)( (int)floorf( p.y / c ) & 0xffff ) << 24 ) |
			   ( (uint64_t)( (int)floorf( p.z / c ) & 0xffff ) << 8 ) | (uint64_t)( with & 0xff );
	};
	for ( int d = 0; d < GORE_DETAILS; d++ ) {
		Body::View &v = b.view[d];
		const float c = ViewCell( d );
		std::unordered_map<uint64_t, int> at;
		std::vector<int> to;
		v.fv.clear(); v.fi.clear(); v.bv.clear(); v.bt.clear();
		// the walls
		to.assign( f.pos.size(), -1 );
		for ( size_t i = 0; i < f.pos.size(); i++ ) {
			// (the collar round a wound lies under skin that is still there: only a look in at a slant
			// meets it, so it is coarse even close up)
			const float cc = c <= 0 && !f.wound[i] ? 0.022f : c;
			if ( cc <= 0 ) {
				to[i] = (int)v.fv.size();
				v.fv.push_back( (int)i );
				continue;
			}
			auto in = at.emplace( Key( f.pos[i], cc, f.bone[i] ), (int)v.fv.size() );
			if ( in.second ) {
				v.fv.push_back( (int)i );
			}
			to[i] = in.first->second;
		}
		for ( size_t t = 0; t + 2 < f.idx.size(); t += 3 ) {
			const int i0 = f.idx[t], i1 = f.idx[t + 1], i2 = f.idx[t + 2];
			const int q0 = to[i0], q1 = to[i1], q2 = to[i2];
			// not a triangle joining parts far apart in the skeleton (an arm and the hip it touched
			// in the base pose): posed, it stretched into a strip across the gap
			if ( q0 == q1 || q1 == q2 || q0 == q2 || BoneDist( m, f.bone[i0], f.bone[i1] ) > 2 ||
				 BoneDist( m, f.bone[i1], f.bone[i2] ) > 2 || BoneDist( m, f.bone[i0], f.bone[i2] ) > 2 ) {
				continue;
			}
			v.fi.insert( v.fi.end(), { q0, q1, q2 } );
		}
		// the bones and the organs
		at.clear();
		to.assign( b.boneV.size(), -1 );
		for ( size_t i = 0; i < b.boneV.size(); i++ ) {
			const Model::BoneVert &bv = b.BoneAt( m, b.boneV[i] );
			if ( c <= 0 || ( d == 1 && b.boneV[i] >= (int)m.boneV.size() ) ) {     // (a hole's edges as they are)
				to[i] = (int)i;
				v.bv.push_back( b.boneV[i] );
				continue;
			}
			auto in = at.emplace( Key( bv.p, c * 0.5f, bv.bone[0] + bv.organ * 37 ), (int)v.bv.size() );
			if ( in.second ) {
				v.bv.push_back( b.boneV[i] );
			}
			to[i] = in.first->second;
		}
		for ( size_t t = 0; t + 2 < b.boneT.size(); t += 3 ) {
			const int q0 = to[b.boneT[t]], q1 = to[b.boneT[t + 1]], q2 = to[b.boneT[t + 2]];
			if ( q0 != q1 && q1 != q2 && q0 != q2 ) {
				v.bt.insert( v.bt.end(), { q0, q1, q2 } );
			}
		}
	}
	// the cut skin's pieces, corners shared
	b.subV.assign( b.sub.size(), std::vector<float>() );
	b.subI.assign( b.sub.size(), std::vector<int>() );
	for ( size_t s = 0; s < b.sub.size(); s++ ) {
		const std::vector<float> &sub = b.sub[s];
		std::vector<float> &sv = b.subV[s];
		std::unordered_map<uint64_t, int> at;
		int tri = -1;
		for ( size_t i = 0; i + VRG_SUB_FLOATS <= sub.size(); i += VRG_SUB_FLOATS ) {
			if ( (int)sub[i] != tri ) {
				tri = (int)sub[i];
				at.clear();
			}
			for ( int k = 0; k < 3; k++ ) {
				const float *w = &sub[i + 1 + k * 3];
				const uint64_t key = ( (uint64_t)(uint32_t)lrintf( w[0] * 65536 ) << 32 ) | (uint32_t)lrintf( w[1] * 65536 );
				auto in = at.emplace( key, (int)( sv.size() / VRG_SUBVERT_FLOATS ) );
				if ( in.second ) {
					sv.insert( sv.end(), { sub[i], w[0], w[1], w[2] } );
				}
				b.subI[s].push_back( in.first->second );
			}
		}
	}
}

// --------------------------------------------------------------------------- the soaked cloth
// Blood soaks into the cloth round a wound: the skin within a few centimetres of its cut edge,
// further below it than above, ragged, spreading for some seconds. Drawn over the skin as a colour
// to multiply it by, so the cloth's own pattern shows through.

const float SOAK_REACH = 0.055f;        // metres
const int   SOAK_MS = 9000;

static float Ragged( V3 p, unsigned seed );

void BuildSoak( Body &b, const Model &m ) {
	b.soakV.clear();
	b.soakI.clear();
	b.soakUntil = 0;
	if ( m.head || b.lips.empty() || b.keep.size() != m.surfs.size() ) {
		return;
	}
	const float reach = SOAK_REACH * 1.35f, grid = reach;
	struct Edge { V3 p; int born; };
	std::unordered_map<uint64_t, std::vector<Edge>> near;
	auto Cell = []( V3 p, float g, int dx, int dy, int dz ) {
		return ( (uint64_t)( ( (int)floorf( p.x / g ) + dx ) & 0x1fffff ) << 42 ) | ( (uint64_t)( ( (int)floorf( p.y / g ) + dy ) & 0x1fffff ) << 21 ) |
			   (uint64_t)( ( (int)floorf( p.z / g ) + dz ) & 0x1fffff );
	};
	// the cut edges, one point to each centimetre and a half, and when each was cut
	const int now = goreNow;
	std::unordered_map<uint64_t, int> born;
	for ( const Body::Lip &l : b.lips ) {
		const Surf &sf = m.surfs[l.surf];
		V3 p { 0, 0, 0 };
		for ( int k = 0; k < 3; k++ ) {
			p = p + sf.xyz[sf.tri[l.tri * 3 + k]] * ( ( l.b[0][k] + l.b[1][k] ) * 0.5f );
		}
		const uint64_t key = Cell( p, 0.015f, 0, 0, 0 );
		if ( born.count( key ) ) {
			continue;
		}
		// (an edge a wider hole has moved a little is as old as it was)
		int when = now;
		for ( int z = -1; z <= 1; z++ ) {
			for ( int y = -1; y <= 1; y++ ) {
				for ( int x = -1; x <= 1; x++ ) {
					auto was = b.edgeBorn.find( Cell( p, 0.015f, x, y, z ) );
					if ( was != b.edgeBorn.end() ) {
						when = std::min( when, was->second );
					}
				}
			}
		}
		born[key] = when;
		b.soakUntil = std::max( b.soakUntil, when + SOAK_MS );
		near[Cell( p, grid, 0, 0, 0 )].push_back( { p, when } );
	}
	// (a man torn open all over: only the cloth right by the wounds, or no cloth of his is left to see)
	const float spread = 1.0f - 0.55f * std::max( 0.0f, std::min( 1.0f, ( (int)born.size() - 60 ) / 200.0f ) );
	b.edgeBorn.swap( born );
	auto Dist = [&]( V3 p, int &when ) {
		float best = 1e9f;
		when = now;
		for ( int z = -1; z <= 1; z++ ) {
			for ( int y = -1; y <= 1; y++ ) {
				for ( int x = -1; x <= 1; x++ ) {
					auto c = near.find( Cell( p, grid, x, y, z ) );
					if ( c == near.end() ) {
						continue;
					}
					for ( const Edge &e : c->second ) {
						V3 d = p - e.p;
						d.z *= d.z < 0 ? 0.62f : 1.25f;
						const float l = gore::dot( d, d );
						if ( l < best ) {
							best = l;
							when = e.born;
						}
					}
				}
			}
		}
		return best < 1e8f ? sqrtf( best ) / spread : 1e9f;
	};
	for ( size_t s = 0; s < m.surfs.size(); s++ ) {
		const Surf &sf = m.surfs[s];
		if ( sf.gear || ( (int)b.keep[s].size() == sf.numTris && !b.piece ) ) {
			continue;
		}
		std::unordered_map<uint64_t, int> at;
		int atTri = -1;
		std::function<void( int, const float ( * )[3], int )> cut = [&]( int t, const float ( *B )[3], int deep ) {
			V3 P[3], X[3];
			for ( int k = 0; k < 3; k++ ) {
				X[k] = sf.xyz[sf.tri[t * 3 + k]];
			}
			for ( int k = 0; k < 3; k++ ) {
				P[k] = X[0] * B[k][0] + X[1] * B[k][1] + X[2] * B[k][2];
			}
			const float e[3] = { gore::len( P[1] - P[2] ), gore::len( P[2] - P[0] ), gore::len( P[0] - P[1] ) };
			const int l = e[0] > e[1] ? ( e[0] > e[2] ? 0 : 2 ) : ( e[1] > e[2] ? 1 : 2 );
			int when;
			if ( e[l] > 0.035f && deep < 9 ) {
				// (a big piece can have the edge in reach of a corner and not of its middle: cut first)
				if ( e[l] < reach * 0.6f && Dist( ( P[0] + P[1] + P[2] ) * ( 1.0f / 3 ), when ) > reach + e[l] * 1.25f / spread ) {
					return;
				}
				const int i = ( l + 1 ) % 3, j = ( l + 2 ) % 3;
				float C1[3][3], C2[3][3];
				memcpy( C1, B, sizeof( C1 ) );
				memcpy( C2, B, sizeof( C2 ) );
				for ( int k = 0; k < 3; k++ ) {
					C1[j][k] = C2[i][k] = ( B[i][k] + B[j][k] ) * 0.5f;
				}
				cut( t, C1, deep + 1 );
				cut( t, C2, deep + 1 );
				return;
			}
			float d[3];
			int w[3];
			for ( int k = 0; k < 3; k++ ) {
				d[k] = Dist( P[k], w[k] ) + ( Ragged( P[k] * ( 1.0f / 0.028f ), 11 ) - 0.5f ) * 0.05f;
			}
			if ( d[0] >= SOAK_REACH && d[1] >= SOAK_REACH && d[2] >= SOAK_REACH ) {
				return;
			}
			if ( atTri != t ) {
				atTri = t;
				at.clear();
			}
			for ( int k = 0; k < 3; k++ ) {
				const uint64_t key = ( (uint64_t)(uint32_t)lrintf( B[k][0] * 65536 ) << 32 ) | (uint32_t)lrintf( B[k][1] * 65536 );
				auto in = at.emplace( key, (int)b.soakV.size() );
				if ( in.second ) {
					b.soakV.push_back( { (int)s, t, { B[k][0], B[k][1], B[k][2] }, d[k], w[k] } );
				}
				b.soakI.push_back( in.first->second );
			}
		};
		static const float I[3][3] = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
		for ( int t : b.keep[s] ) {
			const V3 X0 = sf.xyz[sf.tri[t * 3]], X1 = sf.xyz[sf.tri[t * 3 + 1]], X2 = sf.xyz[sf.tri[t * 3 + 2]];
			const V3 c = ( X0 + X1 + X2 ) * ( 1.0f / 3 );
			const float rad = std::max( gore::len( X0 - c ), std::max( gore::len( X1 - c ), gore::len( X2 - c ) ) );
			if ( Near( b, c, rad + reach * 1.7f ) ) {
				cut( t, I, 0 );
			}
		}
		const std::vector<float> &sub = b.sub[s];
		for ( size_t i = 0; i + VRG_SUB_FLOATS <= sub.size(); i += VRG_SUB_FLOATS ) {
			float B[3][3];
			memcpy( B, &sub[i + 1], sizeof( B ) );
			cut( (int)sub[i], B, 0 );
		}
	}
}

// what the cloth is multiplied by at each point of the soak, by how far the blood has got
void SoakColours( Body &b ) {
	const int now = goreNow;
	const float wet[3] = { GORE_BLOOD_R * 1.5f, GORE_BLOOD_G * 3.0f, GORE_BLOOD_B * 3.0f };
	for ( size_t i = 0; i < b.soakV.size(); i++ ) {
		const Body::Soak &k = b.soakV[i];
		const float age = std::max( 0, now - k.born ) / (float)SOAK_MS;
		const float far = SOAK_REACH * ( age >= 1 ? 1.0f : 0.25f + 0.75f * ( 1 - ( 1 - age ) * ( 1 - age ) ) );
		float a = std::max( 0.0f, std::min( 1.0f, ( far - k.dist ) / ( SOAK_REACH * 0.45f ) ) );
		a = a * a * ( 3 - 2 * a ) * 0.92f;
		for ( int c = 0; c < 3; c++ ) {
			b.srgba[i * 4 + c] = (unsigned char)( 255.0f * ( 1 + ( wet[c] - 1 ) * a ) );
		}
		b.srgba[i * 4 + 3] = 255;
	}
	b.soakNext = now < b.soakUntil ? now + 100 : 0;
}

// --------------------------------------------------------------------------- the other thread
// Working out a wound (Rebuild) and making a new model take from a few to a few hundred
// milliseconds: a frame that waits for that is a stutter. They run here instead, one after another;
// the body is drawn as it was until its new wounds are ready, a frame or few later.

struct Job {
	std::function<void()> run;
	std::atomic<bool> done { false };
};

class Worker {
	std::thread th;
	std::mutex mx;
	std::condition_variable wake, finished;
	std::deque<std::shared_ptr<Job>> q;
	bool quit = false;
	void Loop() {
		std::unique_lock<std::mutex> l( mx );
		for ( ;; ) {
			wake.wait( l, [&] { return quit || !q.empty(); } );
			if ( quit ) {
				return;
			}
			std::shared_ptr<Job> j = q.front();
			q.pop_front();
			l.unlock();
			j->run();
			j->run = nullptr;
			l.lock();
			j->done = true;
			finished.notify_all();
		}
	}
public:
	~Worker() { Stop(); }
	void Add( const std::shared_ptr<Job> &j ) {
		std::lock_guard<std::mutex> l( mx );
		if ( !th.joinable() ) {
			quit = false;
			th = std::thread( [this] { Loop(); } );
		}
		q.push_back( j );
		wake.notify_one();
	}
	void Wait( const std::shared_ptr<Job> &j ) {
		std::unique_lock<std::mutex> l( mx );
		finished.wait( l, [&] { return j->done.load(); } );
	}
	void Stop() {       // (what it is doing now is finished, what waits is dropped)
		{
			std::lock_guard<std::mutex> l( mx );
			quit = true;
			q.clear();
			wake.notify_one();
		}
		if ( th.joinable() ) {
			th.join();
		}
	}
};

Worker rebuilder, loader;
bool async = false;

struct Loading { std::shared_ptr<Job> job; std::shared_ptr<std::unique_ptr<Model>> made; };
std::vector<Loading> loading;

// the body's wounds, from the other thread if they are ready, and off to it if there are new ones
void RebuildSoon( Body &b, Model *m ) {
	if ( b.job && b.job->done ) {
		b.job.reset();
		Body &s = *b.shadow;
		b.keep.swap( s.keep );
		b.sub.swap( s.sub );
		std::swap( b.flesh, s.flesh );
		b.fleshWt.swap( s.fleshWt );
		b.lips.swap( s.lips );
		b.boneV.swap( s.boneV );
		b.boneT.swap( s.boneT );
		b.boneX.swap( s.boneX );
		b.subV.swap( s.subV );
		b.subI.swap( s.subI );
		for ( int i = 0; i < GORE_DETAILS; i++ ) {
			std::swap( b.view[i], s.view[i] );
		}
		b.soakV.swap( s.soakV );
		b.soakI.swap( s.soakI );
		b.soakUntil = s.soakUntil;
		b.rebuilds++;
		b.drawValid = false;
		b.fidx.clear();
	}
	if ( !b.dirty || b.job ) {
		return;
	}
	if ( !b.shadow ) {
		b.shadow = std::make_shared<Body>();
		b.shadow->model = b.model;
		b.shadow->piece = b.piece;
		b.shadow->vb = b.vb;
	} else {
		b.shadow->vb.state = b.vb.state;
	}
	b.shadow->lost = b.lost;
	b.shadow->boneGone = b.boneGone;
	b.shadow->bores = b.bores;
	b.dirty = false;
	b.job = std::make_shared<Job>();
	std::shared_ptr<Body> s = b.shadow;
	b.job->run = [s, m] {
		CountCarved( *s );
		s->keep.clear();        // (all of it handed over last time)
		BuildSkin( *s, *m );
		s->flesh = s->vb.remesh( true );
		FleshWeights( *s, *m );
		BuildLips( *s, *m );
		BonesShown( *s, *m );
		BuildViews( *s, *m );
		BuildSoak( *s, *m );
	};
	rebuilder.Add( b.job );
}

// --------------------------------------------------------------------------- the skeleton
// The bones inside a body: models/vr_gore/skeleton.obj (made by misc/vr/gore_skeleton from a low
// poly skeleton), bone by bone, each group of them fitted between two joints of the player's
// skeleton (#seg from|to). A model takes each group between the same two joints of its own
// skeleton (turned and scaled to them); the skull goes into a head model's own shape. The voxels
// of flesh a bone's shape takes in become BONE (they keep the bone they move with). With no
// skeleton (or a model without those joints) the old bone rods and skull shell are used.

struct SkelPiece {
	std::string from, to;
	bool shell = false;             // the skull: only its surface is bone (the brains stay inside)
	int organ = 0;                  // 1 up: an organ, not a bone (skelPieces has them last)
	std::vector<V3> c;              // an organ's vertices' colours
	std::vector<V3> v;              // inches, the player's rest pose (the head's: its own)
	std::vector<int> tri;
};
std::vector<SkelPiece> skelPieces;
std::vector<std::pair<std::string, V3>> skelJoints;

const V3 *SkelJoint( const std::string &name ) {
	for ( auto &j : skelJoints ) {
		if ( j.first == name ) {
			return &j.second;
		}
	}
	return nullptr;
}

int BoneByName( const char *names, int numBones, const std::string &name ) {
	for ( int i = 0; i < numBones; i++ ) {
		if ( !strncmp( names + i * 32, name.c_str(), 32 ) ) {
			return i;
		}
	}
	return -1;
}

// the rotation that takes the direction a to b (p' = R p, R by rows)
void RotBetween( V3 a, V3 b, float R[9] ) {
	a = gore::norm( a );
	b = gore::norm( b );
	V3 v = gore::cross( a, b );
	float c = gore::dot( a, b );
	float K[9] = { 0, -v.z, v.y, v.z, 0, -v.x, -v.y, v.x, 0 }, KK[9];
	for ( int r = 0; r < 3; r++ ) {
		for ( int k = 0; k < 3; k++ ) {
			KK[r * 3 + k] = K[r * 3] * K[k] + K[r * 3 + 1] * K[3 + k] + K[r * 3 + 2] * K[6 + k];
		}
	}
	float f = c > -0.999f ? 1.0f / ( 1.0f + c ) : 0.0f;
	for ( int i = 0; i < 9; i++ ) {
		R[i] = ( i % 4 == 0 ? 1.0f : 0.0f ) + K[i] + KK[i] * f;
	}
}

V3 RotApply( const float R[9], V3 p ) {
	return { R[0] * p.x + R[1] * p.y + R[2] * p.z, R[3] * p.x + R[4] * p.y + R[5] * p.z, R[6] * p.x + R[7] * p.y + R[8] * p.z };
}

// a bone's shape (metres, the voxel body's space) into vb: the flesh cells it takes in at least
// minDepth under the skin become bone. shell over 0: only the cells that near its surface.
// organ: they are marked in it instead (as), those whose middle is inside; they stay flesh.
int VoxelizeBone( gore::VoxelBody &vb, const std::vector<V3> &v, const std::vector<int> &tri, float shell, float minDepth,
				  std::vector<uint8_t> *organ = nullptr, uint8_t as = 0 ) {
	if ( v.empty() || tri.empty() ) {
		return 0;
	}
	const float cell = vb.cell, reach = shell > 0 ? shell : cell * 0.6f;
	V3 mn = v[0], mx = v[0];
	for ( const V3 &p : v ) {
		mn = { std::min( mn.x, p.x ), std::min( mn.y, p.y ), std::min( mn.z, p.z ) };
		mx = { std::max( mx.x, p.x ), std::max( mx.y, p.y ), std::max( mx.z, p.z ) };
	}
	auto Lo = [&]( float a, float o, int n ) { return std::max( 0, std::min( n - 1, (int)floorf( ( a - reach - o ) / cell ) ) ); };
	auto Hi = [&]( float a, float o, int n ) { return std::max( 0, std::min( n - 1, (int)floorf( ( a + reach - o ) / cell ) ) ); };
	int x0 = Lo( mn.x, vb.origin.x, vb.nx ), x1 = Hi( mx.x, vb.origin.x, vb.nx );
	int y0 = Lo( mn.y, vb.origin.y, vb.ny ), y1 = Hi( mx.y, vb.origin.y, vb.ny );
	int z0 = Lo( mn.z, vb.origin.z, vb.nz ), z1 = Hi( mx.z, vb.origin.z, vb.nz );
	if ( x1 < x0 || y1 < y0 || z1 < z0 || ( mx.x < vb.origin.x ) || ( mn.x > vb.origin.x + vb.nx * cell ) ) {
		return 0;
	}
	const int sx = x1 - x0 + 1, sy = y1 - y0 + 1, sz = z1 - z0 + 1;
	std::vector<uint8_t> mark( (size_t)sx * sy * sz, 0 );
	auto M = [&]( int x, int y, int z ) -> uint8_t & { return mark[( (size_t)( z - z0 ) * sy + ( y - y0 ) ) * sx + ( x - x0 )]; };

	// the surface: cells within reach of a triangle
	for ( size_t t = 0; t + 2 < tri.size() && !organ; t += 3 ) {
		V3 a = v[tri[t]], b = v[tri[t + 1]], c = v[tri[t + 2]];
		V3 tmn { std::min( a.x, std::min( b.x, c.x ) ), std::min( a.y, std::min( b.y, c.y ) ), std::min( a.z, std::min( b.z, c.z ) ) };
		V3 tmx { std::max( a.x, std::max( b.x, c.x ) ), std::max( a.y, std::max( b.y, c.y ) ), std::max( a.z, std::max( b.z, c.z ) ) };
		int ax0 = std::max( x0, Lo( tmn.x, vb.origin.x, vb.nx ) ), ax1 = std::min( x1, Hi( tmx.x, vb.origin.x, vb.nx ) );
		int ay0 = std::max( y0, Lo( tmn.y, vb.origin.y, vb.ny ) ), ay1 = std::min( y1, Hi( tmx.y, vb.origin.y, vb.ny ) );
		int az0 = std::max( z0, Lo( tmn.z, vb.origin.z, vb.nz ) ), az1 = std::min( z1, Hi( tmx.z, vb.origin.z, vb.nz ) );
		for ( int z = az0; z <= az1; z++ ) {
			for ( int y = ay0; y <= ay1; y++ ) {
				for ( int x = ax0; x <= ax1; x++ ) {
					V3 p = vb.centre( x, y, z );
					if ( !M( x, y, z ) && gore::len( p - TriNearest( p, a, b, c ) ) <= reach ) {
						M( x, y, z ) = 1;
					}
				}
			}
		}
	}
	// inside it (a solid bone): along each row of cells, between the times a ray crosses it
	if ( shell <= 0 ) {
		std::vector<float> hits;
		for ( int z = z0; z <= z1; z++ ) {
			for ( int y = y0; y <= y1; y++ ) {
				V3 o = vb.centre( 0, y, z );
				o.y += cell * 1e-3f;            // (off the grid's lines: a ray along an edge counts twice)
				o.z += cell * 2e-3f;
				hits.clear();
				for ( size_t t = 0; t + 2 < tri.size(); t += 3 ) {
					V3 a = v[tri[t]], b = v[tri[t + 1]], c = v[tri[t + 2]];
					if ( ( o.y < a.y && o.y < b.y && o.y < c.y ) || ( o.y > a.y && o.y > b.y && o.y > c.y ) ||
						 ( o.z < a.z && o.z < b.z && o.z < c.z ) || ( o.z > a.z && o.z > b.z && o.z > c.z ) ) {
						continue;
					}
					// where the line (y, z) = o crosses the triangle, in its projection on y-z
					float d = ( b.y - a.y ) * ( c.z - a.z ) - ( c.y - a.y ) * ( b.z - a.z );
					if ( fabsf( d ) < 1e-12f ) {
						continue;
					}
					float u = ( ( o.y - a.y ) * ( c.z - a.z ) - ( c.y - a.y ) * ( o.z - a.z ) ) / d;
					float w = ( ( b.y - a.y ) * ( o.z - a.z ) - ( o.y - a.y ) * ( b.z - a.z ) ) / d;
					if ( u < 0 || w < 0 || u + w > 1 ) {
						continue;
					}
					hits.push_back( a.x + ( b.x - a.x ) * u + ( c.x - a.x ) * w );
				}
				if ( hits.size() < 2 || ( hits.size() & 1 ) ) {
					continue;       // (not closed along this row: its surface only)
				}
				std::sort( hits.begin(), hits.end() );
				for ( size_t k = 0; k + 1 < hits.size(); k += 2 ) {
					for ( int x = x0; x <= x1; x++ ) {
						float cx = vb.centre( x, y, z ).x;
						if ( cx >= hits[k] && cx <= hits[k + 1] ) {
							M( x, y, z ) = 1;
						}
					}
				}
			}
		}
	}
	int n = 0;
	for ( int z = z0; z <= z1; z++ ) {
		for ( int y = y0; y <= y1; y++ ) {
			for ( int x = x0; x <= x1; x++ ) {
				int i = vb.id( x, y, z );
				if ( M( x, y, z ) && vb.state[i] == gore::SOLID && vb.depth[i] * cell >= minDepth ) {
					if ( organ ) {
						( *organ )[i] = as;
					} else {
						vb.state[i] = gore::BONE;
					}
					n++;
				}
			}
		}
	}
	return n;
}

// a skeletal model's bones from the skeleton, each group between the same two joints of its own
// rest pose. covered[bone]: the bones the skeleton went in on (their rods are left out).
// a lump of noise 0 to 1, smooth over about a unit of p
static float Ragged( V3 p, unsigned seed ) {
	const int x = (int)floorf( p.x ), y = (int)floorf( p.y ), z = (int)floorf( p.z );
	float f[3] = { p.x - x, p.y - y, p.z - z }, r = 0;
	for ( float &q : f ) {
		q = q * q * ( 3 - 2 * q );
	}
	for ( int c = 0; c < 8; c++ ) {
		unsigned h = (unsigned)( x + ( c & 1 ) ) * 73856093u ^ (unsigned)( y + ( ( c >> 1 ) & 1 ) ) * 19349663u ^ (unsigned)( z + ( c >> 2 ) ) * 83492791u ^ seed * 2654435761u;
		h = ( h ^ ( h >> 13 ) ) * 1274126177u;
		h ^= h >> 16;
		r += ( h & 0xffff ) / 65535.0f * ( ( c & 1 ) ? f[0] : 1 - f[0] ) * ( ( c & 2 ) ? f[1] : 1 - f[1] ) * ( ( c & 4 ) ? f[2] : 1 - f[2] );
	}
	return r;
}

// a bone as it lies in him: kept a little under the skin, and hung on the bones it moves with
// (chain: from one joint to the next, the spine bends along it)
// (an organ: two cells under it, so there is flesh over it)
void AddBoneMesh( Model &m, const std::vector<V3> &v, const SkelPiece &sp, const std::vector<int> &chain, V3 middle, bool round ) {
	const std::vector<int> &tri = sp.tri;
	const int under = sp.organ ? 2 : 1;
	const gore::VoxelBody &vb = m.vb;
	const int base = (int)m.boneV.size();
	std::vector<V3> at( chain.size() );
	for ( size_t i = 0; i < chain.size(); i++ ) {
		at[i] = ToV3( m.rest[chain[i]].t ) * METRES;
	}
	auto Deep = [&]( V3 p ) {
		const int x = (int)floorf( ( p.x - vb.origin.x ) / vb.cell ), y = (int)floorf( ( p.y - vb.origin.y ) / vb.cell ), z = (int)floorf( ( p.z - vb.origin.z ) / vb.cell );
		return x >= 0 && y >= 0 && z >= 0 && x < vb.nx && y < vb.ny && z < vb.nz && vb.filled( vb.id( x, y, z ) ) && vb.depth[vb.id( x, y, z )] >= under;
	};
	// in him, and so is what is half a centimetre further out
	auto Under = [&]( V3 p ) {
		const int in = BoneCell( vb, p ), out = BoneCell( vb, p + gore::norm( p - middle ) * 0.005f );
		return in >= 0 && out >= 0 && vb.filled( in ) && vb.filled( out );
	};
	// how far in each vertex of a skull goes to be under the skin, evened out over the ones round it
	// (one at a time it was pinched: its teeth were pulled in behind its chin)
	std::vector<float> tuck( v.size(), 0.0f );
	if ( round && !sp.organ ) {
		std::vector<float> each( v.size(), 0.0f );
		for ( size_t i = 0; i < v.size(); i++ ) {
			while ( each[i] < 0.14f && !Under( v[i] + ( middle - v[i] ) * each[i] ) ) {
				each[i] += 0.02f;
			}
		}
		for ( size_t i = 0; i < v.size(); i++ ) {
			float sum = 0, all = 0;
			for ( size_t j = 0; j < v.size(); j++ ) {
				const float d = gore::len( v[i] - v[j] ), w = std::max( 0.0f, 1.0f - d / 0.035f );
				sum += each[j] * w;
				all += w;
			}
			tuck[i] = sum / std::max( all, 1e-6f );
		}
	}
	for ( size_t vi = 0; vi < v.size(); vi++ ) {
		const V3 q = v[vi];
		Model::BoneVert o;
		memset( &o, 0, sizeof( o ) );
		o.p = q;
		// the stretch of the chain it is nearest
		int seg = 0;
		float best = 1e9f, along = 0;
		V3 axis = middle;
		for ( size_t i = 0; i + 1 < at.size(); i++ ) {
			const V3 e = at[i + 1] - at[i];
			const float ee = gore::dot( e, e ), t = ee > 1e-9f ? std::max( 0.0f, std::min( 1.0f, gore::dot( q - at[i], e ) / ee ) ) : 0;
			const float d = gore::len( q - ( at[i] + e * t ) );
			if ( d < best ) {
				best = d;
				seg = (int)i;
				along = t;
				if ( !round ) {
					axis = at[i] + e * t;
				}
			}
		}
		o.bone[0] = o.bone[1] = (uint8_t)chain[seg];
		o.w = 1;
		if ( chain.size() > 2 && along > 0.5f && seg + 2 < (int)chain.size() ) {    // half of the next by the joint
			o.bone[1] = (uint8_t)chain[seg + 1];
			o.w = 1.5f - along;
		} else if ( chain.size() > 2 && along < 0.5f && seg > 0 ) {
			o.bone[1] = (uint8_t)chain[seg - 1];
			o.w = 0.5f + along;
		}
		// (a skull is a tight fit: only just under, and moved no further than it takes)
		if ( round ) {
			o.p = o.p + ( axis - o.p ) * ( sp.organ ? 0.08f : tuck[vi] );     // (the brain: clear of the bone round it)
		}
		for ( int k = 0; k < 14 && !round && !Deep( o.p ); k++ ) {
			o.p = o.p + ( axis - o.p ) * 0.07f;
		}
		const float blood = std::max( 0.0f, std::min( 1.0f, ( Ragged( q * ( 1.0f / 0.02f ), 77 ) * 0.7f + Ragged( q * ( 1.0f / 0.006f ), 78 ) * 0.3f - 0.42f ) * 4.0f ) );
		const V3 clean = sp.organ && vi < sp.c.size() ? sp.c[vi] : V3 { 0.86f, 0.77f, 0.62f }, red { 0.42f, 0.08f, 0.06f };
		const V3 col = clean + ( red - clean ) * ( blood * ( sp.organ ? 0.45f : 0.7f ) );
		o.organ = (uint8_t)sp.organ;
		o.rgb[0] = col.x;
		o.rgb[1] = col.y;
		o.rgb[2] = col.z;
		m.boneV.push_back( o );
	}
	for ( size_t t = 0; t + 2 < tri.size(); t += 3 ) {
		const V3 n = gore::cross( v[tri[t + 1]] - v[tri[t]], v[tri[t + 2]] - v[tri[t]] );
		for ( int k = 0; k < 3; k++ ) {
			m.boneV[base + tri[t + k]].n = m.boneV[base + tri[t + k]].n + n;
			m.boneT.push_back( base + tri[t + k] );
		}
	}
	for ( size_t i = base; i < m.boneV.size(); i++ ) {
		m.boneV[i].n = gore::norm( m.boneV[i].n );
	}
}

// an organ as it lies in him (AddBoneMesh has just put it there): the flesh cells inside it are its own
void AddOrgan( Model &m, const std::vector<V3> &v, const SkelPiece &sp, const std::vector<int> &chain, V3 middle, bool round,
			   std::vector<uint8_t> &mask ) {
	const size_t base = m.boneV.size();
	AddBoneMesh( m, v, sp, chain, middle, round );
	std::vector<V3> at( v.size() );
	for ( size_t i = 0; i < at.size(); i++ ) {
		at[i] = m.boneV[base + i].p;
	}
	if ( mask.empty() ) {
		mask.assign( m.vb.state.size(), 0 );
	}
	VoxelizeBone( m.vb, at, sp.tri, 0, round ? 0.025f : m.vb.cell, &mask, (uint8_t)sp.organ );     // (the brain: inside the skull)
}

int SkelBody( Model &m, const char *names, int numBones, std::vector<uint8_t> &covered, std::vector<uint8_t> &organs ) {
	int pieces = 0;
	std::vector<V3> w;
	covered.assign( numBones, 0 );
	for ( const SkelPiece &sp : skelPieces ) {
		if ( sp.from == "head" ) {
			continue;
		}
		int a = BoneByName( names, numBones, sp.from ), b = BoneByName( names, numBones, sp.to );
		const V3 *ja = SkelJoint( sp.from ), *jb = SkelJoint( sp.to );
		if ( a < 0 || b < 0 || !ja || !jb ) {
			continue;
		}
		V3 ma = ToV3( m.rest[a].t ), mb = ToV3( m.rest[b].t );
		float lr = gore::len( *jb - *ja ), lm = gore::len( mb - ma );
		// (the skeleton is in inches, the model in its own units: compared as metres. Compared as they
		// were, a man in centimetres was two and a half times too big, and had his thighs, shins,
		// forearms and hands left out: thin rods instead)
		const float life = INCH / METRES;           // model units to one of the skeleton's inches
		if ( lr < 0.1f || lm < 0.1f || lm / lr < 0.4f * life || lm / lr > 2.5f * life ) {
			continue;       // (not a man's proportions)
		}
		// as long as his own bone, and as thick as a man's, a little over (a cell of the voxels is a
		// centimetre: a true shin bone is hardly there), however short his joints lie together
		float R[9], s = lm / lr;
		const float thick = std::max( s, life ) * 1.15f;
		const V3 ax = gore::norm( *jb - *ja );
		RotBetween( *jb - *ja, mb - ma, R );
		w.resize( sp.v.size() );
		for ( size_t i = 0; i < sp.v.size(); i++ ) {
			const V3 q = sp.v[i] - *ja, along = ax * gore::dot( q, ax );
			w[i] = ( ma + RotApply( R, along * s + ( q - along ) * ( sp.from == "Bip01 Pelvis" ? std::max( s, life ) : thick ) ) ) * METRES;
		}
		if ( !sp.organ ) VoxelizeBone( m.vb, w, sp.tri, sp.shell ? 0.006f : 0.0f, m.vb.cell * 1.6f );    // (never right at the skin: it would hang on the bone, torn off all round)
		{
			std::vector<int> chain;
			for ( int k = b; k >= 0 && k < numBones; k = m.parents[k] ) {
				chain.insert( chain.begin(), k );
				if ( k == a ) {
					break;
				}
			}
			if ( chain.front() != a ) {
				chain = { a, b };
			}
			const V3 mid = ( ma + mb ) * ( 0.5f * METRES );
			if ( sp.organ ) {
				AddOrgan( m, w, sp, chain, mid, false, organs );
				continue;
			}
			AddBoneMesh( m, w, sp, chain, mid, false );
		}
		// the bones from a to b (b and its parents up to a)
		for ( int k = b; k >= 0 && k < numBones; k = m.parents[k] ) {
			covered[k] = 1;
			if ( k == a ) {
				break;
			}
		}
		pieces++;
	}
	return pieces;
}

// the skull and jaw in a head: their shape scaled into the head's (a little under its top and
// sides), at least minDepth under the skin. Returns the cells made bone.
// frame (x forward, y left, z up): which way the head faces; onto: the model that gets the skull itself
int SkelHead( gore::VoxelBody &vb, const std::vector<V3> &headAt, float minDepth, const V3 *frame = nullptr, Model *onto = nullptr, std::vector<uint8_t> *organs = nullptr ) {
	std::vector<V3> headPos = headAt;
	if ( frame ) {
		for ( V3 &p : headPos ) {
			p = V3 { gore::dot( p, frame[0] ), gore::dot( p, frame[1] ), gore::dot( p, frame[2] ) };
		}
	}
	V3 hmn = headPos[0], hmx = headPos[0], smn { 1e9f, 1e9f, 1e9f }, smx { -1e9f, -1e9f, -1e9f };
	for ( const V3 &p : headPos ) {
		hmn = { std::min( hmn.x, p.x ), std::min( hmn.y, p.y ), std::min( hmn.z, p.z ) };
		hmx = { std::max( hmx.x, p.x ), std::max( hmx.y, p.y ), std::max( hmx.z, p.z ) };
	}
	bool any = false;
	for ( const SkelPiece &sp : skelPieces ) {
		if ( sp.from == "head" && !sp.organ ) {
			for ( const V3 &p : sp.v ) {
				V3 q = p * METRES;
				smn = { std::min( smn.x, q.x ), std::min( smn.y, q.y ), std::min( smn.z, q.z ) };
				smx = { std::max( smx.x, q.x ), std::max( smx.y, q.y ), std::max( smx.z, q.z ) };
				any = true;
			}
		}
	}
	if ( !any || headPos.empty() ) {
		return 0;
	}
	// fitted to the head: as long as it front to back and as wide less the ears, less the skin,
	// from under the scalp down to the chin (a head model goes on below it, a stub of neck)
	const float skin = 0.008f, chin = 0.22f;
	V3 sc { ( hmx.x - hmn.x - 2 * skin ) / std::max( 1e-4f, smx.x - smn.x ), ( hmx.y - hmn.y ) * 0.88f / std::max( 1e-4f, smx.y - smn.y ),
			( ( hmx.z - skin ) - ( hmn.z + chin * ( hmx.z - hmn.z ) ) ) / std::max( 1e-4f, smx.z - smn.z ) };
	V3 off { ( hmn.x + hmx.x ) * 0.5f - ( smn.x + smx.x ) * 0.5f * sc.x, ( hmn.y + hmx.y ) * 0.5f - ( smn.y + smx.y ) * 0.5f * sc.y,
			 hmx.z - skin - smx.z * sc.z };
	if ( frame ) {
		// a man's own proportions, not pulled about to the head model's: the size at which nearly all
		// of it is under his skin, its brow against his brow
		const float most = std::min( sc.x, sc.z );
		float s = most * 1.25f;
		auto Out = [&]( V3 o ) {
			int out = 0, all = 0;
			for ( const SkelPiece &sp : skelPieces ) {
				if ( sp.from != "head" || sp.organ ) {
					continue;
				}
				for ( const V3 &q : sp.v ) {
					V3 p = q * ( METRES * s ) + o;
					p = frame[0] * p.x + frame[1] * p.y + frame[2] * p.z;
					const int i = BoneCell( vb, p );
					all++;
					out += i < 0 || !vb.filled( i );
				}
			}
			return all ? (float)out / all : 0.0f;
		};
		V3 best = off;
		float left = 1e9f;
		for ( ; s > most * 0.70f; s *= 0.96f ) {
			left = 1e9f;
			const float roomX = std::max( 0.0f, ( hmx.x - hmn.x - ( smx.x - smn.x ) * s ) * 0.5f );
			for ( int fx = -2; fx <= 2; fx++ ) {
				for ( int fz = 0; fz <= 6; fz++ ) {
					const V3 o { ( hmn.x + hmx.x ) * 0.5f - ( smn.x + smx.x ) * 0.5f * s + roomX * fx * 0.4f, ( hmn.y + hmx.y ) * 0.5f - ( smn.y + smx.y ) * 0.5f * s,
								 hmx.z - skin - smx.z * s - fz * 0.005f };
					const float out = Out( o ) + fz * 0.0005f;
					if ( out < left ) {
						left = out;
						best = o;
					}
				}
			}
			if ( left < 0.16f ) {       // (what is left out is tucked in under the skin, AddBoneMesh)
				break;
			}
		}
		sc = V3 { s, s, s };
		off = best;
	}
	int n = 0;
	std::vector<V3> w;
	for ( const SkelPiece &sp : skelPieces ) {
		if ( sp.from == "head" ) {
			w.resize( sp.v.size() );
			for ( size_t i = 0; i < sp.v.size(); i++ ) {
				V3 q = sp.v[i] * METRES;
				w[i] = V3 { q.x * sc.x, q.y * sc.y, q.z * sc.z } + off;
				if ( frame ) {
					w[i] = frame[0] * w[i].x + frame[1] * w[i].y + frame[2] * w[i].z;
				}
			}
			if ( onto ) {
				V3 mid = ( hmn + hmx ) * 0.5f;
				if ( frame ) {
					mid = frame[0] * mid.x + frame[1] * mid.y + frame[2] * mid.z;
				}
				if ( sp.organ && organs ) {
					AddOrgan( *onto, w, sp, { onto->headBone }, mid, true, *organs );
				} else if ( !sp.organ ) {
					AddBoneMesh( *onto, w, sp, { onto->headBone }, mid, true );
				}
			}
			if ( sp.organ ) {
				continue;
			}
			n += VoxelizeBone( vb, w, sp.tri, sp.shell ? 0.018f : 0.0f, minDepth );   // (two cells thick: thinner was more gaps than bone)
		}
	}
	return n;
}

}   // namespace

// =========================================================================== the C interface

extern "C" {

void Gore_NewFrame( void ) {
	rebuildsLeft = 1;
}

void Gore_SkullOpens( int on ) {
	skullOpens = on != 0;
}

// skeleton.obj's and organs.obj's text, onto the end of skelPieces
static int ReadPieces( const char *text, int size ) {
	const size_t had = skelPieces.size();
	std::vector<V3> v;          // every vertex of the file (OBJ counts them from 1 across objects)
	SkelPiece cur;
	bool have = false;
	size_t first = 0;
	auto Finish = [&]() {
		if ( have && !cur.tri.empty() ) {
			// (its left half is its right half mirrored, inside out: every bone the right way round)
			double vol = 0;
			for ( size_t t = 0; t + 2 < cur.tri.size(); t += 3 ) {
				const V3 o = cur.v[0];
				vol += gore::dot( cur.v[cur.tri[t]] - o, gore::cross( cur.v[cur.tri[t + 1]] - o, cur.v[cur.tri[t + 2]] - o ) );
			}
			for ( size_t t = 0; t + 2 < cur.tri.size() && vol < 0; t += 3 ) {
				std::swap( cur.tri[t + 1], cur.tri[t + 2] );
			}
			skelPieces.push_back( std::move( cur ) );
		}
		cur = SkelPiece();
		have = false;
	};
	const char *p = text, *end = text + size;
	while ( p < end ) {
		const char *e = (const char *)memchr( p, '\n', end - p );
		std::string line( p, e ? e - p : end - p );
		p = e ? e + 1 : end;
		if ( !line.empty() && line.back() == '\r' ) {
			line.pop_back();
		}
		if ( !line.compare( 0, 3, "#j " ) ) {
			size_t bar = line.find( '|' );
			V3 j;
			if ( bar != std::string::npos && sscanf( line.c_str() + bar + 1, "%f %f %f", &j.x, &j.y, &j.z ) == 3 ) {
				skelJoints.push_back( { line.substr( 3, bar - 3 ), j } );
			}
		} else if ( !line.compare( 0, 5, "#seg " ) ) {
			Finish();
			size_t b1 = line.find( '|', 5 ), b2 = b1 == std::string::npos ? b1 : line.find( '|', b1 + 1 );
			if ( b2 != std::string::npos ) {
				cur.from = line.substr( 5, b1 - 5 );
				cur.to = line.substr( b1 + 1, b2 - b1 - 1 );
				cur.shell = line.compare( b2 + 1, std::string::npos, "shell" ) == 0;
				cur.organ = line.compare( b2 + 1, 5, "organ" ) == 0 ? (int)std::min( (size_t)255, skelPieces.size() - had + 1 ) : 0;
				have = true;
				first = v.size();
			}
		} else if ( !line.compare( 0, 2, "v " ) ) {
			V3 q, c;
			const int got = sscanf( line.c_str() + 2, "%f %f %f %f %f %f", &q.x, &q.y, &q.z, &c.x, &c.y, &c.z );
			if ( got >= 3 ) {
				v.push_back( q );
				if ( have ) {
					cur.v.push_back( q );
					if ( cur.organ ) {
						cur.c.push_back( got == 6 ? c : V3 { 0.55f, 0.15f, 0.12f } );
					}
				}
			}
		} else if ( !line.compare( 0, 2, "f " ) && have ) {
			int a, b, c;
			if ( sscanf( line.c_str() + 2, "%d %d %d", &a, &b, &c ) == 3 ) {
				a -= 1 + (int)first; b -= 1 + (int)first; c -= 1 + (int)first;
				int n = (int)cur.v.size();
				if ( a >= 0 && b >= 0 && c >= 0 && a < n && b < n && c < n ) {
					cur.tri.push_back( a ); cur.tri.push_back( b ); cur.tri.push_back( c );
				}
			}
		}
	}
	Finish();
	return (int)( skelPieces.size() - had );
}

int Gore_SetSkeleton( const char *text, int size ) {
	skelPieces.clear();
	skelJoints.clear();
	return text && size > 0 ? ReadPieces( text, size ) : 0;
}

int Gore_SetOrgans( const char *text, int size ) {
	return text && size > 0 && !skelPieces.empty() ? ReadPieces( text, size ) : 0;
}

void Gore_Async( int on ) {
	async = on != 0;
}

void Gore_Shutdown( void ) {
	rebuilder.Stop();
	loader.Stop();
	loading.clear();
	for ( auto &m : models ) {
		m.reset();
	}
	for ( auto &b : bodies ) {
		b.reset();
	}
}

static void FinishModel( Model &m, const gore::Body &body, const int *parents, const int *flags, const char *names );
static const blood::Topology *RunTopology( Model &m );

int Gore_LoadModel( const void *data, int size, const float *restPose, int numBones,
					const int *parents, const int *flags, const char *names, float cell ) {
	const MdsHeader *h = (const MdsHeader *)data;
	int slot = 0;

	if ( !data || size < (int)sizeof( MdsHeader ) || h->ident != ( ( 'W' << 24 ) + ( 'S' << 16 ) + ( 'D' << 8 ) + 'M' ) ||
		 h->version != 4 || h->numBones != numBones || numBones > MAX_BONES || h->numSurfaces > VRG_MAX_SURFS ||
		 h->ofsEnd > size ) {
		return 0;
	}
	for ( int i = 1; i <= MAX_MODELS; i++ ) {
		if ( !models[i] ) {
			slot = i;
			break;
		}
	}
	if ( !slot ) {
		return 0;
	}
	std::unique_ptr<Model> m( new Model );
	m->numBones = numBones;
	for ( int i = 0; i < numBones; i++ ) {
		m->rest.push_back( PoseBone( restPose, i ) );
		m->restInv.push_back( Inverse( m->rest.back() ) );
		m->parents.push_back( parents[i] );
		m->flags.push_back( flags[i] );
	}

	// the skin in the rest pose, as the renderer would draw it
	gore::Body body;
	const char *base = (const char *)data;
	const MdsSurface *s = (const MdsSurface *)( base + h->ofsSurfaces );
	for ( int si = 0; si < h->numSurfaces; si++ ) {
		if ( (const char *)s < base || (const char *)s + sizeof( MdsSurface ) > base + size ) {
			return 0;
		}
		Surf sf;
		sf.numVerts = s->numVerts;
		sf.numTris = s->numTriangles;
		uint32_t first = (uint32_t)body.pos.size();
		const MdsVertex *v = (const MdsVertex *)( (const char *)s + s->ofsVerts );
		for ( int j = 0; j < s->numVerts; j++ ) {
			V3 p { 0, 0, 0 };
			float best = -1;
			int bone = 0;
			sf.wFirst.push_back( (int)sf.wts.size() );
			for ( int k = 0; k < v->numWeights; k++ ) {
				const MdsWeight &w = v->weights[k];
				if ( w.boneIndex < 0 || w.boneIndex >= numBones ) {
					return 0;
				}
				sf.wts.push_back( Surf::Wt { w.boneIndex, w.boneWeight, ToV3( w.offset ) } );
				p = p + Point( m->rest[w.boneIndex], ToV3( w.offset ) ) * w.boneWeight;
				if ( w.boneWeight > best ) {
					best = w.boneWeight;
					bone = w.boneIndex;
				}
			}
			V3 n = v->numWeights > 0 ? gore::norm( Dir( m->rest[v->weights[0].boneIndex], ToV3( v->normal ) ) ) : V3 { 0, 0, 1 };
			sf.xyz.push_back( p * METRES );
			sf.nrm.push_back( n );
			body.pos.push_back( p * METRES );
			body.bone.push_back( (uint8_t)bone );
			v = (const MdsVertex *)&v->weights[v->numWeights];
		}
		sf.wFirst.push_back( (int)sf.wts.size() );
		const int *tri = (const int *)( (const char *)s + s->ofsTriangles );
		for ( int t = 0; t < s->numTriangles * 3; t++ ) {
			if ( tri[t] < 0 || tri[t] >= s->numVerts ) {
				return 0;
			}
			sf.tri.push_back( tri[t] );
			body.idx.push_back( first + tri[t] );
		}
		m->surfs.push_back( std::move( sf ) );
		s = (const MdsSurface *)( (const char *)s + s->ofsEnd );
	}
	if ( !m->vb.build( body, cell * METRES ) ) {
		return 0;
	}
	FinishModel( *m, body, parents, flags, names );
	models[slot] = std::move( m );
	return slot;
}

/*
Gore_SetUnits / Gore_LoadMesh (OpenMoHAA)

A skeletal model handed over as plain arrays, whatever file it came from: OpenMoHAA's SKD
meshes (cg_brutalgore.cpp reads them out of the TIKI's loaded skeletons). Each vertex hangs on
one or more bones with a weight and an offset in that bone's space, as SKD's skelWeight_t and
MDS's MdsWeight both do, so it is the same work as Gore_LoadModel's.
*/
void Gore_SetUnits( float metresPerUnit ) {
	if ( metresPerUnit > 0.001f && metresPerUnit < 1.0f ) {
		METRES = metresPerUnit;
	}
}

/*
Gore_SpreadRest

The pose a voxel body is made in, with the limbs moved clear of each other and of the trunk. A
pose with the thighs together, or the arms against the sides, fills into one lump: a wound there
joined the two, and once he moved its walls were pulled out of him into sheets and spikes. The
arms go out and down, the legs a little apart, each straight; what hangs from them goes along.
The helper bones (they turn half as far as the joint they sit at) are turned half way.
*/
void Gore_SpreadRest( float *pose, int numBones, const int *parents, const char *names ) {
	static const char *const chain[8][2] = {
		{ "Bip01 L UpperArm", "Bip01 L Forearm" }, { "Bip01 L Forearm", "Bip01 L Hand" },
		{ "Bip01 R UpperArm", "Bip01 R Forearm" }, { "Bip01 R Forearm", "Bip01 R Hand" },
		{ "Bip01 L Thigh", "Bip01 L Calf" }, { "Bip01 L Calf", "Bip01 L Foot" },
		{ "Bip01 R Thigh", "Bip01 R Calf" }, { "Bip01 R Calf", "Bip01 R Foot" } };
	const int lt = BoneByName( names, numBones, "Bip01 L Thigh" ), rt = BoneByName( names, numBones, "Bip01 R Thigh" );
	const int pelvis = BoneByName( names, numBones, "Bip01 Pelvis" ), neck = BoneByName( names, numBones, "Bip01 Neck" );
	if ( lt < 0 || rt < 0 || pelvis < 0 || neck < 0 || numBones > MAX_BONES ) {
		return;     // (no man)
	}
	std::vector<Xf> was( numBones ), now;
	for ( int i = 0; i < numBones; i++ ) {
		was[i] = PoseBone( pose, i );
	}
	now = was;
	const V3 up = gore::norm( ToV3( was[neck].t ) - ToV3( was[pelvis].t ) );
	V3 left = ToV3( was[lt].t ) - ToV3( was[rt].t );
	left = gore::norm( left - up * gore::dot( left, up ) );
	int joint[8];
	for ( int c = 0; c < 8; c++ ) {
		const int a = joint[c] = BoneByName( names, numBones, chain[c][0] ), b = BoneByName( names, numBones, chain[c][1] );
		if ( a < 0 || b < 0 ) {
			return;
		}
		const float side = ( c & 2 ) ? -1.0f : 1.0f;
		const V3 want = gore::norm( c < 4 ? left * ( side * 0.82f ) - up * 0.57f : left * ( side * 0.30f ) - up * 0.95f );
		const V3 at = ToV3( now[a].t );
		Xf turn;
		RotBetween( ToV3( now[b].t ) - at, want, turn.m );
		const V3 r = RotApply( turn.m, at );
		turn.t[0] = at.x - r.x; turn.t[1] = at.y - r.y; turn.t[2] = at.z - r.z;
		for ( int i = 0; i < numBones; i++ ) {
			int k = i;
			for ( int n = 0; k >= 0 && k != a && n < numBones; n++ ) {
				k = parents[k];
			}
			if ( k == a ) {
				now[i] = Mul( turn, now[i] );
			}
		}
	}
	for ( int i = 0; i < numBones; i++ ) {
		if ( !strstr( names + i * 32, "helper" ) ) {
			continue;
		}
		int j = -1;
		float best = 1e9f;
		for ( int c = 0; c < 8; c++ ) {
			const float d = gore::len( ToV3( was[joint[c]].t ) - ToV3( was[i].t ) );
			if ( d < best ) {
				best = d;
				j = joint[c];
			}
		}
		const int p = parents[j];
		if ( p < 0 || best * METRES > 0.15f ) {
			continue;
		}
		const Xf A = Mul( Mul( now[j], Inverse( was[j] ) ), was[i] ), B = Mul( Mul( now[p], Inverse( was[p] ) ), was[i] );
		// half way between the two: the bone's axes (the matrix's columns) added and squared up
		V3 x { A.m[0] + B.m[0], A.m[3] + B.m[3], A.m[6] + B.m[6] }, y { A.m[1] + B.m[1], A.m[4] + B.m[4], A.m[7] + B.m[7] };
		x = gore::norm( x );
		y = gore::norm( y - x * gore::dot( x, y ) );
		const V3 z = gore::cross( x, y );
		const Xf h = { { x.x, y.x, z.x, x.y, y.y, z.y, x.z, y.z, z.z },
					   { ( A.t[0] + B.t[0] ) * 0.5f, ( A.t[1] + B.t[1] ) * 0.5f, ( A.t[2] + B.t[2] ) * 0.5f } };
		now[i] = h;
	}
	for ( int i = 0; i < numBones; i++ ) {
		memcpy( pose + i * 12, now[i].m, sizeof( now[i].m ) );
		memcpy( pose + i * 12 + 9, now[i].t, sizeof( now[i].t ) );
	}
}

static const blood::Topology *RunTopology( Model &m );

/*
Where a limb can be shot through: the arms, the legs and the neck cut into slices two cells thick,
and how much of him is in each. A round's hole hardly ever leaves nothing at all between the two
halves of a leg (forty of them across one thigh didn't), so what is left of a slice is what tells
that it is gone (Gore_WeakLimbs).
*/
static void MakeSlices( Model &m, const char *names ) {
	static const struct { const char *from, *to; float t0, t1, r; } limbs[] = {
		{ "Bip01 L UpperArm", "Bip01 L Forearm", 0.20f, 1.0f, 0.10f }, { "Bip01 L Forearm", "Bip01 L Hand", 0.0f, 1.0f, 0.08f },
		{ "Bip01 R UpperArm", "Bip01 R Forearm", 0.20f, 1.0f, 0.10f }, { "Bip01 R Forearm", "Bip01 R Hand", 0.0f, 1.0f, 0.08f },
		{ "Bip01 L Thigh", "Bip01 L Calf", 0.30f, 1.0f, 0.15f }, { "Bip01 L Calf", "Bip01 L Foot", 0.0f, 0.95f, 0.11f },
		{ "Bip01 R Thigh", "Bip01 R Calf", 0.30f, 1.0f, 0.15f }, { "Bip01 R Calf", "Bip01 R Foot", 0.0f, 0.95f, 0.11f },
		{ "Bip01 Neck", "Bip01 Head", 0.2f, 1.0f, 0.09f } };
	struct Seg { int first, n; V3 a, d; float len, t0, t1, r; };
	std::vector<Seg> segs;
	const float thick = m.vb.cell * 2;

	m.slices.assign( 1, Model::Slice { -1, -1, 0, 0, 0 } );
	m.sliceOf.assign( m.vb.state.size(), 0 );
	if ( !names ) {
		return;
	}
	for ( auto &l : limbs ) {
		const int a = BoneByName( names, m.numBones, l.from ), b = BoneByName( names, m.numBones, l.to );
		if ( a < 0 || b < 0 ) {
			continue;
		}
		Seg s;
		s.a = ToV3( m.rest[a].t ) * METRES;
		s.d = ToV3( m.rest[b].t ) * METRES - s.a;
		s.len = gore::len( s.d );
		if ( s.len < 0.02f || s.len > 1.0f ) {
			continue;
		}
		s.d = s.d * ( 1.0f / s.len );
		s.t0 = l.t0; s.t1 = l.t1; s.r = l.r;
		s.first = (int)m.slices.size();
		s.n = std::max( 1, (int)( ( l.t1 - l.t0 ) * s.len / thick ) );
		if ( s.first + s.n > 255 ) {
			break;
		}
		for ( int k = 0; k < s.n; k++ ) {
			m.slices.push_back( Model::Slice { a, b, l.t0 + ( l.t1 - l.t0 ) * ( k + 0.5f ) / s.n, 0, 0 } );
		}
		segs.push_back( s );
	}
	for ( int z = 0; z < m.vb.nz; z++ ) {
		for ( int y = 0; y < m.vb.ny; y++ ) {
			for ( int x = 0; x < m.vb.nx; x++ ) {
				const int i = m.vb.id( x, y, z );
				if ( !m.vb.filled( i ) ) {
					continue;
				}
				const V3 p = m.vb.centre( x, y, z );
				float best = 1e9f;
				int in = 0;
				for ( const Seg &s : segs ) {
					const float t = gore::dot( p - s.a, s.d ), off = gore::len( p - s.a - s.d * t ), f = t / s.len;
					if ( f < s.t0 || f >= s.t1 || off > s.r || off >= best ) {
						continue;
					}
					best = off;
					in = s.first + std::min( s.n - 1, (int)( ( f - s.t0 ) / ( s.t1 - s.t0 ) * s.n ) );
				}
				m.sliceOf[i] = (uint8_t)in;
				if ( in ) {
					m.slices[in].cells++;
					m.slices[in].bone += m.vb.state[i] == gore::BONE;
				}
			}
		}
	}
}

// what goes into a model's voxel body once it is filled (MoHAA's meshes and RTCW's .mds alike): the
// skeleton and the organs, the skull if its head is part of it, and what is worked out once from it all
static void FinishModel( Model &mdl, const gore::Body &body, const int *parents, const int *flags, const char *names ) {
	Model &m = mdl;
	const int numBones = m.numBones;
	m.side.resize( numBones, 0 );
	for ( int i = 0; i < numBones; i++ ) {
		const char *nm = names + i * 32;
		m.side[i] = strstr( nm, " L " ) ? -1 : strstr( nm, " R " ) ? 1 : 0;
	}
	// the bones inside it: the skeleton's (Gore_SetSkeleton), and rods where it has none
	std::vector<uint8_t> covered( numBones, 0 );
	std::vector<uint8_t> organs;        // the cells inside each organ
	if ( !skelPieces.empty() && SkelBody( m, names, numBones, covered, organs ) == 0 ) {
		covered.assign( numBones, 0 );
	}
	for ( int i = 0; i < numBones; i++ ) {
		int p = parents[i];
		if ( p < 0 || p >= numBones || ( flags[i] & 1 ) || ( flags[p] & 1 ) || covered[i] || covered[p] ) {
			continue;
		}
		float r = BoneRadius( names + p * 32 );
		if ( r > 0 ) {
			m.vb.addBoneRod( ToV3( m.rest[p].t ) * METRES, ToV3( m.rest[i].t ) * METRES, r * INCH, (uint8_t)p );
		}
	}
	// the small of his back: the skeleton's spine is straight between hips and neck, his isn't, and
	// that part of it can lie outside him
	for ( int i = 0; i < numBones; i++ ) {
		const int p = parents[i];
		if ( p < 0 || p >= numBones || ( flags[i] & 1 ) || !strstr( names + i * 32, "Spine" ) ||
			 !( strstr( names + p * 32, "Spine" ) || strstr( names + p * 32, "Pelvis" ) ) ) {
			continue;
		}
		m.vb.addBoneRod( ToV3( m.rest[p].t ) * METRES, ToV3( m.rest[i].t ) * METRES, 0.019f, (uint8_t)p );
	}
	// the skull: a MoHAA head is part of the body. The skeleton's skull and jaw fitted to the
	// head's shape (as Brutally RealRTCW VR's head models get them), or without the skeleton a
	// shell of bone from just under the scalp to 2.5 cm in (the brains stay inside)
	{
		int head = BoneByName( names, numBones, "Bip01 Head" );
		m.headBone = head;
		m.leftOf = BoneByName( names, numBones, "Bip01 L UpperArm" );
		m.rightOf = BoneByName( names, numBones, "Bip01 R UpperArm" );
		if ( head >= 0 && head < 256 ) {
			std::vector<V3> hp;
			for ( size_t v = 0; v < body.pos.size(); v++ ) {
				if ( body.bone[v] == head ) {
					hp.push_back( body.pos[v] );
				}
			}
			// which way he faces: the head bone's own axes, whichever is up and whichever goes across him
			V3 frame[3] = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
			if ( m.leftOf >= 0 && m.rightOf >= 0 ) {
				const V3 left = gore::norm( ToV3( m.rest[m.leftOf].t ) - ToV3( m.rest[m.rightOf].t ) );
				V3 ax[3];
				for ( int k = 0; k < 3; k++ ) {
					ax[k] = Dir( m.rest[head], V3 { k == 0 ? 1.0f : 0.0f, k == 1 ? 1.0f : 0.0f, k == 2 ? 1.0f : 0.0f } );
				}
				int up = 0, over = 0;
				for ( int k = 1; k < 3; k++ ) {
					up = fabsf( ax[k].z ) > fabsf( ax[up].z ) ? k : up;
				}
				over = up == 0 ? 1 : 0;
				for ( int k = 0; k < 3; k++ ) {
					over = k != up && fabsf( gore::dot( ax[k], left ) ) > fabsf( gore::dot( ax[over], left ) ) ? k : over;
				}
				frame[2] = gore::norm( ax[up] * ( ax[up].z < 0 ? -1.0f : 1.0f ) );
				frame[1] = gore::norm( ax[over] * ( gore::dot( ax[over], left ) < 0 ? -1.0f : 1.0f ) );
				frame[0] = gore::norm( gore::cross( frame[1], frame[2] ) );
			}
			int skull = ( !skelPieces.empty() && hp.size() >= 20 ) ? SkelHead( m.vb, hp, 0.015f, frame, &m, &organs ) : 0;
			if ( skull < 200 ) {
				for ( size_t i = 0; i < m.vb.state.size(); i++ ) {
					float d = m.vb.depth[i] * m.vb.cell;
					if ( m.vb.boneOf[i] == head && m.vb.state[i] == gore::SOLID && d >= 0.006f && d <= 0.025f ) {
						m.vb.state[i] = gore::BONE;
					}
				}
			}
		}
	}
	if ( !organs.empty() ) {
		m.vb.organ = std::make_shared<const std::vector<uint8_t>>( std::move( organs ) );
	}
	MarkIslands( m );
	m.vb.dropLabels();
	MakeSlices( m, names );
	BuildSkinGrid( m );
	RunTopology( m );
}

static std::unique_ptr<Model> MakeMesh( const goreSurface_t *surfaces, int numSurfaces, const float *restPose, int numBones,
				   const int *parents, const int *flags, const char *names, float cell ) {
	if ( !surfaces || numSurfaces <= 0 || numSurfaces > VRG_MAX_SURFS || numBones <= 0 || numBones > MAX_BONES ) {
		return nullptr;
	}
	std::unique_ptr<Model> m( new Model );
	m->numBones = numBones;
	for ( int i = 0; i < numBones; i++ ) {
		m->rest.push_back( PoseBone( restPose, i ) );
		m->restInv.push_back( Inverse( m->rest.back() ) );
		m->parents.push_back( parents[i] );
		m->flags.push_back( flags[i] );
		char nm[33] = "";
		if ( names ) {
			memcpy( nm, names + i * 32, 32 );
			nm[32] = 0;
		}
		m->side.push_back( strstr( nm, " L " ) ? -1 : strstr( nm, " R " ) ? 1 : 0 );
	}

	gore::Body body;
	for ( int si = 0; si < numSurfaces; si++ ) {
		const goreSurface_t &gs = surfaces[si];
		Surf sf;
		sf.numVerts = gs.numVerts;
		sf.numTris = gs.numTriangles;
		sf.gear = gs.gear != 0;
		std::vector<uint8_t> vertBone;
		uint32_t first = (uint32_t)body.pos.size();
		if ( gs.numVerts < 0 || gs.numTriangles < 0 || ( gs.numVerts && ( !gs.weightFirst || !gs.weights ) ) ) {
			return nullptr;
		}
		for ( int j = 0; j < gs.numVerts; j++ ) {
			V3 p { 0, 0, 0 };
			float best = -1;
			int bone = 0;
			int w0 = gs.weightFirst[j], w1 = gs.weightFirst[j + 1];
			sf.wFirst.push_back( (int)sf.wts.size() );
			for ( int k = w0; k < w1; k++ ) {
				const goreWeight_t &w = gs.weights[k];
				if ( w.bone < 0 || w.bone >= numBones ) {
					return nullptr;
				}
				sf.wts.push_back( Surf::Wt { w.bone, w.weight, ToV3( w.offset ) } );
				p = p + Point( m->rest[w.bone], ToV3( w.offset ) ) * w.weight;
				if ( w.weight > best ) {
					best = w.weight;
					bone = w.bone;
				}
			}
			V3 n = w1 > w0 && gs.normals ? gore::norm( Dir( m->rest[gs.weights[w0].bone], ToV3( gs.normals + j * 3 ) ) ) : V3 { 0, 0, 1 };
			sf.xyz.push_back( p * METRES );
			sf.nrm.push_back( n );
			vertBone.push_back( (uint8_t)bone );
			if ( !sf.gear ) {
				body.pos.push_back( p * METRES );
				body.bone.push_back( (uint8_t)bone );
			}
		}
		sf.wFirst.push_back( (int)sf.wts.size() );
		for ( int t = 0; t < gs.numTriangles * 3; t++ ) {
			int v = gs.triangles[t];
			if ( v < 0 || v >= gs.numVerts ) {
				return nullptr;
			}
			sf.tri.push_back( v );
			if ( !sf.gear ) {
				body.idx.push_back( first + v );
			} else if ( t % 3 == 0 ) {
				sf.mainBone.push_back( vertBone[v] );
			}
		}
		m->surfs.push_back( std::move( sf ) );
	}
	if ( body.idx.empty() || !m->vb.build( body, cell * METRES ) ) {
		return nullptr;
	}
	FinishModel( *m, body, parents, flags, names );
	return m;
}

static int FreeModelSlot( void ) {
	for ( int i = 1; i <= MAX_MODELS; i++ ) {
		if ( !models[i] ) {
			return i;
		}
	}
	return 0;
}

int Gore_LoadMesh( const goreSurface_t *surfaces, int numSurfaces, const float *restPose, int numBones,
				   const int *parents, const int *flags, const char *names, float cell ) {
	const int slot = FreeModelSlot();
	if ( !slot ) {
		return 0;
	}
	models[slot] = MakeMesh( surfaces, numSurfaces, restPose, numBones, parents, flags, names, cell );
	return models[slot] ? slot : 0;
}

int Gore_LoadMeshBegin( const goreSurface_t *surfaces, int numSurfaces, const float *restPose, int numBones,
						const int *parents, const int *flags, const char *names, float cell ) {
	struct Copy {
		struct S { std::vector<int> tri, wFirst; std::vector<float> nrm; std::vector<goreWeight_t> wts; };
		std::vector<S> s;
		std::vector<goreSurface_t> gs;
		std::vector<float> rest;
		std::vector<int> parents, flags;
		std::vector<char> names;
	};
	if ( !surfaces || numSurfaces <= 0 || numSurfaces > VRG_MAX_SURFS || numBones <= 0 || numBones > MAX_BONES || !names ) {
		return 0;
	}
	auto c = std::make_shared<Copy>();
	c->s.resize( numSurfaces );
	c->gs.assign( surfaces, surfaces + numSurfaces );
	for ( int i = 0; i < numSurfaces; i++ ) {
		const goreSurface_t &g = surfaces[i];
		Copy::S &d = c->s[i];
		if ( g.numVerts < 0 || g.numTriangles < 0 || !g.weightFirst || !g.weights || !g.normals || !g.triangles ) {
			return 0;
		}
		d.tri.assign( g.triangles, g.triangles + g.numTriangles * 3 );
		d.nrm.assign( g.normals, g.normals + g.numVerts * 3 );
		d.wFirst.assign( g.weightFirst, g.weightFirst + g.numVerts + 1 );
		d.wts.assign( g.weights, g.weights + g.weightFirst[g.numVerts] );
		c->gs[i].triangles = d.tri.data();
		c->gs[i].normals = d.nrm.data();
		c->gs[i].weightFirst = d.wFirst.data();
		c->gs[i].weights = d.wts.data();
	}
	c->rest.assign( restPose, restPose + numBones * 12 );
	c->parents.assign( parents, parents + numBones );
	c->flags.assign( flags, flags + numBones );
	c->names.assign( names, names + numBones * 32 );
	Loading l;
	l.job = std::make_shared<Job>();
	l.made = std::make_shared<std::unique_ptr<Model>>();
	auto made = l.made;
	l.job->run = [c, made, numBones, cell] {
		*made = MakeMesh( c->gs.data(), (int)c->gs.size(), c->rest.data(), numBones, c->parents.data(), c->flags.data(), c->names.data(), cell );
	};
	loading.push_back( l );
	if ( async ) {
		loader.Add( l.job );
	} else {
		l.job->run();
		l.job->done = true;
	}
	return (int)loading.size();
}

int Gore_LoadDone( int job, int wait ) {
	if ( job < 1 || job > (int)loading.size() || !loading[job - 1].job ) {
		return -1;
	}
	Loading &l = loading[job - 1];
	if ( !l.job->done ) {
		if ( !wait ) {
			return 0;
		}
		loader.Wait( l.job );
	}
	const int slot = *l.made ? FreeModelSlot() : 0;
	if ( slot ) {
		models[slot] = std::move( *l.made );
	}
	l.job.reset();
	l.made.reset();
	return slot ? slot : -1;
}

static V3 LatLong( short n ) {
	float lat = ( ( n >> 8 ) & 255 ) * ( 2 * 3.14159265f / 255 ), lng = ( n & 255 ) * ( 2 * 3.14159265f / 255 );
	return { cosf( lat ) * sinf( lng ), sinf( lat ) * sinf( lng ), cosf( lng ) };
}

int Gore_LoadHead( const void *data, int size, float cell ) {
	const char *base = (const char *)data;
	int ident = size >= 4 ? *(const int *)data : 0, slot = 0, numSurfaces;
	const int MD3 = ( '3' << 24 ) + ( 'P' << 16 ) + ( 'D' << 8 ) + 'I', MDC = ( 'C' << 24 ) + ( 'P' << 16 ) + ( 'D' << 8 ) + 'I';
	const char *surf;

	if ( ident == MD3 && size >= (int)sizeof( Md3Header ) ) {
		numSurfaces = ( (const Md3Header *)data )->numSurfaces;
		surf = base + ( (const Md3Header *)data )->ofsSurfaces;
	} else if ( ident == MDC && size >= (int)sizeof( MdcHeader ) ) {
		numSurfaces = ( (const MdcHeader *)data )->numSurfaces;
		surf = base + ( (const MdcHeader *)data )->ofsSurfaces;
	} else {
		return 0;
	}
	if ( numSurfaces <= 0 || numSurfaces > VRG_MAX_SURFS ) {
		return 0;
	}
	for ( int i = 1; i <= MAX_MODELS; i++ ) {
		if ( !models[i] ) {
			slot = i;
			break;
		}
	}
	if ( !slot ) {
		return 0;
	}
	std::unique_ptr<Model> m( new Model );
	m->head = true;
	m->numBones = 1;
	Xf id = { { 1, 0, 0, 0, 1, 0, 0, 0, 1 }, { 0, 0, 0 } };
	m->rest.push_back( id );
	m->restInv.push_back( id );
	m->parents.push_back( -1 );
	m->flags.push_back( 0 );

	gore::Body body;
	for ( int si = 0; si < numSurfaces; si++ ) {
		if ( surf < base || surf + sizeof( MdcSurface ) > base + size ) {
			return 0;
		}
		Surf sf;
		int numVerts, numTris, ofsTris, ofsEnd;
		const Md3XyzNormal *xyz;
		const unsigned *comp = nullptr;
		if ( ident == MD3 ) {
			const Md3Surface *s = (const Md3Surface *)surf;
			numVerts = s->numVerts; numTris = s->numTriangles; ofsTris = s->ofsTriangles; ofsEnd = s->ofsEnd;
			xyz = (const Md3XyzNormal *)( surf + s->ofsXyzNormals );       // frame 0
		} else {
			const MdcSurface *s = (const MdcSurface *)surf;
			numVerts = s->numVerts; numTris = s->numTriangles; ofsTris = s->ofsTriangles; ofsEnd = s->ofsEnd;
			short baseFrame = ( (const short *)( surf + s->ofsFrameBaseFrames ) )[0];
			short compFrame = ( (const short *)( surf + s->ofsFrameCompFrames ) )[0];
			xyz = (const Md3XyzNormal *)( surf + s->ofsXyzNormals ) + baseFrame * numVerts;
			if ( compFrame >= 0 ) {
				comp = (const unsigned *)( surf + s->ofsXyzCompressed ) + compFrame * numVerts;
			}
		}
		if ( (const char *)( xyz + numVerts ) > base + size || surf + ofsTris + numTris * 12 > base + size ) {
			return 0;
		}
		sf.numVerts = numVerts;
		sf.numTris = numTris;
		uint32_t first = (uint32_t)body.pos.size();
		for ( int j = 0; j < numVerts; j++ ) {
			V3 p { xyz[j].xyz[0] / 64.0f, xyz[j].xyz[1] / 64.0f, xyz[j].xyz[2] / 64.0f };
			if ( comp ) {       // tr_local.h R_MDC_DecodeXyzCompressed
				unsigned o = comp[j];
				p = p + V3 { ( (float)( o & 255 ) - 127.0f ) * 0.05f, ( (float)( ( o >> 8 ) & 255 ) - 127.0f ) * 0.05f,
							 ( (float)( ( o >> 16 ) & 255 ) - 127.0f ) * 0.05f };
			}
			sf.xyz.push_back( p * METRES );
			sf.nrm.push_back( LatLong( xyz[j].normal ) );
			sf.wFirst.push_back( j );
			sf.wts.push_back( Surf::Wt { 0, 1.0f, p } );
			body.pos.push_back( p * METRES );
			body.bone.push_back( 0 );
		}
		sf.wFirst.push_back( numVerts );
		const int *tri = (const int *)( surf + ofsTris );
		for ( int t = 0; t < numTris * 3; t++ ) {
			if ( tri[t] < 0 || tri[t] >= numVerts ) {
				return 0;
			}
			sf.tri.push_back( tri[t] );
			body.idx.push_back( first + tri[t] );
		}
		m->surfs.push_back( std::move( sf ) );
		surf += ofsEnd;
	}
	if ( !m->vb.build( body, cell * METRES ) ) {
		return 0;
	}
	// the skull: the skeleton's skull and jaw, or a shell from just under the scalp to 2.5 cm in
	// (the bones themselves too, and the brain in them: a head model is X forward, Y left, Z up)
	static const V3 frame[3] = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
	std::vector<uint8_t> organs;
	m->headBone = 0;
	m->side.assign( 1, 0 );
	int skullCells = skelPieces.empty() || body.pos.empty() ? 0 : SkelHead( m->vb, body.pos, 0.006f, frame, m.get(), &organs );
	if ( !organs.empty() ) {
		m->vb.organ = std::make_shared<const std::vector<uint8_t>>( std::move( organs ) );
	}
	for ( size_t i = 0; i < m->vb.state.size() && skullCells < 200; i++ ) {
		float d = m->vb.depth[i] * m->vb.cell;
		if ( m->vb.state[i] == gore::SOLID && d >= 0.006f && d <= 0.025f ) {
			m->vb.state[i] = gore::BONE;
		}
	}
	MarkIslands( *m );
	models[slot] = std::move( m );
	return slot;
}

void Gore_ModelCentre( int model, float out[3] ) {
	Model *m = GetModel( model );
	out[0] = out[1] = out[2] = 0;
	if ( m ) {
		const gore::VoxelBody &vb = m->vb;
		V3 c = ( vb.origin + V3 { vb.nx * 0.5f, vb.ny * 0.5f, vb.nz * 0.5f } * vb.cell ) * ( 1.0f / METRES );
		memcpy( out, &c, sizeof( float ) * 3 );
	}
}

int Gore_NewBody( int model ) {
	Model *m = GetModel( model );
	int slot = NewBodySlot();
	if ( !m || !slot ) {
		return 0;
	}
	bodies[slot].reset( new Body );
	bodies[slot]->model = model;
	bodies[slot]->vb = m->vb;
	if ( !m->boneT.empty() ) {
		bodies[slot]->vb.noBone = true;
	}
	for ( const Model::Slice &s : m->slices ) {
		bodies[slot]->left.push_back( s.cells );
		bodies[slot]->hurt.push_back( 0 );
		bodies[slot]->leftBone.push_back( s.bone );
	}
	return slot;
}

void Gore_FreeBody( int body ) {
	if ( GetBody( body ) ) {
		bodies[body].reset();
	}
}

int Gore_BodyModel( int body ) {
	Body *b = GetBody( body );
	return b ? b->model : 0;
}

int Gore_BodiesInUse( void ) {
	int n = 0;
	for ( auto &b : bodies ) {
		n += b ? 1 : 0;
	}
	return n;
}

// what has just been taken out of him, off his limbs' slices
static void Took( Body &b, const Model &m ) {
	b.carves++;
	for ( int i : b.vb.removed ) {
		const int s = i < (int)m.sliceOf.size() ? m.sliceOf[i] : 0;
		if ( s && s < (int)b.left.size() ) {
			b.left[s]--;
		}
	}
	b.vb.removed.clear();
}

static int Shoot( int body, const float *pose, const float point[3], const float dir[3],
				  float radiusIn, float radiusOut, float energy, bool small, goreShot_t *out );

int Gore_Shot( int body, const float *pose, const float point[3], const float dir[3],
			   float radiusIn, float radiusOut, float energy, goreShot_t *out ) {
	return Shoot( body, pose, point, dir, radiusIn, radiusOut, energy, false, out );
}

int Gore_ShotSmall( int body, const float *pose, const float point[3], const float dir[3],
					float radius, float energy, goreShot_t *out ) {
	return Shoot( body, pose, point, dir, radius, radius, energy, true, out );
}

static int Shoot( int body, const float *pose, const float point[3], const float dir[3],
				  float radiusIn, float radiusOut, float energy, bool small, goreShot_t *out ) {
	Body *b = GetBody( body );
	Model *m = b ? GetModel( b->model ) : nullptr;
	goreShot_t res;

	memset( &res, 0, sizeof( res ) );
	if ( out ) {
		*out = res;
	}
	if ( !m || !pose || b->piece ) {
		return 0;
	}
	// the limb it hit: the bone segment nearest the point, moving with the parent bone
	V3 p = ToV3( point ), d = gore::norm( ToV3( dir ) );
	int bone = -1, child = -1;
	float best = 1e9f;
	for ( int i = 0; i < m->numBones; i++ ) {
		int pa = m->parents[i];
		if ( pa < 0 || ( m->flags[i] & 1 ) || ( m->flags[pa] & 1 ) ) {
			continue;
		}
		float dist = SegDist( p, ToV3( pose + pa * 12 + 9 ), ToV3( pose + i * 12 + 9 ) );
		if ( dist < best ) {
			best = dist;
			bone = pa;
			child = i;
		}
	}
	if ( m->numBones == 1 ) {
		bone = child = 0;   // rigid
	}
	if ( bone < 0 ) {
		return 0;
	}
	Xf toRest = Mul( m->rest[bone], Inverse( PoseBone( pose, bone ) ) );
	Xf toPose = Inverse( toRest );
	V3 pr = Point( toRest, p ) * METRES, dr = gore::norm( Dir( toRest, d ) );
	const float back = 0.35f;       // start outside the body
	V3 entry = pr - dr * back;
	b->vb.removed.clear();
	gore::Wound w = b->vb.carve( entry, dr, radiusIn, radiusOut, energy, small );
	if ( !w.cellsRemoved ) {
		// it missed the drawn body (hit boxes are bigger): aimed at the bone it passed, if close
		V3 a = ToV3( m->rest[bone].t ) * METRES, c = ToV3( m->rest[child].t ) * METRES;
		if ( m->numBones == 1 ) {       // a head: aimed at its middle
			a = c = b->vb.origin + V3 { b->vb.nx * 0.5f, b->vb.ny * 0.5f, b->vb.nz * 0.5f } * b->vb.cell;
		}
		float t;
		V3 onRay = pr + dr * gore::dot( a - pr, dr );
		SegDist( onRay, a, c, &t );
		V3 onBone = a + ( c - a ) * t;
		V3 off = onBone - pr;
		off = off - dr * gore::dot( off, dr );
		if ( gore::len( off ) > 0.08f ) {
			return 0;
		}
		entry = entry + off;
		w = b->vb.carve( entry, dr, radiusIn, radiusOut, energy, small );
		if ( !w.cellsRemoved ) {
			return 0;
		}
	}
	b->dirty = true;
	{
		// through the bones too: no narrower than can be seen, and out of a skull wider than in
		const bool skull = skullOpens && bone == m->headBone;
		Body::Bore h = { entry + w.dir * w.start, w.dir, w.length + b->vb.cell * 0.5f, std::max( radiusIn, 0.0045f ),
						 std::max( w.exited ? radiusOut * ( skull ? 1.6f : 1.0f ) : radiusIn, 0.0045f ), (unsigned)b->carves * 31u + 7u };
		if ( b->bores.size() >= 96 ) {
			b->bores.erase( b->bores.begin() );
		}
		b->bores.push_back( h );
	}
	for ( int i : b->vb.removed ) {     // (which of them were bone: the slices' own count)
		const int s = i < (int)m->sliceOf.size() ? m->sliceOf[i] : 0;
		if ( s && s < (int)b->leftBone.size() && m->vb.state[i] == gore::BONE ) {
			b->leftBone[s]--;
		}
	}
	// what it did to the limb there: holes that miss each other by a finger never add up to a cut,
	// so the hits do. About eleven of a submachine gun's in the one place, five of a rifle's, two
	// loads of shot, one of a heavy gun's; a thigh takes half as many again.
	{
		int in[256] = { 0 }, most = 0;
		for ( int i : b->vb.removed ) {
			const int s = i < (int)m->sliceOf.size() ? m->sliceOf[i] : 0;
			if ( s && ++in[s] > in[most] ) {
				most = s;
			}
		}
		if ( most && most < (int)b->hurt.size() ) {
			const Model::Slice &at = m->slices[most];
			const float much = ( small ? energy * 0.3f : energy * energy * 0.55f ) * ( at.cells > 260 ? 0.67f : 1.0f );
			for ( int s = std::max( 1, most - 2 ); s <= most + 2 && s < (int)b->hurt.size(); s++ ) {
				if ( m->slices[s].from == at.from ) {
					b->hurt[s] += much;
				}
			}
		}
	}
	Took( *b, *m );

	res.cells = w.cellsRemoved;
	res.boneCells = w.boneCellsHit;
	res.exited = w.exited;
	res.length = w.length / METRES;
	// where the skin was met: the first voxel along the path that isn't outside the body
	float t0 = back;
	for ( float t = 0; t < back + 0.05f; t += b->vb.cell * 0.5f ) {
		V3 q = entry + dr * t;
		int x = (int)floorf( ( q.x - b->vb.origin.x ) / b->vb.cell ), y = (int)floorf( ( q.y - b->vb.origin.y ) / b->vb.cell ),
			z = (int)floorf( ( q.z - b->vb.origin.z ) / b->vb.cell );
		if ( b->vb.in( x, y, z ) && b->vb.state[b->vb.id( x, y, z )] != gore::EMPTY ) {
			t0 = t;
			break;
		}
	}
	V3 r0 = ( entry + dr * t0 ) * ( 1.0f / METRES ), r1 = ( entry + dr * ( t0 + w.length ) ) * ( 1.0f / METRES );
	V3 e0 = Point( toPose, r0 ), e1 = Point( toPose, r1 );
	memcpy( res.entry, &e0, sizeof( res.entry ) );
	memcpy( res.exit, &e1, sizeof( res.exit ) );
	res.bone = bone;
	memcpy( res.restEntry, &r0, sizeof( res.restEntry ) );
	memcpy( res.restExit, &r1, sizeof( res.restExit ) );
	memcpy( res.restDir, &dr, sizeof( res.restDir ) );
	if ( out ) {
		*out = res;
	}
	return res.cells;
}

// where a bullet would meet the skin and leave the body again, as Gore_Shot finds it, without
// opening anything (the blood alone, with the voxel gore off: a coarse body only to aim with)
int Gore_Probe( int body, const float *pose, const float point[3], const float dir[3], goreShot_t *out ) {
	Body *b = GetBody( body );
	Model *m = b ? GetModel( b->model ) : nullptr;
	goreShot_t res;

	memset( &res, 0, sizeof( res ) );
	if ( out ) {
		*out = res;
	}
	if ( !m || !pose || b->piece ) {
		return 0;
	}
	V3 p = ToV3( point ), d = gore::norm( ToV3( dir ) );
	int bone = -1, child = -1;
	float best = 1e9f;
	for ( int i = 0; i < m->numBones; i++ ) {
		int pa = m->parents[i];
		if ( pa < 0 || ( m->flags[i] & 1 ) || ( m->flags[pa] & 1 ) ) {
			continue;
		}
		float dist = SegDist( p, ToV3( pose + pa * 12 + 9 ), ToV3( pose + i * 12 + 9 ) );
		if ( dist < best ) {
			best = dist;
			bone = pa;
			child = i;
		}
	}
	if ( m->numBones == 1 ) {
		bone = child = 0;
	}
	if ( bone < 0 ) {
		return 0;
	}
	Xf toRest = Mul( m->rest[bone], Inverse( PoseBone( pose, bone ) ) );
	Xf toPose = Inverse( toRest );
	V3 pr = Point( toRest, p ) * METRES, dr = gore::norm( Dir( toRest, d ) );
	const float back = 0.35f, reach = 0.8f, step = b->vb.cell * 0.5f;
	auto solid = [&]( V3 q ) {
		int x = (int)floorf( ( q.x - b->vb.origin.x ) / b->vb.cell ), y = (int)floorf( ( q.y - b->vb.origin.y ) / b->vb.cell ),
			z = (int)floorf( ( q.z - b->vb.origin.z ) / b->vb.cell );
		return b->vb.in( x, y, z ) && b->vb.state[b->vb.id( x, y, z )] != gore::EMPTY;
	};
	auto walk = [&]( V3 from, float &tIn, float &tOut ) {
		tIn = -1;
		tOut = -1;
		for ( float t = 0; t < back + reach; t += step ) {
			bool s = solid( from + dr * t );
			if ( tIn < 0 && s ) {
				tIn = t;
			} else if ( tIn >= 0 && !s ) {
				tOut = t;
				break;
			}
		}
		return tIn >= 0;
	};
	V3 entry = pr - dr * back;
	float tIn, tOut;
	if ( !walk( entry, tIn, tOut ) ) {
		// it missed the drawn body (hit boxes are bigger): aimed at the bone it passed, if close
		V3 a = ToV3( m->rest[bone].t ) * METRES, c = ToV3( m->rest[child].t ) * METRES;
		if ( m->numBones == 1 ) {
			a = c = b->vb.origin + V3 { b->vb.nx * 0.5f, b->vb.ny * 0.5f, b->vb.nz * 0.5f } * b->vb.cell;
		}
		float t;
		V3 onRay = pr + dr * gore::dot( a - pr, dr );
		SegDist( onRay, a, c, &t );
		V3 off = ( a + ( c - a ) * t ) - pr;
		off = off - dr * gore::dot( off, dr );
		if ( gore::len( off ) > 0.08f ) {
			return 0;
		}
		entry = entry + off;
		if ( !walk( entry, tIn, tOut ) ) {
			return 0;
		}
	}
	res.cells = 1;
	res.exited = tOut > 0;
	res.length = ( ( tOut > 0 ? tOut : tIn ) - tIn ) / METRES;
	V3 r0 = ( entry + dr * tIn ) * ( 1.0f / METRES ), r1 = ( entry + dr * ( tOut > 0 ? tOut : tIn ) ) * ( 1.0f / METRES );
	V3 e0 = Point( toPose, r0 ), e1 = Point( toPose, r1 );
	memcpy( res.entry, &e0, sizeof( res.entry ) );
	memcpy( res.exit, &e1, sizeof( res.exit ) );
	res.bone = bone;
	memcpy( res.restEntry, &r0, sizeof( res.restEntry ) );
	memcpy( res.restExit, &r1, sizeof( res.restExit ) );
	memcpy( res.restDir, &dr, sizeof( res.restDir ) );
	if ( out ) {
		*out = res;
	}
	return 1;
}

int Gore_Blast( int body, const float *pose, const float origin[3], float depth, unsigned seed ) {
	return Gore_BlastAt( body, pose, origin, depth, seed, nullptr );
}

int Gore_BlastAt( int body, const float *pose, const float origin[3], float depth, unsigned seed, float at[3] ) {
	Body *b = GetBody( body );
	Model *m = b ? GetModel( b->model ) : nullptr;
	if ( !m || !pose || b->piece || ( m->numBones < 2 && !m->head ) || depth <= 0 ) {
		return 0;
	}
	gore::VoxelBody &vb = b->vb;
	const V3 from = ToV3( origin );
	const int nb = m->numBones;
	// each bone: which way the blast is from it (the rest pose), the line its flesh is round, and
	// how much of the depth it gets
	struct Part { V3 a, c, d; float much; bool head; float far; };
	float nearest = 1e9f;
	std::vector<Part> part( nb );
	const int head = m->headBone;
	std::vector<V3> &mid = m->partMid;      // (the same for every body of the model: once)
	std::vector<int> &num = m->partNum;
	const bool first = num.empty();
	if ( first ) {
		mid.assign( nb, V3 { 0, 0, 0 } );
		num.assign( nb, 0 );
	}
	for ( int z = 0; first && z < vb.nz; z++ ) {
		for ( int y = 0; y < vb.ny; y++ ) {
			for ( int x = 0; x < vb.nx; x++ ) {
				const int i = vb.id( x, y, z );
				if ( m->vb.filled( i ) && vb.boneOf[i] < nb ) {
					mid[vb.boneOf[i]] = mid[vb.boneOf[i]] + vb.centre( x, y, z );
					num[vb.boneOf[i]]++;
				}
			}
		}
	}
	for ( int i = 0; i < nb; i++ ) {
		Part &p = part[i];
		int child = -1;
		for ( int j = 0; j < nb && child < 0; j++ ) {
			if ( m->parents[j] == i && !( m->flags[j] & 1 ) && gore::len( ToV3( m->rest[j].t ) - ToV3( m->rest[i].t ) ) * METRES > 0.03f ) {
				child = j;
			}
		}
		p.a = ToV3( m->rest[i].t ) * METRES;
		p.c = child >= 0 ? ToV3( m->rest[child].t ) * METRES : p.a;
		if ( first && num[i] ) {
			mid[i] = mid[i] * ( 1.0f / num[i] );
		}
		p.head = i == head;
		if ( p.head || ( m->side[i] == 0 && num[i] ) ) {
			// the head, and the trunk (its line up the middle of it, not down the spine)
			const V3 along = p.head ? V3 { 0, 0, 0 } : p.c - p.a;
			p.a = mid[i] - along * 0.5f;
			p.c = mid[i] + along * 0.5f;
		}
		p.much = p.head ? 0.9f : m->side[i] == 0 ? 1.0f : 0.55f;
		const V3 at = Point( Mul( m->rest[i], Inverse( PoseBone( pose, i ) ) ), from ) * METRES;
		p.d = gore::norm( at - ( p.a + p.c ) * 0.5f );
		p.far = gore::len( at - ( p.a + p.c ) * 0.5f );
		if ( num[i] ) {
			nearest = std::min( nearest, p.far );
		}
	}
	// where it caught him: one place, the skin nearest it or (the further off it was, the more by
	// chance) some other of the side he had to it. The wound is round that, and nowhere else.
	std::vector<Xf> toPose( nb );
	for ( int i = 0; i < nb; i++ ) {
		toPose[i] = Mul( PoseBone( pose, i ), m->restInv[i] );
	}
	const V3 blast = from * METRES;
	auto Posed = [&]( V3 p, int bone ) { return Point( toPose[bone], p * ( 1.0f / METRES ) ) * METRES; };
	const float chance = std::max( 0.05f, std::min( 0.5f, ( nearest - 0.25f ) * 0.4f ) );
	V3 centre { 0, 0, 0 };
	float least = 1e9f;
	for ( int z = 0; z < vb.nz; z++ ) {
		for ( int y = 0; y < vb.ny; y++ ) {
			for ( int x = ( y + z ) & 1; x < vb.nx; x += 2 ) {
				const int i = vb.id( x, y, z );
				if ( vb.state[i] != gore::SOLID || vb.depth[i] != 0 || vb.boneOf[i] >= nb ) {
					continue;
				}
				const V3 q = Posed( vb.centre( x, y, z ), vb.boneOf[i] );
				const float d = gore::len( q - blast );
				if ( d >= least + 0.01f ) {
					continue;
				}
				const float score = d + chance * Ragged( q * ( 1.0f / 0.3f ), seed + 31 );
				if ( score < least ) {
					least = score;
					centre = q;
				}
			}
		}
	}
	if ( least > 1e8f ) {
		return 0;
	}
	if ( at ) {
		const V3 c = centre * ( 1.0f / METRES );
		memcpy( at, &c, sizeof( float ) * 3 );
	}
	const float reach = 0.065f + 2.3f * std::min( depth, 0.06f );       // (from a hand across to two)
	if ( head >= 0 && head < nb ) {     // one side of the face more than the other
		const int l = m->leftOf >= 0 ? m->leftOf : head, r = m->rightOf >= 0 ? m->rightOf : head;
		const V3 left = gore::norm( ToV3( m->rest[l].t ) - ToV3( m->rest[r].t ) );
		part[head].d = gore::norm( part[head].d + left * ( ( seed & 1 ) ? 0.9f : -0.9f ) );
	}
	int cells = 0;
	vb.removed.clear();
	for ( int z = 0; z < vb.nz; z++ ) {
		for ( int y = 0; y < vb.ny; y++ ) {
			for ( int x = 0; x < vb.nx; x++ ) {
				const int i = vb.id( x, y, z );
				if ( vb.state[i] != gore::SOLID || vb.boneOf[i] >= nb || vb.depth[i] * vb.cell > depth * 1.7f || vb.organAt( i ) ) {
					continue;
				}
				const Part &pt = part[vb.boneOf[i]];
				const V3 p = vb.centre( x, y, z );
				const float away = gore::len( Posed( p, vb.boneOf[i] ) - centre );
				if ( away > reach * 1.35f ) {
					continue;
				}
				const V3 e = pt.c - pt.a;
				const float ee = gore::dot( e, e ), t = ee > 1e-8f ? std::max( 0.0f, std::min( 1.0f, gore::dot( p - pt.a, e ) / ee ) ) : 0;
				const float face = gore::dot( gore::norm( p - ( pt.a + e * t ) ), pt.d );
				const float n = Ragged( p * ( 1.0f / 0.06f ), seed ) * 0.75f + Ragged( p * ( 1.0f / 0.025f ), seed + 7 ) * 0.25f;
				const float side = std::max( 0.0f, std::min( 1.0f, pt.head ? ( face * 2.5f + ( n - 0.5f ) * 1.2f > 0 ? 1.0f : 0.0f ) : ( face + 0.35f ) / 0.5f ) );
				// deepest in the middle, its edge torn in and out
				const float in = std::max( 0.0f, std::min( 1.0f, ( 1.0f - away / ( reach * ( 0.6f + 0.75f * n ) ) ) * 2.5f ) );
				// (his face down to the skull, not the brains behind it)
				const float deep = pt.head ? ( in > 0 ? side * std::min( 0.042f, depth * 1.6f ) : 0.0f )
										   : std::max( 0.016f, depth ) * 1.35f * ( m->side[vb.boneOf[i]] ? 0.8f : 1.0f ) * side * in;
				// (torn open or not at all: a scrape a cell deep only speckled him)
				if ( deep > 0.012f && vb.depth[i] * vb.cell < deep ) {
					vb.state[i] = gore::CARVED;
					vb.removed.push_back( i );
					cells++;
				}
			}
		}
	}
	// no crumbs left hanging in the air: flesh with almost nothing round it goes too
	for ( int pass = 0; pass < 6; pass++ ) {
		std::vector<int> crumbs;
		const int step[3] = { 1, vb.nx, vb.nx * vb.ny };
		for ( int z = 1; z < vb.nz - 1; z++ ) {
			for ( int y = 1; y < vb.ny - 1; y++ ) {
				for ( int x = 1; x < vb.nx - 1; x++ ) {
					const int i = vb.id( x, y, z );
					if ( vb.state[i] != gore::SOLID || vb.organAt( i ) ) {
						continue;
					}
					int held = 0, torn = 0;
					if ( vb.state[i - 1] != gore::CARVED && vb.state[i + 1] != gore::CARVED && vb.state[i - step[1]] != gore::CARVED &&
						 vb.state[i + step[1]] != gore::CARVED && vb.state[i - step[2]] != gore::CARVED && vb.state[i + step[2]] != gore::CARVED ) {
						continue;
					}
					for ( int k = 0; k < 3; k++ ) {
						if ( vb.boneOf[i] == head ) {       // (on a skull, only flesh holds flesh: no scraps stuck to the nose)
							held += ( vb.state[i - step[k]] == gore::SOLID ) + ( vb.state[i + step[k]] == gore::SOLID );
						} else {
							held += vb.filled( i - step[k] ) + vb.filled( i + step[k] );
						}
						torn += ( vb.state[i - step[k]] == gore::CARVED ) + ( vb.state[i + step[k]] == gore::CARVED );
					}
					if ( torn && held <= 2 ) {
						crumbs.push_back( i );
					}
				}
			}
		}
		if ( crumbs.empty() ) {
			break;
		}
		for ( int i : crumbs ) {
			vb.state[i] = gore::CARVED;
			vb.removed.push_back( i );
		}
	}
	// and a few splinters, close round it
	{
		const std::vector<uint8_t> was = vb.state;
		std::vector<int> skin;
		for ( size_t i = 0; i < vb.state.size(); i++ ) {
			if ( vb.state[i] == gore::SOLID && vb.depth[i] == 0 && vb.boneOf[i] < nb ) {
				skin.push_back( (int)i );
			}
		}
		unsigned rnd = seed * 747796405u + 1;
		auto next = [&]() {
			rnd = rnd * 1664525u + 1013904223u;
			return ( rnd >> 8 ) / 16777216.0f;
		};
		int left = 3 + (int)( std::min( depth, 0.06f ) * 110.0f );
		for ( int tries = 0; tries < 4000 && left > 0 && !skin.empty(); tries++ ) {
			const int i = skin[std::min( skin.size() - 1, (size_t)( next() * skin.size() ) )];
			const Part &pt = part[vb.boneOf[i]];
			const V3 p = vb.centre( i % vb.nx, ( i / vb.nx ) % vb.ny, i / ( vb.nx * vb.ny ) ), e = pt.c - pt.a;
			const float ee = gore::dot( e, e ), t = ee > 1e-8f ? std::max( 0.0f, std::min( 1.0f, gore::dot( p - pt.a, e ) / ee ) ) : 0;
			const float roll = next(), wide = next(), in = next();
			if ( vb.state[i] != gore::SOLID || gore::dot( gore::norm( p - ( pt.a + e * t ) ), pt.d ) < 0.25f ||
				 roll < gore::len( Posed( p, vb.boneOf[i] ) - centre ) / ( reach * 2.2f ) ) {
				continue;
			}
			const float r = 0.004f + 0.007f * wide * wide;
			vb.carve( p + pt.d * 0.02f, pt.d * -1.0f, r, r, 0.015f + 0.04f * in, true );
			left--;
		}
		// (splinters scar flesh: the bones, the skull above all, stay whole)
		size_t kept = 0;
		for ( int i : vb.removed ) {
			if ( was[i] == gore::BONE ) {
				vb.state[i] = gore::BONE;
			} else {
				vb.removed[kept++] = i;
			}
		}
		vb.removed.resize( kept );
		cells = (int)kept;
	}
	Took( *b, *m );
	b->dirty |= cells > 0;
	return cells;
}

int Gore_WeakLimbs( int body ) {
	Body *b = GetBody( body );
	Model *m = b ? GetModel( b->model ) : nullptr;
	int cut = 0;
	if ( !m || b->piece ) {
		return 0;
	}
	for ( size_t s = 1; s < m->slices.size() && s < b->left.size(); s++ ) {
		const Model::Slice &sl = m->slices[s];
		if ( sl.cells < 20 || b->left[s] <= 0 || b->left[s] >= sl.cells ) {
			continue;
		}
		const float still = (float)b->left[s] / sl.cells;
		// (more than half gone; or the bone shot through, and a third of the flesh)
		if ( still > 0.45f && b->hurt[s] < 1.0f && !( sl.bone > 3 && b->leftBone[s] * 5 < sl.bone && still < 0.68f ) ) {
			continue;
		}
		Gore_Chop( body, sl.from, sl.to, sl.t, 0.16f / METRES );
		for ( size_t o = 1; o < m->slices.size() && o < b->left.size(); o++ ) {
			if ( m->slices[o].from == sl.from ) {
				b->hurt[o] = 0;
				b->left[o] = 0;         // (that limb is done)
			}
		}
		cut++;
	}
	return cut;
}

// the bone segment (bone to child) nearest a point of the pose, as Gore_Shot picks it
static bool NearBone( Model *m, const float *pose, V3 p, int &bone, int &child ) {
	float best = 1e9f;
	bone = child = -1;
	for ( int i = 0; i < m->numBones; i++ ) {
		int pa = m->parents[i];
		if ( pa < 0 || ( m->flags[i] & 1 ) || ( m->flags[pa] & 1 ) ) {
			continue;
		}
		float dist = SegDist( p, ToV3( pose + pa * 12 + 9 ), ToV3( pose + i * 12 + 9 ) );
		if ( dist < best ) {
			best = dist;
			bone = pa;
			child = i;
		}
	}
	return bone >= 0;
}

int Gore_NearBone( int body, const float *pose, const float point[3] ) {
	Body *b = GetBody( body );
	Model *m = b ? GetModel( b->model ) : nullptr;
	int bone, child;
	if ( !m || !pose || m->numBones <= 1 || !NearBone( m, pose, ToV3( point ), bone, child ) ) {
		return -1;
	}
	return bone;
}

// the first voxel still there along a path (metres, rest pose), of those ok passes
} // extern "C"
template <class F> static bool FirstCell( const gore::VoxelBody &vb, V3 from, V3 d, float far, F ok, V3 &hit ) {
	for ( float t = 0; t < far; t += vb.cell * 0.5f ) {
		V3 q = from + d * t;
		int x = (int)floorf( ( q.x - vb.origin.x ) / vb.cell ), y = (int)floorf( ( q.y - vb.origin.y ) / vb.cell ),
			z = (int)floorf( ( q.z - vb.origin.z ) / vb.cell );
		if ( vb.in( x, y, z ) && vb.filled( vb.id( x, y, z ) ) && ok( vb.centre( x, y, z ) ) ) {
			hit = vb.centre( x, y, z );
			return true;
		}
	}
	return false;
}
extern "C" {

int Gore_Slice( int body, const float *pose, const float point[3], const float dir[3],
				float limbRadius, float reach, float roll, goreShot_t *out, int *through ) {
	Body *b = GetBody( body );
	Model *m = b ? GetModel( b->model ) : nullptr;
	goreShot_t res;
	int bone, child, cells = 0, boneCells = 0;

	memset( &res, 0, sizeof( res ) );
	if ( out ) {
		*out = res;
	}
	if ( through ) {
		*through = 0;
	}
	if ( !m || !pose || b->piece || m->numBones <= 1 || !NearBone( m, pose, ToV3( point ), bone, child ) ) {
		return 0;
	}
	gore::VoxelBody &vb = b->vb;
	Xf toRest = Mul( m->rest[bone], Inverse( PoseBone( pose, bone ) ) );
	Xf toPose = Inverse( toRest );
	V3 pr = Point( toRest, ToV3( point ) ) * METRES, dr = gore::norm( Dir( toRest, gore::norm( ToV3( dir ) ) ) );
	V3 a = ToV3( m->rest[bone].t ) * METRES, c = ToV3( m->rest[child].t ) * METRES;
	V3 axis = gore::norm( c - a ), h;
	float L = gore::len( c - a );
	const float back = 0.35f;

	if ( limbRadius > 0 ) {
		// across the limb: a thin slab square to it, as much of it as the blade reaches from
		// where it meets what's left. The next blow nearby goes on in the same cut.
		float along = gore::dot( pr - a, axis ), R = limbRadius * METRES, half = vb.cell;
		if ( L < 0.01f ) {
			return 0;
		}
		along = along < 0 ? 0 : ( along > L ? L : along );
		if ( b->sliceBone == bone && fabsf( along - b->sliceAlong ) < 3.0f * INCH ) {
			along = b->sliceAlong;
		}
		auto slab = [&]( V3 q ) {
			V3 d = q - a;
			float al = gore::dot( d, axis );
			return fabsf( al - along ) <= half && gore::len( d - axis * al ) <= R;
		};
		V3 mid = a + axis * along;
		V3 pp = pr + axis * ( along - gore::dot( pr - a, axis ) );
		V3 dp = dr - axis * gore::dot( dr, axis );
		if ( gore::len( dp ) < 0.3f ) {
			dp = mid - pp;      // (stabbed along the limb: in from the side it was hit on)
		}
		dp = gore::norm( dp );
		if ( gore::len( dp ) < 0.5f ) {
			return 0;
		}
		if ( !FirstCell( vb, pp - dp * back, dp, back + 0.4f, slab, h ) &&
			 !FirstCell( vb, mid - dp * back, dp, back + 0.4f, slab, h ) ) {
			return 0;
		}
		float r = reach * METRES;
		bool left = false;
		for ( int z = 0; z < vb.nz; z++ ) {
			for ( int y = 0; y < vb.ny; y++ ) {
				for ( int x = 0; x < vb.nx; x++ ) {
					int i = vb.id( x, y, z );
					if ( !vb.filled( i ) ) {
						continue;
					}
					V3 q = vb.centre( x, y, z );
					if ( !slab( q ) ) {
						continue;
					}
					if ( gore::len( q - h ) > r ) {
						left = true;
						continue;
					}
					boneCells += vb.state[i] == gore::BONE;
					vb.state[i] = gore::CARVED;
					cells++;
				}
			}
		}
		b->dirty = true;
		if ( left ) {
			b->sliceBone = bone;
			b->sliceAlong = along;
		} else {
			b->sliceBone = -1;
			Gore_Chop( body, bone, child, along / L, 0 );   // (parts it from what it lies against)
			if ( through ) {
				*through = 1;
			}
		}
	} else {
		// a slit: a narrow cut where the blade went in, deepest in its middle
		auto any = []( V3 ) { return true; };
		if ( !FirstCell( vb, pr - dr * back, dr, back + 0.12f, any, h ) ) {
			// (hit boxes are bigger than the body: aimed at the bone it passed, if close)
			float t;
			V3 onRay = pr + dr * gore::dot( a - pr, dr );
			SegDist( onRay, a, c, &t );
			V3 off = a + ( c - a ) * t - pr;
			off = off - dr * gore::dot( off, dr );
			if ( gore::len( off ) > 0.1f || !FirstCell( vb, pr + off - dr * back, dr, back + 0.12f, any, h ) ) {
				return 0;
			}
		}
		V3 s0 = gore::norm( gore::cross( dr, axis ) );
		if ( gore::len( s0 ) < 0.5f ) {
			s0 = gore::norm( gore::cross( dr, V3 { 0, 0, 1 } ) );
			if ( gore::len( s0 ) < 0.5f ) {
				s0 = V3 { 1, 0, 0 };
			}
		}
		V3 s1 = gore::cross( dr, s0 );
		V3 s = gore::norm( s1 * cosf( roll ) + s0 * sinf( roll ) ), n = gore::cross( dr, s );
		float halfLen = reach * METRES, deep = 0.035f, wide = vb.cell * 0.6f;
		int span = (int)( ( halfLen + deep ) / vb.cell ) + 2;
		int hx = (int)floorf( ( h.x - vb.origin.x ) / vb.cell ), hy = (int)floorf( ( h.y - vb.origin.y ) / vb.cell ),
			hz = (int)floorf( ( h.z - vb.origin.z ) / vb.cell );
		for ( int z = hz - span; z <= hz + span; z++ ) {
			for ( int y = hy - span; y <= hy + span; y++ ) {
				for ( int x = hx - span; x <= hx + span; x++ ) {
					if ( !vb.in( x, y, z ) ) {
						continue;
					}
					int i = vb.id( x, y, z );
					if ( !vb.filled( i ) ) {
						continue;
					}
					V3 d = vb.centre( x, y, z ) - h;
					float u = gore::dot( d, s ) / halfLen, in = gore::dot( d, dr );
					if ( fabsf( u ) > 1.0f || fabsf( gore::dot( d, n ) ) > wide ||
						 in < -vb.cell * 1.5f || in > deep * ( 1.0f - u * u ) + vb.cell * 0.5f ) {
						continue;
					}
					boneCells += vb.state[i] == gore::BONE;
					vb.state[i] = gore::CARVED;
					cells++;
				}
			}
		}
		if ( !cells ) {
			return 0;
		}
		b->dirty = true;
	}
	res.cells = cells;
	res.boneCells = boneCells;
	res.length = 0.035f / METRES;
	V3 r0 = h * ( 1.0f / METRES );
	V3 e0 = Point( toPose, r0 );
	memcpy( res.entry, &e0, sizeof( res.entry ) );
	memcpy( res.exit, &e0, sizeof( res.exit ) );
	res.bone = bone;
	memcpy( res.restEntry, &r0, sizeof( res.restEntry ) );
	memcpy( res.restExit, &r0, sizeof( res.restExit ) );
	memcpy( res.restDir, &dr, sizeof( res.restDir ) );
	if ( out ) {
		*out = res;
	}
	return cells ? cells : 1;
}

int Gore_Sever( int body, int *pieces, float centres[][3], int *bones, int max ) {
	Body *b = GetBody( body );
	int n = 0;

	if ( !b || b->piece ) {
		return 0;
	}
	Model *m = GetModel( b->model );
	std::vector<gore::Piece> pcs = b->vb.pieces( 1 );
	if ( pcs.size() < 2 || !m ) {
		return 0;
	}
	const std::vector<int> labels = b->vb.labels();
	b->vb.dropLabels();
	// whose each bone is now: the part with most of what it moves
	std::vector<std::vector<int>> has( pcs.size(), std::vector<int>( 256, 0 ) );
	std::vector<int> boneCells( pcs.size(), 0 );
	for ( size_t c = 0; c < labels.size(); c++ ) {
		if ( labels[c] >= 0 ) {
			has[labels[c]][b->vb.boneOf[c]]++;
			boneCells[labels[c]] += b->vb.state[c] == gore::BONE;
		}
	}
	b->lost.resize( m->numBones, 0 );
	// and each bit of the skeleton: the part with the nearest of its cells
	std::vector<int> bonePart( m->boneT.size() / 3, -1 );
	b->boneGone.resize( bonePart.size(), 0 );
	for ( size_t t = 0; t < bonePart.size(); t++ ) {
		const int at = b->boneGone[t] ? -1 : BoneCell( b->vb, ( m->boneV[m->boneT[t * 3]].p + m->boneV[m->boneT[t * 3 + 1]].p + m->boneV[m->boneT[t * 3 + 2]].p ) * ( 1.0f / 3 ) );
		if ( at < 0 ) {
			continue;
		}
		const int cx = at % b->vb.nx, cy = ( at / b->vb.nx ) % b->vb.ny, cz = at / ( b->vb.nx * b->vb.ny );
		int best = 1 << 30;
		for ( int r = 0; r <= 4 && bonePart[t] < 0; r++ ) {
			for ( int z = std::max( 0, cz - r ); z <= std::min( b->vb.nz - 1, cz + r ); z++ ) {
				for ( int y = std::max( 0, cy - r ); y <= std::min( b->vb.ny - 1, cy + r ); y++ ) {
					for ( int x = std::max( 0, cx - r ); x <= std::min( b->vb.nx - 1, cx + r ); x++ ) {
						const int l = labels[b->vb.id( x, y, z )], d = ( x - cx ) * ( x - cx ) + ( y - cy ) * ( y - cy ) + ( z - cz ) * ( z - cz );
						if ( l >= 0 && d < best ) {
							best = d;
							bonePart[t] = l;
						}
					}
				}
			}
		}
	}
	std::vector<int> own( pcs.size(), 0 );      // voxels of each that were joined to the body at first
	for ( size_t c = 0; c < labels.size(); c++ ) {
		if ( labels[c] >= 0 && !m->island[c] ) {
			own[labels[c]]++;
		}
	}
	for ( size_t i = 0; i < pcs.size(); i++ ) {
		if ( pcs[i].isMain || !own[i] ) {
			continue;       // the body, or a loose part of the model it always had
		}
		if ( boneCells[i] * 2 > pcs[i].cells && pcs[i].cells < 3000 ) {
			continue;       // (ribs laid bare by a blast: still his)
		}
		b->dirty = true;
		if ( own[i] < 40 ) {        // a crumb: gone
			for ( size_t c = 0; c < labels.size(); c++ ) {
				if ( labels[c] == (int)i ) {
					b->vb.state[c] = gore::CARVED;
				}
			}
			continue;
		}
		int slot = n < max ? NewBodySlot() : 0;
		if ( slot ) {
			std::unique_ptr<Body> p( new Body );
			p->model = b->model;
			p->piece = true;
			p->vb = b->vb;
			p->bores = b->bores;
			p->lost.assign( m->numBones, 1 );
			p->boneGone.assign( bonePart.size(), 1 );
			for ( size_t t = 0; t < bonePart.size(); t++ ) {
				if ( bonePart[t] == (int)i ) {
					p->boneGone[t] = 0;
					b->boneGone[t] = 1;
				}
			}
			for ( int bn = 0; bn < m->numBones; bn++ ) {
				int most = 0;
				for ( size_t q = 0; q < pcs.size(); q++ ) {
					most = std::max( most, has[q][bn] );
				}
				if ( most > 0 && has[i][bn] == most ) {
					p->lost[bn] = 0;
					b->lost[bn] = 1;
				}
			}
			for ( size_t c = 0; c < labels.size(); c++ ) {
				if ( p->vb.filled( (int)c ) && labels[c] != (int)i ) {
					p->vb.state[c] = gore::CARVED;
				}
			}
			bodies[slot] = std::move( p );
			pieces[n] = slot;
			V3 c = pcs[i].centroid * ( 1.0f / METRES );
			memcpy( centres[n], &c, sizeof( float ) * 3 );
			bones[n] = pcs[i].mainBone;
			n++;
		}
		// off the body, whether it could be drawn flying or not
		for ( size_t c = 0; c < labels.size(); c++ ) {
			if ( labels[c] == (int)i ) {
				b->vb.state[c] = gore::CARVED;
			}
		}
	}
	return n;
}

int Gore_Chop( int body, int from, int to, float t, float radius ) {
	Body *b = GetBody( body );
	Model *m = b ? GetModel( b->model ) : nullptr;
	int cells = 0;

	if ( !m || b->piece || from < 0 || to < 0 || from >= m->numBones || to >= m->numBones ) {
		return 0;
	}
	gore::VoxelBody &vb = b->vb;
	V3 a = ToV3( m->rest[from].t ) * METRES, c = ToV3( m->rest[to].t ) * METRES;
	V3 axis = gore::norm( c - a ), at = a + ( c - a ) * t;
	// (its own cells only: cutting one thigh through cut into the other beside it)
	std::vector<char> limb( m->numBones, 0 );
	for ( int i = 0; i < m->numBones; i++ ) {
		for ( int j = i; j >= 0; j = m->parents[j] ) {
			if ( j == from ) {
				limb[i] = 1;
				break;
			}
		}
	}
	float r = radius * METRES, half = vb.cell * 1.5f;
	for ( int z = 0; z < vb.nz; z++ ) {
		for ( int y = 0; y < vb.ny; y++ ) {
			for ( int x = 0; x < vb.nx; x++ ) {
				int i = vb.id( x, y, z );
				if ( !vb.filled( i ) || vb.boneOf[i] >= m->numBones || !limb[vb.boneOf[i]] ) {
					continue;
				}
				V3 d = vb.centre( x, y, z ) - at;
				float along = gore::dot( d, axis );
				if ( fabsf( along ) > half || gore::len( d - axis * along ) > r ) {
					continue;
				}
				vb.state[i] = gore::CARVED;
				cells++;
			}
		}
	}
	// the limb beyond the cut is often pressed against the body (an arm at the side, a thigh
	// under a coat): part it from whatever it touches that isn't the limb, so it comes away
	auto inLimb = [&]( int x, int y, int z ) {
		int i = vb.id( x, y, z );
		return vb.filled( i ) && vb.boneOf[i] < m->numBones && limb[vb.boneOf[i]] &&
			   gore::dot( vb.centre( x, y, z ) - at, axis ) > 0;
	};
	std::vector<int> part;
	for ( int z = 1; z < vb.nz - 1; z++ ) {
		for ( int y = 1; y < vb.ny - 1; y++ ) {
			for ( int x = 1; x < vb.nx - 1; x++ ) {
				if ( !inLimb( x, y, z ) ) {
					continue;
				}
				static const int D[6][3] = { { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 } };
				for ( auto &dd : D ) {
					int j = vb.id( x + dd[0], y + dd[1], z + dd[2] );
					if ( vb.filled( j ) && !inLimb( x + dd[0], y + dd[1], z + dd[2] ) ) {
						part.push_back( vb.id( x, y, z ) );
						break;
					}
				}
			}
		}
	}
	for ( int i : part ) {
		vb.state[i] = gore::CARVED;
		cells++;
	}
	b->dirty = true;
	return cells;
}

void Gore_RestToPose( int body, const float *pose, int bone, const float in[3], float out[3] ) {
	Body *b = GetBody( body );
	Model *m = b ? GetModel( b->model ) : nullptr;
	if ( !m || bone < 0 || bone >= m->numBones ) {
		memcpy( out, in, sizeof( float ) * 3 );
		return;
	}
	V3 p = Point( Mul( PoseBone( pose, bone ), m->restInv[bone] ), ToV3( in ) );
	memcpy( out, &p, sizeof( float ) * 3 );
}

int Gore_RestBone( int body, const float in[3] ) {
	Body *b = GetBody( body );
	Model *m = b ? GetModel( b->model ) : nullptr;
	int bone = 0;
	float best = 1e9f;
	if ( !m || m->numBones <= 1 ) {
		return 0;
	}
	for ( int i = 0; i < m->numBones; i++ ) {
		int pa = m->parents[i];
		if ( pa < 0 || ( m->flags[i] & 1 ) || ( m->flags[pa] & 1 ) ) {
			continue;
		}
		float dist = SegDist( ToV3( in ), ToV3( m->rest[pa].t ), ToV3( m->rest[i].t ) );
		if ( dist < best ) {
			best = dist;
			bone = pa;
		}
	}
	return bone;
}

// the point of triangle abc nearest p (Ericson, Real-Time Collision Detection 5.1.5)
static V3 TriNearest( V3 p, V3 a, V3 b, V3 c ) {
	V3 ab = b - a, ac = c - a, ap = p - a;
	float d1 = gore::dot( ab, ap ), d2 = gore::dot( ac, ap );
	if ( d1 <= 0 && d2 <= 0 ) {
		return a;
	}
	V3 bp = p - b;
	float d3 = gore::dot( ab, bp ), d4 = gore::dot( ac, bp );
	if ( d3 >= 0 && d4 <= d3 ) {
		return b;
	}
	float vc = d1 * d4 - d3 * d2;
	if ( vc <= 0 && d1 >= 0 && d3 <= 0 ) {
		return a + ab * ( d1 / ( d1 - d3 ) );
	}
	V3 cp = p - c;
	float d5 = gore::dot( ab, cp ), d6 = gore::dot( ac, cp );
	if ( d6 >= 0 && d5 <= d6 ) {
		return c;
	}
	float vb = d5 * d2 - d1 * d6;
	if ( vb <= 0 && d2 >= 0 && d6 <= 0 ) {
		return a + ac * ( d2 / ( d2 - d6 ) );
	}
	float va = d3 * d6 - d5 * d4;
	if ( va <= 0 && ( d4 - d3 ) >= 0 && ( d5 - d6 ) >= 0 ) {
		return b + ( c - b ) * ( ( d4 - d3 ) / ( ( d4 - d3 ) + ( d5 - d6 ) ) );
	}
	float den = va + vb + vc;
	if ( fabsf( den ) < 1e-20f ) {
		return a;
	}
	return a + ab * ( vb / den ) + ac * ( vc / den );
}

float Gore_RestSurface( int body, const float in[3], const float hint[3], float minDot,
						float out[3], float normal[3], goreAnchor_t *anchor ) {
	Body *b = GetBody( body );
	Model *m = b ? GetModel( b->model ) : nullptr;
	if ( !m ) {
		return -1.0f;
	}
	V3 p = ToV3( in ) * METRES, h = gore::norm( ToV3( hint ) ), bestP{ 0, 0, 0 }, bestN{ 0, 0, 0 };
	float best = 1e9f;
	int bestS = -1, bestT = 0;
	if ( anchor ) {
		anchor->surf = -1;
	}
	for ( size_t si = 0; si < m->surfs.size(); si++ ) {
		const Surf &sf = m->surfs[si];
		if ( sf.gear ) {
			continue;
		}
		for ( int t = 0; t + 2 < (int)sf.tri.size(); t += 3 ) {
			int i0 = sf.tri[t], i1 = sf.tri[t + 1], i2 = sf.tri[t + 2];
			V3 n = gore::norm( sf.nrm[i0] + sf.nrm[i1] + sf.nrm[i2] );
			if ( gore::dot( n, h ) < minDot ) {
				continue;
			}
			V3 q = TriNearest( p, sf.xyz[i0], sf.xyz[i1], sf.xyz[i2] );
			float d = gore::len( q - p );
			if ( d < best ) {
				best = d;
				bestP = q;
				bestN = n;
				bestS = (int)si;
				bestT = t;
			}
		}
	}
	if ( best > 1e8f ) {
		return -1.0f;
	}
	out[0] = bestP.x / METRES; out[1] = bestP.y / METRES; out[2] = bestP.z / METRES;
	normal[0] = bestN.x; normal[1] = bestN.y; normal[2] = bestN.z;
	if ( anchor ) {
		// where on its triangle
		const Surf &sf = m->surfs[bestS];
		V3 a = sf.xyz[sf.tri[bestT]], e1 = sf.xyz[sf.tri[bestT + 1]] - a, e2 = sf.xyz[sf.tri[bestT + 2]] - a, r = bestP - a;
		float d11 = gore::dot( e1, e1 ), d12 = gore::dot( e1, e2 ), d22 = gore::dot( e2, e2 );
		float det = d11 * d22 - d12 * d12, u = 1.0f / 3, v = 1.0f / 3;
		if ( det > 1e-20f ) {
			u = ( gore::dot( r, e1 ) * d22 - gore::dot( r, e2 ) * d12 ) / det;
			v = ( gore::dot( r, e2 ) * d11 - gore::dot( r, e1 ) * d12 ) / det;
		}
		anchor->surf = bestS;
		anchor->tri = bestT;
		anchor->bary[0] = 1.0f - u - v;
		anchor->bary[1] = u;
		anchor->bary[2] = v;
	}
	return best / METRES;
}

int Gore_AnchorPose( int body, const float *pose, const goreAnchor_t *an, const float restDir[3],
					 float at[3], float normal[3], float dir[3] ) {
	Body *b = GetBody( body );
	Model *m = b ? GetModel( b->model ) : nullptr;
	if ( !m || !pose || !an || an->surf < 0 || an->surf >= (int)m->surfs.size() ) {
		return 0;
	}
	const Surf &sf = m->surfs[an->surf];
	if ( an->tri < 0 || an->tri + 2 >= (int)sf.tri.size() || (int)sf.wFirst.size() != sf.numVerts + 1 ) {
		return 0;
	}
	V3 P[3], R[3], vn{ 0, 0, 0 };
	for ( int k = 0; k < 3; k++ ) {
		int v = sf.tri[an->tri + k];
		V3 p{ 0, 0, 0 };
		if ( sf.wFirst[v + 1] <= sf.wFirst[v] ) {
			return 0;
		}
		for ( int w = sf.wFirst[v]; w < sf.wFirst[v + 1]; w++ ) {
			const Surf::Wt &wt = sf.wts[w];
			p = p + Point( PoseBone( pose, wt.bone ), wt.off ) * wt.w;
		}
		P[k] = p;
		R[k] = sf.xyz[v] * ( 1.0f / METRES );
		vn = vn + sf.nrm[v];
	}
	V3 pe1 = P[1] - P[0], pe2 = P[2] - P[0], re1 = R[1] - R[0], re2 = R[2] - R[0];
	V3 p = P[0] * an->bary[0] + P[1] * an->bary[1] + P[2] * an->bary[2];
	V3 n = gore::norm( gore::cross( pe1, pe2 ) );
	if ( gore::dot( gore::cross( re1, re2 ), vn ) < 0 ) {       // (the way the vertex normals face, whatever the winding)
		n = n * -1.0f;
	}
	V3 d = ToV3( restDir ), o{ 0, 0, 0 };
	float d11 = gore::dot( re1, re1 ), d12 = gore::dot( re1, re2 ), d22 = gore::dot( re2, re2 );
	float det = d11 * d22 - d12 * d12;
	if ( det > 1e-12f ) {
		float u = ( gore::dot( d, re1 ) * d22 - gore::dot( d, re2 ) * d12 ) / det;
		float v = ( gore::dot( d, re2 ) * d11 - gore::dot( d, re1 ) * d12 ) / det;
		o = gore::norm( pe1 * u + pe2 * v );
	}
	at[0] = p.x; at[1] = p.y; at[2] = p.z;
	normal[0] = n.x; normal[1] = n.y; normal[2] = n.z;
	dir[0] = o.x; dir[1] = o.y; dir[2] = o.z;
	return 1;
}


// =========================================================================== blood runs
// Blood running down the body from its wounds, after TTWVR by KUPOkinz (code/gore/bloodruns.cpp,
// the Dynamic Blood System hand-off). The runs walk this model's own skin as it is posed now, and
// are drawn as thin ribbons lying on it, added to the body's flesh draw (vr_goreflesh), so they're
// lit as the body is and cut where the skin is shot away.

static blood::Settings runSettings;

static const blood::Topology *RunTopology( Model &m ) {
	if ( m.topo ) {
		return m.topo.get();
	}
	std::vector<V3> pos, nrm;
	std::vector<int> tri;
	m.triBase.clear();
	m.vertBase.clear();
	for ( const Surf &sf : m.surfs ) {
		int base = (int)pos.size();
		m.triBase.push_back( (int)tri.size() / 3 );
		m.vertBase.push_back( base );
		pos.insert( pos.end(), sf.xyz.begin(), sf.xyz.end() );
		nrm.insert( nrm.end(), sf.nrm.begin(), sf.nrm.end() );
		for ( int i : sf.tri ) {
			tri.push_back( base + i );
		}
	}
	m.topo.reset( new blood::Topology );
	m.topo->Build( pos, nrm, tri, 0.0005f );        // (welded: within half a millimetre)
	return m.topo.get();
}

// the skin as posed (model units), every surface's vertexes one after another
static void RunPose( const Model &m, const float *pose, std::vector<V3> &out ) {
	std::vector<Xf> bones( m.numBones );
	std::vector<char> have( m.numBones, 0 );
	out.clear();
	for ( const Surf &sf : m.surfs ) {
		const bool weighted = (int)sf.wFirst.size() == sf.numVerts + 1;
		for ( int v = 0; v < (int)sf.xyz.size(); v++ ) {
			if ( !weighted || !pose || sf.wFirst[v + 1] <= sf.wFirst[v] ) {
				out.push_back( sf.xyz[v] * ( 1.0f / METRES ) );        // (a rigid head)
				continue;
			}
			V3 p{ 0, 0, 0 };
			for ( int w = sf.wFirst[v]; w < sf.wFirst[v + 1]; w++ ) {
				const Surf::Wt &wt = sf.wts[w];
				int bn = wt.bone >= 0 && wt.bone < m.numBones ? wt.bone : 0;
				if ( !have[bn] ) {
					bones[bn] = PoseBone( pose, bn );
					have[bn] = 1;
				}
				p = p + Point( bones[bn], wt.off ) * wt.w;
			}
			out.push_back( p );
		}
	}
}

// which triangles are still there: not shot away (those cut round a hole count as there)
static const std::vector<uint8_t> *RunAlive( Body &b, const Model &m, BodyRuns &r ) {
	if ( b.keep.size() != m.surfs.size() || m.triBase.size() != m.surfs.size() ) {
		// (not worked out yet: all of him, but not what he wears: blood left on a helmet hung in
		// the air when that came off)
		if ( r.aliveFor != -2 ) {
			r.aliveFor = -2;
			r.alive.assign( m.topo->NumTris(), 1 );
			for ( size_t s = 0; s < m.surfs.size() && s < m.triBase.size(); s++ ) {
				if ( m.surfs[s].gear ) {
					std::fill( r.alive.begin() + m.triBase[s], r.alive.begin() + m.triBase[s] + m.surfs[s].numTris, 0 );
				}
			}
		}
		return &r.alive;
	}
	if ( r.aliveFor != b.rebuilds ) {
		r.aliveFor = b.rebuilds;
		r.alive.assign( m.topo->NumTris(), 0 );
		for ( size_t s = 0; s < m.surfs.size(); s++ ) {
			const int base = m.triBase[s], nt = m.surfs[s].numTris;
			if ( m.surfs[s].gear ) {
				continue;
			}
			if ( (int)b.keep[s].size() == nt ) {
				std::fill( r.alive.begin() + base, r.alive.begin() + base + nt, 1 );
				continue;
			}
			for ( int t : b.keep[s] ) {
				if ( t >= 0 && t < nt ) {
					r.alive[base + t] = 1;
				}
			}
			for ( size_t i = 0; i + VRG_SUB_FLOATS <= b.sub[s].size(); i += VRG_SUB_FLOATS ) {
				int t = (int)b.sub[s][i];
				if ( t >= 0 && t < nt ) {
					r.alive[base + t] = 1;
				}
			}
		}
	}
	return &r.alive;
}

// is the skin gone at a point of it (blood::Holes): by the voxels under it, as the skin itself is
// cut, so a run ends at the edge of a hole and never crosses it on a triangle only partly cut away
struct RunHoles { const Body *b; const Model *m; };

static bool RunHole( const void *ctx, int tri, const float w[3] ) {
	const RunHoles &h = *(const RunHoles *)ctx;
	const Model &m = *h.m;
	const int s = (int)( std::upper_bound( m.triBase.begin(), m.triBase.end(), tri ) - m.triBase.begin() ) - 1;
	if ( s < 0 || m.surfs[s].gear ) {
		return false;
	}
	const Surf &sf = m.surfs[s];
	const int *v = &sf.tri[( tri - m.triBase[s] ) * 3];
	const V3 p = sf.xyz[v[0]] * w[0] + sf.xyz[v[1]] * w[1] + sf.xyz[v[2]] * w[2];
	const V3 n = gore::norm( sf.nrm[v[0]] * w[0] + sf.nrm[v[1]] * w[1] + sf.nrm[v[2]] * w[2] );
	return !SkinStays( *h.b, p, n, false );
}

// the draw's flesh, and the runs' ribbons after it

static const vrGoreDraw_t *RunsIntoDraw( Body &b ) {
	vrGoreDraw_t &dr = b.draw;
	BodyRuns *r = b.runs.get();
	const int rv = r && r->built ? (int)r->rxyz.size() / 3 : 0;
	if ( !rv || r->ridx.empty() ) {
		dr.numFleshVerts = b.fleshVerts;
		dr.numFleshIndexes = b.fleshIndexes;
		dr.fleshXyz = b.fxyz.data();
		dr.fleshNormal = b.fnrm.data();
		dr.fleshRGBA = b.frgba.data();
		dr.fleshIndexes = b.fidxNow.data();
		return &dr;
	}
	const int fv = b.fleshVerts, fi = b.fleshIndexes;
	b.cxyz.assign( b.fxyz.begin(), b.fxyz.begin() + fv * 3 );
	b.cnrm.assign( b.fnrm.begin(), b.fnrm.begin() + fv * 3 );
	b.crgba.assign( b.frgba.begin(), b.frgba.begin() + fv * 4 );
	b.cidx.assign( b.fidxNow.begin(), b.fidxNow.begin() + fi );
	b.cxyz.insert( b.cxyz.end(), r->rxyz.begin(), r->rxyz.end() );
	b.cnrm.insert( b.cnrm.end(), r->rnrm.begin(), r->rnrm.end() );
	b.crgba.insert( b.crgba.end(), r->rrgba.begin(), r->rrgba.end() );
	for ( int i : r->ridx ) {
		b.cidx.push_back( i + fv );
	}
	dr.numFleshVerts = fv + rv;
	dr.numFleshIndexes = (int)b.cidx.size();
	dr.fleshXyz = b.cxyz.data();
	dr.fleshNormal = b.cnrm.data();
	dr.fleshRGBA = b.crgba.data();
	dr.fleshIndexes = b.cidx.data();
	return &dr;
}

void Gore_RunsSettings( float unit, int maxLive, float countScale ) {
	runSettings.unit = unit > 0.01f ? unit : 40.0f / 70.0f;
	runSettings.maxLive = maxLive < 1 ? 1 : ( maxLive > 64 ? 64 : maxLive );
	runSettings.maxKept = runSettings.maxLive * 3 > 64 ? 64 : runSettings.maxLive * 3;
	runSettings.scale = countScale < 0.05f ? 0.05f : ( countScale > 2 ? 2 : countScale );
}

int Gore_Bleed( int body, const float *pose, const float restPoint[3], const float restHint[3], float size, int kind, unsigned seed ) {
	Body *b = GetBody( body );
	Model *m = b ? GetModel( b->model ) : nullptr;
	goreAnchor_t an;
	float at[3], n[3];
	if ( !m || b->piece || !pose ) {
		return 0;
	}
	float off = Gore_RestSurface( body, restPoint, restHint, 0.0f, at, n, &an );
	if ( off < 0 || off > 4.0f || an.surf < 0 ) {
		return 0;       // nowhere near the skin
	}
	const blood::Topology *t = RunTopology( *m );
	if ( !b->runs ) {
		b->runs.reset( new BodyRuns( seed * 2654435761u + (unsigned)body ) );
	}
	BodyRuns &r = *b->runs;
	RunPose( *m, pose, r.posed );
	r.posedFor.assign( pose, pose + m->numBones * 12 );
	const int tri = m->triBase[an.surf] + an.tri / 3;
	return r.bleeder.AddWound( *t, r.posed, RunAlive( *b, *m, r ), tri, an.bary, size, kind, runSettings );
}

int Gore_RunsFrame( int body, const float *pose, const float down[3], int timeMs, float *drips, int maxDrips ) {
	Body *b = GetBody( body );
	Model *m = b ? GetModel( b->model ) : nullptr;
	if ( !m || !b->runs || !m->topo || !pose ) {
		return 0;
	}
	BodyRuns &r = *b->runs;
	const blood::Topology &t = *m->topo;
	const size_t np = (size_t)m->numBones * 12;
	int steps = 0;

	// a fixed 60 Hz, at most a quarter second caught up a frame (so a VR frame rate's swings
	// don't change how the blood behaves)
	if ( r.lastTime < 0 || timeMs < r.lastTime ) {
		r.lastTime = timeMs;
	}
	{
		int el = timeMs - r.lastTime;
		r.lastTime = timeMs;
		r.acc += ( el > 250 ? 250 : el ) * 0.001f;
		while ( r.acc >= 1.0f / 60 ) {
			r.acc -= 1.0f / 60;
			steps++;
		}
	}
	const bool live = r.bleeder.Live();
	const bool moved = r.posedFor.size() != np || memcmp( r.posedFor.data(), pose, sizeof( float ) * np );
	if ( !( steps && live ) && !moved && r.built && r.builtFor == b->carves ) {
		return 0;       // nothing new: last frame's ribbons
	}
	if ( moved ) {
		RunPose( *m, pose, r.posed );
		r.posedFor.assign( pose, pose + np );
	}
	const std::vector<uint8_t> *alive = RunAlive( *b, *m, r );
	RunHoles look { b, m };
	const blood::Holes holes { RunHole, &look, b->carves };
	std::vector<blood::Drip> fell;
	if ( live ) {
		V3 dn = gore::norm( ToV3( down ) );
		for ( int i = 0; i < steps; i++ ) {
			r.bleeder.Step( t, r.posed, alive, &holes, dn, 1.0f / 60, runSettings, &fell );
		}
	}
	r.rxyz.clear();
	r.rnrm.clear();
	r.rrgba.clear();
	r.ridx.clear();
	r.bleeder.Build( t, r.posed, alive, &holes, runSettings, 0.06f, r.rxyz, r.rnrm, r.rrgba, r.ridx, 6000 );
	r.built = true;
	r.builtFor = b->carves;
	int n = 0;
	for ( const blood::Drip &d : fell ) {
		if ( n >= maxDrips || !drips ) {
			break;
		}
		float *o = drips + n * 6;
		o[0] = d.pos.x; o[1] = d.pos.y; o[2] = d.pos.z;
		o[3] = d.vel.x; o[4] = d.vel.y; o[5] = d.vel.z;
		n++;
	}
	return n;
}

int Gore_WoundEdges( int body, const float *pose, const float down[3], float points[][3], float outs[][3], int max, unsigned seed ) {
	Body *b = GetBody( body );
	Model *m = b ? GetModel( b->model ) : nullptr;
	if ( !m || !pose || b->piece || max <= 0 ) {
		return 0;
	}
	const gore::VoxelBody &vb = b->vb;
	const int step[3] = { 1, vb.nx, vb.nx * vb.ny };
	std::vector<V3> fall( m->numBones );        // the way down, in the rest pose, for each bone's flesh
	for ( int i = 0; i < m->numBones; i++ ) {
		fall[i] = gore::norm( Dir( Mul( m->rest[i], Inverse( PoseBone( pose, i ) ) ), ToV3( down ) ) );
	}
	struct At { V3 p, out; bool below; };
	std::vector<At> all;
	for ( int z = 1; z < vb.nz - 1; z++ ) {
		for ( int y = 1; y < vb.ny - 1; y++ ) {
			for ( int x = 1; x < vb.nx - 1; x++ ) {
				const int i = vb.id( x, y, z );
				if ( vb.state[i] != gore::SOLID || vb.depth[i] != 0 || vb.boneOf[i] >= m->numBones ) {
					continue;
				}
				V3 hole { 0, 0, 0 }, out { 0, 0, 0 };
				bool torn = false;
				for ( int k = 0; k < 3; k++ ) {
					for ( int e = -1; e <= 1; e += 2 ) {
						const int j = i + e * step[k];
						const V3 d = { k == 0 ? (float)e : 0, k == 1 ? (float)e : 0, k == 2 ? (float)e : 0 };
						if ( vb.state[j] == gore::CARVED && vb.depth[j] <= 1 ) {
							hole = hole + d;
							torn = true;
						} else if ( vb.state[j] == gore::EMPTY ) {
							out = out + d;
						}
					}
				}
				if ( torn && gore::dot( out, out ) > 0 ) {
					all.push_back( { vb.centre( x, y, z ), gore::norm( out ), gore::dot( hole, fall[vb.boneOf[i]] ) < -0.3f } );
				}
			}
		}
	}
	// a few at random, each time the one furthest from those there are
	unsigned rnd = seed * 747796405u + 1;
	int n = 0;
	std::vector<V3> had;
	for ( ; n < max && !all.empty(); n++ ) {
		float best = -1;
		size_t pick = 0;
		for ( int tries = 0; tries < 24; tries++ ) {
			rnd = rnd * 1664525u + 1013904223u;
			const size_t i = ( rnd >> 4 ) % all.size();
			float d = 0.5f;
			for ( const V3 &h : had ) {
				d = std::min( d, gore::len( h - all[i].p ) );
			}
			d *= all[i].below ? 2.0f : 1.0f;
			if ( d > best ) {
				best = d;
				pick = i;
			}
		}
		if ( n && best < 0.03f ) {
			break;
		}
		had.push_back( all[pick].p );
		const V3 p = all[pick].p * ( 1.0f / METRES );
		points[n][0] = p.x; points[n][1] = p.y; points[n][2] = p.z;
		outs[n][0] = all[pick].out.x; outs[n][1] = all[pick].out.y; outs[n][2] = all[pick].out.z;
	}
	return n;
}

void Gore_SetTime( int ms ) {
	goreNow = ms;
}

void Gore_SetDetail( int body, int detail ) {
	Body *b = GetBody( body );
	detail = std::max( 0, std::min( GORE_DETAILS - 1, detail ) );
	if ( b && b->detail != detail ) {
		b->detail = detail;
		b->drawValid = false;
		b->fidx.clear();
	}
}

int Gore_DrawnTris( int body ) {
	Body *b = GetBody( body );
	int n = 0;
	if ( b ) {
		n = ( b->draw.numFleshIndexes + b->draw.numSoakIndexes ) / 3;
		for ( int s = 0; s < b->draw.numSurfaces; s++ ) {
			n += ( b->draw.surf[s].numKeep < 0 ? b->draw.surf[s].numTriangles : b->draw.surf[s].numKeep + b->draw.surf[s].numSub ) * 2;
		}
	}
	return n;
}

int Gore_PoseToRest( int body, const float *pose, const float in[3], float out[3] ) {
	Body *b = GetBody( body );
	Model *m = b ? GetModel( b->model ) : nullptr;
	int bone, child;
	if ( !m || !pose ) {
		return 0;
	}
	if ( m->numBones == 1 ) {
		bone = 0;
	} else if ( !NearBone( m, pose, ToV3( in ), bone, child ) ) {
		return 0;
	}
	Xf toRest = Mul( m->rest[bone], Inverse( PoseBone( pose, bone ) ) );
	V3 r = Point( toRest, ToV3( in ) );
	out[0] = r.x; out[1] = r.y; out[2] = r.z;
	return 1;
}

int Gore_RunsCount( int body, int *live ) {
	Body *b = GetBody( body );
	int all = 0, on = 0;
	if ( b && b->runs ) {
		for ( const blood::Run &r : b->runs->bleeder.Runs() ) {
			all++;
			on += !r.done;
		}
	}
	if ( live ) {
		*live = on;
	}
	return all;
}

const vrGoreDraw_t *Gore_Draw( int body, const float *pose, const float ambient[3],
							   const float directed[3], const float lightDir[3] ) {
	Body *b = GetBody( body );
	Model *m = b ? GetModel( b->model ) : nullptr;
	if ( !m || !pose ) {
		return nullptr;
	}
	// (a body seen for the first time is worked out at once, or it isn't drawn; a piece shot
	// off waits its turn with the rest, or a blast's limbs all came the same frame)
	if ( async ) {
		RebuildSoon( *b, m );
	} else if ( b->dirty && ( rebuildsLeft > 0 || ( b->keep.empty() && !b->piece ) ) ) {
		Rebuild( *b );
		rebuildsLeft--;
		b->drawValid = false;
		b->fidx.clear();
	}
	if ( b->keep.size() != m->surfs.size() ) {
		return nullptr;
	}
	// RealRTCW-VR: unchanged since last time (VR draws each eye, and a body lying dead still
	// keeps its pose): the same flesh, not posed and lit again
	{
		const size_t np = (size_t)m->numBones * 12;
		float light[9];
		memcpy( light, ambient, sizeof( float ) * 3 );
		memcpy( light + 3, directed, sizeof( float ) * 3 );
		memcpy( light + 6, lightDir, sizeof( float ) * 3 );
		if ( b->drawValid && b->drawPose.size() == np && !memcmp( b->drawPose.data(), pose, sizeof( float ) * np ) &&
			 !memcmp( b->drawLight, light, sizeof( light ) ) ) {
			if ( b->draw.numSoakVerts && goreNow >= b->soakNext && b->soakNext ) {
				SoakColours( *b );      // (still spreading)
			}
			return RunsIntoDraw( *b );
		}
		b->drawPose.assign( pose, pose + np );
		memcpy( b->drawLight, light, sizeof( light ) );
		b->drawValid = true;
	}
	vrGoreDraw_t &dr = b->draw;
	memset( &dr, 0, sizeof( dr ) );
	dr.numSurfaces = (int)m->surfs.size();
	for ( int s = 0; s < dr.numSurfaces; s++ ) {
		vrGoreSurf_t &o = dr.surf[s];
		o.numVerts = m->surfs[s].numVerts;
		o.numTriangles = m->surfs[s].numTris;
		if ( !b->piece && (int)b->keep[s].size() == m->surfs[s].numTris ) {
			o.numKeep = -1;     // untouched
			continue;
		}
		o.numKeep = (int)b->keep[s].size();
		o.keep = b->keep[s].data();
		o.numSub = (int)( b->sub[s].size() / VRG_SUB_FLOATS );
		o.sub = b->sub[s].data();
		o.numSubVerts = (int)( b->subV[s].size() / VRG_SUBVERT_FLOATS );
		o.subVerts = b->subV[s].data();
		o.subIndexes = b->subI[s].data();
	}

	std::vector<Xf> bones( m->numBones );
	for ( int i = 0; i < m->numBones; i++ ) {
		bones[i] = PoseBone( pose, i );
	}
	// each skin vertex an edge needs, posed once
	std::vector<std::vector<int>> at( m->surfs.size() );
	std::vector<V3> vp, vn;
	auto posed = [&]( int s, int v, V3 &p, V3 &n ) {
		std::vector<int> &a = at[s];
		if ( a.empty() ) {
			a.assign( m->surfs[s].numVerts, -1 );
		}
		if ( a[v] < 0 ) {
			const Surf &sf = m->surfs[s];
			V3 pp { 0, 0, 0 }, nn { 0, 0, 0 };
			for ( int k = sf.wFirst[v]; k < sf.wFirst[v + 1]; k++ ) {
				const Surf::Wt &w = sf.wts[k];
				pp = pp + Point( bones[w.bone], w.off ) * w.w;
				nn = nn + Dir( Mul( bones[w.bone], m->restInv[w.bone] ), sf.nrm[v] ) * w.w;
			}
			a[v] = (int)vp.size();
			vp.push_back( pp );
			vn.push_back( gore::norm( nn ) );
		}
		p = vp[a[v]];
		n = vn[a[v]];
	};

	// the flesh, each vertex with its bone
	const gore::Mesh &f = b->flesh;
	const Body::View &vw = b->view[b->detail];
	size_t nv = f.pos.empty() ? 0 : vw.fv.size();
	if ( nv && !vw.fi.empty() ) {
		std::vector<Xf> delta( m->numBones );
		std::vector<char> have( m->numBones, 0 );
		b->fxyz.resize( nv * 3 );
		b->fnrm.resize( nv * 3 );
		b->frgba.resize( nv * 4 );
		V3 L = gore::norm( ToV3( lightDir ) );
		const bool weighted = b->fleshWt.size() == f.pos.size();
		for ( size_t to = 0; to < nv; to++ ) {
			const size_t i = vw.fv[to];
			// blended over the bones the skin round it hangs on (FleshWeights), as the renderer
			// blends the skin
			V3 p { 0, 0, 0 }, n { 0, 0, 0 }, under { 0, 0, 0 };
			const V3 rp = f.pos[i] * ( 1.0f / METRES );
			const float hold = weighted ? b->fleshWt[i].hold : 0.0f;
			for ( int k = 0; k < 4; k++ ) {
				int bone;
				float w;
				if ( weighted ) {
					bone = b->fleshWt[i].bone[k];
					w = b->fleshWt[i].w[k];
				} else {
					bone = k ? 0 : f.bone[i];
					w = k ? 0.0f : 1.0f;
				}
				if ( w <= 0 ) {
					continue;
				}
				bone = bone < m->numBones ? bone : 0;
				if ( !have[bone] ) {
					delta[bone] = Mul( PoseBone( pose, bone ), m->restInv[bone] );
					have[bone] = 1;
				}
				p = p + Point( delta[bone], rp ) * w;
				if ( hold > 0 ) {
					under = under + Point( delta[bone], ToV3( b->fleshWt[i].at ) ) * w;
				}
				n = n + Dir( delta[bone], f.nrm[i] ) * w;
			}
			if ( hold > 0 ) {       // where the skin over it really went, less where it thinks it did
				const auto &fw = b->fleshWt[i];
				V3 skin { 0, 0, 0 };
				for ( int k = 0; k < 3; k++ ) {
					V3 q, qn;
					posed( fw.surf, fw.v[k], q, qn );
					skin = skin + q * fw.b[k];
				}
				p = p + ( skin - under ) * hold;
			}
			n = gore::norm( n );
			memcpy( &b->fxyz[to * 3], &p, sizeof( float ) * 3 );
			memcpy( &b->fnrm[to * 3], &n, sizeof( float ) * 3 );
			// raw and bloody: a thin pink-red layer under the skin, dark red muscle deeper; bone
			float tint[3];
			if ( m->head && f.depthCm[i] != 255 && f.depthCm[i] > 25 ) {
				tint[0] = 0.72f; tint[1] = 0.48f; tint[2] = 0.46f;     // brains
			} else if ( f.depthCm[i] == 255 ) {
				tint[0] = 0.74f; tint[1] = 0.60f; tint[2] = 0.47f;     // bone, bloodied
			} else {
				float t = f.depthCm[i] / 2.0f, deep = f.depthCm[i] / 8.0f;
				t = t > 1 ? 1 : t;
				deep = deep > 1 ? 1 : deep;
				// (the blood's own red, the same everywhere: cg_gore.h)
				const float k = 1.45f - 0.30f * t - 0.45f * deep;
				tint[0] = GORE_BLOOD_R * k;
				tint[1] = GORE_BLOOD_G * k;
				tint[2] = GORE_BLOOD_B * k;
			}
			float lit = gore::dot( n, L );
			lit = lit < 0 ? 0 : lit;
			for ( int k = 0; k < 3; k++ ) {
				float c = tint[k] * ( ambient[k] + directed[k] * lit );
				b->frgba[to * 4 + k] = (unsigned char)( c > 255 ? 255 : ( c < 0 ? 0 : c ) );
			}
			b->frgba[to * 4 + 3] = 255;
		}
	}
	if ( vw.fi.empty() ) {
		nv = 0;
	}
	b->fxyz.resize( nv * 3 );
	b->fnrm.resize( nv * 3 );
	b->frgba.resize( nv * 4 );
	// the lip (BuildLips): from the skin's cut edge, posed as the renderer poses the skin, straight in
	const bool lips = !b->lips.empty() && b->detail == 0;       // (further off they are a hair wide)
	if ( lips ) {
		const float depth = LIP_CELLS * b->vb.cell / METRES;
		for ( const Body::Lip &l : b->lips ) {
			const Surf &sf = m->surfs[l.surf];
			V3 C[3], CN[3];
			for ( int k = 0; k < 3; k++ ) {
				posed( l.surf, sf.tri[l.tri * 3 + k], C[k], CN[k] );
			}
			V3 top[2], n[2], third = C[0] * l.b[2][0] + C[1] * l.b[2][1] + C[2] * l.b[2][2];
			for ( int e = 0; e < 2; e++ ) {
				top[e] = C[0] * l.b[e][0] + C[1] * l.b[e][1] + C[2] * l.b[e][2];
				n[e] = gore::norm( CN[0] * l.b[e][0] + CN[1] * l.b[e][1] + CN[2] * l.b[e][2] );
			}
			// it faces into the hole: away from the skin it hangs from
			V3 face = gore::norm( gore::cross( top[1] - top[0], n[0] + n[1] ) );
			if ( gore::dot( face, third - top[0] ) > 0 ) {
				face = face * -1.0f;
			}
			const V3 q[4] = { top[0], top[1], top[1] - n[1] * depth, top[0] - n[0] * depth };
			const int base = (int)( b->fxyz.size() / 3 );
			for ( int k = 0; k < 4; k++ ) {
				b->fxyz.insert( b->fxyz.end(), { q[k].x, q[k].y, q[k].z } );
				b->fnrm.insert( b->fnrm.end(), { face.x, face.y, face.z } );
				// raw at the edge, dark muscle at the bottom (as the walls' colours)
				const float tint[2][3] = { { GORE_BLOOD_R * 1.45f, GORE_BLOOD_G * 1.45f, GORE_BLOOD_B * 1.45f }, { GORE_BLOOD_R * 0.8f, GORE_BLOOD_G * 0.8f, GORE_BLOOD_B * 0.8f } };
				const float *tn = tint[k < 2 ? 0 : 1];
				float lit = gore::dot( face, gore::norm( ToV3( lightDir ) ) );
				lit = lit < 0 ? 0 : lit;
				for ( int c = 0; c < 3; c++ ) {
					float v = tn[c] * ( ambient[c] + directed[c] * lit );
					b->frgba.push_back( (unsigned char)( v > 255 ? 255 : ( v < 0 ? 0 : v ) ) );
				}
				b->frgba.push_back( 255 );
			}
			(void)base;
		}
	}
	// his bones
	const int boneBase = (int)( b->fxyz.size() / 3 );
	if ( !vw.bt.empty() ) {
		const V3 L = gore::norm( ToV3( lightDir ) );
		std::vector<Xf> delta( m->numBones );
		std::vector<char> have( m->numBones, 0 );
		for ( int i : vw.bv ) {
			const Model::BoneVert &v = b->BoneAt( *m, i );
			const V3 rp = v.p * ( 1.0f / METRES );
			V3 p { 0, 0, 0 }, n { 0, 0, 0 };
			for ( int k = 0; k < 2; k++ ) {
				const int bn = v.bone[k];
				const float w = k ? 1.0f - v.w : v.w;
				if ( w <= 0 || bn >= m->numBones ) {
					continue;
				}
				if ( !have[bn] ) {
					delta[bn] = Mul( bones[bn], m->restInv[bn] );
					have[bn] = 1;
				}
				p = p + Point( delta[bn], rp ) * w;
				n = n + Dir( delta[bn], v.n ) * w;
			}
			n = gore::norm( n );
			b->fxyz.insert( b->fxyz.end(), { p.x, p.y, p.z } );
			b->fnrm.insert( b->fnrm.end(), { n.x, n.y, n.z } );
			const float lit = std::max( 0.0f, gore::dot( n, L ) );
			const float wet = v.organ ? 0.22f * powf( lit, 12.0f ) : 0.0f;     // (organs shine a little)
			for ( int c = 0; c < 3; c++ ) {
				const float q = v.rgb[c] * ( ambient[c] + directed[c] * lit ) + directed[c] * wet;
				b->frgba.push_back( (unsigned char)( q > 255 ? 255 : ( q < 0 ? 0 : q ) ) );
			}
			b->frgba.push_back( 255 );
		}
	}
	{
		const size_t key[3] = { (size_t)b->rebuilds, f.idx.size(), b->lips.size() };
		if ( b->fidx.empty() || memcmp( key, b->fidxKey, sizeof( key ) ) ) {
			// the walls, but not a triangle joining parts far apart in the skeleton (an arm and
			// the hip it touched in the base pose): posed, it stretched into a strip across the gap
			// (BuildViews left those out)
			b->fidx = nv ? vw.fi : std::vector<int>();
			memcpy( b->fidxKey, key, sizeof( key ) );
			for ( size_t i = 0; lips && i < b->lips.size(); i++ ) {
				const int v = (int)( nv + i * 4 );
				b->fidx.insert( b->fidx.end(), { v, v + 1, v + 2, v, v + 2, v + 3 } );
			}
			for ( int i : vw.bt ) {
				b->fidx.push_back( boneBase + i );
			}
		}
	}
	if ( !b->fidx.empty() ) {
		dr.numFleshVerts = (int)( b->fxyz.size() / 3 );
		dr.numFleshIndexes = (int)b->fidx.size();
		dr.fleshXyz = b->fxyz.data();
		dr.fleshNormal = b->fnrm.data();
		dr.fleshRGBA = b->frgba.data();
		dr.fleshIndexes = b->fidx.data();
		// not a triangle pulled out to several times its size by how he lies (where a wound went
		// through a fold, and its sides hang on bones that have parted): the dark inside of him
		// shows there instead
		const float most = std::max( 4.0f * b->vb.cell, 4.0f * ViewCell( b->detail ) ) / METRES, most2 = most * most;
		b->fidxNow.clear();
		for ( size_t t = 0; t + 2 < b->fidx.size(); t += 3 ) {
			const int *q = &b->fidx[t];
			if ( q[0] < (int)nv && q[1] < (int)nv && q[2] < (int)nv ) {
				const V3 A = ToV3( &b->fxyz[q[0] * 3] ), B = ToV3( &b->fxyz[q[1] * 3] ), C = ToV3( &b->fxyz[q[2] * 3] );
				if ( gore::dot( A - B, A - B ) > most2 || gore::dot( B - C, B - C ) > most2 || gore::dot( C - A, C - A ) > most2 ) {
					continue;
				}
			}
			b->fidxNow.insert( b->fidxNow.end(), { q[0], q[1], q[2] } );
		}
		dr.numFleshIndexes = (int)b->fidxNow.size();
		dr.fleshIndexes = b->fidxNow.data();
	}
	b->fleshVerts = dr.numFleshVerts;
	b->fleshIndexes = dr.numFleshIndexes;
	// the soaked cloth: points of the skin as it is posed
	if ( !b->soakI.empty() ) {
		const size_t ns = b->soakV.size();
		b->sxyz.resize( ns * 3 );
		b->snrm.resize( ns * 3 );
		b->srgba.resize( ns * 4 );
		for ( size_t i = 0; i < ns; i++ ) {
			const Body::Soak &k = b->soakV[i];
			const Surf &sf = m->surfs[k.surf];
			V3 p { 0, 0, 0 }, n { 0, 0, 0 };
			for ( int c = 0; c < 3; c++ ) {
				V3 q, qn;
				posed( k.surf, sf.tri[k.tri * 3 + c], q, qn );
				p = p + q * k.b[c];
				n = n + qn * k.b[c];
			}
			n = gore::norm( n );
			p = p + n * 0.03f;
			memcpy( &b->sxyz[i * 3], &p, sizeof( float ) * 3 );
			memcpy( &b->snrm[i * 3], &n, sizeof( float ) * 3 );
		}
		dr.numSoakVerts = (int)ns;
		dr.numSoakIndexes = (int)b->soakI.size();
		dr.soakXyz = b->sxyz.data();
		dr.soakNormal = b->snrm.data();
		dr.soakRGBA = b->srgba.data();
		dr.soakIndexes = b->soakI.data();
		SoakColours( *b );
	}
	return RunsIntoDraw( *b );
}

}   // extern "C"
