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

#include "impl/VKGpuProgram.h"

#include "system/LowLevelSystem.h"
#include "system/Platform.h"
#include "system/String.h"

#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <cmath>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "math/Math.h"

namespace hpl {

	//////////////////////////////////////////////////////////////////////////
	// SHADER
	//////////////////////////////////////////////////////////////////////////

	//-----------------------------------------------------------------------

	cVKShader::cVKShader(const tString& asName,eGpuShaderType aType, cLowLevelGraphicsVK *apLowLevelGraphics)
		: iGpuShader(asName, _W(""), aType, eGpuProgramFormat_GLSL)
	{
		mpGfxVK = apLowLevelGraphics;
	}

	cVKShader::~cVKShader()
	{
	}

	bool cVKShader::Reload(){ return false; }
	void cVKShader::Unload(){}
	void cVKShader::Destroy(){}

	bool cVKShader::CreateFromFile(const tWString &asFile, const tString &asEntry, bool abPrintInfoIfFail)
	{
		FILE *pFile = cPlatform::OpenFile(asFile, _W("rb"));
		if(pFile == NULL)
		{
			Error("Could not open file %ls\n", asFile.c_str());
			return false;
		}
		SetFullPath(asFile);

		fseek(pFile,0,SEEK_END);
		long lFileSize = ftell(pFile);
		rewind(pFile);

		std::string sBuffer;
		sBuffer.resize(lFileSize);
		if(lFileSize > 0 && fread(&sBuffer[0], 1, lFileSize, pFile) != (size_t)lFileSize)
		{
			fclose(pFile);
			return false;
		}
		fclose(pFile);

		return CreateFromString(sBuffer.c_str(), asEntry, abPrintInfoIfFail);
	}

	bool cVKShader::CreateFromString(const char *apStringData, const tString& asEntry, bool abPrintInfoIfFail)
	{
		//The source is translated and compiled together with the other stage when the program is linked
		msSource = apStringData;
		return true;
	}

	//-----------------------------------------------------------------------

	//////////////////////////////////////////////////////////////////////////
	// PROGRAM
	//////////////////////////////////////////////////////////////////////////

	//-----------------------------------------------------------------------

	cVKProgram::cVKProgram(const tString& asName, cLowLevelGraphicsVK *apLowLevelGraphics)
		: iGpuProgram(asName, eGpuProgramFormat_GLSL)
	{
		mpGfxVK = apLowLevelGraphics;
		mbValid = false;
		mlUniformVersion = 1;
		mlCachedVersion = 0;
		mlCachedSerial = 0;
		mbAlphaFragFailed = false;
	}

	cVKProgram::~cVKProgram()
	{
		mpGfxVK->OnProgramDestroyed(this);
		VkDevice device = mpGfxVK->GetDevice();
		VkShaderModule vtx = mShaderSet.mVertex, frag = mShaderSet.mFragment;
		VkShaderModule fragAlpha = mShaderSetAlpha.mFragment;
		if(vtx || frag || fragAlpha)
		{
			mpGfxVK->DeferDelete([device, vtx, frag, fragAlpha]() {
				if(vtx) vkDestroyShaderModule(device, vtx, NULL);
				if(frag) vkDestroyShaderModule(device, frag, NULL);
				if(fragAlpha) vkDestroyShaderModule(device, fragAlpha, NULL);
			});
		}
	}

	//-----------------------------------------------------------------------

	//////////////////////////////////////////////////////////////////////////
	// GLSL 1.20 -> GLSL 450 TRANSLATION
	//////////////////////////////////////////////////////////////////////////

	//-----------------------------------------------------------------------

	static bool IsWordChar(char c)
	{
		return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
	}

	static void ReplaceWord(std::string& asSrc, const std::string& asFrom, const std::string& asTo)
	{
		size_t lPos = 0;
		while((lPos = asSrc.find(asFrom, lPos)) != std::string::npos)
		{
			bool bStart = lPos == 0 || IsWordChar(asSrc[lPos-1])==false;
			bool bEnd = lPos + asFrom.size() >= asSrc.size() || IsWordChar(asSrc[lPos + asFrom.size()])==false;
			if(bStart && bEnd)
			{
				asSrc.replace(lPos, asFrom.size(), asTo);
				lPos += asTo.size();
			}
			else
			{
				lPos += asFrom.size();
			}
		}
	}

	static bool WordUsed(const std::string& asSrc, const std::string& asWord)
	{
		size_t lPos = 0;
		while((lPos = asSrc.find(asWord, lPos)) != std::string::npos)
		{
			bool bStart = lPos == 0 || IsWordChar(asSrc[lPos-1])==false;
			bool bEnd = lPos + asWord.size() >= asSrc.size() || IsWordChar(asSrc[lPos + asWord.size()])==false;
			if(bStart && bEnd) return true;
			lPos += asWord.size();
		}
		return false;
	}

	//-----------------------------------------------------------------------

	// Splits a function-style call's argument list at top level commas.
	// alOpen is the position of the '(' after the function name, returns the
	// position right after the matching ')'.
	static size_t ExtractCallArgs(const std::string& asSrc, size_t alOpen, std::vector<std::string>& avArgs)
	{
		size_t lEnd = alOpen;
		int lDepth = 0;
		size_t lArgStart = alOpen+1;
		for(size_t i=alOpen; i<asSrc.size(); ++i)
		{
			char c = asSrc[i];
			if(c=='(' || c=='[' || c=='{') ++lDepth;
			else if(c==')' || c==']' || c=='}')
			{
				--lDepth;
				if(lDepth==0)
				{
					avArgs.push_back(asSrc.substr(lArgStart, i-lArgStart));
					return i+1;
				}
			}
			else if(c==',' && lDepth==1)
			{
				avArgs.push_back(asSrc.substr(lArgStart, i-lArgStart));
				lArgStart = i+1;
			}
			lEnd = i;
		}
		return lEnd+1;
	}

	// texture2DRect(sampler, uv) -> texture(sampler, uv * invSize) using textureSize()
	static void ReplaceRectTextures(std::string& asSrc)
	{
		const char *sFunc = "texture2DRect";
		size_t lPos = 0;
		while((lPos = asSrc.find(sFunc, lPos)) != std::string::npos)
		{
			bool bStart = lPos == 0 || IsWordChar(asSrc[lPos-1])==false;
			size_t lOpen = lPos + strlen(sFunc);
			while(lOpen < asSrc.size() && (asSrc[lOpen]==' ' || asSrc[lOpen]=='\t')) ++lOpen;
			if(bStart==false || lOpen >= asSrc.size() || asSrc[lOpen] != '(')
			{
				lPos += strlen(sFunc);
				continue;
			}

			std::vector<std::string> vArgs;
			size_t lEnd = ExtractCallArgs(asSrc, lOpen, vArgs);
			if(vArgs.size() != 2)
			{
				lPos = lEnd;
				continue;
			}

			std::string sSampler = vArgs[0];
			std::string sCoord = vArgs[1];
			std::string sNew = "texture(" + sSampler + ", (" + sCoord + ") / vec2(textureSize(" + sSampler + ", 0)))";
			asSrc.replace(lPos, lEnd - lPos, sNew);
			lPos += sNew.size();
		}
	}

	//-----------------------------------------------------------------------

	class cParsedUniform
	{
	public:
		std::string msName;
		std::string msType;
		int mlArraySize = 1;
		bool mbIsSampler = false;
		eVKSamplerType mSamplerType = eVKSamplerType_2D;
	};

	static eVKSamplerType GetSamplerType(const std::string& asType)
	{
		if(asType == "sampler2DRect")	return eVKSamplerType_Rect;
		if(asType == "samplerCube")		return eVKSamplerType_Cube;
		if(asType == "sampler3D")		return eVKSamplerType_3D;
		if(asType == "sampler1D")		return eVKSamplerType_1D;
		if(asType == "sampler2DShadow")	return eVKSamplerType_2DShadow;
		if(asType == "sampler2DRectShadow") return eVKSamplerType_RectShadow;
		if(asType == "sampler1DShadow")	return eVKSamplerType_2DShadow;
		return eVKSamplerType_2D;
	}

	static bool IsSamplerType(const std::string& asType)
	{
		return asType.compare(0, 7, "sampler") == 0;
	}

	static eVKUniformType GetUniformType(const std::string& asType)
	{
		if(asType == "float")	return eVKUniformType_Float;
		if(asType == "vec2")	return eVKUniformType_Vec2;
		if(asType == "vec3")	return eVKUniformType_Vec3;
		if(asType == "vec4")	return eVKUniformType_Vec4;
		if(asType == "int")		return eVKUniformType_Int;
		if(asType == "ivec2")	return eVKUniformType_IVec2;
		if(asType == "ivec3")	return eVKUniformType_IVec3;
		if(asType == "ivec4")	return eVKUniformType_IVec4;
		if(asType == "bool")	return eVKUniformType_Bool;
		if(asType == "mat2")	return eVKUniformType_Mat2;
		if(asType == "mat3")	return eVKUniformType_Mat3;
		if(asType == "mat4")	return eVKUniformType_Mat4;
		return eVKUniformType_LastEnum;
	}

	// std140 alignment rules
	static uint32_t GetStd140Align(eVKUniformType aType, int alArraySize)
	{
		if(alArraySize > 1) return 16;
		switch(aType)
		{
		case eVKUniformType_Float:
		case eVKUniformType_Int:
		case eVKUniformType_Bool:	return 4;
		case eVKUniformType_Vec2:
		case eVKUniformType_IVec2:	return 8;
		default:					return 16;
		}
	}

	static uint32_t GetStd140Size(eVKUniformType aType, int alArraySize)
	{
		uint32_t lBase;
		switch(aType)
		{
		case eVKUniformType_Float:
		case eVKUniformType_Int:
		case eVKUniformType_Bool:	lBase = 4; break;
		case eVKUniformType_Vec2:
		case eVKUniformType_IVec2:	lBase = 8; break;
		case eVKUniformType_Vec3:
		case eVKUniformType_IVec3:	lBase = 12; break;
		case eVKUniformType_Vec4:
		case eVKUniformType_IVec4:	lBase = 16; break;
		case eVKUniformType_Mat2:	lBase = 32; break;
		case eVKUniformType_Mat3:	lBase = 48; break;
		case eVKUniformType_Mat4:	lBase = 64; break;
		default:					lBase = 0; break;
		}
		if(alArraySize <= 1) return lBase;
		//Arrays are aligned to vec4
		uint32_t lStride = lBase < 16 ? 16 : lBase;
		if(aType == eVKUniformType_Vec3 || aType == eVKUniformType_IVec3) lStride = 16;
		return lStride * alArraySize;
	}

	//-----------------------------------------------------------------------

	// Strips "uniform type name[arr];" lines from the source and records them.
	static void ExtractUniforms(std::string& asSrc, std::vector<cParsedUniform>& avUniforms)
	{
		std::string sOut;
		sOut.reserve(asSrc.size());
		size_t lPos = 0;
		while(lPos < asSrc.size())
		{
			size_t lLineEnd = asSrc.find('\n', lPos);
			if(lLineEnd == std::string::npos) lLineEnd = asSrc.size();
			std::string sLine = asSrc.substr(lPos, lLineEnd - lPos);

			//Match: uniform <type> <name> [<N>] ;
			size_t lFirst = sLine.find_first_not_of(" \t");
			bool bConsumed = false;
			if(lFirst != std::string::npos && sLine.compare(lFirst, 7, "uniform") == 0 &&
			   (lFirst+7 >= sLine.size() || sLine[lFirst+7]==' ' || sLine[lFirst+7]=='\t'))
			{
				size_t lTypeStart = sLine.find_first_not_of(" \t", lFirst+7);
				size_t lTypeEnd = sLine.find_first_of(" \t", lTypeStart);
				std::string sType = sLine.substr(lTypeStart, lTypeEnd - lTypeStart);
				size_t lNameStart = sLine.find_first_not_of(" \t", lTypeEnd);
				size_t lNameEnd = sLine.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_", lNameStart);
				std::string sName = sLine.substr(lNameStart, lNameEnd - lNameStart);

				int lArr = 1;
				size_t lRest = lNameEnd;
				while(lRest < sLine.size() && (sLine[lRest]==' ' || sLine[lRest]=='\t')) ++lRest;
				if(lRest < sLine.size() && sLine[lRest] == '[')
				{
					size_t lClose = sLine.find(']', lRest);
					if(lClose != std::string::npos)
					{
						lArr = atoi(sLine.substr(lRest+1, lClose-lRest-1).c_str());
						if(lArr < 1) lArr = 1;
						lRest = lClose+1;
						while(lRest < sLine.size() && (sLine[lRest]==' ' || sLine[lRest]=='\t')) ++lRest;
					}
				}

				if(lRest < sLine.size() && sLine[lRest] == ';' && sName.empty()==false && sType.empty()==false)
				{
					//Only trailing comment may follow
					bool bOk = true;
					for(size_t i=lRest+1; i<sLine.size(); ++i)
					{
						if(sLine[i]=='/' && i+1<sLine.size() && sLine[i+1]=='/') break;
						if(sLine[i]!=' ' && sLine[i]!='\t' && sLine[i]!='\r') { bOk = false; break; }
					}
					if(bOk)
					{
						cParsedUniform uniform;
						uniform.msName = sName;
						uniform.msType = sType;
						uniform.mlArraySize = lArr;
						uniform.mbIsSampler = IsSamplerType(sType);
						uniform.mSamplerType = GetSamplerType(sType);
						avUniforms.push_back(uniform);
						bConsumed = true;
					}
				}
			}

			if(bConsumed==false)
			{
				sOut += sLine;
				if(lLineEnd < asSrc.size()) sOut += '\n';
			}
			lPos = lLineEnd + 1;
		}
		asSrc.swap(sOut);
	}

	//-----------------------------------------------------------------------

	// Rewrites "varying" declarations with explicit locations, returns the
	// varying name -> location map (shared between stages).
	static void RewriteVaryings(std::string& asSrc, bool abVertex,
								std::map<std::string,int>& avLocations, int &alNextLocation)
	{
		const char *sDir = abVertex ? "out" : "in";
		std::string sOut;
		sOut.reserve(asSrc.size());
		size_t lPos = 0;
		while(lPos < asSrc.size())
		{
			size_t lLineEnd = asSrc.find('\n', lPos);
			if(lLineEnd == std::string::npos) lLineEnd = asSrc.size();
			std::string sLine = asSrc.substr(lPos, lLineEnd - lPos);

			size_t lFirst = sLine.find_first_not_of(" \t");
			if(lFirst != std::string::npos &&
			   (sLine.compare(lFirst, 7, "varying") == 0 || sLine.compare(lFirst, 5, "vout ") == 0 || sLine.compare(lFirst, 4, "vin ") == 0) &&
			   (abVertex ? sLine.compare(lFirst, 7, "varying") == 0 || sLine.compare(lFirst, 5, "vout ") == 0
						 : sLine.compare(lFirst, 7, "varying") == 0 || sLine.compare(lFirst, 4, "vin ") == 0))
			{
				size_t lKw = sLine.compare(lFirst, 7, "varying") == 0 ? 7 : (abVertex ? 5 : 4);
				size_t lTypeStart = sLine.find_first_not_of(" \t", lFirst + lKw);
				size_t lTypeEnd = sLine.find_first_of(" \t", lTypeStart);
				size_t lNameStart = sLine.find_first_not_of(" \t", lTypeEnd);
				size_t lNameEnd = sLine.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_", lNameStart);
				std::string sName = sLine.substr(lNameStart, lNameEnd - lNameStart);

				int lLoc;
				std::map<std::string,int>::iterator it = avLocations.find(sName);
				if(it != avLocations.end())	lLoc = it->second;
				else						{ lLoc = alNextLocation; avLocations[sName] = lLoc; ++alNextLocation; }

				char sLoc[64];
				snprintf(sLoc, sizeof(sLoc), "layout(location=%d) %s ", lLoc, sDir);
				sOut += sLoc;
				sOut += sLine.substr(lTypeStart);
				if(lLineEnd < asSrc.size()) sOut += '\n';
			}
			else
			{
				sOut += sLine;
				if(lLineEnd < asSrc.size()) sOut += '\n';
			}
			lPos = lLineEnd + 1;
		}
		asSrc.swap(sOut);
	}

	//-----------------------------------------------------------------------

	class cStageTranslation
	{
	public:
		std::string msSource;
		std::vector<cParsedUniform> mvUniforms;
		std::vector<cParsedUniform> mvSamplers;
		uint32_t mlAttribMask = 0;
		bool mbUsesTexCoord = false;
		bool mbUsesColor = false;
		bool mbUsesFragColor = false;
		bool mbUsesFragData = false;
		int mlMaxTexCoord = -1;
	};

	static void TranslateStage(cStageTranslation &aStage, bool abVertex)
	{
		std::string &s = aStage.msSource;

		//////////////////////////////
		// Drop unsupported preprocessor lines
		std::string sOut;
		sOut.reserve(s.size());
		size_t lPos = 0;
		while(lPos < s.size())
		{
			size_t lLineEnd = s.find('\n', lPos);
			if(lLineEnd == std::string::npos) lLineEnd = s.size();
			std::string sLine = s.substr(lPos, lLineEnd - lPos);
			size_t lFirst = sLine.find_first_not_of(" \t");
			bool bKeep = true;
			if(lFirst != std::string::npos && sLine[lFirst] == '#')
			{
				size_t lDirStart = sLine.find_first_not_of(" \t", lFirst+1);
				if(sLine.compare(lDirStart, 7, "version") == 0) bKeep = false;
				if(sLine.compare(lDirStart, 9, "extension") == 0) bKeep = false;
				if(sLine.compare(lDirStart, 4, "line") == 0) bKeep = false;
			}
			if(bKeep)
			{
				sOut += sLine;
				if(lLineEnd < s.size()) sOut += '\n';
			}
			lPos = lLineEnd + 1;
		}
		s.swap(sOut);

		//////////////////////////////
		// Extract uniforms
		ExtractUniforms(s, aStage.mvUniforms);
		for(size_t i=aStage.mvUniforms.size(); i-- > 0;)
		{
			if(aStage.mvUniforms[i].mbIsSampler)
			{
				aStage.mvSamplers.insert(aStage.mvSamplers.begin(), aStage.mvUniforms[i]);
				aStage.mvUniforms.erase(aStage.mvUniforms.begin() + i);
			}
		}

		//////////////////////////////
		// Analyze usage
		if(WordUsed(s, "gl_TexCoord"))
		{
			aStage.mbUsesTexCoord = true;
			for(int i=0; i<8; ++i)
			{
				char sNeedle[32];
				snprintf(sNeedle, sizeof(sNeedle), "gl_TexCoord[%d]", i);
				if(WordUsed(s, sNeedle) || s.find(sNeedle) != std::string::npos) aStage.mlMaxTexCoord = i;
			}
			if(aStage.mlMaxTexCoord < 0) aStage.mlMaxTexCoord = 0;
		}
		if(abVertex)
		{
			if(WordUsed(s, "gl_Vertex")) aStage.mlAttribMask |= 1<<eVKAttrib_Position;
			if(WordUsed(s, "gl_Normal")) aStage.mlAttribMask |= 1<<eVKAttrib_Normal;
			if(WordUsed(s, "gl_Color")) { aStage.mlAttribMask |= 1<<eVKAttrib_Color0; aStage.mbUsesColor = true; }
			if(WordUsed(s, "gl_FrontColor")) aStage.mbUsesColor = true;
			if(WordUsed(s, "gl_SecondaryColor")) aStage.mlAttribMask |= 1<<eVKAttrib_Color1;
			for(int i=0; i<8; ++i)
			{
				char sNeedle[32];
				snprintf(sNeedle, sizeof(sNeedle), "gl_MultiTexCoord%d", i);
				if(WordUsed(s, sNeedle)) aStage.mlAttribMask |= 1<<(eVKAttrib_Tex0 + cMath::Min(i,4));
			}
		}
		else
		{
			if(WordUsed(s, "gl_Color")) aStage.mbUsesColor = true;
			if(WordUsed(s, "gl_FragColor")) aStage.mbUsesFragColor = true;
			if(WordUsed(s, "gl_FragData")) aStage.mbUsesFragData = true;
		}
	}

	//-----------------------------------------------------------------------

	static void FinalizeStage(cStageTranslation &aStage, bool abVertex,
							  const std::map<std::string,int>& avVaryingLocs,
							  const std::string& asUniformBlock,
							  const std::string& asSamplerDecls)
	{
		std::string &s = aStage.msSource;

		//////////////////////////////
		// Rewrites
		if(abVertex)
		{
			ReplaceWord(s, "gl_ModelViewProjectionMatrix", "hpl.mtxMVP");
			ReplaceWord(s, "gl_ModelViewMatrixInverse", "hpl.mtxModelViewInverse");
			ReplaceWord(s, "gl_ModelViewMatrix", "hpl.mtxModelView");
			ReplaceWord(s, "gl_ProjectionMatrix", "hpl.mtxProjection");
			ReplaceWord(s, "gl_NormalMatrix", "mat3(hpl.mtxNormal)");
			ReplaceWord(s, "gl_TextureMatrix", "hpl.mtxTexture");
			ReplaceWord(s, "ftransform()", "(hpl.mtxMVP * aPosition)");
			ReplaceWord(s, "gl_Vertex", "aPosition");
			ReplaceWord(s, "gl_Normal", "aNormal");
			ReplaceWord(s, "gl_FrontColor", "vColor0");
			ReplaceWord(s, "gl_Color", "aColor0");
			ReplaceWord(s, "gl_SecondaryColor", "aColor1");
			for(int i=7; i>=0; --i)
			{
				char sFrom[32], sTo[32];
				snprintf(sFrom, sizeof(sFrom), "gl_MultiTexCoord%d", i);
				snprintf(sTo, sizeof(sTo), "aTex%d", i);
				ReplaceWord(s, sFrom, sTo);
			}
			ReplaceWord(s, "gl_TexCoord", "vTexCoord");
			ReplaceWord(s, "gl_FogCoord", "vFogCoord");
			ReplaceWord(s, "attribute", "in");

			//Wrap main so every vertex shader gets the same [-1,1]->[0,1]
			//depth remap the fixed-function path applies (GLSL programs would
			//otherwise output raw GL-domain z and fail depth tests against
			//FF-written depth buffers).
			ReplaceWord(s, "main", "hpl_vtx_main");
			s += "\nvoid main()\n{\n\thpl_vtx_main();\n\tgl_Position.z = (gl_Position.z + gl_Position.w) * 0.5;\n}\n";
		}
		else
		{
			ReplaceWord(s, "gl_ModelViewProjectionMatrix", "hpl.mtxMVP");
			ReplaceWord(s, "gl_ModelViewMatrixInverse", "hpl.mtxModelViewInverse");
			ReplaceWord(s, "gl_ModelViewMatrix", "hpl.mtxModelView");
			ReplaceWord(s, "gl_ProjectionMatrix", "hpl.mtxProjection");
			ReplaceWord(s, "gl_NormalMatrix", "mat3(hpl.mtxNormal)");
			ReplaceWord(s, "gl_TextureMatrix", "hpl.mtxTexture");
			ReplaceWord(s, "gl_Color", "vColor0");
			ReplaceWord(s, "gl_TexCoord", "vTexCoord");
			ReplaceWord(s, "gl_FogFragCoord", "vFogCoord");
			if(aStage.mbUsesFragData)
			{
				ReplaceWord(s, "gl_FragData", "oFragData");
				ReplaceWord(s, "gl_FragColor", "oFragData[0]");
			}
			else
			{
				ReplaceWord(s, "gl_FragColor", "oFragColor");
				ReplaceWord(s, "gl_FragData", "oFragData");
			}
		}

		//////////////////////////////
		// Texture function names
		ReplaceRectTextures(s);
		ReplaceWord(s, "texture2DProj", "textureProj");
		ReplaceWord(s, "texture1DProj", "textureProj");
		ReplaceWord(s, "textureCubeProj", "textureProj");
		ReplaceWord(s, "texture2DLod", "textureLod");
		ReplaceWord(s, "textureCubeLod", "textureLod");
		ReplaceWord(s, "texture2D", "texture");
		ReplaceWord(s, "texture1D", "texture");
		ReplaceWord(s, "texture3D", "texture");
		ReplaceWord(s, "textureCube", "texture");
		ReplaceWord(s, "shadow2DProj", "textureProj");
		ReplaceWord(s, "shadow1DProj", "textureProj");
		ReplaceWord(s, "shadow2D", "texture");
		ReplaceWord(s, "shadow1D", "texture");

		//////////////////////////////
		// Attributes used through macros (ftransform etc.) also count
		if(abVertex)
		{
			if(WordUsed(s, "aPosition")) aStage.mlAttribMask |= 1<<eVKAttrib_Position;
			if(WordUsed(s, "aNormal")) aStage.mlAttribMask |= 1<<eVKAttrib_Normal;
			if(WordUsed(s, "aColor0")) aStage.mlAttribMask |= 1<<eVKAttrib_Color0;
			if(WordUsed(s, "aColor1")) aStage.mlAttribMask |= 1<<eVKAttrib_Color1;
			for(int i=0; i<5; ++i)
			{
				char sName[16];
				snprintf(sName, sizeof(sName), "aTex%d", i);
				if(WordUsed(s, sName)) aStage.mlAttribMask |= 1<<(eVKAttrib_Tex0 + i);
			}
		}

		//////////////////////////////
		// Header
		std::string sHeader = "#version 450\n";
		sHeader += "precision highp float;\n";
		if(abVertex) sHeader += "precision highp int;\n";
		sHeader += cLowLevelGraphicsVK::GetBuiltinBlockGLSL();
		sHeader += asUniformBlock;
		sHeader += asSamplerDecls;

		if(abVertex)
		{
			static const char *sAttribNames[eVKAttrib_LastEnum] = {
				"aPosition", "aNormal", "aColor0", "aColor1",
				"aTex0", "aTex1", "aTex2", "aTex3", "aTex4"
			};
			for(int i=0; i<eVKAttrib_LastEnum; ++i)
			{
				if((aStage.mlAttribMask & (1u<<i))==0) continue;
				char sDecl[64];
				const char *sType = "vec4";
				if(i == eVKAttrib_Normal) sType = "vec3";
				snprintf(sDecl, sizeof(sDecl), "layout(location=%d) in %s %s;\n", i, sType, sAttribNames[i]);
				sHeader += sDecl;
			}
			for(int i=eVKAttrib_Tex0+5; i<=8; ++i)
			{
				//aTex5..7 share names aTex5+ but have no attrib slot; declare only if used
				char sName[16];
				snprintf(sName, sizeof(sName), "aTex%d", i);
				if(WordUsed(s, sName))
				{
					char sDecl[64];
					snprintf(sDecl, sizeof(sDecl), "layout(location=%d) in vec4 %s;\n", i+4-5, sName);
					//aTex5+ have no backing element; fold them into unused slots is wrong, use locations beyond 8 is impossible
					//(no engine element) -> they would never appear in these shaders anyway.
				}
			}
			sHeader += "out gl_PerVertex { vec4 gl_Position; };\n";
			if(aStage.mbUsesColor || WordUsed(s, "vColor0")) sHeader += "layout(location=0) out vec4 vColor0;\n";
			if(aStage.mbUsesTexCoord)
			{
				char sDecl[64];
				snprintf(sDecl, sizeof(sDecl), "layout(location=4) out vec4 vTexCoord[%d];\n", aStage.mlMaxTexCoord+1);
				sHeader += sDecl;
			}
			if(WordUsed(s, "vFogCoord")) sHeader += "layout(location=2) out float vFogCoord;\n";
		}
		else
		{
			if(aStage.mbUsesColor || WordUsed(s, "vColor0")) sHeader += "layout(location=0) in vec4 vColor0;\n";
			if(aStage.mbUsesTexCoord)
			{
				char sDecl[64];
				snprintf(sDecl, sizeof(sDecl), "layout(location=4) in vec4 vTexCoord[%d];\n", aStage.mlMaxTexCoord+1);
				sHeader += sDecl;
			}
			if(WordUsed(s, "vFogCoord")) sHeader += "layout(location=2) in float vFogCoord;\n";
			if(aStage.mbUsesFragData)
			{
				sHeader += "layout(location=0) out vec4 oFragData[4];\n";
			}
			else
			{
				sHeader += "layout(location=0) out vec4 oFragColor;\n";
			}
		}

		s = sHeader + s;
	}

	//-----------------------------------------------------------------------

	bool cVKProgram::Link()
	{
		cVKShader *pVtxShader = static_cast<cVKShader*>(mpShader[eGpuShaderType_Vertex]);
		cVKShader *pFragShader = static_cast<cVKShader*>(mpShader[eGpuShaderType_Fragment]);

		cStageTranslation vStages[2];
		bool bHasVtx = pVtxShader && pVtxShader->GetSource().empty()==false;
		bool bHasFrag = pFragShader && pFragShader->GetSource().empty()==false;
		if(bHasVtx) vStages[0].msSource = pVtxShader->GetSource();
		if(bHasFrag) vStages[1].msSource = pFragShader->GetSource();

		//////////////////////////////
		// Extract and analyze each stage
		if(bHasVtx) TranslateStage(vStages[0], true);
		if(bHasFrag) TranslateStage(vStages[1], false);

		//Match texcoord array sizes between stages
		int lTexCoordSize = cMath::Max(vStages[0].mlMaxTexCoord, vStages[1].mlMaxTexCoord) + 1;
		vStages[0].mlMaxTexCoord = vStages[1].mlMaxTexCoord = lTexCoordSize-1;
		if(lTexCoordSize > 0)
		{
			vStages[0].mbUsesTexCoord = vStages[1].mbUsesTexCoord = true;
		}
		if(vStages[1].mbUsesColor) vStages[0].mbUsesColor = true;
		if(vStages[0].mbUsesColor) vStages[1].mbUsesColor = true;

		//////////////////////////////
		// Merge uniforms (std140, shared block between stages)
		std::map<std::string, size_t> mapMerged;
		std::vector<cParsedUniform> vMerged;
		for(int stage=0; stage<2; ++stage)
		{
			for(size_t i=0; i<vStages[stage].mvUniforms.size(); ++i)
			{
				cParsedUniform &u = vStages[stage].mvUniforms[i];
				if(mapMerged.count(u.msName)==0)
				{
					mapMerged[u.msName] = vMerged.size();
					vMerged.push_back(u);
				}
			}
		}

		mvUniforms.clear();
		mvParams.clear();
		uint32_t lOffset = 0;
		for(size_t i=0; i<vMerged.size(); ++i)
		{
			cParsedUniform &u = vMerged[i];
			eVKUniformType type = GetUniformType(u.msType);
			if(type == eVKUniformType_LastEnum) continue;

			uint32_t lAlign = GetStd140Align(type, u.mlArraySize);
			lOffset = (lOffset + lAlign - 1) & ~(lAlign - 1);

			cVKUniform uniform;
			uniform.msName = u.msName;
			uniform.mType = type;
			uniform.mlArraySize = u.mlArraySize;
			uniform.mlOffset = lOffset;
			uniform.mlArrayStride = 16;
			mvUniforms.push_back(uniform);

			lOffset += GetStd140Size(type, u.mlArraySize);
		}
		lOffset = (lOffset + 15) & ~(uint32_t)15;
		mvUniformData.assign(lOffset, 0);

		std::string sUniformBlock;
		if(mvUniforms.empty()==false)
		{
			sUniformBlock = "layout(std140, set=0, binding=1) uniform HplUserUniforms {\n";
			for(size_t i=0; i<vMerged.size(); ++i)
			{
				cParsedUniform &u = vMerged[i];
				if(GetUniformType(u.msType) == eVKUniformType_LastEnum) continue;
				sUniformBlock += "\t" + u.msType + " " + u.msName;
				if(u.mlArraySize > 1)
				{
					char sArr[16];
					snprintf(sArr, sizeof(sArr), "[%d]", u.mlArraySize);
					sUniformBlock += sArr;
				}
				sUniformBlock += ";\n";
			}
			sUniformBlock += "};\n";
		}

		//////////////////////////////
		// Merge samplers and resolve units
		mvSamplers.clear();
		std::map<std::string,int> mapSamplerUnit;
		if(pFragShader)
		{
			for(int i=0; i<pFragShader->GetSamplerUnitNum(); ++i)
				mapSamplerUnit[pFragShader->GetSamplerUnit(i)->msName] = pFragShader->GetSamplerUnit(i)->mlUnit;
		}
		if(pVtxShader)
		{
			for(int i=0; i<pVtxShader->GetSamplerUnitNum(); ++i)
				mapSamplerUnit[pVtxShader->GetSamplerUnit(i)->msName] = pVtxShader->GetSamplerUnit(i)->mlUnit;
		}

		std::map<std::string,int> mapSlot;
		std::vector<cParsedUniform> vAllSamplers;
		for(int stage=0; stage<2; ++stage)
		{
			for(size_t i=0; i<vStages[stage].mvSamplers.size(); ++i)
			{
				cParsedUniform &u = vStages[stage].mvSamplers[i];
				if(mapSlot.count(u.msName)) continue;
				mapSlot[u.msName] = (int)vAllSamplers.size();
				vAllSamplers.push_back(u);
			}
		}

		std::set<int> setUsedUnits;
		for(size_t i=0; i<vAllSamplers.size(); ++i)
		{
			cParsedUniform &u = vAllSamplers[i];
			int lUnit = -1;
			std::map<std::string,int>::iterator it = mapSamplerUnit.find(u.msName);
			if(it != mapSamplerUnit.end()) lUnit = it->second;
			if(lUnit < 0)
			{
				lUnit = 0;
				while(setUsedUnits.count(lUnit)) ++lUnit;
			}
			setUsedUnits.insert(lUnit);

			cVKSamplerSlot slot;
			slot.msName = u.msName;
			slot.mType = u.mSamplerType;
			slot.mlUnit = lUnit;
			mvSamplers.push_back(slot);
		}

		static const char *sSamplerGLSL[eVKSamplerType_LastEnum] = {
			"sampler2D", "sampler2D", "samplerCube", "sampler3D", "sampler1D", "sampler2DShadow", "sampler2DShadow"
		};
		std::string sSamplerDecls;
		for(int stage=0; stage<2; ++stage)
		{
			for(size_t i=0; i<vStages[stage].mvSamplers.size(); ++i)
			{
				cParsedUniform &u = vStages[stage].mvSamplers[i];
				char sDecl[128];
				snprintf(sDecl, sizeof(sDecl), "layout(set=0, binding=%d) uniform %s %s;\n",
						 kVKBinding_FirstSampler + mapSlot[u.msName], sSamplerGLSL[u.mSamplerType], u.msName.c_str());
				sSamplerDecls += sDecl;
			}
		}

		//////////////////////////////
		// Rewrite varyings with consistent locations
		std::map<std::string,int> mapVaryingLocs;
		int lNextLoc = 16;
		if(bHasVtx) RewriteVaryings(vStages[0].msSource, true, mapVaryingLocs, lNextLoc);
		if(bHasFrag) RewriteVaryings(vStages[1].msSource, false, mapVaryingLocs, lNextLoc);

		//Sampler decls are per-stage; rebuild them separately per stage
		auto MakeSamplerDecls = [&](int alStage) {
			std::string sDecls;
			for(size_t i=0; i<vStages[alStage].mvSamplers.size(); ++i)
			{
				cParsedUniform &u = vStages[alStage].mvSamplers[i];
				char sDecl[128];
				snprintf(sDecl, sizeof(sDecl), "layout(set=0, binding=%d) uniform %s %s;\n",
						 kVKBinding_FirstSampler + mapSlot[u.msName], sSamplerGLSL[u.mSamplerType], u.msName.c_str());
				sDecls += sDecl;
			}
			return sDecls;
		};

		if(bHasVtx) FinalizeStage(vStages[0], true, mapVaryingLocs, sUniformBlock, MakeSamplerDecls(0));
		if(bHasFrag) FinalizeStage(vStages[1], false, mapVaryingLocs, sUniformBlock, MakeSamplerDecls(1));

		//////////////////////////////
		// Alpha-test variant of the fragment stage: the engine's alpha test
		// (glAlphaFunc equivalent) is not part of the pipeline state, so a
		// second fragment shader appends the discard test after the original
		// main. Compiled lazily by GetShaderSet(true) on first alpha-tested
		// draw.
		msAlphaFragSource.clear();
		if(bHasFrag)
		{
			std::string sAlphaSrc = vStages[1].msSource;
			ReplaceWord(sAlphaSrc, "main", "hpl_frag_main");
			sAlphaSrc +=
				"\nbool HplProgAlphaTest(float a) {\n"
				"\tfloat r = hpl.vAlphaRef.x;\n"
				"\tswitch(hpl.vMisc.y) {\n"
				"\tcase 1: return false;\n"
				"\tcase 2: return a < r;\n"
				"\tcase 3: return a <= r;\n"
				"\tcase 4: return a > r;\n"
				"\tcase 5: return a >= r;\n"
				"\tcase 6: return a == r;\n"
				"\tcase 7: return a != r;\n"
				"\t}\n"
				"\treturn true;\n"
				"}\n"
				"void main()\n{\n"
				"\thpl_frag_main();\n";
			sAlphaSrc += vStages[1].mbUsesFragData ?
				"\tif(HplProgAlphaTest(oFragData[0].a)==false) discard;\n" :
				"\tif(HplProgAlphaTest(oFragColor.a)==false) discard;\n";
			sAlphaSrc += "}\n";
			msAlphaFragSource = sAlphaSrc;
		}

		//////////////////////////////
		// Compile
		if(bHasVtx)
		{
			std::vector<uint32_t> vSpirv;
			std::string sErrors;
			if(mpGfxVK->CompileGLSL(vStages[0].msSource, VK_SHADER_STAGE_VERTEX_BIT, msName + "_vtx", vSpirv, sErrors)==false)
			{
				Error("Vulkan vertex shader compile failed for '%s':\n%s\nSource:\n%s\n", msName.c_str(), sErrors.c_str(), vStages[0].msSource.c_str());
				return false;
			}
			mShaderSet.mVertex = mpGfxVK->CreateShaderModule(vSpirv);
			if(mShaderSet.mVertex == VK_NULL_HANDLE) return false;
		}
		if(bHasFrag)
		{
			std::vector<uint32_t> vSpirv;
			std::string sErrors;
			if(mpGfxVK->CompileGLSL(vStages[1].msSource, VK_SHADER_STAGE_FRAGMENT_BIT, msName + "_frag", vSpirv, sErrors)==false)
			{
				Error("Vulkan fragment shader compile failed for '%s':\n%s\nSource:\n%s\n", msName.c_str(), sErrors.c_str(), vStages[1].msSource.c_str());
				return false;
			}
			mShaderSet.mFragment = mpGfxVK->CreateShaderModule(vSpirv);
			if(mShaderSet.mFragment == VK_NULL_HANDLE) return false;
		}

		mShaderSet.mlId = mpGfxVK->NewShaderId();
		mShaderSet.mlAttribMask = vStages[0].mlAttribMask;
		mShaderSet.mlNumSamplers = (int)mvSamplers.size();
		mShaderSet.mbHasUserUniforms = mvUniforms.empty()==false;

		//Debug: dump translated sources (HPL_VK_DUMP_SHADER_SRC)
		if(getenv("HPL_VK_DUMP_SHADER_SRC") != NULL)
		{
			tString sPath = "/tmp/vksrc_" + msName + ".txt";
			FILE *pF = fopen(sPath.c_str(), "wb");
			if(pF)
			{
				fprintf(pF, "===== shId=%llu name=%s =====\n\n--- VERTEX ---\n%s\n\n--- FRAGMENT ---\n%s\n",
						(unsigned long long)mShaderSet.mlId, msName.c_str(),
						vStages[0].msSource.c_str(), vStages[1].msSource.c_str());
				fclose(pF);
			}
		}

		//Record which builtin uniform fields the translated sources actually
		//read, so the CPU can skip producing the rest (e.g. the inverse).
		mShaderSet.mlBuiltinUse = 0;
		for(int i=0; i<2; ++i)
		{
			const std::string &s = vStages[i].msSource;
			if(s.find("hpl.mtxNormal") != std::string::npos)			mShaderSet.mlBuiltinUse |= eVKBltUse_NormalMatrix;
			if(s.find("hpl.mtxModelViewInverse") != std::string::npos)	mShaderSet.mlBuiltinUse |= eVKBltUse_ModelViewInverse;
		}

		mbValid = true;
		return true;
	}

	//-----------------------------------------------------------------------

	const cVKShaderSet* cVKProgram::GetShaderSet(bool abAlphaTest)
	{
		if(abAlphaTest==false || msAlphaFragSource.empty() || mShaderSet.mFragment == VK_NULL_HANDLE)
			return &mShaderSet;
		if(mShaderSetAlpha.mFragment != VK_NULL_HANDLE) return &mShaderSetAlpha;
		if(mbAlphaFragFailed) return &mShaderSet;

		std::vector<uint32_t> vSpirv;
		std::string sErrors;
		if(mpGfxVK->CompileGLSL(msAlphaFragSource, VK_SHADER_STAGE_FRAGMENT_BIT, msName + "_frag_alpha", vSpirv, sErrors)==false)
		{
			Error("Vulkan alpha-test fragment shader compile failed for '%s':\n%s\nSource:\n%s\n",
				  msName.c_str(), sErrors.c_str(), msAlphaFragSource.c_str());
			mbAlphaFragFailed = true;
			return &mShaderSet;
		}
		VkShaderModule module = mpGfxVK->CreateShaderModule(vSpirv);
		if(module == VK_NULL_HANDLE)
		{
			mbAlphaFragFailed = true;
			return &mShaderSet;
		}

		mShaderSetAlpha = mShaderSet;
		mShaderSetAlpha.mFragment = module;
		mShaderSetAlpha.mlId = mpGfxVK->NewShaderId();
		Log("VK: compiled alpha-test variant for %s\n", msName.c_str());

		//Debug: append the variant to the source dump (HPL_VK_DUMP_SHADER_SRC)
		if(getenv("HPL_VK_DUMP_SHADER_SRC") != NULL)
		{
			tString sPath = "/tmp/vksrc_" + msName + ".txt";
			FILE *pF = fopen(sPath.c_str(), "ab");
			if(pF)
			{
				fprintf(pF, "\n\n--- FRAGMENT ALPHA-TEST (shId=%llu) ---\n%s\n",
						(unsigned long long)mShaderSetAlpha.mlId, msAlphaFragSource.c_str());
				fclose(pF);
			}
		}

		return &mShaderSetAlpha;
	}

	//-----------------------------------------------------------------------

	void cVKProgram::Bind()
	{
		mpGfxVK->SetCurrentProgram(this);
	}

	void cVKProgram::UnBind()
	{
		if(mpGfxVK->GetCurrentProgram() == this) mpGfxVK->SetCurrentProgram(NULL);
	}

	//-----------------------------------------------------------------------

	bool cVKProgram::SetSamplerToUnit(const tString& asSamplerName, int alUnit)
	{
		for(size_t i=0; i<mvSamplers.size(); ++i)
		{
			if(mvSamplers[i].msName == asSamplerName)
			{
				mvSamplers[i].mlUnit = alUnit;
				return true;
			}
		}
		return false;
	}

	//-----------------------------------------------------------------------

	int cVKProgram::FindUniform(const std::string& asName)
	{
		for(size_t i=0; i<mvUniforms.size(); ++i)
			if(mvUniforms[i].msName == asName) return (int)i;

		//"name[N]" addresses element N of an array uniform
		size_t lOpen = asName.rfind('[');
		if(lOpen != std::string::npos && asName.back() == ']')
		{
			int lIndex = atoi(asName.c_str() + lOpen + 1);
			std::string sBase = asName.substr(0, lOpen);
			for(size_t i=0; i<mvUniforms.size(); ++i)
			{
				if(mvUniforms[i].msName == sBase && lIndex >= 0 && lIndex < mvUniforms[i].mlArraySize)
				{
					cVKUniform element = mvUniforms[i];
					element.msName = asName;
					element.mlArraySize = 1;
					element.mlOffset += (uint32_t)lIndex * element.mlArrayStride;
					mvUniforms.push_back(element);
					return (int)mvUniforms.size()-1;
				}
			}
		}
		return -1;
	}

	int cVKProgram::GetVariableId(const tString& asName)
	{
		for(size_t i=0; i<mvParams.size(); ++i)
		{
			if(mvParams[i] >= 0 && mvUniforms[mvParams[i]].msName == asName) return (int)i;
		}
		int lUniform = FindUniform(asName);
		if(lUniform < 0) return -1;
		mvParams.push_back(lUniform);
		return (int)mvParams.size()-1;
	}

	bool cVKProgram::GetVariableAsId(const tString& asName, int alId)
	{
		if(alId<0) return false;

		for(size_t i=0; i<mvParams.size(); ++i)
		{
			if(mvParams[i] >= 0 && mvUniforms[mvParams[i]].msName == asName) return (int)i == alId;
		}

		int lUniform = FindUniform(asName);
		if(lUniform < 0) return false;

		if(alId < (int)mvParams.size())
		{
			if(mvParams[alId] >= 0) return mvParams[alId] == lUniform;
		}
		else
		{
			mvParams.resize(alId+1, -1);
		}
		mvParams[alId] = lUniform;
		return true;
	}

	//-----------------------------------------------------------------------

	void cVKProgram::WriteFloats(int alVarId, const float *apData, int alNum)
	{
		const cVKUniform &uniform = mvUniforms[mvParams[alVarId]];
		unsigned char *pDest = &mvUniformData[uniform.mlOffset];

		switch(uniform.mType)
		{
		case eVKUniformType_Int:
		case eVKUniformType_IVec2:
		case eVKUniformType_IVec3:
		case eVKUniformType_IVec4:
		case eVKUniformType_Bool:
			for(int i=0; i<alNum; ++i) ((int32_t*)pDest)[i] = (int32_t)apData[i];
			break;
		default:
			memcpy(pDest, apData, alNum*sizeof(float));
			break;
		}
		++mlUniformVersion;
	}

	void cVKProgram::WriteInts(int alVarId, const int *apData, int alNum)
	{
		const cVKUniform &uniform = mvUniforms[mvParams[alVarId]];
		unsigned char *pDest = &mvUniformData[uniform.mlOffset];

		switch(uniform.mType)
		{
		case eVKUniformType_Float:
		case eVKUniformType_Vec2:
		case eVKUniformType_Vec3:
		case eVKUniformType_Vec4:
			for(int i=0; i<alNum; ++i) ((float*)pDest)[i] = (float)apData[i];
			break;
		default:
			memcpy(pDest, apData, alNum*sizeof(int32_t));
			break;
		}
		++mlUniformVersion;
	}

	static inline bool ValidVar(int alVarId, const std::vector<int>& avParams)
	{
		return alVarId >= 0 && alVarId < (int)avParams.size() && avParams[alVarId] >= 0;
	}

	bool cVKProgram::SetInt(int alVarId, int alX)
	{
		if(!ValidVar(alVarId, mvParams)) return false;
		WriteInts(alVarId, &alX, 1);
		return true;
	}

	bool cVKProgram::SetFloat(int alVarId, float afX)
	{
		if(!ValidVar(alVarId, mvParams)) return false;
		WriteFloats(alVarId, &afX, 1);
		return true;
	}

	bool cVKProgram::SetVec2f(int alVarId, float afX,float afY)
	{
		if(!ValidVar(alVarId, mvParams)) return false;
		float v[2] = {afX, afY};
		WriteFloats(alVarId, v, 2);
		return true;
	}

	bool cVKProgram::SetVec3f(int alVarId, float afX,float afY,float afZ)
	{
		if(!ValidVar(alVarId, mvParams)) return false;
		float v[3] = {afX, afY, afZ};
		WriteFloats(alVarId, v, 3);
		return true;
	}

	bool cVKProgram::SetVec4f(int alVarId, float afX,float afY,float afZ, float afW)
	{
		if(!ValidVar(alVarId, mvParams)) return false;
		float v[4] = {afX, afY, afZ, afW};
		WriteFloats(alVarId, v, 4);
		return true;
	}

	bool cVKProgram::SetMatrixf(int alVarId, const cMatrixf& aMtx)
	{
		if(!ValidVar(alVarId, mvParams)) return false;
		const cVKUniform &uniform = mvUniforms[mvParams[alVarId]];

		//GLSL matrices are column major (glUniformMatrix4fv with transpose=true)
		cMatrixf mtxT = aMtx.GetTranspose();
		unsigned char *pDest = &mvUniformData[uniform.mlOffset];
		if(uniform.mType == eVKUniformType_Mat4)
		{
			memcpy(pDest, mtxT.v, sizeof(float)*16);
		}
		else if(uniform.mType == eVKUniformType_Mat3)
		{
			for(int c=0; c<3; ++c) memcpy(pDest + c*16, &mtxT.v[c*4], sizeof(float)*3);
		}
		else if(uniform.mType == eVKUniformType_Mat2)
		{
			for(int c=0; c<2; ++c) memcpy(pDest + c*16, &mtxT.v[c*4], sizeof(float)*2);
		}
		else
		{
			return false;
		}
		++mlUniformVersion;
		return true;
	}

	bool cVKProgram::SetMatrixf(int alVarId, eGpuShaderMatrix mType, eGpuShaderMatrixOp mOp)
	{
		return false;
	}

	//-----------------------------------------------------------------------
}
