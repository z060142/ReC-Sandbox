// CrythonNative - system: logging, console & cvars, project paths, CryPak, time.
#include "StdAfx.h"
#include "Bindings.h"

#include <CrySystem/IConsole.h>
#include <CrySystem/ISystem.h>
#include <CrySystem/ITimer.h>
#include <CrySystem/IProjectManager.h>
#include <CrySystem/File/ICryPak.h>
#include <CryString/CryPath.h>
#include <PathUtils.h>

namespace CrythonNative
{
namespace
{
IConsole& Console()
{
	if (!gEnv || !gEnv->pConsole)
		throw NotReadyError("console is not available");
	return *gEnv->pConsole;
}

ICryPak& Pak()
{
	if (!gEnv || !gEnv->pCryPak)
		throw NotReadyError("CryPak is not available");
	return *gEnv->pCryPak;
}

Cry::IProjectManager& ProjectManager()
{
	Cry::IProjectManager* pProject = gEnv && gEnv->pSystem ? gEnv->pSystem->GetIProjectManager() : nullptr;
	if (!pProject)
		throw NotReadyError("project manager is not available");
	return *pProject;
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

py::object CVarValue(ICVar* pVar)
{
	switch (pVar->GetType())
	{
	case ECVarType::Int:    return py::int_(pVar->GetIVal());
	case ECVarType::Int64:  return py::int_(static_cast<long long>(pVar->GetI64Val()));
	case ECVarType::Float:  return py::float_(pVar->GetFVal());
	case ECVarType::String: return ToPyStr(pVar->GetString());
	default:                return py::none();
	}
}

const char* CVarTypeName(ECVarType type)
{
	switch (type)
	{
	case ECVarType::Int:    return "int";
	case ECVarType::Int64:  return "int64";
	case ECVarType::Float:  return "float";
	case ECVarType::String: return "string";
	default:                return "invalid";
	}
}

void ListFilesRecursive(ICryPak& pak, const std::string& folder, const std::string& pattern, bool recursive, bool includeDirs, py::list& out)
{
	const std::string base = folder.empty() ? std::string() : Slashes(folder) + (folder.back() == '/' || folder.back() == '\\' ? "" : "/");

	_finddata_t fd;
	intptr_t handle = pak.FindFirst((base + pattern).c_str(), &fd);
	if (handle != -1)
	{
		do
		{
			const std::string name = fd.name;
			if (name == "." || name == "..")
				continue;
			const bool isDir = (fd.attrib & _A_SUBDIR) != 0;
			if (!isDir || includeDirs)
				out.append(py::cast(base + name));
		}
		while (pak.FindNext(handle, &fd) >= 0);
		pak.FindClose(handle);
	}

	if (!recursive)
		return;

	handle = pak.FindFirst((base + "*").c_str(), &fd);
	if (handle == -1)
		return;
	std::vector<std::string> subFolders;
	do
	{
		const std::string name = fd.name;
		if (name != "." && name != ".." && (fd.attrib & _A_SUBDIR))
			subFolders.push_back(base + name);
	}
	while (pak.FindNext(handle, &fd) >= 0);
	pak.FindClose(handle);

	for (const std::string& sub : subFolders)
		ListFilesRecursive(pak, sub, pattern, true, includeDirs, out);
}
} // namespace

void RegisterSystem(py::module_& m)
{
	//////////////////////////////////////////////////////////////////////////
	// Logging (to the editor console and Editor.log)

	m.def("log", [](const std::string& message) { CryLog("%s", message.c_str()); }, py::arg("message"),
	      "Log at normal verbosity (shown with log_Verbosity >= 1).");
	m.def("log_always", [](const std::string& message) { CryLogAlways("%s", message.c_str()); }, py::arg("message"));
	m.def("log_warning", [](const std::string& message) { CryWarning(VALIDATOR_MODULE_EDITOR, VALIDATOR_WARNING, "%s", message.c_str()); },
	      py::arg("message"));
	m.def("log_error", [](const std::string& message) { CryWarning(VALIDATOR_MODULE_EDITOR, VALIDATOR_ERROR, "%s", message.c_str()); },
	      py::arg("message"));

	//////////////////////////////////////////////////////////////////////////
	// Console & cvars

	m.def("execute_console", [](const std::string& command, bool silent, bool deferred)
	{
		CN_MAIN_THREAD();
		Console().ExecuteString(command.c_str(), silent, deferred);
	}, py::arg("command"), py::arg("silent") = false, py::arg("deferred") = false,
	"Execute a console command/cvar assignment (IConsole::ExecuteString).");

	m.def("has_cvar", [](const std::string& name) { return Console().GetCVar(name.c_str()) != nullptr; }, py::arg("name"));

	m.def("get_cvar", [](const std::string& name, py::object defaultValue) -> py::object
	{
		ICVar* pVar = Console().GetCVar(name.c_str());
		return pVar ? CVarValue(pVar) : defaultValue;
	}, py::arg("name"), py::arg("default") = py::none(),
	"Typed cvar value (int/float/str), or `default` when the cvar does not exist (never raises).");

	m.def("set_cvar", [](const std::string& name, py::object value)
	{
		CN_MAIN_THREAD();
		ICVar* pVar = Console().GetCVar(name.c_str());
		if (!pVar)
			throw py::key_error("no cvar '" + name + "'");
		if (py::isinstance<py::bool_>(value))
			pVar->Set(value.cast<bool>() ? 1 : 0);
		else if (py::isinstance<py::int_>(value))
		{
			if (pVar->GetType() == ECVarType::Float)
				pVar->Set(value.cast<float>());
			else if (pVar->GetType() == ECVarType::Int64)
				pVar->Set(static_cast<int64>(value.cast<long long>()));
			else if (pVar->GetType() == ECVarType::String)
				pVar->Set(py::str(value).cast<std::string>().c_str());
			else
				pVar->Set(value.cast<int>());
		}
		else if (py::isinstance<py::float_>(value))
		{
			if (pVar->GetType() == ECVarType::String)
				pVar->Set(py::str(value).cast<std::string>().c_str());
			else
				pVar->Set(value.cast<float>());
		}
		else
			pVar->Set(py::str(value).cast<std::string>().c_str());
	}, py::arg("name"), py::arg("value"), "Set a cvar; the value is converted to the cvar's type.");

	m.def("get_cvar_info", [](const std::string& name) -> py::object
	{
		ICVar* pVar = Console().GetCVar(name.c_str());
		if (!pVar)
			return py::none();
		py::dict info;
		info["name"] = ToPyStr(pVar->GetName());
		info["type"] = CVarTypeName(pVar->GetType());
		info["value"] = CVarValue(pVar);
		info["help"] = ToPyStr(pVar->GetHelp());
		info["flags"] = pVar->GetFlags();
		info["read_only"] = (pVar->GetFlags() & VF_READONLY) != 0;
		info["cheat"] = (pVar->GetFlags() & VF_CHEAT) != 0;
		info["const"] = pVar->IsConstCVar();
		return std::move(info);
	}, py::arg("name"));

	m.def("list_cvars", [](const std::string& prefix, bool includeCommands)
	{
		IConsole& console = Console();
		size_t capacity = console.GetNumVars(includeCommands);
		if (capacity == 0)
			capacity = 1;
		std::vector<const char*> names(capacity, nullptr);
		const size_t count = console.GetSortedVars(names.data(), names.size(), prefix.empty() ? nullptr : prefix.c_str(), includeCommands ? 0 : 1);
		std::vector<std::string> result;
		result.reserve(count);
		for (size_t i = 0; i < count; ++i)
		{
			if (names[i])
				result.emplace_back(names[i]);
		}
		return result;
	}, py::arg("prefix") = "", py::arg("include_commands") = false,
	"Sorted cvar names (invisible cvars excluded), optionally filtered by prefix.");

	//////////////////////////////////////////////////////////////////////////
	// Paths (absolute paths use forward slashes, no trailing slash)

	m.def("engine_root", []() { return Slashes(PathUtil::GetEnginePath().c_str()); }, "Engine root folder.");
	m.def("editor_folder", []() { return Slashes(PathUtil::GetEditorFolderPath().c_str()); }, "<engine>/Editor.");
	m.def("project_root", []() { return Slashes(ProjectManager().GetCurrentProjectDirectoryAbsolute()); },
	      "Folder containing the .cryproject (correct for projects outside the engine folder).");
	m.def("project_file", []() { return Slashes(ProjectManager().GetProjectFilePath()); }, "Absolute .cryproject path.");
	m.def("project_name", []() { return std::string(ProjectManager().GetCurrentProjectName()); });
	m.def("project_guid", []() { return GuidToString(ProjectManager().GetCurrentProjectGUID()); });
	m.def("asset_dir", []() { return Slashes(ProjectManager().GetCurrentAssetDirectoryAbsolute()); },
	      "Absolute asset directory of the project (what general.get_game_folder() should have returned).");
	m.def("asset_dir_relative", []() { return Slashes(ProjectManager().GetCurrentAssetDirectoryRelative()); },
	      "Asset directory relative to the project root, e.g. 'Assets'.");
	m.def("user_sandbox_folder", []() { CN_MAIN_THREAD(); return Slashes(PathUtil::GetUserSandboxFolder().c_str()); },
	      "Project-local editor user folder for temporary data.");
	m.def("editor_cache_folder", []() { CN_MAIN_THREAD(); return Slashes(PathUtil::GetEditorCachePath().c_str()); });

	m.def("to_game_path", [](const std::string& path) { CN_MAIN_THREAD(); return Slashes(PathUtil::ToGamePath(string(path.c_str())).c_str()); },
	      py::arg("path"), "Convert an absolute path (or any asset path) to an asset-relative game path.");

	m.def("to_absolute_path", [](const std::string& gamePath)
	{
		std::string path = Slashes(gamePath);
		while (!path.empty() && path.front() == '/')
			path.erase(path.begin());
		return Slashes(ProjectManager().GetCurrentAssetDirectoryAbsolute()) + "/" + path;
	}, py::arg("game_path"), "Absolute file-system path of an asset-relative game path.");

	m.def("resolve_path", [](const std::string& path, bool forWriting)
	{
		CryPathString resolved;
		Pak().AdjustFileName(path.c_str(), resolved, ICryPak::FLAGS_PATH_REAL | ICryPak::FLAGS_NO_LOWCASE | (forWriting ? ICryPak::FLAGS_FOR_WRITING : 0));
		return Slashes(resolved.c_str());
	}, py::arg("path"), py::arg("for_writing") = false, "CryPak path resolution (ICryPak::AdjustFileName).");

	//////////////////////////////////////////////////////////////////////////
	// CryPak files (game paths; also finds files inside .pak archives)

	m.def("file_exists", [](const std::string& path, const std::string& location)
	{
		ICryPak::EFileSearchLocation where = ICryPak::eFileLocation_Any;
		if (location == "disk")
			where = ICryPak::eFileLocation_OnDisk;
		else if (location == "pak")
			where = ICryPak::eFileLocation_InPak;
		return Pak().IsFileExist(path.c_str(), where);
	}, py::arg("path"), py::arg("location") = "any", "location: 'any', 'disk' or 'pak'.");

	m.def("is_folder", [](const std::string& path) { return Pak().IsFolder(path.c_str()); }, py::arg("path"));

	m.def("read_file", [](const std::string& path)
	{
		ICryPak& pak = Pak();
		FILE* pFile = pak.FOpen(path.c_str(), "rb");
		if (!pFile)
			throw py::value_error("cannot open '" + path + "' through CryPak");
		const size_t size = pak.FGetSize(pFile);
		std::string bytes(size, '\0');
		const size_t read = size ? pak.FReadRawAll(&bytes[0], size, pFile) : 0;
		pak.FClose(pFile);
		bytes.resize(read);
		return py::bytes(bytes);
	}, py::arg("path"), "Read a file through CryPak (loose file or inside a .pak) as bytes.");

	m.def("list_files", [](const std::string& folder, const std::string& pattern, bool recursive, bool includeDirs)
	{
		py::list result;
		ListFilesRecursive(Pak(), folder, pattern, recursive, includeDirs, result);
		return result;
	}, py::arg("folder"), py::arg("pattern") = "*.*", py::arg("recursive") = false, py::arg("include_dirs") = false,
	"Files in a game folder (CryPak FindFirst/FindNext, includes .pak content). Returns game paths.");

	//////////////////////////////////////////////////////////////////////////
	// Time & frame

	m.def("get_time", []() { return gEnv && gEnv->pTimer ? gEnv->pTimer->GetCurrTime() : 0.0f; }, "ITimer::GetCurrTime (seconds).");
	m.def("get_frame_time", []() { return gEnv && gEnv->pTimer ? gEnv->pTimer->GetFrameTime() : 0.0f; });
	m.def("get_frame_rate", []() { return gEnv && gEnv->pTimer ? gEnv->pTimer->GetFrameRate() : 0.0f; });
	m.def("get_async_time", []() { return gEnv && gEnv->pTimer ? gEnv->pTimer->GetAsyncCurTime() : 0.0f; });
	m.def("get_frame_id", []() { return gEnv ? gEnv->nMainFrameID : 0u; });
	m.def("is_editor", []() { return gEnv && gEnv->IsEditor(); });
	m.def("is_editor_game_mode", []() { return gEnv && gEnv->IsEditorGameMode(); });
	m.def("is_editing", []() { return gEnv && gEnv->IsEditing(); }, "True in edit mode (not game/simulation).");
}

} // namespace CrythonNative
