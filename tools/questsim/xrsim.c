/*
 * xrsim -- a tiny OpenXR runtime that pretends to be a Quest 3, for testing the Quest build's
 * code (OpenXR with the GLES binding, gl4es, the renderer, Jolt) on a Linux desktop with no
 * headset. GLES only (XR_KHR_opengl_es_enable with the Android binding struct, the same one
 * the Quest build passes). Part of Brutally RealRTCW VR's test tools, GPL v3 or later.
 *
 * Environment:
 *   XRSIM_W, XRSIM_H         per-eye size (default 1032x1104, half a Quest 3 eye each way)
 *   XRSIM_OUT                folder for captures and the log (default ./xrsim-out)
 *   XRSIM_CAPTURE            frame numbers to capture, "200,400,800"
 *   XRSIM_CAPTURE_EVERY      or capture every N frames
 *   XRSIM_SCRIPT             input script file, lines:  <fromFrame> <toFrame> <what> <value>
 *                            what: an OpenXR input path, e.g. /user/hand/right/input/trigger/value,
 *                            or head.yaw / head.pitch / head.x / head.y / head.z (degrees / metres),
 *                            or right.x right.y right.z left.x ... (hand position, metres, play space)
 *
 * While running (checked every frame, in XRSIM_OUT):
 *   snap                     create it to capture the next frame (it is removed)
 *   input                    lines appended here are added to the script, starting next frame:
 *                            <what> <value> <frames>
 */
#define XR_USE_PLATFORM_ANDROID
#define XR_USE_GRAPHICS_API_OPENGL_ES
#include <jni.h>
#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>
#include <openxr/openxr_loader_negotiation.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>
#include <sys/stat.h>
#include <dlfcn.h>
#include <unistd.h>

// The game links gl4es, which exports desktop-GL names (glGenTextures, ...) into the global
// symbol scope. A real Quest runtime never sees those; it talks to the driver directly. So the
// simulator takes its GLES entry points straight from the system GLES library, kept local.
#define XS_GL_FUNCS(X) \
	X( void, glBindFramebuffer, ( GLenum, GLuint ) ) \
	X( void, glBindTexture, ( GLenum, GLuint ) ) \
	X( void, glDeleteFramebuffers, ( GLsizei, const GLuint * ) ) \
	X( void, glFramebufferTexture2D, ( GLenum, GLenum, GLenum, GLuint, GLint ) ) \
	X( void, glGenFramebuffers, ( GLsizei, GLuint * ) ) \
	X( void, glGenTextures, ( GLsizei, GLuint * ) ) \
	X( GLenum, glGetError, ( void ) ) \
	X( void, glGetIntegerv, ( GLenum, GLint * ) ) \
	X( const GLubyte *, glGetString, ( GLenum ) ) \
	X( void, glPixelStorei, ( GLenum, GLint ) ) \
	X( void, glReadPixels, ( GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void * ) ) \
	X( void, glTexStorage2D, ( GLenum, GLsizei, GLenum, GLsizei, GLsizei ) )
#define XS_DECL( ret, name, args ) static ret ( *xs_##name ) args;
XS_GL_FUNCS( XS_DECL )
static int xs_LoadGL( void ) {
	static void *lib;
	if ( lib ) return 1;
	lib = dlopen( "libGLESv2.so.2", RTLD_NOW | RTLD_LOCAL );
	if ( !lib ) return 0;
#define XS_LOAD( ret, name, args ) xs_##name = ( ret ( * ) args )dlsym( lib, #name ); if ( !xs_##name ) return 0;
	XS_GL_FUNCS( XS_LOAD )
	return 1;
}
#define glBindFramebuffer xs_glBindFramebuffer
#define glBindTexture xs_glBindTexture
#define glDeleteFramebuffers xs_glDeleteFramebuffers
#define glFramebufferTexture2D xs_glFramebufferTexture2D
#define glGenFramebuffers xs_glGenFramebuffers
#define glGenTextures xs_glGenTextures
#define glGetError xs_glGetError
#define glGetIntegerv xs_glGetIntegerv
#define glGetString xs_glGetString
#define glPixelStorei xs_glPixelStorei
#define glReadPixels xs_glReadPixels
#define glTexStorage2D xs_glTexStorage2D

#define EXPORT __attribute__((visibility("default")))
#define MAX_PATHS 1024
#define MAX_ACTIONS 128
#define MAX_BIND 512
#define MAX_SCRIPT 1024
#define MAX_SC 8
#define MAX_SPACES 64

static FILE *logf_;
static void LOG( const char *fmt, ... ) __attribute__((format(printf,1,2)));
static void LOG( const char *fmt, ... ) {
	va_list ap;
	if ( !logf_ ) return;
	va_start( ap, fmt ); vfprintf( logf_, fmt, ap ); va_end( ap );
	fflush( logf_ );
}
#include <stdarg.h>

/* ---------------- state ---------------- */
static char paths[MAX_PATHS][XR_MAX_PATH_LENGTH];
static int numPaths;
static int eyeW = 1032, eyeH = 1104;
static char outDir[512] = "xrsim-out";
static long frameNum;
static int captureEvery;
static long captures[64]; static int numCaptures;

typedef struct { int type; XrActionType atype; char name[64]; } action_t;
static action_t actions[MAX_ACTIONS]; static int numActions;   // handle = index+1
typedef struct { int action; XrPath path; } bind_t;
static bind_t binds[MAX_BIND]; static int numBinds;

typedef struct { long from, to; char what[128]; float value; } script_t;
static script_t script[MAX_SCRIPT]; static int numScript;

typedef struct { int kind; int action; XrPath sub; XrPosef offset; } space_t;    // kind 1 ref local/stage, 2 view, 3 action
static space_t spaces[MAX_SPACES]; static int numSpaces;

typedef struct { int w, h; GLenum fmt; GLuint tex[3]; int cur; } sc_t;
static sc_t scs[MAX_SC]; static int numSc;

static int pendingStates[8]; static int numPending;
static int sessionRunning;

static uint64_t NowNs( void ) { struct timespec t; clock_gettime( CLOCK_MONOTONIC, &t ); return (uint64_t)t.tv_sec * 1000000000ull + t.tv_nsec; }

static XrPath Intern( const char *s ) {
	int i;
	for ( i = 0; i < numPaths; i++ ) if ( !strcmp( paths[i], s ) ) return i + 1;
	if ( numPaths >= MAX_PATHS ) return XR_NULL_PATH;
	snprintf( paths[numPaths], XR_MAX_PATH_LENGTH, "%s", s );
	return ++numPaths;
}

static float ScriptValue( const char *what, float def, int *found ) {
	int i; float v = def; if ( found ) *found = 0;
	for ( i = 0; i < numScript; i++ ) {
		if ( frameNum >= script[i].from && frameNum <= script[i].to && !strcmp( script[i].what, what ) ) { v = script[i].value; if ( found ) *found = 1; }
	}
	return v;
}

static void LoadEnv( void ) {
	const char *e;
	static int done;
	if ( done ) return; done = 1;
	if ( ( e = getenv( "XRSIM_W" ) ) ) eyeW = atoi( e );
	if ( ( e = getenv( "XRSIM_H" ) ) ) eyeH = atoi( e );
	if ( ( e = getenv( "XRSIM_OUT" ) ) ) snprintf( outDir, sizeof( outDir ), "%s", e );
	mkdir( outDir, 0777 );
	{ char p[600]; snprintf( p, sizeof( p ), "%s/xrsim.log", outDir ); logf_ = fopen( p, "w" ); }
	if ( ( e = getenv( "XRSIM_CAPTURE_EVERY" ) ) ) captureEvery = atoi( e );
	if ( ( e = getenv( "XRSIM_CAPTURE" ) ) ) {
		char buf[1024], *t; snprintf( buf, sizeof( buf ), "%s", e );
		for ( t = strtok( buf, "," ); t && numCaptures < 64; t = strtok( NULL, "," ) ) captures[numCaptures++] = atol( t );
	}
	if ( ( e = getenv( "XRSIM_SCRIPT" ) ) ) {
		FILE *f = fopen( e, "r" ); char line[256];
		while ( f && fgets( line, sizeof( line ), f ) && numScript < MAX_SCRIPT ) {
			script_t *s = &script[numScript];
			if ( line[0] == '#' ) continue;
			if ( sscanf( line, "%ld %ld %127s %f", &s->from, &s->to, s->what, &s->value ) == 4 ) numScript++;
		}
		if ( f ) fclose( f );
	}
	LOG( "xrsim: eye %dx%d, out %s, %d script lines\n", eyeW, eyeH, outDir, numScript );
}

/* ---------------- poses ---------------- */
static XrQuaternionf QuatYawPitch( float yawDeg, float pitchDeg ) {
	// OpenXR: y up, -z forward. yaw about +y, then pitch about +x
	float y = yawDeg * (float)M_PI / 360.0f, p = pitchDeg * (float)M_PI / 360.0f;
	XrQuaternionf qy = { 0, sinf( y ), 0, cosf( y ) }, qp = { sinf( p ), 0, 0, cosf( p ) }, q;
	q.w = qy.w * qp.w - qy.x * qp.x - qy.y * qp.y - qy.z * qp.z;
	q.x = qy.w * qp.x + qy.x * qp.w + qy.y * qp.z - qy.z * qp.y;
	q.y = qy.w * qp.y - qy.x * qp.z + qy.y * qp.w + qy.z * qp.x;
	q.z = qy.w * qp.z + qy.x * qp.y - qy.y * qp.x + qy.z * qp.w;
	return q;
}
static XrVector3f Rotate( XrQuaternionf q, XrVector3f v ) {
	XrVector3f u = { q.x, q.y, q.z }, t, r;
	t.x = 2 * ( u.y * v.z - u.z * v.y ); t.y = 2 * ( u.z * v.x - u.x * v.z ); t.z = 2 * ( u.x * v.y - u.y * v.x );
	r.x = v.x + q.w * t.x + ( u.y * t.z - u.z * t.y );
	r.y = v.y + q.w * t.y + ( u.z * t.x - u.x * t.z );
	r.z = v.z + q.w * t.z + ( u.x * t.y - u.y * t.x );
	return r;
}
static XrPosef HeadPose( void ) {
	XrPosef p;
	p.orientation = QuatYawPitch( ScriptValue( "head.yaw", 0, NULL ), ScriptValue( "head.pitch", 0, NULL ) );
	p.position.x = ScriptValue( "head.x", 0, NULL );
	p.position.y = ScriptValue( "head.y", 1.65f, NULL );
	p.position.z = ScriptValue( "head.z", 0, NULL );
	return p;
}
static XrPosef HandPose( int right ) {
	// in front of the chest, pointing where the head looks
	XrPosef head = HeadPose(), p;
	char k[32]; int fx, fy, fz;
	XrVector3f local = { right ? 0.18f : -0.18f, -0.35f, -0.35f }, w;
	w = Rotate( head.orientation, local );
	p.orientation = head.orientation;
	p.position.x = head.position.x + w.x; p.position.y = head.position.y + w.y; p.position.z = head.position.z + w.z;
	snprintf( k, sizeof( k ), "%s.x", right ? "right" : "left" ); p.position.x = ScriptValue( k, p.position.x, &fx );
	snprintf( k, sizeof( k ), "%s.y", right ? "right" : "left" ); p.position.y = ScriptValue( k, p.position.y, &fy );
	snprintf( k, sizeof( k ), "%s.z", right ? "right" : "left" ); p.position.z = ScriptValue( k, p.position.z, &fz );
	return p;
}
static int IsRight( XrPath sub ) { return sub && strstr( paths[sub - 1], "right" ) != NULL; }

static XrPosef SpaceWorld( XrSpace s ) {
	XrPosef id = { { 0, 0, 0, 1 }, { 0, 0, 0 } };
	space_t *sp; uintptr_t i = (uintptr_t)s;
	if ( !i || i > (uintptr_t)numSpaces ) return id;
	sp = &spaces[i - 1];
	if ( sp->kind == 2 ) return HeadPose();
	if ( sp->kind == 3 ) return HandPose( IsRight( sp->sub ) );
	return id;
}
static XrQuaternionf Conj( XrQuaternionf q ) { XrQuaternionf c = { -q.x, -q.y, -q.z, q.w }; return c; }
static XrQuaternionf Mul( XrQuaternionf a, XrQuaternionf b ) {
	XrQuaternionf q;
	q.w = a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z;
	q.x = a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y;
	q.y = a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x;
	q.z = a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w;
	return q;
}
static XrPosef Relative( XrPosef base, XrPosef p ) {
	XrPosef r; XrQuaternionf bi = Conj( base.orientation );
	XrVector3f d = { p.position.x - base.position.x, p.position.y - base.position.y, p.position.z - base.position.z };
	r.position = Rotate( bi, d );
	r.orientation = Mul( bi, p.orientation );
	return r;
}

/* ---------------- capture ---------------- */
static void Capture( GLuint tex, int w, int h, const char *name ) {
	GLint oldFbo, oldPack; GLuint fbo; unsigned char *px; char p[700]; FILE *f; int y;
	glGetIntegerv( GL_FRAMEBUFFER_BINDING, &oldFbo );
	glGetIntegerv( GL_PACK_ALIGNMENT, &oldPack );
	glGenFramebuffers( 1, &fbo );
	glBindFramebuffer( GL_FRAMEBUFFER, fbo );
	glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0 );
	px = malloc( (size_t)w * h * 4 );
	glPixelStorei( GL_PACK_ALIGNMENT, 1 );
	glReadPixels( 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px );
	glPixelStorei( GL_PACK_ALIGNMENT, oldPack );
	glBindFramebuffer( GL_FRAMEBUFFER, oldFbo );
	glDeleteFramebuffers( 1, &fbo );
	snprintf( p, sizeof( p ), "%s/%s.ppm", outDir, name );
	if ( ( f = fopen( p, "wb" ) ) ) {
		fprintf( f, "P6\n%d %d\n255\n", w, h );
		for ( y = h - 1; y >= 0; y-- ) { int x; for ( x = 0; x < w; x++ ) fwrite( px + ( (size_t)y * w + x ) * 4, 1, 3, f ); }
		fclose( f );
	}
	free( px );
	LOG( "captured %s\n", p );
}

/* ---------------- functions ---------------- */
#define SC_OF(h) ( &scs[(uintptr_t)(h) - 1] )

static XrResult XRAPI_CALL x_EnumerateInstanceExtensionProperties( const char *layer, uint32_t cap, uint32_t *count, XrExtensionProperties *props ) {
	static const char *exts[] = { XR_KHR_OPENGL_ES_ENABLE_EXTENSION_NAME, XR_KHR_ANDROID_CREATE_INSTANCE_EXTENSION_NAME };
	uint32_t i, n = 2;
	*count = n;
	if ( !cap ) return XR_SUCCESS;
	for ( i = 0; i < n && i < cap; i++ ) { snprintf( props[i].extensionName, XR_MAX_EXTENSION_NAME_SIZE, "%s", exts[i] ); props[i].extensionVersion = 1; }
	return XR_SUCCESS;
}
static XrResult XRAPI_CALL x_EnumerateApiLayerProperties( uint32_t cap, uint32_t *count, XrApiLayerProperties *p ) { *count = 0; return XR_SUCCESS; }
static XrResult XRAPI_CALL x_CreateInstance( const XrInstanceCreateInfo *ci, XrInstance *inst ) {
	uint32_t i;
	LoadEnv();
	LOG( "xrCreateInstance app=%s exts:", ci->applicationInfo.applicationName );
	for ( i = 0; i < ci->enabledExtensionCount; i++ ) LOG( " %s", ci->enabledExtensionNames[i] );
	LOG( "\n" );
	*inst = (XrInstance)(uintptr_t)1;
	return XR_SUCCESS;
}
static XrResult XRAPI_CALL x_DestroyInstance( XrInstance i ) { LOG( "xrDestroyInstance after %ld frames\n", frameNum ); return XR_SUCCESS; }
static XrResult XRAPI_CALL x_GetInstanceProperties( XrInstance i, XrInstanceProperties *p ) { p->runtimeVersion = XR_MAKE_VERSION( 0, 1, 0 ); snprintf( p->runtimeName, XR_MAX_RUNTIME_NAME_SIZE, "xrsim (simulated Quest 3)" ); return XR_SUCCESS; }
static XrResult XRAPI_CALL x_GetSystem( XrInstance i, const XrSystemGetInfo *g, XrSystemId *id ) { *id = 1; return XR_SUCCESS; }
static XrResult XRAPI_CALL x_GetSystemProperties( XrInstance i, XrSystemId id, XrSystemProperties *p ) {
	p->systemId = 1; p->vendorId = 0x2833; snprintf( p->systemName, XR_MAX_SYSTEM_NAME_SIZE, "Meta Quest 3 (simulated)" );
	p->graphicsProperties.maxSwapchainImageWidth = 4096; p->graphicsProperties.maxSwapchainImageHeight = 4096; p->graphicsProperties.maxLayerCount = 16;
	p->trackingProperties.orientationTracking = XR_TRUE; p->trackingProperties.positionTracking = XR_TRUE;
	return XR_SUCCESS;
}
static XrResult XRAPI_CALL x_EnumerateViewConfigurationViews( XrInstance i, XrSystemId s, XrViewConfigurationType t, uint32_t cap, uint32_t *count, XrViewConfigurationView *v ) {
	uint32_t k;
	*count = 2; if ( !cap ) return XR_SUCCESS;
	for ( k = 0; k < 2 && k < cap; k++ ) {
		v[k].recommendedImageRectWidth = eyeW; v[k].recommendedImageRectHeight = eyeH;
		v[k].maxImageRectWidth = 4096; v[k].maxImageRectHeight = 4096;
		v[k].recommendedSwapchainSampleCount = 1; v[k].maxSwapchainSampleCount = 4;
	}
	return XR_SUCCESS;
}
static XrResult XRAPI_CALL x_GetOpenGLESGraphicsRequirementsKHR( XrInstance i, XrSystemId s, XrGraphicsRequirementsOpenGLESKHR *r ) {
	r->minApiVersionSupported = XR_MAKE_VERSION( 3, 0, 0 ); r->maxApiVersionSupported = XR_MAKE_VERSION( 3, 2, 0 ); return XR_SUCCESS;
}
static void Push( int st ) { if ( numPending < 8 ) pendingStates[numPending++] = st; }
static XrResult XRAPI_CALL x_CreateSession( XrInstance i, const XrSessionCreateInfo *ci, XrSession *s ) {
	const XrGraphicsBindingOpenGLESAndroidKHR *b = ci->next;
	if ( !b || b->type != XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR ) { LOG( "xrCreateSession: no GLES binding\n" ); return XR_ERROR_GRAPHICS_DEVICE_INVALID; }
	if ( !b->display || !b->context || !b->config ) { LOG( "xrCreateSession: binding incomplete display=%p config=%p context=%p\n", b->display, b->config, b->context ); return XR_ERROR_GRAPHICS_DEVICE_INVALID; }
	if ( !xs_LoadGL() ) { LOG( "xrCreateSession: can't load libGLESv2.so.2: %s\n", dlerror() ); return XR_ERROR_RUNTIME_FAILURE; }
	LOG( "xrCreateSession: GLES %s, display %p config %p context %p\n", (const char *)glGetString( GL_VERSION ), b->display, b->config, b->context );
	*s = (XrSession)(uintptr_t)1;
	Push( XR_SESSION_STATE_IDLE ); Push( XR_SESSION_STATE_READY );
	return XR_SUCCESS;
}
static XrResult XRAPI_CALL x_DestroySession( XrSession s ) { LOG( "xrDestroySession\n" ); return XR_SUCCESS; }
static XrResult XRAPI_CALL x_BeginSession( XrSession s, const XrSessionBeginInfo *b ) { sessionRunning = 1; Push( XR_SESSION_STATE_SYNCHRONIZED ); Push( XR_SESSION_STATE_VISIBLE ); Push( XR_SESSION_STATE_FOCUSED ); LOG( "xrBeginSession\n" ); return XR_SUCCESS; }
static XrResult XRAPI_CALL x_EndSession( XrSession s ) { sessionRunning = 0; Push( XR_SESSION_STATE_IDLE ); Push( XR_SESSION_STATE_EXITING ); return XR_SUCCESS; }
static XrResult XRAPI_CALL x_RequestExitSession( XrSession s ) { Push( XR_SESSION_STATE_VISIBLE ); Push( XR_SESSION_STATE_SYNCHRONIZED ); Push( XR_SESSION_STATE_STOPPING ); return XR_SUCCESS; }
static XrResult XRAPI_CALL x_PollEvent( XrInstance i, XrEventDataBuffer *ev ) {
	XrEventDataSessionStateChanged *sc = (XrEventDataSessionStateChanged *)ev;
	int k;
	if ( !numPending ) return XR_EVENT_UNAVAILABLE;
	memset( sc, 0, sizeof( *sc ) );
	sc->type = XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED; sc->session = (XrSession)(uintptr_t)1; sc->state = pendingStates[0]; sc->time = NowNs();
	for ( k = 1; k < numPending; k++ ) pendingStates[k - 1] = pendingStates[k];
	numPending--;
	LOG( "event: session state %d\n", sc->state );
	return XR_SUCCESS;
}
static XrResult XRAPI_CALL x_EnumerateReferenceSpaces( XrSession s, uint32_t cap, uint32_t *count, XrReferenceSpaceType *t ) {
	*count = 3; if ( cap >= 3 ) { t[0] = XR_REFERENCE_SPACE_TYPE_VIEW; t[1] = XR_REFERENCE_SPACE_TYPE_LOCAL; t[2] = XR_REFERENCE_SPACE_TYPE_STAGE; } return XR_SUCCESS;
}
static XrResult XRAPI_CALL x_CreateReferenceSpace( XrSession s, const XrReferenceSpaceCreateInfo *ci, XrSpace *sp ) {
	if ( numSpaces >= MAX_SPACES ) return XR_ERROR_LIMIT_REACHED;
	spaces[numSpaces].kind = ci->referenceSpaceType == XR_REFERENCE_SPACE_TYPE_VIEW ? 2 : 1;
	*sp = (XrSpace)(uintptr_t)++numSpaces; return XR_SUCCESS;
}
static XrResult XRAPI_CALL x_CreateActionSpace( XrSession s, const XrActionSpaceCreateInfo *ci, XrSpace *sp ) {
	if ( numSpaces >= MAX_SPACES ) return XR_ERROR_LIMIT_REACHED;
	spaces[numSpaces].kind = 3; spaces[numSpaces].action = (int)(uintptr_t)ci->action; spaces[numSpaces].sub = ci->subactionPath;
	*sp = (XrSpace)(uintptr_t)++numSpaces; return XR_SUCCESS;
}
static XrResult XRAPI_CALL x_DestroySpace( XrSpace s ) { return XR_SUCCESS; }
static XrResult XRAPI_CALL x_LocateSpace( XrSpace s, XrSpace base, XrTime t, XrSpaceLocation *loc ) {
	loc->pose = Relative( SpaceWorld( base ), SpaceWorld( s ) );
	loc->locationFlags = XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT | XR_SPACE_LOCATION_POSITION_TRACKED_BIT;
	return XR_SUCCESS;
}
static XrResult XRAPI_CALL x_LocateViews( XrSession s, const XrViewLocateInfo *li, XrViewState *vs, uint32_t cap, uint32_t *count, XrView *v ) {
	XrPosef head = Relative( SpaceWorld( li->space ), HeadPose() );
	int e;
	*count = 2; if ( cap < 2 ) return XR_SUCCESS;
	vs->viewStateFlags = XR_VIEW_STATE_ORIENTATION_VALID_BIT | XR_VIEW_STATE_POSITION_VALID_BIT | XR_VIEW_STATE_ORIENTATION_TRACKED_BIT | XR_VIEW_STATE_POSITION_TRACKED_BIT;
	for ( e = 0; e < 2; e++ ) {
		XrVector3f off = { e ? 0.0315f : -0.0315f, 0, 0 }, w = Rotate( head.orientation, off );
		v[e].pose.orientation = head.orientation;
		v[e].pose.position.x = head.position.x + w.x; v[e].pose.position.y = head.position.y + w.y; v[e].pose.position.z = head.position.z + w.z;
		// roughly a Quest 3 eye: wider to the outside
		v[e].fov.angleLeft = e ? -0.80f : -0.94f; v[e].fov.angleRight = e ? 0.94f : 0.80f;
		v[e].fov.angleUp = 0.82f; v[e].fov.angleDown = -0.93f;
	}
	return XR_SUCCESS;
}
static uint64_t lastWait;
static XrResult XRAPI_CALL x_WaitFrame( XrSession s, const XrFrameWaitInfo *w, XrFrameState *fs ) {
	fs->predictedDisplayTime = NowNs() + 13888888; fs->predictedDisplayPeriod = 13888888; fs->shouldRender = XR_TRUE;
	lastWait = NowNs();
	return XR_SUCCESS;
}
static XrResult XRAPI_CALL x_BeginFrame( XrSession s, const XrFrameBeginInfo *b ) { return XR_SUCCESS; }
static uint64_t fpsStart; static long fpsFrames;
static XrResult XRAPI_CALL x_EndFrame( XrSession s, const XrFrameEndInfo *fe ) {
	uint32_t l; int k, cap = 0;
	frameNum++;
	if ( captureEvery && frameNum % captureEvery == 0 ) cap = 1;
	for ( k = 0; k < numCaptures; k++ ) if ( captures[k] == frameNum ) cap = 1;
	{
		// a test script can ask for a capture at a moment of its choosing: touch <out>/snap
		static char trig[600];
		if ( !trig[0] ) snprintf( trig, sizeof( trig ), "%s/snap", outDir );
		if ( unlink( trig ) == 0 ) cap = 1;
	}
	{
		// and press buttons or move sticks live: <out>/input holds "<what> <value> <frames>" lines
		static char inp[600];
		FILE *f;
		if ( !inp[0] ) snprintf( inp, sizeof( inp ), "%s/input", outDir );
		if ( ( f = fopen( inp, "r" ) ) ) {
			char what[128]; float v; int n;
			while ( fscanf( f, "%127s %f %d", what, &v, &n ) == 3 ) {
				script_t *sl = &script[numScript < MAX_SCRIPT ? numScript++ : MAX_SCRIPT - 1];
				sl->from = frameNum + 1; sl->to = frameNum + n; sl->value = v;
				snprintf( sl->what, sizeof( sl->what ), "%s", what );
				LOG( "frame %ld: input %s = %.2f for %d frames\n", frameNum, what, v, n );
			}
			fclose( f );
			unlink( inp );
		}
	}
	if ( !fpsStart ) fpsStart = NowNs();
	if ( ++fpsFrames == 100 ) { LOG( "frame %ld: %.1f frames/s (software GPU, not the Quest's speed)\n", frameNum, 100e9 / ( NowNs() - fpsStart ) ); fpsStart = NowNs(); fpsFrames = 0; }
	for ( l = 0; l < fe->layerCount; l++ ) {
		const XrCompositionLayerBaseHeader *h = fe->layers[l];
		if ( h->type == XR_TYPE_COMPOSITION_LAYER_PROJECTION ) {
			const XrCompositionLayerProjection *p = (const void *)h;
			if ( frameNum == 1 || cap ) LOG( "frame %ld: projection layer, %u views\n", frameNum, p->viewCount );
			if ( cap ) for ( k = 0; k < (int)p->viewCount; k++ ) {
				sc_t *sc = SC_OF( p->views[k].subImage.swapchain ); char n[64];
				snprintf( n, sizeof( n ), "f%06ld_eye%d", frameNum, k );
				Capture( sc->tex[sc->cur], sc->w, sc->h, n );
			}
		} else if ( h->type == XR_TYPE_COMPOSITION_LAYER_QUAD ) {
			const XrCompositionLayerQuad *q = (const void *)h;
			if ( frameNum == 1 || cap ) LOG( "frame %ld: quad layer %.2fx%.2f m at (%.2f %.2f %.2f)\n", frameNum, q->size.width, q->size.height, q->pose.position.x, q->pose.position.y, q->pose.position.z );
			if ( cap ) { sc_t *sc = SC_OF( q->subImage.swapchain ); char n[64]; snprintf( n, sizeof( n ), "f%06ld_ui", frameNum ); Capture( sc->tex[sc->cur], sc->w, sc->h, n ); }
		}
	}
	return XR_SUCCESS;
}
static XrResult XRAPI_CALL x_EnumerateSwapchainFormats( XrSession s, uint32_t cap, uint32_t *count, int64_t *f ) {
	*count = 2; if ( cap >= 2 ) { f[0] = GL_SRGB8_ALPHA8; f[1] = GL_RGBA8; } return XR_SUCCESS;
}
static XrResult XRAPI_CALL x_CreateSwapchain( XrSession s, const XrSwapchainCreateInfo *ci, XrSwapchain *out ) {
	sc_t *sc; GLint oldTex; int k;
	if ( numSc >= MAX_SC ) return XR_ERROR_LIMIT_REACHED;
	sc = &scs[numSc]; sc->w = ci->width; sc->h = ci->height; sc->fmt = (GLenum)ci->format;
	glGetIntegerv( GL_TEXTURE_BINDING_2D, &oldTex );
	glGenTextures( 3, sc->tex );
	for ( k = 0; k < 3; k++ ) { glBindTexture( GL_TEXTURE_2D, sc->tex[k] ); glTexStorage2D( GL_TEXTURE_2D, 1, sc->fmt, sc->w, sc->h ); }
	glBindTexture( GL_TEXTURE_2D, oldTex );
	LOG( "xrCreateSwapchain %dx%d format 0x%x -> textures %u %u %u (gl error 0x%x)\n", sc->w, sc->h, sc->fmt, sc->tex[0], sc->tex[1], sc->tex[2], glGetError() );
	*out = (XrSwapchain)(uintptr_t)++numSc;
	return XR_SUCCESS;
}
static XrResult XRAPI_CALL x_DestroySwapchain( XrSwapchain s ) { return XR_SUCCESS; }
static XrResult XRAPI_CALL x_EnumerateSwapchainImages( XrSwapchain s, uint32_t cap, uint32_t *count, XrSwapchainImageBaseHeader *im ) {
	sc_t *sc = SC_OF( s ); uint32_t k;
	*count = 3; if ( !cap ) return XR_SUCCESS;
	if ( im->type != XR_TYPE_SWAPCHAIN_IMAGE_OPENGL_ES_KHR ) { LOG( "EnumerateSwapchainImages: wrong image type %d\n", im->type ); return XR_ERROR_VALIDATION_FAILURE; }
	for ( k = 0; k < 3 && k < cap; k++ ) ( (XrSwapchainImageOpenGLESKHR *)im )[k].image = sc->tex[k];
	return XR_SUCCESS;
}
static XrResult XRAPI_CALL x_AcquireSwapchainImage( XrSwapchain s, const XrSwapchainImageAcquireInfo *a, uint32_t *idx ) { sc_t *sc = SC_OF( s ); sc->cur = ( sc->cur + 1 ) % 3; *idx = sc->cur; return XR_SUCCESS; }
static XrResult XRAPI_CALL x_WaitSwapchainImage( XrSwapchain s, const XrSwapchainImageWaitInfo *w ) { return XR_SUCCESS; }
static XrResult XRAPI_CALL x_ReleaseSwapchainImage( XrSwapchain s, const XrSwapchainImageReleaseInfo *r ) { return XR_SUCCESS; }
static XrResult XRAPI_CALL x_StringToPath( XrInstance i, const char *s, XrPath *p ) { *p = Intern( s ); return *p ? XR_SUCCESS : XR_ERROR_PATH_COUNT_EXCEEDED; }
static XrResult XRAPI_CALL x_PathToString( XrInstance i, XrPath p, uint32_t cap, uint32_t *count, char *buf ) {
	const char *s = ( p && p <= (XrPath)numPaths ) ? paths[p - 1] : "";
	*count = (uint32_t)strlen( s ) + 1; if ( cap ) snprintf( buf, cap, "%s", s ); return XR_SUCCESS;
}
static XrResult XRAPI_CALL x_CreateActionSet( XrInstance i, const XrActionSetCreateInfo *ci, XrActionSet *as ) { *as = (XrActionSet)(uintptr_t)1; return XR_SUCCESS; }
static XrResult XRAPI_CALL x_DestroyActionSet( XrActionSet as ) { return XR_SUCCESS; }
static XrResult XRAPI_CALL x_CreateAction( XrActionSet as, const XrActionCreateInfo *ci, XrAction *a ) {
	if ( numActions >= MAX_ACTIONS ) return XR_ERROR_LIMIT_REACHED;
	actions[numActions].atype = ci->actionType; snprintf( actions[numActions].name, 64, "%s", ci->actionName );
	*a = (XrAction)(uintptr_t)++numActions; return XR_SUCCESS;
}
static XrResult XRAPI_CALL x_SuggestInteractionProfileBindings( XrInstance i, const XrInteractionProfileSuggestedBinding *sb ) {
	uint32_t k;
	const char *prof = paths[sb->interactionProfile - 1];
	if ( !strstr( prof, "oculus/touch_controller" ) ) return XR_SUCCESS;
	for ( k = 0; k < sb->countSuggestedBindings && numBinds < MAX_BIND; k++ ) {
		binds[numBinds].action = (int)(uintptr_t)sb->suggestedBindings[k].action; binds[numBinds].path = sb->suggestedBindings[k].binding; numBinds++;
	}
	LOG( "touch controller bindings: %u\n", sb->countSuggestedBindings );
	return XR_SUCCESS;
}
static XrResult XRAPI_CALL x_AttachSessionActionSets( XrSession s, const XrSessionActionSetsAttachInfo *a ) { return XR_SUCCESS; }
static XrResult XRAPI_CALL x_SyncActions( XrSession s, const XrActionsSyncInfo *a ) { return XR_SUCCESS; }
static float ActionValue( XrAction a, XrPath sub, int *active ) {
	int k, f; float v = 0;
	*active = 0;
	for ( k = 0; k < numBinds; k++ ) {
		const char *bp;
		if ( binds[k].action != (int)(uintptr_t)a ) continue;
		bp = paths[binds[k].path - 1];
		if ( sub && strncmp( bp, paths[sub - 1], strlen( paths[sub - 1] ) ) ) continue;
		*active = 1;
		{ float s = ScriptValue( bp, 0, &f ); if ( f && fabsf( s ) > fabsf( v ) ) v = s; }
	}
	return v;
}
static XrResult XRAPI_CALL x_GetActionStateBoolean( XrSession s, const XrActionStateGetInfo *g, XrActionStateBoolean *st ) {
	int act; float v = ActionValue( g->action, g->subactionPath, &act );
	st->currentState = v > 0.5f; st->isActive = act; st->changedSinceLastSync = XR_FALSE; st->lastChangeTime = 0; return XR_SUCCESS;
}
static XrResult XRAPI_CALL x_GetActionStateFloat( XrSession s, const XrActionStateGetInfo *g, XrActionStateFloat *st ) {
	int act; st->currentState = ActionValue( g->action, g->subactionPath, &act ); st->isActive = act; st->changedSinceLastSync = XR_FALSE; return XR_SUCCESS;
}
static XrResult XRAPI_CALL x_GetActionStateVector2f( XrSession s, const XrActionStateGetInfo *g, XrActionStateVector2f *st ) {
	int k, f; st->isActive = XR_FALSE; st->currentState.x = st->currentState.y = 0;
	for ( k = 0; k < numBinds; k++ ) {
		char key[300]; const char *bp;
		if ( binds[k].action != (int)(uintptr_t)g->action ) continue;
		bp = paths[binds[k].path - 1];
		if ( g->subactionPath && strncmp( bp, paths[g->subactionPath - 1], strlen( paths[g->subactionPath - 1] ) ) ) continue;
		st->isActive = XR_TRUE;
		snprintf( key, sizeof( key ), "%s/x", bp ); st->currentState.x = ScriptValue( key, st->currentState.x, &f );
		snprintf( key, sizeof( key ), "%s/y", bp ); st->currentState.y = ScriptValue( key, st->currentState.y, &f );
	}
	return XR_SUCCESS;
}
static XrResult XRAPI_CALL x_GetActionStatePose( XrSession s, const XrActionStateGetInfo *g, XrActionStatePose *st ) { st->isActive = XR_TRUE; return XR_SUCCESS; }
static XrResult XRAPI_CALL x_ApplyHapticFeedback( XrSession s, const XrHapticActionInfo *h, const XrHapticBaseHeader *hb ) { return XR_SUCCESS; }
static XrResult XRAPI_CALL x_StopHapticFeedback( XrSession s, const XrHapticActionInfo *h ) { return XR_SUCCESS; }
static XrResult XRAPI_CALL x_GetCurrentInteractionProfile( XrSession s, XrPath top, XrInteractionProfileState *st ) { st->interactionProfile = Intern( "/interaction_profiles/oculus/touch_controller" ); return XR_SUCCESS; }
static XrResult XRAPI_CALL x_ResultToString( XrInstance i, XrResult r, char buf[XR_MAX_RESULT_STRING_SIZE] ) { snprintf( buf, XR_MAX_RESULT_STRING_SIZE, "XR_RESULT_%d", r ); return XR_SUCCESS; }
static XrResult XRAPI_CALL x_StructureTypeToString( XrInstance i, XrStructureType t, char buf[XR_MAX_STRUCTURE_NAME_SIZE] ) { snprintf( buf, XR_MAX_STRUCTURE_NAME_SIZE, "XR_TYPE_%d", t ); return XR_SUCCESS; }
static XrResult XRAPI_CALL x_EnumerateViewConfigurations( XrInstance i, XrSystemId s, uint32_t cap, uint32_t *count, XrViewConfigurationType *t ) { *count = 1; if ( cap ) t[0] = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO; return XR_SUCCESS; }
static XrResult XRAPI_CALL x_EnumerateEnvironmentBlendModes( XrInstance i, XrSystemId s, XrViewConfigurationType v, uint32_t cap, uint32_t *count, XrEnvironmentBlendMode *m ) { *count = 1; if ( cap ) m[0] = XR_ENVIRONMENT_BLEND_MODE_OPAQUE; return XR_SUCCESS; }
static XrResult XRAPI_CALL x_GetReferenceSpaceBoundsRect( XrSession s, XrReferenceSpaceType t, XrExtent2Df *b ) { b->width = 2; b->height = 2; return XR_SUCCESS; }
static XrResult XRAPI_CALL x_GetViewConfigurationProperties( XrInstance i, XrSystemId s, XrViewConfigurationType t, XrViewConfigurationProperties *p ) { p->viewConfigurationType = t; p->fovMutable = XR_FALSE; return XR_SUCCESS; }

static XrResult XRAPI_CALL x_GetInstanceProcAddr( XrInstance inst, const char *name, PFN_xrVoidFunction *fn ) {
#define F( n ) if ( !strcmp( name, "xr" #n ) ) { *fn = (PFN_xrVoidFunction)x_##n; return XR_SUCCESS; }
	F( GetInstanceProcAddr ) F( EnumerateInstanceExtensionProperties ) F( EnumerateApiLayerProperties ) F( CreateInstance )
	F( DestroyInstance ) F( GetInstanceProperties ) F( GetSystem ) F( GetSystemProperties ) F( EnumerateViewConfigurationViews )
	F( GetOpenGLESGraphicsRequirementsKHR ) F( CreateSession ) F( DestroySession ) F( BeginSession ) F( EndSession )
	F( RequestExitSession ) F( PollEvent ) F( EnumerateReferenceSpaces ) F( CreateReferenceSpace ) F( DestroySpace )
	F( LocateSpace ) F( LocateViews ) F( WaitFrame ) F( BeginFrame ) F( EndFrame ) F( EnumerateSwapchainFormats )
	F( CreateSwapchain ) F( DestroySwapchain ) F( EnumerateSwapchainImages ) F( AcquireSwapchainImage ) F( WaitSwapchainImage )
	F( ReleaseSwapchainImage ) F( StringToPath ) F( PathToString ) F( CreateActionSet ) F( DestroyActionSet ) F( CreateAction )
	F( SuggestInteractionProfileBindings ) F( AttachSessionActionSets ) F( CreateActionSpace ) F( SyncActions )
	F( GetActionStateBoolean ) F( GetActionStateFloat ) F( GetActionStateVector2f ) F( GetActionStatePose )
	F( ApplyHapticFeedback ) F( StopHapticFeedback ) F( GetCurrentInteractionProfile ) F( ResultToString ) F( StructureTypeToString )
	F( EnumerateViewConfigurations ) F( EnumerateEnvironmentBlendModes ) F( GetReferenceSpaceBoundsRect ) F( GetViewConfigurationProperties )
#undef F
	LoadEnv();
	LOG( "xrGetInstanceProcAddr: %s not provided\n", name );
	*fn = NULL;
	return XR_ERROR_FUNCTION_UNSUPPORTED;
}

EXPORT XrResult XRAPI_CALL xrNegotiateLoaderRuntimeInterface( const XrNegotiateLoaderInfo *li, XrNegotiateRuntimeRequest *rr ) {
	LoadEnv();
	rr->runtimeInterfaceVersion = XR_CURRENT_LOADER_RUNTIME_VERSION;
	rr->runtimeApiVersion = XR_CURRENT_API_VERSION;
	rr->getInstanceProcAddr = x_GetInstanceProcAddr;
	return XR_SUCCESS;
}
