// CrythonNative - level lifecycle, export, game and simulation mode.
#include "StdAfx.h"
#include "Bindings.h"

#include <CryEdit.h>
#include <CryEditDoc.h>
#include <GameEngine.h>
#include <ILevelEditor.h>
#include <PathUtils.h>
#include <CryGame/IGameFramework.h>
#include <CrySystem/IProjectManager.h>
#include <../CryAction/ILevelSystem.h>

#include <QDir>
#include <QFileInfo>

namespace CrythonNative
{
namespace
{
CCryEditApp& App()
{
	CN_MAIN_THREAD();
	CCryEditApp* pApp = CCryEditApp::GetInstance();
	if (!pApp)
		throw NotReadyError("editor application is not available");
	return *pApp;
}

CGameEngine& GameEngine()
{
	CN_MAIN_THREAD();
	CGameEngine* pGameEngine = GetIEditor() ? GetIEditor()->GetGameEngine() : nullptr;
	if (!pGameEngine)
		throw NotReadyError("game engine is not available");
	return *pGameEngine;
}

bool LevelLoaded()
{
	ILevelEditor* pLevelEditor = GetIEditor() ? GetIEditor()->GetLevelEditor() : nullptr;
	return pLevelEditor && pLevelEditor->IsLevelLoaded();
}

std::string Slashes(std::string path)
{
	for (char& c : path)
	{
		if (c == '\\')
			c = '/';
	}
	return path;
}

std::string AssetsRoot()
{
	return Slashes(PathUtil::GetGameProjectAssetsPath().c_str());
}

//! "Levels/Foo", "Levels/Foo/Foo.level", "<abs>/Foo.level" or a level folder -> absolute .level file.
std::string ResolveLevelFile(const std::string& input)
{
	std::string path = Slashes(input);
	while (!path.empty() && path.back() == '/')
		path.pop_back();

	const bool isAbsolute = path.size() > 2 && (path[1] == ':' || path[0] == '/');
	if (!isAbsolute)
		path = AssetsRoot() + "/" + path;

	const size_t length = path.size();
	if (length > 6 && stricmp(path.c_str() + length - 6, ".level") == 0)
		return path;
	if (length > 15 && stricmp(path.c_str() + length - 15, ".level.cryasset") == 0)
		return path.substr(0, length - 9);

	const size_t slash = path.find_last_of('/');
	const std::string leaf = slash == std::string::npos ? path : path.substr(slash + 1);
	return path + "/" + leaf + ".level";
}

//! Level name relative to the assets folder without extension ("Levels/Foo").
std::string RelativeLevelName(const std::string& input)
{
	std::string path = Slashes(input);
	const std::string root = AssetsRoot() + "/";
	if (path.size() > root.size() && strnicmp(path.c_str(), root.c_str(), root.size()) == 0)
		path = path.substr(root.size());
	while (!path.empty() && path.back() == '/')
		path.pop_back();
	const size_t length = path.size();
	if (length > 6 && stricmp(path.c_str() + length - 6, ".level") == 0)
	{
		path.resize(length - 6);
		const size_t slash = path.find_last_of('/');
		if (slash != std::string::npos)
			path.resize(slash); // drop "<leaf>" file part: Levels/Foo/Foo -> Levels/Foo
	}
	return path;
}
} // namespace

void RegisterLevel(py::module_& m)
{
	m.def("is_loaded", []() { CN_MAIN_THREAD(); return LevelLoaded(); });
	m.def("is_loading", []()
	{
		CN_MAIN_THREAD();
		CCryEditDoc* pDoc = GetIEditor() ? GetIEditor()->GetDocument() : nullptr;
		return pDoc && pDoc->IsLevelBeingLoaded();
	});
	m.def("get_name", []() { CN_MAIN_THREAD(); const char* sz = GetIEditor()->GetLevelName(); return std::string(sz ? sz : ""); },
	      "Current level name ('' when none).");
	m.def("get_path", []() { CN_MAIN_THREAD(); const char* sz = GetIEditor()->GetLevelPath(); return Slashes(sz ? sz : ""); },
	      "Absolute folder of the current level.");
	m.def("get_file", []() -> py::object
	{
		CN_MAIN_THREAD();
		CCryEditDoc* pDoc = GetIEditor()->GetDocument();
		if (!pDoc || !LevelLoaded())
			return py::none();
		return py::cast(Slashes(pDoc->GetPathName().c_str()));
	}, "Absolute .level file of the current level, or None.");

	m.def("list", []()
	{
		CN_MAIN_THREAD();
		ILevelSystem* pLevels = gEnv && gEnv->pGameFramework ? gEnv->pGameFramework->GetILevelSystem() : nullptr;
		py::list result;
		if (!pLevels)
			return result;
		for (int i = 0; i < pLevels->GetLevelCount(); ++i)
		{
			ILevelInfo* pLevel = pLevels->GetLevelInfo(i);
			if (!pLevel)
				continue;
			py::dict info;
			info["name"] = ToPyStr(pLevel->GetName());
			info["display_name"] = ToPyStr(pLevel->GetDisplayName());
			info["path"] = ToPyStr(pLevel->GetPath());
			result.append(info);
		}
		return result;
	}, "Levels known to the level system (name, display_name, path).");

	m.def("open", [](const std::string& level, bool discardChanges)
	{
		CCryEditApp& app = App();
		const std::string file = ResolveLevelFile(level);
		if (!QFileInfo(QString::fromUtf8(file.c_str())).exists())
			throw py::value_error("level file not found: " + file);
		if (discardChanges)
			app.DiscardLevelChanges();
		CCryEditDoc* pDoc = app.LoadLevel(file.c_str());
		return pDoc != nullptr && LevelLoaded();
	}, py::arg("level"), py::arg("discard_changes") = false,
	"Open a level: 'Levels/Name', an absolute .level path or a level folder.\n"
	"discard_changes=True skips the save prompt for the current level. Returns True when loaded.");

	m.def("save", []()
	{
		CN_MAIN_THREAD();
		CCryEditDoc* pDoc = GetIEditor()->GetDocument();
		if (!pDoc || !LevelLoaded())
			throw NotReadyError("no level is loaded");
		return pDoc->DoSave(pDoc->GetPathName().c_str(), TRUE) != FALSE;
	}, "Save the current level. Returns success.");

	m.def("create", [](const std::string& name, int resolution, float unitSize, bool useTerrain, bool overwrite)
	{
		CCryEditApp& app = App();
		const std::string relative = RelativeLevelName(name);
		if (relative.empty())
			throw py::value_error("level name must not be empty, e.g. 'Levels/MyLevel'");
		const std::string folder = AssetsRoot() + "/" + relative;
		if (!overwrite && QDir(QString::fromUtf8(folder.c_str())).exists())
			throw Error("level folder already exists: " + folder + " (CreateLevel deletes it; pass overwrite=True to allow)");
		const CCryEditApp::ECreateLevelResult result = app.CreateLevel(string(relative.c_str()), resolution, unitSize, useTerrain);
		if (result != CCryEditApp::ECLR_OK)
			throw Error("CreateLevel('" + relative + "') failed");
		return LevelLoaded();
	}, py::arg("name"), py::arg("resolution") = 1024, py::arg("unit_size") = 1.0f, py::arg("use_terrain") = true,
	   py::arg("overwrite") = false,
	"Create and open a new level ('Levels/MyLevel'). Refuses to replace an existing folder unless overwrite=True.");

	m.def("export_to_engine", [](bool exportTextures)
	{
		if (!LevelLoaded())
			throw NotReadyError("no level is loaded");
		App().ExportLevel(true, exportTextures, true);
	}, py::arg("export_textures") = false, "Export the level to the engine (level.pak), like File > Export to Engine.");

	//////////////////////////////////////////////////////////////////////////
	// Game / simulation mode

	m.def("is_game_mode", []() { CN_MAIN_THREAD(); return GetIEditor()->IsInGameMode(); });

	m.def("set_game_mode", [](bool active)
	{
		CN_MAIN_THREAD();
		if (active && !LevelLoaded())
			throw NotReadyError("no level is loaded");
		GetIEditor()->SetInGameMode(active);
		GameEngine().Update(); // apply the deferred request now
		return GetIEditor()->IsInGameMode();
	}, py::arg("active"), "Enter/leave game mode (Ctrl+G). Returns the resulting state.");

	m.def("is_simulation_mode", []() { return GameEngine().GetSimulationMode(); }, "AI/Physics simulation (Ctrl+P) state.");

	m.def("set_simulation_mode", [](bool enabled)
	{
		GameEngine().SetSimulationMode(enabled);
		GetISystem()->GetISystemEventDispatcher()->OnSystemEvent(ESYSTEM_EVENT_EDITOR_SIMULATION_MODE_CHANGED, enabled ? 1 : 0, 0);
		return GameEngine().GetSimulationMode();
	}, py::arg("enabled"));
}

} // namespace CrythonNative
