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

#include "LuxMainMenu_CustomStory.h"

#include "LuxInputHandler.h"
#include "LuxSaveHandler.h"
#include "LuxProgressLogHandler.h"

#include <stdlib.h>
#include <stdio.h>
#include <algorithm>

//-----------------------------------------------------------------------

// Steam app id of Amnesia: The Dark Descent
static const int klSteamWorkshopAppId = 57300;

//-----------------------------------------------------------------------

/**
 * Returns a canonical version of a folder path (symlinks resolved, trailing
 * slash appended) so the same folder reached through different paths is only
 * listed once.
 */
static tWString GetCanonicalFolderKey(const tWString &asPath)
{
	if(cPlatform::FolderExists(asPath))
	{
		tWString sFull = cPlatform::GetFullFilePath(asPath);
		if(sFull.empty()==false)
			return cString::AddSlashAtEndW(sFull);
	}
	return cString::AddSlashAtEndW(asPath);
}

/**
 * Extracts quoted tokens from a VDF line.
 */
static void GetVdfLineTokens(const tString &asLine, std::vector<tString> &avTokens)
{
	size_t lPos = 0;
	while(true)
	{
		size_t lQ1 = asLine.find('"', lPos);
		if(lQ1 == tString::npos) break;
		tString sToken;
		size_t i = lQ1 + 1;
		for(; i < asLine.size(); ++i)
		{
			if(asLine[i]=='\\' && i+1 < asLine.size()) { sToken += asLine[i+1]; ++i; continue; }
			if(asLine[i]=='"') break;
			sToken += asLine[i];
		}
		avTokens.push_back(sToken);
		lPos = i + 1;
		if(i >= asLine.size()) break;
	}
}

/**
 * Parses a Steam "libraryfolders.vdf" and appends every library root it
 * contains to the list. Handles both the modern format ("path" entries)
 * and the old one (numeric keys with the path as the value).
 */
static void AddSteamLibrariesFromVdf(const tWString &asVdfPath, tWStringList &alstLibs)
{
	FILE *pFile = cPlatform::OpenFile(asVdfPath, _W("rb"));
	if(pFile==NULL) return;

	fseek(pFile, 0, SEEK_END);
	int lSize = (int)ftell(pFile);
	rewind(pFile);
	if(lSize > 0)
	{
		char *pBuff = hplNewArray(char, lSize+1);
		fread(pBuff, lSize, 1, pFile);
		pBuff[lSize] = 0;
		tString sContents = pBuff;
		hplDeleteArray(pBuff);

		size_t lPos = 0;
		while(lPos < sContents.size())
		{
			size_t lEnd = sContents.find('\n', lPos);
			if(lEnd == tString::npos) lEnd = sContents.size();
			tString sLine = sContents.substr(lPos, lEnd - lPos);

			std::vector<tString> vTokens;
			GetVdfLineTokens(sLine, vTokens);
			if(vTokens.size() >= 2)
			{
				bool bIsPathEntry = vTokens[0]=="path";
				if(!bIsPathEntry)
				{
					// Old format: a bare numeric key with a path value
					bool bNumericKey = vTokens[0].empty()==false;
					for(size_t i=0; i<vTokens[0].size(); ++i)
						if(vTokens[0][i] < '0' || vTokens[0][i] > '9') { bNumericKey=false; break; }
					bIsPathEntry = bNumericKey && vTokens[1].size() > 1 && vTokens[1][0]=='/';
				}
				if(bIsPathEntry)
					alstLibs.push_back(cString::To16Char(vTokens[1]));
			}
			lPos = lEnd + 1;
		}
	}
	fclose(pFile);
}

/**
 * Returns every Steam library root that could hold Workshop content.
 * Retail Amnesia 1.5 uses the Steamworks API for this; that SDK is not
 * part of this source tree, so the Steam library folders are discovered
 * on the file system instead (via libraryfolders.vdf, which Steam itself
 * uses to remember additional install locations).
 */
static void GetSteamLibraryDirs(tWStringList &alstLibs)
{
#if defined(__linux__) || defined(__APPLE__)
	const char *sHome = getenv("HOME");
#if defined(__APPLE__)
	if(sHome==NULL) return;
	static const char* sRelRoots[] = {
		"/Library/Application Support/Steam",
	};
#else
	if(sHome==NULL) return;
	static const char* sRelRoots[] = {
		"/.steam/steam",
		"/.steam/root",
		"/.steam/debian-installation",
		"/.local/share/Steam",
		"/.var/app/com.valvesoftware.Steam/.local/share/Steam",
		"/snap/steam/common/.local/share/Steam",
	};
#endif
	tWStringSet setSeen;
	for(size_t i=0; i<sizeof(sRelRoots)/sizeof(sRelRoots[0]); ++i)
	{
		tWString sRoot = cString::To16Char(tString(sHome) + sRelRoots[i]);
		if(cPlatform::FolderExists(sRoot + _W("/steamapps"))==false)
			continue;

		// The steam root itself is a library folder. Canonical paths are
		// compared because the roots above are usually symlinks to the
		// same dir (e.g. ~/.steam/steam -> ~/.local/share/Steam).
		tWString sRootKey = GetCanonicalFolderKey(sRoot);
		if(setSeen.count(sRootKey)==0)
		{
			setSeen.insert(sRootKey);
			alstLibs.push_back(sRoot);
		}
		// Additional libraries registered by the user
		tWStringList lstExtraLibs;
		AddSteamLibrariesFromVdf(sRoot + _W("/steamapps/libraryfolders.vdf"), lstExtraLibs);
		for(tWStringListIt it=lstExtraLibs.begin(); it!=lstExtraLibs.end(); ++it)
		{
			tWString sLibKey = GetCanonicalFolderKey(*it);
			if(setSeen.count(sLibKey)==0)
			{
				setSeen.insert(sLibKey);
				alstLibs.push_back(*it);
			}
		}
	}
#endif
}

//-----------------------------------------------------------------------


//-----------------------------------------------------------------------

//////////////////////////////////////////////////////////////////////////
// CONSTRUCTORS
//////////////////////////////////////////////////////////////////////////

//-----------------------------------------------------------------------

cLuxMainMenu_CustomStory::cLuxMainMenu_CustomStory(cGuiSet* apGuiSet, cGuiSkin* apGuiSkin) : iLuxMainMenuWindow(apGuiSet, apGuiSkin)
{
	mvWindowSize = cVector2f(600,440);

	mpStory = NULL;
}

//-----------------------------------------------------------------------

cLuxMainMenu_CustomStory::~cLuxMainMenu_CustomStory()
{
}

//-----------------------------------------------------------------------

//////////////////////////////////////////////////////////////////////////
// PUBLIC METHODS
//////////////////////////////////////////////////////////////////////////

//-----------------------------------------------------------------------

void cLuxMainMenu_CustomStory::CreateGui()
{
	//////////////////////////
	//Window
	mpWindow = mpGuiSet->CreateWidgetWindow(eWidgetWindowButtonFlag_None,cVector3f(0,0,5),mvWindowSize, _W(""));
	//mpWindow->AddCallback(eGuiMessage_OnUpdate, this, kGuiCallback(WindowOnUpdate));

	float fBorderSize = 15;
	cVector3f vPos = cVector3f(fBorderSize, 60+fBorderSize, 0.1f);

	mpIPicture = mpGuiSet->CreateWidgetImage("", cVector3f(6,75,0.05f), cVector2f(588,360), eGuiMaterial_Alpha, false, mpWindow);
	mpIPicture->SetColorMul(cColor(1,0.65f));
	
	mpLAuthor = mpGuiSet->CreateWidgetLabel(vPos+cVector3f(50,-50,0), 0, _W(" "), mpWindow);
	cWidgetFrame* pFDescription = mpGuiSet->CreateWidgetFrame(vPos + cVector3f(0,10,0), cVector2f(420,345), false, mpWindow, false, true);
	mpLDesc = mpGuiSet->CreateWidgetLabel(0, pFDescription->GetSize()-cVector2f(20,10), _W(""), pFDescription);
	mpLDesc->SetWordWrap(true);

	mvButtons.clear();

	tWStringVec vLabels;
	vLabels.push_back(kTranslate("MainMenu","Continue"));
	vLabels.push_back(kTranslate("CustomStory","Start"));
	vLabels.push_back(kTranslate("MainMenu","Load Game"));
	vLabels.push_back(kTranslate("Global","Cancel"));

	float fButtonWidth = 0;
	cWidgetButton* pButton = mpGuiSet->CreateWidgetButton(0,cVector2f(fButtonWidth,30),_W(""), mpWindow);

	//////////////////////////////////////////////////////////////
	// Get longest label string and set button width accordingly
	for(int i=0;i<(int)vLabels.size();++i)
	{
		const tWString& sLabel = vLabels[i];
		float fLabelLength = pButton->GetDefaultFontType()->GetLength(pButton->GetDefaultFontSize(), 
																		sLabel.c_str());

		if(fButtonWidth < fLabelLength)
			fButtonWidth = fLabelLength;
	}
	
	//////////////////////////
	//Buttons
	fButtonWidth += 20.0f;
	float fButtonHeight = 30.0f;
	float fButtonSepp = 3;

	bool bSaveGameExists = gpBase->mpSaveHandler->SaveFileExists();

	vPos.x = mpWindow->GetSize().x - fButtonWidth-fButtonSepp-5;
	vPos.y = mpWindow->GetSize().y*0.5f - 25 - 10;

	//Continue
	pButton->SetPosition(vPos);
	pButton->SetSize(cVector2f(fButtonWidth, fButtonHeight));
	pButton->SetText(vLabels[0]);
	pButton->AddCallback(eGuiMessage_ButtonPressed,this, kGuiCallback(PressContinue));

	mvButtons.push_back(pButton);
	
	vPos.y += fButtonHeight + fButtonSepp*2;

	//Start
	pButton  = mpGuiSet->CreateWidgetButton(vPos,cVector2f(fButtonWidth,fButtonHeight),vLabels[1],mpWindow);
	pButton->AddCallback(eGuiMessage_ButtonPressed,this, kGuiCallback(PressStart));

	mvButtons.push_back(pButton);

	vPos.y += fButtonHeight + fButtonSepp*2;

	//Load game
	pButton  = mpGuiSet->CreateWidgetButton(vPos,cVector2f(fButtonWidth,fButtonHeight),vLabels[2],mpWindow);
	pButton->AddCallback(eGuiMessage_ButtonPressed,this, kGuiCallback(PressLoadGame));

	mvButtons.push_back(pButton);

	vPos.y += fButtonHeight + fButtonSepp*2;

	//Back
	pButton  = mpGuiSet->CreateWidgetButton(vPos,cVector2f(fButtonWidth,fButtonHeight),vLabels[3],mpWindow);
	pButton->AddCallback(eGuiMessage_ButtonPressed,this, kGuiCallback(PressBack));

	mvButtons.push_back(pButton);
}

//-----------------------------------------------------------------------

void cLuxMainMenu_CustomStory::SetCurrentStory(cLuxCustomStorySettings* apStory)
{
	if(mpStory==apStory)
		return;

	if(apStory==NULL)
	{
		gpBase->SetCustomStory(NULL);
		return;
	}

	mpStory = apStory;
	mpStory->SetActive();

	tWString sBy = kTranslate("CustomStory", "By");
	tWString sName, sAuthor, sDescription;
		
	// Retrieve story name
	sName = mpStory->msName;
	if(sName==_W(""))
		sName = kTranslate("CustomStory", "NoName");

	// Retrieve author name
	sAuthor = mpStory->msAuthor;
	if(sAuthor==_W(""))
        sAuthor = kTranslate("CustomStory", "NoAuthor");

	// Retrieve description
	sDescription = kTranslate("CustomStoryMain", "Description");
	if(sDescription==_W(""))
		sDescription = kTranslate("CustomStory", "NoDescription");

	// Create picture
	if(mpStory->msImgFile!="")
	{
		cGuiGfxElement* pGfx = mpIPicture->GetImage();
		if(pGfx)
		{
			mpGui->DestroyGfx(pGfx);
			pGfx = NULL;
		}

		iTexture* pTex = gpBase->mpEngine->GetResources()->GetTextureManager()->Create2D(mpStory->msImgFile, false, eTextureType_Rect);
		if(pTex)
			pGfx = mpGui->CreateGfxTexture(pTex, true, eGuiMaterial_Alpha);

		mpIPicture->SetImage(pGfx);
	}
		

	mpWindow->SetText(sName);
	mpLAuthor->SetText(sBy + _W(" ") + sAuthor);
	mpLDesc->SetText(sDescription);

	////////////////////////////////////////////////////
	// Set up buttons (positioning and visibility)
	if(mvButtons.empty())
		return;

	float fButtonSep = 3.0f;
	bool bSaveFileExists = gpBase->mpSaveHandler->SaveFileExists();
	// A story with an InitCfgFile is a full conversion: it is relaunched
	// with the mod's own init config, so here only "Start" makes sense.
	// Its saves can only be continued from the conversion's own menu
	// once it is running.
	bool bIsConversion = (mpStory->msInitCfgFile != "");
	tBoolVec vButtonAffectedBySave;
	// Continue button
	vButtonAffectedBySave.push_back(true);
	// Start button
	vButtonAffectedBySave.push_back(false);
	// Load game button
	vButtonAffectedBySave.push_back(true);
	// Cancel button
	vButtonAffectedBySave.push_back(false);


	cVector3f vButtonPos = mvButtons[0]->GetLocalPosition();
	for(int i=0;i<(int)mvButtons.size();++i)
	{
        cWidgetButton* pButton = mvButtons[i];

		// If button is not affected by the presence of save files or there are save files, the button will be active
		bool bButtonActive = (vButtonAffectedBySave[i]==false || bSaveFileExists);

		// For a conversion only "Start" and "Back" are offered: Continue
		// (index 0) and Load Game (index 2) would load base-game saves
		// without relaunching the mod and break it.
		if(bIsConversion && (i==0 || i==2)) bButtonActive = false;

		pButton->SetEnabled(bButtonActive);
		pButton->SetVisible(bButtonActive);

		if(bButtonActive==false)
			continue;

		pButton->SetPosition(vButtonPos);

		vButtonPos.y += pButton->GetSize().y + fButtonSep*2;
	}
}


//-----------------------------------------------------------------------

//////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS
//////////////////////////////////////////////////////////////////////////

//-----------------------------------------------------------------------

void cLuxMainMenu_CustomStory::OnSetActive(bool abX)
{
}

//-----------------------------------------------------------------------

bool cLuxMainMenu_CustomStory::PressContinue(iWidget* apWidget, const cGuiMessageData& aData)
{
	gpBase->mpInputHandler->ChangeState(eLuxInputState_Game);

	if(gpBase->mpUserConfig==NULL)
	{
		gpBase->CreateProfile(gpBase->msDefaultProfileName);
		gpBase->SetProfile(gpBase->msDefaultProfileName);
		gpBase->InitUserConfig();
	}

	gpBase->mpEngine->GetUpdater()->SetContainer("Default");
	gpBase->mpEngine->GetUpdater()->BroadcastMessageToAll(eUpdateableMessage_Reset);

	gpBase->mpSaveHandler->AutoLoad(true);

	return true; 
}
kGuiCallbackDeclaredFuncEnd(cLuxMainMenu_CustomStory, PressContinue);

//-----------------------------------------------------------------------

bool cLuxMainMenu_CustomStory::PressStart(iWidget* apWidget, const cGuiMessageData& aData)
{
	//////////////////////////////////////////////////////
	// Create save folder if not already present
	tWString sProfileCustomSaveFolder = gpBase->msMainProfileSavePath + _W("custom");
	if(cPlatform::FolderExists(sProfileCustomSaveFolder)==false)
		cPlatform::CreateFolder(sProfileCustomSaveFolder);
	else
	{
		if(cPlatform::FolderExists(gpBase->msProfileSavePath)==false)
			cPlatform::CreateFolder(gpBase->msProfileSavePath);
	}

	gpBase->StartCustomStory();

	return true;
}
kGuiCallbackDeclaredFuncEnd(cLuxMainMenu_CustomStory, PressStart);

//-----------------------------------------------------------------------

bool cLuxMainMenu_CustomStory::PressLoadGame(iWidget* apWidget, const cGuiMessageData& aData)
{
	gpBase->mpMainMenu->SetWindowActive(eLuxMainMenuWindow_LoadGame);
	return true; 
}
kGuiCallbackDeclaredFuncEnd(cLuxMainMenu_CustomStory, PressLoadGame);

//-----------------------------------------------------------------------

bool cLuxMainMenu_CustomStory::PressBack(iWidget* apWidget, const cGuiMessageData& aData)
{
	SetCurrentStory(NULL);
	gpBase->mpMainMenu->SetWindowActive(eLuxMainMenuWindow_CustomStoryList);

	return true; 
}
kGuiCallbackDeclaredFuncEnd(cLuxMainMenu_CustomStory, PressBack);

//-----------------------------------------------------------------------

//////////////////////////////////////////////////////////////////////////
// CONSTRUCTORS
//////////////////////////////////////////////////////////////////////////

//-----------------------------------------------------------------------

cLuxMainMenu_CustomStoryList::cLuxMainMenu_CustomStoryList(cGuiSet *apGuiSet, cGuiSkin *apGuiSkin, cLuxMainMenu_CustomStory* apWindow) : iLuxMainMenuWindow(apGuiSet, apGuiSkin)
{
	mvWindowSize = cVector2f(600,440);

	mpStoryWindow = apWindow;
}

//-----------------------------------------------------------------------

cLuxMainMenu_CustomStoryList::~cLuxMainMenu_CustomStoryList()
{
}

//-----------------------------------------------------------------------

//////////////////////////////////////////////////////////////////////////
// PUBLIC METHODS
//////////////////////////////////////////////////////////////////////////

//-----------------------------------------------------------------------

void cLuxMainMenu_CustomStoryList::CreateGui()
{
	//////////////////////////
	//Window
	mpWindow = mpGuiSet->CreateWidgetWindow(eWidgetWindowButtonFlag_None,cVector3f(0,0,5),mvWindowSize,kTranslate("MainMenu","Custom Map"));
	mpWindow->AddCallback(eGuiMessage_OnUpdate, this, kGuiCallback(WindowOnUpdate));

	float fBorderSize = 15;
	cVector3f vPos = cVector3f(fBorderSize, 60+fBorderSize, 0.1f);

	//////////////////////////
	//Custom story list
	mpLBStories = mpGuiSet->CreateWidgetListBox(vPos+cVector3f(0,0,1), cVector2f((mvWindowSize.x-fBorderSize*2),300), mpWindow);
	mpLBStories->AddCallback(eGuiMessage_SelectionChange, this, kGuiCallback(SelectStory));
	mpLBStories->AddCallback(eGuiMessage_SelectionDoubleClick, this, kGuiCallback(PressOK));

	//////////////////////////
	//Buttons
	float fButtonWidth = 80;
	float fButtonSepp = 3;

	vPos.x = mpWindow->GetSize().x - fButtonWidth*2-fButtonSepp-5;
	vPos.y = mpWindow->GetSize().y - 25 - 10;

	//Start
	cWidgetButton* pButton  = mpGuiSet->CreateWidgetButton(vPos,cVector2f(fButtonWidth,30),kTranslate("Global","OK"),mpWindow);
	pButton->AddCallback(eGuiMessage_ButtonPressed,this, kGuiCallback(PressOK));

	//Cancel
	vPos.x += fButtonWidth + fButtonSepp;
	pButton = mpGuiSet->CreateWidgetButton(vPos,cVector2f(fButtonWidth,30),kTranslate("Global","Cancel"),mpWindow);
	pButton->AddCallback(eGuiMessage_ButtonPressed,this, kGuiCallback(PressCancel));
}

//-----------------------------------------------------------------------


void cLuxMainMenu_CustomStoryList::ExitPressed()
{
	if(mpGuiSet->PopUpIsActive()) return;

	gpBase->mpMainMenu->SetWindowActive(eLuxMainMenuWindow_LastEnum);
}

//-----------------------------------------------------------------------

//////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS
//////////////////////////////////////////////////////////////////////////

//-----------------------------------------------------------------------

void cLuxMainMenu_CustomStoryList::OnSetActive(bool abX)
{
	if(abX)
		PopulateStoryList();
	else
		ClearStoryList();
}

//-----------------------------------------------------------------------

static bool StoryItemSort(const std::pair<tWString,cLuxCustomStorySettings*>& aItemA,
						  const std::pair<tWString,cLuxCustomStorySettings*>& aItemB)
{
	return cString::ToLowerCaseW(aItemA.first) < cString::ToLowerCaseW(aItemB.first);
}

void cLuxMainMenu_CustomStoryList::PopulateStoryList()
{
	/////////////////////////////////////////////////
	// Clear list
	ClearStoryList();
	msetAddedStoryDirs.clear();

#ifdef USERDIR_RESOURCES
	PopulateUserDirStoryList();
#endif

	tWString sPath = cString::AddSlashAtEndW(cString::To16Char(gpBase->msCustomStoryPath));

	AddStoriesFromDir(sPath, _W(" [local]"));

	///////////////////////////////
	// Scan the mods dir for installed (e.g. Workshop) mods as well
	if(gpBase->mbShowLocalCustomStoriesOnly==false)
	{
		if(gpBase->msModsPath!="")
		{
			AddStoriesFromDir(cString::AddSlashAtEndW(cString::To16Char(gpBase->msModsPath)), _W(" [mod]"));
#ifdef USERDIR_RESOURCES
			AddStoriesFromDir(cString::AddSlashAtEndW(gpBase->msUserResourceDir + cString::To16Char(gpBase->msModsPath)), _W(" [mod]"));
#endif
		}

		///////////////////////////////
		// Scan Steam Workshop items
		if(gpBase->msWorkshopPath!="")
		{
			AddStoriesFromDir(cString::AddSlashAtEndW(cString::To16Char(gpBase->msWorkshopPath)), _W(" [workshop]"));
		}
		else
		{
			tWStringList lstSteamLibs;
			GetSteamLibraryDirs(lstSteamLibs);
			tString sAppDir = "/" + cString::ToString(klSteamWorkshopAppId) + "/";
			for(tWStringListIt it=lstSteamLibs.begin(); it!=lstSteamLibs.end(); ++it)
			{
				tWString sWsDir = cString::AddSlashAtEndW(*it) +
									_W("steamapps/workshop/content") + cString::To16Char(sAppDir);
				if(cPlatform::FolderExists(sWsDir))
					AddStoriesFromDir(sWsDir, _W(" [workshop]"));
			}
		}
	}

	///////////////////////////////
	//Sort all gathered stories alphabetically and add them to the listbox
	std::stable_sort(mvPendingStoryItems.begin(), mvPendingStoryItems.end(), StoryItemSort);

	for(size_t i=0; i<mvPendingStoryItems.size(); ++i)
	{
		cWidgetItem* pItem = mpLBStories->AddItem(mvPendingStoryItems[i].first);
		pItem->SetUserData(mvPendingStoryItems[i].second);
	}
	mvPendingStoryItems.clear();
}

//-----------------------------------------------------------------------

void cLuxMainMenu_CustomStoryList::AddStoriesFromDir(const tWString& asPath, const tWString& asLabelSuffix)
{
	tWString sPath = cString::AddSlashAtEndW(asPath);

	tWStringList lstStoryDirs;
	cPlatform::FindFoldersInDir(lstStoryDirs, sPath, false);

	//////////////////////////////////////////////////////////////////////
	// Try to create a story using every dir under the story dir
	// the CreateFromPath method will take care of checking it is a valid entry
	tWStringListIt it = lstStoryDirs.begin();
	for(;it!=lstStoryDirs.end();++it)
	{
		const tWString& sStoryPath = sPath + *it;

		/////////////////////////////////////////////////////////////
		// Skip folders that were already added through another dir
		// (e.g. several Steam library roots being symlinks to the
		// same folder, or a story present in several scanned dirs)
		tWString sStoryKey = GetCanonicalFolderKey(sStoryPath);
		if(msetAddedStoryDirs.count(sStoryKey)>0)
			continue;
		msetAddedStoryDirs.insert(sStoryKey);

		cLuxCustomStorySettings* pStory = hplNew(cLuxCustomStorySettings,());

		if(pStory->CreateFromPath(sStoryPath))
		{
			mvPendingStoryItems.push_back(std::make_pair(pStory->msName + asLabelSuffix, pStory));
		}
		else
			hplDelete(pStory);
	}
}

//-----------------------------------------------------------------------

#ifdef USERDIR_RESOURCES
void cLuxMainMenu_CustomStoryList::PopulateUserDirStoryList()
{
	tWString sPath = cString::AddSlashAtEndW(gpBase->msUserResourceDir + cString::To16Char(gpBase->msCustomStoryPath));

	AddStoriesFromDir(sPath, _W(" [local]"));
}
#endif


//-----------------------------------------------------------------------

void cLuxMainMenu_CustomStoryList::ClearStoryList()
{
	for(int i=0;i<mpLBStories->GetItemNum();++i)
	{
		cWidgetItem* pItem = mpLBStories->GetItem(i);

		cLuxCustomStorySettings* pStory = (cLuxCustomStorySettings*)pItem->GetUserData();
		hplDelete(pStory);
	}

	mpLBStories->ClearItems();

	for(size_t i=0; i<mvPendingStoryItems.size(); ++i)
		hplDelete(mvPendingStoryItems[i].second);
	mvPendingStoryItems.clear();
}

//-----------------------------------------------------------------------

void cLuxMainMenu_CustomStoryList::LoadStory(int alIdx)
{
	/*cWidgetItem* pItem = mpLBStories->GetItem(alIdx);
	if(pItem==NULL)
		return;

	gpBase->mpInputHandler->ChangeState(eLuxInputState_Game);

	gpBase->mpEngine->GetUpdater()->SetContainer("Default");
	gpBase->mpEngine->GetUpdater()->BroadcastMessageToAll(eUpdateableMessage_Reset);

	gpBase->mpProgressLogHandler->CreateAndResetLogFile();

	ExitCallback(NULL, cGuiMessageData(0));

	gpBase->StartGame("", "", "");
	*/
}

//-----------------------------------------------------------------------

bool cLuxMainMenu_CustomStoryList::WindowOnUpdate(iWidget* apWidget, const cGuiMessageData& aData)
{
	return true; 
}
kGuiCallbackDeclaredFuncEnd(cLuxMainMenu_CustomStoryList, WindowOnUpdate);

//-----------------------------------------------------------------------

bool cLuxMainMenu_CustomStoryList::SelectStory(iWidget* apWidget, const cGuiMessageData& aData)
{
	return true; 
}
kGuiCallbackDeclaredFuncEnd(cLuxMainMenu_CustomStoryList, SelectStory);

//-----------------------------------------------------------------------

bool cLuxMainMenu_CustomStoryList::PressOK(iWidget* apWidget, const cGuiMessageData& aData)
{
	/////////////////////////////////////////////////////////////
	// Check if the list has a valid selection, and warn if not
	if(mpLBStories->GetSelectedItem()<0)
		mpGuiSet->CreatePopUpMessageBox(kTranslate("Global", "Warning"), 
										kTranslate("CustomStory", "NoValidStory"), 
										kTranslate("Global","OK"), _W(""), 
										NULL, NULL);
	else
		/*mpGuiSet->CreatePopUpMessageBox(kTranslate("Global", "Warning"), 
										kTranslate("CustomStory", "StartCustomQuestion"), 
										kTranslate("Global","OK"), kTranslate("Global","Cancel"), 
										this, kGuiCallback(LoadStoryCallback));
										*/

	{
		cWidgetItem* pItem = mpLBStories->GetItem(mpLBStories->GetSelectedItem());
		cLuxCustomStorySettings* pStory = (cLuxCustomStorySettings*)pItem->GetUserData();
		mpStoryWindow->SetCurrentStory(pStory);

		gpBase->mpMainMenu->SetWindowActive(eLuxMainMenuWindow_CustomStory);
	}

	return true; 
}
kGuiCallbackDeclaredFuncEnd(cLuxMainMenu_CustomStoryList, PressOK);

//-----------------------------------------------------------------------

bool cLuxMainMenu_CustomStoryList::PressCancel(iWidget* apWidget, const cGuiMessageData& aData)
{
	ExitCallback(NULL, cGuiMessageData(0));
	return true; 
}
kGuiCallbackDeclaredFuncEnd(cLuxMainMenu_CustomStoryList, PressCancel);

//-----------------------------------------------------------------------

bool cLuxMainMenu_CustomStoryList::LoadStoryCallback(iWidget* apWidget, const cGuiMessageData& aData)
{
	bool bOkPressed = aData.mlVal==0? true : false;
	if(bOkPressed==false)
		return true;

	LoadStory(mpLBStories->GetSelectedItem());

	return true; 
}
kGuiCallbackDeclaredFuncEnd(cLuxMainMenu_CustomStoryList, LoadStoryCallback);

//-----------------------------------------------------------------------

bool cLuxMainMenu_CustomStoryList::ExitCallback(iWidget* apWidget, const cGuiMessageData& aData)
{
	bool bOkPressed = aData.mlVal==0? true : false;
	if(bOkPressed==false)
	{
		gpBase->SetCustomStory(NULL);
		return true;
	}

	gpBase->mpMainMenu->SetWindowActive(eLuxMainMenuWindow_LastEnum);

	return true; 
}
kGuiCallbackDeclaredFuncEnd(cLuxMainMenu_CustomStoryList, ExitCallback);

//-----------------------------------------------------------------------
