// EditorMMD - Sandbox plugin: MikuMikuDance import.
//
// - Asset importers for .pmx (-> an MMD Model: the converted character plus the import record <name>.mmdmodel) and .vmd
//   (-> a baked .caf next to a chosen MMD Model); drag and drop from Explorer onto the Asset Browser and File > Import.
// - Asset type "MmdModel" (.mmdmodel): dragging it into the viewport creates an entity with the MMD Model component;
//   context menu "Re-import from PMX".
// - Object class "EntityWithMmdModelComponent"; an Animation asset dropped on such an entity becomes its Motion.
// - Camera VMDs import as "MMD Camera" assets (.mmdcam) next to a model; dropped on the entity they become its Camera
//   Motion; the level viewport looks through it while the model's switch is on (MMD Tool pane, console mmd_camera).
// - Console: mmd_import, mmd_assign (automation of the same code paths).
#pragma once

#include "IPlugin.h"

#include <memory>

class CMmdCameraSync;

class CEditorMMDPlugin : public IPlugin
{
public:
	CEditorMMDPlugin();
	~CEditorMMDPlugin();

private:
	std::unique_ptr<CMmdCameraSync> m_pCameraSync;   //!< the viewport follows the MMD camera switch

public:

	int32       GetPluginVersion() override { return 1; }
	const char* GetPluginName() override    { return "MMD Import"; }
	const char* GetPluginDescription() override
	{
		return "Imports MikuMikuDance models (.pmx, .pmd) and dances (.vmd) as CRYENGINE characters and animations "
		       "(converter: mmdconv.exe), and places them as MMD Model entities.";
	}
};
