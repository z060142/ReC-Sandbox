// CryMMD runtime: part switches of an MMD Model.
//
// PMX has no accessories; authors switch things with material morphs ("コート消し") or ship separate files. The part list of a
// loaded character is built from what the model has, nothing named after a model:
//  - cloth: every CA_VCLOTH attachment (a VCloth part the converter cut out of the body, e.g. a cape). Off: the attachment
//    is hidden in every pass (no colour, shadow, outline) - CryAnimation then neither renders nor simulates it
//    (AttachmentManager.cpp DrawAttachments skips hidden VCloth before RenderAttachment, where the step runs) - and the materials
//    of its render skin are hidden in the other skins too (the band of the garment the converter left in the body: collar, straps),
//    and the skin of what hangs on its ropes ("mmdclothx_<sheet>": belt straps and buckles, current converters) is hidden;
//  - toggle: every material morph that only switches materials off or on (CMmdMaterialMorphs::IsVisibilityMorph); on = weight 1;
//  - material: every sub-material of the model's .mtl (the "advanced" list).
// The state is the component's saved property Parts > Hidden: keys "cloth:<attachment>", "toggle:<morph id>", "mat:<sub-material>",
// separated by ';'. Unknown keys (another model, a renamed material) are kept and ignored.
//
// current converters cut the materials a PMX hide morph switches into skins of their
// own, CA_SKIN attachments "mmdpart_<id>" (MmdCore/HideParts.h). They are no extra entries in the list above - the toggles, the
// dance's morph keys, mmd_morph and the material switches still decide what is shown through the material clones - but an attachment
// whose every material is hidden now is hidden as a whole (HideAttachment: not skinned, no shadow, no outline), and the simulators
// that move only hidden parts (CDF <MMDPartSim>) stop (CMmdCharSim::SetHiddenParts). Models converted by an older version have no such
// attachments: nothing changes for them.
#pragma once

#include <string>
#include <vector>

struct ICharacterInstance;

namespace CryMMD
{

class CMmdMaterialMorphs;

class CMmdParts
{
public:
	enum class EKind { Cloth, Toggle, Material };
	struct SPart
	{
		EKind            kind = EKind::Material;
		std::string      key;            //!< saved form
		std::string      label;          //!< UTF-8, for people (cloth: attachment without "mmdcloth_"; toggle: PMX morph name)
		int              index = -1;     //!< toggle: morph index; material: sub-material index
		std::vector<int> materials;      //!< cloth: sub-materials of its render skin
		std::string      extra;          //!< cloth: the skin of what hangs on its ropes ("mmdclothx_<sheet>"), "" when none
		bool             off = false;    //!< cloth / material hidden, toggle applied
	};

	//! Builds the list for pChar (once per instance; again when a cloth's render mesh was not there yet). True when built.
	bool Build(ICharacterInstance* pChar, const CMmdMaterialMorphs& morphs);
	bool BuiltFor(const ICharacterInstance* pChar) const { return pChar && pChar == m_pChar && m_complete; }
	bool IsFor(const ICharacterInstance* pChar) const    { return pChar && pChar == m_pChar; }
	void Forget()                                       { m_pChar = nullptr; m_parts.clear(); m_complete = false; }

	//! The saved list (keys separated by ';').
	void              SetHidden(const char* list);
	const std::string& Hidden() const                   { return m_hidden; }
	bool              IsOff(const std::string& key) const;
	//! Switches one part (by key); returns the new list.
	std::string       With(const std::string& key, bool off) const;

	//! Writes the state into the character and the material clones. Returns true when a cloth was shown again (its simulation
	//! starts from the skinned pose: the caller forces VCloth skinning for this frame's render).
	bool Apply(ICharacterInstance* pChar, CMmdMaterialMorphs& morphs);

	const std::vector<SPart>& Parts() const             { return m_parts; }

	//! hides / shows the "mmdpart_" attachments by the state of their materials in the clones (after morphs.Update). True when
	//! the hidden set changed (also the first call after Build).
	bool UpdateAttachments(ICharacterInstance* pChar, const CMmdMaterialMorphs& morphs);
	//! The "mmdpart_" attachments hidden now (lower case, as CryAnimation stores them).
	const std::vector<std::string>& HiddenAttachments() const { return m_hiddenAtts; }
	int  AttachmentPartCount() const                    { return int(m_attParts.size()); }
	//! A part by key, label (case-insensitive) or for a cloth also the plain attachment name; -1 when none.
	int               Find(const char* name) const;
	//! One line per part ("cloth  Cape  off").
	std::string       Describe() const;

	static const char* KindName(EKind k)                { return k == EKind::Cloth ? "cloth" : k == EKind::Toggle ? "toggle" : "material"; }

private:
	std::vector<SPart>  m_parts;
	ICharacterInstance* m_pChar = nullptr;
	bool                m_complete = false;
	std::string         m_hidden;
	std::vector<std::string> m_hiddenKeys;
	std::vector<char>   m_clothWasOff;   //!< per part: the cloth was hidden at the last Apply

	struct SAttPart
	{
		std::string      name;           //!< attachment "mmdpart_<id>"
		std::vector<int> materials;      //!< sub-materials its render mesh draws
		bool             hidden = false;
	};
	std::vector<SAttPart>    m_attParts;
	std::vector<std::string> m_hiddenAtts;
	bool                     m_attDirty = true;
};

} // namespace CryMMD
