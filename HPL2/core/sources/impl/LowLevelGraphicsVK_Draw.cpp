/*
 * Copyright © 2009-2020 Frictional Games
 *
 * This file is part of Amnesia: The Dark Descent.
 *
 * Amnesia: The Dark Descent is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.

 * Amnesia: The Dark Descent is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with Amnesia: The Dark Descent.  If not, see <https://www.gnu.org/licenses/>.
 */

// Vulkan low level graphics: render state emulation and drawing.
//
// The GL style state machine is recorded into a state block; when something is
// drawn the state is turned into a pipeline (cached by cVKPipelineKey), dynamic
// state and push descriptors. Rendering (vkCmdBeginRendering) is started lazily
// and ended whenever the target changes or transfer work has to be recorded.

#include "impl/LowLevelGraphicsVK.h"

#include "impl/VKTexture.h"
#include "impl/VKVertexBuffer.h"
#include "impl/VKFrameBuffer.h"
#include "impl/VKGpuProgram.h"
#include "impl/VKRayTracing.h"

#include "system/LowLevelSystem.h"
#include "math/Math.h"

#include <cstring>

namespace hpl {

	//////////////////////////////////////////////////////////////////////////
	// HELPERS
	//////////////////////////////////////////////////////////////////////////

	//-----------------------------------------------------------------------

	static VkBlendFactor GetVKBlend(eBlendFunc aType)
	{
		switch(aType)
		{
		case eBlendFunc_Zero:				return VK_BLEND_FACTOR_ZERO;
		case eBlendFunc_One:				return VK_BLEND_FACTOR_ONE;
		case eBlendFunc_SrcColor:			return VK_BLEND_FACTOR_SRC_COLOR;
		case eBlendFunc_OneMinusSrcColor:	return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
		case eBlendFunc_DestColor:			return VK_BLEND_FACTOR_DST_COLOR;
		case eBlendFunc_OneMinusDestColor:	return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
		case eBlendFunc_SrcAlpha:			return VK_BLEND_FACTOR_SRC_ALPHA;
		case eBlendFunc_OneMinusSrcAlpha:	return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
		case eBlendFunc_DestAlpha:			return VK_BLEND_FACTOR_DST_ALPHA;
		case eBlendFunc_OneMinusDestAlpha:	return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
		case eBlendFunc_SrcAlphaSaturate:	return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
		default: break;
		}
		return VK_BLEND_FACTOR_ONE;
	}

	static VkCompareOp GetVKDepthFunc(eDepthTestFunc aType)
	{
		switch(aType)
		{
		case eDepthTestFunc_Never:			return VK_COMPARE_OP_NEVER;
		case eDepthTestFunc_Less:			return VK_COMPARE_OP_LESS;
		case eDepthTestFunc_LessOrEqual:	return VK_COMPARE_OP_LESS_OR_EQUAL;
		case eDepthTestFunc_Greater:		return VK_COMPARE_OP_GREATER;
		case eDepthTestFunc_GreaterOrEqual:	return VK_COMPARE_OP_GREATER_OR_EQUAL;
		case eDepthTestFunc_Equal:			return VK_COMPARE_OP_EQUAL;
		case eDepthTestFunc_NotEqual:		return VK_COMPARE_OP_NOT_EQUAL;
		case eDepthTestFunc_Always:			return VK_COMPARE_OP_ALWAYS;
		default: break;
		}
		return VK_COMPARE_OP_LESS_OR_EQUAL;
	}

	static VkCompareOp GetVKStencilFunc(eStencilFunc aType)
	{
		switch(aType)
		{
		case eStencilFunc_Never:			return VK_COMPARE_OP_NEVER;
		case eStencilFunc_Less:				return VK_COMPARE_OP_LESS;
		case eStencilFunc_LessOrEqual:		return VK_COMPARE_OP_LESS_OR_EQUAL;
		case eStencilFunc_Greater:			return VK_COMPARE_OP_GREATER;
		case eStencilFunc_GreaterOrEqual:	return VK_COMPARE_OP_GREATER_OR_EQUAL;
		case eStencilFunc_Equal:			return VK_COMPARE_OP_EQUAL;
		case eStencilFunc_NotEqual:			return VK_COMPARE_OP_NOT_EQUAL;
		case eStencilFunc_Always:			return VK_COMPARE_OP_ALWAYS;
		default: break;
		}
		return VK_COMPARE_OP_ALWAYS;
	}

	static VkStencilOp GetVKStencilOp(eStencilOp aType)
	{
		switch(aType)
		{
		case eStencilOp_Keep:			return VK_STENCIL_OP_KEEP;
		case eStencilOp_Zero:			return VK_STENCIL_OP_ZERO;
		case eStencilOp_Replace:		return VK_STENCIL_OP_REPLACE;
		case eStencilOp_Increment:		return VK_STENCIL_OP_INCREMENT_AND_CLAMP;
		case eStencilOp_Decrement:		return VK_STENCIL_OP_DECREMENT_AND_CLAMP;
		case eStencilOp_Invert:			return VK_STENCIL_OP_INVERT;
		case eStencilOp_IncrementWrap:	return VK_STENCIL_OP_INCREMENT_AND_WRAP;
		case eStencilOp_DecrementWrap:	return VK_STENCIL_OP_DECREMENT_AND_WRAP;
		default: break;
		}
		return VK_STENCIL_OP_KEEP;
	}

	static int GetAlphaFuncCode(eAlphaTestFunc aFunc)
	{
		switch(aFunc)
		{
		case eAlphaTestFunc_Never:			return 1;
		case eAlphaTestFunc_Less:			return 2;
		case eAlphaTestFunc_LessOrEqual:	return 3;
		case eAlphaTestFunc_Greater:		return 4;
		case eAlphaTestFunc_GreaterOrEqual:	return 5;
		case eAlphaTestFunc_Equal:			return 6;
		case eAlphaTestFunc_NotEqual:		return 7;
		default: break;
		}
		return 0;
	}

	// GLSL matrices are column major, HPL matrices row major.
	static void StoreMatrix(float *apDest, const cMatrixf& aMtx)
	{
		cMatrixf mtxT = aMtx.GetTranspose();
		memcpy(apDest, mtxT.v, sizeof(float)*16);
	}

	static void WarnOnce(bool &abFlag, const char *asMsg)
	{
		if(abFlag) return;
		abFlag = true;
		Warning("%s", asMsg);
	}

	//-----------------------------------------------------------------------

	//////////////////////////////////////////////////////////////////////////
	// FRAME BUFFER OPERATIONS
	//////////////////////////////////////////////////////////////////////////

	//-----------------------------------------------------------------------

	void cLowLevelGraphicsVK::SetClearColor(const cColor& aCol){ mClearColor = aCol; }
	void cLowLevelGraphicsVK::SetClearDepth(float afDepth){ mfClearDepth = afDepth; }
	void cLowLevelGraphicsVK::SetClearStencil(int alVal){ mlClearStencil = alVal; }

	//-----------------------------------------------------------------------

	void cLowLevelGraphicsVK::ClearFrameBuffer(tClearFrameBufferFlag aFlags)
	{
		BeginRenderingIfNeeded();
		if(mbRenderingActive==false) return;

		cVKImage *vColor[kMaxDrawColorBuffers];
		uint32_t vMip[kMaxDrawColorBuffers], vLayer[kMaxDrawColorBuffers];
		cVKImage *pDepth = NULL;
		uint32_t lDepthMip=0, lDepthLayer=0;
		int lNumColor = 0;
		cVector2l vSize;
		GetTargetImages(vColor, lNumColor, &pDepth, vMip, vLayer, lDepthMip, lDepthLayer, vSize);

		VkClearAttachment vAttachments[kMaxDrawColorBuffers+1];
		uint32_t lCount = 0;

		bool bColorWrite = mvColorWrite[0] || mvColorWrite[1] || mvColorWrite[2] || mvColorWrite[3];
		if((aFlags & eClearFrameBufferFlag_Color) && bColorWrite)
		{
			for(int i=0; i<lNumColor; ++i)
			{
				if(vColor[i]==NULL) continue;
				VkClearAttachment &att = vAttachments[lCount++];
				att.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
				att.colorAttachment = i;
				att.clearValue.color.float32[0] = mClearColor.r;
				att.clearValue.color.float32[1] = mClearColor.g;
				att.clearValue.color.float32[2] = mClearColor.b;
				att.clearValue.color.float32[3] = mClearColor.a;
			}
		}
		if(pDepth)
		{
			VkImageAspectFlags lAspect = 0;
			if((aFlags & eClearFrameBufferFlag_Depth) && mbDepthWrite && (pDepth->mAspect & VK_IMAGE_ASPECT_DEPTH_BIT))
				lAspect |= VK_IMAGE_ASPECT_DEPTH_BIT;
			if((aFlags & eClearFrameBufferFlag_Stencil) && mlStencilWriteMask != 0 && (pDepth->mAspect & VK_IMAGE_ASPECT_STENCIL_BIT))
				lAspect |= VK_IMAGE_ASPECT_STENCIL_BIT;
			if(lAspect)
			{
				VkClearAttachment &att = vAttachments[lCount++];
				att.aspectMask = lAspect;
				att.colorAttachment = 0;
				att.clearValue.depthStencil.depth = mfClearDepth;
				att.clearValue.depthStencil.stencil = (uint32_t)mlClearStencil;
			}
		}
		if(lCount==0) return;

		//glClear is limited by the scissor test but not by the viewport
		VkClearRect rect = {};
		int x=0, y=0, w=mvRenderAreaSize.x, h=mvRenderAreaSize.y;
		if(mbScissorActive)
		{
			//Scissor coords are top-down but the rendered image is y-flipped,
			//so flip the rect like the GL backend does.
			x = cMath::Max(mvScissorPos.x, 0);
			y = cMath::Max(mvRenderAreaSize.y - mvScissorPos.y - mvScissorSize.y, 0);
			w = cMath::Min(mvScissorPos.x + mvScissorSize.x, mvRenderAreaSize.x) - x;
			h = cMath::Min(mvRenderAreaSize.y - mvScissorPos.y, mvRenderAreaSize.y) - y;
		}
		if(w <= 0 || h <= 0) return;
		rect.rect.offset.x = x;
		rect.rect.offset.y = y;
		rect.rect.extent.width = (uint32_t)w;
		rect.rect.extent.height = (uint32_t)h;
		rect.baseArrayLayer = 0;
		rect.layerCount = 1;
		vkCmdClearAttachments(mCmd, lCount, vAttachments, 1, &rect);
	}

	//-----------------------------------------------------------------------

	void cLowLevelGraphicsVK::SetCurrentFrameBuffer(iFrameBuffer* apFrameBuffer, const cVector2l &avPos, const cVector2l& avSize)
	{
		if(mpFrameBuffer != apFrameBuffer)
		{
			EndRendering();

			iFrameBuffer *pPrevFameBuffer = mpFrameBuffer;

			mpFrameBuffer = apFrameBuffer;

			// Post tasks like generating mipmaps
			if(pPrevFameBuffer) pPrevFameBuffer->PostBindUpdate();
		}

		if(mpFrameBuffer)	mvFrameBufferTotalSize = mpFrameBuffer->GetSize();
		else				mvFrameBufferTotalSize = mvScreenSize;

		cVector2l vFrameBufferSize = avSize;
		if(vFrameBufferSize.x <0 || vFrameBufferSize.y<0) vFrameBufferSize = mvFrameBufferTotalSize;

		mvFrameBufferSize = vFrameBufferSize;
		mvFrameBufferPos = avPos;
		mbDynamicStateDirty = true;
	}

	//-----------------------------------------------------------------------

	void cLowLevelGraphicsVK::SetFrameBufferDrawTargets(int *apTargets, int alNumOfTargets)
	{
		if(mpFrameBuffer==NULL) return;
		EndRendering();
		static_cast<cFrameBufferVK*>(mpFrameBuffer)->SetDrawTargets(apTargets, alNumOfTargets);
	}

	//-----------------------------------------------------------------------

	void cLowLevelGraphicsVK::GetTargetImages(	cVKImage **apColor, int &alNumColor, cVKImage **apDepth,
												uint32_t *apColorMip, uint32_t *apColorLayer,
												uint32_t &alDepthMip, uint32_t &alDepthLayer, cVector2l &avTargetSize)
	{
		alNumColor = 0;
		*apDepth = NULL;
		alDepthMip = 0;
		alDepthLayer = 0;

		if(mpFrameBuffer==NULL)
		{
			apColor[0] = &mBackColor;
			apColorMip[0] = 0;
			apColorLayer[0] = 0;
			alNumColor = 1;
			*apDepth = &mBackDepth;
			avTargetSize = mvScreenSize;
			return;
		}

		cFrameBufferVK *pFB = static_cast<cFrameBufferVK*>(mpFrameBuffer);
		const int *pTargets = NULL;
		int lNumTargets = pFB->GetDrawTargets(&pTargets);

		avTargetSize = cVector2l(16384, 16384);
		bool bAny = false;
		for(int i=0; i<lNumTargets; ++i)
		{
			uint32_t lMip=0, lLayer=0;
			cVKImage *pImage = pFB->GetColorImage(pTargets[i], lMip, lLayer);
			apColor[alNumColor] = pImage;
			apColorMip[alNumColor] = lMip;
			apColorLayer[alNumColor] = lLayer;
			++alNumColor;
			if(pImage)
			{
				avTargetSize.x = cMath::Min(avTargetSize.x, cMath::Max((int)pImage->mExtent.width >> lMip, 1));
				avTargetSize.y = cMath::Min(avTargetSize.y, cMath::Max((int)pImage->mExtent.height >> lMip, 1));
				bAny = true;
			}
		}

		*apDepth = pFB->GetDepthImage(alDepthMip, alDepthLayer);
		if(*apDepth)
		{
			avTargetSize.x = cMath::Min(avTargetSize.x, cMath::Max((int)(*apDepth)->mExtent.width >> alDepthMip, 1));
			avTargetSize.y = cMath::Min(avTargetSize.y, cMath::Max((int)(*apDepth)->mExtent.height >> alDepthMip, 1));
			bAny = true;
		}
		if(bAny==false) avTargetSize = cVector2l(0,0);
	}

	//-----------------------------------------------------------------------

	void cLowLevelGraphicsVK::BeginRenderingIfNeeded()
	{
		if(mbRenderingActive) return;

		cVKImage *vColor[kMaxDrawColorBuffers];
		uint32_t vMip[kMaxDrawColorBuffers], vLayer[kMaxDrawColorBuffers];
		cVKImage *pDepth = NULL;
		uint32_t lDepthMip=0, lDepthLayer=0;
		int lNumColor = 0;
		cVector2l vSize;
		GetTargetImages(vColor, lNumColor, &pDepth, vMip, vLayer, lDepthMip, lDepthLayer, vSize);
		if(vSize.x <= 0 || vSize.y <= 0) return;

		VkRenderingAttachmentInfo vColorInfo[kMaxDrawColorBuffers];
		memset(vColorInfo, 0, sizeof(vColorInfo));

		mCurrentTargetKey = cVKPipelineKey();
		mCurrentTargetKey.mlNumColor = (uint8_t)lNumColor;

		for(int i=0; i<lNumColor; ++i)
		{
			vColorInfo[i].sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
			if(vColor[i]==NULL)
			{
				vColorInfo[i].imageView = VK_NULL_HANDLE;
				mCurrentTargetKey.mvColorFormat[i] = VK_FORMAT_UNDEFINED;
				continue;
			}
			TransitionImage(*vColor[i], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
			vColorInfo[i].imageView = GetAttachmentView(*vColor[i], vMip[i], vLayer[i]);
			vColorInfo[i].imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
			vColorInfo[i].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
			vColorInfo[i].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
			mCurrentTargetKey.mvColorFormat[i] = vColor[i]->mFormat;
		}

		VkRenderingAttachmentInfo depthInfo = {};
		VkRenderingAttachmentInfo stencilInfo = {};
		bool bDepth = false, bStencil = false;
		if(pDepth)
		{
			TransitionImage(*pDepth, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
			VkImageView view = GetAttachmentView(*pDepth, lDepthMip, lDepthLayer);
			if(pDepth->mAspect & VK_IMAGE_ASPECT_DEPTH_BIT)
			{
				depthInfo.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
				depthInfo.imageView = view;
				depthInfo.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
				depthInfo.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
				depthInfo.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
				mCurrentTargetKey.mDepthFormat = pDepth->mFormat;
				bDepth = true;
			}
			if(pDepth->mAspect & VK_IMAGE_ASPECT_STENCIL_BIT)
			{
				stencilInfo = depthInfo;
				stencilInfo.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
				stencilInfo.imageView = view;
				stencilInfo.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
				stencilInfo.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
				stencilInfo.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
				mCurrentTargetKey.mStencilFormat = pDepth->mFormat;
				bStencil = true;
			}
		}

		VkRenderingInfo renderInfo = {};
		renderInfo.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
		renderInfo.renderArea.extent.width = (uint32_t)vSize.x;
		renderInfo.renderArea.extent.height = (uint32_t)vSize.y;
		renderInfo.layerCount = 1;
		renderInfo.colorAttachmentCount = (uint32_t)lNumColor;
		renderInfo.pColorAttachments = lNumColor ? vColorInfo : NULL;
		renderInfo.pDepthAttachment = bDepth ? &depthInfo : NULL;
		renderInfo.pStencilAttachment = bStencil ? &stencilInfo : NULL;
		vkCmdBeginRendering(mCmd, &renderInfo);

		mvRenderAreaSize = vSize;
		mbRenderingActive = true;
		//Dynamic state and the bound pipeline are command-buffer scoped: they
		//persist across render passes. Only the viewport/scissor rect depends on
		//the new target.
		mbViewportDirty = true;
	}

	//-----------------------------------------------------------------------

	void cLowLevelGraphicsVK::EndRendering()
	{
		if(mbRenderingActive==false) return;
		//Occlusion queries must end inside the render pass they began in;
		//close any that are still open before ending the pass.
		if(mvOpenQueries.empty()==false)
		{
			for(size_t i=0; i<mvOpenQueries.size(); ++i)
				vkCmdEndQuery(mCmd, mQueryPool, mvOpenQueries[i]);
			mvOpenQueries.clear();
		}
		vkCmdEndRendering(mCmd);
		mbRenderingActive = false;
	}

	//-----------------------------------------------------------------------

	void cLowLevelGraphicsVK::OnFrameBufferChanged(cFrameBufferVK *apFrameBuffer)
	{
		if(mpFrameBuffer == apFrameBuffer) EndRendering();
	}

	void cLowLevelGraphicsVK::OnFrameBufferDestroyed(cFrameBufferVK *apFrameBuffer)
	{
		if(mpFrameBuffer == apFrameBuffer)
		{
			EndRendering();
			mpFrameBuffer = NULL;
		}
	}

	void cLowLevelGraphicsVK::OnTextureDestroyed(cVKTexture *apTexture)
	{
		for(int i=0; i<kMaxTextureUnits; ++i)
			if(mvTextures[i] == apTexture) mvTextures[i] = NULL;
		if(mpFrameBuffer && static_cast<cFrameBufferVK*>(mpFrameBuffer)->UsesAttachment(apTexture))
			EndRendering();
	}

	void cLowLevelGraphicsVK::OnVertexBufferDestroyed(cVertexBufferVK *apBuffer)
	{
		if(mpRayTracing) mpRayTracing->OnVertexBufferDestroyed(apBuffer);
	}

	void cLowLevelGraphicsVK::SetRayTracingActive(bool abX)
	{
		mbRTActive = abX && mpRayTracing && mpRayTracing->IsReady();
	}

	void cLowLevelGraphicsVK::RT_BeginScene(const cMatrixf &aViewMtx, const cMatrixf &aProjMtx, float afFarPlane)
	{
		if(mbRTActive && mpRayTracing) mpRayTracing->BeginScene(aViewMtx, aProjMtx, afFarPlane);
	}

	void cLowLevelGraphicsVK::RT_AddInstance(iVertexBuffer *apVB, const cMatrixf *apWorldMtx, bool abShadowCaster)
	{
		if(mbRTActive && mpRayTracing) mpRayTracing->AddInstance(apVB, apWorldMtx, abShadowCaster);
	}

	bool cLowLevelGraphicsVK::RT_RenderAO(	iFrameBuffer *apTarget, iTexture *apNormalTex, iTexture *apDepthTex,
											const cVector2l &avTargetSize, float afRadius, float afIntensity, int alRays)
	{
		if(mbRTActive==false || mpRayTracing==NULL) return false;
		return mpRayTracing->RenderAO(apTarget, apNormalTex, apDepthTex, avTargetSize, afRadius, afIntensity, alRays);
	}

	bool cLowLevelGraphicsVK::RT_RenderShadowMask(	iFrameBuffer *apTarget, iTexture *apNormalTex, iTexture *apDepthTex,
													const cVector2l &avTargetSize, const cRect2l &aClipRect,
													const cVector3f &avLightPosWorld, float afLightRadius,
													float afSourceRadius, int alRays)
	{
		if(mbRTActive==false || mpRayTracing==NULL) return false;
		return mpRayTracing->RenderShadowMask(	apTarget, apNormalTex, apDepthTex, avTargetSize, aClipRect,
												avLightPosWorld, afLightRadius, afSourceRadius, alRays);
	}

	bool cLowLevelGraphicsVK::RT_RenderReflections(	iFrameBuffer *apTarget, iTexture *apNormalTex, iTexture *apDepthTex,
													iTexture *apSpecTex, iTexture *apSceneColorTex,
													const cVector2l &avTargetSize, float afIntensity,
													float afMaxDistance, int alRays)
	{
		if(mbRTActive==false || mpRayTracing==NULL) return false;
		return mpRayTracing->RenderReflections(	apTarget, apNormalTex, apDepthTex, apSpecTex, apSceneColorTex,
												avTargetSize, afIntensity, afMaxDistance, alRays);
	}

	void cLowLevelGraphicsVK::OnProgramDestroyed(cVKProgram *apProgram)
	{
		if(mpCurrentProgram == apProgram) mpCurrentProgram = NULL;
	}

	void cLowLevelGraphicsVK::SetCurrentProgram(cVKProgram *apProgram)
	{
		mpCurrentProgram = apProgram;
	}

	//-----------------------------------------------------------------------

	//////////////////////////////////////////////////////////////////////////
	// RENDER STATE
	//////////////////////////////////////////////////////////////////////////

	//-----------------------------------------------------------------------

	void cLowLevelGraphicsVK::SetColorWriteActive(bool abR,bool abG,bool abB,bool abA)
	{
		mvColorWrite[0] = abR; mvColorWrite[1] = abG; mvColorWrite[2] = abB; mvColorWrite[3] = abA;
	}

	void cLowLevelGraphicsVK::SetDepthWriteActive(bool abX){ mbDepthWrite = abX; mbDynamicStateDirty = true; }
	void cLowLevelGraphicsVK::SetDepthTestActive(bool abX){ mbDepthTestActive = abX; mbDynamicStateDirty = true; }
	void cLowLevelGraphicsVK::SetDepthTestFunc(eDepthTestFunc aFunc){ mDepthTestFunc = aFunc; mbDynamicStateDirty = true; }
	void cLowLevelGraphicsVK::SetAlphaTestActive(bool abX){ mbAlphaTestActive = abX; }
	void cLowLevelGraphicsVK::SetAlphaTestFunc(eAlphaTestFunc aFunc,float afRef){ mAlphaTestFunc = aFunc; mfAlphaTestFuncRef = afRef; }

	void cLowLevelGraphicsVK::SetCullActive(bool abX){ mbCullActive = abX; mbDynamicStateDirty = true; }
	void cLowLevelGraphicsVK::SetCullMode(eCullMode aMode){ mCullMode = aMode; mbDynamicStateDirty = true; }

	void cLowLevelGraphicsVK::SetStencilActive(bool abX){ mbStencilActive = abX; mbDynamicStateDirty = true; }
	void cLowLevelGraphicsVK::SetStencilWriteMask(unsigned int alMask){ mlStencilWriteMask = alMask; mbDynamicStateDirty = true; }

	void cLowLevelGraphicsVK::SetStencil(eStencilFunc aFunc,int alRef, unsigned int aMask,
		eStencilOp aFailOp,eStencilOp aZFailOp,eStencilOp aZPassOp)
	{
		mlStencilRef = alRef;
		mlStencilCompareMask = aMask;
		for(int i=0; i<2; ++i)
		{
			mStencilFunc[i] = aFunc;
			mStencilFailOp[i] = aFailOp;
			mStencilZFailOp[i] = aZFailOp;
			mStencilZPassOp[i] = aZPassOp;
		}
		mbDynamicStateDirty = true;
	}

	void cLowLevelGraphicsVK::SetStencilTwoSide(eStencilFunc aFrontFunc,eStencilFunc aBackFunc,
		int alRef, unsigned int aMask,
		eStencilOp aFrontFailOp,eStencilOp aFrontZFailOp,eStencilOp aFrontZPassOp,
		eStencilOp aBackFailOp,eStencilOp aBackZFailOp,eStencilOp aBackZPassOp)
	{
		mlStencilRef = alRef;
		mlStencilCompareMask = aMask;
		mStencilFunc[0] = aFrontFunc;
		mStencilFailOp[0] = aFrontFailOp;
		mStencilZFailOp[0] = aFrontZFailOp;
		mStencilZPassOp[0] = aFrontZPassOp;
		mStencilFunc[1] = aBackFunc;
		mStencilFailOp[1] = aBackFailOp;
		mStencilZFailOp[1] = aBackZFailOp;
		mStencilZPassOp[1] = aBackZPassOp;
		mbDynamicStateDirty = true;
	}

	void cLowLevelGraphicsVK::SetScissorActive(bool abX){ mbScissorActive = abX; mbDynamicStateDirty = true; }

	void cLowLevelGraphicsVK::SetScissorRect(const cVector2l& avPos, const cVector2l& avSize)
	{
		cVector2l vFrameBufferSize;
		if(mpFrameBuffer)	vFrameBufferSize = mpFrameBuffer->GetSize();
		else				vFrameBufferSize = mvScreenSize;

		//Clip rects are computed in engine top-left screen coordinates (see
		//cMath::GetClipRectFromNormalizedMinMax). Keep that representation here;
		//ApplyDynamicState performs the backend-specific vertical flip when
		//emitting the Vulkan scissor.
		mvScissorPos = cVector2l(avPos.x, avPos.y);
		mvScissorSize = avSize;
		mbDynamicStateDirty = true;
	}

	void cLowLevelGraphicsVK::SetClipPlane(int alIdx, const cPlanef& aPlane)
	{
		mvClipPlanes[alIdx] = aPlane;

		//Like glClipPlane the plane is stored in eye space using the current model view matrix
		cMatrixf mtxInv = cMath::MatrixInverse(mvMatrixStack[eMatrix_ModelView].back());
		float vP[4] = {aPlane.a, aPlane.b, aPlane.c, aPlane.d};
		float vEye[4];
		for(int j=0; j<4; ++j)
			vEye[j] = vP[0]*mtxInv.m[0][j] + vP[1]*mtxInv.m[1][j] + vP[2]*mtxInv.m[2][j] + vP[3]*mtxInv.m[3][j];
		mvEyeClipPlanes[alIdx] = cPlanef(vEye[0], vEye[1], vEye[2], vEye[3]);
	}

	cPlanef cLowLevelGraphicsVK::GetClipPlane(int alIdx)
	{
		return mvClipPlanes[alIdx];
	}

	void cLowLevelGraphicsVK::SetClipPlaneActive(int alIdx, bool abX)
	{
		mvClipPlaneActive[alIdx] = abX;
	}

	void cLowLevelGraphicsVK::SetColor(const cColor &aColor)
	{
		mCurrentColor = aColor;
	}

	void cLowLevelGraphicsVK::SetBlendActive(bool abX){ mbBlendActive = abX; }

	void cLowLevelGraphicsVK::SetBlendFunc(eBlendFunc aSrcFactor, eBlendFunc aDestFactor)
	{
		mBlendSrcColor = mBlendSrcAlpha = aSrcFactor;
		mBlendDstColor = mBlendDstAlpha = aDestFactor;
	}

	void cLowLevelGraphicsVK::SetBlendFuncSeparate(eBlendFunc aSrcFactorColor, eBlendFunc aDestFactorColor,
		eBlendFunc aSrcFactorAlpha, eBlendFunc aDestFactorAlpha)
	{
		mBlendSrcColor = aSrcFactorColor;
		mBlendDstColor = aDestFactorColor;
		mBlendSrcAlpha = aSrcFactorAlpha;
		mBlendDstAlpha = aDestFactorAlpha;
	}

	void cLowLevelGraphicsVK::SetPolygonOffsetActive(bool abX){ mbPolygonOffsetActive = abX; mbDynamicStateDirty = true; }

	void cLowLevelGraphicsVK::SetPolygonOffset(float afBias, float afSlopeScaleBias)
	{
		mfPolygonOffsetBias = afBias;
		mfPolygonOffsetSlope = afSlopeScaleBias;
		mbDynamicStateDirty = true;
	}

	//-----------------------------------------------------------------------

	//////////////////////////////////////////////////////////////////////////
	// MATRIX
	//////////////////////////////////////////////////////////////////////////

	//-----------------------------------------------------------------------

	void cLowLevelGraphicsVK::PushMatrix(eMatrix aMtxType)
	{
		mvMatrixStack[aMtxType].push_back(mvMatrixStack[aMtxType].back());
	}

	void cLowLevelGraphicsVK::PopMatrix(eMatrix aMtxType)
	{
		if(mvMatrixStack[aMtxType].size() > 1) mvMatrixStack[aMtxType].pop_back();
	}

	void cLowLevelGraphicsVK::SetMatrix(eMatrix aMtxType, const cMatrixf& a_mtxA)
	{
		mvMatrixStack[aMtxType].back() = a_mtxA;
	}

	void cLowLevelGraphicsVK::SetIdentityMatrix(eMatrix aMtxType)
	{
		mvMatrixStack[aMtxType].back() = cMatrixf::Identity;
	}

	static cMatrixf MakeOrtho(float l, float r, float b, float t, float n, float f)
	{
		cMatrixf mtx = cMatrixf::Identity;
		mtx.m[0][0] = 2.0f/(r-l);	mtx.m[0][3] = -(r+l)/(r-l);
		mtx.m[1][1] = 2.0f/(t-b);	mtx.m[1][3] = -(t+b)/(t-b);
		mtx.m[2][2] = -2.0f/(f-n);	mtx.m[2][3] = -(f+n)/(f-n);
		return mtx;
	}

	void cLowLevelGraphicsVK::SetOrthoProjection(const cVector2f& avSize, float afMin, float afMax)
	{
		mvMatrixStack[eMatrix_Projection].back() = MakeOrtho(0,avSize.x,avSize.y,0,afMin,afMax);
	}

	void cLowLevelGraphicsVK::SetOrthoProjection(const cVector3f& avMin, const cVector3f& avMax)
	{
		mvMatrixStack[eMatrix_Projection].back() = MakeOrtho(avMin.x,avMax.x,avMax.y,avMin.y,avMin.z,avMax.z);
	}

	//-----------------------------------------------------------------------

	//////////////////////////////////////////////////////////////////////////
	// TEXTURE OPERATIONS
	//////////////////////////////////////////////////////////////////////////

	//-----------------------------------------------------------------------

	void cLowLevelGraphicsVK::SetTexture(unsigned int alUnit,iTexture* apTex)
	{
		if(alUnit >= kMaxTextureUnits) return;
		mvTextures[alUnit] = apTex;
	}

	void cLowLevelGraphicsVK::SetActiveTextureUnit(unsigned int alUnit)
	{
		mlActiveTextureUnit = alUnit;
	}

	void cLowLevelGraphicsVK::SetTextureEnv(eTextureParam aParam, int alVal)
	{
		static bool bWarned = false;
		WarnOnce(bWarned, "Vulkan renderer: SetTextureEnv is not supported (fixed function combiners)\n");
	}

	void cLowLevelGraphicsVK::SetTextureConstantColor(const cColor &aColor)
	{
	}

	//-----------------------------------------------------------------------

	//////////////////////////////////////////////////////////////////////////
	// DRAW PREPARATION
	//////////////////////////////////////////////////////////////////////////

	//-----------------------------------------------------------------------

	VkPipeline cLowLevelGraphicsVK::GetPipeline(const cVKPipelineKey& aKey, const cVKShaderSet *apShaders)
	{
		std::map<cVKPipelineKey, VkPipeline>::iterator it = m_mapPipelines.find(aKey);
		if(it != m_mapPipelines.end()) return it->second;

		VkPipelineShaderStageCreateInfo vStages[2] = {};
		vStages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
		vStages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
		vStages[0].module = apShaders->mVertex;
		vStages[0].pName = "main";
		vStages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
		vStages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
		vStages[1].module = apShaders->mFragment;
		vStages[1].pName = "main";

		VkVertexInputBindingDescription vBindings[eVKAttrib_LastEnum];
		VkVertexInputAttributeDescription vAttribs[eVKAttrib_LastEnum];
		uint32_t lNumAttribs = 0;
		for(int i=0; i<eVKAttrib_LastEnum; ++i)
		{
			if(aKey.mvVtxFormat[i] == eVKAttribFormat_None) continue;
			vBindings[lNumAttribs].binding = i;
			vBindings[lNumAttribs].stride = aKey.mvVtxStride[i];
			vBindings[lNumAttribs].inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
			vAttribs[lNumAttribs].location = i;
			vAttribs[lNumAttribs].binding = i;
			vAttribs[lNumAttribs].format = GetVKAttribVkFormat((eVKAttribFormat)aKey.mvVtxFormat[i]);
			vAttribs[lNumAttribs].offset = 0;
			++lNumAttribs;
		}

		VkPipelineVertexInputStateCreateInfo vertexInput = {};
		vertexInput.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
		vertexInput.vertexBindingDescriptionCount = lNumAttribs;
		vertexInput.pVertexBindingDescriptions = vBindings;
		vertexInput.vertexAttributeDescriptionCount = lNumAttribs;
		vertexInput.pVertexAttributeDescriptions = vAttribs;

		VkPipelineInputAssemblyStateCreateInfo inputAssembly = {};
		inputAssembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
		inputAssembly.topology = (VkPrimitiveTopology)aKey.mTopology;

		VkPipelineViewportStateCreateInfo viewportState = {};
		viewportState.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
		viewportState.viewportCount = 1;
		viewportState.scissorCount = 1;

		VkPipelineRasterizationStateCreateInfo raster = {};
		raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
		raster.polygonMode = VK_POLYGON_MODE_FILL;
		raster.lineWidth = 1.0f;

		VkPipelineMultisampleStateCreateInfo multisample = {};
		multisample.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
		multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

		VkPipelineDepthStencilStateCreateInfo depthStencil = {};
		depthStencil.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;

		VkPipelineColorBlendAttachmentState vBlend[kMaxDrawColorBuffers];
		memset(vBlend, 0, sizeof(vBlend));
		for(int i=0; i<aKey.mlNumColor; ++i)
		{
			vBlend[i].blendEnable = aKey.mbBlend ? VK_TRUE : VK_FALSE;
			vBlend[i].srcColorBlendFactor = (VkBlendFactor)aKey.mBlendSrcColor;
			vBlend[i].dstColorBlendFactor = (VkBlendFactor)aKey.mBlendDstColor;
			vBlend[i].colorBlendOp = VK_BLEND_OP_ADD;
			vBlend[i].srcAlphaBlendFactor = (VkBlendFactor)aKey.mBlendSrcAlpha;
			vBlend[i].dstAlphaBlendFactor = (VkBlendFactor)aKey.mBlendDstAlpha;
			vBlend[i].alphaBlendOp = VK_BLEND_OP_ADD;
			vBlend[i].colorWriteMask = aKey.mColorMask;
		}

		VkPipelineColorBlendStateCreateInfo colorBlend = {};
		colorBlend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
		colorBlend.attachmentCount = aKey.mlNumColor;
		colorBlend.pAttachments = vBlend;

		VkDynamicState vDynamic[] = {
			VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR,
			VK_DYNAMIC_STATE_CULL_MODE, VK_DYNAMIC_STATE_FRONT_FACE,
			VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE, VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE, VK_DYNAMIC_STATE_DEPTH_COMPARE_OP,
			VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE, VK_DYNAMIC_STATE_STENCIL_OP,
			VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK, VK_DYNAMIC_STATE_STENCIL_WRITE_MASK, VK_DYNAMIC_STATE_STENCIL_REFERENCE,
			VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE, VK_DYNAMIC_STATE_DEPTH_BIAS,
		};
		VkPipelineDynamicStateCreateInfo dynamicState = {};
		dynamicState.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
		dynamicState.dynamicStateCount = sizeof(vDynamic)/sizeof(vDynamic[0]);
		dynamicState.pDynamicStates = vDynamic;

		VkFormat vColorFormats[kMaxDrawColorBuffers];
		for(int i=0; i<kMaxDrawColorBuffers; ++i) vColorFormats[i] = (VkFormat)aKey.mvColorFormat[i];

		VkPipelineRenderingCreateInfo renderingInfo = {};
		renderingInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
		renderingInfo.colorAttachmentCount = aKey.mlNumColor;
		renderingInfo.pColorAttachmentFormats = vColorFormats;
		renderingInfo.depthAttachmentFormat = (VkFormat)aKey.mDepthFormat;
		renderingInfo.stencilAttachmentFormat = (VkFormat)aKey.mStencilFormat;

		VkGraphicsPipelineCreateInfo info = {};
		info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
		info.pNext = &renderingInfo;
		info.stageCount = 2;
		info.pStages = vStages;
		info.pVertexInputState = &vertexInput;
		info.pInputAssemblyState = &inputAssembly;
		info.pViewportState = &viewportState;
		info.pRasterizationState = &raster;
		info.pMultisampleState = &multisample;
		info.pDepthStencilState = &depthStencil;
		info.pColorBlendState = &colorBlend;
		info.pDynamicState = &dynamicState;
		info.layout = mPipelineLayout;

		VkPipeline pipeline = VK_NULL_HANDLE;
		VkResult res = vkCreateGraphicsPipelines(mDevice, mPipelineCache, 1, &info, NULL, &pipeline);
		if(res != VK_SUCCESS)
		{
			Error("Vulkan: could not create pipeline (VkResult %d)\n", (int)res);
			pipeline = VK_NULL_HANDLE;
		}
		m_mapPipelines[aKey] = pipeline;
		return pipeline;
	}

	//-----------------------------------------------------------------------

	void cLowLevelGraphicsVK::ApplyDynamicState()
	{
		if(mbViewportDirty || mbDynamicStateDirty)
		{
			//Viewport in GL (bottom-up) coordinates which equal the image rows
			VkViewport viewport;
			viewport.x = (float)mvFrameBufferPos.x;
			viewport.y = (float)((mvFrameBufferTotalSize.y - mvFrameBufferSize.y) - mvFrameBufferPos.y);
			viewport.width = (float)cMath::Max(mvFrameBufferSize.x, 1);
			viewport.height = (float)cMath::Max(mvFrameBufferSize.y, 1);
			viewport.minDepth = 0.0f;
			viewport.maxDepth = 1.0f;
			vkCmdSetViewport(mCmd, 0, 1, &viewport);

			int x=0, y=0, w=mvRenderAreaSize.x, h=mvRenderAreaSize.y;
			if(mbScissorActive)
			{
				//Scissor coords are top-down but the rendered image is y-flipped,
				//so flip the rect like the GL backend does.
				x = cMath::Max(mvScissorPos.x, 0);
				y = cMath::Max(mvRenderAreaSize.y - mvScissorPos.y - mvScissorSize.y, 0);
				w = cMath::Max(cMath::Min(mvScissorPos.x + mvScissorSize.x, mvRenderAreaSize.x) - x, 0);
				h = cMath::Max(cMath::Min(mvRenderAreaSize.y - mvScissorPos.y, mvRenderAreaSize.y) - y, 0);
			}
			VkRect2D scissor;
			scissor.offset.x = x;
			scissor.offset.y = y;
			scissor.extent.width = (uint32_t)w;
			scissor.extent.height = (uint32_t)h;
			vkCmdSetScissor(mCmd, 0, 1, &scissor);
			mbViewportDirty = false;
		}
		if(mbDynamicStateDirty==false) return;
		mbDynamicStateDirty = false;

		//GL front face is CW for eCullMode_CounterClockwise. Vulkan computes the winding
		//with the opposite sign for the same window coordinates, hence the swap.
		vkCmdSetCullMode(mCmd, mbCullActive ? VK_CULL_MODE_BACK_BIT : VK_CULL_MODE_NONE);
		VkFrontFace eFF = mCullMode == eCullMode_Clockwise ? VK_FRONT_FACE_CLOCKWISE : VK_FRONT_FACE_COUNTER_CLOCKWISE;
		vkCmdSetFrontFace(mCmd, eFF);

		vkCmdSetDepthTestEnable(mCmd, mbDepthTestActive ? VK_TRUE : VK_FALSE);
		vkCmdSetDepthWriteEnable(mCmd, mbDepthWrite ? VK_TRUE : VK_FALSE);
		vkCmdSetDepthCompareOp(mCmd, GetVKDepthFunc(mDepthTestFunc));

		vkCmdSetStencilTestEnable(mCmd, mbStencilActive ? VK_TRUE : VK_FALSE);
		vkCmdSetStencilOp(mCmd, VK_STENCIL_FACE_FRONT_BIT, GetVKStencilOp(mStencilFailOp[0]), GetVKStencilOp(mStencilZPassOp[0]),
						  GetVKStencilOp(mStencilZFailOp[0]), GetVKStencilFunc(mStencilFunc[0]));
		vkCmdSetStencilOp(mCmd, VK_STENCIL_FACE_BACK_BIT, GetVKStencilOp(mStencilFailOp[1]), GetVKStencilOp(mStencilZPassOp[1]),
						  GetVKStencilOp(mStencilZFailOp[1]), GetVKStencilFunc(mStencilFunc[1]));
		vkCmdSetStencilCompareMask(mCmd, VK_STENCIL_FACE_FRONT_AND_BACK, mlStencilCompareMask);
		vkCmdSetStencilWriteMask(mCmd, VK_STENCIL_FACE_FRONT_AND_BACK, mlStencilWriteMask);
		vkCmdSetStencilReference(mCmd, VK_STENCIL_FACE_FRONT_AND_BACK, (uint32_t)mlStencilRef);

		vkCmdSetDepthBiasEnable(mCmd, mbPolygonOffsetActive ? VK_TRUE : VK_FALSE);
		vkCmdSetDepthBias(mCmd, mfPolygonOffsetBias, 0.0f, mfPolygonOffsetSlope);
	}

	//-----------------------------------------------------------------------

	void cLowLevelGraphicsVK::UpdateBuiltins(cVKBuiltins &aBuiltins, uint32_t aBuiltinUse)
	{
		const cMatrixf &mtxModelView = mvMatrixStack[eMatrix_ModelView].back();
		const cMatrixf &mtxProjection = mvMatrixStack[eMatrix_Projection].back();

		cMatrixf mtxMVP = cMath::MatrixMul(mtxProjection, mtxModelView);

		StoreMatrix(aBuiltins.mtxMVP, mtxMVP);
		StoreMatrix(aBuiltins.mtxModelView, mtxModelView);
		StoreMatrix(aBuiltins.mtxProjection, mtxProjection);
		StoreMatrix(aBuiltins.mtxTexture, mvMatrixStack[eMatrix_Texture].back());
		//The full model-view inverse costs several hundred FLOPs; only produce
		//it for shaders that sample mtxNormal / mtxModelViewInverse.
		if(aBuiltinUse & eVKBltUse_Inverse)
		{
			cMatrixf mtxInv = cMath::MatrixInverseAffine(mtxModelView);
			if(aBuiltinUse & eVKBltUse_NormalMatrix)		StoreMatrix(aBuiltins.mtxNormal, mtxInv.GetTranspose());
			if(aBuiltinUse & eVKBltUse_ModelViewInverse)	StoreMatrix(aBuiltins.mtxModelViewInverse, mtxInv);
		}

		int lClipMask = 0;
		for(int i=0; i<kMaxClipPlanes; ++i)
		{
			aBuiltins.mvClipPlanes[i][0] = mvEyeClipPlanes[i].a;
			aBuiltins.mvClipPlanes[i][1] = mvEyeClipPlanes[i].b;
			aBuiltins.mvClipPlanes[i][2] = mvEyeClipPlanes[i].c;
			aBuiltins.mvClipPlanes[i][3] = mvEyeClipPlanes[i].d;
			if(mvClipPlaneActive[i]) lClipMask |= 1<<i;
		}
		aBuiltins.mvMisc[0] = lClipMask;
		aBuiltins.mvMisc[1] = mbAlphaTestActive ? GetAlphaFuncCode(mAlphaTestFunc) : 0;
		aBuiltins.mvMisc[2] = 0;
		aBuiltins.mvMisc[3] = 0;
		aBuiltins.mvAlphaRef[0] = mfAlphaTestFuncRef;
		aBuiltins.mvAlphaRef[1] = aBuiltins.mvAlphaRef[2] = aBuiltins.mvAlphaRef[3] = 0;
		for(int i=0; i<4; ++i)
		{
			aBuiltins.mvTexScale[i][0] = 1; aBuiltins.mvTexScale[i][1] = 1;
			aBuiltins.mvTexScale[i][2] = 1; aBuiltins.mvTexScale[i][3] = 1;
		}
		aBuiltins.mvColor[0] = mCurrentColor.r;
		aBuiltins.mvColor[1] = mCurrentColor.g;
		aBuiltins.mvColor[2] = mCurrentColor.b;
		aBuiltins.mvColor[3] = mCurrentColor.a;
	}

	//-----------------------------------------------------------------------

	bool cLowLevelGraphicsVK::PrepareDraw(VkPrimitiveTopology aTopology, const cVKVertexInput& aInput)
	{
		static bool bWarnedFeedback = false;

		//////////////////////////////
		// Shaders
		const cVKShaderSet *pShaders = &mFixedFunctionShaders;
		cVKProgram *pProgram = mpCurrentProgram;
		if(pProgram)
		{
			if(pProgram->IsValid()==false) return false;
			pShaders = pProgram->GetShaderSet(mbAlphaTestActive && mAlphaTestFunc != eAlphaTestFunc_Always);
		}

		cFrameBufferVK *pFB = mpFrameBuffer ? static_cast<cFrameBufferVK*>(mpFrameBuffer) : NULL;

		//////////////////////////////
		// Textures (must be transitioned before rendering starts)
		VkDescriptorImageInfo vImageInfos[kVKMaxSamplers];
		int lNumSamplers = 0;
		int lFFTexMask = 0;
		int lFFCubeMask = 0;
		float vTexScale[4][2];
		for(int i=0; i<4; ++i) { vTexScale[i][0] = 1; vTexScale[i][1] = 1; }

		if(pProgram == NULL)
		{
			lNumSamplers = 4;
			for(int i=0; i<3; ++i)
			{
				vImageInfos[i].sampler = mDummySampler;
				vImageInfos[i].imageView = mDummy2D.mView;
				vImageInfos[i].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

				cVKTexture *pTex = static_cast<cVKTexture*>(mvTextures[i]);
				if(pTex == NULL) continue;
				eTextureType type = pTex->GetType();
				if(type != eTextureType_2D && type != eTextureType_Rect) continue;
				cVKImage *pImage = pTex->GetCurrentImage();
				if(pImage == NULL || pImage->IsValid()==false || pImage->mView == VK_NULL_HANDLE) continue;
				if(pFB && pFB->UsesAttachment(pTex)) { WarnOnce(bWarnedFeedback, "Vulkan renderer: texture is bound while being rendered to\n"); continue; }

				TransitionImage(*pImage, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
				vImageInfos[i].sampler = pTex->GetSampler(false);
				vImageInfos[i].imageView = pImage->mView;
				lFFTexMask |= 1<<i;
				if(type == eTextureType_Rect)
				{
					vTexScale[i][0] = 1.0f / (float)cMath::Max(pTex->GetWidth(),1);
					vTexScale[i][1] = 1.0f / (float)cMath::Max(pTex->GetHeight(),1);
				}
			}

			//Fourth sampler slot is a cube map bound from texture unit 0 (skybox)
			vImageInfos[3].sampler = mDummySampler;
			vImageInfos[3].imageView = mDummyCube.mView;
			vImageInfos[3].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

			cVKTexture *pCubeTex = static_cast<cVKTexture*>(mvTextures[0]);
			if(pCubeTex && pCubeTex->GetType() == eTextureType_CubeMap)
			{
				cVKImage *pImage = pCubeTex->GetCurrentImage();
				bool bFeedback = pFB && pFB->UsesAttachment(pCubeTex);
				if(bFeedback) WarnOnce(bWarnedFeedback, "Vulkan renderer: texture is bound while being rendered to\n");
				if(pImage && pImage->IsValid() && pImage->mView != VK_NULL_HANDLE && bFeedback==false)
				{
					TransitionImage(*pImage, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
					vImageInfos[3].sampler = pCubeTex->GetSampler(false);
					vImageInfos[3].imageView = pImage->mView;
					lFFTexMask |= 1;
					lFFCubeMask = 1;
				}
			}
		}
		else
		{
			lNumSamplers = cMath::Min(pProgram->GetSamplerNum(), kVKMaxSamplers);
			for(int i=0; i<lNumSamplers; ++i)
			{
				const cVKSamplerSlot &slot = pProgram->GetSampler(i);
				bool bShadow = slot.mType == eVKSamplerType_2DShadow || slot.mType == eVKSamplerType_RectShadow;

				cVKImage *pDummy = &mDummy2D;
				if(slot.mType == eVKSamplerType_Cube) pDummy = &mDummyCube;
				else if(slot.mType == eVKSamplerType_3D) pDummy = &mDummy3D;

				vImageInfos[i].sampler = mDummySampler;
				if(bShadow)
				{
					cVKSamplerKey key = {};
					key.mFilter = eTextureFilter_Bilinear;
					key.mWrapS = key.mWrapT = key.mWrapR = eTextureWrap_ClampToEdge;
					key.mCompare = 1;
					vImageInfos[i].sampler = GetSampler(key);
				}
				vImageInfos[i].imageView = pDummy->mView;
				vImageInfos[i].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

				if(slot.mlUnit < 0 || slot.mlUnit >= kMaxTextureUnits) continue;
				cVKTexture *pTex = static_cast<cVKTexture*>(mvTextures[slot.mlUnit]);
				if(pTex == NULL) continue;

				eTextureType type = pTex->GetType();
				bool bMatch = false;
				switch(slot.mType)
				{
				case eVKSamplerType_2D:
				case eVKSamplerType_Rect:
				case eVKSamplerType_2DShadow:
				case eVKSamplerType_RectShadow:	bMatch = type == eTextureType_2D || type == eTextureType_Rect; break;
				case eVKSamplerType_Cube:		bMatch = type == eTextureType_CubeMap; break;
				case eVKSamplerType_3D:			bMatch = type == eTextureType_3D; break;
				case eVKSamplerType_1D:			bMatch = type == eTextureType_1D; break;
				default: break;
				}
				if(bMatch==false) continue;

				cVKImage *pImage = pTex->GetCurrentImage();
				if(pImage == NULL || pImage->IsValid()==false || pImage->mView == VK_NULL_HANDLE) continue;
				if(pFB && pFB->UsesAttachment(pTex)) { WarnOnce(bWarnedFeedback, "Vulkan renderer: texture is bound while being rendered to\n"); continue; }

				TransitionImage(*pImage, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
				vImageInfos[i].sampler = pTex->GetSampler(bShadow);
				vImageInfos[i].imageView = pImage->mView;
			}
		}

		//////////////////////////////
		// Start rendering
		BeginRenderingIfNeeded();
		if(mbRenderingActive==false) return false;

		//////////////////////////////
		// Vertex input (missing attributes come from a constant buffer)
		if(mlDefaultAttribsSerial != mlFrameSerial || mDefaultAttribsColor != mCurrentColor || mDefaultAttribs.mpData == NULL)
		{
			mDefaultAttribs = AllocTransient(sizeof(float)*12, 16);
			float *pData = (float*)mDefaultAttribs.mpData;
			pData[0] = mCurrentColor.r; pData[1] = mCurrentColor.g; pData[2] = mCurrentColor.b; pData[3] = mCurrentColor.a;
			pData[4] = 0; pData[5] = 0; pData[6] = 0; pData[7] = 1;
			pData[8] = 0; pData[9] = 0; pData[10] = 1; pData[11] = 0;
			mlDefaultAttribsSerial = mlFrameSerial;
			mDefaultAttribsColor = mCurrentColor;
		}

		cVKPipelineKey key = mCurrentTargetKey;
		key.mlShaderId = pShaders->mlId;
		key.mTopology = (uint8_t)aTopology;

		VkBuffer vBuffers[eVKAttrib_LastEnum];
		VkDeviceSize vOffsets[eVKAttrib_LastEnum];
		uint32_t lFirstBinding = 0xFFFFFFFF, lLastBinding = 0;
		for(int i=0; i<eVKAttrib_LastEnum; ++i)
		{
			vBuffers[i] = mDefaultAttribs.mBuffer;
			vOffsets[i] = mDefaultAttribs.mOffset;
			if((pShaders->mlAttribMask & (1u<<i))==0) continue;

			if(aInput.mvFormat[i] != eVKAttribFormat_None)
			{
				key.mvVtxFormat[i] = aInput.mvFormat[i];
				key.mvVtxStride[i] = aInput.mvStride[i];
				vBuffers[i] = aInput.mvBuffer[i];
				vOffsets[i] = aInput.mvOffset[i];
			}
			else
			{
				key.mvVtxFormat[i] = eVKAttribFormat_Float4;
				key.mvVtxStride[i] = 0;
				if(i == eVKAttrib_Color0 || i == eVKAttrib_Color1)	vOffsets[i] = mDefaultAttribs.mOffset;
				else if(i == eVKAttrib_Normal)						vOffsets[i] = mDefaultAttribs.mOffset + sizeof(float)*8;
				else												vOffsets[i] = mDefaultAttribs.mOffset + sizeof(float)*4;
			}
			if(lFirstBinding == 0xFFFFFFFF) lFirstBinding = i;
			lLastBinding = i;
		}

		//////////////////////////////
		// Blend state
		key.mbBlend = mbBlendActive ? 1 : 0;
		if(mbBlendActive)
		{
			key.mBlendSrcColor = (uint8_t)GetVKBlend(mBlendSrcColor);
			key.mBlendDstColor = (uint8_t)GetVKBlend(mBlendDstColor);
			key.mBlendSrcAlpha = (uint8_t)GetVKBlend(mBlendSrcAlpha);
			key.mBlendDstAlpha = (uint8_t)GetVKBlend(mBlendDstAlpha);
		}
		key.mColorMask = (mvColorWrite[0] ? VK_COLOR_COMPONENT_R_BIT : 0) | (mvColorWrite[1] ? VK_COLOR_COMPONENT_G_BIT : 0) |
						 (mvColorWrite[2] ? VK_COLOR_COMPONENT_B_BIT : 0) | (mvColorWrite[3] ? VK_COLOR_COMPONENT_A_BIT : 0);


		VkPipeline pipeline = GetPipeline(key, pShaders);
		if(pipeline == VK_NULL_HANDLE) return false;
		if(pipeline != mBoundPipeline)
		{
			vkCmdBindPipeline(mCmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
			mBoundPipeline = pipeline;
		}

		ApplyDynamicState();

		//////////////////////////////
		// Uniforms
		cVKTransientAlloc builtinAlloc = AllocTransient(sizeof(cVKBuiltins), 16);
		cVKBuiltins *pBuiltins = (cVKBuiltins*)builtinAlloc.mpData;
		UpdateBuiltins(*pBuiltins, pShaders->mlBuiltinUse);
		pBuiltins->mvMisc[2] = lFFTexMask;
		pBuiltins->mvMisc[3] = lFFCubeMask;
		for(int i=0; i<4; ++i) { pBuiltins->mvTexScale[i][0] = vTexScale[i][0]; pBuiltins->mvTexScale[i][1] = vTexScale[i][1]; }

		VkWriteDescriptorSet vWrites[2 + kVKMaxSamplers];
		VkDescriptorBufferInfo vBufferInfos[2];
		uint32_t lNumWrites = 0;
		memset(vWrites, 0, (2 + lNumSamplers) * sizeof(VkWriteDescriptorSet));

		vBufferInfos[0].buffer = builtinAlloc.mBuffer;
		vBufferInfos[0].offset = builtinAlloc.mOffset;
		vBufferInfos[0].range = sizeof(cVKBuiltins);
		vWrites[lNumWrites].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		vWrites[lNumWrites].dstBinding = kVKBinding_Builtins;
		vWrites[lNumWrites].descriptorCount = 1;
		vWrites[lNumWrites].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
		vWrites[lNumWrites].pBufferInfo = &vBufferInfos[0];
		++lNumWrites;

		if(pProgram && pShaders->mbHasUserUniforms)
		{
			const std::vector<unsigned char>& vData = pProgram->GetUniformData();
			if(pProgram->mlCachedSerial != mlFrameSerial || pProgram->mlCachedVersion != pProgram->GetUniformVersion())
			{
				pProgram->mCachedAlloc = AllocTransient(vData.size(), 16);
				memcpy(pProgram->mCachedAlloc.mpData, &vData[0], vData.size());
				pProgram->mlCachedSerial = mlFrameSerial;
				pProgram->mlCachedVersion = pProgram->GetUniformVersion();
			}
			vBufferInfos[1].buffer = pProgram->mCachedAlloc.mBuffer;
			vBufferInfos[1].offset = pProgram->mCachedAlloc.mOffset;
			vBufferInfos[1].range = vData.size();
			vWrites[lNumWrites].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
			vWrites[lNumWrites].dstBinding = kVKBinding_Uniforms;
			vWrites[lNumWrites].descriptorCount = 1;
			vWrites[lNumWrites].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
			vWrites[lNumWrites].pBufferInfo = &vBufferInfos[1];
			++lNumWrites;
		}

		for(int i=0; i<lNumSamplers; ++i)
		{
			vWrites[lNumWrites].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
			vWrites[lNumWrites].dstBinding = kVKBinding_FirstSampler + i;
			vWrites[lNumWrites].descriptorCount = 1;
			vWrites[lNumWrites].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
			vWrites[lNumWrites].pImageInfo = &vImageInfos[i];
			++lNumWrites;
		}

		mpCmdPushDescriptorSet(mCmd, VK_PIPELINE_BIND_POINT_GRAPHICS, mPipelineLayout, 0, lNumWrites, vWrites);

		//////////////////////////////
		// Vertex buffers
		if(lFirstBinding != 0xFFFFFFFF)
		{
			vkCmdBindVertexBuffers(mCmd, lFirstBinding, lLastBinding - lFirstBinding + 1,
								   &vBuffers[lFirstBinding], &vOffsets[lFirstBinding]);
		}

		return true;
	}

	//-----------------------------------------------------------------------

	void cLowLevelGraphicsVK::DrawVertexBuffer(	cVertexBufferVK *apBuffer, VkPrimitiveTopology aTopology,
												const cVKVertexInput& aInput, VkBuffer aIndexBuffer, VkDeviceSize alIndexOffset,
												uint32_t alIndexCount)
	{
		if(alIndexCount == 0) return;

		if(PrepareDraw(aTopology, aInput)==false) return;
		vkCmdBindIndexBuffer(mCmd, aIndexBuffer, alIndexOffset, VK_INDEX_TYPE_UINT32);
		vkCmdDrawIndexed(mCmd, alIndexCount, 1, 0, 0, 0);
	}

	//-----------------------------------------------------------------------

	//////////////////////////////////////////////////////////////////////////
	// IMMEDIATE DRAWING
	//////////////////////////////////////////////////////////////////////////

	//-----------------------------------------------------------------------

	void cLowLevelGraphicsVK::ImmVertex(const cVector3f& avPos, const cColor& aCol, const cVector3f& avTex0,
										const cVector3f& avTex1, const cVector3f& avTex2)
	{
		cImmVertex vtx;
		vtx.pos[0] = avPos.x; vtx.pos[1] = avPos.y; vtx.pos[2] = avPos.z;
		vtx.col[0] = aCol.r; vtx.col[1] = aCol.g; vtx.col[2] = aCol.b; vtx.col[3] = aCol.a;
		vtx.tex0[0] = avTex0.x; vtx.tex0[1] = avTex0.y; vtx.tex0[2] = avTex0.z;
		vtx.tex1[0] = avTex1.x; vtx.tex1[1] = avTex1.y; vtx.tex1[2] = avTex1.z;
		vtx.tex2[0] = avTex2.x; vtx.tex2[1] = avTex2.y; vtx.tex2[2] = avTex2.z;
		vtx.norm[0] = 0; vtx.norm[1] = 0; vtx.norm[2] = 1;
		mvImmVertices.push_back(vtx);
	}

	void cLowLevelGraphicsVK::FlushImmediate(VkPrimitiveTopology aTopology)
	{
		if(mvImmVertices.empty()) return;

		VkDeviceSize lSize = sizeof(cImmVertex) * mvImmVertices.size();
		cVKTransientAlloc alloc = AllocTransient(lSize, 16);
		memcpy(alloc.mpData, &mvImmVertices[0], lSize);

		const uint32_t lStride = sizeof(cImmVertex);
		cVKVertexInput input;
		input.Set(eVKAttrib_Position, eVKAttribFormat_Float3, alloc.mBuffer, alloc.mOffset + offsetof(cImmVertex, pos), lStride);
		input.Set(eVKAttrib_Color0, eVKAttribFormat_Float4, alloc.mBuffer, alloc.mOffset + offsetof(cImmVertex, col), lStride);
		input.Set(eVKAttrib_Tex0, eVKAttribFormat_Float3, alloc.mBuffer, alloc.mOffset + offsetof(cImmVertex, tex0), lStride);
		input.Set(eVKAttrib_Tex1, eVKAttribFormat_Float3, alloc.mBuffer, alloc.mOffset + offsetof(cImmVertex, tex1), lStride);
		input.Set(eVKAttrib_Tex2, eVKAttribFormat_Float3, alloc.mBuffer, alloc.mOffset + offsetof(cImmVertex, tex2), lStride);
		input.Set(eVKAttrib_Normal, eVKAttribFormat_Float3, alloc.mBuffer, alloc.mOffset + offsetof(cImmVertex, norm), lStride);

		uint32_t lCount = (uint32_t)mvImmVertices.size();
		mvImmVertices.clear();

		if(PrepareDraw(aTopology, input)==false) return;
		vkCmdDraw(mCmd, lCount, 1, 0, 0);
	}

	//-----------------------------------------------------------------------

	void cLowLevelGraphicsVK::DrawTriangle(tVertexVec& avVtx)
	{
		for(int i=0;i<3;i++) ImmVertex(avVtx[i].pos, avVtx[i].col, avVtx[i].tex);
		FlushImmediate(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
	}

	//-----------------------------------------------------------------------

	static const int gvQuadToTri[6] = {0,1,2, 0,2,3};

	void cLowLevelGraphicsVK::DrawQuad(const cVector3f &avPos,const cVector2f &avSize,const cColor& aColor)
	{
		DrawQuad(avPos, avSize, cVector2f(0,0), cVector2f(1,1), aColor);
	}

	void cLowLevelGraphicsVK::DrawQuad(const cVector3f &avPos,const cVector2f &avSize,
		const cVector2f &avMinTexCoord,const cVector2f &avMaxTexCoord,
		const cColor& aColor)
	{
		DrawQuad(avPos, avSize, avMinTexCoord, avMaxTexCoord, avMinTexCoord, avMaxTexCoord, aColor);
	}

	void cLowLevelGraphicsVK::DrawQuad(const cVector3f &avPos,const cVector2f &avSize,
		const cVector2f &avMinTexCoord0,const cVector2f &avMaxTexCoord0,
		const cVector2f &avMinTexCoord1,const cVector2f &avMaxTexCoord1,
		const cColor& aColor)
	{
		cVector3f vPos[4] = {
			cVector3f(avPos.x, avPos.y, avPos.z),
			cVector3f(avPos.x+avSize.x, avPos.y, avPos.z),
			cVector3f(avPos.x+avSize.x, avPos.y+avSize.y, avPos.z),
			cVector3f(avPos.x, avPos.y+avSize.y, avPos.z)
		};
		cVector3f vTex0[4] = {
			cVector3f(avMinTexCoord0.x, avMinTexCoord0.y, 0), cVector3f(avMaxTexCoord0.x, avMinTexCoord0.y, 0),
			cVector3f(avMaxTexCoord0.x, avMaxTexCoord0.y, 0), cVector3f(avMinTexCoord0.x, avMaxTexCoord0.y, 0)
		};
		cVector3f vTex1[4] = {
			cVector3f(avMinTexCoord1.x, avMinTexCoord1.y, 0), cVector3f(avMaxTexCoord1.x, avMinTexCoord1.y, 0),
			cVector3f(avMaxTexCoord1.x, avMaxTexCoord1.y, 0), cVector3f(avMinTexCoord1.x, avMaxTexCoord1.y, 0)
		};
		for(int i=0; i<6; ++i)
		{
			int v = gvQuadToTri[i];
			ImmVertex(vPos[v], aColor, vTex0[v], vTex1[v], vTex0[v]);
		}
		FlushImmediate(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
	}

	void cLowLevelGraphicsVK::DrawQuad(const tVertexVec &avVtx)
	{
		for(int i=0; i<6; ++i)
		{
			const cVertex &v = avVtx[gvQuadToTri[i]];
			ImmVertex(v.pos, v.col, v.tex, v.tex, v.tex);
		}
		FlushImmediate(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
	}

	void cLowLevelGraphicsVK::DrawQuadMultiTex(const tVertexVec &avVtx,const tVector3fVec &avExtraUvs)
	{
		int lExtraUnits = (int)avExtraUvs.size()/4;
		for(int i=0; i<6; ++i)
		{
			int idx = gvQuadToTri[i];
			const cVertex &v = avVtx[idx];
			cVector3f vTex1 = lExtraUnits > 0 ? avExtraUvs[0*4 + idx] : v.tex;
			cVector3f vTex2 = lExtraUnits > 1 ? avExtraUvs[1*4 + idx] : v.tex;
			ImmVertex(v.pos, v.col, v.tex, vTex1, vTex2);
		}
		FlushImmediate(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
	}

	void cLowLevelGraphicsVK::DrawQuad(const tVertexVec &avVtx, const cColor aCol)
	{
		for(int i=0; i<6; ++i)
		{
			const cVertex &v = avVtx[gvQuadToTri[i]];
			ImmVertex(v.pos, aCol, v.tex, v.tex, v.tex);
		}
		FlushImmediate(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
	}

	void cLowLevelGraphicsVK::DrawQuad(const tVertexVec &avVtx,const float afZ)
	{
		for(int i=0; i<6; ++i)
		{
			const cVertex &v = avVtx[gvQuadToTri[i]];
			cVector3f vTex(v.tex.x, v.tex.y, afZ);
			ImmVertex(v.pos, v.col, vTex, vTex, vTex);
		}
		FlushImmediate(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
	}

	void cLowLevelGraphicsVK::DrawQuad(const tVertexVec &avVtx,const float afZ,const cColor &aCol)
	{
		for(int i=0; i<6; ++i)
		{
			const cVertex &v = avVtx[gvQuadToTri[i]];
			cVector3f vTex(v.tex.x, v.tex.y, afZ);
			ImmVertex(v.pos, aCol, vTex, vTex, vTex);
		}
		FlushImmediate(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
	}

	//-----------------------------------------------------------------------

	void cLowLevelGraphicsVK::DrawLine(const cVector3f& avBegin, const cVector3f& avEnd, cColor aCol)
	{
		ImmVertex(avBegin, aCol, 0);
		ImmVertex(avEnd, aCol, 0);
		FlushImmediate(VK_PRIMITIVE_TOPOLOGY_LINE_LIST);
	}

	void cLowLevelGraphicsVK::DrawLine(const cVector3f& avBegin, const cColor& aBeginCol, const cVector3f& avEnd, const cColor& aEndCol)
	{
		ImmVertex(avBegin, aBeginCol, 0);
		ImmVertex(avEnd, aEndCol, 0);
		FlushImmediate(VK_PRIMITIVE_TOPOLOGY_LINE_LIST);
	}

	void cLowLevelGraphicsVK::DrawBoxMinMax(const cVector3f& avMin, const cVector3f& avMax, cColor aCol)
	{
		cVector3f vCorners[8];
		for(int i=0; i<8; ++i)
		{
			vCorners[i] = cVector3f((i&1) ? avMax.x : avMin.x, (i&2) ? avMax.y : avMin.y, (i&4) ? avMax.z : avMin.z);
		}
		static const int vEdges[24] = { 0,1, 2,3, 4,5, 6,7, 0,2, 1,3, 4,6, 5,7, 0,4, 1,5, 2,6, 3,7 };
		for(int i=0; i<24; ++i) ImmVertex(vCorners[vEdges[i]], aCol, 0);
		FlushImmediate(VK_PRIMITIVE_TOPOLOGY_LINE_LIST);
	}

	void cLowLevelGraphicsVK::DrawSphere(const cVector3f& avPos, float afRadius, cColor aCol)
	{
		DrawSphere(avPos, afRadius, aCol, aCol, aCol);
	}

	void cLowLevelGraphicsVK::DrawSphere(const cVector3f& avPos, float afRadius, cColor aColX, cColor aColY, cColor aColZ)
	{
		int alSegments = 32;
		float afAngleStep = k2Pif /(float)alSegments;

		for(float a=0; a< k2Pif; a+= afAngleStep)
		{
			ImmVertex(cVector3f(avPos.x, avPos.y + sin(a)*afRadius, avPos.z + cos(a)*afRadius), aColX, 0);
			ImmVertex(cVector3f(avPos.x, avPos.y + sin(a+afAngleStep)*afRadius, avPos.z + cos(a+afAngleStep)*afRadius), aColX, 0);
		}
		for(float a=0; a< k2Pif; a+= afAngleStep)
		{
			ImmVertex(cVector3f(avPos.x + cos(a)*afRadius, avPos.y, avPos.z + sin(a)*afRadius), aColY, 0);
			ImmVertex(cVector3f(avPos.x + cos(a+afAngleStep)*afRadius, avPos.y, avPos.z + sin(a+afAngleStep)*afRadius), aColY, 0);
		}
		for(float a=0; a< k2Pif; a+= afAngleStep)
		{
			ImmVertex(cVector3f(avPos.x + cos(a)*afRadius, avPos.y + sin(a)*afRadius, avPos.z), aColZ, 0);
			ImmVertex(cVector3f(avPos.x + cos(a+afAngleStep)*afRadius, avPos.y + sin(a+afAngleStep)*afRadius, avPos.z), aColZ, 0);
		}
		FlushImmediate(VK_PRIMITIVE_TOPOLOGY_LINE_LIST);
	}

	void cLowLevelGraphicsVK::DrawLineQuad(const cRect2f& aRect, float afZ, cColor aCol)
	{
		DrawLineQuad(cVector3f(aRect.x, aRect.y, afZ), cVector2f(aRect.w, aRect.h), aCol);
	}

	void cLowLevelGraphicsVK::DrawLineQuad(const cVector3f &avPos,const cVector2f &avSize, cColor aCol)
	{
		ImmVertex(cVector3f(avPos.x,avPos.y,avPos.z), aCol, 0);
		ImmVertex(cVector3f(avPos.x+avSize.x,avPos.y,avPos.z), aCol, 0);
		ImmVertex(cVector3f(avPos.x+avSize.x,avPos.y+avSize.y,avPos.z), aCol, 0);
		ImmVertex(cVector3f(avPos.x,avPos.y+avSize.y,avPos.z), aCol, 0);
		ImmVertex(cVector3f(avPos.x,avPos.y,avPos.z), aCol, 0);
		FlushImmediate(VK_PRIMITIVE_TOPOLOGY_LINE_STRIP);
	}

	//-----------------------------------------------------------------------

	//////////////////////////////////////////////////////////////////////////
	// VERTEX BATCHING
	//////////////////////////////////////////////////////////////////////////

	//-----------------------------------------------------------------------

	void cLowLevelGraphicsVK::AddVertexToBatch(const cVertex *apVtx)
	{
		if(mlVertexCount/mlBatchStride >= mlBatchArraySize) return;
		float *p = &mpVertexArray[mlVertexCount];
		p[0] = apVtx->pos.x; p[1] = apVtx->pos.y; p[2] = apVtx->pos.z;
		p[3] = apVtx->col.r; p[4] = apVtx->col.g; p[5] = apVtx->col.b; p[6] = apVtx->col.a;
		p[7] = apVtx->tex.x; p[8] = apVtx->tex.y; p[9] = apVtx->tex.z;
		p[10] = apVtx->norm.x; p[11] = apVtx->norm.y; p[12] = apVtx->norm.z;
		mlVertexCount += mlBatchStride;
	}

	void cLowLevelGraphicsVK::AddVertexToBatch(const cVertex *apVtx, const cVector3f* avTransform)
	{
		if(mlVertexCount/mlBatchStride >= mlBatchArraySize) return;
		float *p = &mpVertexArray[mlVertexCount];
		p[0] = apVtx->pos.x+avTransform->x; p[1] = apVtx->pos.y+avTransform->y; p[2] = apVtx->pos.z+avTransform->z;
		p[3] = apVtx->col.r; p[4] = apVtx->col.g; p[5] = apVtx->col.b; p[6] = apVtx->col.a;
		p[7] = apVtx->tex.x; p[8] = apVtx->tex.y; p[9] = apVtx->tex.z;
		p[10] = apVtx->norm.x; p[11] = apVtx->norm.y; p[12] = apVtx->norm.z;
		mlVertexCount += mlBatchStride;
	}

	void cLowLevelGraphicsVK::AddVertexToBatch(const cVertex *apVtx, const cMatrixf* aMtx)
	{
	}

	void cLowLevelGraphicsVK::AddVertexToBatch_Size2D(const cVertex *apVtx, const cVector3f* avTransform,
		const cColor* apCol,const float& mfW, const float& mfH)
	{
		if(mlVertexCount/mlBatchStride >= mlBatchArraySize) return;
		float *p = &mpVertexArray[mlVertexCount];
		p[0] = avTransform->x + mfW; p[1] = avTransform->y + mfH; p[2] = avTransform->z;
		p[3] = apCol->r; p[4] = apCol->g; p[5] = apCol->b; p[6] = apCol->a;
		p[7] = apVtx->tex.x; p[8] = apVtx->tex.y; p[9] = apVtx->tex.z;
		mlVertexCount += mlBatchStride;
	}

	void cLowLevelGraphicsVK::AddVertexToBatch_Raw(const cVector3f& avPos, const cColor &aColor, const cVector3f& avTex)
	{
		if(mlVertexCount/mlBatchStride >= mlBatchArraySize) return;
		float *p = &mpVertexArray[mlVertexCount];
		p[0] = avPos.x; p[1] = avPos.y; p[2] = avPos.z;
		p[3] = aColor.r; p[4] = aColor.g; p[5] = aColor.b; p[6] = aColor.a;
		p[7] = avTex.x; p[8] = avTex.y; p[9] = avTex.z;
		mlVertexCount += mlBatchStride;
	}

	void cLowLevelGraphicsVK::AddIndexToBatch(int alIndex)
	{
		if(mlIndexCount >= mlBatchArraySize) return;
		mpIndexArray[mlIndexCount] = alIndex;
		mlIndexCount++;
	}

	void cLowLevelGraphicsVK::AddTexCoordToBatch(unsigned int alUnit,const cVector3f *apCoord)
	{
		unsigned int lCount = mlTexCoordArrayCount[alUnit];
		if(lCount/3 >= mlBatchArraySize) return;
		mpTexCoordArray[alUnit][lCount+0] = apCoord->x;
		mpTexCoordArray[alUnit][lCount+1] = apCoord->y;
		mpTexCoordArray[alUnit][lCount+2] = apCoord->z;
		mlTexCoordArrayCount[alUnit]+=3;
	}

	void cLowLevelGraphicsVK::SetBatchTextureUnitActive(unsigned int alUnit,bool abActive)
	{
		mbTexCoordArrayActive[alUnit] = abActive;
	}

	void cLowLevelGraphicsVK::FlushTriBatch(tVtxBatchFlag aTypeFlags, bool abAutoClear)
	{
		FlushBatch(false, aTypeFlags, abAutoClear);
	}

	void cLowLevelGraphicsVK::FlushQuadBatch(tVtxBatchFlag aTypeFlags, bool abAutoClear)
	{
		FlushBatch(true, aTypeFlags, abAutoClear);
	}

	void cLowLevelGraphicsVK::ClearBatch()
	{
		mlIndexCount = 0;
		mlVertexCount = 0;
	}

	//-----------------------------------------------------------------------

	void cLowLevelGraphicsVK::FlushBatch(bool abQuads, tVtxBatchFlag aTypeFlags, bool abAutoClear)
	{
		uint32_t lNumVertices = mlVertexCount / mlBatchStride;
		uint32_t lNumIndices = mlIndexCount;
		if(abQuads) lNumIndices = (mlIndexCount/4)*6;

		if(lNumVertices > 0 && lNumIndices > 0)
		{
			VkDeviceSize lVtxSize = sizeof(float) * mlBatchStride * lNumVertices;
			cVKTransientAlloc vtxAlloc = AllocTransient(lVtxSize, 16);
			memcpy(vtxAlloc.mpData, mpVertexArray, lVtxSize);

			cVKTransientAlloc idxAlloc = AllocTransient(sizeof(uint32_t)*lNumIndices, 16);
			uint32_t *pIdx = (uint32_t*)idxAlloc.mpData;
			if(abQuads)
			{
				for(uint32_t q=0; q<mlIndexCount/4; ++q)
					for(int i=0; i<6; ++i) pIdx[q*6+i] = mpIndexArray[q*4 + gvQuadToTri[i]];
			}
			else
			{
				memcpy(pIdx, mpIndexArray, sizeof(uint32_t)*lNumIndices);
			}

			const uint32_t lStride = sizeof(float)*mlBatchStride;
			cVKVertexInput input;
			if(aTypeFlags & eVtxBatchFlag_Position)	input.Set(eVKAttrib_Position, eVKAttribFormat_Float3, vtxAlloc.mBuffer, vtxAlloc.mOffset, lStride);
			if(aTypeFlags & eVtxBatchFlag_Color0)	input.Set(eVKAttrib_Color0, eVKAttribFormat_Float4, vtxAlloc.mBuffer, vtxAlloc.mOffset + 3*sizeof(float), lStride);
			if(aTypeFlags & eVtxBatchFlag_Normal)	input.Set(eVKAttrib_Normal, eVKAttribFormat_Float3, vtxAlloc.mBuffer, vtxAlloc.mOffset + 10*sizeof(float), lStride);

			tVtxBatchFlag vTexFlags[3] = {eVtxBatchFlag_Texture0, eVtxBatchFlag_Texture1, eVtxBatchFlag_Texture2};
			for(int unit=0; unit<3; ++unit)
			{
				if((aTypeFlags & vTexFlags[unit])==0) continue;
				eVKAttrib attrib = (eVKAttrib)(eVKAttrib_Tex0 + unit);
				if(mbTexCoordArrayActive[unit] && mlTexCoordArrayCount[unit] >= lNumVertices*3)
				{
					cVKTransientAlloc texAlloc = AllocTransient(sizeof(float)*3*lNumVertices, 16);
					memcpy(texAlloc.mpData, mpTexCoordArray[unit], sizeof(float)*3*lNumVertices);
					input.Set(attrib, eVKAttribFormat_Float3, texAlloc.mBuffer, texAlloc.mOffset, sizeof(float)*3);
				}
				else
				{
					input.Set(attrib, eVKAttribFormat_Float3, vtxAlloc.mBuffer, vtxAlloc.mOffset + 7*sizeof(float), lStride);
				}
			}

			if(PrepareDraw(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, input))
			{
				vkCmdBindIndexBuffer(mCmd, idxAlloc.mBuffer, idxAlloc.mOffset, VK_INDEX_TYPE_UINT32);
				vkCmdDrawIndexed(mCmd, lNumIndices, 1, 0, 0, 0);
			}
		}

		if(abAutoClear)
		{
			mlIndexCount = 0;
			mlVertexCount = 0;
			for(int i=0;i<kMaxTextureUnits;i++) mlTexCoordArrayCount[i]=0;
		}
	}

	//-----------------------------------------------------------------------
}
