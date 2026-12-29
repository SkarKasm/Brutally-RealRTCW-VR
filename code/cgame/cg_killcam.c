/*
===========================================================================
Copyright (C) 2026 RealRTCW-VR contributors

This file is part of RealRTCW-VR, and is under the same license as RealRTCW (GPL v3).
===========================================================================
*/

/*
==============================================================================

The kill cam (cg_killCam), after MoH Brutal Assault's (its cg_xray.cpp)

A good kill of the player's (the server says which: "vrkillcam", G_VRX_KillCam) is shown again
from outside, in cuts as a film would, while the world waits (the server holds everyone still):
  KC_MUZZLE  the player himself, from in front and to the side, as his gun goes off
  KC_FLY     the bullet from its side, the ground going past behind it
  KC_CHASE   from behind it, the man it is meant for coming nearer
  KC_NEAR    from beside him, the bullet coming in: the moment it gets there the body goes
  KC_AFTER   slow motion, round him as he falls; then back to the player's own eyes.

The bodies' physics (ragdolls, the Jolt world) run on cg.physTime, which this holds still until
the bullet gets there and slows at the end (CG_KillCam_Clock), so he is seen alive as it comes and
falls when it hits. Everything here runs on the real clock. In VR it's off unless cg_killCamVR 1
(a camera that moves the player's head about is not for a headset); the server is told at once.

==============================================================================
*/

#include "cg_local.h"

enum { KC_OFF, KC_MUZZLE, KC_FLY, KC_CHASE, KC_NEAR, KC_AFTER };

static const float kcSeconds[] = { 0, 1.1f, 1.2f, 1.2f, 0.8f, 2.2f };

#define KC_SLOW     0.15f       // the clock at the start of KC_AFTER
#define KC_PUFFS    48

static vmCvar_t cg_killCam;
static vmCvar_t cg_killCamVR;
static qboolean kcRegistered;

static struct {
	int      phase;
	int      victim, mod, metres;
	qboolean headshot;
	vec3_t   start, hit, dir, side, up;
	float    dist;
	float    t;             // seconds into the phase
	int      lastMs;
	vec3_t   bullet;        // as of this frame
	float    along;         // and how far it has got
	qboolean arrived;
	float    rate;          // the bodies' clock: 0 still, 1 as ever
	float    camSide;       // which side the cameras are on
	vec3_t   puffs[KC_PUFFS];
	int      numPuffs;
	float    lastPuff;
	qhandle_t bulletModel, puffShader, white;
	char     caption[64];
} kc;

static void CG_KillCam_Register( void ) {
	if ( kcRegistered ) {
		return;
	}
	trap_Cvar_Register( &cg_killCam, "cg_killCam", "1", CVAR_ARCHIVE );
	trap_Cvar_Register( &cg_killCamVR, "cg_killCamVR", "0", CVAR_ARCHIVE );
	kcRegistered = qtrue;
}

qboolean CG_KillCam_Active( void ) {
	return kc.phase != KC_OFF;
}

static void CG_KillCam_Stop( void ) {
	if ( kc.phase != KC_OFF ) {
		trap_SendClientCommand( "vrkillcamdone" );
	}
	kc.phase = KC_OFF;
	kc.rate = 1;
}

static const char *CG_KillCam_Weapon( int mod ) {
	switch ( mod ) {
	case MOD_SNIPERRIFLE:   return "Mauser, scoped";
	case MOD_DELISLESCOPE:  return "De Lisle, scoped";
	case MOD_SNOOPERSCOPE:  return "Garand, scoped";
	case MOD_MAUSER:        return "Mauser";
	case MOD_GARAND:        return "Garand";
	case MOD_MOSIN:         return "Mosin";
	case MOD_THOMPSON:      return "Thompson";
	case MOD_MP40:          return "MP40";
	case MOD_STEN:          return "Sten";
	case MOD_LUGER:         return "Luger";
	case MOD_COLT:          return "Colt";
	case MOD_BAR:           return "BAR";
	case MOD_PPSH:          return "PPSh";
	default:                return NULL;
	}
}

/*
=================
CG_KillCam_Command

"vrkillcam <victim> <from x y z> <hit x y z> <mod> <headshot> <metres>"
=================
*/
void CG_KillCam_Command( void ) {
	const char *w;
	vec3_t worldUp = { 0, 0, 1 };
	int i;

	CG_KillCam_Register();
	trap_Cvar_Update( &cg_killCam );
	trap_Cvar_Update( &cg_killCamVR );
	if ( trap_Argc() < 11 || !cg_killCam.integer || ( cgvr.active && !cg_killCamVR.integer ) || cg.demoPlayback ) {
		trap_SendClientCommand( "vrkillcamdone" );
		return;
	}
	memset( &kc, 0, sizeof( kc ) );
	kc.victim = atoi( CG_Argv( 1 ) );
	for ( i = 0; i < 3; i++ ) {
		kc.start[i] = atof( CG_Argv( 2 + i ) );
		kc.hit[i] = atof( CG_Argv( 5 + i ) );
	}
	kc.mod = atoi( CG_Argv( 8 ) );
	kc.headshot = atoi( CG_Argv( 9 ) ) != 0;
	kc.metres = atoi( CG_Argv( 10 ) );
	VectorSubtract( kc.hit, kc.start, kc.dir );
	kc.dist = VectorNormalize( kc.dir );
	if ( kc.dist < 32 || kc.victim <= 0 || kc.victim >= MAX_GENTITIES ) {
		trap_SendClientCommand( "vrkillcamdone" );
		return;
	}
	// the muzzle: a little ahead of his eye, down and to the right, where his gun is
	{
		vec3_t fwd, right, up;
		AngleVectors( cg.predictedPlayerState.viewangles, fwd, right, up );
		VectorMA( kc.start, 18, fwd, kc.start );
		VectorMA( kc.start, 5, right, kc.start );
		VectorMA( kc.start, -5, up, kc.start );
		VectorSubtract( kc.hit, kc.start, kc.dir );
		kc.dist = VectorNormalize( kc.dir );
	}
	CrossProduct( kc.dir, worldUp, kc.side );
	if ( VectorNormalize( kc.side ) < 0.1f ) {
		VectorSet( kc.side, 1, 0, 0 );
	}
	CrossProduct( kc.side, kc.dir, kc.up );
	VectorNormalize( kc.up );
	kc.camSide = random() < 0.5f ? -1.0f : 1.0f;
	kc.bulletModel = trap_R_RegisterModel( "models/weapons/shells/m_shell.md3" );
	kc.puffShader = trap_R_RegisterShader( "smokePuff" );
	kc.white = trap_R_RegisterShader( "white" );
	w = CG_KillCam_Weapon( kc.mod );
	Com_sprintf( kc.caption, sizeof( kc.caption ), "%s%s%i m%s%s", kc.headshot ? "Head shot, " : "",
				 "", kc.metres, w ? ", " : "", w ? w : "" );
	kc.phase = KC_MUZZLE;
	kc.lastMs = trap_Milliseconds();
	kc.rate = 0;
	VectorCopy( kc.start, kc.bullet );
}

/*
=================
CG_KillCam_Clock

Each frame, before the physics: the cam's own time on the real clock, and cg.physTime, the
bodies' clock, held still until the bullet gets there.
=================
*/
void CG_KillCam_Clock( void ) {
	static int lastTime;
	static float carry;
	int now, ms, d;

	if ( !cg.physTime || cg.time < lastTime || cg.time - lastTime > 1000 ) {
		cg.physTime = cg.time;      // (a new map, a load, a long pause)
		lastTime = cg.time;
		carry = 0;
	}
	d = cg.time - lastTime;
	lastTime = cg.time;

	if ( kc.phase != KC_OFF ) {
		now = trap_Milliseconds();
		ms = now - kc.lastMs;
		kc.lastMs = now;
		if ( ms < 0 || ms > 200 ) {
			ms = 16;
		}
		kc.t += ms * 0.001f;
		if ( kc.t >= kcSeconds[kc.phase] ) {
			kc.t -= kcSeconds[kc.phase];
			kc.phase++;
			if ( kc.phase > KC_AFTER || cg.snap->ps.stats[STAT_HEALTH] <= 0 ) {
				CG_KillCam_Stop();
			}
		}
	}
	if ( kc.phase != KC_OFF ) {
		// the bullet: out of the muzzle in KC_MUZZLE's second half, there at KC_NEAR's end
		float u = 0;
		switch ( kc.phase ) {
		case KC_MUZZLE: u = kc.t > 0.55f ? ( kc.t - 0.55f ) / ( kcSeconds[KC_MUZZLE] - 0.55f ) * 0.08f : 0; break;
		case KC_FLY:    u = 0.08f + 0.42f * ( kc.t / kcSeconds[KC_FLY] ); break;
		case KC_CHASE:  u = 0.5f + 0.4f * ( kc.t / kcSeconds[KC_CHASE] ); break;
		case KC_NEAR:   u = 0.9f + 0.1f * ( kc.t / kcSeconds[KC_NEAR] ); break;
		default:        u = 1.0f; break;
		}
		kc.along = u * kc.dist;
		VectorMA( kc.start, kc.along, kc.dir, kc.bullet );
		if ( kc.phase >= KC_AFTER ) {
			if ( !kc.arrived ) {
				// it's there: a bone goes (z_vr_mohfx.pk3)
				sfxHandle_t s = trap_S_RegisterSound( va( "sound/vr/bone_break%i.wav", 1 + rand() % 10 ) );
				if ( s ) {
					trap_S_StartLocalSound( s, CHAN_LOCAL_SOUND );
				}
			}
			kc.arrived = qtrue;
			// slow at first, then up to speed
			kc.rate = KC_SLOW + ( 1.0f - KC_SLOW ) * ( kc.t / kcSeconds[KC_AFTER] ) * ( kc.t / kcSeconds[KC_AFTER] );
		} else {
			kc.rate = 0;
		}
		// the trail it leaves
		if ( kc.phase > KC_MUZZLE && kc.phase < KC_AFTER && kc.along - kc.lastPuff > 10.0f ) {
			kc.lastPuff = kc.along;
			VectorCopy( kc.bullet, kc.puffs[kc.numPuffs % KC_PUFFS] );
			kc.numPuffs++;
		}
	} else {
		kc.rate = 1;
	}
	carry += d * kc.rate;
	ms = (int)carry;
	carry -= ms;
	cg.physTime += ms;
}

// how fast the bodies' clock runs (1: as ever)
float CG_KillCam_Rate( void ) {
	return kc.phase != KC_OFF ? kc.rate : 1.0f;
}

// a clear place for the camera at want, looking at at: pulled in short of a wall
static void CG_KillCam_Place( const vec3_t at, const vec3_t want, vec3_t out ) {
	trace_t tr;
	vec3_t mins = { -4, -4, -4 }, maxs = { 4, 4, 4 };

	CG_Trace( &tr, at, mins, maxs, want, cg.snap->ps.clientNum, MASK_SOLID );
	VectorCopy( tr.endpos, out );
}

static void CG_KillCam_Look( const vec3_t from, const vec3_t at ) {
	vec3_t d;

	VectorCopy( from, cg.refdef.vieworg );
	VectorSubtract( at, from, d );
	if ( VectorNormalize( d ) < 0.01f ) {
		VectorCopy( kc.dir, d );
	}
	vectoangles( d, cg.refdefViewAngles );
	AnglesToAxis( cg.refdefViewAngles, cg.refdef.viewaxis );
}

/*
=================
CG_KillCam_View

After the view's worked out: where the camera is instead.
=================
*/
void CG_KillCam_View( void ) {
	vec3_t want, at, target, from;
	centity_t *v;
	float f;

	if ( kc.phase == KC_OFF ) {
		return;
	}
	v = &cg_entities[kc.victim];
	VectorCopy( kc.hit, target );
	if ( v->currentValid || v->interpolate ) {
		VectorCopy( v->lerpOrigin, target );
		target[2] = kc.hit[2];
	}
	switch ( kc.phase ) {
	case KC_MUZZLE:
		// in front of him and to the side, looking back at his gun
		f = kc.t / kcSeconds[KC_MUZZLE];
		VectorMA( kc.start, 60 - 14 * f, kc.dir, want );
		VectorMA( want, 26 * kc.camSide, kc.side, want );
		VectorMA( want, 6, kc.up, want );
		CG_KillCam_Place( kc.start, want, from );
		VectorMA( kc.start, -10, kc.dir, at );
		CG_KillCam_Look( from, at );
		break;
	case KC_FLY:
		// beside the bullet, keeping up with it
		VectorMA( kc.bullet, -10, kc.dir, want );
		VectorMA( want, 14 * kc.camSide, kc.side, want );
		VectorMA( want, 3, kc.up, want );
		CG_KillCam_Place( kc.bullet, want, from );
		VectorMA( kc.bullet, 6, kc.dir, at );
		CG_KillCam_Look( from, at );
		break;
	case KC_CHASE:
		// behind it, him ahead
		VectorMA( kc.bullet, -22, kc.dir, want );
		VectorMA( want, 3 * kc.camSide, kc.side, want );
		VectorMA( want, 4, kc.up, want );
		CG_KillCam_Place( kc.bullet, want, from );
		CG_KillCam_Look( from, target );
		break;
	case KC_NEAR:
		// beside him, the bullet coming in
		VectorMA( kc.hit, -40, kc.dir, want );
		VectorMA( want, 46 * kc.camSide, kc.side, want );
		VectorMA( want, 8, kc.up, want );
		CG_KillCam_Place( kc.hit, want, from );
		CG_KillCam_Look( from, kc.hit );
		break;
	default:
		// round him as he falls
		{
			float a = kc.camSide * ( 0.6f + 1.1f * ( kc.t / kcSeconds[KC_AFTER] ) );
			vec3_t round;
			VectorScale( kc.side, cos( a ) * 70, round );
			VectorMA( round, -sin( a ) * 70 * kc.camSide, kc.dir, round );
			VectorAdd( target, round, want );
			want[2] = kc.hit[2] + 18 - 10 * ( kc.t / kcSeconds[KC_AFTER] );
			at[0] = target[0];
			at[1] = target[1];
			at[2] = kc.hit[2] - 14 * ( kc.t / kcSeconds[KC_AFTER] );
			CG_KillCam_Place( at, want, from );
			CG_KillCam_Look( from, at );
		}
		break;
	}
}

/*
=================
CG_KillCam_Add

The bullet and its trail, in the scene.
=================
*/
void CG_KillCam_Add( void ) {
	refEntity_t re;
	int i, n;

	if ( kc.phase == KC_OFF ) {
		return;
	}
	if ( !kc.arrived && ( kc.phase > KC_MUZZLE || kc.t > 0.55f ) && kc.bulletModel ) {
		memset( &re, 0, sizeof( re ) );
		re.reType = RT_MODEL;
		re.hModel = kc.bulletModel;
		VectorCopy( kc.bullet, re.origin );
		VectorCopy( kc.bullet, re.oldorigin );
		VectorCopy( kc.bullet, re.lightingOrigin );
		// along the shot, turning as it goes
		VectorCopy( kc.dir, re.axis[0] );
		{
			float spin = kc.along * 0.08f;
			vec3_t s, u;
			VectorScale( kc.side, cos( spin ), s );
			VectorMA( s, sin( spin ), kc.up, s );
			CrossProduct( kc.dir, s, u );
			VectorCopy( s, re.axis[1] );
			VectorCopy( u, re.axis[2] );
		}
		re.renderfx = RF_LIGHTING_ORIGIN | RF_MINLIGHT;
		trap_R_AddRefEntityToScene( &re );
	}
	n = kc.numPuffs < KC_PUFFS ? kc.numPuffs : KC_PUFFS;
	for ( i = 0; i < n && kc.puffShader; i++ ) {
		float age = ( kc.along - Distance( kc.puffs[i], kc.start ) ) / 400.0f;
		if ( age < 0 || age > 1 ) {
			continue;
		}
		memset( &re, 0, sizeof( re ) );
		re.reType = RT_SPRITE;
		VectorCopy( kc.puffs[i], re.origin );
		re.radius = 1.2f + 3.0f * age;
		re.customShader = kc.puffShader;
		re.shaderRGBA[0] = re.shaderRGBA[1] = re.shaderRGBA[2] = 200;
		re.shaderRGBA[3] = (byte)( 120 * ( 1 - age ) );
		trap_R_AddRefEntityToScene( &re );
	}
}

/*
=================
CG_KillCam_Draw2D

Bars above and below in place of the HUD, and what the shot was. qtrue: drawn, no HUD.
=================
*/
qboolean CG_KillCam_Draw2D( void ) {
	vec4_t black = { 0, 0, 0, 1 }, text = { 1, 1, 1, 0.9f };
	float bar = 48;

	if ( kc.phase == KC_OFF ) {
		return qfalse;
	}
	if ( kc.phase == KC_MUZZLE && kc.t < 0.25f ) {
		bar *= kc.t / 0.25f;
	}
	CG_FillRect( 0, 0, 640, bar, black );
	CG_FillRect( 0, 480 - bar, 640, bar, black );
	if ( kc.phase >= KC_NEAR && kc.caption[0] ) {
		CG_DrawStringExt( 320 - CG_DrawStrlen( kc.caption ) * 5, 480 - bar + 16, kc.caption, text, qfalse, qtrue, 10, 14, 0 );
	}
	return qtrue;
}

// a new map: nothing showing
void CG_KillCam_Reset( void ) {
	kc.phase = KC_OFF;
	kc.rate = 1;
	cg.physTime = 0;
}
