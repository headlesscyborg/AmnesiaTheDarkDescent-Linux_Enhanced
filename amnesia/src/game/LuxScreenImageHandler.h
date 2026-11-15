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

#ifndef LUX_SCREEN_IMAGE_HANDLER_H
#define LUX_SCREEN_IMAGE_HANDLER_H

//----------------------------------------------

#include "LuxBase.h"

//----------------------------------------

/**
 * Handles ShowScreenImage() script calls: displays an image file directly
 * on the screen for a set amount of time with fade in/out.
 */
class cLuxScreenImageHandler : public iLuxUpdateable
{
public:
	cLuxScreenImageHandler();
	~cLuxScreenImageHandler();

	void OnStart();
	void Update(float afTimeStep);
	void OnDraw(float afFrameTime);
	void Reset();

	/**
	 * Shows an image on the screen.
	 * \param asFileName image file (.jpg, .png, .tga, .dds), "" hides the current image
	 * \param afX X position of the image top left corner
	 * \param afY Y position of the image top left corner
	 * \param afScale width of the image in pixels, or original size if negative
	 * \param abUseRelativeCoordinates if true, afX/afY/afScale are fractions of the screen size
	 * \param afDuration time in seconds the image is shown, <=0 shows until replaced
	 * \param afFadeIn fade in time in seconds
	 * \param afFadeOut fade out time in seconds
	 */
	void ShowImage(const tString &asFileName, float afX, float afY, float afScale,
					bool abUseRelativeCoordinates, float afDuration, float afFadeIn, float afFadeOut);

private:
	void FreeImage();

	cGuiGfxElement *mpScreenImage;
	cVector3f mvPos;
	cVector2f mvSize;

	float mfAlpha;
	float mfTimer;
	float mfDuration;
	float mfFadeIn;
	float mfFadeOut;
	bool mbActive;
};

//----------------------------------------

#endif // LUX_SCREEN_IMAGE_HANDLER_H
