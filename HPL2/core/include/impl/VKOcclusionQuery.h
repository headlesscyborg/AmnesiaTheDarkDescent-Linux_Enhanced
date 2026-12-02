/*
 * Copyright © 2009-2020 Frictional Games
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

#ifndef HPL_VK_OCCLUSION_QUERY_H
#define HPL_VK_OCCLUSION_QUERY_H

#include "graphics/OcclusionQuery.h"
#include "impl/LowLevelGraphicsVK.h"

namespace hpl {

	//-----------------------------------------------

	// Occlusion query backed by a slot in the renderer's VkQueryPool. A slot is
	// owned for the lifetime of the object; Begin() records a reset+begin into
	// the current command buffer. Results are read from the host and become
	// available once the commands they were recorded into have been submitted
	// (tracked via the frame serial).
	class cVKOcclusionQuery : public iOcclusionQuery
	{
	public:
		cVKOcclusionQuery(cLowLevelGraphicsVK *apGfx)
		{
			mpGfx = apGfx;
			mlSlot = 0xFFFFFFFF;
			mlSerial = 0;
			mlSamples = 0;
			mbResultValid = false;
			mbOpen = false;
		}
		~cVKOcclusionQuery()
		{
			for(size_t i=0; i<mpGfx->mvOpenQueries.size(); ++i)
				if(mpGfx->mvOpenQueries[i]==mlSlot) { mpGfx->mvOpenQueries.erase(mpGfx->mvOpenQueries.begin()+i); break; }
			if(mlSlot != 0xFFFFFFFF) mpGfx->FreeQuerySlot(mlSlot);
		}

		void Begin()
		{
			mbResultValid = false;
			mlSerial = 0;
			if(mlSlot == 0xFFFFFFFF) mlSlot = mpGfx->AllocQuerySlot();
			if(mlSlot == 0xFFFFFFFF) { mbOpen = false; return; }	//Pool exhausted, query reports "visible"

			mpGfx->EndRendering();	//vkCmdResetQueryPool may not be used inside a render pass
			vkCmdResetQueryPool(mpGfx->mCmd, mpGfx->mQueryPool, mlSlot, 1);
			//Reopen the render pass so the query's begin/end scope is inside it
			mpGfx->BeginRenderingIfNeeded();
			if(mpGfx->mbRenderingActive==false) { mbOpen = false; return; }
			vkCmdBeginQuery(mpGfx->mCmd, mpGfx->mQueryPool, mlSlot, 0);
			mpGfx->mvOpenQueries.push_back(mlSlot);
			mbOpen = true;
			mlSerial = mpGfx->GetFrameSerial();
		}
		void End()
		{
			if(mbOpen==false) return;
			//Drop ourselves from the open list. If the owning render pass is
			//still active we end the query here; otherwise EndRendering()
			//already emitted vkCmdEndQuery for us (calling it now would be
			//outside a render pass, which is invalid for occlusion queries).
			for(size_t i=0; i<mpGfx->mvOpenQueries.size(); ++i)
			{
				if(mpGfx->mvOpenQueries[i]==mlSlot)
				{
					mpGfx->mvOpenQueries.erase(mpGfx->mvOpenQueries.begin()+i);
					if(mpGfx->mbRenderingActive)
						vkCmdEndQuery(mpGfx->mCmd, mpGfx->mQueryPool, mlSlot);
					break;
				}
			}
			mbOpen = false;
		}
		bool FetchResults()
		{
			if(mlSlot == 0xFFFFFFFF) { mlSamples = 10000; mbResultValid = true; return true; }
			if(mlSerial == 0) { mlSamples = 10000; mbResultValid = true; return true; }	//Never issued, report "visible"
			if(mlSerial > mpGfx->GetCompletedSerial())
			{
				//Work containing the query either still waits to be submitted
				//(submit it without blocking) or is already in flight (poll it).
				if(mlSerial <= mpGfx->GetInFlightSerial())
					mpGfx->PollMidFrame();
				else
					mpGfx->SubmitWork();
				if(mlSerial > mpGfx->GetCompletedSerial()) return false;
			}

			uint64_t lCount = 0;
			VkResult res = vkGetQueryPoolResults(mpGfx->mDevice, mpGfx->mQueryPool, mlSlot, 1,
											   sizeof(lCount), &lCount, sizeof(uint64_t),
											   VK_QUERY_RESULT_64_BIT);
			if(res == VK_NOT_READY) return false;
			mlSamples = res == VK_SUCCESS ? lCount : 10000;
			mbResultValid = true;
			return true;
		}
		unsigned int GetSampleCount()
		{
			if(mbResultValid==false)
			{
				//The engine expects this to block like glGetQueryObject did, so
				//submit any recorded work and wait for the result.
				if(mlSerial && mlSerial > mpGfx->GetCompletedSerial())
					mpGfx->SubmitAndWait();
				if(mlSerial == 0)
				{
					mlSamples = 10000;
				}
				else
				{
					uint64_t lCount = 0;
					VkResult res = vkGetQueryPoolResults(mpGfx->mDevice, mpGfx->mQueryPool, mlSlot, 1,
													   sizeof(lCount), &lCount, sizeof(uint64_t),
													   VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
					mlSamples = res == VK_SUCCESS ? lCount : 10000;
				}
				mbResultValid = true;
			}
			return (unsigned int)mlSamples;
		}

	private:
		cLowLevelGraphicsVK *mpGfx;
		uint32_t mlSlot;
		uint64_t mlSerial;
		uint64_t mlSamples;
		bool mbResultValid;
		bool mbOpen;
	};

	//-----------------------------------------------

};
#endif // HPL_VK_OCCLUSION_QUERY_H
