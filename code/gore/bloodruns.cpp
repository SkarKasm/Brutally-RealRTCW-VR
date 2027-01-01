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

// bloodruns.cpp -- blood running down a body, after TTWVR by KUPOkinz (see bloodruns.h)
//
// TTWVR.dll v1.2 functions this follows (hand-off "Key TTWVR addresses"):
//   0x1054d810 a wound's bleeding sites (AddWound), 0x10547740 one run's step (Step),
//   0x1056fb50 / 0x1056f500 recording a point / trimming to 36 (Record, Trim),
//   0x10565190 drawing the runs (Build).

#include "bloodruns.h"
#include "../cgame/cg_gore.h"

#include <math.h>
#include <string.h>
#include <unordered_map>
#include <algorithm>

namespace blood {

using gore::dot;
using gore::cross;
using gore::len;
using gore::norm;

static const int MAX_POINTS = 36;

// --------------------------------------------------------------------------- the mesh

void Topology::Build( const std::vector<V3> &restPos, const std::vector<V3> &restNrm, const std::vector<int> &tris, float weldDist ) {
	tri = tris;
	const int nv = (int)restPos.size(), nt = (int)tri.size() / 3;

	// the same point of the rest pose: one id
	weld.assign( nv, 0 );
	{
		std::unordered_map<uint64_t, int> cells;
		const float inv = 1.0f / ( weldDist > 1e-9f ? weldDist : 1e-4f );
		int next = 0;
		for ( int v = 0; v < nv; v++ ) {
			int64_t x = (int64_t)floorf( restPos[v].x * inv + 0.5f ), y = (int64_t)floorf( restPos[v].y * inv + 0.5f ),
					z = (int64_t)floorf( restPos[v].z * inv + 0.5f );
			uint64_t key = ( (uint64_t)( x & 0x1fffff ) << 42 ) | ( (uint64_t)( y & 0x1fffff ) << 21 ) | (uint64_t)( z & 0x1fffff );
			auto it = cells.find( key );
			if ( it == cells.end() ) {
				cells[key] = next;
				weld[v] = next++;
			} else {
				weld[v] = it->second;
			}
		}
	}

	// which way each triangle faces: as its vertex normals do, whatever its winding
	flip.assign( nt, 1 );
	std::vector<V3> faceN( nt );
	for ( int t = 0; t < nt; t++ ) {
		int a = tri[t * 3], b = tri[t * 3 + 1], c = tri[t * 3 + 2];
		V3 n = cross( restPos[b] - restPos[a], restPos[c] - restPos[a] );
		V3 vn = restNrm[a] + restNrm[b] + restNrm[c];
		if ( dot( n, vn ) < 0 ) {
			flip[t] = -1;
			n = n * -1.0f;
		}
		faceN[t] = norm( n );
	}

	// neighbours across welded edges (so a run goes on over a seam of the texture, or onto the
	// next surface of the model)
	std::unordered_map<uint64_t, std::vector<int>> edges;
	auto Key = [&]( int t, int k ) -> uint64_t {
		int a = weld[tri[t * 3 + ( k + 1 ) % 3]], b = weld[tri[t * 3 + ( k + 2 ) % 3]];
		if ( a > b ) {
			std::swap( a, b );
		}
		return ( (uint64_t)(uint32_t)a << 32 ) | (uint32_t)b;
	};
	for ( int t = 0; t < nt; t++ ) {
		for ( int k = 0; k < 3; k++ ) {
			int a = weld[tri[t * 3 + ( k + 1 ) % 3]], b = weld[tri[t * 3 + ( k + 2 ) % 3]];
			if ( a != b ) {
				edges[Key( t, k )].push_back( t * 3 + k );
			}
		}
	}
	nbr.assign( nt * 3, -1 );
	for ( int t = 0; t < nt; t++ ) {
		for ( int k = 0; k < 3; k++ ) {
			int a = weld[tri[t * 3 + ( k + 1 ) % 3]], b = weld[tri[t * 3 + ( k + 2 ) % 3]];
			if ( a == b ) {
				continue;
			}
			const std::vector<int> &list = edges[Key( t, k )];
			float best = -2.0f;
			for ( int e : list ) {
				int o = e / 3;
				if ( o == t ) {
					continue;
				}
				// (more than two on one edge, a fin or a doubled layer: the one that carries on the
				// surface most smoothly)
				float d = dot( faceN[t], faceN[o] );
				if ( d > best ) {
					best = d;
					nbr[t * 3 + k] = o;
				}
			}
		}
	}
}

V3 FaceNormal( const Topology &t, const std::vector<V3> &pos, int tri ) {
	const int *v = &t.tri[tri * 3];
	V3 n = norm( cross( pos[v[1]] - pos[v[0]], pos[v[2]] - pos[v[0]] ) );
	return t.flip[tri] < 0 ? n * -1.0f : n;
}

V3 PointAt( const Topology &t, const std::vector<V3> &pos, int tri, const float b[3] ) {
	const int *v = &t.tri[tri * 3];
	return pos[v[0]] * b[0] + pos[v[1]] * b[1] + pos[v[2]] * b[2];
}

static bool Alive( const std::vector<uint8_t> *alive, int tri ) {
	return !alive || tri >= (int)alive->size() || ( *alive )[tri];
}

// the skin at this point of it isn't there: its triangle is gone, or it is in a hole in it
static bool Gone( const std::vector<uint8_t> *alive, const Holes *holes, int tri, const float b[3] ) {
	return !Alive( alive, tri ) || ( holes && holes->gone( holes->ctx, tri, b ) );
}

// --------------------------------------------------------------------------- walking the skin

enum { WALK_OK, WALK_BLOCKED, WALK_DRIP };

// move a point (tri, b) by move across the posed mesh: where it would leave its triangle it
// carries on in the neighbour, the rest of the move laid onto that one's plane. At an open edge
// (a cut-off mesh, a neckline) that lies level it lets go (a drop); a sloping one it slides along,
// down to its lower end. How far it went.
static float Walk( const Topology &t, const std::vector<V3> &pos, const std::vector<uint8_t> *alive,
				   int &tri, float b[3], V3 move, V3 down, int &result ) {
	float went = 0;
	result = WALK_OK;
	for ( int hop = 0; hop < 12; hop++ ) {
		const int *v = &t.tri[tri * 3];
		V3 p0 = pos[v[0]], e1 = pos[v[1]] - p0, e2 = pos[v[2]] - p0;
		V3 n = norm( cross( e1, e2 ) );
		float want = len( move );
		if ( want < 1e-6f ) {
			break;
		}
		V3 m = move - n * dot( n, move );
		float ml = len( m );
		if ( ml < 1e-7f ) {
			break;
		}
		m = m * ( want / ml );      // (the same length, on this triangle's plane)
		float d11 = dot( e1, e1 ), d12 = dot( e1, e2 ), d22 = dot( e2, e2 );
		float det = d11 * d22 - d12 * d12;
		if ( det < 1e-12f ) {
			result = WALK_BLOCKED;
			break;
		}
		float du = ( dot( m, e1 ) * d22 - dot( m, e2 ) * d12 ) / det;
		float dv = ( dot( m, e2 ) * d11 - dot( m, e1 ) * d12 ) / det;
		float db[3] = { -du - dv, du, dv };
		float tt = 1.0f;
		int edge = -1;
		for ( int k = 0; k < 3; k++ ) {
			if ( db[k] < -1e-9f ) {
				float tk = -b[k] / db[k];
				if ( tk < tt ) {
					tt = tk;
					edge = k;
				}
			}
		}
		if ( tt < 0 ) {
			tt = 0;
		}
		for ( int k = 0; k < 3; k++ ) {
			b[k] += db[k] * tt;
		}
		went += want * tt;
		if ( edge < 0 ) {
			break;
		}
		b[edge] = 0;
		{
			float s = b[0] + b[1] + b[2];
			for ( int k = 0; k < 3; k++ ) {
				b[k] = b[k] < 0 ? 0 : b[k] / ( s > 1e-9f ? s : 1 );
			}
		}
		move = m * ( 1.0f - tt );
		int ia = ( edge + 1 ) % 3, ib = ( edge + 2 ) % 3;
		int nb = t.nbr[tri * 3 + edge];
		if ( nb < 0 || !Alive( alive, nb ) ) {
			// an open edge (or the skin shot away past it)
			V3 pa = pos[v[ia]], pb = pos[v[ib]], ed = pb - pa;
			float el = len( ed );
			if ( nb >= 0 || el < 1e-6f ) {
				result = nb >= 0 ? WALK_BLOCKED : WALK_DRIP;    // (into a hole: it runs in there, out of sight)
				break;
			}
			ed = ed * ( 1.0f / el );
			if ( fabsf( dot( ed, down ) ) < 0.3f ) {
				result = WALK_DRIP;     // level: it drips off the edge
				break;
			}
			// slide along it, to its lower end
			int lowK = dot( pb - pa, down ) > 0 ? ib : ia, highK = lowK == ia ? ib : ia;
			float along = len( move );
			float toLow = el * b[highK];        // how far to the lower end
			if ( toLow < 1e-6f ) {
				result = WALK_BLOCKED;
				break;
			}
			float f = along > toLow ? 1.0f : along / toLow;
			float moved = b[highK] * f;
			b[highK] -= moved;
			b[lowK] += moved;
			went += toLow * f;
			if ( f >= 1.0f ) {
				result = WALK_BLOCKED;
			}
			break;
		}
		// on into the neighbour: the same point of the shared edge
		int wa = t.weld[v[ia]], wb = t.weld[v[ib]];
		const int *nv = &t.tri[nb * 3];
		float nbBary[3] = { 0, 0, 0 };
		int found = 0;
		for ( int k = 0; k < 3; k++ ) {
			if ( t.weld[nv[k]] == wa && !( found & 1 ) ) {
				nbBary[k] = b[ia];
				found |= 1;
			} else if ( t.weld[nv[k]] == wb && !( found & 2 ) ) {
				nbBary[k] = b[ib];
				found |= 2;
			}
		}
		if ( found != 3 ) {
			result = WALK_BLOCKED;
			break;
		}
		tri = nb;
		memcpy( b, nbBary, sizeof( nbBary ) );
	}
	return went;
}

// --------------------------------------------------------------------------- the runs

Bleeder::Bleeder( uint32_t seed ) : rng( seed ? seed : 0x9e3779b9u ) {}

// TTWVR's: xorshift32, then (x % 100000) / 100000
float Bleeder::Rand() {
	rng ^= rng << 13;
	rng ^= rng >> 17;
	rng ^= rng << 5;
	return ( rng % 100000u ) / 100000.0f;
}

bool Bleeder::Live() const {
	for ( const Run &r : runs ) {
		if ( !r.done ) {
			return true;
		}
	}
	return false;
}

int Bleeder::AddWound( const Topology &t, const std::vector<V3> &pos, const std::vector<uint8_t> *alive,
					   int tri, const float b[3], float size, int kind, const Settings &s ) {
	if ( tri < 0 || tri >= t.NumTris() ) {
		return 0;
	}
	const bool heavy = kind == WOUND_HEAVY, stab = kind == WOUND_STAB, drop = kind == WOUND_DROP, edge = kind == WOUND_EDGE;
	float scale = size / 2.4f;
	scale = scale < 0.8f ? 0.8f : ( scale > 1.6f ? 1.6f : scale );

	int count = heavy ? 14 + (int)( Rand() * 10.99f ) : 3 + (int)( powf( Rand(), 1.3f ) * 17.99f );
	int inTurn = heavy ? 8 : 4 + (int)( Rand() * 2.99f );
	count = (int)( count * s.scale + 0.5f );
	if ( count < 1 ) {
		count = 1;
	}
	if ( drop ) {
		count = size > 2.0f ? 2 : 1;     // (a landed drop: a run or two of its own)
		inTurn = count;
	}
	if ( edge ) {
		count = 1 + (int)( Rand() * 1.99f );     // (there are many of them round one wound)
		inTurn = 1;
	}
	float first = 0.03f + Rand() * 0.1f, gap = 0.05f + Rand() * 0.1f;

	int live = 0;
	for ( const Run &r : runs ) {
		live += !r.done;
	}
	int added = 0;
	for ( int i = 0; i < count && live < s.maxLive; i++, live++ ) {
		Run r;
		r.kind = stab ? 1 : 0;
		r.delay = i < inTurn ? first + gap * i : ( heavy ? first + 0.15f + Rand() : first + 0.3f + Rand() * 2.2f );
		r.life = heavy ? 8 + Rand() * 16 : 3 + Rand() * 13;
		r.speed = ( 1.6f + Rand() * 2.4f ) * s.unit;
		r.width = ( 0.28f + Rand() * 0.17f ) * 1.5f * scale * s.unit;
		r.seed = Rand() * 6.28f;
		r.freq = 0.8f + Rand() * 2;
		if ( drop ) {       // blood that landed on him: it runs a little way, and soaks in
			r.life = 1.0f + Rand() * 2.5f;
			r.width *= 0.7f;
			r.delay = 0.05f + Rand() * 0.2f;
		}
		if ( edge ) {
			r.life = 4 + Rand() * 10;
			r.delay = Rand() * 1.5f;
		}
		if ( stab ) {       // a cut: short, slow, thin
			r.life = 1.5f + Rand() * 2.5f;
			r.speed *= 0.6f;
			r.width *= 0.5f;
		}
		// it starts a short hop from the middle of the wound, so the runs of one wound fan out a
		// little (Real Blood's choice: TTWVR's own start wasn't recovered)
		r.tri = tri;
		memcpy( r.b, b, sizeof( r.b ) );
		{
			V3 n = FaceNormal( t, pos, tri ), u = norm( cross( n, fabsf( n.z ) < 0.9f ? V3{ 0, 0, 1 } : V3{ 1, 0, 0 } ) );
			V3 w = cross( n, u );
			float ang = Rand() * 6.2832f, hop = Rand() * 1.5f * r.width;
			int res;
			Walk( t, pos, alive, r.tri, r.b, ( u * cosf( ang ) + w * sinf( ang ) ) * hop, n * -1.0f, res );
		}
		runs.push_back( r );
		added++;
	}
	// too many kept: the oldest finished ones go first
	while ( (int)runs.size() > s.maxKept ) {
		auto it = std::find_if( runs.begin(), runs.end(), []( const Run &r ) { return r.done; } );
		if ( it == runs.end() ) {
			it = runs.begin();
		}
		runs.erase( it );
	}
	return added;
}

void Bleeder::Record( Run &r ) {
	r.noise = r.noise * 0.6f + ( Rand() * 0.6f + 0.7f ) * 0.4f;
	Point p;
	p.tri = r.tri;
	memcpy( p.b, r.b, sizeof( p.b ) );
	p.noise = r.noise;
	p.age = r.age;
	r.pts.push_back( p );
}

// full: the middle point that strays least from the line through its neighbours goes, if it
// strays under 0.08 and they're no more than 4 apart. If none will do, the run ends.
bool Bleeder::Trim( Run &r, const Topology &t, const std::vector<V3> &pos, const Settings &s ) {
	int best = -1;
	float bestDev = 0.08f * s.unit;
	const float reach = 4.0f * s.unit;
	for ( int i = 1; i + 1 < (int)r.pts.size(); i++ ) {
		V3 a = PointAt( t, pos, r.pts[i - 1].tri, r.pts[i - 1].b ), m = PointAt( t, pos, r.pts[i].tri, r.pts[i].b ),
		   c = PointAt( t, pos, r.pts[i + 1].tri, r.pts[i + 1].b );
		V3 ac = c - a;
		float l = len( ac );
		if ( l > reach ) {
			continue;
		}
		float dev = l > 1e-6f ? len( cross( m - a, ac ) ) / l : len( m - a );
		if ( dev < bestDev ) {
			bestDev = dev;
			best = i;
		}
	}
	if ( best < 0 ) {
		return false;
	}
	r.pts.erase( r.pts.begin() + best );
	return true;
}

void Bleeder::Step( const Topology &t, const std::vector<V3> &pos, const std::vector<uint8_t> *alive, const Holes *holes,
					V3 down, float dt, const Settings &s, std::vector<Drip> *drips ) {
	const float minStep = 0.55f * s.unit;
	for ( Run &r : runs ) {
		if ( r.started ) {
			r.clock += dt;
		}
		if ( r.done ) {
			continue;
		}
		if ( !r.started ) {
			r.delay -= dt;
			if ( r.delay > 0 ) {
				continue;
			}
			r.started = true;
			// out of the hole first: down to its edge, and it starts there (there is no skin in the
			// hole for it to run on, only air)
			r.out = !Gone( alive, holes, r.tri, r.b );
			for ( int i = 0; i < 48 && !r.out; i++ ) {
				V3 n = FaceNormal( t, pos, r.tri ), dn = down - n * dot( n, down );
				if ( len( dn ) < 0.08f ) {
					break;
				}
				int res;
				Walk( t, pos, nullptr, r.tri, r.b, norm( dn ) * ( 0.25f * s.unit ), down, res );
				r.out = !Gone( alive, holes, r.tri, r.b );
				if ( res != WALK_OK ) {
					break;
				}
			}
			if ( !r.out ) {
				r.done = true;
				continue;
			}
			Record( r );        // where it starts
		}
		if ( Gone( alive, holes, r.tri, r.b ) ) {
			r.done = true;      // the skin it was on was shot away
			continue;
		}
		r.age += dt;
		if ( r.age >= r.life ) {
			r.done = true;
			if ( r.dist > minStep * 0.2f ) {
				Record( r );
			}
			continue;
		}
		float budget = powf( 1.0f - r.age / r.life, 0.7f ) * r.speed * dt;
		for ( int guard = 0; budget > 0.0001f * s.unit && guard < 64; guard++ ) {
			V3 n = FaceNormal( t, pos, r.tri );
			V3 dn = down - n * dot( n, down );
			float slope = len( dn );
			if ( slope < 0.08f ) {
				// flat here: it stops, or, hanging under something, it lets go as a drop
				if ( -dot( n, down ) < -0.3f ) {
					if ( drips ) {
						drips->push_back( { PointAt( t, pos, r.tri, r.b ), down * ( 0.5f * r.speed ) } );
					}
					Record( r );
					r.done = true;
				}
				break;
			}
			float sf = slope < 0.3f ? slope / 0.3f : 1.0f;      // flat places slow it
			float a = sinf( r.age * r.freq * 2.7f + r.seed * 1.9f ) * 0.06f + sinf( r.age * r.freq + r.seed ) * 0.1f;
			V3 d = dn * ( 1.0f / slope );
			d = d * cosf( a ) + cross( n, d ) * sinf( a );      // a gentle meander
			float step = ( minStep - r.dist ) / sf;
			float lo = 0.01f * s.unit;
			step = step < lo ? lo : step;
			step = step > budget ? budget : step;
			int res;
			const int wasTri = r.tri;
			const float wasB[3] = { r.b[0], r.b[1], r.b[2] };
			float went = Walk( t, pos, alive, r.tri, r.b, d * ( step * sf ), down, res );
			budget -= step;
			if ( Gone( alive, holes, r.tri, r.b ) ) {
				// the edge of a hole: it runs in there, out of sight, and drips
				r.tri = wasTri;
				memcpy( r.b, wasB, sizeof( r.b ) );
				if ( drips ) {
					drips->push_back( { PointAt( t, pos, r.tri, r.b ), down * ( 0.5f * r.speed ) } );
				}
				Record( r );
				r.done = true;
				break;
			}
			r.dist += went;
			if ( r.dist >= minStep ) {
				if ( (int)r.pts.size() >= MAX_POINTS && !Trim( r, t, pos, s ) ) {
					r.done = true;
					break;
				}
				Record( r );
				r.dist = 0;
			}
			if ( res == WALK_DRIP ) {
				if ( drips ) {
					drips->push_back( { PointAt( t, pos, r.tri, r.b ), d * ( 0.5f * r.speed ) } );
				}
				Record( r );
				r.done = true;
				break;
			}
			if ( res == WALK_BLOCKED ) {
				break;      // (stuck for now: it may go on once the body has moved)
			}
		}
	}
}

// --------------------------------------------------------------------------- drawing them

void Bleeder::Build( const Topology &t, const std::vector<V3> &pos, const std::vector<uint8_t> *alive, const Holes *holes, const Settings &s,
					 float lift, std::vector<float> &xyz, std::vector<float> &nrm, std::vector<unsigned char> &rgba,
					 std::vector<int> &idx, int maxVerts ) const {
	const float joinDist = 4.2f * s.unit;       // (only neighbours this close are joined: a run that
	const float widest = 1.4f * s.unit;         // crossed a seam never draws a line through the body)
	std::vector<V3> P, N;
	std::vector<float> W, C;
	for ( const Run &r : runs ) {
		if ( !r.started || r.pts.empty() ) {
			continue;
		}
		const int n = (int)r.pts.size() + ( r.done ? 0 : 1 );     // (and where it has got to)
		if ( n < 2 ) {
			continue;
		}
		if ( (int)xyz.size() / 3 + n * 2 + 2 > maxVerts ) {
			break;
		}
		P.resize( n );
		N.resize( n );
		W.resize( n );
		C.resize( n );
		std::vector<char> ok( n, 1 );
		for ( int i = 0; i < n; i++ ) {
			const bool head = i == (int)r.pts.size();
			int tri = head ? r.tri : r.pts[i].tri;
			const float *b = head ? r.b : r.pts[i].b;
			float noise = head ? r.noise : r.pts[i].noise, age = head ? r.age : r.pts[i].age;
			if ( head ) {
				ok[i] = !Gone( alive, holes, tri, b );
			} else {
				const Point &pt = r.pts[i];
				if ( !holes || pt.seen != holes->version ) {
					pt.seen = holes ? holes->version : -1;
					pt.gone = holes && holes->gone( holes->ctx, tri, b );
				}
				ok[i] = Alive( alive, tri ) && !pt.gone;
			}
			P[i] = PointAt( t, pos, tri, b );
			N[i] = FaceNormal( t, pos, tri );
			// fat at the wound, thinner to the tip; older blood thinner, as if it has soaked in
			float tt = (float)i / ( n - 1 ), u = 1.0f - tt;
			float soak = expf( -( r.clock - age ) / 3.0f );
			float w = ( soak * 0.25f + 0.75f ) * noise * r.width * ( 1.0f - 0.5f * tt ) * ( 0.4f * u * u + 1.0f );
			W[i] = w > widest ? widest : w;
			// fresh blood the reference red, drying darker
			C[i] = expf( -( r.clock - age ) / 25.0f );
		}
		int base = -1;      // first vertex of the strip being drawn
		for ( int i = 0; i < n; i++ ) {
			bool join = i > 0 && ok[i] && ok[i - 1] && len( P[i] - P[i - 1] ) < joinDist;
			if ( !ok[i] ) {
				base = -1;
				continue;
			}
			V3 along = ( i + 1 < n ? P[i + 1] : P[i] ) - ( i > 0 ? P[i - 1] : P[i] );
			V3 side = norm( cross( N[i], along ) );
			if ( len( side ) < 0.5f ) {
				side = norm( cross( N[i], fabsf( N[i].z ) < 0.9f ? V3{ 0, 0, 1 } : V3{ 1, 0, 0 } ) );
			}
			V3 c = P[i] + N[i] * lift;
			float hw = W[i] * 0.5f;
			if ( i == n - 1 ) {
				hw *= 0.35f;        // (the tip comes to a rounded point)
			}
			int v0 = (int)xyz.size() / 3;
			V3 q[2] = { c - side * hw, c + side * hw };
			// the one blood (cg_gore.h): a little darker as it dries
			float f = C[i], k = 255.0f * ( 0.85f + 0.15f * f );
			unsigned char col[4] = { (unsigned char)( GORE_BLOOD_R * k + 0.5f ), (unsigned char)( GORE_BLOOD_G * k + 0.5f ), (unsigned char)( GORE_BLOOD_B * k + 0.5f ), 255 };
			for ( int e = 0; e < 2; e++ ) {
				xyz.push_back( q[e].x ); xyz.push_back( q[e].y ); xyz.push_back( q[e].z );
				nrm.push_back( N[i].x ); nrm.push_back( N[i].y ); nrm.push_back( N[i].z );
				for ( int k2 = 0; k2 < 4; k2++ ) {
					rgba.push_back( col[k2] );
				}
			}
			if ( join && base >= 0 ) {
				int p0 = v0 - 2;
				idx.push_back( p0 ); idx.push_back( p0 + 1 ); idx.push_back( v0 + 1 );
				idx.push_back( p0 ); idx.push_back( v0 + 1 ); idx.push_back( v0 );
			}
			base = v0;
		}
	}
}

}   // namespace blood
