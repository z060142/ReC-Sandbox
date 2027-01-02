// EditorMMD - the material look of an MMD character (the MMD Material tool).
//
// One session per converted model (its .cdf): the sub-materials with their part group and baseline values, the tunable shader
// parameters (enumerated from the live shaders, labelled and sorted by the table in MmdLook.cpp), the look being edited
// (MmdCore/MaterialLook.h: character, group and sub-material levels) and the look last saved.
//   - Live: every change pushes the changed effective values to the runtime (ICryMMDPlugin::SetMaterialParams: the .mtl material
//     and every MMD Model's per-instance copies), also while the dance plays.
//   - Save: <model>.mmdlook.json (the sidecar the converter applies whenever it writes the .mtl) and the .mtl itself
//     (PublicParams of the MmdShade / MmdFlat sub-materials), so the game / launcher see the look without the editor.
//   - Undo: one CUndo step per edit holds the look before and after (CLookUndo); sessions outlive the pane.
//   - Level save saves every changed look; closing / changing the level without saving puts the saved look back on the materials.
#pragma once

#include <MmdCore/MaterialLook.h>

#include <IUndoObject.h>

#include <QColor>
#include <QString>
#include <QStringList>

#include <map>
#include <memory>
#include <string>
#include <vector>

struct IMaterial;

namespace MmdLook
{

enum ESection { eSection_Shading, eSection_Shadows, eSection_Face, eSection_Outline, eSection_Other, eSection_Count };
const char* SectionLabel(int section);

enum class EWidget { Slider, Toggle, Choice, Color };

//! One tunable shader parameter as the tool shows it: the label, help and range from the shader's annotations (UIName, UIHelp,
//! UIMin / UIMax / UIStep), the section / widget / global cvar from the table.
struct SParamDef
{
	std::string      name;
	QString          label, help;
	int              section = eSection_Other;
	EWidget          widget = EWidget::Slider;
	QStringList      choices;            //!< Choice: labels of 0, 1, 2, ...
	float            minV = 0.0f, maxV = 1.0f, step = 0.01f;
	int              components = 1;     //!< 4 for colours
	mmd::look::Value def;                //!< the shader default
	bool             pmxBase = false;    //!< the baseline is per sub-material (the PMX edge values the converter writes)
	const char*      cvar = nullptr;     //!< renderer cvar that overrides the material value for every material
	float            cvarNeutral = -1.0f; //!< the cvar's "use the material" value (Clear writes it)
	float            cvarFrom = 0.0f;    //!< the cvar overrides when its value is >= this
	int              order = 1000;
};

struct SSubMaterial
{
	int                 index = -1;
	std::string         name;            //!< the .mtl Name (ASCII)
	QString             pmxName;         //!< the PMX name (Japanese / English)
	std::string         autoGroup;       //!< MmdCore look::Classify
	std::string         shader;          //!< shader of the live sub-material (MmdShade, MmdFlat, Illum, ...)
	QColor              chip;            //!< a small swatch: the PMX diffuse colour (texture tint) mixed with its edge colour
	bool                tunable = false; //!< MmdShade / MmdFlat
	QString             textureAbs;      //!< the PMX's texture file (a thumbnail for the part list), "" when none
	mmd::look::ValueMap baseline;        //!< the value of each parameter without the look
};

//! What a renderer cvar overrides right now.
struct SCvarOverride
{
	QString cvar;
	QString param;    //!< label of the parameter
	float   value = 0.0f;
	float   neutral = -1.0f;
};

class CSession
{
public:
	//! The session of a model (by its .cdf game path); created and loaded on first use when `create`.
	static CSession*              Get(const std::string& cdf, bool create, QString* pError = nullptr);
	static std::vector<CSession*> All();
	//! Level change: unsaved looks go back to the saved one on the materials, every session is dropped.
	static void                   DropAll();
	//! Level save: every unsaved look is saved. Returns how many.
	static int                    SaveAll();

	bool Load(QString& error);
	//! Load again (the .mtl changed on disk: a material switch, a Rebuild, a re-import); an unsaved look stays and is pushed again.
	bool Reload(QString& error);
	int  LoadId() const { return m_loadId; }   //!< unique per Load (the pane rebuilds its rows)

	const std::string&               Cdf() const       { return m_cdf; }
	const std::string&               MtlGame() const   { return m_mtlGame; }
	const QString&                   MtlAbs() const    { return m_mtlAbs; }
	const QString&                   LookAbs() const   { return m_lookAbs; }
	const QString&                   ModelName() const { return m_name; }
	const std::vector<SSubMaterial>& Subs() const      { return m_subs; }
	const std::vector<SParamDef>&    Params() const    { return m_params; }
	const SParamDef*                 Param(const std::string& name) const;
	const SSubMaterial*              Sub(const std::string& name) const;
	int                              TunableCount() const;
	//! Shader of the tunable sub-materials: "MmdShade", "MmdFlat", "mixed" or "" (none: Illum).
	QString                          ShaderSummary() const;

	std::string GroupOf(const SSubMaterial& s) const { return mmd::look::GroupOf(m_look, s.name, s.autoGroup); }
	bool        Has(const SSubMaterial& s, const std::string& param) const { return s.tunable && s.baseline.count(param) != 0; }
	//! The value the sub-material shows: the look's, else its baseline.
	mmd::look::Value Effective(const SSubMaterial& s, const std::string& param, mmd::look::Level* at = nullptr) const;

	const mmd::look::Look& Look() const  { return m_look; }
	const mmd::look::Look& Saved() const { return m_saved; }
	//! Replaces the look (an edit, an undo, a preset) and pushes what changed to the materials.
	void SetLook(const mmd::look::Look& look);
	bool Dirty() const  { return m_look != m_saved; }
	int  Serial() const { return m_serial; }   //!< +1 on every change (the pane refreshes)
	unsigned long long MtlWriteStamp() const { return m_mtlWriteStamp; }   //!< the .mtl's stamp after our last Save

	//! Pushes the effective values that differ from what was pushed last (all when `force`).
	int  ApplyLive(bool force);
	//! Writes the sidecar and the .mtl; the look becomes the saved one.
	bool Save(QString& error);
	//! The look of the sidecar again (unsaved changes dropped).
	bool Revert(QString& error);

private:
	bool ReadSidecar(mmd::look::Look& out, QString& error) const;
	void FillAssignments(mmd::look::Look& l) const;
	bool WriteMtl(QString& error) const;

	std::string               m_cdf, m_mtlGame;
	QString                   m_name, m_folderAbs, m_mtlAbs, m_lookAbs;
	std::vector<SSubMaterial> m_subs;
	std::vector<SParamDef>    m_params;
	mmd::look::Look           m_look, m_saved;
	std::vector<mmd::look::ValueMap> m_applied;   //!< per sub-material: the values pushed last
	int                       m_serial = 0;
	int                       m_loadId = 0;
	unsigned long long        m_mtlWriteStamp = 0;
};

//! The material an MMD Model showing `cdf` draws its skins with (the skin's own material, before any per-instance clone); the
//! engine material of the .mtl's name when no such model is loaded.
IMaterial*        RenderedMaterial(const std::string& cdf);
//! The engine material of the .mtl and the editor's material object agree with the file again (after a write): the editor's
//! object re-reads it (else the Material Editor would save its older copy over it) and is not marked modified.
void              ReloadEditorMaterial(const std::string& mtlGame);
//! Reads the .mtl of `cdf` into the engine material of that name in place (IMaterialManager::LoadMaterialFromXml) and gives its
//! sub-materials to the material the skins draw with when that is another object: every MMD Model shows the file now (after the
//! material switch; the editor's own reload can miss the drawn material after a level was reopened).
void              ReloadDrawnMaterial(const std::string& cdf);

//! The renderer cvars (mmd_ShadeStrength, ...) that override a parameter of `session` for every material now.
std::vector<SCvarOverride> ActiveCvarOverrides(const CSession& session);

//! Folder of the user's presets: <project>/user/mmd_looks.
QString PresetFolder();
//! Built-in presets (name -> look): Toon (the shader defaults), Natural, Flat (no shade).
std::vector<std::pair<QString, mmd::look::Look>> BuiltinPresets();

//! One undo step of a look: the look before and after, by model (sessions outlive the pane).
class CLookUndo : public IUndoObject
{
public:
	CLookUndo(const std::string& cdf, const mmd::look::Look& before, const mmd::look::Look& after, const char* szWhat)
		: m_cdf(cdf), m_before(before), m_after(after), m_what(szWhat) {}
	virtual const char* GetDescription() override { return m_what.c_str(); }
	virtual void        Undo(bool bUndo) override;
	virtual void        Redo() override;
private:
	std::string     m_cdf;
	mmd::look::Look m_before, m_after;
	string          m_what;
};

//! Records one undoable look change of `session` (a CUndo step named szWhat): before -> the session's look now.
void RecordUndo(CSession& session, const mmd::look::Look& before, const char* szWhat);

} // namespace MmdLook
