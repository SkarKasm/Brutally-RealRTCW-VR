// Reads one file out of the game's pk3s (zip files) at run time: stored or deflated.
// Nothing is written anywhere; the data stays in memory.
#pragma once

namespace inflate_ {
struct Bits {
	const BYTE *p, *end; unsigned buf = 0; int n = 0; bool bad = false;
	unsigned get( int k ) {
		while ( n < k ) { if ( p >= end ) { bad = true; return 0; } buf |= (unsigned)*p++ << n; n += 8; }
		unsigned v = buf & ( ( 1u << k ) - 1 ); buf >>= k; n -= k; return v;
	}
};
struct Huff { unsigned short count[16], sym[320]; };
static void Build( Huff &h, const BYTE *len, int n ) {
	unsigned short offs[16];
	memset( h.count, 0, sizeof( h.count ) );
	for ( int i = 0; i < n; i++ ) h.count[len[i]]++;
	h.count[0] = 0; offs[1] = 0;
	for ( int i = 1; i < 15; i++ ) offs[i + 1] = offs[i] + h.count[i];
	for ( int i = 0; i < n; i++ ) if ( len[i] ) h.sym[offs[len[i]]++] = (unsigned short)i;
}
static int Decode( Bits &b, const Huff &h ) {
	int code = 0, first = 0, index = 0;
	for ( int len = 1; len < 16; len++ ) {
		code |= (int)b.get( 1 );
		int count = h.count[len];
		if ( code - count < first ) return h.sym[index + ( code - first )];
		index += count; first += count; first <<= 1; code <<= 1;
		if ( b.bad ) return -1;
	}
	return -1;
}
static bool Inflate( const BYTE *src, size_t srcLen, std::vector<BYTE> &out ) {
	static const unsigned short lbase[29] = { 3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258 };
	static const BYTE lext[29] = { 0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0 };
	static const unsigned short dbase[30] = { 1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577 };
	static const BYTE dext[30] = { 0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13 };
	Bits b; b.p = src; b.end = src + srcLen;
	int last;
	do {
		last = b.get( 1 );
		int type = b.get( 2 );
		if ( type == 0 ) {
			b.buf = 0; b.n = 0;
			if ( b.end - b.p < 4 ) return false;
			unsigned len = b.p[0] | ( b.p[1] << 8 ); b.p += 4;
			if ( (size_t)( b.end - b.p ) < len ) return false;
			out.insert( out.end(), b.p, b.p + len ); b.p += len;
			continue;
		}
		Huff lh, dh; BYTE lens[320];
		if ( type == 1 ) {
			int i = 0;
			for ( ; i < 144; i++ ) lens[i] = 8; for ( ; i < 256; i++ ) lens[i] = 9;
			for ( ; i < 280; i++ ) lens[i] = 7; for ( ; i < 288; i++ ) lens[i] = 8;
			Build( lh, lens, 288 );
			for ( i = 0; i < 30; i++ ) lens[i] = 5;
			Build( dh, lens, 30 );
		} else if ( type == 2 ) {
			int nlen = b.get( 5 ) + 257, ndist = b.get( 5 ) + 1, ncode = b.get( 4 ) + 4;
			static const BYTE order[19] = { 16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15 };
			BYTE cl[19] = { 0 };
			for ( int i = 0; i < ncode; i++ ) cl[order[i]] = (BYTE)b.get( 3 );
			Huff ch; Build( ch, cl, 19 );
			int i = 0;
			while ( i < nlen + ndist ) {
				int s = Decode( b, ch ); if ( s < 0 ) return false;
				if ( s < 16 ) lens[i++] = (BYTE)s;
				else {
					int rep, val = 0;
					if ( s == 16 ) { if ( !i ) return false; val = lens[i - 1]; rep = 3 + b.get( 2 ); }
					else if ( s == 17 ) rep = 3 + b.get( 3 ); else rep = 11 + b.get( 7 );
					if ( i + rep > nlen + ndist ) return false;
					while ( rep-- ) lens[i++] = (BYTE)val;
				}
			}
			Build( lh, lens, nlen ); Build( dh, lens + nlen, ndist );
		} else return false;
		for ( ;; ) {
			int s = Decode( b, lh ); if ( s < 0 ) return false;
			if ( s < 256 ) out.push_back( (BYTE)s );
			else if ( s == 256 ) break;
			else {
				s -= 257; if ( s >= 29 ) return false;
				size_t len = lbase[s] + b.get( lext[s] );
				int d = Decode( b, dh ); if ( d < 0 || d >= 30 ) return false;
				size_t dist = dbase[d] + b.get( dext[d] );
				if ( dist > out.size() ) return false;
				size_t from = out.size() - dist;
				for ( size_t k = 0; k < len; k++ ) out.push_back( out[from + k] );
			}
			if ( b.bad ) return false;
		}
	} while ( !last && !b.bad );
	return !b.bad;
}
}

static bool Pk3ExtractOne( const wstring &pk3, const char *name, std::vector<BYTE> &out ) {
	HANDLE f = CreateFileW( pk3.c_str(), GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL );
	if ( f == INVALID_HANDLE_VALUE ) return false;
	bool ok = false;
	LARGE_INTEGER size; GetFileSizeEx( f, &size );
	auto readAt = [&]( LONGLONG pos, void *dst, DWORD n ) {
		LARGE_INTEGER p; p.QuadPart = pos; DWORD got = 0;
		return SetFilePointerEx( f, p, NULL, FILE_BEGIN ) && ReadFile( f, dst, n, &got, NULL ) && got == n;
	};
	// end of central directory: in the last 64 KiB
	DWORD tailLen = (DWORD)( size.QuadPart < 65558 ? size.QuadPart : 65558 );
	std::vector<BYTE> tail( tailLen );
	if ( tailLen >= 22 && readAt( size.QuadPart - tailLen, tail.data(), tailLen ) ) {
		for ( int i = (int)tailLen - 22; i >= 0; i-- ) {
			if ( *(DWORD *)&tail[i] != 0x06054b50 ) continue;
			DWORD cdSize = *(DWORD *)&tail[i + 12], cdOff = *(DWORD *)&tail[i + 16];
			std::vector<BYTE> cd( cdSize );
			if ( !readAt( cdOff, cd.data(), cdSize ) ) break;
			size_t nl = strlen( name );
			for ( size_t p = 0; p + 46 <= cd.size(); ) {
				if ( *(DWORD *)&cd[p] != 0x02014b50 ) break;
				WORD method = *(WORD *)&cd[p + 10];
				DWORD csize = *(DWORD *)&cd[p + 20], usize = *(DWORD *)&cd[p + 24];
				WORD fnl = *(WORD *)&cd[p + 28], exl = *(WORD *)&cd[p + 30], cml = *(WORD *)&cd[p + 32];
				DWORD loff = *(DWORD *)&cd[p + 42];
				if ( fnl == nl && !_strnicmp( (const char *)&cd[p + 46], name, nl ) ) {
					BYTE lh[30];
					if ( readAt( loff, lh, 30 ) && *(DWORD *)lh == 0x04034b50 ) {
						LONGLONG data = loff + 30 + *(WORD *)&lh[26] + *(WORD *)&lh[28];
						std::vector<BYTE> comp( csize );
						if ( readAt( data, comp.data(), csize ) ) {
							if ( method == 0 ) { out.swap( comp ); ok = true; }
							else if ( method == 8 ) { out.reserve( usize ); ok = inflate_::Inflate( comp.data(), comp.size(), out ) && out.size() == usize; }
						}
					}
					break;
				}
				p += 46 + fnl + exl + cml;
			}
			break;
		}
	}
	CloseHandle( f );
	if ( !ok ) out.clear();
	return ok;
}
// Like the game: the pk3 that sorts last wins.
static bool Pk3Extract( const wstring &dir, const char *name, std::vector<BYTE> &out ) {
	std::vector<wstring> files;
	WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW( ( dir + L"\\*.pk3" ).c_str(), &fd );
	if ( h == INVALID_HANDLE_VALUE ) return false;
	do files.push_back( fd.cFileName ); while ( FindNextFileW( h, &fd ) );
	FindClose( h );
	std::sort( files.begin(), files.end(), []( const wstring &a, const wstring &b ) { return _wcsicmp( a.c_str(), b.c_str() ) > 0; } );
	for ( auto &f : files ) if ( Pk3ExtractOne( dir + L"\\" + f, name, out ) ) return true;
	return false;
}
