/*
===========================================================================

Return to Castle Wolfenstein single player GPL Source Code
Copyright (C) 1999-2010 id Software LLC, a ZeniMax Media company. 

This file is part of the Return to Castle Wolfenstein single player GPL Source Code (RTCW SP Source Code).  

RTCW SP Source Code is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

RTCW SP Source Code is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with RTCW SP Source Code.  If not, see <http://www.gnu.org/licenses/>.

In addition, the RTCW SP Source Code is also subject to certain additional terms. You should have received a copy of these additional terms immediately following the terms and conditions of the GNU General Public License which accompanied the RTCW SP Source Code.  If not, please request a copy in writing from id Software at the address below.

If you have questions concerning this license or the applicable additional terms, you may contact in writing id Software LLC, c/o ZeniMax Media Inc., Suite 120, Rockville, Maryland 20850 USA.

===========================================================================
*/


#include "tr_local.h"

/*

All bones should be an identity orientation to display the mesh exactly
as it is specified.

For all other frames, the bones represent the transformation from the
orientation of the bone in the base frame to the orientation in this
frame.

*/

//#define HIGH_PRECISION_BONES	// enable this for 32bit precision bones
//#define DBG_PROFILE_BONES

//-----------------------------------------------------------------------------
// Static Vars, ugly but easiest (and fastest) means of separating RB_SurfaceAnim
// and R_CalcBones

static float frontlerp, backlerp;
static float torsoFrontlerp, torsoBacklerp;
static int *triangles;
static glIndex_t *pIndexes;
static int indexes;
static int baseIndex, baseVertex, oldIndexes;
static int numVerts;
static mdsVertex_t     *v;
static mdsBoneFrame_t bones[MDS_MAX_BONES], rawBones[MDS_MAX_BONES], oldBones[MDS_MAX_BONES];
static char validBones[MDS_MAX_BONES];
static char newBones[ MDS_MAX_BONES ];
static mdsBoneFrame_t  *bonePtr, *bone, *parentBone;
static mdsBoneFrameCompressed_t    *cBonePtr, *cTBonePtr, *cOldBonePtr, *cOldTBonePtr, *cBoneList, *cOldBoneList, *cBoneListTorso, *cOldBoneListTorso;
static mdsBoneInfo_t   *boneInfo, *thisBoneInfo, *parentBoneInfo;
static mdsFrame_t      *frame, *torsoFrame;
static mdsFrame_t      *oldFrame, *oldTorsoFrame;
static int frameSize;
static short           *sh, *sh2;
static float           *pf;
static vec3_t angles, tangles, torsoParentOffset, torsoAxis[3], tmpAxis[3];
static float           *tempVert, *tempNormal;
static vec3_t vec, v2, dir;
static float diff, a1, a2;
static int render_count;
static float lodRadius, lodScale;
static int             *collapse_map, *pCollapseMap;
static int collapse[ MDS_MAX_VERTS ], *pCollapse;
static int p0, p1, p2;
static qboolean isTorso, fullTorso;
static vec4_t m1[4], m2[4];
//static  vec4_t m3[4], m4[4], tmp1[4], tmp2[4]; // TTimo: unused
static vec3_t t;
static refEntity_t lastBoneEntity;

static int totalrv, totalrt, totalv, totalt;    //----(SA)

//-----------------------------------------------------------------------------

static float RB_ProjectRadius( float r, vec3_t location ) {
	float pr;
	float dist;
	float c;
	vec3_t p;
	float projected[4];

	c = DotProduct( backEnd.viewParms.or.axis[0], backEnd.viewParms.or.origin );
	dist = DotProduct( backEnd.viewParms.or.axis[0], location ) - c;

	if ( dist <= 0 ) {
		return 0;
	}

	p[0] = 0;
	p[1] = fabs( r );
	p[2] = -dist;

	projected[0] = p[0] * backEnd.viewParms.projectionMatrix[0] +
				   p[1] * backEnd.viewParms.projectionMatrix[4] +
				   p[2] * backEnd.viewParms.projectionMatrix[8] +
				   backEnd.viewParms.projectionMatrix[12];

	projected[1] = p[0] * backEnd.viewParms.projectionMatrix[1] +
				   p[1] * backEnd.viewParms.projectionMatrix[5] +
				   p[2] * backEnd.viewParms.projectionMatrix[9] +
				   backEnd.viewParms.projectionMatrix[13];

	projected[2] = p[0] * backEnd.viewParms.projectionMatrix[2] +
				   p[1] * backEnd.viewParms.projectionMatrix[6] +
				   p[2] * backEnd.viewParms.projectionMatrix[10] +
				   backEnd.viewParms.projectionMatrix[14];

	projected[3] = p[0] * backEnd.viewParms.projectionMatrix[3] +
				   p[1] * backEnd.viewParms.projectionMatrix[7] +
				   p[2] * backEnd.viewParms.projectionMatrix[11] +
				   backEnd.viewParms.projectionMatrix[15];


	pr = projected[1] / projected[3];

	if ( pr > 1.0f ) {
		pr = 1.0f;
	}

	return pr;
}

/*
=============
R_CullModel
=============
*/
static int R_CullModel( mdsHeader_t *header, trRefEntity_t *ent ) {
	vec3_t bounds[2];
	mdsFrame_t  *oldFrame, *newFrame;
	int i, frameSize;
	qboolean cullSphere;
	float radScale;

	cullSphere = qtrue;

	frameSize = (int) ( sizeof( mdsFrame_t ) - sizeof( mdsBoneFrameCompressed_t ) + header->numBones * sizeof( mdsBoneFrameCompressed_t ) );

	// compute frame pointers
	newFrame = ( mdsFrame_t * )( ( byte * ) header + header->ofsFrames + ent->e.frame * frameSize );
	oldFrame = ( mdsFrame_t * )( ( byte * ) header + header->ofsFrames + ent->e.oldframe * frameSize );

	radScale = 1.0f;

	// RealRTCW-VR: a ragdoll's bones are not where the animation frame puts them, so the
	// frame's sphere and box can sit away from the body (a corpse lying at your feet was
	// culled when you looked straight down at it, all but the head, which is an md3 on its
	// tag). Cull against a box round the bones the ragdoll actually draws instead.
	if ( ent->e.ragdollBones && ent->e.ragdollMagic == RAGDOLL_MAGIC && header->numBones > 0 ) {
		const float pad = 24.0f;    // flesh round the bones, hands, feet, the neck
		const float *b;

		b = ent->e.ragdollBones;
		VectorCopy( b + 9, bounds[0] );
		VectorCopy( b + 9, bounds[1] );
		for ( i = 1; i < header->numBones; i++ ) {
			b = ent->e.ragdollBones + i * 12;
			AddPointToBounds( b + 9, bounds[0], bounds[1] );
		}
		for ( i = 0; i < 3; i++ ) {
			bounds[0][i] -= pad;
			bounds[1][i] += pad;
		}

		switch ( R_CullLocalBox( bounds ) )
		{
		case CULL_IN:
			tr.pc.c_box_cull_md3_in++;
			return CULL_IN;
		case CULL_CLIP:
			tr.pc.c_box_cull_md3_clip++;
			return CULL_CLIP;
		case CULL_OUT:
		default:
			tr.pc.c_box_cull_md3_out++;
			return CULL_OUT;
		}
	}

	if ( ent->e.nonNormalizedAxes ) {
		cullSphere = qfalse;    // by defalut, cull bounding sphere ONLY if this is not an upscaled entity

		// but allow the radius to be scaled if specified
//		if(ent->e.reFlags & REFLAG_SCALEDSPHERECULL) {
//			cullSphere = qtrue;
//			radScale = ent->e.radius;
//		}
	}

	if ( cullSphere ) {
		if ( ent->e.frame == ent->e.oldframe ) {
			switch ( R_CullLocalPointAndRadius( newFrame->localOrigin, newFrame->radius * radScale ) )
			{
			case CULL_OUT:
				tr.pc.c_sphere_cull_md3_out++;
				return CULL_OUT;

			case CULL_IN:
				tr.pc.c_sphere_cull_md3_in++;
				return CULL_IN;

			case CULL_CLIP:
				tr.pc.c_sphere_cull_md3_clip++;
				break;
			}
		} else
		{
			int sphereCull, sphereCullB;

			sphereCull  = R_CullLocalPointAndRadius( newFrame->localOrigin, newFrame->radius * radScale );
			if ( newFrame == oldFrame ) {
				sphereCullB = sphereCull;
			} else {
				sphereCullB = R_CullLocalPointAndRadius( oldFrame->localOrigin, oldFrame->radius * radScale );
			}

			if ( sphereCull == sphereCullB ) {
				if ( sphereCull == CULL_OUT ) {
					tr.pc.c_sphere_cull_md3_out++;
					return CULL_OUT;
				} else if ( sphereCull == CULL_IN )   {
					tr.pc.c_sphere_cull_md3_in++;
					return CULL_IN;
				} else
				{
					tr.pc.c_sphere_cull_md3_clip++;
				}
			}
		}
	}

	// calculate a bounding box in the current coordinate system
	for ( i = 0 ; i < 3 ; i++ ) {
		bounds[0][i] = oldFrame->bounds[0][i] < newFrame->bounds[0][i] ? oldFrame->bounds[0][i] : newFrame->bounds[0][i];
		bounds[1][i] = oldFrame->bounds[1][i] > newFrame->bounds[1][i] ? oldFrame->bounds[1][i] : newFrame->bounds[1][i];

		bounds[0][i] *= radScale;   //----(SA)	added
		bounds[1][i] *= radScale;   //----(SA)	added
	}

	switch ( R_CullLocalBox( bounds ) )
	{
	case CULL_IN:
		tr.pc.c_box_cull_md3_in++;
		return CULL_IN;
	case CULL_CLIP:
		tr.pc.c_box_cull_md3_clip++;
		return CULL_CLIP;
	case CULL_OUT:
	default:
		tr.pc.c_box_cull_md3_out++;
		return CULL_OUT;
	}
}

/*
=================
RB_CalcMDSLod

=================
*/
float RB_CalcMDSLod( refEntity_t *refent, vec3_t origin, float radius, float modelBias, float modelScale ) {
	float flod, lodScale;
	float projectedRadius;

	if ( refent->reFlags & REFLAG_FULL_LOD ) {
		return 1.0f;
	}

	// compute projected bounding sphere and use that as a criteria for selecting LOD

	projectedRadius = RB_ProjectRadius( radius, origin );
	if ( projectedRadius != 0 ) {

//		ri.Printf (PRINT_ALL, "projected radius: %f\n", projectedRadius);

		lodScale = r_lodscale->value;   // fudge factor since MDS uses a much smoother method of LOD
		flod = projectedRadius * lodScale * modelScale;
	} else
	{
		// object intersects near view plane, e.g. view weapon
		flod = 1.0f;
	}

	if ( refent->reFlags & REFLAG_FORCE_LOD ) {
		flod *= 0.5;
	}
//----(SA)	like reflag_force_lod, but separate for the moment
	if ( refent->reFlags & REFLAG_DEAD_LOD ) {
		flod *= 0.8;
	}

	flod -= 0.25 * ( r_lodbias->value ) + modelBias;

	if ( flod < 0.0 ) {
		flod = 0.0;
	} else if ( flod > 1.0f ) {
		flod = 1.0f;
	}

	return flod;
}

/*
=================
R_ComputeFogNum

=================
*/
static int R_ComputeFogNum( mdsHeader_t *header, trRefEntity_t *ent ) {
	int i, j;
	fog_t           *fog;
	mdsFrame_t      *mdsFrame;
	vec3_t localOrigin;

	if ( tr.refdef.rdflags & RDF_NOWORLDMODEL ) {
		return 0;
	}

	// FIXME: non-normalized axis issues
	mdsFrame = ( mdsFrame_t * )( ( byte * ) header + header->ofsFrames + ( sizeof( mdsFrame_t ) + sizeof( mdsBoneFrameCompressed_t ) * ( header->numBones - 1 ) ) * ent->e.frame );
	VectorAdd( ent->e.origin, mdsFrame->localOrigin, localOrigin );
	for ( i = 1 ; i < tr.world->numfogs ; i++ ) {
		fog = &tr.world->fogs[i];
		for ( j = 0 ; j < 3 ; j++ ) {
			if ( localOrigin[j] - mdsFrame->radius >= fog->bounds[1][j] ) {
				break;
			}
			if ( localOrigin[j] + mdsFrame->radius <= fog->bounds[0][j] ) {
				break;
			}
		}
		if ( j == 3 ) {
			return i;
		}
	}

	return 0;
}

/*
==============
R_AddAnimSurfaces
==============
*/
void R_AddAnimSurfaces( trRefEntity_t *ent ) {
	mdsHeader_t     *header;
	mdsSurface_t    *surface;
	shader_t        *shader = 0;
	int i, fogNum, cull;
	qboolean personalModel;

	// don't add third_person objects if not in a portal
	personalModel = ( ent->e.renderfx & RF_THIRD_PERSON ) && !tr.viewParms.isPortal;

	header = tr.currentModel->mds;

	// RealRTCW-VR: frames the model doesn't have, drawn as its first (R_CalcBones)
	if ( header->numFrames > 0 ) {
		if ( ent->e.frame < 0 || ent->e.frame >= header->numFrames ) ent->e.frame = 0;
		if ( ent->e.oldframe < 0 || ent->e.oldframe >= header->numFrames ) ent->e.oldframe = 0;
		if ( ent->e.torsoFrame < 0 || ent->e.torsoFrame >= header->numFrames ) ent->e.torsoFrame = 0;
		if ( ent->e.oldTorsoFrame < 0 || ent->e.oldTorsoFrame >= header->numFrames ) ent->e.oldTorsoFrame = 0;
	}

	//
	// cull the entire model if merged bounding box of both frames
	// is outside the view frustum.
	//
	cull = R_CullModel( header, ent );
	if ( cull == CULL_OUT ) {
		return;
	}

	//
	// set up lighting now that we know we aren't culled
	//
	if ( !personalModel || r_shadows->integer > 1 ) {
		R_SetupEntityLighting( &tr.refdef, ent );
	}

	//
	// see if we are in a fog volume
	//
	fogNum = R_ComputeFogNum( header, ent );

	surface = ( mdsSurface_t * )( (byte *)header + header->ofsSurfaces );
	for ( i = 0 ; i < header->numSurfaces ; i++ ) {
		int j;

//----(SA)	blink will change to be an overlay rather than replacing the head texture.
//		think of it like batman's mask.  the polygons that have eye texture are duplicated
//		and the 'lids' rendered with polygonoffset over the top of the open eyes.  this gives
//		minimal overdraw/alpha blending/texture use without breaking the model and causing seams
		if ( !Q_stricmp( surface->name, "h_blink" ) ) {
			if ( !( ent->e.renderfx & RF_BLINK ) ) {
				surface = ( mdsSurface_t * )( (byte *)surface + surface->ofsEnd );
				continue;
			}
		}

		// RealRTCW-VR: a VR player's own body: the tracked hands are drawn instead
		if ( ( ent->e.renderfx & RF_VR_NOHANDS ) && R_VR_IsHandSurface( surface->name ) ) {
			surface = ( mdsSurface_t * )( (byte *)surface + surface->ofsEnd );
			continue;
		}
//----(SA)	end


		if ( ent->e.customShader ) {
			shader = R_GetShaderByHandle( ent->e.customShader );
		} else if ( ent->e.customSkin > 0 && ent->e.customSkin < tr.numSkins ) {
			skin_t *skin;

			skin = R_GetSkinByHandle( ent->e.customSkin );

			// match the surface name to something in the skin file
			shader = tr.defaultShader;
			for ( j = 0 ; j < skin->numSurfaces ; j++ ) {
				// the names have both been lowercased
				if ( !strcmp( skin->surfaces[j].name, surface->name ) ) {
					shader = skin->surfaces[j].shader;
					break;
				}
			}

			if ( shader == tr.defaultShader ) {
				ri.Printf( PRINT_DEVELOPER, "WARNING: no shader for surface %s in skin %s\n", surface->name, skin->name );
			} else if ( shader->defaultShader )     {
				ri.Printf( PRINT_DEVELOPER, "WARNING: shader %s in skin %s not found\n", shader->name, skin->name );
			}
		} else {
			shader = R_GetShaderByHandle( surface->shaderIndex );
		}

		// don't add third_person objects if not viewing through a portal
		if ( !personalModel ) {
			// GR - always tessellate these objects
			R_AddDrawSurf( (void *)surface, shader, fogNum, qfalse, ATI_TESS_TRUFORM );
		}

		surface = ( mdsSurface_t * )( (byte *)surface + surface->ofsEnd );
	}
}

static ID_INLINE void LocalMatrixTransformVector( vec3_t in, vec3_t mat[ 3 ], vec3_t out ) {
	out[ 0 ] = in[ 0 ] * mat[ 0 ][ 0 ] + in[ 1 ] * mat[ 0 ][ 1 ] + in[ 2 ] * mat[ 0 ][ 2 ];
	out[ 1 ] = in[ 0 ] * mat[ 1 ][ 0 ] + in[ 1 ] * mat[ 1 ][ 1 ] + in[ 2 ] * mat[ 1 ][ 2 ];
	out[ 2 ] = in[ 0 ] * mat[ 2 ][ 0 ] + in[ 1 ] * mat[ 2 ][ 1 ] + in[ 2 ] * mat[ 2 ][ 2 ];
}

static ID_INLINE void LocalScaledMatrixTransformVector( vec3_t in, float s, vec3_t mat[ 3 ], vec3_t out ) {
	out[ 0 ] = ( 1.0f - s ) * in[ 0 ] + s * ( in[ 0 ] * mat[ 0 ][ 0 ] + in[ 1 ] * mat[ 0 ][ 1 ] + in[ 2 ] * mat[ 0 ][ 2 ] );
	out[ 1 ] = ( 1.0f - s ) * in[ 1 ] + s * ( in[ 0 ] * mat[ 1 ][ 0 ] + in[ 1 ] * mat[ 1 ][ 1 ] + in[ 2 ] * mat[ 1 ][ 2 ] );
	out[ 2 ] = ( 1.0f - s ) * in[ 2 ] + s * ( in[ 0 ] * mat[ 2 ][ 0 ] + in[ 1 ] * mat[ 2 ][ 1 ] + in[ 2 ] * mat[ 2 ][ 2 ] );
}

static ID_INLINE void LocalAddScaledMatrixTransformVectorTranslate( vec3_t in, float s, vec3_t mat[ 3 ], vec3_t tr, vec3_t out ) {
	out[ 0 ] += s * ( in[ 0 ] * mat[ 0 ][ 0 ] + in[ 1 ] * mat[ 0 ][ 1 ] + in[ 2 ] * mat[ 0 ][ 2 ] + tr[ 0 ] );
	out[ 1 ] += s * ( in[ 0 ] * mat[ 1 ][ 0 ] + in[ 1 ] * mat[ 1 ][ 1 ] + in[ 2 ] * mat[ 1 ][ 2 ] + tr[ 1 ] );
	out[ 2 ] += s * ( in[ 0 ] * mat[ 2 ][ 0 ] + in[ 1 ] * mat[ 2 ][ 1 ] + in[ 2 ] * mat[ 2 ][ 2 ] + tr[ 2 ] );
}

static float LAVangle;
//static float		sr; // TTimo: unused
static float sp, sy;
//static float    cr; // TTimo: unused
static float cp, cy;

static ID_INLINE void LocalAngleVector( vec3_t angles, vec3_t forward ) {
	LAVangle = angles[YAW] * ( M_PI * 2 / 360 );
	sy = sin( LAVangle );
	cy = cos( LAVangle );
	LAVangle = angles[PITCH] * ( M_PI * 2 / 360 );
	sp = sin( LAVangle );
	cp = cos( LAVangle );

	forward[0] = cp * cy;
	forward[1] = cp * sy;
	forward[2] = -sp;
}

static ID_INLINE void LocalVectorMA( vec3_t org, float dist, vec3_t vec, vec3_t out ) {
	out[0] = org[0] + dist * vec[0];
	out[1] = org[1] + dist * vec[1];
	out[2] = org[2] + dist * vec[2];
}

#define ANGLES_SHORT_TO_FLOAT( pf, sh )     { *( pf++ ) = SHORT2ANGLE( *( sh++ ) ); *( pf++ ) = SHORT2ANGLE( *( sh++ ) ); *( pf++ ) = SHORT2ANGLE( *( sh++ ) ); }

static ID_INLINE void SLerp_Normal( vec3_t from, vec3_t to, float tt, vec3_t out ) {
	float ft = 1.0 - tt;

	out[0] = from[0] * ft + to[0] * tt;
	out[1] = from[1] * ft + to[1] * tt;
	out[2] = from[2] * ft + to[2] * tt;

	VectorNormalize( out );
}

/*
===============================================================================

4x4 Matrices

===============================================================================
*/

// TTimo: const vec_t ** would require explicit casts for ANSI C conformance
// see unix/const-arg.c in Wolf MP source
static ID_INLINE void Matrix4MultiplyInto3x3AndTranslation( /*const*/ vec4_t a[4], /*const*/ vec4_t b[4], vec3_t dst[3], vec3_t t ) {
	dst[0][0] = a[0][0] * b[0][0] + a[0][1] * b[1][0] + a[0][2] * b[2][0] + a[0][3] * b[3][0];
	dst[0][1] = a[0][0] * b[0][1] + a[0][1] * b[1][1] + a[0][2] * b[2][1] + a[0][3] * b[3][1];
	dst[0][2] = a[0][0] * b[0][2] + a[0][1] * b[1][2] + a[0][2] * b[2][2] + a[0][3] * b[3][2];
	t[0]      = a[0][0] * b[0][3] + a[0][1] * b[1][3] + a[0][2] * b[2][3] + a[0][3] * b[3][3];

	dst[1][0] = a[1][0] * b[0][0] + a[1][1] * b[1][0] + a[1][2] * b[2][0] + a[1][3] * b[3][0];
	dst[1][1] = a[1][0] * b[0][1] + a[1][1] * b[1][1] + a[1][2] * b[2][1] + a[1][3] * b[3][1];
	dst[1][2] = a[1][0] * b[0][2] + a[1][1] * b[1][2] + a[1][2] * b[2][2] + a[1][3] * b[3][2];
	t[1]      = a[1][0] * b[0][3] + a[1][1] * b[1][3] + a[1][2] * b[2][3] + a[1][3] * b[3][3];

	dst[2][0] = a[2][0] * b[0][0] + a[2][1] * b[1][0] + a[2][2] * b[2][0] + a[2][3] * b[3][0];
	dst[2][1] = a[2][0] * b[0][1] + a[2][1] * b[1][1] + a[2][2] * b[2][1] + a[2][3] * b[3][1];
	dst[2][2] = a[2][0] * b[0][2] + a[2][1] * b[1][2] + a[2][2] * b[2][2] + a[2][3] * b[3][2];
	t[2]      = a[2][0] * b[0][3] + a[2][1] * b[1][3] + a[2][2] * b[2][3] + a[2][3] * b[3][3];
}

// can put an axis rotation followed by a translation directly into one matrix
// TTimo: const vec_t ** would require explicit casts for ANSI C conformance
// see unix/const-arg.c in Wolf MP source
static ID_INLINE void Matrix4FromAxisPlusTranslation( /*const*/ vec3_t axis[3], const vec3_t t, vec4_t dst[4] ) {
	int i, j;
	for ( i = 0; i < 3; i++ ) {
		for ( j = 0; j < 3; j++ ) {
			dst[i][j] = axis[i][j];
		}
		dst[3][i] = 0;
		dst[i][3] = t[i];
	}
	dst[3][3] = 1;
}

// can put a scaled axis rotation followed by a translation directly into one matrix
// TTimo: const vec_t ** would require explicit casts for ANSI C conformance
// see unix/const-arg.c in Wolf MP source
static ID_INLINE void Matrix4FromScaledAxisPlusTranslation( /*const*/ vec3_t axis[3], const float scale, const vec3_t t, vec4_t dst[4] ) {
	int i, j;

	for ( i = 0; i < 3; i++ ) {
		for ( j = 0; j < 3; j++ ) {
			dst[i][j] = scale * axis[i][j];
			if ( i == j ) {
				dst[i][j] += 1.0f - scale;
			}
		}
		dst[3][i] = 0;
		dst[i][3] = t[i];
	}
	dst[3][3] = 1;
}

/*
===============================================================================

3x3 Matrices

===============================================================================
*/

static ID_INLINE void Matrix3Transpose( const vec3_t matrix[3], vec3_t transpose[3] ) {
	int i, j;
	for ( i = 0; i < 3; i++ ) {
		for ( j = 0; j < 3; j++ ) {
			transpose[i][j] = matrix[j][i];
		}
	}
}


/*
==============
R_CalcBone
==============
*/
void R_CalcBone( mdsHeader_t *header, const refEntity_t *refent, int boneNum ) {
	int j;

	thisBoneInfo = &boneInfo[boneNum];
	if ( thisBoneInfo->torsoWeight ) {
		cTBonePtr = &cBoneListTorso[boneNum];
		isTorso = qtrue;
		if ( thisBoneInfo->torsoWeight == 1.0f ) {
			fullTorso = qtrue;
		}
	} else {
		isTorso = qfalse;
		fullTorso = qfalse;
	}
	cBonePtr = &cBoneList[boneNum];

	bonePtr = &bones[ boneNum ];

	// we can assume the parent has already been uncompressed for this frame + lerp
	if ( thisBoneInfo->parent >= 0 ) {
		parentBone = &bones[ thisBoneInfo->parent ];
		parentBoneInfo = &boneInfo[ thisBoneInfo->parent ];
	} else {
		parentBone = NULL;
		parentBoneInfo = NULL;
	}

#ifdef HIGH_PRECISION_BONES
	// rotation
	if ( fullTorso ) {
		VectorCopy( cTBonePtr->angles, angles );
	} else {
		VectorCopy( cBonePtr->angles, angles );
		if ( isTorso ) {
			VectorCopy( cTBonePtr->angles, tangles );
			// blend the angles together
			for ( j = 0; j < 3; j++ ) {
				diff = tangles[j] - angles[j];
				if ( fabs( diff ) > 180 ) {
					diff = AngleNormalize180( diff );
				}
				angles[j] = angles[j] + thisBoneInfo->torsoWeight * diff;
			}
		}
	}
#else
	// rotation
	if ( fullTorso ) {
		sh = (short *)cTBonePtr->angles;
		pf = angles;
		ANGLES_SHORT_TO_FLOAT( pf, sh );
	} else {
		sh = (short *)cBonePtr->angles;
		pf = angles;
		ANGLES_SHORT_TO_FLOAT( pf, sh );
		if ( isTorso ) {
			sh = (short *)cTBonePtr->angles;
			pf = tangles;
			ANGLES_SHORT_TO_FLOAT( pf, sh );
			// blend the angles together
			for ( j = 0; j < 3; j++ ) {
				diff = tangles[j] - angles[j];
				if ( fabs( diff ) > 180 ) {
					diff = AngleNormalize180( diff );
				}
				angles[j] = angles[j] + thisBoneInfo->torsoWeight * diff;
			}
		}
	}
#endif
	AnglesToAxis( angles, bonePtr->matrix );

	// translation
	if ( parentBone ) {

#ifdef HIGH_PRECISION_BONES
		if ( fullTorso ) {
			angles[0] = cTBonePtr->ofsAngles[0];
			angles[1] = cTBonePtr->ofsAngles[1];
			angles[2] = 0;
			LocalAngleVector( angles, vec );
			LocalVectorMA( parentBone->translation, thisBoneInfo->parentDist, vec, bonePtr->translation );
		} else {

			angles[0] = cBonePtr->ofsAngles[0];
			angles[1] = cBonePtr->ofsAngles[1];
			angles[2] = 0;
			LocalAngleVector( angles, vec );

			if ( isTorso ) {
				tangles[0] = cTBonePtr->ofsAngles[0];
				tangles[1] = cTBonePtr->ofsAngles[1];
				tangles[2] = 0;
				LocalAngleVector( tangles, v2 );

				// blend the angles together
				SLerp_Normal( vec, v2, thisBoneInfo->torsoWeight, vec );
				LocalVectorMA( parentBone->translation, thisBoneInfo->parentDist, vec, bonePtr->translation );

			} else {    // legs bone
				LocalVectorMA( parentBone->translation, thisBoneInfo->parentDist, vec, bonePtr->translation );
			}
		}
#else
		if ( fullTorso ) {
			sh = (short *)cTBonePtr->ofsAngles; pf = angles;
			*( pf++ ) = SHORT2ANGLE( *( sh++ ) ); *( pf++ ) = SHORT2ANGLE( *( sh++ ) ); *( pf++ ) = 0;
			LocalAngleVector( angles, vec );
			LocalVectorMA( parentBone->translation, thisBoneInfo->parentDist, vec, bonePtr->translation );
		} else {

			sh = (short *)cBonePtr->ofsAngles; pf = angles;
			*( pf++ ) = SHORT2ANGLE( *( sh++ ) ); *( pf++ ) = SHORT2ANGLE( *( sh++ ) ); *( pf++ ) = 0;
			LocalAngleVector( angles, vec );

			if ( isTorso ) {
				sh = (short *)cTBonePtr->ofsAngles;
				pf = tangles;
				*( pf++ ) = SHORT2ANGLE( *( sh++ ) ); *( pf++ ) = SHORT2ANGLE( *( sh++ ) ); *( pf++ ) = 0;
				LocalAngleVector( tangles, v2 );

				// blend the angles together
				SLerp_Normal( vec, v2, thisBoneInfo->torsoWeight, vec );
				LocalVectorMA( parentBone->translation, thisBoneInfo->parentDist, vec, bonePtr->translation );

			} else {    // legs bone
				LocalVectorMA( parentBone->translation, thisBoneInfo->parentDist, vec, bonePtr->translation );
			}
		}
#endif
	} else {    // just use the frame position
		bonePtr->translation[0] = frame->parentOffset[0];
		bonePtr->translation[1] = frame->parentOffset[1];
		bonePtr->translation[2] = frame->parentOffset[2];
	}
	//
	if ( boneNum == header->torsoParent ) { // this is the torsoParent
		VectorCopy( bonePtr->translation, torsoParentOffset );
	}
	//
	validBones[boneNum] = 1;
	//
	rawBones[boneNum] = *bonePtr;
	newBones[boneNum] = 1;

}

/*
==============
R_CalcBoneLerp
==============
*/
void R_CalcBoneLerp( mdsHeader_t *header, const refEntity_t *refent, int boneNum ) {
	int j;

	thisBoneInfo = &boneInfo[boneNum];

	if ( thisBoneInfo->parent >= 0 ) {
		parentBone = &bones[ thisBoneInfo->parent ];
		parentBoneInfo = &boneInfo[ thisBoneInfo->parent ];
	} else {
		parentBone = NULL;
		parentBoneInfo = NULL;
	}

	if ( thisBoneInfo->torsoWeight ) {
		cTBonePtr = &cBoneListTorso[boneNum];
		cOldTBonePtr = &cOldBoneListTorso[boneNum];
		isTorso = qtrue;
		if ( thisBoneInfo->torsoWeight == 1.0f ) {
			fullTorso = qtrue;
		}
	} else {
		isTorso = qfalse;
		fullTorso = qfalse;
	}
	cBonePtr = &cBoneList[boneNum];
	cOldBonePtr = &cOldBoneList[boneNum];

	bonePtr = &bones[boneNum];

	newBones[ boneNum ] = 1;

	// rotation (take into account 170 to -170 lerps, which need to take the shortest route)
	if ( fullTorso ) {

		sh = (short *)cTBonePtr->angles;
		sh2 = (short *)cOldTBonePtr->angles;
		pf = angles;

		a1 = SHORT2ANGLE( *( sh++ ) ); a2 = SHORT2ANGLE( *( sh2++ ) ); diff = AngleNormalize180( a1 - a2 );
		*( pf++ ) = a1 - torsoBacklerp * diff;
		a1 = SHORT2ANGLE( *( sh++ ) ); a2 = SHORT2ANGLE( *( sh2++ ) ); diff = AngleNormalize180( a1 - a2 );
		*( pf++ ) = a1 - torsoBacklerp * diff;
		a1 = SHORT2ANGLE( *( sh++ ) ); a2 = SHORT2ANGLE( *( sh2++ ) ); diff = AngleNormalize180( a1 - a2 );
		*( pf++ ) = a1 - torsoBacklerp * diff;

	} else {

		sh = (short *)cBonePtr->angles;
		sh2 = (short *)cOldBonePtr->angles;
		pf = angles;

		a1 = SHORT2ANGLE( *( sh++ ) ); a2 = SHORT2ANGLE( *( sh2++ ) ); diff = AngleNormalize180( a1 - a2 );
		*( pf++ ) = a1 - backlerp * diff;
		a1 = SHORT2ANGLE( *( sh++ ) ); a2 = SHORT2ANGLE( *( sh2++ ) ); diff = AngleNormalize180( a1 - a2 );
		*( pf++ ) = a1 - backlerp * diff;
		a1 = SHORT2ANGLE( *( sh++ ) ); a2 = SHORT2ANGLE( *( sh2++ ) ); diff = AngleNormalize180( a1 - a2 );
		*( pf++ ) = a1 - backlerp * diff;

		if ( isTorso ) {

			sh = (short *)cTBonePtr->angles;
			sh2 = (short *)cOldTBonePtr->angles;
			pf = tangles;

			a1 = SHORT2ANGLE( *( sh++ ) ); a2 = SHORT2ANGLE( *( sh2++ ) ); diff = AngleNormalize180( a1 - a2 );
			*( pf++ ) = a1 - torsoBacklerp * diff;
			a1 = SHORT2ANGLE( *( sh++ ) ); a2 = SHORT2ANGLE( *( sh2++ ) ); diff = AngleNormalize180( a1 - a2 );
			*( pf++ ) = a1 - torsoBacklerp * diff;
			a1 = SHORT2ANGLE( *( sh++ ) ); a2 = SHORT2ANGLE( *( sh2++ ) ); diff = AngleNormalize180( a1 - a2 );
			*( pf++ ) = a1 - torsoBacklerp * diff;

			// blend the angles together
			for ( j = 0; j < 3; j++ ) {
				diff = tangles[j] - angles[j];
				if ( fabs( diff ) > 180 ) {
					diff = AngleNormalize180( diff );
				}
				angles[j] = angles[j] + thisBoneInfo->torsoWeight * diff;
			}

		}

	}
	AnglesToAxis( angles, bonePtr->matrix );

	if ( parentBone ) {

		if ( fullTorso ) {
			sh = (short *)cTBonePtr->ofsAngles;
			sh2 = (short *)cOldTBonePtr->ofsAngles;
		} else {
			sh = (short *)cBonePtr->ofsAngles;
			sh2 = (short *)cOldBonePtr->ofsAngles;
		}

		pf = angles;
		*( pf++ ) = SHORT2ANGLE( *( sh++ ) );
		*( pf++ ) = SHORT2ANGLE( *( sh++ ) );
		*( pf++ ) = 0;
		LocalAngleVector( angles, v2 );     // new

		pf = angles;
		*( pf++ ) = SHORT2ANGLE( *( sh2++ ) );
		*( pf++ ) = SHORT2ANGLE( *( sh2++ ) );
		*( pf++ ) = 0;
		LocalAngleVector( angles, vec );    // old

		// blend the angles together
		if ( fullTorso ) {
			SLerp_Normal( vec, v2, torsoFrontlerp, dir );
		} else {
			SLerp_Normal( vec, v2, frontlerp, dir );
		}

		// translation
		if ( !fullTorso && isTorso ) {    // partial legs/torso, need to lerp according to torsoWeight

			// calc the torso frame
			sh = (short *)cTBonePtr->ofsAngles;
			sh2 = (short *)cOldTBonePtr->ofsAngles;

			pf = angles;
			*( pf++ ) = SHORT2ANGLE( *( sh++ ) );
			*( pf++ ) = SHORT2ANGLE( *( sh++ ) );
			*( pf++ ) = 0;
			LocalAngleVector( angles, v2 );     // new

			pf = angles;
			*( pf++ ) = SHORT2ANGLE( *( sh2++ ) );
			*( pf++ ) = SHORT2ANGLE( *( sh2++ ) );
			*( pf++ ) = 0;
			LocalAngleVector( angles, vec );    // old

			// blend the angles together
			SLerp_Normal( vec, v2, torsoFrontlerp, v2 );

			// blend the torso/legs together
			SLerp_Normal( dir, v2, thisBoneInfo->torsoWeight, dir );

		}

		LocalVectorMA( parentBone->translation, thisBoneInfo->parentDist, dir, bonePtr->translation );

	} else {    // just interpolate the frame positions

		bonePtr->translation[0] = frontlerp * frame->parentOffset[0] + backlerp * oldFrame->parentOffset[0];
		bonePtr->translation[1] = frontlerp * frame->parentOffset[1] + backlerp * oldFrame->parentOffset[1];
		bonePtr->translation[2] = frontlerp * frame->parentOffset[2] + backlerp * oldFrame->parentOffset[2];

	}
	//
	if ( boneNum == header->torsoParent ) { // this is the torsoParent
		VectorCopy( bonePtr->translation, torsoParentOffset );
	}
	validBones[boneNum] = 1;
	//
	rawBones[boneNum] = *bonePtr;
	newBones[boneNum] = 1;

}


/*
==============
R_CalcBones

	The list of bones[] should only be built and modified from within here
==============
*/
void R_CalcBones( mdsHeader_t *header, const refEntity_t *refent, int *boneList, int numBones ) {

	int i;
	int     *boneRefs;
	float torsoWeight;

	// RealRTCW-VR: an animation frame the model doesn't have (a campaign's model with fewer
	// frames than the animation asks for, or a pose of ours built on another model's frames)
	// would read past the model's data: the first frame instead, as the MDR path does
	if ( header->numFrames > 0 &&
		 ( refent->frame < 0 || refent->frame >= header->numFrames || refent->oldframe < 0 || refent->oldframe >= header->numFrames ||
		   refent->torsoFrame < 0 || refent->torsoFrame >= header->numFrames ||
		   refent->oldTorsoFrame < 0 || refent->oldTorsoFrame >= header->numFrames ) ) {
		static refEntity_t fixed;
		fixed = *refent;
		if ( fixed.frame < 0 || fixed.frame >= header->numFrames ) fixed.frame = 0;
		if ( fixed.oldframe < 0 || fixed.oldframe >= header->numFrames ) fixed.oldframe = 0;
		if ( fixed.torsoFrame < 0 || fixed.torsoFrame >= header->numFrames ) fixed.torsoFrame = 0;
		if ( fixed.oldTorsoFrame < 0 || fixed.oldTorsoFrame >= header->numFrames ) fixed.oldTorsoFrame = 0;
		refent = &fixed;
	}

	//
	// if the entity has changed since the last time the bones were built, reset them
	//
	if ( memcmp( &lastBoneEntity, refent, sizeof( refEntity_t ) ) ) {
		// different, cached bones are not valid
		memset( validBones, 0, header->numBones );
		lastBoneEntity = *refent;

		if ( r_bonesDebug->integer == 4 && totalrt ) {
			ri.Printf( PRINT_ALL, "Lod %.2f  verts %4d/%4d  tris %4d/%4d  (%.2f%%)\n",
					   lodScale,
					   totalrv,
					   totalv,
					   totalrt,
					   totalt,
					   ( float )( 100.0 * totalrt ) / (float) totalt );
		}

		totalrv = totalrt = totalv = totalt = 0;

	}

	memset( newBones, 0, header->numBones );

	if ( refent->oldframe == refent->frame ) {
		backlerp = 0;
		frontlerp = 1;
	} else  {
		backlerp = refent->backlerp;
		frontlerp = 1.0f - backlerp;
	}

	if ( refent->oldTorsoFrame == refent->torsoFrame ) {
		torsoBacklerp = 0;
		torsoFrontlerp = 1;
	} else {
		torsoBacklerp = refent->torsoBacklerp;
		torsoFrontlerp = 1.0f - torsoBacklerp;
	}

	frameSize = (int) ( sizeof( mdsFrame_t ) + ( header->numBones - 1 ) * sizeof( mdsBoneFrameCompressed_t ) );

	frame = ( mdsFrame_t * )( (byte *)header + header->ofsFrames +
							  refent->frame * frameSize );
	torsoFrame = ( mdsFrame_t * )( (byte *)header + header->ofsFrames +
								   refent->torsoFrame * frameSize );
	oldFrame = ( mdsFrame_t * )( (byte *)header + header->ofsFrames +
								 refent->oldframe * frameSize );
	oldTorsoFrame = ( mdsFrame_t * )( (byte *)header + header->ofsFrames +
									  refent->oldTorsoFrame * frameSize );

	//
	// lerp all the needed bones (torsoParent is always the first bone in the list)
	//
	cBoneList = frame->bones;
	cBoneListTorso = torsoFrame->bones;

	boneInfo = ( mdsBoneInfo_t * )( (byte *)header + header->ofsBones );
	boneRefs = boneList;

	// RealRTCW-VR: a ragdoll supplies every bone itself
	if ( refent->ragdollBones && refent->ragdollMagic == RAGDOLL_MAGIC ) {
		for ( i = 0; i < numBones; i++ ) {
			const float *b = refent->ragdollBones + boneList[i] * 12;
			memcpy( bones[boneList[i]].matrix, b, sizeof( float ) * 9 );
			VectorCopy( b + 9, bones[boneList[i]].translation );
		}
		// the bone cache can't tell ragdoll frames apart
		memset( validBones, 0, header->numBones );
		memset( &lastBoneEntity, 0, sizeof( lastBoneEntity ) );
		return;
	}

	//
	Matrix3Transpose( refent->torsoAxis, torsoAxis );

#ifdef HIGH_PRECISION_BONES
	if ( qtrue ) {
#else
	if ( !backlerp && !torsoBacklerp ) {
#endif

		for ( i = 0; i < numBones; i++, boneRefs++ ) {

			if ( validBones[*boneRefs] ) {
				// this bone is still in the cache
				bones[*boneRefs] = rawBones[*boneRefs];
				continue;
			}

			// find our parent, and make sure it has been calculated
			if ( ( boneInfo[*boneRefs].parent >= 0 ) && ( !validBones[boneInfo[*boneRefs].parent] && !newBones[boneInfo[*boneRefs].parent] ) ) {
				R_CalcBone( header, refent, boneInfo[*boneRefs].parent );
			}

			R_CalcBone( header, refent, *boneRefs );

		}

	} else {    // interpolated

		cOldBoneList = oldFrame->bones;
		cOldBoneListTorso = oldTorsoFrame->bones;

		for ( i = 0; i < numBones; i++, boneRefs++ ) {

			if ( validBones[*boneRefs] ) {
				// this bone is still in the cache
				bones[*boneRefs] = rawBones[*boneRefs];
				continue;
			}

			// find our parent, and make sure it has been calculated
			if ( ( boneInfo[*boneRefs].parent >= 0 ) && ( !validBones[boneInfo[*boneRefs].parent] && !newBones[boneInfo[*boneRefs].parent] ) ) {
				R_CalcBoneLerp( header, refent, boneInfo[*boneRefs].parent );
			}

			R_CalcBoneLerp( header, refent, *boneRefs );

		}

	}

	// adjust for torso rotations
	torsoWeight = 0;
	boneRefs = boneList;
	for ( i = 0; i < numBones; i++, boneRefs++ ) {

		thisBoneInfo = &boneInfo[ *boneRefs ];
		bonePtr = &bones[ *boneRefs ];
		// add torso rotation
		if ( thisBoneInfo->torsoWeight > 0 ) {

			if ( !newBones[ *boneRefs ] ) {
				// just copy it back from the previous calc
				bones[ *boneRefs ] = oldBones[ *boneRefs ];
				continue;
			}

			if ( !( thisBoneInfo->flags & BONEFLAG_TAG ) ) {

				// 1st multiply with the bone->matrix
				// 2nd translation for rotation relative to bone around torso parent offset
				VectorSubtract( bonePtr->translation, torsoParentOffset, t );
				Matrix4FromAxisPlusTranslation( bonePtr->matrix, t, m1 );
				// 3rd scaled rotation
				// 4th translate back to torso parent offset
				// use previously created matrix if available for the same weight
				if ( torsoWeight != thisBoneInfo->torsoWeight ) {
					Matrix4FromScaledAxisPlusTranslation( torsoAxis, thisBoneInfo->torsoWeight, torsoParentOffset, m2 );
					torsoWeight = thisBoneInfo->torsoWeight;
				}
				// multiply matrices to create one matrix to do all calculations
				Matrix4MultiplyInto3x3AndTranslation( m2, m1, bonePtr->matrix, bonePtr->translation );

			} else {    // tag's require special handling

				// rotate each of the axis by the torsoAngles
				LocalScaledMatrixTransformVector( bonePtr->matrix[0], thisBoneInfo->torsoWeight, torsoAxis, tmpAxis[0] );
				LocalScaledMatrixTransformVector( bonePtr->matrix[1], thisBoneInfo->torsoWeight, torsoAxis, tmpAxis[1] );
				LocalScaledMatrixTransformVector( bonePtr->matrix[2], thisBoneInfo->torsoWeight, torsoAxis, tmpAxis[2] );
				memcpy( bonePtr->matrix, tmpAxis, sizeof( tmpAxis ) );

				// rotate the translation around the torsoParent
				VectorSubtract( bonePtr->translation, torsoParentOffset, t );
				LocalScaledMatrixTransformVector( t, thisBoneInfo->torsoWeight, torsoAxis, bonePtr->translation );
				VectorAdd( bonePtr->translation, torsoParentOffset, bonePtr->translation );

			}
		}
	}

	// backup the final bones
	memcpy( oldBones, bones, sizeof( bones[0] ) * header->numBones );
}

#ifdef DBG_PROFILE_BONES
#define DBG_SHOWTIME    Com_Printf( "%i: %i, ", di++, ( dt = ri.Milliseconds() ) - ldt ); ldt = dt;
#else
#define DBG_SHOWTIME    ;
#endif

/*
==============
R_VRX_BodyBlood

RealRTCW-VR: the cgame's wound overlay, a second copy of a body drawn with the shader
"vr_bodyblood" (cg_vrextras.c CG_VRX_AddWounds). Each vertex's alpha is how badly hurt the
body parts its bones belong to are: two bits a part in shaderRGBA (chest, belly, left arm,
right arm, left leg, right leg).
==============
*/
#define VRX_BB_SLOTS 8
static const mdsHeader_t *vrxBBHeader[VRX_BB_SLOTS];
static signed char vrxBBRegion[VRX_BB_SLOTS][MDS_MAX_BONES];
static int vrxBBNext;

static int R_VRX_BoneRegion( const char *name ) {
	int side = strstr( name, "L " ) ? 0 : ( strstr( name, "R " ) ? 1 : -1 );

	if ( strstr( name, "Head" ) || strstr( name, "Neck" ) ) {
		return -1;
	}
	if ( side >= 0 && ( strstr( name, "Arm" ) || strstr( name, "Hand" ) || strstr( name, "Finger" ) ) ) {
		return 2 + side;
	}
	if ( side >= 0 && ( strstr( name, "Thigh" ) || strstr( name, "Calf" ) || strstr( name, "Foot" ) || strstr( name, "Toe" ) ) ) {
		return 4 + side;
	}
	if ( strstr( name, "Clavicle" ) || strstr( name, "Spine2" ) || strstr( name, "Spine3" ) ) {
		return 0;
	}
	if ( strstr( name, "Spine" ) || strstr( name, "Pelvis" ) ) {
		return 1;
	}
	return -1;
}

static void R_VRX_BodyBlood( mdsHeader_t *header, mdsSurface_t *surface, const refEntity_t *refent, int first, int count ) {
	static const float levels[4] = { 0, 175, 215, 255 };
	unsigned bits = refent->shaderRGBA[0] | ( refent->shaderRGBA[1] << 8 ) | ( refent->shaderRGBA[2] << 16 ) | ( (unsigned)refent->shaderRGBA[3] << 24 );
	float part[6];
	signed char *region = NULL;
	mdsVertex_t *v;
	int i, j, k;

	for ( i = 0; i < VRX_BB_SLOTS; i++ ) {
		if ( vrxBBHeader[i] == header ) {
			region = vrxBBRegion[i];
			break;
		}
	}
	if ( !region ) {
		mdsBoneInfo_t *info = ( mdsBoneInfo_t * )( (byte *)header + header->ofsBones );
		i = vrxBBNext;
		vrxBBNext = ( vrxBBNext + 1 ) % VRX_BB_SLOTS;
		vrxBBHeader[i] = header;
		region = vrxBBRegion[i];
		for ( k = 0; k < header->numBones && k < MDS_MAX_BONES; k++ ) {
			region[k] = R_VRX_BoneRegion( info[k].name );
		}
	}
	for ( k = 0; k < 6; k++ ) {
		part[k] = levels[( bits >> ( k * 2 ) ) & 3];
	}
	v = ( mdsVertex_t * )( (byte *)surface + surface->ofsVerts );
	for ( j = 0; j < count; j++ ) {
		float a = 0;
		for ( k = 0; k < v->numWeights; k++ ) {
			int b = v->weights[k].boneIndex;
			if ( b >= 0 && b < MDS_MAX_BONES && region[b] >= 0 ) {
				a += v->weights[k].boneWeight * part[(int)region[b]];
			}
		}
		tess.vertexColors[first + j][0] = 255;
		tess.vertexColors[first + j][1] = 255;
		tess.vertexColors[first + j][2] = 255;
		tess.vertexColors[first + j][3] = a > 255 ? 255 : (byte)a;
		v = (mdsVertex_t *)&v->weights[v->numWeights];
	}
}

/*
==============
R_VRX_Trailer

RealRTCW-VR: what the cgame put after a ragdoll pose in ragdollBones, the pose being
numBones * 12 floats. First, optionally, a cut (dismemberment, the way Ghoul 2 turns a
limb's surfaces off): VRX_CUT_MAGIC, 0 to draw the body without the bones in the mask or 1
to draw only them (the limb that came off), then the mask, 32 bones to a float's bits.
Then, optionally, bullet holes (R_VRX_BodyWounds).
==============
*/
#define VRX_CUT_MAGIC       0x56524354      // "VRCT"
#define VRX_CUT_WORDS       ( ( MDS_MAX_BONES + 31 ) / 32 )

#include "../qcommon/vr_gore.h"

typedef union { float f; int i; } vrxBits_t;

static const float *R_VRX_Trailer( const mdsHeader_t *header, const refEntity_t *refent, int *cutMode, unsigned *cutMask ) {
	const float *g;
	vrxBits_t m;
	int k;

	*cutMode = -1;
	if ( !refent->ragdollBones || refent->ragdollMagic != RAGDOLL_MAGIC ) {
		return NULL;
	}
	g = refent->ragdollBones + header->numBones * 12;
	m.f = g[0];
	if ( m.i == VRX_CUT_MAGIC ) {
		*cutMode = (int)g[1];
		for ( k = 0; k < VRX_CUT_WORDS; k++ ) {
			m.f = g[2 + k];
			cutMask[k] = (unsigned)m.i;
		}
		g += 2 + VRX_CUT_WORDS;
	}
	return g;
}

/*
==============
R_VRX_BodyWounds

RealRTCW-VR: bullet holes on a body, the way Ghoul 2 does its skin gore: the cgame draws the
body again with the shader "vr_bodywound" (or vr_bodywound2..4, other holes) (cg_vrextras.c VRX_AddBodyWounds), and instead of
the whole surface only the triangles round each hole are kept, as they are deformed this
frame, with texture coordinates projected onto them from the hole's plane. So the holes sit
on the skin and move with it. The holes come after the pose in ragdollBones: VRX_WOUND_MAGIC,
the count, then 12 floats each: where (model space), the outward normal, which way is down
along the skin, half the size, 1 or -1 to mirror it, and a spare.
==============
*/
#define VRX_WOUND_MAGIC     0x56525744      // "VRWD"
#define VRX_MAX_BODYWOUNDS  352     // (the cgame sends at most VRX_DECAL_MAX, cg_local.h)

void R_VRX_Decals( const float *g, int firstVert, int numVerts, int firstIndex );

static void R_VRX_BodyWounds( mdsHeader_t *header, const refEntity_t *refent, int firstVert, int numVerts, int firstIndex ) {
	const float *g = NULL;
	union { float f; int i; } magic;

	if ( refent->ragdollBones && refent->ragdollMagic == RAGDOLL_MAGIC ) {
		int cutMode;
		unsigned cutMask[VRX_CUT_WORDS];
		g = R_VRX_Trailer( header, refent, &cutMode, cutMask );
	}
	if ( g ) {
		magic.f = g[0];
		if ( magic.i == VRG_MAGIC ) {      // voxel gore's holes first (cut already, R_VRG_Skin): the blood goes round them
			g += VRG_TRAILER_FLOATS;
		}
	}
	R_VRX_Decals( g, firstVert, numVerts, firstIndex );
}

/*
==============
R_VRX_Decals

The holes after VRX_WOUND_MAGIC (see R_VRX_BodyWounds) laid on the surface just made, which
is replaced by them: bodies, and heads (tr_surface.c R_VRG_Mesh).

Each hole is 12 floats: where (model space), the outward normal, which way is down along the
skin, half its size, its mirroring and picture, and how it is laid:
- the mirroring and picture: under 0 mirrored; 1 the shader's whole texture, 2 and up one
  cell of vr_gorebloodatlas (vrxDecalCell), so every kind of blood on a body is one draw
  (r_vrDecals 2 tells the cgame this renderer takes them);
- how it is laid: under 10 as it is; 10 and up stretched down the skin that many minus 10
  times (blood running from a wound), and drawn where it was given if no skin is found under
  it; 100 and up the same less 100, and known to lie on the skin already (no looking for it).

What is drawn of a triangle is only the part under the picture: cut to its edges, so nothing
of the picture's rim is smeared over the rest of a big triangle, whatever the texture is.

The surface's triangles are sorted into slabs along its longest side first, so a hole only
looks at the triangles of the slabs it reaches, and works out where a vertex falls on its
picture once, the first time a triangle asks: with all the blood of a body in one draw this is
well over ten times less work than a ray and a plane for every triangle of every hole, in a
draw for each kind of blood.
==============
*/
#define VRX_DECAL_CELLS     9
static const float vrxDecalCell[VRX_DECAL_CELLS][4] = {     // u0, v0, u1, v1 (bloodatlas.tga, 512 by 256)
	{ 0, 0, 1, 1 },                         // the whole texture
	{ 0, 0, 0.25f, 0.5f },                  // soaking into the cloth round a wound
	{ 0, 0.5f, 0.25f, 1 },                  // a splash where blood landed on him
	{ 0.25f, 0, 0.375f, 1 },                // the end of a run, a drop hanging from it
	{ 0.375f, 0, 0.5f, 1 },                 // a run
	{ 0.5f, 0, 0.75f, 0.5f },               // the splash round a bullet hole
	{ 0.5f, 0.5f, 0.75f, 1 },               // a scatter of drops
	{ 0.75f, 0, 0.875f, 1 },                // a streak
	{ 0.875f, 0, 1, 1 },                    // another
};

typedef struct {
	float u, v;
	vec3_t xyz, nrm;
} vrxDecalVert_t;

// what is left of a polygon on the kept side of one edge of the picture (axis 0: u, 1: v;
// keepLow: under limit). in and out may not be the same array. How many corners are left.
static int R_VRX_ClipDecal( const vrxDecalVert_t *in, int n, vrxDecalVert_t *out, int axis, float limit, qboolean keepLow ) {
	int i, k, m = 0;

	for ( i = 0; i < n; i++ ) {
		const vrxDecalVert_t *a = &in[i], *b = &in[( i + 1 ) % n];
		float ca = axis ? a->v : a->u, cb = axis ? b->v : b->u;
		qboolean ina = keepLow ? ca <= limit : ca >= limit, inb = keepLow ? cb <= limit : cb >= limit;

		if ( ina ) {
			out[m++] = *a;
		}
		if ( ina != inb ) {
			float f = ( limit - ca ) / ( cb - ca );
			vrxDecalVert_t *o = &out[m++];
			o->u = a->u + f * ( b->u - a->u );
			o->v = a->v + f * ( b->v - a->v );
			if ( axis ) {
				o->v = limit;
			} else {
				o->u = limit;
			}
			for ( k = 0; k < 3; k++ ) {
				o->xyz[k] = a->xyz[k] + f * ( b->xyz[k] - a->xyz[k] );
				o->nrm[k] = a->nrm[k] + f * ( b->nrm[k] - a->nrm[k] );
			}
		}
	}
	return m;
}

#define VRX_DECAL_SLABS     32

static qboolean R_VRX_DecalsBuild( const float *g, int firstVert, int numVerts, int firstIndex ) {
	static vec4_t xyz[SHADER_MAX_VERTEXES], nrm[SHADER_MAX_VERTEXES];
	static glIndex_t tri[SHADER_MAX_INDEXES], sorted[SHADER_MAX_INDEXES];
	// each vertex against the hole in hand (worked out when first asked for, stampA / stampB):
	// across and down the picture and out of the skin from where the hole was given, how far
	// it faces the hole's way, across the line in through the hole; then where it falls on
	// the picture, and which edges of the picture it lies beyond
	static float vs[SHADER_MAX_VERTEXES], vt[SHADER_MAX_VERTEXES], vh[SHADER_MAX_VERTEXES], vf[SHADER_MAX_VERTEXES],
				 vq[SHADER_MAX_VERTEXES], vu[SHADER_MAX_VERTEXES], vv[SHADER_MAX_VERTEXES];
	static byte vo[SHADER_MAX_VERTEXES];
	static int stampA[SHADER_MAX_VERTEXES], stampB[SHADER_MAX_VERTEXES];
	int slabFirst[VRX_DECAL_SLABS + 1], slabFill[VRX_DECAL_SLABS];
	float slabLo[VRX_DECAL_SLABS], slabHi[VRX_DECAL_SLABS], lo[3], hi[3], scale;
	int count, numTri, i, k, w, ax, sl;
	union { float f; int i; } magic;

	numTri = tess.numIndexes - firstIndex;
	tess.numIndexes = firstIndex;       // only what's made here is drawn
	tess.numVertexes = firstVert;
	if ( !g || numVerts > SHADER_MAX_VERTEXES || numVerts <= 0 ) {
		return qtrue;
	}
	magic.f = g[0];
	if ( magic.i != VRX_WOUND_MAGIC ) {
		return qtrue;
	}
	count = (int)g[1];
	count = count < 0 ? 0 : ( count > VRX_MAX_BODYWOUNDS ? VRX_MAX_BODYWOUNDS : count );
	g += 2;
	if ( !count ) {
		return qtrue;
	}

	// the deformed surface, put aside
	VectorCopy( tess.xyz[firstVert], lo );
	VectorCopy( tess.xyz[firstVert], hi );
	for ( i = 0; i < numVerts; i++ ) {
		Vector4Copy( tess.xyz[firstVert + i], xyz[i] );
		Vector4Copy( tess.normal[firstVert + i], nrm[i] );
		for ( k = 0; k < 3; k++ ) {
			if ( xyz[i][k] < lo[k] ) {
				lo[k] = xyz[i][k];
			}
			if ( xyz[i][k] > hi[k] ) {
				hi[k] = xyz[i][k];
			}
		}
		stampA[i] = stampB[i] = 0;
	}
	k = 0;
	for ( i = 0; i + 2 < numTri; i += 3 ) {
		int a = tess.indexes[firstIndex + i] - firstVert, b = tess.indexes[firstIndex + i + 1] - firstVert,
			c = tess.indexes[firstIndex + i + 2] - firstVert;
		if ( a < 0 || b < 0 || c < 0 || a >= numVerts || b >= numVerts || c >= numVerts ) {
			continue;
		}
		tri[k++] = a;
		tri[k++] = b;
		tri[k++] = c;
	}
	numTri = k;

	// its triangles in slabs along its longest side, each slab knowing how far its own reach
	ax = hi[0] - lo[0] > hi[1] - lo[1] ? 0 : 1;
	ax = hi[2] - lo[2] > hi[ax] - lo[ax] ? 2 : ax;
	scale = hi[ax] - lo[ax] > 0.01f ? VRX_DECAL_SLABS / ( hi[ax] - lo[ax] ) : 0;
	for ( sl = 0; sl < VRX_DECAL_SLABS; sl++ ) {
		slabFill[sl] = 0;
		slabLo[sl] = 1e9f;
		slabHi[sl] = -1e9f;
	}
#define VRX_TRI_SLAB( i, out ) { \
		float c0 = xyz[tri[i]][ax], c1 = xyz[tri[( i ) + 1]][ax], c2 = xyz[tri[( i ) + 2]][ax]; \
		out = (int)( ( ( c0 + c1 + c2 ) * ( 1.0f / 3.0f ) - lo[ax] ) * scale ); \
		out = out < 0 ? 0 : ( out >= VRX_DECAL_SLABS ? VRX_DECAL_SLABS - 1 : out ); }
	for ( i = 0; i < numTri; i += 3 ) {
		VRX_TRI_SLAB( i, sl );
		slabFill[sl] += 3;
		for ( k = 0; k < 3; k++ ) {
			float c = xyz[tri[i + k]][ax];
			if ( c < slabLo[sl] ) {
				slabLo[sl] = c;
			}
			if ( c > slabHi[sl] ) {
				slabHi[sl] = c;
			}
		}
	}
	slabFirst[0] = 0;
	for ( sl = 0; sl < VRX_DECAL_SLABS; sl++ ) {
		slabFirst[sl + 1] = slabFirst[sl] + slabFill[sl];
		slabFill[sl] = slabFirst[sl];
	}
	for ( i = 0; i < numTri; i += 3 ) {
		VRX_TRI_SLAB( i, sl );
		sorted[slabFill[sl]] = tri[i];
		sorted[slabFill[sl] + 1] = tri[i + 1];
		sorted[slabFill[sl] + 2] = tri[i + 2];
		slabFill[sl] += 3;
	}
#undef VRX_TRI_SLAB

	for ( w = 0; w < count; w++ ) {
		const float *at = g + w * 12, *n = at + 3, *down = at + 6;
		float size = at[9], lay = at[11], stretch, flip = at[10] < 0 ? -1.0f : 1.0f, up = 0, dn, su, sv, from, to, reach;
		int cell = (int)( fabs( at[10] ) + 0.5f ) - 1;
		const float *uv;
		qboolean onSkin = lay >= 100.0f;
		vec3_t across, e2, p;

		if ( size <= 0 ) {
			continue;
		}
		if ( onSkin ) {
			lay -= 90.0f;
		}
		stretch = lay >= 10.0f ? lay - 10.0f : 1.0f;
		if ( stretch < 0.01f ) {
			continue;
		}
		uv = vrxDecalCell[cell < 0 || cell >= VRX_DECAL_CELLS ? 0 : cell];
		CrossProduct( down, n, across );
		CrossProduct( n, across, e2 );
		dn = DotProduct( down, n );
#define VRX_VERT_A( v ) if ( stampA[v] != w + 1 ) { \
			vec3_t rel; \
			stampA[v] = w + 1; \
			VectorSubtract( xyz[v], at, rel ); \
			vs[v] = DotProduct( rel, across ); \
			vt[v] = DotProduct( rel, down ); \
			vh[v] = DotProduct( rel, n ); \
			vf[v] = DotProduct( nrm[v], n ); \
			vq[v] = DotProduct( rel, e2 ); }

		if ( !onSkin ) {
			// the cgame only knows roughly where the skin is (round its bones): find it, the
			// nearest triangle facing out along a line in through the hole, from 16 outside
			// it to 16 in. Seen along that line the hole is the origin: a triangle the line
			// passes through has the origin inside it
			float best = -1e9f;
			reach = 16.0f * fabs( n[ax] ) + 0.05f;
			from = at[ax] - reach;
			to = at[ax] + reach;
			for ( sl = 0; sl < VRX_DECAL_SLABS; sl++ ) {
				if ( slabHi[sl] < from || slabLo[sl] > to ) {
					continue;
				}
				for ( i = slabFirst[sl]; i < slabFirst[sl + 1]; i += 3 ) {
					int a = sorted[i], b = sorted[i + 1], c = sorted[i + 2];
					float w0, w1, w2, sum, h;
					VRX_VERT_A( a );
					VRX_VERT_A( b );
					VRX_VERT_A( c );
					if ( ( vs[a] > 0 && vs[b] > 0 && vs[c] > 0 ) || ( vs[a] < 0 && vs[b] < 0 && vs[c] < 0 ) ||
						 ( vq[a] > 0 && vq[b] > 0 && vq[c] > 0 ) || ( vq[a] < 0 && vq[b] < 0 && vq[c] < 0 ) ) {
						continue;
					}
					if ( vf[a] + vf[b] + vf[c] < 0.3f ) {
						continue;
					}
					w0 = vs[b] * vq[c] - vs[c] * vq[b];
					w1 = vs[c] * vq[a] - vs[a] * vq[c];
					w2 = vs[a] * vq[b] - vs[b] * vq[a];
					if ( !( ( w0 >= 0 && w1 >= 0 && w2 >= 0 ) || ( w0 <= 0 && w1 <= 0 && w2 <= 0 ) ) ) {
						continue;
					}
					sum = w0 + w1 + w2;
					if ( sum > -1e-9f && sum < 1e-9f ) {
						continue;
					}
					h = ( w0 * vh[a] + w1 * vh[b] + w2 * vh[c] ) / sum;
					if ( h <= 16.0f && h > -16.0f && h > best ) {
						best = h;
					}
				}
			}
			if ( best > -1e8f ) {
				up = best;
			} else if ( lay < 10.0f ) {
				continue;       // nothing of this surface there
			}
		}
		VectorMA( at, up, n, p );
		// where its vertexes fall on the picture, the hole in its middle
		su = flip / ( 2.0f * size );
		sv = 1.0f / ( 2.0f * size * stretch );
#define VRX_VERT_B( v ) if ( stampB[v] != w + 1 ) { \
			float pu, pv; \
			VRX_VERT_A( v ); \
			stampB[v] = w + 1; \
			pu = 0.5f + vs[v] * su; \
			pv = 0.5f + ( vt[v] - up * dn ) * sv; \
			vu[v] = pu; \
			vv[v] = pv; \
			vo[v] = ( pu < 0 ? 1 : 0 ) | ( pu > 1 ? 2 : 0 ) | ( pv < 0 ? 4 : 0 ) | ( pv > 1 ? 8 : 0 ); }

		// (the slabs the picture can reach: its own size, and the skin under it tilted away)
		{
			float len = size * ( stretch > 1.0f ? stretch : 1.0f );
			reach = 1.25f * size * ( fabs( across[ax] ) + stretch * fabs( down[ax] ) ) +
					( 2.0f * stretch + 3.0f * len + 2.0f ) * fabs( n[ax] ) + 0.5f;
		}
		from = p[ax] - reach;
		to = p[ax] + reach;
		for ( sl = 0; sl < VRX_DECAL_SLABS; sl++ ) {
			if ( slabHi[sl] < from || slabLo[sl] > to ) {
				continue;
			}
			for ( i = slabFirst[sl]; i < slabFirst[sl + 1]; i += 3 ) {
				int a = sorted[i], b = sorted[i + 1], c = sorted[i + 2], num, v0;
				vrxDecalVert_t poly[2][10];
				vec3_t e1, e3, tn, rel;
				float d;

				VRX_VERT_B( a );
				VRX_VERT_B( b );
				VRX_VERT_B( c );
				if ( vo[a] & vo[b] & vo[c] ) {
					continue;       // all of it off one edge of the picture
				}
				if ( vf[a] + vf[b] + vf[c] < 0.6f ) {       // facing the hole's way (vertex normals, so the winding doesn't matter)
					continue;
				}
				// and the hole near its plane
				VectorSubtract( xyz[b], xyz[a], e1 );
				VectorSubtract( xyz[c], xyz[a], e3 );
				CrossProduct( e1, e3, tn );
				if ( VectorNormalize( tn ) < 1e-6f ) {
					continue;
				}
				VectorSubtract( p, xyz[a], rel );
				d = DotProduct( rel, tn );
				if ( d > 2.0f * stretch || d < -2.0f * stretch ) {
					continue;
				}
				for ( k = 0; k < 3; k++ ) {
					int v = sorted[i + k];
					poly[0][k].u = vu[v];
					poly[0][k].v = vv[v];
					VectorCopy( xyz[v], poly[0][k].xyz );
					VectorCopy( nrm[v], poly[0][k].nrm );
				}
				num = 3;
				if ( vo[a] | vo[b] | vo[c] ) {
					num = R_VRX_ClipDecal( poly[0], num, poly[1], 0, 0.0f, qfalse );
					num = R_VRX_ClipDecal( poly[1], num, poly[0], 0, 1.0f, qtrue );
					num = R_VRX_ClipDecal( poly[0], num, poly[1], 1, 0.0f, qfalse );
					num = R_VRX_ClipDecal( poly[1], num, poly[0], 1, 1.0f, qtrue );
					if ( num < 3 ) {
						continue;
					}
				}
				if ( tess.numVertexes + num > SHADER_MAX_VERTEXES - 1 || tess.numIndexes + ( num - 2 ) * 3 > SHADER_MAX_INDEXES - 1 ) {
					return qfalse;
				}
				v0 = tess.numVertexes;
				for ( k = 0; k < num; k++ ) {
					int v = tess.numVertexes++;
					VectorCopy( poly[0][k].xyz, tess.xyz[v] );
					tess.xyz[v][3] = 1.0f;
					VectorCopy( poly[0][k].nrm, tess.normal[v] );
					tess.normal[v][3] = 0.0f;
					tess.texCoords[v][0][0] = uv[0] + poly[0][k].u * ( uv[2] - uv[0] );
					tess.texCoords[v][0][1] = uv[1] + poly[0][k].v * ( uv[3] - uv[1] );
				}
				for ( k = 1; k + 1 < num; k++ ) {
					tess.indexes[tess.numIndexes++] = v0;
					tess.indexes[tess.numIndexes++] = v0 + k;
					tess.indexes[tess.numIndexes++] = v0 + k + 1;
				}
			}
		}
#undef VRX_VERT_A
#undef VRX_VERT_B
	}
	return qtrue;
}

static qboolean R_SkinCacheOn( void );

/*
==============
R_VRX_Decals (cached)

What R_VRX_DecalsBuild lays on a surface depends only on the surface as deformed (its
vertexes, normals and triangles) and the holes and blood given. VR draws every body once for
each eye with all of that the same, and a still body keeps it from frame to frame, so the
result is kept with exactly what it was made from (memcmp, no tolerance) and copied the next
time. Nothing drawn changes. r_vrSkinCache 0: off (with the skin cache).
==============
*/
#define DCC_SLOTS       128
#define DCC_MAX_VERTS   16384
#define DCC_MAX_INDEXES 65536

typedef struct {
	qboolean    used;
	int         numVerts, numIdx, numG, outVerts, outIdx, lastUsed;
	unsigned    hash;
	int         capX, capN, capI, capG, capOX, capON, capOS, capOI;
	vec4_t      *xyz, *nrm, *oxyz, *onrm;
	vec2_t      *ost;
	int         *idx, *oidx;
	float       *g;
} decalCacheSlot_t;

static decalCacheSlot_t dcc[DCC_SLOTS];
static int dccClock;

void R_DecalCacheClear( void ) {
	int i;
	for ( i = 0; i < DCC_SLOTS; i++ ) {
		dcc[i].used = qfalse;
	}
}

static qboolean R_DCC_Grow( void **p, int *cap, int need, size_t size ) {
	void *n;
	if ( *cap >= need ) {
		return qtrue;
	}
	need = need < 256 ? 256 : need + need / 4;
	n = realloc( *p, size * need );
	if ( !n ) {
		return qfalse;
	}
	*p = n;
	*cap = need;
	return qtrue;
}

static unsigned R_DCC_Hash( const float *g, int numG, int firstVert, int numVerts, int firstIndex, int numIdx ) {
	unsigned h = 2166136261u;
	int i, step;
	union { float f; unsigned u; } c;
#define DCC_MIX( x ) { h ^= (unsigned)( x ); h *= 16777619u; }
	DCC_MIX( numVerts );
	DCC_MIX( numIdx );
	DCC_MIX( numG );
	for ( i = 0; i < numG; i += 7 ) {
		c.f = g[i];
		DCC_MIX( c.u );
	}
	step = numVerts / 16 + 1;
	for ( i = 0; i < numVerts; i += step ) {
		c.f = tess.xyz[firstVert + i][0];
		DCC_MIX( c.u );
		c.f = tess.xyz[firstVert + i][2];
		DCC_MIX( c.u );
	}
	step = numIdx / 16 + 1;
	for ( i = 0; i < numIdx; i += step ) {
		DCC_MIX( (int)tess.indexes[firstIndex + i] - firstVert );
	}
#undef DCC_MIX
	return h;
}

static qboolean R_DCC_Same( const decalCacheSlot_t *s, const float *g, int firstVert, int firstIndex ) {
	int i;
	if ( memcmp( s->g, g, sizeof( float ) * s->numG ) ||
		 memcmp( s->xyz, tess.xyz + firstVert, sizeof( vec4_t ) * s->numVerts ) ||
		 memcmp( s->nrm, tess.normal + firstVert, sizeof( vec4_t ) * s->numVerts ) ) {
		return qfalse;
	}
	for ( i = 0; i < s->numIdx; i++ ) {
		if ( (int)tess.indexes[firstIndex + i] - firstVert != s->idx[i] ) {
			return qfalse;
		}
	}
	return qtrue;
}

void R_VRX_Decals( const float *g, int firstVert, int numVerts, int firstIndex ) {
	union { float f; int i; } magic;
	int numIdx = tess.numIndexes - firstIndex, numG, count, i;
	unsigned hash;
	decalCacheSlot_t *s;
	qboolean complete;

	if ( !g || !R_SkinCacheOn() || numVerts <= 0 || numVerts > DCC_MAX_VERTS || numIdx < 0 || numIdx > DCC_MAX_INDEXES ) {
		R_VRX_DecalsBuild( g, firstVert, numVerts, firstIndex );
		return;
	}
	magic.f = g[0];
	count = (int)g[1];
	if ( magic.i != VRX_WOUND_MAGIC || count <= 0 || count > VRX_MAX_BODYWOUNDS ) {
		R_VRX_DecalsBuild( g, firstVert, numVerts, firstIndex );
		return;
	}
	numG = 2 + count * 12;
	// (the fourth parts of the vertexes and normals aren't set by the deforming, and the surface
	// is replaced by what's laid on it anyway: made the same, so they compare)
	for ( i = 0; i < numVerts; i++ ) {
		tess.xyz[firstVert + i][3] = 1.0f;
		tess.normal[firstVert + i][3] = 0.0f;
	}
	hash = R_DCC_Hash( g, numG, firstVert, numVerts, firstIndex, numIdx );
	for ( i = 0; i < DCC_SLOTS; i++ ) {
		s = &dcc[i];
		if ( !s->used || s->hash != hash || s->numVerts != numVerts || s->numIdx != numIdx || s->numG != numG ) {
			continue;
		}
		if ( !R_DCC_Same( s, g, firstVert, firstIndex ) ) {
			continue;
		}
		if ( firstVert + s->outVerts > SHADER_MAX_VERTEXES - 1 || firstIndex + s->outIdx > SHADER_MAX_INDEXES - 1 ) {
			break;      // (no room for all of it here: made again, as far as it goes)
		}
		tess.numVertexes = firstVert + s->outVerts;
		tess.numIndexes = firstIndex + s->outIdx;
		memcpy( tess.xyz + firstVert, s->oxyz, sizeof( vec4_t ) * s->outVerts );
		memcpy( tess.normal + firstVert, s->onrm, sizeof( vec4_t ) * s->outVerts );
		for ( i = 0; i < s->outVerts; i++ ) {
			tess.texCoords[firstVert + i][0][0] = s->ost[i][0];
			tess.texCoords[firstVert + i][0][1] = s->ost[i][1];
		}
		for ( i = 0; i < s->outIdx; i++ ) {
			tess.indexes[firstIndex + i] = (glIndex_t)( s->oidx[i] + firstVert );
		}
		s->lastUsed = ++dccClock;
		return;
	}

	// made, with what it was made from put by first (the build overwrites the surface)
	s = &dcc[0];
	for ( i = 0; i < DCC_SLOTS; i++ ) {
		if ( !dcc[i].used ) {
			s = &dcc[i];
			break;
		}
		if ( dcc[i].lastUsed < s->lastUsed ) {
			s = &dcc[i];
		}
	}
	s->used = qfalse;
	if ( !R_DCC_Grow( (void **)&s->xyz, &s->capX, numVerts, sizeof( vec4_t ) ) ||
		 !R_DCC_Grow( (void **)&s->nrm, &s->capN, numVerts, sizeof( vec4_t ) ) ) {
		R_VRX_DecalsBuild( g, firstVert, numVerts, firstIndex );
		return;
	}
	if ( !R_DCC_Grow( (void **)&s->idx, &s->capI, numIdx, sizeof( int ) ) || !R_DCC_Grow( (void **)&s->g, &s->capG, numG, sizeof( float ) ) ) {
		R_VRX_DecalsBuild( g, firstVert, numVerts, firstIndex );
		return;
	}
	memcpy( s->xyz, tess.xyz + firstVert, sizeof( vec4_t ) * numVerts );
	memcpy( s->nrm, tess.normal + firstVert, sizeof( vec4_t ) * numVerts );
	for ( i = 0; i < numIdx; i++ ) {
		s->idx[i] = (int)tess.indexes[firstIndex + i] - firstVert;
	}
	memcpy( s->g, g, sizeof( float ) * numG );

	complete = R_VRX_DecalsBuild( g, firstVert, numVerts, firstIndex );
	if ( !complete ) {
		return;
	}
	s->outVerts = tess.numVertexes - firstVert;
	s->outIdx = tess.numIndexes - firstIndex;
	if ( s->outVerts < 0 || s->outIdx < 0 ) {
		return;
	}
	if ( !R_DCC_Grow( (void **)&s->oxyz, &s->capOX, s->outVerts, sizeof( vec4_t ) ) ||
		 !R_DCC_Grow( (void **)&s->onrm, &s->capON, s->outVerts, sizeof( vec4_t ) ) ||
		 !R_DCC_Grow( (void **)&s->ost, &s->capOS, s->outVerts, sizeof( vec2_t ) ) ) {
		return;
	}
	if ( !R_DCC_Grow( (void **)&s->oidx, &s->capOI, s->outIdx, sizeof( int ) ) ) {
		return;
	}
	memcpy( s->oxyz, tess.xyz + firstVert, sizeof( vec4_t ) * s->outVerts );
	memcpy( s->onrm, tess.normal + firstVert, sizeof( vec4_t ) * s->outVerts );
	for ( i = 0; i < s->outVerts; i++ ) {
		s->ost[i][0] = tess.texCoords[firstVert + i][0][0];
		s->ost[i][1] = tess.texCoords[firstVert + i][0][1];
	}
	for ( i = 0; i < s->outIdx; i++ ) {
		s->oidx[i] = (int)tess.indexes[firstIndex + i] - firstVert;
	}
	s->numVerts = numVerts;
	s->numIdx = numIdx;
	s->numG = numG;
	s->hash = hash;
	s->used = qtrue;
	s->lastUsed = ++dccClock;
}

/*
==============
R_VRG_Get / R_VRG_Skin / R_VRG_Flesh

RealRTCW-VR voxel gore (qcommon/vr_gore.h, cgame cg_vrgore.c): after the pose (and a cut)
in ragdollBones, VRG_MAGIC and the address of what to draw. The skin keeps only the
triangles the cgame left whole, plus the pieces of the others round the holes (each corner
weighted from its triangle's three, so they bend with the body as it does). A second copy
of the body drawn with the shader vr_goreflesh is the wound walls instead, which the cgame
posed itself.
==============
*/
static const vrGoreDraw_t *R_VRG_Get( const mdsHeader_t *header, const refEntity_t *refent ) {
	unsigned cutMask[VRX_CUT_WORDS];
	unsigned long long addr;
	const float *g;
	vrxBits_t m;
	int cutMode;

	g = R_VRX_Trailer( header, refent, &cutMode, cutMask );
	if ( !g ) {
		return NULL;
	}
	m.f = g[0];
	if ( m.i != VRG_MAGIC ) {
		return NULL;
	}
	m.f = g[1];
	addr = (unsigned)m.i;
	m.f = g[2];
	addr |= (unsigned long long)(unsigned)m.i << 32;
	return (const vrGoreDraw_t *)(uintptr_t)addr;
}

void R_VRG_Room( const vrGoreDraw_t *gd, int *verts, int *indexes );     // tr_surface.c

static int R_VRG_SurfIndex( const mdsHeader_t *header, const mdsSurface_t *surface ) {
	const mdsSurface_t *s = ( const mdsSurface_t * )( (const byte *)header + header->ofsSurfaces );
	int i;

	for ( i = 0; i < header->numSurfaces && i < VRG_MAX_SURFS; i++ ) {
		if ( s == surface ) {
			return i;
		}
		s = ( const mdsSurface_t * )( (const byte *)s + s->ofsEnd );
	}
	return -1;
}

qboolean R_VRG_DrawMesh( int n, int numIndexes, const int *idx, void ( *put )( int i, int v ) );     // tr_surface.c

// a corner of a piece of the cut skin, weighted from its triangle's three (R_VRG_DrawMesh's put)
static struct {
	const vrGoreSurf_t *gs;
	const int   *triangles;
	int         numVerts;
	const vec4_t *xyz, *nrm;
	const float ( *st )[2];         // NULL: tess.texCoords from first
	int         first;
} vrgSkin;

static void R_VRG_SubVert( int i, int v ) {
	const float *sv = vrgSkin.gs->subVerts + i * VRG_SUBVERT_FLOATS, *w = sv + 1;
	int t = (int)sv[0], c[3], j, k;

	for ( k = 0; k < 3; k++ ) {
		c[k] = t >= 0 && t < vrgSkin.gs->numTriangles ? vrgSkin.triangles[t * 3 + k] : 0;
		if ( c[k] < 0 || c[k] >= vrgSkin.numVerts ) {
			c[k] = 0;
		}
	}
	for ( j = 0; j < 3; j++ ) {
		tess.xyz[v][j] = w[0] * vrgSkin.xyz[c[0]][j] + w[1] * vrgSkin.xyz[c[1]][j] + w[2] * vrgSkin.xyz[c[2]][j];
		tess.normal[v][j] = w[0] * vrgSkin.nrm[c[0]][j] + w[1] * vrgSkin.nrm[c[1]][j] + w[2] * vrgSkin.nrm[c[2]][j];
	}
	for ( j = 0; j < 2; j++ ) {
		if ( vrgSkin.st ) {
			tess.texCoords[v][0][j] = w[0] * vrgSkin.st[c[0]][j] + w[1] * vrgSkin.st[c[1]][j] + w[2] * vrgSkin.st[c[2]][j];
		} else {
			tess.texCoords[v][0][j] = w[0] * tess.texCoords[vrgSkin.first + c[0]][0][j] + w[1] * tess.texCoords[vrgSkin.first + c[1]][0][j] +
									  w[2] * tess.texCoords[vrgSkin.first + c[2]][0][j];
		}
		tess.texCoords[v][1][j] = 0;
	}
}

// the skin round the holes. Returns qtrue if a batch had to be drawn on the way (a big wound's
// pieces didn't fit with the rest): the surface's vertexes are no longer in tess then.
static qboolean R_VRG_Skin( const vrGoreDraw_t *gd, const mdsHeader_t *header, const mdsSurface_t *surface, int firstVert, int numVerts, int firstIndex ) {
	// the surface's own vertexes, kept when its pieces take more than one batch (a new batch
	// starts empty)
	static vec4_t xyz[MDS_MAX_VERTS], nrm[MDS_MAX_VERTS];
	static float st[MDS_MAX_VERTS][2];
	const vrGoreSurf_t *gs;
	const int *triangles;
	int s, i, k, j, numSub;

	s = R_VRG_SurfIndex( header, surface );
	if ( s < 0 || s >= gd->numSurfaces ) {
		return qfalse;
	}
	gs = &gd->surf[s];
	if ( gs->numKeep < 0 || gs->numVerts != surface->numVerts || gs->numTriangles != surface->numTriangles ||
		 numVerts != surface->numVerts ) {
		return qfalse;     // untouched, or not the model (or the detail) it was worked out for: drawn whole
	}
	triangles = ( const int * )( (const byte *)surface + surface->ofsTriangles );
	tess.numIndexes = firstIndex;
	for ( i = 0; i < gs->numKeep; i++ ) {
		int t = gs->keep[i];
		if ( t < 0 || t >= surface->numTriangles ) {
			continue;
		}
		for ( k = 0; k < 3; k++ ) {
			tess.indexes[tess.numIndexes++] = triangles[t * 3 + k] + firstVert;
		}
	}

	// the pieces with their corners shared (cg_gore.cpp subVerts / subIndexes): all of them, in
	// another batch if they must
	// (not for the blood drawn on him, which goes on to keep only the triangles under it: a new
	// batch would draw the skin with the blood's shader. A blood draw cuts it short instead.)
	if ( gs->numSub > 0 && gs->numSubVerts > 0 && gs->subVerts && gs->subIndexes &&
		 ( ( tess.numVertexes + gs->numSubVerts <= SHADER_MAX_VERTEXES - 1 && tess.numIndexes + gs->numSub * 3 <= SHADER_MAX_INDEXES - 1 ) ||
		   !tess.shader || ( Q_stricmp( tess.shader->name, "vr_bodyblood" ) && Q_stricmpn( tess.shader->name, "vr_bodywound", 12 ) &&
							 Q_stricmpn( tess.shader->name, "vr_goreblood", 12 ) ) ) ) {
		vrgSkin.gs = gs;
		vrgSkin.triangles = triangles;
		vrgSkin.numVerts = numVerts;
		if ( tess.numVertexes + gs->numSubVerts <= SHADER_MAX_VERTEXES - 1 &&
			 tess.numIndexes + gs->numSub * 3 <= SHADER_MAX_INDEXES - 1 ) {
			vrgSkin.xyz = (const vec4_t *)&tess.xyz[firstVert];
			vrgSkin.nrm = (const vec4_t *)&tess.normal[firstVert];
			vrgSkin.st = NULL;
			vrgSkin.first = firstVert;
		} else {
			if ( numVerts > MDS_MAX_VERTS ) {
				return qfalse;
			}
			for ( i = 0; i < numVerts; i++ ) {
				VectorCopy( tess.xyz[firstVert + i], xyz[i] );
				VectorCopy( tess.normal[firstVert + i], nrm[i] );
				st[i][0] = tess.texCoords[firstVert + i][0][0];
				st[i][1] = tess.texCoords[firstVert + i][0][1];
			}
			vrgSkin.xyz = (const vec4_t *)xyz;
			vrgSkin.nrm = (const vec4_t *)nrm;
			vrgSkin.st = (const float ( * )[2])st;
			vrgSkin.first = 0;
		}
		return R_VRG_DrawMesh( gs->numSubVerts, gs->numSub * 3, gs->subIndexes, R_VRG_SubVert );
	}

	// (an older cgame: a corner for each piece, cut short at the end of the batch)
	numSub = gs->numSub;
	// (never into the last slot: RB_EndSurface takes a write there for an overflow)
	if ( tess.numVertexes + numSub * 3 > SHADER_MAX_VERTEXES - 1 ) {
		numSub = ( SHADER_MAX_VERTEXES - 1 - tess.numVertexes ) / 3;
	}
	if ( tess.numIndexes + numSub * 3 > SHADER_MAX_INDEXES - 1 ) {
		numSub = ( SHADER_MAX_INDEXES - 1 - tess.numIndexes ) / 3;
	}
	if ( numSub < 0 ) {
		numSub = 0;
	}
	for ( i = 0; i < numSub; i++ ) {
		const float *sb = gs->sub + i * VRG_SUB_FLOATS;
		int t = (int)sb[0], c[3];
		if ( t < 0 || t >= surface->numTriangles ) {
			continue;
		}
		for ( k = 0; k < 3; k++ ) {
			c[k] = triangles[t * 3 + k] + firstVert;
		}
		for ( k = 0; k < 3; k++ ) {
			const float *w = sb + 1 + k * 3;
			int v = tess.numVertexes++;
			for ( j = 0; j < 3; j++ ) {
				tess.xyz[v][j] = w[0] * tess.xyz[c[0]][j] + w[1] * tess.xyz[c[1]][j] + w[2] * tess.xyz[c[2]][j];
				tess.normal[v][j] = w[0] * tess.normal[c[0]][j] + w[1] * tess.normal[c[1]][j] + w[2] * tess.normal[c[2]][j];
			}
			for ( j = 0; j < 2; j++ ) {
				tess.texCoords[v][0][j] = w[0] * tess.texCoords[c[0]][0][j] + w[1] * tess.texCoords[c[1]][0][j] + w[2] * tess.texCoords[c[2]][0][j];
				tess.texCoords[v][1][j] = 0;
			}
			tess.indexes[tess.numIndexes++] = v;
		}
	}
	return qfalse;
}

// a wound wall's vertex (R_VRG_DrawMesh's put)
static const vrGoreDraw_t *vrgFlesh;

static void R_VRG_FleshVert( int i, int v ) {
	int k;

	for ( k = 0; k < 3; k++ ) {
		tess.xyz[v][k] = vrgFlesh->fleshXyz[i * 3 + k];
		tess.normal[v][k] = vrgFlesh->fleshNormal[i * 3 + k];
	}
	for ( k = 0; k < 4; k++ ) {
		tess.vertexColors[v][k] = vrgFlesh->fleshRGBA[i * 4 + k];
	}
	tess.texCoords[v][0][0] = tess.texCoords[v][0][1] = 0;
	tess.texCoords[v][1][0] = tess.texCoords[v][1][1] = 0;
}

static void R_VRG_Flesh( const vrGoreDraw_t *gd, const mdsHeader_t *header, const mdsSurface_t *surface, int firstVert, int firstIndex ) {
	tess.numIndexes = firstIndex;       // the body's own surface isn't drawn
	tess.numVertexes = firstVert;
	if ( surface != ( const mdsSurface_t * )( (const byte *)header + header->ofsSurfaces ) ) {
		return;     // all of it, once: with the first surface
	}
	if ( gd->numFleshVerts <= 0 || !gd->fleshXyz || !gd->fleshNormal || !gd->fleshRGBA ) {
		return;
	}
	// all of it, in as many batches as it takes (past SHADER_MAX_VERTEXES a torn body's flesh
	// was not drawn at all)
	vrgFlesh = gd;
	R_VRG_DrawMesh( gd->numFleshVerts, gd->numFleshIndexes, gd->fleshIndexes, R_VRG_FleshVert );
}

/*
==============
RB_SurfaceAnim
==============
*/
/*
==============
R_SkinCache (RealRTCW-VR performance)

A skeletal surface deformed by the same bones comes out the same, vertex for vertex. In VR
every body is drawn twice (once an eye), and a bloodied or gored body is drawn again for its
blood (the whole body skinned, then all but the triangles under the blood thrown away). So
the vertexes deformed for a surface are kept, with the bones they were made with, and the
next time the same surface is asked for with exactly the same bones (memcmp, no tolerance)
they are copied instead of worked out again. Nothing drawn changes. r_vrSkinCache 0: off.
==============
*/
#define SKC_SLOTS   96

typedef struct {
	const mdsSurface_t *surf;
	int         renderCount, cutMode, numRefs, cap, lastUsed;
	unsigned    cutMask[VRX_CUT_WORDS];
	mdsBoneFrame_t bones[MDS_MAX_BONES];
	vec4_t      *xyz, *nrm;
	vec2_t      *st;
	byte        *cut;
} skinCacheSlot_t;

static skinCacheSlot_t skc[SKC_SLOTS];
static int skcClock;
static cvar_t *r_vrSkinCache;

void R_SkinCacheClear( void ) {
	int i;
	for ( i = 0; i < SKC_SLOTS; i++ ) {
		skc[i].surf = NULL;
	}
}

static qboolean R_SkinCacheOn( void ) {
	if ( !r_vrSkinCache ) {
		r_vrSkinCache = ri.Cvar_Get( "r_vrSkinCache", "1", CVAR_ARCHIVE );
	}
	return r_vrSkinCache->integer != 0 && !r_bonesDebug->integer;
}

static void R_SkinCacheKey( const int *boneList, int numRefs, mdsBoneFrame_t *out ) {
	int i;
	for ( i = 0; i < numRefs; i++ ) {
		out[i] = bones[boneList[i]];
	}
}

// the slot holding this surface with these bones, or NULL
static skinCacheSlot_t *R_SkinCacheFind( const mdsSurface_t *surface, const mdsBoneFrame_t *key, int numRefs, int renderCount,
										 int cutMode, const unsigned *cutMask ) {
	int i;

	for ( i = 0; i < SKC_SLOTS; i++ ) {
		skinCacheSlot_t *s = &skc[i];
		if ( s->surf != surface || s->renderCount != renderCount || s->numRefs != numRefs || s->cutMode != cutMode ) {
			continue;
		}
		if ( cutMode >= 0 && memcmp( s->cutMask, cutMask, sizeof( s->cutMask ) ) ) {
			continue;
		}
		if ( memcmp( s->bones, key, sizeof( mdsBoneFrame_t ) * numRefs ) ) {
			continue;
		}
		s->lastUsed = ++skcClock;
		return s;
	}
	return NULL;
}

static void R_SkinCacheStore( const mdsSurface_t *surface, const mdsBoneFrame_t *key, int numRefs, int renderCount,
							  int cutMode, const unsigned *cutMask, const vec4_t *xyz, const vec4_t *nrm,
							  vec2_t const *st, int stStride, const byte *cut ) {
	skinCacheSlot_t *s = &skc[0];
	int i;

	for ( i = 0; i < SKC_SLOTS; i++ ) {
		if ( !skc[i].surf ) {
			s = &skc[i];
			break;
		}
		if ( skc[i].lastUsed < s->lastUsed ) {
			s = &skc[i];
		}
	}
	if ( s->cap < renderCount ) {
		int cap = renderCount < 512 ? 512 : renderCount;
		vec4_t *nx = realloc( s->xyz, sizeof( vec4_t ) * cap ), *nn;
		vec2_t *ns;
		byte *nc;
		if ( nx ) {
			s->xyz = nx;
		}
		nn = realloc( s->nrm, sizeof( vec4_t ) * cap );
		if ( nn ) {
			s->nrm = nn;
		}
		ns = realloc( s->st, sizeof( vec2_t ) * cap );
		if ( ns ) {
			s->st = ns;
		}
		nc = realloc( s->cut, cap );
		if ( nc ) {
			s->cut = nc;
		}
		if ( !nx || !nn || !ns || !nc ) {
			s->surf = NULL;
			return;
		}
		s->cap = cap;
	}
	s->surf = surface;
	s->renderCount = renderCount;
	s->numRefs = numRefs;
	s->cutMode = cutMode;
	if ( cutMode >= 0 ) {
		memcpy( s->cutMask, cutMask, sizeof( s->cutMask ) );
	}
	memcpy( s->bones, key, sizeof( mdsBoneFrame_t ) * numRefs );
	memcpy( s->xyz, xyz, sizeof( vec4_t ) * renderCount );
	memcpy( s->nrm, nrm, sizeof( vec4_t ) * renderCount );
	for ( i = 0; i < renderCount; i++ ) {
		s->st[i][0] = st[i * stStride][0];
		s->st[i][1] = st[i * stStride][1];
	}
	memcpy( s->cut, cut, renderCount );
	s->lastUsed = ++skcClock;
}

void RB_SurfaceAnim( mdsSurface_t *surface ) {
	int j, k;
	refEntity_t *refent;
	int             *boneList;
	mdsHeader_t     *header;

#ifdef DBG_PROFILE_BONES
	int di = 0, dt, ldt;

	dt = ri.Milliseconds();
	ldt = dt;
#endif

	refent = &backEnd.currentEntity->e;
	boneList = ( int * )( (byte *)surface + surface->ofsBoneReferences );
	header = ( mdsHeader_t * )( (byte *)surface + surface->ofsHeader );

	R_CalcBones( header, (const refEntity_t *)refent, boneList, surface->numBoneReferences );

	DBG_SHOWTIME

	//
	// calculate LOD
	//
	// TODO: lerp the radius and origin
	VectorAdd( refent->origin, frame->localOrigin, vec );
	lodRadius = frame->radius;
	lodScale = RB_CalcMDSLod( refent, vec, lodRadius, header->lodBias, header->lodScale );


//DBG_SHOWTIME

//----(SA)	modification to allow dead skeletal bodies to go below minlod (experiment)
	if ( refent->reFlags & REFLAG_DEAD_LOD ) {
		if ( lodScale < 0.35 ) {   // allow dead to lod down to 35% (even if below surf->minLod) (%35 is arbitrary and probably not good generally.  worked for the blackguard/infantry as a test though)
			lodScale = 0.35;
		}
		render_count = (int)( (float) surface->numVerts * lodScale );

	} else {
		render_count = (int)( (float) surface->numVerts * lodScale );
		if ( render_count < surface->minLod ) {
			if ( !( refent->reFlags & REFLAG_DEAD_LOD ) ) {
				render_count = surface->minLod;
			}
		}
	}
//----(SA)	end


	if ( render_count > surface->numVerts ) {
		render_count = surface->numVerts;
	}

//DBG_SHOWTIME

	//
	// setup triangle list
	//
	{
		// RealRTCW-VR: with room for what the voxel gore adds, so a full batch is flushed first
		int goreVerts, goreIndexes;
		const vrGoreDraw_t *gd = R_VRG_Get( header, refent );
		R_VRG_Room( gd, &goreVerts, &goreIndexes );
		RB_CHECKOVERFLOW( render_count + goreVerts, surface->numTriangles * 3 + goreIndexes );
		// drawn for its wound walls (vr_goreflesh), which the cgame posed itself: none of the
		// surface is wanted, so it isn't deformed first just to be thrown away
		if ( gd && tess.shader && !Q_stricmp( tess.shader->name, "vr_goreflesh" ) ) {
			R_VRG_Flesh( gd, header, surface, tess.numVertexes, tess.numIndexes );
			return;
		}
	}

//DBG_SHOWTIME

	collapse_map   = ( int * )( ( byte * )surface + surface->ofsCollapseMap );
	triangles = ( int * )( (byte *)surface + surface->ofsTriangles );
	indexes = surface->numTriangles * 3;
	baseIndex = tess.numIndexes;
	baseVertex = tess.numVertexes;
	oldIndexes = baseIndex;

	tess.numVertexes += render_count;

	pIndexes = (glIndex_t *)&tess.indexes[baseIndex];

//DBG_SHOWTIME

	if ( render_count == surface->numVerts ) {
		for ( j = 0; j < indexes; j++ )
			pIndexes[j] = triangles[j] + baseVertex;
		tess.numIndexes += indexes;
	} else
	{
		int *collapseEnd;

		pCollapse = collapse;
		for ( j = 0; j < render_count; pCollapse++, j++ )
		{
			*pCollapse = j;
		}

		pCollapseMap = &collapse_map[render_count];
		for ( collapseEnd = collapse + surface->numVerts ; pCollapse < collapseEnd; pCollapse++, pCollapseMap++ )
		{
			*pCollapse = collapse[ *pCollapseMap ];
		}

		for ( j = 0 ; j < indexes ; j += 3 )
		{
			p0 = collapse[ *( triangles++ ) ];
			p1 = collapse[ *( triangles++ ) ];
			p2 = collapse[ *( triangles++ ) ];

			// FIXME
			// note:  serious optimization opportunity here,
			//  by sorting the triangles the following "continue"
			//  could have been made into a "break" statement.
			if ( p0 == p1 || p1 == p2 || p2 == p0 ) {
				continue;
			}

			*( pIndexes++ ) = baseVertex + p0;
			*( pIndexes++ ) = baseVertex + p1;
			*( pIndexes++ ) = baseVertex + p2;
			tess.numIndexes += 3;
		}

		baseIndex = tess.numIndexes;
	}

//DBG_SHOWTIME

	//
	// deform the vertexes by the lerped bones
	//
	numVerts = surface->numVerts;
	v = ( mdsVertex_t * )( (byte *)surface + surface->ofsVerts );
	tempVert = ( float * )( tess.xyz + baseVertex );
	tempNormal = ( float * )( tess.normal + baseVertex );
	{
		static byte cutVert[MDS_MAX_VERTS];
		unsigned cutMask[VRX_CUT_WORDS];
		int cutMode;

	R_VRX_Trailer( header, refent, &cutMode, cutMask );
	// RealRTCW-VR: the same surface with the same bones already deformed (the other eye, the
	// body drawn again for its blood): copied, not worked out again
	{
		static mdsBoneFrame_t skcKey[MDS_MAX_BONES];
		skinCacheSlot_t *hit = NULL;
		qboolean cacheable = R_SkinCacheOn() && render_count <= MDS_MAX_VERTS && surface->numBoneReferences <= MDS_MAX_BONES;
		if ( cacheable ) {
			R_SkinCacheKey( boneList, surface->numBoneReferences, skcKey );
			hit = R_SkinCacheFind( surface, skcKey, surface->numBoneReferences, render_count, cutMode, cutMask );
		}
		if ( hit ) {
			memcpy( tess.xyz + baseVertex, hit->xyz, sizeof( vec4_t ) * render_count );
			memcpy( tess.normal + baseVertex, hit->nrm, sizeof( vec4_t ) * render_count );
			for ( j = 0; j < render_count; j++ ) {
				tess.texCoords[baseVertex + j][0][0] = hit->st[j][0];
				tess.texCoords[baseVertex + j][0][1] = hit->st[j][1];
			}
			memcpy( cutVert, hit->cut, render_count );
			j = render_count;      // (skips the deforming below)
		} else {
			j = 0;
		}
	for ( ; j < render_count; j++, tempVert += 4, tempNormal += 4 ) {
		mdsWeight_t *w;
		float cutW = 0;

		VectorClear( tempVert );

		w = v->weights;
		for ( k = 0 ; k < v->numWeights ; k++, w++ ) {
			bone = &bones[w->boneIndex];
			LocalAddScaledMatrixTransformVectorTranslate( w->offset, w->boneWeight, bone->matrix, bone->translation, tempVert );
			if ( cutMode >= 0 && ( cutMask[w->boneIndex >> 5] & ( 1u << ( w->boneIndex & 31 ) ) ) ) {
				cutW += w->boneWeight;
			}
		}
		if ( j < MDS_MAX_VERTS ) {
			cutVert[j] = cutW >= 0.5f;
		}
		LocalMatrixTransformVector( v->normal, bones[v->weights[0].boneIndex].matrix, tempNormal );

		tess.texCoords[baseVertex + j][0][0] = v->texCoords[0];
		tess.texCoords[baseVertex + j][0][1] = v->texCoords[1];

		v = (mdsVertex_t *)&v->weights[v->numWeights];
	}
		if ( cacheable && !hit ) {
			R_SkinCacheStore( surface, skcKey, surface->numBoneReferences, render_count, cutMode, cutMask,
							  (const vec4_t *)( tess.xyz + baseVertex ), (const vec4_t *)( tess.normal + baseVertex ),
							  (vec2_t const *)&tess.texCoords[baseVertex][0], 2, cutVert );
		}
	}
	// RealRTCW-VR dismemberment: the triangles mostly on the cut bones dropped (the body),
	// or only those kept (the limb that came off)
	if ( cutMode >= 0 && render_count <= MDS_MAX_VERTS ) {
		int out = oldIndexes, in, cut;
		for ( in = oldIndexes; in + 2 < tess.numIndexes; in += 3 ) {
			cut = cutVert[tess.indexes[in] - baseVertex] + cutVert[tess.indexes[in + 1] - baseVertex] + cutVert[tess.indexes[in + 2] - baseVertex];
			if ( ( cut >= 2 ) != ( cutMode == 1 ) ) {
				continue;
			}
			tess.indexes[out] = tess.indexes[in];
			tess.indexes[out + 1] = tess.indexes[in + 1];
			tess.indexes[out + 2] = tess.indexes[in + 2];
			out += 3;
		}
		tess.numIndexes = out;
	}
	}
	{
		const vrGoreDraw_t *gd = R_VRG_Get( header, refent );
		if ( gd ) {
			if ( tess.shader && !Q_stricmp( tess.shader->name, "vr_goreflesh" ) ) {
				R_VRG_Flesh( gd, header, surface, baseVertex, oldIndexes );
				return;
			}
			if ( R_VRG_Skin( gd, header, surface, baseVertex, render_count, oldIndexes ) ) {
				return;     // (its pieces went on in another batch: no blood drawn on what is gone from tess)
			}
		}
	}
	if ( tess.shader && !Q_stricmp( tess.shader->name, "vr_bodyblood" ) ) {
		R_VRX_BodyBlood( header, surface, refent, baseVertex, render_count );
	}
	if ( tess.shader && ( !Q_stricmpn( tess.shader->name, "vr_bodywound", 12 ) || !Q_stricmpn( tess.shader->name, "vr_goreblood", 12 ) ) ) {
		R_VRX_BodyWounds( header, refent, baseVertex, tess.numVertexes - baseVertex, oldIndexes );     // (with the voxel gore's pieces round its holes)
		return;
	}

	DBG_SHOWTIME

#ifndef USE_OPENGLES
	if ( r_bonesDebug->integer ) {
		if ( r_bonesDebug->integer < 3 ) {
			// DEBUG: show the bones as a stick figure with axis at each bone
			int i, *boneRefs = ( int * )( (byte *)surface + surface->ofsBoneReferences );
			for ( i = 0; i < surface->numBoneReferences; i++, boneRefs++ ) {
				bonePtr = &bones[*boneRefs];

				GL_Bind( tr.whiteImage );
				qglLineWidth( 1 );
				qglBegin( GL_LINES );
				for ( j = 0; j < 3; j++ ) {
					VectorClear( vec );
					vec[j] = 1;
					qglColor3fv( vec );
					qglVertex3fv( bonePtr->translation );
					VectorMA( bonePtr->translation, 5, bonePtr->matrix[j], vec );
					qglVertex3fv( vec );
				}
				qglEnd();

				// connect to our parent if it's valid
				if ( validBones[boneInfo[*boneRefs].parent] ) {
					qglLineWidth( 2 );
					qglBegin( GL_LINES );
					qglColor3f( .6,.6,.6 );
					qglVertex3fv( bonePtr->translation );
					qglVertex3fv( bones[boneInfo[*boneRefs].parent].translation );
					qglEnd();
				}

				qglLineWidth( 1 );
			}
		}

		if ( r_bonesDebug->integer == 3 || r_bonesDebug->integer == 4 ) {
			int render_indexes = ( tess.numIndexes - oldIndexes );

			// show mesh edges
			tempVert = ( float * )( tess.xyz + baseVertex );
			tempNormal = ( float * )( tess.normal + baseVertex );

			GL_Bind( tr.whiteImage );
			qglLineWidth( 1 );
			qglBegin( GL_LINES );
			qglColor3f( .0,.0,.8 );

			pIndexes = (glIndex_t *)&tess.indexes[oldIndexes];
			for ( j = 0; j < render_indexes / 3; j++, pIndexes += 3 ) {
				qglVertex3fv( tempVert + 4 * pIndexes[0] );
				qglVertex3fv( tempVert + 4 * pIndexes[1] );

				qglVertex3fv( tempVert + 4 * pIndexes[1] );
				qglVertex3fv( tempVert + 4 * pIndexes[2] );

				qglVertex3fv( tempVert + 4 * pIndexes[2] );
				qglVertex3fv( tempVert + 4 * pIndexes[0] );
			}

			qglEnd();

//----(SA)	track debug stats
			if ( r_bonesDebug->integer == 4 ) {
				totalrv += render_count;
				totalrt += render_indexes / 3;
				totalv += surface->numVerts;
				totalt += surface->numTriangles;
			}
//----(SA)	end

			if ( r_bonesDebug->integer == 3 ) {
				ri.Printf( PRINT_ALL, "Lod %.2f  verts %4d/%4d  tris %4d/%4d  (%.2f%%)\n", lodScale, render_count, surface->numVerts, render_indexes / 3, surface->numTriangles,
						   ( float )( 100.0 * render_indexes / 3 ) / (float) surface->numTriangles );
			}
		}
	}

	if ( r_bonesDebug->integer > 1 ) {
		// dont draw the actual surface
		tess.numIndexes = oldIndexes;
		tess.numVertexes = baseVertex;
		return;
	}
#endif

#ifdef DBG_PROFILE_BONES
	Com_Printf( "\n" );
#endif

}

/*
===============
R_RecursiveBoneListAdd
===============
*/
void R_RecursiveBoneListAdd( int bi, int *boneList, int *numBones, mdsBoneInfo_t *boneInfoList ) {

	if ( boneInfoList[ bi ].parent >= 0 ) {

		R_RecursiveBoneListAdd( boneInfoList[ bi ].parent, boneList, numBones, boneInfoList );

	}

	boneList[ ( *numBones )++ ] = bi;

}


/*
===============
RE_GetSkeleton

RealRTCW-VR ragdolls: the pose of every bone of a skeletal (MDS) model as it would be
drawn for refent, in model space: 12 floats per bone (3x3 matrix rows, then the
translation), plus each bone's parent, flags (BONEFLAG_TAG) and name (32 chars each).
Returns the number of bones, 0 if the model isn't skeletal.
===============
*/
int RE_GetSkeleton( const refEntity_t *refent, int maxBones, int *parents, int *flags, char *names, float *out ) {
	model_t *mod = R_GetModelByHandle( refent->hModel );
	mdsHeader_t *header;
	mdsBoneInfo_t *info;
	int boneList[MDS_MAX_BONES];
	refEntity_t ent;
	int i, n;

	if ( !mod || mod->type != MOD_MDS || !mod->mds ) {
		return 0;
	}
	header = mod->mds;
	n = header->numBones;
	if ( n > maxBones || n > MDS_MAX_BONES ) {
		return 0;
	}
	for ( i = 0; i < n; i++ ) {
		boneList[i] = i;
	}

	ent = *refent;
	ent.ragdollBones = NULL;    // the animated pose, never a ragdoll's
	R_CalcBones( header, &ent, boneList, n );
	memset( &lastBoneEntity, 0, sizeof( lastBoneEntity ) );

	info = ( mdsBoneInfo_t * )( (byte *)header + header->ofsBones );
	for ( i = 0; i < n; i++ ) {
		float *o = out + i * 12;
		memcpy( o, bones[i].matrix, sizeof( float ) * 9 );
		VectorCopy( bones[i].translation, o + 9 );
		parents[i] = info[i].parent;
		flags[i] = info[i].flags;
		Q_strncpyz( names + i * 32, info[i].name, 32 );
	}
	return n;
}

/*
===============
R_GetBoneTag
===============
*/
int R_GetBoneTag( orientation_t *outTag, mdsHeader_t *mds, int startTagIndex, const refEntity_t *refent, const char *tagName ) {

	int i;
	mdsTag_t    *pTag;
	mdsBoneInfo_t *boneInfoList;
	int boneList[ MDS_MAX_BONES ];
	int numBones;

	if ( startTagIndex > mds->numTags ) {
		memset( outTag, 0, sizeof( *outTag ) );
		return -1;
	}

	// find the correct tag

	pTag = ( mdsTag_t * )( (byte *)mds + mds->ofsTags );

	pTag += startTagIndex;

	for ( i = startTagIndex; i < mds->numTags; i++, pTag++ ) {
		if ( !strcmp( pTag->name, tagName ) ) {
			break;
		}
	}

	if ( i >= mds->numTags ) {
		memset( outTag, 0, sizeof( *outTag ) );
		return -1;
	}

	// now build the list of bones we need to calc to get this tag's bone information

	boneInfoList = ( mdsBoneInfo_t * )( (byte *)mds + mds->ofsBones );
	numBones = 0;

	R_RecursiveBoneListAdd( pTag->boneIndex, boneList, &numBones, boneInfoList );

	// calc the bones

	R_CalcBones( (mdsHeader_t *)mds, refent, boneList, numBones );

	// now extract the orientation for the bone that represents our tag

	memcpy( outTag->axis, bones[ pTag->boneIndex ].matrix, sizeof( outTag->axis ) );
	VectorCopy( bones[ pTag->boneIndex ].translation, outTag->origin );

	return i;
}

// copied and adapted from tr_mesh.c

/*
=============
R_MDRCullModel
=============
*/

static int R_MDRCullModel( mdrHeader_t *header, trRefEntity_t *ent ) {
	vec3_t		bounds[2];
	mdrFrame_t	*oldFrame, *newFrame;
	int			i, frameSize;

	frameSize = (size_t)( &((mdrFrame_t *)0)->bones[ header->numBones ] );
	
	// compute frame pointers
	newFrame = ( mdrFrame_t * ) ( ( byte * ) header + header->ofsFrames + frameSize * ent->e.frame);
	oldFrame = ( mdrFrame_t * ) ( ( byte * ) header + header->ofsFrames + frameSize * ent->e.oldframe);

	// cull bounding sphere ONLY if this is not an upscaled entity
	if ( !ent->e.nonNormalizedAxes )
	{
		if ( ent->e.frame == ent->e.oldframe )
		{
			switch ( R_CullLocalPointAndRadius( newFrame->localOrigin, newFrame->radius ) )
			{
				// Ummm... yeah yeah I know we don't really have an md3 here.. but we pretend
				// we do. After all, the purpose of mdrs are not that different, are they?
				
				case CULL_OUT:
					tr.pc.c_sphere_cull_md3_out++;
					return CULL_OUT;

				case CULL_IN:
					tr.pc.c_sphere_cull_md3_in++;
					return CULL_IN;

				case CULL_CLIP:
					tr.pc.c_sphere_cull_md3_clip++;
					break;
			}
		}
		else
		{
			int sphereCull, sphereCullB;

			sphereCull  = R_CullLocalPointAndRadius( newFrame->localOrigin, newFrame->radius );
			if ( newFrame == oldFrame ) {
				sphereCullB = sphereCull;
			} else {
				sphereCullB = R_CullLocalPointAndRadius( oldFrame->localOrigin, oldFrame->radius );
			}

			if ( sphereCull == sphereCullB )
			{
				if ( sphereCull == CULL_OUT )
				{
					tr.pc.c_sphere_cull_md3_out++;
					return CULL_OUT;
				}
				else if ( sphereCull == CULL_IN )
				{
					tr.pc.c_sphere_cull_md3_in++;
					return CULL_IN;
				}
				else
				{
					tr.pc.c_sphere_cull_md3_clip++;
				}
			}
		}
	}
	
	// calculate a bounding box in the current coordinate system
	for (i = 0 ; i < 3 ; i++) {
		bounds[0][i] = oldFrame->bounds[0][i] < newFrame->bounds[0][i] ? oldFrame->bounds[0][i] : newFrame->bounds[0][i];
		bounds[1][i] = oldFrame->bounds[1][i] > newFrame->bounds[1][i] ? oldFrame->bounds[1][i] : newFrame->bounds[1][i];
	}

	switch ( R_CullLocalBox( bounds ) )
	{
		case CULL_IN:
			tr.pc.c_box_cull_md3_in++;
			return CULL_IN;
		case CULL_CLIP:
			tr.pc.c_box_cull_md3_clip++;
			return CULL_CLIP;
		case CULL_OUT:
		default:
			tr.pc.c_box_cull_md3_out++;
			return CULL_OUT;
	}
}

/*
=================
R_MDRComputeFogNum

=================
*/

int R_MDRComputeFogNum( mdrHeader_t *header, trRefEntity_t *ent ) {
	int				i, j;
	fog_t			*fog;
	mdrFrame_t		*mdrFrame;
	vec3_t			localOrigin;
	int frameSize;

	if ( tr.refdef.rdflags & RDF_NOWORLDMODEL ) {
		return 0;
	}
	
	frameSize = (size_t)( &((mdrFrame_t *)0)->bones[ header->numBones ] );

	// FIXME: non-normalized axis issues
	mdrFrame = ( mdrFrame_t * ) ( ( byte * ) header + header->ofsFrames + frameSize * ent->e.frame);
	VectorAdd( ent->e.origin, mdrFrame->localOrigin, localOrigin );
	for ( i = 1 ; i < tr.world->numfogs ; i++ ) {
		fog = &tr.world->fogs[i];
		for ( j = 0 ; j < 3 ; j++ ) {
			if ( localOrigin[j] - mdrFrame->radius >= fog->bounds[1][j] ) {
				break;
			}
			if ( localOrigin[j] + mdrFrame->radius <= fog->bounds[0][j] ) {
				break;
			}
		}
		if ( j == 3 ) {
			return i;
		}
	}

	return 0;
}


/*
==============
R_MDRAddAnimSurfaces
==============
*/

int R_ComputeLOD( trRefEntity_t *ent );  // Moved here to not conflict with tr_cmesh

// much stuff in there is just copied from R_AddMd3Surfaces in tr_mesh.c

void R_MDRAddAnimSurfaces( trRefEntity_t *ent ) {
	mdrHeader_t		*header;
	mdrSurface_t	*surface;
	mdrLOD_t		*lod;
	shader_t		*shader;
	skin_t		*skin;
	int				i, j;
	int				lodnum = 0;
	int				fogNum = 0;
	int				cull;
	qboolean	personalModel;

	header = (mdrHeader_t *) tr.currentModel->modelData;
	
	personalModel = (ent->e.renderfx & RF_THIRD_PERSON) && !tr.viewParms.isPortal;
	
	if ( ent->e.renderfx & RF_WRAP_FRAMES )
	{
		ent->e.frame %= header->numFrames;
		ent->e.oldframe %= header->numFrames;
	}	
	
	//
	// Validate the frames so there is no chance of a crash.
	// This will write directly into the entity structure, so
	// when the surfaces are rendered, they don't need to be
	// range checked again.
	//
	if ((ent->e.frame >= header->numFrames) 
		|| (ent->e.frame < 0)
		|| (ent->e.oldframe >= header->numFrames)
		|| (ent->e.oldframe < 0) )
	{
		ri.Printf( PRINT_DEVELOPER, "R_MDRAddAnimSurfaces: no such frame %d to %d for '%s'\n",
			   ent->e.oldframe, ent->e.frame, tr.currentModel->name );
		ent->e.frame = 0;
		ent->e.oldframe = 0;
	}

	//
	// cull the entire model if merged bounding box of both frames
	// is outside the view frustum.
	//
	cull = R_MDRCullModel (header, ent);
	if ( cull == CULL_OUT ) {
		return;
	}	

	// figure out the current LOD of the model we're rendering, and set the lod pointer respectively.
	lodnum = R_ComputeLOD(ent);
	// check whether this model has as that many LODs at all. If not, try the closest thing we got.
	if(header->numLODs <= 0)
		return;
	if(header->numLODs <= lodnum)
		lodnum = header->numLODs - 1;

	lod = (mdrLOD_t *)( (byte *)header + header->ofsLODs);
	for(i = 0; i < lodnum; i++)
	{
		lod = (mdrLOD_t *) ((byte *) lod + lod->ofsEnd);
	}
	
	// set up lighting
	if ( !personalModel || r_shadows->integer > 1 )
	{
		R_SetupEntityLighting( &tr.refdef, ent );
	}

	// fogNum?
	fogNum = R_MDRComputeFogNum( header, ent );

	surface = (mdrSurface_t *)( (byte *)lod + lod->ofsSurfaces );

	for ( i = 0 ; i < lod->numSurfaces ; i++ )
	{
		
		if(ent->e.customShader)
			shader = R_GetShaderByHandle(ent->e.customShader);
		else if(ent->e.customSkin > 0 && ent->e.customSkin < tr.numSkins)
		{
			skin = R_GetSkinByHandle(ent->e.customSkin);
			shader = tr.defaultShader;
			
			for(j = 0; j < skin->numSurfaces; j++)
			{
				if (!strcmp(skin->surfaces[j].name, surface->name))
				{
					shader = skin->surfaces[j].shader;
					break;
				}
			}
		}
		else if(surface->shaderIndex > 0)
			shader = R_GetShaderByHandle( surface->shaderIndex );
		else
			shader = tr.defaultShader;

		// we will add shadows even if the main object isn't visible in the view

		// stencil shadows can't do personal models unless I polyhedron clip
		if ( !personalModel
		        && r_shadows->integer == 2
			&& fogNum == 0
			&& !(ent->e.renderfx & ( RF_NOSHADOW | RF_DEPTHHACK ) )
			&& shader->sort == SS_OPAQUE )
		{
			R_AddDrawSurf( (void *)surface, tr.shadowShader, 0, qfalse, ATI_TESS_TRUFORM );
		}

		// projection shadows work fine with personal models
		if ( r_shadows->integer == 3
			&& fogNum == 0
			&& (ent->e.renderfx & RF_SHADOW_PLANE )
			&& shader->sort == SS_OPAQUE )
		{
			R_AddDrawSurf( (void *)surface, tr.projectionShadowShader, 0, qfalse, ATI_TESS_TRUFORM );
		}

		if ( !personalModel )
			R_AddDrawSurf( (void *)surface, shader, fogNum, qfalse, ATI_TESS_TRUFORM );

		surface = (mdrSurface_t *)( (byte *)surface + surface->ofsEnd );
	}
}

/*
==============
RB_MDRSurfaceAnim
==============
*/
void RB_MDRSurfaceAnim( mdrSurface_t *surface )
{
	int				i, j, k;
	float			frontlerp, backlerp;
	int				*triangles;
	int				indexes;
	int				baseIndex, baseVertex;
	int				numVerts;
	mdrVertex_t		*v;
	mdrHeader_t		*header;
	mdrFrame_t		*frame;
	mdrFrame_t		*oldFrame;
	mdrBone_t		bones[MDR_MAX_BONES], *bonePtr, *bone;

	int			frameSize;

	// don't lerp if lerping off, or this is the only frame, or the last frame...
	//
	if (backEnd.currentEntity->e.oldframe == backEnd.currentEntity->e.frame) 
	{
		backlerp	= 0;	// if backlerp is 0, lerping is off and frontlerp is never used
		frontlerp	= 1;
	} 
	else  
	{
		backlerp	= backEnd.currentEntity->e.backlerp;
		frontlerp	= 1.0f - backlerp;
	}

	header = (mdrHeader_t *)((byte *)surface + surface->ofsHeader);

	frameSize = (size_t)( &((mdrFrame_t *)0)->bones[ header->numBones ] );

	frame = (mdrFrame_t *)((byte *)header + header->ofsFrames +
		backEnd.currentEntity->e.frame * frameSize );
	oldFrame = (mdrFrame_t *)((byte *)header + header->ofsFrames +
		backEnd.currentEntity->e.oldframe * frameSize );

	RB_CHECKOVERFLOW( surface->numVerts, surface->numTriangles * 3 );

	triangles	= (int *) ((byte *)surface + surface->ofsTriangles);
	indexes		= surface->numTriangles * 3;
	baseIndex	= tess.numIndexes;
	baseVertex	= tess.numVertexes;
	
	// Set up all triangles.
	for (j = 0 ; j < indexes ; j++) 
	{
		tess.indexes[baseIndex + j] = baseVertex + triangles[j];
	}
	tess.numIndexes += indexes;

	//
	// lerp all the needed bones
	//
	if ( !backlerp ) 
	{
		// no lerping needed
		bonePtr = frame->bones;
	} 
	else 
	{
		bonePtr = bones;
		
		for ( i = 0 ; i < header->numBones*12 ; i++ ) 
		{
			((float *)bonePtr)[i] = frontlerp * ((float *)frame->bones)[i] + backlerp * ((float *)oldFrame->bones)[i];
		}
	}

	//
	// deform the vertexes by the lerped bones
	//
	numVerts = surface->numVerts;
	v = (mdrVertex_t *) ((byte *)surface + surface->ofsVerts);
	for ( j = 0; j < numVerts; j++ ) 
	{
		vec3_t	tempVert, tempNormal;
		mdrWeight_t	*w;

		VectorClear( tempVert );
		VectorClear( tempNormal );
		w = v->weights;
		for ( k = 0 ; k < v->numWeights ; k++, w++ ) 
		{
			bone = bonePtr + w->boneIndex;
			
			tempVert[0] += w->boneWeight * ( DotProduct( bone->matrix[0], w->offset ) + bone->matrix[0][3] );
			tempVert[1] += w->boneWeight * ( DotProduct( bone->matrix[1], w->offset ) + bone->matrix[1][3] );
			tempVert[2] += w->boneWeight * ( DotProduct( bone->matrix[2], w->offset ) + bone->matrix[2][3] );
			
			tempNormal[0] += w->boneWeight * DotProduct( bone->matrix[0], v->normal );
			tempNormal[1] += w->boneWeight * DotProduct( bone->matrix[1], v->normal );
			tempNormal[2] += w->boneWeight * DotProduct( bone->matrix[2], v->normal );
		}

		tess.xyz[baseVertex + j][0] = tempVert[0];
		tess.xyz[baseVertex + j][1] = tempVert[1];
		tess.xyz[baseVertex + j][2] = tempVert[2];

		tess.normal[baseVertex + j][0] = tempNormal[0];
		tess.normal[baseVertex + j][1] = tempNormal[1];
		tess.normal[baseVertex + j][2] = tempNormal[2];

		tess.texCoords[baseVertex + j][0][0] = v->texCoords[0];
		tess.texCoords[baseVertex + j][0][1] = v->texCoords[1];

		v = (mdrVertex_t *)&v->weights[v->numWeights];
	}

	tess.numVertexes += surface->numVerts;
}


#define MC_MASK_X ((1<<(MC_BITS_X))-1)
#define MC_MASK_Y ((1<<(MC_BITS_Y))-1)
#define MC_MASK_Z ((1<<(MC_BITS_Z))-1)
#define MC_MASK_VECT ((1<<(MC_BITS_VECT))-1)

#define MC_SCALE_VECT (1.0f/(float)((1<<(MC_BITS_VECT-1))-2))

#define MC_POS_X (0)
#define MC_SHIFT_X (0)

#define MC_POS_Y ((((MC_BITS_X))/8))
#define MC_SHIFT_Y ((((MC_BITS_X)%8)))

#define MC_POS_Z ((((MC_BITS_X+MC_BITS_Y))/8))
#define MC_SHIFT_Z ((((MC_BITS_X+MC_BITS_Y)%8)))

#define MC_POS_V11 ((((MC_BITS_X+MC_BITS_Y+MC_BITS_Z))/8))
#define MC_SHIFT_V11 ((((MC_BITS_X+MC_BITS_Y+MC_BITS_Z)%8)))

#define MC_POS_V12 ((((MC_BITS_X+MC_BITS_Y+MC_BITS_Z+MC_BITS_VECT))/8))
#define MC_SHIFT_V12 ((((MC_BITS_X+MC_BITS_Y+MC_BITS_Z+MC_BITS_VECT)%8)))

#define MC_POS_V13 ((((MC_BITS_X+MC_BITS_Y+MC_BITS_Z+MC_BITS_VECT*2))/8))
#define MC_SHIFT_V13 ((((MC_BITS_X+MC_BITS_Y+MC_BITS_Z+MC_BITS_VECT*2)%8)))

#define MC_POS_V21 ((((MC_BITS_X+MC_BITS_Y+MC_BITS_Z+MC_BITS_VECT*3))/8))
#define MC_SHIFT_V21 ((((MC_BITS_X+MC_BITS_Y+MC_BITS_Z+MC_BITS_VECT*3)%8)))

#define MC_POS_V22 ((((MC_BITS_X+MC_BITS_Y+MC_BITS_Z+MC_BITS_VECT*4))/8))
#define MC_SHIFT_V22 ((((MC_BITS_X+MC_BITS_Y+MC_BITS_Z+MC_BITS_VECT*4)%8)))

#define MC_POS_V23 ((((MC_BITS_X+MC_BITS_Y+MC_BITS_Z+MC_BITS_VECT*5))/8))
#define MC_SHIFT_V23 ((((MC_BITS_X+MC_BITS_Y+MC_BITS_Z+MC_BITS_VECT*5)%8)))

#define MC_POS_V31 ((((MC_BITS_X+MC_BITS_Y+MC_BITS_Z+MC_BITS_VECT*6))/8))
#define MC_SHIFT_V31 ((((MC_BITS_X+MC_BITS_Y+MC_BITS_Z+MC_BITS_VECT*6)%8)))

#define MC_POS_V32 ((((MC_BITS_X+MC_BITS_Y+MC_BITS_Z+MC_BITS_VECT*7))/8))
#define MC_SHIFT_V32 ((((MC_BITS_X+MC_BITS_Y+MC_BITS_Z+MC_BITS_VECT*7)%8)))

#define MC_POS_V33 ((((MC_BITS_X+MC_BITS_Y+MC_BITS_Z+MC_BITS_VECT*8))/8))
#define MC_SHIFT_V33 ((((MC_BITS_X+MC_BITS_Y+MC_BITS_Z+MC_BITS_VECT*8)%8)))

void MC_UnCompress(float mat[3][4],const unsigned char * comp)
{
	int val;

	val=(int)((unsigned short *)(comp))[0];
	val-=1<<(MC_BITS_X-1);
	mat[0][3]=((float)(val))*MC_SCALE_X;

	val=(int)((unsigned short *)(comp))[1];
	val-=1<<(MC_BITS_Y-1);
	mat[1][3]=((float)(val))*MC_SCALE_Y;

	val=(int)((unsigned short *)(comp))[2];
	val-=1<<(MC_BITS_Z-1);
	mat[2][3]=((float)(val))*MC_SCALE_Z;

	val=(int)((unsigned short *)(comp))[3];
	val-=1<<(MC_BITS_VECT-1);
	mat[0][0]=((float)(val))*MC_SCALE_VECT;

	val=(int)((unsigned short *)(comp))[4];
	val-=1<<(MC_BITS_VECT-1);
	mat[0][1]=((float)(val))*MC_SCALE_VECT;

	val=(int)((unsigned short *)(comp))[5];
	val-=1<<(MC_BITS_VECT-1);
	mat[0][2]=((float)(val))*MC_SCALE_VECT;


	val=(int)((unsigned short *)(comp))[6];
	val-=1<<(MC_BITS_VECT-1);
	mat[1][0]=((float)(val))*MC_SCALE_VECT;

	val=(int)((unsigned short *)(comp))[7];
	val-=1<<(MC_BITS_VECT-1);
	mat[1][1]=((float)(val))*MC_SCALE_VECT;

	val=(int)((unsigned short *)(comp))[8];
	val-=1<<(MC_BITS_VECT-1);
	mat[1][2]=((float)(val))*MC_SCALE_VECT;


	val=(int)((unsigned short *)(comp))[9];
	val-=1<<(MC_BITS_VECT-1);
	mat[2][0]=((float)(val))*MC_SCALE_VECT;

	val=(int)((unsigned short *)(comp))[10];
	val-=1<<(MC_BITS_VECT-1);
	mat[2][1]=((float)(val))*MC_SCALE_VECT;

	val=(int)((unsigned short *)(comp))[11];
	val-=1<<(MC_BITS_VECT-1);
	mat[2][2]=((float)(val))*MC_SCALE_VECT;
}

