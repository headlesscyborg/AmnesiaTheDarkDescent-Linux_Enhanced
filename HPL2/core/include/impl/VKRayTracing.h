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

#ifndef HPL_RAYTRACING_VK_H
#define HPL_RAYTRACING_VK_H

// Hardware ray tracing support for the Vulkan backend. Renderer driven: the
// renderer queues the frame's opaque scene geometry with AddInstance after
// BeginScene, a top level acceleration structure is built lazily on the first
// effect request, and ray query passes (ambient occlusion, shadows and
// reflections) render into engine render targets.

#include <vulkan/vulkan.h>
#include <map>
#include <vector>

#include "math/MathTypes.h"
#include "impl/LowLevelGraphicsVK.h"

namespace hpl {

	class cLowLevelGraphicsVK;
	class cVertexBufferVK;
	class cFrameBufferVK;
	class iFrameBuffer;
	class iVertexBuffer;
	class iTexture;

	//-------------------------------------------------

	class cVKRayTracing
	{
	public:
		cVKRayTracing(cLowLevelGraphicsVK *apGfx);
		~cVKRayTracing();

		bool Init();
		void Destroy();
		bool IsReady(){ return mbReady; }

		// Per frame bookkeeping
		void OnBeginFrame();
		void OnVertexBufferDestroyed(cVertexBufferVK *apVB);

		// Starts scene collection for the frame's main view. afFarPlane is the
		// frustum far plane the gbuffer linear depth is normalized by.
		void BeginScene(const cMatrixf &aViewMtx, const cMatrixf &aProjMtx, float afFarPlane);
		// Queues world space opaque geometry. NULL matrix = identity.
		void AddInstance(iVertexBuffer *apVB, const cMatrixf *apWorldMtx, bool abShadowCaster);

		// Ambient occlusion. Renders into apTarget's first color attachment.
		// apNormalTex/apDepthTex are the gbuffer normal and depth textures at
		// full scene resolution; avTargetSize is the size of apTarget.
		bool RenderAO(	iFrameBuffer *apTarget, iTexture *apNormalTex, iTexture *apDepthTex,
						const cVector2l &avTargetSize, float afRadius, float afIntensity, int alRays);

		// Shadow mask for one light. The target is cleared to 1 (lit) and the
		// mask is computed only inside aClipRect (top-left screen coords, like
		// the engine scissor rects). afLightRadius is the light's influence
		// radius; rays go to random points on a sphere of afSourceRadius
		// around avLightPosWorld. Output is the visible fraction in [0,1].
		bool RenderShadowMask(	iFrameBuffer *apTarget, iTexture *apNormalTex, iTexture *apDepthTex,
								const cVector2l &avTargetSize, const cRect2l &aClipRect,
								const cVector3f &avLightPosWorld, float afLightRadius,
								float afSourceRadius, int alRays);

		// Hybrid reflections. Traces world space reflection rays, projects
		// hits back into the current view and shades them with the copied
		// scene color texture; the result is added into apTarget.
		// apSpecTex is unused (spec lives in the gbuffer alpha channels).
		bool RenderReflections(	iFrameBuffer *apTarget, iTexture *apNormalTex, iTexture *apDepthTex,
								iTexture *apSpecTex, iTexture *apSceneColorTex,
								const cVector2l &avTargetSize, float afIntensity,
								float afMaxDistance, int alRays);

	private:
		struct cBlas
		{
			VkAccelerationStructureKHR mAS = VK_NULL_HANDLE;
			VkBuffer mBuffer = VK_NULL_HANDLE;
			VkDeviceMemory mMemory = VK_NULL_HANDLE;
			uint64_t mlSerial = 0;			// cVertexBufferVK::mlUploadSerial used to build it
			VkBuffer mSrcBuffer = VK_NULL_HANDLE;	// source VB version used to build it
		};

		struct cRTInstance
		{
			cVertexBufferVK *mpVB;
			cMatrixf mMtx;
			bool mbShadowCaster;
		};

		struct cTlasSlot
		{
			VkAccelerationStructureKHR mAS = VK_NULL_HANDLE;
			VkBuffer mBuffer = VK_NULL_HANDLE;
			VkDeviceMemory mMemory = VK_NULL_HANDLE;
			VkDeviceSize mlSize = 0;
			VkBuffer mInstBuffer = VK_NULL_HANDLE;
			VkDeviceMemory mInstMemory = VK_NULL_HANDLE;
			void *mpInstMapped = NULL;
			VkDeviceSize mlInstSize = 0;
			VkBuffer mScratch = VK_NULL_HANDLE;
			VkDeviceMemory mScratchMem = VK_NULL_HANDLE;
			VkDeviceSize mlScratchSize = 0;
		};

		bool CreatePipelines();
		VkPipeline MakePassPipeline(VkShaderModule aFrag, VkPipelineLayout aLayout,
									VkFormat aColorFormat, bool abAdditive);
		VkDeviceAddress GetBufferAddress(VkBuffer aBuffer);

		cBlas* GetOrBuildBlas(cVertexBufferVK *apVB);
		void DestroyBlas(cVertexBufferVK *apVB, cBlas &aBlas, bool abDefer);
		bool EnsureScratch(cTlasSlot &aSlot, VkDeviceSize alSize);
		bool EnsureTlasBuffer(cTlasSlot &aSlot, VkDeviceSize alSize);
		bool EnsureInstanceBuffer(cTlasSlot &aSlot, VkDeviceSize alSize);
		// Builds mTLAS from mvInstances once per scene; mTLAS stays 0 when the
		// scene has no geometry.
		bool EnsureTLAS();
		// Clears a framebuffer's first color attachment to white without a
		// render pass (used when there is no TLAS to trace against).
		void ClearTargetWhite(iFrameBuffer *apTarget);

		cLowLevelGraphicsVK *mpGfx;
		bool mbReady;

		// Function pointers (device extension functions)
		PFN_vkGetBufferDeviceAddress pfnGetBufferDeviceAddress;
		PFN_vkCreateAccelerationStructureKHR pfnCreateAS;
		PFN_vkDestroyAccelerationStructureKHR pfnDestroyAS;
		PFN_vkGetAccelerationStructureBuildSizesKHR pfnGetASBuildSizes;
		PFN_vkCmdBuildAccelerationStructuresKHR pfnCmdBuildAS;
		PFN_vkGetAccelerationStructureDeviceAddressKHR pfnGetASDeviceAddress;

		// Static resources. The set/pipeline layout is shared by all ray
		// query passes (TLAS + gbuffer depth + normal, 128B push constants).
		VkDescriptorSetLayout mAOSetLayout;
		VkPipelineLayout mAOPipelineLayout;
		VkPipeline mAOPipeline;
		VkFormat mAOTargetFormat;
		VkPipeline mShadowPipeline;
		VkFormat mShadowTargetFormat;
		VkDescriptorSetLayout mReflSetLayout;	// TLAS + depth + normal + scene color
		VkPipelineLayout mReflPipelineLayout;
		VkPipeline mReflPipeline;
		VkFormat mReflTargetFormat;
		VkSampler mSampler;

		// Scene collection state (reset by BeginScene)
		bool mbTlasDirty;
		cMatrixf mInvViewMtx;
		float mfFarPlane;
		float mfInvProjX;			// 1 / proj[0][0]
		float mfInvProjY;			// 1 / proj[1][1]
		std::vector<cRTInstance> mvInstances;
		VkAccelerationStructureKHR mTLAS;

		std::map<cVertexBufferVK*, cBlas> m_mapBlas;
		cTlasSlot mvTlas[2];
	};

	//-------------------------------------------------
};
#endif // HPL_RAYTRACING_VK_H
