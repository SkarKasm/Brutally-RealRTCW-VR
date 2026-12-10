// Brutally RealRTCW VR launcher.
// A small native Windows program: no installer, no runtime, nothing written outside the mod's
// own "game" folder. Art and font are RealRTCW's own menu art, cropped from its pk3 files and
// built into the exe. It starts the game with exactly the command lines the old
// "Brutally RealRTCW VR.cmd" used.
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <objidl.h>
#include <mmsystem.h>
#include <gdiplus.h>
#include <string>
#include <vector>
#include <map>
#include <cmath>
#include <algorithm>
#include <cstdio>
#include "resource.h"

using namespace Gdiplus;
using std::wstring;

// ---------------------------------------------------------------- canvas
static const int CW = 1280, CH = 720;      // logical canvas, scaled to the window
static float g_scale = 1.0f;
static int g_winW = CW, g_winH = CH;
static HWND g_hwnd;

// ---------------------------------------------------------------- paths
static wstring g_root, g_game, g_rrtcw, g_coop, g_tdaWs;
static bool g_writable = true, g_tdaLinked = false;
static wstring g_extraArgs;   // anything given to the launcher goes on to the game

static bool Exists( const wstring &p ) { return GetFileAttributesW( p.c_str() ) != INVALID_FILE_ATTRIBUTES; }
static wstring Full( const wstring &p ) {
	wchar_t buf[MAX_PATH * 2];
	DWORD n = GetFullPathNameW( p.c_str(), MAX_PATH * 2, buf, NULL );
	wstring r = ( n && n < MAX_PATH * 2 ) ? wstring( buf ) : p;
	while ( r.size() > 3 && ( r.back() == L'\\' || r.back() == L'/' ) ) r.pop_back();
	return r;
}
static wstring Env( const wchar_t *name ) {
	wchar_t buf[4096];
	DWORD n = GetEnvironmentVariableW( name, buf, 4096 );
	return ( n && n < 4096 ) ? wstring( buf ) : wstring();
}

// Steam's own folder, then every library listed in its libraryfolders.vdf (as find_steam_folder.cmd)
static std::vector<wstring> SteamLibraries() {
	std::vector<wstring> libs;
	wchar_t buf[MAX_PATH * 2]; DWORD sz = sizeof( buf ), type = 0;
	wstring steam;
	if ( RegGetValueW( HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath", RRF_RT_REG_SZ, &type, buf, &sz ) == ERROR_SUCCESS )
		steam = buf;
	if ( steam.empty() ) steam = Env( L"ProgramFiles(x86)" ) + L"\\Steam";
	for ( auto &c : steam ) if ( c == L'/' ) c = L'\\';
	libs.push_back( steam );
	FILE *f = _wfopen( ( steam + L"\\steamapps\\libraryfolders.vdf" ).c_str(), L"rb" );
	if ( f ) {
		std::string all; char tmp[4096]; size_t n;
		while ( ( n = fread( tmp, 1, sizeof( tmp ), f ) ) > 0 ) all.append( tmp, n );
		fclose( f );
		size_t pos = 0;
		while ( ( pos = all.find( "\"path\"", pos ) ) != std::string::npos ) {
			pos += 6;
			size_t a = all.find( '"', pos ); if ( a == std::string::npos ) break;
			size_t b = a + 1; std::string v;
			while ( b < all.size() && all[b] != '"' ) {
				if ( all[b] == '\\' && b + 1 < all.size() ) { v += all[b + 1]; b += 2; } else v += all[b++];
			}
			pos = b + 1;
			int wn = MultiByteToWideChar( CP_UTF8, 0, v.c_str(), -1, NULL, 0 );
			wstring w( wn, 0 ); MultiByteToWideChar( CP_UTF8, 0, v.c_str(), -1, &w[0], wn );
			if ( !w.empty() && w.back() == 0 ) w.pop_back();
			libs.push_back( w );
		}
	}
	return libs;
}
static wstring FindInSteam( const wstring &sub, const wstring &mark ) {
	for ( auto &l : SteamLibraries() ) {
		wstring d = l + L"\\" + sub;
		if ( Exists( d + L"\\" + mark ) ) return Full( d );
	}
	return L"";
}
static wstring IniPath();
static wstring IniPathValue( const wchar_t *key ) {
	wchar_t buf[MAX_PATH * 2] = { 0 };
	GetPrivateProfileStringW( L"paths", key, L"", buf, MAX_PATH * 2, IniPath().c_str() );
	return buf;
}
static void FindGames() {
	// RealRTCW (find_realrtcw.cmd); game\launcher.ini [paths] realrtcw= / coop= / tda= go first
	g_rrtcw = IniPathValue( L"realrtcw" );
	if ( g_rrtcw.empty() ) g_rrtcw = Env( L"RRTCW" );
	if ( !g_rrtcw.empty() && !Exists( g_rrtcw + L"\\Main" ) ) g_rrtcw.clear();
	if ( g_rrtcw.empty() ) {
		for ( wstring d : { g_root, g_root + L"\\.." } ) {
			if ( Exists( d + L"\\Main\\z_realrtcw_models.pk3" ) ) { g_rrtcw = Full( d ); break; }
		}
	}
	if ( g_rrtcw.empty() ) g_rrtcw = FindInSteam( L"steamapps\\common\\RealRTCW", L"Main" );
	// co-op (find_coop.cmd)
	g_coop = IniPathValue( L"coop" );
	if ( g_coop.empty() ) g_coop = Env( L"COOP" );
	if ( !g_coop.empty() && !Exists( g_coop + L"\\coopmain" ) ) g_coop.clear();
	if ( g_coop.empty() ) g_coop = FindInSteam( L"steamapps\\common\\RealRTCW\\coop", L"coopmain" );
	if ( g_coop.empty() && !g_rrtcw.empty() && Exists( g_rrtcw + L"\\coop\\coopmain" ) ) g_coop = g_rrtcw + L"\\coop";
	// The Dark Army: Uprising (find_tda.cmd)
	g_tdaLinked = !g_rrtcw.empty() && Exists( g_rrtcw + L"\\TDA\\tda.pk3" );
	g_tdaWs = IniPathValue( L"tda" );
	if ( g_tdaWs.empty() ) g_tdaWs = Env( L"TDAWS" );
	if ( g_tdaWs.empty() && !g_rrtcw.empty() ) g_tdaWs = g_rrtcw + L"\\..\\..\\workshop\\content\\1379630\\2253494213";
	if ( !g_tdaWs.empty() ) g_tdaWs = Full( g_tdaWs );
	if ( !g_tdaWs.empty() && !Exists( g_tdaWs + L"\\tda.pk3" ) ) g_tdaWs.clear();
}
static void CheckWritable() {
	wchar_t name[64]; swprintf( name, 64, L"\\write_test_%u.tmp", GetTickCount() );
	wstring p = g_game + name;
	HANDLE h = CreateFileW( p.c_str(), GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_TEMPORARY, NULL );
	g_writable = h != INVALID_HANDLE_VALUE;
	if ( g_writable ) { CloseHandle( h ); DeleteFileW( p.c_str() ); }
}

// ---------------------------------------------------------------- settings (game\launcher.ini)
struct Setting { const wchar_t *key, *label, *cvar; std::vector<const wchar_t *> names, values; int pick; };
static std::vector<Setting> g_settings = {
	{ L"gore", L"Gore detail", L"vr_goreLite", { L"Keep", L"High", L"Medium", L"Low" }, { L"", L"0", L"1", L"2" }, 0 },
	{ L"turn", L"Turning", L"vr_snapTurn", { L"Keep", L"Snap 45", L"Snap 30", L"Smooth" }, { L"", L"45", L"30", L"0" }, 0 },
	{ L"stance", L"Play stance", L"vr_seated", { L"Keep", L"Standing", L"Seated" }, { L"", L"0", L"1" }, 0 },
	{ L"move", L"Moving", L"vr_teleport", { L"Keep", L"Thumbstick", L"Teleport" }, { L"", L"0", L"1" }, 0 },
	{ L"sights", L"Shots follow the sights", L"vr_sightShots", { L"Keep", L"On", L"Off" }, { L"", L"1", L"0" }, 0 },
	{ L"close", L"Close launcher when playing", NULL, { L"Yes", L"No" }, { L"1", L"0" }, 0 },
	{ L"music", L"Launcher music", NULL, { L"On", L"Off" }, { L"1", L"0" }, 0 },
};
static int g_vrMode = 0;   // 0 VR headset, 1 flatscreen
static int g_selected = 0;
static wstring IniPath() { return g_game + L"\\launcher.ini"; }
static void LoadIni() {
	wstring ini = IniPath();
	g_vrMode = GetPrivateProfileIntW( L"launcher", L"flatscreen", 0, ini.c_str() ) ? 1 : 0;
	g_selected = GetPrivateProfileIntW( L"launcher", L"selected", 0, ini.c_str() );
	for ( auto &s : g_settings ) {
		int v = GetPrivateProfileIntW( L"settings", s.key, 0, ini.c_str() );
		if ( v >= 0 && v < (int)s.names.size() ) s.pick = v;
	}
}
static void SaveIni() {
	if ( !g_writable ) return;
	wstring ini = IniPath(); wchar_t b[16];
	WritePrivateProfileStringW( L"launcher", L"flatscreen", g_vrMode ? L"1" : L"0", ini.c_str() );
	swprintf( b, 16, L"%d", g_selected ); WritePrivateProfileStringW( L"launcher", L"selected", b, ini.c_str() );
	for ( auto &s : g_settings ) { swprintf( b, 16, L"%d", s.pick ); WritePrivateProfileStringW( L"settings", s.key, b, ini.c_str() ); }
}
static const wchar_t *SettingValue( const wchar_t *key ) {
	for ( auto &s : g_settings ) if ( !wcscmp( s.key, key ) ) return s.values[s.pick];
	return L"";
}

// ---------------------------------------------------------------- resources
static Bitmap *LoadPng( int id ) {
	HRSRC r = FindResourceW( NULL, MAKEINTRESOURCEW( id ), (LPCWSTR)RT_RCDATA );
	if ( !r ) return NULL;
	HGLOBAL g = LoadResource( NULL, r );
	DWORD size = SizeofResource( NULL, r );
	IStream *s = SHCreateMemStream( (const BYTE *)LockResource( g ), size );
	if ( !s ) return NULL;
	Bitmap *tmp = Bitmap::FromStream( s );
	Bitmap *out = NULL;
	if ( tmp && tmp->GetLastStatus() == Ok ) {
		out = new Bitmap( tmp->GetWidth(), tmp->GetHeight(), PixelFormat32bppPARGB );
		Graphics gr( out ); gr.DrawImage( tmp, 0, 0, tmp->GetWidth(), tmp->GetHeight() );
	}
	delete tmp; s->Release();
	return out;
}
static const BYTE *ResData( int id, DWORD *size ) {
	HRSRC r = FindResourceW( NULL, MAKEINTRESOURCEW( id ), (LPCWSTR)RT_RCDATA );
	if ( !r ) return NULL;
	*size = SizeofResource( NULL, r );
	return (const BYTE *)LockResource( LoadResource( NULL, r ) );
}

// ---------------------------------------------------------------- RealRTCW's menu font
struct Glyph { int height, top, bottom, pitch, xSkip, w, h; float s, t, s2, t2; int handle; char shader[32]; };
static Glyph g_glyphs[256];
static Bitmap *g_fontAtlas;
static const int FONT_ATLAS_Y = 112;   // font.png is fontImage_0_24.tga cropped from this row
static void LoadFont() {
	DWORD n = 0; const BYTE *d = ResData( IDR_FONTDAT, &n );
	if ( d && n >= 256 * sizeof( Glyph ) ) memcpy( g_glyphs, d, sizeof( g_glyphs ) );
	g_fontAtlas = LoadPng( IDR_FONT );
}
static float TextWidth( const wstring &s, float size ) {
	float w = 0, k = size / 64.0f;
	for ( wchar_t c : s ) w += g_glyphs[c < 256 ? c : '?'].xSkip * k;
	return w;
}
// Strings are rendered once into a cache at the window's pixel scale.
struct TextKey { wstring s; int size; ARGB col; bool operator<( const TextKey &o ) const {
	if ( s != o.s ) return s < o.s; if ( size != o.size ) return size < o.size; return col < o.col; } };
static std::map<TextKey, Bitmap *> g_textCache;
static Bitmap *TextBitmap( const wstring &s, float size, Color col ) {
	TextKey key{ s, (int)( size * 10 ), col.GetValue() };
	auto it = g_textCache.find( key );
	if ( it != g_textCache.end() ) return it->second;
	float k = size / 64.0f * g_scale;
	int w = (int)ceilf( TextWidth( s, size ) * g_scale ) + 4, h = (int)ceilf( size * 1.45f * g_scale ) + 4;
	Bitmap *b = new Bitmap( w, h, PixelFormat32bppPARGB );
	{
		Graphics g( b );
		g.SetInterpolationMode( InterpolationModeHighQualityBicubic );
		g.SetPixelOffsetMode( PixelOffsetModeHighQuality );
		ColorMatrix cm = { { { col.GetR() / 255.f, 0, 0, 0, 0 }, { 0, col.GetG() / 255.f, 0, 0, 0 }, { 0, 0, col.GetB() / 255.f, 0, 0 },
			{ 0, 0, 0, col.GetA() / 255.f, 0 }, { 0, 0, 0, 0, 1 } } };
		ImageAttributes ia; ia.SetColorMatrix( &cm );
		float x = 2, base = 2 + 64 * k;
		float aw = 1024, ah = 1024;
		for ( wchar_t c : s ) {
			const Glyph &gl = g_glyphs[c < 256 ? c : '?'];
			if ( gl.w > 0 && g_fontAtlas ) {
				float sx = gl.s * aw, sy = gl.t * ah - FONT_ATLAS_Y, sw = ( gl.s2 - gl.s ) * aw, sh = ( gl.t2 - gl.t ) * ah;
				RectF dst( x, base - gl.top * k, gl.w * k, gl.h * k );
				g.DrawImage( g_fontAtlas, dst, sx, sy, sw, sh, UnitPixel, &ia );
			}
			x += gl.xSkip * k;
		}
	}
	g_textCache[key] = b;
	return b;
}
// align: 0 left, 1 centre, 2 right. y is the top of the line box.
static void Text( Graphics &g, const wstring &s, float x, float y, float size, Color col, int align = 0, bool shadow = true ) {
	float w = TextWidth( s, size );
	if ( align == 1 ) x -= w / 2; else if ( align == 2 ) x -= w;
	Matrix m; g.GetTransform( &m ); g.ResetTransform();
	if ( shadow ) {
		Bitmap *sb = TextBitmap( s, size, Color( (BYTE)( col.GetA() * 0.8f ), 0, 0, 0 ) );
		g.DrawImage( sb, (INT)( ( x + 1.5f ) * g_scale - 2 ), (INT)( ( y + 1.5f ) * g_scale - 2 ) );
	}
	Bitmap *b = TextBitmap( s, size, col );
	g.DrawImage( b, (INT)( x * g_scale - 2 ), (INT)( y * g_scale - 2 ) );
	g.SetTransform( &m );
}
static std::vector<wstring> Wrap( const wstring &s, float size, float width ) {
	std::vector<wstring> lines; wstring line, word;
	auto flush = [&]() {
		if ( word.empty() ) return;
		wstring t = line.empty() ? word : line + L" " + word;
		if ( !line.empty() && TextWidth( t, size ) > width ) { lines.push_back( line ); line = word; } else line = t;
		word.clear();
	};
	for ( size_t i = 0; i <= s.size(); i++ ) {
		wchar_t c = i < s.size() ? s[i] : L' ';
		if ( c == L'\n' ) { flush(); lines.push_back( line ); line.clear(); }
		else if ( c == L' ' ) flush();
		else word += c;
	}
	if ( !line.empty() ) lines.push_back( line );
	return lines;
}

// ---------------------------------------------------------------- menu
enum Act { A_SP, A_EE, A_ET, A_TDA, A_COOP, A_COOP_EE, A_HOST, A_HOST_EE, A_JOIN, A_SETTINGS, A_HANDS, A_HELP, A_QUIT };
enum Bg { BG_MAIN, BG_CASTLE, BG_CHATEAU, BG_CHURCH, BG_CRYPT, BG_ESCAPE, BG_FOREST, BG_MALTA, BG_VILLAGE, BG_XLABS, BG_COUNT };
struct Item { const wchar_t *section; const wchar_t *label; Act act; int bg; bool eeLogo; const wchar_t *title; const wchar_t *desc; const wchar_t *hint; };
static Item g_items[] = {
	{ L"SINGLE PLAYER", L"RealRTCW Campaign", A_SP, BG_ESCAPE, false, L"RealRTCW Campaign",
	  L"The Return to Castle Wolfenstein campaign as RealRTCW remade it, played in VR or on your monitor.", L"" },
	{ NULL, L"Cursed Sands", A_EE, BG_MAIN, true, L"Cursed Sands",
	  L"RealRTCW's Cursed Sands campaign.", L"" },
	{ NULL, L"Enemy Territory", A_ET, BG_VILLAGE, false, L"Enemy Territory",
	  L"RealRTCW's single player missions on Enemy Territory's maps.", L"" },
	{ NULL, L"The Dark Army: Uprising", A_TDA, BG_FOREST, false, L"The Dark Army: Uprising",
	  L"The campaign from RealRTCW's Steam Workshop. Subscribe to it on the Workshop and let Steam download it first.", L"" },
	{ L"CO-OP", L"Original Campaign Co-op", A_COOP, BG_CASTLE, false, L"Original Campaign Co-op",
	  L"The original RTCW campaign in RealRTCW's co-op mode. Both players pick this.",
	  L"In the game: HOST GAME, or JOIN FRIEND" },
	{ NULL, L"Cursed Sands Co-op", A_COOP_EE, BG_MAIN, true, L"Cursed Sands Co-op",
	  L"Cursed Sands in RealRTCW's co-op mode. Both players pick this.",
	  L"In the game: HOST GAME, or JOIN FRIEND" },
	{ NULL, L"Host RealRTCW Campaign", A_HOST, BG_CHURCH, false, L"Host the RealRTCW Campaign",
	  L"The single player campaign, cutscenes and all, with a Steam friend. There is no multiplayer menu in this mode.",
	  L"In the game: start a NEW GAME. Your friend then picks Join a Steam Friend in this launcher" },
	{ NULL, L"Host Cursed Sands Campaign", A_HOST_EE, BG_MAIN, true, L"Host the Cursed Sands Campaign",
	  L"The Cursed Sands single player campaign with a Steam friend.",
	  L"In the game: start a NEW GAME. Your friend then picks Join a Steam Friend in this launcher" },
	{ NULL, L"Join a Steam Friend", A_JOIN, BG_XLABS, false, L"Join a Steam Friend",
	  L"Joins a Steam friend who is hosting the RealRTCW or Cursed Sands campaign. Start it once your friend is in the game.",
	  L"Joins on its own through Steam" },
	{ L"MORE", L"Settings", A_SETTINGS, BG_CRYPT, false, L"Settings",
	  L"Gore detail, turning, stance and more, set each time the game starts.", L"" },
	{ NULL, L"Hand Editor", A_HANDS, BG_CHATEAU, false, L"Hand Editor",
	  L"Line up the VR hands on each gun. Opens in your browser and does not start the game.", L"" },
	{ NULL, L"How to Play Co-op", A_HELP, BG_MALTA, false, L"How to Play Co-op",
	  L"Step by step, for the host and the friend.", L"" },
	{ NULL, L"Quit", A_QUIT, BG_MAIN, false, L"Quit", L"", L"" },
};
static const int NITEMS = sizeof( g_items ) / sizeof( g_items[0] );
static RectF g_itemRect[NITEMS];
static float g_itemHover[NITEMS];   // 0..1, eased
static int g_hover = -1;
enum Panel { P_NONE, P_SETTINGS, P_HELP };
static Panel g_panel = P_NONE;
static float g_helpScroll = 0, g_helpMax = 0;
static wstring g_toast; static DWORD g_toastTime = 0;
static wstring g_error;            // shown in a red box until clicked

// hot spots
enum Hot { H_NONE = 0, H_ITEM, H_VR, H_FLAT, H_PLAY, H_MIN, H_CLOSE, H_ADMIN, H_SETTING, H_PANEL_CLOSE, H_ERROR };
static int g_hot = H_NONE, g_hotIndex = -1;
static RectF R_VR( 740, 614, 120, 40 ), R_FLAT( 860, 614, 120, 40 ), R_PLAY( 994, 602, 230, 62 );
static RectF R_MIN( 1186, 8, 40, 32 ), R_CLOSE( 1230, 8, 40, 32 ), R_ADMIN( 0, 0, 0, 0 ), R_PANEL( 600, 112, 624, 470 ), R_PANEL_CLOSE( 0, 0, 0, 0 );
static RectF R_SETTING[16];

// ---------------------------------------------------------------- art
static Bitmap *g_bgSrc[BG_COUNT], *g_bgScaled[BG_COUNT];
static Bitmap *g_logo, *g_eeLogo, *g_bar, *g_emblem;
static int g_bgCur = BG_MAIN, g_bgPrev = BG_MAIN; static float g_bgFade = 1;
static bool g_eeCur = false; static float g_eeAlpha = 0;

static void BuildScaled() {
	for ( int i = 0; i < BG_COUNT; i++ ) {
		delete g_bgScaled[i]; g_bgScaled[i] = NULL;
		if ( !g_bgSrc[i] ) continue;
		Bitmap *b = new Bitmap( g_winW, g_winH, PixelFormat32bppPARGB );
		Graphics g( b );
		g.SetInterpolationMode( InterpolationModeHighQualityBicubic );
		g.SetPixelOffsetMode( PixelOffsetModeHighQuality );
		float iw = (float)g_bgSrc[i]->GetWidth(), ih = (float)g_bgSrc[i]->GetHeight();
		float s = fmaxf( g_winW / iw, g_winH / ih );
		float dw = iw * s, dh = ih * s;
		g.DrawImage( g_bgSrc[i], RectF( ( g_winW - dw ) / 2, ( g_winH - dh ) / 2, dw, dh ) );
		g.ScaleTransform( g_scale, g_scale );
		if ( i != BG_MAIN ) {
			// level shots get the main menu's own look: dark on the left where the menu is
			LinearGradientBrush lb( PointF( -1, 0 ), PointF( 862, 0 ), Color( 250, 0, 0, 0 ), Color( 0, 0, 0, 0 ) );
			REAL pos[] = { 0.0f, 0.45f, 1.0f }; Color cols[] = { Color( 250, 0, 0, 0 ), Color( 200, 0, 0, 0 ), Color( 0, 0, 0, 0 ) };
			lb.SetInterpolationColors( cols, pos, 3 );
			g.FillRectangle( &lb, RectF( 0, 0, 860, CH ) );
			SolidBrush tint( Color( 40, 60, 20, 0 ) ); g.FillRectangle( &tint, RectF( 0, 0, CW, CH ) );
		}
		LinearGradientBrush bot( PointF( 0, 539 ), PointF( 0, 722 ), Color( 0, 0, 0, 0 ), Color( 230, 0, 0, 0 ) );
		g.FillRectangle( &bot, RectF( 0, 540, CW, 180 ) );
		LinearGradientBrush top( PointF( 0, -1 ), PointF( 0, 121 ), Color( 160, 0, 0, 0 ), Color( 0, 0, 0, 0 ) );
		g.FillRectangle( &top, RectF( 0, 0, CW, 120 ) );
		g_bgScaled[i] = b;
	}
	for ( auto &kv : g_textCache ) delete kv.second;
	g_textCache.clear();
}

// ---------------------------------------------------------------- embers
struct Ember { float x, y, vx, vy, life, max, size, phase; };
static std::vector<Ember> g_embers;
static float Rand() { return ( rand() & 0x7fff ) / 32767.0f; }
static void SpawnEmber( Ember &e, bool anywhere ) {
	e.x = 300 + Rand() * 1000; e.y = anywhere ? Rand() * CH : CH + 10;
	e.vx = -8 + Rand() * 16; e.vy = -( 14 + Rand() * 34 );
	e.max = 5 + Rand() * 9; e.life = anywhere ? Rand() * e.max : 0;
	e.size = 1.6f + Rand() * 2.8f; e.phase = Rand() * 6.28f;
}

// ---------------------------------------------------------------- music (RealRTCW's own menu theme, read from its pk3 at run time)
static bool g_musicPlaying = false;
static std::vector<BYTE> g_musicWav;
#include "pk3.h"
static volatile LONG g_musicState = 0;   // 0 not loaded, 1 loading, 2 ready, 3 not found
static DWORD WINAPI MusicLoad( LPVOID ) {
	std::vector<BYTE> wav;
	bool ok = !g_rrtcw.empty() && Pk3Extract( g_rrtcw + L"\\Main", "sound/music/l_theme.wav", wav );
	if ( ok ) g_musicWav.swap( wav );
	InterlockedExchange( &g_musicState, ok ? 2 : 3 );
	PostMessageW( g_hwnd, WM_APP + 1, 0, 0 );
	return 0;
}
static void MusicUpdate() {
	bool want = !wcscmp( SettingValue( L"music" ), L"1" );
	if ( want && !g_musicPlaying ) {
		if ( g_musicState == 0 ) {
			g_musicState = 1;
			HANDLE t = CreateThread( NULL, 0, MusicLoad, NULL, 0, NULL );
			if ( t ) CloseHandle( t ); else g_musicState = 3;
			return;
		}
		if ( g_musicState == 2 ) {
			PlaySoundW( (LPCWSTR)g_musicWav.data(), NULL, SND_MEMORY | SND_ASYNC | SND_LOOP | SND_NODEFAULT );
			g_musicPlaying = true;
		}
	} else if ( !want && g_musicPlaying ) {
		PlaySoundW( NULL, NULL, 0 ); g_musicPlaying = false;
	}
}

// ---------------------------------------------------------------- launching
static void Toast( const wstring &s ) { g_toast = s; g_toastTime = GetTickCount(); }
static wstring Q( const wstring &s ) { return L"\"" + s + L"\""; }
static bool RunHidden( const wstring &cmd ) {
	STARTUPINFOW si = { sizeof( si ) }; PROCESS_INFORMATION pi;
	wstring c = cmd;
	if ( !CreateProcessW( NULL, &c[0], NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi ) ) return false;
	WaitForSingleObject( pi.hProcess, 15000 );
	CloseHandle( pi.hThread ); CloseHandle( pi.hProcess );
	return true;
}
static bool LinkTda() {
	if ( g_tdaLinked ) return true;
	if ( g_tdaWs.empty() ) {
		g_error = L"The Dark Army: Uprising isn't downloaded. Subscribe to it on RealRTCW's Steam Workshop page and let Steam download it, then try again.";
		return false;
	}
	wstring link = g_rrtcw + L"\\TDA";
	if ( Exists( link ) ) RemoveDirectoryW( link.c_str() );   // only goes if it is empty
	RunHidden( L"cmd.exe /c mklink /J " + Q( link ) + L" " + Q( g_tdaWs ) );
	g_tdaLinked = Exists( link + L"\\tda.pk3" );
	if ( !g_tdaLinked ) g_error = L"Could not link The Dark Army: Uprising into " + link + L". Try running the launcher as administrator.";
	return g_tdaLinked;
}
static bool StartGame( bool coop, const wstring &args ) {
	wstring base = coop ? g_coop : g_rrtcw;
	if ( base.empty() ) {
		g_error = coop ? L"Could not find RealRTCW's co-op files. Install RealRTCW and its co-op mode from Steam."
		               : L"Could not find RealRTCW. Install RealRTCW from Steam, or put this mod in the RealRTCW folder.";
		return false;
	}
	wstring exe = g_game + ( coop ? L"\\RTCWCoop.x64.exe" : L"\\RealRTCW.x64.exe" );
	if ( !Exists( exe ) ) { g_error = L"Missing " + exe + L". Unzip the whole mod again."; return false; }
	// RealRTCW's dlls (and for co-op, its video dlls) come from its own folder, as in the old .cmd
	wstring path = Env( L"PATH" );
	wstring pre = coop ? Full( g_coop + L"\\.." ) + L";" + g_root + L";" : g_rrtcw + L";";
	SetEnvironmentVariableW( L"PATH", ( pre + path ).c_str() );
	wstring cmd = Q( exe ) + L" +set fs_basepath " + Q( base ) + L" +set fs_homepath " + Q( g_game );
	if ( g_vrMode == 1 ) cmd += L" +set vr_enable 0";
	for ( auto &s : g_settings )
		if ( s.cvar && s.values[s.pick][0] ) cmd += wstring( L" +set " ) + s.cvar + L" " + s.values[s.pick];
	cmd += L" " + args;
	if ( !g_extraArgs.empty() ) cmd += L" " + g_extraArgs;
	STARTUPINFOW si = { sizeof( si ) }; PROCESS_INFORMATION pi;
	BOOL ok = CreateProcessW( exe.c_str(), &cmd[0], NULL, NULL, FALSE, 0, NULL, g_game.c_str(), &si, &pi );
	SetEnvironmentVariableW( L"PATH", path.c_str() );
	if ( !ok ) { wchar_t b[64]; swprintf( b, 64, L" (Windows error %lu)", GetLastError() ); g_error = L"Could not start the game" + wstring( b ) + L"."; return false; }
	CloseHandle( pi.hThread ); CloseHandle( pi.hProcess );
	return true;
}
static void Play( int idx ) {
	if ( idx < 0 || idx >= NITEMS ) return;
	g_error.clear();
	bool ok = false;
	switch ( g_items[idx].act ) {
	case A_SP: ok = StartGame( false, L"" ); break;
	case A_EE: ok = StartGame( false, L"+set fs_game EE" ); break;
	case A_ET: ok = StartGame( false, L"+set fs_game ET" ); break;
	case A_TDA: ok = !g_rrtcw.empty() ? LinkTda() && StartGame( false, L"+set fs_game TDA" ) : StartGame( false, L"" ); break;
	case A_COOP: ok = StartGame( true, L"+set fs_game \"\"" ); break;
	case A_COOP_EE: ok = StartGame( true, L"+set fs_game EE" ); break;
	case A_HOST: ok = StartGame( false, L"+set g_spCoop 1" ); break;
	case A_HOST_EE: ok = StartGame( false, L"+set fs_game EE +set g_spCoop 1" ); break;
	case A_JOIN: ok = StartGame( false, L"+set g_spCoop 1 +steamjoin" ); break;
	default: return;
	}
	if ( !ok ) return;
	SaveIni();
	if ( !wcscmp( SettingValue( L"close" ), L"1" ) ) { PostMessageW( g_hwnd, WM_CLOSE, 0, 0 ); return; }
	Toast( L"Starting " + wstring( g_items[idx].title ) + ( g_vrMode ? L" on your monitor..." : L" in VR..." ) );
}
static void Activate( int idx ) {
	if ( idx < 0 || idx >= NITEMS ) return;
	switch ( g_items[idx].act ) {
	case A_SETTINGS: g_panel = g_panel == P_SETTINGS ? P_NONE : P_SETTINGS; break;
	case A_HELP: g_panel = g_panel == P_HELP ? P_NONE : P_HELP; g_helpScroll = 0; break;
	case A_QUIT: PostMessageW( g_hwnd, WM_CLOSE, 0, 0 ); break;
	case A_HANDS: {
		wstring p = g_game + L"\\tools\\hand-editor\\Start Hand Editor.cmd";
		if ( !Exists( p ) ) p = g_root + L"\\Start Hand Editor.cmd";
		if ( !Exists( p ) ) { g_error = L"The Hand Editor isn't in this copy of the mod."; break; }
		ShellExecuteW( g_hwnd, L"open", p.c_str(), NULL, Full( p + L"\\.." ).c_str(), SW_SHOWNORMAL );
		Toast( L"Opening the Hand Editor in your browser..." );
		break; }
	default:
		g_panel = P_NONE;
		if ( g_selected == idx ) Play( idx ); else g_selected = idx;
	}
}
static void RestartAsAdmin() {
	wchar_t self[MAX_PATH]; GetModuleFileNameW( NULL, self, MAX_PATH );
	if ( (INT_PTR)ShellExecuteW( NULL, L"runas", self, g_extraArgs.c_str(), g_root.c_str(), SW_SHOWNORMAL ) > 32 )
		PostMessageW( g_hwnd, WM_CLOSE, 0, 0 );
}

// ---------------------------------------------------------------- help text
static const wchar_t *HELP_TEXT =
	L"#BEFORE YOU START (BOTH PLAYERS)\n"
	L"1. Both of you own RealRTCW on Steam, are Steam friends, and keep Steam running.\n"
	L"2. Both of you install the same version of this mod into your RealRTCW folder.\n"
	L"3. VR and monitor players can play together in every co-op mode. Pick VR HEADSET or MONITOR for yourself, it doesn't have to match.\n"
	L"4. Never use the game's own ADDONS > Co-op: it can't host here and drops you back to the main menu.\n"
	L"\n"
	L"#ORIGINAL CAMPAIGN TOGETHER (RECOMMENDED)\n"
	L"Host: pick Original Campaign Co-op and press PLAY. In the game's main menu click HOST GAME, choose the level, then START GAME.\n"
	L"Friend: pick Original Campaign Co-op too and press PLAY. In the main menu click JOIN FRIEND. (Or right-click the host in Steam's friends list and choose Join Game once the game is running.)\n"
	L"Cursed Sands Co-op works the same way.\n"
	L"\n"
	L"#REALRTCW CAMPAIGN WITH CUTSCENES\n"
	L"Host: pick Host RealRTCW Campaign (or Host Cursed Sands Campaign) and press PLAY, then start a NEW GAME. There is no multiplayer menu in this mode.\n"
	L"Friend: once the host is in the game, pick Join a Steam Friend and press PLAY. It joins on its own through Steam.\n"
	L"\n"
	L"#IF SOMETHING GOES WRONG\n"
	L"A red bar about saving settings: click it to restart the launcher as administrator.\n"
	L"Could not find RealRTCW's co-op files: install RealRTCW's co-op mode from Steam.\n"
	L"Could not download ... autodownloading is disabled: you have different versions of the mod. Both install the same one.\n"
	L"The game crashes: send game\\crash_report.txt to the mod's author.";

// ---------------------------------------------------------------- drawing
static const Color RED( 255, 196, 22, 22 ), DARKRED( 255, 110, 8, 8 ), WHITE( 255, 236, 232, 226 ), GREY( 255, 150, 146, 140 ), DIM( 255, 100, 96, 92 );

static void DrawBar( Graphics &g, RectF r, float alpha ) {
	if ( !g_bar || alpha <= 0.01f ) return;
	ColorMatrix cm = { { { 1, 0, 0, 0, 0 }, { 0, 1, 0, 0, 0 }, { 0, 0, 1, 0, 0 }, { 0, 0, 0, alpha, 0 }, { 0, 0, 0, 0, 1 } } };
	ImageAttributes ia; ia.SetColorMatrix( &cm ); ia.SetWrapMode( WrapModeTileFlipXY );
	float bw = (float)g_bar->GetWidth(), bh = (float)g_bar->GetHeight();
	float split = 300;                      // left of here is plain bar, right of it the skull end
	float rw = ( bw - split ) * r.Height / bh;
	if ( rw > r.Width * 0.7f ) rw = r.Width * 0.7f;
	g.DrawImage( g_bar, RectF( r.X, r.Y, r.Width - rw + 1, r.Height ), 0, 0, split, bh, UnitPixel, &ia );
	g.DrawImage( g_bar, RectF( r.X + r.Width - rw, r.Y, rw, r.Height ), split, 0, bw - split, bh, UnitPixel, &ia );
}
static void DrawImageAlpha( Graphics &g, Image *img, RectF r, float alpha ) {
	ColorMatrix cm = { { { 1, 0, 0, 0, 0 }, { 0, 1, 0, 0, 0 }, { 0, 0, 1, 0, 0 }, { 0, 0, 0, alpha, 0 }, { 0, 0, 0, 0, 1 } } };
	ImageAttributes ia; ia.SetColorMatrix( &cm );
	g.DrawImage( img, r, 0, 0, (REAL)img->GetWidth(), (REAL)img->GetHeight(), UnitPixel, &ia );
}
static void Slant( Graphics &g, RectF r, float k, Brush *b ) {   // parallelogram, the game's menu shape
	PointF p[4] = { PointF( r.X + k, r.Y ), PointF( r.X + r.Width, r.Y ), PointF( r.X + r.Width - k, r.Y + r.Height ), PointF( r.X, r.Y + r.Height ) };
	g.FillPolygon( b, p, 4 );
}
static bool Found( Act a ) {
	switch ( a ) {
	case A_COOP: case A_COOP_EE: return !g_coop.empty();
	case A_TDA: return g_tdaLinked || !g_tdaWs.empty();
	case A_SETTINGS: case A_HANDS: case A_HELP: case A_QUIT: return true;
	default: return !g_rrtcw.empty();
	}
}

static void DrawScene( Graphics &g, DWORD now ) {
	g.ResetTransform();
	// background, cross-faded between level shots
	if ( g_bgScaled[g_bgPrev] ) g.DrawImage( g_bgScaled[g_bgPrev], 0, 0 );
	if ( g_bgFade < 1 && g_bgScaled[g_bgCur] ) {
		ColorMatrix cm = { { { 1, 0, 0, 0, 0 }, { 0, 1, 0, 0, 0 }, { 0, 0, 1, 0, 0 }, { 0, 0, 0, g_bgFade, 0 }, { 0, 0, 0, 0, 1 } } };
		ImageAttributes ia; ia.SetColorMatrix( &cm );
		g.DrawImage( g_bgScaled[g_bgCur], Rect( 0, 0, g_winW, g_winH ), 0, 0, g_winW, g_winH, UnitPixel, &ia );
	} else if ( g_bgScaled[g_bgCur] ) g.DrawImage( g_bgScaled[g_bgCur], 0, 0 );
	g.ScaleTransform( g_scale, g_scale );

	// embers rising from the bottom
	for ( auto &e : g_embers ) {
		float t = e.life / e.max, a = sinf( t * 3.14159f ) * ( 0.55f + 0.45f * sinf( now * 0.006f + e.phase ) );
		if ( a <= 0 ) continue;
		SolidBrush glow( Color( (BYTE)( 70 * a ), 255, 110, 20 ) );
		g.FillEllipse( &glow, e.x - e.size * 2.2f, e.y - e.size * 2.2f, e.size * 4.4f, e.size * 4.4f );
		SolidBrush core( Color( (BYTE)( 230 * a ), 255, 190, 90 ) );
		g.FillEllipse( &core, e.x - e.size / 2, e.y - e.size / 2, e.size, e.size );
	}

	// Cursed Sands logo over its entries
	if ( g_eeLogo && g_eeAlpha > 0.01f ) {
		float w = 500, h = w * g_eeLogo->GetHeight() / g_eeLogo->GetWidth();
		DrawImageAlpha( g, g_eeLogo, RectF( 1224 - w, 120, w, h ), g_eeAlpha );
	}

	// title: BRUTALLY / RealRTCW / VR
	Text( g, L"BRUTALLY", 58, 22, 22, RED );
	if ( g_logo ) {
		float w = 300, h = w * g_logo->GetHeight() / g_logo->GetWidth();
		g.DrawImage( g_logo, RectF( 56, 50, w, h ) );
		SolidBrush red( RED );
		Slant( g, RectF( 368, 50, 78, h ), 12, &red );
		Text( g, L"VR", 407, 50 + h / 2 - 22, 36, Color( 255, 255, 255, 255 ), 1, false );
	}

	// menu
	float y = 132;
	for ( int i = 0; i < NITEMS; i++ ) {
		const Item &it = g_items[i];
		if ( it.section ) {
			y += i ? 10 : 0;
			Text( g, it.section, 60, y, 15, GREY, 0, false );
			Pen line( Color( 160, 196, 22, 22 ), 1.5f );
			float tw = TextWidth( it.section, 15 );
			g.DrawLine( &line, 68 + tw, y + 12, 440.0f, y + 12 );
			y += 24;
		}
		RectF r( 46, y, 410, 34 );
		g_itemRect[i] = r;
		float hv = g_itemHover[i];
		bool sel = i == g_selected && it.act <= A_JOIN;
		if ( sel ) {
			SolidBrush s( Color( 120, 150, 10, 10 ) );
			Slant( g, RectF( r.X, r.Y + 2, r.Width, r.Height - 4 ), 10, &s );
			SolidBrush s2( RED ); g.FillRectangle( &s2, RectF( r.X - 6, r.Y + 3, 4, r.Height - 6 ) );
		}
		DrawBar( g, RectF( r.X - 4 + ( 1 - hv ) * -18, r.Y - 1, r.Width + 8, r.Height + 2 ), hv );
		bool ok = Found( it.act );
		BYTE c = (BYTE)( 236 - 226 * hv );
		Color tc = hv > 0.5f ? Color( 255, 12, 12, 12 ) : ( ok ? Color( 255, c, (BYTE)( 232 - 222 * hv ), (BYTE)( 226 - 216 * hv ) ) : DIM );
		Text( g, it.label, r.X + 18 + hv * 8, r.Y + 5, 21, tc, 0, hv < 0.5f );
		y += 34;
	}

	int show = g_hover >= 0 ? g_hover : g_selected;
	if ( g_panel == P_NONE && show >= 0 && show < NITEMS && g_items[show].act != A_QUIT ) {
		// info card
		const Item &it = g_items[show];
		std::vector<wstring> lines = Wrap( it.desc, 17, 440 );
		std::vector<wstring> hints = it.hint[0] ? Wrap( it.hint, 16, 440 ) : std::vector<wstring>();
		float h = 62 + lines.size() * 23 + ( hints.empty() ? 0 : 12 + hints.size() * 21 ) + ( !Found( it.act ) ? 30 : 0 );
		RectF card( 740, 576 - h, 484, h );
		SolidBrush bg( Color( 185, 8, 6, 6 ) ); g.FillRectangle( &bg, card );
		SolidBrush red( RED ); g.FillRectangle( &red, RectF( card.X, card.Y, card.Width, 3 ) );
		Text( g, it.title, card.X + 20, card.Y + 14, 26, WHITE );
		float ly = card.Y + 54;
		for ( auto &l : lines ) { Text( g, l, card.X + 20, ly, 17, GREY ); ly += 23; }
		if ( !hints.empty() ) { ly += 8; for ( auto &l : hints ) { Text( g, l, card.X + 20, ly, 16, Color( 255, 235, 72, 52 ) ); ly += 21; } ly += 4; }
		if ( !Found( it.act ) ) {
			const wchar_t *miss = it.act == A_COOP || it.act == A_COOP_EE ? L"Co-op mode not installed (Steam)"
			                    : it.act == A_TDA ? L"Not downloaded yet (Steam Workshop)" : L"RealRTCW wasn't found";
			Text( g, miss, card.X + 20, ly + 4, 17, Color( 255, 255, 120, 60 ) );
		}
	}

	if ( g_panel == P_SETTINGS || g_panel == P_HELP ) {
		SolidBrush bg( Color( 225, 8, 6, 6 ) ); g.FillRectangle( &bg, R_PANEL );
		SolidBrush red( RED ); g.FillRectangle( &red, RectF( R_PANEL.X, R_PANEL.Y, R_PANEL.Width, 3 ) );
		Text( g, g_panel == P_SETTINGS ? L"SETTINGS" : L"HOW TO PLAY CO-OP", R_PANEL.X + 24, R_PANEL.Y + 16, 30, WHITE );
		R_PANEL_CLOSE = RectF( R_PANEL.X + R_PANEL.Width - 50, R_PANEL.Y + 12, 40, 36 );
		Text( g, L"X", R_PANEL_CLOSE.X + 20, R_PANEL_CLOSE.Y + 2, 26, g_hot == H_PANEL_CLOSE ? RED : GREY, 1 );
		if ( g_panel == P_SETTINGS ) {
			float sy = R_PANEL.Y + 58;
			for ( auto &l : Wrap( L"Click a setting to change it. Keep leaves what you set inside the game alone.", 15, R_PANEL.Width - 60 ) ) {
				Text( g, l, R_PANEL.X + 24, sy, 15, GREY ); sy += 19;
			}
			sy += 10;
			for ( size_t i = 0; i < g_settings.size(); i++ ) {
				auto &s = g_settings[i];
				RectF r( R_PANEL.X + 16, sy, R_PANEL.Width - 32, 44 );
				R_SETTING[i] = r;
				bool hot = g_hot == H_SETTING && g_hotIndex == (int)i;
				if ( hot ) DrawBar( g, RectF( r.X, r.Y + 2, r.Width - 170, r.Height - 4 ), 1 );
				Text( g, s.label, r.X + 18, r.Y + 8, 22, hot ? Color( 255, 12, 12, 12 ) : WHITE, 0, !hot );
				wstring v = wstring( L"< " ) + s.names[s.pick] + L" >";
				Text( g, v, r.X + r.Width - 20, r.Y + 8, 22, hot ? WHITE : ( s.pick == 0 && s.cvar ? GREY : RED ), 2 );
				sy += 48;
			}
		} else {
			float hy = R_PANEL.Y + 66 - g_helpScroll;
			wstring all = HELP_TEXT; size_t a = 0;
			while ( a <= all.size() ) {
				size_t b = all.find( L'\n', a ); if ( b == wstring::npos ) b = all.size();
				wstring para = all.substr( a, b - a ); a = b + 1;
				if ( para.empty() ) { hy += 12; continue; }
				bool head = para[0] == L'#'; if ( head ) para = para.substr( 1 );
				float sz = head ? 18.f : 16.f;
				for ( auto &l : Wrap( para, sz, R_PANEL.Width - 64 ) ) {
					if ( hy >= R_PANEL.Y + 60 && hy + 22 <= R_PANEL.Y + R_PANEL.Height - 34 )
						Text( g, l, R_PANEL.X + 28, hy, sz, head ? RED : WHITE );
					hy += head ? 27 : 21;
				}
				hy += 3;
			}
			g_helpMax = fmaxf( 0, hy + g_helpScroll - ( R_PANEL.Y + R_PANEL.Height - 40 ) );
			if ( g_helpMax > 0 ) Text( g, g_helpScroll < g_helpMax - 1 ? L"scroll down for more" : L"scroll up", R_PANEL.X + R_PANEL.Width - 24, R_PANEL.Y + R_PANEL.Height - 26, 14, GREY, 2 );
		}
	}

	// VR / flatscreen
	Text( g, L"PLAY ON", R_VR.X + 4, R_VR.Y - 22, 14, GREY, 0, false );
	for ( int m = 0; m < 2; m++ ) {
		RectF r = m ? R_FLAT : R_VR;
		bool on = g_vrMode == m, hot = g_hot == ( m ? H_FLAT : H_VR );
		SolidBrush b( on ? RED : Color( hot ? 200 : 150, 30, 26, 24 ) );
		Slant( g, r, 10, &b );
		Text( g, m ? L"MONITOR" : L"VR HEADSET", r.X + r.Width / 2 + ( m ? 0 : 2 ), r.Y + 12, m ? 16.0f : 14.0f, on ? Color( 255, 255, 255, 255 ) : ( hot ? WHITE : GREY ), 1, false );
	}

	// PLAY
	{
		bool can = g_selected >= 0 && g_items[g_selected].act <= A_JOIN;
		bool hot = g_hot == H_PLAY;
		float pulse = 0.5f + 0.5f * sinf( now * 0.004f );
		if ( can ) {
			SolidBrush glow( Color( (BYTE)( 40 + 50 * pulse ), 220, 30, 20 ) );
			g.FillRectangle( &glow, RectF( R_PLAY.X - 6, R_PLAY.Y + 6, R_PLAY.Width + 12, R_PLAY.Height - 12 ) );
		}
		DrawBar( g, R_PLAY, can ? ( hot ? 1.0f : 0.92f ) : 0.35f );
		Text( g, L"PLAY", R_PLAY.X + 26 + ( hot ? 4 : 0 ), R_PLAY.Y + 12, 40, Color( 255, 14, 12, 12 ), 0, false );
	}

	// window buttons
	Text( g, L"_", R_MIN.X + 20, R_MIN.Y - 4, 24, g_hot == H_MIN ? WHITE : GREY, 1 );
	Text( g, L"X", R_CLOSE.X + 20, R_CLOSE.Y + 2, 24, g_hot == H_CLOSE ? RED : GREY, 1 );

	// status line
	{
		wstring st = !g_rrtcw.empty() ? L"RealRTCW: " + g_rrtcw : L"RealRTCW: not found";
		st += !g_coop.empty() ? L"     Co-op: installed" : L"     Co-op: not installed";
		Text( g, st, 58, 690, 14, DIM, 0, false );
		Text( g, L"December 10 build", 1224, 690, 14, DIM, 2, false );
	}

	// can't write: red bar
	if ( !g_writable ) {
		R_ADMIN = RectF( 470, 14, 700, 30 );
		SolidBrush b( g_hot == H_ADMIN ? Color( 240, 220, 30, 30 ) : Color( 220, 160, 14, 14 ) );
		Slant( g, R_ADMIN, 8, &b );
		Text( g, L"Windows won't let the game save here. Click to restart as administrator", R_ADMIN.X + R_ADMIN.Width / 2, R_ADMIN.Y + 6, 16, Color( 255, 255, 255, 255 ), 1, false );
	} else R_ADMIN = RectF( 0, 0, 0, 0 );

	// error box
	if ( !g_error.empty() ) {
		std::vector<wstring> lines = Wrap( g_error, 19, 560 );
		float h = 50 + lines.size() * 24;
		RectF r( ( CW - 620 ) / 2.0f, ( CH - h ) / 2, 620, h );
		SolidBrush shade( Color( 120, 0, 0, 0 ) ); g.FillRectangle( &shade, RectF( 0, 0, CW, CH ) );
		SolidBrush b( Color( 245, 20, 8, 8 ) ); g.FillRectangle( &b, r );
		Pen p( RED, 2 ); g.DrawRectangle( &p, r );
		float ly = r.Y + 16;
		for ( auto &l : lines ) { Text( g, l, r.X + 30, ly, 19, WHITE ); ly += 24; }
		Text( g, L"click to close", r.X + r.Width - 16, r.Y + r.Height - 22, 13, GREY, 2, false );
	}

	// toast
	if ( !g_toast.empty() ) {
		DWORD age = now - g_toastTime;
		if ( age > 4000 ) g_toast.clear();
		else {
			float a = age < 200 ? age / 200.f : ( age > 3500 ? ( 4000 - age ) / 500.f : 1 );
			float w = TextWidth( g_toast, 20 ) + 50;
			SolidBrush b( Color( (BYTE)( 220 * a ), 150, 12, 12 ) );
			Slant( g, RectF( ( CW - w ) / 2, 20, w, 36 ), 10, &b );
			Text( g, g_toast, CW / 2.0f, 27, 20, Color( (BYTE)( 255 * a ), 255, 255, 255 ), 1, false );
		}
	}

	// frame
	Pen frame( Color( 255, 90, 10, 10 ), 1.0f / g_scale );
	g.DrawRectangle( &frame, RectF( 0, 0, CW - 1.0f / g_scale, CH - 1.0f / g_scale ) );
}

// ---------------------------------------------------------------- input
static bool In( const RectF &r, float x, float y ) { return x >= r.X && y >= r.Y && x < r.X + r.Width && y < r.Y + r.Height; }
static void HitTest( float x, float y ) {
	g_hot = H_NONE; g_hotIndex = -1; g_hover = -1;
	if ( !g_error.empty() ) { g_hot = H_ERROR; return; }
	if ( In( R_MIN, x, y ) ) { g_hot = H_MIN; return; }
	if ( In( R_CLOSE, x, y ) ) { g_hot = H_CLOSE; return; }
	if ( In( R_ADMIN, x, y ) ) { g_hot = H_ADMIN; return; }
	if ( g_panel != P_NONE ) {
		if ( In( R_PANEL_CLOSE, x, y ) ) { g_hot = H_PANEL_CLOSE; return; }
		if ( g_panel == P_SETTINGS )
			for ( size_t i = 0; i < g_settings.size(); i++ ) if ( In( R_SETTING[i], x, y ) ) { g_hot = H_SETTING; g_hotIndex = (int)i; return; }
		if ( In( R_PANEL, x, y ) ) return;
	}
	for ( int i = 0; i < NITEMS; i++ ) if ( In( g_itemRect[i], x, y ) ) { g_hot = H_ITEM; g_hotIndex = i; g_hover = i; return; }
	if ( In( R_VR, x, y ) ) { g_hot = H_VR; return; }
	if ( In( R_FLAT, x, y ) ) { g_hot = H_FLAT; return; }
	if ( In( R_PLAY, x, y ) ) { g_hot = H_PLAY; return; }
}
static void Click( bool dbl ) {
	switch ( g_hot ) {
	case H_ERROR: g_error.clear(); break;
	case H_MIN: ShowWindow( g_hwnd, SW_MINIMIZE ); break;
	case H_CLOSE: PostMessageW( g_hwnd, WM_CLOSE, 0, 0 ); break;
	case H_ADMIN: RestartAsAdmin(); break;
	case H_PANEL_CLOSE: g_panel = P_NONE; break;
	case H_SETTING: { auto &s = g_settings[g_hotIndex]; s.pick = ( s.pick + 1 ) % (int)s.names.size(); SaveIni(); MusicUpdate(); break; }
	case H_ITEM:
		if ( dbl && g_items[g_hotIndex].act <= A_JOIN ) { g_selected = g_hotIndex; Play( g_selected ); }
		else Activate( g_hotIndex );
		SaveIni(); break;
	case H_VR: g_vrMode = 0; SaveIni(); break;
	case H_FLAT: g_vrMode = 1; SaveIni(); break;
	case H_PLAY: Play( g_selected ); break;
	}
}

// ---------------------------------------------------------------- window
static Bitmap *g_back;
static void Resize() {
	delete g_back; g_back = new Bitmap( g_winW, g_winH, PixelFormat32bppPARGB );
	BuildScaled();
}
static void Paint( HDC hdc ) {
	DWORD now = GetTickCount();
	{
		Graphics g( g_back );
		g.SetSmoothingMode( SmoothingModeAntiAlias );
		g.SetInterpolationMode( InterpolationModeHighQualityBilinear );
		g.SetPixelOffsetMode( PixelOffsetModeHalf );
		g.SetCompositingQuality( CompositingQualityHighSpeed );
		DrawScene( g, now );
	}
	Graphics screen( hdc );
	CachedBitmap cb( g_back, &screen );
	screen.DrawCachedBitmap( &cb, 0, 0 );
}
static void Tick( float dt ) {
	for ( auto &e : g_embers ) {
		e.life += dt; e.x += ( e.vx + sinf( e.life * 1.3f + e.phase ) * 10 ) * dt; e.y += e.vy * dt;
		if ( e.life > e.max || e.y < -10 ) SpawnEmber( e, false );
	}
	for ( int i = 0; i < NITEMS; i++ ) {
		float target = ( g_hover == i ) ? 1.f : 0.f;
		g_itemHover[i] += ( target - g_itemHover[i] ) * fminf( 1, dt * 14 );
	}
	int show = g_hover >= 0 ? g_hover : g_selected;
	if ( g_panel == P_SETTINGS ) show = 9; else if ( g_panel == P_HELP ) show = 11;
	int want = ( show >= 0 && show < NITEMS ) ? g_items[show].bg : BG_MAIN;
	if ( want != g_bgCur ) {
		if ( g_bgFade >= 1 ) g_bgPrev = g_bgCur;
		g_bgCur = want; g_bgFade = 0;
	}
	if ( g_bgFade < 1 ) { g_bgFade += dt * 3.2f; if ( g_bgFade >= 1 ) { g_bgFade = 1; g_bgPrev = g_bgCur; } }
	bool ee = show >= 0 && show < NITEMS && g_items[show].eeLogo && g_panel == P_NONE;
	g_eeAlpha += ( ( ee ? 1.f : 0.f ) - g_eeAlpha ) * fminf( 1, dt * 6 );
}
static LRESULT CALLBACK WndProc( HWND h, UINT msg, WPARAM wp, LPARAM lp ) {
	switch ( msg ) {
	case WM_NCHITTEST: {
		POINT p = { GET_X_LPARAM( lp ), GET_Y_LPARAM( lp ) }; ScreenToClient( h, &p );
		float x = p.x / g_scale, y = p.y / g_scale;
		HitTest( x, y );
		if ( g_hot == H_NONE && y < 120 && !( g_panel != P_NONE && In( R_PANEL, x, y ) ) ) return HTCAPTION;
		return HTCLIENT; }
	case WM_MOUSEMOVE: HitTest( GET_X_LPARAM( lp ) / g_scale, GET_Y_LPARAM( lp ) / g_scale );
		SetCursor( LoadCursor( NULL, g_hot ? IDC_HAND : IDC_ARROW ) );
		{ TRACKMOUSEEVENT t = { sizeof( t ), TME_LEAVE, h, 0 }; TrackMouseEvent( &t ); }
		return 0;
	case WM_MOUSELEAVE: g_hot = H_NONE; g_hover = -1; return 0;
	case WM_SETCURSOR: if ( LOWORD( lp ) == HTCLIENT ) { SetCursor( LoadCursor( NULL, g_hot ? IDC_HAND : IDC_ARROW ) ); return TRUE; } break;
	case WM_LBUTTONDOWN: HitTest( GET_X_LPARAM( lp ) / g_scale, GET_Y_LPARAM( lp ) / g_scale ); Click( false ); return 0;
	case WM_LBUTTONDBLCLK: HitTest( GET_X_LPARAM( lp ) / g_scale, GET_Y_LPARAM( lp ) / g_scale ); if ( g_hot == H_ITEM ) Click( true ); return 0;
	case WM_MOUSEWHEEL:
		if ( g_panel == P_HELP ) { g_helpScroll = fminf( g_helpMax, fmaxf( 0, g_helpScroll - GET_WHEEL_DELTA_WPARAM( wp ) / 120.f * 60 ) ); }
		return 0;
	case WM_KEYDOWN:
		if ( !g_error.empty() ) { g_error.clear(); return 0; }
		if ( wp == VK_ESCAPE ) { if ( g_panel != P_NONE ) g_panel = P_NONE; else PostMessageW( h, WM_CLOSE, 0, 0 ); }
		else if ( wp == VK_UP || wp == VK_DOWN ) {
			int n = g_selected;
			do { n = ( n + ( wp == VK_UP ? NITEMS - 1 : 1 ) ) % NITEMS; } while ( g_items[n].act > A_JOIN );
			g_selected = n; g_panel = P_NONE;
		}
		else if ( wp == VK_RETURN ) Play( g_selected );
		else if ( wp == 'V' ) g_vrMode = 0;
		else if ( wp == 'F' ) g_vrMode = 1;
		return 0;
	case WM_TIMER: {
		static DWORD last = GetTickCount(); DWORD now = GetTickCount();
		float dt = fminf( 0.1f, ( now - last ) / 1000.f ); last = now;
		Tick( dt );
		InvalidateRect( h, NULL, FALSE );
		return 0; }
	case WM_APP + 1: MusicUpdate(); return 0;
	case WM_ERASEBKGND: return 1;
	case WM_PAINT: { PAINTSTRUCT ps; HDC dc = BeginPaint( h, &ps ); Paint( dc ); EndPaint( h, &ps ); return 0; }
	case WM_DPICHANGED: {
		RECT *r = (RECT *)lp;
		g_scale = HIWORD( wp ) / 96.0f;
		g_winW = r->right - r->left; g_winH = r->bottom - r->top;
		g_scale = g_winW / (float)CW;
		SetWindowPos( h, NULL, r->left, r->top, g_winW, g_winH, SWP_NOZORDER | SWP_NOACTIVATE );
		Resize(); return 0; }
	case WM_CLOSE: SaveIni(); PlaySoundW( NULL, NULL, 0 ); DestroyWindow( h ); return 0;
	case WM_DESTROY: PostQuitMessage( 0 ); return 0;
	}
	return DefWindowProcW( h, msg, wp, lp );
}

int WINAPI wWinMain( HINSTANCE inst, HINSTANCE, LPWSTR cmdLine, int show ) {
	typedef BOOL( WINAPI * SetDpiCtx )( HANDLE );
	if ( auto f = (SetDpiCtx)GetProcAddress( GetModuleHandleW( L"user32.dll" ), "SetProcessDpiAwarenessContext" ) ) f( (HANDLE)-4 );
	else SetProcessDPIAware();
	srand( GetTickCount() );

	wchar_t self[MAX_PATH]; GetModuleFileNameW( NULL, self, MAX_PATH );
	g_root = Full( wstring( self ) + L"\\.." );
	g_game = g_root + L"\\game";
	g_extraArgs = cmdLine ? cmdLine : L"";

	ULONG_PTR tok; GdiplusStartupInput gsi; GdiplusStartup( &tok, &gsi, NULL );
	LoadFont();
	int ids[BG_COUNT] = { IDR_BG, IDR_LS_CASTLE, IDR_LS_CHATEAU, IDR_LS_CHURCH, IDR_LS_CRYPT, IDR_LS_ESCAPE, IDR_LS_FOREST, IDR_LS_MALTA, IDR_LS_VILLAGE, IDR_LS_XLABS };
	for ( int i = 0; i < BG_COUNT; i++ ) g_bgSrc[i] = LoadPng( ids[i] );
	g_logo = LoadPng( IDR_LOGO ); g_eeLogo = LoadPng( IDR_EELOGO ); g_bar = LoadPng( IDR_BAR ); g_emblem = LoadPng( IDR_EMBLEM );

	FindGames(); CheckWritable(); LoadIni();
	if ( g_selected < 0 || g_selected >= NITEMS || g_items[g_selected].act > A_JOIN ) g_selected = 0;
	g_embers.resize( 110 ); for ( auto &e : g_embers ) SpawnEmber( e, true );

	// size: 1280x720 at the monitor's scale, made smaller if the screen is
	RECT wa; SystemParametersInfoW( SPI_GETWORKAREA, 0, &wa, 0 );
	HDC sdc = GetDC( NULL ); float dpi = GetDeviceCaps( sdc, LOGPIXELSX ) / 96.0f; ReleaseDC( NULL, sdc );
	g_scale = dpi;
	float maxW = ( wa.right - wa.left ) * 0.92f, maxH = ( wa.bottom - wa.top ) * 0.92f;
	if ( CW * g_scale > maxW ) g_scale = maxW / CW;
	if ( CH * g_scale > maxH ) g_scale = maxH / CH;
	g_winW = (int)( CW * g_scale ); g_winH = (int)( CH * g_scale );

	WNDCLASSEXW wc = { sizeof( wc ) };
	wc.style = CS_DBLCLKS; wc.lpfnWndProc = WndProc; wc.hInstance = inst;
	wc.hIcon = LoadIconW( inst, MAKEINTRESOURCEW( IDI_APP ) ); wc.hIconSm = wc.hIcon;
	wc.hCursor = LoadCursor( NULL, IDC_ARROW ); wc.lpszClassName = L"BrutallyRealRTCWVRLauncher";
	RegisterClassExW( &wc );
	int x = wa.left + ( ( wa.right - wa.left ) - g_winW ) / 2, y = wa.top + ( ( wa.bottom - wa.top ) - g_winH ) / 2;
	g_hwnd = CreateWindowExW( WS_EX_APPWINDOW, wc.lpszClassName, L"Brutally RealRTCW VR", WS_POPUP | WS_MINIMIZEBOX | WS_SYSMENU,
		x, y, g_winW, g_winH, NULL, NULL, inst, NULL );
	Resize();
	ShowWindow( g_hwnd, show ); UpdateWindow( g_hwnd );
	SetTimer( g_hwnd, 1, 16, NULL );
	MusicUpdate();

	MSG m;
	while ( GetMessageW( &m, NULL, 0, 0 ) ) { TranslateMessage( &m ); DispatchMessageW( &m ); }
	GdiplusShutdown( tok );
	return 0;
}
