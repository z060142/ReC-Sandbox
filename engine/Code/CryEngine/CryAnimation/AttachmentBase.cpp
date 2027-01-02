// Copyright 2015-2021 Crytek GmbH / Crytek Group. All rights reserved.

#include "stdafx.h"
#include "AttachmentBase.h"

#include "AttachmentManager.h"
#include <Cry3DEngine/IMaterial.h>
#include <CryRenderer/IRenderer.h>
#include <CryRenderer/IRenderMesh.h>
#include <CryRenderer/RenderObject.h>

SAttachmentBase::~SAttachmentBase()
{
	SAFE_RELEASE(m_pOverlayMaterial);
}

void SAttachmentBase::SetOverlayMaterial(IMaterial* pMaterial)
{
	if (pMaterial == m_pOverlayMaterial)
		return;
	if (pMaterial)
		pMaterial->AddRef();
	IMaterial* pOld = m_pOverlayMaterial;
	m_pOverlayMaterial = pMaterial;
	SAFE_RELEASE(pOld);
}

IMaterial* SAttachmentBase::GetOverlayMaterial() const
{
	return m_pOverlayMaterial;
}

void SAttachmentBase::RenderOverlay(CRenderObject* pObj, IRenderMesh* pRenderMesh, const SRenderingPassInfo& passInfo) const
{
	IMaterial* pMaterial = m_pOverlayMaterial;
	if (!pMaterial || !pObj || !pRenderMesh || !passInfo.IsGeneralPass() || passInfo.IsRecursivePass())
		return;
	CRenderObject* pOverlay = gEnv->pRenderer->EF_DuplicateRO(pObj, passInfo);
	if (!pOverlay)
		return;
	pOverlay->m_pCurrMaterial = pMaterial;
	pOverlay->m_ObjFlags &= ~FOB_MOTION_BLUR;   // no velocity pass for the overlay
	pRenderMesh->Render(pOverlay, passInfo);
}

void SAttachmentBase::AddBinding(IAttachmentObject* pModel, ISkin* pISkin /*= 0*/, uint32 nLoadingFlags /*= 0*/)
{
	if (nLoadingFlags & CA_CharEditModel)
	{
		// The reason for introducing these special cases is twofold:
		// - Certain modification commands (such as CAddAttachmentObject) contain specialized control paths for CA_CharEditModel
		//   that may end up in a recursive CModificationCommandBuffer flush. This can cause a whole range of various mean things,
		//   including but not limited to stack overflows and calling methods on dangling pointers.
		// - CModificationCommandBuffer is currently not flushed when user interacts continuously with the CT model
		//   (e.g. dragging attachments around), which ends up with buffer overflows.
		//
		// There's no point in buffering modification commands in the character edit mode anyway, so we simply reverted to the old synchronous behavior as an ad-hoc fix.
		// Ideally, the attachment management code should be redesigned from the ground up to get rid of the massive technical debt and properly account for current, more dynamic use cases.
		Immediate_AddBinding(pModel, pISkin, nLoadingFlags);
	}
	else
	{
		m_pAttachmentManager->AddAttachmentObject(this, pModel, pISkin, nLoadingFlags);
	}
}

void SAttachmentBase::ClearBinding(uint32 nLoadingFlags /*= 0*/)
{
	if (nLoadingFlags & CA_CharEditModel)
	{
		Immediate_ClearBinding(nLoadingFlags);
	}
	else
	{
		m_pAttachmentManager->ClearAttachmentObject(this, nLoadingFlags);
	}
}

void SAttachmentBase::SwapBinding(IAttachment* pNewAttachment)
{
	m_pAttachmentManager->SwapAttachmentObject(this, static_cast<SAttachmentBase*>(pNewAttachment));
}
