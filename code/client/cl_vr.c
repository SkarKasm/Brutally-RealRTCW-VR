/*
===========================================================================

RealRTCW-VR
Copyright (C) 2026 RealRTCW-VR contributors

This file is part of RealRTCW-VR, a VR port of RealRTCW.

RealRTCW-VR is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

Parts of the OpenXR setup follow the structure of DrBeef's JKXR / RTCWQuest
(GPL), adapted for desktop OpenGL and this engine.

===========================================================================
*/

// cl_vr.c -- OpenXR headset support: session, swapchains, controllers and frame loop.
//
// Frame flow (all on the main thread, GL context current):
//   CL_Frame -> CL_VR_BeginFrame   xrWaitFrame/xrBeginFrame, locate head/hands, input
//            -> CL_SendCmd         CL_VR_CreateCmd injects aim, movement, room-scale
//            -> SCR_UpdateScreen   CL_VR_RenderFrame: left eye, right eye, 2D layer,
//                                  desktop mirror, xrEndFrame
//
// The OpenXR loader is loaded at runtime, so the game still runs on a monitor when no
// loader, runtime or headset is present.

#include "client.h"

// the headset's GLES path: standalone Quest, and the Linux test build against a simulated
// headset (QUEST_SIM) that runs the same code on a desktop
#if defined( __ANDROID__ ) || defined( QUEST_SIM )
#define VR_GLES
#endif

#if defined( _WIN32 ) || defined( VR_GLES )

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <unknwn.h>     // openxr_platform.h's win32 section references IUnknown

#define XR_USE_PLATFORM_WIN32
#define XR_USE_GRAPHICS_API_OPENGL
#else
// Quest (standalone Android): the same session on the headset's own OpenXR runtime,
// with a GLES context under the renderer (which runs its desktop GL through gl4es)
#include <dlfcn.h>
#include <jni.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#ifdef USE_LOCAL_HEADERS
#	include "SDL3/SDL.h"
#else
#	include <SDL3/SDL.h>
#endif
#include <SDL3/SDL_system.h>

#define XR_USE_PLATFORM_ANDROID
#define XR_USE_GRAPHICS_API_OPENGL_ES
#ifndef APIENTRY
#define APIENTRY
#endif
typedef void *HMODULE;
#endif
#define XR_NO_PROTOTYPES
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

#ifdef VR_GLES
// the desktop names used below, mapped to the GLES binding
#define XR_KHR_OPENGL_ENABLE_EXTENSION_NAME         XR_KHR_OPENGL_ES_ENABLE_EXTENSION_NAME
#define XR_TYPE_SWAPCHAIN_IMAGE_OPENGL_KHR          XR_TYPE_SWAPCHAIN_IMAGE_OPENGL_ES_KHR
#define XrSwapchainImageOpenGLKHR                   XrSwapchainImageOpenGLESKHR
#define XrGraphicsRequirementsOpenGLKHR             XrGraphicsRequirementsOpenGLESKHR
#define XR_TYPE_GRAPHICS_REQUIREMENTS_OPENGL_KHR    XR_TYPE_GRAPHICS_REQUIREMENTS_OPENGL_ES_KHR
#define VR_XR_GRAPHICS_FUNCS( X )                   X( xrGetOpenGLESGraphicsRequirementsKHR )
#define qxrGetOpenGLGraphicsRequirementsKHR         qxrGetOpenGLESGraphicsRequirementsKHR
#else
#define VR_XR_GRAPHICS_FUNCS( X )                   X( xrGetOpenGLGraphicsRequirementsKHR )
#endif

void CL_KeyEvent( int key, qboolean down, unsigned time );
void SCR_DrawScreenField( stereoFrame_t stereoFrame );

/*
==============================================================================

OpenGL entry points (the client doesn't link GL, the renderer DLL owns it)

==============================================================================
*/

typedef unsigned int GLenum;
typedef unsigned int GLuint;
typedef int GLint;
typedef int GLsizei;
typedef unsigned int GLbitfield;

#define GL_TEXTURE_2D           0x0DE1
#define GL_FRAMEBUFFER          0x8D40
#define GL_COLOR_ATTACHMENT0    0x8CE0
#define GL_FRAMEBUFFER_COMPLETE 0x8CD5
#define GL_RGBA8                0x8058
#define GL_SRGB8_ALPHA8         0x8C43
#define GL_FRAMEBUFFER_SRGB     0x8DB9

typedef void ( APIENTRY *PFNGLGENFRAMEBUFFERS )( GLsizei n, GLuint *ids );
typedef void ( APIENTRY *PFNGLDELETEFRAMEBUFFERS )( GLsizei n, const GLuint *ids );
typedef void ( APIENTRY *PFNGLBINDFRAMEBUFFER )( GLenum target, GLuint fb );
typedef void ( APIENTRY *PFNGLFRAMEBUFFERTEXTURE2D )( GLenum target, GLenum attachment, GLenum textarget, GLuint texture, GLint level );
typedef GLenum ( APIENTRY *PFNGLCHECKFRAMEBUFFERSTATUS )( GLenum target );
typedef void ( APIENTRY *PFNGLDISABLE )( GLenum cap );
#ifdef _WIN32
typedef PROC ( WINAPI *PFNWGLGETPROCADDRESS )( LPCSTR name );
typedef HGLRC ( WINAPI *PFNWGLGETCURRENTCONTEXT )( void );
typedef HDC ( WINAPI *PFNWGLGETCURRENTDC )( void );
#endif

static PFNGLGENFRAMEBUFFERS qglGenFramebuffers;
static PFNGLDELETEFRAMEBUFFERS qglDeleteFramebuffers;
static PFNGLBINDFRAMEBUFFER qglBindFramebuffer;
static PFNGLFRAMEBUFFERTEXTURE2D qglFramebufferTexture2D;
static PFNGLCHECKFRAMEBUFFERSTATUS qglCheckFramebufferStatus;
static PFNGLDISABLE qglDisable;
#ifdef VR_GLES
/*
The renderer's GL goes through gl4es, which tracks framebuffers itself: the swapchain
framebuffers are made and bound through gl4es (so the renderer can draw and blit into
them), but the swapchain textures, which gl4es never saw, are attached with the GLES
driver's own call. The same split RTCWQuest, Lambda1VR and JKXR use.
*/
static PFNGLFRAMEBUFFERTEXTURE2D qglesFramebufferTexture2D;
static PFNGLCHECKFRAMEBUFFERSTATUS qglesCheckFramebufferStatus;
static PFNGLDISABLE qglesDisable;
void *GLimp_GetProcAddress( const char *name );     // the renderer's (gl4es), linked in on Quest
static JavaVM *vrJavaVM;
static jobject vrActivity;

static qboolean VR_LoadGL( void ) {
	qglGenFramebuffers = GLimp_GetProcAddress( "glGenFramebuffers" );
	qglDeleteFramebuffers = GLimp_GetProcAddress( "glDeleteFramebuffers" );
	qglBindFramebuffer = GLimp_GetProcAddress( "glBindFramebuffer" );
	qglFramebufferTexture2D = GLimp_GetProcAddress( "glFramebufferTexture2D" );
	qglCheckFramebufferStatus = GLimp_GetProcAddress( "glCheckFramebufferStatus" );
	qglDisable = GLimp_GetProcAddress( "glDisable" );
	qglesFramebufferTexture2D = (PFNGLFRAMEBUFFERTEXTURE2D)eglGetProcAddress( "glFramebufferTexture2D" );
	qglesCheckFramebufferStatus = (PFNGLCHECKFRAMEBUFFERSTATUS)eglGetProcAddress( "glCheckFramebufferStatus" );
	qglesDisable = (PFNGLDISABLE)eglGetProcAddress( "glDisable" );

	return qglGenFramebuffers && qglDeleteFramebuffers && qglBindFramebuffer && qglCheckFramebufferStatus &&
		   qglDisable && qglesFramebufferTexture2D && qglesCheckFramebufferStatus && qglesDisable;
}
#else
static PFNWGLGETCURRENTCONTEXT qwglGetCurrentContext;
static PFNWGLGETCURRENTDC qwglGetCurrentDC;

static void *VR_GetGLProc( const char *name ) {
	HMODULE gl = GetModuleHandleA( "opengl32.dll" );
	PFNWGLGETPROCADDRESS getProc;
	void *p = NULL;

	if ( !gl ) {
		return NULL;
	}
	getProc = (PFNWGLGETPROCADDRESS)GetProcAddress( gl, "wglGetProcAddress" );
	if ( getProc ) {
		p = (void *)getProc( name );
	}
	// wglGetProcAddress returns small sentinel values for unsupported names on some drivers
	if ( !p || p == (void *)1 || p == (void *)2 || p == (void *)3 || p == (void *)-1 ) {
		p = (void *)GetProcAddress( gl, name );
	}
	return p;
}

static qboolean VR_LoadGL( void ) {
	HMODULE gl = GetModuleHandleA( "opengl32.dll" );
	if ( !gl ) {
		return qfalse;
	}
	qwglGetCurrentContext = (PFNWGLGETCURRENTCONTEXT)GetProcAddress( gl, "wglGetCurrentContext" );
	qwglGetCurrentDC = (PFNWGLGETCURRENTDC)GetProcAddress( gl, "wglGetCurrentDC" );
	qglGenFramebuffers = VR_GetGLProc( "glGenFramebuffers" );
	qglDeleteFramebuffers = VR_GetGLProc( "glDeleteFramebuffers" );
	qglBindFramebuffer = VR_GetGLProc( "glBindFramebuffer" );
	qglFramebufferTexture2D = VR_GetGLProc( "glFramebufferTexture2D" );
	qglCheckFramebufferStatus = VR_GetGLProc( "glCheckFramebufferStatus" );
	qglDisable = VR_GetGLProc( "glDisable" );

	return qwglGetCurrentContext && qwglGetCurrentDC && qglGenFramebuffers && qglDeleteFramebuffers &&
		   qglBindFramebuffer && qglFramebufferTexture2D && qglCheckFramebufferStatus && qglDisable;
}
#endif

/*
==============================================================================

OpenXR entry points, resolved from the loader at runtime

==============================================================================
*/

#define VR_XR_GLOBAL_FUNCS( X ) \
	X( xrEnumerateInstanceExtensionProperties ) \
	X( xrCreateInstance )

#define VR_XR_INSTANCE_FUNCS( X ) \
	X( xrDestroyInstance ) \
	X( xrGetInstanceProperties ) \
	X( xrGetSystem ) \
	X( xrGetSystemProperties ) \
	X( xrEnumerateViewConfigurationViews ) \
	VR_XR_GRAPHICS_FUNCS( X ) \
	X( xrCreateSession ) \
	X( xrDestroySession ) \
	X( xrBeginSession ) \
	X( xrEndSession ) \
	X( xrRequestExitSession ) \
	X( xrPollEvent ) \
	X( xrEnumerateReferenceSpaces ) \
	X( xrCreateReferenceSpace ) \
	X( xrDestroySpace ) \
	X( xrLocateSpace ) \
	X( xrLocateViews ) \
	X( xrWaitFrame ) \
	X( xrBeginFrame ) \
	X( xrEndFrame ) \
	X( xrEnumerateSwapchainFormats ) \
	X( xrCreateSwapchain ) \
	X( xrDestroySwapchain ) \
	X( xrEnumerateSwapchainImages ) \
	X( xrAcquireSwapchainImage ) \
	X( xrWaitSwapchainImage ) \
	X( xrReleaseSwapchainImage ) \
	X( xrStringToPath ) \
	X( xrPathToString ) \
	X( xrCreateActionSet ) \
	X( xrDestroyActionSet ) \
	X( xrCreateAction ) \
	X( xrSuggestInteractionProfileBindings ) \
	X( xrAttachSessionActionSets ) \
	X( xrCreateActionSpace ) \
	X( xrSyncActions ) \
	X( xrGetActionStateBoolean ) \
	X( xrGetActionStateFloat ) \
	X( xrGetActionStateVector2f ) \
	X( xrGetActionStatePose ) \
	X( xrApplyHapticFeedback ) \
	X( xrGetCurrentInteractionProfile )

#define VR_XR_DECLARE( name ) static PFN_##name q##name;
VR_XR_GLOBAL_FUNCS( VR_XR_DECLARE )
VR_XR_INSTANCE_FUNCS( VR_XR_DECLARE )

static PFN_xrGetInstanceProcAddr qxrGetInstanceProcAddr;

/*
==============================================================================

State

==============================================================================
*/

#define VR_MAX_SWAPCHAIN_IMAGES 8

typedef struct {
	XrSwapchain     handle;
	int             width, height;
	uint32_t        imageCount;
	XrSwapchainImageOpenGLKHR images[VR_MAX_SWAPCHAIN_IMAGES];
	GLuint          fbos[VR_MAX_SWAPCHAIN_IMAGES];
	uint32_t        current;
	qboolean        acquired;
} vrSwapchain_t;

// logical buttons, per hand
typedef enum {
	VRB_TRIGGER,
	VRB_SQUEEZE,
	VRB_LOWER,          // A / X
	VRB_UPPER,          // B / Y
	VRB_STICK,          // thumbstick click
	VRB_MENU,           // left menu button
	VRB_STICK_UP,
	VRB_STICK_DOWN,
	VRB_STICK_LEFT,
	VRB_STICK_RIGHT,
	VRB_COUNT
} vrButton_t;

typedef struct {
	qboolean        down[VRB_COUNT];
	qboolean        wasDown[VRB_COUNT];
	int             downTime[VRB_COUNT];
	float           trigger, squeeze;
	float           stick[2];
	XrPosef         grip, aim;
	qboolean        gripValid, aimValid;
} vrHand_t;

static struct {
	HMODULE         loader;
	XrInstance      instance;
	XrSystemId      systemId;
	qboolean        instanceReady;      // instance + system found, render size known

	XrSession       session;
	XrSessionState  state;
	qboolean        sessionRunning;
	XrSpace         playSpace;          // stage (floor origin) or local
	qboolean        playSpaceIsStage;
	qboolean        sim;                // vr_simulate: no headset, poses and buttons from cvars
	XrSpace         viewSpace;
	int64_t         colorFormat;

	XrViewConfigurationView configViews[2];
	int             width, height;      // render size, shared by eyes and 2D layer

	vrSwapchain_t   eyes[2];
	vrSwapchain_t   ui;

	XrFrameState    frameState;
	qboolean        frameBegun;
	XrView          views[2];           // eye poses in play space
	XrView          headViews[2];       // eye poses relative to the head
	XrPosef         head;
	qboolean        headValid;

	XrActionSet     actionSet;
	XrAction        actGrip, actAim, actTrigger, actSqueeze, actStick, actStickClick;
	XrAction        actLower, actUpper, actMenu, actHaptic;
	XrPath          handPath[2];
	XrSpace         gripSpace[2], aimSpace[2];
	vrHand_t        hands[2];

	// game side
	float           turnYaw;            // artificial turn added to play space
	qboolean        smoothTurnActive;
	vec3_t          lastRawHead;        // for room-scale displacement
	qboolean        lastRawHeadValid;
	vec2_t          pendingMove;        // room-scale displacement not yet sent, play units

	// menus
	qboolean        menuMode;           // UI layer is a world locked panel
	XrPosef         menuPose;
	qboolean        menuPlaced;
	int             pointerHand;
	qboolean        pointerHit;
	float           pointerU, pointerV;
	vec3_t          pointerStart, pointerEnd;   // play space, game units
	float           uiCursorX, uiCursorY;       // where we believe the UI cursor is
	qboolean        cursorSynced;               // the UI's cursor put where we believe it is
	int             lastMenuScrollTime;

	qboolean        gameButtonsLive;    // +commands are currently held down
	char            heldCommands[16][32];
	int             numHeldCommands;
	qboolean        rightGripCombo;     // right grip was used as a modifier while held
	qboolean        attackHeld;         // the trigger fires: goes straight into the usercmd
	qboolean        attackOffHeld;      // dual pistols: the off hand's trigger
	float           headHeight;         // metres above the floor (physical crouch)
	float           lean[2];            // world units: head out over the body (room scale)
	qboolean        teleportPending;    // a teleport goes in the next usercmd
	short           teleportMove[2];
	qboolean        akimboLastLeft;     // which of the two was pulled last
	qboolean        steadyLatched;      // off hand grip closed in front of the gun: two handed aim
	qboolean        gunToOff;           // grip tap: hand the gun to the off hand this frame
	qboolean        gunInOff;           // the off hand holds the gun alone (to work the bolt)
	qboolean        gunHandAway;        // ... and the gun hand has moved off its grip since
	vec3_t          gunInOffPos;        // the gun's grip in the off hand's frame
	vec3_t          gunInOffAxis[3];    // and its axes
} xr;

static cvar_t *vr_enable;
static cvar_t *vr_resolutionScale;
static cvar_t *vr_worldScale;
static cvar_t *vr_rightHanded;
static cvar_t *vr_hipNotebook;      // off hand grip at the hip: the notebook
static cvar_t *vr_flatCutscenes;    // cutscenes on a screen in front of the player
static cvar_t *vr_teleport;         // move by pointing the off hand stick and letting go
static cvar_t *vr_seated;           // playing seated: stand the view up, no physical crouch
static cvar_t *vr_seatedHeight;     // metres added to the head when seated
static cvar_t *vr_heightOffset;     // metres added to (or taken off) the player's height
static cvar_t *vr_crouchHeight;     // head below this (metres) crouches, 0 off
static cvar_t *vr_lean;             // metres the head can lean out over the body before it follows
static cvar_t *vr_simulate;         // a simulated headset (testing without one)
static cvar_t *vr_simHead, *vr_simHand[2], *vr_simButtons, *vr_simStick[2];
static cvar_t *vr_snapTurn;
static cvar_t *vr_turnSpeed;
static cvar_t *vr_walkDirection;
static cvar_t *vr_deadzone;
static cvar_t *vr_roomScale;
static cvar_t *vr_weaponPitch;
static cvar_t *vr_menuDistance;
static cvar_t *vr_menuWidth;
static cvar_t *vr_menuWide;
// the menu panel: RealRTCW's menus are laid out for a widescreen, 640 x 480 coordinates
// from -107 to 747 across (as ui_local.h UI_VR_WIDE_X / _W)
#define VR_MENU_X       -107.0f
#define VR_MENU_W       854.0f
#define VR_MENU_ASPECT  ( 480.0f / VR_MENU_W )
static cvar_t *vr_hudDistance;
static cvar_t *vr_debugView;      // test: 1 both eyes see the left eye's image, 2 the eyes swapped
static cvar_t *vr_hudWidth;
static cvar_t *vr_hudHeight;
static cvar_t *vr_mirror;
static cvar_t *vr_hapticScale;
static cvar_t *vr_debug;

static void VR_InitBindings( void );
static void VR_HeadsetCvars( void );

#define VR_OK( call ) VR_Check( ( call ), #call )

static qboolean VR_Check( XrResult res, const char *what ) {
	if ( XR_SUCCEEDED( res ) ) {
		return qtrue;
	}
	Com_Printf( S_COLOR_YELLOW "VR: %s failed (%d)\n", what, (int)res );
	return qfalse;
}

/*
==============================================================================

Math: OpenXR (right handed, y up, -z forward, metres) -> Quake (x fwd, y left, z up)

==============================================================================
*/

static void VR_QuatRotate( const XrQuaternionf *q, const float v[3], float out[3] ) {
	// t = 2 * cross( q.xyz, v ); out = v + q.w * t + cross( q.xyz, t )
	float tx = 2.0f * ( q->y * v[2] - q->z * v[1] );
	float ty = 2.0f * ( q->z * v[0] - q->x * v[2] );
	float tz = 2.0f * ( q->x * v[1] - q->y * v[0] );

	out[0] = v[0] + q->w * tx + ( q->y * tz - q->z * ty );
	out[1] = v[1] + q->w * ty + ( q->z * tx - q->x * tz );
	out[2] = v[2] + q->w * tz + ( q->x * ty - q->y * tx );
}

static void VR_XrDirToQuake( const float xrv[3], vec3_t out ) {
	out[0] = -xrv[2];
	out[1] = -xrv[0];
	out[2] = xrv[1];
}

// metres in XR space -> game units in Quake axes
static void VR_XrPosToQuake( const XrVector3f *p, vec3_t out ) {
	float s = vr_worldScale->value;
	out[0] = -p->z * s;
	out[1] = -p->x * s;
	out[2] = p->y * s;
}

static void VR_AxisToAngles( const vec3_t fwd, const vec3_t left, const vec3_t up, vec3_t angles ) {
	float sp = -fwd[2];

	if ( sp > 1.0f ) {
		sp = 1.0f;
	} else if ( sp < -1.0f ) {
		sp = -1.0f;
	}
	angles[PITCH] = RAD2DEG( asin( sp ) );

	if ( fabs( fwd[2] ) < 0.9999f ) {
		angles[YAW] = RAD2DEG( atan2( fwd[1], fwd[0] ) );
		angles[ROLL] = RAD2DEG( atan2( left[2], up[2] ) );
	} else {
		angles[YAW] = RAD2DEG( atan2( -left[0], left[1] ) );
		angles[ROLL] = 0;
	}
}

static void VR_XrQuatToAngles( const XrQuaternionf *q, vec3_t angles ) {
	static const float xrFwd[3] = { 0, 0, -1 }, xrLeft[3] = { -1, 0, 0 }, xrUp[3] = { 0, 1, 0 };
	float f[3], l[3], u[3];
	vec3_t qf, ql, qu;

	VR_QuatRotate( q, xrFwd, f );
	VR_QuatRotate( q, xrLeft, l );
	VR_QuatRotate( q, xrUp, u );
	VR_XrDirToQuake( f, qf );
	VR_XrDirToQuake( l, ql );
	VR_XrDirToQuake( u, qu );
	VR_AxisToAngles( qf, ql, qu, angles );
}

// rotate a play space (Quake axes) vector about z
static void VR_RotateYaw( const vec3_t in, float yaw, vec3_t out ) {
	float s = sin( DEG2RAD( yaw ) ), c = cos( DEG2RAD( yaw ) );
	float x = in[0], y = in[1];

	out[0] = x * c - y * s;
	out[1] = x * s + y * c;
	out[2] = in[2];
}

// The aim pose is the grip pose tipped forward about their shared side axis, so the
// side axis comes from the grip: on the Quest's own runtime the aim pose can arrive
// turned half over about its forward axis, which drew the guns upside down.
static void VR_AimRollFromGrip( const XrPosef *aim, const XrPosef *grip, vec3_t angles ) {
	static const float xrFwd[3] = { 0, 0, -1 }, xrLeft[3] = { -1, 0, 0 };
	float f[3], l[3];
	vec3_t fwd, left, up, a;
	float d;

	VR_QuatRotate( &aim->orientation, xrFwd, f );
	VR_QuatRotate( &grip->orientation, xrLeft, l );
	VR_XrDirToQuake( f, fwd );
	VR_XrDirToQuake( l, left );

	// left, square to the aim direction
	d = DotProduct( left, fwd );
	VectorMA( left, -d, fwd, left );
	if ( VectorNormalize( left ) < 0.1f ) {
		return;     // grip side axis along the barrel: keep the aim pose's own angles
	}
	CrossProduct( fwd, left, up );
	VR_AxisToAngles( fwd, left, up, a );
	angles[PITCH] = a[PITCH];
	angles[ROLL] = a[ROLL];
	// yaw: as VR_PoseToPlay turned it
}

// raw tracking pose -> play space (turned) origin and angles
static void VR_PoseToPlay( const XrPosef *pose, vec3_t origin, vec3_t angles ) {
	vec3_t raw;

	VR_XrPosToQuake( &pose->position, raw );
	VR_RotateYaw( raw, xr.turnYaw, origin );
	if ( !xr.playSpaceIsStage ) {
		origin[2] += 1.65f * vr_worldScale->value;     // local space has no floor
	}

	VR_XrQuatToAngles( &pose->orientation, angles );
	angles[YAW] = AngleNormalize180( angles[YAW] + xr.turnYaw );
}

/*
==============================================================================

Loader / instance

==============================================================================
*/

static qboolean VR_LoadLoader( void ) {
#ifdef __ANDROID__
	PFN_xrInitializeLoaderKHR initLoader = NULL;
	XrLoaderInitInfoAndroidKHR lii;
	JNIEnv *env;
	jobject activity;

	xr.loader = dlopen( "libopenxr_loader.so", RTLD_NOW | RTLD_LOCAL );
	if ( !xr.loader ) {
		Com_Printf( "VR: no OpenXR loader in the APK (%s)\n", dlerror() );
		return qfalse;
	}
	qxrGetInstanceProcAddr = (PFN_xrGetInstanceProcAddr)dlsym( xr.loader, "xrGetInstanceProcAddr" );
	if ( !qxrGetInstanceProcAddr ) {
		Com_Printf( "VR: OpenXR loader has no xrGetInstanceProcAddr\n" );
		return qfalse;
	}

	// the Android loader needs the Java VM and the activity before anything else
	env = (JNIEnv *)SDL_GetAndroidJNIEnv();
	activity = (jobject)SDL_GetAndroidActivity();
	if ( !env || !activity ) {
		Com_Printf( "VR: no Android activity\n" );
		return qfalse;
	}
	( *env )->GetJavaVM( env, &vrJavaVM );
	vrActivity = ( *env )->NewGlobalRef( env, activity );
	( *env )->DeleteLocalRef( env, activity );

	if ( XR_FAILED( qxrGetInstanceProcAddr( XR_NULL_HANDLE, "xrInitializeLoaderKHR", (PFN_xrVoidFunction *)&initLoader ) ) || !initLoader ) {
		Com_Printf( "VR: OpenXR loader has no xrInitializeLoaderKHR\n" );
		return qfalse;
	}
	Com_Memset( &lii, 0, sizeof( lii ) );
	lii.type = XR_TYPE_LOADER_INIT_INFO_ANDROID_KHR;
	lii.applicationVM = vrJavaVM;
	lii.applicationContext = vrActivity;
	if ( XR_FAILED( initLoader( (const XrLoaderInitInfoBaseHeaderKHR *)&lii ) ) ) {
		Com_Printf( "VR: xrInitializeLoaderKHR failed\n" );
		return qfalse;
	}
#elif defined( QUEST_SIM )
	xr.loader = dlopen( "libopenxr_loader.so.1", RTLD_NOW | RTLD_LOCAL );
	if ( !xr.loader ) {
		Com_Printf( "VR: no OpenXR loader (%s)\n", dlerror() );
		return qfalse;
	}
	qxrGetInstanceProcAddr = (PFN_xrGetInstanceProcAddr)dlsym( xr.loader, "xrGetInstanceProcAddr" );
	if ( !qxrGetInstanceProcAddr ) {
		Com_Printf( "VR: OpenXR loader has no xrGetInstanceProcAddr\n" );
		return qfalse;
	}
#else
	static const char *names[] = { "openxr_loader.dll", "libopenxr_loader.dll" };
	int i;

	for ( i = 0; i < ARRAY_LEN( names ) && !xr.loader; i++ ) {
		xr.loader = LoadLibraryA( names[i] );
	}
	if ( !xr.loader ) {
		Com_Printf( "VR: no OpenXR loader found, running on the monitor\n" );
		return qfalse;
	}

	qxrGetInstanceProcAddr = (PFN_xrGetInstanceProcAddr)GetProcAddress( xr.loader, "xrGetInstanceProcAddr" );
	if ( !qxrGetInstanceProcAddr ) {
		Com_Printf( "VR: OpenXR loader has no xrGetInstanceProcAddr\n" );
		return qfalse;
	}
#endif

#define VR_XR_LOAD_GLOBAL( name ) \
	if ( XR_FAILED( qxrGetInstanceProcAddr( XR_NULL_HANDLE, #name, (PFN_xrVoidFunction *)&q##name ) ) ) return qfalse;
	VR_XR_GLOBAL_FUNCS( VR_XR_LOAD_GLOBAL )

	return qtrue;
}

static qboolean VR_LoadInstanceFuncs( void ) {
#define VR_XR_LOAD_INSTANCE( name ) \
	if ( XR_FAILED( qxrGetInstanceProcAddr( xr.instance, #name, (PFN_xrVoidFunction *)&q##name ) ) ) { \
		Com_Printf( "VR: missing %s\n", #name ); return qfalse; }
	VR_XR_INSTANCE_FUNCS( VR_XR_LOAD_INSTANCE )
	return qtrue;
}

static qboolean VR_HasExtension( XrExtensionProperties *exts, uint32_t count, const char *name ) {
	uint32_t i;
	for ( i = 0; i < count; i++ ) {
		if ( !strcmp( exts[i].extensionName, name ) ) {
			return qtrue;
		}
	}
	return qfalse;
}

static qboolean VR_CreateInstance( void ) {
	XrExtensionProperties *exts;
	uint32_t extCount = 0, i;
#ifdef __ANDROID__
	const char *enabled[2] = { XR_KHR_OPENGL_ENABLE_EXTENSION_NAME, XR_KHR_ANDROID_CREATE_INSTANCE_EXTENSION_NAME };
	XrInstanceCreateInfoAndroidKHR iciAndroid;
#else
	const char *enabled[1] = { XR_KHR_OPENGL_ENABLE_EXTENSION_NAME };
#endif
	XrInstanceCreateInfo ici;
	XrInstanceProperties props;
	XrSystemGetInfo sgi;
	XrSystemProperties sysProps;
	uint32_t viewCount = 0;
	float scale;

	if ( XR_FAILED( qxrEnumerateInstanceExtensionProperties( NULL, 0, &extCount, NULL ) ) || !extCount ) {
		Com_Printf( "VR: no OpenXR runtime available\n" );
		return qfalse;
	}
	exts = Z_Malloc( sizeof( *exts ) * extCount );
	for ( i = 0; i < extCount; i++ ) {
		exts[i].type = XR_TYPE_EXTENSION_PROPERTIES;
		exts[i].next = NULL;
	}
	qxrEnumerateInstanceExtensionProperties( NULL, extCount, &extCount, exts );
	if ( !VR_HasExtension( exts, extCount, XR_KHR_OPENGL_ENABLE_EXTENSION_NAME ) ) {
		Com_Printf( "VR: the OpenXR runtime does not support OpenGL\n" );
		Z_Free( exts );
		return qfalse;
	}
	Z_Free( exts );

	Com_Memset( &ici, 0, sizeof( ici ) );
	ici.type = XR_TYPE_INSTANCE_CREATE_INFO;
	Q_strncpyz( ici.applicationInfo.applicationName, "RealRTCW-VR", XR_MAX_APPLICATION_NAME_SIZE );
	Q_strncpyz( ici.applicationInfo.engineName, "RealRTCW", XR_MAX_ENGINE_NAME_SIZE );
	ici.applicationInfo.applicationVersion = 1;
	ici.applicationInfo.apiVersion = XR_API_VERSION_1_0;
	ici.enabledExtensionCount = ARRAY_LEN( enabled );
	ici.enabledExtensionNames = enabled;
#ifdef __ANDROID__
	Com_Memset( &iciAndroid, 0, sizeof( iciAndroid ) );
	iciAndroid.type = XR_TYPE_INSTANCE_CREATE_INFO_ANDROID_KHR;
	iciAndroid.applicationVM = vrJavaVM;
	iciAndroid.applicationActivity = vrActivity;
	ici.next = &iciAndroid;
#endif

	if ( !VR_OK( qxrCreateInstance( &ici, &xr.instance ) ) ) {
		return qfalse;
	}
	if ( !VR_LoadInstanceFuncs() ) {
		return qfalse;
	}

	Com_Memset( &props, 0, sizeof( props ) );
	props.type = XR_TYPE_INSTANCE_PROPERTIES;
	if ( XR_SUCCEEDED( qxrGetInstanceProperties( xr.instance, &props ) ) ) {
		Com_Printf( "VR: OpenXR runtime %s %u.%u.%u\n", props.runtimeName,
					XR_VERSION_MAJOR( props.runtimeVersion ), XR_VERSION_MINOR( props.runtimeVersion ),
					XR_VERSION_PATCH( props.runtimeVersion ) );
	}

	Com_Memset( &sgi, 0, sizeof( sgi ) );
	sgi.type = XR_TYPE_SYSTEM_GET_INFO;
	sgi.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
	if ( XR_FAILED( qxrGetSystem( xr.instance, &sgi, &xr.systemId ) ) ) {
		Com_Printf( "VR: no headset found, is it connected and switched on? Running on the monitor\n" );
		return qfalse;
	}

	Com_Memset( &sysProps, 0, sizeof( sysProps ) );
	sysProps.type = XR_TYPE_SYSTEM_PROPERTIES;
	if ( XR_SUCCEEDED( qxrGetSystemProperties( xr.instance, xr.systemId, &sysProps ) ) ) {
		Com_Printf( "VR: headset %s\n", sysProps.systemName );
	}

	xr.configViews[0].type = xr.configViews[1].type = XR_TYPE_VIEW_CONFIGURATION_VIEW;
	if ( !VR_OK( qxrEnumerateViewConfigurationViews( xr.instance, xr.systemId,
				 XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 2, &viewCount, xr.configViews ) ) || viewCount != 2 ) {
		return qfalse;
	}

	scale = vr_resolutionScale->value;
	if ( scale < 0.3f ) {
		scale = 0.3f;
	} else if ( scale > 2.0f ) {
		scale = 2.0f;
	}
	xr.width = (int)( xr.configViews[0].recommendedImageRectWidth * scale ) & ~1;
	xr.height = (int)( xr.configViews[0].recommendedImageRectHeight * scale ) & ~1;
	if ( xr.width > (int)xr.configViews[0].maxImageRectWidth ) {
		xr.width = xr.configViews[0].maxImageRectWidth;
	}
	if ( xr.height > (int)xr.configViews[0].maxImageRectHeight ) {
		xr.height = xr.configViews[0].maxImageRectHeight;
	}

	Com_Printf( "VR: recommended %ux%u per eye, rendering %dx%d\n",
				xr.configViews[0].recommendedImageRectWidth, xr.configViews[0].recommendedImageRectHeight,
				xr.width, xr.height );
	return qtrue;
}

/*
==============================================================================

Input actions

==============================================================================
*/

static XrPath VR_Path( const char *s ) {
	XrPath p = XR_NULL_PATH;
	qxrStringToPath( xr.instance, s, &p );
	return p;
}

static void VR_CreateAction( XrAction *action, XrActionType type, const char *name, const char *localized ) {
	XrActionCreateInfo aci;

	Com_Memset( &aci, 0, sizeof( aci ) );
	aci.type = XR_TYPE_ACTION_CREATE_INFO;
	aci.actionType = type;
	Q_strncpyz( aci.actionName, name, XR_MAX_ACTION_NAME_SIZE );
	Q_strncpyz( aci.localizedActionName, localized, XR_MAX_LOCALIZED_ACTION_NAME_SIZE );
	aci.countSubactionPaths = 2;
	aci.subactionPaths = xr.handPath;
	VR_OK( qxrCreateAction( xr.actionSet, &aci, action ) );
}

typedef struct {
	XrAction   *action;
	const char *path;
} vrBinding_t;

static void VR_SuggestBindings( const char *profile, const vrBinding_t *bindings, int count ) {
	XrActionSuggestedBinding sb[32];
	XrInteractionProfileSuggestedBinding ipsb;
	int i;

	for ( i = 0; i < count && i < ARRAY_LEN( sb ); i++ ) {
		sb[i].action = *bindings[i].action;
		sb[i].binding = VR_Path( bindings[i].path );
	}

	Com_Memset( &ipsb, 0, sizeof( ipsb ) );
	ipsb.type = XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING;
	ipsb.interactionProfile = VR_Path( profile );
	ipsb.suggestedBindings = sb;
	ipsb.countSuggestedBindings = i;
	if ( XR_FAILED( qxrSuggestInteractionProfileBindings( xr.instance, &ipsb ) ) ) {
		Com_DPrintf( "VR: runtime rejected bindings for %s\n", profile );
	}
}

#define L( p ) "/user/hand/left/" p
#define R( p ) "/user/hand/right/" p

static qboolean VR_CreateActions( void ) {
	XrActionSetCreateInfo asci;
	XrActionSpaceCreateInfo spaceInfo;
	XrSessionActionSetsAttachInfo attach;
	int h;

	static const vrBinding_t touch[] = {
		{ &xr.actGrip, L( "input/grip/pose" ) },          { &xr.actGrip, R( "input/grip/pose" ) },
		{ &xr.actAim, L( "input/aim/pose" ) },            { &xr.actAim, R( "input/aim/pose" ) },
		{ &xr.actTrigger, L( "input/trigger/value" ) },   { &xr.actTrigger, R( "input/trigger/value" ) },
		{ &xr.actSqueeze, L( "input/squeeze/value" ) },   { &xr.actSqueeze, R( "input/squeeze/value" ) },
		{ &xr.actStick, L( "input/thumbstick" ) },        { &xr.actStick, R( "input/thumbstick" ) },
		{ &xr.actStickClick, L( "input/thumbstick/click" ) }, { &xr.actStickClick, R( "input/thumbstick/click" ) },
		{ &xr.actLower, L( "input/x/click" ) },           { &xr.actLower, R( "input/a/click" ) },
		{ &xr.actUpper, L( "input/y/click" ) },           { &xr.actUpper, R( "input/b/click" ) },
		{ &xr.actMenu, L( "input/menu/click" ) },
		{ &xr.actHaptic, L( "output/haptic" ) },          { &xr.actHaptic, R( "output/haptic" ) },
	};
	static const vrBinding_t index[] = {
		{ &xr.actGrip, L( "input/grip/pose" ) },          { &xr.actGrip, R( "input/grip/pose" ) },
		{ &xr.actAim, L( "input/aim/pose" ) },            { &xr.actAim, R( "input/aim/pose" ) },
		{ &xr.actTrigger, L( "input/trigger/value" ) },   { &xr.actTrigger, R( "input/trigger/value" ) },
		{ &xr.actSqueeze, L( "input/squeeze/value" ) },   { &xr.actSqueeze, R( "input/squeeze/value" ) },
		{ &xr.actStick, L( "input/thumbstick" ) },        { &xr.actStick, R( "input/thumbstick" ) },
		{ &xr.actStickClick, L( "input/thumbstick/click" ) }, { &xr.actStickClick, R( "input/thumbstick/click" ) },
		{ &xr.actLower, L( "input/a/click" ) },           { &xr.actLower, R( "input/a/click" ) },
		{ &xr.actUpper, R( "input/b/click" ) },           { &xr.actMenu, L( "input/b/click" ) },
		{ &xr.actHaptic, L( "output/haptic" ) },          { &xr.actHaptic, R( "output/haptic" ) },
	};
	static const vrBinding_t simple[] = {
		{ &xr.actGrip, L( "input/grip/pose" ) },          { &xr.actGrip, R( "input/grip/pose" ) },
		{ &xr.actAim, L( "input/aim/pose" ) },            { &xr.actAim, R( "input/aim/pose" ) },
		{ &xr.actTrigger, L( "input/select/click" ) },    { &xr.actTrigger, R( "input/select/click" ) },
		{ &xr.actMenu, L( "input/menu/click" ) },
		{ &xr.actHaptic, L( "output/haptic" ) },          { &xr.actHaptic, R( "output/haptic" ) },
	};

	xr.handPath[VR_HAND_LEFT] = VR_Path( "/user/hand/left" );
	xr.handPath[VR_HAND_RIGHT] = VR_Path( "/user/hand/right" );

	Com_Memset( &asci, 0, sizeof( asci ) );
	asci.type = XR_TYPE_ACTION_SET_CREATE_INFO;
	Q_strncpyz( asci.actionSetName, "gameplay", XR_MAX_ACTION_SET_NAME_SIZE );
	Q_strncpyz( asci.localizedActionSetName, "Gameplay", XR_MAX_LOCALIZED_ACTION_SET_NAME_SIZE );
	if ( !VR_OK( qxrCreateActionSet( xr.instance, &asci, &xr.actionSet ) ) ) {
		return qfalse;
	}

	VR_CreateAction( &xr.actGrip, XR_ACTION_TYPE_POSE_INPUT, "grip_pose", "Hand pose" );
	VR_CreateAction( &xr.actAim, XR_ACTION_TYPE_POSE_INPUT, "aim_pose", "Pointer pose" );
	VR_CreateAction( &xr.actTrigger, XR_ACTION_TYPE_FLOAT_INPUT, "trigger", "Trigger" );
	VR_CreateAction( &xr.actSqueeze, XR_ACTION_TYPE_FLOAT_INPUT, "squeeze", "Grip" );
	VR_CreateAction( &xr.actStick, XR_ACTION_TYPE_VECTOR2F_INPUT, "thumbstick", "Thumbstick" );
	VR_CreateAction( &xr.actStickClick, XR_ACTION_TYPE_BOOLEAN_INPUT, "thumbstick_click", "Thumbstick click" );
	VR_CreateAction( &xr.actLower, XR_ACTION_TYPE_BOOLEAN_INPUT, "button_lower", "A / X" );
	VR_CreateAction( &xr.actUpper, XR_ACTION_TYPE_BOOLEAN_INPUT, "button_upper", "B / Y" );
	VR_CreateAction( &xr.actMenu, XR_ACTION_TYPE_BOOLEAN_INPUT, "menu", "Menu" );
	VR_CreateAction( &xr.actHaptic, XR_ACTION_TYPE_VIBRATION_OUTPUT, "haptic", "Vibration" );

	VR_SuggestBindings( "/interaction_profiles/oculus/touch_controller", touch, ARRAY_LEN( touch ) );
	VR_SuggestBindings( "/interaction_profiles/valve/index_controller", index, ARRAY_LEN( index ) );
	VR_SuggestBindings( "/interaction_profiles/khr/simple_controller", simple, ARRAY_LEN( simple ) );

	for ( h = 0; h < 2; h++ ) {
		Com_Memset( &spaceInfo, 0, sizeof( spaceInfo ) );
		spaceInfo.type = XR_TYPE_ACTION_SPACE_CREATE_INFO;
		spaceInfo.subactionPath = xr.handPath[h];
		spaceInfo.poseInActionSpace.orientation.w = 1.0f;
		spaceInfo.action = xr.actGrip;
		VR_OK( qxrCreateActionSpace( xr.session, &spaceInfo, &xr.gripSpace[h] ) );
		spaceInfo.action = xr.actAim;
		VR_OK( qxrCreateActionSpace( xr.session, &spaceInfo, &xr.aimSpace[h] ) );
	}

	Com_Memset( &attach, 0, sizeof( attach ) );
	attach.type = XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO;
	attach.countActionSets = 1;
	attach.actionSets = &xr.actionSet;
	return VR_OK( qxrAttachSessionActionSets( xr.session, &attach ) );
}

#undef L
#undef R

static float VR_GetFloat( XrAction action, int hand ) {
	XrActionStateGetInfo gi = { XR_TYPE_ACTION_STATE_GET_INFO };
	XrActionStateFloat st = { XR_TYPE_ACTION_STATE_FLOAT };
	gi.action = action;
	gi.subactionPath = xr.handPath[hand];
	if ( XR_FAILED( qxrGetActionStateFloat( xr.session, &gi, &st ) ) || !st.isActive ) {
		return 0.0f;
	}
	return st.currentState;
}

static qboolean VR_GetBool( XrAction action, int hand ) {
	XrActionStateGetInfo gi = { XR_TYPE_ACTION_STATE_GET_INFO };
	XrActionStateBoolean st = { XR_TYPE_ACTION_STATE_BOOLEAN };
	gi.action = action;
	gi.subactionPath = xr.handPath[hand];
	if ( XR_FAILED( qxrGetActionStateBoolean( xr.session, &gi, &st ) ) || !st.isActive ) {
		return qfalse;
	}
	return st.currentState ? qtrue : qfalse;
}

static void VR_GetStick( int hand, float out[2] ) {
	XrActionStateGetInfo gi = { XR_TYPE_ACTION_STATE_GET_INFO };
	XrActionStateVector2f st = { XR_TYPE_ACTION_STATE_VECTOR2F };
	gi.action = xr.actStick;
	gi.subactionPath = xr.handPath[hand];
	out[0] = out[1] = 0.0f;
	if ( XR_SUCCEEDED( qxrGetActionStateVector2f( xr.session, &gi, &st ) ) && st.isActive ) {
		out[0] = st.currentState.x;
		out[1] = st.currentState.y;
	}
}

static qboolean VR_LocatePose( XrSpace space, XrSpace base, XrPosef *pose ) {
	XrSpaceLocation loc = { XR_TYPE_SPACE_LOCATION };
	const XrSpaceLocationFlags need = XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_POSITION_VALID_BIT;

	if ( space == XR_NULL_HANDLE || XR_FAILED( qxrLocateSpace( space, base, xr.frameState.predictedDisplayTime, &loc ) ) ) {
		return qfalse;
	}
	if ( ( loc.locationFlags & need ) != need ) {
		return qfalse;
	}
	*pose = loc.pose;
	return qtrue;
}

static void VR_ReadInput( void ) {
	XrActiveActionSet active;
	XrActionsSyncInfo sync;
	int h, b;

	if ( xr.state != XR_SESSION_STATE_FOCUSED ) {
		// the runtime owns input (system menu etc.): treat everything as released
		for ( h = 0; h < 2; h++ ) {
			Com_Memcpy( xr.hands[h].wasDown, xr.hands[h].down, sizeof( xr.hands[h].down ) );
			Com_Memset( xr.hands[h].down, 0, sizeof( xr.hands[h].down ) );
			xr.hands[h].trigger = xr.hands[h].squeeze = 0.0f;
			xr.hands[h].stick[0] = xr.hands[h].stick[1] = 0.0f;
		}
		return;
	}

	active.actionSet = xr.actionSet;
	active.subactionPath = XR_NULL_PATH;
	Com_Memset( &sync, 0, sizeof( sync ) );
	sync.type = XR_TYPE_ACTIONS_SYNC_INFO;
	sync.countActiveActionSets = 1;
	sync.activeActionSets = &active;
	qxrSyncActions( xr.session, &sync );

	for ( h = 0; h < 2; h++ ) {
		vrHand_t *hand = &xr.hands[h];
		float dz = vr_deadzone->value;

		Com_Memcpy( hand->wasDown, hand->down, sizeof( hand->down ) );

		hand->trigger = VR_GetFloat( xr.actTrigger, h );
		hand->squeeze = VR_GetFloat( xr.actSqueeze, h );
		VR_GetStick( h, hand->stick );

		// analog -> digital with hysteresis
		// a light pull fires, like a real trigger's break; released well below that
		hand->down[VRB_TRIGGER] = hand->trigger > ( hand->wasDown[VRB_TRIGGER] ? 0.15f : 0.25f );
		hand->down[VRB_SQUEEZE] = hand->squeeze > ( hand->wasDown[VRB_SQUEEZE] ? 0.35f : 0.6f );
		hand->down[VRB_LOWER] = VR_GetBool( xr.actLower, h );
		hand->down[VRB_UPPER] = VR_GetBool( xr.actUpper, h );
		hand->down[VRB_STICK] = VR_GetBool( xr.actStickClick, h );
		hand->down[VRB_MENU] = VR_GetBool( xr.actMenu, h );
		hand->down[VRB_STICK_UP] = hand->stick[1] > ( hand->wasDown[VRB_STICK_UP] ? 0.5f : 0.75f );
		hand->down[VRB_STICK_DOWN] = hand->stick[1] < -( hand->wasDown[VRB_STICK_DOWN] ? 0.5f : 0.75f );
		hand->down[VRB_STICK_RIGHT] = hand->stick[0] > ( hand->wasDown[VRB_STICK_RIGHT] ? 0.5f : 0.75f );
		hand->down[VRB_STICK_LEFT] = hand->stick[0] < -( hand->wasDown[VRB_STICK_LEFT] ? 0.5f : 0.75f );

		for ( b = 0; b < VRB_COUNT; b++ ) {
			if ( hand->down[b] && !hand->wasDown[b] ) {
				hand->downTime[b] = cls.realtime;
			}
		}

		if ( fabs( hand->stick[0] ) < dz ) {
			hand->stick[0] = 0.0f;
		}
		if ( fabs( hand->stick[1] ) < dz ) {
			hand->stick[1] = 0.0f;
		}

		hand->gripValid = VR_LocatePose( xr.gripSpace[h], xr.playSpace, &hand->grip );
		hand->aimValid = VR_LocatePose( xr.aimSpace[h], xr.playSpace, &hand->aim );
	}

	// headset test builds: the raw controller poses and the angles made from them
	if ( Cvar_VariableIntegerValue( "r_vrDiag" ) ) {
		static int last;
		if ( cls.realtime - last >= 3000 || cls.realtime < last ) {
			last = cls.realtime;
			for ( h = 0; h < 2; h++ ) {
				const XrQuaternionf *q = &xr.hands[h].grip.orientation;
				vec3_t a;
				VR_XrQuatToAngles( q, a );
				const XrQuaternionf *qa = &xr.hands[h].aim.orientation;
				vec3_t aa;
				VR_XrQuatToAngles( qa, aa );
				Com_Printf( "VRDIAG hand %d valid %d grip q %.3f %.3f %.3f %.3f -> angles %.1f %.1f %.1f | aim valid %d q %.3f %.3f %.3f %.3f -> %.1f %.1f %.1f | hand %.1f %.1f %.1f\n",
					h, xr.hands[h].gripValid, q->x, q->y, q->z, q->w, a[0], a[1], a[2], xr.hands[h].aimValid,
					qa->x, qa->y, qa->z, qa->w, aa[0], aa[1], aa[2],
					com_vr.handAngles[h][0], com_vr.handAngles[h][1], com_vr.handAngles[h][2] );
			}
		}
	}
}

static qboolean VR_Pressed( int hand, vrButton_t b ) {
	return xr.hands[hand].down[b] && !xr.hands[hand].wasDown[b];
}

static qboolean VR_Released( int hand, vrButton_t b ) {
	return !xr.hands[hand].down[b] && xr.hands[hand].wasDown[b];
}

static void VR_Haptic( int hand, float amplitude, int msec ) {
	XrHapticActionInfo hai = { XR_TYPE_HAPTIC_ACTION_INFO };
	XrHapticVibration vib = { XR_TYPE_HAPTIC_VIBRATION };

	if ( !xr.sessionRunning || xr.state != XR_SESSION_STATE_FOCUSED ) {
		return;
	}
	amplitude *= vr_hapticScale->value;
	if ( amplitude <= 0.0f ) {
		return;
	}
	hai.action = xr.actHaptic;
	hai.subactionPath = xr.handPath[hand];
	vib.amplitude = amplitude > 1.0f ? 1.0f : amplitude;
	vib.duration = (XrDuration)msec * 1000000;
	vib.frequency = XR_FREQUENCY_UNSPECIFIED;
	qxrApplyHapticFeedback( xr.session, &hai, (XrHapticBaseHeader *)&vib );
}

/*
==============================================================================

Swapchains

==============================================================================
*/

static qboolean VR_CreateSwapchain( vrSwapchain_t *sc, int width, int height ) {
	XrSwapchainCreateInfo sci;
	uint32_t i;

	Com_Memset( sc, 0, sizeof( *sc ) );
	Com_Memset( &sci, 0, sizeof( sci ) );
	sci.type = XR_TYPE_SWAPCHAIN_CREATE_INFO;
	sci.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT | XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT;
	sci.format = xr.colorFormat;
	sci.sampleCount = 1;
	sci.width = width;
	sci.height = height;
	sci.faceCount = 1;
	sci.arraySize = 1;
	sci.mipCount = 1;
	if ( !VR_OK( qxrCreateSwapchain( xr.session, &sci, &sc->handle ) ) ) {
		return qfalse;
	}
	sc->width = width;
	sc->height = height;

	for ( i = 0; i < VR_MAX_SWAPCHAIN_IMAGES; i++ ) {
		sc->images[i].type = XR_TYPE_SWAPCHAIN_IMAGE_OPENGL_KHR;
		sc->images[i].next = NULL;
	}
	if ( !VR_OK( qxrEnumerateSwapchainImages( sc->handle, 0, &sc->imageCount, NULL ) ) ) {
		return qfalse;
	}
	if ( sc->imageCount > VR_MAX_SWAPCHAIN_IMAGES ) {
		Com_Printf( "VR: too many swapchain images (%u)\n", sc->imageCount );
		return qfalse;
	}
	if ( !VR_OK( qxrEnumerateSwapchainImages( sc->handle, sc->imageCount, &sc->imageCount,
			   (XrSwapchainImageBaseHeader *)sc->images ) ) ) {
		return qfalse;
	}

	qglGenFramebuffers( sc->imageCount, sc->fbos );
	for ( i = 0; i < sc->imageCount; i++ ) {
		qglBindFramebuffer( GL_FRAMEBUFFER, sc->fbos[i] );
#ifdef VR_GLES
		qglesFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, sc->images[i].image, 0 );
		if ( qglesCheckFramebufferStatus( GL_FRAMEBUFFER ) != GL_FRAMEBUFFER_COMPLETE ) {
#else
		qglFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, sc->images[i].image, 0 );
		if ( qglCheckFramebufferStatus( GL_FRAMEBUFFER ) != GL_FRAMEBUFFER_COMPLETE ) {
#endif
			Com_Printf( "VR: swapchain framebuffer incomplete\n" );
			qglBindFramebuffer( GL_FRAMEBUFFER, 0 );
			return qfalse;
		}
	}
	qglBindFramebuffer( GL_FRAMEBUFFER, 0 );
	return qtrue;
}

static void VR_DestroySwapchain( vrSwapchain_t *sc ) {
	if ( sc->imageCount && qglDeleteFramebuffers ) {
		qglDeleteFramebuffers( sc->imageCount, sc->fbos );
	}
	if ( sc->handle != XR_NULL_HANDLE ) {
		qxrDestroySwapchain( sc->handle );
	}
	Com_Memset( sc, 0, sizeof( *sc ) );
}

static GLuint VR_AcquireSwapchain( vrSwapchain_t *sc ) {
	XrSwapchainImageAcquireInfo ai = { XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO };
	XrSwapchainImageWaitInfo wi = { XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO };

	if ( XR_FAILED( qxrAcquireSwapchainImage( sc->handle, &ai, &sc->current ) ) ) {
		return 0;
	}
	wi.timeout = XR_INFINITE_DURATION;
	if ( XR_FAILED( qxrWaitSwapchainImage( sc->handle, &wi ) ) ) {
		return 0;
	}
	sc->acquired = qtrue;
#ifdef VR_GLES
	// the game writes gamma encoded colour into the sRGB swapchain: keep the driver from
	// encoding it a second time
	qglesDisable( GL_FRAMEBUFFER_SRGB );
#endif
	return sc->fbos[sc->current];
}

static void VR_ReleaseSwapchain( vrSwapchain_t *sc ) {
	XrSwapchainImageReleaseInfo ri = { XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO };

	if ( sc->acquired ) {
#ifdef VR_GLES
		{
			// gl4es may still hold drawing back: hand it all to the driver before the
			// runtime takes the image
			static void ( APIENTRY *qglFlush4es )( void );
			if ( !qglFlush4es ) {
				qglFlush4es = GLimp_GetProcAddress( "glFlush" );
			}
			if ( qglFlush4es ) {
				qglFlush4es();
			}
		}
#endif
		qxrReleaseSwapchainImage( sc->handle, &ri );
		sc->acquired = qfalse;
	}
}

static int64_t VR_PickColorFormat( void ) {
	int64_t formats[64];
	uint32_t count = 0, i;

	if ( XR_FAILED( qxrEnumerateSwapchainFormats( xr.session, ARRAY_LEN( formats ), &count, formats ) ) ) {
		return GL_SRGB8_ALPHA8;
	}
	// the game renders gamma encoded colour: an sRGB swapchain written without
	// GL_FRAMEBUFFER_SRGB stores it untouched and the compositor reads it correctly
	for ( i = 0; i < count; i++ ) {
		if ( formats[i] == GL_SRGB8_ALPHA8 ) {
			return GL_SRGB8_ALPHA8;
		}
	}
	for ( i = 0; i < count; i++ ) {
		if ( formats[i] == GL_RGBA8 ) {
			return GL_RGBA8;
		}
	}
	return count ? formats[0] : GL_SRGB8_ALPHA8;
}

/*
==============================================================================

Session

==============================================================================
*/

static qboolean VR_CreatePlaySpace( void ) {
	XrReferenceSpaceType types[8];
	uint32_t count = 0, i;
	XrReferenceSpaceCreateInfo rsci;

	xr.playSpaceIsStage = qfalse;
	if ( XR_SUCCEEDED( qxrEnumerateReferenceSpaces( xr.session, ARRAY_LEN( types ), &count, types ) ) ) {
		for ( i = 0; i < count; i++ ) {
			if ( types[i] == XR_REFERENCE_SPACE_TYPE_STAGE ) {
				xr.playSpaceIsStage = qtrue;
			}
		}
	}

	Com_Memset( &rsci, 0, sizeof( rsci ) );
	rsci.type = XR_TYPE_REFERENCE_SPACE_CREATE_INFO;
	rsci.poseInReferenceSpace.orientation.w = 1.0f;
	rsci.referenceSpaceType = xr.playSpaceIsStage ? XR_REFERENCE_SPACE_TYPE_STAGE : XR_REFERENCE_SPACE_TYPE_LOCAL;
	if ( !VR_OK( qxrCreateReferenceSpace( xr.session, &rsci, &xr.playSpace ) ) ) {
		return qfalse;
	}

	rsci.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
	if ( !VR_OK( qxrCreateReferenceSpace( xr.session, &rsci, &xr.viewSpace ) ) ) {
		return qfalse;
	}

	Com_Printf( "VR: using %s tracking space\n", xr.playSpaceIsStage ? "stage (room scale)" : "local (seated)" );
	return qtrue;
}

/*
=================
VR_FlatFrameCap

A VR session turns off the frame cap and vsync (the headset paces the game) and those are
saved. Whenever the game ends up on the monitor (VR off, no headset, the session failed or
ended), put the flatscreen ones back, or the game runs at thousands of frames a second,
faster than the server takes the commands ("Connection Interrupted" flashing).
=================
*/
static void VR_FlatFrameCap( void ) {
	cvar_t *flatFps = Cvar_Get( "vr_flatMaxfps", "125", CVAR_ARCHIVE );
	cvar_t *flatSwap = Cvar_Get( "vr_flatSwapInterval", "1", CVAR_ARCHIVE );

	if ( Cvar_VariableIntegerValue( "com_maxfps" ) <= 0 ) {
		Cvar_Set( "com_maxfps", flatFps->integer > 0 ? flatFps->string : "125" );
	}
	if ( Cvar_VariableIntegerValue( "vr_flatSwapRestore" ) ) {
		Cvar_Set( "r_swapInterval", flatSwap->string );
		Cvar_Set( "vr_flatSwapRestore", "0" );
	}
}

/*
=================
CL_VR_InitSession

Called once the renderer has created its window and GL context.
=================
*/
static void VR_InitSession( void ) {
	XrGraphicsRequirementsOpenGLKHR req = { XR_TYPE_GRAPHICS_REQUIREMENTS_OPENGL_KHR };
#ifdef VR_GLES
	XrGraphicsBindingOpenGLESAndroidKHR binding = { XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR };
	EGLint configId = 0, numConfigs = 0;
	EGLint configAttribs[] = { EGL_CONFIG_ID, 0, EGL_NONE };
#else
	XrGraphicsBindingOpenGLWin32KHR binding = { XR_TYPE_GRAPHICS_BINDING_OPENGL_WIN32_KHR };
#endif
	XrSessionCreateInfo sci;

	if ( !xr.instanceReady || xr.session != XR_NULL_HANDLE ) {
		return;
	}

	if ( !VR_LoadGL() ) {
		Com_Printf( S_COLOR_YELLOW "VR: required OpenGL framebuffer functions are missing\n" );
		return;
	}

	// mandatory before xrCreateSession
	qxrGetOpenGLGraphicsRequirementsKHR( xr.instance, xr.systemId, &req );

#ifdef VR_GLES
	binding.display = eglGetCurrentDisplay();
	binding.context = eglGetCurrentContext();
	if ( binding.display == EGL_NO_DISPLAY || binding.context == EGL_NO_CONTEXT ) {
		Com_Printf( S_COLOR_YELLOW "VR: no current GLES context\n" );
		return;
	}
	eglQueryContext( binding.display, binding.context, EGL_CONFIG_ID, &configId );
	configAttribs[1] = configId;
	eglChooseConfig( binding.display, configAttribs, &binding.config, 1, &numConfigs );
#else
	binding.hDC = qwglGetCurrentDC();
	binding.hGLRC = qwglGetCurrentContext();
	if ( !binding.hDC || !binding.hGLRC ) {
		Com_Printf( S_COLOR_YELLOW "VR: no current GL context\n" );
		return;
	}
#endif

	Com_Memset( &sci, 0, sizeof( sci ) );
	sci.type = XR_TYPE_SESSION_CREATE_INFO;
	sci.next = &binding;
	sci.systemId = xr.systemId;
	if ( !VR_OK( qxrCreateSession( xr.instance, &sci, &xr.session ) ) ) {
		return;
	}

	xr.colorFormat = VR_PickColorFormat();

	if ( !VR_CreatePlaySpace() ||
		 !VR_CreateSwapchain( &xr.eyes[0], xr.width, xr.height ) ||
		 !VR_CreateSwapchain( &xr.eyes[1], xr.width, xr.height ) ||
		 !VR_CreateSwapchain( &xr.ui, xr.width, xr.height ) ||
		 !VR_CreateActions() ) {
		Com_Printf( S_COLOR_YELLOW "VR: session setup failed\n" );
		CL_VR_ShutdownSession();
		return;
	}

	xr.state = XR_SESSION_STATE_IDLE;
	xr.menuPlaced = qfalse;
	xr.lastRawHeadValid = qfalse;
	Com_Printf( "VR: session created\n" );
}

void CL_VR_InitSession( void ) {
	VR_InitSession();
	if ( xr.instanceReady && xr.session == XR_NULL_HANDLE ) {
		VR_FlatFrameCap();      // no session: the game stays on the monitor
	}
}

/*
=================
CL_VR_ShutdownSession

Must run before the renderer destroys its GL context.
=================
*/
void CL_VR_ShutdownSession( void ) {
	int h;

	if ( xr.session == XR_NULL_HANDLE ) {
		return;
	}

	VR_DestroySwapchain( &xr.eyes[0] );
	VR_DestroySwapchain( &xr.eyes[1] );
	VR_DestroySwapchain( &xr.ui );

	for ( h = 0; h < 2; h++ ) {
		if ( xr.gripSpace[h] ) {
			qxrDestroySpace( xr.gripSpace[h] );
		}
		if ( xr.aimSpace[h] ) {
			qxrDestroySpace( xr.aimSpace[h] );
		}
		xr.gripSpace[h] = xr.aimSpace[h] = XR_NULL_HANDLE;
	}
	if ( xr.actionSet ) {
		qxrDestroyActionSet( xr.actionSet );
		xr.actionSet = XR_NULL_HANDLE;
	}
	if ( xr.playSpace ) {
		qxrDestroySpace( xr.playSpace );
		xr.playSpace = XR_NULL_HANDLE;
	}
	if ( xr.viewSpace ) {
		qxrDestroySpace( xr.viewSpace );
		xr.viewSpace = XR_NULL_HANDLE;
	}

	qxrDestroySession( xr.session );
	xr.session = XR_NULL_HANDLE;
	xr.sessionRunning = qfalse;
	xr.frameBegun = qfalse;
	com_vr.active = qfalse;
	com_vr.pass = VR_PASS_FLAT;
}

static void VR_PollEvents( void ) {
	XrEventDataBuffer ev;

	for ( ;; ) {
		Com_Memset( &ev, 0, sizeof( ev ) );
		ev.type = XR_TYPE_EVENT_DATA_BUFFER;
		if ( qxrPollEvent( xr.instance, &ev ) != XR_SUCCESS ) {
			break;
		}

		switch ( ev.type ) {
		case XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED: {
			const XrEventDataSessionStateChanged *sc = (const XrEventDataSessionStateChanged *)&ev;
			xr.state = sc->state;
			if ( vr_debug->integer ) {
				Com_Printf( "VR: session state %d\n", (int)sc->state );
			}

			if ( sc->state == XR_SESSION_STATE_READY ) {
				XrSessionBeginInfo bi = { XR_TYPE_SESSION_BEGIN_INFO };
				bi.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
				xr.sessionRunning = VR_OK( qxrBeginSession( xr.session, &bi ) );
			} else if ( sc->state == XR_SESSION_STATE_STOPPING ) {
				qxrEndSession( xr.session );
				xr.sessionRunning = qfalse;
			} else if ( sc->state == XR_SESSION_STATE_EXITING || sc->state == XR_SESSION_STATE_LOSS_PENDING ) {
				Com_Printf( "VR: the runtime ended the session, continuing on the monitor\n" );
				xr.sessionRunning = qfalse;
				VR_FlatFrameCap();
			}
			break;
		}
		case XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING:
			Com_Printf( "VR: OpenXR runtime is going away\n" );
			xr.sessionRunning = qfalse;
			VR_FlatFrameCap();
			break;
		case XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING:
			// the user recentred: reposition the menu panel too
			xr.menuPlaced = qfalse;
			xr.lastRawHeadValid = qfalse;
			break;
		default:
			break;
		}
	}
}

/*
==============================================================================

Init / shutdown

==============================================================================
*/

/*
=================
CL_VR_Init

Runs before the renderer starts, so it can size the renderer for the headset.
=================
*/
void CL_VR_Init( void ) {
	vr_enable = Cvar_Get( "vr_enable", "1", CVAR_LATCH );
	// never saved: a one-off flat launch must not stick (an old "seta" line in a config
	// would otherwise keep re-marking it for saving)
	vr_enable->flags &= ~CVAR_ARCHIVE;
	vr_resolutionScale = Cvar_Get( "vr_resolutionScale", "1.0", CVAR_ARCHIVE | CVAR_LATCH );
	vr_worldScale = Cvar_Get( "vr_worldScale", "39.37", CVAR_ARCHIVE );
	vr_rightHanded = Cvar_Get( "vr_rightHanded", "1", CVAR_ARCHIVE );
	vr_snapTurn = Cvar_Get( "vr_snapTurn", "45", CVAR_ARCHIVE );
	vr_turnSpeed = Cvar_Get( "vr_turnSpeed", "180", CVAR_ARCHIVE );
	vr_walkDirection = Cvar_Get( "vr_walkDirection", "0", CVAR_ARCHIVE );
	vr_deadzone = Cvar_Get( "vr_deadzone", "0.15", CVAR_ARCHIVE );
	vr_roomScale = Cvar_Get( "vr_roomScale", "1", CVAR_ARCHIVE );
	vr_weaponPitch = Cvar_Get( "vr_weaponPitch", "0", CVAR_ARCHIVE );
	vr_menuDistance = Cvar_Get( "vr_menuDistance", "2.0", CVAR_ARCHIVE );
	vr_menuWidth = Cvar_Get( "vr_menuWidth", "2.4", CVAR_ARCHIVE );
	vr_hudDistance = Cvar_Get( "vr_hudDistance", "1.3", CVAR_ARCHIVE );
	vr_debugView = Cvar_Get( "vr_debugView", "0", 0 );
	Cvar_Get( "r_vrDiag", "0", 0 );     // 1: log renderer state and hand poses every 3 s (console)
#ifdef __ANDROID__
	// Quest settings that changed default after test builds had already saved the old ones:
	// 1 (0.15): the full blood (Gore detail High) and the active ragdolls on
	{
		cvar_t *qd = Cvar_Get( "vr_questDefaults", "0", CVAR_ARCHIVE );
		if ( qd->integer < 1 ) {
			Cvar_Set( "vr_goreLite", "0" );
			Cvar_Set( "vr_activeRagdolls", "1" );
			Cvar_Set( "vr_questDefaults", "1" );
		}
		// 2 (0.23): the voxel gore on, the blood that opens bodies and runs (it was off on Quest)
		if ( qd->integer < 2 ) {
			Cvar_Set( "g_voxelGore", "1" );
			Cvar_Set( "vr_questDefaults", "2" );
		}
	}
#endif
	vr_hudWidth = Cvar_Get( "vr_hudWidth", "1.5", CVAR_ARCHIVE );
	vr_hudHeight = Cvar_Get( "vr_hudHeight", "-0.05", CVAR_ARCHIVE );
	vr_mirror = Cvar_Get( "vr_mirror", "1", CVAR_ARCHIVE );
	vr_hapticScale = Cvar_Get( "vr_hapticScale", "1.0", CVAR_ARCHIVE );
	vr_debug = Cvar_Get( "vr_debug", "0", 0 );
	Cvar_Get( "vr_renderWidth", "0", CVAR_ROM );
	Cvar_Get( "vr_renderHeight", "0", CVAR_ROM );

	// settings owned by the game modules, created here so the VR options menu works before
	// a level is loaded (same defaults as where they are used)
	Cvar_Get( "vr_manualReload", "1", CVAR_ARCHIVE );   // g_vr.c
	Cvar_Get( "vr_emptySwitch", "0", CVAR_ARCHIVE );    // cg_event.c
	Cvar_Get( "vr_aimSpread", "0.25", CVAR_ARCHIVE );   // g_weapon.c
	Cvar_Get( "vr_reticle", "1", CVAR_ARCHIVE );        // cg_vr.c
	Cvar_Get( "vr_drawHands", "1", CVAR_ARCHIVE );      // cg_vr.c
	Cvar_Get( "vr_ragdolls", "1", CVAR_ARCHIVE );       // cg_ragdoll.c
	Cvar_Get( "vr_fullBody", "1", CVAR_ARCHIVE );       // cg_vrbody.c
	Cvar_Get( "vr_scopes", "1", CVAR_ARCHIVE );         // cg_vrscope.c
	Cvar_Get( "vr_recoil", "1", CVAR_ARCHIVE );         // cg_vrrecoil.c
	vr_hipNotebook = Cvar_Get( "vr_notebookAtHip", "0", CVAR_ARCHIVE );   // off by default (Y opens it)
	vr_flatCutscenes = Cvar_Get( "vr_flatCutscenes", "1", CVAR_ARCHIVE );
	vr_teleport = Cvar_Get( "vr_teleport", "0", CVAR_ARCHIVE );
	vr_seated = Cvar_Get( "vr_seated", "0", CVAR_ARCHIVE );
	vr_seatedHeight = Cvar_Get( "vr_seatedHeight", "0.5", CVAR_ARCHIVE );
	vr_heightOffset = Cvar_Get( "vr_heightOffset", "0", CVAR_ARCHIVE );
	vr_crouchHeight = Cvar_Get( "vr_crouchHeight", "1.1", CVAR_ARCHIVE );
	vr_lean = Cvar_Get( "vr_lean", "0.4", CVAR_ARCHIVE );
	Cvar_Get( "vr_throwAim", "1", CVAR_ARCHIVE );      // grenades and knives land on the reticle (g_vr.c)
	Cvar_Get( "vr_vignette", "0", CVAR_ARCHIVE );            // cg_vrcomfort.c
	Cvar_Get( "vr_wristHud", "1", CVAR_ARCHIVE );           // cg_vrwrist.c
	Cvar_Get( "vr_pouchMags", "1", CVAR_ARCHIVE );          // spare magazines shown in the pouch
	Cvar_Get( "vr_gunSize", "1", CVAR_ARCHIVE );       // guns and hands: 1 life size, 1.15 larger, 0.87 smaller
	VR_InitBindings();
	Cbuf_AddText( "exec vr_controls.cfg\n" );              // the player's button layout

	Com_Memset( &com_vr, 0, sizeof( com_vr ) );
	com_vr.grabbedEntity = -1;
	com_vr.chambered = qtrue;
	com_vr.worldScale = vr_worldScale->value;
	com_vr.rightHanded = 1;

#ifdef USE_GL4ES
	if ( xr.instanceReady ) {
		// game_restart on gl4es: the instance and the session were kept along with the GL
		// context (see cl_quitting in cl_main.c), the cvars were reset: set them again
		VR_HeadsetCvars();
		return;
	}
#endif
	Com_Memset( &xr, 0, sizeof( xr ) );

	vr_simulate = Cvar_Get( "vr_simulate", "0", CVAR_LATCH );
	vr_simulate->flags &= ~CVAR_ARCHIVE;
	vr_simHead = Cvar_Get( "vr_simHead", "0 0 1.7 0 0 0", 0 );
	vr_simHand[VR_HAND_LEFT] = Cvar_Get( "vr_simHandL", "0.35 0.2 1.2 0 0 0", 0 );
	vr_simHand[VR_HAND_RIGHT] = Cvar_Get( "vr_simHandR", "0.35 -0.2 1.2 0 0 0", 0 );
	vr_simButtons = Cvar_Get( "vr_simButtons", "", 0 );
	vr_simStick[VR_HAND_LEFT] = Cvar_Get( "vr_simStickL", "0 0", 0 );
	vr_simStick[VR_HAND_RIGHT] = Cvar_Get( "vr_simStickR", "0 0", 0 );
	if ( vr_simulate->integer ) {
		// no headset: the window shows the game as the headset would, poses from cvars
		xr.sim = qtrue;
		xr.playSpaceIsStage = qtrue;
		xr.state = XR_SESSION_STATE_FOCUSED;
		Cvar_Set( "cg_viewsize", "100" );
		Cvar_Set( "r_znear", "1" );
		Com_Printf( "VR: simulated headset (vr_simulate 1)\n" );
		return;
	}

	if ( !vr_enable->integer ) {
		VR_FlatFrameCap();
		Com_Printf( "VR: disabled (vr_enable 0)\n" );
		return;
	}

	if ( !VR_LoadLoader() || !VR_CreateInstance() ) {
		if ( xr.instance ) {
			qxrDestroyInstance( xr.instance );
			xr.instance = XR_NULL_HANDLE;
		}
		VR_FlatFrameCap();
		return;
	}

	xr.instanceReady = qtrue;
	VR_HeadsetCvars();
}

/*
=================
VR_HeadsetCvars

The settings the headset path depends on, set once the instance is there.
=================
*/
static void VR_HeadsetCvars( void ) {
	Cvar_Set( "vr_renderWidth", va( "%d", xr.width ) );
	Cvar_Set( "vr_renderHeight", va( "%d", xr.height ) );

	Cvar_Set( "r_fbo", "1" );               // eyes are composited through the offscreen FBO
	Cvar_Get( "vr_flatMaxfps", "125", CVAR_ARCHIVE );
	Cvar_Get( "vr_flatSwapInterval", "1", CVAR_ARCHIVE );
	Cvar_Get( "vr_flatSwapRestore", "0", CVAR_ARCHIVE );
	if ( Cvar_VariableIntegerValue( "com_maxfps" ) > 0 ) {
		Cvar_Set( "vr_flatMaxfps", Cvar_VariableString( "com_maxfps" ) );     // (for flatscreen, see above)
	}
	if ( !Cvar_VariableIntegerValue( "vr_flatSwapRestore" ) ) {
		Cvar_Set( "vr_flatSwapInterval", Cvar_VariableString( "r_swapInterval" ) );
		Cvar_Set( "vr_flatSwapRestore", "1" );
	}
	Cvar_Set( "r_swapInterval", "0" );      // xrWaitFrame paces the game, not the monitor
	Cvar_Set( "com_maxfps", "0" );
	Cvar_Set( "ui_fixedAspect", "0" );      // 640x480 UI stretched over the 4:3 panel
	Cvar_Set( "cg_fixedAspect", "0" );
	Cvar_Set( "cg_viewsize", "100" );
	Cvar_Set( "r_znear", "1" );             // hands and guns are close to the eyes
}

void CL_VR_Shutdown( void ) {
	CL_VR_ShutdownSession();
	if ( xr.instance ) {
		qxrDestroyInstance( xr.instance );
		xr.instance = XR_NULL_HANDLE;
	}
	if ( xr.loader ) {
#ifdef VR_GLES
		dlclose( xr.loader );
#else
		FreeLibrary( xr.loader );
#endif
		xr.loader = NULL;
	}
	xr.instanceReady = qfalse;
}

qboolean CL_VR_Active( void ) {
	if ( xr.sim ) {
		return qtrue;
	}
	return xr.session != XR_NULL_HANDLE && xr.sessionRunning;
}

/*
==============================================================================

Per frame: tracking

==============================================================================
*/

/*
==============================================================================

Simulated headset (vr_simulate 1): testing VR without one

Head and hands come from cvars, in play space with Quake axes (metres: x forward, y left,
z up from the floor; then pitch yaw roll in degrees):
  vr_simHead "0 0 1.7 0 0 0"   vr_simHandL / vr_simHandR "0.35 0.2 1.2 0 0 0"
Buttons held: vr_simButtons, tokens L/R + T trigger, G grip, A lower, B upper, S stick
click, M menu (e.g. "RT LG"). Sticks: vr_simStickL / vr_simStickR "x y".
The game draws the right eye's 3D view and the HUD layer flat into the window, with the
headset code (aim, hands, room scale, grabbing) running as it would with one.
==============================================================================
*/

static void VR_SimPose( const char *str, XrPosef *pose ) {
	float v[6] = { 0, 0, 0, 0, 0, 0 }, m[3][3], t;
	vec3_t ang, ax[3], c[3];
	int k;

	sscanf( str, "%f %f %f %f %f %f", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5] );
	pose->position.x = -v[1];
	pose->position.y = v[2];
	pose->position.z = -v[0];
	VectorSet( ang, v[3], v[4], v[5] );
	AnglesToAxis( ang, ax );        // forward, left, up
	// the local XR axes (right, up, back) in XR play space
	c[0][0] = ax[1][1]; c[0][1] = -ax[1][2]; c[0][2] = ax[1][0];       // -left
	c[1][0] = -ax[2][1]; c[1][1] = ax[2][2]; c[1][2] = -ax[2][0];      // up
	c[2][0] = ax[0][1]; c[2][1] = -ax[0][2]; c[2][2] = ax[0][0];       // -forward
	for ( k = 0; k < 3; k++ ) {
		m[k][0] = c[0][k];
		m[k][1] = c[1][k];
		m[k][2] = c[2][k];
	}
	t = m[0][0] + m[1][1] + m[2][2];
	if ( t > 0 ) {
		float r = sqrt( t + 1.0f ) * 2;
		pose->orientation.w = 0.25f * r;
		pose->orientation.x = ( m[2][1] - m[1][2] ) / r;
		pose->orientation.y = ( m[0][2] - m[2][0] ) / r;
		pose->orientation.z = ( m[1][0] - m[0][1] ) / r;
	} else if ( m[0][0] > m[1][1] && m[0][0] > m[2][2] ) {
		float r = sqrt( 1.0f + m[0][0] - m[1][1] - m[2][2] ) * 2;
		pose->orientation.w = ( m[2][1] - m[1][2] ) / r;
		pose->orientation.x = 0.25f * r;
		pose->orientation.y = ( m[0][1] + m[1][0] ) / r;
		pose->orientation.z = ( m[0][2] + m[2][0] ) / r;
	} else if ( m[1][1] > m[2][2] ) {
		float r = sqrt( 1.0f + m[1][1] - m[0][0] - m[2][2] ) * 2;
		pose->orientation.w = ( m[0][2] - m[2][0] ) / r;
		pose->orientation.x = ( m[0][1] + m[1][0] ) / r;
		pose->orientation.y = 0.25f * r;
		pose->orientation.z = ( m[1][2] + m[2][1] ) / r;
	} else {
		float r = sqrt( 1.0f + m[2][2] - m[0][0] - m[1][1] ) * 2;
		pose->orientation.w = ( m[1][0] - m[0][1] ) / r;
		pose->orientation.x = ( m[0][2] + m[2][0] ) / r;
		pose->orientation.y = ( m[1][2] + m[2][1] ) / r;
		pose->orientation.z = 0.25f * r;
	}
}

static qboolean VR_SimButton( int h, char b ) {
	const char *p = vr_simButtons->string;
	char hc = h == VR_HAND_LEFT ? 'L' : 'R';

	for ( ; p[0] && p[1]; p++ ) {
		if ( toupper( p[0] ) == hc && toupper( p[1] ) == b && ( p == vr_simButtons->string || p[-1] == ' ' ) ) {
			return qtrue;
		}
	}
	return qfalse;
}

static void VR_SimInput( void ) {
	int h, b;

	VR_SimPose( vr_simHead->string, &xr.head );
	xr.headValid = qtrue;
	for ( h = 0; h < 2; h++ ) {
		vrHand_t *hand = &xr.hands[h];

		Com_Memcpy( hand->wasDown, hand->down, sizeof( hand->down ) );
		hand->trigger = VR_SimButton( h, 'T' ) ? 1.0f : 0.0f;
		hand->squeeze = VR_SimButton( h, 'G' ) ? 1.0f : 0.0f;
		hand->stick[0] = hand->stick[1] = 0;
		sscanf( vr_simStick[h]->string, "%f %f", &hand->stick[0], &hand->stick[1] );
		hand->down[VRB_TRIGGER] = hand->trigger > 0.5f;
		hand->down[VRB_SQUEEZE] = hand->squeeze > 0.5f;
		hand->down[VRB_LOWER] = VR_SimButton( h, 'A' );
		hand->down[VRB_UPPER] = VR_SimButton( h, 'B' );
		hand->down[VRB_STICK] = VR_SimButton( h, 'S' );
		hand->down[VRB_MENU] = VR_SimButton( h, 'M' );
		hand->down[VRB_STICK_UP] = hand->stick[1] > 0.75f;
		hand->down[VRB_STICK_DOWN] = hand->stick[1] < -0.75f;
		hand->down[VRB_STICK_RIGHT] = hand->stick[0] > 0.75f;
		hand->down[VRB_STICK_LEFT] = hand->stick[0] < -0.75f;
		for ( b = 0; b < VRB_COUNT; b++ ) {
			if ( hand->down[b] && !hand->wasDown[b] ) {
				hand->downTime[b] = cls.realtime;
			}
		}
		VR_SimPose( vr_simHand[h]->string, &hand->grip );
		hand->aim = hand->grip;
		hand->gripValid = hand->aimValid = qtrue;
	}
}

static void VR_UpdateTracking( void ) {
	XrViewLocateInfo vli = { XR_TYPE_VIEW_LOCATE_INFO };
	XrViewState vs = { XR_TYPE_VIEW_STATE };
	uint32_t count = 0;
	int h, dom;
	vec3_t rawHead;

	xr.views[0].type = xr.views[1].type = XR_TYPE_VIEW;
	xr.headViews[0].type = xr.headViews[1].type = XR_TYPE_VIEW;

	if ( xr.sim ) {
		VR_SimInput();
	} else {
		vli.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
		vli.displayTime = xr.frameState.predictedDisplayTime;
		vli.space = xr.playSpace;
		qxrLocateViews( xr.session, &vli, &vs, 2, &count, xr.views );
		vli.space = xr.viewSpace;
		qxrLocateViews( xr.session, &vli, &vs, 2, &count, xr.headViews );

		xr.headValid = VR_LocatePose( xr.viewSpace, xr.playSpace, &xr.head );
		if ( !xr.headValid ) {
			return;
		}

		VR_ReadInput();
	}

	// artificial turning before poses are converted, so everything agrees this frame
	dom = vr_rightHanded->integer ? VR_HAND_RIGHT : VR_HAND_LEFT;
	com_vr.worldScale = vr_worldScale->value;
	com_vr.rightHanded = vr_rightHanded->integer ? 1 : 0;

	// room-scale: head movement since the last frame, in the turned play space
	VR_XrPosToQuake( &xr.head.position, rawHead );
	if ( xr.lastRawHeadValid ) {
		vec3_t delta, turned;
		VectorSubtract( rawHead, xr.lastRawHead, delta );
		VR_RotateYaw( delta, xr.turnYaw, turned );
		xr.pendingMove[0] += turned[0];
		xr.pendingMove[1] += turned[1];
	}
	VectorCopy( rawHead, xr.lastRawHead );
	xr.lastRawHeadValid = qtrue;

	VR_PoseToPlay( &xr.head, com_vr.hmdOrigin, com_vr.hmdAngles );

	// hands sit at the grip pose (the palm), but point along the aim pose: the grip pose's
	// forward axis runs up the controller handle, the aim pose points like a gun barrel
	for ( h = 0; h < 2; h++ ) {
		com_vr.handValid[h] = xr.hands[h].gripValid;
		if ( xr.hands[h].gripValid ) {
			VR_PoseToPlay( &xr.hands[h].grip, com_vr.handOrigin[h], com_vr.handAngles[h] );
			if ( xr.hands[h].aimValid ) {
				vec3_t unused;
				VR_PoseToPlay( &xr.hands[h].aim, unused, com_vr.handAngles[h] );
				VR_AimRollFromGrip( &xr.hands[h].aim, &xr.hands[h].grip, com_vr.handAngles[h] );
			}
		}
	}

	// physical crouch: the head's real height, before seated play stands it up
	xr.headHeight = com_vr.hmdOrigin[2] / vr_worldScale->value;
	{
		// seated: the head raised to a standing height; and the height offset (VR OPTIONS)
		float up = vr_heightOffset->value;
		if ( vr_seated->integer ) {
			up += vr_seatedHeight->value;
		}
		up *= vr_worldScale->value;
		com_vr.hmdOrigin[2] += up;
		com_vr.handOrigin[0][2] += up;
		com_vr.handOrigin[1][2] += up;
	}

	// the off hand holding the gun alone: until it lets go, or the gun hand takes the grip back
	// (a grip press there, or just coming back to it)
	if ( xr.gunInOff ) {
		vec3_t offAxis[3], gunAxis[3];
		float away;
		int i;

		AnglesToAxis( com_vr.handAngles[!dom], offAxis );
		VectorCopy( com_vr.handOrigin[!dom], com_vr.gunOrigin );
		for ( i = 0; i < 3; i++ ) {
			VectorMA( com_vr.gunOrigin, xr.gunInOffPos[i], offAxis[i], com_vr.gunOrigin );
			VectorScale( offAxis[0], xr.gunInOffAxis[i][0], gunAxis[i] );
			VectorMA( gunAxis[i], xr.gunInOffAxis[i][1], offAxis[1], gunAxis[i] );
			VectorMA( gunAxis[i], xr.gunInOffAxis[i][2], offAxis[2], gunAxis[i] );
		}
		away = Distance( com_vr.handOrigin[dom], com_vr.gunOrigin );
		if ( away > 0.15f * vr_worldScale->value ) {
			xr.gunHandAway = qtrue;
		}
		if ( !xr.hands[!dom].down[VRB_SQUEEZE] || !com_vr.handValid[!dom] || !com_vr.handValid[dom] ) {
			xr.gunInOff = qfalse;       // dropped: back in the gun hand
		} else if ( away < 0.15f * vr_worldScale->value &&
					( ( xr.hands[dom].down[VRB_SQUEEZE] && !xr.hands[dom].wasDown[VRB_SQUEEZE] ) ||
					  ( xr.gunHandAway && away < 0.07f * vr_worldScale->value ) ) ) {
			xr.gunInOff = qfalse;       // taken back, still held two handed
			xr.steadyLatched = qtrue;
			xr.rightGripCombo = qtrue;  // (that grip press doesn't open the weapon wheel)
		} else {
			AxisToAngles( gunAxis, com_vr.weaponAngles );
			com_vr.weaponAngles[PITCH] += com_vr.recoilPitch;
			com_vr.twoHanded = qfalse;
			com_vr.gunInOffHand = qtrue;
			return;
		}
	}
	com_vr.gunInOffHand = qfalse;
	VectorCopy( com_vr.handOrigin[dom], com_vr.gunOrigin );

	// weapon aim: the dominant grip pose, optionally steadied by the off hand
	if ( com_vr.handValid[dom] ) {
		VectorCopy( com_vr.handAngles[dom], com_vr.weaponAngles );
		com_vr.weaponAngles[PITCH] += vr_weaponPitch->value;

		// Two handed aim is decided when the off hand closes its grip: only a hold in front
		// of the gun hand, along the barrel, steadies the gun. Anywhere else (the bolt, the
		// slide, a magazine well) leaves the aim alone so the game can use the grab.
		if ( !xr.hands[!dom].down[VRB_SQUEEZE] || !com_vr.handValid[!dom] ) {
			xr.steadyLatched = qfalse;
		} else if ( !xr.hands[!dom].wasDown[VRB_SQUEEZE] ) {
			vec3_t rel, fwd, right, up, lateral, spot;
			float along;

			VectorSubtract( com_vr.handOrigin[!dom], com_vr.handOrigin[dom], rel );
			AngleVectors( com_vr.weaponAngles, fwd, right, up );
			if ( com_vr.supportValid ) {
				// where the flat game's support hand holds this gun (cgame measures it), with
				// room around it
				VectorScale( fwd, com_vr.supportRel[0], spot );
				VectorMA( spot, -com_vr.supportRel[1], right, spot );
				VectorMA( spot, com_vr.supportRel[2], up, spot );
				xr.steadyLatched = Distance( rel, spot ) < 0.14f * vr_worldScale->value;
			} else {
				along = DotProduct( rel, fwd );
				VectorMA( rel, -along, fwd, lateral );
				xr.steadyLatched = along > 0.25f * vr_worldScale->value &&
								   VectorLength( lateral ) < 0.15f * vr_worldScale->value;
			}
		}

		com_vr.twoHanded = qfalse;
		// (not while the off hand is busy reloading or carrying a body)
		if ( xr.steadyLatched && com_vr.twoHandAllowed && !com_vr.binocsOut &&
			 !com_vr.heldItem && !com_vr.chargeHeld && com_vr.grabbedEntity < 0 ) {
			vec3_t dir, ang;
			VectorSubtract( com_vr.handOrigin[!dom], com_vr.handOrigin[dom], dir );
			if ( VectorLength( dir ) > 0.12f * vr_worldScale->value ) {
				vectoangles( dir, ang );
				com_vr.weaponAngles[PITCH] = AngleNormalize180( ang[PITCH] );
				com_vr.weaponAngles[YAW] = ang[YAW];
				com_vr.twoHanded = qtrue;
			}
		}
		// grip tap while held two handed: the off hand takes the gun as it is now
		if ( xr.gunToOff && com_vr.twoHanded ) {
			vec3_t offAxis[3], gunAxis[3], d;
			int i, j;

			AnglesToAxis( com_vr.handAngles[!dom], offAxis );
			AnglesToAxis( com_vr.weaponAngles, gunAxis );
			VectorSubtract( com_vr.handOrigin[dom], com_vr.handOrigin[!dom], d );
			for ( i = 0; i < 3; i++ ) {
				xr.gunInOffPos[i] = DotProduct( d, offAxis[i] );
				for ( j = 0; j < 3; j++ ) {
					xr.gunInOffAxis[i][j] = DotProduct( gunAxis[i], offAxis[j] );
				}
			}
			xr.gunInOff = qtrue;
			xr.gunHandAway = qfalse;
		}
		xr.gunToOff = qfalse;
		// recoil, from cgame (cg_vrrecoil.c): the shots go where the kicked gun points
		com_vr.weaponAngles[PITCH] += com_vr.recoilPitch;
	} else {
		// no controller: aim with the head
		VectorCopy( com_vr.hmdAngles, com_vr.weaponAngles );
	}
}

/*
=================
CL_VR_BeginFrame

Waits for the headset, then samples head, hands and buttons. Safe to call more than
once per frame; only the first call does work.
=================
*/
void CL_VR_BeginFrame( void ) {
	XrFrameWaitInfo fwi = { XR_TYPE_FRAME_WAIT_INFO };
	XrFrameBeginInfo fbi = { XR_TYPE_FRAME_BEGIN_INFO };

	if ( xr.sim ) {
		if ( !xr.frameBegun ) {
			xr.frameBegun = qtrue;
			com_vr.active = qtrue;
			VR_UpdateTracking();
		}
		return;
	}
	if ( xr.session == XR_NULL_HANDLE ) {
		return;
	}

	VR_PollEvents();

	if ( !xr.sessionRunning ) {
		com_vr.active = qfalse;
		return;
	}
	if ( xr.frameBegun ) {
		return;
	}

	Com_Memset( &xr.frameState, 0, sizeof( xr.frameState ) );
	xr.frameState.type = XR_TYPE_FRAME_STATE;
	if ( !VR_OK( qxrWaitFrame( xr.session, &fwi, &xr.frameState ) ) ) {
		return;
	}
	if ( !VR_OK( qxrBeginFrame( xr.session, &fbi ) ) ) {
		return;
	}
	xr.frameBegun = qtrue;
	com_vr.active = qtrue;

	VR_UpdateTracking();
}

/*
==============================================================================

Controls

==============================================================================
*/

// "+command" style actions that need a matching "-command" when released
static void VR_ButtonCommand( const char *cmd, qboolean down ) {
	int i;

	if ( down ) {
		for ( i = 0; i < xr.numHeldCommands; i++ ) {
			if ( !strcmp( xr.heldCommands[i], cmd ) ) {
				return;
			}
		}
		if ( xr.numHeldCommands < ARRAY_LEN( xr.heldCommands ) ) {
			Q_strncpyz( xr.heldCommands[xr.numHeldCommands++], cmd, sizeof( xr.heldCommands[0] ) );
		}
		Cbuf_AddText( va( "+%s\n", cmd ) );
	} else {
		for ( i = 0; i < xr.numHeldCommands; i++ ) {
			if ( !strcmp( xr.heldCommands[i], cmd ) ) {
				xr.heldCommands[i][0] = 0;
				memmove( &xr.heldCommands[i], &xr.heldCommands[i + 1],
						 ( xr.numHeldCommands - i - 1 ) * sizeof( xr.heldCommands[0] ) );
				xr.numHeldCommands--;
				Cbuf_AddText( va( "-%s\n", cmd ) );
				return;
			}
		}
	}
}

static void VR_ClearActionHolds( void );

static void VR_ReleaseAllCommands( void ) {
	VR_ClearActionHolds();
	xr.attackHeld = qfalse;
	xr.attackOffHeld = qfalse;
	while ( xr.numHeldCommands > 0 ) {
		VR_ButtonCommand( xr.heldCommands[0], qfalse );
	}
}

static void VR_Hold( const char *cmd, int hand, vrButton_t b ) {
	if ( VR_Pressed( hand, b ) ) {
		VR_ButtonCommand( cmd, qtrue );
	} else if ( VR_Released( hand, b ) ) {
		VR_ButtonCommand( cmd, qfalse );
	}
}

/*
=================
VR_HandAtHip

The off hand down at the hip on its own side (the notebook's pocket).
=================
*/
static qboolean VR_HandAtHip( int hand ) {
	float rel[3], f[3], fwd[2], right[2], len, side, ahead;
	static const float minusZ[3] = { 0, 0, -1 };

	if ( !xr.hands[hand].gripValid || !xr.headValid ) {
		return qfalse;
	}
	rel[0] = xr.hands[hand].grip.position.x - xr.head.position.x;
	rel[1] = xr.hands[hand].grip.position.y - xr.head.position.y;
	rel[2] = xr.hands[hand].grip.position.z - xr.head.position.z;
	VR_QuatRotate( &xr.head.orientation, minusZ, f );     // where the head faces, level
	len = sqrt( f[0] * f[0] + f[2] * f[2] );
	if ( len < 0.01f ) {
		return qfalse;
	}
	fwd[0] = f[0] / len;
	fwd[1] = f[2] / len;
	right[0] = -fwd[1];
	right[1] = fwd[0];
	ahead = rel[0] * fwd[0] + rel[2] * fwd[1];
	side = rel[0] * right[0] + rel[2] * right[1];
	if ( hand == VR_HAND_LEFT ) {
		side = -side;
	}
	return rel[1] < -0.45f && rel[1] > -0.95f && side > 0.10f && ahead < 0.15f && ahead > -0.25f;
}

/*
==============================================================================

Remappable game controls

Each action is a cvar, vr_bind_<action>, holding one or more inputs separated by
spaces. vr_controls.cfg (exec'd at startup) sets them, so players on other
controllers can move things around. Input names, as on Quest Touch for a right
handed player (the weapon hand is "R"; vr_rightHanded 0 swaps the hands):

  A B          weapon hand lower / upper face button
  X Y          off hand lower / upper face button
  RTRIG LTRIG  triggers          RGRIP LGRIP  grips
  RCLICK LCLICK  stick clicks
  RUP RDOWN RLEFT RRIGHT / LUP LDOWN LLEFT LRIGHT  stick pushed that way
  G+<input>    only while the weapon hand grip is held

A plain input does nothing while the weapon hand grip is held, so the same button
can carry a plain action and a G+ action. Fire, the off hand trigger (sprint, or
the second gun), grip tap reload, stick movement and turning are not remapped.

==============================================================================
*/

typedef enum {
	VRA_JUMP,
	VRA_CROUCH,
	VRA_STAND,
	VRA_USE,
	VRA_RELOAD,
	VRA_WEAPNEXT,
	VRA_WEAPPREV,
	VRA_KICK,
	VRA_NOTEBOOK,
	VRA_HUD,
	VRA_USEITEM,
	VRA_ITEMNEXT,
	VRA_ALTFIRE,
	VRA_MAGDOM,
	VRA_MAGOFF,
	VRA_COUNT
} vrAction_t;

static const struct {
	const char *cvar;
	const char *def;
} vrActions[VRA_COUNT] = {
	// the RTCWQuest layout
	{ "vr_bind_jump",     "RUP" },
	{ "vr_bind_crouch",   "RDOWN" },
	{ "vr_bind_stand",    "none" },
	{ "vr_bind_use",      "RCLICK" },
	{ "vr_bind_reload",   "none" },
	{ "vr_bind_weapnext", "none" },
	{ "vr_bind_weapprev", "none" },
	{ "vr_bind_kick",     "LCLICK" },
	{ "vr_bind_notebook", "Y" },
	{ "vr_bind_hud",      "G+A" },
	{ "vr_bind_useitem",  "G+X" },
	{ "vr_bind_itemnext", "G+B" },
	{ "vr_bind_altfire",  "none" },
	{ "vr_bind_magdom",   "A" },      // the weapon hand's gun drops its magazine
	{ "vr_bind_magoff",   "X" },      // the off hand's gun (dual wielding), or the one gun
};

static const struct {
	const char *name;
	qboolean    offHand;
	vrButton_t  button;
} vrInputs[] = {
	{ "A", qfalse, VRB_LOWER },        { "B", qfalse, VRB_UPPER },
	{ "X", qtrue, VRB_LOWER },         { "Y", qtrue, VRB_UPPER },
	{ "RTRIG", qfalse, VRB_TRIGGER },  { "LTRIG", qtrue, VRB_TRIGGER },
	{ "RGRIP", qfalse, VRB_SQUEEZE },  { "LGRIP", qtrue, VRB_SQUEEZE },
	{ "RCLICK", qfalse, VRB_STICK },   { "LCLICK", qtrue, VRB_STICK },
	{ "RUP", qfalse, VRB_STICK_UP },   { "RDOWN", qfalse, VRB_STICK_DOWN },
	{ "RLEFT", qfalse, VRB_STICK_LEFT }, { "RRIGHT", qfalse, VRB_STICK_RIGHT },
	{ "LUP", qtrue, VRB_STICK_UP },    { "LDOWN", qtrue, VRB_STICK_DOWN },
	{ "LLEFT", qtrue, VRB_STICK_LEFT }, { "LRIGHT", qtrue, VRB_STICK_RIGHT },
};

#define VR_MAX_ACTION_INPUTS 4

typedef struct {
	int         count;
	int         hand[VR_MAX_ACTION_INPUTS];         // 0 weapon hand, 1 off hand
	vrButton_t  button[VR_MAX_ACTION_INPUTS];
	qboolean    grip[VR_MAX_ACTION_INPUTS];         // needs the weapon hand grip
} vrActionBinding_t;

static cvar_t      *vr_bindCvars[VRA_COUNT];
static vrActionBinding_t vrBindings[VRA_COUNT];
static qboolean    vrActionHeld[VRA_COUNT];
static qboolean    vrTriggerBound;      // something uses the weapon trigger with the grip

static void VR_ParseBinding( int a ) {
	vrActionBinding_t *b = &vrBindings[a];
	char buf[MAX_CVAR_VALUE_STRING];
	char *tok, *p;
	int i;

	Com_Memset( b, 0, sizeof( *b ) );
	Q_strncpyz( buf, vr_bindCvars[a]->string, sizeof( buf ) );
	for ( p = buf; ( tok = strtok( p, " ,\t" ) ) != NULL && b->count < VR_MAX_ACTION_INPUTS; p = NULL ) {
		qboolean grip = qfalse;

		if ( !Q_stricmpn( tok, "G+", 2 ) ) {
			grip = qtrue;
			tok += 2;
		}
		for ( i = 0; i < ARRAY_LEN( vrInputs ); i++ ) {
			if ( !Q_stricmp( tok, vrInputs[i].name ) ) {
				break;
			}
		}
		if ( i == ARRAY_LEN( vrInputs ) ) {
			if ( Q_stricmp( tok, "none" ) ) {
				Com_Printf( "%s: unknown VR input \"%s\"\n", vr_bindCvars[a]->name, tok );
			}
			continue;
		}
		b->hand[b->count] = vrInputs[i].offHand;
		b->button[b->count] = vrInputs[i].button;
		b->grip[b->count] = grip;
		b->count++;
	}
}

static void VR_InitBindings( void ) {
	int a;

	for ( a = 0; a < VRA_COUNT; a++ ) {
		vr_bindCvars[a] = Cvar_Get( vrActions[a].cvar, vrActions[a].def, 0 );
		vr_bindCvars[a]->modified = qtrue;
	}
}

static void VR_UpdateBindings( void ) {
	int a, i;

	vrTriggerBound = qfalse;
	for ( a = 0; a < VRA_COUNT; a++ ) {
		if ( vr_bindCvars[a]->modified ) {
			vr_bindCvars[a]->modified = qfalse;
			VR_ParseBinding( a );
		}
		for ( i = 0; i < vrBindings[a].count; i++ ) {
			if ( vrBindings[a].hand[i] == 0 && vrBindings[a].button[i] == VRB_TRIGGER && vrBindings[a].grip[i] ) {
				vrTriggerBound = qtrue;
			}
		}
	}
}

/*
=================
VR_ActionPressed / VR_ActionUpdate

Pressed: one of the action's inputs went down this frame (with the grip as asked).
Update: for held actions, also reports when the input that started it lets go.
=================
*/
static qboolean VR_ActionPressed( vrAction_t a ) {
	int dom = vr_rightHanded->integer ? VR_HAND_RIGHT : VR_HAND_LEFT;
	qboolean gripHeld = xr.hands[dom].down[VRB_SQUEEZE];
	const vrActionBinding_t *b = &vrBindings[a];
	int i;

	for ( i = 0; i < b->count; i++ ) {
		int hand = b->hand[i] ? !dom : dom;
		qboolean isGrip = !b->hand[i] && b->button[i] == VRB_SQUEEZE;

		if ( !VR_Pressed( hand, b->button[i] ) ) {
			continue;
		}
		if ( b->grip[i] ? gripHeld : ( !gripHeld || isGrip ) ) {
			if ( b->grip[i] ) {
				xr.rightGripCombo = qtrue;      // not a grip tap reload
			}
			return qtrue;
		}
	}
	return qfalse;
}

static qboolean VR_ActionDown( vrAction_t a ) {
	int dom = vr_rightHanded->integer ? VR_HAND_RIGHT : VR_HAND_LEFT;
	const vrActionBinding_t *b = &vrBindings[a];
	int i;

	for ( i = 0; i < b->count; i++ ) {
		if ( xr.hands[b->hand[i] ? !dom : dom].down[b->button[i]] ) {
			return qtrue;
		}
	}
	return qfalse;
}

// a "+command" for as long as the action's input is held
static void VR_ActionHold( vrAction_t a, const char *cmd ) {
	if ( VR_ActionPressed( a ) ) {
		vrActionHeld[a] = qtrue;
		VR_ButtonCommand( cmd, qtrue );
	} else if ( vrActionHeld[a] && !VR_ActionDown( a ) ) {
		vrActionHeld[a] = qfalse;
		VR_ButtonCommand( cmd, qfalse );
	}
}

static void VR_ClearActionHolds( void ) {
	Com_Memset( vrActionHeld, 0, sizeof( vrActionHeld ) );
}

static qboolean VR_CommandHeld( const char *cmd ) {
	int i;

	for ( i = 0; i < xr.numHeldCommands; i++ ) {
		if ( !strcmp( xr.heldCommands[i], cmd ) ) {
			return qtrue;
		}
	}
	return qfalse;
}

/*
=================
VR weapon wheel

Holding the gun hand grip opens the game's own weapon wheel on the HUD (a tap still
reloads), as in RTCWQuest. Move the hand towards a weapon and
let go of the grip, or pull the trigger, to switch to it. The stick doesn't turn while the
wheel is open, or until it's back in the middle afterwards; left / right on it turns the pages). Any other button (A / B / X / Y, a stick click) closes it without switching,
and still does its own job, so the grip combos work as before.
=================
*/
#define VR_WHEEL_HOLD_MS    300
#define VR_DOUBLE_PRESS_MS  350
#define VR_WHEEL_REACH      0.10f       // metres of hand travel for a full pick

static struct {
	qboolean    open;
	qboolean    quiet;      // closed, the stick still has to come back to the middle
	float       start[2];   // the hand in head space (x right, y up) when it opened
	float       point[2];   // where it points on the wheel, smoothed
	qboolean    paged;      // the stick turned a page, it has to come back first
} vrWheel;

static qboolean VR_WheelHand( int dom, float out[2] ) {
	XrQuaternionf inv;
	float rel[3], local[3];

	if ( !xr.hands[dom].gripValid || !xr.headValid ) {
		return qfalse;
	}
	rel[0] = xr.hands[dom].grip.position.x - xr.head.position.x;
	rel[1] = xr.hands[dom].grip.position.y - xr.head.position.y;
	rel[2] = xr.hands[dom].grip.position.z - xr.head.position.z;
	inv = xr.head.orientation;
	inv.x = -inv.x;
	inv.y = -inv.y;
	inv.z = -inv.z;
	VR_QuatRotate( &inv, rel, local );      // head space: x right, y up, -z forward
	out[0] = local[0];
	out[1] = local[1];
	return qtrue;
}

static void VR_WheelClose( qboolean pick ) {
	if ( vrWheel.open ) {
		Cbuf_AddText( pick ? "-weaponwheel\n" : "vrweaponwheelcancel\n" );
	}
	vrWheel.open = qfalse;
	vrWheel.quiet = qtrue;
}

// the stick belongs to the wheel while it's open: no turning or stick buttons
static void VR_WheelQuietStick( vrHand_t *d ) {
	int b;

	if ( !vrWheel.open && vrWheel.quiet &&
		 sqrt( d->stick[0] * d->stick[0] + d->stick[1] * d->stick[1] ) < 0.3f ) {
		vrWheel.quiet = qfalse;
	}
	if ( vrWheel.open || vrWheel.quiet ) {
		d->stick[0] = d->stick[1] = 0.0f;
		for ( b = VRB_STICK_UP; b <= VRB_STICK_RIGHT; b++ ) {
			d->down[b] = d->wasDown[b] = qfalse;
		}
	}
}

// qtrue when the wheel took this frame's trigger
static qboolean VR_Wheel( int dom ) {
	static const vrButton_t cancel[] = { VRB_LOWER, VRB_UPPER, VRB_STICK, VRB_MENU };
	vrHand_t *d = &xr.hands[dom];
	float pos[2], x, y, len;
	int h, i;

	if ( !vrWheel.open ) {
		// (rightGripCombo: a combo or the wheel already used this hold, see VR_GameControls)
		if ( d->down[VRB_SQUEEZE] && !xr.rightGripCombo &&
			 cls.realtime - d->downTime[VRB_SQUEEZE] >= VR_WHEEL_HOLD_MS && VR_WheelHand( dom, vrWheel.start ) ) {
			Cbuf_AddText( "+weaponwheel\n" );
			vrWheel.open = qtrue;
			vrWheel.point[0] = vrWheel.point[1] = 0.0f;
			vrWheel.paged = qfalse;
			xr.rightGripCombo = qtrue;      // not a grip tap reload
			VR_Haptic( dom, 0.3f, 30 );
		}
		return qfalse;
	}

	if ( !d->down[VRB_SQUEEZE] ) {
		VR_WheelClose( qtrue );
		return qfalse;
	}
	if ( VR_Pressed( dom, VRB_TRIGGER ) ) {
		VR_WheelClose( qtrue );
		return qtrue;
	}
	for ( h = 0; h < 2; h++ ) {
		for ( i = 0; i < ARRAY_LEN( cancel ); i++ ) {
			if ( VR_Pressed( h, cancel[i] ) ) {
				VR_WheelClose( qfalse );
				return qfalse;
			}
		}
	}

	// the stick turns the wheel's pages (cgame vrwheelpage), the hand picks on the page
	if ( !vrWheel.paged && fabs( d->stick[0] ) > 0.7f ) {
		Cbuf_AddText( d->stick[0] > 0 ? "vrwheelpage 1\n" : "vrwheelpage -1\n" );
		vrWheel.paged = qtrue;
	} else if ( fabs( d->stick[0] ) < 0.3f ) {
		vrWheel.paged = qfalse;
	}
	if ( VR_WheelHand( dom, pos ) ) {
		// smoothed: the hand's small shakes don't jitter the pick
		vrWheel.point[0] += ( ( pos[0] - vrWheel.start[0] ) / VR_WHEEL_REACH - vrWheel.point[0] ) * 0.35f;
		vrWheel.point[1] += ( ( pos[1] - vrWheel.start[1] ) / VR_WHEEL_REACH - vrWheel.point[1] ) * 0.35f;
		x = vrWheel.point[0];
		y = vrWheel.point[1];
	} else {
		x = y = 0.0f;
	}
	{
		len = sqrt( x * x + y * y );
		if ( len > 1.0f ) {
			x /= len;
			y /= len;
		}
		if ( cgvm ) {
			VM_Call( cgvm, CG_JOYSTICK_EVENT, 2, (int)( x * 32767.0f ) );
			VM_Call( cgvm, CG_JOYSTICK_EVENT, 3, (int)( -y * 32767.0f ) );     // screen y is down
		}
	}
	return qfalse;
}

// in-game controls (see vr_controls.cfg for the layout)
static void VR_GameControls( void ) {
	int dom = vr_rightHanded->integer ? VR_HAND_RIGHT : VR_HAND_LEFT;
	int off = !dom;
	vrHand_t *d = &xr.hands[dom];
	qboolean modifier = d->down[VRB_SQUEEZE];

	VR_UpdateBindings();

	if ( VR_Pressed( dom, VRB_SQUEEZE ) ) {
		xr.rightGripCombo = qfalse;
	}

	// the weapon wheel: hold the grip, move the hand, let go (or pull the trigger)
	if ( VR_Wheel( dom ) ) {
		xr.attackHeld = qfalse;
		VR_WheelQuietStick( d );
		return;
	}
	VR_WheelQuietStick( d );

	// a tap of the gun hand grip with the gun held two handed: the gun hand lets go and the
	// off hand holds it alone, so the gun hand can work the bolt with its trigger, like a real
	// rifle. A grip press back on the grip (or just coming back to it) takes it again.
	if ( VR_Released( dom, VRB_SQUEEZE ) && !xr.rightGripCombo && !xr.gunInOff &&
		 cls.realtime - d->downTime[VRB_SQUEEZE] < VR_WHEEL_HOLD_MS && com_vr.twoHanded ) {
		xr.gunToOff = qtrue;
		VR_Haptic( dom, 0.3f, 25 );
	}

	// weapon hand
	// firing doesn't go through the command buffer (+attack would only reach the usercmd
	// a frame later): CL_VR_CreateCmd sets the button directly
	if ( VR_Pressed( dom, VRB_TRIGGER ) ) {
		if ( modifier && vrTriggerBound ) {
			if ( VR_ActionPressed( VRA_ALTFIRE ) ) {
				Cbuf_AddText( "weapalt\n" );        // grip + trigger: alternate fire mode
			}
			xr.rightGripCombo = qtrue;
		} else if ( !xr.gunInOff ) {      // (the gun hand's trigger works the bolt then)
			xr.attackHeld = qtrue;
			xr.akimboLastLeft = qfalse;
		}
	} else if ( !d->down[VRB_TRIGGER] ) {
		xr.attackHeld = qfalse;
	}
	if ( !VR_Pressed( dom, VRB_TRIGGER ) && VR_ActionPressed( VRA_ALTFIRE ) ) {
		Cbuf_AddText( "weapalt\n" );                // altfire moved off the trigger
	}

	// magazine release: drops the magazine of a gun reloaded by hand (the game decides),
	// a normal reload for the rest. Dual wielding, each hand's button is its own gun's and
	// the guns are reloaded at the hips (g_vr.c)
	if ( VR_ActionPressed( VRA_MAGDOM ) || ( VR_ActionPressed( VRA_MAGOFF ) && !com_vr.dualWield ) ) {
		com_vr.ejectCount++;
		if ( !com_vr.dualWield ) {
			Cbuf_AddText( "+reload\nwait\n-reload\n" );
		}
	}
	if ( VR_ActionPressed( VRA_MAGOFF ) && com_vr.dualWield ) {
		com_vr.ejectOffCount++;
	}

	// slide release: reload (two guns reload only with both hands down at the waist;
	// the game checks that)
	if ( VR_ActionPressed( VRA_RELOAD ) ) {
		if ( !com_vr.dualWield ) {
			com_vr.ejectCount++;
		}
		Cbuf_AddText( "+reload\nwait\n-reload\n" );
	}

	// crouch while held (stand, when bound, also lets go of it)
	VR_ActionHold( VRA_CROUCH, "movedown" );
	if ( VR_ActionPressed( VRA_STAND ) && VR_CommandHeld( "movedown" ) ) {
		vrActionHeld[VRA_CROUCH] = qfalse;
		VR_ButtonCommand( "movedown", qfalse );
	}
	if ( VR_ActionPressed( VRA_JUMP ) ) {
		VR_ButtonCommand( "movedown", qfalse );
		vrActionHeld[VRA_JUMP] = qtrue;
		VR_ButtonCommand( "moveup", qtrue );
	} else if ( vrActionHeld[VRA_JUMP] && !VR_ActionDown( VRA_JUMP ) ) {
		vrActionHeld[VRA_JUMP] = qfalse;
		VR_ButtonCommand( "moveup", qfalse );
	}

	VR_ActionHold( VRA_USE, "activate" );
	VR_ActionHold( VRA_KICK, "kick" );

	if ( VR_ActionPressed( VRA_WEAPNEXT ) ) {
		Cbuf_AddText( "weapnext\n" );
	}
	if ( VR_ActionPressed( VRA_WEAPPREV ) ) {
		Cbuf_AddText( "weapprev\n" );
	}
	if ( VR_ActionPressed( VRA_NOTEBOOK ) ) {
		Cbuf_AddText( "notebook\n" );
	}
	// HUD on/off: held for most of a second, so a grip and A pressed together in a fight
	// doesn't hide it by accident
	{
		static int hudHeldSince;
		if ( VR_ActionDown( VRA_HUD ) ) {
			if ( !hudHeldSince ) {
				hudHeldSince = Sys_Milliseconds();
			} else if ( hudHeldSince > 0 && Sys_Milliseconds() - hudHeldSince > 800 ) {
				Cvar_SetValue( "cg_draw2D", Cvar_VariableIntegerValue( "cg_draw2D" ) ? 0 : 1 );
				hudHeldSince = -1;  // once per hold
			}
		} else {
			hudHeldSince = 0;
		}
	}
	if ( VR_ActionPressed( VRA_USEITEM ) ) {
		Cbuf_AddText( "+useitem\nwait\n-useitem\n" );
	}
	if ( VR_ActionPressed( VRA_ITEMNEXT ) ) {
		Cbuf_AddText( "itemnext\n" );
	}

	// off hand
	// the notebook, from its pocket at the hip
	if ( VR_Pressed( off, VRB_SQUEEZE ) && vr_hipNotebook->integer && VR_HandAtHip( off ) ) {
		Cbuf_AddText( "notebook\n" );
	}

	// a double press of the off hand grip: a second pistol / SMG, or back to one
	if ( VR_Pressed( off, VRB_SQUEEZE ) ) {
		static int lastPress;
		if ( lastPress && cls.realtime - lastPress < VR_DOUBLE_PRESS_MS ) {
			Cbuf_AddText( "dualwield\n" );
			VR_Haptic( off, 0.6f, 50 );
			lastPress = 0;
		} else {
			lastPress = cls.realtime;
		}
	}

	if ( com_vr.dualWield ) {
		// a gun in this hand too: its trigger fires it
		if ( VR_Pressed( off, VRB_TRIGGER ) ) {
			xr.attackOffHeld = qtrue;
			xr.akimboLastLeft = qtrue;
		} else if ( !xr.hands[off].down[VRB_TRIGGER] ) {
			xr.attackOffHeld = qfalse;
		}
		if ( VR_Released( off, VRB_TRIGGER ) ) {
			VR_ButtonCommand( "sprint", qfalse );   // in case it was sprinting before the switch
		}
		VR_Hold( "sprint", off, VRB_SQUEEZE );      // the grip sprints instead, as in RTCWQuest
	} else {
		xr.attackOffHeld = qfalse;
		VR_Hold( "sprint", off, VRB_TRIGGER );      // trigger: sprint
		if ( VR_Released( off, VRB_SQUEEZE ) && !xr.hands[off].down[VRB_TRIGGER] ) {
			VR_ButtonCommand( "sprint", qfalse );   // in case it was sprinting with two guns
		}
	}
}

// snap / smooth turning on the weapon hand stick
static void VR_Turning( float frameSeconds ) {
	int dom = vr_rightHanded->integer ? VR_HAND_RIGHT : VR_HAND_LEFT;
	float x = xr.hands[dom].stick[0];

	if ( vr_snapTurn->value > 0.0f ) {
		if ( VR_Pressed( dom, VRB_STICK_RIGHT ) ) {
			xr.turnYaw -= vr_snapTurn->value;
		} else if ( VR_Pressed( dom, VRB_STICK_LEFT ) ) {
			xr.turnYaw += vr_snapTurn->value;
		}
	} else if ( fabs( x ) > 0.0f ) {
		xr.turnYaw -= x * vr_turnSpeed->value * frameSeconds;
	}
	xr.turnYaw = AngleNormalize360( xr.turnYaw );
}

/*
=================
VR_BinocularGesture

The binocular hand held up in front of the eyes: look through the binoculars taken from
the weapon wheel. A little wider to leave than to enter, so it doesn't flicker.
=================
*/
static qboolean VR_BinocularGesture( int h ) {
	static qboolean held;
	XrQuaternionf inv;
	float rel[3], local[3], slack;

	if ( !com_vr.binocsOut || !xr.hands[h].gripValid ) {
		held = qfalse;
		return qfalse;
	}
	rel[0] = xr.hands[h].grip.position.x - xr.head.position.x;
	rel[1] = xr.hands[h].grip.position.y - xr.head.position.y;
	rel[2] = xr.hands[h].grip.position.z - xr.head.position.z;
	inv = xr.head.orientation;
	inv.x = -inv.x;
	inv.y = -inv.y;
	inv.z = -inv.z;
	VR_QuatRotate( &inv, rel, local );      // head space: x right, y up, -z forward

	slack = held ? 0.04f : 0.0f;
	held = -local[2] > 0.02f - slack && -local[2] < 0.20f + slack &&
		   fabs( local[1] ) < 0.10f + slack && fabs( local[0] ) < 0.12f + slack;
	return held;
}

/*
=================
CL_VR_CreateCmd

Called from CL_CreateCmd: aim, locomotion and room-scale for this usercmd.
=================
*/
void CL_VR_CreateCmd( usercmd_t *cmd ) {
	int dom, off;
	float yaw, fwd, side, a, c, s;
	float frameSeconds = cls.frametime * 0.001f;

	if ( !com_vr.active || !xr.headValid ) {
		return;
	}

	dom = vr_rightHanded->integer ? VR_HAND_RIGHT : VR_HAND_LEFT;
	off = !dom;

	// aim: the server fires along the usercmd angles, so send the gun's angles
	cl.viewangles[PITCH] = com_vr.weaponAngles[PITCH];
	cl.viewangles[YAW] = com_vr.weaponAngles[YAW];
	cl.viewangles[ROLL] = 0;

	// the trigger, sampled this frame. The knife slashes by swinging it, so its trigger
	// throws one instead (the flat game's alt fire: hold, let go to throw)
	if ( xr.attackHeld && !Key_GetCatcher() && !com_vr.binocsOut ) {
		if ( cl.snap.ps.weapon == WP_KNIFE ) {
			cmd->wbuttons |= WBUTTON_ATTACK2;
		} else {
			cmd->buttons |= BUTTON_ATTACK;
		}
	}
	// binoculars from the weapon wheel are in the gun hand: that one goes up to the eyes (an
	// empty off hand at the eyes does nothing)
	if ( !Key_GetCatcher() && VR_BinocularGesture( dom ) ) {
		cmd->wbuttons |= WBUTTON_ZOOM;
	}

	// dual pistols: the off hand's trigger fires the off hand's gun, aimed where it points
	com_vr.akimboLeft = 0;
	com_vr.akimboBoth = com_vr.dualWield && !com_vr.binocsOut && xr.attackOffHeld && xr.attackHeld && !Key_GetCatcher();
	if ( com_vr.akimboBoth ) {
		xr.akimboLastLeft = !xr.akimboLastLeft;     // both triggers: the guns take turns
	}
	if ( com_vr.dualWield && !com_vr.binocsOut && xr.attackOffHeld && ( !xr.attackHeld || xr.akimboLastLeft ) &&
		 com_vr.handValid[off] && !Key_GetCatcher() ) {
		cmd->buttons |= BUTTON_ATTACK;
		com_vr.akimboLeft = 1;
		cmd->wbuttons |= WBUTTON_VR_LEFTGUN;  // the game reads it per command, not this frame's flag
		cl.viewangles[PITCH] = AngleNormalize180( com_vr.handAngles[off][PITCH] + vr_weaponPitch->value );
		cl.viewangles[YAW] = com_vr.handAngles[off][YAW];
	}

	if ( Key_GetCatcher() ) {
		xr.pendingMove[0] = xr.pendingMove[1] = 0;
		return;
	}

	VR_Turning( frameSeconds );

	// physical crouch: ducking down crouches
	if ( !vr_seated->integer && vr_crouchHeight->value > 0 && xr.headHeight > 0.2f &&
		 xr.headHeight < vr_crouchHeight->value && cmd->upmove <= 0 ) {
		cmd->upmove = -127;
	}

	// teleport: push the off stick forward to aim (cgame draws the arc), let go to go there
	if ( vr_teleport->integer ) {
		float stick = xr.hands[off].stick[1];

		if ( stick > 0.6f ) {
			com_vr.teleportAiming = 1;
		} else if ( com_vr.teleportAiming && stick < 0.3f ) {
			com_vr.teleportAiming = 0;
			if ( com_vr.teleportValid ) {
				// world -> play space -> the frame of this command's yaw, like room scale
				float d[2], mx, my;
				a = DEG2RAD( -com_vr.yawOffset );
				c = cos( a );
				s = sin( a );
				d[0] = com_vr.teleportDelta[0] * c - com_vr.teleportDelta[1] * s;
				d[1] = com_vr.teleportDelta[0] * s + com_vr.teleportDelta[1] * c;
				a = DEG2RAD( cl.viewangles[YAW] );
				c = cos( a );
				s = sin( a );
				mx = d[0] * c + d[1] * s;
				my = -d[0] * s + d[1] * c;
				xr.teleportMove[0] = (short)( mx * 8.0f );
				xr.teleportMove[1] = (short)( my * 8.0f );
				xr.teleportPending = qtrue;
			}
		}
	} else {
		com_vr.teleportAiming = 0;
	}

	// thumbstick locomotion relative to the head (or off hand), rotated into the
	// frame of the usercmd yaw (not when the stick aims teleports)
	yaw = vr_walkDirection->integer && com_vr.handValid[off] ? com_vr.handAngles[off][YAW] : com_vr.hmdAngles[YAW];
	fwd = vr_teleport->integer ? 0 : xr.hands[off].stick[1];
	side = vr_teleport->integer ? 0 : xr.hands[off].stick[0];
	if ( fwd || side ) {
		a = DEG2RAD( yaw - cl.viewangles[YAW] );
		c = cos( a );
		s = sin( a );
		// desired = fwd * F(yaw) + side * R(yaw); expressed against F/R of the cmd yaw
		cmd->forwardmove = ClampChar( cmd->forwardmove + (int)( 127.0f * ( fwd * c + side * s ) ) );
		cmd->rightmove = ClampChar( cmd->rightmove + (int)( 127.0f * ( side * c - fwd * s ) ) );
	}

	// room-scale: the head leans out over the body up to vr_lean (crouching low, going
	// prone, reaching over a ledge: no shoving the body into what's in front and the view
	// pushed back with it, cgame stops the view at walls), then the body follows it, in
	// the usercmd yaw frame
	if ( vr_roomScale->integer ) {
		float reach = vr_lean->value * vr_worldScale->value, len;

		xr.lean[0] += xr.pendingMove[0];
		xr.lean[1] += xr.pendingMove[1];
		xr.pendingMove[0] = xr.pendingMove[1] = 0;
		len = sqrt( xr.lean[0] * xr.lean[0] + xr.lean[1] * xr.lean[1] );
		if ( len > reach && len > 0 ) {
			float k = ( len - reach ) / len;
			xr.pendingMove[0] = xr.lean[0] * k;
			xr.pendingMove[1] = xr.lean[1] * k;
			xr.lean[0] -= xr.pendingMove[0];
			xr.lean[1] -= xr.pendingMove[1];
		}
	} else {
		xr.lean[0] = xr.lean[1] = 0;
	}
	com_vr.lean[0] = xr.lean[0];
	com_vr.lean[1] = xr.lean[1];
	if ( vr_roomScale->integer && ( xr.pendingMove[0] || xr.pendingMove[1] ) ) {
		float limit = 16.0f;        // per command, anything bigger is a tracking glitch
		float mx, my;

		a = DEG2RAD( cl.viewangles[YAW] );
		c = cos( a );
		s = sin( a );
		mx = xr.pendingMove[0] * c + xr.pendingMove[1] * s;     // forward
		my = -xr.pendingMove[0] * s + xr.pendingMove[1] * c;    // left
		if ( fabs( mx ) < limit && fabs( my ) < limit ) {
			cmd->vrMove[0] = (short)( mx * 8.0f );
			cmd->vrMove[1] = (short)( my * 8.0f );
		}
	}
	xr.pendingMove[0] = xr.pendingMove[1] = 0;

	// a teleport goes in as one big step (PM_VRRoomScaleMove tells it apart by its size)
	if ( xr.teleportPending ) {
		cmd->vrMove[0] = xr.teleportMove[0];
		cmd->vrMove[1] = xr.teleportMove[1];
		xr.teleportPending = qfalse;
	}
}

/*
=================
CL_VR_PoseCmd

RealRTCW-VR: the head, hands and buttons (VRC_*), sent with every client packet, so a
server on another machine (single player co-op) runs this player's hands like the host's.
All zero without a headset.
=================
*/
static short VR_CmdUnits( float v ) {
	v *= 8.0f;
	return (short)( v > 32767 ? 32767 : v < -32767 ? -32767 : v );
}

void CL_VR_PoseCmd( short *c ) {
	vrShared_t *vr = &com_vr;
	int flags, h, i;

	Com_Memset( c, 0, VRC_NUM * sizeof( *c ) );
	if ( !vr->active || !xr.headValid ) {
		return;
	}

	flags = VRCF_ACTIVE;
	if ( vr->rightHanded ) {
		flags |= VRCF_RIGHTHANDED;
	}
	if ( vr->handValid[VR_HAND_LEFT] ) {
		flags |= VRCF_HAND_LEFT;
	}
	if ( vr->handValid[VR_HAND_RIGHT] ) {
		flags |= VRCF_HAND_RIGHT;
	}
	if ( vr->gripDown[VR_HAND_LEFT] ) {
		flags |= VRCF_GRIP_LEFT;
	}
	if ( vr->gripDown[VR_HAND_RIGHT] ) {
		flags |= VRCF_GRIP_RIGHT;
	}
	if ( vr->triggerDown[VR_HAND_LEFT] ) {
		flags |= VRCF_TRIG_LEFT;
	}
	if ( vr->triggerDown[VR_HAND_RIGHT] ) {
		flags |= VRCF_TRIG_RIGHT;
	}
	if ( vr->muzzleValid ) {
		flags |= VRCF_MUZZLE;
	}
	if ( vr->gunInOffHand ) {
		flags |= VRCF_GUN_IN_OFF;
	}
	if ( vr->ironSights ) {
		flags |= VRCF_IRONSIGHTS;
	}
	if ( vr->dualWield ) {
		flags |= VRCF_DUAL;
	}
	if ( vr->akimboLeft ) {
		flags |= VRCF_AKIMBO_LEFT;
	}
	if ( vr->akimboBoth ) {
		flags |= VRCF_AKIMBO_BOTH;
	}
	if ( Cvar_VariableIntegerValue( "vr_manualReload" ) ) {
		flags |= VRCF_MANUAL;
	}
	c[VRC_FLAGS] = (short)flags;
	c[VRC_EJECT] = (short)( vr->ejectCount & 0x7fff );
	c[VRC_EJECTOFF] = (short)( vr->ejectOffCount & 0x7fff );
	c[VRC_EYE] = VR_CmdUnits( vr->eyeHeight );
	c[VRC_SCALE] = (short)( vr->weaponScale * 256.0f );
	c[VRC_HEAD + 0] = ANGLE2SHORT( vr->hmdAngles[PITCH] );
	c[VRC_HEAD + 1] = ANGLE2SHORT( vr->hmdAngles[YAW] );
	for ( i = 0; i < 3; i++ ) {
		c[VRC_AIM + i] = ANGLE2SHORT( vr->weaponAngles[i] );
		for ( h = 0; h < 2; h++ ) {
			c[VRC_HAND + h * 3 + i] = VR_CmdUnits( vr->handOrigin[h][i] - vr->hmdOrigin[i] );
		}
		c[VRC_GUN + i] = VR_CmdUnits( vr->gunOrigin[i] - vr->hmdOrigin[i] );
		c[VRC_MUZZLE + i] = VR_CmdUnits( vr->muzzleOffset[i] );
	}
	c[VRC_LEAN + 0] = VR_CmdUnits( vr->leanUsed[0] );
	c[VRC_LEAN + 1] = VR_CmdUnits( vr->leanUsed[1] );
}

/*
==============================================================================

Menus: world locked panel and laser pointer

==============================================================================
*/

static void VR_PlaceMenu( void ) {
	static const float xrFwd[3] = { 0, 0, -1 };
	float f[3], len, theta, dist = vr_menuDistance->value;

	VR_QuatRotate( &xr.head.orientation, xrFwd, f );
	f[1] = 0;
	len = sqrt( f[0] * f[0] + f[2] * f[2] );
	if ( len < 0.001f ) {
		f[0] = 0;
		f[2] = -1;
	} else {
		f[0] /= len;
		f[2] /= len;
	}

	xr.menuPose.position.x = xr.head.position.x + f[0] * dist;
	xr.menuPose.position.y = xr.head.position.y;
	xr.menuPose.position.z = xr.head.position.z + f[2] * dist;
	// the quad faces +z: turn it so +z points back at the player
	theta = atan2( -f[0], -f[2] );
	xr.menuPose.orientation.x = 0;
	xr.menuPose.orientation.y = sin( theta * 0.5f );
	xr.menuPose.orientation.z = 0;
	xr.menuPose.orientation.w = cos( theta * 0.5f );
	xr.menuPlaced = qtrue;
}

// intersect a hand's aim ray with the menu panel, gives panel u,v in 0..1
static qboolean VR_PointerHit( int hand, float *u, float *v, XrVector3f *hitPos ) {
	static const float zAxis[3] = { 0, 0, 1 }, xAxis[3] = { 1, 0, 0 }, yAxis[3] = { 0, 1, 0 }, fwd[3] = { 0, 0, -1 };
	const XrPosef *aim = &xr.hands[hand].aim;
	float n[3], px[3], py[3], d[3], rel[3];
	float denom, t, w, h, lx, ly;

	if ( !xr.hands[hand].aimValid ) {
		return qfalse;
	}

	VR_QuatRotate( &xr.menuPose.orientation, zAxis, n );
	VR_QuatRotate( &xr.menuPose.orientation, xAxis, px );
	VR_QuatRotate( &xr.menuPose.orientation, yAxis, py );
	VR_QuatRotate( &aim->orientation, fwd, d );

	denom = d[0] * n[0] + d[1] * n[1] + d[2] * n[2];
	if ( denom > -0.0001f ) {
		return qfalse;      // pointing away from the panel
	}
	rel[0] = xr.menuPose.position.x - aim->position.x;
	rel[1] = xr.menuPose.position.y - aim->position.y;
	rel[2] = xr.menuPose.position.z - aim->position.z;
	t = ( rel[0] * n[0] + rel[1] * n[1] + rel[2] * n[2] ) / denom;
	if ( t < 0 ) {
		return qfalse;
	}

	hitPos->x = aim->position.x + d[0] * t;
	hitPos->y = aim->position.y + d[1] * t;
	hitPos->z = aim->position.z + d[2] * t;

	rel[0] = hitPos->x - xr.menuPose.position.x;
	rel[1] = hitPos->y - xr.menuPose.position.y;
	rel[2] = hitPos->z - xr.menuPose.position.z;
	lx = rel[0] * px[0] + rel[1] * px[1] + rel[2] * px[2];
	ly = rel[0] * py[0] + rel[1] * py[1] + rel[2] * py[2];

	w = vr_menuWidth->value;
	h = w * VR_MENU_ASPECT;
	*u = lx / w + 0.5f;
	*v = 0.5f - ly / h;
	return *u >= 0.0f && *u <= 1.0f && *v >= 0.0f && *v <= 1.0f;
}

// keep our idea of the UI cursor in step with real mouse input
void CL_VR_MouseMoved( int dx, int dy ) {
	xr.uiCursorX = Com_Clamp( VR_MENU_X, VR_MENU_X + VR_MENU_W, xr.uiCursorX + dx );
	xr.uiCursorY = Com_Clamp( 0, SCREEN_HEIGHT, xr.uiCursorY + dy );
}

static void VR_MenuControls( void ) {
	int h, dom = vr_rightHanded->integer ? VR_HAND_RIGHT : VR_HAND_LEFT;
	XrVector3f hit;
	float u = 0, v = 0;

	// the hand whose trigger was pulled last is the pointer
	for ( h = 0; h < 2; h++ ) {
		if ( VR_Pressed( h, VRB_TRIGGER ) ) {
			xr.pointerHand = h;
		}
	}
	if ( !xr.hands[xr.pointerHand].aimValid ) {
		xr.pointerHand = dom;
	}

	xr.pointerHit = VR_PointerHit( xr.pointerHand, &u, &v, &hit );

	// laser geometry in play space, drawn by the menu environment or by cgame
	com_vr.pointerVisible = xr.hands[xr.pointerHand].aimValid;
	if ( com_vr.pointerVisible ) {
		vec3_t ang, f;
		VR_PoseToPlay( &xr.hands[xr.pointerHand].aim, com_vr.pointerStart, ang );
		if ( xr.pointerHit ) {
			XrPosef hp;
			hp.orientation = xr.hands[xr.pointerHand].aim.orientation;
			hp.position = hit;
			VR_PoseToPlay( &hp, com_vr.pointerEnd, ang );
		} else {
			AngleVectors( ang, f, NULL, NULL );
			VectorMA( com_vr.pointerStart, 4.0f * vr_worldScale->value, f, com_vr.pointerEnd );
		}
	}

	if ( xr.pointerHit ) {
		// the menu panel is widescreen: 640 x 480 coordinates from -107 to 747 across
		int x = (int)( VR_MENU_X + u * VR_MENU_W ), y = (int)( v * SCREEN_HEIGHT );
		int dx = x - (int)xr.uiCursorX, dy = y - (int)xr.uiCursorY;

		xr.pointerU = u;
		xr.pointerV = v;
		if ( ( dx || dy || !xr.cursorSynced ) && uivm && ( Key_GetCatcher() & KEYCATCH_UI ) ) {
			VM_Call( uivm, UI_MOUSE_EVENT, UI_MOUSE_ABSOLUTE + x, UI_MOUSE_ABSOLUTE + y );    // where it points, exactly
			xr.uiCursorX = x;
			xr.uiCursorY = y;
			xr.cursorSynced = qtrue;
		}
	}

	// trigger clicks, B/Y backs out
	for ( h = 0; h < 2; h++ ) {
		if ( h == xr.pointerHand && VR_Pressed( h, VRB_TRIGGER ) ) {
			CL_KeyEvent( K_MOUSE1, qtrue, Sys_Milliseconds() );
		} else if ( h == xr.pointerHand && VR_Released( h, VRB_TRIGGER ) ) {
			CL_KeyEvent( K_MOUSE1, qfalse, Sys_Milliseconds() );
		}
		if ( VR_Pressed( h, VRB_UPPER ) ) {
			CL_KeyEvent( K_ESCAPE, qtrue, Sys_Milliseconds() );
			CL_KeyEvent( K_ESCAPE, qfalse, Sys_Milliseconds() );
		}
	}

	// thumbstick scrolls lists
	if ( cls.realtime - xr.lastMenuScrollTime > 150 ) {
		if ( xr.hands[xr.pointerHand].stick[1] > 0.6f ) {
			CL_KeyEvent( K_MWHEELUP, qtrue, Sys_Milliseconds() );
			CL_KeyEvent( K_MWHEELUP, qfalse, Sys_Milliseconds() );
			xr.lastMenuScrollTime = cls.realtime;
		} else if ( xr.hands[xr.pointerHand].stick[1] < -0.6f ) {
			CL_KeyEvent( K_MWHEELDOWN, qtrue, Sys_Milliseconds() );
			CL_KeyEvent( K_MWHEELDOWN, qfalse, Sys_Milliseconds() );
			xr.lastMenuScrollTime = cls.realtime;
		}
	}
}

/*
=================
CL_VR_ProcessInput

Turns this frame's controller state into game commands or menu input.
=================
*/
void CL_VR_ProcessInput( void ) {
	int off;
	qboolean menu;

	if ( !com_vr.active || !xr.headValid ) {
		return;
	}

	off = vr_rightHanded->integer ? VR_HAND_LEFT : VR_HAND_RIGHT;

	// cutscenes and videos: any face button or trigger skips them (the engine treats
	// Escape as "skip" while they play)
	if ( ( cl.cameraMode || SCR_LevelCinematicActive() || clc.state == CA_CINEMATIC ) &&
		 !( Key_GetCatcher() & ( KEYCATCH_UI | KEYCATCH_CONSOLE ) ) ) {
		int h;
		qboolean skip = qfalse;

		for ( h = 0; h < 2; h++ ) {
			skip |= VR_Pressed( h, VRB_TRIGGER ) || VR_Pressed( h, VRB_LOWER ) ||
					VR_Pressed( h, VRB_UPPER ) || VR_Pressed( h, VRB_MENU );
		}
		if ( skip ) {
			CL_KeyEvent( K_ESCAPE, qtrue, Sys_Milliseconds() );
			CL_KeyEvent( K_ESCAPE, qfalse, Sys_Milliseconds() );
		}
		VR_ReleaseAllCommands();
		return;
	}

	// left menu button toggles the game menu, whatever is going on
	if ( VR_Pressed( VR_HAND_LEFT, VRB_MENU ) ) {
		CL_KeyEvent( K_ESCAPE, qtrue, Sys_Milliseconds() );
		CL_KeyEvent( K_ESCAPE, qfalse, Sys_Milliseconds() );
	}

	menu = ( Key_GetCatcher() & ( KEYCATCH_UI | KEYCATCH_CONSOLE ) ) || clc.state != CA_ACTIVE;

	// grip buttons for the game's hand interactions (reloading, grabbing)
	com_vr.gripDown[VR_HAND_LEFT] = !menu && xr.hands[VR_HAND_LEFT].down[VRB_SQUEEZE];
	com_vr.gripDown[VR_HAND_RIGHT] = !menu && xr.hands[VR_HAND_RIGHT].down[VRB_SQUEEZE];
	com_vr.triggerDown[VR_HAND_LEFT] = !menu && xr.hands[VR_HAND_LEFT].down[VRB_TRIGGER];
	com_vr.triggerDown[VR_HAND_RIGHT] = !menu && xr.hands[VR_HAND_RIGHT].down[VRB_TRIGGER];
	if ( menu != xr.menuMode ) {
		xr.menuMode = menu;
		VR_ReleaseAllCommands();
		if ( menu ) {
			xr.menuPlaced = qfalse;
		}
	}
	com_vr.menuPointer = menu;
	if ( !menu ) {
		com_vr.pointerVisible = qfalse;
	}

	if ( menu ) {
		if ( !xr.menuPlaced ) {
			VR_PlaceMenu();
		}
		VR_MenuControls();
	} else if ( !Key_GetCatcher() ) {
		VR_GameControls();
	}

	(void)off;

	// haptic requests from the game modules
	if ( com_vr.hapticAmplitude[0] > 0 ) {
		VR_Haptic( VR_HAND_LEFT, com_vr.hapticAmplitude[0], com_vr.hapticDuration[0] );
		com_vr.hapticAmplitude[0] = 0;
	}
	if ( com_vr.hapticAmplitude[1] > 0 ) {
		VR_Haptic( VR_HAND_RIGHT, com_vr.hapticAmplitude[1], com_vr.hapticDuration[1] );
		com_vr.hapticAmplitude[1] = 0;
	}
}

/*
==============================================================================

Rendering

==============================================================================
*/

// eye offset from the head centre, game units on Quake axes
static void VR_EyeOffset( int eye, vec3_t out ) {
	vec3_t raw;
	XrVector3f p = xr.headViews[eye].pose.position;

	VR_XrPosToQuake( &p, raw );
	VectorCopy( raw, out );
}

static void VR_EyeTangents( int eye, float t[4] ) {
	const XrFovf *f = &xr.views[eye].fov;
	t[0] = tan( f->angleLeft );
	t[1] = tan( f->angleRight );
	t[2] = tan( f->angleUp );
	t[3] = tan( f->angleDown );
}

// a thin camera facing quad between two points
static void VR_AddBeam( const vec3_t start, const vec3_t end, const vec3_t viewOrg, float width, const byte rgba[4] ) {
	polyVert_t verts[4];
	vec3_t dir, toView, side;
	int i;

	VectorSubtract( end, start, dir );
	VectorSubtract( viewOrg, start, toView );
	CrossProduct( dir, toView, side );
	if ( VectorNormalize( side ) < 0.0001f ) {
		return;
	}
	VectorScale( side, width * 0.5f, side );

	VectorAdd( start, side, verts[0].xyz );
	VectorSubtract( start, side, verts[1].xyz );
	VectorSubtract( end, side, verts[2].xyz );
	VectorAdd( end, side, verts[3].xyz );
	for ( i = 0; i < 4; i++ ) {
		verts[i].st[0] = ( i == 1 || i == 2 ) ? 1 : 0;
		verts[i].st[1] = ( i >= 2 ) ? 1 : 0;
		verts[i].modulate[0] = rgba[0];
		verts[i].modulate[1] = rgba[1];
		verts[i].modulate[2] = rgba[2];
		verts[i].modulate[3] = rgba[3];
	}
	re.AddPolyToScene( cls.whiteShader, 4, verts );
}

// what the eyes see when there is no game world: an empty room with the laser pointer
static void VR_DrawMenuEnvironment( void ) {
	refdef_t rd;
	static const byte laserColor[4] = { 255, 60, 40, 255 };

	re.BeginFrame( STEREO_CENTER );
	re.ClearScene();

	Com_Memset( &rd, 0, sizeof( rd ) );
	rd.x = rd.y = 0;
	rd.width = cls.glconfig.vidWidth;
	rd.height = cls.glconfig.vidHeight;
	rd.fov_x = rd.fov_y = 90;
	rd.time = cls.realtime;
	rd.rdflags = RDF_NOWORLDMODEL | RDF_VRVIEW;
	VectorCopy( com_vr.hmdOrigin, rd.vieworg );
	AnglesToAxis( com_vr.hmdAngles, rd.viewaxis );

	if ( com_vr.pointerVisible ) {
		VR_AddBeam( com_vr.pointerStart, com_vr.pointerEnd, rd.vieworg, 0.006f * vr_worldScale->value, laserColor );
	}

	re.RenderScene( &rd );
}

static XrCompositionLayerProjectionView projViews[2];
static XrCompositionLayerProjection projLayer;
static XrCompositionLayerQuad quadLayer;

static void VR_SubmitFrame( qboolean eyes, qboolean ui, qboolean uiInWorld ) {
	XrFrameEndInfo fei = { XR_TYPE_FRAME_END_INFO };
	const XrCompositionLayerBaseHeader *layers[2];
	int n = 0, eye;

	if ( eyes ) {
		Com_Memset( &projLayer, 0, sizeof( projLayer ) );
		projLayer.type = XR_TYPE_COMPOSITION_LAYER_PROJECTION;
		projLayer.space = xr.playSpace;
		projLayer.viewCount = 2;
		projLayer.views = projViews;
		for ( eye = 0; eye < 2; eye++ ) {
			Com_Memset( &projViews[eye], 0, sizeof( projViews[eye] ) );
			projViews[eye].type = XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW;
			projViews[eye].pose = xr.views[eye].pose;
			projViews[eye].fov = xr.views[eye].fov;
			projViews[eye].subImage.swapchain = xr.eyes[eye].handle;
			projViews[eye].subImage.imageRect.extent.width = xr.eyes[eye].width;
			projViews[eye].subImage.imageRect.extent.height = xr.eyes[eye].height;
		}
		if ( vr_debugView && vr_debugView->integer == 1 ) {
			projViews[1] = projViews[0];                        // one image for both eyes, flat
		} else if ( vr_debugView && vr_debugView->integer == 2 ) {
			projViews[0].subImage.swapchain = xr.eyes[1].handle; // each eye shown the other's image
			projViews[1].subImage.swapchain = xr.eyes[0].handle;
		}
		layers[n++] = (XrCompositionLayerBaseHeader *)&projLayer;
	}

	if ( ui ) {
		float w = uiInWorld ? vr_menuWidth->value : vr_hudWidth->value;

		Com_Memset( &quadLayer, 0, sizeof( quadLayer ) );
		quadLayer.type = XR_TYPE_COMPOSITION_LAYER_QUAD;
		quadLayer.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
		quadLayer.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
		quadLayer.subImage.swapchain = xr.ui.handle;
		quadLayer.subImage.imageRect.extent.width = xr.ui.width;
		quadLayer.subImage.imageRect.extent.height = xr.ui.height;
		quadLayer.size.width = w;
		// the HUD is a 4:3 virtual screen; the menus are laid out widescreen (VR_MENU_W)
		quadLayer.size.height = w * ( uiInWorld ? VR_MENU_ASPECT : 0.75f );
		if ( uiInWorld ) {
			quadLayer.space = xr.playSpace;
			quadLayer.pose = xr.menuPose;
		} else {
			quadLayer.space = xr.viewSpace;
			quadLayer.pose.orientation.w = 1.0f;
			quadLayer.pose.position.y = vr_hudHeight->value;
			quadLayer.pose.position.z = -vr_hudDistance->value;
		}
		layers[n++] = (XrCompositionLayerBaseHeader *)&quadLayer;
	}

	fei.displayTime = xr.frameState.predictedDisplayTime;
	fei.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
	fei.layerCount = n;
	fei.layers = layers;
	VR_OK( qxrEndFrame( xr.session, &fei ) );
	xr.frameBegun = qfalse;
}

/*
=================
CL_VR_RenderFrame

Draws both eyes and the 2D layer for this frame and hands them to the compositor.
Returns qfalse when the monitor path should draw instead.
=================
*/
qboolean CL_VR_RenderFrame( void ) {
	static qboolean hudShown;
	static const float menuClear[4] = { 0.02f, 0.02f, 0.025f, 1.0f };
	static const float uiClear[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
	qboolean uiFullscreen, worldVisible, uiInWorld;
	vec3_t eyeOffset;
	float tangents[4];
	GLuint fbo;
	int eye, mirror;

	if ( xr.sim ) {
		// the right eye's 3D view, then the HUD layer over it, flat in the window
		qboolean full = uivm && VM_Call( uivm, UI_IS_FULLSCREEN );
		xr.frameBegun = qfalse;
		if ( clc.state != CA_ACTIVE || !cls.cgameStarted || full || cl.cameraMode ) {
			return qfalse;
		}
		re.VR_SetEye( -1, NULL, NULL );
		VectorClear( com_vr.eyeOffset );
		VectorClear( com_vr.otherEyeOffset );
		com_vr.eye = 1;
		com_vr.pass = VR_PASS_EYE;
		SCR_DrawScreenField( STEREO_CENTER );
		com_vr.pass = VR_PASS_2D;
		SCR_DrawScreenField( STEREO_CENTER );
		com_vr.pass = VR_PASS_FLAT;
		re.EndFrame( NULL, NULL );
		return qtrue;
	}
	if ( xr.session == XR_NULL_HANDLE ) {
		return qfalse;
	}

	CL_VR_BeginFrame();
	if ( !xr.sessionRunning || !xr.frameBegun ) {
		return qfalse;
	}

	if ( !xr.frameState.shouldRender || !xr.headValid ) {
		VR_SubmitFrame( qfalse, qfalse, qfalse );
		return qtrue;
	}

	uiFullscreen = uivm && VM_Call( uivm, UI_IS_FULLSCREEN );
	worldVisible = clc.state == CA_ACTIVE && cls.cgameStarted && !uiFullscreen;
	// the HUD comes back each time the game is started (a hidden HUD saved from last time
	// looks like a missing one)
	if ( !hudShown ) {
		Cvar_Set( "cg_draw2D", "1" );
		hudShown = qtrue;
	}

	// cutscenes play flat on the 2D layer, a screen hanging in front of the player, so the
	// scripted camera doesn't swing the world around the head
	{
		static qboolean wasFlat;
		com_vr.flatCutscene = worldVisible && cl.cameraMode && vr_flatCutscenes->integer;
		if ( com_vr.flatCutscene && !wasFlat ) {
			xr.menuPlaced = qfalse;
		}
		wasFlat = com_vr.flatCutscene;
		if ( com_vr.flatCutscene ) {
			worldVisible = qfalse;
		}
	}
	uiInWorld = xr.menuMode || !worldVisible;
	if ( !vr_menuWide ) {
		vr_menuWide = Cvar_Get( "vr_menuWide", "0", CVAR_ROM );
	}
	if ( vr_menuWide->integer != uiInWorld ) {
		Cvar_Set( "vr_menuWide", uiInWorld ? "1" : "0" );     // the menus draw for the panel's shape (ui_shared.c)
	}
	if ( uiInWorld && !xr.menuPlaced ) {
		VR_PlaceMenu();
	}

	// 1 = left eye in game, the UI panel in menus; 2 = always the UI layer
	mirror = vr_mirror->integer;
#ifdef VR_GLES
	mirror = 0;     // no monitor on the headset
#endif

	for ( eye = 0; eye < 2; eye++ ) {
		fbo = VR_AcquireSwapchain( &xr.eyes[eye] );
		if ( !fbo ) {
			continue;
		}

		VR_EyeTangents( eye, tangents );
		VR_EyeOffset( eye, eyeOffset );
		re.VR_SetEye( eye, tangents, eyeOffset );
		VectorCopy( eyeOffset, com_vr.eyeOffset );
		VR_EyeOffset( eye ^ 1, com_vr.otherEyeOffset );    // (the shared scene draws its eyepiece too)
		com_vr.pass = VR_PASS_EYE;
		com_vr.eye = eye;

		re.VR_BeginPass( fbo, worldVisible ? NULL : menuClear );
		if ( worldVisible ) {
			SCR_DrawScreenField( STEREO_CENTER );
		} else {
			VR_DrawMenuEnvironment();
		}
		re.EndFrame( NULL, NULL );

		if ( eye == 1 && mirror == 1 && !uiInWorld ) {     // the right eye
			re.VR_PresentMirror( fbo, xr.eyes[eye].width, xr.eyes[eye].height );
		}
		VR_ReleaseSwapchain( &xr.eyes[eye] );
	}

	// HUD, menus, cinematics and the console
	re.VR_SetEye( -1, NULL, NULL );
	com_vr.pass = VR_PASS_2D;
	fbo = VR_AcquireSwapchain( &xr.ui );
	if ( fbo ) {
		re.VR_BeginPass( fbo, uiInWorld ? menuClear : uiClear );
		SCR_DrawScreenField( STEREO_CENTER );
		re.EndFrame( NULL, NULL );
		if ( mirror == 2 || ( mirror == 1 && uiInWorld ) ) {
			re.VR_PresentMirror( fbo, xr.ui.width, xr.ui.height );
		}
		VR_ReleaseSwapchain( &xr.ui );
	}

	re.VR_EndPasses();
	com_vr.pass = VR_PASS_FLAT;

	VR_SubmitFrame( qtrue, fbo != 0, uiInWorld );
	if ( mirror ) {
		re.VR_PresentMirror( 0, 0, 0 );     // the window, once the headset has its frame
	}
	return qtrue;
}

/*
=================
CL_VR_EndFrame

Closes a frame that was begun but never rendered (minimised, early returns...), the
runtime requires every xrBeginFrame to be matched.
=================
*/
void CL_VR_EndFrame( void ) {
	if ( xr.sim ) {
		xr.frameBegun = qfalse;
		return;
	}
	if ( xr.session != XR_NULL_HANDLE && xr.frameBegun ) {
		VR_SubmitFrame( qfalse, qfalse, qfalse );
	}
}

void CL_VR_Recenter_f( void ) {
	xr.turnYaw = 0;
	xr.menuPlaced = qfalse;
}

/*
=================
CL_VR_Key_f

vr_key <key>: press and release a key, for scripted testing (e.g. getting past the
mission briefing from a config file).
=================
*/
void CL_VR_Key_f( void ) {
	int key;

	if ( Cmd_Argc() != 2 ) {
		Com_Printf( "usage: vr_key <key>\n" );
		return;
	}
	key = Key_StringToKeynum( Cmd_Argv( 1 ) );
	if ( key < 0 ) {
		Com_Printf( "vr_key: unknown key %s\n", Cmd_Argv( 1 ) );
		return;
	}
	CL_KeyEvent( key, qtrue, Sys_Milliseconds() );
	CL_KeyEvent( key, qfalse, Sys_Milliseconds() );
}

/*
=================
CL_VR_Cursor_f

vr_cursor <x> <y>: put the menu cursor on a 640x480 position, the way the laser pointer
does, for scripted menu tests.
=================
*/
void CL_VR_Cursor_f( void ) {
	if ( Cmd_Argc() != 3 || !uivm || !( Key_GetCatcher() & KEYCATCH_UI ) ) {
		Com_Printf( "usage: vr_cursor <x> <y> (with a menu open)\n" );
		return;
	}
	VM_Call( uivm, UI_MOUSE_EVENT, UI_MOUSE_ABSOLUTE + atoi( Cmd_Argv( 1 ) ), UI_MOUSE_ABSOLUTE + atoi( Cmd_Argv( 2 ) ) );
	xr.uiCursorX = atoi( Cmd_Argv( 1 ) );
	xr.uiCursorY = atoi( Cmd_Argv( 2 ) );
}

#else // neither Windows nor Quest

void CL_VR_Init( void ) { Com_Memset( &com_vr, 0, sizeof( com_vr ) ); }
void CL_VR_Shutdown( void ) {}
void CL_VR_InitSession( void ) {}
void CL_VR_ShutdownSession( void ) {}
void CL_VR_BeginFrame( void ) {}
void CL_VR_EndFrame( void ) {}
void CL_VR_ProcessInput( void ) {}
void CL_VR_CreateCmd( usercmd_t *cmd ) {}
void CL_VR_PoseCmd( short *c ) { Com_Memset( c, 0, VRC_NUM * sizeof( *c ) ); }
void CL_VR_MouseMoved( int dx, int dy ) {}
qboolean CL_VR_RenderFrame( void ) { return qfalse; }
qboolean CL_VR_Active( void ) { return qfalse; }
void CL_VR_Recenter_f( void ) {}
void CL_VR_Key_f( void ) {}
void CL_VR_Cursor_f( void ) {}

#endif
