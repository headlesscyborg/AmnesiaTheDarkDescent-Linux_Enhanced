/*
 * Copyright © 2009-2020 Frictional Games
 * Modified 2026 for the unofficial Linux fork - see README.md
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

#include "impl/SqScript.h"
#include "system/LowLevelSystem.h"
#include "system/String.h"
#include "system/Platform.h"
#include "math/Math.h"
#include <stdio.h>
#include "impl/scripthelper.h"
#include "resources/BinaryBuffer.h"
#include <string.h>
#include "resources/Resources.h"

namespace hpl {

	//////////////////////////////////////////////////////////////////////////
	// PUBLIC DATA
	//////////////////////////////////////////////////////////////////////////

	//-----------------------------------------------------------------------

	#define kEncryptKey 0x4516FFDD

	//-----------------------------------------------------------------------

	/**
	 * Resolves #include "file" directives by inlining the contents of the
	 * referenced files. Includes are searched relative to the directory of
	 * the file they appear in first and relative to the working directory
	 * second. Recursion is supported with a depth cap.
	 */
	static tString ProcessIncludes(const tString& asSource, const tWString& asScriptPath, int alDepth)
	{
		const int lMaxDepth = 8;
		if(alDepth >= lMaxDepth)
			return asSource;

		tString sOut;
		sOut.reserve(asSource.size() + 1024);

		size_t lPos = 0;
		while(lPos < asSource.size())
		{
			size_t lLineEnd = asSource.find('\n', lPos);
			size_t lNext = (lLineEnd == tString::npos) ? asSource.size() : lLineEnd + 1;
			tString sLine = asSource.substr(lPos, lNext - lPos);

			size_t lDir = sLine.find('#');
			if(lDir != tString::npos)
			{
				bool bWs = true;
				for(size_t i=0;i<lDir;++i)
					if(sLine[i] != ' ' && sLine[i] != '\t' && sLine[i] != '\r') { bWs = false; break; }
				if(bWs && sLine.compare(lDir, 8, "#include") == 0)
				{
					size_t lQ1 = sLine.find('"', lDir + 8);
					size_t lQ2 = lQ1 == tString::npos ? tString::npos : sLine.find('"', lQ1 + 1);
					if(lQ1 != tString::npos && lQ2 != tString::npos)
					{
						tString sIncName = sLine.substr(lQ1+1, lQ2-lQ1-1);
						tWString sIncPath = cString::GetFilePathW(asScriptPath) + cString::To16Char(sIncName);
						if(cPlatform::FileExists(sIncPath)==false)
							sIncPath = cString::To16Char(sIncName);
						if(cPlatform::FileExists(sIncPath))
						{
							FILE *pFile = cPlatform::OpenFile(sIncPath, _W("rb"));
							if(pFile)
							{
								fseek(pFile,0,SEEK_END);
								int lLen = (int)ftell(pFile);
								rewind(pFile);
								char *pBuff = new char[lLen];
								fread(pBuff, lLen, 1, pFile);
								fclose(pFile);
								sOut += ProcessIncludes(tString(pBuff, lLen), sIncPath, alDepth+1);
								delete [] pBuff;
								lPos = lNext;
								continue;
							}
						}
						Error("Couldn't resolve script include '%s' in '%ls'!\n",
								sIncName.c_str(), asScriptPath.c_str());
					}
				}
			}
			sOut += sLine;
			lPos = lNext;
		}
		return sOut;
	}

	//-----------------------------------------------------------------------

	//////////////////////////////////////////////////////////////////////////
	// CONSTRUCTORS
	//////////////////////////////////////////////////////////////////////////

	//-----------------------------------------------------------------------

	cSqScript::cSqScript(const tString& asName,asIScriptEngine *apScriptEngine,
							cScriptOutput *apScriptOutput, int alHandle)
		: iScript(asName, _W(""))
	{
		mpScriptEngine = apScriptEngine;
		mpScriptOutput = apScriptOutput;
		mlHandle = alHandle;

		mpContext = mpScriptEngine->CreateContext();

		//Create a unique module name
		msModuleName = "Module_"+cString::ToString(cMath::RandRectl(0,1000000))+
						"_"+cString::ToString(mlHandle);

	}

	cSqScript::~cSqScript()
	{
		mpScriptEngine->DiscardModule(msModuleName.c_str());
		mpContext->Release();
		mpScriptEngine->GarbageCollect();
	}

	//-----------------------------------------------------------------------

	//////////////////////////////////////////////////////////////////////////
	// PUBLIC METHODS
	//////////////////////////////////////////////////////////////////////////

	//-----------------------------------------------------------------------

	bool cSqScript::CreateFromFile(const tWString& asFileName, tString *apCompileMessages)
	{
		SetFullPath(asFileName);

		tWString sExt = cString::ToLowerCaseW(cString::GetFileExtW(asFileName));

		/////////////////////////////////////////
		// Load file
		int lLength;
		char *pCharBuffer = NULL;
		
		/////////////////////////////////////
		// Normal load
		if(sExt == _W("hps"))
		{
			pCharBuffer = LoadCharBuffer(asFileName,lLength);
			if(pCharBuffer==NULL){
				Error("Couldn't load script '%s'!\n",asFileName.c_str());
				return false;
			}

			/////////////////////////////////
			// Resolve #include "file.hps" directives by inlining the referenced
			// files. Includes are searched relative to the script's own
			// directory first and then relative to the working directory.
			tString sProcessedSource = ProcessIncludes(tString(pCharBuffer, lLength), asFileName, 0);
			hplDeleteArray(pCharBuffer);
			lLength = (int)sProcessedSource.size();
			pCharBuffer = hplNewArray(char,lLength);
			memcpy(pCharBuffer, sProcessedSource.c_str(), lLength);
		}
		/////////////////////////////////////
		// Compressed load
		else if(cResources::GetCreateAndLoadCompressedMaps())
		{
			cBinaryBuffer compBuffer;
			if(compBuffer.Load(asFileName)==false)
			{
				//Log("Could not load compressed map!\n");
				return false;
			}

			int lKey = kEncryptKey;
			compBuffer.XorTransform((char*)&lKey, sizeof(lKey));

			cBinaryBuffer textBuff;
			if(textBuff.DecompressAndAddFromBuffer(&compBuffer, false)==false)
			{
				//Log("Could not decompress map!\n");
				return false;
			}

			textBuff.SetPos(0);
			lLength = textBuff.GetSize();
			pCharBuffer = hplNewArray(char,lLength);
			textBuff.GetCharArray(pCharBuffer, lLength);
		}

		/////////////////////////////////////////
		// Save compressed
		if(sExt == _W("hps") && cResources::GetCreateAndLoadCompressedMaps())
		{
			tWString sCompFile = cString::SetFileExtW(asFileName,_W("chps"));

			//Only recreate if file does not exist or if out of date.
			if(	cPlatform::FileExists(sCompFile)==false || 
				cPlatform::FileModifiedDate(sCompFile) < cPlatform::FileModifiedDate(asFileName))
			{
				cBinaryBuffer textBuff;
				textBuff.AddCharArray(pCharBuffer, lLength);

				cBinaryBuffer compBuff;
				compBuff.CompressAndAdd(textBuff.GetDataPointer(), textBuff.GetSize());

				int lKey = kEncryptKey;
				compBuff.XorTransform((char*)&lKey, sizeof(lKey));

				compBuff.Save(sCompFile);
			}
		}
		
		/////////////////////////////////////////
		// Create module
		mpModule = mpScriptEngine->GetModule(msModuleName.c_str(), asGM_ALWAYS_CREATE);
		if(mpModule->AddScriptSection("main", pCharBuffer, lLength)<0)
		{
			Error("Couldn't add script '%s'!\n",asFileName.c_str());
			hplDeleteArray(pCharBuffer);
			return false;
		}

		int lBuildOutput = mpModule->Build();
		if(apCompileMessages) *apCompileMessages = mpScriptOutput->GetMessage();

		if(lBuildOutput<0)
		{
			Error("Couldn't build script '%s'!\n",cString::To8Char(asFileName).c_str());
			Log("------- SCRIPT OUTPUT BEGIN --------------------------\n");
			mpScriptOutput->Display();
			mpScriptOutput->Clear();
			Log("------- SCRIPT OUTPUT END ----------------------------\n");
			
			hplDeleteArray(pCharBuffer);
			return false;
		}
		mpScriptOutput->Clear();

		hplDeleteArray(pCharBuffer);
		return true;
	}

	//-----------------------------------------------------------------------

	int cSqScript::GetFuncHandle(const tString& asFunc)
	{
		return mpModule->GetFunctionIdByName(asFunc.c_str());
	}

	//-----------------------------------------------------------------------

	void cSqScript::AddArg(const tString& asArg)
	{

	}

	//-----------------------------------------------------------------------

	bool cSqScript::Run(const tString& asFuncLine)
	{
		ExecuteString(mpScriptEngine, asFuncLine.c_str(), mpModule);

		// Each ExecuteString() call compiles a new script function that is
		// kept alive by a reference held in the engine's garbage collector.
		// If the GC is never run, the function ids are never freed and the
		// pool eventually exceeds the 16-bit id range AngelScript assumes.
		static int lRunCount = 0;
		if( ++lRunCount >= 100 )
		{
			lRunCount = 0;
			mpScriptEngine->GarbageCollect();
		}

		return true;
	}

	//-----------------------------------------------------------------------

	bool cSqScript::Run(int alHandle)
	{
		mpContext->Prepare(alHandle);

		/* Set all the args here */

		mpContext->Execute();

		return true;
	}

	//-----------------------------------------------------------------------

	//////////////////////////////////////////////////////////////////////////
	// PRIVATE METHODS
	//////////////////////////////////////////////////////////////////////////

	//-----------------------------------------------------------------------

	char* cSqScript::LoadCharBuffer(const tWString& asFileName, int& alLength)
	{
		FILE *pFile = cPlatform::OpenFile(asFileName, _W("rb"));
		if(pFile==NULL){
			return NULL;
		}

		fseek(pFile,0,SEEK_END);
		int lLength = (int)ftell(pFile);
		rewind(pFile);
		
		alLength = lLength;

		char *pBuffer = hplNewArray(char,lLength);
		fread(pBuffer, lLength, 1, pFile);

		fclose(pFile);

		return pBuffer;
	}

	//-----------------------------------------------------------------------

	//////////////////////////////////////////////////////////////////////////
	// STATIC PRIVATE METHODS
	//////////////////////////////////////////////////////////////////////////

	//-----------------------------------------------------------------------

	//-----------------------------------------------------------------------

}
