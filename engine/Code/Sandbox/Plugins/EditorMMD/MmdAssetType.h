// EditorMMD - asset type "MmdModel" (.mmdmodel, the import record).
//
// The converted character keeps the stock asset types (Skeleton, SkinnedMesh, Character, Material, Texture, Animation);
// this one is the handle the user drags into the level (object class EntityWithMmdModelComponent, file = the .cdf) and
// right-clicks to re-import from the PMX the record names.
#pragma once

#include <AssetSystem/AssetType.h>

class CMmdModelAssetType : public CAssetType
{
public:
	DECLARE_ASSET_TYPE_DESC(CMmdModelAssetType);

	virtual const char* GetTypeName() const override           { return "MmdModel"; }
	virtual const char* GetUiTypeName() const override         { return QT_TR_NOOP("MMD Model"); }
	virtual const char* GetFileExtension() const override      { return "mmdmodel"; }
	virtual bool        IsImported() const override            { return true; }
	virtual bool        CanBeEdited() const override           { return false; }
	virtual bool        CanBeCopied() const override           { return false; }
	//! Our sidecar is written by the importer; the metadata generator must never touch it (it would run rc.exe).
	virtual bool        CanAutoRepairMetadata() const override { return false; }
	virtual QColor      GetThumbnailColor() const override     { return QColor(236, 120, 170); }
	virtual const char* GetObjectClassName() const override    { return "EntityWithMmdModelComponent"; }
	//! The .cdf next to the record: what the created entity's MMD Model shows.
	virtual string      GetObjectFilePath(const CAsset* pAsset) const override;
	virtual void        AppendContextMenuActions(const std::vector<CAsset*>& assets, CAbstractMenu* pMenu) const override;

private:
	virtual CryIcon GetIconInternal() const override { return CryIcon("icons:common/assets_character.ico"); }
};

//! Asset type "MmdCamera" (.mmdcam): a camera VMD baked for one MMD Model (its scale), written
//! by the importer into the model's anim/ folder. Dropped on an MMD Model entity it becomes the entity's Camera Motion.
class CMmdCameraAssetType : public CAssetType
{
public:
	DECLARE_ASSET_TYPE_DESC(CMmdCameraAssetType);

	virtual const char* GetTypeName() const override           { return "MmdCamera"; }
	virtual const char* GetUiTypeName() const override         { return QT_TR_NOOP("MMD Camera"); }
	virtual const char* GetFileExtension() const override      { return "mmdcam"; }
	virtual bool        IsImported() const override            { return true; }
	virtual bool        CanBeEdited() const override           { return false; }
	virtual bool        CanBeCopied() const override           { return false; }
	//! The sidecar is written by the converter; the metadata generator must never touch it.
	virtual bool        CanAutoRepairMetadata() const override { return false; }
	virtual QColor      GetThumbnailColor() const override     { return QColor(120, 170, 236); }

private:
	virtual CryIcon GetIconInternal() const override { return CryIcon("icons:General/Camera.ico"); }
};

//! Asset type "MmdLight" (.mmdlight): the light keys of a VMD (colour, direction), written by the
//! importer into a model's anim/ folder. Dropped on an MMD Model entity it becomes the entity's Light Motion: the level's sun follows
//! it while the dance plays.
class CMmdLightAssetType : public CAssetType
{
public:
	DECLARE_ASSET_TYPE_DESC(CMmdLightAssetType);

	virtual const char* GetTypeName() const override           { return "MmdLight"; }
	virtual const char* GetUiTypeName() const override         { return QT_TR_NOOP("MMD Light"); }
	virtual const char* GetFileExtension() const override      { return "mmdlight"; }
	virtual bool        IsImported() const override            { return true; }
	virtual bool        CanBeEdited() const override           { return false; }
	virtual bool        CanBeCopied() const override           { return false; }
	//! The sidecar is written by the converter; the metadata generator must never touch it.
	virtual bool        CanAutoRepairMetadata() const override { return false; }
	virtual QColor      GetThumbnailColor() const override     { return QColor(236, 196, 96); }

private:
	virtual CryIcon GetIconInternal() const override { return CryIcon("icons:ObjectTypes/Light_Sun_Moon.ico"); }
};

//! Asset type "MmdMusic" (.mmdmusic): a dance's music - a small descriptor (audio file name,
//! suggested offset in frames, format) next to the copied audio file in the model's audio/ folder; both are the asset's files.
//! Dropped on an MMD Model entity it becomes the entity's Music (with the suggested offset).
class CMmdMusicAssetType : public CAssetType
{
public:
	DECLARE_ASSET_TYPE_DESC(CMmdMusicAssetType);

	virtual const char* GetTypeName() const override           { return "MmdMusic"; }
	virtual const char* GetUiTypeName() const override         { return QT_TR_NOOP("MMD Music"); }
	virtual const char* GetFileExtension() const override      { return "mmdmusic"; }
	virtual bool        IsImported() const override            { return true; }
	virtual bool        CanBeEdited() const override           { return false; }
	virtual bool        CanBeCopied() const override           { return false; }
	//! The sidecar is written by the importer; the metadata generator must never touch it.
	virtual bool        CanAutoRepairMetadata() const override { return false; }
	virtual QColor      GetThumbnailColor() const override     { return QColor(79, 187, 105); }

private:
	virtual CryIcon GetIconInternal() const override { return CryIcon("icons:common/assets_sound.ico"); }
};
