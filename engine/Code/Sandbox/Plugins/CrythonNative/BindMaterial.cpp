// CrythonNative - editor materials (CMaterialManager / CMaterial).
//
// Material handles store the material name (game path without .mtl) plus an
// optional sub-material index and are resolved on every call. Edits record
// undo and update the engine material immediately; call Material.save() to
// write the .mtl file.
#include "StdAfx.h"
#include "Bindings.h"
#include "EditorHelpers.h"

#include <IUndoObject.h>
#include <Material/Material.h>
#include <Material/MaterialManager.h>
#include <Objects/BaseObject.h>
#include <Util/Variable.h>
#include <CryRenderer/IShader.h>

namespace CrythonNative
{
struct HMaterial
{
	std::string name;           //!< material name, e.g. "materials/rock"
	int         subIndex = -1;  //!< >= 0: sub-material slot of `name`
};

namespace
{
CMaterialManager& MaterialManager()
{
	CN_MAIN_THREAD();
	CMaterialManager* pMaterials = GetIEditor() ? GetIEditor()->GetMaterialManager() : nullptr;
	if (!pMaterials)
		throw NotReadyError("material manager is not available");
	return *pMaterials;
}

std::string NormalizeMaterialName(std::string name)
{
	for (char& c : name)
	{
		if (c == '\\')
			c = '/';
	}
	const size_t length = name.size();
	if (length > 4 && stricmp(name.c_str() + length - 4, ".mtl") == 0)
		name.resize(length - 4);
	return name;
}

CMaterial* LoadExisting(const std::string& name)
{
	CMaterial* pMaterial = MaterialManager().LoadMaterial(NormalizeMaterialName(name).c_str(), false);
	return (pMaterial && !pMaterial->IsDummy()) ? pMaterial : nullptr;
}

CMaterial* Resolve(const HMaterial& handle)
{
	CMaterial* pMaterial = LoadExisting(handle.name);
	if (!pMaterial)
		throw InvalidHandleError("material '" + handle.name + "' cannot be loaded");
	if (handle.subIndex < 0)
		return pMaterial;
	if (handle.subIndex >= pMaterial->GetSubMaterialCount() || !pMaterial->GetSubMaterial(handle.subIndex))
		throw InvalidHandleError(Format("material '%s' has no sub-material %d", handle.name.c_str(), handle.subIndex));
	return pMaterial->GetSubMaterial(handle.subIndex);
}

CMaterial* MaterialFromPy(const py::handle& value)
{
	if (py::isinstance<HMaterial>(value))
		return Resolve(value.cast<HMaterial&>());
	if (py::isinstance<py::str>(value))
	{
		CMaterial* pMaterial = LoadExisting(value.cast<std::string>());
		if (!pMaterial)
			throw InvalidHandleError("material '" + value.cast<std::string>() + "' cannot be loaded");
		return pMaterial;
	}
	throw py::type_error("expected CrythonNative.material.Material or a material path");
}

//! Wraps an edit: undo record, engine update, editor notifications.
template<typename Fn>
void EditMaterial(CMaterial* pMaterial, const char* szDescription, Fn&& edit)
{
	CUndo undo(szDescription);
	pMaterial->RecordUndo(szDescription, true);
	edit();
	pMaterial->Update();
	pMaterial->NotifyPropertiesUpdated();
	pMaterial->NotifyChanged();
}

const std::pair<const char*, EEfResTextures> g_textureSlots[] =
{
	{ "diffuse",          EFTT_DIFFUSE },
	{ "normals",          EFTT_NORMALS },
	{ "specular",         EFTT_SPECULAR },
	{ "env",              EFTT_ENV },
	{ "detail",           EFTT_DETAIL_OVERLAY },
	{ "smoothness",       EFTT_SMOOTHNESS },
	{ "height",           EFTT_HEIGHT },
	{ "decal",            EFTT_DECAL_OVERLAY },
	{ "subsurface",       EFTT_SUBSURFACE },
	{ "custom",           EFTT_CUSTOM },
	{ "custom_secondary", EFTT_CUSTOM_SECONDARY },
	{ "opacity",          EFTT_OPACITY },
	{ "translucency",     EFTT_TRANSLUCENCY },
	{ "emittance",        EFTT_EMITTANCE },
};

EEfResTextures TextureSlot(const std::string& name)
{
	for (const auto& slot : g_textureSlots)
	{
		if (stricmp(name.c_str(), slot.first) == 0)
			return slot.second;
	}
	if (stricmp(name.c_str(), "bumpmap") == 0 || stricmp(name.c_str(), "normal") == 0)
		return EFTT_NORMALS;
	if (stricmp(name.c_str(), "heightmap") == 0)
		return EFTT_HEIGHT;
	throw py::key_error("unknown texture slot '" + name + "'; valid: diffuse, normals, specular, env, detail, smoothness, "
	                    "height, decal, subsurface, custom, custom_secondary, opacity, translucency, emittance");
}

py::object MaterialOrNone(CMaterial* pMaterial)
{
	if (!pMaterial || pMaterial->IsDummy())
		return py::none();
	HMaterial handle;
	handle.name = pMaterial->GetName().c_str();
	return py::cast(handle);
}
} // namespace

void RegisterMaterial(py::module_& m)
{
	py::class_<HMaterial>(m, "Material", "Editor material (resolved by name on every call).")
		.def(py::init([](const std::string& name) { HMaterial h; h.name = NormalizeMaterialName(name); return h; }), py::arg("name"))
		.def_property_readonly("name", [](const HMaterial& h) { return Resolve(h)->GetName(); },
		                       "Material name; for a sub-material its own name.")
		.def_property_readonly("path", [](const HMaterial& h) { return h.name; }, "Material path (game path without .mtl).")
		.def_property_readonly("sub_index", [](const HMaterial& h) { return h.subIndex; }, "-1 for a top-level material.")
		.def_property_readonly("full_name", [](const HMaterial& h) { return Resolve(h)->GetFullName(); })
		.def_property_readonly("filename", [](const HMaterial& h) { return Resolve(h)->GetFilename(false); }, "Absolute .mtl path.")
		.def_property_readonly("is_valid", [](const HMaterial& h)
		{
			try { Resolve(h); return true; }
			catch (const InvalidHandleError&) { return false; }
		})
		.def_property_readonly("is_multi", [](const HMaterial& h) { return Resolve(h)->IsMultiSubMaterial(); })
		.def_property_readonly("flags", [](const HMaterial& h) { return Resolve(h)->GetFlags(); })
		.def_property("shader", [](const HMaterial& h) { return Resolve(h)->GetShaderName(); },
		              [](const HMaterial& h, const std::string& shader)
		{
			CMaterial* pMaterial = Resolve(h);
			EditMaterial(pMaterial, "CrythonNative: material shader", [&]() { pMaterial->SetShaderName(shader.c_str()); });
			if (stricmp(pMaterial->GetShaderName().c_str(), shader.c_str()) != 0)
				throw py::value_error("shader '" + shader + "' was not accepted (see material.get_shader_list())");
		})
		.def_property("surface_type", [](const HMaterial& h) { return Resolve(h)->GetSurfaceTypeName(); },
		              [](const HMaterial& h, const std::string& surfaceType)
		{
			CMaterial* pMaterial = Resolve(h);
			EditMaterial(pMaterial, "CrythonNative: surface type", [&]() { pMaterial->SetSurfaceTypeName(surfaceType.c_str()); });
		})
		.def_property("diffuse_color", [](const HMaterial& h) { return Resolve(h)->GetShaderResources().m_LMaterial.m_Diffuse; },
		              [](const HMaterial& h, const ColorF& color)
		{
			CMaterial* pMaterial = Resolve(h);
			EditMaterial(pMaterial, "CrythonNative: diffuse color", [&]() { pMaterial->GetShaderResources().m_LMaterial.m_Diffuse = color; });
		})
		.def_property("specular_color", [](const HMaterial& h) { return Resolve(h)->GetShaderResources().m_LMaterial.m_Specular; },
		              [](const HMaterial& h, const ColorF& color)
		{
			CMaterial* pMaterial = Resolve(h);
			EditMaterial(pMaterial, "CrythonNative: specular color", [&]() { pMaterial->GetShaderResources().m_LMaterial.m_Specular = color; });
		})
		.def_property("emissive_color", [](const HMaterial& h) { return Resolve(h)->GetShaderResources().m_LMaterial.m_Emittance; },
		              [](const HMaterial& h, const ColorF& color)
		{
			CMaterial* pMaterial = Resolve(h);
			EditMaterial(pMaterial, "CrythonNative: emissive color", [&]() { pMaterial->GetShaderResources().m_LMaterial.m_Emittance = color; });
		})
		.def_property("opacity", [](const HMaterial& h) { return Resolve(h)->GetShaderResources().m_LMaterial.m_Opacity; },
		              [](const HMaterial& h, float value)
		{
			CMaterial* pMaterial = Resolve(h);
			EditMaterial(pMaterial, "CrythonNative: opacity", [&]() { pMaterial->GetShaderResources().m_LMaterial.m_Opacity = value; });
		})
		.def_property("smoothness", [](const HMaterial& h) { return Resolve(h)->GetShaderResources().m_LMaterial.m_Smoothness; },
		              [](const HMaterial& h, float value)
		{
			CMaterial* pMaterial = Resolve(h);
			EditMaterial(pMaterial, "CrythonNative: smoothness", [&]() { pMaterial->GetShaderResources().m_LMaterial.m_Smoothness = value; });
		})
		.def_property("alpha_test", [](const HMaterial& h) { return Resolve(h)->GetShaderResources().m_AlphaRef; },
		              [](const HMaterial& h, float value)
		{
			CMaterial* pMaterial = Resolve(h);
			EditMaterial(pMaterial, "CrythonNative: alpha test", [&]() { pMaterial->GetShaderResources().m_AlphaRef = value; });
		})

		// Textures
		.def("get_texture", [](const HMaterial& h, const std::string& slot)
		{
			return Resolve(h)->GetShaderResources().m_Textures[TextureSlot(slot)].m_Name;
		}, py::arg("slot"), "Texture path in a slot ('diffuse', 'normals', 'specular', 'height', ...).")
		.def("set_texture", [](const HMaterial& h, const std::string& slot, const std::string& path)
		{
			CMaterial* pMaterial = Resolve(h);
			const EEfResTextures index = TextureSlot(slot);
			EditMaterial(pMaterial, "CrythonNative: set texture", [&]() { pMaterial->GetShaderResources().m_Textures[index].m_Name = path.c_str(); });
		}, py::arg("slot"), py::arg("path"), "Set (or clear with '') a texture slot.")
		.def("get_textures", [](const HMaterial& h)
		{
			SInputShaderResources& resources = Resolve(h)->GetShaderResources();
			py::dict result;
			for (const auto& slot : g_textureSlots)
			{
				const string& texture = resources.m_Textures[slot.second].m_Name;
				if (!texture.empty())
					result[slot.first] = texture;
			}
			return result;
		}, "Non-empty texture slots as {slot: path}.")
		.def("set_textures", [](const HMaterial& h, py::dict textures)
		{
			CMaterial* pMaterial = Resolve(h);
			std::vector<std::pair<EEfResTextures, std::string>> changes;
			for (auto item : textures)
				changes.emplace_back(TextureSlot(py::str(item.first)), py::str(item.second).cast<std::string>());
			EditMaterial(pMaterial, "CrythonNative: set textures", [&]()
			{
				for (const auto& change : changes)
					pMaterial->GetShaderResources().m_Textures[change.first].m_Name = change.second.c_str();
			});
		}, py::arg("textures"), "Set several texture slots in one undo step: {'diffuse': path, ...}.")
		.def("get_texture_files", [](const HMaterial& h)
		{
			std::vector<string> files;
			Resolve(h)->GetTextureFilenames(files);
			std::vector<std::string> result;
			for (const string& file : files)
				result.emplace_back(file.c_str());
			return result;
		}, "Every texture file referenced (including sub-materials).")

		// Shader public parameters
		.def("get_shader_params", [](const HMaterial& h)
		{
			CMaterial* pMaterial = Resolve(h);
			CVarBlockPtr pVars = pMaterial->GetPublicVars(pMaterial->GetShaderResources());
			return VariableContainerToPy(pVars.get());
		}, "Shader public parameters (as in the Material Editor 'Shader Params' group).")
		.def("set_shader_params", [](const HMaterial& h, py::dict values)
		{
			CMaterial* pMaterial = Resolve(h);
			CVarBlockPtr pVars = pMaterial->GetPublicVars(pMaterial->GetShaderResources());
			if (!pVars)
				throw py::key_error("this shader has no public parameters");
			for (auto item : values)
			{
				const std::string name = py::str(item.first);
				IVariable* pVar = FindVariable(pVars.get(), name);
				if (!pVar)
					throw py::key_error("no shader parameter '" + name + "'");
				SetVariableFromPy(pVar, item.second);
			}
			EditMaterial(pMaterial, "CrythonNative: shader params", [&]() { pMaterial->SetPublicVars(pVars.get(), pMaterial); });
		}, py::arg("values"))

		// Sub-materials
		.def_property("sub_material_count", [](const HMaterial& h) { return Resolve(h)->GetSubMaterialCount(); },
		              [](const HMaterial& h, int count)
		{
			CMaterial* pMaterial = Resolve(h);
			EditMaterial(pMaterial, "CrythonNative: sub-material count", [&]() { pMaterial->SetSubMaterialCount(count); });
		})
		.def("get_sub_material", [](const HMaterial& h, int index) -> py::object
		{
			if (h.subIndex >= 0)
				throw py::value_error("sub-materials cannot have sub-materials");
			CMaterial* pMaterial = Resolve(h);
			if (index < 0 || index >= pMaterial->GetSubMaterialCount() || !pMaterial->GetSubMaterial(index))
				return py::none();
			HMaterial sub;
			sub.name = h.name;
			sub.subIndex = index;
			return py::cast(sub);
		}, py::arg("index"))
		.def("get_sub_materials", [](const HMaterial& h)
		{
			py::list result;
			if (h.subIndex >= 0)
				return result;
			CMaterial* pMaterial = Resolve(h);
			for (int i = 0; i < pMaterial->GetSubMaterialCount(); ++i)
			{
				if (pMaterial->GetSubMaterial(i))
				{
					HMaterial sub;
					sub.name = h.name;
					sub.subIndex = i;
					result.append(sub);
				}
			}
			return result;
		})
		.def("set_sub_material", [](const HMaterial& h, int slot, py::object material)
		{
			CMaterial* pMaterial = Resolve(h);
			CMaterial* pSub = MaterialFromPy(material);
			if (pSub->IsMultiSubMaterial())
				throw py::value_error("a multi-material cannot be used as a sub-material");
			EditMaterial(pMaterial, "CrythonNative: set sub-material", [&]()
			{
				if (slot >= pMaterial->GetSubMaterialCount())
					pMaterial->SetSubMaterialCount(slot + 1);
				pMaterial->SetSubMaterial(slot, pSub);
			});
		}, py::arg("slot"), py::arg("material"))
		.def("convert_to_multi", [](const HMaterial& h)
		{
			CMaterial* pMaterial = Resolve(h);
			EditMaterial(pMaterial, "CrythonNative: convert to multi-material", [&]() { pMaterial->ConvertToMultiMaterial(); });
		})

		// File / editor
		.def("save", [](const HMaterial& h)
		{
			HMaterial top = h;
			top.subIndex = -1; // sub-materials are saved with their parent
			CMaterial* pMaterial = Resolve(top);
			if (!pMaterial->Save())
				throw Error("saving material '" + h.name + "' failed (read-only or not writable?)");
		}, "Write the .mtl file (sub-materials save their parent).")
		.def("reload", [](const HMaterial& h) { Resolve(h)->Reload(); })
		.def("open_in_editor", [](const HMaterial& h) { MaterialManager().GotoMaterial(Resolve(h)); })
		.def("assign_to", [](const HMaterial& h, py::object objects)
		{
			HMaterial top = h;
			top.subIndex = -1;
			CMaterial* pMaterial = Resolve(top);
			std::vector<CBaseObject*> list = ObjectsFromPy(objects);
			CUndo undo("CrythonNative: assign material");
			for (CBaseObject* pObject : list)
				pObject->SetMaterial(pMaterial);
		}, py::arg("objects"), "Assign to editor objects (one undo step).")
		.def("__eq__", [](const HMaterial& a, const HMaterial& b) { return stricmp(a.name.c_str(), b.name.c_str()) == 0 && a.subIndex == b.subIndex; })
		.def("__hash__", [](const HMaterial& h) { return std::hash<std::string>()(h.name) ^ std::hash<int>()(h.subIndex); })
		.def("__repr__", [](const HMaterial& h)
		{
			return h.subIndex < 0 ? "<Material '" + h.name + "'>" : Format("<Material '%s' sub %d>", h.name.c_str(), h.subIndex);
		});

	m.def("load", [](const std::string& name)
	{
		HMaterial handle;
		handle.name = NormalizeMaterialName(name);
		Resolve(handle);
		return handle;
	}, py::arg("name"), "Load an existing material by path ('materials/rock' or '.../rock.mtl'); raises if missing.");

	m.def("find", [](const std::string& name) { return MaterialOrNone(LoadExisting(name)); }, py::arg("name"),
	      "Like load() but returns None when the material does not exist.");

	m.def("create", [](const std::string& name, const std::string& shader, bool save)
	{
		const std::string normalized = NormalizeMaterialName(name);
		if (LoadExisting(normalized))
			throw Error("material '" + normalized + "' already exists");
		XmlNodeRef node;
		CMaterial* pMaterial = MaterialManager().CreateMaterial(normalized.c_str(), node);
		if (!pMaterial)
			throw Error("CreateMaterial('" + normalized + "') failed");
		if (!shader.empty())
			pMaterial->SetShaderName(shader.c_str());
		pMaterial->Update();
		if (save && !pMaterial->Save())
			throw Error("material created but saving '" + normalized + "' failed");
		HMaterial handle;
		handle.name = normalized;
		return handle;
	}, py::arg("name"), py::arg("shader") = "Illum", py::arg("save") = true,
	"Create a new material (game path without .mtl), optionally saving the .mtl right away.");

	m.def("get_shader_list", []()
	{
		std::vector<std::string> result;
		for (const string& shader : MaterialManager().GetShaderList())
			result.emplace_back(shader.c_str());
		return result;
	});

	m.def("get_texture_slots", []()
	{
		std::vector<std::string> names;
		for (const auto& slot : g_textureSlots)
			names.emplace_back(slot.first);
		return names;
	});

	m.def("get_current", []() { return MaterialOrNone(MaterialManager().GetCurrentMaterial()); },
	      "Material currently selected in the Material Editor, or None.");
}

} // namespace CrythonNative
