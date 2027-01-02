// CryMMD runtime: PMX material morphs per entity instance. See MmdMaterialMorph.h.
#include "StdAfx.h"
#include "MmdMaterialMorph.h"

#include <CryAnimation/IAttachment.h>
#include <CryRenderer/IRenderer.h>
#include <CryRenderer/IShader.h>
#include <CrySystem/File/ICryPak.h>
#include <CrySystem/XML/IXml.h>

#include <cmath>
#include <cstdlib>

namespace CryMMD
{

namespace
{

constexpr float kHiddenAlpha = 0.5f / 255.0f;   // results at or below this alpha are not drawn at all
constexpr float kBlendOpacityMax = 0.999f;       // as the converter: a blended material keeps Opacity < 1 (transparent list)

using namespace mmd::matmorph;

//! The converter's sRGB -> linear (Converter.cpp SrgbToLinear): PMX colours are sRGB, .mtl colours linear.
float SrgbToLinear(float c)
{
	c = std::min(std::max(c, 0.0f), 1.0f);
	return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

int ParseFloats(const char* s, float* out, int n)
{
	int k = 0;
	while (s && *s && k < n)
	{
		char* end = nullptr;
		const float v = std::strtof(s, &end);
		if (end == s)
			break;
		out[k++] = v;
		s = end;
		while (*s == ',' || *s == ' ')
			++s;
	}
	return k;
}

SShaderParam* FindParam(IRenderShaderResources* pRes, const char* name)
{
	if (!pRes)
		return nullptr;
	DynArrayRef<SShaderParam>& params = pRes->GetParameters();
	for (int i = 0; i < params.size(); ++i)
		if (!stricmp(params[i].m_Name, name))
			return &params[i];
	return nullptr;
}

float GetParamFloat(IRenderShaderResources* pRes, const char* name, float def)
{
	const SShaderParam* p = FindParam(pRes, name);
	return p ? p->m_Value.m_Float : def;
}

ColorF GetParamColor(IRenderShaderResources* pRes, const char* name, const ColorF& def)
{
	const SShaderParam* p = FindParam(pRes, name);
	return p ? ColorF(p->m_Value.m_Color[0], p->m_Value.m_Color[1], p->m_Value.m_Color[2], p->m_Value.m_Color[3]) : def;
}

void SetParamFloat(IRenderShaderResources* pRes, const char* name, float v)
{
	if (SShaderParam* p = FindParam(pRes, name))
		p->m_Value.m_Float = v;
}

void SetParamColor(IRenderShaderResources* pRes, const char* name, const ColorF& c)
{
	if (SShaderParam* p = FindParam(pRes, name))
	{
		p->m_Value.m_Color[0] = c.r;
		p->m_Value.m_Color[1] = c.g;
		p->m_Value.m_Color[2] = c.b;
		p->m_Value.m_Color[3] = c.a;
	}
}

bool IsMmdFlat(IMaterial* pMtl)
{
	IShader* pShader = pMtl ? pMtl->GetShaderItem().m_pShader : nullptr;
	return pShader && pShader->GetName() && !stricmp(pShader->GetName(), "MmdFlat");
}

//! What tells an edit of the source material (pane material switch, Material Editor): sub-material and resource pointers,
//! shaders, diffuse, opacity and the outline parameters.
uint32 SourceSignature(IMaterial* pMtl)
{
	uint32 h = 2166136261u;
	auto mix = [&h](const void* p, size_t n) { for (size_t i = 0; i < n; ++i) h = (h ^ ((const uint8*)p)[i]) * 16777619u; };
	for (int i = 0; pMtl && i < pMtl->GetSubMtlCount(); ++i)
	{
		IMaterial* pSub = pMtl->GetSubMtl(i);
		IShader*                pShader = pSub ? pSub->GetShaderItem().m_pShader : nullptr;
		IRenderShaderResources* pRes = pSub ? pSub->GetShaderItem().m_pShaderResources : nullptr;
		const void* ptrs[3] = { pSub, pShader, pRes };
		mix(ptrs, sizeof(ptrs));
		if (pRes)
		{
			const ColorF d = pRes->GetColorValue(EFTT_DIFFUSE);
			const float  v[8] = { d.r, d.g, d.b, pRes->GetStrengthValue(EFTT_OPACITY), GetParamFloat(pRes, "OutlineOpacity", 1.0f),
				                    GetParamFloat(pRes, "OutlineWidth", 1.5f), GetParamColor(pRes, "OutlineColor", ColorF(0, 0, 0, 1)).r,
				                    GetParamFloat(pRes, "OutlineEdge", 0.0f) };
			mix(v, sizeof(v));
		}
	}
	return h;
}

//! Writes diffuse / opacity / outline values into a sub-material's resources; refreshes the shader item when the material moves
//! between the opaque and the transparent list.
void WriteResources(IMaterial* pSub, const ColorF* pDiffuse, const float* pOpacity, const ColorF& outlineColor, float outlineOpacity, float outlineWidth)
{
	SShaderItem& si = pSub->GetShaderItem();
	IRenderShaderResources* pRes = si.m_pShaderResources;
	if (!pRes)
		return;
	const bool wasTransparent = pRes->IsTransparent();
	if (pDiffuse)
		pRes->SetColorValue(EFTT_DIFFUSE, *pDiffuse);
	if (pOpacity)
		pRes->SetStrengthValue(EFTT_OPACITY, *pOpacity);
	SetParamColor(pRes, "OutlineColor", outlineColor);
	SetParamFloat(pRes, "OutlineOpacity", outlineOpacity);
	SetParamFloat(pRes, "OutlineWidth", outlineWidth);
	if (si.m_pShader)
		pRes->UpdateConstants(si.m_pShader);
	if (wasTransparent != pRes->IsTransparent())
		gEnv->pRenderer->ForceUpdateShaderItem(&si, pSub);
}

} // namespace

int WriteShaderParams(IMaterial* pSub, const SMmdMaterialParam* params, int count, int sub)
{
	if (!pSub)
		return 0;
	SShaderItem& si = pSub->GetShaderItem();
	if (!si.m_pShader || !si.m_pShaderResources)
		return 0;
	IRenderShaderResources* pRes = si.m_pShaderResources;
	DynArrayRef<SShaderParam>& pub = si.m_pShader->GetPublicParams();
	int written = 0;
	for (int k = 0; k < count; ++k)
	{
		const SMmdMaterialParam& p = params[k];
		if (p.sub != sub)
			continue;
		const SShaderParam* pPub = nullptr;
		for (int j = 0; j < pub.size() && !pPub; ++j)
			if (!stricmp(pub[j].m_Name, p.name))
				pPub = &pub[j];
		if (!pPub)
			continue;   // not a parameter of this shader (Illum, NoDraw, the hull's MmdFlat for an MmdShade-only value)
		SShaderParam* q = FindParam(pRes, p.name);
		if (!q)
		{
			// the .mtl did not list it (the shader default applied): add it; UpdateConstants copies the type from the shader
			SShaderParam n;
			cry_strcpy(n.m_Name, pPub->m_Name);
			n.m_Type = pPub->m_Type == eType_STRING ? eType_FLOAT : pPub->m_Type;
			pRes->GetParameters().push_back(n);
			q = FindParam(pRes, p.name);
			if (!q)
				continue;
		}
		if (p.components > 1)
			for (int c = 0; c < 4; ++c)
				q->m_Value.m_Color[c] = c < p.components ? p.value[c] : (c == 3 ? 1.0f : 0.0f);
		else if (q->m_Type == eType_INT)
			q->m_Value.m_Int = int(p.value[0] + 0.5f);
		else
			q->m_Value.m_Float = p.value[0];
		++written;
	}
	if (written)
		pRes->UpdateConstants(si.m_pShader);
	return written;
}

void CMmdMaterialMorphs::OnSourceParams(IMaterial* pSource, const SMmdMaterialParam* params, int count)
{
	for (SClone& c : m_clones)
	{
		if (c.source != pSource)
			continue;
		for (int i = 0; i < int(c.shown.size()); ++i)
		{
			bool any = false;
			for (int k = 0; k < count && !any; ++k)
				any = params[k].sub == i;
			if (!any)
				continue;
			WriteShaderParams(c.shown[size_t(i)], params, count, i);
			if (i < int(c.hullShown.size()) && c.hullShown[size_t(i)])
				WriteShaderParams(c.hullShown[size_t(i)], params, count, i);
			// the outline values a material morph starts from follow the edit
			SSub& s = c.subs[size_t(i)];
			for (int k = 0; k < count; ++k)
			{
				const SMmdMaterialParam& p = params[k];
				if (p.sub != i)
					continue;
				if (!stricmp(p.name, "OutlineColor"))
					s.outlineColor = ColorF(p.value[0], p.value[1], p.value[2], p.components > 3 ? p.value[3] : 1.0f);
				else if (!stricmp(p.name, "OutlineOpacity"))
					s.outlineOpacity = p.value[0];
				else if (!stricmp(p.name, "OutlineWidth"))
					s.outlineWidth = p.value[0];
			}
		}
		c.sourceSig = SourceSignature(c.source);
	}
}

void CMmdMaterialMorphs::Clear()
{
	m_base.clear();
	m_morphs.clear();
	m_groups.clear();
	m_file.clear();
	m_pChar = nullptr;
	m_pBoundChar = nullptr;
	m_attachments.clear();
	m_clones.clear();
	m_weights.clear();
	m_accum.clear();
	m_forceApply = true;
}

bool CMmdMaterialMorphs::Load(const char* cdf)
{
	// overrides of the same model survive a reload (rebuild, re-import): kept by name
	std::vector<std::pair<string, float>> keep;
	for (const SMorph& m : m_morphs)
		if (m.overridden)
			keep.emplace_back(m.name, m.overrideWeight);
	for (const SGroup& g : m_groups)
		if (g.overridden)
			keep.emplace_back(g.name, g.overrideWeight);
	const string oldFile = m_file;
	Clear();
	if (!cdf || !*cdf)
		return false;
	const string path = PathUtil::ReplaceExtension(cdf, "mmdmorph.xml");
	if (!gEnv->pCryPak->IsFileExist(path.c_str()))
		return false;
	XmlNodeRef root = gEnv->pSystem->LoadXmlFromFile(path.c_str());
	if (!root || stricmp(root->getTag(), "MmdMaterialMorphs") != 0)
	{
		CryLogAlways("[CryMMD] %s: not a material morph file; material morphs off", path.c_str());
		return false;
	}
	int materials = 0;
	root->getAttr("materials", materials);
	if (materials <= 0 || materials > 4096)
		return false;
	m_base.assign(size_t(materials), SBase());
	std::vector<std::pair<int, float>> pendingGroupRefs;
	std::vector<int> morphOfPmx;
	for (int c = 0; c < root->getChildCount(); ++c)
	{
		XmlNodeRef n = root->getChild(c);
		if (!stricmp(n->getTag(), "Material"))
		{
			int i = -1;
			n->getAttr("index", i);
			if (i < 0 || i >= materials)
				continue;
			SBase& b = m_base[size_t(i)];
			ParseFloats(n->getAttr("v"), b.v, 16);
			for (int k = kTexture; k < kValueCount; ++k)
				b.v[k] = 1.0f;
			int blend = 0;
			n->getAttr("blend", blend);
			b.blend = blend != 0;
		}
		else if (!stricmp(n->getTag(), "Morph"))
		{
			SMorph m;
			m.name = n->getAttr("name");
			m.original = n->getAttr("originalName");
			m.joint = n->getAttr("joint");
			n->getAttr("index", m.pmxIndex);
			for (int o = 0; o < n->getChildCount(); ++o)
			{
				XmlNodeRef on = n->getChild(o);
				if (stricmp(on->getTag(), "Offset") != 0)
					continue;
				Offset off;
				on->getAttr("material", off.material);
				off.add = !stricmp(on->getAttr("op"), "add");
				if (ParseFloats(on->getAttr("v"), off.v, kValueCount) != kValueCount || off.material < -1 || off.material >= materials)
					continue;
				if (off.material < 0)
					for (SBase& b : m_base)
						b.affected = true;
				else
					m_base[size_t(off.material)].affected = true;
				m.offsets.push_back(off);
			}
			m_morphs.push_back(m);
		}
	}
	// groups after the morphs (their references are PMX morph indices)
	for (int c = 0; c < root->getChildCount(); ++c)
	{
		XmlNodeRef n = root->getChild(c);
		if (stricmp(n->getTag(), "Group") != 0)
			continue;
		SGroup g;
		g.name = n->getAttr("name");
		g.original = n->getAttr("originalName");
		n->getAttr("index", g.pmxIndex);
		for (int r = 0; r < n->getChildCount(); ++r)
		{
			XmlNodeRef rn = n->getChild(r);
			int pmx = -1;
			float w = 0.0f;
			rn->getAttr("morph", pmx);
			rn->getAttr("weight", w);
			for (size_t m = 0; m < m_morphs.size(); ++m)
				if (m_morphs[m].pmxIndex == pmx)
					g.refs.emplace_back(int(m), w);
		}
		if (!g.refs.empty())
			m_groups.push_back(g);
	}
	if (m_morphs.empty())
	{
		m_base.clear();
		return false;
	}
	m_file = path;
	m_weights.assign(m_morphs.size(), 0.0f);
	m_accum.assign(m_base.size(), Accum());
	string msg;
	if (oldFile == m_file)
		for (const auto& k : keep)
			SetOverride(k.first.c_str(), k.second, msg);
	int affected = 0;
	for (const SBase& b : m_base)
		affected += b.affected ? 1 : 0;
	CryLogAlways("[CryMMD] material morphs: %s - %d morphs, %d groups, %d of %d materials reachable", path.c_str(), int(m_morphs.size()),
	             int(m_groups.size()), affected, materials);
	return true;
}

IMaterial* CMmdMaterialMorphs::NoDraw()
{
	if (!m_noDraw)
	{
		m_noDraw = gEnv->p3DEngine->GetMaterialManager()->CreateMaterial("mmd_morph_nodraw", 0);
		m_noDraw->AssignShaderItem(gEnv->pRenderer->EF_LoadShaderItem("NoDraw", true));
	}
	return m_noDraw;
}

void CMmdMaterialMorphs::Bind(ICharacterInstance* pChar)
{
	m_pChar = pChar;
	m_attachments.clear();
	m_clones.clear();
	m_pBoundChar = nullptr;
	if (!Needed() || !pChar)
		return;
	IDefaultSkeleton& skel = pChar->GetIDefaultSkeleton();
	int found = 0;
	for (SMorph& m : m_morphs)
	{
		m.jointId = skel.GetJointIDByName(m.joint.c_str());
		found += m.jointId >= 0 ? 1 : 0;
	}
	if (found < int(m_morphs.size()))
		CryLogAlways("[CryMMD] material morphs: %d of %d weight joints missing in the skeleton (model older than its %s?): only overrides drive them",
		             int(m_morphs.size()) - found, int(m_morphs.size()), m_file.c_str());
	BindClones(pChar);
	m_forceApply = true;
}

void CMmdMaterialMorphs::BindClones(ICharacterInstance* pChar)
{
	std::vector<SClone> old;
	old.swap(m_clones);
	m_attachments.clear();
	m_pBoundChar = pChar;
	IAttachmentManager* pMan = pChar->GetIAttachmentManager();
	IMaterialManager*   pMM = gEnv->p3DEngine->GetMaterialManager();
	for (int a = 0; pMan && a < pMan->GetAttachmentCount(); ++a)
	{
		IAttachment* pAtt = pMan->GetInterfaceByIndex(a);
		if (!pAtt || (pAtt->GetType() != CA_SKIN && pAtt->GetType() != CA_VCLOTH))
			continue;
		IAttachmentObject* pObj = pAtt->GetIAttachmentObject();
		if (!pObj)
			continue;
		// the material behind the attachment: our earlier clone's source, a replacement someone else set, or the skin's own
		IMaterial* pSrc = pObj->GetReplacementMaterial(0);
		for (const SClone& c : old)
			if (pSrc && c.clone == pSrc)
				pSrc = c.source;
		if (!pSrc)
			pSrc = pObj->GetBaseMaterial(0);
		if (pSrc && m_base.empty() && m_morphs.empty() && pSrc->GetSubMtlCount() > 0)
		{
			// no material morphs, only part switches - the model's own material gives the sub-material count
			m_base.assign(size_t(pSrc->GetSubMtlCount()), SBase());
			m_accum.assign(m_base.size(), Accum());
		}
		if (!pSrc || pSrc->GetSubMtlCount() != int(m_base.size()))
		{
			if (pSrc)
				CryLogAlways("[CryMMD] material morphs: attachment %s material %s has %d sub-materials, the model %d - left alone", pAtt->GetName(),
				             pSrc->GetName(), pSrc->GetSubMtlCount(), int(m_base.size()));
			continue;
		}
		SClone* pClone = nullptr;
		for (SClone& c : m_clones)
			if (c.source == pSrc)
				pClone = &c;
		if (!pClone)
		{
			SClone c;
			c.source = pSrc;
			c.sourceSig = SourceSignature(pSrc);
			c.clone = pMM->CloneMultiMaterial(pSrc);
			if (!c.clone)
				continue;
			const int n = c.clone->GetSubMtlCount();
			c.shown.resize(size_t(n));
			c.subs.resize(size_t(n));
			for (int i = 0; i < n; ++i)
			{
				IMaterial* pSub = c.clone->GetSubMtl(i);
				c.shown[size_t(i)] = pSub;
				IRenderShaderResources* pRes = pSub ? pSub->GetShaderItem().m_pShaderResources : nullptr;
				SSub& s = c.subs[size_t(i)];
				if (pRes)
				{
					s.diffuse = pRes->GetColorValue(EFTT_DIFFUSE);
					s.opacity = pRes->GetStrengthValue(EFTT_OPACITY);
					s.outlineColor = GetParamColor(pRes, "OutlineColor", s.outlineColor);
					s.outlineOpacity = GetParamFloat(pRes, "OutlineOpacity", s.outlineOpacity);
					s.outlineWidth = GetParamFloat(pRes, "OutlineWidth", s.outlineWidth);
				}
			}
			m_clones.push_back(c);
			pClone = &m_clones.back();
		}
		pObj->SetReplacementMaterial(pClone->clone, 0);
		m_attachments.push_back(pAtt->GetName());
	}
	m_forceApply = true;
}

void CMmdMaterialMorphs::Release(ICharacterInstance* pCharAlive)
{
	if (pCharAlive && pCharAlive == m_pChar)
		if (IAttachmentManager* pMan = pCharAlive->GetIAttachmentManager())
			for (const string& name : m_attachments)
				if (IAttachment* pAtt = pMan->GetInterfaceByName(name.c_str()))
					if (IAttachmentObject* pObj = pAtt->GetIAttachmentObject())
						for (const SClone& c : m_clones)
							if (pObj->GetReplacementMaterial(0) == c.clone)
								pObj->SetReplacementMaterial(nullptr, 0);
	m_pChar = nullptr;
	m_attachments.clear();
	m_clones.clear();
	m_forceApply = true;
}

IMaterial* CMmdMaterialMorphs::ShownSub(IMaterial* pMulti, int i) const
{
	for (const SClone& c : m_clones)
		if (c.clone == pMulti && i >= 0 && i < int(c.shown.size()))
			return c.shown[size_t(i)];
	return pMulti ? pMulti->GetSubMtl(i) : nullptr;
}

IMaterial* CMmdMaterialMorphs::SourceOf(IMaterial* pMtl) const
{
	for (const SClone& c : m_clones)
		if (c.clone == pMtl)
			return c.source;
	return pMtl;
}

void CMmdMaterialMorphs::Update(ICharacterInstance* pChar, bool checkSources)
{
	if (!Needed() && m_clones.empty())
		return;
	if (!pChar)
	{
		// the instance went away (Unload releases it first): forget the clones, never touch the old attachments
		m_pChar = nullptr;
		m_attachments.clear();
		m_clones.clear();
		return;
	}
	if (pChar != m_pChar || (Needed() && m_pBoundChar != pChar))
		Bind(pChar);
	if (checkSources)
		for (const SClone& c : m_clones)
			if (SourceSignature(c.source) != c.sourceSig)
			{
				CryLogAlways("[CryMMD] material morphs: material %s changed - cloned again", c.source->GetName());
				BindClones(pChar);
				break;
			}

	// weights: the weight joints of the pose (group morphs already expanded by the converter), overrides on top
	ISkeletonPose* pPose = pChar->GetISkeletonPose();
	bool changed = m_forceApply;
	std::vector<float> w(m_morphs.size(), 0.0f);
	for (size_t m = 0; m < m_morphs.size(); ++m)
	{
		const SMorph& mo = m_morphs[m];
		if (mo.toggled)
			w[m] = 1.0f;   // part toggle
		else if (mo.overridden)
			w[m] = mo.overrideWeight;
		else if (mo.jointId >= 0 && pPose)
			w[m] = pPose->GetRelJointByID(mo.jointId).t.x;
	}
	for (const SGroup& g : m_groups)
		if (g.overridden)
			for (const auto& r : g.refs)
				w[size_t(r.first)] += g.overrideWeight * r.second;
	for (size_t m = 0; m < w.size() && !changed; ++m)
		changed = w[m] != m_weights[m];

	// the Outside hull of our attachments (built by the component from our clone; a new one is written in full)
	IAttachmentManager* pMan = pChar->GetIAttachmentManager();
	for (SClone& c : m_clones)
	{
		IMaterial* pHull = nullptr;
		for (const string& name : m_attachments)
			if (IAttachment* pAtt = pMan ? pMan->GetInterfaceByName(name.c_str()) : nullptr)
				if (IAttachmentObject* pObj = pAtt->GetIAttachmentObject())
					if (pObj->GetReplacementMaterial(0) == c.clone && pAtt->GetOverlayMaterial())
						pHull = pAtt->GetOverlayMaterial();
		if (pHull != c.hull)
		{
			c.hull = pHull;
			c.hullShown.clear();
			for (int i = 0; pHull && i < pHull->GetSubMtlCount(); ++i)
				c.hullShown.push_back(pHull->GetSubMtl(i));
			for (SSub& s : c.subs)
				s.hullHidden = false;
			c.dirty = true;
		}
		changed |= c.dirty;
	}
	if (!changed)
		return;
	m_weights = w;
	m_forceApply = false;
	for (Accum& a : m_accum)
		a.Reset();
	for (size_t m = 0; m < m_morphs.size(); ++m)
		if (m_weights[m] != 0.0f)
			for (const Offset& o : m_morphs[m].offsets)
			{
				if (o.material < 0)
					for (Accum& a : m_accum)
						a.Apply(o, m_weights[m]);
				else if (size_t(o.material) < m_accum.size())
					m_accum[size_t(o.material)].Apply(o, m_weights[m]);
			}
	for (SClone& c : m_clones)
	{
		for (int i = 0; i < int(c.subs.size()) && i < int(m_base.size()); ++i)
			ApplySub(c, i, &m_accum[size_t(i)]);
		c.dirty = false;
	}
}

void CMmdMaterialMorphs::ApplySub(SClone& c, int i, const Accum* pAccum)
{
	const SBase& b = m_base[size_t(i)];
	if (!c.shown[size_t(i)])
		return;
	SSub& s = c.subs[size_t(i)];
	const bool forced = size_t(i) < m_forceHidden.size() && m_forceHidden[size_t(i)] != 0;   // part switch
	if (!b.affected)
	{
		// no morph reaches it: only a part switch can hide it (the clone's own values stay)
		if (forced != s.hidden || c.dirty)
		{
			c.clone->SetSubMtl(i, forced ? NoDraw() : c.shown[size_t(i)].get());
			s.hidden = forced;
		}
		if (c.hull && i < int(c.hullShown.size()) && c.hullShown[size_t(i)] && (forced != s.hullHidden || c.dirty))
		{
			c.hull->SetSubMtl(i, forced ? NoDraw() : c.hullShown[size_t(i)].get());
			s.hullHidden = forced;
		}
		return;
	}
	const bool touched = pAccum && pAccum->touched;
	float out[kValueCount];
	if (touched)
		pAccum->Result(b.v, out);
	else
		for (int k = 0; k < kValueCount; ++k)
			out[k] = b.v[k];
	const float alpha = std::min(std::max(out[kDiffuse + 3], 0.0f), 1.0f);
	const float edgeA = std::min(std::max(out[kEdge + 3], 0.0f), 1.0f);
	const float size = out[kEdgeSize];
	const bool  hidden = alpha <= kHiddenAlpha || forced;

	// the values to show: the clone's own (.mtl) values while no offset reaches the material, else the PMX formula's result
	ColorF diffuse = s.diffuse, outlineColor = s.outlineColor;
	float  opacity = s.opacity, outlineOpacity = s.outlineOpacity, outlineWidth = s.outlineWidth;
	if (touched)
	{
		diffuse = ColorF(SrgbToLinear(out[kDiffuse] * out[kTexture]), SrgbToLinear(out[kDiffuse + 1] * out[kTexture + 1]),
		                 SrgbToLinear(out[kDiffuse + 2] * out[kTexture + 2]), s.diffuse.a);
		opacity = b.blend ? std::min(alpha, kBlendOpacityMax) : alpha;
		outlineColor = ColorF(SrgbToLinear(out[kEdge]), SrgbToLinear(out[kEdge + 1]), SrgbToLinear(out[kEdge + 2]), s.outlineColor.a);
		outlineOpacity = size > 0.0f ? edgeA : 0.0f;
		const float baseSize = b.v[kEdgeSize];
		outlineWidth = baseSize > 0.0f ? s.outlineWidth * std::max(size, 0.0f) / baseSize : std::min(3.0f * std::max(size, 0.0f), 8.0f);
	}
	const bool hullHidden = hidden || (touched && (edgeA <= kHiddenAlpha || size <= 0.0f));
	// the hull keeps the .mtl opacity (its edge must not fade with the body: MMD draws the edge with the edge alpha only); a
	// material hidden in the .mtl (PMX alpha 0) shown by a morph gets the shown alpha
	const float hullOpacity = s.opacity > kHiddenAlpha ? s.opacity : std::min(alpha, kBlendOpacityMax);

	const float now[12] = { diffuse.r, diffuse.g, diffuse.b, opacity, outlineColor.r, outlineColor.g, outlineColor.b, outlineOpacity, outlineWidth,
		                      hullOpacity, 0.0f, 0.0f };
	const bool write = (c.dirty || touched || s.modified) && (c.dirty || memcmp(now, s.last, sizeof(now)) != 0);
	if (write)
	{
		memcpy(s.last, now, sizeof(now));
		WriteResources(c.shown[size_t(i)], &diffuse, &opacity, outlineColor, outlineOpacity, outlineWidth);
		if (c.hull && i < int(c.hullShown.size()) && c.hullShown[size_t(i)] && IsMmdFlat(c.hullShown[size_t(i)]))
			WriteResources(c.hullShown[size_t(i)], nullptr, &hullOpacity, outlineColor, outlineOpacity, outlineWidth);
		s.modified = touched;
	}
	if (hidden != s.hidden || c.dirty)
	{
		c.clone->SetSubMtl(i, hidden ? NoDraw() : c.shown[size_t(i)].get());
		s.hidden = hidden;
	}
	if (c.hull && i < int(c.hullShown.size()) && c.hullShown[size_t(i)] && (hullHidden != s.hullHidden || c.dirty))
	{
		c.hull->SetSubMtl(i, hullHidden ? NoDraw() : c.hullShown[size_t(i)].get());
		s.hullHidden = hullHidden;
	}
}

int CMmdMaterialMorphs::FindMorph(const char* name) const
{
	for (size_t m = 0; m < m_morphs.size(); ++m)
		if (!stricmp(m_morphs[m].name, name) || m_morphs[m].original == name || (isdigit((unsigned char)name[0]) && atoi(name) == m_morphs[m].pmxIndex))
			return int(m);
	return -1;
}

int CMmdMaterialMorphs::FindGroup(const char* name) const
{
	for (size_t g = 0; g < m_groups.size(); ++g)
		if (!stricmp(m_groups[g].name, name) || m_groups[g].original == name || (isdigit((unsigned char)name[0]) && atoi(name) == m_groups[g].pmxIndex))
			return int(g);
	return -1;
}

bool CMmdMaterialMorphs::SetOverride(const char* name, float weight, string& message)
{
	const int m = FindMorph(name);
	if (m >= 0)
	{
		m_morphs[size_t(m)].overridden = true;
		m_morphs[size_t(m)].overrideWeight = weight;
		return true;
	}
	const int g = FindGroup(name);
	if (g >= 0)
	{
		m_groups[size_t(g)].overridden = true;
		m_groups[size_t(g)].overrideWeight = weight;
		return true;
	}
	message.Format("no material or group morph '%s' (mmd_morph list)", name);
	return false;
}

bool CMmdMaterialMorphs::ClearOverride(const char* name, string& message)
{
	const int m = FindMorph(name);
	if (m >= 0)
	{
		m_morphs[size_t(m)].overridden = false;
		return true;
	}
	const int g = FindGroup(name);
	if (g >= 0)
	{
		m_groups[size_t(g)].overridden = false;
		return true;
	}
	message.Format("no material or group morph '%s' (mmd_morph list)", name);
	return false;
}

void CMmdMaterialMorphs::SetHiddenMaterials(const std::vector<int>& subs)
{
	std::vector<char> h;
	for (int i : subs)
		if (i >= 0 && i < 4096)
		{
			if (size_t(i) >= h.size())
				h.resize(size_t(i) + 1, 0);
			h[size_t(i)] = 1;
		}
	while (!h.empty() && !h.back())
		h.pop_back();
	if (h == m_forceHidden)
		return;
	m_forceHidden.swap(h);
	m_anyHidden = !m_forceHidden.empty();
	m_forceApply = true;
}

void CMmdMaterialMorphs::SetMorphToggle(int morph, bool on)
{
	if (morph < 0 || morph >= int(m_morphs.size()) || m_morphs[size_t(morph)].toggled == on)
		return;
	m_morphs[size_t(morph)].toggled = on;
	m_forceApply = true;
}

bool CMmdMaterialMorphs::IsVisibilityMorph(int morph) const
{
	return morph >= 0 && morph < int(m_morphs.size()) && mmd::matmorph::IsVisibilityMorph(m_morphs[size_t(morph)].offsets);
}

void CMmdMaterialMorphs::ClearOverrides()
{
	for (SMorph& m : m_morphs)
		m.overridden = false;
	for (SGroup& g : m_groups)
		g.overridden = false;
}

string CMmdMaterialMorphs::Describe() const
{
	string s;
	for (size_t m = 0; m < m_morphs.size(); ++m)
	{
		const SMorph& mo = m_morphs[m];
		string line;
		line.Format("  material %-24s pmx %3d '%s' weight %.3f%s%s%s\n", mo.name.c_str(), mo.pmxIndex, mo.original.c_str(),
		            m < m_weights.size() ? m_weights[m] : 0.0f, mo.overridden ? " (override)" : "", mo.toggled ? " (part toggle)" : "",
		            mo.jointId < 0 ? " (no joint)" : "");
		s += line;
	}
	for (const SGroup& g : m_groups)
	{
		string line;
		line.Format("  group    %-24s pmx %3d '%s' %d material morph(s)%s\n", g.name.c_str(), g.pmxIndex, g.original.c_str(), int(g.refs.size()),
		            g.overridden ? string().Format(" override %.3f", g.overrideWeight).c_str() : "");
		s += line;
	}
	return s;
}

} // namespace CryMMD
