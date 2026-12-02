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

#ifndef HPL_FRAME_BUFFER_VK_H
#define HPL_FRAME_BUFFER_VK_H

#include "graphics/FrameBuffer.h"
#include "impl/LowLevelGraphicsVK.h"

#include <vector>

namespace hpl {

	//All live depth-stencil images (for debug dumping via HPL_VK_DUMP_TEX)
	extern std::vector<cVKImage*> g_vAllVKDepthImages;

	//-----------------------------------------------

	class cDepthStencilBufferVK : public iDepthStencilBuffer
	{
	public:
		cDepthStencilBufferVK(const cVector2l& avSize, int alDepthBits, int alStencilBits, cLowLevelGraphicsVK *apGfx);
		~cDepthStencilBufferVK();

		cVKImage* GetImage(){ return &mImage; }

	private:
		cLowLevelGraphicsVK *mpGfxVK;
		cVKImage mImage;
	};

	//-----------------------------------------------

	class cFrameBufferVK : public iFrameBuffer
	{
	public:
		cFrameBufferVK(const tString& asName, cLowLevelGraphicsVK* apLowLevelGraphics);
		~cFrameBufferVK();

		void SetTexture2D(int alColorIdx, iTexture *apTexture, int alMipmapLevel=0);
		void SetTexture3D(int alColorIdx, iTexture *apTexture, int alZ, int alMipmapLevel=0);
		void SetTextureCubeMap(int alColorIdx, iTexture *apTexture, int alFace, int alMipmapLevel=0);
		void SetDepthTexture2D(iTexture *apTexture, int alMipmapLevel=0);
		void SetDepthTextureCubeMap(iTexture *apTexture, int alFace, int alMipmapLevel=0);
		void SetDepthStencilBuffer(iDepthStencilBuffer* apBuffer);

		bool CompileAndValidate();
		void PostBindUpdate();

		/// VK Specific
		cVKImage* GetColorImage(int alIdx, uint32_t &alMip, uint32_t &alLayer);
		cVKImage* GetDepthImage(uint32_t &alMip, uint32_t &alLayer);
		bool HasStencil();
		bool UsesAttachment(iTexture *apTexture);

		// Draw buffer setup (frame buffer object state, like glDrawBuffers)
		void SetDrawTargets(const int *apTargets, int alNum);
		int GetDrawTargets(const int **apTargets){ *apTargets = mvDrawTargets; return mlNumDrawTargets; }

	private:
		void SetColor(int alIdx, iTexture *apTexture, int alMip, int alLayer);
		void SetFirstSize(const cVector2l &avSize);

		cLowLevelGraphicsVK *mpGfxVK;
		int mvColorMip[kMaxDrawColorBuffers];
		int mvColorLayer[kMaxDrawColorBuffers];
		int mlDepthMip;
		int mlDepthLayer;
		int mvDrawTargets[kMaxDrawColorBuffers];
		int mlNumDrawTargets;
	};

	//-----------------------------------------------

};
#endif // HPL_FRAME_BUFFER_VK_H
