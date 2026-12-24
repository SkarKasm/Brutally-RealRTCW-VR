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

// bloodruns.h -- blood running down a body, after TTWVR by KUPOkinz (the Dynamic Blood System)
//
// The design and every number here are KUPOkinz's, from TTWVR (Tale of Two Wastelands VR, a VR
// mod for Fallout: New Vegas), reverse-engineered from TTWVR.dll v1.2 with his permission and
// handed over as "Dynamic Blood System hand-off". Credit him in anything that uses it.
//
// A wound starts a handful of runs (3 to 24). Each run walks the body's own posed mesh one
// triangle at a time, down the way gravity pulls across the skin today, with a gentle meander,
// and records where it has been as triangle + barycentric points, so the trail stays glued to
// the skin however the body moves afterwards. A run that ends up hanging under an overhang (a
// chin, an arm) lets go as a falling drop. Nothing here knows the game: it needs a posed mesh
// (positions, triangles, welded vertex ids), the way down and a time step, and gives back the
// trails as ribbons lying on the skin, and the drops that fell.
//
// Units: TTWVR's are 70 a metre; RealRTCW's about 40 a metre. Every length and speed is
// multiplied by Settings::unit (40 / 70 = 0.5714 here).

#ifndef GORE_BLOODRUNS_H
#define GORE_BLOODRUNS_H

#include "gorecore.h"

#include <vector>
#include <stdint.h>

namespace blood {

using gore::V3;

// a mesh's shape that doesn't change as it moves: its triangles (3 vertex indexes each), which
// vertexes are the same point of the rest pose (welded: across UV and normal seams and from one
// surface to the next), each triangle's neighbour across each of its edges (edge k is the one
// opposite vertex k; -1 an open edge), and which way each triangle really faces (+1 / -1:
// models often have flipped winding, so the vertex normals decide)
struct Topology {
	std::vector<int> tri;
	std::vector<int> weld;
	std::vector<int> nbr;
	std::vector<signed char> flip;
	int NumTris() const { return (int)tri.size() / 3; }
	// restPos and restNrm: one per vertex
	void Build( const std::vector<V3> &restPos, const std::vector<V3> &restNrm, const std::vector<int> &tris, float weldDist );
};

struct Settings {
	float unit = 40.0f / 70.0f;     // game units per TTWVR unit
	int maxLive = 24;               // bleeding sites on one body at once (TTWVR's 24)
	int maxKept = 64;               // runs kept (drawn) on one body, finished ones included
	float scale = 1.0f;             // runs per wound (vr_goreLite takes fewer)
};

struct Point {
	int tri;
	float b[3];
	float noise, age;
	mutable int seen = -1;          // Holes::version gone was looked up for
	mutable bool gone = false;      // the skin isn't there any more
};

// where the skin has holes, finer than whole triangles: is it gone at this point of it?
struct Holes {
	bool ( *gone )( const void *ctx, int tri, const float b[3] );
	const void *ctx;
	int version;                    // changes when the answer can have
};

struct Run {
	int tri = -1;
	float b[3] = { 0, 0, 0 };
	float delay = 0, age = 0, life = 1, speed = 1, width = 0.3f;
	float seed = 0, freq = 1;
	float dist = 0, noise = 1;
	float clock = 0;                // since it started (keeps going once it has stopped: it soaks in)
	bool started = false, done = false;
	bool out = false;               // it has come out of its own wound onto the skin
	int kind = 0;                   // 0 a bullet's run, 1 a cut's
	std::vector<Point> pts;
};

struct Drip {
	V3 pos, vel;                    // mesh space
};

// enum for AddWound's kind
enum { WOUND_BULLET = 0, WOUND_HEAVY = 1, WOUND_STAB = 2, WOUND_DROP = 3, WOUND_EDGE = 4 };    // DROP: blood that landed on him; EDGE: a place on a torn wound's edge

class Bleeder {
public:
	explicit Bleeder( uint32_t seed = 0x9e3779b9u );

	// a wound on triangle tri at barycentrics b (pos: the mesh as posed now). size: the wound's
	// size in TTWVR's measure (2.4 a normal bullet wound). Returns the runs it started.
	int AddWound( const Topology &t, const std::vector<V3> &pos, const std::vector<uint8_t> *alive,
				  int tri, const float b[3], float size, int kind, const Settings &s );

	// one fixed step (TTWVR steps at 60 Hz): down is the way gravity pulls, in the mesh's space
	// (unit length). Drops that fall off are added to drips.
	void Step( const Topology &t, const std::vector<V3> &pos, const std::vector<uint8_t> *alive, const Holes *holes,
			   V3 down, float dt, const Settings &s, std::vector<Drip> *drips );

	bool Live() const;              // anything still running (or about to)
	bool Empty() const { return runs.empty(); }
	void Clear() { runs.clear(); }

	// the trails as ribbons on the skin: 2 vertexes a point (xyz, the skin's normal there, RGBA),
	// 6 indexes a stretch. lift: how far off the skin (units).
	void Build( const Topology &t, const std::vector<V3> &pos, const std::vector<uint8_t> *alive, const Holes *holes, const Settings &s,
				float lift, std::vector<float> &xyz, std::vector<float> &nrm, std::vector<unsigned char> &rgba,
				std::vector<int> &idx, int maxVerts ) const;

	const std::vector<Run> &Runs() const { return runs; }

private:
	uint32_t rng;
	std::vector<Run> runs;

	float Rand();
	void Record( Run &r );
	bool Trim( Run &r, const Topology &t, const std::vector<V3> &pos, const Settings &s );
};

// where a point of the mesh is now, and which way the skin faces there
V3 PointAt( const Topology &t, const std::vector<V3> &pos, int tri, const float b[3] );
V3 FaceNormal( const Topology &t, const std::vector<V3> &pos, int tri );

}   // namespace blood

#endif
