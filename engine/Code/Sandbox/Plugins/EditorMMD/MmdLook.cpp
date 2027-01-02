#include "StdAfx.h"
#include "MmdLook.h"

#include "MmdImport.h"
#include "MmdParamDoc.h"

#include <ICryMMDPlugin.h>

#include <IUndoManager.h>
#include <Material/Material.h>
#include <Material/MaterialManager.h>
#include <QtUtil.h>

#include <Cry3DEngine/I3DEngine.h>
#include <CryAnimation/ICryAnimation.h>
#include <CryAnimation/IAttachment.h>
#include <CryEntitySystem/IEntitySystem.h>
#include <Cry3DEngine/IMaterial.h>
#include <CryRenderer/IShader.h>
#include <CrySystem/ICryPluginManager.h>
#include <CrySystem/IConsole.h>
#include <CrySystem/XML/IXml.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>

#include <algorithm>

namespace MmdLook
{

namespace
{

using mmd::look::Value;

// ------------------------------------------------------------------------------------------------ the table
// The one place that says how a shader parameter is shown: its section, widget, order and the renderer cvar that overrides it
// for every material. Label, help, range and default come from the shader itself (the .cfx annotations), so a parameter added to
// MmdShade / MmdFlat appears on its own (in Other) and a changed range needs no change here.
struct STableRow
{
	const char* name;
	int         section;
	EWidget     widget;
	const char* choices;      //!< Choice: "A|B|C"
	const char* label;        //!< nullptr: the shader's UIName
	const char* cvar;         //!< nullptr: none
	float       cvarNeutral;
	float       cvarFrom;
	bool        pmxBase;
};

const STableRow kTable[] = {
	// Shading
	{ "ShadeMode",         eSection_Shading, EWidget::Choice, "Toon|Natural", nullptr, "mmd_ShadeMode", -1.0f, 0.0f, false },
	{ "ShadeStrength",     eSection_Shading, EWidget::Slider, nullptr, nullptr, "mmd_ShadeStrength", -1.0f, 0.0f, false },
	{ "StatDepth",         eSection_Shading, EWidget::Slider, nullptr, nullptr, "mmd_StatDepth", -10.0f, -9.0f, false },
	{ "StatSaturation",    eSection_Shading, EWidget::Slider, nullptr, nullptr, "mmd_StatSaturation", -10.0f, -9.0f, false },
	{ "StatHue",           eSection_Shading, EWidget::Slider, nullptr, nullptr, "mmd_StatHue", -10.0f, -9.0f, false },
	{ "DarkFade",          eSection_Shading, EWidget::Slider, nullptr, nullptr, nullptr, 0, 0, false },
	{ "ShadeDepth",        eSection_Shading, EWidget::Slider, nullptr, nullptr, nullptr, 0, 0, false },
	{ "NaturalWrap",       eSection_Shading, EWidget::Slider, nullptr, nullptr, nullptr, 0, 0, false },
	{ "NaturalSoftness",   eSection_Shading, EWidget::Slider, nullptr, nullptr, nullptr, 0, 0, false },
	{ "ToonShade",         eSection_Shading, EWidget::Toggle, nullptr, nullptr, "mmd_ToonShade", -1.0f, 0.0f, false },
	{ "ToonThreshold",     eSection_Shading, EWidget::Slider, nullptr, nullptr, nullptr, 0, 0, false },
	{ "ToonSoftness",      eSection_Shading, EWidget::Slider, nullptr, nullptr, nullptr, 0, 0, false },
	{ "ShadeTint",         eSection_Shading, EWidget::Color,  nullptr, nullptr, nullptr, 0, 0, false },
	{ "ShadeTintAmount",   eSection_Shading, EWidget::Slider, nullptr, nullptr, nullptr, 0, 0, false },
	{ "LightFollowCamera", eSection_Shading, EWidget::Toggle, nullptr, nullptr, nullptr, 0, 0, false },
	// Shadows
	{ "ShadowStrength",    eSection_Shadows, EWidget::Slider, nullptr, nullptr, nullptr, 0, 0, false },
	{ "SelfShadow",        eSection_Shadows, EWidget::Choice, "Off|On|Own threshold", nullptr, "mmd_ShadeSelfShadow", -1.0f, 0.0f, false },
	{ "SelfShadowSmooth",  eSection_Shadows, EWidget::Slider, nullptr, nullptr, "mmd_SelfShadowSmooth", -1.0f, 0.0f, false },
	{ "SelfShadowOffset",  eSection_Shadows, EWidget::Slider, nullptr, "Self Shadow Offset", nullptr, 0, 0, false },
	{ "ShadowSharpness",   eSection_Shadows, EWidget::Slider, nullptr, nullptr, nullptr, 0, 0, false },
	{ "CastShadowDepth",   eSection_Shadows, EWidget::Slider, nullptr, nullptr, nullptr, 0, 0, false },
	{ "ShadowTint",        eSection_Shadows, EWidget::Color,  nullptr, nullptr, nullptr, 0, 0, false },   // MmdFlat
	{ "SelfShadowSkip",    eSection_Shadows, EWidget::Slider, nullptr, nullptr, nullptr, 0, 0, false },   // MmdFlat
	// Face
	{ "FaceShape",         eSection_Face,    EWidget::Slider, nullptr, nullptr, "mmd_FaceShape", -1.0f, 0.0f, false },
	{ "FaceLightFlatten",  eSection_Face,    EWidget::Slider, nullptr, nullptr, nullptr, 0, 0, false },
	{ "FaceChinBias",      eSection_Face,    EWidget::Slider, nullptr, nullptr, nullptr, 0, 0, false },
	{ "EyeShade",          eSection_Face,    EWidget::Slider, nullptr, nullptr, "mmd_EyeShade", -1.0f, 0.0f, false },
	// Outline (the component's mode and width scale are shown above these by the pane)
	{ "OutlineEdge",       eSection_Outline, EWidget::Toggle, nullptr, "Draw Outline", nullptr, 0, 0, true },
	{ "OutlineColor",      eSection_Outline, EWidget::Color,  nullptr, nullptr, nullptr, 0, 0, true },
	{ "OutlineWidth",      eSection_Outline, EWidget::Slider, nullptr, nullptr, nullptr, 0, 0, true },
	{ "OutlineOpacity",    eSection_Outline, EWidget::Slider, nullptr, nullptr, nullptr, 0, 0, true },
	{ "DepthThreshold",    eSection_Outline, EWidget::Slider, nullptr, "Depth Threshold", nullptr, 0, 0, false },
	{ "NormalThreshold",   eSection_Outline, EWidget::Slider, nullptr, "Crease Threshold", nullptr, 0, 0, false },
};

const STableRow* TableRow(const char* name, int* pOrder)
{
	for (int i = 0; i < int(CRY_ARRAY_COUNT(kTable)); ++i)
		if (!stricmp(kTable[i].name, name))
		{
			if (pOrder)
				*pOrder = i;
			return &kTable[i];
		}
	return nullptr;
}

//! The annotations of a public parameter (SShaderParam::m_Script): "UIName = "..."; UIMin = 0; ..." as MaterialHelpers reads them.
std::map<QString, QString> ParseScript(const string& script)
{
	std::map<QString, QString> out;
	for (const QString& item : QString::fromUtf8(script.c_str()).split(';', QString::SkipEmptyParts))
	{
		const int eq = item.indexOf('=');
		if (eq < 0)
			continue;
		QString key = item.left(eq).trimmed();
		const int sp = key.lastIndexOf(' ');
		if (sp >= 0)
			key = key.mid(sp + 1);   // "string UIName" / "float UIMin"
		QString v = item.mid(eq + 1).trimmed();
		if (v.startsWith('"') && v.endsWith('"') && v.size() >= 2)
			v = v.mid(1, v.size() - 2);
		out[key.toLower()] = v;
	}
	return out;
}

CryMMD::ICryMMDPlugin* Plugin()
{
	return gEnv && gEnv->pSystem && gEnv->pSystem->GetIPluginManager() ? gEnv->pSystem->GetIPluginManager()->QueryPlugin<CryMMD::ICryMMDPlugin>() : nullptr;
}

std::map<std::string, std::unique_ptr<CSession>>& Store()
{
	static std::map<std::string, std::unique_ptr<CSession>> s;
	return s;
}

std::string Key(const std::string& cdf)
{
	std::string k = cdf;
	for (char& c : k)
		c = c == '\\' ? '/' : char(tolower((unsigned char)c));
	return k;
}

Value ParamValue(const SShaderParam& p, int components)
{
	if (components > 1)
		return Value(p.m_Value.m_Color[0], p.m_Value.m_Color[1], p.m_Value.m_Color[2], components > 3 ? p.m_Value.m_Color[3] : 1.0f);
	if (p.m_Type == eType_INT)
		return Value(float(p.m_Value.m_Int));
	if (p.m_Type == eType_BYTE)
		return Value(float(p.m_Value.m_Byte));
	if (p.m_Type == eType_SHORT)
		return Value(float(p.m_Value.m_Short));
	return Value(p.m_Value.m_Float);
}

} // namespace

const char* SectionLabel(int section)
{
	static const char* const labels[eSection_Count] = { "Shading", "Shadows", "Face", "Outline", "Other" };
	return section >= 0 && section < eSection_Count ? labels[section] : "Other";
}

// ------------------------------------------------------------------------------------------------ store

CSession* CSession::Get(const std::string& cdf, bool create, QString* pError)
{
	if (cdf.empty())
		return nullptr;
	auto& store = Store();
	auto  it = store.find(Key(cdf));
	if (it != store.end())
		return it->second.get();
	if (!create)
		return nullptr;
	std::unique_ptr<CSession> s(new CSession());
	s->m_cdf = cdf;
	QString error;
	if (!s->Load(error))
	{
		if (pError)
			*pError = error;
		return nullptr;
	}
	CSession* p = s.get();
	store[Key(cdf)] = std::move(s);
	return p;
}

std::vector<CSession*> CSession::All()
{
	std::vector<CSession*> v;
	for (auto& kv : Store())
		v.push_back(kv.second.get());
	return v;
}

void CSession::DropAll()
{
	for (auto& kv : Store())
		if (kv.second->Dirty())
		{
			CryLogAlways("[EditorMMD] MMD Material: %s - unsaved look dropped, the saved look is put back", kv.first.c_str());
			kv.second->m_look = kv.second->m_saved;
			kv.second->ApplyLive(false);
		}
	Store().clear();
}

int CSession::SaveAll()
{
	int n = 0;
	for (auto& kv : Store())
		if (kv.second->Dirty())
		{
			QString error;
			if (kv.second->Save(error))
				++n;
			else
				CryLogAlways("[EditorMMD] MMD Material: saving the look of %s FAILED: %s", kv.first.c_str(), QtUtil::ToString(error).c_str());
		}
	return n;
}

// ------------------------------------------------------------------------------------------------ load

bool CSession::Load(QString& error)
{
	const QString cdfAbs = MmdImport::GameToAbsolute(string(m_cdf.c_str()));
	m_folderAbs = QFileInfo(cdfAbs).absolutePath();
	m_name = QFileInfo(cdfAbs).completeBaseName();
	m_mtlGame = PathUtil::ReplaceExtension(string(m_cdf.c_str()), "mtl").c_str();
	m_mtlAbs = m_folderAbs + "/" + m_name + ".mtl";
	m_lookAbs = m_folderAbs + "/" + m_name + ".mmdlook.json";

	// the converter's sidecar: PMX names, skins, textures, edge values
	QFile side(m_folderAbs + "/" + m_name + ".mmd.json");
	if (!side.open(QIODevice::ReadOnly))
	{
		error = QString("%1.mmd.json not found next to the model: not a model converted by mmdconv").arg(m_name);
		return false;
	}
	const QJsonObject root = QJsonDocument::fromJson(side.readAll()).object();
	const QJsonArray  textures = root.value("textures").toArray();
	const QString     pmxDir = QFileInfo(root.value("source").toString()).absolutePath();
	static int        s_loads = 0;
	m_loadId = ++s_loads;
	const QJsonArray  mats = root.value("materials").toArray();

	IMaterial* pMtl = RenderedMaterial(m_cdf);
	if (!pMtl)
		pMtl = gEnv->p3DEngine ? gEnv->p3DEngine->GetMaterialManager()->LoadMaterial(m_mtlGame.c_str(), false) : nullptr;
	if (!pMtl)
	{
		error = QString("the material %1 is not loaded").arg(QString::fromUtf8(m_mtlGame.c_str()));
		return false;
	}

	m_subs.clear();
	m_params.clear();
	std::map<std::string, SParamDef> defs;
	for (int i = 0; i < mats.size(); ++i)
	{
		const QJsonObject m = mats[i].toObject();
		SSubMaterial s;
		s.index = m.value("index").toInt(i);
		s.name = m.value("name").toString().toStdString();
		const QString orig = m.value("originalName").toString(), en = m.value("originalNameEn").toString();
		s.pmxName = orig + (en.isEmpty() || en == orig ? QString() : " / " + en);
		QString tex;
		const int ti = m.value("texture").toInt(-1);
		if (ti >= 0 && ti < textures.size())
			tex = textures[ti].toObject().value("stored").toString();
		if (!tex.isEmpty() && !root.value("source").toString().isEmpty())
			s.textureAbs = QDir::cleanPath(pmxDir + "/" + QString(tex).replace('\\', '/'));
		const bool faceSkin = m.value("skin").toString().contains("_face");
		s.autoGroup = mmd::look::Classify(s.name + " " + orig.toStdString() + " " + en.toStdString(), tex.toStdString(), faceSkin);
		const QJsonArray d = m.value("diffuse").toArray();
		if (d.size() >= 3)
			s.chip = QColor::fromRgbF(qBound(0.0, d[0].toDouble(), 1.0), qBound(0.0, d[1].toDouble(), 1.0), qBound(0.0, d[2].toDouble(), 1.0));

		IMaterial* pSub = s.index >= 0 && s.index < pMtl->GetSubMtlCount() ? pMtl->GetSubMtl(s.index) : nullptr;
		IShader*   pShader = pSub ? pSub->GetShaderItem().m_pShader : nullptr;
		s.shader = pShader && pShader->GetName() ? pShader->GetName() : "";
		s.tunable = !stricmp(s.shader.c_str(), "MmdShade") || !stricmp(s.shader.c_str(), "MmdFlat");
		if (s.tunable)
		{
			DynArrayRef<SShaderParam>& pub = pShader->GetPublicParams();
			for (int k = 0; k < pub.size(); ++k)
			{
				const SShaderParam& p = pub[k];
				if (p.m_Type != eType_FLOAT && p.m_Type != eType_FCOLOR && p.m_Type != eType_VECTOR && p.m_Type != eType_INT && p.m_Type != eType_HALF)
					continue;
				const int components = (p.m_Type == eType_FCOLOR || p.m_Type == eType_VECTOR) ? 4 : 1;
				s.baseline[p.m_Name] = ParamValue(p, components);
				if (defs.count(p.m_Name))
					continue;
				SParamDef def;
				def.name = p.m_Name;
				def.components = components;
				def.def = ParamValue(p, components);
				const std::map<QString, QString> a = ParseScript(p.m_Script);
				auto get = [&a](const char* k) { auto it = a.find(k); return it != a.end() ? it->second : QString(); };
				def.label = get("uiname").isEmpty() ? QString::fromUtf8(p.m_Name) : get("uiname");
				def.help = get("uihelp");
				def.help.replace("\\n", "\n");
				if (!get("uimin").isEmpty())
					def.minV = get("uimin").toFloat();
				if (!get("uimax").isEmpty())
					def.maxV = get("uimax").toFloat();
				def.step = get("uistep").isEmpty() ? (def.maxV - def.minV) / 100.0f : get("uistep").toFloat();
				const bool color = components > 1 || get("uiwidget").compare("color", Qt::CaseInsensitive) == 0;
				def.widget = color ? EWidget::Color : (def.step >= 1.0f && def.maxV - def.minV <= 1.0f ? EWidget::Toggle : EWidget::Slider);
				def.components = color ? 4 : 1;
				int order = 0;
				if (const STableRow* r = TableRow(p.m_Name, &order))
				{
					def.section = r->section;
					def.widget = r->widget;
					if (r->choices)
						def.choices = QString(r->choices).split('|');
					if (r->label)
						def.label = r->label;
					def.cvar = r->cvar;
					def.cvarNeutral = r->cvarNeutral;
					def.cvarFrom = r->cvarFrom;
					def.pmxBase = r->pmxBase;
					def.order = order;
				}
				else
					def.order = 1000 + int(defs.size());
				defs[def.name] = def;
			}
			// the outline values the converter wrote from the PMX edge are this sub-material's baseline
			const QJsonArray e = m.value("edgeColor").toArray();
			const float      edge[4] = { float(e.size() > 0 ? e[0].toDouble() : 0), float(e.size() > 1 ? e[1].toDouble() : 0),
				                           float(e.size() > 2 ? e[2].toDouble() : 0), float(e.size() > 3 ? e[3].toDouble() : 1) };
			mmd::look::ValueMap outline;
			mmd::look::OutlineBaseline(unsigned(m.value("flags").toInt()), edge, float(m.value("edgeSize").toDouble(1.0)), outline);
			for (const auto& kv : outline)
				if (s.baseline.count(kv.first))
					s.baseline[kv.first] = kv.second;
		}
		m_subs.push_back(s);
	}
	for (auto& kv : defs)
		m_params.push_back(kv.second);
	std::sort(m_params.begin(), m_params.end(), [](const SParamDef& a, const SParamDef& b) { return a.order < b.order; });

	// the look: the sidecar; none yet: the values a hand edit (Material Editor) left in the .mtl become sub-material overrides, so
	// opening the tool never changes what the model shows
	if (QFileInfo::exists(m_lookAbs))
	{
		if (!ReadSidecar(m_saved, error))
			return false;
	}
	else
	{
		m_saved = mmd::look::Look();
		if (XmlNodeRef x = GetISystem()->LoadXmlFromFile(QtUtil::ToString(m_mtlAbs).c_str()))
			if (XmlNodeRef subs = x->findChild("SubMaterials"))
				for (int i = 0; i < subs->getChildCount() && i < int(m_subs.size()); ++i)
				{
					const SSubMaterial& s = m_subs[size_t(i)];
					XmlNodeRef pp = subs->getChild(i)->findChild("PublicParams");
					if (!s.tunable || !pp)
						continue;
					for (int a = 0; a < pp->getNumAttributes(); ++a)
					{
						const char* key = nullptr;
						const char* val = nullptr;
						pp->getAttributeByIndex(a, &key, &val);
						auto base = s.baseline.find(key);
						if (base == s.baseline.end())
							continue;
						const Value v = mmd::look::ParseMtlText(val, base->second.n);
						if (v != base->second)
							m_saved.materials[s.name][key] = v;
					}
				}
		if (!m_saved.materials.empty())
			CryLogAlways("[EditorMMD] MMD Material: %s - %d sub-material(s) carry hand-edited values in the .mtl: kept as sub-material overrides",
			             m_name.toUtf8().constData(), int(m_saved.materials.size()));
	}
	FillAssignments(m_saved);
	m_look = m_saved;
	m_applied.assign(m_subs.size(), mmd::look::ValueMap());
	ApplyLive(true);
	++m_serial;
	CryLogAlways("[EditorMMD] MMD Material: %s - %d sub-materials (%d tunable, %s), %d parameters%s", m_name.toUtf8().constData(), int(m_subs.size()),
	             TunableCount(), ShaderSummary().toUtf8().constData(), int(m_params.size()), QFileInfo::exists(m_lookAbs) ? ", look read from the sidecar" : "");
	return true;
}

bool CSession::Reload(QString& error)
{
	const bool            dirty = Dirty();
	const mmd::look::Look keep = m_look;
	if (!Load(error))
		return false;
	if (dirty)
		SetLook(keep);
	return true;
}

bool CSession::ReadSidecar(mmd::look::Look& out, QString& error) const
{
	QFile f(m_lookAbs);
	if (!f.open(QIODevice::ReadOnly))
	{
		error = "cannot read " + m_lookAbs;
		return false;
	}
	const QByteArray bytes = f.readAll();
	std::string      e;
	if (!mmd::look::Read(std::string(bytes.constData(), size_t(bytes.size())), out, e))
	{
		error = QFileInfo(m_lookAbs).fileName() + ": " + QString::fromStdString(e);
		return false;
	}
	return true;
}

void CSession::FillAssignments(mmd::look::Look& l) const
{
	for (const SSubMaterial& s : m_subs)
		if (!l.assign.count(s.name))
			l.assign[s.name] = s.autoGroup;
}

// ------------------------------------------------------------------------------------------------ queries

const SParamDef* CSession::Param(const std::string& name) const
{
	for (const SParamDef& p : m_params)
		if (!stricmp(p.name.c_str(), name.c_str()))
			return &p;
	return nullptr;
}

const SSubMaterial* CSession::Sub(const std::string& name) const
{
	for (const SSubMaterial& s : m_subs)
		if (s.name == name)
			return &s;
	return nullptr;
}

int CSession::TunableCount() const
{
	return int(std::count_if(m_subs.begin(), m_subs.end(), [](const SSubMaterial& s) { return s.tunable; }));
}

QString CSession::ShaderSummary() const
{
	QString one;
	for (const SSubMaterial& s : m_subs)
		if (s.tunable)
		{
			const QString sh = QString::fromUtf8(s.shader.c_str());
			if (one.isEmpty())
				one = sh;
			else if (one.compare(sh, Qt::CaseInsensitive) != 0)
				return "mixed";
		}
	return one;
}

Value CSession::Effective(const SSubMaterial& s, const std::string& param, mmd::look::Level* at) const
{
	Value v;
	if (mmd::look::Resolve(m_look, s.name, GroupOf(s), param, &v, at))
		return v;
	auto it = s.baseline.find(param);
	return it != s.baseline.end() ? it->second : Value();
}

// ------------------------------------------------------------------------------------------------ edits

void CSession::SetLook(const mmd::look::Look& look)
{
	m_look = look;
	mmd::look::Prune(m_look);
	FillAssignments(m_look);
	ApplyLive(false);
	++m_serial;
}

int CSession::ApplyLive(bool force)
{
	std::vector<CryMMD::SMmdMaterialParam> out;
	for (size_t i = 0; i < m_subs.size(); ++i)
	{
		const SSubMaterial& s = m_subs[i];
		if (!s.tunable)
			continue;
		mmd::look::ValueMap& applied = m_applied[i];
		for (const auto& kv : s.baseline)
		{
			const Value v = Effective(s, kv.first);
			auto        it = applied.find(kv.first);
			if (!force && it != applied.end() && it->second == v)
				continue;
			applied[kv.first] = v;
			CryMMD::SMmdMaterialParam p;
			p.sub = s.index;
			cry_strcpy(p.name, kv.first.c_str());
			p.components = v.n;
			for (int c = 0; c < 4; ++c)
				p.value[c] = v.v[c];
			out.push_back(p);
		}
	}
	if (out.empty())
		return 0;
	CryMMD::ICryMMDPlugin* pPlugin = Plugin();
	return pPlugin ? pPlugin->SetMaterialParams(m_mtlGame.c_str(), out.data(), int(out.size())) : 0;
}

// ------------------------------------------------------------------------------------------------ save

bool CSession::WriteMtl(QString& error) const
{
	XmlNodeRef x = GetISystem()->LoadXmlFromFile(QtUtil::ToString(m_mtlAbs).c_str());
	XmlNodeRef subs = x ? x->findChild("SubMaterials") : XmlNodeRef();
	if (!subs)
	{
		error = "cannot read the sub-materials of " + m_mtlAbs;
		return false;
	}
	for (const SSubMaterial& s : m_subs)
	{
		if (!s.tunable || s.index < 0 || s.index >= subs->getChildCount())
			continue;
		XmlNodeRef node = subs->getChild(s.index);
		if (stricmp(node->getAttr("Name"), s.name.c_str()) != 0)
		{
			error = QString("the .mtl's sub-material %1 is %2, not %3 (re-imported meanwhile?)").arg(s.index).arg(node->getAttr("Name")).arg(QString::fromUtf8(s.name.c_str()));
			return false;
		}
		XmlNodeRef pp = node->findChild("PublicParams");
		if (!pp)
			pp = node->newChild("PublicParams");
		for (const auto& kv : s.baseline)
		{
			const SParamDef* pDef = Param(kv.first);
			Value            v;
			if (mmd::look::Resolve(m_look, s.name, GroupOf(s), kv.first, &v))
				pp->setAttr(kv.first.c_str(), mmd::look::MtlText(v).c_str());
			else if (pDef && pDef->pmxBase)
				pp->setAttr(kv.first.c_str(), mmd::look::MtlText(kv.second).c_str());   // the converter's PMX value again
			else
				pp->delAttr(kv.first.c_str());                                          // the shader default
		}
	}
	if (!x->saveToFile(QtUtil::ToString(m_mtlAbs).c_str()))
	{
		error = "cannot write " + m_mtlAbs;
		return false;
	}
	return true;
}

bool CSession::Save(QString& error)
{
	mmd::look::Look l = m_look;
	FillAssignments(l);
	QSaveFile f(m_lookAbs);
	const std::string text = mmd::look::Write(l);
	if (!f.open(QIODevice::WriteOnly) || f.write(text.data(), qint64(text.size())) != qint64(text.size()) || !f.commit())
	{
		error = "cannot write " + m_lookAbs;
		return false;
	}
	if (!WriteMtl(error))
		return false;
	m_mtlWriteStamp = MmdParams::CParamDoc::FileStamp(QtUtil::ToString(m_mtlAbs).c_str());
	ReloadEditorMaterial(m_mtlGame);
	ApplyLive(true);   // a reload of the editor's material object re-created the resources: the look again (same values)
	m_saved = l;
	m_look = l;
	++m_serial;
	CryLogAlways("[EditorMMD] MMD Material: %s - look saved (%s, %s)", m_name.toUtf8().constData(), QFileInfo(m_lookAbs).fileName().toUtf8().constData(),
	             QFileInfo(m_mtlAbs).fileName().toUtf8().constData());
	return true;
}

bool CSession::Revert(QString& error)
{
	mmd::look::Look l;
	if (QFileInfo::exists(m_lookAbs) && !ReadSidecar(l, error))
		return false;
	if (!QFileInfo::exists(m_lookAbs))
		l = m_saved;
	FillAssignments(l);
	m_saved = l;
	SetLook(l);
	return true;
}

// ------------------------------------------------------------------------------------------------ cvars, presets, undo

IMaterial* RenderedMaterial(const std::string& cdf)
{
	CryMMD::ICryMMDPlugin* pPlugin = Plugin();
	if (pPlugin && gEnv->pEntitySystem)
	{
		std::vector<EntityId> ids(size_t(std::max(0, pPlugin->ListModelEntities(nullptr, 0))));
		if (!ids.empty())
			ids.resize(size_t(pPlugin->ListModelEntities(ids.data(), int(ids.size()))));
		for (EntityId id : ids)
		{
			IEntity* pEntity = gEnv->pEntitySystem->GetEntity(id);
			if (!pEntity || Key(pPlugin->GetModelFile(*pEntity)) != Key(cdf))
				continue;
			for (int slot = 0; slot < pEntity->GetSlotCount(); ++slot)
				if (ICharacterInstance* pChar = pEntity->GetCharacter(slot))
					if (IAttachmentManager* pMan = pChar->GetIAttachmentManager())
						for (int a = 0; a < pMan->GetAttachmentCount(); ++a)
						{
							IAttachment*       pAtt = pMan->GetInterfaceByIndex(a);
							IAttachmentObject* pObj = pAtt ? pAtt->GetIAttachmentObject() : nullptr;
							IAttachmentSkin*   pSkin = pObj ? pObj->GetIAttachmentSkin() : nullptr;
							if (pSkin && pSkin->GetISkin() && pSkin->GetISkin()->GetIMaterial(0))
								return pSkin->GetISkin()->GetIMaterial(0);
						}
		}
	}
	const string mtl = PathUtil::ReplaceExtension(string(cdf.c_str()), "mtl");
	IMaterial*   pMtl = gEnv->p3DEngine ? gEnv->p3DEngine->GetMaterialManager()->FindMaterial(mtl.c_str()) : nullptr;
	return pMtl ? pMtl : (gEnv->p3DEngine ? gEnv->p3DEngine->GetMaterialManager()->LoadMaterial(mtl.c_str(), false) : nullptr);
}

void ReloadEditorMaterial(const std::string& mtlGame)
{
	CMaterialManager* pManager = GetIEditor()->GetMaterialManager();
	if (!pManager)
		return;
	// only an editor object that exists already (creating one here would register a second engine material of that name)
	if (CMaterial* pMtl = static_cast<CMaterial*>(pManager->FindItemByName(PathUtil::RemoveExtension(string(mtlGame.c_str())))))
	{
		pMtl->Reload();
		pMtl->SetModified(false);
	}
}

void ReloadDrawnMaterial(const std::string& cdf)
{
	const string mtl = PathUtil::ReplaceExtension(string(cdf.c_str()), "mtl");
	XmlNodeRef   x = GetISystem()->LoadXmlFromFile(mtl.c_str());
	if (!x || !gEnv->p3DEngine)
		return;
	IMaterialManager* pMM = gEnv->p3DEngine->GetMaterialManager();
	IMaterial*        pNamed = pMM->LoadMaterialFromXml(mtl.c_str(), x);
	IMaterial*        pDrawn = RenderedMaterial(cdf);
	if (pNamed && pDrawn && pDrawn != pNamed && pDrawn->GetSubMtlCount() == pNamed->GetSubMtlCount())
		for (int i = 0; i < pNamed->GetSubMtlCount(); ++i)
			pDrawn->SetSubMtl(i, pNamed->GetSubMtl(i));
	CryLogAlways("[EditorMMD] %s read into the drawn material%s", mtl.c_str(), pDrawn && pDrawn != pNamed ? " (and its sub-materials given to the skins' material)" : "");
}

std::vector<SCvarOverride> ActiveCvarOverrides(const CSession& session)
{
	std::vector<SCvarOverride> out;
	for (const SParamDef& p : session.Params())
	{
		if (!p.cvar)
			continue;
		const ICVar* pVar = gEnv->pConsole->GetCVar(p.cvar);
		if (!pVar)
			continue;
		const float v = pVar->GetFVal();
		if (v >= p.cvarFrom)
		{
			SCvarOverride o;
			o.cvar = p.cvar;
			o.param = p.label;
			o.value = v;
			o.neutral = p.cvarNeutral;
			out.push_back(o);
		}
	}
	return out;
}

QString PresetFolder()
{
	const QString tool = MmdImport::ToolScratch("x");   // <project>/user/mmd_tool/x
	QString       user = QFileInfo(tool).absolutePath();
	user = user.left(user.lastIndexOf('/'));
	return user + "/mmd_looks";
}

std::vector<std::pair<QString, mmd::look::Look>> BuiltinPresets()
{
	std::vector<std::pair<QString, mmd::look::Look>> v;
	v.emplace_back("Toon (defaults)", mmd::look::Look());
	mmd::look::Look natural;
	natural.character["ShadeMode"] = Value(1.0f);
	v.emplace_back("Natural", natural);
	mmd::look::Look flat;   // MmdShade without any shade: the texture colour on screen, as MmdFlat
	flat.character["ToonShade"] = Value(0.0f);
	flat.character["SelfShadow"] = Value(0.0f);
	flat.character["ShadowStrength"] = Value(0.0f);
	v.emplace_back("Flat (no shade)", flat);
	return v;
}

void CLookUndo::Undo(bool bUndo)
{
	if (CSession* s = CSession::Get(m_cdf, false))
		s->SetLook(m_before);
	(void)bUndo;
}

void CLookUndo::Redo()
{
	if (CSession* s = CSession::Get(m_cdf, false))
		s->SetLook(m_after);
}

void RecordUndo(CSession& session, const mmd::look::Look& before, const char* szWhat)
{
	if (before == session.Look())
		return;
	CUndo undo(szWhat);
	if (CUndo::IsRecording())
		GetIEditor()->GetIUndoManager()->RecordUndo(new CLookUndo(session.Cdf(), before, session.Look(), szWhat));
}

} // namespace MmdLook
