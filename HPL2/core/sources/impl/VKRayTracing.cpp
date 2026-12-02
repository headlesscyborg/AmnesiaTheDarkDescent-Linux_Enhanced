/*
 * Copyright © 2009-2020 Frictional Games
 *
 * This file is part of Amnesia: The Dark Descent.
 *
 * Amnesia: The Dark Descent is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * Amnesia: The Dark Descent is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with Amnesia: The Dark Descent.  If not, see <https://www.gnu.org/licenses/>.
 */

#include "impl/VKRayTracing.h"

#include "impl/VKVertexBuffer.h"
#include "impl/VKFrameBuffer.h"
#include "impl/VKTexture.h"

#include "system/LowLevelSystem.h"
#include "math/Math.h"

#include <cstring>
#include <cstdlib>
#include <algorithm>

namespace hpl {

	//////////////////////////////////////////////////////////////////////////
	// SHADERS
	//////////////////////////////////////////////////////////////////////////

	//-----------------------------------------------------------------------

	static const char *ksRTVertex =
		"#version 460\n"
		"void main()\n"
		"{\n"
		"	vec2 uv = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);\n"
		"	gl_Position = vec4(uv * 2.0 - 1.0, 0.0, 1.0);\n"
		"}\n";

	// Ray query ambient occlusion. Reconstructs the world position and normal
	// from the gbuffer depth/normal textures (same decode as the deferred
	// light shaders: 32 bit gbuffer stores linear depth packed with
	// PackFloatInVec3 and normals biased to [0,1], 64 bit stores the raw view
	// space position and normal) and casts a cosine weighted hemisphere of
	// rays against the world space TLAS. Output is a light factor in [0,1]
	// (1 = unoccluded), the same convention the engine SSAO texture uses.
	static const char *ksRTAOFrag =
		"#version 460\n"
		"#extension GL_EXT_ray_query : require\n"
		"layout(set=0, binding=0) uniform accelerationStructureEXT uTLAS;\n"
		"layout(set=0, binding=1) uniform sampler2D uDepth;\n"
		"layout(set=0, binding=2) uniform sampler2D uNormal;\n"
		"layout(push_constant) uniform cParams\n"
		"{\n"
		"	mat4 mtxInvView;\n"
		"	vec4 a;	// invP00, invP11, farPlane, gbufferScale\n"
		"	vec4 b;	// radius, intensity, rayCount, tMin\n"
		"	vec4 c;	// targetW, targetH, gbufferType (0=32bit packed depth, 1=64bit position), unused\n"
		"} u;\n"
		"layout(location=0) out vec4 outAO;\n"
		"\n"
		"float UnpackVec3ToFloat(vec3 v)\n"
		"{\n"
		"	return dot(v, vec3(1.0, 1.0/255.0, 1.0/(255.0*255.0)));\n"
		"}\n"
		"\n"
		"float Hash(vec2 p)\n"
		"{\n"
		"	vec3 p3 = fract(vec3(p.xyx) * 0.1031);\n"
		"	p3 += dot(p3, p3.yzx + 33.33);\n"
		"	return fract((p3.x + p3.y) * p3.z);\n"
		"}\n"
		"\n"
		// Cosine weighted hemisphere around n, stable per pixel and ray index.
		"vec3 HemiDir(vec3 n, vec2 pix, int i)\n"
		"{\n"
		"	float u1 = Hash(pix * 1.3717 + vec2(i * 17.17, i * 3.31));\n"
		"	float u2 = Hash(pix * 0.7313 + vec2(i * 7.77, i * 1.13));\n"
		"	float r = sqrt(u1);\n"
		"	float phi = 6.2831853 * u2;\n"
		"	vec3 t = normalize(abs(n.z) < 0.9 ? cross(vec3(0.0, 0.0, 1.0), n) : cross(vec3(1.0, 0.0, 0.0), n));\n"
		"	vec3 b = cross(n, t);\n"
		"	return normalize(t * (r * cos(phi)) + b * (r * sin(phi)) + n * sqrt(max(0.0, 1.0 - u1)));\n"
		"}\n"
		"\n"
		"void main()\n"
		"{\n"
		"	ivec2 gcoord = ivec2(gl_FragCoord.xy * u.a.w);\n"
		"	vec4 dval = texelFetch(uDepth, gcoord, 0);\n"
		"	vec4 nval = texelFetch(uNormal, gcoord, 0);\n"
		"\n"
		"	vec3 pView;\n"
		"	vec3 nView;\n"
		"	if(u.c.z < 0.5)\n"
		"	{\n"
		"		// 32 bit gbuffer: packed linear depth + biased normal\n"
		"		float fDepth = UnpackVec3ToFloat(dval.xyz);\n"
		"		if(fDepth <= 0.00001 || fDepth >= 0.9999) { outAO = vec4(1.0); return; }\n"
		"		vec2 ndc = gl_FragCoord.xy / u.c.xy * 2.0 - 1.0;\n"
		"		vec3 vDir = vec3(ndc.x * u.a.x, ndc.y * u.a.y, -1.0);\n"
		"		pView = vDir * (fDepth * u.a.z);\n"
		"		nView = nval.xyz * 2.0 - 1.0;\n"
		"	}\n"
		"	else\n"
		"	{\n"
		"		// 64 bit gbuffer: raw view position + view normal\n"
		"		pView = dval.xyz;\n"
		"		if(dot(pView, pView) < 0.0001 || -pView.z >= u.a.z * 0.9999) { outAO = vec4(1.0); return; }\n"
		"		nView = nval.xyz;\n"
		"	}\n"
		"	if(dot(nView, nView) < 0.01) { outAO = vec4(1.0); return; }\n"
		"\n"
		// The push-constant matrix is transposed on the CPU, matching the
		// column-major matrix convention used by the rest of the Vulkan backend.
		"	vec3 pWorld = (u.mtxInvView * vec4(pView, 1.0)).xyz;\n"
		"	vec3 nWorld = normalize((u.mtxInvView * vec4(normalize(nView), 0.0)).xyz);\n"
		"	vec3 org = pWorld + nWorld * 0.02;\n"
		"\n"
		"	int rays = int(u.b.z + 0.5);\n"
		"	float occ = 0.0;\n"
		"	for(int i = 0; i < rays; ++i)\n"
		"	{\n"
		"		vec3 dir = HemiDir(nWorld, gl_FragCoord.xy, i);\n"
		"		rayQueryEXT q;\n"
		"		rayQueryInitializeEXT(q, uTLAS, gl_RayFlagsOpaqueEXT | gl_RayFlagsTerminateOnFirstHitEXT, 0x02, org, u.b.w, dir, u.b.x);\n"
		"		while(rayQueryProceedEXT(q)) {}\n"
		"		if(rayQueryGetIntersectionTypeEXT(q, true) == gl_RayQueryCommittedIntersectionTriangleEXT)\n"
		"		{\n"
		"			float t = rayQueryGetIntersectionTEXT(q, true);\n"
		"			float w = max(0.0, 1.0 - t / u.b.x);\n"
		"			occ += w * w;\n"
		"		}\n"
		"	}\n"
		"	float ao = clamp(1.0 - u.b.y * (occ / float(rays)), 0.0, 1.0);\n"
		"	outAO = vec4(ao, ao, ao, 1.0);\n"
		"}\n";

	// Ray query shadow mask. Same gbuffer decode as the AO pass; each pixel
	// inside the light's clip rect casts rays from the surface position
	// (offset along the normal) towards random points on a sphere of
	// sourceRadius around the light. The ray's tMax ends just before the
	// light sample so a caster sitting exactly on the light still counts.
	// Pixels outside the light radius or facing away are written as fully
	// lit (the light shader zeroes them anyway). Output is the visible
	// fraction in [0,1].
	static const char *ksRTShadowFrag =
		"#version 460\n"
		"#extension GL_EXT_ray_query : require\n"
		"layout(set=0, binding=0) uniform accelerationStructureEXT uTLAS;\n"
		"layout(set=0, binding=1) uniform sampler2D uDepth;\n"
		"layout(set=0, binding=2) uniform sampler2D uNormal;\n"
		"layout(push_constant) uniform cParams\n"
		"{\n"
		"	mat4 mtxInvView;\n"
		"	vec4 a;	// invP00, invP11, farPlane, gbufferScale\n"
		"	vec4 b;	// lightPosWorld.xyz, lightRadius\n"
		"	vec4 c;	// targetW, targetH, gbufferType (0=32bit packed depth, 1=64bit position), rayCount\n"
		"	vec4 d;	// sourceRadius, tMin, normalBias, debugMode\n"
		"} u;\n"
		"layout(location=0) out vec4 outVis;\n"
		"\n"
		"float UnpackVec3ToFloat(vec3 v)\n"
		"{\n"
		"	return dot(v, vec3(1.0, 1.0/255.0, 1.0/(255.0*255.0)));\n"
		"}\n"
		"\n"
		"float Hash(vec2 p)\n"
		"{\n"
		"	vec3 p3 = fract(vec3(p.xyx) * 0.1031);\n"
		"	p3 += dot(p3, p3.yzx + 33.33);\n"
		"	return fract((p3.x + p3.y) * p3.z);\n"
		"}\n"
		"\n"
		// Deterministic direction on the unit sphere, stable per pixel/ray.
		"vec3 SphereDir(vec2 pix, int i)\n"
		"{\n"
		"	float u1 = Hash(pix * 1.9117 + vec2(i * 13.73, i * 5.19));\n"
		"	float u2 = Hash(pix * 0.5713 + vec2(i * 3.37, i * 9.11));\n"
		"	float z = u1 * 2.0 - 1.0;\n"
		"	float phi = 6.2831853 * u2;\n"
		"	float r = sqrt(max(0.0, 1.0 - z * z));\n"
		"	return vec3(r * cos(phi), r * sin(phi), z);\n"
		"}\n"
		"\n"
		// Single center-light visibility ray used by HPL_RT_SHADOW_DEBUG modes.
		"float CenterVis(vec3 org, vec3 target, float tMin)\n"
		"{\n"
		"	vec3 delta = target - org;\n"
		"	float len = length(delta);\n"
		"	float tMax = len - 0.02;\n"
		"	if(len <= 0.0001 || tMax <= tMin) return 1.0;\n"
		"	vec3 dir = delta / len;\n"
		"	rayQueryEXT q;\n"
		"	rayQueryInitializeEXT(q, uTLAS, gl_RayFlagsOpaqueEXT | gl_RayFlagsTerminateOnFirstHitEXT, 0x01, org, tMin, dir, tMax);\n"
		"	while(rayQueryProceedEXT(q)) {}\n"
		"	return rayQueryGetIntersectionTypeEXT(q, true) == gl_RayQueryCommittedIntersectionTriangleEXT ? 0.0 : 1.0;\n"
		"}\n"
		"\n"
		"void main()\n"
		"{\n"
		"	ivec2 gcoord = ivec2(gl_FragCoord.xy * u.a.w);\n"
		"	vec4 dval = texelFetch(uDepth, gcoord, 0);\n"
		"	vec4 nval = texelFetch(uNormal, gcoord, 0);\n"
		"\n"
		"	vec3 pView;\n"
		"	vec3 nView;\n"
		"	if(u.c.z < 0.5)\n"
		"	{\n"
		"		float fDepth = UnpackVec3ToFloat(dval.xyz);\n"
		"		if(fDepth <= 0.00001 || fDepth >= 0.9999) { outVis = vec4(1.0); return; }\n"
		"		vec2 ndc = gl_FragCoord.xy / u.c.xy * 2.0 - 1.0;\n"
		"		vec3 vDir = vec3(ndc.x * u.a.x, ndc.y * u.a.y, -1.0);\n"
		"		pView = vDir * (fDepth * u.a.z);\n"
		"		nView = nval.xyz * 2.0 - 1.0;\n"
		"	}\n"
		"	else\n"
		"	{\n"
		"		pView = dval.xyz;\n"
		"		if(dot(pView, pView) < 0.0001 || -pView.z >= u.a.z * 0.9999) { outVis = vec4(1.0); return; }\n"
		"		nView = nval.xyz;\n"
		"	}\n"
		"	if(dot(nView, nView) < 0.01) { outVis = vec4(1.0); return; }\n"
		"\n"
		"	vec3 pWorld = (u.mtxInvView * vec4(pView, 1.0)).xyz;\n"
		"	vec3 nWorld = normalize((u.mtxInvView * vec4(normalize(nView), 0.0)).xyz);\n"
		"\n"
		"	vec3 toLight = u.b.xyz - pWorld;\n"
		"	float dist = length(toLight);\n"
		"	vec3 lDir = toLight / max(dist, 0.0001);\n"
		"\n"
		"	if(u.d.w >= 7.5) { outVis = vec4(0.5); return; } // rasterized/scissored pixels\n"
		"	if(u.d.w >= 0.5)\n"
		"	{\n"
		"		float dbg = 0.0;\n"
		"		if(u.d.w < 1.5) dbg = clamp(length(pView) / 20.0, 0.0, 1.0);\n"
		"		else if(u.d.w < 2.5) dbg = nWorld.y * 0.5 + 0.5;\n"
		"		else if(u.d.w < 3.5) dbg = dot(nWorld, lDir) * 0.5 + 0.5;\n"
		"		else if(u.d.w < 4.5) dbg = clamp(dist / max(u.b.w, 0.0001), 0.0, 1.0);\n"
		"		else if(u.d.w < 5.5) dbg = CenterVis(pWorld, u.b.xyz, 0.001);\n"
		"		else if(u.d.w < 6.5) dbg = CenterVis(pWorld + nWorld * u.d.z, u.b.xyz, u.d.y);\n"
		"		else dbg = CenterVis(pWorld + nWorld * 0.2, u.b.xyz, u.d.y);\n"
		"		outVis = vec4(dbg, dbg, dbg, 1.0);\n"
		"		return;\n"
		"	}\n"
		"\n"
		"	if(dist >= u.b.w) { outVis = vec4(1.0); return; }\n"
		"	if(dot(nWorld, lDir) <= 0.0) { outVis = vec4(1.0); return; }\n"
		"\n"
		"	vec3 org = pWorld + nWorld * u.d.z;\n"
		"	int rays = int(u.c.w + 0.5);\n"
		"	float occ = 0.0;\n"
		"	for(int i = 0; i < rays; ++i)\n"
		"	{\n"
		"		vec3 target = u.b.xyz + SphereDir(gl_FragCoord.xy, i) * u.d.x;\n"
		"		vec3 dir = target - org;\n"
		"		float tMax = length(dir) - 0.02;\n"
		"		if(tMax <= u.d.y) continue;	// count as lit\n"
		"		dir /= length(dir);\n"
		"		rayQueryEXT q;\n"
		"		rayQueryInitializeEXT(q, uTLAS, gl_RayFlagsOpaqueEXT | gl_RayFlagsTerminateOnFirstHitEXT, 0x01, org, u.d.y, dir, tMax);\n"
		"		while(rayQueryProceedEXT(q)) {}\n"
		"		if(rayQueryGetIntersectionTypeEXT(q, true) == gl_RayQueryCommittedIntersectionTriangleEXT)\n"
		"			occ += 1.0;\n"
		"	}\n"
		"	float vis = clamp(1.0 - occ / float(rays), 0.0, 1.0);\n"
		"	outVis = vec4(vis, vis, vis, 1.0);\n"
		"}\n";

	// Hybrid reflections. Same gbuffer decode as the AO pass; each pixel
	// with enough specular traces reflection rays in world space. A hit is
	// shaded by projecting the world hit point back into the current view:
	// it must land on screen and match the gbuffer depth there (the hit
	// must actually be visible on screen), then the copied scene color at
	// that pixel is used. Specular comes from the gbuffer alpha channels
	// (normal .w = intensity, depth .w = power); the jitter cone narrows
	// with specular power. The view matrix is rebuilt from the rigid
	// inverse view as R^T * (p - t) so no extra matrix push constants are
	// needed. The result is additive blended into the accumulation target.
	static const char *ksRTReflFrag =
		"#version 460\n"
		"#extension GL_EXT_ray_query : require\n"
		"layout(set=0, binding=0) uniform accelerationStructureEXT uTLAS;\n"
		"layout(set=0, binding=1) uniform sampler2D uDepth;\n"
		"layout(set=0, binding=2) uniform sampler2D uNormal;\n"
		"layout(set=0, binding=3) uniform sampler2D uScene;\n"
		"layout(set=0, binding=4) uniform sampler2D uSpec;\n"
		"layout(push_constant) uniform cParams\n"
		"{\n"
		"	mat4 mtxInvView;\n"
		"	vec4 a;	// invP00, invP11, farPlane, gbufferScale\n"
		"	vec4 b;	// intensity, maxDistance, rayCount, tMin\n"
		"	vec4 c;	// targetW, targetH, gbufferType, depthTolerance\n"
		"	vec4 d;	// specThreshold, normalBias, useSpecTexture, debugMode\n"
		"} u;\n"
		"layout(location=0) out vec4 outColor;\n"
		"\n"
		"float UnpackVec3ToFloat(vec3 v)\n"
		"{\n"
		"	return dot(v, vec3(1.0, 1.0/255.0, 1.0/(255.0*255.0)));\n"
		"}\n"
		"\n"
		"float Hash(vec2 p)\n"
		"{\n"
		"	vec3 p3 = fract(vec3(p.xyx) * 0.1031);\n"
		"	p3 += dot(p3, p3.yzx + 33.33);\n"
		"	return fract((p3.x + p3.y) * p3.z);\n"
		"}\n"
		"\n"
		// Deterministic direction in a tangent-plane cone, stable per pixel/ray.
		"vec3 ConeDir(vec3 center, vec2 pix, int i, float maxTan)\n"
		"{\n"
		"	float u1 = Hash(pix * 1.9117 + vec2(i * 13.73, i * 5.19));\n"
		"	float u2 = Hash(pix * 0.5713 + vec2(i * 3.37, i * 9.11));\n"
		"	vec3 up = abs(center.y) < 0.999 ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0);\n"
		"	vec3 tangent = normalize(cross(up, center));\n"
		"	vec3 bitangent = cross(center, tangent);\n"
		"	float phi = 6.2831853 * u2;\n"
		"	float r = maxTan * sqrt(u1);\n"
		"	return normalize(center + (tangent * cos(phi) + bitangent * sin(phi)) * r);\n"
		"}\n"
		"\n"
		// Positive view depth (-viewZ) stored at a gbuffer texel.
		"float StoredViewDepth(ivec2 g)\n"
		"{\n"
		"	vec4 dv = texelFetch(uDepth, g, 0);\n"
		"	if(u.c.z < 0.5) return UnpackVec3ToFloat(dv.xyz) * u.a.z;\n"
		"	return -dv.z;\n"
		"}\n"
		"\n"
		"void main()\n"
		"{\n"
		"	ivec2 gcoord = ivec2(gl_FragCoord.xy * u.a.w);\n"
		"	vec4 dval = texelFetch(uDepth, gcoord, 0);\n"
		"	vec4 nval = texelFetch(uNormal, gcoord, 0);\n"
		"\n"
		"	vec2 spec = u.d.z > 0.5 ? texelFetch(uSpec, gcoord, 0).xy : vec2(nval.w, dval.w);\n"
		"	float specInt = spec.x;\n"
		"	float specPow = spec.y;\n"
		"	if(u.d.w >= 5.5 && u.d.w < 6.5) { outColor = vec4(1.0, 0.0, 1.0, 0.0); return; }\n"
		"	if(u.d.w >= 0.5 && u.d.w < 3.5)\n"
		"	{\n"
		"		float dbg = u.d.w < 1.5 ? specInt : (u.d.w < 2.5 ? specPow : (specInt >= u.d.x ? 1.0 : 0.0));\n"
		"		outColor = vec4(dbg, dbg, dbg, 0.0);\n"
		"		return;\n"
		"	}\n"
		"	if(specInt < u.d.x) { outColor = vec4(0.0); return; }\n"
		"\n"
		"	vec3 pView;\n"
		"	vec3 nView;\n"
		"	if(u.c.z < 0.5)\n"
		"	{\n"
		"		float fDepth = UnpackVec3ToFloat(dval.xyz);\n"
		"		if(fDepth <= 0.00001 || fDepth >= 0.9999) { outColor = vec4(0.0); return; }\n"
		"		vec2 ndc = gl_FragCoord.xy / u.c.xy * 2.0 - 1.0;\n"
		"		vec3 vDir = vec3(ndc.x * u.a.x, ndc.y * u.a.y, -1.0);\n"
		"		pView = vDir * (fDepth * u.a.z);\n"
		"		nView = nval.xyz * 2.0 - 1.0;\n"
		"	}\n"
		"	else\n"
		"	{\n"
		"		pView = dval.xyz;\n"
		"		if(dot(pView, pView) < 0.0001 || -pView.z >= u.a.z * 0.9999) { outColor = vec4(0.0); return; }\n"
		"		nView = nval.xyz;\n"
		"	}\n"
		"	if(dot(nView, nView) < 0.01) { outColor = vec4(0.0); return; }\n"
		"\n"
		// The inverse view rotation is R^T because the camera transform is rigid.
		"	vec3 pWorld = (u.mtxInvView * vec4(pView, 1.0)).xyz;\n"
		"	vec3 nWorld = normalize((u.mtxInvView * vec4(normalize(nView), 0.0)).xyz);\n"
		"	vec3 camPos = u.mtxInvView[3].xyz;\n"
		"	mat3 mtxViewRot = transpose(mat3(u.mtxInvView));\n"
		"\n"
		"	vec3 vDirW = normalize(pWorld - camPos);\n"
		"	vec3 rDir = reflect(vDirW, nWorld);\n"
		"	if(dot(rDir, nWorld) <= 0.0) { outColor = vec4(0.0); return; }\n"
		"\n"
		"	float ndv = clamp(dot(nWorld, -vDirW), 0.0, 1.0);\n"
		"	float fres = 0.2 + 0.8 * pow(1.0 - ndv, 5.0);\n"
		"	float specGloss = exp2(specPow * 10.0) + 1.0;\n"
		"	float cone = clamp(1.0 / sqrt(specGloss), 0.02, 0.6);\n"
		"\n"
		"	vec3 org = pWorld + nWorld * u.d.y;\n"
		"\n"
		"	if(u.d.w >= 3.5 && u.d.w < 5.5)\n"
		"	{\n"
		"		vec3 dbgDir = normalize(rDir);\n"
		"		rayQueryEXT dbgQuery;\n"
		"		rayQueryInitializeEXT(dbgQuery, uTLAS, gl_RayFlagsOpaqueEXT | gl_RayFlagsTerminateOnFirstHitEXT, 0x02, org, u.b.w, dbgDir, u.b.y);\n"
		"		while(rayQueryProceedEXT(dbgQuery)) {}\n"
		"		if(rayQueryGetIntersectionTypeEXT(dbgQuery, true) != gl_RayQueryCommittedIntersectionTriangleEXT) { outColor = vec4(0.0); return; }\n"
		"		if(u.d.w < 4.5) { outColor = vec4(1.0, 0.0, 0.0, 0.0); return; }\n"
		"		float dbgT = rayQueryGetIntersectionTEXT(dbgQuery, true);\n"
		"		vec3 dbgHitW = org + dbgDir * dbgT;\n"
		"		vec3 dbgHView = mtxViewRot * (dbgHitW - camPos);\n"
		"		float dbgHz = -dbgHView.z;\n"
		"		if(dbgHz <= 0.001) { outColor = vec4(0.0); return; }\n"
		"		vec2 dbgNdc = dbgHView.xy / (vec2(u.a.x, u.a.y) * dbgHz);\n"
		"		vec2 dbgPx = (dbgNdc * 0.5 + 0.5) * u.c.xy;\n"
		"		if(dbgPx.x < 0.0 || dbgPx.y < 0.0 || dbgPx.x >= u.c.x || dbgPx.y >= u.c.y) { outColor = vec4(0.0); return; }\n"
		"		float dbgSz = StoredViewDepth(ivec2(dbgPx * u.a.w));\n"
		"		bool dbgOk = dbgSz > 0.001 && dbgSz < u.a.z * 0.9999 && abs(dbgSz - dbgHz) <= max(0.05, dbgSz * u.c.w);\n"
		"		outColor = dbgOk ? vec4(0.0, 1.0, 0.0, 0.0) : vec4(0.0);\n"
		"		return;\n"
		"	}\n"
		"\n"
		"	int rays = int(u.b.z + 0.5);\n"
		"	vec3 acc = vec3(0.0);\n"
		"	for(int i = 0; i < rays; ++i)\n"
		"	{\n"
		"		vec3 dir = ConeDir(rDir, gl_FragCoord.xy, i * 7 + 3, cone);\n"
		"		if(dot(dir, nWorld) <= 0.0) continue;\n"
		"		rayQueryEXT q;\n"
		"		rayQueryInitializeEXT(q, uTLAS, gl_RayFlagsOpaqueEXT | gl_RayFlagsTerminateOnFirstHitEXT, 0x02, org, u.b.w, dir, u.b.y);\n"
		"		while(rayQueryProceedEXT(q)) {}\n"
		"		if(rayQueryGetIntersectionTypeEXT(q, true) != gl_RayQueryCommittedIntersectionTriangleEXT) continue;\n"
		"		float t = rayQueryGetIntersectionTEXT(q, true);\n"
		"		vec3 hitW = org + dir * t;\n"
		"		vec3 hView = mtxViewRot * (hitW - camPos);\n"
		"		float hz = -hView.z;\n"
		"		if(hz <= 0.001) continue;\n"
		"		vec2 ndc = hView.xy / (vec2(u.a.x, u.a.y) * hz);\n"
		"		vec2 px = (ndc * 0.5 + 0.5) * u.c.xy;\n"
		"		if(px.x < 0.0 || px.y < 0.0 || px.x >= u.c.x || px.y >= u.c.y) continue;\n"
		"		float sz = StoredViewDepth(ivec2(px * u.a.w));\n"
		"		if(sz <= 0.001 || sz >= u.a.z * 0.9999 || abs(sz - hz) > max(0.05, sz * u.c.w)) continue;\n"
		"		vec2 edge = min(px, u.c.xy - px) / (0.08 * u.c.xy);\n"
		"		float fade = clamp(min(edge.x, edge.y), 0.0, 1.0);\n"
		"		vec3 col = texelFetch(uScene, ivec2(px), 0).rgb;\n"
		"		acc += col * fade;\n"
		"	}\n"
		"	float w = min(specInt * fres * u.b.x, 1.0);\n"
		"	vec3 refl = acc * (w / float(rays));\n"
		"	if(u.d.w >= 6.5 && u.d.w < 7.5) refl *= 20.0;\n"
		"	else if(u.d.w >= 7.5) refl = acc * (4.0 / float(rays));\n"
		"	outColor = vec4(refl, 0.0);\n"
		"}\n";

	//-----------------------------------------------------------------------

	static bool CheckVK(VkResult aResult, const char *asWhat)
	{
		if(aResult == VK_SUCCESS) return true;
		Error("Vulkan RT: %s failed (VkResult %d)\n", asWhat, (int)aResult);
		return false;
	}

	//GLSL consumes matrices as column major, while cMatrixf stores rows.
	//Keep the RT passes on the same matrix-vector convention as the normal
	//Vulkan shader path instead of relying on row-vector multiplication tricks.
	static void StoreRTMatrix(float *apDest, const cMatrixf &aMtx)
	{
		cMatrixf mtxT = aMtx.GetTranspose();
		memcpy(apDest, mtxT.v, sizeof(float)*16);
	}

	static float GetRTShadowDebugMode()
	{
		static int slMode = -1;
		if(slMode < 0)
		{
			const char *pEnv = getenv("HPL_RT_SHADOW_DEBUG");
			slMode = pEnv ? atoi(pEnv) : 0;
		}
		return (float)slMode;
	}

	static float GetRTReflectionDebugMode()
	{
		static int slMode = -1;
		if(slMode < 0)
		{
			const char *pEnv = getenv("HPL_RT_REFL_DEBUG");
			slMode = pEnv ? atoi(pEnv) : 0;
		}
		return (float)slMode;
	}

	//////////////////////////////////////////////////////////////////////////
	// CONSTRUCTOR / INIT
	//////////////////////////////////////////////////////////////////////////

	//-----------------------------------------------------------------------

	cVKRayTracing::cVKRayTracing(cLowLevelGraphicsVK *apGfx)
	{
		mpGfx = apGfx;
		mbReady = false;
		mbTlasDirty = false;

		pfnGetBufferDeviceAddress = NULL;
		pfnCreateAS = NULL;
		pfnDestroyAS = NULL;
		pfnGetASBuildSizes = NULL;
		pfnCmdBuildAS = NULL;
		pfnGetASDeviceAddress = NULL;

		mAOSetLayout = VK_NULL_HANDLE;
		mAOPipelineLayout = VK_NULL_HANDLE;
		mAOPipeline = VK_NULL_HANDLE;
		mAOTargetFormat = VK_FORMAT_UNDEFINED;
		mShadowPipeline = VK_NULL_HANDLE;
		mShadowTargetFormat = VK_FORMAT_UNDEFINED;
		mReflSetLayout = VK_NULL_HANDLE;
		mReflPipelineLayout = VK_NULL_HANDLE;
		mReflPipeline = VK_NULL_HANDLE;
		mReflTargetFormat = VK_FORMAT_UNDEFINED;
		mSampler = VK_NULL_HANDLE;

		mfFarPlane = 100.0f;
		mfInvProjX = 1.0f;
		mfInvProjY = 1.0f;
		mTLAS = VK_NULL_HANDLE;
	}

	cVKRayTracing::~cVKRayTracing()
	{
	}

	//-----------------------------------------------------------------------

	bool cVKRayTracing::Init()
	{
		VkDevice dev = mpGfx->GetDevice();

		pfnGetBufferDeviceAddress = (PFN_vkGetBufferDeviceAddress)vkGetDeviceProcAddr(dev, "vkGetBufferDeviceAddress");
		pfnCreateAS = (PFN_vkCreateAccelerationStructureKHR)vkGetDeviceProcAddr(dev, "vkCreateAccelerationStructureKHR");
		pfnDestroyAS = (PFN_vkDestroyAccelerationStructureKHR)vkGetDeviceProcAddr(dev, "vkDestroyAccelerationStructureKHR");
		pfnGetASBuildSizes = (PFN_vkGetAccelerationStructureBuildSizesKHR)vkGetDeviceProcAddr(dev, "vkGetAccelerationStructureBuildSizesKHR");
		pfnCmdBuildAS = (PFN_vkCmdBuildAccelerationStructuresKHR)vkGetDeviceProcAddr(dev, "vkCmdBuildAccelerationStructuresKHR");
		pfnGetASDeviceAddress = (PFN_vkGetAccelerationStructureDeviceAddressKHR)vkGetDeviceProcAddr(dev, "vkGetAccelerationStructureDeviceAddressKHR");
		if(pfnGetBufferDeviceAddress==NULL || pfnCreateAS==NULL || pfnDestroyAS==NULL ||
			pfnGetASBuildSizes==NULL || pfnCmdBuildAS==NULL || pfnGetASDeviceAddress==NULL)
		{
			Error("Vulkan RT: acceleration structure functions not available\n");
			return false;
		}

		// Sampler for the gbuffer reads (texelFetch ignores the filter)
		VkSamplerCreateInfo samplerInfo = {};
		samplerInfo.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
		samplerInfo.magFilter = VK_FILTER_NEAREST;
		samplerInfo.minFilter = VK_FILTER_NEAREST;
		samplerInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
		samplerInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
		samplerInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
		samplerInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
		samplerInfo.maxLod = 1.0f;
		if(CheckVK(vkCreateSampler(dev, &samplerInfo, NULL, &mSampler), "vkCreateSampler")==false) return false;

		if(CreatePipelines()==false) return false;

		mbReady = true;
		Log("Vulkan RT: ray tracing initialized\n");
		return true;
	}

	//-----------------------------------------------------------------------

	bool cVKRayTracing::CreatePipelines()
	{
		VkDevice dev = mpGfx->GetDevice();

		//////////////////////////////
		// Descriptor set layout (push descriptors): TLAS + gbuffer depth + normal
		VkDescriptorSetLayoutBinding aoBind[3] = {};
		aoBind[0].binding = 0;
		aoBind[0].descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
		aoBind[0].descriptorCount = 1;
		aoBind[0].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
		aoBind[1].binding = 1;
		aoBind[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		aoBind[1].descriptorCount = 1;
		aoBind[1].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
		aoBind[2].binding = 2;
		aoBind[2].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		aoBind[2].descriptorCount = 1;
		aoBind[2].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

		VkDescriptorSetLayoutCreateInfo setInfo = {};
		setInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
		setInfo.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
		setInfo.bindingCount = 3;
		setInfo.pBindings = aoBind;
		if(CheckVK(vkCreateDescriptorSetLayout(dev, &setInfo, NULL, &mAOSetLayout), "vkCreateDescriptorSetLayout (RT AO)")==false)
			return false;

		//////////////////////////////
		// Pipeline layout. 128 bytes of push constants: mat4 + 4 * vec4
		// (the AO pass only fills the first 112).
		VkPushConstantRange aoPush = {};
		aoPush.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
		aoPush.offset = 0;
		aoPush.size = 128;

		VkPipelineLayoutCreateInfo layoutInfo = {};
		layoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
		layoutInfo.setLayoutCount = 1;
		layoutInfo.pSetLayouts = &mAOSetLayout;
		layoutInfo.pushConstantRangeCount = 1;
		layoutInfo.pPushConstantRanges = &aoPush;
		if(CheckVK(vkCreatePipelineLayout(dev, &layoutInfo, NULL, &mAOPipelineLayout), "vkCreatePipelineLayout (RT AO)")==false)
			return false;

		//////////////////////////////
		// Reflections need scene color and optional specular gbuffer bindings.
		VkDescriptorSetLayoutBinding reflBind[5] = {};
		for(int i=0; i<3; ++i) reflBind[i] = aoBind[i];
		for(int i=3; i<5; ++i)
		{
			reflBind[i].binding = i;
			reflBind[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
			reflBind[i].descriptorCount = 1;
			reflBind[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
		}
		setInfo.bindingCount = 5;
		setInfo.pBindings = reflBind;
		if(CheckVK(vkCreateDescriptorSetLayout(dev, &setInfo, NULL, &mReflSetLayout), "vkCreateDescriptorSetLayout (RT refl)")==false)
			return false;

		layoutInfo.pSetLayouts = &mReflSetLayout;
		if(CheckVK(vkCreatePipelineLayout(dev, &layoutInfo, NULL, &mReflPipelineLayout), "vkCreatePipelineLayout (RT refl)")==false)
			return false;

		// The pipelines themselves are created lazily by the render
		// functions once the target format is known.
		return true;
	}

	//-----------------------------------------------------------------------

	VkPipeline cVKRayTracing::MakePassPipeline(	VkShaderModule aFrag, VkPipelineLayout aLayout,
												VkFormat aColorFormat, bool abAdditive)
	{
		VkDevice dev = mpGfx->GetDevice();

		VkPipelineShaderStageCreateInfo stages[2] = {};
		stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
		stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
		stages[0].module = VK_NULL_HANDLE;	// set below
		stages[0].pName = "main";
		stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
		stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
		stages[1].module = aFrag;
		stages[1].pName = "main";

		std::vector<uint32_t> vVtx;
		std::string sErrors;
		VkShaderModule modVtx = VK_NULL_HANDLE;
		if(mpGfx->CompileGLSL(ksRTVertex, VK_SHADER_STAGE_VERTEX_BIT, "rt_fs_vtx", vVtx, sErrors))
			modVtx = mpGfx->CreateShaderModule(vVtx);
		stages[0].module = modVtx;

		VkPipelineVertexInputStateCreateInfo vtxInput = {};
		vtxInput.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;

		VkPipelineInputAssemblyStateCreateInfo inputAsm = {};
		inputAsm.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
		inputAsm.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

		VkPipelineViewportStateCreateInfo viewport = {};
		viewport.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
		viewport.viewportCount = 1;
		viewport.scissorCount = 1;

		VkPipelineRasterizationStateCreateInfo raster = {};
		raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
		raster.polygonMode = VK_POLYGON_MODE_FILL;
		raster.cullMode = VK_CULL_MODE_NONE;
		raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
		raster.lineWidth = 1.0f;

		VkPipelineMultisampleStateCreateInfo ms = {};
		ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
		ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

		VkPipelineDepthStencilStateCreateInfo ds = {};
		ds.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;

		VkPipelineColorBlendAttachmentState blendAtt = {};
		blendAtt.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
									VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
		if(abAdditive)
		{
			blendAtt.blendEnable = VK_TRUE;
			blendAtt.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
			blendAtt.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
			blendAtt.colorBlendOp = VK_BLEND_OP_ADD;
			blendAtt.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
			blendAtt.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
			blendAtt.alphaBlendOp = VK_BLEND_OP_ADD;
		}

		VkPipelineColorBlendStateCreateInfo blend = {};
		blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
		blend.attachmentCount = 1;
		blend.pAttachments = &blendAtt;

		VkDynamicState dynStates[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
		VkPipelineDynamicStateCreateInfo dyn = {};
		dyn.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
		dyn.dynamicStateCount = 2;
		dyn.pDynamicStates = dynStates;

		VkPipelineRenderingCreateInfo rendering = {};
		rendering.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
		rendering.colorAttachmentCount = 1;
		rendering.pColorAttachmentFormats = &aColorFormat;

		VkGraphicsPipelineCreateInfo pipeInfo = {};
		pipeInfo.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
		pipeInfo.pNext = &rendering;
		pipeInfo.stageCount = 2;
		pipeInfo.pStages = stages;
		pipeInfo.pVertexInputState = &vtxInput;
		pipeInfo.pInputAssemblyState = &inputAsm;
		pipeInfo.pViewportState = &viewport;
		pipeInfo.pRasterizationState = &raster;
		pipeInfo.pMultisampleState = &ms;
		pipeInfo.pDepthStencilState = &ds;
		pipeInfo.pColorBlendState = &blend;
		pipeInfo.pDynamicState = &dyn;
		pipeInfo.layout = aLayout;

		VkPipeline pipeline = VK_NULL_HANDLE;
		CheckVK(vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &pipeInfo, NULL, &pipeline),
				"vkCreateGraphicsPipelines (RT)");

		if(modVtx) vkDestroyShaderModule(dev, modVtx, NULL);
		return pipeline;
	}

	//-----------------------------------------------------------------------

	void cVKRayTracing::Destroy()
	{
		VkDevice dev = mpGfx->GetDevice();
		if(dev == VK_NULL_HANDLE) return;

		for(std::map<cVertexBufferVK*, cBlas>::iterator it = m_mapBlas.begin(); it != m_mapBlas.end(); ++it)
		{
			cBlas &blas = it->second;
			if(blas.mAS) pfnDestroyAS(dev, blas.mAS, NULL);
			if(blas.mBuffer) { vkDestroyBuffer(dev, blas.mBuffer, NULL); vkFreeMemory(dev, blas.mMemory, NULL); }
		}
		m_mapBlas.clear();

		for(int i=0; i<2; ++i)
		{
			cTlasSlot &slot = mvTlas[i];
			if(slot.mAS) pfnDestroyAS(dev, slot.mAS, NULL);
			if(slot.mBuffer) { vkDestroyBuffer(dev, slot.mBuffer, NULL); vkFreeMemory(dev, slot.mMemory, NULL); }
			if(slot.mInstBuffer) { vkDestroyBuffer(dev, slot.mInstBuffer, NULL); vkFreeMemory(dev, slot.mInstMemory, NULL); }
			if(slot.mScratch) { vkDestroyBuffer(dev, slot.mScratch, NULL); vkFreeMemory(dev, slot.mScratchMem, NULL); }
			slot = cTlasSlot();
		}

		if(mAOPipeline) vkDestroyPipeline(dev, mAOPipeline, NULL);
		if(mShadowPipeline) vkDestroyPipeline(dev, mShadowPipeline, NULL);
		if(mReflPipeline) vkDestroyPipeline(dev, mReflPipeline, NULL);
		if(mAOPipelineLayout) vkDestroyPipelineLayout(dev, mAOPipelineLayout, NULL);
		if(mAOSetLayout) vkDestroyDescriptorSetLayout(dev, mAOSetLayout, NULL);
		if(mReflPipelineLayout) vkDestroyPipelineLayout(dev, mReflPipelineLayout, NULL);
		if(mReflSetLayout) vkDestroyDescriptorSetLayout(dev, mReflSetLayout, NULL);
		if(mSampler) vkDestroySampler(dev, mSampler, NULL);

		mAOPipeline = VK_NULL_HANDLE;
		mAOPipelineLayout = VK_NULL_HANDLE;
		mAOSetLayout = VK_NULL_HANDLE;
		mAOTargetFormat = VK_FORMAT_UNDEFINED;
		mShadowPipeline = VK_NULL_HANDLE;
		mShadowTargetFormat = VK_FORMAT_UNDEFINED;
		mReflSetLayout = VK_NULL_HANDLE;
		mReflPipelineLayout = VK_NULL_HANDLE;
		mReflPipeline = VK_NULL_HANDLE;
		mReflTargetFormat = VK_FORMAT_UNDEFINED;
		mSampler = VK_NULL_HANDLE;
		mTLAS = VK_NULL_HANDLE;
		mbReady = false;
	}

	//////////////////////////////////////////////////////////////////////////
	// FRAME BOOKKEEPING / SCENE COLLECTION
	//////////////////////////////////////////////////////////////////////////

	//-----------------------------------------------------------------------

	void cVKRayTracing::OnBeginFrame()
	{
		if(mbReady==false) return;
		mbTlasDirty = false;
		mvInstances.clear();
		mTLAS = VK_NULL_HANDLE;
	}

	//-----------------------------------------------------------------------

	void cVKRayTracing::OnVertexBufferDestroyed(cVertexBufferVK *apVB)
	{
		std::map<cVertexBufferVK*, cBlas>::iterator it = m_mapBlas.find(apVB);
		if(it != m_mapBlas.end())
		{
			DestroyBlas(apVB, it->second, true);
			m_mapBlas.erase(it);
		}
	}

	//-----------------------------------------------------------------------

	void cVKRayTracing::BeginScene(const cMatrixf &aViewMtx, const cMatrixf &aProjMtx, float afFarPlane)
	{
		if(mbReady==false) return;

		mvInstances.clear();
		mTLAS = VK_NULL_HANDLE;
		mbTlasDirty = true;

		mInvViewMtx = cMath::MatrixInverse(aViewMtx);

		mfInvProjX = aProjMtx.m[0][0] != 0.0f ? 1.0f / aProjMtx.m[0][0] : 1.0f;
		mfInvProjY = aProjMtx.m[1][1] != 0.0f ? 1.0f / aProjMtx.m[1][1] : 1.0f;

		// The gbuffer linear depth is normalized by the frustum far plane
		mfFarPlane = afFarPlane > 0.0f ? afFarPlane : 10000.0f;
	}

	//-----------------------------------------------------------------------

	void cVKRayTracing::AddInstance(iVertexBuffer *apVB, const cMatrixf *apWorldMtx, bool abShadowCaster)
	{
		if(mbReady==false || mbTlasDirty==false || apVB==NULL) return;

		cRTInstance inst;
		inst.mpVB = static_cast<cVertexBufferVK*>(apVB);
		if(apWorldMtx)	inst.mMtx = *apWorldMtx;
		else			inst.mMtx = cMatrixf::Identity;
		inst.mbShadowCaster = abShadowCaster;
		mvInstances.push_back(inst);
	}

	//////////////////////////////////////////////////////////////////////////
	// RESOURCE HELPERS
	//////////////////////////////////////////////////////////////////////////

	//-----------------------------------------------------------------------

	VkDeviceAddress cVKRayTracing::GetBufferAddress(VkBuffer aBuffer)
	{
		VkBufferDeviceAddressInfo info = {};
		info.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
		info.buffer = aBuffer;
		return pfnGetBufferDeviceAddress(mpGfx->GetDevice(), &info);
	}

	//-----------------------------------------------------------------------

	bool cVKRayTracing::EnsureScratch(cTlasSlot &aSlot, VkDeviceSize alSize)
	{
		if(aSlot.mlScratchSize >= alSize) return true;
		VkDevice dev = mpGfx->GetDevice();

		VkDeviceSize lNewSize = std::max(alSize, aSlot.mlScratchSize * 2);
		VkBuffer newBuf = VK_NULL_HANDLE;
		VkDeviceMemory newMem = VK_NULL_HANDLE;
		if(mpGfx->CreateBuffer(lNewSize,
							VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
							VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, newBuf, newMem, NULL)==false)
			return false;

		VkBuffer oldBuf = aSlot.mScratch;
		VkDeviceMemory oldMem = aSlot.mScratchMem;
		if(oldBuf)
		{
			mpGfx->DeferDelete([dev, oldBuf, oldMem]() {
				vkDestroyBuffer(dev, oldBuf, NULL);
				vkFreeMemory(dev, oldMem, NULL);
			});
		}
		aSlot.mScratch = newBuf;
		aSlot.mScratchMem = newMem;
		aSlot.mlScratchSize = lNewSize;
		return true;
	}

	//-----------------------------------------------------------------------

	bool cVKRayTracing::EnsureTlasBuffer(cTlasSlot &aSlot, VkDeviceSize alSize)
	{
		if(aSlot.mlSize >= alSize) return true;
		VkDevice dev = mpGfx->GetDevice();

		VkDeviceSize lNewSize = std::max(alSize, aSlot.mlSize * 2);
		VkBuffer newBuf = VK_NULL_HANDLE;
		VkDeviceMemory newMem = VK_NULL_HANDLE;
		if(mpGfx->CreateBuffer(lNewSize,
							VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
							VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, newBuf, newMem, NULL)==false)
			return false;

		VkAccelerationStructureKHR oldAS = aSlot.mAS;
		VkBuffer oldBuf = aSlot.mBuffer;
		VkDeviceMemory oldMem = aSlot.mMemory;
		mpGfx->DeferDelete([this, dev, oldAS, oldBuf, oldMem]() {
			if(oldAS) pfnDestroyAS(dev, oldAS, NULL);
			if(oldBuf) vkDestroyBuffer(dev, oldBuf, NULL);
			if(oldMem) vkFreeMemory(dev, oldMem, NULL);
		});

		aSlot.mBuffer = newBuf;
		aSlot.mMemory = newMem;
		aSlot.mlSize = lNewSize;

		// The acceleration structure object is tied to its buffer, recreate it
		VkAccelerationStructureCreateInfoKHR asInfo = {};
		asInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
		asInfo.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
		asInfo.buffer = newBuf;
		asInfo.size = lNewSize;
		if(CheckVK(pfnCreateAS(dev, &asInfo, NULL, &aSlot.mAS), "vkCreateAccelerationStructureKHR (TLAS)")==false)
			return false;
		return true;
	}

	//-----------------------------------------------------------------------

	bool cVKRayTracing::EnsureInstanceBuffer(cTlasSlot &aSlot, VkDeviceSize alSize)
	{
		if(aSlot.mlInstSize >= alSize) return true;
		VkDevice dev = mpGfx->GetDevice();

		VkDeviceSize lNewSize = std::max(alSize, (VkDeviceSize)(aSlot.mlInstSize * 2));
		VkBuffer newBuf = VK_NULL_HANDLE;
		VkDeviceMemory newMem = VK_NULL_HANDLE;
		void *pMapped = NULL;
		if(mpGfx->CreateBuffer(lNewSize,
							VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR |
							VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
							VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
							newBuf, newMem, &pMapped)==false)
			return false;

		VkBuffer oldBuf = aSlot.mInstBuffer;
		VkDeviceMemory oldMem = aSlot.mInstMemory;
		if(oldBuf)
		{
			mpGfx->DeferDelete([dev, oldBuf, oldMem]() {
				vkDestroyBuffer(dev, oldBuf, NULL);
				vkFreeMemory(dev, oldMem, NULL);
			});
		}
		aSlot.mInstBuffer = newBuf;
		aSlot.mInstMemory = newMem;
		aSlot.mpInstMapped = pMapped;
		aSlot.mlInstSize = lNewSize;
		return true;
	}

	//-----------------------------------------------------------------------

	void cVKRayTracing::DestroyBlas(cVertexBufferVK *apVB, cBlas &aBlas, bool abDefer)
	{
		VkDevice dev = mpGfx->GetDevice();
		VkAccelerationStructureKHR as = aBlas.mAS;
		VkBuffer buf = aBlas.mBuffer;
		VkDeviceMemory mem = aBlas.mMemory;
		if(abDefer)
		{
			mpGfx->DeferDelete([this, dev, as, buf, mem]() {
				if(as) pfnDestroyAS(dev, as, NULL);
				if(buf) vkDestroyBuffer(dev, buf, NULL);
				if(mem) vkFreeMemory(dev, mem, NULL);
			});
		}
		else
		{
			if(as) pfnDestroyAS(dev, as, NULL);
			if(buf) vkDestroyBuffer(dev, buf, NULL);
			if(mem) vkFreeMemory(dev, mem, NULL);
		}
		aBlas = cBlas();
	}

	//////////////////////////////////////////////////////////////////////////
	// ACCELERATION STRUCTURES
	//////////////////////////////////////////////////////////////////////////

	//-----------------------------------------------------------------------

	cVKRayTracing::cBlas* cVKRayTracing::GetOrBuildBlas(cVertexBufferVK *apVB)
	{
		VkDevice dev = mpGfx->GetDevice();

		VkBuffer srcBuf = VK_NULL_HANDLE;
		VkDeviceSize lPosOff = 0, lIdxOff = 0;
		uint32_t lStride = 0, lVtxNum = 0, lIdxNum = 0;
		if(apVB->GetRTGeometry(srcBuf, lPosOff, lStride, lVtxNum, lIdxOff, lIdxNum)==false) return NULL;

		uint64_t lSerial = apVB->GetUploadSerial();

		std::map<cVertexBufferVK*, cBlas>::iterator it = m_mapBlas.find(apVB);
		if(it != m_mapBlas.end() && it->second.mAS &&
			it->second.mlSerial == lSerial && it->second.mSrcBuffer == srcBuf)
		{
			return &it->second;
		}

		if(it != m_mapBlas.end())
		{
			DestroyBlas(apVB, it->second, true);
			m_mapBlas.erase(it);
		}

		//////////////////////////////
		// Build info
		VkDeviceAddress srcAddr = GetBufferAddress(srcBuf);

		VkAccelerationStructureGeometryKHR geom = {};
		geom.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
		geom.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
		geom.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
		geom.geometry.triangles.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
		geom.geometry.triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
		geom.geometry.triangles.vertexData.deviceAddress = srcAddr + lPosOff;
		geom.geometry.triangles.vertexStride = lStride;
		geom.geometry.triangles.maxVertex = lVtxNum;
		geom.geometry.triangles.indexType = VK_INDEX_TYPE_UINT32;
		geom.geometry.triangles.indexData.deviceAddress = srcAddr + lIdxOff;

		VkAccelerationStructureBuildGeometryInfoKHR buildInfo = {};
		buildInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
		buildInfo.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
		buildInfo.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
		buildInfo.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
		buildInfo.geometryCount = 1;
		buildInfo.pGeometries = &geom;

		uint32_t lPrimCount = lIdxNum / 3;
		VkAccelerationStructureBuildSizesInfoKHR sizes = {};
		sizes.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
		pfnGetASBuildSizes(dev, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &buildInfo, &lPrimCount, &sizes);
		if(sizes.accelerationStructureSize == 0) return NULL;

		//////////////////////////////
		// BLAS buffer + object
		cBlas blas;
		if(mpGfx->CreateBuffer(sizes.accelerationStructureSize,
							VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
							VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
							blas.mBuffer, blas.mMemory, NULL)==false)
			return NULL;

		VkAccelerationStructureCreateInfoKHR asInfo = {};
		asInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
		asInfo.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
		asInfo.buffer = blas.mBuffer;
		asInfo.size = sizes.accelerationStructureSize;
		if(CheckVK(pfnCreateAS(dev, &asInfo, NULL, &blas.mAS), "vkCreateAccelerationStructureKHR (BLAS)")==false)
		{
			vkDestroyBuffer(dev, blas.mBuffer, NULL);
			vkFreeMemory(dev, blas.mMemory, NULL);
			return NULL;
		}

		//////////////////////////////
		// Record the build
		cTlasSlot &slot = mvTlas[mpGfx->GetFrameIndex() & 1];
		if(EnsureScratch(slot, sizes.buildScratchSize)==false)
		{
			DestroyBlas(apVB, blas, false);
			return NULL;
		}

		buildInfo.dstAccelerationStructure = blas.mAS;
		buildInfo.scratchData.deviceAddress = GetBufferAddress(slot.mScratch);

		VkAccelerationStructureBuildRangeInfoKHR range = {};
		range.primitiveCount = lPrimCount;
		const VkAccelerationStructureBuildRangeInfoKHR *pRanges = &range;
		pfnCmdBuildAS(mpGfx->GetCmd(), 1, &buildInfo, &pRanges);

		// The scratch buffer is shared by all builds this frame, so the builds
		// must not overlap
		VkMemoryBarrier2 buildBarrier = {};
		buildBarrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
		buildBarrier.srcStageMask = VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;
		buildBarrier.srcAccessMask = VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR |
									VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR;
		buildBarrier.dstStageMask = VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;
		buildBarrier.dstAccessMask = VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR |
									VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR;
		VkDependencyInfo depInfo = {};
		depInfo.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
		depInfo.memoryBarrierCount = 1;
		depInfo.pMemoryBarriers = &buildBarrier;
		vkCmdPipelineBarrier2(mpGfx->GetCmd(), &depInfo);

		blas.mlSerial = lSerial;
		blas.mSrcBuffer = srcBuf;
		m_mapBlas[apVB] = blas;
		return &m_mapBlas[apVB];
	}

	//-----------------------------------------------------------------------

	bool cVKRayTracing::EnsureTLAS()
	{
		if(mbTlasDirty==false) return mTLAS != VK_NULL_HANDLE;
		mbTlasDirty = false;
		mTLAS = VK_NULL_HANDLE;
		if(mvInstances.empty()) return false;

		VkDevice dev = mpGfx->GetDevice();
		VkCommandBuffer cmd = mpGfx->GetCmd();
		cTlasSlot &slot = mvTlas[mpGfx->GetFrameIndex() & 1];

		//////////////////////////////
		// Make sure vertex buffer writes (and host instance writes) are
		// visible to the acceleration structure builder
		VkMemoryBarrier2 preBarrier = {};
		preBarrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
		preBarrier.srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT | VK_PIPELINE_STAGE_2_VERTEX_INPUT_BIT |
									VK_PIPELINE_STAGE_2_HOST_BIT;
		preBarrier.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT | VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT |
									VK_ACCESS_2_INDEX_READ_BIT | VK_ACCESS_2_HOST_WRITE_BIT;
		preBarrier.dstStageMask = VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;
		preBarrier.dstAccessMask = VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR |
									VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
		VkDependencyInfo depInfo = {};
		depInfo.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
		depInfo.memoryBarrierCount = 1;
		depInfo.pMemoryBarriers = &preBarrier;
		vkCmdPipelineBarrier2(cmd, &depInfo);

		//////////////////////////////
		// Build / refresh BLAS for every queued buffer and fill the
		// instance list (world space)
		std::vector<VkAccelerationStructureInstanceKHR> vInstances;
		vInstances.reserve(mvInstances.size());
		for(size_t i=0; i<mvInstances.size(); ++i)
		{
			cRTInstance &inst = mvInstances[i];

			cBlas *pBlas = GetOrBuildBlas(inst.mpVB);
			if(pBlas==NULL) continue;

			VkAccelerationStructureInstanceKHR vkInst;
			memset(&vkInst, 0, sizeof(vkInst));
			for(int r=0; r<3; ++r)
				for(int c=0; c<4; ++c)
					vkInst.transform.matrix[r][c] = inst.mMtx.m[r][c];
			vkInst.instanceCustomIndex = 0;
			vkInst.mask = 0x02 | (inst.mbShadowCaster ? 0x01 : 0x00);
			vkInst.instanceShaderBindingTableRecordOffset = 0;
			vkInst.flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;
			VkAccelerationStructureDeviceAddressInfoKHR addrInfo = {};
			addrInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR;
			addrInfo.accelerationStructure = pBlas->mAS;
			vkInst.accelerationStructureReference = pfnGetASDeviceAddress(dev, &addrInfo);
			vInstances.push_back(vkInst);
		}
		if(vInstances.empty()) return false;

		static bool sbLogged = false;
		if(sbLogged==false)
		{
			sbLogged = true;
			Log("Vulkan RT: TLAS %d instances (of %d queued)\n", (int)vInstances.size(), (int)mvInstances.size());
		}

		//////////////////////////////
		// Upload instances and build the TLAS
		VkDeviceSize lInstBytes = vInstances.size() * sizeof(VkAccelerationStructureInstanceKHR);
		if(EnsureInstanceBuffer(slot, lInstBytes)==false) return false;
		memcpy(slot.mpInstMapped, &vInstances[0], lInstBytes);

		VkAccelerationStructureGeometryKHR tlasGeom = {};
		tlasGeom.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
		tlasGeom.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
		tlasGeom.geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
		tlasGeom.geometry.instances.arrayOfPointers = VK_FALSE;
		tlasGeom.geometry.instances.data.deviceAddress = GetBufferAddress(slot.mInstBuffer);

		VkAccelerationStructureBuildGeometryInfoKHR tlasInfo = {};
		tlasInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
		tlasInfo.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
		tlasInfo.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
		tlasInfo.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
		tlasInfo.geometryCount = 1;
		tlasInfo.pGeometries = &tlasGeom;

		uint32_t lInstCount = (uint32_t)vInstances.size();
		VkAccelerationStructureBuildSizesInfoKHR tlasSizes = {};
		tlasSizes.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
		pfnGetASBuildSizes(dev, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &tlasInfo, &lInstCount, &tlasSizes);

		if(EnsureTlasBuffer(slot, tlasSizes.accelerationStructureSize)==false) return false;
		if(EnsureScratch(slot, tlasSizes.buildScratchSize)==false) return false;

		tlasInfo.dstAccelerationStructure = slot.mAS;
		tlasInfo.scratchData.deviceAddress = GetBufferAddress(slot.mScratch);

		VkAccelerationStructureBuildRangeInfoKHR tlasRange = {};
		tlasRange.primitiveCount = lInstCount;
		const VkAccelerationStructureBuildRangeInfoKHR *pTlasRanges = &tlasRange;
		pfnCmdBuildAS(cmd, 1, &tlasInfo, &pTlasRanges);

		//////////////////////////////
		// AS writes -> fragment shader ray query reads
		VkMemoryBarrier2 postBarrier = {};
		postBarrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
		postBarrier.srcStageMask = VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;
		postBarrier.srcAccessMask = VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR |
									VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR;
		postBarrier.dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
		postBarrier.dstAccessMask = VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR;
		depInfo.pMemoryBarriers = &postBarrier;
		vkCmdPipelineBarrier2(cmd, &depInfo);

		mTLAS = slot.mAS;
		return true;
	}

	//////////////////////////////////////////////////////////////////////////
	// EFFECTS
	//////////////////////////////////////////////////////////////////////////

	//-----------------------------------------------------------------------

	void cVKRayTracing::ClearTargetWhite(iFrameBuffer *apTarget)
	{
		cFrameBufferVK *pFB = static_cast<cFrameBufferVK*>(apTarget);
		uint32_t lMip = 0, lLayer = 0;
		cVKImage *pImg = pFB->GetColorImage(0, lMip, lLayer);
		if(pImg==NULL || lMip!=0 || lLayer!=0) return;

		mpGfx->TransitionImage(*pImg, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
		VkClearColorValue clearCol;
		clearCol.float32[0] = 1.0f;
		clearCol.float32[1] = 1.0f;
		clearCol.float32[2] = 1.0f;
		clearCol.float32[3] = 1.0f;
		VkImageSubresourceRange range = {};
		range.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		range.levelCount = 1;
		range.layerCount = 1;
		vkCmdClearColorImage(mpGfx->GetCmd(), pImg->mImage, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &clearCol, 1, &range);
		mpGfx->TransitionImage(*pImg, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
	}

	//-----------------------------------------------------------------------

	bool cVKRayTracing::RenderAO(	iFrameBuffer *apTarget, iTexture *apNormalTex, iTexture *apDepthTex,
								const cVector2l &avTargetSize, float afRadius, float afIntensity, int alRays)
	{
		if(mbReady==false || apTarget==NULL) return false;

		// The AS build, image clears and raw render passes below all record
		// outside the engine's dynamic render pass, and ending it here also
		// closes any open occlusion queries inside it.
		mpGfx->EndRendering();

		//////////////////////////////
		// Target color attachment
		cFrameBufferVK *pFB = static_cast<cFrameBufferVK*>(apTarget);
		uint32_t lMip = 0, lLayer = 0;
		cVKImage *pTarget = pFB->GetColorImage(0, lMip, lLayer);
		if(pTarget==NULL || lMip!=0 || lLayer!=0) return false;
		VkImageView targetView = mpGfx->GetAttachmentView(*pTarget, 0, 0);
		if(targetView == VK_NULL_HANDLE) return false;

		cVKTexture *pDepthTex = static_cast<cVKTexture*>(apDepthTex);
		cVKTexture *pNormalTex = static_cast<cVKTexture*>(apNormalTex);
		cVKImage *pDepth = pDepthTex ? pDepthTex->GetImage(0) : NULL;
		cVKImage *pNormal = pNormalTex ? pNormalTex->GetImage(0) : NULL;
		if(pDepth==NULL || pDepth->mView==VK_NULL_HANDLE ||
			pNormal==NULL || pNormal->mView==VK_NULL_HANDLE)
		{
			ClearTargetWhite(apTarget);
			return true;
		}

		// The depth texture's pixel format decides the decode path: the 32
		// bit gbuffer stores linear depth packed into an RGBA8 texture, the
		// 64 bit gbuffer stores the view position in a float texture.
		float fGBufferType = 0.0f;
		if(pDepth->mFormat != VK_FORMAT_R8G8B8A8_UNORM && pDepth->mFormat != VK_FORMAT_B8G8R8A8_UNORM)
			fGBufferType = 1.0f;

		float fGBufferScale = avTargetSize.x > 0 ? (float)pDepth->mExtent.width / (float)avTargetSize.x : 1.0f;
		if(fGBufferScale < 1.0f) fGBufferScale = 1.0f;

		//////////////////////////////
		// Build the TLAS once for this scene. No geometry means no
		// occlusion, so just fill the target with the "fully lit" value.
		if(EnsureTLAS()==false)
		{
			ClearTargetWhite(apTarget);
			return true;
		}

		//////////////////////////////
		// AO pipeline (created lazily, target format must match)
		if(mAOPipeline==VK_NULL_HANDLE || mAOTargetFormat != pTarget->mFormat)
		{
			std::vector<uint32_t> vAO;
			std::string sErrors;
			if(mpGfx->CompileGLSL(ksRTAOFrag, VK_SHADER_STAGE_FRAGMENT_BIT, "rt_ao_frag", vAO, sErrors)==false)
			{
				Error("Vulkan RT: AO shader: %s\n", sErrors.c_str());
				ClearTargetWhite(apTarget);
				return true;
			}
			VkShaderModule modAO = mpGfx->CreateShaderModule(vAO);
			if(modAO==VK_NULL_HANDLE)
			{
				ClearTargetWhite(apTarget);
				return true;
			}

			VkDevice dev = mpGfx->GetDevice();
			VkPipeline oldPipe = mAOPipeline;
			if(oldPipe)
			{
				mpGfx->DeferDelete([dev, oldPipe]() {
					vkDestroyPipeline(dev, oldPipe, NULL);
				});
				mAOPipeline = VK_NULL_HANDLE;
			}
			mAOPipeline = MakePassPipeline(modAO, mAOPipelineLayout, pTarget->mFormat, false);
			vkDestroyShaderModule(dev, modAO, NULL);
			if(mAOPipeline==VK_NULL_HANDLE)
			{
				ClearTargetWhite(apTarget);
				return true;
			}
			mAOTargetFormat = pTarget->mFormat;
		}

		VkCommandBuffer cmd = mpGfx->GetCmd();

		//////////////////////////////
		// Transitions
		mpGfx->TransitionImage(*pDepth, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
		mpGfx->TransitionImage(*pNormal, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
		mpGfx->TransitionImage(*pTarget, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);

		VkRenderingAttachmentInfo aoAttach = {};
		aoAttach.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
		aoAttach.imageView = targetView;
		aoAttach.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
		aoAttach.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
		aoAttach.storeOp = VK_ATTACHMENT_STORE_OP_STORE;

		VkRenderingInfo renderInfo = {};
		renderInfo.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
		renderInfo.renderArea.extent.width = (uint32_t)avTargetSize.x;
		renderInfo.renderArea.extent.height = (uint32_t)avTargetSize.y;
		renderInfo.layerCount = 1;
		renderInfo.colorAttachmentCount = 1;
		renderInfo.pColorAttachments = &aoAttach;
		vkCmdBeginRendering(cmd, &renderInfo);

		VkViewport vp = {};
		vp.width = (float)avTargetSize.x;
		vp.height = (float)avTargetSize.y;
		vp.maxDepth = 1.0f;
		vkCmdSetViewport(cmd, 0, 1, &vp);
		VkRect2D scissor = {};
		scissor.extent.width = (uint32_t)avTargetSize.x;
		scissor.extent.height = (uint32_t)avTargetSize.y;
		vkCmdSetScissor(cmd, 0, 1, &scissor);

		vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, mAOPipeline);

		// Push descriptors: TLAS + gbuffer depth + normal
		VkWriteDescriptorSetAccelerationStructureKHR asWrite = {};
		asWrite.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR;
		asWrite.accelerationStructureCount = 1;
		asWrite.pAccelerationStructures = &mTLAS;

		VkDescriptorImageInfo depthInfo = {};
		depthInfo.sampler = mSampler;
		depthInfo.imageView = pDepth->mView;
		depthInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

		VkDescriptorImageInfo normalInfo = {};
		normalInfo.sampler = mSampler;
		normalInfo.imageView = pNormal->mView;
		normalInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

		VkWriteDescriptorSet writes[3] = {};
		writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[0].pNext = &asWrite;
		writes[0].dstBinding = 0;
		writes[0].descriptorCount = 1;
		writes[0].descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
		writes[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[1].dstBinding = 1;
		writes[1].descriptorCount = 1;
		writes[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		writes[1].pImageInfo = &depthInfo;
		writes[2].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[2].dstBinding = 2;
		writes[2].descriptorCount = 1;
		writes[2].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		writes[2].pImageInfo = &normalInfo;
		mpGfx->PushDescriptors(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, mAOPipelineLayout, 0, 3, writes);

		// Push constants
		struct { float invView[16]; float a[4]; float b[4]; float c[4]; } push;
		StoreRTMatrix(push.invView, mInvViewMtx);
		push.a[0] = mfInvProjX;
		push.a[1] = mfInvProjY;
		push.a[2] = mfFarPlane;
		push.a[3] = fGBufferScale;
		push.b[0] = afRadius;
		push.b[1] = afIntensity;
		push.b[2] = (float)alRays;
		push.b[3] = 0.02f;		// tMin
		push.c[0] = (float)avTargetSize.x;
		push.c[1] = (float)avTargetSize.y;
		push.c[2] = fGBufferType;
		push.c[3] = 0.0f;
		vkCmdPushConstants(cmd, mAOPipelineLayout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), &push);

		vkCmdDraw(cmd, 3, 1, 0, 0);
		vkCmdEndRendering(cmd);

		// The raw vkCmdBindPipeline above desyncs the engine's bound
		// pipeline cache; invalidate it so the next draw rebinds.
		mpGfx->mBoundPipeline = VK_NULL_HANDLE;
		return true;
	}

	//-----------------------------------------------------------------------

	bool cVKRayTracing::RenderShadowMask(	iFrameBuffer *apTarget, iTexture *apNormalTex, iTexture *apDepthTex,
											const cVector2l &avTargetSize, const cRect2l &aClipRect,
											const cVector3f &avLightPosWorld, float afLightRadius,
											float afSourceRadius, int alRays)
	{
		if(mbReady==false || apTarget==NULL) return false;

		// Same as RenderAO: all AS builds and raw render passes record
		// outside the engine's dynamic render pass.
		mpGfx->EndRendering();

		//////////////////////////////
		// Target color attachment
		cFrameBufferVK *pFB = static_cast<cFrameBufferVK*>(apTarget);
		uint32_t lMip = 0, lLayer = 0;
		cVKImage *pTarget = pFB->GetColorImage(0, lMip, lLayer);
		if(pTarget==NULL || lMip!=0 || lLayer!=0) return false;
		VkImageView targetView = mpGfx->GetAttachmentView(*pTarget, 0, 0);
		if(targetView == VK_NULL_HANDLE) return false;

		cVKTexture *pDepthTex = static_cast<cVKTexture*>(apDepthTex);
		cVKTexture *pNormalTex = static_cast<cVKTexture*>(apNormalTex);
		cVKImage *pDepth = pDepthTex ? pDepthTex->GetImage(0) : NULL;
		cVKImage *pNormal = pNormalTex ? pNormalTex->GetImage(0) : NULL;
		if(pDepth==NULL || pDepth->mView==VK_NULL_HANDLE ||
			pNormal==NULL || pNormal->mView==VK_NULL_HANDLE)
		{
			ClearTargetWhite(apTarget);
			return true;
		}

		// Same gbuffer decode selection as RenderAO
		float fGBufferType = 0.0f;
		if(pDepth->mFormat != VK_FORMAT_R8G8B8A8_UNORM && pDepth->mFormat != VK_FORMAT_B8G8R8A8_UNORM)
			fGBufferType = 1.0f;

		float fGBufferScale = avTargetSize.x > 0 ? (float)pDepth->mExtent.width / (float)avTargetSize.x : 1.0f;
		if(fGBufferScale < 1.0f) fGBufferScale = 1.0f;

		//////////////////////////////
		// No geometry = no shadowing, fill with the lit value
		if(EnsureTLAS()==false)
		{
			ClearTargetWhite(apTarget);
			return true;
		}

		//////////////////////////////
		// Shadow pipeline (created lazily, target format must match)
		if(mShadowPipeline==VK_NULL_HANDLE || mShadowTargetFormat != pTarget->mFormat)
		{
			std::vector<uint32_t> vShadow;
			std::string sErrors;
			if(mpGfx->CompileGLSL(ksRTShadowFrag, VK_SHADER_STAGE_FRAGMENT_BIT, "rt_shadow_frag", vShadow, sErrors)==false)
			{
				Error("Vulkan RT: shadow shader: %s\n", sErrors.c_str());
				ClearTargetWhite(apTarget);
				return true;
			}
			VkShaderModule modShadow = mpGfx->CreateShaderModule(vShadow);
			if(modShadow==VK_NULL_HANDLE)
			{
				ClearTargetWhite(apTarget);
				return true;
			}

			VkDevice dev = mpGfx->GetDevice();
			VkPipeline oldPipe = mShadowPipeline;
			if(oldPipe)
			{
				mpGfx->DeferDelete([dev, oldPipe]() {
					vkDestroyPipeline(dev, oldPipe, NULL);
				});
				mShadowPipeline = VK_NULL_HANDLE;
			}
			mShadowPipeline = MakePassPipeline(modShadow, mAOPipelineLayout, pTarget->mFormat, false);
			vkDestroyShaderModule(dev, modShadow, NULL);
			if(mShadowPipeline==VK_NULL_HANDLE)
			{
				ClearTargetWhite(apTarget);
				return true;
			}
			mShadowTargetFormat = pTarget->mFormat;
		}

		VkCommandBuffer cmd = mpGfx->GetCmd();

		//////////////////////////////
		// Transitions
		mpGfx->TransitionImage(*pDepth, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
		mpGfx->TransitionImage(*pNormal, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
		mpGfx->TransitionImage(*pTarget, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);

		// Everything outside the clip rect stays "lit"
		VkClearValue clearVal = {};
		clearVal.color.float32[0] = 1.0f;
		clearVal.color.float32[1] = 1.0f;
		clearVal.color.float32[2] = 1.0f;
		clearVal.color.float32[3] = 1.0f;

		VkRenderingAttachmentInfo shadowAttach = {};
		shadowAttach.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
		shadowAttach.imageView = targetView;
		shadowAttach.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
		shadowAttach.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
		shadowAttach.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
		shadowAttach.clearValue = clearVal;

		VkRenderingInfo renderInfo = {};
		renderInfo.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
		renderInfo.renderArea.extent.width = (uint32_t)avTargetSize.x;
		renderInfo.renderArea.extent.height = (uint32_t)avTargetSize.y;
		renderInfo.layerCount = 1;
		renderInfo.colorAttachmentCount = 1;
		renderInfo.pColorAttachments = &shadowAttach;
		vkCmdBeginRendering(cmd, &renderInfo);

		VkViewport vp = {};
		vp.width = (float)avTargetSize.x;
		vp.height = (float)avTargetSize.y;
		vp.maxDepth = 1.0f;
		vkCmdSetViewport(cmd, 0, 1, &vp);

		// Engine clip rects are top-down while the image is stored bottom-up
		// like GL, so the scissor is flipped the same way ApplyDynamicState
		// does.
		int lSX = cMath::Max(aClipRect.x, 0);
		int lSY = cMath::Max(avTargetSize.y - aClipRect.y - aClipRect.h, 0);
		int lSW = cMath::Max(cMath::Min(aClipRect.x + aClipRect.w, avTargetSize.x) - lSX, 0);
		int lSH = cMath::Max(cMath::Min(avTargetSize.y - aClipRect.y, avTargetSize.y) - lSY, 0);
		VkRect2D scissor = {};
		scissor.offset.x = lSX;
		scissor.offset.y = lSY;
		scissor.extent.width = (uint32_t)lSW;
		scissor.extent.height = (uint32_t)lSH;
		vkCmdSetScissor(cmd, 0, 1, &scissor);

		vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, mShadowPipeline);

		// Push descriptors: TLAS + gbuffer depth + normal
		VkWriteDescriptorSetAccelerationStructureKHR asWrite = {};
		asWrite.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR;
		asWrite.accelerationStructureCount = 1;
		asWrite.pAccelerationStructures = &mTLAS;

		VkDescriptorImageInfo depthInfo = {};
		depthInfo.sampler = mSampler;
		depthInfo.imageView = pDepth->mView;
		depthInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

		VkDescriptorImageInfo normalInfo = {};
		normalInfo.sampler = mSampler;
		normalInfo.imageView = pNormal->mView;
		normalInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

		VkWriteDescriptorSet writes[3] = {};
		writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[0].pNext = &asWrite;
		writes[0].dstBinding = 0;
		writes[0].descriptorCount = 1;
		writes[0].descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
		writes[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[1].dstBinding = 1;
		writes[1].descriptorCount = 1;
		writes[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		writes[1].pImageInfo = &depthInfo;
		writes[2].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[2].dstBinding = 2;
		writes[2].descriptorCount = 1;
		writes[2].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		writes[2].pImageInfo = &normalInfo;
		mpGfx->PushDescriptors(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, mAOPipelineLayout, 0, 3, writes);

		// Push constants
		struct { float invView[16]; float a[4]; float b[4]; float c[4]; float d[4]; } push;
		StoreRTMatrix(push.invView, mInvViewMtx);
		push.a[0] = mfInvProjX;
		push.a[1] = mfInvProjY;
		push.a[2] = mfFarPlane;
		push.a[3] = fGBufferScale;
		push.b[0] = avLightPosWorld.x;
		push.b[1] = avLightPosWorld.y;
		push.b[2] = avLightPosWorld.z;
		push.b[3] = afLightRadius;
		push.c[0] = (float)avTargetSize.x;
		push.c[1] = (float)avTargetSize.y;
		push.c[2] = fGBufferType;
		push.c[3] = (float)alRays;
		push.d[0] = afSourceRadius;
		push.d[1] = 0.02f;	// tMin
		push.d[2] = 0.03f;	// normal bias
		push.d[3] = GetRTShadowDebugMode();
		vkCmdPushConstants(cmd, mAOPipelineLayout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), &push);

		vkCmdDraw(cmd, 3, 1, 0, 0);
		vkCmdEndRendering(cmd);

		// The raw vkCmdBindPipeline above desyncs the engine's bound
		// pipeline cache; invalidate it so the next draw rebinds.
		mpGfx->mBoundPipeline = VK_NULL_HANDLE;
		return true;
	}

	//-----------------------------------------------------------------------

	bool cVKRayTracing::RenderReflections(	iFrameBuffer *apTarget, iTexture *apNormalTex, iTexture *apDepthTex,
											iTexture *apSpecTex, iTexture *apSceneColorTex,
											const cVector2l &avTargetSize, float afIntensity,
											float afMaxDistance, int alRays)
	{
		// Fail soft without touching the target: apTarget is the
		// accumulation buffer, so there is no safe clear value.
		if(mbReady==false || apTarget==NULL) return false;

		mpGfx->EndRendering();

		//////////////////////////////
		// Target color attachment (the accumulation buffer)
		cFrameBufferVK *pFB = static_cast<cFrameBufferVK*>(apTarget);
		uint32_t lMip = 0, lLayer = 0;
		cVKImage *pTarget = pFB->GetColorImage(0, lMip, lLayer);
		if(pTarget==NULL || lMip!=0 || lLayer!=0) return false;
		VkImageView targetView = mpGfx->GetAttachmentView(*pTarget, 0, 0);
		if(targetView == VK_NULL_HANDLE) return false;

		cVKTexture *pDepthTex = static_cast<cVKTexture*>(apDepthTex);
		cVKTexture *pNormalTex = static_cast<cVKTexture*>(apNormalTex);
		cVKTexture *pSpecTex = static_cast<cVKTexture*>(apSpecTex);
		cVKTexture *pSceneTex = static_cast<cVKTexture*>(apSceneColorTex);
		cVKImage *pDepth = pDepthTex ? pDepthTex->GetImage(0) : NULL;
		cVKImage *pNormal = pNormalTex ? pNormalTex->GetImage(0) : NULL;
		cVKImage *pSpec = pSpecTex ? pSpecTex->GetImage(0) : NULL;
		cVKImage *pScene = pSceneTex ? pSceneTex->GetImage(0) : NULL;
		if(pDepth==NULL || pDepth->mView==VK_NULL_HANDLE ||
			pNormal==NULL || pNormal->mView==VK_NULL_HANDLE ||
			pScene==NULL || pScene->mView==VK_NULL_HANDLE ||
			(pSpecTex!=NULL && (pSpec==NULL || pSpec->mView==VK_NULL_HANDLE)))
		{
			return false;
		}
		//Three-target gbuffers store specular in the depth/normal alpha
		//channels instead. Bind normal as a harmless dummy in that mode.
		if(pSpec==NULL) pSpec = pNormal;

		// Same gbuffer decode selection as RenderAO
		float fGBufferType = 0.0f;
		if(pDepth->mFormat != VK_FORMAT_R8G8B8A8_UNORM && pDepth->mFormat != VK_FORMAT_B8G8R8A8_UNORM)
			fGBufferType = 1.0f;

		float fGBufferScale = avTargetSize.x > 0 ? (float)pDepth->mExtent.width / (float)avTargetSize.x : 1.0f;
		if(fGBufferScale < 1.0f) fGBufferScale = 1.0f;

		//////////////////////////////
		// No geometry = no reflections to add
		if(EnsureTLAS()==false) return true;

		//////////////////////////////
		// Reflection pipeline (created lazily, target format must match)
		if(mReflPipeline==VK_NULL_HANDLE || mReflTargetFormat != pTarget->mFormat)
		{
			std::vector<uint32_t> vRefl;
			std::string sErrors;
			if(mpGfx->CompileGLSL(ksRTReflFrag, VK_SHADER_STAGE_FRAGMENT_BIT, "rt_refl_frag", vRefl, sErrors)==false)
			{
				Error("Vulkan RT: reflection shader: %s\n", sErrors.c_str());
				return true;
			}
			VkShaderModule modRefl = mpGfx->CreateShaderModule(vRefl);
			if(modRefl==VK_NULL_HANDLE) return true;

			VkDevice dev = mpGfx->GetDevice();
			VkPipeline oldPipe = mReflPipeline;
			if(oldPipe)
			{
				mpGfx->DeferDelete([dev, oldPipe]() {
					vkDestroyPipeline(dev, oldPipe, NULL);
				});
				mReflPipeline = VK_NULL_HANDLE;
			}
			mReflPipeline = MakePassPipeline(modRefl, mReflPipelineLayout, pTarget->mFormat, true);
			vkDestroyShaderModule(dev, modRefl, NULL);
			if(mReflPipeline==VK_NULL_HANDLE) return true;
			mReflTargetFormat = pTarget->mFormat;
		}

		VkCommandBuffer cmd = mpGfx->GetCmd();

		//////////////////////////////
		// Transitions
		mpGfx->TransitionImage(*pDepth, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
		mpGfx->TransitionImage(*pNormal, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
		if(pSpec != pNormal) mpGfx->TransitionImage(*pSpec, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
		mpGfx->TransitionImage(*pScene, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
		mpGfx->TransitionImage(*pTarget, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);

		// Keep the existing accumulation contents; the shader writes a
		// reflection term that is blended in additively.
		VkRenderingAttachmentInfo reflAttach = {};
		reflAttach.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
		reflAttach.imageView = targetView;
		reflAttach.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
		reflAttach.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
		reflAttach.storeOp = VK_ATTACHMENT_STORE_OP_STORE;

		VkRenderingInfo renderInfo = {};
		renderInfo.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
		renderInfo.renderArea.extent.width = (uint32_t)avTargetSize.x;
		renderInfo.renderArea.extent.height = (uint32_t)avTargetSize.y;
		renderInfo.layerCount = 1;
		renderInfo.colorAttachmentCount = 1;
		renderInfo.pColorAttachments = &reflAttach;
		vkCmdBeginRendering(cmd, &renderInfo);

		VkViewport vp = {};
		vp.width = (float)avTargetSize.x;
		vp.height = (float)avTargetSize.y;
		vp.maxDepth = 1.0f;
		vkCmdSetViewport(cmd, 0, 1, &vp);

		VkRect2D scissor = {};
		scissor.extent.width = (uint32_t)avTargetSize.x;
		scissor.extent.height = (uint32_t)avTargetSize.y;
		vkCmdSetScissor(cmd, 0, 1, &scissor);

		vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, mReflPipeline);

		// Push descriptors: TLAS + gbuffer depth + normal + scene color
		VkWriteDescriptorSetAccelerationStructureKHR asWrite = {};
		asWrite.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR;
		asWrite.accelerationStructureCount = 1;
		asWrite.pAccelerationStructures = &mTLAS;

		VkDescriptorImageInfo depthInfo = {};
		depthInfo.sampler = mSampler;
		depthInfo.imageView = pDepth->mView;
		depthInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

		VkDescriptorImageInfo normalInfo = {};
		normalInfo.sampler = mSampler;
		normalInfo.imageView = pNormal->mView;
		normalInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

		VkDescriptorImageInfo sceneInfo = {};
		sceneInfo.sampler = mSampler;
		sceneInfo.imageView = pScene->mView;
		sceneInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

		VkDescriptorImageInfo specInfo = {};
		specInfo.sampler = mSampler;
		specInfo.imageView = pSpec->mView;
		specInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

		VkWriteDescriptorSet writes[5] = {};
		writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[0].pNext = &asWrite;
		writes[0].dstBinding = 0;
		writes[0].descriptorCount = 1;
		writes[0].descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
		writes[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[1].dstBinding = 1;
		writes[1].descriptorCount = 1;
		writes[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		writes[1].pImageInfo = &depthInfo;
		writes[2].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[2].dstBinding = 2;
		writes[2].descriptorCount = 1;
		writes[2].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		writes[2].pImageInfo = &normalInfo;
		writes[3].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[3].dstBinding = 3;
		writes[3].descriptorCount = 1;
		writes[3].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		writes[3].pImageInfo = &sceneInfo;
		writes[4].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[4].dstBinding = 4;
		writes[4].descriptorCount = 1;
		writes[4].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		writes[4].pImageInfo = &specInfo;
		mpGfx->PushDescriptors(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, mReflPipelineLayout, 0, 5, writes);

		// Push constants (same layout as the other ray query passes)
		struct { float invView[16]; float a[4]; float b[4]; float c[4]; float d[4]; } push;
		StoreRTMatrix(push.invView, mInvViewMtx);
		push.a[0] = mfInvProjX;
		push.a[1] = mfInvProjY;
		push.a[2] = mfFarPlane;
		push.a[3] = fGBufferScale;
		push.b[0] = afIntensity;
		push.b[1] = afMaxDistance;
		push.b[2] = (float)alRays;
		push.b[3] = 0.02f;	// tMin
		push.c[0] = (float)avTargetSize.x;
		push.c[1] = (float)avTargetSize.y;
		push.c[2] = fGBufferType;
		push.c[3] = 0.03f;	// hit reprojection depth tolerance (relative)
		push.d[0] = 0.05f;	// specular intensity threshold
		push.d[1] = 0.02f;	// normal bias
		push.d[2] = pSpecTex!=NULL ? 1.0f : 0.0f;
		push.d[3] = GetRTReflectionDebugMode();
		vkCmdPushConstants(cmd, mReflPipelineLayout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), &push);

		vkCmdDraw(cmd, 3, 1, 0, 0);
		vkCmdEndRendering(cmd);

		// The raw vkCmdBindPipeline above desyncs the engine's bound
		// pipeline cache; invalidate it so the next draw rebinds.
		mpGfx->mBoundPipeline = VK_NULL_HANDLE;
		return true;
	}

	//-----------------------------------------------------------------------
}
