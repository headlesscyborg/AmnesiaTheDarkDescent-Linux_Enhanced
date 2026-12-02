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

#ifndef HPL_VK_TEXTURE_H
#define HPL_VK_TEXTURE_H

#include "graphics/Texture.h"
#include "impl/LowLevelGraphicsVK.h"
#include <vector>

namespace hpl {

	class cBitmapData;

	//-------------------------------------------------

	class cVKTexture : public iTexture
	{
	public:
		cVKTexture(const tString &asName, eTextureType aType, eTextureUsage aUsage, cLowLevelGraphicsVK* apLowLevelGraphics);
		~cVKTexture();

		bool CreateFromBitmap(cBitmap* pBmp);
		bool CreateAnimFromBitmapVec(std::vector<cBitmap*> *avBitmaps);
		bool CreateCubeFromBitmapVec(std::vector<cBitmap*> *avBitmaps);
		bool CreateFromRawData(const cVector3l &avSize,ePixelFormat aPixelFormat, unsigned char *apData);

		void SetRawData(int alLevel, const cVector3l& avOffset, const cVector3l& avSize,
						ePixelFormat aPixelFormat, void *apData);

		void Update(float afTimeStep);

		void SetFilter(eTextureFilter aFilter);
		void SetAnisotropyDegree(float afX);

		void SetWrapS(eTextureWrap aMode);
		void SetWrapT(eTextureWrap aMode);
		void SetWrapR(eTextureWrap aMode);
		void SetWrapSTR(eTextureWrap aMode);

		void SetCompareMode(eTextureCompareMode aMode);
		void SetCompareFunc(eTextureCompareFunc aFunc);

		void AutoGenerateMipmaps();

		bool HasAnimation();
		void NextFrame();
		void PrevFrame();
		float GetT();
		float GetTimeCount();
		void SetTimeCount(float afX);
		int GetCurrentLowlevelHandle();

		/// VK Specific
		cVKImage* GetCurrentImage();
		cVKImage* GetImage(int alIdx){ return alIdx < (int)mvImages.size() ? &mvImages[alIdx] : NULL; }
		VkSampler GetSampler(bool abAllowCompare=true);
		bool ContainsData(){ return mbContainsData; }

	private:
		bool CreateFromBitmapToIndex(cBitmap* apBmp, int alIdx);
		bool CreateImageForIndex(int alIdx, const cVector3l& avSize, int alMipLevels, ePixelFormat aFormat);
		bool UploadLevel(int alIdx, int alLevel, int alLayer, const cVector3l& avOffset, const cVector3l& avSize,
						 ePixelFormat aSrcFormat, const unsigned char *apData, int alDataSize);
		void EnsureImageCount(int alNum);

		cLowLevelGraphicsVK *mpGfxVK;
		std::vector<cVKImage> mvImages;
		bool mbContainsData;

		float mfTimeCount;
		float mfTimeDir;
	};

	//-------------------------------------------------

	extern VkFormat GetVKFormatFromPixelFormat(ePixelFormat aFormat, VkComponentMapping *apSwizzle);

	//All live textures (for debug dumping via HPL_VK_DUMP_TEX)
	extern std::vector<cVKTexture*> g_vAllVKTextures;

};
#endif // HPL_VK_TEXTURE_H
