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

#ifndef HPL_LOWLEVELGRAPHICS_VK_H
#define HPL_LOWLEVELGRAPHICS_VK_H

#include <vulkan/vulkan.h>

#include "SDL2/SDL.h"

#include "graphics/LowLevelGraphics.h"
#include "math/MathTypes.h"

#include <vector>
#include <map>
#include <string>
#include <functional>

namespace hpl {

	class cVKProgram;
	class cVKRayTracing;
	class cVKTexture;
	class cFrameBufferVK;
	class cVertexBufferVK;
	class cVKOcclusionQuery;

	//-------------------------------------------------
	// Vertex input locations shared by every shader (built-in and translated).
	// They mirror the fixed function arrays the GL renderer used.
	enum eVKAttrib
	{
		eVKAttrib_Position = 0,
		eVKAttrib_Normal,
		eVKAttrib_Color0,
		eVKAttrib_Color1,
		eVKAttrib_Tex0,
		eVKAttrib_Tex1,
		eVKAttrib_Tex2,
		eVKAttrib_Tex3,
		eVKAttrib_Tex4,
		eVKAttrib_LastEnum
	};

	// Attribute formats used in the pipeline key
	enum eVKAttribFormat
	{
		eVKAttribFormat_None = 0,
		eVKAttribFormat_Float1,
		eVKAttribFormat_Float2,
		eVKAttribFormat_Float3,
		eVKAttribFormat_Float4,
		eVKAttribFormat_UByte4Norm,
		eVKAttribFormat_Int4,
	};

	// Descriptor bindings of the single (push) descriptor set
	#define kVKBinding_Builtins (0)
	#define kVKBinding_Uniforms (1)
	#define kVKBinding_FirstSampler (2)
	#define kVKMaxSamplers (16)

	// cVKBuiltins fields a shader set actually reads; lets the CPU skip
	// producing values (e.g. the expensive model-view inverse) nobody samples.
	enum eVKBuiltinUse
	{
		eVKBltUse_NormalMatrix		= 1<<0,	// needs inverse-transpose of model-view
		eVKBltUse_ModelViewInverse	= 1<<1,	// needs full inverse of model-view
		eVKBltUse_Inverse			= eVKBltUse_NormalMatrix | eVKBltUse_ModelViewInverse
	};

	//-------------------------------------------------

	// A Vulkan image with the layout it is currently in.
	class cVKImage
	{
	public:
		VkImage mImage = VK_NULL_HANDLE;
		VkDeviceMemory mMemory = VK_NULL_HANDLE;
		VkImageView mView = VK_NULL_HANDLE;
		VkFormat mFormat = VK_FORMAT_UNDEFINED;
		VkImageAspectFlags mAspect = 0;
		VkImageViewType mViewType = VK_IMAGE_VIEW_TYPE_2D;
		VkExtent3D mExtent = {0,0,0};
		uint32_t mlMipLevels = 1;
		uint32_t mlLayers = 1;
		VkImageLayout mLayout = VK_IMAGE_LAYOUT_UNDEFINED;
		VkImageUsageFlags mUsage = 0;
		std::map<uint32_t, VkImageView> m_mapAttachmentViews;

		bool IsValid() const { return mImage != VK_NULL_HANDLE; }
	};

	//-------------------------------------------------

	// Memory handed out from the per frame ring (vertex/index/uniform/staging data)
	class cVKTransientAlloc
	{
	public:
		VkBuffer mBuffer = VK_NULL_HANDLE;
		VkDeviceSize mOffset = 0;
		void *mpData = NULL;
	};

	//-------------------------------------------------

	class cVKSamplerKey
	{
	public:
		uint8_t mFilter;		// eTextureFilter
		uint8_t mUseMips;
		uint8_t mWrapS, mWrapT, mWrapR;
		uint8_t mCompare;		// 0 = none, 1 = LEqual, 2 = GEqual
		uint8_t mAniso;
		uint8_t mPad;

		bool operator<(const cVKSamplerKey& aB) const;
	};

	//-------------------------------------------------

	// Vertex input description for one draw. One binding per attribute location.
	class cVKVertexInput
	{
	public:
		cVKVertexInput();

		void Set(eVKAttrib aLoc, eVKAttribFormat aFmt, VkBuffer aBuffer, VkDeviceSize alOffset, uint32_t alStride);

		uint8_t mvFormat[eVKAttrib_LastEnum];
		uint16_t mvStride[eVKAttrib_LastEnum];
		VkBuffer mvBuffer[eVKAttrib_LastEnum];
		VkDeviceSize mvOffset[eVKAttrib_LastEnum];
	};

	//-------------------------------------------------

	class cVKPipelineKey
	{
	public:
		cVKPipelineKey();
		bool operator<(const cVKPipelineKey& aB) const;

		// Ordered from large to small members and padded explicitly so the
		// key has no implicit padding (it is compared with memcmp).
		uint64_t mlShaderId;
		uint32_t mvColorFormat[kMaxDrawColorBuffers];
		uint32_t mDepthFormat;
		uint32_t mStencilFormat;
		uint16_t mvVtxStride[eVKAttrib_LastEnum];
		uint8_t mvVtxFormat[eVKAttrib_LastEnum];
		uint8_t mTopology;
		uint8_t mbBlend;
		uint8_t mBlendSrcColor, mBlendDstColor, mBlendSrcAlpha, mBlendDstAlpha;
		uint8_t mColorMask;
		uint8_t mlNumColor;
		uint8_t mvPad[5];
	};

	//-------------------------------------------------

	// Linked shader stages ready to be used in pipelines.
	class cVKShaderSet
	{
	public:
		VkShaderModule mVertex = VK_NULL_HANDLE;
		VkShaderModule mFragment = VK_NULL_HANDLE;
		uint64_t mlId = 0;
		uint32_t mlAttribMask = 0;		// which eVKAttrib the vertex shader reads
		int mlNumSamplers = 0;			// number of sampler bindings used
		uint32_t mlBuiltinUse = 0;		// eVKBuiltinUse bitmask
		bool mbHasUserUniforms = false;
	};

	//-------------------------------------------------

	// Built-in values made available to every shader (std140 layout).
	struct cVKBuiltins
	{
		float mtxMVP[16];
		float mtxModelView[16];
		float mtxProjection[16];
		float mtxTexture[16];
		float mtxNormal[16];			// upper 3x3 used
		float mtxModelViewInverse[16];
		float mvClipPlanes[kMaxClipPlanes][4];
		int32_t mvMisc[4];				// x: clip plane mask, y: alpha func, z: FF texture enable mask
		float mvAlphaRef[4];			// x: alpha ref
		float mvTexScale[4][4];			// FF: per unit texcoord scale (rect textures)
		float mvColor[4];				// current color
	};

	//-------------------------------------------------

	class cLowLevelGraphicsVK : public iLowLevelGraphics
	{
		friend class cVKOcclusionQuery;
		friend class cVKRayTracing;
	public:
		cLowLevelGraphicsVK();
		~cLowLevelGraphicsVK();

		/////////////////////////////////////////////////////
		/////////////// GENERAL SETUP ///////////////////////
		/////////////////////////////////////////////////////

		bool Init(	int alWidth, int alHeight, int alDisplay, int alBpp, int abFullscreen, int alMultisampling,
					eGpuProgramFormat aGpuProgramFormat,const tString& asWindowCaption,
					const cVector2l &avWindowPos);

		eGpuProgramFormat GetGpuProgramFormat(){ return mGpuProgramFormat;}

		int GetCaps(eGraphicCaps aType);

		void ShowCursor(bool abX);
		void SetWindowGrab(bool abX);
		void SetRelativeMouse(bool abX);
		void SetWindowCaption(const tString &asName);
		bool GetWindowMouseFocus();
		bool GetWindowInputFocus();
		bool GetWindowIsVisible();

		bool GetFullscreenModeActive() { return mbFullscreen; }

		void SetVsyncActive(bool abX, bool abAdaptive);
		void SetMultisamplingActive(bool abX);

		void SetGammaCorrection(float afX);
		float GetGammaCorrection();

		int GetMultisampling(){ return mlMultisampling;}

		cVector2f GetScreenSizeFloat();
		const cVector2l& GetScreenSizeInt();

		/////////////////////////////////////////////////////
		/////////////// DATA CREATION //////////////////////
		/////////////////////////////////////////////////////

		iFontData* CreateFontData(const tString &asName);
		iTexture* CreateTexture(const tString &asName, eTextureType aType, eTextureUsage aUsage);
		iVertexBuffer* CreateVertexBuffer(	eVertexBufferType aType,
											eVertexBufferDrawType aDrawType,
											eVertexBufferUsageType aUsageType,
											int alReserveVtxSize=0,int alReserveIdxSize=0);
		iGpuProgram* CreateGpuProgram(const tString& asName);
		iGpuShader* CreateGpuShader(const tString& asName, eGpuShaderType aType);
		iFrameBuffer* CreateFrameBuffer(const tString& asName);
		iDepthStencilBuffer* CreateDepthStencilBuffer(const cVector2l& avSize, int alDepthBits, int alStencilBits);
		iOcclusionQuery* CreateOcclusionQuery();

		/////////////////////////////////////////////////////
		/////////// FRAME BUFFER OPERATIONS ///////
		/////////////////////////////////////////////////////

		void ClearFrameBuffer(tClearFrameBufferFlag aFlags);

		void SetClearColor(const cColor& aCol);
		void SetClearDepth(float afDepth);
		void SetClearStencil(int alVal);

		void CopyFrameBufferToTexure(	iTexture* apTex, const cVector2l &avPos,
									const cVector2l &avSize, const cVector2l &avTexOffset=0);
		cBitmap* CopyFrameBufferToBitmap(const cVector2l &avScreenPos=0, const cVector2l &avScreenSize=-1);

		void WaitAndFinishRendering();
		void FlushRendering();
		void SwapBuffers();

		void SetCurrentFrameBuffer(iFrameBuffer* apFrameBuffer, const cVector2l &avPos = 0, const cVector2l& avSize = -1);
		iFrameBuffer* GetCurrentFrameBuffer() { return mpFrameBuffer; }

		void SetFrameBufferDrawTargets(int *apTargets, int alNumOfTargets);

		/////////////////////////////////////////////////////
		/////////// RENDER STATE ////////////////////////////
		/////////////////////////////////////////////////////

		void SetColorWriteActive(bool abR,bool abG,bool abB,bool abA);
		void SetDepthWriteActive(bool abX);

		void SetCullActive(bool abX);
		void SetCullMode(eCullMode aMode);

		void SetDepthTestActive(bool abX);
		void SetDepthTestFunc(eDepthTestFunc aFunc);

		void SetAlphaTestActive(bool abX);
		void SetAlphaTestFunc(eAlphaTestFunc aFunc,float afRef);

		void SetStencilActive(bool abX);
		void SetStencilWriteMask(unsigned int alMask);
		void SetStencil(eStencilFunc aFunc,int alRef, unsigned int aMask,
						eStencilOp aFailOp,eStencilOp aZFailOp,eStencilOp aZPassOp);
		void SetStencilTwoSide(	eStencilFunc aFrontFunc,eStencilFunc aBackFunc,
								int alRef, unsigned int aMask,
								eStencilOp aFrontFailOp,eStencilOp aFrontZFailOp,eStencilOp aFrontZPassOp,
								eStencilOp aBackFailOp,eStencilOp aBackZFailOp,eStencilOp aBackZPassOp);

		void SetScissorActive(bool abX);
		void SetScissorRect(const cVector2l& avPos, const cVector2l& avSize);

		void SetClipPlane(int alIdx, const cPlanef& aPlane);
		cPlanef GetClipPlane(int alIdx);
		void SetClipPlaneActive(int alIdx, bool abX);

		void SetColor(const cColor &aColor);

		void SetBlendActive(bool abX);
		void SetBlendFunc(eBlendFunc aSrcFactor, eBlendFunc aDestFactor);
		void SetBlendFuncSeparate(	eBlendFunc aSrcFactorColor, eBlendFunc aDestFactorColor,
									eBlendFunc aSrcFactorAlpha, eBlendFunc aDestFactorAlpha);

		void SetPolygonOffsetActive(bool abX);
		void SetPolygonOffset(float afBias,float afSlopeScaleBias);

		/////////////////////////////////////////////////////
		/////////// MATRIX //////////////////////////////////
		/////////////////////////////////////////////////////

		void PushMatrix(eMatrix aMtxType);
		void PopMatrix(eMatrix aMtxType);
		void SetIdentityMatrix(eMatrix aMtxType);
		void SetMatrix(eMatrix aMtxType, const cMatrixf& a_mtxA);
		void SetOrthoProjection(const cVector2f& avSize, float afMin, float afMax);
		void SetOrthoProjection(const cVector3f& avMin, const cVector3f& avMax);

		/////////////////////////////////////////////////////
		/////////// TEXTURE OPERATIONS ///////////////////////
		/////////////////////////////////////////////////////

		void SetTexture(unsigned int alUnit,iTexture* apTex);
		void SetActiveTextureUnit(unsigned int alUnit);
		void SetTextureEnv(eTextureParam aParam, int alVal);
		void SetTextureConstantColor(const cColor &aColor);

		/////////////////////////////////////////////////////
		/////////// DRAWING ///////////////////////////////
		/////////////////////////////////////////////////////

		void DrawTriangle(tVertexVec& avVtx);

		void DrawQuad(	const cVector3f &avPos,const cVector2f &avSize, const cColor& aColor=cColor(1,1));
		void DrawQuad(	const cVector3f &avPos,const cVector2f &avSize,
						const cVector2f &avMinTexCoord,const cVector2f &avMaxTexCoord,
						const cColor& aColor=cColor(1,1));
		void DrawQuad(	const cVector3f &avPos,const cVector2f &avSize,
						const cVector2f &avMinTexCoord0,const cVector2f &avMaxTexCoord0,
						const cVector2f &avMinTexCoord1,const cVector2f &avMaxTexCoord1,
						const cColor& aColor=cColor(1,1));

		void DrawQuad(const tVertexVec &avVtx);
		void DrawQuad(const tVertexVec &avVtx, const cColor aCol);
		void DrawQuad(const tVertexVec &avVtx,const float afZ);
		void DrawQuad(const tVertexVec &avVtx,const float afZ,const cColor &aCol);
		void DrawQuadMultiTex(const tVertexVec &avVtx,const tVector3fVec &avExtraUvs);

		void DrawLine(const cVector3f& avBegin, const cVector3f& avEnd, cColor aCol);
		void DrawLine(const cVector3f& avBegin, const cColor& aBeginCol, const cVector3f& avEnd, const cColor& aEndCol);

		void DrawBoxMinMax(const cVector3f& avMin, const cVector3f& avMax, cColor aCol);
		void DrawSphere(const cVector3f& avPos, float afRadius, cColor aCol);
		void DrawSphere(const cVector3f& avPos, float afRadius, cColor aColX, cColor aColY, cColor aColZ);

		void DrawLineQuad(const cRect2f& aRect, float afZ, cColor aCol);
		void DrawLineQuad(const cVector3f &avPos,const cVector2f &avSize, cColor aCol);

		/////////////////////////////////////////////////////
		/////////// VERTEX BATCHING /////////////////////////
		/////////////////////////////////////////////////////

		void AddVertexToBatch(const cVertex *apVtx);
		void AddVertexToBatch(const cVertex *apVtx, const cVector3f* avTransform);
		void AddVertexToBatch(const cVertex *apVtx, const cMatrixf* aMtx);

		void AddVertexToBatch_Size2D(const cVertex *apVtx, const cVector3f* avTransform,
										const cColor* apCol,const float& mfW, const float& mfH);

		void AddVertexToBatch_Raw(	const cVector3f& avPos, const cColor &aColor,
									const cVector3f& avTex);

		void AddTexCoordToBatch(unsigned int alUnit,const cVector3f *apCoord);
		void SetBatchTextureUnitActive(unsigned int alUnit,bool abActive);

		void AddIndexToBatch(int alIndex);

		void FlushTriBatch(tVtxBatchFlag aTypeFlags, bool abAutoClear=true);
		void FlushQuadBatch(tVtxBatchFlag aTypeFlags, bool abAutoClear=true);
		void ClearBatch();

		/////////////////////////////////////////////////////
		/////////// VULKAN INTERNALS ////////////////////////
		/////////////////////////////////////////////////////

		VkDevice GetDevice(){ return mDevice; }
		VkPhysicalDevice GetPhysicalDevice(){ return mPhysicalDevice; }
		const VkPhysicalDeviceProperties& GetDeviceProperties(){ return mDeviceProperties; }

		bool FormatSupports(VkFormat aFormat, VkFormatFeatureFlags aFeatures);
		VkFormat GetDepthStencilFormat(){ return mDepthStencilFormat; }
		VkFormat GetDepthOnlyFormat(int alBits);

		uint32_t FindMemoryType(uint32_t alTypeBits, VkMemoryPropertyFlags aProps);
		bool CreateBuffer(	VkDeviceSize alSize, VkBufferUsageFlags aUsage, VkMemoryPropertyFlags aProps,
							VkBuffer &aBuffer, VkDeviceMemory &aMemory, void **apMapped);
		bool CreateImage(	cVKImage &aImage, VkImageType aType, VkImageViewType aViewType, VkFormat aFormat,
							const VkExtent3D &aExtent, uint32_t alMips, uint32_t alLayers,
							VkImageUsageFlags aUsage, VkImageCreateFlags aFlags,
							const VkComponentMapping &aSwizzle);
		VkImageView GetAttachmentView(cVKImage &aImage, uint32_t alMip, uint32_t alLayer);

		uint32_t AllocQuerySlot();
		void FreeQuerySlot(uint32_t alSlot);

		void DestroyImage(cVKImage &aImage);
		void DestroyBuffer(VkBuffer aBuffer, VkDeviceMemory aMemory);
		void DeferDelete(const std::function<void()>& aFunc);

		cVKTransientAlloc AllocTransient(VkDeviceSize alSize, VkDeviceSize alAlign=16);

		// Returns the command buffer for transfer work (ends any active rendering).
		VkCommandBuffer BeginTransfer();
		void TransitionImage(cVKImage &aImage, VkImageLayout aNewLayout);
		void ClearImage(cVKImage &aImage);
		void GenerateMipmaps(cVKImage &aImage);

		VkSampler GetSampler(const cVKSamplerKey& aKey);

		uint64_t GetFrameSerial(){ return mlFrameSerial; }
		uint64_t GetCompletedSerial(){ return mlCompletedSerial; }
		uint64_t GetInFlightSerial(){ return mlInFlightSerial; }

		// Submits recorded work and waits for the GPU to finish it.
		void SubmitAndWait();
		// Submits recorded work without waiting; results become queryable once
		// the in-flight fence signals (see PollMidFrame).
		void SubmitWork();
		void PollMidFrame();
		void UpdateCompletedSerial();

		bool CompileGLSL(const std::string& asSource, VkShaderStageFlagBits aStage, const tString& asName,
						 std::vector<uint32_t>& avSpirv, std::string &asErrors);
		VkShaderModule CreateShaderModule(const std::vector<uint32_t>& avSpirv);
		uint64_t NewShaderId(){ return ++mlShaderIdCount; }
		static const char* GetBuiltinBlockGLSL();

		void SetCurrentProgram(cVKProgram *apProgram);
		cVKProgram* GetCurrentProgram(){ return mpCurrentProgram; }
		void OnProgramDestroyed(cVKProgram *apProgram);
		void OnFrameBufferDestroyed(cFrameBufferVK *apFrameBuffer);
		void OnTextureDestroyed(cVKTexture *apTexture);
		void OnFrameBufferChanged(cFrameBufferVK *apFrameBuffer);

		void DrawVertexBuffer(	cVertexBufferVK *apBuffer, VkPrimitiveTopology aTopology,
								const cVKVertexInput& aInput, VkBuffer aIndexBuffer, VkDeviceSize alIndexOffset,
								uint32_t alIndexCount);

		/////////////////////////////////////////////////////
		/////////// RAY TRACING /////////////////////////////
		/////////////////////////////////////////////////////

		// Enables/disables the ray tracing pass at runtime. Only has an effect
		// when the device was created with ray tracing support (config request
		// at startup + hardware support).
		void SetRayTracingActive(bool abX);
		bool GetRayTracingActive(){ return mbRTActive; }
		// The extensions were enabled at device creation.
		bool GetRayTracingDeviceEnabled(){ return mbRTDeviceEnabled; }
		// The GPU supports the required ray tracing extensions.
		bool GetRayTracingSupported(){ return mbRTSupported; }
		cVKRayTracing* GetRayTracing(){ return mpRayTracing; }
		void OnVertexBufferDestroyed(cVertexBufferVK *apBuffer);

		// Renderer driven ray tracing (iLowLevelGraphics overrides)
		void RT_BeginScene(const cMatrixf &aViewMtx, const cMatrixf &aProjMtx, float afFarPlane);
		void RT_AddInstance(iVertexBuffer *apVB, const cMatrixf *apWorldMtx, bool abShadowCaster=true);
		bool RT_RenderAO(	iFrameBuffer *apTarget, iTexture *apNormalTex, iTexture *apDepthTex,
							const cVector2l &avTargetSize, float afRadius, float afIntensity, int alRays);
		bool RT_RenderShadowMask(	iFrameBuffer *apTarget, iTexture *apNormalTex, iTexture *apDepthTex,
									const cVector2l &avTargetSize, const cRect2l &aClipRect,
									const cVector3f &avLightPosWorld, float afLightRadius,
									float afSourceRadius, int alRays);
		bool RT_RenderReflections(	iFrameBuffer *apTarget, iTexture *apNormalTex, iTexture *apDepthTex,
									iTexture *apSpecTex, iTexture *apSceneColorTex,
									const cVector2l &avTargetSize, float afIntensity,
									float afMaxDistance, int alRays);

		VkCommandBuffer GetCmd(){ return mCmd; }
		int GetFrameIndex(){ return mlCurrentFrame; }
		void PushDescriptors(	VkCommandBuffer aCmd, VkPipelineBindPoint aBindPoint, VkPipelineLayout aLayout,
								uint32_t alSet, uint32_t alCount, const VkWriteDescriptorSet *apWrites)
		{
			mpCmdPushDescriptorSet(aCmd, aBindPoint, aLayout, alSet, alCount, apWrites);
		}

	private:
		/////////////////////////////////////
		// Setup helpers
		bool CreateInstance();
		bool PickPhysicalDevice();
		bool CreateDevice();
		bool CreateSwapchain();
		void DestroySwapchain();
		bool CreateBackbuffer();
		bool CreateFrameResources();
		bool CreatePipelineLayout();
		bool CreateBuiltinShaders();
		bool CreateDummyTextures();
		void BeginFrame();
		void EndFrameAndPresent();
		void ResetTransient(int alFrame);
		void RunDeletions(int alFrame);

		/////////////////////////////////////
		// Rendering scope
		void BeginRenderingIfNeeded();
		void EndRendering();
		void GetTargetImages(cVKImage **apColor, int &alNumColor, cVKImage **apDepth, uint32_t *apColorMip, uint32_t *apColorLayer,
							 uint32_t &alDepthMip, uint32_t &alDepthLayer, cVector2l &avTargetSize);

		/////////////////////////////////////
		// Draw helpers
		bool PrepareDraw(VkPrimitiveTopology aTopology, const cVKVertexInput& aInput);
		VkPipeline GetPipeline(const cVKPipelineKey& aKey, const cVKShaderSet *apShaders);
		void UpdateBuiltins(cVKBuiltins &aBuiltins, uint32_t aBuiltinUse);
		void ApplyDynamicState();
		void FlushImmediate(VkPrimitiveTopology aTopology);
		void ImmVertex(const cVector3f& avPos, const cColor& aCol, const cVector3f& avTex0,
					   const cVector3f& avTex1=cVector3f(0,0,0), const cVector3f& avTex2=cVector3f(0,0,0));
		void FlushBatch(bool abQuads, tVtxBatchFlag aTypeFlags, bool abAutoClear);
		cMatrixf GetZFixedProjection();

		/////////////////////////////////////
		// Window & general
		SDL_Window *mpWindow;
		cVector2l mvScreenSize;
		int mlDisplay;
		int mlMultisampling;
		int mlBpp;
		bool mbFullscreen;
		bool mbGrab;
		bool mbVsync;
		bool mbAdaptiveVsync;
		float mfGammaCorrection;
		eGpuProgramFormat mGpuProgramFormat;
		bool mbInitHasBeenRun;

		/////////////////////////////////////
		// Vulkan core objects
		VkInstance mInstance;
		VkSurfaceKHR mSurface;
		VkPhysicalDevice mPhysicalDevice;
		VkPhysicalDeviceProperties mDeviceProperties;
		VkPhysicalDeviceFeatures mDeviceFeatures;
		VkPhysicalDeviceMemoryProperties mMemoryProperties;
		VkDevice mDevice;
		VkQueue mQueue;
		uint32_t mlQueueFamily;
		VkFormat mDepthStencilFormat;
		PFN_vkCmdPushDescriptorSetKHR mpCmdPushDescriptorSet;

		/////////////////////////////////////
		// Swapchain
		VkSwapchainKHR mSwapchain;
		VkFormat mSwapchainFormat;
		VkExtent2D mSwapchainExtent;
		std::vector<VkImage> mvSwapchainImages;
		std::vector<VkSemaphore> mvRenderDoneSemaphores;
		bool mbSwapchainDirty;
		bool mbSwapchainTransferSrc;

		/////////////////////////////////////
		// Default frame buffer (GL style, bottom-up layout)
		cVKImage mBackColor;
		cVKImage mBackDepth;

		/////////////////////////////////////
		// Debug frame dumping (HPL_VK_DUMP_* env vars)
		uint64_t mlPresentCounter = 0;
		int mlDumpAtFrame = -1;
		int mlDumpEvery = 0;
		tString msDumpPath;
		bool mbPendingFrameDump = false;
		cVKTransientAlloc mFrameDumpAlloc;
		void WriteFrameDump();

		//Texture dumping (HPL_VK_DUMP_TEX=name-substring or '*')
		tString msDumpTexName;
		class cVKPendingTexDump
		{
		public:
			tString msName;
			cVKTransientAlloc mAlloc;
			VkExtent3D mExtent;
			VkFormat mFormat;
		};
		std::vector<cVKPendingTexDump> mvPendingTexDumps;
		void DumpMatchingTextures();

		/////////////////////////////////////
		// Frames in flight
		static const int kMidFrameSpares = 8;
		class cFrameData
		{
		public:
			VkCommandPool mPool = VK_NULL_HANDLE;
			VkCommandBuffer mCmd = VK_NULL_HANDLE;
			VkCommandBuffer mvSpareCmds[kMidFrameSpares] = {};
			//Spare fences/tracking live per frame like the buffers: waiting on
			//mFence then provably retires every mid-frame submit of this frame.
			VkFence mvSpareFences[kMidFrameSpares] = {};
			bool mbSparePending[kMidFrameSpares] = {};
			uint64_t mlSpareSerial[kMidFrameSpares] = {};
			VkFence mFence = VK_NULL_HANDLE;
			VkSemaphore mAcquireSemaphore = VK_NULL_HANDLE;
			uint64_t mlSerial = 0;

			class cChunk
			{
			public:
				VkBuffer mBuffer;
				VkDeviceMemory mMemory;
				void *mpMapped;
				VkDeviceSize mlSize;
				VkDeviceSize mlUsed;
			};
			std::vector<cChunk> mvChunks;
			size_t mlActiveChunk = 0;
			std::vector<std::function<void()> > mvDeletions;
		};
		static const int kFramesInFlight = 2;
		cFrameData mvFrames[kFramesInFlight];
		int mlCurrentFrame;
		VkCommandBuffer mCmd;
		int mlSpareIdx;
		uint64_t mlInFlightSerial;
		uint64_t mlFrameSerial;
		uint64_t mlCompletedSerial;
		VkDeviceSize mlTransientUsedSinceSubmit;

		/////////////////////////////////////
		// Pipelines and shaders
		VkDescriptorSetLayout mDescriptorSetLayout;
		VkPipelineLayout mPipelineLayout;
		VkPipelineCache mPipelineCache;
		std::map<cVKPipelineKey, VkPipeline> m_mapPipelines;
		std::map<cVKSamplerKey, VkSampler> m_mapSamplers;
		uint64_t mlShaderIdCount;
		cVKShaderSet mFixedFunctionShaders;
		void *mpShaderCompiler;

		cVKImage mDummy2D;
		cVKImage mDummyCube;
		cVKImage mDummy3D;
		VkSampler mDummySampler;

		VkQueryPool mQueryPool;
		std::vector<uint32_t> mvFreeQuerySlots;
		std::vector<uint32_t> mvOpenQueries;	//query slots begun inside the current render pass

		/////////////////////////////////////
		// Rendering state
		bool mbRenderingActive;
		VkPipeline mBoundPipeline;
		bool mbDynamicStateDirty;
		bool mbViewportDirty;	// render target rect changed: re-emit viewport+scissor
		cVKPipelineKey mCurrentTargetKey;	// only the attachment format part is used

		iFrameBuffer* mpFrameBuffer;
		cVector2l mvFrameBufferPos;
		cVector2l mvFrameBufferSize;
		cVector2l mvFrameBufferTotalSize;
		cVector2l mvRenderAreaSize;
		cVKTransientAlloc mDefaultAttribs;
		uint64_t mlDefaultAttribsSerial;
		cColor mDefaultAttribsColor;

		cColor mClearColor;
		float mfClearDepth;
		int mlClearStencil;

		bool mvColorWrite[4];
		bool mbDepthWrite;
		bool mbCullActive;
		eCullMode mCullMode;
		bool mbDepthTestActive;
		eDepthTestFunc mDepthTestFunc;
		bool mbAlphaTestActive;
		eAlphaTestFunc mAlphaTestFunc;
		float mfAlphaTestFuncRef;
		bool mbScissorActive;
		cVector2l mvScissorPos;
		cVector2l mvScissorSize;
		bool mbBlendActive;
		eBlendFunc mBlendSrcColor, mBlendDstColor, mBlendSrcAlpha, mBlendDstAlpha;
		bool mbPolygonOffsetActive;
		float mfPolygonOffsetBias;
		float mfPolygonOffsetSlope;

		bool mbStencilActive;
		unsigned int mlStencilWriteMask;
		unsigned int mlStencilCompareMask;
		int mlStencilRef;
		eStencilFunc mStencilFunc[2];
		eStencilOp mStencilFailOp[2], mStencilZFailOp[2], mStencilZPassOp[2];

		cPlanef mvClipPlanes[kMaxClipPlanes];
		cPlanef mvEyeClipPlanes[kMaxClipPlanes];
		bool mvClipPlaneActive[kMaxClipPlanes];

		cColor mCurrentColor;

		/////////////////////////////////////
		// Ray tracing (VK_KHR_acceleration_structure + ray query AO)
		cVKRayTracing *mpRayTracing;
		bool mbRTSupported;
		bool mbRTDeviceEnabled;
		bool mbRTActive;

		std::vector<cMatrixf> mvMatrixStack[eMatrix_LastEnum];

		iTexture* mvTextures[kMaxTextureUnits];
		unsigned int mlActiveTextureUnit;

		cVKProgram *mpCurrentProgram;

		/////////////////////////////////////
		// Immediate mode
		class cImmVertex
		{
		public:
			float pos[3];
			float col[4];
			float tex0[3];
			float tex1[3];
			float tex2[3];
			float norm[3];
		};
		std::vector<cImmVertex> mvImmVertices;

		/////////////////////////////////////
		// Batching (same layout as the GL renderer used)
		float* mpVertexArray;
		unsigned int mlVertexCount;
		unsigned int* mpIndexArray;
		unsigned int mlIndexCount;
		unsigned int mlBatchStride;
		float *mpTexCoordArray[kMaxTextureUnits];
		bool mbTexCoordArrayActive[kMaxTextureUnits];
		unsigned int mlTexCoordArrayCount[kMaxTextureUnits];
		unsigned int mlBatchArraySize;
	};

	//-------------------------------------------------

	extern eVKAttrib GetVKAttribFromVertexElement(eVertexBufferElement aElement);
	extern VkFormat GetVKAttribVkFormat(eVKAttribFormat aFormat);

};
#endif // HPL_LOWLEVELGRAPHICS_VK_H
