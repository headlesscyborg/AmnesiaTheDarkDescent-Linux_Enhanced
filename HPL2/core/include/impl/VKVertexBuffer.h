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

#ifndef HPL_VERTEXBUFFER_VK_H
#define HPL_VERTEXBUFFER_VK_H

#include "graphics/VertexBuffer.h"
#include "impl/LowLevelGraphicsVK.h"

namespace hpl {

	//---------------------------------------------------------

	class cVtxBufferVKElementArray
	{
	public:
		cVtxBufferVKElementArray(eVertexBufferElementFormat aFormat);
		~cVtxBufferVKElementArray();

		void Reserve(size_t alSize);
		void Resize(size_t alSize);
		void PushBack(const void *apData);
		size_t Size();
		size_t ByteSize();

		void* GetArrayPtr();

		eVertexBufferElement mType;
		tVertexElementFlag mFlag;
		eVertexBufferElementFormat mFormat;
		int mlElementNum;
		int mlProgramVarIndex;
		VkDeviceSize mlGpuOffset;

		tByteVec* mpByteArray;
		tIntVec* mpIntArray;
		tFloatVec* mpFloatArray;
	};

	//---------------------------------------------------------

	class cVertexBufferVK : public iVertexBuffer
	{
	public:
		cVertexBufferVK(cLowLevelGraphicsVK* apLowLevelGraphics,
						eVertexBufferType aType,
						eVertexBufferDrawType aDrawType,eVertexBufferUsageType aUsageType,
						int alReserveVtxSize,int alReserveIdxSize);
		~cVertexBufferVK();

		void CreateElementArray(	eVertexBufferElement aType, eVertexBufferElementFormat aFormat,
									int alElementNum, int alProgramVarIndex=0);

		void AddVertexVec3f(eVertexBufferElement aElement,const cVector3f& avVtx);
		void AddVertexVec4f(eVertexBufferElement aElement,const cVector3f& avVtx, float afW);
		void AddVertexColor(eVertexBufferElement aElement,const cColor& aColor);
		void AddIndex(unsigned int alIndex);

		bool Compile(tVertexCompileFlag aFlags);
		void UpdateData(tVertexElementFlag aTypes, bool abIndices);

		void CreateShadowDouble(bool abUpdateData);

		void Transform(const cMatrixf &mtxTransform);

		void Draw(eVertexBufferDrawType aDrawType = eVertexBufferDrawType_LastEnum);
		void DrawIndices(	unsigned int *apIndices, int alCount,
							eVertexBufferDrawType aDrawType = eVertexBufferDrawType_LastEnum);

		void Bind();
		void UnBind();

		iVertexBuffer* CreateCopy(	eVertexBufferType aType, eVertexBufferUsageType aUsageType,
									tVertexElementFlag alVtxToCopy);

		cBoundingVolume CreateBoundingVolume();

		int GetVertexNum();
		int GetIndexNum();

		int GetElementNum(eVertexBufferElement aElement);
		eVertexBufferElementFormat GetElementFormat(eVertexBufferElement aElement);
		int GetElementProgramVarIndex(eVertexBufferElement aElement);

		float* GetFloatArray(eVertexBufferElement aElement);
		int* GetIntArray(eVertexBufferElement aElement);
		unsigned char* GetByteArray(eVertexBufferElement aElement);

		unsigned int* GetIndices();

		void ResizeArray(eVertexBufferElement aElement, int alSize);
		void ResizeIndices(int alSize);

		// Ray tracing: reports the GPU buffer and layout of the position/index
		// data for building a bottom level acceleration structure. Returns
		// false when the buffer is not usable as BLAS geometry.
		bool GetRTGeometry(VkBuffer &aBuffer, VkDeviceSize &alPosOffset, uint32_t &alPosStride,
							uint32_t &alVtxNum, VkDeviceSize &alIndexOffset, uint32_t &alIndexCount);
		uint64_t GetUploadSerial(){ return mlUploadSerial; }

	private:
		class cGpuVersion
		{
		public:
			VkBuffer mBuffer = VK_NULL_HANDLE;
			VkDeviceMemory mMemory = VK_NULL_HANDLE;
			void *mpMapped = NULL;
			VkDeviceSize mlSize = 0;
			uint64_t mlLastUsedSerial = 0;
		};

		inline cVtxBufferVKElementArray* GetElementArray(eVertexBufferElement aElement)
		{
			int lIdx = mvElementArrayIndex[aElement];
			if(lIdx <0) return NULL;
			return mvElementArrays[ lIdx ];
		}

		void Upload();
		void BuildVertexInput(cVKVertexInput &aInput, VkBuffer aBuffer);
		void DrawRange(eVertexBufferDrawType aDrawType, const unsigned int *apIndices, int alCount, bool abUseGpuIndices);
		void ReleaseVersions();

		cLowLevelGraphicsVK *mpGfxVK;

		char mvElementArrayIndex[eVertexBufferElement_LastEnum];
		std::vector<cVtxBufferVKElementArray*> mvElementArrays;
		tUIntVec mvIndexArray;
		bool mbHasShadowDouble;

		std::vector<cGpuVersion> mvVersions;
		int mlCurrentVersion;
		VkDeviceSize mlIndexOffset;
		uint32_t mlGpuIndexCount;	// number of indices in GPU index data (quads converted)
		uint64_t mlUploadSerial;
		bool mbCompiled;
	};

};
#endif // HPL_VERTEXBUFFER_VK_H
