// Copyright 2014-2021 Crytek GmbH / Crytek Group. All rights reserved.

#pragma once

#include "Skeleton.h"
#include <CryAnimation/IAttachment.h>

class CAttachmentManager;

struct SAttachmentBase : public IAttachment
{
	SAttachmentBase()
		: m_AttFlags(0)
		, m_nSocketCRC32(0)
		, m_nRefCounter(0)
		, m_pIAttachmentObject(nullptr)
		, m_pAttachmentManager(nullptr)
	{
	}
	virtual ~SAttachmentBase(); // releases the overlay material

	virtual void AddRef() = 0;
	virtual void Release() = 0;

	// these functions will queue commands in the attachment manager
	// and they are exposed in the interface, since they are safe
	// to call from the main thread at any time
	virtual void AddBinding(IAttachmentObject* pModel, ISkin* pISkin = 0, uint32 nLoadingFlags = 0) override;
	virtual void ClearBinding(uint32 nLoadingFlags = 0) override;
	virtual void SwapBinding(IAttachment* pNewAttachment) override;

	// these are the actual implementations and will get overloaded by the actual classes
	virtual uint32 Immediate_AddBinding(IAttachmentObject* pModel, ISkin* pISkin = 0, uint32 nLoadingFlags = 0) = 0;
	virtual void   Immediate_ClearBinding(uint32 nLoadingFlags = 0) = 0;
	virtual uint32 Immediate_SwapBinding(IAttachment* pNewAttachment) = 0;

	// IAttachment overlay material (stored for every type; drawn by CAttachmentSKIN and CAttachmentVCLOTH)
	virtual void       SetOverlayMaterial(IMaterial* pMaterial) override;
	virtual IMaterial* GetOverlayMaterial() const override;
	//! Second draw of pRenderMesh with the overlay material, if set and this is the general view (not shadow / recursive).
	//! pObj is the render object of the first draw, fully set up (skinning data, flags): it is duplicated.
	void               RenderOverlay(CRenderObject* pObj, IRenderMesh* pRenderMesh, const SRenderingPassInfo& passInfo) const;

	//shared members
	uint32              m_AttFlags;
	string              m_strSocketName;
	uint32              m_nSocketCRC32;
	int32               m_nRefCounter;
	IAttachmentObject*  m_pIAttachmentObject;
	CAttachmentManager* m_pAttachmentManager;
	IMaterial*          m_pOverlayMaterial = nullptr; //!< ref-counted (AddRef / Release in SetOverlayMaterial, destructor)
};
