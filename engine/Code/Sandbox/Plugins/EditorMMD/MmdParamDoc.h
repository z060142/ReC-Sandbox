// EditorMMD - the secondary-motion parameter file <model>.physics.json as the MMD Tool pane edits it
// (schema: Core/Physics.cpp PhysicsParamsJson).
//
// - CJsonSpanDoc parses the file and keeps the byte span of every value, so a change rewrites only the tokens of the values
//   that changed: unknown keys, key order, indentation and every other byte survive.
// - CParamDoc builds human-labelled blocks from what the file contains (ropes / pendulums by family, sheets, jiggle,
//   colliders) with one descriptor table per block kind (key, label, tooltip, slider range); keys the tables do not know are
//   not shown and not touched. It serializes into a QPropertyTree (yasli) and patches the file text on Apply.
#pragma once

#include <CrySerialization/Forward.h>

#include <map>
#include <memory>
#include <string>
#include <vector>

namespace MmdParams
{

//! A JSON document that remembers where every value is in the text.
class CJsonSpanDoc
{
public:
	enum class EType { Null, Bool, Number, String, Array, Object };
	struct SNode
	{
		EType                                    type = EType::Null;
		size_t                                   begin = 0, end = 0;   //!< the value's bytes [begin, end) in the text
		std::string                              str;                  //!< String: unescaped UTF-8; Number: the token
		bool                                     b = false;
		std::vector<std::pair<std::string, int>> members;              //!< Object: key -> node
		std::vector<int>                         items;                //!< Array: nodes
	};

	bool               Parse(const std::string& text, std::string& error);
	const std::string& Text() const              { return m_text; }
	const SNode&       Node(int i) const         { return m_nodes[size_t(i)]; }
	int                Root() const              { return m_nodes.empty() ? -1 : 0; }
	//! The member `key` of object node `obj`, -1 when absent (or `obj` is not an object).
	int                Member(int obj, const char* key) const;
	float              Float(int node, float def = 0.0f) const;
	std::string        String(int node) const;

private:
	int  ParseValue(size_t& p, std::string& error, int depth);
	bool ParseString(size_t& p, std::string& out, std::string& error);
	void SkipWs(size_t& p) const;

	std::string        m_text;
	std::vector<SNode> m_nodes;
};

enum class EFieldType { Float, Int, Bool, Choice, Text };

//! One editable key of a block kind (the descriptor tables in MmdParamDoc.cpp).
struct SFieldDesc
{
	const char* key;
	const char* label;
	EFieldType  type;
	float       softMin, softMax;     //!< slider range; the hard limits are [hardMin, hardMax] widened to the file's value
	float       hardMin, hardMax;
	const char* choices;              //!< Choice: "a|b|c"
	unsigned    flags;                //!< EFieldFlags
	const char* doc;
};

enum EFieldFlags : unsigned
{
	eField_ReadOnly = 1u << 0,        //!< shown, not editable
	eField_Advanced = 1u << 1,        //!< in the block's collapsed "Advanced" sub-block
	eField_Rope     = 1u << 2,        //!< rope entries: shown for System rope
	eField_Pend     = 1u << 3,        //!< rope entries: shown for System pendulum / rigid-pendulum
};

//! A value in the file bound to a row of the tree.
struct SField
{
	const SFieldDesc* desc = nullptr;
	std::string       path;           //!< stable id, also across files: "ropes[Necktie].ce.Stiffness"
	std::string       group;          //!< reset group id ("jiggle", "pendulums", "ropes", "sheet:Skirt", "colliders", "global")
	std::string       label;          //!< row label (desc->label, or the collider's body name)
	std::string       name;           //!< yasli row name (unique in its block)
	int               node = -1;      //!< the value's node in the parsed file
	float             f = 0, f0 = 0;
	int               i = 0, i0 = 0;
	bool              b = false, b0 = false;
	std::string       s, s0;
	std::string       choices;        //!< Choice: this row's own "a|b|c" (the simulators a group can switch to); empty = desc->choices
	bool              missing = false; //!< a converter-default key the file does not have yet (node -1; value = the default)
	bool              force = false;   //!< a missing key to write although unchanged (Reset to Converter Defaults)
	bool              Dirty() const;
	std::string       Token() const;  //!< the JSON text of the current value
	void              SetFrom(const SField& other);   //!< same path: take its value
	void              Serialize(Serialization::IArchive& ar);
};

struct SBlock
{
	std::string                         name, label, doc;
	std::vector<SField>                 fields;
	std::vector<std::unique_ptr<SBlock>> children;
	void                                Serialize(Serialization::IArchive& ar);
};

//! The file as the pane shows it.
class CParamDoc
{
public:
	//! Reads `absPath`; false with `error` when it cannot be read or is not an mmd-physics-params file.
	bool                     Load(const std::string& absPath, std::string& error);
	bool                     Loaded() const       { return m_root != nullptr; }
	const std::string&       Path() const         { return m_path; }
	unsigned long long       Stamp() const        { return m_stamp; }
	void                     Serialize(Serialization::IArchive& ar);
	int                      DirtyCount() const;
	//! Every field (tree order).
	std::vector<SField*>     Fields();
	std::vector<const SField*> Fields() const;
	SField*                  Find(const std::string& path);
	//! The reset groups the file has: id -> label, in tree order.
	std::vector<std::pair<std::string, std::string>> Groups() const;
	//! Copies the values of `defaults` into the fields of group `group` ("" = all); returns how many values changed.
	int                      ResetTo(const CParamDoc& defaults, const std::string& group);
	//! keys the descriptor tables know that the file's objects lack (a file written by an older converter).
	int                      MissingKeys() const  { return m_missingKeys; }
	//! shows those keys with the converter's values from `defaults` (same paths); they are written only when changed or reset.
	//! Returns how many rows were added.
	int                      AddMissing(const CParamDoc& defaults);
	//! Writes the dirty values into the file (re-read first, so a change made outside meanwhile is kept for every other
	//! value); on success the document is the new file with nothing dirty. `changed` = values written.
	bool                     Apply(int& changed, std::string& error);
	//! The file's modification time + size (0 when missing).
	static unsigned long long FileStamp(const std::string& absPath);

private:
	void Build();

	std::string             m_path;
	unsigned long long      m_stamp = 0;
	CJsonSpanDoc            m_json;
	std::unique_ptr<SBlock> m_root;
	int                     m_missingKeys = 0;
	std::map<std::string, std::pair<int, SBlock*>> m_objects;   //!< path prefix -> (object node, block of its rows)
};

//! Shortest text that reads back as the same float (the converter's format, Core/Json.cpp FormatFloat).
std::string FormatFloat(float f);

} // namespace MmdParams
