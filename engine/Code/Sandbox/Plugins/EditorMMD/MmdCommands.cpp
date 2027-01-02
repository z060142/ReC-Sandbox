// EditorMMD - console commands: the same code paths as the drag and drop, for scripts and tests.
//
//   mmd_import <file.pmx|file.pmd|file.vmd> [folder:<game folder>] [model:<.mmdmodel game path>] [name:<anim or model name>] [loop:0|1]
//              [scale:<m per unit>] [flipv:0|1] [drape:0|1] [dialog:0|1] [async:0|1]
//       Runs the asset importer (CAssetImporter::Import, as the Asset Browser drop does after its dialog) with
//       "overwrite all"; a VMD without model: shows the target dialog. A PMX: no options dialog (scale / flipv / name from the
//       arguments, else an earlier import's options, else the defaults) unless dialog:1 (the arguments preset it).
//       async:1 runs it on the editor's IO queue like a drop.
//   mmd_reimport <.mmdmodel game path>      "Re-import from PMX" of the asset's context menu
//   mmd_place <.mmdmodel game path> [name] [x,y,z]   (default: the terrain centre on the ground)
//       What dropping the MMD Model asset into the viewport does: NewObject(type's object class, type's object file).
//   mmd_assign <object name> <.caf | .mmdcam game path>
//       What dropping an Animation asset on the entity does (CBaseObject::CanApplyAsset / ApplyAsset).
//   mmd_tool <command> ...   drives the MMD Tool pane's own controls (open, bind, play, scrub, set, apply, reset,
//       shot, dump, ...; mmd_tool alone lists them).
#include "StdAfx.h"

#include "MmdEntityObject.h"
#include "MmdImport.h"
#include "MmdToolPane.h"
#include "MmdMaterialPane.h"

#include <AssetSystem/Asset.h>
#include <AssetSystem/AssetImportContext.h>
#include <AssetSystem/AssetImporter.h>
#include <AssetSystem/AssetManager.h>
#include <AssetSystem/AssetType.h>
#include <IObjectManager.h>
#include <IUndoManager.h>
#include <Objects/BaseObject.h>
#include <QtUtil.h>
#include <ThreadingUtils.h>

#include <Cry3DEngine/I3DEngine.h>
#include <CrySystem/ConsoleRegistration.h>
#include <CrySystem/IConsole.h>
#include <CryString/CryPath.h>

#include <QFileInfo>

namespace MmdImport
{
namespace
{

string Arg(IConsoleCmdArgs* a, const char* key, const char* def = "")
{
	const size_t n = strlen(key);
	for (int i = 1; i < a->GetArgCount(); ++i)
		if (!strnicmp(a->GetArg(i), key, n) && a->GetArg(i)[n] == ':')
			return a->GetArg(i) + n + 1;
	return def;
}

void CmdImport(IConsoleCmdArgs* a)
{
	if (a->GetArgCount() < 2)
	{
		CryLogAlways("usage: mmd_import <file.pmx|file.pmd|file.vmd|file.vpd|audio> [folder:<game folder>] [model:<.mmdmodel>] [name:] [loop:0|1] [offset:] [scale:] [flipv:0|1] [kind:character|prop|stage] [dialog:0|1] [async:0|1]");
		return;
	}
	const string file = PathUtil::ToUnixPath(string(a->GetArg(1)));
	string       ext = PathUtil::GetExt(file);
	ext.MakeLower();
	const char* szType = (ext == "pmx" || ext == "pmd") ? kModelType : ((ext == "vmd" || ext == "vpd") ? "Animation" : (IsMusicFile(QtUtil::ToQString(file)) ? kMusicType : nullptr));
	CAssetImporter* pImporter = szType ? CAssetManager::GetInstance()->GetAssetImporter(ext, szType) : nullptr;
	if (!pImporter)
	{
		CryLogAlways("[EditorMMD] mmd_import: no MMD importer for '%s'", file.c_str());
		return;
	}
	const string folder = Arg(a, "folder");
	const string model = Arg(a, "model");
	const string name = Arg(a, "name");
	const bool   loop = Arg(a, "loop", "0") == "1";
	const string scale = Arg(a, "scale");
	const string flip = Arg(a, "flipv");
	const string drape = Arg(a, "drape");   // drape:1 = Preview drape after import
	const string kind = Arg(a, "kind");     // kind:character|prop|stage (default: the suggestion / the recorded kind)
	const bool   async = Arg(a, "async", "0") == "1";
	const string offset = Arg(a, "offset");
	const bool   dialog = Arg(a, "dialog", "0") == "1";
	const bool   isModel = ext == "pmx" || ext == "pmd";
	const string type = szType;
	auto run = [=]() {
		CAssetImportContext ctx;
		ctx.SetInputFilePath(file);
		ctx.SetOutputDirectoryPath(folder);
		ctx.SetOverwriteAll(true);
		if (!model.empty())
		{
			ctx.SetSharedData("mmd.target", QtUtil::ToQString(model));
			ctx.SetSharedData("mmd.name", QtUtil::ToQString(name));
			ctx.SetSharedData("mmd.loop", loop);
			if (!offset.empty())
				ctx.SetSharedData("mmd.offset", float(atof(offset.c_str())));
		}
		if (!scale.empty())
			ctx.SetSharedData("mmd.scale", float(atof(scale.c_str())));
		if (!flip.empty())
			ctx.SetSharedData("mmd.flipv", flip == "1");
		if (!drape.empty())
			ctx.SetSharedData("mmd.drape", drape == "1");
		if (!kind.empty())
			ctx.SetSharedData("mmd.kind", QtUtil::ToQString(kind));
		if (isModel)
		{
			ctx.SetSharedData("mmd.nodialog", !dialog);
			if (!name.empty())
				ctx.SetSharedData("mmd.modelname", QtUtil::ToQString(name));
		}
		std::vector<CAsset*> assets = pImporter->Import({ type }, ctx);
		CryLogAlways("[EditorMMD] mmd_import %s: %d asset(s)%s", file.c_str(), int(assets.size()), assets.empty() ? " - FAILED or cancelled" : "");
		ThreadingUtils::PostOnMainThread([](std::vector<CAsset*>&& v) { CAssetManager::GetInstance()->MergeAssets(v); }, assets);
	};
	if (async)
		ThreadingUtils::AsyncQueue(run);
	else
		run();
}

void CmdReimport(IConsoleCmdArgs* a)
{
	if (a->GetArgCount() < 2)
	{
		CryLogAlways("usage: mmd_reimport <.mmdmodel game path>");
		return;
	}
	QString              error;
	QStringList          warnings;
	const string         record = PathUtil::ToUnixPath(string(a->GetArg(1)));
	std::vector<CAsset*> assets = ReimportModel(record, error, warnings);
	const QString        file = QFileInfo(QtUtil::ToQString(record)).completeBaseName();
	if (!error.isEmpty())
	{
		ReportFailure(file, error);
		return;
	}
	ReportWarnings(file, warnings);
	CryLogAlways("[EditorMMD] mmd_reimport %s: %d asset(s)", record.c_str(), int(assets.size()));
	CAssetManager::GetInstance()->MergeAssets(assets);
}

void CmdPlace(IConsoleCmdArgs* a)
{
	if (a->GetArgCount() < 2)
	{
		CryLogAlways("usage: mmd_place <.mmdmodel game path> [name] [x,y,z]");
		return;
	}
	const string record = PathUtil::ToUnixPath(string(a->GetArg(1)));
	CAsset*      pAsset = CAssetManager::GetInstance()->FindAssetForMetadata((record + ".cryasset").c_str());
	if (!pAsset)
		pAsset = CAssetManager::GetInstance()->FindAssetForFile(record.c_str());
	if (!pAsset)
	{
		CryLogAlways("[EditorMMD] mmd_place: no asset %s (not imported, or the Asset Browser has not seen it yet)", record.c_str());
		return;
	}
	// exactly what the viewport drop does (LevelEditorViewport.cpp HandleDragEvent -> CObjectCreateTool::StartCreation)
	const char*  szClass = pAsset->GetType()->GetObjectClassName();
	const string objFile = pAsset->GetType()->GetObjectFilePath(pAsset);
	CUndo        undo("Place MMD Model");
	CBaseObject* pObject = szClass ? GetIEditor()->NewObject(szClass, objFile.c_str()) : nullptr;
	if (!pObject)
	{
		CryLogAlways("[EditorMMD] mmd_place: NewObject(%s, %s) failed", szClass ? szClass : "(no class)", objFile.c_str());
		return;
	}
	if (a->GetArgCount() > 2 && a->GetArg(2)[0])
	{
		if (GetIEditor()->GetObjectManager()->FindObject(a->GetArg(2)))
			pObject->SetUniqName(a->GetArg(2));
		else
			pObject->SetName(a->GetArg(2));
	}
	// position: x,y,z, or the terrain centre on the ground (as mmd_spawn)
	Vec3 p(ZERO);
	if (a->GetArgCount() <= 3 || sscanf(a->GetArg(3), "%f,%f,%f", &p.x, &p.y, &p.z) != 3)
	{
		const float size = float(gEnv->p3DEngine->GetTerrainSize());
		p = Vec3(size * 0.5f, size * 0.5f, gEnv->p3DEngine->GetTerrainElevation(size * 0.5f, size * 0.5f));
	}
	pObject->SetPos(p);
	CryLogAlways("[EditorMMD] mmd_place: %s (%s, %s)", pObject->GetName().c_str(), szClass, objFile.c_str());
}

//! mmd_select <object name> - test aid: selects the object outside the undo history (Python's select_object records an undo step,
//! and that alone marks the level modified, also for stock entities)
void CmdSelect(IConsoleCmdArgs* a)
{
	CBaseObject* pObject = a->GetArgCount() > 1 ? GetIEditor()->GetObjectManager()->FindObject(a->GetArg(1)) : nullptr;
	if (!pObject)
	{
		CryLogAlways("usage: mmd_select <object name> (no such object)");
		return;
	}
	GetIEditor()->GetIUndoManager()->Suspend();
	GetIEditor()->GetObjectManager()->SelectObject(pObject);
	GetIEditor()->GetIUndoManager()->Resume();
	CryLogAlways("[EditorMMD] mmd_select: %s", pObject->GetName().c_str());
}

void CmdAssign(IConsoleCmdArgs* a)
{
	if (a->GetArgCount() < 3)
	{
		CryLogAlways("usage: mmd_assign <object name> <.caf or .mmdcam game path>");
		return;
	}
	CBaseObject* pObject = GetIEditor()->GetObjectManager()->FindObject(a->GetArg(1));
	const string caf = PathUtil::ToUnixPath(string(a->GetArg(2)));
	CAsset*      pAsset = CAssetManager::GetInstance()->FindAssetForFile(caf.c_str());
	if (!pObject || !pAsset)
	{
		CryLogAlways("[EditorMMD] mmd_assign: %s", !pObject ? "no such object" : "no such asset");
		return;
	}
	if (!pObject->CanApplyAsset(*pAsset))
	{
		CryLogAlways("[EditorMMD] mmd_assign: %s does not take %s (not an MMD Model entity?)", pObject->GetName().c_str(), caf.c_str());
		return;
	}
	CUndo undo("Assign MMD motion");
	const bool ok = pObject->ApplyAsset(*pAsset, nullptr);
	CryLogAlways("[EditorMMD] mmd_assign %s <- %s: %s", pObject->GetName().c_str(), caf.c_str(), ok ? "ok" : "refused");
}

//! mmd_tool: drives the MMD Tool pane's own controls (automation; the pane must be open: mmd_tool open).
void CmdTool(IConsoleCmdArgs* a)
{
	std::vector<string> args;
	for (int i = 1; i < a->GetArgCount(); ++i)
		args.push_back(a->GetArg(i));
	if (args.empty())
	{
		CryLogAlways("usage: mmd_tool open | bind <entity> | play | pause | stop | loop 0|1 | speed <x> | start <f> | scrub <f> | frame <f> | group [all] | leave | offset <f> | "
		             "physics <0|1> <HSJR e.g. 1111> | part <key|all> on|off | partsmenu 1|0 | dance <name> | camera <name|none> | light <name|none|on|off> | look 0|1 | music <name|none> | musicoffset <f> | musicvolume <0..1> | musicmute 0|1 | importmusic <file> | set <path> <value> | apply | rebuild | revert | reset <group|all> [yes] | "
		             "importpmx <file> | importvmd <file> | expand <depth> | splitter <upper> <lower> | size <w> <h> | scrolltree <0..1> | shot <file.png> | dump <file>");
		return;
	}
	if (args[0] == "open")
	{
		IPane* pPane = GetIEditor()->FindDockable("MMD Tool");
		if (!pPane)
			pPane = GetIEditor()->CreateDockable("MMD Tool");
		if (pPane)
			GetIEditor()->RaiseDockable(pPane);
		CryLogAlways("[EditorMMD] mmd_tool open: %s", pPane ? "ok" : "FAILED");
		return;
	}
	CMmdToolPane* pPane = CMmdToolPane::Instance();
	string        reply;
	const bool    ok = pPane ? pPane->Automation(args, reply) : false;
	string        line;
	for (const string& s : args)
		line += " " + s;
	CryLogAlways("[EditorMMD] mmd_tool%s: %s", line.c_str(), pPane ? reply.c_str() : "the MMD Tool pane is not open (mmd_tool open)");
	(void)ok;
}

void CmdLook(IConsoleCmdArgs* a)
{
	std::vector<string> args;
	for (int i = 1; i < a->GetArgCount(); ++i)
		args.push_back(a->GetArg(i));
	if (!args.empty() && args[0] == "open")
	{
		IPane* pPane = GetIEditor()->FindDockable("MMD Material");
		if (!pPane)
			pPane = GetIEditor()->CreateDockable("MMD Material");
		if (pPane)
			GetIEditor()->RaiseDockable(pPane);
		CryLogAlways("[EditorMMD] mmd_look open: %s", pPane ? "ok" : "FAILED");
		return;
	}
	CMmdMaterialPane* pPane = CMmdMaterialPane::Instance();
	string            reply;
	if (pPane)
		pPane->Automation(args, reply);
	string line;
	for (const string& s : args)
		line += " " + s;
	CryLogAlways("[EditorMMD] mmd_look%s: %s", line.c_str(), pPane ? reply.c_str() : "the MMD Material pane is not open (mmd_look open)");
}

} // namespace

void ImportFileAsync(const QString& fileIn, const string& folder, const string& record, std::function<void(int)> done)
{
	const string file = PathUtil::ToUnixPath(QtUtil::ToString(fileIn));
	string       ext = PathUtil::GetExt(file);
	ext.MakeLower();
	const char*     szType = (ext == "pmx" || ext == "pmd") ? kModelType : ((ext == "vmd" || ext == "vpd") ? "Animation" : (IsMusicFile(fileIn) ? kMusicType : nullptr));
	CAssetImporter* pImporter = szType ? CAssetManager::GetInstance()->GetAssetImporter(ext, szType) : nullptr;
	if (!pImporter)
	{
		ReportFailure(fileIn, "no MMD importer for this file type (.pmx, .pmd, .vmd, .vpd or an audio file)");
		if (done)
			done(0);
		return;
	}
	const string type = szType;
	// as the Asset Browser's drop (CAssetDropHandler::ImportAsync): the importer on the IO queue, the merge on the main thread;
	// "Overwrite file?" is asked by the stock context when a file exists
	ThreadingUtils::AsyncQueue([=]() {
		CAssetImportContext ctx;
		ctx.SetInputFilePath(file);
		ctx.SetOutputDirectoryPath(folder);
		if (!record.empty())
		{
			ctx.SetSharedData("mmd.target", QtUtil::ToQString(record));
			ctx.SetSharedData("mmd.name", SanitizeName(QFileInfo(QtUtil::ToQString(file)).completeBaseName()));
			ctx.SetSharedData("mmd.loop", false);
		}
		std::vector<CAsset*> assets = pImporter->Import({ type }, ctx);
		CryLogAlways("[EditorMMD] MMD Tool import %s: %d asset(s)%s", file.c_str(), int(assets.size()), assets.empty() ? " - FAILED or cancelled" : "");
		ThreadingUtils::PostOnMainThread([done](std::vector<CAsset*>&& v) {
			const int n = int(v.size());
			CAssetManager::GetInstance()->MergeAssets(v);
			if (done)
				done(n);
		}, assets);
	});
}

void RegisterCommands()
{
	REGISTER_COMMAND("mmd_import", CmdImport, VF_NULL,
		"mmd_import <file.pmx|file.pmd|file.vmd|file.vpd|audio file> [folder:<game folder>] [model:<.mmdmodel game path>] [name:<anim or model name>] [loop:0|1] [offset:<frames>] [scale:<m per unit>] [flipv:0|1] [kind:character|prop|stage] [dialog:0|1] [async:0|1]\n"
		"Imports an MMD model, dance or music as the Asset Browser drop does (overwrite all; no target dialog when model: is given; "
		"a PMX shows the Import MMD Model options only with dialog:1).");
	REGISTER_COMMAND("mmd_reimport", CmdReimport, VF_NULL, "mmd_reimport <.mmdmodel game path>\nRe-import from the PMX the record names (and re-bake its motions).");
	REGISTER_COMMAND("mmd_place", CmdPlace, VF_NULL, "mmd_place <.mmdmodel game path> [name] [x,y,z]\nPlaces an MMD Model entity as dragging the asset into the viewport does.");
	REGISTER_COMMAND("mmd_tool", CmdTool, VF_NULL, "mmd_tool <command> ...\nDrives the MMD Tool pane (Tools > MMD Tool) for scripts; mmd_tool alone lists the commands.");
	REGISTER_COMMAND("mmd_look", CmdLook, VF_NULL, "mmd_look <command> ...\nDrives the MMD Material pane (Tools > MMD Material) for scripts; mmd_look alone lists the commands.");
	REGISTER_COMMAND("mmd_select", CmdSelect, VF_NULL, "mmd_select <object name>\nTest aid: selects the object without an undo step.");
	REGISTER_COMMAND("mmd_assign", CmdAssign, VF_NULL, "mmd_assign <object name> <.caf, .mmdcam, .mmdlight or .mmdmusic game path>\nAssigns a dance, a camera motion, a light motion or a music as dropping the asset on the entity does.");
	REGISTER_STRING("mmd_TextureFormat", "", VF_NULL,
		"Texture format of MMD model imports: empty (default) = the converter's default\n"
		"(BC7, block compressed); bc7; bgra8 = uncompressed, as imports in older versions (comparison / fallback). Read at every model import\n"
		"and re-import; not stored in the import record.");
	REGISTER_STRING("mmd_TextureCache", "%USER%/mmd_texcache", VF_NULL,
		"Folder of encoded textures shared by every MMD model import, re-import and Rebuild Physics: a texture whose source and\n"
		"settings were encoded once is linked (or copied) from there instead of encoded again. Entries are checked by size and content\n"
		"hash; the least recently used beyond 8 GB are removed. Empty or 0 = off. Default %USER%/mmd_texcache (the project's user folder).");
	REGISTER_INT("mmd_TextureStreaming", 1, VF_NULL,
		"Texture streaming of MMD model imports, re-imports and Rebuild Physics: 1 (default) = the BC7 textures stream\n"
		"by distance as RC's assets (less video memory with several models); 0 = every mip resident (the GPU's own mip\n"
		"choice). Switching rewrites one header byte per texture at the next import / rebuild, nothing is encoded again.");
	REGISTER_STRING("mmd_MaterialShader", "", VF_NULL,
		"Shader of the materials of MMD model imports: empty / illum (default) = stock Illum; mmdflat = the MmdFlat shader\n"
		"(texture colour) with the PMX edge flag / colour / size as its outline parameters (MMD Model > Rendering > Outline); mmdshade = the\n"
		"shaded MmdShade shader (texture colour lit, measured shade colour in shade; same outline parameters).\n"
		"Read at every model import and re-import; a re-import overwrites the .mtl; with the cvar empty it keeps the shader of the deployed .mtl.");
}

void UnregisterCommands()
{
	if (gEnv && gEnv->pConsole)
	{
		for (const char* c : { "mmd_import", "mmd_reimport", "mmd_place", "mmd_assign", "mmd_tool", "mmd_look", "mmd_select" })
			gEnv->pConsole->RemoveCommand(c);
		gEnv->pConsole->UnregisterVariable("mmd_TextureFormat");
		gEnv->pConsole->UnregisterVariable("mmd_MaterialShader");
	}
}

} // namespace MmdImport
