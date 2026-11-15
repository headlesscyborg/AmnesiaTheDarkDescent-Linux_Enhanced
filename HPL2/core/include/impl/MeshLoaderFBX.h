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

#ifndef HPL_MESH_LOADER_FBX_H
#define HPL_MESH_LOADER_FBX_H

#include <ufbx.h>

#include "math/MathTypes.h"

#include "resources/MeshLoader.h"

namespace hpl {

	class cMesh;
	class cNode3D;
	class iVertexBuffer;
	class cBone;
	class cSkeleton;
	class cAnimation;
	class cMeshLoaderMSH;

	//------------------------------------------------------------

	class cSubMeshData
	{
	public:
		iVertexBuffer* mpVtxBuffer;
        
		cMatrixf m_mtxGlobal;
		cMatrixf m_mtxLocal;
		
		tString msName;
		tString msMaterial;

		tVertexBonePairVec mvVtxBonePairs;
		
		bool mbVisible;
	};

	typedef std::list<cSubMeshData> tSubMeshDataList;
	typedef tSubMeshDataList::iterator tSubMeshDataListIt;
	
	//------------------------------------------------------------

	class cMeshLoaderFBX : public iMeshLoader
	{
	public:
		cMeshLoaderFBX(iLowLevelGraphics *apLowLevelGraphics, cMeshLoaderMSH *apMeshLoaderMSH, bool abLoadAndSaveMSHFormat);
		~cMeshLoaderFBX();

		virtual cMesh* LoadMesh(const tWString& asFile, tMeshLoadFlag aFlags);
		virtual bool SaveMesh(cMesh* apMesh,const tWString& asFile) { return false; };

		virtual cAnimation* LoadAnimation(const tWString& asFile);
		virtual bool SaveAnimation(cAnimation* apAnimation, const tWString& asFile) { return false; };

	private:
		void BuildSkeleton(ufbx_scene *apScene, cSkeleton *apSkeleton);
		void BuildSkeletonRec(ufbx_node *apNode, cBone *apBone);
		bool IsBoneNode(ufbx_node *apNode);
		void FinalizeBoneRec(cBone *apBone, const cMatrixf& a_mtxParentGlobal, const cMatrixf& a_mtxParentGlobalUnscaled);

		void LoadSceneRec(tSubMeshDataList* apSubMeshList, cSkeleton *apSkeleton, ufbx_node *apNode, bool abAnimationOnly);
		void LoadMeshData(tSubMeshDataList* apSubMeshList, cSkeleton *apSkeleton, ufbx_node *apNode, bool abAnimationOnly);

		cAnimation* LoadAnimations(ufbx_scene *apScene, const tWString& asFile, cSkeleton *apSkeleton);

		ufbx_node* FindNodeByName(ufbx_scene *apScene, const char *asName);

		tString msTemp;
		bool mbLog;
		bool mbLoadAndSaveMSHFormat;

		cMeshLoaderMSH * mpMeshLoaderMSH;
	};

};
#endif // HPL_MESH_LOADER_FBX_H
