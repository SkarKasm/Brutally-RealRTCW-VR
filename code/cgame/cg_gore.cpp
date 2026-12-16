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
// gorecore works in metres, everything here in the model's units (inches): METRES converts.
// Like cg_physics.cpp, a plain C interface (cg_gore.h) and nothing of the cgame's.

#include "cg_gore.h"
#include "../gore/gorecore.h"
#include "../gore/bloodruns.h"

#include <vector>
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

const float METRES = 0.0254f;       // a model unit (an inch) in metres
const int MAX_MODELS = 16;
const int MAX_BODIES = 24;          // bodies and the pieces shot off them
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
};

struct Model {
	bool head = false;              // a rigid head: one bone, a skull shell, brains
	int numBones = 0;
	std::vector<Xf> rest, restInv;
	std::vector<int> parents, flags;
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
	int sgx = 0, sgy = 0, sgz = 0;
	V3 sgOrigin { 0, 0, 0 };
};

// what a vertex of the wound walls hangs on: up to four bones, as the skin round it does
struct FleshWt { uint8_t bone[4]; float w[4]; };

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
	explicit BodyRuns( uint32_t seed ) : bleeder( seed ) {}
};

int rebuildsLeft = 1;               // wounds worked out again this frame (Gore_NewFrame)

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
struct SkinNode { int size, emitAt, emitN; };

struct Body {
	int model = 0;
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
	std::vector<float> fxyz, fnrm;
	std::vector<unsigned char> frgba;
	std::vector<int> fidx;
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
bool CellStays( const Body &b, int x, int y, int z ) {
	const gore::VoxelBody &vb = b.vb;
	uint8_t *known = nullptr;
	if ( vb.in( x, y, z ) ) {
		const int i = vb.id( x, y, z );
		uint8_t s = vb.state[i];
		if ( s == gore::SOLID || s == gore::BONE ) {
			return true;
		}
		if ( s == gore::CARVED ) {
			return false;
		}
		known = &b.stays[i];
		if ( *known ) {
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
bool SkinStays( const Body &b, V3 p, V3 n ) {
	const gore::VoxelBody &vb = b.vb;
	V3 q = p - n * ( vb.cell * 1.1f );     // a cell in: the cloth opens no wider than the wound under it
	return CellStays( b, (int)floorf( ( q.x - vb.origin.x ) / vb.cell ), (int)floorf( ( q.y - vb.origin.y ) / vb.cell ),
					  (int)floorf( ( q.z - vb.origin.z ) / vb.cell ) );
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
		tree->push_back( SkinNode{ 1, emitAt, 0 } );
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
		Run( C1, depth + 1, old1 );
		Run( C2, depth + 1, old2 );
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
const float SKIN_GRID = 1.0f * METRES;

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
		if ( (int)sf.wFirst.size() != sf.numVerts + 1 ) {
			continue;       // (no weights: a head)
		}
		for ( int v = 0; v < sf.numVerts; v++ ) {
			const V3 p = sf.xyz[v];
			int x = (int)( ( p.x - mn.x ) / SKIN_GRID ), y = (int)( ( p.y - mn.y ) / SKIN_GRID ), z = (int)( ( p.z - mn.z ) / SKIN_GRID );
			m.skinGrid[( (size_t)z * m.sgy + y ) * m.sgx + x].push_back( { (int)s, v } );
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

void FleshWeights( Body &b, Model &m ) {
	const gore::Mesh &f = b.flesh;
	b.fleshWt.resize( f.pos.size() );
	const bool blend = !m.head && m.numBones > 1;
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
		used.clear();
		const float soft = ( 0.3f * METRES ) * ( 0.3f * METRES );
		for ( int c = 0; c < n; c++ ) {
			const Surf &sf = m.surfs[cand[c].s];
			const float wv = 1.0f / ( cand[c].d2 + soft );
			for ( int k = sf.wFirst[cand[c].v]; k < sf.wFirst[cand[c].v + 1]; k++ ) {
				const int bn = sf.wts[k].bone;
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
	b.dirty = false;
	b.rebuilds++;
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
int VoxelizeBone( gore::VoxelBody &vb, const std::vector<V3> &v, const std::vector<int> &tri, float shell, float minDepth ) {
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
	for ( size_t t = 0; t + 2 < tri.size(); t += 3 ) {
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
					vb.state[i] = gore::BONE;
					n++;
				}
			}
		}
	}
	return n;
}

// a skeletal model's bones from the skeleton, each group between the same two joints of its own
// rest pose. covered[bone]: the bones the skeleton went in on (their rods are left out).
int SkelBody( Model &m, const char *names, int numBones, std::vector<uint8_t> &covered ) {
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
		if ( lr < 0.1f || lm < 0.1f || lm / lr < 0.4f || lm / lr > 2.5f ) {
			continue;       // (not a man's proportions)
		}
		float R[9], s = lm / lr;
		RotBetween( *jb - *ja, mb - ma, R );
		w.resize( sp.v.size() );
		for ( size_t i = 0; i < sp.v.size(); i++ ) {
			w[i] = ( ma + RotApply( R, sp.v[i] - *ja ) * s ) * METRES;
		}
		VoxelizeBone( m.vb, w, sp.tri, sp.shell ? 0.006f : 0.0f, 0.0f );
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
int SkelHead( gore::VoxelBody &vb, const std::vector<V3> &headPos, float minDepth ) {
	V3 hmn = headPos[0], hmx = headPos[0], smn { 1e9f, 1e9f, 1e9f }, smx { -1e9f, -1e9f, -1e9f };
	for ( const V3 &p : headPos ) {
		hmn = { std::min( hmn.x, p.x ), std::min( hmn.y, p.y ), std::min( hmn.z, p.z ) };
		hmx = { std::max( hmx.x, p.x ), std::max( hmx.y, p.y ), std::max( hmx.z, p.z ) };
	}
	bool any = false;
	for ( const SkelPiece &sp : skelPieces ) {
		if ( sp.from == "head" ) {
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
	int n = 0;
	std::vector<V3> w;
	for ( const SkelPiece &sp : skelPieces ) {
		if ( sp.from == "head" ) {
			w.resize( sp.v.size() );
			for ( size_t i = 0; i < sp.v.size(); i++ ) {
				V3 q = sp.v[i] * METRES;
				w[i] = V3 { q.x * sc.x, q.y * sc.y, q.z * sc.z } + off;
			}
			n += VoxelizeBone( vb, w, sp.tri, sp.shell ? 0.009f : 0.0f, minDepth );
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

int Gore_SetSkeleton( const char *text, int size ) {
	skelPieces.clear();
	skelJoints.clear();
	if ( !text || size <= 0 ) {
		return 0;
	}
	std::vector<V3> v;          // every vertex of the file (OBJ counts them from 1 across objects)
	SkelPiece cur;
	bool have = false;
	size_t first = 0;
	auto Finish = [&]() {
		if ( have && !cur.tri.empty() ) {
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
				have = true;
				first = v.size();
			}
		} else if ( !line.compare( 0, 2, "v " ) ) {
			V3 q;
			if ( sscanf( line.c_str() + 2, "%f %f %f", &q.x, &q.y, &q.z ) == 3 ) {
				v.push_back( q );
				if ( have ) {
					cur.v.push_back( q );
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
	return (int)skelPieces.size();
}

void Gore_Shutdown( void ) {
	for ( auto &m : models ) {
		m.reset();
	}
	for ( auto &b : bodies ) {
		b.reset();
	}
}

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
	// the bones inside it: the skeleton's, and rods where it has none
	std::vector<uint8_t> covered( numBones, 0 );
	if ( !skelPieces.empty() && SkelBody( *m, names, numBones, covered ) == 0 ) {
		covered.assign( numBones, 0 );
	}
	for ( int i = 0; i < numBones; i++ ) {
		int p = parents[i];
		if ( p < 0 || ( flags[i] & 1 ) || ( flags[p] & 1 ) || covered[i] || covered[p] ) {
			continue;
		}
		float r = BoneRadius( names + p * 32 );
		if ( r > 0 ) {
			m->vb.addBoneRod( ToV3( m->rest[p].t ) * METRES, ToV3( m->rest[i].t ) * METRES, r * METRES, (uint8_t)p );
		}
	}
	MarkIslands( *m );
	models[slot] = std::move( m );
	return slot;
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
			body.pos.push_back( p * METRES );
			body.bone.push_back( 0 );
		}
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
	int skullCells = skelPieces.empty() ? 0 : SkelHead( m->vb, body.pos, 0.006f );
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

int Gore_Shot( int body, const float *pose, const float point[3], const float dir[3],
			   float radiusIn, float radiusOut, float energy, goreShot_t *out ) {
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
	gore::Wound w = b->vb.carve( entry, dr, radiusIn, radiusOut, energy );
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
		w = b->vb.carve( entry, dr, radiusIn, radiusOut, energy );
		if ( !w.cellsRemoved ) {
			return 0;
		}
	}
	b->dirty = true;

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
		if ( b->sliceBone == bone && fabsf( along - b->sliceAlong ) < 3.0f * METRES ) {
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
	float r = radius * METRES, half = vb.cell * 1.5f;
	for ( int z = 0; z < vb.nz; z++ ) {
		for ( int y = 0; y < vb.ny; y++ ) {
			for ( int x = 0; x < vb.nx; x++ ) {
				int i = vb.id( x, y, z );
				if ( !vb.filled( i ) ) {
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
	std::vector<char> limb( m->numBones, 0 );
	for ( int i = 0; i < m->numBones; i++ ) {
		for ( int j = i; j >= 0; j = m->parents[j] ) {
			if ( j == from ) {
				limb[i] = 1;
				break;
			}
		}
	}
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
		return nullptr;     // (not worked out yet: all of it)
	}
	if ( r.aliveFor != b.rebuilds ) {
		r.aliveFor = b.rebuilds;
		r.alive.assign( m.topo->NumTris(), 0 );
		for ( size_t s = 0; s < m.surfs.size(); s++ ) {
			const int base = m.triBase[s], nt = m.surfs[s].numTris;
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
		dr.fleshIndexes = b.fidx.data();
		return &dr;
	}
	const int fv = b.fleshVerts, fi = b.fleshIndexes;
	b.cxyz.assign( b.fxyz.begin(), b.fxyz.begin() + fv * 3 );
	b.cnrm.assign( b.fnrm.begin(), b.fnrm.begin() + fv * 3 );
	b.crgba.assign( b.frgba.begin(), b.frgba.begin() + fv * 4 );
	b.cidx.assign( b.fidx.begin(), b.fidx.begin() + fi );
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
	if ( !( steps && live ) && !moved && r.built ) {
		return 0;       // nothing new: last frame's ribbons
	}
	if ( moved ) {
		RunPose( *m, pose, r.posed );
		r.posedFor.assign( pose, pose + np );
	}
	const std::vector<uint8_t> *alive = RunAlive( *b, *m, r );
	std::vector<blood::Drip> fell;
	if ( live ) {
		V3 dn = gore::norm( ToV3( down ) );
		for ( int i = 0; i < steps; i++ ) {
			r.bleeder.Step( t, r.posed, alive, dn, 1.0f / 60, runSettings, &fell );
		}
	}
	r.rxyz.clear();
	r.rnrm.clear();
	r.rrgba.clear();
	r.ridx.clear();
	r.bleeder.Build( t, r.posed, alive, runSettings, 0.06f, r.rxyz, r.rnrm, r.rrgba, r.ridx, 6000 );
	r.built = true;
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
	if ( b->dirty && ( rebuildsLeft > 0 || b->keep.empty() ) ) {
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
	}

	// the flesh, each vertex with its bone
	const gore::Mesh &f = b->flesh;
	size_t nv = f.pos.size();
	if ( nv && !f.idx.empty() ) {
		std::vector<Xf> delta( m->numBones );
		std::vector<char> have( m->numBones, 0 );
		b->fxyz.resize( nv * 3 );
		b->fnrm.resize( nv * 3 );
		b->frgba.resize( nv * 4 );
		V3 L = gore::norm( ToV3( lightDir ) );
		const bool weighted = b->fleshWt.size() == nv;
		for ( size_t i = 0; i < nv; i++ ) {
			// blended over the bones the skin round it hangs on (FleshWeights), as the renderer
			// blends the skin
			V3 p { 0, 0, 0 }, n { 0, 0, 0 };
			const V3 rp = f.pos[i] * ( 1.0f / METRES );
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
				n = n + Dir( delta[bone], f.nrm[i] ) * w;
			}
			n = gore::norm( n );
			memcpy( &b->fxyz[i * 3], &p, sizeof( float ) * 3 );
			memcpy( &b->fnrm[i * 3], &n, sizeof( float ) * 3 );
			// raw and bloody: a thin pink-red layer under the skin, dark red muscle deeper; bone
			float tint[3];
			if ( m->head && f.depthCm[i] != 255 && f.depthCm[i] > 25 ) {
				tint[0] = 0.72f; tint[1] = 0.48f; tint[2] = 0.46f;     // brains
			} else if ( f.depthCm[i] == 255 ) {
				tint[0] = 0.85f; tint[1] = 0.78f; tint[2] = 0.66f;
			} else {
				float t = f.depthCm[i] / 2.0f, deep = f.depthCm[i] / 8.0f;
				t = t > 1 ? 1 : t;
				deep = deep > 1 ? 1 : deep;
				tint[0] = 0.78f + ( 0.55f - 0.78f ) * t - 0.2f * deep;
				tint[1] = 0.22f + ( 0.04f - 0.22f ) * t - 0.02f * deep;
				tint[2] = 0.18f + ( 0.04f - 0.18f ) * t - 0.02f * deep;
			}
			float lit = gore::dot( n, L );
			lit = lit < 0 ? 0 : lit;
			for ( int k = 0; k < 3; k++ ) {
				float c = tint[k] * ( ambient[k] + directed[k] * lit );
				b->frgba[i * 4 + k] = (unsigned char)( c > 255 ? 255 : ( c < 0 ? 0 : c ) );
			}
			b->frgba[i * 4 + 3] = 255;
		}
	}
	if ( f.idx.empty() ) {
		nv = 0;
	}
	b->fxyz.resize( nv * 3 );
	b->fnrm.resize( nv * 3 );
	b->frgba.resize( nv * 4 );
	// the lip (BuildLips): from the skin's cut edge, posed as the renderer poses the skin, straight in
	if ( !b->lips.empty() ) {
		const float depth = LIP_CELLS * b->vb.cell / METRES;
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
				const float tint[2][3] = { { 0.78f, 0.22f, 0.18f }, { 0.50f, 0.05f, 0.05f } };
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
	{
		const size_t want = f.idx.size() + b->lips.size() * 6;
		if ( b->fidx.size() != want ) {
			b->fidx.assign( f.idx.begin(), f.idx.end() );
			for ( size_t i = 0; i < b->lips.size(); i++ ) {
				const int v = (int)( nv + i * 4 );
				b->fidx.insert( b->fidx.end(), { v, v + 1, v + 2, v, v + 2, v + 3 } );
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
	}
	b->fleshVerts = dr.numFleshVerts;
	b->fleshIndexes = dr.numFleshIndexes;
	return RunsIntoDraw( *b );
}

}   // extern "C"
