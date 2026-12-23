// CrythonNative - editor environment: viewport camera, editor commands
// (structured, no command-line parsing), Python-backed commands, misc.
#include "StdAfx.h"
#include "Bindings.h"
#include "EditorHelpers.h"

#include <Commands/Command.h>
#include <Commands/CustomCommand.h>
#include <Commands/ICommandManager.h>
#include <IObjectManager.h>
#include <IViewportManager.h>
#include <KeyboardShortcut.h>
#include <Objects/SelectionGroup.h>
#include <Viewport.h>

#include <map>
#include <memory>

namespace CrythonNative
{
namespace
{
//////////////////////////////////////////////////////////////////////////
// Viewport helpers

CViewport& GameViewport()
{
	CN_MAIN_THREAD();
	IViewportManager* pViewports = GetIEditor() ? GetIEditor()->GetViewportManager() : nullptr;
	CViewport* pViewport = pViewports ? pViewports->GetGameViewport() : nullptr;
	if (!pViewport)
		throw NotReadyError("no perspective (game) viewport is open");
	return *pViewport;
}

void ApplyViewTM(CViewport& viewport, const Matrix34& tm)
{
	viewport.SetViewTM(tm);
	viewport.UpdateContent(eRedrawViewports);
	GetIEditor()->UpdateViews(eRedrawViewports);
}

Matrix34 ViewTMFrom(const Vec3& position, const Quat& rotation)
{
	return Matrix34::Create(Vec3(1.0f, 1.0f, 1.0f), rotation.GetNormalized(), position);
}

//////////////////////////////////////////////////////////////////////////
// Commands

ICommandManager& CommandManager()
{
	CN_MAIN_THREAD();
	ICommandManager* pCommands = GetIEditor() ? GetIEditor()->GetICommandManager() : nullptr;
	if (!pCommands)
		throw NotReadyError("editor command manager is not available");
	return *pCommands;
}

std::string ArgumentText(const py::handle& value)
{
	if (py::isinstance<py::bool_>(value))
		return value.cast<bool>() ? "true" : "false";
	if (py::isinstance<Vec3>(value))
	{
		const Vec3 v = value.cast<Vec3>();
		return Format("%g,%g,%g", v.x, v.y, v.z);
	}
	return py::str(value).cast<std::string>();
}

bool IsValidCommandId(const std::string& id)
{
	if (id.empty())
		return false;
	for (char c : id)
	{
		if (!(isalnum(static_cast<unsigned char>(c)) || c == '_'))
			return false;
	}
	return true;
}

const char* const kPythonCommandModule = "crython";

//! Editor command whose body is a Python callable. Lives in module "crython",
//! so it shows up in the keyboard shortcut editor and can be bound to keys or
//! added to menus like any built-in command.
class CPythonCommand final : public CUiCommand
{
public:
	CPythonCommand(const std::string& name, const std::string& description, py::object fn)
		: CUiCommand(kPythonCommandModule, name.c_str(), CCommandDescription(description.empty() ? string("CrythonNative Python command") : string(description.c_str())))
		, m_fn(std::move(fn))
	{}

	~CPythonCommand()
	{
		// Commands are only destroyed through UnregisterCommand() on the main
		// thread, where the GIL is held.
		m_fn = py::object();
	}

	dll_string Execute(const CArgs& args) override
	{
		if (!Py_IsInitialized() || !m_fn)
			return dll_string("");
		const PyGILState_STATE gil = PyGILState_Ensure();
		std::string result;
		try
		{
			py::list pyArgs;
			for (int i = 0; i < args.GetArgCount(); ++i)
				pyArgs.append(py::cast(args.GetArg(i)));
			py::object ret = m_fn(*pyArgs);
			if (!ret.is_none())
				result = py::str(ret).cast<std::string>();
		}
		catch (py::error_already_set& error)
		{
			PrintPythonException(error, Format("command %s.%s", kPythonCommandModule, GetName().c_str()).c_str());
		}
		catch (const std::exception& error)
		{
			CryLogAlways("[CrythonNative] command %s.%s raised: %s", kPythonCommandModule, GetName().c_str(), error.what());
		}
		PyGILState_Release(gil);
		return dll_string(result.c_str());
	}

	bool CanBeUICommand() const override { return true; }

private:
	py::object m_fn;
};

void DeletePythonCommand(void* pCommand)
{
	delete static_cast<CPythonCommand*>(pCommand);
}

struct SRegisteredCommand
{
	CCustomCommand* pMenuEntry = nullptr; // owned by the command manager once registered
};

std::map<std::string, SRegisteredCommand>& RegisteredCommands()
{
	static std::map<std::string, SRegisteredCommand> s_commands;
	return s_commands;
}

void UnregisterPythonCommand(const std::string& id)
{
	auto& commands = RegisteredCommands();
	auto it = commands.find(id);
	if (it == commands.end())
		return;
	if (ICommandManager* pCommands = GetIEditor() ? GetIEditor()->GetICommandManager() : nullptr)
	{
		if (it->second.pMenuEntry)
			it->second.pMenuEntry->Unregister(); // deletes the entry
		pCommands->UnregisterCommand((string(kPythonCommandModule) + "." + id.c_str()).c_str());
	}
	commands.erase(it);
}

py::dict CommandInfo(CCommand* pCommand)
{
	py::dict info;
	info["name"] = pCommand->GetCommandString();
	info["module"] = pCommand->GetModule();
	info["description"] = pCommand->GetDescription();
	py::list params;
	for (const auto& param : pCommand->GetParameters())
		params.append(py::make_tuple(param.GetName(), param.GetDescription()));
	info["params"] = params;
	info["scripting"] = pCommand->IsAvailableInScripting();
	info["custom"] = pCommand->IsCustomCommand();
	return info;
}

} // namespace

void ShutdownEditorEnvironment()
{
	std::vector<std::string> ids;
	for (const auto& entry : RegisteredCommands())
		ids.push_back(entry.first);
	for (const std::string& id : ids)
		UnregisterPythonCommand(id);
}

void RegisterEditorEnvironment(py::module_& m)
{
	//////////////////////////////////////////////////////////////////////////
	// Viewport camera (perspective viewport)

	m.def("get_view_tm", []() { return Matrix34(GameViewport().GetViewTM()); },
	      "World transform of the perspective viewport camera (+Y forward).");

	m.def("set_view_tm", [](const Matrix34& tm) { ApplyViewTM(GameViewport(), tm); }, py::arg("tm"),
	      "Move the viewport camera. Collision/terrain-follow preferences may adjust it; read it back if it matters.");

	m.def("get_camera_position", []() { return GameViewport().GetViewTM().GetTranslation(); });

	m.def("get_camera_rotation", []()
	{
		const Matrix34 tm = GameViewport().GetViewTM();
		Matrix33 basis;
		basis.SetFromVectors(tm.GetColumn0().GetNormalizedSafe(Vec3(1, 0, 0)), tm.GetColumn1().GetNormalizedSafe(Vec3(0, 1, 0)),
		                     tm.GetColumn2().GetNormalizedSafe(Vec3(0, 0, 1)));
		return Quat(basis).GetNormalized();
	});

	m.def("get_camera_forward", []() { return GameViewport().GetViewTM().GetColumn1().GetNormalizedSafe(Vec3(0, 1, 0)); },
	      "Unit forward vector of the viewport camera.");

	m.def("set_camera", [](py::object position, py::object rotation)
	{
		CViewport& viewport = GameViewport();
		Matrix34 tm = viewport.GetViewTM();
		Vec3 pos = tm.GetTranslation();
		if (!position.is_none())
			pos = position.cast<Vec3>();
		if (!rotation.is_none())
			tm = ViewTMFrom(pos, rotation.cast<Quat>());
		tm.SetTranslation(pos);
		ApplyViewTM(viewport, tm);
	}, py::arg("position") = py::none(), py::arg("rotation") = py::none());

	m.def("look_at", [](const Vec3& target, py::object position)
	{
		CViewport& viewport = GameViewport();
		const Vec3 eye = position.is_none() ? viewport.GetViewTM().GetTranslation() : position.cast<Vec3>();
		const Vec3 direction = (target - eye).GetNormalizedSafe(Vec3(0, 1, 0));
		ApplyViewTM(viewport, ViewTMFrom(eye, Quat::CreateRotationVDir(direction)));
	}, py::arg("target"), py::arg("position") = py::none(), "Point the viewport camera at `target` (optionally moving it first).");

	m.def("get_point_in_front_of_camera", [](float distance)
	{
		const Matrix34 tm = GameViewport().GetViewTM();
		return tm.GetTranslation() + tm.GetColumn1().GetNormalizedSafe(Vec3(0, 1, 0)) * distance;
	}, py::arg("distance") = 3.0f, "World point `distance` metres in front of the viewport camera.");

	m.def("focus_selection", []()
	{
		const CSelectionGroup* pSelection = ObjectManager().GetSelection();
		if (pSelection && !pSelection->IsEmpty())
			GameViewport().CenterOnSelection();
	});

	m.def("focus_box", [](AABB box) { GameViewport().CenterOnAABB(&box); }, py::arg("box"));

	m.def("focus_objects", [](py::object objects)
	{
		AABB bounds;
		bounds.Reset();
		for (CBaseObject* pObject : ObjectsFromPy(objects))
		{
			AABB box;
			box.Reset();
			pObject->GetBoundBox(box);
			if (!box.IsReset())
				bounds.Add(box);
		}
		if (!bounds.IsReset())
			GameViewport().CenterOnAABB(&bounds);
	}, py::arg("objects"));

	m.def("get_fov", []() { return RAD2DEG(GameViewport().GetFOV()); }, "Viewport field of view in degrees.");
	m.def("set_fov", [](float degrees) { GameViewport().SetFOV(DEG2RAD(degrees)); }, py::arg("degrees"));

	m.def("redraw_viewports", []() { CN_MAIN_THREAD(); GetIEditor()->UpdateViews(eRedrawViewports); });

	//////////////////////////////////////////////////////////////////////////
	// Editor commands (structured: arguments are passed directly to the
	// command, never through the quote-sensitive command-line parser)

	m.def("execute_command", [](const std::string& name, py::args args)
	{
		CCommand* pCommand = CommandManager().GetCommand(name.c_str());
		if (!pCommand)
			throw py::key_error("no editor command '" + name + "' (see editor.get_commands())");
		if (args.size() > 8)
			throw py::value_error("editor commands take at most 8 arguments");

		std::vector<std::string> texts;
		for (py::handle arg : args)
			texts.push_back(ArgumentText(arg));
		CCommand::CArgs commandArgs;
		for (const std::string& text : texts)
			commandArgs.Add(text.c_str());
		const dll_string result = pCommand->Execute(commandArgs);
		return std::string(result.c_str());
	}, py::arg("name"),
	"Run an editor command with Python arguments, e.g. execute_command('general.open_level_no_prompt', path).\n"
	"Arguments go straight to the command: quotes, spaces and '%' need no escaping. Returns the result text.");

	m.def("execute_command_line", [](const std::string& line)
	{
		return CommandManager().Execute(string(line.c_str()));
	}, py::arg("line"),
	"Run a raw command line through Sandbox's parser (single-quote rules apply; console fallback).");

	m.def("has_command", [](const std::string& name) { return CommandManager().GetCommand(name.c_str()) != nullptr; },
	      py::arg("name"));

	m.def("get_commands", [](const std::string& module)
	{
		std::vector<CCommand*> commands;
		CommandManager().GetCommandList(commands);
		py::list result;
		for (CCommand* pCommand : commands)
		{
			if (pCommand && (module.empty() || pCommand->GetModule() == module.c_str()))
				result.append(CommandInfo(pCommand));
		}
		return result;
	}, py::arg("module") = "", "Registered editor commands as dicts (name, module, description, params, ...).");

	m.def("register_command", [](const std::string& id, py::object fn, py::object label, const std::string& description,
	                             const std::string& shortcut, const std::string& icon, bool addToCustomMenu)
	{
		if (!IsValidCommandId(id))
			throw py::value_error("command id must be letters, digits and '_' only (it becomes 'crython.<id>')");
		if (!PyCallable_Check(fn.ptr()))
			throw py::type_error("fn is not callable");

		ICommandManager& commands = CommandManager();
		UnregisterPythonCommand(id); // re-registering replaces

		const std::string text = label.is_none() ? id : label.cast<std::string>();
		CPythonCommand* pCommand = new CPythonCommand(id, description, std::move(fn));
		if (!commands.AddCommand(pCommand, &DeletePythonCommand))
		{
			delete pCommand;
			throw Error("AddCommand failed for 'crython." + id + "' (name already used?)");
		}
		commands.SetUiDescription(kPythonCommandModule, id.c_str(),
		                          CUiCommand::UiInfo(text.c_str(), icon.c_str(), CKeyboardShortcut(shortcut.c_str()), false));

		SRegisteredCommand entry;
		const std::string fullName = std::string(kPythonCommandModule) + "." + id;
		if (addToCustomMenu)
		{
			entry.pMenuEntry = new CCustomCommand(string(text.c_str()), string(fullName.c_str()));
			entry.pMenuEntry->Register();
		}
		RegisteredCommands()[id] = entry;
		return fullName;
	}, py::arg("command_id"), py::arg("fn"), py::arg("label") = py::none(), py::arg("description") = "",
	   py::arg("shortcut") = "", py::arg("icon") = "", py::arg("add_to_custom_menu") = true,
	"Register a Python callable as editor command 'crython.<command_id>'.\n"
	"It can be bound to a shortcut (Keyboard Shortcuts editor or `shortcut='Ctrl+Shift+Q'`),\n"
	"and with add_to_custom_menu=True it is listed under Tools > Custom Commands.\n"
	"No script path or quoted command string is involved. Returns the full command name.");

	m.def("unregister_command", [](const std::string& id) { CN_MAIN_THREAD(); UnregisterPythonCommand(id); }, py::arg("command_id"));

	m.def("get_registered_commands", []()
	{
		std::vector<std::string> ids;
		for (const auto& entry : RegisteredCommands())
			ids.push_back(std::string(kPythonCommandModule) + "." + entry.first);
		return ids;
	});

	//////////////////////////////////////////////////////////////////////////
	// Misc editor state

	m.def("get_user_folder", []() { CN_MAIN_THREAD(); return string(GetIEditor()->GetUserFolder()); },
	      "Editor user folder (<project>/user/...).");
	m.def("is_document_ready", []() { CN_MAIN_THREAD(); return GetIEditor()->IsDocumentReady(); });
	m.def("set_modified", [](bool modified) { CN_MAIN_THREAD(); GetIEditor()->SetModifiedFlag(modified); }, py::arg("modified") = true,
	      "Mark the level as modified (or clean).");
	m.def("open_pane", [](const std::string& className) { CN_MAIN_THREAD(); return GetIEditor()->CreateDockable(className.c_str()) != nullptr; },
	      py::arg("class_name"), "Open a dockable editor pane by class name (e.g. 'Console', 'Asset Browser'). Returns success.");
	m.def("find_pane", [](const std::string& className) { CN_MAIN_THREAD(); return GetIEditor()->FindDockable(className.c_str()) != nullptr; },
	      py::arg("class_name"));
}

} // namespace CrythonNative
