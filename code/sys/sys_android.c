/*
===========================================================================

Brutally RealRTCW VR -- Quest (Android) support
Copyright (C) 2026 RealRTCW-VR contributors

This file is part of RealRTCW-VR, licensed under the GNU GPL v3 or later.

===========================================================================
*/

// sys_android.c -- where the game files live on the headset, and the mod's own pk3s
// unpacked from the APK.
//
// The player copies their own RealRTCW files (Main, EE, ET, TDA, the custom campaigns)
// from the PC to /sdcard/BrutallyRealRTCW. The mod's VR pk3s ship inside the APK and are
// copied to /sdcard/BrutallyRealRTCW/game/main on start when missing or changed, the same
// layout as the PC download's "game" folder (configs and saves go there too).

#ifdef __ANDROID__

#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <dlfcn.h>
#include <ucontext.h>
#include <android/log.h>

#ifdef USE_LOCAL_HEADERS
#	include "SDL3/SDL.h"
#else
#	include <SDL3/SDL.h>
#endif

#include "../qcommon/q_shared.h"
#include "../qcommon/qcommon.h"

#define ANDROID_DATA_DIR "/sdcard/BrutallyRealRTCW"

static char androidRoot[MAX_OSPATH];
static char androidHome[MAX_OSPATH];

static qboolean Android_Writable( const char *dir ) {
	char probe[MAX_OSPATH];
	FILE *f;

	mkdir( dir, 0777 );
	Com_sprintf( probe, sizeof( probe ), "%s/.probe", dir );
	f = fopen( probe, "wb" );
	if ( !f ) {
		return qfalse;
	}
	fclose( f );
	unlink( probe );
	return qtrue;
}

static void Android_MkdirTree( const char *path ) {
	char tmp[MAX_OSPATH];
	char *p;

	Q_strncpyz( tmp, path, sizeof( tmp ) );
	for ( p = tmp + 1; *p; p++ ) {
		if ( *p == '/' ) {
			*p = 0;
			mkdir( tmp, 0777 );
			*p = '/';
		}
	}
	mkdir( tmp, 0777 );
}

// copies one file out of the APK's assets unless the same size is already there (or always,
// for an APK that was not unpacked here before)
static void Android_CopyAsset( const char *asset, const char *dest, qboolean always ) {
	SDL_IOStream *in;
	Sint64 size;
	struct stat st;
	FILE *out;
	char buf[65536];
	size_t n;

	in = SDL_IOFromFile( asset, "rb" );
	if ( !in ) {
		__android_log_print( ANDROID_LOG_WARN, "BRRTCW", "asset %s missing: %s", asset, SDL_GetError() );
		return;
	}
	size = SDL_GetIOSize( in );
	if ( !always && stat( dest, &st ) == 0 && st.st_size == size ) {
		SDL_CloseIO( in );
		return;
	}
	out = fopen( dest, "wb" );
	if ( !out ) {
		__android_log_print( ANDROID_LOG_ERROR, "BRRTCW", "can't write %s: %s", dest, strerror( errno ) );
		SDL_CloseIO( in );
		return;
	}
	while ( ( n = SDL_ReadIO( in, buf, sizeof( buf ) ) ) > 0 ) {
		fwrite( buf, 1, n, out );
	}
	fclose( out );
	SDL_CloseIO( in );
	__android_log_print( ANDROID_LOG_INFO, "BRRTCW", "unpacked %s", dest );
}

// assets/install.txt lists "asset-path dest-path-under-root" pairs, one a line, and the
// time the APK was built: a copy of it in the settings folder says which APK was unpacked
static void Android_UnpackAssets( void ) {
	SDL_IOStream *in;
	char *text, *line, *save;
	Sint64 size;
	char stampPath[MAX_OSPATH];
	char *stamp = NULL, *newStamp = NULL;
	qboolean newApk;
	FILE *f;
	size_t n;

	in = SDL_IOFromFile( "install.txt", "rb" );
	if ( !in ) {
		return;
	}
	size = SDL_GetIOSize( in );
	if ( size <= 0 || size > 65536 ) {
		SDL_CloseIO( in );
		return;
	}
	text = SDL_malloc( (size_t)size + 1 );
	SDL_ReadIO( in, text, (size_t)size );
	text[size] = 0;
	SDL_CloseIO( in );

	// a different APK (an update): write every file again, even one of the same size
	Com_sprintf( stampPath, sizeof( stampPath ), "%s/.installed.txt", androidHome );
	f = fopen( stampPath, "rb" );
	if ( f ) {
		stamp = SDL_malloc( (size_t)size + 2 );
		n = fread( stamp, 1, (size_t)size + 1, f );
		stamp[n] = 0;
		fclose( f );
	}
	newApk = !stamp || strcmp( stamp, text ) != 0;
	SDL_free( stamp );
	if ( newApk ) {
		newStamp = SDL_strdup( text );     // written once everything is unpacked
	}

	for ( line = strtok_r( text, "\r\n", &save ); line; line = strtok_r( NULL, "\r\n", &save ) ) {
		char asset[MAX_OSPATH], dest[MAX_OSPATH], full[MAX_OSPATH], dir[MAX_OSPATH];
		char *slash;

		if ( line[0] == '#' || sscanf( line, "%255s %255s", asset, dest ) != 2 ) {
			continue;
		}
		Com_sprintf( full, sizeof( full ), "%s/%s", androidRoot, dest );
		Q_strncpyz( dir, full, sizeof( dir ) );
		slash = strrchr( dir, '/' );
		if ( slash ) {
			*slash = 0;
			Android_MkdirTree( dir );
		}
		Android_CopyAsset( asset, full, newApk );
	}
	SDL_free( text );

	if ( newStamp ) {
		f = fopen( stampPath, "wb" );
		if ( f ) {
			fwrite( newStamp, 1, strlen( newStamp ), f );
			fclose( f );
		}
		SDL_free( newStamp );
	}
}

void Sys_Android_Init( void ) {
	const char *external;

	// the shared folder the player copies the game into; the app's own folder if the
	// "all files" permission wasn't given
	if ( Android_Writable( ANDROID_DATA_DIR ) ) {
		Q_strncpyz( androidRoot, ANDROID_DATA_DIR, sizeof( androidRoot ) );
	} else if ( ( external = SDL_GetAndroidExternalStoragePath() ) != NULL ) {
		Q_strncpyz( androidRoot, external, sizeof( androidRoot ) );
	} else {
		Q_strncpyz( androidRoot, ANDROID_DATA_DIR, sizeof( androidRoot ) );
	}
	Com_sprintf( androidHome, sizeof( androidHome ), "%s/game", androidRoot );
	Android_MkdirTree( androidHome );
	setenv( "HOME", androidHome, 1 );
	chdir( androidRoot );

	__android_log_print( ANDROID_LOG_INFO, "BRRTCW", "game files: %s, settings and saves: %s", androidRoot, androidHome );
	Android_UnpackAssets();
}

const char *Sys_Android_BasePath( void ) {
	return androidRoot;
}

const char *Sys_Android_HomePath( void ) {
	return androidHome;
}

/*
=================
Sys_Android_InstallCrashHandler

Quest: where a crash happened. The game's own handler (sys_main.c Sys_SigHandler) only saves
the console's last lines (crashlog.txt in the game folder) and quits, so Android writes no
backtrace of its own. Before that, this writes the signal, the address and the chain of calls
(each as library + offset, to look up in the unstripped build) to
/sdcard/BrutallyRealRTCW/game/crash-backtrace.txt and to logcat (tag BRRTCW). It runs on its
own stack, so a stack overflow is caught too.
=================
*/
static void ( *androidGameHandler )( int );
static char androidCrashPath[512];

static void Android_Put( int fd, const char *s ) {
	size_t n = strlen( s );
	if ( fd >= 0 ) {
		ssize_t w = write( fd, s, n );
		(void)w;
	}
}

static void Android_PutHex( char *buf, size_t size, uintptr_t v ) {
	static const char hex[] = "0123456789abcdef";
	char tmp[2 + 16 + 1];
	int i = 0, j;
	if ( size < 20 ) {
		return;
	}
	tmp[i++] = '0';
	tmp[i++] = 'x';
	for ( j = (int)( sizeof( uintptr_t ) * 2 ) - 1; j >= 0; j-- ) {
		tmp[i++] = hex[( v >> ( j * 4 ) ) & 15];
	}
	tmp[i] = 0;
	memcpy( buf, tmp, i + 1 );
}

static void Android_Frame( int fd, int n, uintptr_t pc ) {
	char line[700], num[24], off[24];
	Dl_info info;

	memset( &info, 0, sizeof( info ) );
	Com_sprintf( num, sizeof( num ), "#%02d ", n );
	if ( pc && dladdr( (void *)pc, &info ) && info.dli_fname ) {
		const char *lib = strrchr( info.dli_fname, '/' );
		Android_PutHex( off, sizeof( off ), pc - (uintptr_t)info.dli_fbase );
		Com_sprintf( line, sizeof( line ), "%s%s %s", num, lib ? lib + 1 : info.dli_fname, off );
		if ( info.dli_sname ) {
			char sym[24];
			Android_PutHex( sym, sizeof( sym ), pc - (uintptr_t)info.dli_saddr );
			Q_strcat( line, sizeof( line ), va( " (%s+%s)", info.dli_sname, sym ) );
		}
	} else {
		Android_PutHex( off, sizeof( off ), pc );
		Com_sprintf( line, sizeof( line ), "%s? %s", num, off );
	}
	__android_log_print( ANDROID_LOG_FATAL, "BRRTCW", "%s", line );
	Q_strcat( line, sizeof( line ), "\n" );
	Android_Put( fd, line );
}

static void Android_CrashHandler( int sig, siginfo_t *si, void *ctx ) {
	static volatile sig_atomic_t inside;
	ucontext_t *uc = (ucontext_t *)ctx;
	char line[256], addr[24];
	int fd = -1, n = 0;

	if ( !inside ) {
		inside = 1;
		if ( androidCrashPath[0] ) {
			fd = open( androidCrashPath, O_CREAT | O_TRUNC | O_WRONLY, 0644 );
		}
		Android_PutHex( addr, sizeof( addr ), si ? (uintptr_t)si->si_addr : 0 );
		Com_sprintf( line, sizeof( line ), "Brutally RealRTCW VR crashed: signal %d (code %d) at address %s\n",
					 sig, si ? si->si_code : 0, addr );
		__android_log_print( ANDROID_LOG_FATAL, "BRRTCW", "%s", line );
		Android_Put( fd, line );
		Android_Put( fd, "map: " );
		Android_Put( fd, Cvar_VariableString( "mapname" ) );
		Android_Put( fd, "   game folder: " );
		Android_Put( fd, Cvar_VariableString( "fs_game" ) );
		Android_Put( fd, "\nLook the offsets up in the unstripped lib*.so of the same build (llvm-symbolizer / addr2line -e).\n" );
#if defined( __aarch64__ )
		if ( uc ) {
			uintptr_t fp = (uintptr_t)uc->uc_mcontext.regs[29], prev = 0;
			Android_Frame( fd, n++, (uintptr_t)uc->uc_mcontext.pc );
			Android_Frame( fd, n++, (uintptr_t)uc->uc_mcontext.regs[30] );     // lr
			// the frame records (x29 chain): code is built with frame pointers on arm64
			while ( n < 64 && fp && !( fp & 15 ) && fp > prev ) {
				uintptr_t *rec = (uintptr_t *)fp;
				uintptr_t ret = rec[1];
				if ( !ret ) {
					break;
				}
				Android_Frame( fd, n++, ret );
				prev = fp;
				fp = rec[0];
			}
		}
#else
		(void)uc;
#endif
		if ( fd >= 0 ) {
			close( fd );
		}
	}
	if ( androidGameHandler ) {
		androidGameHandler( sig );      // the console's last lines, then quit
	}
	signal( sig, SIG_DFL );
	raise( sig );
}

void Sys_Android_InstallCrashHandler( void ( *gameHandler )( int ) ) {
	static const int sigs[] = { SIGSEGV, SIGBUS, SIGFPE, SIGILL, SIGABRT };
	static char altStack[128 * 1024];
	struct sigaction sa;
	stack_t ss;
	size_t i;

	androidGameHandler = gameHandler;
	Com_sprintf( androidCrashPath, sizeof( androidCrashPath ), "%s/crash-backtrace.txt", androidHome );
	memset( &ss, 0, sizeof( ss ) );
	ss.ss_sp = altStack;
	ss.ss_size = sizeof( altStack );
	sigaltstack( &ss, NULL );
	memset( &sa, 0, sizeof( sa ) );
	sa.sa_sigaction = Android_CrashHandler;
	sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
	sigemptyset( &sa.sa_mask );
	for ( i = 0; i < ARRAY_LEN( sigs ); i++ ) {
		sigaction( sigs[i], &sa, NULL );
	}
}

#endif // __ANDROID__
