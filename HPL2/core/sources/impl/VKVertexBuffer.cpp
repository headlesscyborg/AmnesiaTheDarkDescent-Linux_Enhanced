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

#include "impl/VKVertexBuffer.h"

#include "system/LowLevelSystem.h"
#include "math/Math.h"

#include <cstring>
#include <algorithm>

namespace hpl {

	//////////////////////////////////////////////////////////////////////////
	// ELEMENT
	//////////////////////////////////////////////////////////////////////////

	//-----------------------------------------------------------------------

	cVtxBufferVKElementArray::cVtxBufferVKElementArray(eVertexBufferElementFormat aFormat)
	{
		mpByteArray = NULL;
		mpIntArray = NULL;
		mpFloatArray = NULL;
		mFormat = aFormat;
		mlGpuOffset = 0;

		switch(aFormat)
		{
		case eVertexBufferElementFormat_Float:	mpFloatArray = hplNew(tFloatVec, ()); break;
		case eVertexBufferElementFormat_Int:	mpIntArray = hplNew(tIntVec, ());	break;
		case eVertexBufferElementFormat_Byte:	mpByteArray = hplNew(tByteVec, ());	break;
		default: break;
		}
	}

	cVtxBufferVKElementArray::~cVtxBufferVKElementArray()
	{
		if(mpByteArray)	hplDelete(mpByteArray);
		if(mpIntArray)	hplDelete(mpIntArray);
		if(mpFloatArray)hplDelete(mpFloatArray);
	}

	void cVtxBufferVKElementArray::Reserve(size_t alSize)
	{
		switch(mFormat)
		{
		case eVertexBufferElementFormat_Float:	mpFloatArray->reserve(alSize); break;
		case eVertexBufferElementFormat_Int:	mpIntArray->reserve(alSize); break;
		case eVertexBufferElementFormat_Byte:	mpByteArray->reserve(alSize); break;
		default: break;
		}
	}

	void cVtxBufferVKElementArray::Resize(size_t alSize)
	{
		switch(mFormat)
		{
		case eVertexBufferElementFormat_Float:	mpFloatArray->resize(alSize); break;
		case eVertexBufferElementFormat_Int:	mpIntArray->resize(alSize); break;
		case eVertexBufferElementFormat_Byte:	mpByteArray->resize(alSize); break;
		default: break;
		}
	}

	void cVtxBufferVKElementArray::PushBack(const void *apData)
	{
		switch(mFormat)
		{
		case eVertexBufferElementFormat_Float:	mpFloatArray->push_back( *((const float*)apData) ); break;
		case eVertexBufferElementFormat_Int:	mpIntArray->push_back( *((const int*)apData) ); break;
		case eVertexBufferElementFormat_Byte:	mpByteArray->push_back( *((const unsigned char*)apData) ); break;
		default: break;
		}
	}

	void* cVtxBufferVKElementArray::GetArrayPtr()
	{
		if(Size()==0) return NULL;
		switch(mFormat)
		{
		case eVertexBufferElementFormat_Float:	return &(*mpFloatArray)[0];
		case eVertexBufferElementFormat_Int:	return &(*mpIntArray)[0];
		case eVertexBufferElementFormat_Byte:	return &(*mpByteArray)[0];
		default: break;
		}
		return NULL;
	}

	size_t cVtxBufferVKElementArray::Size()
	{
		switch(mFormat)
		{
		case eVertexBufferElementFormat_Float:	return mpFloatArray->size();
		case eVertexBufferElementFormat_Int:	return mpIntArray->size();
		case eVertexBufferElementFormat_Byte:	return mpByteArray->size();
		default: break;
		}
		return 0;
	}

	size_t cVtxBufferVKElementArray::ByteSize()
	{
		return Size() * GetVertexFormatByteSize(mFormat);
	}

	//-----------------------------------------------------------------------

	//////////////////////////////////////////////////////////////////////////
	// CONSTRUCTORS
	//////////////////////////////////////////////////////////////////////////

	//-----------------------------------------------------------------------

	cVertexBufferVK::cVertexBufferVK(	cLowLevelGraphicsVK* apLowLevelGraphics,
										eVertexBufferType aType,
										eVertexBufferDrawType aDrawType,eVertexBufferUsageType aUsageType,
										int alReserveVtxSize,int alReserveIdxSize) :
	iVertexBuffer(apLowLevelGraphics, aType, aDrawType,aUsageType, alReserveVtxSize, alReserveIdxSize)
	{
		mpGfxVK = apLowLevelGraphics;
		if(alReserveIdxSize>0) mvIndexArray.reserve(alReserveIdxSize);
		mbHasShadowDouble = false;
		mbTangents = false;
		for(int i=0; i< eVertexBufferElement_LastEnum; ++i) mvElementArrayIndex[i] =-1;

		mlCurrentVersion = -1;
		mlIndexOffset = 0;
		mlGpuIndexCount = 0;
		mlUploadSerial = 0;
		mbCompiled = false;
	}

	cVertexBufferVK::~cVertexBufferVK()
	{
		mpGfxVK->OnVertexBufferDestroyed(this);
		ReleaseVersions();
		STLDeleteAll(mvElementArrays);
	}

	//-----------------------------------------------------------------------

	//////////////////////////////////////////////////////////////////////////
	// PUBLIC METHODS
	//////////////////////////////////////////////////////////////////////////

	//-----------------------------------------------------------------------

	void cVertexBufferVK::CreateElementArray(	eVertexBufferElement aType, eVertexBufferElementFormat aFormat,
												int alElementNum, int alProgramVarIndex)
	{
		tVertexElementFlag elementFlag = GetVertexElementFlagFromEnum(aType);
		if(elementFlag & mVertexFlags)
		{
			Error("Vertex element of type %d already present in buffer %d!\n",aType,this);
			return;
		}
		mVertexFlags |= elementFlag;

		cVtxBufferVKElementArray *pElement = hplNew(cVtxBufferVKElementArray, (aFormat) );
		pElement->mType = aType;
		pElement->mFlag = elementFlag;
		pElement->mFormat = aFormat;
		pElement->mlElementNum = alElementNum;
		pElement->mlProgramVarIndex = alProgramVarIndex;

		if(mlReservedVtxSize > 0) pElement->Reserve(alElementNum * mlReservedVtxSize);

		mvElementArrayIndex[aType] = (char)mvElementArrays.size();
		mvElementArrays.push_back(pElement);
	}

	//-----------------------------------------------------------------------

	void cVertexBufferVK::AddVertexVec3f(eVertexBufferElement aType,const cVector3f& avVtx)
	{
		cVtxBufferVKElementArray *pElement = GetElementArray(aType);

		pElement->PushBack(&avVtx.x);
		pElement->PushBack(&avVtx.y);
		if(pElement->mlElementNum > 2) pElement->PushBack(&avVtx.z);
		if(pElement->mlElementNum > 3)
		{
			float lX = 1;
			pElement->PushBack(&lX);
		}
	}

	void cVertexBufferVK::AddVertexVec4f(eVertexBufferElement aType,const cVector3f& avVtx, float afW)
	{
		cVtxBufferVKElementArray *pElement = GetElementArray(aType);

		pElement->PushBack(&avVtx.x);
		pElement->PushBack(&avVtx.y);
		pElement->PushBack(&avVtx.z);
		pElement->PushBack(&afW);
	}

	void cVertexBufferVK::AddVertexColor(eVertexBufferElement aType,const cColor& aColor)
	{
		cVtxBufferVKElementArray *pElement = GetElementArray(aType);
		if(pElement->mFormat == eVertexBufferElementFormat_Float)
		{
			pElement->PushBack(&aColor.r);
			pElement->PushBack(&aColor.g);
			pElement->PushBack(&aColor.b);
			pElement->PushBack(&aColor.a);
		}
	}

	void cVertexBufferVK::AddIndex(unsigned int alIndex)
	{
		mvIndexArray.push_back(alIndex);
	}

	//-----------------------------------------------------------------------

	cBoundingVolume cVertexBufferVK::CreateBoundingVolume()
	{
		cBoundingVolume bv;

		if( (mVertexFlags & eVertexElementFlag_Position) == 0)
		{
			Warning("Could not create bounding volume from buffer %d  because no position element was present!\n",this);
			return bv;
		}

		cVtxBufferVKElementArray *pElement = GetElementArray(eVertexBufferElement_Position);
		if(pElement->mFormat != eVertexBufferElementFormat_Float)
		{
			Warning("Could not breate bounding volume since postion was not for format float in buffer %d!\n",this);
			return bv;
		}

		bv.AddArrayPoints((float*)pElement->GetArrayPtr(), GetVertexNum());
		bv.CreateFromPoints(pElement->mlElementNum);

		return bv;
	}

	//-----------------------------------------------------------------------

	bool cVertexBufferVK::Compile(tVertexCompileFlag aFlags)
	{
		if(aFlags & eVertexCompileFlag_CreateTangents)
		{
			mbTangents = true;
			CreateElementArray(eVertexBufferElement_Texture1Tangent, eVertexBufferElementFormat_Float, 4);

			cVtxBufferVKElementArray *pPosElement = GetElementArray(eVertexBufferElement_Position);
			cVtxBufferVKElementArray *pNormalElement = GetElementArray(eVertexBufferElement_Normal);
			cVtxBufferVKElementArray *pTextureElement = GetElementArray(eVertexBufferElement_Texture0);
			cVtxBufferVKElementArray *pTangentElement = GetElementArray(eVertexBufferElement_Texture1Tangent);

			pTangentElement->Resize(GetVertexNum()*4);

			cMath::CreateTriTangentVectors((float*)pTangentElement->GetArrayPtr(),
											&mvIndexArray[0], GetIndexNum(),
											(float*)pPosElement->GetArrayPtr(),
											pPosElement->mlElementNum,
											(float*)pTextureElement->GetArrayPtr(),
											(float*)pNormalElement->GetArrayPtr(),
											GetVertexNum());
		}

		mbCompiled = true;
		Upload();
		return true;
	}

	//-----------------------------------------------------------------------

	void cVertexBufferVK::UpdateData(tVertexElementFlag aTypes, bool abIndices)
	{
		if(mbCompiled==false) return;
		Upload();
	}

	//-----------------------------------------------------------------------

	void cVertexBufferVK::CreateShadowDouble(bool abUpdateData)
	{
		cVtxBufferVKElementArray *pPosElement = GetElementArray(eVertexBufferElement_Position);

		int lSize = (int)pPosElement->Size();
		pPosElement->Reserve(lSize*2);

		int lCount = lSize /4;
		float fZero =0;
		for(int i=0; i< lCount; i++)
		{
			//Re-read the pointer, push back could have reallocated the data
			float *pPosArray = (float*)pPosElement->GetArrayPtr();
			float vPos[3] = {pPosArray[i*4+0], pPosArray[i*4+1], pPosArray[i*4+2]};
			pPosElement->PushBack(&vPos[0]);
			pPosElement->PushBack(&vPos[1]);
			pPosElement->PushBack(&vPos[2]);
			pPosElement->PushBack(&fZero);
		}

		mbHasShadowDouble = true;

		if(abUpdateData) UpdateData(eVertexElementFlag_Position, false);
	}

	//-----------------------------------------------------------------------

	void cVertexBufferVK::Transform(const cMatrixf &a_mtxTransform)
	{
		float *pPosArray = (float*)GetElementArray(eVertexBufferElement_Position)->GetArrayPtr();

		float *pNormalArray = NULL;
		cVtxBufferVKElementArray *pNormalElement = GetElementArray(eVertexBufferElement_Normal);
		if(pNormalElement) pNormalArray = (float*)pNormalElement->GetArrayPtr();

		float *pTangentArray = NULL;
		cVtxBufferVKElementArray *pTangentElement = GetElementArray(eVertexBufferElement_Texture1Tangent);
		if(pTangentElement)	pTangentArray = (float*)pTangentElement->GetArrayPtr();

		int lVtxNum = GetVertexNum();

		cMatrixf mtxRot = a_mtxTransform.GetRotation();
		cMatrixf mtxNormalRot = cMath::MatrixInverse(mtxRot).GetTranspose();

		int lVtxStride = GetElementArray(eVertexBufferElement_Position)->mlElementNum;
		int lShadowDoubleOffset = GetVertexNum()*4;

		for(int i=0; i<lVtxNum; i++)
		{
			if(pPosArray)
			{
				float* pPos = &pPosArray[i*lVtxStride];

				cVector3f vPos = cMath::MatrixMul(a_mtxTransform, cVector3f(pPos[0],pPos[1],pPos[2]));
				pPos[0] = vPos.x; pPos[1] = vPos.y; pPos[2] = vPos.z;

				if(mbHasShadowDouble)
				{
					float* pExtraPos = &pPosArray[i*lVtxStride + lShadowDoubleOffset];
					pExtraPos[0] = vPos.x; pExtraPos[1] = vPos.y; pExtraPos[2] = vPos.z;
				}
			}

			if(pNormalArray)
			{
				float* pNorm = &pNormalArray[i*3];
				cVector3f vNorm = cMath::MatrixMul3x3(mtxNormalRot, cVector3f(pNorm[0],pNorm[1],pNorm[2]));
				vNorm.Normalize();
				pNorm[0] = vNorm.x; pNorm[1] = vNorm.y; pNorm[2] = vNorm.z;
			}

			if(pTangentArray)
			{
				float* pTan = &pTangentArray[i*4];
				cVector3f vTan = cMath::MatrixMul3x3(mtxRot, cVector3f(pTan[0],pTan[1],pTan[2]));
				vTan.Normalize();
				pTan[0] = vTan.x; pTan[1] = vTan.y; pTan[2] = vTan.z;
			}
		}

		tVertexElementFlag vtxFlag = eVertexElementFlag_Position;
		if(pNormalArray) vtxFlag |= eVertexElementFlag_Normal;
		if(pTangentArray) vtxFlag |= eVertexElementFlag_Texture1;
		UpdateData(vtxFlag ,false);
	}

	//-----------------------------------------------------------------------

	static VkPrimitiveTopology GetTopology(eVertexBufferDrawType aDrawType)
	{
		switch(aDrawType)
		{
		case eVertexBufferDrawType_TriStrip:	return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
		case eVertexBufferDrawType_TriFan:		return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN;
		case eVertexBufferDrawType_QuadStrip:	return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
		case eVertexBufferDrawType_Line:		return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
		case eVertexBufferDrawType_LineStrip:	return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
		case eVertexBufferDrawType_LineLoop:	return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
		default:								return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
		}
	}

	// Number of indices after converting GL only primitives
	static uint32_t GetConvertedIndexCount(eVertexBufferDrawType aDrawType, uint32_t alCount)
	{
		if(aDrawType == eVertexBufferDrawType_Quad) return (alCount/4)*6;
		if(aDrawType == eVertexBufferDrawType_LineLoop && alCount > 0) return alCount+1;
		return alCount;
	}

	static void ConvertIndices(eVertexBufferDrawType aDrawType, const unsigned int *apSrc, uint32_t alCount, uint32_t *apDest)
	{
		if(aDrawType == eVertexBufferDrawType_Quad)
		{
			static const int vQuadToTri[6] = {0,1,2, 0,2,3};
			for(uint32_t q=0; q<alCount/4; ++q)
				for(int i=0; i<6; ++i) apDest[q*6+i] = apSrc[q*4 + vQuadToTri[i]];
		}
		else
		{
			memcpy(apDest, apSrc, alCount*sizeof(uint32_t));
			if(aDrawType == eVertexBufferDrawType_LineLoop && alCount > 0) apDest[alCount] = apSrc[0];
		}
	}

	//-----------------------------------------------------------------------

	void cVertexBufferVK::Draw(eVertexBufferDrawType aDrawType)
	{
		if(mbCompiled==false || mlCurrentVersion < 0) return;

		eVertexBufferDrawType drawType = aDrawType == eVertexBufferDrawType_LastEnum ? mDrawType : aDrawType;

		int lSize = mlElementNum;
		if(mlElementNum<0) lSize = GetIndexNum();
		if(lSize <= 0) return;

		//Use the index data on the GPU when it matches the requested draw
		if(drawType == mDrawType && drawType != eVertexBufferDrawType_LineLoop)
		{
			cGpuVersion &version = mvVersions[mlCurrentVersion];
			version.mlLastUsedSerial = mpGfxVK->GetFrameSerial();

			cVKVertexInput input;
			BuildVertexInput(input, version.mBuffer);
			uint32_t lCount = std::min(GetConvertedIndexCount(drawType, (uint32_t)lSize), mlGpuIndexCount);
			mpGfxVK->DrawVertexBuffer(this, GetTopology(drawType), input, version.mBuffer, mlIndexOffset, lCount);
			return;
		}

		DrawRange(drawType, &mvIndexArray[0], lSize, false);
	}

	//-----------------------------------------------------------------------

	void cVertexBufferVK::DrawIndices(unsigned int *apIndices, int alCount,eVertexBufferDrawType aDrawType)
	{
		if(mbCompiled==false || mlCurrentVersion < 0 || alCount <= 0) return;
		eVertexBufferDrawType drawType = aDrawType == eVertexBufferDrawType_LastEnum ? mDrawType : aDrawType;
		DrawRange(drawType, apIndices, alCount, false);
	}

	//-----------------------------------------------------------------------

	void cVertexBufferVK::DrawRange(eVertexBufferDrawType aDrawType, const unsigned int *apIndices, int alCount, bool abUseGpuIndices)
	{
		cGpuVersion &version = mvVersions[mlCurrentVersion];
		version.mlLastUsedSerial = mpGfxVK->GetFrameSerial();

		uint32_t lCount = GetConvertedIndexCount(aDrawType, (uint32_t)alCount);
		if(lCount == 0) return;
		cVKTransientAlloc idxAlloc = mpGfxVK->AllocTransient(lCount*sizeof(uint32_t), 16);
		ConvertIndices(aDrawType, apIndices, (uint32_t)alCount, (uint32_t*)idxAlloc.mpData);

		cVKVertexInput input;
		BuildVertexInput(input, version.mBuffer);
		mpGfxVK->DrawVertexBuffer(this, GetTopology(aDrawType), input, idxAlloc.mBuffer, idxAlloc.mOffset, lCount);
	}

	//-----------------------------------------------------------------------

	void cVertexBufferVK::Bind()
	{
	}

	void cVertexBufferVK::UnBind()
	{
	}

	//-----------------------------------------------------------------------

	iVertexBuffer* cVertexBufferVK::CreateCopy(	eVertexBufferType aType, eVertexBufferUsageType aUsageType,
												tVertexElementFlag alVtxToCopy)
	{
		if(alVtxToCopy == eFlagBit_All) alVtxToCopy = mVertexFlags;

		cVertexBufferVK *pVtxBuff = hplNew( cVertexBufferVK, (mpGfxVK, aType, mDrawType,aUsageType,GetIndexNum(),GetVertexNum()) );

		for(size_t i=0; i<mvElementArrays.size(); ++i)
		{
			cVtxBufferVKElementArray *pSrcElement = mvElementArrays[i];
			if( (pSrcElement->mFlag & alVtxToCopy) == 0) continue;

			pVtxBuff->CreateElementArray(pSrcElement->mType,pSrcElement->mFormat,pSrcElement->mlElementNum,pSrcElement->mlProgramVarIndex);
			cVtxBufferVKElementArray *pDestElement = pVtxBuff->GetElementArray(pSrcElement->mType);

			pDestElement->Resize(pSrcElement->Size());
			if(pSrcElement->Size() > 0)
				memcpy(pDestElement->GetArrayPtr(), pSrcElement->GetArrayPtr(), pSrcElement->ByteSize());
		}

		pVtxBuff->ResizeIndices(GetIndexNum());
		if(GetIndexNum() > 0)
			memcpy(pVtxBuff->GetIndices(), GetIndices(), GetIndexNum() * sizeof(unsigned int) );

		pVtxBuff->mbTangents = mbTangents;
		pVtxBuff->mbHasShadowDouble = mbHasShadowDouble;

		pVtxBuff->Compile(0);

		return pVtxBuff;
	}

	//-----------------------------------------------------------------------

	int cVertexBufferVK::GetVertexNum()
	{
		cVtxBufferVKElementArray *pPosElement = GetElementArray(eVertexBufferElement_Position);
		if(pPosElement==NULL || pPosElement->mlElementNum <= 0) return 0;
		int lSize = (int)pPosElement->Size() / pPosElement->mlElementNum;

		if(mbHasShadowDouble)	return lSize / 2;
		else					return lSize;
	}

	int cVertexBufferVK::GetIndexNum()
	{
		return (int)mvIndexArray.size();
	}

	int cVertexBufferVK::GetElementNum(eVertexBufferElement aElement)
	{
		cVtxBufferVKElementArray *pElement = GetElementArray(aElement);
		if(pElement==NULL) return 0;
		return pElement->mlElementNum;
	}

	eVertexBufferElementFormat cVertexBufferVK::GetElementFormat(eVertexBufferElement aElement)
	{
		cVtxBufferVKElementArray *pElement = GetElementArray(aElement);
		if(pElement==NULL) return eVertexBufferElementFormat_LastEnum;
		return pElement->mFormat;
	}

	int cVertexBufferVK::GetElementProgramVarIndex(eVertexBufferElement aElement)
	{
		cVtxBufferVKElementArray *pElement = GetElementArray(aElement);
		if(pElement==NULL) return 0;
		return pElement->mlProgramVarIndex;
	}

	float* cVertexBufferVK::GetFloatArray(eVertexBufferElement aElement)
	{
		cVtxBufferVKElementArray *pElement = GetElementArray(aElement);
		if(pElement==NULL) return NULL;
		return (float*)pElement->GetArrayPtr();
	}

	int* cVertexBufferVK::GetIntArray(eVertexBufferElement aElement)
	{
		cVtxBufferVKElementArray *pElement = GetElementArray(aElement);
		if(pElement==NULL) return NULL;
		return (int*)pElement->GetArrayPtr();
	}

	unsigned char* cVertexBufferVK::GetByteArray(eVertexBufferElement aElement)
	{
		cVtxBufferVKElementArray *pElement = GetElementArray(aElement);
		if(pElement==NULL) return NULL;
		return (unsigned char*)pElement->GetArrayPtr();
	}

	unsigned int* cVertexBufferVK::GetIndices()
	{
		if(mvIndexArray.empty()) return NULL;
		return &mvIndexArray[0];
	}

	void cVertexBufferVK::ResizeArray(eVertexBufferElement aElement, int alSize)
	{
		cVtxBufferVKElementArray *pElement = GetElementArray(aElement);
		if(pElement==NULL) return;
		pElement->Resize(alSize);
	}

	void cVertexBufferVK::ResizeIndices(int alSize)
	{
		mvIndexArray.resize(alSize);
	}

	//-----------------------------------------------------------------------

	//////////////////////////////////////////////////////////////////////////
	// PRIVATE METHODS
	//////////////////////////////////////////////////////////////////////////

	//-----------------------------------------------------------------------

	void cVertexBufferVK::BuildVertexInput(cVKVertexInput &aInput, VkBuffer aBuffer)
	{
		for(size_t i=0; i<mvElementArrays.size(); ++i)
		{
			cVtxBufferVKElementArray *pElement = mvElementArrays[i];
			eVKAttrib attrib = GetVKAttribFromVertexElement(pElement->mType);
			if(attrib == eVKAttrib_LastEnum) continue;

			eVKAttribFormat format = eVKAttribFormat_None;
			if(pElement->mFormat == eVertexBufferElementFormat_Float)
			{
				int lNum = pElement->mlElementNum < 1 ? 1 : (pElement->mlElementNum > 4 ? 4 : pElement->mlElementNum);
				format = (eVKAttribFormat)(eVKAttribFormat_Float1 + lNum - 1);
			}
			else if(pElement->mFormat == eVertexBufferElementFormat_Byte && pElement->mlElementNum == 4)
			{
				format = eVKAttribFormat_UByte4Norm;
			}
			else if(pElement->mFormat == eVertexBufferElementFormat_Int && pElement->mlElementNum == 4)
			{
				format = eVKAttribFormat_Int4;
			}
			if(format == eVKAttribFormat_None) continue;

			uint32_t lStride = pElement->mlElementNum * GetVertexFormatByteSize(pElement->mFormat);
			aInput.Set(attrib, format, aBuffer, pElement->mlGpuOffset, lStride);
		}
	}

	//-----------------------------------------------------------------------

	void cVertexBufferVK::ReleaseVersions()
	{
		for(size_t i=0; i<mvVersions.size(); ++i)
			mpGfxVK->DestroyBuffer(mvVersions[i].mBuffer, mvVersions[i].mMemory);
		mvVersions.clear();
		mlCurrentVersion = -1;
	}

	//-----------------------------------------------------------------------

	void cVertexBufferVK::Upload()
	{
		//////////////////////////////
		// Layout: all element arrays followed by the (converted) indices
		VkDeviceSize lOffset = 0;
		for(size_t i=0; i<mvElementArrays.size(); ++i)
		{
			mvElementArrays[i]->mlGpuOffset = lOffset;
			lOffset += (mvElementArrays[i]->ByteSize() + 15) & ~(VkDeviceSize)15;
		}
		mlIndexOffset = lOffset;
		mlGpuIndexCount = GetConvertedIndexCount(mDrawType, (uint32_t)mvIndexArray.size());
		if(mDrawType == eVertexBufferDrawType_LineLoop) mlGpuIndexCount = (uint32_t)mvIndexArray.size();
		VkDeviceSize lTotal = lOffset + mlGpuIndexCount*sizeof(uint32_t);
		if(lTotal == 0) lTotal = 16;

		bool bHostVisible = mUsageType != eVertexBufferUsageType_Static;
		uint64_t lCompleted = mpGfxVK->GetCompletedSerial();

		//////////////////////////////
		// Pick a version that is not used by the GPU
		int lVersion = -1;
		if(mlCurrentVersion >= 0)
		{
			cGpuVersion &cur = mvVersions[mlCurrentVersion];
			if(cur.mlLastUsedSerial <= lCompleted && cur.mlSize >= lTotal) lVersion = mlCurrentVersion;
		}
		if(lVersion < 0)
		{
			for(size_t i=0; i<mvVersions.size(); ++i)
			{
				if(mvVersions[i].mlLastUsedSerial <= lCompleted && mvVersions[i].mlSize >= lTotal) { lVersion = (int)i; break; }
			}
		}
		if(lVersion < 0)
		{
			//Remove versions that are too small and not in use
			for(int i=(int)mvVersions.size()-1; i>=0; --i)
			{
				if(mvVersions[i].mlLastUsedSerial <= lCompleted && mvVersions[i].mlSize < lTotal)
				{
					mpGfxVK->DestroyBuffer(mvVersions[i].mBuffer, mvVersions[i].mMemory);
					mvVersions.erase(mvVersions.begin()+i);
				}
			}

			cGpuVersion version;
			version.mlSize = lTotal;
			VkBufferUsageFlags usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
			if(mpGfxVK->GetRayTracingDeviceEnabled())
				usage |= VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;
			VkMemoryPropertyFlags props = bHostVisible ?
				(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) :
				VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
			if(mpGfxVK->CreateBuffer(lTotal, usage, props, version.mBuffer, version.mMemory,
									 bHostVisible ? &version.mpMapped : NULL)==false)
			{
				Error("Could not create Vulkan vertex buffer!\n");
				return;
			}
			mvVersions.push_back(version);
			lVersion = (int)mvVersions.size()-1;
		}
		mlCurrentVersion = lVersion;
		cGpuVersion &version = mvVersions[lVersion];

		//////////////////////////////
		// Write the data (directly or through a staging buffer)
		unsigned char *pDest = NULL;
		cVKTransientAlloc staging;
		VkCommandBuffer cmd = VK_NULL_HANDLE;
		if(bHostVisible)
		{
			pDest = (unsigned char*)version.mpMapped;
		}
		else
		{
			//BeginTransfer may SubmitAndWait + reset transient chunks under heavy
			//staging pressure, so it must run before AllocTransient or the staging
			//buffer could be freed before the copy below is recorded.
			cmd = mpGfxVK->BeginTransfer();
			staging = mpGfxVK->AllocTransient(lTotal, 16);
			pDest = (unsigned char*)staging.mpData;
		}
		if(pDest == NULL) return;

		for(size_t i=0; i<mvElementArrays.size(); ++i)
		{
			cVtxBufferVKElementArray *pElement = mvElementArrays[i];
			if(pElement->Size() > 0) memcpy(pDest + pElement->mlGpuOffset, pElement->GetArrayPtr(), pElement->ByteSize());
		}
		if(mvIndexArray.empty()==false)
		{
			eVertexBufferDrawType convertType = mDrawType == eVertexBufferDrawType_LineLoop ? eVertexBufferDrawType_Tri : mDrawType;
			ConvertIndices(convertType, &mvIndexArray[0], (uint32_t)mvIndexArray.size(), (uint32_t*)(pDest + mlIndexOffset));
		}

		if(bHostVisible==false)
		{
			VkBufferCopy region = {};
			region.srcOffset = staging.mOffset;
			region.dstOffset = 0;
			region.size = lTotal;
			vkCmdCopyBuffer(cmd, staging.mBuffer, version.mBuffer, 1, &region);

			VkMemoryBarrier2 barrier = {};
			barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
			barrier.srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
			barrier.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
			barrier.dstStageMask = VK_PIPELINE_STAGE_2_VERTEX_INPUT_BIT;
			barrier.dstAccessMask = VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_2_INDEX_READ_BIT;
			VkDependencyInfo depInfo = {};
			depInfo.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
			depInfo.memoryBarrierCount = 1;
			depInfo.pMemoryBarriers = &barrier;
			vkCmdPipelineBarrier2(cmd, &depInfo);
		}

		++mlUploadSerial;
	}

	//-----------------------------------------------------------------------

	bool cVertexBufferVK::GetRTGeometry(VkBuffer &aBuffer, VkDeviceSize &alPosOffset, uint32_t &alPosStride,
										uint32_t &alVtxNum, VkDeviceSize &alIndexOffset, uint32_t &alIndexCount)
	{
		if(mlCurrentVersion < 0 || mlCurrentVersion >= (int)mvVersions.size()) return false;

		// Only draw types that keep a triangle list index on the GPU are usable
		if(mDrawType != eVertexBufferDrawType_Tri && mDrawType != eVertexBufferDrawType_Quad) return false;
		if(mlGpuIndexCount == 0 || (mlGpuIndexCount % 3) != 0) return false;

		cVtxBufferVKElementArray *pPosElement = GetElementArray(eVertexBufferElement_Position);
		if(pPosElement == NULL || pPosElement->mFormat != eVertexBufferElementFormat_Float) return false;
		if(pPosElement->mlElementNum < 3) return false;

		aBuffer = mvVersions[mlCurrentVersion].mBuffer;
		alPosOffset = pPosElement->mlGpuOffset;
		alPosStride = (uint32_t)pPosElement->mlElementNum * sizeof(float);
		alVtxNum = (uint32_t)(pPosElement->Size() / pPosElement->mlElementNum);
		alIndexOffset = mlIndexOffset;
		alIndexCount = mlGpuIndexCount;
		return aBuffer != VK_NULL_HANDLE;
	}

	//-----------------------------------------------------------------------
}
