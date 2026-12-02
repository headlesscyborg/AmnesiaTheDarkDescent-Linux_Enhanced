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

#include "impl/VKFrameBuffer.h"
#include "impl/VKTexture.h"

#include "system/LowLevelSystem.h"

#include <vector>
#include <algorithm>

namespace hpl {

	//Debug: registry of all depth-stencil images for frame dumping
	std::vector<cVKImage*> g_vAllVKDepthImages;

	//////////////////////////////////////////////////////////////////////////
	// DEPTH STENCIL BUFFER
	//////////////////////////////////////////////////////////////////////////

	//-----------------------------------------------------------------------

	cDepthStencilBufferVK::cDepthStencilBufferVK(const cVector2l& avSize, int alDepthBits, int alStencilBits, cLowLevelGraphicsVK *apGfx)
		: iDepthStencilBuffer(avSize,alDepthBits,alStencilBits)
	{
		mpGfxVK = apGfx;

		VkFormat format = VK_FORMAT_UNDEFINED;
		if(alStencilBits > 0)
		{
			format = mpGfxVK->GetDepthStencilFormat();
			if(alDepthBits <= 0 && mpGfxVK->FormatSupports(VK_FORMAT_S8_UINT, VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT))
				format = VK_FORMAT_S8_UINT;
		}
		else if(alDepthBits > 0)
		{
			format = mpGfxVK->GetDepthOnlyFormat(alDepthBits);
		}
		if(format == VK_FORMAT_UNDEFINED)
		{
			Error("Invalid depth-stencil buffer: %d depth bits, %d stencil bits\n", alDepthBits, alStencilBits);
			return;
		}

		VkImageUsageFlags lUsage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
		if(mpGfxVK->GetRayTracingDeviceEnabled()) lUsage |= VK_IMAGE_USAGE_SAMPLED_BIT;

		VkComponentMapping identity = {VK_COMPONENT_SWIZZLE_IDENTITY,VK_COMPONENT_SWIZZLE_IDENTITY,VK_COMPONENT_SWIZZLE_IDENTITY,VK_COMPONENT_SWIZZLE_IDENTITY};
		VkExtent3D extent = { (uint32_t)avSize.x, (uint32_t)avSize.y, 1 };
		if(mpGfxVK->CreateImage(mImage, VK_IMAGE_TYPE_2D, VK_IMAGE_VIEW_TYPE_2D, format, extent, 1, 1,
								lUsage, 0, identity)==false)
		{
			Error("Could not create depth-stencil buffer %dx%d\n", avSize.x, avSize.y);
			return;
		}
		mpGfxVK->ClearImage(mImage);
		g_vAllVKDepthImages.push_back(&mImage);
	}

	cDepthStencilBufferVK::~cDepthStencilBufferVK()
	{
		g_vAllVKDepthImages.erase(std::remove(g_vAllVKDepthImages.begin(), g_vAllVKDepthImages.end(), &mImage), g_vAllVKDepthImages.end());
		mpGfxVK->DestroyImage(mImage);
	}

	//-----------------------------------------------------------------------

	//////////////////////////////////////////////////////////////////////////
	// FRAME BUFFER
	//////////////////////////////////////////////////////////////////////////

	//-----------------------------------------------------------------------

	cFrameBufferVK::cFrameBufferVK(const tString& asName, cLowLevelGraphicsVK* apLowLevelGraphics)
		: iFrameBuffer(asName, apLowLevelGraphics)
	{
		mpGfxVK = apLowLevelGraphics;
		for(int i=0; i<kMaxDrawColorBuffers; ++i)
		{
			mvColorMip[i] = 0;
			mvColorLayer[i] = 0;
			mvDrawTargets[i] = i;
		}
		mlNumDrawTargets = 0;
		mlDepthMip = 0;
		mlDepthLayer = 0;
	}

	cFrameBufferVK::~cFrameBufferVK()
	{
		mpGfxVK->OnFrameBufferDestroyed(this);
	}

	//-----------------------------------------------------------------------

	void cFrameBufferVK::SetColor(int alIdx, iTexture *apTexture, int alMip, int alLayer)
	{
		mpGfxVK->OnFrameBufferChanged(this);
		mpColorBuffer[alIdx] = apTexture;
		mvColorMip[alIdx] = alMip;
		mvColorLayer[alIdx] = alLayer;
		if(apTexture) SetFirstSize(cVector2l(apTexture->GetSize().x, apTexture->GetSize().y));
	}

	void cFrameBufferVK::SetTexture2D(int alColorIdx, iTexture *apTexture, int alMipmapLevel)
	{
		if(apTexture && apTexture->GetType() != eTextureType_2D && apTexture->GetType() != eTextureType_Rect) return;
		SetColor(alColorIdx, apTexture, alMipmapLevel, 0);
	}

	void cFrameBufferVK::SetTexture3D(int alColorIdx, iTexture *apTexture, int alZ, int alMipmapLevel)
	{
		if(apTexture && apTexture->GetType() != eTextureType_3D) return;
		SetColor(alColorIdx, apTexture, alMipmapLevel, alZ);
	}

	void cFrameBufferVK::SetTextureCubeMap(int alColorIdx, iTexture *apTexture, int alFace, int alMipmapLevel)
	{
		if(apTexture && apTexture->GetType() != eTextureType_CubeMap) return;
		SetColor(alColorIdx, apTexture, alMipmapLevel, alFace);
	}

	void cFrameBufferVK::SetDepthTexture2D(iTexture *apTexture, int alMipmapLevel)
	{
		if(apTexture && apTexture->GetType() != eTextureType_2D && apTexture->GetType() != eTextureType_Rect) return;
		mpGfxVK->OnFrameBufferChanged(this);
		mpDepthBuffer = apTexture;
		mlDepthMip = alMipmapLevel;
		mlDepthLayer = 0;
		if(apTexture) SetFirstSize(cVector2l(apTexture->GetSize().x, apTexture->GetSize().y));
	}

	void cFrameBufferVK::SetDepthTextureCubeMap(iTexture *apTexture, int alFace, int alMipmapLevel)
	{
		if(apTexture && apTexture->GetType() != eTextureType_CubeMap) return;
		mpGfxVK->OnFrameBufferChanged(this);
		mpDepthBuffer = apTexture;
		mlDepthMip = alMipmapLevel;
		mlDepthLayer = alFace;
		if(apTexture) SetFirstSize(cVector2l(apTexture->GetSize().x, apTexture->GetSize().y));
	}

	void cFrameBufferVK::SetDepthStencilBuffer(iDepthStencilBuffer* apBuffer)
	{
		mpGfxVK->OnFrameBufferChanged(this);
		if(apBuffer == NULL)
		{
			mpDepthBuffer = NULL;
			mpStencilBuffer = NULL;
			return;
		}
		if(apBuffer->GetDepthBits() > 0) mpDepthBuffer = apBuffer;
		if(apBuffer->GetStencilBits() > 0) mpStencilBuffer = apBuffer;
		mlDepthMip = 0;
		mlDepthLayer = 0;
		SetFirstSize(apBuffer->GetSize());
	}

	//-----------------------------------------------------------------------

	bool cFrameBufferVK::CompileAndValidate()
	{
		mpGfxVK->OnFrameBufferChanged(this);

		//Default draw buffers: all attached color buffers in order (like the GL implementation)
		mlNumDrawTargets = 0;
		for(int i=0; i<kMaxDrawColorBuffers; ++i)
		{
			if(mpColorBuffer[i]) mvDrawTargets[mlNumDrawTargets++] = i;
		}

		bool bRet = true;
		for(int i=0; i<kMaxDrawColorBuffers; ++i)
		{
			if(mpColorBuffer[i]==NULL) continue;
			uint32_t lMip, lLayer;
			cVKImage *pImage = GetColorImage(i, lMip, lLayer);
			if(pImage == NULL || (pImage->mUsage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)==0)
			{
				Error("Frame buffer '%s' is not complete! Color attachment %d can not be rendered to!\n", msName.c_str(), i);
				bRet = false;
			}
		}
		uint32_t lMip, lLayer;
		if(mpDepthBuffer && GetDepthImage(lMip, lLayer)==NULL)
		{
			Error("Frame buffer '%s' is not complete! Invalid depth attachment!\n", msName.c_str());
			bRet = false;
		}
		return bRet;
	}

	//-----------------------------------------------------------------------

	void cFrameBufferVK::PostBindUpdate()
	{
		for(int i=0; i<kMaxDrawColorBuffers; ++i)
		{
			iFrameBufferAttachment *pAttachment = mpColorBuffer[i];
			if(pAttachment == NULL || pAttachment->GetFrameBufferAttachmentType() != eFrameBufferAttachment_Texture) continue;
			iTexture *pTexture = static_cast<iTexture*>(pAttachment);
			if(pTexture->UsesMipMaps()) pTexture->AutoGenerateMipmaps();
		}
	}

	//-----------------------------------------------------------------------

	void cFrameBufferVK::SetDrawTargets(const int *apTargets, int alNum)
	{
		mlNumDrawTargets = alNum > kMaxDrawColorBuffers ? kMaxDrawColorBuffers : alNum;
		for(int i=0; i<mlNumDrawTargets; ++i) mvDrawTargets[i] = apTargets[i];
	}

	//-----------------------------------------------------------------------

	cVKImage* cFrameBufferVK::GetColorImage(int alIdx, uint32_t &alMip, uint32_t &alLayer)
	{
		if(alIdx < 0 || alIdx >= kMaxDrawColorBuffers) return NULL;
		iFrameBufferAttachment *pAttachment = mpColorBuffer[alIdx];
		if(pAttachment == NULL || pAttachment->GetFrameBufferAttachmentType() != eFrameBufferAttachment_Texture) return NULL;

		cVKTexture *pTexture = static_cast<cVKTexture*>(pAttachment);
		cVKImage *pImage = pTexture->GetImage(0);
		if(pImage == NULL || pImage->IsValid()==false) return NULL;
		alMip = (uint32_t)mvColorMip[alIdx];
		alLayer = (uint32_t)mvColorLayer[alIdx];
		return pImage;
	}

	cVKImage* cFrameBufferVK::GetDepthImage(uint32_t &alMip, uint32_t &alLayer)
	{
		iFrameBufferAttachment *pAttachment = mpDepthBuffer ? mpDepthBuffer : mpStencilBuffer;
		if(pAttachment == NULL) return NULL;

		cVKImage *pImage = NULL;
		if(pAttachment->GetFrameBufferAttachmentType() == eFrameBufferAttachment_Texture)
		{
			pImage = static_cast<cVKTexture*>(pAttachment)->GetImage(0);
		}
		else
		{
			pImage = static_cast<cDepthStencilBufferVK*>(pAttachment)->GetImage();
		}
		if(pImage == NULL || pImage->IsValid()==false) return NULL;
		alMip = (uint32_t)mlDepthMip;
		alLayer = (uint32_t)mlDepthLayer;
		return pImage;
	}

	bool cFrameBufferVK::HasStencil()
	{
		uint32_t lMip, lLayer;
		cVKImage *pImage = GetDepthImage(lMip, lLayer);
		return pImage && (pImage->mAspect & VK_IMAGE_ASPECT_STENCIL_BIT);
	}

	bool cFrameBufferVK::UsesAttachment(iTexture *apTexture)
	{
		//Only attachments that are currently rendered to count (draw targets and depth)
		if(apTexture == NULL) return false;
		for(int i=0; i<mlNumDrawTargets; ++i)
		{
			int lIdx = mvDrawTargets[i];
			if(lIdx >= 0 && lIdx < kMaxDrawColorBuffers && mpColorBuffer[lIdx] == apTexture) return true;
		}
		return mpDepthBuffer == apTexture;
	}

	//-----------------------------------------------------------------------

	void cFrameBufferVK::SetFirstSize(const cVector2l &avSize)
	{
		if(mvSize.x > -1) return;
		mvSize = avSize;
	}

	//-----------------------------------------------------------------------
}
