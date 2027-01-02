#include "StdAfx.h"
#include "MmdParamDoc.h"

#include <CrySerialization/IArchive.h>
#include <CrySerialization/CryStrings.h>
#include <CrySerialization/STL.h>
#include <CrySerialization/StringList.h>
#include <CrySerialization/yasli/decorators/Range.h>

#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QDateTime>

#include <algorithm>
#include <charconv>
#include <cstring>

namespace MmdParams
{

// ---------------------------------------------------------------------------------------------
// Number format

std::string FormatFloat(float f)
{
	// Core/Json.cpp JsonWriter::FormatFloat: "0" for zero, else the shortest text that reads back as the same float
	if (!(f == f))
		return "null";
	if (f == 0.0f)
		return "0";
	char buf[64];
	const auto r = std::to_chars(buf, buf + sizeof(buf), f);
	return std::string(buf, r.ptr);
}

namespace
{

std::string JsonQuote(const std::string& s)
{
	std::string out = "\"";
	for (unsigned char c : s)
	{
		if (c == '"' || c == '\\')
		{
			out.push_back('\\');
			out.push_back(char(c));
		}
		else if (c < 0x20)
		{
			char b[8];
			cry_sprintf(b, "\\u%04x", c);
			out += b;
		}
		else
			out.push_back(char(c));   // UTF-8 bytes pass through, as the converter writes them
	}
	return out + "\"";
}

void AppendUtf8(std::string& out, unsigned cp)
{
	if (cp < 0x80)
		out.push_back(char(cp));
	else if (cp < 0x800)
	{
		out.push_back(char(0xC0 | (cp >> 6)));
		out.push_back(char(0x80 | (cp & 0x3F)));
	}
	else if (cp < 0x10000)
	{
		out.push_back(char(0xE0 | (cp >> 12)));
		out.push_back(char(0x80 | ((cp >> 6) & 0x3F)));
		out.push_back(char(0x80 | (cp & 0x3F)));
	}
	else
	{
		out.push_back(char(0xF0 | (cp >> 18)));
		out.push_back(char(0x80 | ((cp >> 12) & 0x3F)));
		out.push_back(char(0x80 | ((cp >> 6) & 0x3F)));
		out.push_back(char(0x80 | (cp & 0x3F)));
	}
}

} // namespace

// ---------------------------------------------------------------------------------------------
// CJsonSpanDoc

void CJsonSpanDoc::SkipWs(size_t& p) const
{
	while (p < m_text.size() && (m_text[p] == ' ' || m_text[p] == '\t' || m_text[p] == '\r' || m_text[p] == '\n'))
		++p;
}

bool CJsonSpanDoc::ParseString(size_t& p, std::string& out, std::string& error)
{
	// m_text[p] == '"'
	out.clear();
	for (++p; p < m_text.size(); ++p)
	{
		const char c = m_text[p];
		if (c == '"')
		{
			++p;
			return true;
		}
		if (c != '\\')
		{
			out.push_back(c);
			continue;
		}
		if (++p >= m_text.size())
			break;
		switch (m_text[p])
		{
		case '"': out.push_back('"'); break;
		case '\\': out.push_back('\\'); break;
		case '/': out.push_back('/'); break;
		case 'b': out.push_back('\b'); break;
		case 'f': out.push_back('\f'); break;
		case 'n': out.push_back('\n'); break;
		case 'r': out.push_back('\r'); break;
		case 't': out.push_back('\t'); break;
		case 'u':
		{
			auto hex4 = [&](size_t at, unsigned& v) {
				if (at + 4 > m_text.size())
					return false;
				v = 0;
				for (size_t k = at; k < at + 4; ++k)
				{
					const char h = m_text[k];
					v <<= 4;
					if (h >= '0' && h <= '9') v |= unsigned(h - '0');
					else if (h >= 'a' && h <= 'f') v |= unsigned(h - 'a' + 10);
					else if (h >= 'A' && h <= 'F') v |= unsigned(h - 'A' + 10);
					else return false;
				}
				return true;
			};
			unsigned cp = 0;
			if (!hex4(p + 1, cp))
			{
				error = "bad \\u escape";
				return false;
			}
			p += 4;
			if (cp >= 0xD800 && cp < 0xDC00 && p + 6 < m_text.size() && m_text[p + 1] == '\\' && m_text[p + 2] == 'u')
			{
				unsigned lo = 0;
				if (hex4(p + 3, lo) && lo >= 0xDC00 && lo < 0xE000)
				{
					cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
					p += 6;
				}
			}
			AppendUtf8(out, cp);
			break;
		}
		default:
			error = "bad escape";
			return false;
		}
	}
	error = "unterminated string";
	return false;
}

int CJsonSpanDoc::ParseValue(size_t& p, std::string& error, int depth)
{
	if (depth > 64)
	{
		error = "nested too deep";
		return -1;
	}
	SkipWs(p);
	if (p >= m_text.size())
	{
		error = "unexpected end";
		return -1;
	}
	const int idx = int(m_nodes.size());
	m_nodes.emplace_back();
	m_nodes[size_t(idx)].begin = p;
	const char c = m_text[p];
	if (c == '{')
	{
		m_nodes[size_t(idx)].type = EType::Object;
		++p;
		SkipWs(p);
		if (p < m_text.size() && m_text[p] == '}')
			++p;
		else
			for (;;)
			{
				SkipWs(p);
				if (p >= m_text.size() || m_text[p] != '"')
				{
					error = "object key expected";
					return -1;
				}
				std::string key;
				if (!ParseString(p, key, error))
					return -1;
				SkipWs(p);
				if (p >= m_text.size() || m_text[p] != ':')
				{
					error = "':' expected";
					return -1;
				}
				++p;
				const int child = ParseValue(p, error, depth + 1);
				if (child < 0)
					return -1;
				m_nodes[size_t(idx)].members.emplace_back(key, child);
				SkipWs(p);
				if (p < m_text.size() && m_text[p] == ',')
				{
					++p;
					continue;
				}
				if (p < m_text.size() && m_text[p] == '}')
				{
					++p;
					break;
				}
				error = "',' or '}' expected";
				return -1;
			}
	}
	else if (c == '[')
	{
		m_nodes[size_t(idx)].type = EType::Array;
		++p;
		SkipWs(p);
		if (p < m_text.size() && m_text[p] == ']')
			++p;
		else
			for (;;)
			{
				const int child = ParseValue(p, error, depth + 1);
				if (child < 0)
					return -1;
				m_nodes[size_t(idx)].items.push_back(child);
				SkipWs(p);
				if (p < m_text.size() && m_text[p] == ',')
				{
					++p;
					continue;
				}
				if (p < m_text.size() && m_text[p] == ']')
				{
					++p;
					break;
				}
				error = "',' or ']' expected";
				return -1;
			}
	}
	else if (c == '"')
	{
		m_nodes[size_t(idx)].type = EType::String;
		std::string s;
		if (!ParseString(p, s, error))
			return -1;
		m_nodes[size_t(idx)].str = s;
	}
	else if (!strncmp(m_text.c_str() + p, "true", 4))
	{
		m_nodes[size_t(idx)].type = EType::Bool;
		m_nodes[size_t(idx)].b = true;
		p += 4;
	}
	else if (!strncmp(m_text.c_str() + p, "false", 5))
	{
		m_nodes[size_t(idx)].type = EType::Bool;
		p += 5;
	}
	else if (!strncmp(m_text.c_str() + p, "null", 4))
	{
		m_nodes[size_t(idx)].type = EType::Null;
		p += 4;
	}
	else if (c == '-' || (c >= '0' && c <= '9'))
	{
		const size_t s = p;
		while (p < m_text.size() && strchr("+-0123456789.eE", m_text[p]))
			++p;
		m_nodes[size_t(idx)].type = EType::Number;
		m_nodes[size_t(idx)].str = m_text.substr(s, p - s);
	}
	else
	{
		error = std::string("unexpected character '") + c + "'";
		return -1;
	}
	m_nodes[size_t(idx)].end = p;
	return idx;
}

bool CJsonSpanDoc::Parse(const std::string& text, std::string& error)
{
	m_text = text;
	m_nodes.clear();
	size_t p = 0;
	if (m_text.size() >= 3 && (unsigned char)m_text[0] == 0xEF && (unsigned char)m_text[1] == 0xBB && (unsigned char)m_text[2] == 0xBF)
		p = 3;   // a BOM some editors add
	if (ParseValue(p, error, 0) < 0)
	{
		char b[64];
		cry_sprintf(b, " (byte %d)", int(p));
		error += b;
		m_nodes.clear();
		return false;
	}
	SkipWs(p);
	if (p != m_text.size())
	{
		error = "text after the JSON value";
		m_nodes.clear();
		return false;
	}
	return true;
}

int CJsonSpanDoc::Member(int obj, const char* key) const
{
	if (obj < 0 || m_nodes[size_t(obj)].type != EType::Object)
		return -1;
	for (const auto& m : m_nodes[size_t(obj)].members)
		if (m.first == key)
			return m.second;
	return -1;
}

float CJsonSpanDoc::Float(int node, float def) const
{
	if (node < 0 || m_nodes[size_t(node)].type != EType::Number)
		return def;
	const std::string& t = m_nodes[size_t(node)].str;
	float f = def;
	std::from_chars(t.data(), t.data() + t.size(), f);   // as the converter reads it (Core JsonReader AsFloat)
	return f;
}

std::string CJsonSpanDoc::String(int node) const
{
	return node >= 0 && m_nodes[size_t(node)].type == EType::String ? m_nodes[size_t(node)].str : std::string();
}

// ---------------------------------------------------------------------------------------------
// Descriptor tables (keys and meaning: Core/Physics.cpp PhysicsParamsJson / ApplyPhysicsParams, Core/MmdCore/Physics.h,
// CryMMD README stages 4a-4c). Ranges: soft = the slider, hard = what the converter accepts; the hard range is widened to
// the file's own value so a value is never changed by being displayed.

namespace
{

const float kBig = 1e6f;

#define F(key, label, smin, smax, hmin, hmax, flags, doc) { key, label, EFieldType::Float, smin, smax, hmin, hmax, nullptr, flags, doc }
#define I(key, label, smin, smax, hmin, hmax, flags, doc) { key, label, EFieldType::Int, smin, smax, hmin, hmax, nullptr, flags, doc }
#define B(key, label, flags, doc)                         { key, label, EFieldType::Bool, 0, 0, 0, 0, nullptr, flags, doc }
#define C(key, label, choices, flags, doc)                { key, label, EFieldType::Choice, 0, 0, 0, 0, choices, flags, doc }
#define T(key, label, flags, doc)                         { key, label, EFieldType::Text, 0, 0, 0, 0, nullptr, flags, doc }

const unsigned RO = eField_ReadOnly, ADV = eField_Advanced, ROPE = eField_Rope, PEND = eField_Pend, BOTH = eField_Rope | eField_Pend;
const char* const kSystemDoc =
	"The simulator the converter chose for this group (reason in the tooltip of the group). Switching it changes joints: edit "
	"ce.System in the file and use the MMD Model asset's \"Re-import from PMX\", which also re-bakes the dances.";
const char* const kRopeSystemDoc =
	"The simulator of this chain (the converter's choice and why: tooltip of the group). Only the simulators this chain can use are "
	"offered: rope = CryPhysics rope (not for a branching tree or a chain a rope's write-back would break), pendulum = a CryAnimation "
	"pendulum per segment, rigid-pendulum = one pendulum on the root, the chain follows it rigidly (two or more segments). Apply "
	"writes ce.System (kept by Rebuild and Re-import), rebuilds the model and bakes its dances again.";

// ropes[].ce - one-segment chains are CryAnimation pendulums, multi-segment chains CryPhysics ropes
const SFieldDesc kRope[] = {
	C("System", "Simulator", "rope|pendulum|rigid-pendulum", BOTH, kRopeSystemDoc),
	F("Gravity", "Gravity", 0, 20, 0, kBig, BOTH, "m/s^2 pulling the chain down. MMD: 9.8 x 10 units/s^2 = 7.84 m/s^2 at the model's scale."),
	F("Stiffness", "Stiffness", 0, 200, 0, kBig, BOTH,
	  "How hard the chain springs back to its rest shape (angular, 1/s^2; a pendulum gets Stiffness x rod length). Derived from "
	  "MMD's joint spring / (mass x pivot distance x length). Higher = stiffer, swings less."),
	F("Damping", "Spring Damping", 0, 50, 0, kBig, ROPE, "Damping of the spring toward the rest shape (1/s). Default: critical, 2 x sqrt(Stiffness)."),
	F("SimDamping", "Damping", 0, 20, 0, kBig, BOTH,
	  "Velocity damping (1/s): how fast a swing dies out. From MMD's body damping d: -ln(1 - d). Higher = calmer."),
	F("JointLimit", "Swing Limit", 0, 180, 0, 180, BOTH, "Degrees the chain may swing away from its rest direction (0 = no limit). From MMD's joint rotation limits."),
	F("JointLimitIncrease", "Limit Increase", 0, 90, 0, 180, ROPE | ADV, "Extra degrees of swing per segment toward the tip."),
	F("StiffnessDecay", "Stiffness Decay", 0, 10, 0, kBig, ROPE | ADV, "How the stiffness falls off toward the tip (CryPhysics rope)."),
	F("Mass", "Mass", 0, 10, 0, kBig, ROPE, "kg, the chain's MMD mass."),
	F("Thickness", "Thickness", 0, 0.05f, 0, 1, BOTH, "m: collision radius of the chain (rope thickness / pendulum capsule)."),
	F("MaxTimestep", "Max Time Step", 0.001f, 0.05f, 0.0001f, 1, ROPE | ADV, "Seconds per rope sub-step (smaller = more stable, slower)."),
	B("BodyCollisions", "Collide with Body", BOTH, "Collides with the model's own colliders (MMD collision masks)."),
	B("EnvCollisions", "Collide with World", ROPE | ADV, "Collides with the level (terrain, objects)."),
	C("Hinge", "Hinge Axis", "|Y|Z", ROPE | ADV, "Swing only about one axis of the root joint (empty = free)."),
};

// sheets[].ce.PRow - CA_PROW pendulum rows (skirts)
const SFieldDesc kPRow[] = {
	F("ConeAngle", "Swing Limit", 0, 180, 0, 180, 0, "Degrees a row's rods may swing from their rest axis (MMD joint rotation limit; closed sheets at least 60)."),
	F("JointSpring", "Spring", 0, 200, 0, kBig, 0, "m/s^2 pulling each rod back toward its rest axis (MMD spring / (mass x pivot distance))."),
	F("Damping", "Damping", 0, 50, 0, kBig, 0, "1/s on the bob velocity: how fast a swing dies out (MMD -ln(1 - d); closed sheets 3x). Raised per row to Damping Ratio."),
	F("DampingRatio", "Damping Ratio", 0, 2, 0, 10, 0,
	  "Each row's damping is at least this fraction of critical for its rod (2 x ratio x sqrt((spring + gravity) / rod length)). "
	  "Lower = more sway and wobble after a stop, higher = calmer; 0 = Damping only (skirts 0.7)."),
	B("RelativeDamping", "Damp Swing Only", 0,
	  "Damping acts on the swing about the moving rest axis, not on the skirt following the body: no drag behind fast moves. "
	  "Off = the engine's absolute damping (stronger damping then also drags the skirt behind the body)."),
	B("OneStepPerFrame", "One Step per Frame", ADV,
	  "The rows step once per display frame: the model's second character update at the same pose (mmd_ModelUpdates 1) does not "
	  "step them: less hem jitter at the frame rate, but the legs pass the skirt in a few more frames. Off (default) = a half step in each update."),
	F("Gravity", "Gravity", 0, 20, 0, kBig, 0, "m/s^2."),
	F("Mass", "Mass", 0, 10, 0, kBig, 0, "Row bob mass."),
	B("HalfCone", "No Swing into Body", 0, "A rod may not swing toward the body past its rest plane (keeps the skirt out of the legs)."),
	B("LastRowFullCone", "Free Hem", 0, "The lowest row (the hem) keeps a full cone, so it can hang off a raised knee."),
	B("TranslationalRows", "Push Out of Legs", 0, "Before every row, a translational row moves its pivots out of the row's proxies (no row starts inside a leg)."),
	F("CapsuleRadius", "Rod Radius", 0, 0.05f, 0, 1, ADV, "m: collision capsule around each rod (decreases 2 mm per row)."),
	F("Stretch", "Stretch", 0, 1, 0, kBig, ADV, "How far a rod may stretch (engine ROW_Stretch)."),
	I("RelaxLoops", "Relax Loops", 0, 10, 0, 100, ADV, "Relaxation passes after each step (keeps neighbour rods together)."),
	I("FPS", "Rate (file)", 10, 255, 1, 1000, ADV, "Row update rate written to the .cdf. The MMD Model component steps every row on every update (255) anyway."),
	F("MaxVelocity", "Max Speed", 0, 20, 0, kBig, ADV, "m/s cap of the bob speed."),
	F("TranslationalMargin", "Push Margin", 0, 0.01f, 0, 1, ADV, "m added to the translational row's radius."),
	B("RopeColliders", "Belts Lie on It", ADV, "The sheet's MMD bodies a hanging rope collides with become proxies on the sheet joints (belts lie on the cape)."),
};

// sheets[].ce.PRow.Runs[] - open strips (cape)
const SFieldDesc kRun[] = {
	T("System", "Simulator", RO, kSystemDoc),
	T("From", "From Column", RO, "PMX bone of the first column's root."),
	T("To", "To Column", RO, "PMX bone of the last column's root."),
	F("AnimFollow", "Follow Animation", 0, 1, -1, 1, 0,
	  "Cloth runs: how strongly the run's free particles are pulled to their animated shape (0 = free cloth, < 0 = the sheet's "
	  "Cloth > Follow Animation)."),
	I("PinRows", "Pinned Rows", 0, 10, 0, 100, 0, "Cloth runs: the run's top rows that follow the skinning exactly (they carry what hangs on them)."),
	C("Clamp", "Swing Shape", "cone|hinge|halfcone|halfout", 0, "Row runs: cone = any direction, hinge = front / back only, halfcone = not into the body, halfout = not past the rest plane outward."),
	F("ConeAngle", "Swing Limit", 0, 180, 0, 180, 0, "Row runs: degrees."),
	F("JointSpring", "Spring", 0, 200, 0, kBig, 0, "Row runs: m/s^2 toward the rest axis."),
	F("Damping", "Damping", 0, 50, 0, kBig, 0, "Row runs: 1/s."),
	F("RestDroop", "Rest Droop", -90, 90, -180, 180, 0, "Row runs: degrees the rest axis is turned down."),
};

// sheets[].ce.PRow.RowProxies - the rows' own leg / arm proxies (generated; Proxies[] itself is not edited here)
const SFieldDesc kRowProxies[] = {
	B("Enabled", "Enabled", 0, "Mesh-fitted leg (and, for open strips, arm) proxies replace MMD's colliders in the rows."),
	F("PadFront", "Pad Front", 0, 0.05f, -1, 1, 0, "m added in front of the thigh (Upper / Lower segments)."),
	F("PadBack", "Pad Back", 0, 0.05f, -1, 1, 0, "m added behind the thigh."),
	F("PadOuter", "Pad Outside", 0, 0.05f, -1, 1, 0, "m added on the outside of the thigh."),
	F("PadInner", "Pad Inside", 0, 0.05f, -1, 1, 0, "m added between the legs (the thighs touch at the top: keep 0)."),
	F("PadKnee", "Pad Knee", 0, 0.05f, -1, 1, 0, "m added to the knee sphere."),
	F("ArmPadUp", "Arm Pad Up", 0, 0.05f, -1, 1, 0, "Open strips: m added above the arm lozenges."),
	F("ArmPadSide", "Arm Pad Side", 0, 0.05f, -1, 1, 0, "Open strips: m added in front of / behind the arm lozenges."),
	F("BustPad", "Bust Pad", -1, 0.05f, -1, 1, ADV, "Open strips with cloth: m of a breast proxy for the cloth (< 0 = none, the default)."),
};

// sheets[].ce.VCloth
const SFieldDesc kVCloth[] = {
	F("animFollow", "Follow Animation", 0, 1, 0, 1, 0, "How strongly free particles are pulled toward their animated (skinned) shape: 0 = free cloth."),
	F("pinThreshold", "Pin Threshold", 0, 1, 0, 1, 0, "A vertex whose weight outside the sheet is at least this is pinned to the skinning (1 = as weighted)."),
	F("pullStiffness", "Pull Stiffness", 0, 2, 0, 100, 0, "Pull toward the animated shape per substep (with Follow Animation). Above 1 it overshoots."),
	F("gravityFactor", "Gravity", 0, 0.3f, 0, 10, 0, "VCloth gravity factor: 0.1 = 9.8 m/s^2 (MMD 7.84 -> 0.08)."),
	F("stretchStiffness", "Stretch Stiffness", 0, 1, 0, 1, 0, "Resistance to stretching (1 = rigid edges)."),
	F("shearStiffness", "Shear Stiffness", 0, 1, 0, 1, 0, "Resistance to shearing."),
	F("bendStiffness", "Bend Stiffness", 0, 1, 0, 1, 0, "Resistance to folding."),
	F("friction", "Friction", 0, 0.2f, 0, 1, 0, "Velocity loss per substep: v *= 1 - friction (MMD damping d: 1 - (1 - d)^timeStep)."),
	F("rigidDamping", "Rigid Damping", 0, 1, 0, 1, ADV, "Damps the cloth's motion relative to the character."),
	F("maxAnimDistance", "Max Distance from Animation", 0, 0.5f, 0, kBig, ADV, "m a particle may move from its animated place (0 = no limit)."),
	F("bendStiffnessByTrianglesAngle", "Bend by Angle", 0, 1, 0, 1, ADV, "Bending resistance by the angle between triangles."),
	F("timeStep", "Time Step", 0.001f, 0.02f, 0.0001f, 1, ADV, "Seconds per cloth substep (0.007, the engine default, turned the skirt's pleats NaN)."),
	I("timeStepMax", "Max Substeps", 1, 100, 1, 1000, ADV, "Substeps per frame at most."),
	I("numIterations", "Iterations", 1, 20, 1, 1000, ADV, "Constraint iterations per substep."),
	I("collideEveryNthStep", "Collide Every N Steps", 1, 10, 1, 100, ADV, "Collision test every N-th substep."),
	F("collisionMultipleShiftFactor", "Two-Contact Shift", 0, 1, 0, 1, ADV, "How far two simultaneous contacts are resolved (legs together); 0 leaves them inside."),
	F("simWeld", "Weld Distance", 0, 0.01f, 0, 1, ADV, "m: simulation vertices closer than this are merged."),
	B("wrapOuterLayers", "Wrap Outer Layers", ADV, "A piece lying over another piece of the sheet wraps onto it instead of being simulated (keep on)."),
	C("simMesh", "Simulated Mesh", "cage|render", ADV, "Closed sheets: cage = a smooth grid the render mesh wraps onto, render = the welded render triangles."),
	I("cageColumns", "Cage Columns", 8, 64, 3, 1000, ADV, "Closed sheets with a cage: columns around the ring."),
	F("cageRowSpacing", "Cage Row Spacing", 0.01f, 0.1f, 0.001f, 10, ADV, "m between cage rows."),
	F("cageSurface", "Cage Surface", 0, 1, 0, 1, ADV, "Radius quantile per cell (near the pleat valleys)."),
	B("nearestNeighborDistanceConstraints", "Distance Constraints", ADV, "Engine nearest-neighbour distance constraints."),
	F("nndcAllowedExtension", "Allowed Extension", 0, 1, 0, kBig, ADV, "Distance constraints: allowed stretch."),
	F("nndcMaximumShiftFactor", "Max Shift", 0, 1, 0, kBig, ADV, "Distance constraints: correction per step."),
};

// sheets[].ce.Grid - CryPhysics rope strands (System grid)
const SFieldDesc kGrid[] = {
	F("Stiffness", "Stiffness", 0, 1000, 0, kBig, 0, "Strand stiffness."),
	F("Damping", "Damping", 0, 50, 0, kBig, 0, "1/s."),
	F("MaxStretch", "Max Stretch", 0, 0.2f, 0, kBig, 0, "Allowed stretch (0.1 with stiffness 500 exploded)."),
	F("Thickness", "Thickness", 0, 0.05f, 0, 1, 0, "m."),
	F("Friction", "Friction", 0, 1, 0, kBig, ADV, ""),
	F("StiffnessNorm", "Stiffness Normal", 0, 1000, 0, kBig, ADV, ""),
	F("StiffnessTang", "Stiffness Tangent", 0, 1000, 0, kBig, ADV, ""),
	F("StiffnessAnim", "Stiffness to Animation", 0, 1000, 0, kBig, ADV, ""),
	F("StiffnessDecayAnim", "Stiffness Decay", 0, 10, 0, kBig, ADV, ""),
	F("DampingAnim", "Damping to Animation", 0, 50, 0, kBig, ADV, ""),
	F("MaxDistAnim", "Max Distance from Animation", 0, 1, 0, kBig, ADV, ""),
	F("MaxTimestep", "Max Time Step", 0.001f, 0.05f, 0.0001f, 1, ADV, ""),
	I("MaxIters", "Iterations", 1, 100, 1, 10000, ADV, ""),
	B("EnvCollisions", "Collide with World", ADV, "Needed for the body proxies to be seen."),
	B("BodyCollisions", "Collide with Body", ADV, ""),
};

// sheets[].ce.Drape - cape drape pre-bake (default off)
const SFieldDesc kDrape[] = {
	B("Enabled", "Enabled", 0, "Settle the cloth under gravity at conversion and start from that shape (off by default - not clearly better on the models tried)."),
	C("Regions", "Regions", "mantle|all", 0, "mantle = the hinge runs below their pinned rows; all = the whole cloth part."),
	C("Pose", "Pose", "armsdown|bind", 0, "Reference pose of the settle."),
	F("ArmsDownDeg", "Arms Down", 0, 90, 0, 180, 0, "Degrees the arms are lowered for the armsdown pose."),
	F("Gravity", "Gravity", 0, 20, 0, kBig, ADV, "m/s^2 of the settle."),
	F("Seconds", "Settle Time", 0, 10, 0, kBig, ADV, "Seconds simulated."),
	F("Substep", "Substep", 0.0005f, 0.01f, 0.00001f, 1, ADV, "Seconds per settle step."),
	F("BendCompliance", "Bend Compliance", 0, 1, 0, kBig, ADV, ""),
	F("SelfThickness", "Self Thickness", 0, 0.05f, 0, 1, ADV, "m."),
	F("Margin", "Margin", 0, 0.02f, 0, 1, ADV, "m."),
	F("EdgeWeight", "Edge Weight", 0, 1000, 0, kBig, ADV, ""),
	B("StretchOnly", "Stretch Only", ADV, ""),
	B("KeepPinRows", "Keep Pinned Rows", ADV, ""),
};

// jiggle.ce
const SFieldDesc kJiggle[] = {
	B("Enabled", "Enabled", 0, "Off = no jiggle attachments."),
	C("System", "Simulator", "pendulum|spring|off", 0, "pendulum = swings (PA_*), spring = moves inside an ellipsoid (SA_*), off = none."),
	C("Clamp", "Swing Shape", "hinge|cone|halfcone", 0, "Pendulum: hinge = in the vertical plane through the bone, cone = any direction, halfcone = never below the rest axis."),
	F("FrequencyHz", "Frequency", 0.5f, 20, 0.01f, kBig, 0, "Hz: how fast it bounces (stiffness (2 pi f)^2)."),
	F("DampingRatio", "Damping Ratio", 0, 1, 0, kBig, 0, "0 = bounces for ever, 1 = no bounce (critical)."),
	F("MaxAngle", "Max Angle", 0, 90, 0, 180, 0, "Pendulum: degrees it may swing at most. Larger = more visible motion."),
	F("Gravity", "Gravity", 0, 20, 0, kBig, ADV, "m/s^2. 0 keeps the rest pose exactly the animated pose."),
	F("SpringRadius", "Spring Radius", 0, 0.02f, 0, 1, ADV, "Spring: horizontal radius of the ellipsoid (m)."),
	F("SpringScaleUp", "Spring Scale Up", 0, 10, 0, kBig, ADV, "Spring: vertical semi-axis upward = radius x this."),
	F("SpringScaleDown", "Spring Scale Down", 0, 10, 0, kBig, ADV, "Spring: vertical semi-axis downward = radius x this."),
};

const SFieldDesc kRopeSystemFixed = T("System", "Simulator", RO, kRopeSystemDoc);
const SFieldDesc kEnabled = B("enabled", "Enabled", 0, "Off: this group follows the animation (not simulated).");
const SFieldDesc kCollider = B("enabled", "", 0, "Off: this MMD body is not a collider for anything.");

#undef F
#undef I
#undef B
#undef C
#undef T

std::string Pretty(const std::string& key)
{
	std::string s = key;
	std::replace(s.begin(), s.end(), '_', ' ');
	return s;
}

} // namespace

// ---------------------------------------------------------------------------------------------
// SField

bool SField::Dirty() const
{
	if (missing && force)
		return true;   // a converter default to write (reset)
	switch (desc->type)
	{
	case EFieldType::Float: return memcmp(&f, &f0, sizeof(float)) != 0;
	case EFieldType::Int: return i != i0;
	case EFieldType::Bool: return b != b0;
	default: return s != s0;
	}
}

std::string SField::Token() const
{
	switch (desc->type)
	{
	case EFieldType::Float: return FormatFloat(f);
	case EFieldType::Int: return std::to_string(i);
	case EFieldType::Bool: return b ? "true" : "false";
	default: return JsonQuote(s);
	}
}

void SField::SetFrom(const SField& o)
{
	f = o.f0;
	i = o.i0;
	b = o.b0;
	s = o.s0;
}

void SField::Serialize(Serialization::IArchive& ar)
{
	const bool        ro = (desc->flags & eField_ReadOnly) != 0;
	const std::string lab = (ro ? "!" : "") + label;
	switch (desc->type)
	{
	case EFieldType::Float:
	{
		const float hmin = std::min(desc->hardMin, f), hmax = std::max(desc->hardMax, f);
		const float smin = std::max(hmin, std::min(desc->softMin, f)), smax = std::min(hmax, std::max(desc->softMax, f));
		const float step = (smax - smin) > 0.0f ? (smax - smin) / 100.0f : 0.01f;
		ar(yasli::Range(f, hmin, hmax, smin, smax, step), name.c_str(), lab.c_str());
		break;
	}
	case EFieldType::Int:
	{
		const int hmin = std::min(int(desc->hardMin), i), hmax = std::max(int(desc->hardMax), i);
		const int smin = std::max(hmin, std::min(int(desc->softMin), i)), smax = std::min(hmax, std::max(int(desc->softMax), i));
		ar(yasli::Range(i, hmin, hmax, smin, smax, 1), name.c_str(), lab.c_str());
		break;
	}
	case EFieldType::Bool:
		ar(b, name.c_str(), lab.c_str());
		break;
	case EFieldType::Choice:
	{
		Serialization::StringList list;
		const std::string         all = !choices.empty() ? choices : desc->choices ? desc->choices : "";
		size_t                    p = 0;
		for (;;)
		{
			const size_t bar = all.find('|', p);
			const std::string c = all.substr(p, bar == std::string::npos ? std::string::npos : bar - p);
			list.push_back(c.empty() ? "(none)" : c.c_str());
			if (bar == std::string::npos)
				break;
			p = bar + 1;
		}
		const std::string shown = s.empty() ? "(none)" : s;
		int               index = list.find(shown.c_str());
		if (index < 0)
		{
			list.push_back(shown.c_str());   // a value the table does not list: shown as it is
			index = int(list.size()) - 1;
		}
		Serialization::StringListValue v(list, index);
		ar(v, name.c_str(), lab.c_str());
		if (ar.isInput() && !ro)
		{
			const std::string picked = v.c_str();
			s = picked == "(none)" ? std::string() : picked;
		}
		break;
	}
	case EFieldType::Text:
	{
		string v = s.c_str();   // CryString: what the archives serialize
		ar(v, name.c_str(), ("!" + label).c_str());
		break;
	}
	}
	if (desc->doc && desc->doc[0])
		ar.doc(desc->doc);
}

// ---------------------------------------------------------------------------------------------
// SBlock

void SBlock::Serialize(Serialization::IArchive& ar)
{
	for (SField& f : fields)
		f.Serialize(ar);
	for (auto& c : children)
	{
		ar(*c, c->name.c_str(), c->label.c_str());
		if (!c->doc.empty())
			ar.doc(c->doc.c_str());
	}
}

// ---------------------------------------------------------------------------------------------
// CParamDoc

unsigned long long CParamDoc::FileStamp(const std::string& absPath)
{
	const QFileInfo fi(QString::fromUtf8(absPath.c_str()));
	if (!fi.exists())
		return 0;
	return (unsigned long long)fi.lastModified().toMSecsSinceEpoch() * 1000003ull + (unsigned long long)fi.size();
}

bool CParamDoc::Load(const std::string& absPath, std::string& error)
{
	m_root.reset();
	m_path = absPath;
	QFile file(QString::fromUtf8(absPath.c_str()));
	if (!file.open(QIODevice::ReadOnly))
	{
		error = "cannot read " + absPath;
		return false;
	}
	const QByteArray bytes = file.readAll();
	file.close();
	m_stamp = FileStamp(absPath);
	if (!m_json.Parse(std::string(bytes.constData(), size_t(bytes.size())), error))
	{
		error = absPath + ": " + error;
		return false;
	}
	if (m_json.String(m_json.Member(m_json.Root(), "schema")) != "mmd-physics-params")
	{
		error = absPath + ": not an mmd-physics-params file";
		return false;
	}
	Build();
	return true;
}

void CParamDoc::Build()
{
	m_root.reset(new SBlock());
	m_missingKeys = 0;
	m_objects.clear();
	const CJsonSpanDoc& J = m_json;
	const int           root = J.Root();
	int                 nameSeq = 0;

	auto advancedOf = [](SBlock& block) -> SBlock& {
		if (block.children.empty() || block.children.back()->name != "advanced")
		{
			std::unique_ptr<SBlock> adv(new SBlock());
			adv->name = "advanced";
			adv->label = "-Advanced";
			block.children.push_back(std::move(adv));
		}
		return *block.children.back();
	};
	auto addField = [&](SBlock& block, const SFieldDesc& d, int obj, const std::string& pathPrefix, const std::string& group,
	                    const char* labelOverride = nullptr) {
		const int node = J.Member(obj, d.key);
		if (obj >= 0 && J.Node(obj).type == CJsonSpanDoc::EType::Object)
			m_objects.emplace(pathPrefix, std::make_pair(obj, &block));
		if (node < 0)
		{
			// a key this file does not have: not shown unless AddMissing gets the converter's value for it
			m_missingKeys += obj >= 0 && J.Node(obj).type == CJsonSpanDoc::EType::Object ? 1 : 0;
			return;
		}
		const CJsonSpanDoc::EType t = J.Node(node).type;
		SField f;
		f.desc = &d;
		f.path = pathPrefix + "." + d.key;
		f.group = group;
		f.label = labelOverride ? labelOverride : d.label;
		f.name = "f" + std::to_string(nameSeq++);
		f.node = node;
		switch (d.type)
		{
		case EFieldType::Float:
			if (t != CJsonSpanDoc::EType::Number)
				return;
			f.f = f.f0 = J.Float(node);
			break;
		case EFieldType::Int:
			if (t != CJsonSpanDoc::EType::Number)
				return;
			f.i = f.i0 = int(J.Float(node));
			break;
		case EFieldType::Bool:
			if (t != CJsonSpanDoc::EType::Bool)
				return;
			f.b = f.b0 = J.Node(node).b;
			break;
		default:
			if (t != CJsonSpanDoc::EType::String)
				return;
			f.s = f.s0 = J.Node(node).str;
			break;
		}
		SBlock* target = &block;
		if (d.flags & eField_Advanced)
			target = &advancedOf(block);
		target->fields.push_back(f);
	};
	auto addTable = [&](SBlock& block, const SFieldDesc* table, size_t n, int obj, const std::string& prefix, const std::string& group,
	                    unsigned require = 0) {
		for (size_t k = 0; k < n; ++k)
			if (!require || (table[k].flags & require))
				addField(block, table[k], obj, prefix, group);
		// "Advanced" last
		auto it = std::find_if(block.children.begin(), block.children.end(), [](const std::unique_ptr<SBlock>& c) { return c->name == "advanced"; });
		if (it != block.children.end() && it + 1 != block.children.end())
		{
			std::unique_ptr<SBlock> adv = std::move(*it);
			block.children.erase(it);
			block.children.push_back(std::move(adv));
		}
	};
	auto newChild = [&](SBlock& parent, const std::string& label, const std::string& doc = std::string()) -> SBlock& {
		std::unique_ptr<SBlock> c(new SBlock());
		c->name = "b" + std::to_string(nameSeq++);
		c->label = label;
		c->doc = doc;
		parent.children.push_back(std::move(c));
		return *parent.children.back();
	};

	// ---- jiggle
	const int jiggle = J.Member(root, "jiggle");
	if (jiggle >= 0)
	{
		std::string bones;
		const int   bl = J.Member(jiggle, "bones");
		if (bl >= 0)
			for (int b : J.Node(bl).items)
				bones += (bones.empty() ? "" : ", ") + J.String(J.Member(b, "joint"));
		SBlock& blk = newChild(*m_root, "Jiggle",
		                       "Soft bounce of bones MMD leaves animated (the breast convention, or jiggle.ce.Bones)" +
		                       (bones.empty() ? std::string(": no bone found in this model.") : ": " + bones + "."));
		addTable(blk, kJiggle, CRY_ARRAY_COUNT(kJiggle), J.Member(jiggle, "ce"), "jiggle.ce", "jiggle");
	}

	// ---- ropes: by simulator, then by family label
	const int ropes = J.Member(root, "ropes");
	for (int pass = 0; pass < 2 && ropes >= 0; ++pass)
	{
		const bool  wantRope = pass == 1;
		const char* group = wantRope ? "ropes" : "pendulums";
		std::vector<std::pair<std::string, std::vector<int>>> families;
		for (int e : J.Node(ropes).items)
		{
			const bool isRope = J.String(J.Member(J.Member(e, "ce"), "System")) == "rope";
			if (isRope != wantRope || J.Member(e, "key") < 0)
				continue;
			const std::string label = J.String(J.Member(e, "label"));
			auto it = std::find_if(families.begin(), families.end(), [&](const std::pair<std::string, std::vector<int>>& f) { return f.first == label; });
			if (it == families.end())
				families.emplace_back(label, std::vector<int>{ e });
			else
				it->second.push_back(e);
		}
		if (families.empty())
			continue;
		SBlock& sec = newChild(*m_root, wantRope ? "Ropes" : "Hair and Pendulums",
		                       wantRope ? "Chains simulated as CryPhysics ropes (component switch Physics > Ropes)."
		                                : "One-segment chains and hinge chains simulated as CryAnimation pendulums: hair, ribbons, necktie, "
		                                  "stethoscope (component switch Physics > Hair and Pendulums).");
		for (const auto& fam : families)
		{
			SBlock* famBlock = &sec;
			// a family the converter switched off (locked in MMD) says so in its title
			const bool allOff = std::all_of(fam.second.begin(), fam.second.end(), [&](int e) {
				const int en = J.Member(e, "enabled");
				return en >= 0 && J.Node(en).type == CJsonSpanDoc::EType::Bool && !J.Node(en).b;
			});
			const std::string offNote = allOff ? ", off" : "";
			if (fam.second.size() > 1)
				famBlock = &newChild(sec, "-" + Pretty(fam.first) + " (" + std::to_string(fam.second.size()) + offNote + ")", "");
			for (int e : fam.second)
			{
				const std::string key = J.String(J.Member(e, "key"));
				const int         ce = J.Member(e, "ce");
				const std::string sys = J.String(J.Member(ce, "System"));
				std::string doc = "Simulator: " + sys + (sys == "rigid-pendulum" ? " (one pendulum on the root, the chain follows rigidly)"
				                                         : sys == "pendulum" ? " (CryAnimation pendulum per segment)" : " (CryPhysics rope)") + ".";
				const std::string reason = J.String(J.Member(e, "disabledReason")).empty() ? J.String(J.Member(e, "systemReason")) : J.String(J.Member(e, "disabledReason"));
				if (!reason.empty())
					doc += "\n" + reason;
				const std::string bodies = J.String(J.Member(J.Member(e, "mmd"), "bodies"));
				if (!bodies.empty())
					doc += "\nMMD bodies: " + bodies;
				SBlock& blk = newChild(*famBlock, "-" + (fam.second.size() > 1 ? Pretty(key) : Pretty(fam.first) + (allOff ? " (off)" : "")), doc);
				const std::string prefix = "ropes[" + key + "]";
				addField(blk, kEnabled, e, prefix, group);
				// the simulator row offers what this chain can use (Core/Physics.cpp ApplyPhysicsParams refuses the rest): a rope
				// not for a branching tree or a vetoed chain - the converter says so in systemRule (a file without the field offers
				// it; the converter refuses it on Apply where it does not fit); a rigid pendulum needs two segments.
				// A single choice stays a plain value.
				{
					const bool        hasRule = J.Member(e, "systemRule") >= 0;
					const std::string rule = J.String(J.Member(e, "systemRule"));
					const std::string bodiesList = J.String(J.Member(J.Member(e, "mmd"), "bodies"));
					const size_t      segs = bodiesList.empty() ? 1 : size_t(std::count(bodiesList.begin(), bodiesList.end(), ',')) + 1;
					const bool        ropeOk = !hasRule || (rule != "branching-tree" && rule != "rope-veto");
					std::string       choices;
					if (ropeOk)
						choices = "rope";
					choices += std::string(choices.empty() ? "" : "|") + "pendulum";
					if (segs >= 2)
						choices += "|rigid-pendulum";
					addField(blk, choices.find('|') == std::string::npos ? kRopeSystemFixed : kRope[0], ce, prefix + ".ce", group);
					if (!blk.fields.empty() && blk.fields.back().path == prefix + ".ce.System")
						blk.fields.back().choices = choices;
				}
				addTable(blk, kRope + 1, CRY_ARRAY_COUNT(kRope) - 1, ce, prefix + ".ce", group, sys == "rope" ? unsigned(eField_Rope) : unsigned(eField_Pend));
			}
		}
	}

	// ---- sheets
	const int sheets = J.Member(root, "sheets");
	if (sheets >= 0)
		for (int e : J.Node(sheets).items)
		{
			const std::string key = J.String(J.Member(e, "key"));
			if (key.empty())
				continue;
			const int         ce = J.Member(e, "ce");
			const std::string sys = J.String(J.Member(ce, "System"));
			const int         prow = J.Member(ce, "PRow");
			const int         runs = J.Member(prow, "Runs");
			bool              anyClothRun = false, anyRowRun = false;
			if (runs >= 0)
				for (int r : J.Node(runs).items)
					(J.String(J.Member(r, "System")) == "vcloth" ? anyClothRun : anyRowRun) = true;
			const bool        rowsUsed = sys == "prow" && (runs < 0 || J.Node(runs).items.empty() || anyRowRun);
			const bool        clothUsed = sys == "vcloth" || (sys == "prow" && anyClothRun);
			const std::string what = clothUsed && rowsUsed ? "rows + cloth" : clothUsed ? "cloth" : rowsUsed ? "rows" : sys == "grid" ? "rope grid" : sys;
			const std::string group = "sheet:" + key;
			// title from the key (the label of a merged strip lists every MMD part: "Cape_frontA+Cape_frontB+...")
			std::string doc = "Simulator: " + sys + (anyClothRun ? " with cloth runs" : "") +
			                  ". Switching it: edit ce.System in the file, then Re-import from PMX (re-bakes the dances).";
			if (!J.String(J.Member(e, "systemReason")).empty())
				doc += "\n" + J.String(J.Member(e, "systemReason"));
			if (!J.String(J.Member(e, "label")).empty() && J.String(J.Member(e, "label")) != key)
				doc += "\nMMD parts: " + J.String(J.Member(e, "label"));
			SBlock& blk = newChild(*m_root, Pretty(key) + " (" + what + ")", doc);
			const std::string prefix = "sheets[" + key + "]";
			addField(blk, kEnabled, e, prefix, group);
			if (clothUsed)
				addTable(newChild(blk, "Cloth (VCloth)", "The sheet's VCloth parameters (ce.VCloth)."), kVCloth, CRY_ARRAY_COUNT(kVCloth),
				         J.Member(ce, "VCloth"), prefix + ".ce.VCloth", group);
			if (rowsUsed)
				addTable(newChild(blk, "Rows", "CA_PROW pendulum rows (ce.PRow)."), kPRow, CRY_ARRAY_COUNT(kPRow), prow, prefix + ".ce.PRow", group);
			if (runs >= 0 && !J.Node(runs).items.empty())
			{
				SBlock& rb = newChild(blk, "-Runs (" + std::to_string(J.Node(runs).items.size()) + ")",
				                      "The strip's columns in runs of equal MMD joint kind; each run is simulated by its System.");
				for (int r : J.Node(runs).items)
				{
					const std::string rn = J.String(J.Member(r, "Name"));
					const std::string rs = J.String(J.Member(r, "System"));
					SBlock& run = newChild(rb, "-" + rn + (rs == "vcloth" ? " (cloth)" : " (rows)"),
					                       "Columns from " + J.String(J.Member(r, "From")) + " to " + J.String(J.Member(r, "To")) + ". " +
					                       (rs == "vcloth" ? "Cloth run: Follow Animation and Pinned Rows apply; the swing values are for rows."
					                                       : "Row run: the swing values apply."));
					for (size_t k = 0; k < CRY_ARRAY_COUNT(kRun); ++k)
						if (!(kRun[k].flags & eField_ReadOnly))
							addField(run, kRun[k], r, prefix + ".ce.PRow.Runs[" + rn + "]", group);
				}
			}
			if (sys == "prow" && J.Member(prow, "RowProxies") >= 0)
				addTable(newChild(blk, "-Row Proxies", "The rows' own mesh-fitted leg / arm proxies (generated by the converter)."), kRowProxies,
				         CRY_ARRAY_COUNT(kRowProxies), J.Member(prow, "RowProxies"), prefix + ".ce.PRow.RowProxies", group);
			if (sys == "grid")
				addTable(newChild(blk, "Grid", "CryPhysics rope strands (ce.Grid)."), kGrid, CRY_ARRAY_COUNT(kGrid), J.Member(ce, "Grid"),
				         prefix + ".ce.Grid", group);
			if (J.Member(ce, "Drape") >= 0)
				addTable(newChild(blk, "-Drape Pre-bake", "Settle the cloth at conversion."), kDrape, CRY_ARRAY_COUNT(kDrape),
				         J.Member(ce, "Drape"), prefix + ".ce.Drape", group);
		}

	// ---- colliders
	const int colliders = J.Member(root, "colliders");
	if (colliders >= 0 && !J.Node(colliders).items.empty())
	{
		SBlock& blk = newChild(*m_root, "-Colliders (" + std::to_string(J.Node(colliders).items.size()) + ")",
		                       "The model's MMD bodies that hair, ropes, sheets and cloth collide with (PMX names).");
		for (int e : J.Node(colliders).items)
		{
			const std::string body = J.String(J.Member(e, "body"));
			addField(blk, kCollider, e, "colliders[" + body + "]", "colliders", body.c_str());
		}
	}
}

void CParamDoc::Serialize(Serialization::IArchive& ar)
{
	if (m_root)
		m_root->Serialize(ar);
}

namespace
{
template<class TBlock, class TField, class TOut>
void CollectFields(TBlock& b, std::vector<TOut>& out)
{
	for (TField& f : b.fields)
		out.push_back(&f);
	for (auto& c : b.children)
		CollectFields<TBlock, TField, TOut>(*c, out);
}
}

std::vector<SField*> CParamDoc::Fields()
{
	std::vector<SField*> out;
	if (m_root)
		CollectFields<SBlock, SField, SField*>(*m_root, out);
	return out;
}

std::vector<const SField*> CParamDoc::Fields() const
{
	std::vector<const SField*> out;
	if (m_root)
		CollectFields<const SBlock, const SField, const SField*>(*m_root, out);
	return out;
}

SField* CParamDoc::Find(const std::string& path)
{
	for (SField* f : Fields())
		if (f->path == path)
			return f;
	return nullptr;
}

int CParamDoc::DirtyCount() const
{
	int n = 0;
	for (const SField* f : Fields())
		n += f->Dirty() ? 1 : 0;
	return n;
}

std::vector<std::pair<std::string, std::string>> CParamDoc::Groups() const
{
	std::vector<std::pair<std::string, std::string>> out;
	for (const SField* f : Fields())
		if (std::none_of(out.begin(), out.end(), [&](const std::pair<std::string, std::string>& g) { return g.first == f->group; }))
		{
			std::string label = f->group;
			if (label == "jiggle") label = "Jiggle";
			else if (label == "pendulums") label = "Hair and Pendulums";
			else if (label == "ropes") label = "Ropes";
			else if (label == "colliders") label = "Colliders";
			else if (!label.compare(0, 6, "sheet:")) label = Pretty(label.substr(6));
			out.emplace_back(f->group, label);
		}
	return out;
}

int CParamDoc::AddMissing(const CParamDoc& defaults)
{
	if (!m_root)
		return 0;
	int n = 0;
	int seq = 0;
	for (const SField* d : defaults.Fields())
	{
		if (Find(d->path))
			continue;
		const size_t dot = d->path.rfind('.');
		const auto   it = dot == std::string::npos ? m_objects.end() : m_objects.find(d->path.substr(0, dot));
		if (it == m_objects.end() || m_json.Member(it->second.first, d->desc->key) >= 0)
			continue;
		SField f = *d;
		f.node = -1;
		f.missing = true;
		f.force = false;
		f.label = d->label + " (default)";
		f.name = "m" + std::to_string(seq++);
		SBlock* target = it->second.second;
		if (d->desc->flags & eField_Advanced)
		{
			auto adv = std::find_if(target->children.begin(), target->children.end(), [](const std::unique_ptr<SBlock>& c) { return c->name == "advanced"; });
			if (adv == target->children.end())
			{
				std::unique_ptr<SBlock> a(new SBlock());
				a->name = "advanced";
				a->label = "-Advanced";
				target->children.push_back(std::move(a));
				adv = target->children.end() - 1;
			}
			target = adv->get();
		}
		target->fields.push_back(f);
		++n;
	}
	return n;
}

int CParamDoc::ResetTo(const CParamDoc& defaults, const std::string& group)
{
	std::map<std::string, const SField*> byPath;
	for (const SField* d : defaults.Fields())
		byPath[d->path] = d;
	int n = 0;
	for (SField* f : Fields())
	{
		if (!group.empty() && f->group != group)
			continue;
		const auto it = byPath.find(f->path);
		if (it == byPath.end() || it->second->desc->type != f->desc->type)
			continue;
		SField before = *f;
		f->SetFrom(*it->second);
		bool changed = memcmp(&before.f, &f->f, sizeof(float)) != 0 || before.i != f->i || before.b != f->b || before.s != f->s;
		if (f->missing && !f->force)
		{
			f->force = true;   // a reset writes the converter's value of a key the file does not have
			changed = true;
		}
		n += changed ? 1 : 0;
	}
	return n;
}

bool CParamDoc::Apply(int& changed, std::string& error)
{
	changed = 0;
	if (!m_root)
	{
		error = "nothing loaded";
		return false;
	}
	// the file as it is now (it may have been edited outside since it was read): the edits go into that text
	CParamDoc fresh;
	if (!fresh.Load(m_path, error))
		return false;
	struct SPatch { size_t begin, end; std::string text; };
	std::vector<SPatch> patches;
	std::string         missing;
	for (const SField* f : Fields())
	{
		if (!f->Dirty())
			continue;
		const SField* g = fresh.Find(f->path);
		if (!g && f->missing)
		{
			// a key the file does not have: inserted after the last member of its object, on a line of its own like the others
			const size_t dot = f->path.rfind('.');
			const auto   it = fresh.m_objects.find(f->path.substr(0, dot));
			if (it != fresh.m_objects.end())
			{
				const std::string&         text = fresh.m_json.Text();
				const CJsonSpanDoc::SNode& obj = fresh.m_json.Node(it->second.first);
				const std::string          entry = JsonQuote(f->desc->key) + ": " + f->Token();
				if (obj.members.empty())
					patches.push_back(SPatch{ obj.begin + 1, obj.begin + 1, entry });
				else
				{
					const CJsonSpanDoc::SNode& last = fresh.m_json.Node(obj.members.back().second);
					// indentation of the last member's line
					size_t ls = text.rfind('\n', last.begin);
					std::string indent;
					if (ls != std::string::npos && ls > obj.begin)
						for (size_t k = ls + 1; k < text.size() && (text[k] == ' ' || text[k] == '\t'); ++k)
							indent += text[k];
					const std::string sep = ls != std::string::npos && ls > obj.begin ? (text.compare(ls - 1, 1, "\r") == 0 ? ",\r\n" : ",\n") + indent : ", ";
					patches.push_back(SPatch{ last.end, last.end, sep + entry });
				}
				continue;
			}
		}
		if (!g)
		{
			missing += (missing.empty() ? "" : ", ") + f->path;
			continue;
		}
		const CJsonSpanDoc::SNode& n = fresh.m_json.Node(g->node);
		patches.push_back(SPatch{ n.begin, n.end, f->Token() });
	}
	if (!missing.empty())
	{
		error = "not in the file any more: " + missing + " (Revert to read it again)";
		return false;
	}
	if (patches.empty())
		return true;
	std::sort(patches.begin(), patches.end(), [](const SPatch& a, const SPatch& b) { return a.begin > b.begin; });
	std::string text = fresh.m_json.Text();
	for (const SPatch& p : patches)
		text.replace(p.begin, p.end - p.begin, p.text);
	// the result must still be a parameter file
	{
		CJsonSpanDoc check;
		std::string  why;
		if (!check.Parse(text, why))
		{
			error = "internal: the patched file does not parse (" + why + "); nothing written";
			return false;
		}
	}
	QSaveFile out(QString::fromUtf8(m_path.c_str()));
	if (!out.open(QIODevice::WriteOnly) || out.write(text.data(), qint64(text.size())) != qint64(text.size()) || !out.commit())
	{
		error = "cannot write " + m_path + ": " + out.errorString().toStdString();
		return false;
	}
	changed = int(patches.size());
	return Load(m_path, error);
}

} // namespace MmdParams
