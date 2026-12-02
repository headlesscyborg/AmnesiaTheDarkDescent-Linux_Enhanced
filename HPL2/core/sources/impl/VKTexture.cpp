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

#include "impl/VKTexture.h"

#include "system/LowLevelSystem.h"
#include "graphics/Bitmap.h"
#include "math/Math.h"

#include <cstring>
#include <cmath>
#include <algorithm>

namespace hpl {

	std::vector<cVKTexture*> g_vAllVKTextures;

	//////////////////////////////////////////////////////////////////////////
	// FORMAT HELPERS
	//////////////////////////////////////////////////////////////////////////

	//-----------------------------------------------------------------------

	static VkComponentMapping MakeSwizzle(VkComponentSwizzle r, VkComponentSwizzle g, VkComponentSwizzle b, VkComponentSwizzle a)
	{
		VkComponentMapping m = {r, g, b, a};
		return m;
	}

	VkFormat GetVKFormatFromPixelFormat(ePixelFormat aFormat, VkComponentMapping *apSwizzle)
	{
		const VkComponentSwizzle I = VK_COMPONENT_SWIZZLE_IDENTITY;
		const VkComponentSwizzle R = VK_COMPONENT_SWIZZLE_R;
		const VkComponentSwizzle G = VK_COMPONENT_SWIZZLE_G;
		const VkComponentSwizzle Z = VK_COMPONENT_SWIZZLE_ZERO;
		const VkComponentSwizzle O = VK_COMPONENT_SWIZZLE_ONE;
		*apSwizzle = MakeSwizzle(I,I,I,I);

		switch(aFormat)
		{
		case ePixelFormat_Alpha:			*apSwizzle = MakeSwizzle(Z,Z,Z,R); return VK_FORMAT_R8_UNORM;
		case ePixelFormat_Luminance:		*apSwizzle = MakeSwizzle(R,R,R,O); return VK_FORMAT_R8_UNORM;
		case ePixelFormat_LuminanceAlpha:	*apSwizzle = MakeSwizzle(R,R,R,G); return VK_FORMAT_R8G8_UNORM;
		case ePixelFormat_RGB:				return VK_FORMAT_R8G8B8A8_UNORM;
		case ePixelFormat_RGBA:				return VK_FORMAT_R8G8B8A8_UNORM;
		case ePixelFormat_BGR:				return VK_FORMAT_B8G8R8A8_UNORM;
		case ePixelFormat_BGRA:				return VK_FORMAT_B8G8R8A8_UNORM;
		case ePixelFormat_DXT1:				return VK_FORMAT_BC1_RGBA_UNORM_BLOCK;
		case ePixelFormat_DXT2:
		case ePixelFormat_DXT3:				return VK_FORMAT_BC2_UNORM_BLOCK;
		case ePixelFormat_DXT4:
		case ePixelFormat_DXT5:				return VK_FORMAT_BC3_UNORM_BLOCK;
		case ePixelFormat_Depth16:			return VK_FORMAT_D16_UNORM;
		case ePixelFormat_Depth24:			return VK_FORMAT_X8_D24_UNORM_PACK32;
		case ePixelFormat_Depth32:			return VK_FORMAT_D32_SFLOAT;
		case ePixelFormat_Alpha16:			*apSwizzle = MakeSwizzle(Z,Z,Z,R); return VK_FORMAT_R16_SFLOAT;
		case ePixelFormat_Luminance16:		*apSwizzle = MakeSwizzle(R,R,R,O); return VK_FORMAT_R16_SFLOAT;
		case ePixelFormat_LuminanceAlpha16:	*apSwizzle = MakeSwizzle(R,R,R,G); return VK_FORMAT_R16G16_SFLOAT;
		case ePixelFormat_RGB16:			return VK_FORMAT_R16G16B16A16_SFLOAT;
		case ePixelFormat_RGBA16:			return VK_FORMAT_R16G16B16A16_SFLOAT;
		case ePixelFormat_Alpha32:			*apSwizzle = MakeSwizzle(Z,Z,Z,R); return VK_FORMAT_R32_SFLOAT;
		case ePixelFormat_Luminance32:		*apSwizzle = MakeSwizzle(R,R,R,O); return VK_FORMAT_R32_SFLOAT;
		case ePixelFormat_LuminanceAlpha32:	*apSwizzle = MakeSwizzle(R,R,R,G); return VK_FORMAT_R32G32_SFLOAT;
		case ePixelFormat_RGB32:			return VK_FORMAT_R32G32B32A32_SFLOAT;
		case ePixelFormat_RGBA32:			return VK_FORMAT_R32G32B32A32_SFLOAT;
		default: break;
		}
		return VK_FORMAT_UNDEFINED;
	}

	//-----------------------------------------------------------------------

	// Converts source pixels into the layout of the Vulkan format. Returns the
	// pointer to use (either apData or the data in avTemp).
	static const unsigned char* ConvertPixels(ePixelFormat aFormat, const unsigned char *apData, int alPixels,
											 std::vector<unsigned char>& avTemp, int &alOutSize)
	{
		if(aFormat == ePixelFormat_RGB || aFormat == ePixelFormat_BGR)
		{
			avTemp.resize(alPixels*4);
			for(int i=0; i<alPixels; ++i)
			{
				avTemp[i*4+0] = apData[i*3+0];
				avTemp[i*4+1] = apData[i*3+1];
				avTemp[i*4+2] = apData[i*3+2];
				avTemp[i*4+3] = 255;
			}
			alOutSize = alPixels*4;
			return &avTemp[0];
		}
		return apData;
	}

	static int GetVKBytesPerPixel(ePixelFormat aFormat)
	{
		if(aFormat == ePixelFormat_RGB || aFormat == ePixelFormat_BGR) return 4;
		return GetBytesPerPixel(aFormat);
	}

	//-----------------------------------------------------------------------

	// Halves an 8 bit image with a box filter (replacement for gluScaleImage)
	static void HalveImage(const unsigned char *apSrc, int alW, int alH, int alBpp, std::vector<unsigned char>& avDest)
	{
		int lNewW = cMath::Max(alW/2, 1);
		int lNewH = cMath::Max(alH/2, 1);
		avDest.resize(lNewW*lNewH*alBpp);
		for(int y=0; y<lNewH; ++y)
		{
			int y0 = cMath::Min(y*2, alH-1), y1 = cMath::Min(y*2+1, alH-1);
			for(int x=0; x<lNewW; ++x)
			{
				int x0 = cMath::Min(x*2, alW-1), x1 = cMath::Min(x*2+1, alW-1);
				for(int c=0; c<alBpp; ++c)
				{
					int lSum =	apSrc[(y0*alW + x0)*alBpp + c] + apSrc[(y0*alW + x1)*alBpp + c] +
								apSrc[(y1*alW + x0)*alBpp + c] + apSrc[(y1*alW + x1)*alBpp + c];
					avDest[(y*lNewW + x)*alBpp + c] = (unsigned char)((lSum+2)/4);
				}
			}
		}
	}

	//-----------------------------------------------------------------------

	//////////////////////////////////////////////////////////////////////////
	// CONSTRUCTORS
	//////////////////////////////////////////////////////////////////////////

	//-----------------------------------------------------------------------

	cVKTexture::cVKTexture(const tString &asName, eTextureType aType, eTextureUsage aUsage, cLowLevelGraphicsVK* apLowLevelGraphics)
		: iTexture(asName,_W(""),aType, aUsage, apLowLevelGraphics)
	{
		mpGfxVK = apLowLevelGraphics;
		mbContainsData = false;
		mfTimeCount =0;
		mfTimeDir = 1;
		g_vAllVKTextures.push_back(this);
	}

	cVKTexture::~cVKTexture()
	{
		g_vAllVKTextures.erase(std::remove(g_vAllVKTextures.begin(), g_vAllVKTextures.end(), this), g_vAllVKTextures.end());
		mpGfxVK->OnTextureDestroyed(this);
		for(size_t i=0; i<mvImages.size(); ++i) mpGfxVK->DestroyImage(mvImages[i]);
	}

	//-----------------------------------------------------------------------

	//////////////////////////////////////////////////////////////////////////
	// PUBLIC METHODS
	//////////////////////////////////////////////////////////////////////////

	//-----------------------------------------------------------------------

	bool cVKTexture::CreateFromBitmap(cBitmap* apBmp)
	{
		EnsureImageCount(1);
		return CreateFromBitmapToIndex(apBmp,0);
	}

	bool cVKTexture::CreateAnimFromBitmapVec(std::vector<cBitmap*> *avBitmaps)
	{
		EnsureImageCount((int)avBitmaps->size());
		for(size_t i=0; i< avBitmaps->size(); ++i)
		{
			if(CreateFromBitmapToIndex( (*avBitmaps)[i], (int)i)==false) return false;
		}
		return true;
	}

	bool cVKTexture::CreateCubeFromBitmapVec(std::vector<cBitmap*> *avBitmaps)
	{
		if(mUsage == eTextureUsage_RenderTarget || mType != eTextureType_CubeMap) return false;
		if(avBitmaps->size()<6)
		{
			Error("Only %d bitmaps supplied for creation of cube map, 6 needed.",avBitmaps->size());
			return false;
		}
		EnsureImageCount(1);

		cBitmap *pFirst = (*avBitmaps)[0];
		int lMips = 1;
		if(mbUseMipMaps)
		{
			if(pFirst->GetNumOfMipMaps() > 1) lMips = pFirst->GetNumOfMipMaps();
			else if(PixelFormatIsCompressed(pFirst->GetPixelFormat())) mbUseMipMaps = false;
			else lMips = (int)floor(log2((double)cMath::Max(pFirst->GetWidth(), pFirst->GetHeight()))) + 1;
		}
		if(CreateImageForIndex(0, pFirst->GetSize(), lMips, pFirst->GetPixelFormat())==false) return false;

		for(int face=0; face<6; ++face)
		{
			cBitmap *pBmp = (*avBitmaps)[face];
			int lLevels = pBmp->GetNumOfMipMaps() > 1 ? cMath::Min(pBmp->GetNumOfMipMaps(), lMips) : 1;
			cVector3l vSize = pBmp->GetSize();
			for(int level=0; level<lLevels; ++level)
			{
				cBitmapData *pData = pBmp->GetData(0, level);
				UploadLevel(0, level, face, 0, vSize, pBmp->GetPixelFormat(), pData->mpData, pData->mlSize);
				vSize.x = cMath::Max(vSize.x/2,1); vSize.y = cMath::Max(vSize.y/2,1);
			}
		}

		cVKImage &image = mvImages[0];
		if(lMips > 1 && pFirst->GetNumOfMipMaps() <= 1)	mpGfxVK->GenerateMipmaps(image);
		mpGfxVK->TransitionImage(image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
		mbContainsData = true;
		return true;
	}

	//-----------------------------------------------------------------------

	bool cVKTexture::CreateFromRawData(const cVector3l &avSize,ePixelFormat aPixelFormat, unsigned char *apData)
	{
		EnsureImageCount(1);

		cVector3l vSize = avSize;
		if(vSize.x<1)vSize.x=1;
		if(vSize.y<1)vSize.y=1;
		if(vSize.z<1)vSize.z=1;

		int lMips = 1;
		if(mbUseMipMaps && PixelFormatIsCompressed(aPixelFormat)==false && PixelFormatIsDepth(aPixelFormat)==false)
		{
			lMips = (int)floor(log2((double)cMath::Max(vSize.x, cMath::Max(vSize.y, vSize.z)))) + 1;
		}
		else
		{
			mbUseMipMaps = false;
		}

		if(CreateImageForIndex(0, vSize, lMips, aPixelFormat)==false) return false;

		cVKImage &image = mvImages[0];
		if(apData)
		{
			if(PixelFormatIsFloatingPoint(aPixelFormat))
			{
				Warning("Texture '%s': uploading float data is not supported by the Vulkan renderer\n", msName.c_str());
				mpGfxVK->ClearImage(image);
			}
			else
			{
				int lDataSize = vSize.x * vSize.y * vSize.z * GetBytesPerPixel(aPixelFormat);
				UploadLevel(0, 0, 0, 0, vSize, aPixelFormat, apData, lDataSize);
				if(lMips > 1) mpGfxVK->GenerateMipmaps(image);
			}
		}
		else
		{
			mpGfxVK->ClearImage(image);
		}
		mpGfxVK->TransitionImage(image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);

		mbContainsData = true;
		return true;
	}

	//-----------------------------------------------------------------------

	void cVKTexture::SetRawData(	int alLevel, const cVector3l& avOffset, const cVector3l& avSize,
									ePixelFormat aPixelFormat, void *apData)
	{
		if(mbContainsData==false || apData==NULL) return;
		if(mvImages.empty() || mvImages[0].IsValid()==false) return;

		cVector3l vSize = avSize;
		if(vSize.z<1) vSize.z = 1;
		int lDataSize = vSize.x * vSize.y * vSize.z * GetBytesPerPixel(aPixelFormat);
		UploadLevel(0, alLevel, 0, avOffset, vSize, aPixelFormat, (const unsigned char*)apData, lDataSize);
	}

	//-----------------------------------------------------------------------

	void cVKTexture::Update(float afTimeStep)
	{
		if(mvImages.size() > 1)
		{
			float fMax = (float)(mvImages.size());
			mfTimeCount += afTimeStep * (1.0f/mfFrameTime) * mfTimeDir;

			if(mfTimeDir > 0)
			{
				if(mfTimeCount >= fMax)
				{
					if(mAnimMode == eTextureAnimMode_Loop)
					{
						mfTimeCount =0;
					}
					else
					{
						mfTimeCount = fMax - 1.0f;
						mfTimeDir = -1.0f;
					}
				}
			}
			else
			{
				if(mfTimeCount < 0)
				{
					mfTimeCount =1;
					mfTimeDir = 1.0f;
				}
			}
		}
	}

	//-----------------------------------------------------------------------

	bool cVKTexture::HasAnimation()
	{
		return mvImages.size() > 1;
	}

	void cVKTexture::NextFrame()
	{
		mfTimeCount += mfTimeDir;

		if(mfTimeDir > 0)
		{
			float fMax = (float)(mvImages.size());
			if(mfTimeCount >= fMax)
			{
				if(mAnimMode == eTextureAnimMode_Loop)
				{
					mfTimeCount =0;
				}
				else
				{
					mfTimeCount = fMax - 1.0f;
					mfTimeDir = -1.0f;
				}
			}
		}
		else
		{
			if(mfTimeCount < 0)
			{
				mfTimeCount =1;
				mfTimeDir = 1.0f;
			}
		}
	}

	void cVKTexture::PrevFrame()
	{
		mfTimeCount -= mfTimeDir;

		if(mfTimeDir < 0)
		{
			float fMax = (float)(mvImages.size());
			if(mfTimeCount >= fMax)
			{
				if(mAnimMode == eTextureAnimMode_Loop)
				{
					mfTimeCount =0;
				}
				else
				{
					mfTimeCount = fMax - 1.0f;
					mfTimeDir = -1.0f;
				}
			}
		}
		else
		{
			if(mfTimeCount < 0)
			{
				mfTimeCount =1;
				mfTimeDir = 1.0f;
			}
		}
	}

	float cVKTexture::GetT()
	{
		return cMath::Modulus(mfTimeCount,1.0f);
	}

	float cVKTexture::GetTimeCount()
	{
		return mfTimeCount;
	}

	void cVKTexture::SetTimeCount(float afX)
	{
		mfTimeCount = afX;
	}

	int cVKTexture::GetCurrentLowlevelHandle()
	{
		if(mbContainsData==false || mvImages.empty()) return 0;
		return mvImages.size() > 1 ? (int)mfTimeCount + 1 : 1;
	}

	//-----------------------------------------------------------------------

	void cVKTexture::SetFilter(eTextureFilter aFilter)
	{
		mFilter = aFilter;
	}

	void cVKTexture::SetAnisotropyDegree(float afX)
	{
		if(!mpLowLevelGraphics->GetCaps(eGraphicCaps_AnisotropicFiltering)) return;
		if(afX < 1.0f) return;
		if(afX > (float) mpLowLevelGraphics->GetCaps(eGraphicCaps_MaxAnisotropicFiltering)) return;
		mfAnisotropyDegree = afX;
	}

	void cVKTexture::SetWrapS(eTextureWrap aMode){ if(mType != eTextureType_Rect) mWrapS = aMode; }
	void cVKTexture::SetWrapT(eTextureWrap aMode){ if(mType != eTextureType_Rect) mWrapT = aMode; }
	void cVKTexture::SetWrapR(eTextureWrap aMode){ if(mType != eTextureType_Rect) mWrapR = aMode; }

	void cVKTexture::SetWrapSTR(eTextureWrap aMode)
	{
		if(mType == eTextureType_Rect) return;
		mWrapS = aMode;
		mWrapT = aMode;
		mWrapR = aMode;
	}

	void cVKTexture::SetCompareMode(eTextureCompareMode aMode){ mCompareMode = aMode; }
	void cVKTexture::SetCompareFunc(eTextureCompareFunc aFunc){ mCompareFunc = aFunc; }

	//-----------------------------------------------------------------------

	void cVKTexture::AutoGenerateMipmaps()
	{
		if(mbUseMipMaps==false) return;
		for(size_t i=0; i<mvImages.size(); ++i)
		{
			if(mvImages[i].IsValid()) mpGfxVK->GenerateMipmaps(mvImages[i]);
		}
	}

	//-----------------------------------------------------------------------

	cVKImage* cVKTexture::GetCurrentImage()
	{
		if(mvImages.empty()) return NULL;
		if(mvImages.size() == 1) return &mvImages[0];
		int lFrame = cMath::Clamp((int)mfTimeCount, 0, (int)mvImages.size()-1);
		return &mvImages[lFrame];
	}

	VkSampler cVKTexture::GetSampler(bool abAllowCompare)
	{
		cVKSamplerKey key;
		memset(&key, 0, sizeof(key));
		key.mFilter = (uint8_t)mFilter;
		cVKImage *pImage = GetCurrentImage();
		key.mUseMips = (mbUseMipMaps && mType != eTextureType_Rect && pImage && pImage->mlMipLevels > 1) ? 1 : 0;
		if(mType == eTextureType_Rect)
		{
			key.mWrapS = key.mWrapT = key.mWrapR = eTextureWrap_ClampToEdge;
		}
		else
		{
			key.mWrapS = (uint8_t)mWrapS;
			key.mWrapT = (uint8_t)mWrapT;
			key.mWrapR = (uint8_t)mWrapR;
			key.mAniso = (uint8_t)cMath::Clamp((int)mfAnisotropyDegree, 1, 16);
		}
		if(abAllowCompare && mCompareMode == eTextureCompareMode_RToTexture)
		{
			key.mCompare = mCompareFunc == eTextureCompareFunc_GreaterOrEqual ? 2 : 1;
		}
		return mpGfxVK->GetSampler(key);
	}

	//-----------------------------------------------------------------------

	//////////////////////////////////////////////////////////////////////////
	// PRIVATE METHODS
	//////////////////////////////////////////////////////////////////////////

	//-----------------------------------------------------------------------

	void cVKTexture::EnsureImageCount(int alNum)
	{
		if((int)mvImages.size() < alNum) mvImages.resize(alNum);
	}

	//-----------------------------------------------------------------------

	bool cVKTexture::CreateImageForIndex(int alIdx, const cVector3l& avSize, int alMipLevels, ePixelFormat aFormat)
	{
		cVKImage &image = mvImages[alIdx];
		if(image.IsValid()) mpGfxVK->DestroyImage(image);

		VkComponentMapping swizzle;
		VkFormat format = GetVKFormatFromPixelFormat(aFormat, &swizzle);
		if(aFormat == ePixelFormat_Depth24) format = mpGfxVK->GetDepthOnlyFormat(24);
		if(format == VK_FORMAT_UNDEFINED)
		{
			Error("Texture '%s': unsupported pixel format %d\n", msName.c_str(), (int)aFormat);
			return false;
		}

		bool bDepth = PixelFormatIsDepth(aFormat);
		VkImageUsageFlags usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
		if(bDepth)
		{
			usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
		}
		else if(PixelFormatIsCompressed(aFormat)==false &&
				mpGfxVK->FormatSupports(format, VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT))
		{
			usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
		}

		VkImageType imageType = VK_IMAGE_TYPE_2D;
		VkImageViewType viewType = VK_IMAGE_VIEW_TYPE_2D;
		VkImageCreateFlags flags = 0;
		uint32_t lLayers = 1;
		VkExtent3D extent = { (uint32_t)avSize.x, (uint32_t)avSize.y, 1 };

		switch(mType)
		{
		case eTextureType_1D:
			imageType = VK_IMAGE_TYPE_1D;
			viewType = VK_IMAGE_VIEW_TYPE_1D;
			extent.height = 1;
			break;
		case eTextureType_CubeMap:
			viewType = VK_IMAGE_VIEW_TYPE_CUBE;
			flags = VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
			lLayers = 6;
			break;
		case eTextureType_3D:
			imageType = VK_IMAGE_TYPE_3D;
			viewType = VK_IMAGE_VIEW_TYPE_3D;
			extent.depth = (uint32_t)cMath::Max(avSize.z, 1);
			if(usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) flags = VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT;
			break;
		default:
			break;
		}

		if(mpGfxVK->CreateImage(image, imageType, viewType, format, extent, (uint32_t)alMipLevels, lLayers, usage, flags, swizzle)==false)
		{
			Error("Could not create Vulkan texture '%s'\n", msName.c_str());
			return false;
		}

		mvSize = cVector3l(avSize.x, avSize.y, mType == eTextureType_3D ? cMath::Max(avSize.z,1) : 1);
		mPixelFormat = aFormat;
		mbIsCompressed = PixelFormatIsCompressed(aFormat);

		//Approximate memory use (base level plus mip chain)
		int lBase = mvSize.x * mvSize.y * mvSize.z * GetVKBytesPerPixel(aFormat) * (int)lLayers;
		if(mbIsCompressed) lBase = mvSize.x * mvSize.y * (aFormat == ePixelFormat_DXT1 ? 1 : 2) / 2 * (int)lLayers;
		mlMemorySize = alMipLevels > 1 ? (lBase * 4) / 3 : lBase;
		return true;
	}

	//-----------------------------------------------------------------------

	bool cVKTexture::UploadLevel(	int alIdx, int alLevel, int alLayer, const cVector3l& avOffset, const cVector3l& avSize,
									ePixelFormat aSrcFormat, const unsigned char *apData, int alDataSize)
	{
		cVKImage &image = mvImages[alIdx];
		if(image.IsValid()==false || apData==NULL) return false;
		if((uint32_t)alLevel >= image.mlMipLevels) return false;

		//Convert to the image format (only RGB -> RGBA padding is needed for supported sources)
		std::vector<unsigned char> vTemp;
		int lSize = alDataSize;
		const unsigned char *pData = apData;
		bool bCompressed = PixelFormatIsCompressed(aSrcFormat);
		if(bCompressed==false)
		{
			int lPixels = avSize.x * cMath::Max(avSize.y,1) * cMath::Max(avSize.z,1);
			lSize = lPixels * GetBytesPerPixel(aSrcFormat);
			pData = ConvertPixels(aSrcFormat, apData, lPixels, vTemp, lSize);

			//Source format with different channel order than the image (e.g. RGB data into a BGRA texture)
			bool bSrcBGR = aSrcFormat == ePixelFormat_BGR || aSrcFormat == ePixelFormat_BGRA;
			bool bDstBGR = image.mFormat == VK_FORMAT_B8G8R8A8_UNORM;
			bool bFourChannel = GetVKBytesPerPixel(aSrcFormat) == 4 && (image.mFormat == VK_FORMAT_B8G8R8A8_UNORM || image.mFormat == VK_FORMAT_R8G8B8A8_UNORM);
			if(bFourChannel && bSrcBGR != bDstBGR)
			{
				if(vTemp.empty() || pData != &vTemp[0])
				{
					vTemp.assign(pData, pData + lSize);
					pData = &vTemp[0];
				}
				for(int i=0; i<lPixels; ++i) std::swap(vTemp[i*4+0], vTemp[i*4+2]);
			}
		}
		if(lSize <= 0) return false;

		//BeginTransfer may SubmitAndWait + reset transient chunks when staging
		//pressure is high, so it must run before AllocTransient or the staging
		//buffer could be freed before the copy below is recorded.
		VkCommandBuffer cmd = mpGfxVK->BeginTransfer();
		cVKTransientAlloc staging = mpGfxVK->AllocTransient((VkDeviceSize)lSize, 16);
		if(staging.mpData == NULL) return false;
		memcpy(staging.mpData, pData, lSize);

		mpGfxVK->TransitionImage(image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);

		VkBufferImageCopy region = {};
		region.bufferOffset = staging.mOffset;
		region.imageSubresource.aspectMask = image.mAspect & VK_IMAGE_ASPECT_DEPTH_BIT ? VK_IMAGE_ASPECT_DEPTH_BIT : image.mAspect;
		region.imageSubresource.mipLevel = (uint32_t)alLevel;
		region.imageSubresource.baseArrayLayer = (uint32_t)alLayer;
		region.imageSubresource.layerCount = 1;
		region.imageOffset.x = avOffset.x;
		region.imageOffset.y = avOffset.y;
		region.imageOffset.z = mType == eTextureType_3D ? avOffset.z : 0;
		region.imageExtent.width = (uint32_t)cMath::Max(avSize.x,1);
		region.imageExtent.height = (uint32_t)cMath::Max(avSize.y,1);
		region.imageExtent.depth = mType == eTextureType_3D ? (uint32_t)cMath::Max(avSize.z,1) : 1;
		vkCmdCopyBufferToImage(cmd, staging.mBuffer, image.mImage, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
		return true;
	}

	//-----------------------------------------------------------------------

	bool cVKTexture::CreateFromBitmapToIndex(cBitmap* apBmp, int alIdx)
	{
		ePixelFormat format = apBmp->GetPixelFormat();
		bool bCompressed = PixelFormatIsCompressed(format);
		int lNumMips = apBmp->GetNumOfMipMaps();
		cVector3l vSize = apBmp->GetSize();
		if(vSize.z < 1) vSize.z = 1;

		if((!cMath::IsPow2(vSize.x) || !cMath::IsPow2(vSize.y)) && mType != eTextureType_Rect)
		{
			Warning("Texture '%s' does not have a pow2 size!\n",msName.c_str());
		}

		int lFaces = mType == eTextureType_CubeMap ? 6 : 1;
		if(mType == eTextureType_CubeMap && apBmp->GetNumOfImages() < 6)
		{
			Error("Bitmap has to few images (%d) to create cubmap texture '%s'\n", apBmp->GetNumOfImages(),msName.c_str());
			return false;
		}

		//////////////////////////////
		// Downscaling
		int lStartMip = 0;
		std::vector<std::vector<unsigned char> > vResized(lFaces);
		if(mlSizeDownScaleLevel > 0 && (bCompressed==false || lNumMips>1) && PixelFormatIsDepth(format)==false)
		{
			if(lNumMips > 1)
			{
				lStartMip = cMath::Min(lNumMips-1, (int)mlSizeDownScaleLevel);
				for(int i=0; i<lStartMip; ++i)
				{
					vSize.x = cMath::Max(vSize.x/2,1); vSize.y = cMath::Max(vSize.y/2,1); vSize.z = cMath::Max(vSize.z/2,1);
				}
			}
			else if((mType == eTextureType_2D || mType == eTextureType_CubeMap) &&
					vSize.x > mvMinDownScaleSize.x && vSize.y > mvMinDownScaleSize.y &&
					PixelFormatIsFloatingPoint(format)==false)
			{
				int lBpp = GetBytesPerPixel(format);
				for(int face=0; face<lFaces; ++face)
				{
					cVector3l vCur = apBmp->GetSize();
					std::vector<unsigned char> vSrc(apBmp->GetData(face,0)->mpData, apBmp->GetData(face,0)->mpData + vCur.x*vCur.y*lBpp);
					for(int i=0; i<(int)mlSizeDownScaleLevel; ++i)
					{
						if(vCur.x/2 <= mvMinDownScaleSize.x || vCur.y/2 <= mvMinDownScaleSize.y) break;
						HalveImage(&vSrc[0], vCur.x, vCur.y, lBpp, vResized[face]);
						vSrc.swap(vResized[face]);
						vCur.x /= 2; vCur.y /= 2;
					}
					vResized[face].swap(vSrc);
					vSize.x = vCur.x; vSize.y = vCur.y;
				}
			}
		}

		//////////////////////////////
		// Mip levels
		int lMips = 1;
		bool bGenerate = false;
		if(mbUseMipMaps)
		{
			if(lNumMips > 1)
			{
				lMips = lNumMips - lStartMip;
			}
			else if(bCompressed)
			{
				mbUseMipMaps = false;
			}
			else
			{
				lMips = (int)floor(log2((double)cMath::Max(vSize.x, cMath::Max(vSize.y, vSize.z)))) + 1;
				bGenerate = true;
			}
		}

		if(CreateImageForIndex(alIdx, vSize, lMips, format)==false) return false;

		//////////////////////////////
		// Upload
		for(int face=0; face<lFaces; ++face)
		{
			int lUploadLevels = bGenerate ? 1 : lMips;
			cVector3l vLevelSize = vSize;
			for(int level=0; level<lUploadLevels; ++level)
			{
				const unsigned char *pData = NULL;
				int lDataSize = 0;
				if(level == 0 && vResized[face].empty()==false)
				{
					pData = &vResized[face][0];
					lDataSize = (int)vResized[face].size();
				}
				else
				{
					cBitmapData *pBmpData = apBmp->GetData(face, level + lStartMip);
					pData = pBmpData->mpData;
					lDataSize = pBmpData->mlSize;
				}
				UploadLevel(alIdx, level, face, 0, vLevelSize, format, pData, lDataSize);

				vLevelSize.x = cMath::Max(vLevelSize.x/2,1);
				vLevelSize.y = cMath::Max(vLevelSize.y/2,1);
				vLevelSize.z = cMath::Max(vLevelSize.z/2,1);
			}
		}

		cVKImage &image = mvImages[alIdx];
		if(bGenerate) mpGfxVK->GenerateMipmaps(image);
		mpGfxVK->TransitionImage(image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);

		mbContainsData = true;
		return true;
	}

	//-----------------------------------------------------------------------
}
