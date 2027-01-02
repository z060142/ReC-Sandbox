// CryMMD runtime: part switches of an MMD Model. See MmdParts.h.
#include "StdAfx.h"
#include "MmdParts.h"
#include "MmdMaterialMorph.h"

#include <CryAnimation/ICryAnimation.h>
#include <CryAnimation/IAttachment.h>
#include <Cry3DEngine/IMaterial.h>
#include <CryRenderer/IRenderMesh.h>
#include <CryString/CryPath.h>

#include <algorithm>
#include <set>

namespace CryMMD
{

namespace
{

std::vector<std::string> SplitKeys(const char* list)
{
	std::vector<std::string> out;
	std::string cur;
	for (const char* p = list ? list : ""; ; ++p)
	{
		if (*p == ';' || *p == 0)
		{
			while (!cur.empty() && cur.back() == ' ')
				cur.pop_back();
			size_t b = 0;
			while (b < cur.size() && cur[b] == ' ')
				++b;
			cur = cur.substr(b);
			if (!cur.empty() && std::find(out.begin(), out.end(), cur) == out.end())
				out.push_back(cur);
			cur.clear();
			if (*p == 0)
				break;
		}
		else
			cur += *p;
	}
	return out;
}

std::string JoinKeys(const std::vector<std::string>& keys)
{
	std::string s;
	for (const std::string& k : keys)
		s += (s.empty() ? "" : ";") + k;
	return s;
}

} // namespace

bool CMmdParts::Build(ICharacterInstance* pChar, const CMmdMaterialMorphs& morphs)
{
	m_parts.clear();
	m_clothWasOff.clear();
	m_attParts.clear();
	m_hiddenAtts.clear();
	m_attDirty = true;
	m_pChar = pChar;
	m_complete = false;
	if (!pChar)
		return false;
	IAttachmentManager* pMan = pChar->GetIAttachmentManager();
	bool complete = true;
	IMaterial* pModelMtl = nullptr;
	for (int a = 0; pMan && a < pMan->GetAttachmentCount(); ++a)
	{
		IAttachment* pAtt = pMan->GetInterfaceByIndex(a);
		if (!pAtt)
			continue;
		IAttachmentObject* pObj = pAtt->GetIAttachmentObject();
		// GetBaseMaterial returns the replacement - our material-morph clone, whose hidden sub-materials are "mmd_morph_nodraw"
		// while a part is off; a list built then (the build is retried while a cloth streams in) lost the part's key, so a saved
		// material part was never applied after loading. The clone's source keeps the model's names.
		if (pAtt->GetType() == CA_SKIN && pObj && !pModelMtl)
			pModelMtl = morphs.SourceOf(pObj->GetBaseMaterial(0));
		if (pAtt->GetType() == CA_SKIN && !strncmp(pAtt->GetName(), "mmdpart_", 8))
		{
			// a part skin; the sub-materials it draws decide when it is hidden
			SAttPart ap;
			ap.name = pAtt->GetName();
			IAttachmentSkin* pSkinAtt = pAtt->GetIAttachmentSkin();
			ISkin*           pSkin = pSkinAtt ? pSkinAtt->GetISkin() : nullptr;
			IRenderMesh*     pMesh = pSkin ? pSkin->GetIRenderMesh(0) : nullptr;
			if (pMesh)
			{
				std::set<int> mats;
				for (const CRenderChunk& ch : pMesh->GetChunks())
					if (ch.nNumIndices > 0)
						mats.insert(int(ch.m_nMatID));
				ap.materials.assign(mats.begin(), mats.end());
			}
			else
				complete = false;   // not streamed in yet: build again later
			ap.hidden = pAtt->IsAttachmentHidden() != 0;
			m_attParts.push_back(ap);
			continue;
		}
		if (pAtt->GetType() != CA_VCLOTH)
			continue;
		SPart p;
		p.kind = EKind::Cloth;
		p.key = std::string("cloth:") + pAtt->GetName();
		// the sub-materials its render skin draws (the converter's sheet region: the garment's own materials)
		IAttachmentSkin* pSkinAtt = pAtt->GetIAttachmentSkin();
		ISkin*           pSkin = pSkinAtt ? pSkinAtt->GetISkin() : nullptr;
		// the label: the attachment names are stored in lower case; the render skin's file keeps the case the converter wrote
		// (<model>_<Sheet>Cloth.skin -> "Sheet"), else the attachment name without "mmdcloth_"
		p.label = pAtt->GetName();
		if (p.label.compare(0, 9, "mmdcloth_") == 0)
			p.label = p.label.substr(9);
		if (pSkin && pSkin->GetModelFilePath())
		{
			std::string file = PathUtil::GetFileName(pSkin->GetModelFilePath()).c_str();
			const size_t us = file.rfind('_');
			if (us != std::string::npos && us + 1 < file.size())
				file = file.substr(us + 1);
			if (file.size() > 5 && !stricmp(file.c_str() + file.size() - 5, "cloth"))
				file.resize(file.size() - 5);
			if (!file.empty())
				p.label = file;
		}
		if (!p.label.empty() && p.label[0] >= 'a' && p.label[0] <= 'z')
			p.label[0] = char(p.label[0] - 'a' + 'A');   // CryAnimation keeps names in lower case: "cape" -> "Cape"
		// what hangs on the sheet's ropes: the CA_SKIN "mmdclothx_<sheet>"
		{
			std::string name = pAtt->GetName();
			if (name.compare(0, 9, "mmdcloth_") == 0)
			{
				const std::string x = "mmdclothx_" + name.substr(9);
				if (pMan->GetInterfaceByName(x.c_str()))
					p.extra = x;
			}
		}
		IRenderMesh*     pMesh = pSkin ? pSkin->GetIRenderMesh(0) : nullptr;
		if (pMesh)
		{
			std::set<int> mats;
			for (const CRenderChunk& ch : pMesh->GetChunks())
				if (ch.nNumIndices > 0)
					mats.insert(int(ch.m_nMatID));
			p.materials.assign(mats.begin(), mats.end());
		}
		else
			complete = false;   // not streamed in yet: build again later
		m_parts.push_back(p);
	}
	for (int m = 0; m < morphs.MorphCount(); ++m)
		if (morphs.IsVisibilityMorph(m))
		{
			SPart p;
			p.kind = EKind::Toggle;
			p.key = std::string("toggle:") + morphs.MorphId(m);
			p.label = morphs.MorphOriginal(m)[0] ? morphs.MorphOriginal(m) : morphs.MorphId(m);
			p.index = m;
			m_parts.push_back(p);
		}
	for (int i = 0; pModelMtl && i < pModelMtl->GetSubMtlCount(); ++i)
		if (IMaterial* pSub = pModelMtl->GetSubMtl(i))
		{
			SPart p;
			p.kind = EKind::Material;
			p.key = std::string("mat:") + pSub->GetName();
			p.label = pSub->GetName();
			p.index = i;
			m_parts.push_back(p);
		}
	if (!pModelMtl)
		complete = false;
	m_clothWasOff.assign(m_parts.size(), 0);
	for (SPart& p : m_parts)
		p.off = IsOff(p.key);
	m_complete = complete;
	return complete;
}

void CMmdParts::SetHidden(const char* list)
{
	m_hiddenKeys = SplitKeys(list);
	m_hidden = JoinKeys(m_hiddenKeys);
	for (SPart& p : m_parts)
		p.off = IsOff(p.key);
}

bool CMmdParts::IsOff(const std::string& key) const
{
	// keys typed into the inspector may differ in case (attachment names are stored in lower case by CryAnimation)
	for (const std::string& k : m_hiddenKeys)
		if (!stricmp(k.c_str(), key.c_str()))
			return true;
	return false;
}

std::string CMmdParts::With(const std::string& key, bool off) const
{
	std::vector<std::string> keys = m_hiddenKeys;
	keys.erase(std::remove_if(keys.begin(), keys.end(), [&key](const std::string& k) { return !stricmp(k.c_str(), key.c_str()); }), keys.end());
	if (off)
		keys.push_back(key);
	return JoinKeys(keys);
}

bool CMmdParts::Apply(ICharacterInstance* pChar, CMmdMaterialMorphs& morphs)
{
	if (!pChar)
		return false;
	IAttachmentManager* pMan = pChar->GetIAttachmentManager();
	std::vector<int> hiddenMats;
	bool clothBack = false;
	static ICVar* s_pClothMats = gEnv->pConsole->GetCVar("mmd_PartClothMaterials");
	const bool clothMaterials = !s_pClothMats || s_pClothMats->GetIVal() != 0;
	for (size_t i = 0; i < m_parts.size(); ++i)
	{
		SPart& p = m_parts[i];
		p.off = IsOff(p.key);
		switch (p.kind)
		{
		case EKind::Cloth:
			if (IAttachment* pAtt = pMan ? pMan->GetInterfaceByName(p.key.c_str() + 6) : nullptr)
			{
				pAtt->HideAttachment(p.off ? 1 : 0);
				if (!p.off && m_clothWasOff[i])
					clothBack = true;
			}
			if (IAttachment* pExtra = pMan && !p.extra.empty() ? pMan->GetInterfaceByName(p.extra.c_str()) : nullptr)
				pExtra->HideAttachment(p.off ? 1 : 0);
			m_clothWasOff[i] = p.off ? 1 : 0;
			if (p.off && clothMaterials)
				hiddenMats.insert(hiddenMats.end(), p.materials.begin(), p.materials.end());
			break;
		case EKind::Toggle:
			morphs.SetMorphToggle(p.index, p.off);
			break;
		case EKind::Material:
			if (p.off)
				hiddenMats.push_back(p.index);
			break;
		}
	}
	morphs.SetHiddenMaterials(hiddenMats);
	return clothBack;
}

bool CMmdParts::UpdateAttachments(ICharacterInstance* pChar, const CMmdMaterialMorphs& morphs)
{
	if (!pChar || pChar != m_pChar || m_attParts.empty())
		return false;
	IAttachmentManager* pMan = pChar->GetIAttachmentManager();
	bool changed = m_attDirty;
	m_attDirty = false;
	for (SAttPart& ap : m_attParts)
	{
		// hidden when every material it draws is NoDraw in the clones; nothing bound yet (or no mesh yet): shown, as the skin itself
		bool hidden = morphs.Bound() && !ap.materials.empty();
		for (int m : ap.materials)
			hidden = hidden && morphs.SubHidden(m);
		IAttachment* pAtt = pMan ? pMan->GetInterfaceByName(ap.name.c_str()) : nullptr;
		if (pAtt && (hidden != ap.hidden || (pAtt->IsAttachmentHidden() != 0) != hidden))
		{
			pAtt->HideAttachment(hidden ? 1 : 0);
			changed = true;
		}
		changed |= hidden != ap.hidden;
		ap.hidden = hidden;
	}
	if (changed)
	{
		m_hiddenAtts.clear();
		for (const SAttPart& ap : m_attParts)
			if (ap.hidden)
				m_hiddenAtts.push_back(ap.name);
	}
	return changed;
}

int CMmdParts::Find(const char* name) const
{
	if (!name || !*name)
		return -1;
	for (size_t i = 0; i < m_parts.size(); ++i)
		if (!stricmp(m_parts[i].key.c_str(), name) || !stricmp(m_parts[i].label.c_str(), name))
			return int(i);
	for (size_t i = 0; i < m_parts.size(); ++i)
		if (m_parts[i].kind == EKind::Cloth && !stricmp(m_parts[i].key.c_str() + 6, name))
			return int(i);
	return -1;
}

std::string CMmdParts::Describe() const
{
	std::string s;
	for (const SPart& p : m_parts)
	{
		char line[512];
		cry_sprintf(line, "  %-8s %-32s %-4s key %s", KindName(p.kind), p.label.c_str(),
		            p.kind == EKind::Toggle ? (p.off ? "on" : "-") : (p.off ? "off" : "on"), p.key.c_str());
		s += line;
		if (p.kind == EKind::Cloth)
		{
			s += " (materials";
			for (int m : p.materials)
				s += " " + std::to_string(m);
			s += p.extra.empty() ? "; no rope skin)" : "; rope skin " + p.extra + ")";
		}
		s += "\n";
	}
	for (const SAttPart& ap : m_attParts)
	{
		s += "  attach   " + ap.name + (ap.hidden ? "  hidden" : "  shown") + " (materials";
		for (int m : ap.materials)
			s += " " + std::to_string(m);
		s += ")\n";
	}
	for (const std::string& k : m_hiddenKeys)
	{
		bool known = false;
		for (const SPart& p : m_parts)
			known |= !stricmp(p.key.c_str(), k.c_str());
		if (!known)
			s += "  (saved key not in this model: " + k + ")\n";
	}
	return s;
}

} // namespace CryMMD
