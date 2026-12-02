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

#ifndef HPL_VK_GPU_PROGRAM_H
#define HPL_VK_GPU_PROGRAM_H

#include "graphics/GPUProgram.h"
#include "graphics/GPUShader.h"
#include "impl/LowLevelGraphicsVK.h"

namespace hpl {

	//-------------------------------------------------

	class cVKShader : public iGpuShader
	{
	public:
		cVKShader(const tString& asName,eGpuShaderType aType, cLowLevelGraphicsVK *apLowLevelGraphics);
		~cVKShader();

		bool Reload();
		void Unload();
		void Destroy();

		bool SamplerNeedsTextureUnitSetup(){ return true;}

		bool CreateFromFile(const tWString& asFile, const tString& asEntry="main", bool abPrintInfoIfFail=true);
		bool CreateFromString(const char *apStringData, const tString& asEntry="main", bool abPrintInfoIfFail=true);

		const std::string& GetSource(){ return msSource; }

	private:
		cLowLevelGraphicsVK *mpGfxVK;
		std::string msSource;
	};

	//-------------------------------------------------

	enum eVKUniformType
	{
		eVKUniformType_Float,
		eVKUniformType_Vec2,
		eVKUniformType_Vec3,
		eVKUniformType_Vec4,
		eVKUniformType_Int,
		eVKUniformType_IVec2,
		eVKUniformType_IVec3,
		eVKUniformType_IVec4,
		eVKUniformType_Bool,
		eVKUniformType_Mat2,
		eVKUniformType_Mat3,
		eVKUniformType_Mat4,
		eVKUniformType_LastEnum
	};

	enum eVKSamplerType
	{
		eVKSamplerType_2D,
		eVKSamplerType_Rect,
		eVKSamplerType_Cube,
		eVKSamplerType_3D,
		eVKSamplerType_1D,
		eVKSamplerType_2DShadow,
		eVKSamplerType_RectShadow,
		eVKSamplerType_LastEnum
	};

	class cVKUniform
	{
	public:
		std::string msName;
		eVKUniformType mType;
		int mlArraySize;
		uint32_t mlOffset;
		uint32_t mlArrayStride;
	};

	class cVKSamplerSlot
	{
	public:
		std::string msName;
		eVKSamplerType mType;
		int mlUnit;
	};

	//-------------------------------------------------

	class cVKProgram : public iGpuProgram
	{
	public:
		cVKProgram(const tString& asName, cLowLevelGraphicsVK *apLowLevelGraphics);
		~cVKProgram();

		bool Link();

		void Bind();
		void UnBind();

		bool CanAccessAPIMatrix(){ return true; }

		bool SetSamplerToUnit(const tString& asSamplerName, int alUnit);

		int GetVariableId(const tString& asName);
		bool GetVariableAsId(const tString& asName, int alId);

		bool SetInt(int alVarId, int alX);
		bool SetFloat(int alVarId, float afX);
		bool SetVec2f(int alVarId, float afX,float afY);
		bool SetVec3f(int alVarId, float afX,float afY,float afZ);
		bool SetVec4f(int alVarId, float afX,float afY,float afZ, float afW);
		bool SetMatrixf(int alVarId, const cMatrixf& mMtx);
		bool SetMatrixf(int alVarId, eGpuShaderMatrix mType, eGpuShaderMatrixOp mOp);

		/// VK Specific
		bool IsValid(){ return mbValid; }
		const cVKShaderSet* GetShaderSet(bool abAlphaTest);
		const std::vector<unsigned char>& GetUniformData(){ return mvUniformData; }
		uint32_t GetUniformVersion(){ return mlUniformVersion; }
		int GetSamplerNum(){ return (int)mvSamplers.size(); }
		const cVKSamplerSlot& GetSampler(int alIdx){ return mvSamplers[alIdx]; }

		// Last upload of the uniform data, reused while nothing changed
		uint32_t mlCachedVersion;
		uint64_t mlCachedSerial;
		cVKTransientAlloc mCachedAlloc;

	private:
		int FindUniform(const std::string& asName);
		void WriteFloats(int alVarId, const float *apData, int alNum);
		void WriteInts(int alVarId, const int *apData, int alNum);

		cLowLevelGraphicsVK *mpGfxVK;
		bool mbValid;
		cVKShaderSet mShaderSet;
		cVKShaderSet mShaderSetAlpha;
		std::string msAlphaFragSource;
		bool mbAlphaFragFailed;

		std::vector<cVKUniform> mvUniforms;
		std::vector<int> mvParams;				// variable id -> uniform index (-1 = unused)
		std::vector<unsigned char> mvUniformData;
		uint32_t mlUniformVersion;
		std::vector<cVKSamplerSlot> mvSamplers;
	};

	//-------------------------------------------------

};
#endif // HPL_VK_GPU_PROGRAM_H
