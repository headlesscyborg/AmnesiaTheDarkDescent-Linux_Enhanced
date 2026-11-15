/*
 * Copyright © 2009-2020 Frictional Games
 * Created 2026 for the unofficial Linux fork - see README.md
 * 
 * This file is part of Amnesia: The Dark Descent.
 * 
 * Amnesia: The Dark Descent is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version. 
 *
 * Amnesia: The Dark Descent is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 * 
 * You should have received a copy of the GNU General Public License
 * along with Amnesia: The Dark Descent.  If not, see <https://www.gnu.org/licenses/>.
 */

#include "LuxScreenImageHandler.h"

#include "LuxBase.h"

//----------------------------------------------

cLuxScreenImageHandler::cLuxScreenImageHandler() : iLuxUpdateable("LuxScreenImageHandler")
{
	mpScreenImage = NULL;
	mfAlpha = 0;
	mfTimer = 0;
	mfDuration = 0;
	mfFadeIn = 0;
	mfFadeOut = 0;
	mbActive = false;
}

cLuxScreenImageHandler::~cLuxScreenImageHandler()
{
	FreeImage();
}

//----------------------------------------------

void cLuxScreenImageHandler::OnStart()
{
}

//----------------------------------------------

void cLuxScreenImageHandler::Update(float afTimeStep)
{
	if(mbActive==false)
		return;

	mfTimer += afTimeStep;

	//////////////////////////////
	// Compute the alpha for the current fade phase
	float fAlpha = 1;
	if(mfFadeIn > 0 && mfTimer < mfFadeIn)
		fAlpha = mfTimer / mfFadeIn;

	if(mfDuration > 0)
	{
		float fFadeOutStart = mfFadeIn + mfDuration;
		if(mfTimer >= fFadeOutStart)
		{
			if(mfFadeOut > 0)
				fAlpha = 1 - (mfTimer - fFadeOutStart) / mfFadeOut;
			else
				fAlpha = 0;
		}
	}

	mfAlpha = cMath::Clamp(fAlpha, 0.0f, 1.0f);

	//////////////////////////////
	// Image has fully faded out, remove it
	if(mfDuration > 0 && mfTimer > mfFadeIn + mfDuration + mfFadeOut)
	{
		Reset();
	}
}

//----------------------------------------------

void cLuxScreenImageHandler::OnDraw(float afFrameTime)
{
	if(mbActive==false || mpScreenImage==NULL || mfAlpha<=0)
		return;

	gpBase->mpGameHudSet->DrawGfx(mpScreenImage, mvPos, mvSize, cColor(1,1,1,mfAlpha));
}

//----------------------------------------------

void cLuxScreenImageHandler::Reset()
{
	FreeImage();
	mbActive = false;
	mfAlpha = 0;
	mfTimer = 0;
}

//----------------------------------------------

void cLuxScreenImageHandler::ShowImage(const tString &asFileName, float afX, float afY, float afScale,
										bool abUseRelativeCoordinates, float afDuration, float afFadeIn, float afFadeOut)
{
	FreeImage();

	if(asFileName == "")
	{
		mbActive = false;
		return;
	}

	mpScreenImage = gpBase->mpEngine->GetGui()->CreateGfxImage(asFileName, eGuiMaterial_Alpha);
	if(mpScreenImage==NULL)
	{
		mbActive = false;
		return;
	}

	//////////////////////////////
	// Resolve size, keeping the aspect ratio of the source image
	const cVector2f &vVirtualSize = gpBase->mpGameHudSet->GetVirtualSize();
	cVector2f vImageSize = mpScreenImage->GetImageSize();

	float fWidth;
	if(afScale > 0)
		fWidth = afScale * (abUseRelativeCoordinates ? vVirtualSize.x : 1.0f);
	else
		fWidth = vImageSize.x;

	if(vImageSize.x > 0)
		mvSize = cVector2f(fWidth, fWidth * vImageSize.y / vImageSize.x);
	else
		mvSize = cVector2f(fWidth, fWidth);

	//////////////////////////////
	// Resolve position
	if(abUseRelativeCoordinates)
		mvPos = cVector3f(afX * vVirtualSize.x, afY * vVirtualSize.y, 0);
	else
		mvPos = cVector3f(afX, afY, 0);

	mfAlpha = afFadeIn > 0 ? 0 : 1;
	mfTimer = 0;
	mfDuration = afDuration;
	mfFadeIn = afFadeIn;
	mfFadeOut = afFadeOut;
	mbActive = true;
}

//----------------------------------------------

void cLuxScreenImageHandler::FreeImage()
{
	if(mpScreenImage)
	{
		gpBase->mpEngine->GetGui()->DestroyGfx(mpScreenImage);
		mpScreenImage = NULL;
	}
}

//----------------------------------------------
