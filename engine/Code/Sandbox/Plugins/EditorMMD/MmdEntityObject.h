// EditorMMD - object class "EntityWithMmdModelComponent".
//
// Created by dragging an MMD Model asset (.mmdmodel) into the viewport (the stock create tool: NewObject(class, file),
// file = CMmdModelAssetType::GetObjectFilePath = the .cdf): a plain entity with the MMD Model component (CryMMD) set to the
// model and its newest imported motion (and camera). An Animation asset dropped on it becomes its Motion and starts playing; an
// MmdCamera asset becomes its Camera Motion. An MMD Model asset imported as a prop dropped on it becomes a new
// MMD Model entity attached to its right hand.
// Same pattern as EditorParticle's EntityObjectWithParticleComponent.
#pragma once

#include "Objects/EntityObject.h"

class CMmdEntityObject : public CEntityObject
{
public:
	DECLARE_DYNCREATE(CMmdEntityObject)

	// CEntityObject
	virtual bool Init(CBaseObject* prev, const string& file) override;
	virtual bool CreateGameObject() override;
	virtual bool CanApplyAsset(const CAsset& asset) const override;
	virtual bool ApplyAsset(const CAsset& asset, HitContext* pHitContext) override;
	// ~CEntityObject

	//! Motion assignment shared with the console command mmd_assign: checks the clip belongs to this model.
	bool AssignMotion(const string& cafGamePath, string& error);
	//! Camera motion assignment (an MmdCamera asset dropped on the entity, the MMD Tool pane): checks it was baked for
	//! this model (its anim/ folder); "" removes the camera.
	bool AssignCamera(const string& mmdcamGamePath, string& error);
	//! Music assignment (an MmdMusic asset dropped on the entity, the MMD Tool pane): any music, its suggested offset.
	bool AssignMusic(const string& musicGamePath, string& error);
	//! Light Motion (.mmdlight); a light has no scale, so any model's light motion fits.
	bool AssignLight(const string& mmdlightGamePath, string& error);
	//! a new MMD Model entity for a prop (.cdf of an asset imported as "prop"), attached to this model's right hand (MMD Model >
	//! Attach, default bone). An MMD Model asset of kind prop dropped on this entity in the viewport does this.
	bool AttachNewProp(const string& propCdf, string& error);

protected:
	string m_file;
};

class CMmdEntityObjectClassDesc : public CObjectClassDesc
{
public:
	ObjectType          GetObjectType() override                   { return OBJTYPE_ENTITY; }
	const char*         ClassName() override                       { return "EntityWithMmdModelComponent"; }
	const char*         Category() override                        { return ""; }
	CRuntimeClass*      GetRuntimeClass() override                 { return RUNTIME_CLASS(CMmdEntityObject); }
	const char*         GetFileSpec() override                     { return "*.cdf"; }
	virtual const char* GetDataFilesFilterString() override        { return GetFileSpec(); }
	//! Only through the Asset Browser (an MMD Model asset), like the particle entity.
	virtual bool        IsCreatable() const override               { return false; }
};
