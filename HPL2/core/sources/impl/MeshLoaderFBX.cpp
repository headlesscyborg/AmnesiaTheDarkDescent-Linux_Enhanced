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
 *
 * Amnesia: The Dark Descent is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 * 
 * You should have received a copy of the GNU General Public License
 * along with Amnesia: The Dark Descent.  If not, see <https://www.gnu.org/licenses/>.
 */

#include "impl/MeshLoaderFBX.h"

#include <map>
#include <set>
#include <tuple>
#include <cstring>

#include "system/LowLevelSystem.h"
#include "system/String.h"
#include "system/Platform.h"

#include "resources/MaterialManager.h"
#include "resources/MeshManager.h"
#include "resources/Resources.h"
#include "resources/FileSearcher.h"

#include "graphics/LowLevelGraphics.h"
#include "graphics/VertexBuffer.h"
#include "graphics/Mesh.h"
#include "graphics/SubMesh.h"

#include "graphics/Material.h"
#include "graphics/Skeleton.h"
#include "graphics/Bone.h"
#include "graphics/Animation.h"
#include "graphics/AnimationTrack.h"

#include "impl/MeshLoaderMSH.h"

#include "math/Math.h"

namespace hpl {

	//-----------------------------------------------------------------------

	static cMatrixf UfbxToHpl(const ufbx_matrix &aM)
	{
		//ufbx_matrix is a 4x3 column-major affine transform.
		cMatrixf mtxOut = cMatrixf::Identity;
		for(int col=0; col<4; col++)
		{
			mtxOut.m[0][col] = (float)aM.cols[col].x;
			mtxOut.m[1][col] = (float)aM.cols[col].y;
			mtxOut.m[2][col] = (float)aM.cols[col].z;
		}
		return mtxOut;
	}

	//-----------------------------------------------------------------------

	static cMatrixf UfbxToHplTransform(const ufbx_transform &aT)
	{
		ufbx_matrix mtx = ufbx_transform_to_matrix(&aT);
		return UfbxToHpl(mtx);
	}

	//-----------------------------------------------------------------------

	static cMatrixf StripMatrixScale(const cMatrixf &aMtx)
	{
		//Orthonormalize the basis columns to remove any scale.
		cMatrixf mtxOut = aMtx;
		for(int col=0; col<3; col++)
		{
			cVector3f vAxis(mtxOut.m[0][col], mtxOut.m[1][col], mtxOut.m[2][col]);
			float fLen = vAxis.Length();
			if(fLen > kEpsilonf) vAxis = vAxis / fLen;
			mtxOut.m[0][col] = vAxis.x;
			mtxOut.m[1][col] = vAxis.y;
			mtxOut.m[2][col] = vAxis.z;
		}
		return mtxOut;
	}

	//-----------------------------------------------------------------------

	typedef std::map< ufbx_node*, cBone* > tUfbxNodeBoneMap;
	typedef std::set< const ufbx_node* > tUfbxNodeSet;

	//////////////////////////////////////////////////////////////////////////
	// CONSTRUCTORS
	//////////////////////////////////////////////////////////////////////////

	//-----------------------------------------------------------------------
	
	cMeshLoaderFBX::cMeshLoaderFBX(iLowLevelGraphics *apLowLevelGraphics, cMeshLoaderMSH *apMeshLoaderMSH, bool abLoadAndSaveMSHFormat) : iMeshLoader(apLowLevelGraphics)
	{
		mpMeshLoaderMSH = apMeshLoaderMSH;
		mbLoadAndSaveMSHFormat = abLoadAndSaveMSHFormat;

		AddSupportedExtension("fbx");

		mbLog = true;
	}
	
	//-----------------------------------------------------------------------

	cMeshLoaderFBX::~cMeshLoaderFBX()
	{
	}

	//-----------------------------------------------------------------------

	//////////////////////////////////////////////////////////////////////////
	// PUBLIC METHODS
	//////////////////////////////////////////////////////////////////////////

	//-----------------------------------------------------------------------
	
	cMesh* cMeshLoaderFBX::LoadMesh(const tWString& asFile, tMeshLoadFlag aFlags)
	{
		/////////////////////////////////////////////////
		// TRY USING MSH LOADER
		if(mbLoadAndSaveMSHFormat)
		{
			tWString sMSHFile = cString::SetFileExtW(asFile, _W("msh"));
			cDate currentDate = cPlatform::FileModifiedDate(asFile);
			cDate mshDate = cPlatform::FileModifiedDate(sMSHFile);
			
			if(cResources::GetForceCacheLoadingAndSkipSaving() || mshDate > currentDate || cPlatform::FileExists(asFile)==false)
			{
				cMesh *pMesh = mpMeshLoaderMSH->LoadMesh(sMSHFile, aFlags);
				if(pMesh)
				{
					pMesh->SetFullPath(asFile);//Use fbx as full path! (otherwise file will be loaded several times!)
					return pMesh;
				}
			}
		}

		/////////////////////////////////////////////////
		// LOAD FBX SCENE
		ufbx_error lError;
		ufbx_load_opts lOpts = {0};
		lOpts.generate_missing_normals = true;
		lOpts.evaluate_skinning = false;

		ufbx_scene *pScene = ufbx_load_file(cString::To8Char(asFile).c_str(), &lOpts, &lError);
		if(pScene == NULL)
		{
			Error("Failed to load FBX file '%s': %s\n", cString::To8Char(asFile).c_str(), lError.description.data);
			return NULL;
		}

		tSubMeshDataList lstSubData;

		cSkeleton* pSkeleton = new cSkeleton();
		
		if(mbLog)Log("Loading skeleton '%s':\n", cString::To8Char(asFile).c_str());
		BuildSkeleton(pScene, pSkeleton);
		
		//Check if any bones where found.
		if(pSkeleton->GetRootBone()->GetChildIterator().HasNext() == false)
		{
			delete pSkeleton;
			pSkeleton = NULL;
		}

		//Go through all nodes
		if(mbLog)Log("Loading scene '%s':\n", cString::To8Char(asFile).c_str());
		LoadSceneRec(&lstSubData, pSkeleton, pScene->root_node, false);

		//Clean up
		ufbx_free_scene(pScene);
		
		//Create the mesh
		cMesh *pMesh = hplNew( cMesh, (cString::To8Char(asFile), asFile, mpMaterialManager,mpAnimationManager) );
		
		//Set skeleton.
		if(pSkeleton) pMesh->SetSkeleton(pSkeleton);

		tSubMeshDataListIt it = lstSubData.begin();
		for(;it != lstSubData.end();it++)
		{
			cSubMeshData& subData = *it;
			
			cSubMesh * pSubMesh = pMesh->CreateSubMesh(subData.msName);
            
			pSubMesh->SetVertexBuffer(subData.mpVtxBuffer);

			for(int i=0; i < (int)subData.mvVtxBonePairs.size(); i++)
			{
				cVertexBonePair VBPair;
				VBPair.boneIdx = subData.mvVtxBonePairs[i].boneIdx;
				VBPair.vtxIdx = subData.mvVtxBonePairs[i].vtxIdx;
				VBPair.weight = subData.mvVtxBonePairs[i].weight;

				pSubMesh->AddVertexBonePair(VBPair);
			}

			cMaterial *pMaterial = mpMaterialManager->CreateMaterial(subData.msMaterial);
			if(pMaterial)
			{
				pSubMesh->SetMaterial(pMaterial);
				pSubMesh->SetMaterialName(pMaterial->GetName());
			}
			else
			{
				pSubMesh->SetMaterialName("");
			}

			pSubMesh->Compile();
		}
		
		//Setup the joints (create new vertex coords, etc)
		if(pSkeleton) pMesh->CompileBonesAndSubMeshes();

		/////////////////////////////////////////////////
		// SAVE MSH FORMAT
		if(	cResources::GetForceCacheLoadingAndSkipSaving()==false && mbLoadAndSaveMSHFormat )
		{
			tWString sMSHFile = cString::SetFileExtW(asFile, _W("msh"));
			
			mpMeshLoaderMSH->SaveMesh(pMesh, sMSHFile);
		}
				
		return pMesh;
	}

	//-----------------------------------------------------------------------

	cAnimation* cMeshLoaderFBX::LoadAnimation(const tWString& asFile)
	{
		/////////////////////////////////////////////////
		// TRY USING MSH LOADER
		if(mbLoadAndSaveMSHFormat)
		{
			tWString sMSHFile = cString::SetFileExtW(asFile, _W("anm"));
			cDate currentDate = cPlatform::FileModifiedDate(asFile);
			cDate mshDate = cPlatform::FileModifiedDate(sMSHFile);

			if(	cResources::GetForceCacheLoadingAndSkipSaving() ||
				mshDate > currentDate || cPlatform::FileExists(asFile)==false)
			{
				cAnimation *pAnim = mpMeshLoaderMSH->LoadAnimation(sMSHFile);
				if(pAnim)
				{
					pAnim->SetFullPath(asFile);//Use fbx as full path! (otherwise file will be loaded several times!)
					return pAnim;
				}
			}
		}

		/////////////////////////////////////////////////
		// LOAD FBX SCENE
		ufbx_error lError;
		ufbx_load_opts lOpts = {0};
		lOpts.generate_missing_normals = true;
		lOpts.evaluate_skinning = false;

		ufbx_scene *pScene = ufbx_load_file(cString::To8Char(asFile).c_str(), &lOpts, &lError);
		if(pScene == NULL)
		{
			Error("Failed to load FBX file '%s': %s\n", cString::To8Char(asFile).c_str(), lError.description.data);
			return NULL;
		}

		cSkeleton* pSkeleton = new cSkeleton();
		
		if(mbLog)Log("Loading skeleton '%s':\n", cString::To8Char(asFile).c_str());
		BuildSkeleton(pScene, pSkeleton);
		
		//Check if any bones where found.
		if(pSkeleton->GetRootBone()->GetChildIterator().HasNext() == false)
		{
			delete pSkeleton;
			pSkeleton = NULL;
		}

		//Load animations
		cAnimation *pAnimation = LoadAnimations(pScene, asFile, pSkeleton);

		//Clean up
		ufbx_free_scene(pScene);
		
		if(pSkeleton) hplDelete(pSkeleton);

		if(pAnimation == NULL) return NULL;

		/////////////////////////////////////////////////
		// SAVE MSH FORMAT
		if(cResources::GetForceCacheLoadingAndSkipSaving()==false && mbLoadAndSaveMSHFormat)
		{
			tWString sMSHFile = cString::SetFileExtW(asFile, _W("anm"));

			mpMeshLoaderMSH->SaveAnimation(pAnimation, sMSHFile);
		}

		return pAnimation;
	}

	//////////////////////////////////////////////////////////////////////////
	// PRIVATE METHODS
	//////////////////////////////////////////////////////////////////////////

	//-----------------------------------------------------------------------

	bool cMeshLoaderFBX::IsBoneNode(ufbx_node *apNode)
	{
		if(apNode==NULL) return false;
		if(apNode->bone) return true;

		//Also treat nodes referenced by skin clusters as bones.
		ufbx_scene *pScene = apNode->element.scene;
		for(size_t i=0; i<pScene->skin_deformers.count; i++)
		{
			ufbx_skin_deformer *pSkin = pScene->skin_deformers.data[i];
			for(size_t j=0; j<pSkin->clusters.count; j++)
			{
				if(pSkin->clusters.data[j]->bone_node == apNode) return true;
			}
		}
		return false;
	}

	//-----------------------------------------------------------------------

	void cMeshLoaderFBX::BuildSkeleton(ufbx_scene *apScene, cSkeleton *apSkeleton)
	{
		if(apScene->root_node)
		{
			BuildSkeletonRec(apScene->root_node, apSkeleton->GetRootBone());
		}

		//Set global bind transforms on bones.
		//Cluster bones get bind_to_world, others get node_to_world.
		for(size_t i=0; i<apScene->nodes.count; i++)
		{
			ufbx_node *pNode = apScene->nodes.data[i];
			cBone *pBone = apSkeleton->GetBoneByName(pNode->name.data);
			if(pBone==NULL) continue;

			cMatrixf mtxGlobal = UfbxToHpl(pNode->node_to_world);

			//Check if node is a cluster bone with a stored bind pose.
			for(size_t j=0; j<apScene->skin_deformers.count && pBone->GetValue()==0; j++)
			{
				ufbx_skin_deformer *pSkin = apScene->skin_deformers.data[j];
				for(size_t k=0; k<pSkin->clusters.count; k++)
				{
					ufbx_skin_cluster *pCluster = pSkin->clusters.data[k];
					if(pCluster->bone_node == pNode)
					{
						mtxGlobal = UfbxToHpl(pCluster->bind_to_world);
						//Include the node's geometric transform like the old loader did.
						ufbx_matrix mtxGeo = ufbx_transform_to_matrix(&pNode->geometry_transform);
						mtxGlobal = cMath::MatrixMul(mtxGlobal, UfbxToHpl(mtxGeo));
						pBone->SetValue(1);
						break;
					}
				}
			}

			pBone->SetTransform(mtxGlobal);
			pBone->SetTransformUnscaled(StripMatrixScale(mtxGlobal));
		}

		//Convert global bind transforms to local transforms.
		cBoneIterator boneIt = apSkeleton->GetRootBone()->GetChildIterator();
		while(boneIt.HasNext())
		{
			FinalizeBoneRec(boneIt.Next(), cMatrixf::Identity, cMatrixf::Identity);
		}
	}

	//-----------------------------------------------------------------------

	void cMeshLoaderFBX::BuildSkeletonRec(ufbx_node *apNode, cBone *apBone)
	{
		if(IsBoneNode(apNode))
		{
			apBone = apBone->CreateChildBone(apNode->name.data, apNode->name.data);
			apBone->SetTransform(cMatrixf::Identity);
			apBone->SetTransformUnscaled(cMatrixf::Identity);
			apBone->SetValue(0);
		}

		for(size_t i=0; i<apNode->children.count; i++)
		{
			BuildSkeletonRec(apNode->children.data[i], apBone);
		}
	}

	//-----------------------------------------------------------------------

	void cMeshLoaderFBX::FinalizeBoneRec(cBone *apBone, const cMatrixf& a_mtxParentGlobal, const cMatrixf& a_mtxParentGlobalUnscaled)
	{
		cMatrixf mtxGlobal = apBone->GetLocalTransform();
		cMatrixf mtxLocal = cMath::MatrixMul(cMath::MatrixInverse(a_mtxParentGlobal), mtxGlobal);
		apBone->SetTransform(mtxLocal);

		cMatrixf mtxGlobalUnscaled = apBone->GetLocalTransformUnscaled();
		cMatrixf mtxLocalUnscaled = cMath::MatrixMul(cMath::MatrixInverse(a_mtxParentGlobalUnscaled), mtxGlobalUnscaled);
		apBone->SetTransformUnscaled(mtxLocalUnscaled);

		cBoneIterator it = apBone->GetChildIterator();
		while(it.HasNext())
		{
			FinalizeBoneRec(it.Next(), mtxGlobal, mtxGlobalUnscaled);
		}
	}

	//-----------------------------------------------------------------------

	//Search the scene for geometry
	void cMeshLoaderFBX::LoadSceneRec(tSubMeshDataList* apSubMeshList, cSkeleton *apSkeleton, ufbx_node *apNode, bool abAnimationOnly)
	{
		if(apNode->mesh)
		{
			LoadMeshData(apSubMeshList, apSkeleton, apNode, abAnimationOnly);
		}

		for(size_t i=0; i<apNode->children.count; i++)
		{
			LoadSceneRec(apSubMeshList, apSkeleton, apNode->children.data[i], abAnimationOnly);
		}
	}

	//-----------------------------------------------------------------------

	void cMeshLoaderFBX::LoadMeshData(tSubMeshDataList* apSubMeshList, cSkeleton *apSkeleton, ufbx_node *apNode, bool abAnimationOnly)
	{
		ufbx_mesh *pUfMesh = apNode->mesh;

		tString sNodeName = apNode->name.data;
		bool bControllerNode = sNodeName.substr(0,4) == "CON_";

		if(abAnimationOnly || bControllerNode)
		{
			//Controller nodes and animation-only passes skip mesh geometry,
			//but skinning data is still processed below if needed.
			return;
		}

		cSubMeshData subMeshData;
		subMeshData.msName = sNodeName;
		subMeshData.msMaterial = "";
		subMeshData.mbVisible = true;

		if(mbLog)Log("  Loading node: '%s'\n", sNodeName.c_str());

		//////////////////////////////////////////////////////
		//Transforms
		subMeshData.m_mtxGlobal = UfbxToHpl(apNode->geometry_to_world);
		subMeshData.m_mtxLocal = UfbxToHplTransform(apNode->local_transform);

		cMatrixf mtxNormTrans = subMeshData.m_mtxGlobal;
		mtxNormTrans.m[0][3] = 0;
		mtxNormTrans.m[1][3] = 0;
		mtxNormTrans.m[2][3] = 0;

		//////////////////////////////////////////////////////
		//Gather triangle corners (deduplicated vertices)
		tVertexVec vVertexes;
		tUIntVec vIndexes;

		//Map from a unique corner tuple to a final vertex index.
		typedef std::tuple<int,int,int,int> tVertexKey;
		std::map<tVertexKey, int> mapVtxLookup;
		//For each final vertex remember the control point index (for skin weights).
		tIntVec vVtxCtrlPoint;

		uint32_t aTriIndices[64];

		bool bHasNormal = pUfMesh->vertex_normal.exists;
		bool bHasUV = pUfMesh->vertex_uv.exists;
		bool bHasTangent = pUfMesh->vertex_tangent.exists;

		for(size_t lFace=0; lFace<pUfMesh->faces.count; lFace++)
		{
			ufbx_face face = pUfMesh->faces.data[lFace];
			uint32_t lNumTris = ufbx_triangulate_face(aTriIndices, 64, pUfMesh, face);

			for(uint32_t i=0; i<lNumTris*3; i++)
			{
				uint32_t lCorner = aTriIndices[i];
				int lPosIdx = (int)pUfMesh->vertex_indices[lCorner];
				int lNormIdx = bHasNormal ? (int)pUfMesh->vertex_normal.indices[lCorner] : -1;
				int lUvIdx = bHasUV ? (int)pUfMesh->vertex_uv.indices[lCorner] : -1;
				int lTanIdx = bHasTangent ? (int)pUfMesh->vertex_tangent.indices[lCorner] : -1;

				tVertexKey key = std::make_tuple(lPosIdx, lNormIdx, lUvIdx, lTanIdx);
				std::map<tVertexKey,int>::iterator itKey = mapVtxLookup.find(key);
				if(itKey != mapVtxLookup.end())
				{
					vIndexes.push_back((unsigned int)itKey->second);
					continue;
				}

				//New vertex
				cVertex vtx;
				ufbx_vec3 vP = ufbx_get_vertex_vec3(&pUfMesh->vertex_position, lCorner);
				vtx.pos = cMath::MatrixMul(subMeshData.m_mtxGlobal, cVector3f((float)vP.x,(float)vP.y,(float)vP.z));

				if(bHasNormal)
				{
					ufbx_vec3 vN = ufbx_get_vertex_vec3(&pUfMesh->vertex_normal, lCorner);
					vtx.norm = cMath::MatrixMul(mtxNormTrans, cVector3f((float)vN.x,(float)vN.y,(float)vN.z));
					vtx.norm.Normalize();
				}
				else vtx.norm = cVector3f(0,1,0);

				if(bHasUV)
				{
					ufbx_vec2 vUV = ufbx_get_vertex_vec2(&pUfMesh->vertex_uv, lCorner);
					vtx.tex = cVector3f((float)vUV.x, 1.0f-(float)vUV.y, 0);
				}
				else vtx.tex = cVector3f(0,0,-1);

				if(bHasTangent)
				{
					ufbx_vec3 vT = ufbx_get_vertex_vec3(&pUfMesh->vertex_tangent, lCorner);
					vtx.tan = cMath::MatrixMul(mtxNormTrans, cVector3f((float)vT.x,(float)vT.y,(float)vT.z));
					vtx.tan.Normalize();
				}
				else vtx.tan = cVector3f(0,0,0);

				vtx.col = cColor(1,1);

				int lNewIdx = (int)vVertexes.size();
				vVertexes.push_back(vtx);
				vVtxCtrlPoint.push_back(lPosIdx);
				mapVtxLookup[key] = lNewIdx;

				vIndexes.push_back((unsigned int)lNewIdx);
			}
		}

		if(vVertexes.empty()) return;

		//Invert the winding like the old loader.
		for(size_t i=0; i+2<vIndexes.size(); i+=3)
		{
			unsigned int lTemp = vIndexes[i+0];
			vIndexes[i+0] = vIndexes[i+2];
			vIndexes[i+2] = lTemp;
		}

		//////////////////////////////////////////////////////
		//Material
		if(apNode->materials.count > 0)
		{
			ufbx_material *pMat = apNode->materials.data[0];
			subMeshData.msMaterial = pMat->name.data;

			//Use the first texture's name if present (matches old behavior).
			if(pMat->textures.count>0 && pMat->textures.data[0].texture)
			{
				ufbx_texture *pTex = pMat->textures.data[0].texture;
				tString sTexName = pTex->relative_filename.data;
				if(sTexName.empty()) sTexName = pTex->filename.data;
				if(sTexName.empty()==false)
				{
					subMeshData.msMaterial = cString::SetFileExt(cString::GetFileName(sTexName),"");
				}
			}
		}

		//////////////////////////////////////////////////////
		//Skin weights
		if(apSkeleton && pUfMesh->skin_deformers.count > 0)
		{
			ufbx_skin_deformer *pSkin = pUfMesh->skin_deformers.data[0];

			for(int i=0; i<(int)vVtxCtrlPoint.size(); i++)
			{
				uint32_t lCP = (uint32_t)vVtxCtrlPoint[i];
				if(lCP >= pSkin->vertices.count) continue;

				ufbx_skin_vertex skinVtx = pSkin->vertices.data[lCP];
				for(uint32_t w=0; w<skinVtx.num_weights; w++)
				{
					ufbx_skin_weight weight = pSkin->weights.data[skinVtx.weight_begin + w];
					ufbx_skin_cluster *pCluster = pSkin->clusters.data[weight.cluster_index];
					if(pCluster->bone_node==NULL) continue;

					int lBoneIdx = apSkeleton->GetBoneIndexByName(pCluster->bone_node->name.data);
					if(lBoneIdx < 0) continue;

					cVertexBonePair vtxBonePair;
					vtxBonePair.boneIdx = lBoneIdx;
					vtxBonePair.vtxIdx = i;
					vtxBonePair.weight = (float)weight.weight;
					subMeshData.mvVtxBonePairs.push_back(vtxBonePair);
				}
			}
		}

		//////////////////////////////////////////////////////
		//Create VertexBuffer
		tVertexCompileFlag compileFlags = 0;
		eVertexBufferUsageType usageType = eVertexBufferUsageType_Static;

		subMeshData.mpVtxBuffer = mpLowLevelGraphics->CreateVertexBuffer(eVertexBufferType_Hardware,eVertexBufferDrawType_Tri,
			usageType,
			(int)vVertexes.size(), (int)vIndexes.size());

		subMeshData.mpVtxBuffer->CreateElementArray( eVertexBufferElement_Position,eVertexBufferElementFormat_Float, 4);
		subMeshData.mpVtxBuffer->CreateElementArray( eVertexBufferElement_Normal,eVertexBufferElementFormat_Float, 3);
		subMeshData.mpVtxBuffer->CreateElementArray( eVertexBufferElement_Texture0,eVertexBufferElementFormat_Float, 3);
		subMeshData.mpVtxBuffer->CreateElementArray( eVertexBufferElement_Color0,eVertexBufferElementFormat_Float, 4);
		subMeshData.mpVtxBuffer->CreateElementArray( eVertexBufferElement_Texture1Tangent,eVertexBufferElementFormat_Float, 4);

		for(int i=0;i<(int)vVertexes.size();i++)
		{
			subMeshData.mpVtxBuffer->AddVertexVec3f(eVertexBufferElement_Position, vVertexes[i].pos);
			subMeshData.mpVtxBuffer->AddVertexColor(eVertexBufferElement_Color0, vVertexes[i].col);
			subMeshData.mpVtxBuffer->AddVertexVec3f(eVertexBufferElement_Normal, vVertexes[i].norm);
			subMeshData.mpVtxBuffer->AddVertexVec3f(eVertexBufferElement_Texture0, vVertexes[i].tex);
			subMeshData.mpVtxBuffer->AddVertexVec3f(eVertexBufferElement_Texture1Tangent, vVertexes[i].tan);
		}

		for(int i=0;i<(int)vIndexes.size();i++)
		{
			subMeshData.mpVtxBuffer->AddIndex(vIndexes[i]);
		}

		if(mbLog)Log("  Compiling mesh '%s' (%d vtx, %d idx)\n", sNodeName.c_str(), (int)vVertexes.size(), (int)vIndexes.size());
		subMeshData.mpVtxBuffer->Compile(compileFlags);

		if(apSubMeshList) apSubMeshList->push_back(subMeshData);
	}

	//-----------------------------------------------------------------------

	ufbx_node* cMeshLoaderFBX::FindNodeByName(ufbx_scene *apScene, const char *asName)
	{
		for(size_t i=0; i<apScene->nodes.count; i++)
		{
			if(apScene->nodes.data[i]->name.data &&
				strcmp(apScene->nodes.data[i]->name.data, asName)==0)
				return apScene->nodes.data[i];
		}
		return NULL;
	}

	//-----------------------------------------------------------------------

	cAnimation* cMeshLoaderFBX::LoadAnimations(ufbx_scene *apScene, const tWString& asFile, cSkeleton *apSkeleton)
	{
		if(apScene->anim_stacks.count == 0 || apSkeleton==NULL) return NULL;

		//Pick the first stack with a positive duration (like the old loader).
		ufbx_anim_stack *pStack = NULL;
		if(mbLog)Log("Animations: ");
		for(size_t i=0; i<apScene->anim_stacks.count; i++)
		{
			ufbx_anim_stack *pCur = apScene->anim_stacks.data[i];
			if(mbLog)Log("'%s' ", pCur->name.data);
			if(pCur->time_end - pCur->time_begin > 0 && pStack==NULL)
			{
				pStack = pCur;
			}
		}
		if(mbLog)Log("\n");

		if(pStack==NULL) return NULL;

		if(mbLog)Log("Info for '%s'\nTimeSpan: %f to %f\n", pStack->name.data, pStack->time_begin, pStack->time_end);

		//Bake the animation into linear keys to get the union of all key times.
		ufbx_error lError;
		ufbx_baked_anim *pBaked = ufbx_bake_anim(apScene, pStack->anim, NULL, &lError);
		if(pBaked==NULL)
		{
			Error("Failed to bake FBX animation '%s': %s\n", cString::To8Char(asFile).c_str(), lError.description.data);
			return NULL;
		}

		cAnimation *pAnimation = hplNew( cAnimation, (pStack->name.data, asFile, cString::GetFileName(cString::To8Char(asFile))) );
		pAnimation->SetLength( (float)pStack->time_end );

		tAnimTransformFlag transFlags = eAnimTransformFlag_Translate | eAnimTransformFlag_Rotate;

		for(size_t i=0; i<pBaked->nodes.count; i++)
		{
			ufbx_baked_node *pBakedNode = &pBaked->nodes.data[i];
			if(pBakedNode->typed_id >= apScene->nodes.count) continue;

			ufbx_node *pNode = apScene->nodes.data[pBakedNode->typed_id];
			cBone *pBone = apSkeleton->GetBoneByName(pNode->name.data);
			if(pBone==NULL) continue;

			//Collect the union of all keyframe times for this node.
			std::set<float> setTimes;
			for(size_t k=0; k<pBakedNode->translation_keys.count; k++)
				setTimes.insert((float)pBakedNode->translation_keys.data[k].time);
			for(size_t k=0; k<pBakedNode->rotation_keys.count; k++)
				setTimes.insert((float)pBakedNode->rotation_keys.data[k].time);
			for(size_t k=0; k<pBakedNode->scale_keys.count; k++)
				setTimes.insert((float)pBakedNode->scale_keys.data[k].time);

			if(setTimes.empty()) continue;

			cMatrixf boneLocal = pBone->GetLocalTransform();
			cMatrixf boneLocalUnscaled = pBone->GetLocalTransformUnscaled();

			cQuaternion qInvBoneRot;
			qInvBoneRot.FromRotationMatrix( boneLocalUnscaled.GetRotation() );
			qInvBoneRot.v = qInvBoneRot.v * -1;
			qInvBoneRot.Normalize();

			cMatrixf mtxGeo = UfbxToHplTransform(pNode->geometry_transform);

			cAnimationTrack *pTrack = pAnimation->CreateTrack(pNode->name.data, transFlags);

			std::set<float>::iterator it = setTimes.begin();
			for(; it!=setTimes.end(); ++it)
			{
				float fTime = *it;

				//Evaluate the animated local transform (and include the geometric
				//transform like the old loader did).
				ufbx_transform animT = ufbx_evaluate_transform(pStack->anim, pNode, (double)fTime);
				cMatrixf mtxLocal = cMath::MatrixMul(UfbxToHplTransform(animT), mtxGeo);

				cKeyFrame *pKeyFrame = pTrack->CreateKeyFrame(fTime);
				pKeyFrame->trans = mtxLocal.GetTranslation() - boneLocal.GetTranslation();

				cQuaternion qFinalRot;
				qFinalRot.FromRotationMatrix( mtxLocal.GetRotation() );
				qFinalRot.Normalize();
				pKeyFrame->rotation = cMath::QuaternionMul(qInvBoneRot, qFinalRot);
				pKeyFrame->rotation.Normalize();
			}
		}

		ufbx_free_baked_anim(pBaked);

		return pAnimation;
	}

	//-----------------------------------------------------------------------
}
