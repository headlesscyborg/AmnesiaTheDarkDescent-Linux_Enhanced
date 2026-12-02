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

// Vulkan implementation of the HPL2 low level graphics: setup, resources,
// frame handling and presentation. State handling and drawing is in
// LowLevelGraphicsVK_Draw.cpp.
//
// The default frame buffer is an offscreen image stored in the same
// bottom-up row order OpenGL uses. This keeps viewport, scissor, read back and
// render-to-texture conventions identical to the GL renderer; the image is
// flipped when it is blitted to the swapchain.

#include "impl/LowLevelGraphicsVK.h"

#include "impl/VKTexture.h"
#include "impl/VKVertexBuffer.h"
#include "impl/VKFrameBuffer.h"
#include "impl/VKGpuProgram.h"
#include "impl/VKOcclusionQuery.h"
#include "impl/VKRayTracing.h"
#include "impl/SDLFontData.h"

#include "system/LowLevelSystem.h"
#include "system/Platform.h"
#include "graphics/Bitmap.h"
#include "math/Math.h"

#include "SDL2/SDL_vulkan.h"
#include <shaderc/shaderc.h>

#include <cstring>
#include <cstdlib>
#include <algorithm>

namespace hpl {

	//////////////////////////////////////////////////////////////////////////
	// HELPERS
	//////////////////////////////////////////////////////////////////////////

	//-----------------------------------------------------------------------

	static const VkDeviceSize kTransientChunkSize = 16*1024*1024;
	static const VkDeviceSize kTransientKeepSize = 64*1024*1024;
	static const uint32_t kMaxQuerySlots = 2048;

	static_assert(sizeof(cVKPipelineKey) == 72, "cVKPipelineKey must not contain implicit padding");

	static bool CheckVK(VkResult aResult, const char *asWhat)
	{
		if(aResult == VK_SUCCESS) return true;
		Error("Vulkan: %s failed (VkResult %d)\n", asWhat, (int)aResult);
		return false;
	}

	static VkImageAspectFlags GetAspectFromFormat(VkFormat aFormat)
	{
		switch(aFormat)
		{
		case VK_FORMAT_D16_UNORM:
		case VK_FORMAT_X8_D24_UNORM_PACK32:
		case VK_FORMAT_D32_SFLOAT:
			return VK_IMAGE_ASPECT_DEPTH_BIT;
		case VK_FORMAT_D16_UNORM_S8_UINT:
		case VK_FORMAT_D24_UNORM_S8_UINT:
		case VK_FORMAT_D32_SFLOAT_S8_UINT:
			return VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
		case VK_FORMAT_S8_UINT:
			return VK_IMAGE_ASPECT_STENCIL_BIT;
		default:
			return VK_IMAGE_ASPECT_COLOR_BIT;
		}
	}

	//-----------------------------------------------------------------------

	bool cVKSamplerKey::operator<(const cVKSamplerKey& aB) const
	{
		return memcmp(this, &aB, sizeof(cVKSamplerKey)) < 0;
	}

	cVKPipelineKey::cVKPipelineKey()
	{
		memset(this, 0, sizeof(cVKPipelineKey));
	}

	bool cVKPipelineKey::operator<(const cVKPipelineKey& aB) const
	{
		return memcmp(this, &aB, sizeof(cVKPipelineKey)) < 0;
	}

	cVKVertexInput::cVKVertexInput()
	{
		for(int i=0; i<eVKAttrib_LastEnum; ++i)
		{
			mvFormat[i] = eVKAttribFormat_None;
			mvStride[i] = 0;
			mvBuffer[i] = VK_NULL_HANDLE;
			mvOffset[i] = 0;
		}
	}

	void cVKVertexInput::Set(eVKAttrib aLoc, eVKAttribFormat aFmt, VkBuffer aBuffer, VkDeviceSize alOffset, uint32_t alStride)
	{
		mvFormat[aLoc] = (uint8_t)aFmt;
		mvBuffer[aLoc] = aBuffer;
		mvOffset[aLoc] = alOffset;
		mvStride[aLoc] = (uint16_t)alStride;
	}

	//-----------------------------------------------------------------------

	eVKAttrib GetVKAttribFromVertexElement(eVertexBufferElement aElement)
	{
		switch(aElement)
		{
		case eVertexBufferElement_Normal:			return eVKAttrib_Normal;
		case eVertexBufferElement_Position:			return eVKAttrib_Position;
		case eVertexBufferElement_Color0:			return eVKAttrib_Color0;
		case eVertexBufferElement_Color1:			return eVKAttrib_Color1;
		case eVertexBufferElement_Texture1Tangent:	return eVKAttrib_Tex1;
		case eVertexBufferElement_Texture0:			return eVKAttrib_Tex0;
		case eVertexBufferElement_Texture1:			return eVKAttrib_Tex1;
		case eVertexBufferElement_Texture2:			return eVKAttrib_Tex2;
		case eVertexBufferElement_Texture3:			return eVKAttrib_Tex3;
		case eVertexBufferElement_Texture4:			return eVKAttrib_Tex4;
		default:									return eVKAttrib_LastEnum;
		}
	}

	VkFormat GetVKAttribVkFormat(eVKAttribFormat aFormat)
	{
		switch(aFormat)
		{
		case eVKAttribFormat_Float1:		return VK_FORMAT_R32_SFLOAT;
		case eVKAttribFormat_Float2:		return VK_FORMAT_R32G32_SFLOAT;
		case eVKAttribFormat_Float3:		return VK_FORMAT_R32G32B32_SFLOAT;
		case eVKAttribFormat_Float4:		return VK_FORMAT_R32G32B32A32_SFLOAT;
		case eVKAttribFormat_UByte4Norm:	return VK_FORMAT_R8G8B8A8_UNORM;
		case eVKAttribFormat_Int4:			return VK_FORMAT_R32G32B32A32_SINT;
		default:							return VK_FORMAT_UNDEFINED;
		}
	}

	//////////////////////////////////////////////////////////////////////////
	// CONSTRUCTORS
	//////////////////////////////////////////////////////////////////////////

	//-----------------------------------------------------------------------

	cLowLevelGraphicsVK::cLowLevelGraphicsVK()
	{
		mpWindow = NULL;
		mlMultisampling = 0;
		mlDisplay = 0;
		mlBpp = 32;
		mbFullscreen = false;
		mbGrab = false;
		mbVsync = false;
		mbAdaptiveVsync = false;
		mfGammaCorrection = 1.0f;
		mGpuProgramFormat = eGpuProgramFormat_GLSL;
		mbInitHasBeenRun = false;

		mInstance = VK_NULL_HANDLE;
		mSurface = VK_NULL_HANDLE;
		mPhysicalDevice = VK_NULL_HANDLE;
		mDevice = VK_NULL_HANDLE;
		mQueue = VK_NULL_HANDLE;
		mlQueueFamily = 0;
		mDepthStencilFormat = VK_FORMAT_UNDEFINED;
		mpCmdPushDescriptorSet = NULL;

		mSwapchain = VK_NULL_HANDLE;
		mSwapchainFormat = VK_FORMAT_UNDEFINED;
		mSwapchainExtent.width = 0;
		mSwapchainExtent.height = 0;
		mbSwapchainDirty = false;
		mbSwapchainTransferSrc = false;

		mlCurrentFrame = 0;
		mCmd = VK_NULL_HANDLE;
		mlFrameSerial = 0;
		mlCompletedSerial = 0;
		mlTransientUsedSinceSubmit = 0;

		mDescriptorSetLayout = VK_NULL_HANDLE;
		mPipelineLayout = VK_NULL_HANDLE;
		mPipelineCache = VK_NULL_HANDLE;
		mlShaderIdCount = 0;
		mpShaderCompiler = NULL;
		mDummySampler = VK_NULL_HANDLE;
		mQueryPool = VK_NULL_HANDLE;

		mbRenderingActive = false;
		mBoundPipeline = VK_NULL_HANDLE;
		mbDynamicStateDirty = true;
		mbViewportDirty = true;

		mpRayTracing = NULL;
		mbRTSupported = false;
		mbRTDeviceEnabled = false;
		mbRTActive = false;

		mpFrameBuffer = NULL;
		mlDefaultAttribsSerial = 0;

		mClearColor = cColor(0,0,0,0);
		mfClearDepth = 1;
		mlClearStencil = 0;

		for(int i=0; i<4; ++i) mvColorWrite[i] = true;
		mbDepthWrite = true;
		mbCullActive = true;
		mCullMode = eCullMode_CounterClockwise;
		mbDepthTestActive = true;
		mDepthTestFunc = eDepthTestFunc_LessOrEqual;
		mbAlphaTestActive = false;
		mAlphaTestFunc = eAlphaTestFunc_GreaterOrEqual;
		mfAlphaTestFuncRef = 0.6f;
		mbScissorActive = false;
		mbBlendActive = false;
		mBlendSrcColor = mBlendSrcAlpha = eBlendFunc_One;
		mBlendDstColor = mBlendDstAlpha = eBlendFunc_Zero;
		mbPolygonOffsetActive = false;
		mfPolygonOffsetBias = 0;
		mfPolygonOffsetSlope = 0;

		mbStencilActive = false;
		mlStencilWriteMask = 0xFFFFFFFF;
		mlStencilCompareMask = 0xFFFFFFFF;
		mlStencilRef = 0;
		for(int i=0; i<2; ++i)
		{
			mStencilFunc[i] = eStencilFunc_Always;
			mStencilFailOp[i] = mStencilZFailOp[i] = mStencilZPassOp[i] = eStencilOp_Keep;
		}

		for(int i=0; i<kMaxClipPlanes; ++i) mvClipPlaneActive[i] = false;

		mCurrentColor = cColor(1,1,1,1);

		for(int i=0; i<eMatrix_LastEnum; ++i)
		{
			mvMatrixStack[i].push_back(cMatrixf::Identity);
		}

		for(int i=0; i<kMaxTextureUnits; ++i) mvTextures[i] = NULL;
		mlActiveTextureUnit = 0;

		mpCurrentProgram = NULL;

		//Create the batch arrays (same layout as the GL renderer)
		mlBatchArraySize = 20000;
		mlVertexCount = 0;
		mlIndexCount =0;
		mlBatchStride = 13;
		mpVertexArray = (float*)hplMalloc(sizeof(float) * mlBatchStride * mlBatchArraySize);
		mpIndexArray = (unsigned int*)hplMalloc(sizeof(unsigned int) * mlBatchArraySize);
		for(int i=0;i<kMaxTextureUnits;i++)
		{
			mpTexCoordArray[i] = (float*)hplMalloc(sizeof(float) * 3 * mlBatchArraySize);
			mbTexCoordArrayActive[i] = false;
			mlTexCoordArrayCount[i]=0;
		}
	}

	//-----------------------------------------------------------------------

	cLowLevelGraphicsVK::~cLowLevelGraphicsVK()
	{
		if(mDevice)
		{
			if(mCmd && mbRenderingActive)
			{
				for(size_t i=0; i<mvOpenQueries.size(); ++i)
					vkCmdEndQuery(mCmd, mQueryPool, mvOpenQueries[i]);
				mvOpenQueries.clear();
				vkCmdEndRendering(mCmd);
			}
			mbRenderingActive = false;
			vkDeviceWaitIdle(mDevice);

			for(int i=0; i<kFramesInFlight; ++i) RunDeletions(i);

			if(mpRayTracing)
			{
				mpRayTracing->Destroy();
				hplDelete(mpRayTracing);
				mpRayTracing = NULL;
			}

			DestroyImage(mBackColor);
			DestroyImage(mBackDepth);
			DestroyImage(mDummy2D);
			DestroyImage(mDummyCube);
			DestroyImage(mDummy3D);
			for(int i=0; i<kFramesInFlight; ++i) RunDeletions(i);

			for(std::map<cVKPipelineKey, VkPipeline>::iterator it = m_mapPipelines.begin(); it != m_mapPipelines.end(); ++it)
				vkDestroyPipeline(mDevice, it->second, NULL);
			for(std::map<cVKSamplerKey, VkSampler>::iterator it = m_mapSamplers.begin(); it != m_mapSamplers.end(); ++it)
				vkDestroySampler(mDevice, it->second, NULL);
			if(mDummySampler) vkDestroySampler(mDevice, mDummySampler, NULL);

			if(mFixedFunctionShaders.mVertex) vkDestroyShaderModule(mDevice, mFixedFunctionShaders.mVertex, NULL);
			if(mFixedFunctionShaders.mFragment) vkDestroyShaderModule(mDevice, mFixedFunctionShaders.mFragment, NULL);

			if(mQueryPool) vkDestroyQueryPool(mDevice, mQueryPool, NULL);
			if(mPipelineCache) vkDestroyPipelineCache(mDevice, mPipelineCache, NULL);
			if(mPipelineLayout) vkDestroyPipelineLayout(mDevice, mPipelineLayout, NULL);
			if(mDescriptorSetLayout) vkDestroyDescriptorSetLayout(mDevice, mDescriptorSetLayout, NULL);

			for(int i=0; i<kFramesInFlight; ++i)
			{
				cFrameData &frame = mvFrames[i];
				for(size_t j=0; j<frame.mvChunks.size(); ++j)
				{
					vkDestroyBuffer(mDevice, frame.mvChunks[j].mBuffer, NULL);
					vkFreeMemory(mDevice, frame.mvChunks[j].mMemory, NULL);
				}
				frame.mvChunks.clear();
				if(frame.mFence) vkDestroyFence(mDevice, frame.mFence, NULL);
				for(int i=0; i<kMidFrameSpares; ++i)
				{
					if(frame.mvSpareFences[i]) vkDestroyFence(mDevice, frame.mvSpareFences[i], NULL);
				}
				if(frame.mAcquireSemaphore) vkDestroySemaphore(mDevice, frame.mAcquireSemaphore, NULL);
				if(frame.mPool) vkDestroyCommandPool(mDevice, frame.mPool, NULL);
			}

			DestroySwapchain();

			vkDestroyDevice(mDevice, NULL);
			mDevice = VK_NULL_HANDLE;
		}

		if(mpShaderCompiler) shaderc_compiler_release((shaderc_compiler_t)mpShaderCompiler);

		if(mSurface) vkDestroySurfaceKHR(mInstance, mSurface, NULL);
		if(mInstance) vkDestroyInstance(mInstance, NULL);

		hplFree(mpVertexArray);
		hplFree(mpIndexArray);
		for(int i=0;i<kMaxTextureUnits;i++)	hplFree(mpTexCoordArray[i]);

		if(mpWindow) SDL_DestroyWindow(mpWindow);
	}

	//-----------------------------------------------------------------------

	//////////////////////////////////////////////////////////////////////////
	// GENERAL SETUP
	//////////////////////////////////////////////////////////////////////////

	//-----------------------------------------------------------------------

	bool cLowLevelGraphicsVK::Init(int alWidth, int alHeight, int alDisplay, int alBpp, int abFullscreen,
		int alMultisampling, eGpuProgramFormat aGpuProgramFormat,const tString& asWindowCaption,
		const cVector2l &avWindowPos)
	{
		mvScreenSize.x = alWidth;
		mvScreenSize.y = alHeight;
		mlDisplay = alDisplay;
		mlBpp = alBpp;
		mbFullscreen = abFullscreen;
		mlMultisampling = alMultisampling;
		if(mlMultisampling > 0)
		{
			Warning("Vulkan renderer: multisampling is not supported yet, disabling it.\n");
			mlMultisampling = 0;
		}

		mGpuProgramFormat = aGpuProgramFormat;
		if(mGpuProgramFormat == eGpuProgramFormat_LastEnum) mGpuProgramFormat = eGpuProgramFormat_GLSL;

		//////////////////////////////
		// Window
		unsigned int lFlags = SDL_WINDOW_VULKAN;
		if (alWidth == 0 && alHeight == 0) {
			mvScreenSize = cVector2l(800,600);
			lFlags |= SDL_WINDOW_FULLSCREEN_DESKTOP;
		} else if (abFullscreen) {
			lFlags |= SDL_WINDOW_FULLSCREEN;
		}

		Log(" Setting video mode: %d x %d - %d bpp\n",alWidth, alHeight, alBpp);
		mpWindow = SDL_CreateWindow(asWindowCaption.c_str(),
									SDL_WINDOWPOS_CENTERED_DISPLAY(mlDisplay), SDL_WINDOWPOS_CENTERED_DISPLAY(mlDisplay),
									mvScreenSize.x, mvScreenSize.y, lFlags);
		if(mpWindow==NULL)
		{
			Error("Could not set display mode setting a lower one! %s\n", SDL_GetError());
			mvScreenSize = cVector2l(640,480);
			mpWindow = SDL_CreateWindow(asWindowCaption.c_str(),
										SDL_WINDOWPOS_CENTERED_DISPLAY(mlDisplay), SDL_WINDOWPOS_CENTERED_DISPLAY(mlDisplay),
										mvScreenSize.x, mvScreenSize.y, lFlags);
			if(mpWindow==NULL)
			{
				FatalError("Unable to initialize display! %s\n", SDL_GetError());
				return false;
			}
			cPlatform::CreateMessageBox(_W("Warning!"),_W("Could not set displaymode and 640x480 is used instead!\n"));
		}
		{
			int w,h;
			SDL_GetWindowSize(mpWindow, &w, &h);
			mvScreenSize = cVector2l(w, h);
		}
		if (mbGrab) SetWindowGrab(true);

		//////////////////////////////
		// Vulkan
		Log(" Setting up Vulkan\n");
		if(CreateInstance()==false) { FatalError("Could not create a Vulkan instance! Make sure a Vulkan driver is installed.\n"); return false; }
		if(SDL_Vulkan_CreateSurface(mpWindow, mInstance, &mSurface)==SDL_FALSE)
		{
			FatalError("Could not create a Vulkan surface: %s\n", SDL_GetError());
			return false;
		}
		if(PickPhysicalDevice()==false) { FatalError("No Vulkan 1.3 capable GPU found!\n"); return false; }
		if(CreateDevice()==false) { FatalError("Could not create the Vulkan device!\n"); return false; }
		if(CreateSwapchain()==false) { FatalError("Could not create the Vulkan swapchain!\n"); return false; }
		if(CreateFrameResources()==false) return false;
		if(CreatePipelineLayout()==false) return false;

		mpShaderCompiler = shaderc_compiler_initialize();
		if(mpShaderCompiler==NULL) { FatalError("Could not initialize the shader compiler!\n"); return false; }

		if(CreateBuiltinShaders()==false) { FatalError("Could not compile built-in Vulkan shaders!\n"); return false; }

		//////////////////////////////
		// Ray tracing
		if(mbRTDeviceEnabled)
		{
			mpRayTracing = hplNew(cVKRayTracing, (this));
			if(mpRayTracing->Init())
			{
				mbRTActive = true;
				Log("  Ray tracing: enabled\n");
			}
			else
			{
				Warning("Vulkan: ray tracing initialization failed, disabling it.\n");
				hplDelete(mpRayTracing);
				mpRayTracing = NULL;
				mbRTDeviceEnabled = false;
			}
		}

		//Debug frame dumping
		{
			const char *pEnv = getenv("HPL_VK_DUMP_FRAME");
			if(pEnv) mlDumpAtFrame = atoi(pEnv);
			pEnv = getenv("HPL_VK_DUMP_EVERY");
			if(pEnv) mlDumpEvery = atoi(pEnv);
			pEnv = getenv("HPL_VK_DUMP_PATH");
			msDumpPath = pEnv ? pEnv : "/tmp/vk_frame.ppm";
			pEnv = getenv("HPL_VK_DUMP_TEX");
			msDumpTexName = pEnv ? pEnv : "";
		}

		//Start recording the first frame, resource creation records into it.
		BeginFrame();

		if(CreateBackbuffer()==false) return false;
		if(CreateDummyTextures()==false) return false;

		mvFrameBufferPos = 0;
		mvFrameBufferSize = mvScreenSize;
		mvFrameBufferTotalSize = mvScreenSize;
		mvScissorPos = 0;
		mvScissorSize = mvScreenSize;

		//Turn off cursor as default
		ShowCursor(false);

		//Gamma
		mfGammaCorrection = 1.0f;
		SDL_SetWindowBrightness(mpWindow, mfGammaCorrection);

		Log("  Vendor ID: 0x%x\n", mDeviceProperties.vendorID);
		Log("  Renderer: %s\n", mDeviceProperties.deviceName);
		Log("  Vulkan version: %d.%d.%d\n", VK_API_VERSION_MAJOR(mDeviceProperties.apiVersion),
			VK_API_VERSION_MINOR(mDeviceProperties.apiVersion), VK_API_VERSION_PATCH(mDeviceProperties.apiVersion));
		Log("  Max texture image units: %d\n",GetCaps(eGraphicCaps_MaxTextureImageUnits));
		Log("  Max user clip planes: %d\n",GetCaps(eGraphicCaps_MaxUserClipPlanes));
		Log("  Anisotropic filtering: %d\n",GetCaps(eGraphicCaps_AnisotropicFiltering));
		if(GetCaps(eGraphicCaps_AnisotropicFiltering))
			Log("  Max Anisotropic degree: %d\n",GetCaps(eGraphicCaps_MaxAnisotropicFiltering));
		Log("  Texture compression S3TC: %d\n",GetCaps(eGraphicCaps_TextureCompression_DXTC));
		Log("  Max draw buffers: %d\n",GetCaps(eGraphicCaps_MaxDrawBuffers));
		Log("  Depth-stencil format: %d\n",(int)mDepthStencilFormat);

		mbInitHasBeenRun = true;
		return true;
	}

	//-----------------------------------------------------------------------

	bool cLowLevelGraphicsVK::CreateInstance()
	{
		unsigned int lExtCount = 0;
		if(SDL_Vulkan_GetInstanceExtensions(mpWindow, &lExtCount, NULL)==SDL_FALSE)
		{
			Error("SDL_Vulkan_GetInstanceExtensions failed: %s\n", SDL_GetError());
			return false;
		}
		std::vector<const char*> vExtensions(lExtCount);
		SDL_Vulkan_GetInstanceExtensions(mpWindow, &lExtCount, &vExtensions[0]);

		std::vector<const char*> vLayers;
		const char *pValidationEnv = getenv("HPL_VK_VALIDATION");
		if(pValidationEnv && pValidationEnv[0]=='1')
		{
			uint32_t lLayerCount = 0;
			vkEnumerateInstanceLayerProperties(&lLayerCount, NULL);
			std::vector<VkLayerProperties> vProps(lLayerCount);
			if(lLayerCount) vkEnumerateInstanceLayerProperties(&lLayerCount, &vProps[0]);
			bool bFound = false;
			for(size_t i=0; i<vProps.size(); ++i)
				if(strcmp(vProps[i].layerName, "VK_LAYER_KHRONOS_validation")==0) bFound = true;
			if(bFound)
			{
				vLayers.push_back("VK_LAYER_KHRONOS_validation");
				Log("  Vulkan validation layer enabled\n");
			}
			else
			{
				Warning("HPL_VK_VALIDATION is set but VK_LAYER_KHRONOS_validation is not installed\n");
			}
		}

		VkApplicationInfo appInfo = {};
		appInfo.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
		appInfo.pApplicationName = "Amnesia: The Dark Descent";
		appInfo.applicationVersion = VK_MAKE_VERSION(1,5,0);
		appInfo.pEngineName = "HPL2";
		appInfo.engineVersion = VK_MAKE_VERSION(2,0,0);
		appInfo.apiVersion = VK_API_VERSION_1_3;

		VkInstanceCreateInfo createInfo = {};
		createInfo.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
		createInfo.pApplicationInfo = &appInfo;
		createInfo.enabledExtensionCount = (uint32_t)vExtensions.size();
		createInfo.ppEnabledExtensionNames = vExtensions.empty() ? NULL : &vExtensions[0];
		createInfo.enabledLayerCount = (uint32_t)vLayers.size();
		createInfo.ppEnabledLayerNames = vLayers.empty() ? NULL : &vLayers[0];

		return CheckVK(vkCreateInstance(&createInfo, NULL, &mInstance), "vkCreateInstance");
	}

	//-----------------------------------------------------------------------

	static bool DeviceHasExtension(VkPhysicalDevice aDevice, const char *asName)
	{
		uint32_t lCount = 0;
		vkEnumerateDeviceExtensionProperties(aDevice, NULL, &lCount, NULL);
		std::vector<VkExtensionProperties> vProps(lCount);
		if(lCount) vkEnumerateDeviceExtensionProperties(aDevice, NULL, &lCount, &vProps[0]);
		for(size_t i=0; i<vProps.size(); ++i)
			if(strcmp(vProps[i].extensionName, asName)==0) return true;
		return false;
	}

	bool cLowLevelGraphicsVK::PickPhysicalDevice()
	{
		uint32_t lCount = 0;
		vkEnumeratePhysicalDevices(mInstance, &lCount, NULL);
		if(lCount==0) return false;
		std::vector<VkPhysicalDevice> vDevices(lCount);
		vkEnumeratePhysicalDevices(mInstance, &lCount, &vDevices[0]);

		int lBestScore = -1;
		for(size_t i=0; i<vDevices.size(); ++i)
		{
			VkPhysicalDeviceProperties props;
			vkGetPhysicalDeviceProperties(vDevices[i], &props);
			if(props.apiVersion < VK_API_VERSION_1_3) continue;
			if(DeviceHasExtension(vDevices[i], VK_KHR_SWAPCHAIN_EXTENSION_NAME)==false) continue;
			if(DeviceHasExtension(vDevices[i], VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME)==false) continue;

			uint32_t lFamilyCount = 0;
			vkGetPhysicalDeviceQueueFamilyProperties(vDevices[i], &lFamilyCount, NULL);
			std::vector<VkQueueFamilyProperties> vFamilies(lFamilyCount);
			vkGetPhysicalDeviceQueueFamilyProperties(vDevices[i], &lFamilyCount, &vFamilies[0]);

			int lFamily = -1;
			for(uint32_t j=0; j<lFamilyCount; ++j)
			{
				VkBool32 bPresent = VK_FALSE;
				vkGetPhysicalDeviceSurfaceSupportKHR(vDevices[i], j, mSurface, &bPresent);
				if((vFamilies[j].queueFlags & VK_QUEUE_GRAPHICS_BIT) && bPresent)
				{
					lFamily = (int)j;
					break;
				}
			}
			if(lFamily < 0) continue;

			int lScore = 1;
			if(props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) lScore = 3;
			else if(props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU) lScore = 2;

			if(lScore > lBestScore)
			{
				lBestScore = lScore;
				mPhysicalDevice = vDevices[i];
				mlQueueFamily = (uint32_t)lFamily;
			}
		}
		if(mPhysicalDevice == VK_NULL_HANDLE) return false;

		vkGetPhysicalDeviceProperties(mPhysicalDevice, &mDeviceProperties);
		vkGetPhysicalDeviceFeatures(mPhysicalDevice, &mDeviceFeatures);
		vkGetPhysicalDeviceMemoryProperties(mPhysicalDevice, &mMemoryProperties);

		// Ray tracing: needs the acceleration structure and ray query extensions
		mbRTSupported =	DeviceHasExtension(mPhysicalDevice, VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME) &&
						DeviceHasExtension(mPhysicalDevice, VK_KHR_RAY_QUERY_EXTENSION_NAME) &&
						DeviceHasExtension(mPhysicalDevice, VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME);
		return true;
	}

	//-----------------------------------------------------------------------

	bool cLowLevelGraphicsVK::CreateDevice()
	{
		float fPriority = 1.0f;
		VkDeviceQueueCreateInfo queueInfo = {};
		queueInfo.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
		queueInfo.queueFamilyIndex = mlQueueFamily;
		queueInfo.queueCount = 1;
		queueInfo.pQueuePriorities = &fPriority;

		VkPhysicalDeviceFeatures features = {};
		features.samplerAnisotropy = mDeviceFeatures.samplerAnisotropy;
		features.shaderClipDistance = mDeviceFeatures.shaderClipDistance;
		features.textureCompressionBC = mDeviceFeatures.textureCompressionBC;
		features.independentBlend = mDeviceFeatures.independentBlend;
		features.fillModeNonSolid = mDeviceFeatures.fillModeNonSolid;

		VkPhysicalDeviceVulkan13Features features13 = {};
		features13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
		features13.dynamicRendering = VK_TRUE;
		features13.synchronization2 = VK_TRUE;

		//SPIR-V emitted for discard uses DemoteToHelperInvocation on Vulkan 1.3
		VkPhysicalDeviceVulkan13Features query13 = {};
		query13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
		VkPhysicalDeviceFeatures2 query13Root = {};
		query13Root.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
		query13Root.pNext = &query13;
		vkGetPhysicalDeviceFeatures2(mPhysicalDevice, &query13Root);
		features13.shaderDemoteToHelperInvocation = query13.shaderDemoteToHelperInvocation;

		//////////////////////////////
		// Ray tracing: enable extensions and features only when requested in
		// the config and supported by the GPU
		mbRTDeviceEnabled = false;
		bool bWantRT = mbRTSupported && GetRayTracingRequested();
		VkPhysicalDeviceVulkan12Features features12 = {};
		VkPhysicalDeviceAccelerationStructureFeaturesKHR featuresAS = {};
		VkPhysicalDeviceRayQueryFeaturesKHR featuresRQ = {};
		if(bWantRT)
		{
			featuresRQ.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR;
			featuresAS.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR;
			featuresAS.pNext = &featuresRQ;
			features12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
			features12.pNext = &featuresAS;

			VkPhysicalDeviceFeatures2 query = {};
			query.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
			query.pNext = &features12;
			vkGetPhysicalDeviceFeatures2(mPhysicalDevice, &query);

			if(features12.bufferDeviceAddress && featuresAS.accelerationStructure && featuresRQ.rayQuery)
			{
				mbRTDeviceEnabled = true;
				features13.pNext = &features12;
			}
			else
			{
				Warning("Vulkan: ray tracing extensions present but required features are missing\n");
			}
		}

		const char *vExtensions[] = {
			VK_KHR_SWAPCHAIN_EXTENSION_NAME,
			VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME,
			VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME,
			VK_KHR_RAY_QUERY_EXTENSION_NAME,
			VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME,
		};

		VkDeviceCreateInfo createInfo = {};
		createInfo.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
		createInfo.pNext = &features13;
		createInfo.queueCreateInfoCount = 1;
		createInfo.pQueueCreateInfos = &queueInfo;
		createInfo.pEnabledFeatures = &features;
		createInfo.enabledExtensionCount = mbRTDeviceEnabled ? 5 : 2;
		createInfo.ppEnabledExtensionNames = vExtensions;

		if(CheckVK(vkCreateDevice(mPhysicalDevice, &createInfo, NULL, &mDevice), "vkCreateDevice")==false) return false;
		vkGetDeviceQueue(mDevice, mlQueueFamily, 0, &mQueue);

		mpCmdPushDescriptorSet = (PFN_vkCmdPushDescriptorSetKHR)vkGetDeviceProcAddr(mDevice, "vkCmdPushDescriptorSetKHR");
		if(mpCmdPushDescriptorSet==NULL)
		{
			Error("vkCmdPushDescriptorSetKHR not available\n");
			return false;
		}

		//Depth stencil format for the default frame buffer and depth-stencil buffers
		VkFormat vCandidates[] = { VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D32_SFLOAT_S8_UINT, VK_FORMAT_D16_UNORM_S8_UINT };
		for(int i=0; i<3; ++i)
		{
			if(FormatSupports(vCandidates[i], VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT))
			{
				mDepthStencilFormat = vCandidates[i];
				break;
			}
		}
		if(mDepthStencilFormat == VK_FORMAT_UNDEFINED)
		{
			Error("No depth-stencil format supported!\n");
			return false;
		}

		return true;
	}

	//-----------------------------------------------------------------------

	bool cLowLevelGraphicsVK::FormatSupports(VkFormat aFormat, VkFormatFeatureFlags aFeatures)
	{
		VkFormatProperties props;
		vkGetPhysicalDeviceFormatProperties(mPhysicalDevice, aFormat, &props);
		return (props.optimalTilingFeatures & aFeatures) == aFeatures;
	}

	VkFormat cLowLevelGraphicsVK::GetDepthOnlyFormat(int alBits)
	{
		VkFormatFeatureFlags lNeeded = VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
		if(alBits <= 16 && FormatSupports(VK_FORMAT_D16_UNORM, lNeeded)) return VK_FORMAT_D16_UNORM;
		if(alBits <= 24 && FormatSupports(VK_FORMAT_X8_D24_UNORM_PACK32, lNeeded)) return VK_FORMAT_X8_D24_UNORM_PACK32;
		return VK_FORMAT_D32_SFLOAT;
	}

	//-----------------------------------------------------------------------

	bool cLowLevelGraphicsVK::CreateSwapchain()
	{
		VkSurfaceCapabilitiesKHR caps;
		if(CheckVK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(mPhysicalDevice, mSurface, &caps), "vkGetPhysicalDeviceSurfaceCapabilitiesKHR")==false)
			return false;

		uint32_t lFormatCount = 0;
		vkGetPhysicalDeviceSurfaceFormatsKHR(mPhysicalDevice, mSurface, &lFormatCount, NULL);
		std::vector<VkSurfaceFormatKHR> vFormats(lFormatCount);
		if(lFormatCount) vkGetPhysicalDeviceSurfaceFormatsKHR(mPhysicalDevice, mSurface, &lFormatCount, &vFormats[0]);
		if(vFormats.empty()) return false;

		VkSurfaceFormatKHR surfaceFormat = vFormats[0];
		for(size_t i=0; i<vFormats.size(); ++i)
		{
			if( (vFormats[i].format == VK_FORMAT_B8G8R8A8_UNORM || vFormats[i].format == VK_FORMAT_R8G8B8A8_UNORM) &&
				vFormats[i].colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR)
			{
				surfaceFormat = vFormats[i];
				break;
			}
		}

		uint32_t lModeCount = 0;
		vkGetPhysicalDeviceSurfacePresentModesKHR(mPhysicalDevice, mSurface, &lModeCount, NULL);
		std::vector<VkPresentModeKHR> vModes(lModeCount);
		if(lModeCount) vkGetPhysicalDeviceSurfacePresentModesKHR(mPhysicalDevice, mSurface, &lModeCount, &vModes[0]);

		VkPresentModeKHR presentMode = VK_PRESENT_MODE_FIFO_KHR;
		if(mbVsync)
		{
			if(mbAdaptiveVsync && std::find(vModes.begin(), vModes.end(), VK_PRESENT_MODE_FIFO_RELAXED_KHR) != vModes.end())
				presentMode = VK_PRESENT_MODE_FIFO_RELAXED_KHR;
		}
		else
		{
			if(std::find(vModes.begin(), vModes.end(), VK_PRESENT_MODE_MAILBOX_KHR) != vModes.end())
				presentMode = VK_PRESENT_MODE_MAILBOX_KHR;
			else if(std::find(vModes.begin(), vModes.end(), VK_PRESENT_MODE_IMMEDIATE_KHR) != vModes.end())
				presentMode = VK_PRESENT_MODE_IMMEDIATE_KHR;
		}

		VkExtent2D extent = caps.currentExtent;
		if(extent.width == 0xFFFFFFFF)
		{
			int w,h;
			SDL_Vulkan_GetDrawableSize(mpWindow, &w, &h);
			extent.width = (uint32_t)cMath::Clamp(w, (int)caps.minImageExtent.width, (int)caps.maxImageExtent.width);
			extent.height = (uint32_t)cMath::Clamp(h, (int)caps.minImageExtent.height, (int)caps.maxImageExtent.height);
		}
		mSwapchainExtent = extent;
		if(extent.width == 0 || extent.height == 0) return true; //Minimized, try again later

		uint32_t lImageCount = caps.minImageCount + 1;
		if(caps.maxImageCount > 0 && lImageCount > caps.maxImageCount) lImageCount = caps.maxImageCount;

		VkCompositeAlphaFlagBitsKHR compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
		if((caps.supportedCompositeAlpha & compositeAlpha)==0)
		{
			VkCompositeAlphaFlagBitsKHR vAlphas[] = {VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR, VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR, VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR};
			for(int i=0; i<3; ++i) if(caps.supportedCompositeAlpha & vAlphas[i]) { compositeAlpha = vAlphas[i]; break; }
		}

		VkSwapchainCreateInfoKHR createInfo = {};
		createInfo.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
		createInfo.surface = mSurface;
		createInfo.minImageCount = lImageCount;
		createInfo.imageFormat = surfaceFormat.format;
		createInfo.imageColorSpace = surfaceFormat.colorSpace;
		createInfo.imageExtent = extent;
		createInfo.imageArrayLayers = 1;
		createInfo.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
		mbSwapchainTransferSrc = (caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) != 0;
		if(mbSwapchainTransferSrc) createInfo.imageUsage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
		createInfo.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
		createInfo.preTransform = caps.currentTransform;
		createInfo.compositeAlpha = compositeAlpha;
		createInfo.presentMode = presentMode;
		createInfo.clipped = VK_TRUE;
		createInfo.oldSwapchain = VK_NULL_HANDLE;

		if(CheckVK(vkCreateSwapchainKHR(mDevice, &createInfo, NULL, &mSwapchain), "vkCreateSwapchainKHR")==false) return false;
		mSwapchainFormat = surfaceFormat.format;

		uint32_t lCount = 0;
		vkGetSwapchainImagesKHR(mDevice, mSwapchain, &lCount, NULL);
		mvSwapchainImages.resize(lCount);
		vkGetSwapchainImagesKHR(mDevice, mSwapchain, &lCount, &mvSwapchainImages[0]);

		mvRenderDoneSemaphores.resize(lCount);
		for(uint32_t i=0; i<lCount; ++i)
		{
			VkSemaphoreCreateInfo semInfo = {};
			semInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
			vkCreateSemaphore(mDevice, &semInfo, NULL, &mvRenderDoneSemaphores[i]);
		}

		mbSwapchainDirty = false;
		return true;
	}

	//-----------------------------------------------------------------------

	void cLowLevelGraphicsVK::DestroySwapchain()
	{
		for(size_t i=0; i<mvRenderDoneSemaphores.size(); ++i)
			vkDestroySemaphore(mDevice, mvRenderDoneSemaphores[i], NULL);
		mvRenderDoneSemaphores.clear();
		mvSwapchainImages.clear();
		if(mSwapchain) vkDestroySwapchainKHR(mDevice, mSwapchain, NULL);
		mSwapchain = VK_NULL_HANDLE;
		mbSwapchainTransferSrc = false;
	}

	//-----------------------------------------------------------------------

	bool cLowLevelGraphicsVK::CreateFrameResources()
	{
		for(int i=0; i<kFramesInFlight; ++i)
		{
			cFrameData &frame = mvFrames[i];

			VkCommandPoolCreateInfo poolInfo = {};
			poolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
			poolInfo.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT | VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
			poolInfo.queueFamilyIndex = mlQueueFamily;
			if(CheckVK(vkCreateCommandPool(mDevice, &poolInfo, NULL, &frame.mPool), "vkCreateCommandPool")==false) return false;

			VkCommandBufferAllocateInfo allocInfo = {};
			allocInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
			allocInfo.commandPool = frame.mPool;
			allocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
			allocInfo.commandBufferCount = 1;
			if(CheckVK(vkAllocateCommandBuffers(mDevice, &allocInfo, &frame.mCmd), "vkAllocateCommandBuffers")==false) return false;
			for(int i=0; i<kMidFrameSpares; ++i)
			{
				if(CheckVK(vkAllocateCommandBuffers(mDevice, &allocInfo, &frame.mvSpareCmds[i]), "vkAllocateCommandBuffers")==false) return false;
			}

			VkFenceCreateInfo fenceInfo = {};
			fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
			fenceInfo.flags = VK_FENCE_CREATE_SIGNALED_BIT;
			if(CheckVK(vkCreateFence(mDevice, &fenceInfo, NULL, &frame.mFence), "vkCreateFence")==false) return false;
			for(int i=0; i<kMidFrameSpares; ++i)
			{
				if(CheckVK(vkCreateFence(mDevice, &fenceInfo, NULL, &frame.mvSpareFences[i]), "vkCreateFence")==false) return false;
				frame.mbSparePending[i] = false;
				frame.mlSpareSerial[i] = 0;
			}

			VkSemaphoreCreateInfo semInfo = {};
			semInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
			if(CheckVK(vkCreateSemaphore(mDevice, &semInfo, NULL, &frame.mAcquireSemaphore), "vkCreateSemaphore")==false) return false;
		}
		mlCurrentFrame = kFramesInFlight-1; //BeginFrame advances to 0

		mlSpareIdx = 0;
		mlInFlightSerial = 0;

		//////////////////////////////
		// Occlusion query pool
		{
			VkQueryPoolCreateInfo queryInfo = {};
			queryInfo.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
			queryInfo.queryType = VK_QUERY_TYPE_OCCLUSION;
			queryInfo.queryCount = kMaxQuerySlots;
			if(CheckVK(vkCreateQueryPool(mDevice, &queryInfo, NULL, &mQueryPool), "vkCreateQueryPool")==false) return false;
			mvFreeQuerySlots.reserve(kMaxQuerySlots);
			for(uint32_t i=0; i<kMaxQuerySlots; ++i) mvFreeQuerySlots.push_back(i);
		}
		return true;
	}

	//-----------------------------------------------------------------------

	uint32_t cLowLevelGraphicsVK::AllocQuerySlot()
	{
		if(mvFreeQuerySlots.empty()) return 0xFFFFFFFF;
		uint32_t lSlot = mvFreeQuerySlots.back();
		mvFreeQuerySlots.pop_back();
		return lSlot;
	}

	void cLowLevelGraphicsVK::FreeQuerySlot(uint32_t alSlot)
	{
		if(alSlot < kMaxQuerySlots) mvFreeQuerySlots.push_back(alSlot);
	}

	//-----------------------------------------------------------------------

	bool cLowLevelGraphicsVK::CreatePipelineLayout()
	{
		VkDescriptorSetLayoutBinding vBindings[kVKBinding_FirstSampler + kVKMaxSamplers];
		memset(vBindings, 0, sizeof(vBindings));
		for(int i=0; i<kVKBinding_FirstSampler + kVKMaxSamplers; ++i)
		{
			vBindings[i].binding = i;
			vBindings[i].descriptorType = i < kVKBinding_FirstSampler ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
			vBindings[i].descriptorCount = 1;
			vBindings[i].stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
		}

		VkDescriptorSetLayoutCreateInfo layoutInfo = {};
		layoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
		layoutInfo.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
		layoutInfo.bindingCount = kVKBinding_FirstSampler + kVKMaxSamplers;
		layoutInfo.pBindings = vBindings;
		if(CheckVK(vkCreateDescriptorSetLayout(mDevice, &layoutInfo, NULL, &mDescriptorSetLayout), "vkCreateDescriptorSetLayout")==false) return false;

		VkPipelineLayoutCreateInfo pipeLayoutInfo = {};
		pipeLayoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
		pipeLayoutInfo.setLayoutCount = 1;
		pipeLayoutInfo.pSetLayouts = &mDescriptorSetLayout;
		if(CheckVK(vkCreatePipelineLayout(mDevice, &pipeLayoutInfo, NULL, &mPipelineLayout), "vkCreatePipelineLayout")==false) return false;

		VkPipelineCacheCreateInfo cacheInfo = {};
		cacheInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
		vkCreatePipelineCache(mDevice, &cacheInfo, NULL, &mPipelineCache);
		return true;
	}

	//-----------------------------------------------------------------------

	static const char *gsBuiltinBlock =
		"layout(std140, set=0, binding=0) uniform HplBuiltins {\n"
		"	mat4 mtxMVP;\n"
		"	mat4 mtxModelView;\n"
		"	mat4 mtxProjection;\n"
		"	mat4 mtxTexture;\n"
		"	mat4 mtxNormal;\n"
		"	mat4 mtxModelViewInverse;\n"
		"	vec4 vClipPlanes[6];\n"
		"	ivec4 vMisc;\n"
		"	vec4 vAlphaRef;\n"
		"	vec4 vTexScale[4];\n"
		"	vec4 vColor;\n"
		"} hpl;\n";

	static const char *gsFixedFunctionVtx =
		"layout(location=0) in vec4 inPos;\n"
		"layout(location=2) in vec4 inColor;\n"
		"layout(location=4) in vec4 inTex0;\n"
		"layout(location=5) in vec4 inTex1;\n"
		"layout(location=6) in vec4 inTex2;\n"
		"layout(location=0) out vec4 vColor;\n"
		"layout(location=1) out vec4 vTex0;\n"
		"layout(location=2) out vec4 vTex1;\n"
		"layout(location=3) out vec4 vTex2;\n"
		"out gl_PerVertex { vec4 gl_Position; float gl_ClipDistance[6]; };\n"
		"void main() {\n"
		"	gl_Position = hpl.mtxMVP * inPos;\n"
		"	vec4 vEye = hpl.mtxModelView * inPos;\n"
		"	for(int i=0; i<6; ++i)\n"
		"		gl_ClipDistance[i] = ((hpl.vMisc.x >> i) & 1) != 0 ? dot(hpl.vClipPlanes[i], vEye) : 1.0;\n"
		"	vColor = inColor;\n"
		"	vTex0 = hpl.mtxTexture * inTex0;\n"
		"	vTex1 = inTex1;\n"
		"	vTex2 = inTex2;\n"
		"	gl_Position.z = (gl_Position.z + gl_Position.w) * 0.5;\n"
		"}\n";

	static const char *gsFixedFunctionFrag =
		"layout(location=0) in vec4 vColor;\n"
		"layout(location=1) in vec4 vTex0;\n"
		"layout(location=2) in vec4 vTex1;\n"
		"layout(location=3) in vec4 vTex2;\n"
		"layout(set=0, binding=2) uniform sampler2D aTex0;\n"
		"layout(set=0, binding=3) uniform sampler2D aTex1;\n"
		"layout(set=0, binding=4) uniform sampler2D aTex2;\n"
		"layout(set=0, binding=5) uniform samplerCube aTexCube;\n"
		"layout(location=0) out vec4 outColor0;\n"
		"layout(location=1) out vec4 outColor1;\n"
		"layout(location=2) out vec4 outColor2;\n"
		"layout(location=3) out vec4 outColor3;\n"
		"bool HplAlphaTest(float a) {\n"
		"	float r = hpl.vAlphaRef.x;\n"
		"	switch(hpl.vMisc.y) {\n"
		"	case 1: return false;\n"
		"	case 2: return a < r;\n"
		"	case 3: return a <= r;\n"
		"	case 4: return a > r;\n"
		"	case 5: return a >= r;\n"
		"	case 6: return a == r;\n"
		"	case 7: return a != r;\n"
		"	}\n"
		"	return true;\n"
		"}\n"
		"void main() {\n"
		"	vec4 c = vColor;\n"
		"	if((hpl.vMisc.z & 1) != 0)\n"
		"	{\n"
		"		if((hpl.vMisc.w & 1) != 0)	c *= texture(aTexCube, vTex0.xyz);\n"
		"		else						c *= texture(aTex0, vTex0.xy * hpl.vTexScale[0].xy);\n"
		"	}\n"
		"	if((hpl.vMisc.z & 2) != 0) c *= texture(aTex1, vTex1.xy * hpl.vTexScale[1].xy);\n"
		"	if((hpl.vMisc.z & 4) != 0) c *= texture(aTex2, vTex2.xy * hpl.vTexScale[2].xy);\n"
		"	if(HplAlphaTest(c.a)==false) discard;\n"
		"	outColor0 = c; outColor1 = c; outColor2 = c; outColor3 = c;\n"
		"}\n";

	const char* cLowLevelGraphicsVK::GetBuiltinBlockGLSL()
	{
		return gsBuiltinBlock;
	}

	bool cLowLevelGraphicsVK::CreateBuiltinShaders()
	{
		std::string sHeader = "#version 450\n";
		sHeader += gsBuiltinBlock;

		std::vector<uint32_t> vVtx, vFrag;
		std::string sErrors;
		if(CompileGLSL(sHeader + gsFixedFunctionVtx, VK_SHADER_STAGE_VERTEX_BIT, "hpl_ff_vtx", vVtx, sErrors)==false)
		{
			Error("%s\n", sErrors.c_str());
			return false;
		}
		if(CompileGLSL(sHeader + gsFixedFunctionFrag, VK_SHADER_STAGE_FRAGMENT_BIT, "hpl_ff_frag", vFrag, sErrors)==false)
		{
			Error("%s\n", sErrors.c_str());
			return false;
		}
		mFixedFunctionShaders.mVertex = CreateShaderModule(vVtx);
		mFixedFunctionShaders.mFragment = CreateShaderModule(vFrag);
		mFixedFunctionShaders.mlId = NewShaderId();
		mFixedFunctionShaders.mlAttribMask = (1<<eVKAttrib_Position) | (1<<eVKAttrib_Color0) |
											 (1<<eVKAttrib_Tex0) | (1<<eVKAttrib_Tex1) | (1<<eVKAttrib_Tex2);
		mFixedFunctionShaders.mlNumSamplers = 4;
		return mFixedFunctionShaders.mVertex && mFixedFunctionShaders.mFragment;
	}

	//-----------------------------------------------------------------------

	bool cLowLevelGraphicsVK::CompileGLSL(	const std::string& asSource, VkShaderStageFlagBits aStage, const tString& asName,
											std::vector<uint32_t>& avSpirv, std::string &asErrors)
	{
		shaderc_compiler_t compiler = (shaderc_compiler_t)mpShaderCompiler;
		shaderc_compile_options_t options = shaderc_compile_options_initialize();
		shaderc_compile_options_set_target_env(options, shaderc_target_env_vulkan, shaderc_env_version_vulkan_1_3);
		shaderc_compile_options_set_optimization_level(options, shaderc_optimization_level_performance);

		shaderc_shader_kind kind = aStage == VK_SHADER_STAGE_VERTEX_BIT ? shaderc_glsl_vertex_shader : shaderc_glsl_fragment_shader;
		shaderc_compilation_result_t result = shaderc_compile_into_spv(compiler, asSource.c_str(), asSource.size(),
																	   kind, asName.c_str(), "main", options);
		bool bRet = shaderc_result_get_compilation_status(result) == shaderc_compilation_status_success;
		if(bRet)
		{
			size_t lBytes = shaderc_result_get_length(result);
			avSpirv.resize(lBytes/4);
			memcpy(&avSpirv[0], shaderc_result_get_bytes(result), lBytes);
		}
		else
		{
			asErrors = shaderc_result_get_error_message(result);
		}
		shaderc_result_release(result);
		shaderc_compile_options_release(options);
		return bRet;
	}

	VkShaderModule cLowLevelGraphicsVK::CreateShaderModule(const std::vector<uint32_t>& avSpirv)
	{
		VkShaderModuleCreateInfo createInfo = {};
		createInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
		createInfo.codeSize = avSpirv.size()*4;
		createInfo.pCode = &avSpirv[0];
		VkShaderModule module = VK_NULL_HANDLE;
		CheckVK(vkCreateShaderModule(mDevice, &createInfo, NULL, &module), "vkCreateShaderModule");
		return module;
	}

	//-----------------------------------------------------------------------

	bool cLowLevelGraphicsVK::CreateBackbuffer()
	{
		VkComponentMapping identity = {VK_COMPONENT_SWIZZLE_IDENTITY,VK_COMPONENT_SWIZZLE_IDENTITY,VK_COMPONENT_SWIZZLE_IDENTITY,VK_COMPONENT_SWIZZLE_IDENTITY};
		VkExtent3D extent = { (uint32_t)mvScreenSize.x, (uint32_t)mvScreenSize.y, 1 };

		if(CreateImage(mBackColor, VK_IMAGE_TYPE_2D, VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM, extent, 1, 1,
					   VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
					   0, identity)==false)
		{
			FatalError("Could not create the Vulkan back buffer!\n");
			return false;
		}
		if(CreateImage(mBackDepth, VK_IMAGE_TYPE_2D, VK_IMAGE_VIEW_TYPE_2D, mDepthStencilFormat, extent, 1, 1,
					   VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
					   0, identity)==false)
		{
			FatalError("Could not create the Vulkan depth buffer!\n");
			return false;
		}
		ClearImage(mBackColor);
		ClearImage(mBackDepth);
		return true;
	}

	//-----------------------------------------------------------------------

	bool cLowLevelGraphicsVK::CreateDummyTextures()
	{
		VkComponentMapping identity = {VK_COMPONENT_SWIZZLE_IDENTITY,VK_COMPONENT_SWIZZLE_IDENTITY,VK_COMPONENT_SWIZZLE_IDENTITY,VK_COMPONENT_SWIZZLE_IDENTITY};
		VkExtent3D extent = {1,1,1};
		VkImageUsageFlags usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;

		if(CreateImage(mDummy2D, VK_IMAGE_TYPE_2D, VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM, extent, 1, 1, usage, 0, identity)==false) return false;
		if(CreateImage(mDummyCube, VK_IMAGE_TYPE_2D, VK_IMAGE_VIEW_TYPE_CUBE, VK_FORMAT_R8G8B8A8_UNORM, extent, 1, 6, usage,
					   VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT, identity)==false) return false;
		if(CreateImage(mDummy3D, VK_IMAGE_TYPE_3D, VK_IMAGE_VIEW_TYPE_3D, VK_FORMAT_R8G8B8A8_UNORM, extent, 1, 1, usage, 0, identity)==false) return false;

		ClearImage(mDummy2D);
		ClearImage(mDummyCube);
		ClearImage(mDummy3D);
		TransitionImage(mDummy2D, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
		TransitionImage(mDummyCube, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
		TransitionImage(mDummy3D, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);

		VkSamplerCreateInfo samplerInfo = {};
		samplerInfo.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
		samplerInfo.magFilter = VK_FILTER_NEAREST;
		samplerInfo.minFilter = VK_FILTER_NEAREST;
		samplerInfo.addressModeU = samplerInfo.addressModeV = samplerInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
		samplerInfo.maxLod = 0;
		return CheckVK(vkCreateSampler(mDevice, &samplerInfo, NULL, &mDummySampler), "vkCreateSampler");
	}

	//-----------------------------------------------------------------------

	int cLowLevelGraphicsVK::GetCaps(eGraphicCaps aType)
	{
		switch(aType)
		{
		case eGraphicCaps_TextureTargetRectangle:	return 1;
		case eGraphicCaps_VertexBufferObject:		return 1;
		case eGraphicCaps_TwoSideStencil:			return 1;
		case eGraphicCaps_MaxTextureImageUnits:		return kVKMaxSamplers;
		case eGraphicCaps_MaxTextureCoordUnits:		return kMaxTextureUnits;
		case eGraphicCaps_MaxUserClipPlanes:
			return mDeviceFeatures.shaderClipDistance ? cMath::Min((int)mDeviceProperties.limits.maxClipDistances, (int)kMaxClipPlanes) : 0;
		case eGraphicCaps_AnisotropicFiltering:		return mDeviceFeatures.samplerAnisotropy ? 1 : 0;
		case eGraphicCaps_MaxAnisotropicFiltering:
			return mDeviceFeatures.samplerAnisotropy ? (int)mDeviceProperties.limits.maxSamplerAnisotropy : 0;
		case eGraphicCaps_Multisampling:			return 0;
		case eGraphicCaps_TextureCompression:		return 1;
		case eGraphicCaps_TextureCompression_DXTC:	return mDeviceFeatures.textureCompressionBC ? 1 : 0;
		case eGraphicCaps_AutoGenerateMipMaps:		return 1;
		case eGraphicCaps_RenderToTexture:			return 1;
		case eGraphicCaps_MaxDrawBuffers:
			return cMath::Min((int)mDeviceProperties.limits.maxColorAttachments, (int)kMaxDrawColorBuffers);
		case eGraphicCaps_PackedDepthStencil:		return 1;
		case eGraphicCaps_TextureFloat:				return 1;
		case eGraphicCaps_PolygonOffset:			return 1;
		case eGraphicCaps_ShaderModel_2:			return 1;
		case eGraphicCaps_ShaderModel_3:			return mbForceShaderModel3And4Off ? 0 : 1;
		case eGraphicCaps_ShaderModel_4:			return 0;
		case eGraphicCaps_OGL_ATIFragmentShader:	return 0;
		case eGraphicCaps_MaxColorRenderTargets:
			return cMath::Min((int)mDeviceProperties.limits.maxColorAttachments, (int)kMaxDrawColorBuffers);
		default: break;
		}
		return 0;
	}

	//-----------------------------------------------------------------------

	void cLowLevelGraphicsVK::ShowCursor(bool abX)
	{
		SDL_ShowCursor(abX ? SDL_ENABLE : SDL_DISABLE);
	}

	void cLowLevelGraphicsVK::SetWindowGrab(bool abX)
	{
		mbGrab = abX;
		if (mpWindow) SDL_SetWindowGrab(mpWindow, abX ? SDL_TRUE : SDL_FALSE);
	}

	void cLowLevelGraphicsVK::SetRelativeMouse(bool abX)
	{
		SDL_SetRelativeMouseMode(abX ? SDL_TRUE : SDL_FALSE);
	}

	void cLowLevelGraphicsVK::SetWindowCaption(const tString &asName)
	{
		if(mpWindow) SDL_SetWindowTitle(mpWindow, asName.c_str());
	}

	bool cLowLevelGraphicsVK::GetWindowMouseFocus()
	{
		return (SDL_GetWindowFlags(mpWindow) & SDL_WINDOW_MOUSE_FOCUS) != 0;
	}

	bool cLowLevelGraphicsVK::GetWindowInputFocus()
	{
		return (SDL_GetWindowFlags(mpWindow) & SDL_WINDOW_INPUT_FOCUS) != 0;
	}

	bool cLowLevelGraphicsVK::GetWindowIsVisible()
	{
		return (SDL_GetWindowFlags(mpWindow) & SDL_WINDOW_SHOWN) != 0;
	}

	//-----------------------------------------------------------------------

	void cLowLevelGraphicsVK::SetVsyncActive(bool abX, bool abAdaptive)
	{
		if(mbVsync == abX && mbAdaptiveVsync == abAdaptive) return;
		mbVsync = abX;
		mbAdaptiveVsync = abAdaptive;
		mbSwapchainDirty = true;
	}

	void cLowLevelGraphicsVK::SetMultisamplingActive(bool abX)
	{
	}

	void cLowLevelGraphicsVK::SetGammaCorrection(float afX)
	{
		mfGammaCorrection = afX;
		SDL_SetWindowBrightness(mpWindow, mfGammaCorrection);
	}

	float cLowLevelGraphicsVK::GetGammaCorrection()
	{
		return mfGammaCorrection;
	}

	cVector2f cLowLevelGraphicsVK::GetScreenSizeFloat()
	{
		return cVector2f((float)mvScreenSize.x, (float)mvScreenSize.y);
	}

	const cVector2l& cLowLevelGraphicsVK::GetScreenSizeInt()
	{
		return mvScreenSize;
	}

	//-----------------------------------------------------------------------

	//////////////////////////////////////////////////////////////////////////
	// DATA CREATION
	//////////////////////////////////////////////////////////////////////////

	//-----------------------------------------------------------------------

	iFontData* cLowLevelGraphicsVK::CreateFontData(const tString &asName)
	{
		return hplNew( cSDLFontData, (asName, this) );
	}

	iGpuProgram* cLowLevelGraphicsVK::CreateGpuProgram(const tString& asName)
	{
		return hplNew( cVKProgram, (asName, this) );
	}

	iGpuShader* cLowLevelGraphicsVK::CreateGpuShader(const tString& asName, eGpuShaderType aType)
	{
		return hplNew( cVKShader, (asName,aType, this) );
	}

	iTexture* cLowLevelGraphicsVK::CreateTexture(const tString &asName,eTextureType aType, eTextureUsage aUsage)
	{
		return hplNew( cVKTexture, (asName,aType, aUsage, this) );
	}

	iVertexBuffer* cLowLevelGraphicsVK::CreateVertexBuffer(eVertexBufferType aType,
															eVertexBufferDrawType aDrawType,
															eVertexBufferUsageType aUsageType,
															int alReserveVtxSize,int alReserveIdxSize)
	{
		return hplNew( cVertexBufferVK, (this, aType, aDrawType,aUsageType,alReserveVtxSize,alReserveIdxSize) );
	}

	iFrameBuffer* cLowLevelGraphicsVK::CreateFrameBuffer(const tString& asName)
	{
		return hplNew(cFrameBufferVK,(asName, this));
	}

	iDepthStencilBuffer* cLowLevelGraphicsVK::CreateDepthStencilBuffer(const cVector2l& avSize, int alDepthBits, int alStencilBits)
	{
		return hplNew(cDepthStencilBufferVK,(avSize, alDepthBits,alStencilBits, this));
	}

	iOcclusionQuery* cLowLevelGraphicsVK::CreateOcclusionQuery()
	{
		return hplNew(cVKOcclusionQuery, (this) );
	}

	//-----------------------------------------------------------------------

	//////////////////////////////////////////////////////////////////////////
	// MEMORY, BUFFERS AND IMAGES
	//////////////////////////////////////////////////////////////////////////

	//-----------------------------------------------------------------------

	uint32_t cLowLevelGraphicsVK::FindMemoryType(uint32_t alTypeBits, VkMemoryPropertyFlags aProps)
	{
		for(uint32_t i=0; i<mMemoryProperties.memoryTypeCount; ++i)
		{
			if((alTypeBits & (1u<<i)) && (mMemoryProperties.memoryTypes[i].propertyFlags & aProps) == aProps)
				return i;
		}
		return 0xFFFFFFFF;
	}

	bool cLowLevelGraphicsVK::CreateBuffer(	VkDeviceSize alSize, VkBufferUsageFlags aUsage, VkMemoryPropertyFlags aProps,
											VkBuffer &aBuffer, VkDeviceMemory &aMemory, void **apMapped)
	{
		if(alSize==0) alSize = 16;

		VkBufferCreateInfo bufferInfo = {};
		bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
		bufferInfo.size = alSize;
		bufferInfo.usage = aUsage;
		bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
		if(CheckVK(vkCreateBuffer(mDevice, &bufferInfo, NULL, &aBuffer), "vkCreateBuffer")==false) return false;

		VkMemoryRequirements req;
		vkGetBufferMemoryRequirements(mDevice, aBuffer, &req);

		VkMemoryAllocateInfo allocInfo = {};
		allocInfo.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
		allocInfo.allocationSize = req.size;
		allocInfo.memoryTypeIndex = FindMemoryType(req.memoryTypeBits, aProps);
		if(allocInfo.memoryTypeIndex == 0xFFFFFFFF && (aProps & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
			allocInfo.memoryTypeIndex = FindMemoryType(req.memoryTypeBits, aProps & ~VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
		if(allocInfo.memoryTypeIndex == 0xFFFFFFFF)
		{
			Error("Vulkan: no suitable memory type for buffer\n");
			vkDestroyBuffer(mDevice, aBuffer, NULL);
			aBuffer = VK_NULL_HANDLE;
			return false;
		}

		// Buffers used by device address (acceleration structure inputs and
		// storage) must have their memory allocated with the matching flag.
		VkMemoryAllocateFlagsInfo flagsInfo = {};
		if(mbRTDeviceEnabled && (aUsage & VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT))
		{
			flagsInfo.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO;
			flagsInfo.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
			allocInfo.pNext = &flagsInfo;
		}
		if(CheckVK(vkAllocateMemory(mDevice, &allocInfo, NULL, &aMemory), "vkAllocateMemory (buffer)")==false)
		{
			vkDestroyBuffer(mDevice, aBuffer, NULL);
			aBuffer = VK_NULL_HANDLE;
			return false;
		}
		vkBindBufferMemory(mDevice, aBuffer, aMemory, 0);

		if(apMapped)
		{
			*apMapped = NULL;
			vkMapMemory(mDevice, aMemory, 0, VK_WHOLE_SIZE, 0, apMapped);
		}
		return true;
	}

	//-----------------------------------------------------------------------

	bool cLowLevelGraphicsVK::CreateImage(	cVKImage &aImage, VkImageType aType, VkImageViewType aViewType, VkFormat aFormat,
											const VkExtent3D &aExtent, uint32_t alMips, uint32_t alLayers,
											VkImageUsageFlags aUsage, VkImageCreateFlags aFlags,
											const VkComponentMapping &aSwizzle)
	{
		VkImageCreateInfo imageInfo = {};
		imageInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
		imageInfo.flags = aFlags;
		imageInfo.imageType = aType;
		imageInfo.format = aFormat;
		imageInfo.extent = aExtent;
		imageInfo.mipLevels = alMips;
		imageInfo.arrayLayers = alLayers;
		imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
		imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
		imageInfo.usage = aUsage;
		imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
		imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
		if(CheckVK(vkCreateImage(mDevice, &imageInfo, NULL, &aImage.mImage), "vkCreateImage")==false) return false;

		VkMemoryRequirements req;
		vkGetImageMemoryRequirements(mDevice, aImage.mImage, &req);

		VkMemoryAllocateInfo allocInfo = {};
		allocInfo.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
		allocInfo.allocationSize = req.size;
		allocInfo.memoryTypeIndex = FindMemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
		if(allocInfo.memoryTypeIndex == 0xFFFFFFFF) allocInfo.memoryTypeIndex = FindMemoryType(req.memoryTypeBits, 0);
		if(CheckVK(vkAllocateMemory(mDevice, &allocInfo, NULL, &aImage.mMemory), "vkAllocateMemory (image)")==false)
		{
			vkDestroyImage(mDevice, aImage.mImage, NULL);
			aImage.mImage = VK_NULL_HANDLE;
			return false;
		}
		vkBindImageMemory(mDevice, aImage.mImage, aImage.mMemory, 0);

		aImage.mFormat = aFormat;
		aImage.mAspect = GetAspectFromFormat(aFormat);
		aImage.mViewType = aViewType;
		aImage.mExtent = aExtent;
		aImage.mlMipLevels = alMips;
		aImage.mlLayers = alLayers;
		aImage.mLayout = VK_IMAGE_LAYOUT_UNDEFINED;
		aImage.mUsage = aUsage;

		//Sampling view (depth only for depth-stencil formats)
		if(aUsage & VK_IMAGE_USAGE_SAMPLED_BIT)
		{
			VkImageViewCreateInfo viewInfo = {};
			viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
			viewInfo.image = aImage.mImage;
			viewInfo.viewType = aViewType;
			viewInfo.format = aFormat;
			viewInfo.components = aSwizzle;
			viewInfo.subresourceRange.aspectMask = (aImage.mAspect & VK_IMAGE_ASPECT_DEPTH_BIT) ? VK_IMAGE_ASPECT_DEPTH_BIT : aImage.mAspect;
			viewInfo.subresourceRange.baseMipLevel = 0;
			viewInfo.subresourceRange.levelCount = alMips;
			viewInfo.subresourceRange.baseArrayLayer = 0;
			viewInfo.subresourceRange.layerCount = alLayers;
			if(CheckVK(vkCreateImageView(mDevice, &viewInfo, NULL, &aImage.mView), "vkCreateImageView")==false) return false;
		}
		return true;
	}

	//-----------------------------------------------------------------------

	VkImageView cLowLevelGraphicsVK::GetAttachmentView(cVKImage &aImage, uint32_t alMip, uint32_t alLayer)
	{
		uint32_t lKey = alMip | (alLayer << 8);
		std::map<uint32_t, VkImageView>::iterator it = aImage.m_mapAttachmentViews.find(lKey);
		if(it != aImage.m_mapAttachmentViews.end()) return it->second;

		VkImageViewCreateInfo viewInfo = {};
		viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
		viewInfo.image = aImage.mImage;
		viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
		viewInfo.format = aImage.mFormat;
		viewInfo.subresourceRange.aspectMask = aImage.mAspect;
		viewInfo.subresourceRange.baseMipLevel = alMip;
		viewInfo.subresourceRange.levelCount = 1;
		viewInfo.subresourceRange.baseArrayLayer = alLayer;
		viewInfo.subresourceRange.layerCount = 1;

		VkImageView view = VK_NULL_HANDLE;
		if(CheckVK(vkCreateImageView(mDevice, &viewInfo, NULL, &view), "vkCreateImageView (attachment)")==false) return VK_NULL_HANDLE;
		aImage.m_mapAttachmentViews[lKey] = view;
		return view;
	}

	//-----------------------------------------------------------------------

	void cLowLevelGraphicsVK::DestroyImage(cVKImage &aImage)
	{
		if(mDevice == VK_NULL_HANDLE || aImage.mImage == VK_NULL_HANDLE) return;

		VkDevice device = mDevice;
		VkImage image = aImage.mImage;
		VkDeviceMemory memory = aImage.mMemory;
		std::vector<VkImageView> vViews;
		if(aImage.mView) vViews.push_back(aImage.mView);
		for(std::map<uint32_t, VkImageView>::iterator it = aImage.m_mapAttachmentViews.begin(); it != aImage.m_mapAttachmentViews.end(); ++it)
			vViews.push_back(it->second);

		DeferDelete([device, image, memory, vViews]() {
			for(size_t i=0; i<vViews.size(); ++i) vkDestroyImageView(device, vViews[i], NULL);
			vkDestroyImage(device, image, NULL);
			vkFreeMemory(device, memory, NULL);
		});

		aImage = cVKImage();
	}

	void cLowLevelGraphicsVK::DestroyBuffer(VkBuffer aBuffer, VkDeviceMemory aMemory)
	{
		if(mDevice == VK_NULL_HANDLE || aBuffer == VK_NULL_HANDLE) return;
		VkDevice device = mDevice;
		DeferDelete([device, aBuffer, aMemory]() {
			vkDestroyBuffer(device, aBuffer, NULL);
			vkFreeMemory(device, aMemory, NULL);
		});
	}

	void cLowLevelGraphicsVK::DeferDelete(const std::function<void()>& aFunc)
	{
		mvFrames[mlCurrentFrame].mvDeletions.push_back(aFunc);
	}

	void cLowLevelGraphicsVK::RunDeletions(int alFrame)
	{
		std::vector<std::function<void()> > vDeletions;
		vDeletions.swap(mvFrames[alFrame].mvDeletions);
		for(size_t i=0; i<vDeletions.size(); ++i) vDeletions[i]();
	}

	//-----------------------------------------------------------------------

	cVKTransientAlloc cLowLevelGraphicsVK::AllocTransient(VkDeviceSize alSize, VkDeviceSize alAlign)
	{
		cFrameData &frame = mvFrames[mlCurrentFrame];
		VkDeviceSize lAlign = std::max(alAlign, (VkDeviceSize)mDeviceProperties.limits.minUniformBufferOffsetAlignment);
		lAlign = std::max(lAlign, (VkDeviceSize)16);

		cVKTransientAlloc alloc;
		for(; frame.mlActiveChunk < frame.mvChunks.size(); ++frame.mlActiveChunk)
		{
			cFrameData::cChunk &chunk = frame.mvChunks[frame.mlActiveChunk];
			VkDeviceSize lOffset = (chunk.mlUsed + lAlign - 1) & ~(lAlign - 1);
			if(lOffset + alSize <= chunk.mlSize)
			{
				chunk.mlUsed = lOffset + alSize;
				alloc.mBuffer = chunk.mBuffer;
				alloc.mOffset = lOffset;
				alloc.mpData = (char*)chunk.mpMapped + lOffset;
				mlTransientUsedSinceSubmit += alSize;
				return alloc;
			}
		}

		cFrameData::cChunk chunk;
		chunk.mlSize = std::max(kTransientChunkSize, alSize);
		chunk.mlUsed = 0;
		if(CreateBuffer(chunk.mlSize,
						VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
						VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
						VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
						chunk.mBuffer, chunk.mMemory, &chunk.mpMapped)==false)
		{
			FatalError("Vulkan: out of memory for transient data!\n");
			return alloc;
		}
		chunk.mlUsed = alSize;
		frame.mvChunks.push_back(chunk);
		frame.mlActiveChunk = frame.mvChunks.size()-1;

		alloc.mBuffer = chunk.mBuffer;
		alloc.mOffset = 0;
		alloc.mpData = chunk.mpMapped;
		mlTransientUsedSinceSubmit += alSize;
		return alloc;
	}

	void cLowLevelGraphicsVK::ResetTransient(int alFrame)
	{
		cFrameData &frame = mvFrames[alFrame];
		VkDeviceSize lKept = 0;
		std::vector<cFrameData::cChunk> vKeep;
		for(size_t i=0; i<frame.mvChunks.size(); ++i)
		{
			cFrameData::cChunk &chunk = frame.mvChunks[i];
			if(lKept + chunk.mlSize <= kTransientKeepSize && chunk.mlSize == kTransientChunkSize)
			{
				chunk.mlUsed = 0;
				lKept += chunk.mlSize;
				vKeep.push_back(chunk);
			}
			else
			{
				vkDestroyBuffer(mDevice, chunk.mBuffer, NULL);
				vkFreeMemory(mDevice, chunk.mMemory, NULL);
			}
		}
		frame.mvChunks.swap(vKeep);
		frame.mlActiveChunk = 0;
	}

	//-----------------------------------------------------------------------

	VkCommandBuffer cLowLevelGraphicsVK::BeginTransfer()
	{
		EndRendering();
		//Avoid unbounded growth of staging memory while loading (no frames are presented then)
		if(mlTransientUsedSinceSubmit > 256*1024*1024) SubmitAndWait();
		return mCmd;
	}

	//-----------------------------------------------------------------------

	void cLowLevelGraphicsVK::TransitionImage(cVKImage &aImage, VkImageLayout aNewLayout)
	{
		if(aImage.mLayout == aNewLayout) return;
		EndRendering();

		VkImageMemoryBarrier2 barrier = {};
		barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
		barrier.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
		barrier.srcAccessMask = aImage.mLayout == VK_IMAGE_LAYOUT_UNDEFINED ? 0 : VK_ACCESS_2_MEMORY_WRITE_BIT;
		barrier.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
		barrier.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
		barrier.oldLayout = aImage.mLayout;
		barrier.newLayout = aNewLayout;
		barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		barrier.image = aImage.mImage;
		barrier.subresourceRange.aspectMask = aImage.mAspect;
		barrier.subresourceRange.baseMipLevel = 0;
		barrier.subresourceRange.levelCount = VK_REMAINING_MIP_LEVELS;
		barrier.subresourceRange.baseArrayLayer = 0;
		barrier.subresourceRange.layerCount = VK_REMAINING_ARRAY_LAYERS;

		VkDependencyInfo depInfo = {};
		depInfo.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
		depInfo.imageMemoryBarrierCount = 1;
		depInfo.pImageMemoryBarriers = &barrier;
		vkCmdPipelineBarrier2(mCmd, &depInfo);

		aImage.mLayout = aNewLayout;
	}

	//-----------------------------------------------------------------------

	void cLowLevelGraphicsVK::ClearImage(cVKImage &aImage)
	{
		BeginTransfer();
		TransitionImage(aImage, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);

		VkImageSubresourceRange range = {};
		range.aspectMask = aImage.mAspect;
		range.levelCount = VK_REMAINING_MIP_LEVELS;
		range.layerCount = VK_REMAINING_ARRAY_LAYERS;

		if(aImage.mAspect & (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT))
		{
			VkClearDepthStencilValue value = {1.0f, 0};
			vkCmdClearDepthStencilImage(mCmd, aImage.mImage, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &value, 1, &range);
		}
		else
		{
			VkClearColorValue value;
			value.float32[0] = 0; value.float32[1] = 0; value.float32[2] = 0; value.float32[3] = 1;
			vkCmdClearColorImage(mCmd, aImage.mImage, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &value, 1, &range);
		}
	}

	//-----------------------------------------------------------------------

	void cLowLevelGraphicsVK::GenerateMipmaps(cVKImage &aImage)
	{
		if(aImage.mlMipLevels <= 1) return;
		if(FormatSupports(aImage.mFormat, VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT |
										  VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT)==false)
		{
			return;
		}

		BeginTransfer();
		TransitionImage(aImage, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);

		int32_t w = (int32_t)aImage.mExtent.width;
		int32_t h = (int32_t)aImage.mExtent.height;
		int32_t d = (int32_t)aImage.mExtent.depth;

		for(uint32_t i=1; i<aImage.mlMipLevels; ++i)
		{
			//Previous level to transfer src
			VkImageMemoryBarrier2 barrier = {};
			barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
			barrier.srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
			barrier.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
			barrier.dstStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
			barrier.dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT;
			barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
			barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
			barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			barrier.image = aImage.mImage;
			barrier.subresourceRange.aspectMask = aImage.mAspect;
			barrier.subresourceRange.baseMipLevel = i-1;
			barrier.subresourceRange.levelCount = 1;
			barrier.subresourceRange.baseArrayLayer = 0;
			barrier.subresourceRange.layerCount = aImage.mlLayers;

			VkDependencyInfo depInfo = {};
			depInfo.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
			depInfo.imageMemoryBarrierCount = 1;
			depInfo.pImageMemoryBarriers = &barrier;
			vkCmdPipelineBarrier2(mCmd, &depInfo);

			int32_t nw = w > 1 ? w/2 : 1;
			int32_t nh = h > 1 ? h/2 : 1;
			int32_t nd = d > 1 ? d/2 : 1;

			VkImageBlit blit = {};
			blit.srcSubresource.aspectMask = aImage.mAspect;
			blit.srcSubresource.mipLevel = i-1;
			blit.srcSubresource.baseArrayLayer = 0;
			blit.srcSubresource.layerCount = aImage.mlLayers;
			blit.srcOffsets[1].x = w; blit.srcOffsets[1].y = h; blit.srcOffsets[1].z = d;
			blit.dstSubresource = blit.srcSubresource;
			blit.dstSubresource.mipLevel = i;
			blit.dstOffsets[1].x = nw; blit.dstOffsets[1].y = nh; blit.dstOffsets[1].z = nd;
			vkCmdBlitImage(mCmd, aImage.mImage, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
						   aImage.mImage, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);
			w = nw; h = nh; d = nd;
		}

		//Bring all levels to the same layout again (all but the last are transfer src)
		VkImageMemoryBarrier2 barriers[2] = {};
		for(int i=0; i<2; ++i)
		{
			barriers[i].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
			barriers[i].srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
			barriers[i].srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT | VK_ACCESS_2_TRANSFER_READ_BIT;
			barriers[i].dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
			barriers[i].dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
			barriers[i].newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
			barriers[i].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			barriers[i].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			barriers[i].image = aImage.mImage;
			barriers[i].subresourceRange.aspectMask = aImage.mAspect;
			barriers[i].subresourceRange.baseArrayLayer = 0;
			barriers[i].subresourceRange.layerCount = aImage.mlLayers;
		}
		barriers[0].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
		barriers[0].subresourceRange.baseMipLevel = 0;
		barriers[0].subresourceRange.levelCount = aImage.mlMipLevels-1;
		barriers[1].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
		barriers[1].subresourceRange.baseMipLevel = aImage.mlMipLevels-1;
		barriers[1].subresourceRange.levelCount = 1;

		VkDependencyInfo depInfo = {};
		depInfo.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
		depInfo.imageMemoryBarrierCount = 2;
		depInfo.pImageMemoryBarriers = barriers;
		vkCmdPipelineBarrier2(mCmd, &depInfo);

		aImage.mLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	}

	//-----------------------------------------------------------------------

	VkSampler cLowLevelGraphicsVK::GetSampler(const cVKSamplerKey& aKey)
	{
		std::map<cVKSamplerKey, VkSampler>::iterator it = m_mapSamplers.find(aKey);
		if(it != m_mapSamplers.end()) return it->second;

		VkSamplerCreateInfo info = {};
		info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
		info.magFilter = aKey.mFilter == eTextureFilter_Nearest ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
		info.minFilter = info.magFilter;
		info.mipmapMode = aKey.mFilter == eTextureFilter_Trilinear ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;

		VkSamplerAddressMode vModes[3];
		uint8_t vWrap[3] = {aKey.mWrapS, aKey.mWrapT, aKey.mWrapR};
		for(int i=0; i<3; ++i)
		{
			switch(vWrap[i])
			{
			case eTextureWrap_Repeat:			vModes[i] = VK_SAMPLER_ADDRESS_MODE_REPEAT; break;
			case eTextureWrap_ClampToBorder:	vModes[i] = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER; break;
			default:							vModes[i] = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE; break;
			}
		}
		info.addressModeU = vModes[0];
		info.addressModeV = vModes[1];
		info.addressModeW = vModes[2];
		info.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
		info.minLod = 0;
		info.maxLod = aKey.mUseMips ? VK_LOD_CLAMP_NONE : 0.0f;
		if(aKey.mAniso > 1 && mDeviceFeatures.samplerAnisotropy && aKey.mUseMips)
		{
			info.anisotropyEnable = VK_TRUE;
			info.maxAnisotropy = std::min((float)aKey.mAniso, mDeviceProperties.limits.maxSamplerAnisotropy);
		}
		if(aKey.mCompare)
		{
			info.compareEnable = VK_TRUE;
			info.compareOp = aKey.mCompare == 2 ? VK_COMPARE_OP_GREATER_OR_EQUAL : VK_COMPARE_OP_LESS_OR_EQUAL;
		}

		VkSampler sampler = VK_NULL_HANDLE;
		CheckVK(vkCreateSampler(mDevice, &info, NULL, &sampler), "vkCreateSampler");
		m_mapSamplers[aKey] = sampler;
		return sampler;
	}

	//-----------------------------------------------------------------------

	//////////////////////////////////////////////////////////////////////////
	// FRAMES AND PRESENTATION
	//////////////////////////////////////////////////////////////////////////

	//-----------------------------------------------------------------------

	void cLowLevelGraphicsVK::BeginFrame()
	{
		mlCurrentFrame = (mlCurrentFrame + 1) % kFramesInFlight;
		cFrameData &frame = mvFrames[mlCurrentFrame];

		vkWaitForFences(mDevice, 1, &frame.mFence, VK_TRUE, UINT64_MAX);
		if(frame.mlSerial > mlCompletedSerial) mlCompletedSerial = frame.mlSerial;
		//The frame fence covers every earlier submission on this in-order queue,
		//so all of this frame's mid-frame submits are guaranteed finished. The
		//other frame's spare slots keep their own pending state.
		for(int i=0; i<kMidFrameSpares; ++i) frame.mbSparePending[i] = false;
		mlSpareIdx = 0;

		RunDeletions(mlCurrentFrame);
		ResetTransient(mlCurrentFrame);
		vkResetCommandPool(mDevice, frame.mPool, 0);

		VkCommandBufferBeginInfo beginInfo = {};
		beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
		beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
		vkBeginCommandBuffer(frame.mCmd, &beginInfo);

		mCmd = frame.mCmd;
		PollMidFrame();
		if(mbRTActive && mpRayTracing) mpRayTracing->OnBeginFrame();
		++mlFrameSerial;
		frame.mlSerial = mlFrameSerial;
		mlTransientUsedSinceSubmit = 0;

		mbRenderingActive = false;
		mBoundPipeline = VK_NULL_HANDLE;
		mbDynamicStateDirty = true;
	}

	//-----------------------------------------------------------------------

	void cLowLevelGraphicsVK::SubmitAndWait()
	{
		EndRendering();

		cFrameData &frame = mvFrames[mlCurrentFrame];
		vkEndCommandBuffer(mCmd);

		vkResetFences(mDevice, 1, &frame.mFence);
		VkSubmitInfo submitInfo = {};
		submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
		submitInfo.commandBufferCount = 1;
		submitInfo.pCommandBuffers = &mCmd;
		CheckVK(vkQueueSubmit(mQueue, 1, &submitInfo, frame.mFence), "vkQueueSubmit");
		vkWaitForFences(mDevice, 1, &frame.mFence, VK_TRUE, UINT64_MAX);

		//All work submitted so far has finished (in-order queue covers every
		//earlier mid-frame submit of either frame)
		mlCompletedSerial = mlFrameSerial;
		for(int f=0; f<kFramesInFlight; ++f)
			for(int i=0; i<kMidFrameSpares; ++i) mvFrames[f].mbSparePending[i] = false;
		for(int i=0; i<kFramesInFlight; ++i) RunDeletions(i);
		ResetTransient(mlCurrentFrame);

		vkResetCommandPool(mDevice, frame.mPool, 0);
		VkCommandBufferBeginInfo beginInfo = {};
		beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
		beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
		vkBeginCommandBuffer(mCmd, &beginInfo);

		//New serial so resources used from now on are not considered finished
		++mlFrameSerial;
		frame.mlSerial = mlFrameSerial;
		mlTransientUsedSinceSubmit = 0;
		mBoundPipeline = VK_NULL_HANDLE;
		mbDynamicStateDirty = true;
	}

	//-----------------------------------------------------------------------

	void cLowLevelGraphicsVK::WaitAndFinishRendering()
	{
		SubmitAndWait();
	}

	//-----------------------------------------------------------------------

	void cLowLevelGraphicsVK::SubmitWork()
	{
		EndRendering();
		cFrameData &frame = mvFrames[mlCurrentFrame];
		vkEndCommandBuffer(mCmd);

		//Spare buffers rotate through a ring; a slot's fence is only waited on
		//when its buffer is about to be reused, i.e. after kMidFrameSpares more
		//submissions. The CPU only stalls when the GPU falls that far behind.
		int slot = mlSpareIdx;
		if(frame.mbSparePending[slot])
		{
			vkWaitForFences(mDevice, 1, &frame.mvSpareFences[slot], VK_TRUE, UINT64_MAX);
			frame.mbSparePending[slot] = false;
		}
		UpdateCompletedSerial();
		vkResetFences(mDevice, 1, &frame.mvSpareFences[slot]);

		VkSubmitInfo submitInfo = {};
		submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
		submitInfo.commandBufferCount = 1;
		submitInfo.pCommandBuffers = &mCmd;
		CheckVK(vkQueueSubmit(mQueue, 1, &submitInfo, frame.mvSpareFences[slot]), "vkQueueSubmit");
		mlInFlightSerial = mlFrameSerial;
		frame.mlSpareSerial[slot] = mlFrameSerial;
		frame.mbSparePending[slot] = true;
		mlSpareIdx = (slot + 1) % kMidFrameSpares;

		//Continue recording into the slot's buffer: it held the submission this
		//slot last tracked, which is guaranteed complete by the fence wait above.
		std::swap(mCmd, frame.mvSpareCmds[slot]);
		vkResetCommandBuffer(mCmd, 0);
		VkCommandBufferBeginInfo beginInfo = {};
		beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
		beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
		vkBeginCommandBuffer(mCmd, &beginInfo);

		++mlFrameSerial;
		frame.mlSerial = mlFrameSerial;
		mBoundPipeline = VK_NULL_HANDLE;
		mbDynamicStateDirty = true;
	}

	//-----------------------------------------------------------------------

	void cLowLevelGraphicsVK::PollMidFrame()
	{
		for(int f=0; f<kFramesInFlight; ++f)
		{
			for(int i=0; i<kMidFrameSpares; ++i)
			{
				if(mvFrames[f].mbSparePending[i] && vkGetFenceStatus(mDevice, mvFrames[f].mvSpareFences[i])==VK_SUCCESS)
					mvFrames[f].mbSparePending[i] = false;
			}
		}
		UpdateCompletedSerial();
	}

	//-----------------------------------------------------------------------

	void cLowLevelGraphicsVK::UpdateCompletedSerial()
	{
		uint64_t lMin = UINT64_MAX;
		for(int f=0; f<kFramesInFlight; ++f)
		{
			for(int i=0; i<kMidFrameSpares; ++i)
			{
				if(mvFrames[f].mbSparePending[i] && mvFrames[f].mlSpareSerial[i] < lMin)
					lMin = mvFrames[f].mlSpareSerial[i];
			}
		}
		mlCompletedSerial = (lMin == UINT64_MAX) ? mlInFlightSerial : lMin - 1;
	}

	//-----------------------------------------------------------------------

	void cLowLevelGraphicsVK::FlushRendering()
	{
		//Unlike GL there is no implicit pipeline drain: recorded commands only
		//execute once submitted. glFlush semantics map to a non-blocking submit;
		//callers poll for their results via the query interface.
		SubmitWork();
	}

	//-----------------------------------------------------------------------

	void cLowLevelGraphicsVK::SwapBuffers()
	{
		EndRendering();
		cFrameData &frame = mvFrames[mlCurrentFrame];

		if(mbSwapchainDirty || mSwapchain == VK_NULL_HANDLE)
		{
			vkDeviceWaitIdle(mDevice);
			DestroySwapchain();
			CreateSwapchain();
		}

		uint32_t lImageIndex = 0;
		bool bPresent = mSwapchain != VK_NULL_HANDLE;
		if(bPresent)
		{
			VkResult res = vkAcquireNextImageKHR(mDevice, mSwapchain, UINT64_MAX, frame.mAcquireSemaphore, VK_NULL_HANDLE, &lImageIndex);
			if(res == VK_ERROR_OUT_OF_DATE_KHR)
			{
				mbSwapchainDirty = true;
				bPresent = false;
			}
			else if(res != VK_SUCCESS && res != VK_SUBOPTIMAL_KHR)
			{
				CheckVK(res, "vkAcquireNextImageKHR");
				bPresent = false;
			}
		}

		if(bPresent)
		{
			VkImage swapImage = mvSwapchainImages[lImageIndex];

			TransitionImage(mBackColor, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);

			VkImageMemoryBarrier2 barrier = {};
			barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
			barrier.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
			barrier.srcAccessMask = 0;
			barrier.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
			barrier.dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
			barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
			barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
			barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			barrier.image = swapImage;
			barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
			barrier.subresourceRange.levelCount = 1;
			barrier.subresourceRange.layerCount = 1;

			VkDependencyInfo depInfo = {};
			depInfo.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
			depInfo.imageMemoryBarrierCount = 1;
			depInfo.pImageMemoryBarriers = &barrier;
			vkCmdPipelineBarrier2(mCmd, &depInfo);

			//Flip vertically: the back buffer is stored bottom-up like in OpenGL
			VkImageBlit blit = {};
			blit.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
			blit.srcSubresource.layerCount = 1;
			blit.srcOffsets[0].x = 0; blit.srcOffsets[0].y = 0; blit.srcOffsets[0].z = 0;
			blit.srcOffsets[1].x = mvScreenSize.x; blit.srcOffsets[1].y = mvScreenSize.y; blit.srcOffsets[1].z = 1;
			blit.dstSubresource = blit.srcSubresource;
			blit.dstOffsets[0].x = 0; blit.dstOffsets[0].y = (int32_t)mSwapchainExtent.height; blit.dstOffsets[0].z = 0;
			blit.dstOffsets[1].x = (int32_t)mSwapchainExtent.width; blit.dstOffsets[1].y = 0; blit.dstOffsets[1].z = 1;
			bool bSameSize = (int)mSwapchainExtent.width == mvScreenSize.x && (int)mSwapchainExtent.height == mvScreenSize.y;
			vkCmdBlitImage(mCmd, mBackColor.mImage, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
						   swapImage, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit,
						   bSameSize ? VK_FILTER_NEAREST : VK_FILTER_LINEAR);

			bool bDump = mbSwapchainTransferSrc &&
						((mlDumpAtFrame >= 0 && mlPresentCounter == (uint64_t)mlDumpAtFrame) ||
						 (mlDumpEvery > 0 && mlPresentCounter % (uint64_t)mlDumpEvery == 0));

			if(bDump)
			{
				cVKTransientAlloc readback = AllocTransient((VkDeviceSize)mvScreenSize.x * mvScreenSize.y * 4, 64);
				if(readback.mpData)
				{
					VkBufferImageCopy region = {};
					region.bufferOffset = readback.mOffset;
					region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
					region.imageSubresource.layerCount = 1;
					region.imageExtent.width = mvScreenSize.x;
					region.imageExtent.height = mvScreenSize.y;
					region.imageExtent.depth = 1;
					vkCmdCopyImageToBuffer(mCmd, mBackColor.mImage, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback.mBuffer, 1, &region);
					cVKPendingTexDump d;
					d.msName = "BACKCOLOR";
					d.mAlloc = readback;
					d.mExtent.width = mvScreenSize.x; d.mExtent.height = mvScreenSize.y; d.mExtent.depth = 1;
					d.mFormat = VK_FORMAT_R8G8B8A8_UNORM;
					mvPendingTexDumps.push_back(d);
				}
			}
			if(bDump && mSwapchainFormat != VK_FORMAT_B8G8R8A8_UNORM && mSwapchainFormat != VK_FORMAT_R8G8B8A8_UNORM) bDump = false;

			barrier.srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
			barrier.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
			barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
			if(bDump)
			{
				//Transition to transfer source and read the presented image back
				barrier.dstStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
				barrier.dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT;
				barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
				vkCmdPipelineBarrier2(mCmd, &depInfo);

				cVKTransientAlloc readback = AllocTransient((VkDeviceSize)mSwapchainExtent.width * mSwapchainExtent.height * 4, 64);
				if(readback.mpData)
				{
					VkBufferImageCopy region = {};
					region.bufferOffset = readback.mOffset;
					region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
					region.imageSubresource.layerCount = 1;
					region.imageExtent.width = mSwapchainExtent.width;
					region.imageExtent.height = mSwapchainExtent.height;
					region.imageExtent.depth = 1;
					vkCmdCopyImageToBuffer(mCmd, swapImage, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback.mBuffer, 1, &region);
					mbPendingFrameDump = true;
					mFrameDumpAlloc = readback;
				}

				barrier.srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
				barrier.srcAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT;
				barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
				barrier.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
				barrier.dstStageMask = VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT;
				barrier.dstAccessMask = 0;
				vkCmdPipelineBarrier2(mCmd, &depInfo);
			}
			else
			{
				barrier.dstStageMask = VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT;
				barrier.dstAccessMask = 0;
				barrier.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
				vkCmdPipelineBarrier2(mCmd, &depInfo);
			}

			if(msDumpTexName.empty()==false &&
			   ((mlDumpAtFrame >= 0 && mlPresentCounter == (uint64_t)mlDumpAtFrame) ||
			    (mlDumpEvery > 0 && mlPresentCounter % (uint64_t)mlDumpEvery == 0)))
			{
				DumpMatchingTextures();
			}
		}

		vkEndCommandBuffer(mCmd);

		VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
		VkSubmitInfo submitInfo = {};
		submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
		submitInfo.commandBufferCount = 1;
		submitInfo.pCommandBuffers = &mCmd;
		if(bPresent)
		{
			submitInfo.waitSemaphoreCount = 1;
			submitInfo.pWaitSemaphores = &frame.mAcquireSemaphore;
			submitInfo.pWaitDstStageMask = &waitStage;
			submitInfo.signalSemaphoreCount = 1;
			submitInfo.pSignalSemaphores = &mvRenderDoneSemaphores[lImageIndex];
		}
		vkResetFences(mDevice, 1, &frame.mFence);
		CheckVK(vkQueueSubmit(mQueue, 1, &submitInfo, frame.mFence), "vkQueueSubmit");
		//mCmd was swapped through the spare ring during mid-frame submits, so it
		//is no longer the originally allocated buffer. Remember whichever buffer
		//holds the tail of this frame's recording: it is the one handle that is
		//guaranteed not to be parked inside mvSpareCmds, and BeginFrame will
		//resume recording into it.
		frame.mCmd = mCmd;

		if(bPresent)
		{
			VkPresentInfoKHR presentInfo = {};
			presentInfo.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
			presentInfo.waitSemaphoreCount = 1;
			presentInfo.pWaitSemaphores = &mvRenderDoneSemaphores[lImageIndex];
			presentInfo.swapchainCount = 1;
			presentInfo.pSwapchains = &mSwapchain;
			presentInfo.pImageIndices = &lImageIndex;
			VkResult res = vkQueuePresentKHR(mQueue, &presentInfo);
			if(res == VK_ERROR_OUT_OF_DATE_KHR || res == VK_SUBOPTIMAL_KHR) mbSwapchainDirty = true;
		}

		++mlPresentCounter;
		if(mbPendingFrameDump)
		{
			//The copy was recorded into this submission, wait for it and write the file
			vkWaitForFences(mDevice, 1, &frame.mFence, VK_TRUE, UINT64_MAX);
			WriteFrameDump();
			mbPendingFrameDump = false;
		}

		BeginFrame();
	}

	//-----------------------------------------------------------------------

	void cLowLevelGraphicsVK::WriteFrameDump()
	{
		tString sPath = msDumpPath;
		if(sPath.find('%') != tString::npos)
		{
			char sBuf[1024];
			snprintf(sBuf, sizeof(sBuf), sPath.c_str(), (unsigned long long)mlPresentCounter);
			sPath = sBuf;
		}
		FILE *pFile = fopen(sPath.c_str(), "wb");
		if(pFile == NULL)
		{
			Warning("Could not open '%s' for the frame dump\n", sPath.c_str());
			return;
		}

		uint32_t lW = mSwapchainExtent.width;
		uint32_t lH = mSwapchainExtent.height;
		fprintf(pFile, "P6\n%u %u\n255\n", lW, lH);

		bool bBGR = mSwapchainFormat == VK_FORMAT_B8G8R8A8_UNORM;
		const unsigned char *pSrc = (const unsigned char*)mFrameDumpAlloc.mpData;
		for(uint32_t y=0; y<lH; ++y)
		{
			const unsigned char *pRow = pSrc + y * lW * 4;
			for(uint32_t x=0; x<lW; ++x)
			{
				unsigned char vRGB[3];
				if(bBGR)
				{
					vRGB[0] = pRow[2]; vRGB[1] = pRow[1]; vRGB[2] = pRow[0];
				}
				else
				{
					vRGB[0] = pRow[0]; vRGB[1] = pRow[1]; vRGB[2] = pRow[2];
				}
				fwrite(vRGB, 1, 3, pFile);
				pRow += 4;
			}
		}
		fclose(pFile);
		Log("Frame dumped to '%s'\n", sPath.c_str());

		//Write pending texture dumps (HPL_VK_DUMP_TEX)
		for(size_t t=0; t<mvPendingTexDumps.size(); ++t)
		{
			cVKPendingTexDump &d = mvPendingTexDumps[t];
			tString sTexPath = "/tmp/texdump_" + d.msName + (d.mFormat == VK_FORMAT_UNDEFINED ? ".bin" : ".ppm");
			for(size_t c=0; c<sTexPath.size(); ++c)
				if(sTexPath[c]=='/' && c > 5) sTexPath[c] = '_';

			FILE *pTF = fopen(sTexPath.c_str(), "wb");
			if(pTF == NULL) continue;
			uint32_t lTW = d.mExtent.width;
			uint32_t lTH = d.mExtent.height;
			const unsigned char *pT = (const unsigned char*)d.mAlloc.mpData;
			if(d.mFormat == VK_FORMAT_UNDEFINED)
			{
				fwrite(pT, 1, lTW*lTH*4, pTF);
				fclose(pTF);
				continue;
			}
			fprintf(pTF, "P6\n%u %u\n255\n", lTW, lTH);
			for(uint32_t y=0; y<lTH; ++y)
			{
				for(uint32_t x=0; x<lTW; ++x)
				{
					unsigned char vRGB[3] = {0,0,0};
					switch(d.mFormat)
					{
					case VK_FORMAT_R8G8B8A8_UNORM:
					case VK_FORMAT_B8G8R8A8_UNORM:
						{
							const unsigned char *pPx = pT + (y*lTW + x)*4;
							if(d.mFormat == VK_FORMAT_B8G8R8A8_UNORM)
								{ vRGB[0]=pPx[2]; vRGB[1]=pPx[1]; vRGB[2]=pPx[0]; }
							else
								{ vRGB[0]=pPx[0]; vRGB[1]=pPx[1]; vRGB[2]=pPx[2]; }
						}
						break;
					case VK_FORMAT_R8_UNORM:
						vRGB[0]=vRGB[1]=vRGB[2]=pT[y*lTW+x];
						break;
					case VK_FORMAT_R16_UNORM:
					case VK_FORMAT_R16_SFLOAT:
					case VK_FORMAT_R16G16_SFLOAT:
						{
							const uint16_t *pPx = (const uint16_t*)pT + (y*lTW+x)*2;
							uint16_t v = *pPx;
							float f = (d.mFormat==VK_FORMAT_R16_SFLOAT || d.mFormat==VK_FORMAT_R16G16_SFLOAT)
									  ? (float)(v & 0x3FF) * (v & 0x8000 ? -1.0f : 1.0f) // rough, just for debugging
									  : (float)v / 65535.0f;
							unsigned char b = (unsigned char)cMath::Clamp(f*255.0f, 0.0f, 255.0f);
							vRGB[0]=vRGB[1]=vRGB[2]=b;
						}
						break;
					case VK_FORMAT_R32_SFLOAT:
						{
							float f = ((const float*)pT)[y*lTW+x];
							unsigned char b = (unsigned char)cMath::Clamp(f*255.0f, 0.0f, 255.0f);
							vRGB[0]=vRGB[1]=vRGB[2]=b;
						}
						break;
					case VK_FORMAT_R16G16B16A16_SFLOAT:
						{
							const uint16_t *pPx = (const uint16_t*)pT + (y*lTW+x)*4;
							for(int c=0;c<3;++c)
							{
								uint16_t h = pPx[c];
								uint32_t s = (h>>15)&1, e = (h>>10)&0x1F, m = h&0x3FF;
								float f = e==0 ? m*5.9604645e-8f : e==31 ? 9999.0f : (float)(1u<<e)* (1024.0f+m)/32768.0f;
								f *= s ? -1.0f : 1.0f;
								vRGB[c] = (unsigned char)cMath::Clamp(f*255.0f, 0.0f, 255.0f);
							}
						}
						break;
					case VK_FORMAT_R32G32B32A32_SFLOAT:
						{
							const float *pPx = (const float*)pT + (y*lTW+x)*4;
							for(int c=0;c<3;++c) vRGB[c] = (unsigned char)cMath::Clamp(pPx[c]*255.0f, 0.0f, 255.0f);
						}
						break;
					case VK_FORMAT_D24_UNORM_S8_UINT:
						{
							uint32_t v = ((const uint32_t*)pT)[y*lTW+x];
							uint32_t lDepth = v & 0xFFFFFF;
							uint32_t lStencil = v >> 24;
							vRGB[0] = (unsigned char)(lDepth >> 16);
							vRGB[1] = (unsigned char)lStencil;
							vRGB[2] = (unsigned char)((lDepth >> 8) & 0xFF);
						}
						break;
					case VK_FORMAT_D32_SFLOAT_S8_UINT:
						{
							const unsigned char *pPx = pT + (y*lTW+x)*5;
							float f;
							memcpy(&f, pPx, 4);
							unsigned char b = (unsigned char)cMath::Clamp(f*255.0f, 0.0f, 255.0f);
							vRGB[0] = b;
							vRGB[1] = pPx[4];
							vRGB[2] = b;
						}
						break;
					case VK_FORMAT_S8_UINT:
						vRGB[1] = pT[y*lTW+x];
						break;
					case VK_FORMAT_X8_D24_UNORM_PACK32:
						{
							uint32_t v = ((const uint32_t*)pT)[y*lTW+x];
							uint32_t lDepth = v & 0xFFFFFF;
							vRGB[0] = (unsigned char)(lDepth >> 16);
							vRGB[2] = (unsigned char)((lDepth >> 8) & 0xFF);
						}
						break;
					case VK_FORMAT_D16_UNORM:
						{
							uint16_t v = ((const uint16_t*)pT)[y*lTW+x];
							vRGB[0]=vRGB[1]=vRGB[2] = (unsigned char)(v >> 8);
						}
						break;
					case VK_FORMAT_D32_SFLOAT:
						{
							float f = ((const float*)pT)[y*lTW+x];
							unsigned char b = (unsigned char)cMath::Clamp(f*255.0f, 0.0f, 255.0f);
							vRGB[0]=vRGB[1]=vRGB[2]=b;
						}
						break;
					default: break;
					}
					fwrite(vRGB, 1, 3, pTF);
				}
			}
			fclose(pTF);
			Log("Texture '%s' dumped to '%s'\n", d.msName.c_str(), sTexPath.c_str());
		}
		mvPendingTexDumps.clear();
	}

	//-----------------------------------------------------------------------

	void cLowLevelGraphicsVK::DumpMatchingTextures()
	{
		//Depth-stencil buffers (registered in VKFrameBuffer.cpp).
		//Depth and stencil aspects are read back separately (clean layout per aspect).
		for(size_t t=0; t<g_vAllVKDepthImages.size(); ++t)
		{
			cVKImage *pImg = g_vAllVKDepthImages[t];
			if(pImg==NULL || pImg->IsValid()==false) continue;
			if(pImg->mExtent.width==0 || pImg->mExtent.height==0) continue;
			if((pImg->mAspect & (VK_IMAGE_ASPECT_DEPTH_BIT|VK_IMAGE_ASPECT_STENCIL_BIT))==0) continue;

			for(int aPass=0; aPass<2; ++aPass)
			{
				VkImageAspectFlagBits lAspect = aPass==0 ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_STENCIL_BIT;
				if((pImg->mAspect & lAspect)==0) continue;

				int lBpp = lAspect==VK_IMAGE_ASPECT_STENCIL_BIT ? 1 : 4;
				cVKTransientAlloc readback = AllocTransient((VkDeviceSize)pImg->mExtent.width * pImg->mExtent.height * lBpp, 64);
				if(readback.mpData == NULL) continue;

				VkImageMemoryBarrier2 barrier = {};
				barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
				barrier.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
				barrier.srcAccessMask = 0;
				barrier.dstStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
				barrier.dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT;
				barrier.oldLayout = pImg->mLayout;
				barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
				barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
				barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
				barrier.image = pImg->mImage;
				barrier.subresourceRange.aspectMask = lAspect;
				barrier.subresourceRange.levelCount = 1;
				barrier.subresourceRange.layerCount = 1;

				VkDependencyInfo depInfo = {};
				depInfo.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
				depInfo.imageMemoryBarrierCount = 1;
				depInfo.pImageMemoryBarriers = &barrier;
				vkCmdPipelineBarrier2(mCmd, &depInfo);

				VkBufferImageCopy region = {};
				region.bufferOffset = readback.mOffset;
				region.imageSubresource.aspectMask = lAspect;
				region.imageSubresource.layerCount = 1;
				region.imageExtent = pImg->mExtent;
				vkCmdCopyImageToBuffer(mCmd, pImg->mImage, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback.mBuffer, 1, &region);

				barrier.srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
				barrier.srcAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT;
				barrier.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
				barrier.dstAccessMask = 0;
				barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
				barrier.newLayout = pImg->mLayout == VK_IMAGE_LAYOUT_UNDEFINED ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL : pImg->mLayout;
				vkCmdPipelineBarrier2(mCmd, &depInfo);
				pImg->mLayout = barrier.newLayout;

				cVKPendingTexDump d;
				char sName[64];
				snprintf(sName, sizeof(sName), "DEPTH%zu_%s", t, aPass==0 ? "d" : "s");
				d.msName = sName;
				d.mAlloc = readback;
				d.mExtent = pImg->mExtent;
				d.mFormat = aPass==0 ? VK_FORMAT_UNDEFINED : VK_FORMAT_S8_UINT; //UNDEFINED => write raw .bin
				mvPendingTexDumps.push_back(d);
			}
		}

		for(size_t t=0; t<g_vAllVKTextures.size(); ++t)
		{
			cVKTexture *pTex = g_vAllVKTextures[t];
			if(pTex==NULL) continue;
			if(msDumpTexName != "*" && pTex->GetName().find(msDumpTexName)==tString::npos) continue;
			cVKImage *pImg = pTex->GetImage(0);
			if(pImg==NULL || pImg->IsValid()==false || (pImg->mAspect & VK_IMAGE_ASPECT_COLOR_BIT)==0) continue;
			if(pImg->mExtent.width==0 || pImg->mExtent.height==0) continue;
			if(pImg->mImage == mBackColor.mImage) continue;

			int lBpp = 0;
			switch(pImg->mFormat)
			{
			case VK_FORMAT_R8_UNORM: lBpp = 1; break;
			case VK_FORMAT_R16_SFLOAT:
			case VK_FORMAT_R16_UNORM: lBpp = 2; break;
			case VK_FORMAT_R16G16_SFLOAT:
			case VK_FORMAT_R32_SFLOAT:
			case VK_FORMAT_R8G8B8A8_UNORM:
			case VK_FORMAT_B8G8R8A8_UNORM: lBpp = 4; break;
			case VK_FORMAT_R16G16B16A16_SFLOAT: lBpp = 8; break;
			case VK_FORMAT_R32G32B32A32_SFLOAT: lBpp = 16; break;
			default: break;
			}
			if(lBpp == 0) continue;

			cVKTransientAlloc readback = AllocTransient((VkDeviceSize)pImg->mExtent.width * pImg->mExtent.height * lBpp, 64);
			if(readback.mpData == NULL) continue;

			VkImageMemoryBarrier2 barrier = {};
			barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
			barrier.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
			barrier.srcAccessMask = 0;
			barrier.dstStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
			barrier.dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT;
			barrier.oldLayout = pImg->mLayout;
			barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
			barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			barrier.image = pImg->mImage;
			barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
			barrier.subresourceRange.levelCount = 1;
			barrier.subresourceRange.layerCount = 1;

			VkDependencyInfo depInfo = {};
			depInfo.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
			depInfo.imageMemoryBarrierCount = 1;
			depInfo.pImageMemoryBarriers = &barrier;
			vkCmdPipelineBarrier2(mCmd, &depInfo);

			VkBufferImageCopy region = {};
			region.bufferOffset = readback.mOffset;
			region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
			region.imageSubresource.layerCount = 1;
			region.imageExtent = pImg->mExtent;
			vkCmdCopyImageToBuffer(mCmd, pImg->mImage, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback.mBuffer, 1, &region);

			barrier.srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
			barrier.srcAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT;
			barrier.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
			barrier.dstAccessMask = 0;
			barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
			barrier.newLayout = pImg->mLayout == VK_IMAGE_LAYOUT_UNDEFINED ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : pImg->mLayout;
			vkCmdPipelineBarrier2(mCmd, &depInfo);
			pImg->mLayout = barrier.newLayout;

			cVKPendingTexDump d;
			d.msName = pTex->GetName();
			d.mAlloc = readback;
			d.mExtent = pImg->mExtent;
			d.mFormat = pImg->mFormat;
			mvPendingTexDumps.push_back(d);
		}
	}

	//-----------------------------------------------------------------------

	//////////////////////////////////////////////////////////////////////////
	// FRAME BUFFER OPERATIONS
	//////////////////////////////////////////////////////////////////////////

	//-----------------------------------------------------------------------

	void cLowLevelGraphicsVK::CopyFrameBufferToTexure(	iTexture* apTex, const cVector2l &avPos,
														const cVector2l &avSize, const cVector2l &avTexOffset)
	{
		if(apTex==NULL) return;
		cVKTexture *pTex = static_cast<cVKTexture*>(apTex);
		cVKImage *pDst = pTex->GetCurrentImage();
		if(pDst == NULL || pDst->IsValid()==false) return;

		cVector2l vSize = avSize;
		if(vSize.x <= 0) vSize.x = mvFrameBufferSize.x;
		if(vSize.y <= 0) vSize.y = mvFrameBufferSize.y;

		cVector2l vPos = mvFrameBufferPos + avPos;
		vPos.y = (mvFrameBufferTotalSize.y - vSize.y)-vPos.y;

		cVector2l vTexPos = avTexOffset;
		vTexPos.y = (apTex->GetHeight() - vSize.y)-vTexPos.y;

		//Source is color attachment 0 of the current target
		cVKImage *pSrc = &mBackColor;
		uint32_t lSrcMip = 0, lSrcLayer = 0;
		if(mpFrameBuffer)
		{
			pSrc = static_cast<cFrameBufferVK*>(mpFrameBuffer)->GetColorImage(0, lSrcMip, lSrcLayer);
			if(pSrc == NULL) return;
		}

		//Clip to both images
		if(vPos.x < 0) { vSize.x += vPos.x; vTexPos.x -= vPos.x; vPos.x = 0; }
		if(vPos.y < 0) { vSize.y += vPos.y; vTexPos.y -= vPos.y; vPos.y = 0; }
		if(vTexPos.x < 0) { vSize.x += vTexPos.x; vPos.x -= vTexPos.x; vTexPos.x = 0; }
		if(vTexPos.y < 0) { vSize.y += vTexPos.y; vPos.y -= vTexPos.y; vTexPos.y = 0; }
		vSize.x = cMath::Min(vSize.x, cMath::Min((int)pSrc->mExtent.width - vPos.x, (int)pDst->mExtent.width - vTexPos.x));
		vSize.y = cMath::Min(vSize.y, cMath::Min((int)pSrc->mExtent.height - vPos.y, (int)pDst->mExtent.height - vTexPos.y));
		if(vSize.x <= 0 || vSize.y <= 0) return;

		BeginTransfer();
		TransitionImage(*pSrc, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
		TransitionImage(*pDst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);

		if(pSrc->mFormat == pDst->mFormat)
		{
			VkImageCopy region = {};
			region.srcSubresource.aspectMask = pSrc->mAspect;
			region.srcSubresource.mipLevel = lSrcMip;
			region.srcSubresource.baseArrayLayer = lSrcLayer;
			region.srcSubresource.layerCount = 1;
			region.srcOffset.x = vPos.x; region.srcOffset.y = vPos.y;
			region.dstSubresource.aspectMask = pDst->mAspect;
			region.dstSubresource.layerCount = 1;
			region.dstOffset.x = vTexPos.x; region.dstOffset.y = vTexPos.y;
			region.extent.width = vSize.x; region.extent.height = vSize.y; region.extent.depth = 1;
			vkCmdCopyImage(mCmd, pSrc->mImage, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
						   pDst->mImage, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
		}
		else
		{
			VkImageBlit blit = {};
			blit.srcSubresource.aspectMask = pSrc->mAspect;
			blit.srcSubresource.mipLevel = lSrcMip;
			blit.srcSubresource.baseArrayLayer = lSrcLayer;
			blit.srcSubresource.layerCount = 1;
			blit.srcOffsets[0].x = vPos.x; blit.srcOffsets[0].y = vPos.y; blit.srcOffsets[0].z = 0;
			blit.srcOffsets[1].x = vPos.x + vSize.x; blit.srcOffsets[1].y = vPos.y + vSize.y; blit.srcOffsets[1].z = 1;
			blit.dstSubresource.aspectMask = pDst->mAspect;
			blit.dstSubresource.layerCount = 1;
			blit.dstOffsets[0].x = vTexPos.x; blit.dstOffsets[0].y = vTexPos.y; blit.dstOffsets[0].z = 0;
			blit.dstOffsets[1].x = vTexPos.x + vSize.x; blit.dstOffsets[1].y = vTexPos.y + vSize.y; blit.dstOffsets[1].z = 1;
			vkCmdBlitImage(mCmd, pSrc->mImage, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
						   pDst->mImage, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_NEAREST);
		}
	}

	//-----------------------------------------------------------------------

	cBitmap* cLowLevelGraphicsVK::CopyFrameBufferToBitmap(const cVector2l &avScreenPos,const cVector2l &avScreenSize)
	{
		cVector2l vSize = avScreenSize;
		if(vSize.x <= 0) vSize.x = mvFrameBufferSize.x;
		if(vSize.y <= 0) vSize.y = mvFrameBufferSize.y;

		cVector2l vPos = mvFrameBufferPos + avScreenPos;
		vPos.y = (mvFrameBufferTotalSize.y - vSize.y)-vPos.y;

		cVKImage *pSrc = &mBackColor;
		uint32_t lSrcMip = 0, lSrcLayer = 0;
		ePixelFormat pixelFormat = ePixelFormat_RGBA;
		if(mpFrameBuffer)
		{
			pSrc = static_cast<cFrameBufferVK*>(mpFrameBuffer)->GetColorImage(0, lSrcMip, lSrcLayer);
			iFrameBufferAttachment *pColorBuffer = mpFrameBuffer->GetColorBuffer(0);
			if(pColorBuffer && pColorBuffer->GetFrameBufferAttachmentType() == eFrameBufferAttachment_Texture)
				pixelFormat = static_cast<iTexture*>(pColorBuffer)->GetPixelFormat();
		}

		cBitmap *pBitmap = hplNew(cBitmap, () );
		pBitmap->CreateData(cVector3l(vSize.x, vSize.y,1),pixelFormat,0,0);
		if(pSrc == NULL) return pBitmap;

		bool bSwapRB = pSrc->mFormat == VK_FORMAT_B8G8R8A8_UNORM;
		if((pSrc->mFormat != VK_FORMAT_R8G8B8A8_UNORM && !bSwapRB) ||
		   (pixelFormat != ePixelFormat_RGBA && pixelFormat != ePixelFormat_RGB))
		{
			Warning("CopyFrameBufferToBitmap: unsupported format, returning empty bitmap\n");
			return pBitmap;
		}

		VkDeviceSize lBytes = (VkDeviceSize)vSize.x * vSize.y * 4;
		VkBuffer buffer; VkDeviceMemory memory; void *pMapped = NULL;
		if(CreateBuffer(lBytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
						VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
						buffer, memory, &pMapped)==false)
		{
			return pBitmap;
		}

		BeginTransfer();
		TransitionImage(*pSrc, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
		VkBufferImageCopy region = {};
		region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		region.imageSubresource.mipLevel = lSrcMip;
		region.imageSubresource.baseArrayLayer = lSrcLayer;
		region.imageSubresource.layerCount = 1;
		region.imageOffset.x = cMath::Max(vPos.x, 0); region.imageOffset.y = cMath::Max(vPos.y, 0);
		region.imageExtent.width = cMath::Min(vSize.x, (int)pSrc->mExtent.width - region.imageOffset.x);
		region.imageExtent.height = cMath::Min(vSize.y, (int)pSrc->mExtent.height - region.imageOffset.y);
		region.imageExtent.depth = 1;
		region.bufferRowLength = vSize.x;
		vkCmdCopyImageToBuffer(mCmd, pSrc->mImage, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer, 1, &region);

		SubmitAndWait();

		unsigned char *pSrcData = (unsigned char*)pMapped;
		unsigned char *pDstData = pBitmap->GetData(0,0)->mpData;
		int lDstBpp = pixelFormat == ePixelFormat_RGB ? 3 : 4;
		for(int i=0; i<vSize.x*vSize.y; ++i)
		{
			unsigned char *s = &pSrcData[i*4];
			unsigned char *d = &pDstData[i*lDstBpp];
			d[0] = bSwapRB ? s[2] : s[0];
			d[1] = s[1];
			d[2] = bSwapRB ? s[0] : s[2];
			if(lDstBpp==4) d[3] = s[3];
		}

		vkDestroyBuffer(mDevice, buffer, NULL);
		vkFreeMemory(mDevice, memory, NULL);
		return pBitmap;
	}

	//-----------------------------------------------------------------------
}
