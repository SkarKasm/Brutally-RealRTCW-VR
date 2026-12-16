// RealRTCW-VR: ETC2 texture compression for the Quest (gl4es / GLES). A thin C wrapper
// around etcpak's encoder (BSD-3-Clause, LICENSE.txt in this folder).

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "ProcessRGB.hpp"

extern "C" {

// Size in bytes of an ETC2 image: RGB8 has 8 bytes a 4x4 block, RGBA8 (EAC alpha) 16.
int ETC2_ImageSize( int width, int height, int alpha ) {
	int bw = ( width + 3 ) / 4, bh = ( height + 3 ) / 4;
	return bw * bh * ( alpha ? 16 : 8 );
}

// Encodes RGBA bytes (width x height, any size) into out, ETC2_ImageSize bytes.
// Edges are padded to whole blocks by repeating the last row and column.
void ETC2_Encode( const unsigned char *rgba, int width, int height, int alpha, unsigned char *out ) {
	int pw = ( width + 3 ) & ~3, ph = ( height + 3 ) & ~3;
	uint32_t *buf = (uint32_t *)malloc( (size_t)pw * ph * 4 );
	int x, y;

	if ( !buf ) {
		memset( out, 0, ETC2_ImageSize( width, height, alpha ) );
		return;
	}
	// etcpak reads BGRA
	for ( y = 0; y < ph; y++ ) {
		const unsigned char *row = rgba + (size_t)( y < height ? y : height - 1 ) * width * 4;
		uint32_t *dst = buf + (size_t)y * pw;
		for ( x = 0; x < pw; x++ ) {
			const unsigned char *p = row + ( x < width ? x : width - 1 ) * 4;
			dst[x] = (uint32_t)p[2] | ( (uint32_t)p[1] << 8 ) | ( (uint32_t)p[0] << 16 ) | ( (uint32_t)p[3] << 24 );
		}
	}
	if ( alpha ) {
		CompressEtc2Rgba( buf, (uint64_t *)out, ( pw / 4 ) * ( ph / 4 ), pw, true );
	} else {
		CompressEtc2Rgb( buf, (uint64_t *)out, ( pw / 4 ) * ( ph / 4 ), pw, true );
	}
	free( buf );
}

}
