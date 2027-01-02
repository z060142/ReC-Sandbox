#include "StdAfx.h"
#include "EditorMMDPlugin.h"

#include "MmdCameraSync.h"
#include "MmdImport.h"
#include "MmdMaterialPane.h"

#include <CryCore/Platform/platform_impl.inl>

CEditorMMDPlugin::CEditorMMDPlugin()
	: m_pCameraSync(new CMmdCameraSync())
{
	MmdImport::RegisterCommands();
	CMmdMaterialPane::RegisterHooks();   // looks saved with the level, dropped with it
}

CEditorMMDPlugin::~CEditorMMDPlugin()
{
	m_pCameraSync.reset();
	CMmdMaterialPane::UnregisterHooks();
	MmdImport::UnregisterCommands();
}

REGISTER_PLUGIN(CEditorMMDPlugin);
