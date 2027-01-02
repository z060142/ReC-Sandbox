#include "MmdCore/MotionConverter.h"

#include "MmdCore/Animation.h"
#include "MmdCore/AssetMeta.h"
#include "MmdCore/CafWriter.h"
#include "MmdCore/FileIo.h"
#include "MmdCore/Json.h"
#include "MmdCore/JsonReader.h"
#include "MmdCore/Naming.h"
#include "MmdCore/Solver.h"
#include "MmdCore/Vmd.h"
#include "MmdCore/Vpd.h"

#include <functional>

#include <algorithm>
#include <functional>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <limits>

namespace mmd
{

namespace
{
constexpr int kMotionSidecarVersion = 1;
constexpr int kMotionReportVersion = 1;
constexpr int kPoseDumpVersion = 1;

class RecordingListener : public IConvertListener
{
public:
	explicit RecordingListener(IConvertListener& inner) : m_inner(inner) {}
	void OnProgress(const char* stage, std::size_t done, std::size_t total) override { m_inner.OnProgress(stage, done, total); }
	void OnDiagnostic(const Diagnostic& d) override
	{
		all.push_back(d);
		m_inner.OnDiagnostic(d);
	}
	bool IsCancelled() const override { return m_inner.IsCancelled(); }

	std::vector<Diagnostic> all;

private:
	IConvertListener& m_inner;
};

//! Compact number text for the pose dump: 12 significant digits (well below the 1e-3 / 0.05 deg
//! comparison tolerances), "0" for zero.
void AppendNumber(std::string& out, double v)
{
	if (v == 0.0 || !std::isfinite(v))
	{
		out += std::isfinite(v) ? "0" : "null";
		return;
	}
	char       buf[40];
	const auto r = std::to_chars(buf, buf + sizeof(buf), v, std::chars_format::general, 12);
	out.append(buf, r.ptr);
}

std::string ReadText(const std::string& path, bool& ok)
{
	auto b = ReadFileBytes(path);
	ok = b.Ok();
	if (!ok)
		return std::string();
	return std::string(b.Value().begin(), b.Value().end());
}

void WriteKeysTo(JsonWriter& j, const TrackReport& t, const MmdRig& rig, bool bone)
{
	j.BeginObject();
	j.Key("name").String(t.name);
	j.Key("keys").UInt(t.keys);
	j.Key("firstFrame").Int(t.firstFrame);
	j.Key("lastFrame").Int(t.lastFrame);
	if (t.duplicateFrames)
		j.Key("duplicateFramesDropped").UInt(t.duplicateFrames);
	j.Key(bone ? "leavesIdentity" : "nonZero").Bool(t.leavesIdentity);
	j.Key("match").String(NameMatchName(t.match));
	if (t.target >= 0)
	{
		j.Key("index").Int(t.target);
		j.Key("modelName").String(bone ? rig.bones[static_cast<std::size_t>(t.target)].name : rig.morphs[static_cast<std::size_t>(t.target)].name);
	}
	if (!t.note.empty())
		j.Key("note").String(t.note);
	j.EndObject();
}

std::string RelativeGamePath(const std::string& baseDirUtf8, const std::string& dirUtf8, bool& inside)
{
	std::error_code       ec;
	std::filesystem::path base = std::filesystem::weakly_canonical(std::filesystem::absolute(PathFromUtf8(baseDirUtf8), ec), ec);
	std::filesystem::path dir = std::filesystem::weakly_canonical(std::filesystem::absolute(PathFromUtf8(dirUtf8), ec), ec);
	std::filesystem::path rel = dir.lexically_relative(base);
	inside = !rel.empty() && rel.native().find(L"..") != 0;
	std::string s = PathToUtf8(rel);
	std::replace(s.begin(), s.end(), '\\', '/');
	if (s == ".")
		s.clear();
	return s;
}

std::vector<std::string> ParseBBoxIncludeList(const std::string& chrparams)
{
	std::vector<std::string> names;
	const std::size_t        a = chrparams.find("<BBoxIncludeList");
	const std::size_t        b = chrparams.find("</BBoxIncludeList>");
	if (a == std::string::npos || b == std::string::npos)
		return names;
	std::size_t o = a;
	for (;;)
	{
		o = chrparams.find("<Joint name=\"", o);
		if (o == std::string::npos || o > b)
			break;
		o += 13;
		const std::size_t e = chrparams.find('"', o);
		if (e == std::string::npos)
			break;
		names.push_back(chrparams.substr(o, e - o));
		o = e;
	}
	return names;
}
} // namespace

Expected<MmdRig> LoadRig(const std::string& modelPath, std::string* sidecarPathOut)
{
	std::error_code             ec;
	const std::filesystem::path p = PathFromUtf8(modelPath);
	std::string                 sidecar;
	if (std::filesystem::is_directory(p, ec))
	{
		std::vector<std::filesystem::path> found;
		for (const auto& e : std::filesystem::directory_iterator(p, ec))
		{
			const std::string f = PathToUtf8(e.path().filename());
			if (f.size() > 9 && f.compare(f.size() - 9, 9, ".mmd.json") == 0)
				found.push_back(e.path());
		}
		std::sort(found.begin(), found.end());
		if (found.empty())
			return Error{ "MMD-MOTION-MODEL", "no *.mmd.json sidecar in " + modelPath + " (convert the model first)" };
		if (found.size() > 1)
			return Error{ "MMD-MOTION-MODEL", "several *.mmd.json sidecars in " + modelPath + "; pass the sidecar file" };
		sidecar = PathToUtf8(found.front());
	}
	else
		sidecar = modelPath;
	bool              ok = false;
	const std::string text = ReadText(sidecar, ok);
	if (!ok)
		return Error{ "MMD-MOTION-MODEL", "cannot read the model sidecar " + sidecar };
	auto json = JsonValue::Parse(text);
	if (!json)
		return Error{ json.GetError().code, sidecar + ": " + json.GetError().message };
	if (sidecarPathOut)
		*sidecarPathOut = sidecar;
	return RigFromSidecar(json.Value());
}

RigidTransform MmdToCe(const RigidTransform& w, double s)
{
	// Position (x,y,z) -> s (-x, -z, y); rotation conjugated by the reflection: (x,y,z,w) -> (x, z, -y, w)
	// (CoordSpace::Rotation; det = -1).
	return RigidTransform(DQuat(w.r.x, w.r.z, -w.r.y, w.r.w), DVec3(-w.t.x * s, -w.t.z * s, w.t.y * s));
}

void ComputeCeJointLocals(const MmdRig& rig, const std::vector<RigidTransform>& boneLocals, const std::vector<double>& morphWeights,
                          std::vector<RigidTransform>& jointLocals)
{
	const std::size_t n = rig.joints.size();
	jointLocals.assign(n, RigidTransform());
	// Oriented joints / reparented bones (CA_PROW rows need X along the bone, grid strands hang from anchor
	// joints): the identity-frame globals G_j are composed along the PMX hierarchy, then for joint j with CE parent p
	// and bind rotations B: rel = (G_p B_p)^-1 (G_j B_j). Joint positions are unchanged.
	bool general = rig.hasOrientedJoints;
	for (std::size_t j = 1; j < n && !general; ++j)
	{
		const RigJoint& rj = rig.joints[j];
		if (rj.pmxBone >= 0 && rj.parent >= 0)
		{
			const int pb = rig.bones[static_cast<std::size_t>(rj.pmxBone)].parent;
			const int pj = rig.joints[static_cast<std::size_t>(rj.parent)].pmxBone;
			general |= !(pb == pj || (pb < 0 && rj.parent == 0));
		}
	}
	if (general)
	{
		std::vector<int> jointOfBone(rig.bones.size(), -1);
		for (std::size_t j = 0; j < n; ++j)
			if (rig.joints[j].pmxBone >= 0)
				jointOfBone[static_cast<std::size_t>(rig.joints[j].pmxBone)] = static_cast<int>(j);
		std::vector<RigidTransform> G(n), Go(n); // identity-frame globals, oriented globals
		std::vector<char> done(n, 0);
		done[0] = 1;
		std::function<void(std::size_t)> global = [&](std::size_t j) {
			if (done[j])
				return;
			const RigJoint& rj = rig.joints[j];
			if (rj.pmxBone >= 0)
			{
				const int pb = rig.bones[static_cast<std::size_t>(rj.pmxBone)].parent;
				const int pj = pb >= 0 ? jointOfBone[static_cast<std::size_t>(pb)] : 0;
				global(static_cast<std::size_t>(pj));
				G[j] = G[static_cast<std::size_t>(pj)] * MmdToCe(boneLocals[static_cast<std::size_t>(rj.pmxBone)], rig.unitScale);
			}
			else if (rj.synthetic && rj.parent >= 0)
			{
				global(static_cast<std::size_t>(rj.parent));
				const RigJoint& pj = rig.joints[static_cast<std::size_t>(rj.parent)];
				G[j] = G[static_cast<std::size_t>(rj.parent)] *
				       RigidTransform(DQuat(), DVec3(rj.cePosition.x - pj.cePosition.x, rj.cePosition.y - pj.cePosition.y, rj.cePosition.z - pj.cePosition.z));
			}
			Go[j] = RigidTransform(G[j].r * rj.ceRotation, G[j].t);
			done[j] = 1;
		};
		for (std::size_t j = 1; j < n; ++j)
		{
			const RigJoint& rj = rig.joints[j];
			if (rj.pmxMorph >= 0)
			{
				const double w = static_cast<std::size_t>(rj.pmxMorph) < morphWeights.size() ? morphWeights[static_cast<std::size_t>(rj.pmxMorph)] : 0.0;
				jointLocals[j] = RigidTransform(DQuat(), DVec3(w, 0.0, 0.0));
				continue;
			}
			if (rj.pmxBone < 0 && !rj.synthetic)
				continue;
			global(j);
			global(static_cast<std::size_t>(rj.parent));
			jointLocals[j] = Go[static_cast<std::size_t>(rj.parent)].Inverse() * Go[j];
		}
		return;
	}
	for (std::size_t j = 1; j < n; ++j)
	{
		const RigJoint& rj = rig.joints[j];
		if (rj.pmxBone >= 0)
			jointLocals[j] = MmdToCe(boneLocals[static_cast<std::size_t>(rj.pmxBone)], rig.unitScale);
		else if (rj.synthetic && rj.parent >= 0)
		{
			const RigJoint& pj = rig.joints[static_cast<std::size_t>(rj.parent)];
			jointLocals[j] = RigidTransform(DQuat(), DVec3(rj.cePosition.x - pj.cePosition.x, rj.cePosition.y - pj.cePosition.y, rj.cePosition.z - pj.cePosition.z));
		}
		else if (rj.pmxMorph >= 0)
		{
			const double w = static_cast<std::size_t>(rj.pmxMorph) < morphWeights.size() ? morphWeights[static_cast<std::size_t>(rj.pmxMorph)] : 0.0;
			jointLocals[j] = RigidTransform(DQuat(), DVec3(w, 0.0, 0.0));
		}
	}
}

std::string UpdateChrparamsAnimationList(const std::string& text, const std::string& modelAssetDir, const std::string& name,
                                         const std::string& relativePath, bool& ok)
{
	ok = false;
	std::size_t a = text.find("<AnimationList");
	if (a == std::string::npos)
	{
		const std::size_t close = text.rfind("</Params>");
		if (close == std::string::npos)
			return text;
		std::string t = text;
		t.insert(close, " <AnimationList />\n");
		return UpdateChrparamsAnimationList(t, modelAssetDir, name, relativePath, ok);
	}
	std::size_t       end;
	const std::size_t tagEnd = text.find('>', a);
	if (tagEnd == std::string::npos)
		return text;
	std::string inner;
	if (text[tagEnd - 1] == '/')
		end = tagEnd + 1;
	else
	{
		const std::size_t c = text.find("</AnimationList>", tagEnd);
		if (c == std::string::npos)
			return text;
		inner = text.substr(tagEnd + 1, c - tagEnd - 1);
		end = c + 16;
	}
	// Existing entries (name, path) in order, without #filepath.
	std::vector<std::pair<std::string, std::string>> entries;
	for (std::size_t o = 0;;)
	{
		o = inner.find("<Animation ", o);
		if (o == std::string::npos)
			break;
		const std::size_t e = inner.find('>', o);
		if (e == std::string::npos)
			break;
		const std::string tag = inner.substr(o, e - o);
		auto              attr = [&](const char* k) {
            const std::string key = std::string(k) + "=\"";
            const std::size_t p = tag.find(key);
            if (p == std::string::npos)
                return std::string();
            const std::size_t q = tag.find('"', p + key.size());
            return tag.substr(p + key.size(), q == std::string::npos ? std::string::npos : q - p - key.size());
		};
		const std::string n = attr("name"), path = attr("path");
		if (n != "#filepath" && n != name)
			entries.emplace_back(n, path);
		o = e;
	}
	entries.emplace_back(name, relativePath);
	std::string list = "<AnimationList>\n  <Animation name=\"#filepath\" path=\"" + XmlEscape(modelAssetDir) + "\"/>\n";
	for (const auto& e : entries)
		list += "  <Animation name=\"" + XmlEscape(e.first) + "\" path=\"" + XmlEscape(e.second) + "\"/>\n";
	list += " </AnimationList>";
	ok = true;
	return text.substr(0, a) + list + text.substr(end);
}

MotionResult ConvertMotion(const MotionOptions& opt, IConvertListener& callerListener)
{
	MotionResult      result;
	RecordingListener listener(callerListener);
	auto fail = [&](const Error& e) {
		listener.OnDiagnostic(Diagnostic{ Severity::Error, e.code, e.message, "" });
		result.ok = false;
		result.hasErrors = true;
		return result;
	};
	auto emit = [&](Severity s, const char* code, const std::string& msg, const std::string& where = std::string()) {
		listener.OnDiagnostic(Diagnostic{ s, code, msg, where });
	};

	// ---- inputs
	listener.OnProgress("load", 0, 2);
	std::string sidecarPath;
	auto        rigE = LoadRig(opt.model, &sidecarPath);
	if (!rigE)
		return fail(rigE.GetError());
	const MmdRig& rig = rigE.Value();
	if (rig.joints.empty())
		return fail(Error{ "MMD-MOTION-MODEL", "the sidecar has no CE joint list" });
	// a .vpd pose becomes a motion that holds the pose (Vmd.h ParseVpdAsMotion): the rest of the dance path is shared
	const bool pose = IsVpdPath(opt.inputVmd);
	auto       vmdE = pose ? LoadVpdFile(opt.inputVmd, &listener) : LoadVmdFile(opt.inputVmd, &listener);
	if (!vmdE)
		return fail(vmdE.GetError());
	const VmdMotion& vmd = vmdE.Value();
	listener.OnProgress("load", 2, 2);
	// A camera / light file (MMD saves the camera of a scene as its own VMD, model name "カメラ・照明") has no bone and no
	// morph keys: baking it would write a .caf that moves nothing. Camera VMDs are (TrackView / cinecam).
	if (vmd.bones.empty() && vmd.morphs.empty())
	{
		if (!vmd.cameras.empty())
			return fail(Error{ "MMD-VMD-CAMERA", "this is a camera motion (" + std::to_string(vmd.cameras.size()) +
			                                      " camera keys, no bone or morph keys); import it as a camera motion (mmdconv camera)" });
		if (!vmd.lights.empty())
			return fail(Error{ "MMD-VMD-LIGHT", "this is a light motion (" + std::to_string(vmd.lights.size()) +
			                                     " light keys, no bone or morph keys); import it as a light motion (mmdconv light)" });
		return fail(Error{ "MMD-VMD-EMPTY", "the VMD has no bone and no morph keys (" + std::to_string(vmd.lights.size()) +
		                                     " light, " + std::to_string(vmd.shadows.size()) + " self-shadow keys): nothing to bake" });
	}

	auto bindE = MotionBinding::Bind(vmd, rig, &listener);
	if (!bindE)
		return fail(bindE.GetError());
	const MotionBinding& bind = bindE.Value();
	const int            lastFrame = bind.LastFrame();
	result.lastFrame = lastFrame;

	std::string name = opt.name;
	if (name.empty())
	{
		name = SanitizeAscii(PathToUtf8(PathFromUtf8(opt.inputVmd).stem()));
		if (name.empty())
			name = "motion";
	}
	if (SanitizeAscii(name) != name)
		return fail(Error{ "MMD-MOTION-NAME", "--name must be ASCII [A-Za-z0-9_]: '" + name + "'" });

	// Skipped tracks are reported (spec rule 2): key count and whether they ever leave identity. A pose lists every bone of the
	// model it was saved from, so the misses are one summary line each (count + first names); the per-track lines become info.
	const Severity skipSeverityAnimated = pose ? Severity::Info : Severity::Warning;
	if (pose)
	{
		auto summary = [&](const std::vector<TrackReport>& tracks, const char* code, const char* what) {
			std::size_t n = 0;
			std::string names;
			for (const TrackReport& t : tracks)
				if (t.target < 0)
				{
					if (n < 5)
						names += (n ? ", " : "") + t.name;
					++n;
				}
			if (n)
				emit(Severity::Warning, code, std::to_string(n) + " of " + std::to_string(tracks.size()) + " pose " + what + " are not in the model (" + names +
				                                  (n > 5 ? ", ..." : "") + "); they are ignored");
		};
		summary(bind.BoneTracks(), "MMD-VPD-BONE-MISSING", "bones");
		summary(bind.MorphTracks(), "MMD-VPD-MORPH-MISSING", "morphs");
		std::size_t physicsPosed = 0;
		for (const TrackReport& t : bind.BoneTracks())
			if (t.target >= 0 && t.leavesIdentity && rig.bones[static_cast<std::size_t>(t.target)].PhysicsDriven())
				++physicsPosed;
		if (physicsPosed)
			emit(Severity::Info, "MMD-VPD-PHYSICS-BONE", std::to_string(physicsPosed) + " posed bones are physics bones; physics drives them at runtime");
	}
	for (const TrackReport& t : bind.BoneTracks())
		if (t.target < 0)
			emit(t.leavesIdentity ? skipSeverityAnimated : Severity::Info, "MMD-VMD-BONE-SKIPPED",
			     "bone track '" + t.name + "' (" + std::to_string(t.keys) + " keys, " + (t.leavesIdentity ? "animated" : "identity only") + ") has no model bone" +
			         (t.note.empty() ? std::string() : ": " + t.note));
	for (const TrackReport& t : bind.MorphTracks())
		if (t.target < 0)
			emit(t.leavesIdentity ? skipSeverityAnimated : Severity::Info, "MMD-VMD-MORPH-SKIPPED",
			     "morph track '" + t.name + "' (" + std::to_string(t.keys) + " keys, " + (t.leavesIdentity ? "non-zero" : "zero only") + ") has no model morph");
	for (const TrackReport& t : bind.IkTracks())
		if (t.target < 0)
			emit(Severity::Info, "MMD-VMD-IK-SKIPPED", "IK enable track '" + t.name + "' has no model IK bone" + (t.note.empty() ? std::string() : ": " + t.note));
	for (const TrackReport& t : bind.BoneTracks())
		if (t.target >= 0 && t.match != NameMatch::Exact)
			emit(Severity::Info, "MMD-VMD-NAME-MATCH", "bone track '" + t.name + "' matched '" + rig.bones[static_cast<std::size_t>(t.target)].name + "' (" + NameMatchName(t.match) + ")");
	for (const TrackReport& t : bind.MorphTracks())
		if (t.target >= 0 && t.match != NameMatch::Exact)
			emit(Severity::Info, "MMD-VMD-NAME-MATCH", "morph track '" + t.name + "' matched '" + rig.morphs[static_cast<std::size_t>(t.target)].name + "' (" + NameMatchName(t.match) + ")");
	std::size_t physicsOverridden = 0;
	for (const TrackReport& t : bind.BoneTracks())
		if (t.target >= 0 && rig.bones[static_cast<std::size_t>(t.target)].PhysicsDriven())
		{
			++physicsOverridden;
			emit(t.leavesIdentity ? skipSeverityAnimated : Severity::Info, "MMD-VMD-PHYSICS-BONE",
			     "bone track '" + t.name + "' drives a physics bone; its keys are ignored in this stage (physics: none)", "bone:" + std::to_string(t.target));
		}
	for (const TrackReport& t : bind.MorphTracks())
	{
		if (t.target < 0)
			continue;
		const RigMorph& m = rig.morphs[static_cast<std::size_t>(t.target)];
		if (m.type != PmxMorphType::Vertex && m.type != PmxMorphType::Group && m.type != PmxMorphType::Bone && m.type != PmxMorphType::Material &&
		    m.type != PmxMorphType::Uv && m.type != PmxMorphType::Flip) // UV frames, flip expanded like groups
			emit(t.leavesIdentity ? Severity::Warning : Severity::Info, "MMD-VMD-MORPH-TYPE",
			     "morph track '" + t.name + "' drives a " + MorphTypeName(m.type) + " morph, which has no baked form in this stage");
	}
	if (bind.NonUnitRotationKeys())
		emit(Severity::Info, "MMD-VMD-QUAT", std::to_string(bind.NonUnitRotationKeys()) + " rotation keys were not unit length and were normalised");

	// CE parent of a bone joint must be the joint of its PMX parent (or mmd_root for PMX roots).
	{
		std::vector<int> jointOfBone(rig.bones.size(), -1);
		for (std::size_t j = 0; j < rig.joints.size(); ++j)
			if (rig.joints[j].pmxBone >= 0)
				jointOfBone[static_cast<std::size_t>(rig.joints[j].pmxBone)] = static_cast<int>(j);
		for (std::size_t j = 1; j < rig.joints.size(); ++j)
		{
			const RigJoint& rj = rig.joints[j];
			if (rj.pmxBone < 0)
				continue;
			const int pb = rig.bones[static_cast<std::size_t>(rj.pmxBone)].parent;
			int       ceParent = rj.parent;
			if (ceParent > 0 && rig.joints[static_cast<std::size_t>(ceParent)].synthetic) // grid anchor between the bone and its PMX parent
				ceParent = rig.joints[static_cast<std::size_t>(ceParent)].parent;
			if (ceParent != (pb < 0 ? 0 : jointOfBone[static_cast<std::size_t>(pb)]))
				return fail(Error{ "MMD-MOTION-MODEL", "CE joint '" + rj.name + "' does not follow the PMX hierarchy; re-convert the model" });
		}
		for (int b : jointOfBone)
			if (b < 0)
				return fail(Error{ "MMD-MOTION-MODEL", "a PMX bone has no CE joint; re-convert the model" });
	}

	// ---- which CE joints get controllers
	std::vector<int> morphJointOf(rig.morphs.size(), -1);
	for (std::size_t j = 0; j < rig.joints.size(); ++j)
		if (rig.joints[j].pmxMorph >= 0)
			morphJointOf[static_cast<std::size_t>(rig.joints[j].pmxMorph)] = static_cast<int>(j);

	// ---- pose dump
	std::ofstream dump;
	const int     dumpLast = opt.dumpLast < 0 ? lastFrame : std::min(opt.dumpLast, lastFrame);
	const int     dumpStep = std::max(1, opt.dumpStep);
	if (!opt.dumpPosePath.empty())
	{
		dump.open(PathFromUtf8(opt.dumpPosePath), std::ios::binary | std::ios::trunc);
		if (!dump)
			return fail(Error{ "MMD-IO", "cannot write the pose dump " + opt.dumpPosePath });
		JsonWriter h(false);
		h.BeginObject();
		h.Key("schema").String("mmd-pose-dump");
		h.Key("version").Int(kPoseDumpVersion);
		h.Key("source").String(PathToUtf8(PathFromUtf8(opt.inputVmd).filename()));
		h.Key("model").String(rig.sourceFile);
		h.Key("space").String("mmd");
		h.Key("units").String("mmd");
		h.Key("transform").String("world (model) transform of every PMX bone after the full update (append, IK, physics stage)");
		h.Key("layout").String("bones[i] = [px, py, pz, qx, qy, qz, qw]; PMX bone order; v_world = q * v_local * conj(q) + p");
		h.Key("rotationConvention").String("Hamilton quaternion, column vectors, MMD axes as stored in PMX/VMD (left-handed, Y up), no mirroring");
		h.Key("physics").String("none");
		h.Key("frames").BeginObject().Key("first").Int(opt.dumpFirst).Key("last").Int(dumpLast).Key("step").Int(dumpStep).EndObject();
		h.Key("bones").BeginArray();
		for (std::size_t b = 0; b < rig.bones.size(); ++b)
		{
			const RigBone& rb = rig.bones[b];
			h.BeginObject().Key("index").Int(static_cast<std::int64_t>(b)).Key("name").String(rb.name).Key("parent").Int(rb.parent);
			h.Key("physicsDriven").Bool(rb.PhysicsDriven()).Key("afterPhysics").Bool(rb.AfterPhysics()).Key("ik").Bool(rb.IsIk()).EndObject();
		}
		h.EndArray();
		h.Key("morphs").BeginArray();
		for (const RigMorph& m : rig.morphs)
			h.String(m.name);
		h.EndArray();
		h.EndObject();
		dump << h.Str() << "\n";
	}

	// ---- bake
	const bool        bake = !opt.outputDir.empty();
	const std::size_t frames = static_cast<std::size_t>(lastFrame) + 1;
	const std::size_t nj = rig.joints.size();
	std::vector<std::vector<Quat>> rot(bake ? nj : 0);
	std::vector<std::vector<Vec3>> pos(bake ? nj : 0);
	for (std::size_t j = 0; bake && j < nj; ++j)
	{
		rot[j].reserve(frames);
		pos[j].reserve(frames);
	}
	std::vector<char> morphNonZero(rig.morphs.size(), 0);

	const std::vector<std::string> includeNames = [&] {
		bool              ok = false;
		const std::string cp = ReadText(PathToUtf8(PathFromUtf8(sidecarPath).parent_path() / PathFromUtf8(rig.assetName + ".chrparams")), ok);
		return ok ? ParseBBoxIncludeList(cp) : std::vector<std::string>();
	}();
	std::vector<char> inInclude(nj, 0);
	for (std::size_t j = 0; j < nj; ++j)
		for (const std::string& n : includeNames)
			if (n == rig.joints[j].name)
				inInclude[j] = 1;

	const double inf = std::numeric_limits<double>::infinity();
	DVec3        allMin(inf, inf, inf), allMax(-inf, -inf, -inf), incMin(inf, inf, inf), incMax(-inf, -inf, -inf);
	int          centre = -1;
	for (std::size_t b = 0; b < rig.bones.size(); ++b)
		if (rig.bones[b].name == "センター")
		{
			centre = static_cast<int>(b);
			break;
		}
	double centreMax = 0.0;
	DVec3  centreMin(inf, inf, inf), centreMaxV(-inf, -inf, -inf);
	struct IkStat
	{
		int    enabledFrames = 0, maxIterations = 0, framesAbove1e2 = 0;
		double maxDistance = 0.0;
	};
	std::vector<IkStat> ikStats;

	MmdSkeletonSolver           solver(rig);
	PoseInput                   input;
	std::vector<RigidTransform> locals;
	std::string                 line;
	for (int f = 0; f <= lastFrame; ++f)
	{
		if ((f & 63) == 0)
		{
			listener.OnProgress("bake", static_cast<std::size_t>(f), frames);
			if (listener.IsCancelled())
				return fail(Error{ "MMD-CANCELLED", "cancelled" });
		}
		bind.Evaluate(static_cast<double>(f), input);
		solver.Solve(input, nullptr, static_cast<double>(f));
		const std::vector<RigidTransform>& g = solver.Globals();

		if (ikStats.size() != solver.IkInfo().size())
			ikStats.resize(solver.IkInfo().size());
		for (std::size_t k = 0; k < solver.IkInfo().size(); ++k)
		{
			const IkSolveInfo& ik = solver.IkInfo()[k];
			if (!ik.enabled)
				continue;
			IkStat& s = ikStats[k];
			++s.enabledFrames;
			s.maxIterations = std::max(s.maxIterations, ik.iterations);
			s.maxDistance = std::max(s.maxDistance, ik.distance);
			if (ik.distance > 1e-2)
				++s.framesAbove1e2;
		}
		if (centre >= 0)
		{
			const DVec3 d = g[static_cast<std::size_t>(centre)].t - DVec3(rig.bones[static_cast<std::size_t>(centre)].position.x, rig.bones[static_cast<std::size_t>(centre)].position.y,
			                                                            rig.bones[static_cast<std::size_t>(centre)].position.z);
			centreMax = std::max(centreMax, d.Length());
			for (int a = 0; a < 3; ++a)
			{
				centreMin[a] = std::min(centreMin[a], d[a]);
				centreMaxV[a] = std::max(centreMaxV[a], d[a]);
			}
		}

		if (dump.is_open() && f >= opt.dumpFirst && f <= dumpLast && (f - opt.dumpFirst) % dumpStep == 0)
		{
			line.clear();
			line += "{\"frame\":" + std::to_string(f) + ",\"bones\":[";
			for (std::size_t b = 0; b < g.size(); ++b)
			{
				if (b)
					line += ',';
				line += '[';
				const double v[7] = { g[b].t.x, g[b].t.y, g[b].t.z, g[b].r.x, g[b].r.y, g[b].r.z, g[b].r.w };
				for (int k = 0; k < 7; ++k)
				{
					if (k)
						line += ',';
					AppendNumber(line, v[k]);
				}
				line += ']';
			}
			line += "],\"ik\":[";
			for (std::size_t k = 0; k < solver.IkInfo().size(); ++k)
			{
				const IkSolveInfo& ik = solver.IkInfo()[k];
				if (k)
					line += ',';
				line += "{\"bone\":" + std::to_string(ik.ikBone) + ",\"enabled\":" + (ik.enabled ? "true" : "false") + ",\"iterations\":" + std::to_string(ik.iterations) + ",\"distance\":";
				AppendNumber(line, ik.distance);
				line += '}';
			}
			line += "],\"morphs\":[";
			for (std::size_t m = 0; m < solver.MorphWeights().size(); ++m)
			{
				if (m)
					line += ',';
				AppendNumber(line, solver.MorphWeights()[m]);
			}
			line += "]}\n";
			dump << line;
		}

		if (!bake)
			continue;
		ComputeCeJointLocals(rig, solver.Locals(), solver.MorphWeights(), locals);
		// CE world positions for the bounding volume (rule 9)
		for (std::size_t j = 1; j < nj; ++j)
		{
			const RigJoint& rj = rig.joints[j];
			if (rj.pmxBone < 0)
				continue;
			const DVec3 p = MmdToCe(g[static_cast<std::size_t>(rj.pmxBone)], rig.unitScale).t;
			for (int a = 0; a < 3; ++a)
			{
				allMin[a] = std::min(allMin[a], p[a]);
				allMax[a] = std::max(allMax[a], p[a]);
				if (inInclude[j])
				{
					incMin[a] = std::min(incMin[a], p[a]);
					incMax[a] = std::max(incMax[a], p[a]);
				}
			}
		}
		for (std::size_t m = 0; m < solver.MorphWeights().size(); ++m)
			if (solver.MorphWeights()[m] != 0.0)
				morphNonZero[m] = 1;
		for (std::size_t j = 0; j < nj; ++j)
		{
			const RigidTransform& l = locals[j];
			Quat q{ static_cast<float>(l.r.x), static_cast<float>(l.r.y), static_cast<float>(l.r.z), static_cast<float>(l.r.w) };
			if (!rot[j].empty())
			{
				const Quat& p = rot[j].back();
				if (p.x * q.x + p.y * q.y + p.z * q.z + p.w * q.w < 0.0f) // keep the sign continuous (same rotation)
					q = Quat{ -q.x, -q.y, -q.z, -q.w };
			}
			else if (q.w < 0.0f)
				q = Quat{ -q.x, -q.y, -q.z, -q.w };
			rot[j].push_back(q);
			pos[j].push_back(Vec3(static_cast<float>(l.t.x), static_cast<float>(l.t.y), static_cast<float>(l.t.z)));
		}
	}
	listener.OnProgress("bake", frames, frames);
	if (dump.is_open())
	{
		dump.close();
		if (!dump)
			return fail(Error{ "MMD-IO", "writing the pose dump failed: " + opt.dumpPosePath });
		result.files.push_back(OutputFile{ PathToUtf8(std::filesystem::absolute(PathFromUtf8(opt.dumpPosePath))), "" });
	}
	if (!bake)
	{
		result.ok = true;
		return result;
	}

	// ---- hold frame (MotionOptions::holdLastFrame): every dense channel repeats its last key once more.
	const bool hold = opt.holdLastFrame && !opt.loop;
	const int  cafLast = lastFrame + (hold ? 1 : 0);
	result.cafLastFrame = cafLast;
	if (hold)
		for (std::size_t j = 0; j < nj; ++j)
		{
			if (!rot[j].empty())
				rot[j].push_back(rot[j].back());
			if (!pos[j].empty())
				pos[j].push_back(pos[j].back());
		}

	// ---- tracks
	std::vector<CafTrack> tracks;
	std::size_t           denseRot = 0, densePos = 0, constRot = 0, constPos = 0, morphControllers = 0;
	std::vector<std::string> morphJointsWritten;
	for (std::size_t j = 1; j < nj; ++j) // joint 0 (mmd_root) has no keys
	{
		const RigJoint& rj = rig.joints[j];
		if (rj.synthetic)
			continue; // rope tips and collider joints keep their default relative pose (no controller)
		CafTrack        t;
		t.controllerId = rj.controllerId;
		if (rj.pmxMorph >= 0)
		{
			const std::size_t m = static_cast<std::size_t>(rj.pmxMorph);
			if (!bind.MorphHasTrack(rj.pmxMorph) && !morphNonZero[m])
				continue; // no VMD track reaches this morph: no controller (stays at weight 0)
			t.rotation.assign(1, Quat{ 0.0f, 0.0f, 0.0f, 1.0f });
			t.position = std::move(pos[j]);
			CollapseIfConstant(t.position);
			++morphControllers;
			morphJointsWritten.push_back(rj.name);
		}
		else
		{
			t.rotation = std::move(rot[j]);
			t.position = std::move(pos[j]);
			CollapseIfConstant(t.rotation);
			CollapseIfConstant(t.position);
			(t.rotation.size() == 1 ? constRot : denseRot) += 1;
		}
		(t.position.size() == 1 ? constPos : densePos) += 1;
		tracks.push_back(std::move(t));
	}
	CafOptions co;
	co.loop = opt.loop;
	auto caf = WriteCafFile(tracks, cafLast, co);
	if (!caf)
		return fail(caf.GetError());
	result.cafBytes = caf.Value().size();

	if (auto r = CreateDirectories(opt.outputDir); !r)
		return fail(r.GetError());
	auto outPath = [&](const std::string& f) { return PathToUtf8(std::filesystem::absolute(PathFromUtf8(opt.outputDir) / PathFromUtf8(f))); };

	// game path of the animation (inside the model folder -> registered in the .chrparams)
	const std::string modelDir = PathToUtf8(PathFromUtf8(sidecarPath).parent_path());
	bool              inside = false;
	const std::string rel = RelativeGamePath(modelDir, opt.outputDir, inside);
	const bool        sameDir = rel.empty();
	const std::string relFile = (sameDir ? std::string() : rel + "/") + name + ".caf";
	const std::string gamePath = (rig.assetDir.empty() ? std::string() : rig.assetDir + "/") + relFile;
	const std::string cafFile = name + ".caf";
	{
		const std::string p = outPath(cafFile);
		if (auto r = WriteFileBytes(p, caf.Value().data(), caf.Value().size()); !r)
			return fail(r.GetError());
		const std::string meta = CryAssetXml("Animation", gamePath, { cafFile }, {}, {});
		if (auto r = WriteFileText(p + ".cryasset", meta); !r)
			return fail(r.GetError());
		result.files.push_back(OutputFile{ p, "Animation" });
	}
	bool registered = false;
	if (opt.registerInChrparams)
	{
		const std::string chrparams = PathToUtf8(PathFromUtf8(modelDir) / PathFromUtf8(rig.assetName + ".chrparams"));
		bool              ok = false;
		const std::string text = ReadText(chrparams, ok);
		if (!ok)
			emit(Severity::Warning, "MMD-MOTION-CHRPARAMS", "cannot read " + chrparams + "; the animation is not registered");
		else if (!(inside || sameDir))
			emit(Severity::Warning, "MMD-MOTION-CHRPARAMS", "the output folder is outside the model folder; the animation is not registered in the .chrparams");
		else
		{
			bool              updated = false;
			const std::string nt = UpdateChrparamsAnimationList(text, rig.assetDir, name, relFile, updated);
			if (!updated)
				emit(Severity::Warning, "MMD-MOTION-CHRPARAMS", "could not find <Params> in " + chrparams + "; the animation is not registered");
			else
			{
				if (auto r = WriteFileText(chrparams, nt); !r)
					return fail(r.GetError());
				registered = true;
				result.files.push_back(OutputFile{ chrparams, "" });
			}
		}
	}

	// ---- motion sidecar
	auto writeVec = [](JsonWriter& j, const DVec3& v) {
		const float a[3] = { static_cast<float>(v.x), static_cast<float>(v.y), static_cast<float>(v.z) };
		j.Vec(a, 3);
	};
	{
		JsonWriter j;
		j.BeginObject();
		j.Key("schema").String("mmd-motion");
		j.Key("version").Int(kMotionSidecarVersion);
		j.Key("source").BeginObject();
		j.Key("file").String(PathToUtf8(PathFromUtf8(opt.inputVmd).filename()));
		j.Key("header").String(vmd.header);
		j.Key("modelName").String(vmd.modelName);
		j.EndObject();
		j.Key("model").BeginObject();
		j.Key("assetName").String(rig.assetName);
		j.Key("sidecar").String(PathToUtf8(PathFromUtf8(sidecarPath).filename()));
		j.Key("pmx").String(rig.sourceFile);
		j.EndObject();
		j.Key("name").String(name);
		j.Key("kind").String(pose ? "pose" : "motion");
		j.Key("caf").String(cafFile);
		j.Key("gamePath").String(gamePath);
		j.Key("registeredInChrparams").Bool(registered);
		j.Key("fps").Int(30);
		j.Key("frameCount").Int(lastFrame + 1);
		j.Key("lastFrame").Int(lastFrame);
		j.Key("cafLastFrame").Int(cafLast);
		j.Key("holdFrame").Bool(hold);
		j.Key("loop").Bool(opt.loop);
		j.Key("audioOffsetFrames").Null();
		j.Key("physics").String("none");
		j.Key("unitScale").Float(rig.unitScale);

		j.Key("boneTracks").BeginObject();
		j.Key("matched").BeginArray();
		for (const TrackReport& t : bind.BoneTracks())
			if (t.target >= 0)
				WriteKeysTo(j, t, rig, true);
		j.EndArray();
		j.Key("skipped").BeginArray();
		for (const TrackReport& t : bind.BoneTracks())
			if (t.target < 0)
				WriteKeysTo(j, t, rig, true);
		j.EndArray();
		j.EndObject();
		j.Key("morphTracks").BeginObject();
		j.Key("matched").BeginArray();
		for (const TrackReport& t : bind.MorphTracks())
			if (t.target >= 0)
				WriteKeysTo(j, t, rig, false);
		j.EndArray();
		j.Key("skipped").BeginArray();
		for (const TrackReport& t : bind.MorphTracks())
			if (t.target < 0)
				WriteKeysTo(j, t, rig, false);
		j.EndArray();
		j.EndObject();

		j.Key("ikEnable").BeginArray();
		for (const auto& tl : bind.IkTimelines())
		{
			j.BeginObject();
			j.Key("bone").Int(tl.first);
			j.Key("name").String(rig.bones[static_cast<std::size_t>(tl.first)].name);
			j.Key("keys").BeginArray();
			for (const IkKey& k : tl.second)
				j.BeginObject().Key("frame").Int(k.frame).Key("enabled").Bool(k.enabled).EndObject();
			j.EndArray();
			j.EndObject();
		}
		j.EndArray();
		j.Key("ikEnableSkipped").BeginArray();
		for (const TrackReport& t : bind.IkTracks())
			if (t.target < 0)
				j.String(t.name);
		j.EndArray();

		j.Key("centreTravel");
		if (centre >= 0)
		{
			j.BeginObject();
			j.Key("bone").String(rig.bones[static_cast<std::size_t>(centre)].name);
			j.Key("maxDistanceMmd").Float(centreMax);
			j.Key("maxDistanceMetres").Float(centreMax * rig.unitScale);
			j.Key("minOffsetMmd"); writeVec(j, centreMin);
			j.Key("maxOffsetMmd"); writeVec(j, centreMaxV);
			j.EndObject();
		}
		else
			j.Null();

		j.Key("boundingBox").BeginObject();
		j.Key("space").String("CE model space, metres, joint positions over all frames");
		j.Key("allBoneJoints").BeginObject().Key("min"); writeVec(j, allMin); j.Key("max"); writeVec(j, allMax); j.EndObject();
		if (!includeNames.empty())
		{
			j.Key("bboxIncludeList").BeginObject().Key("joints").UInt(includeNames.size()).Key("min"); writeVec(j, incMin);
			j.Key("max"); writeVec(j, incMax); j.EndObject();
		}
		j.Key("runtime").String("the engine rebuilds the character bounding box every frame from the BBoxIncludeList joints plus BBoxExtension; "
		                        "the travel is carried by the joints (mmd_root has no keys), so nothing else is written");
		j.EndObject();

		j.Key("camera").BeginArray();
		for (const VmdCameraKey& c : vmd.cameras)
		{
			j.BeginObject();
			j.Key("frame").UInt(c.frame);
			j.Key("distance").Float(c.distance);
			j.Key("position"); { const float a[3] = { c.position.x, c.position.y, c.position.z }; j.Vec(a, 3); }
			j.Key("rotation"); { const float a[3] = { c.rotation.x, c.rotation.y, c.rotation.z }; j.Vec(a, 3); }
			j.Key("interpolation").IntArray(c.interpolation, c.interpolation + 24);
			j.Key("fov").UInt(c.fov);
			j.Key("orthographic").Int(c.orthographic);
			j.EndObject();
		}
		j.EndArray();
		j.Key("light").BeginArray();
		for (const VmdLightKey& l : vmd.lights)
		{
			j.BeginObject();
			j.Key("frame").UInt(l.frame);
			j.Key("color"); { const float a[3] = { l.color.x, l.color.y, l.color.z }; j.Vec(a, 3); }
			j.Key("direction"); { const float a[3] = { l.direction.x, l.direction.y, l.direction.z }; j.Vec(a, 3); }
			j.EndObject();
		}
		j.EndArray();
		j.Key("selfShadow").BeginArray();
		for (const VmdShadowKey& s : vmd.shadows)
			j.BeginObject().Key("frame").UInt(s.frame).Key("mode").Int(s.mode).Key("distance").Float(s.distance).EndObject();
		j.EndArray();
		j.EndObject();
		const std::string p = outPath(name + ".motion.json");
		if (auto r = WriteFileText(p, j.Str() + "\n"); !r)
			return fail(r.GetError());
		result.files.push_back(OutputFile{ p, "" });
	}

	// ---- report
	{
		std::size_t errors = 0, warnings = 0;
		for (const Diagnostic& d : listener.all)
		{
			if (d.severity == Severity::Error)
				++errors;
			else if (d.severity == Severity::Warning)
				++warnings;
		}
		JsonWriter j;
		j.BeginObject();
		j.Key("schema").String("mmd-motion-report");
		j.Key("version").Int(kMotionReportVersion);
		j.Key("name").String(name);
		j.Key("kind").String(pose ? "pose" : "motion");
		j.Key("source").String(PathToUtf8(PathFromUtf8(opt.inputVmd).filename()));
		j.Key("model").String(rig.assetName);
		j.Key("frames").Int(lastFrame + 1);
		j.Key("caf").BeginObject();
		j.Key("lastKeyFrame").Int(cafLast);
		j.Key("holdFrame").Bool(hold);
		j.Key("file").String(cafFile);
		j.Key("bytes").UInt(result.cafBytes);
		j.Key("chunk").String("Controller 0x0832");
		j.Key("rotationFormat").String("eNoCompressQuat (16 B, lossless float32)");
		j.Key("positionFormat").String("eNoCompressVec3 (12 B, lossless float32, metres)");
		j.Key("keyTimes").String("eUINT16 (frame number)");
		j.Key("controllers").UInt(tracks.size());
		j.Key("boneControllers").UInt(tracks.size() - morphControllers);
		j.Key("morphControllers").UInt(morphControllers);
		j.Key("denseRotations").UInt(denseRot);
		j.Key("constantRotations").UInt(constRot);
		j.Key("densePositions").UInt(densePos);
		j.Key("constantPositions").UInt(constPos);
		j.EndObject();
		j.Key("tracks").BeginObject();
		std::size_t bm = 0, bs = 0, bsa = 0, mm = 0, ms = 0, msa = 0;
		for (const TrackReport& t : bind.BoneTracks())
			t.target >= 0 ? ++bm : (++bs, bsa += t.leavesIdentity ? 1 : 0);
		for (const TrackReport& t : bind.MorphTracks())
			t.target >= 0 ? ++mm : (++ms, msa += t.leavesIdentity ? 1 : 0);
		j.Key("boneMatched").UInt(bm).Key("boneSkipped").UInt(bs).Key("boneSkippedAnimated").UInt(bsa);
		j.Key("bonePhysicsOverridden").UInt(physicsOverridden);
		j.Key("morphMatched").UInt(mm).Key("morphSkipped").UInt(ms).Key("morphSkippedNonZero").UInt(msa);
		j.EndObject();
		j.Key("ik").BeginArray();
		for (std::size_t k = 0; k < ikStats.size(); ++k)
		{
			const IkSolveInfo& info = solver.IkInfo()[k];
			j.BeginObject();
			j.Key("bone").Int(info.ikBone);
			j.Key("name").String(rig.bones[static_cast<std::size_t>(info.ikBone)].name);
			j.Key("enabledFrames").Int(ikStats[k].enabledFrames);
			j.Key("maxIterations").Int(ikStats[k].maxIterations);
			j.Key("maxFinalDistanceMmd").Float(ikStats[k].maxDistance);
			j.Key("framesFinalDistanceAbove1e-2").Int(ikStats[k].framesAbove1e2);
			j.EndObject();
		}
		j.EndArray();
		j.Key("errors").UInt(errors);
		j.Key("warnings").UInt(warnings);
		j.Key("diagnostics").BeginArray();
		for (const Diagnostic& d : listener.all)
		{
			j.BeginObject().Key("severity").String(SeverityName(d.severity)).Key("code").String(d.code).Key("message").String(d.message);
			if (!d.where.empty())
				j.Key("where").String(d.where);
			j.EndObject();
		}
		j.EndArray();
		j.EndObject();
		result.reportJson = j.Str() + "\n";
		const std::string p = outPath(name + ".report.json");
		if (auto r = WriteFileText(p, result.reportJson); !r)
			return fail(r.GetError());
		result.files.push_back(OutputFile{ p, "" });
		if (!opt.reportPath.empty())
			if (auto r = WriteFileText(opt.reportPath, result.reportJson); !r)
				return fail(r.GetError());
		result.hasErrors = errors > 0;
	}
	result.ok = true;
	return result;
}

// ---------------------------------------------------------------- camera VMD

camera::Motion CameraMotionFromVmd(const VmdMotion& vmd, float scale, std::size_t* duplicates)
{
	camera::Motion m;
	m.scale = scale;
	// stable by frame: among keys of one frame the last in file order ends up last and wins
	std::vector<std::size_t> order(vmd.cameras.size());
	for (std::size_t i = 0; i < order.size(); ++i)
		order[i] = i;
	std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) { return vmd.cameras[a].frame < vmd.cameras[b].frame; });
	std::size_t dropped = 0;
	for (std::size_t i : order)
	{
		const VmdCameraKey& v = vmd.cameras[i];
		camera::Key         k;
		k.frame = v.frame;
		k.distance = v.distance;
		k.target[0] = v.position.x;
		k.target[1] = v.position.y;
		k.target[2] = v.position.z;
		k.rotation[0] = v.rotation.x;
		k.rotation[1] = v.rotation.y;
		k.rotation[2] = v.rotation.z;
		k.fovDeg = static_cast<float>(v.fov);
		std::memcpy(k.interp, v.interpolation, 24);
		k.perspective = v.orthographic == 0;   // VMD byte: 0 = perspective (mmd_tools: persp = byte == 0)
		if (!m.keys.empty() && m.keys.back().frame == k.frame)
		{
			m.keys.back() = k;
			++dropped;
		}
		else
			m.keys.push_back(k);
	}
	if (duplicates)
		*duplicates = dropped;
	return m;
}

CameraResult ConvertCamera(const CameraOptions& opt, IConvertListener& callerListener)
{
	CameraResult      result;
	RecordingListener listener(callerListener);
	auto fail = [&](const Error& e) {
		listener.OnDiagnostic(Diagnostic{ Severity::Error, e.code, e.message, "" });
		result.ok = false;
		result.hasErrors = true;
		return result;
	};
	auto emit = [&](Severity s, const char* code, const std::string& msg) { listener.OnDiagnostic(Diagnostic{ s, code, msg, "" }); };

	listener.OnProgress("load", 0, 2);
	std::string sidecarPath;
	auto        rigE = LoadRig(opt.model, &sidecarPath);
	if (!rigE)
		return fail(rigE.GetError());
	const MmdRig& rig = rigE.Value();
	auto          vmdE = LoadVmdFile(opt.inputVmd, &listener);
	if (!vmdE)
		return fail(vmdE.GetError());
	const VmdMotion& vmd = vmdE.Value();
	listener.OnProgress("load", 2, 2);
	if (vmd.cameras.empty())
		return fail(Error{ "MMD-CAM-NONE", "the VMD has no camera keys (" + std::to_string(vmd.bones.size()) + " bone, " +
		                                    std::to_string(vmd.morphs.size()) + " morph keys) - import it as a dance" });
	if (!vmd.bones.empty() || !vmd.morphs.empty())
		emit(Severity::Warning, "MMD-CAM-BODY", "the VMD also has " + std::to_string(vmd.bones.size()) + " bone and " + std::to_string(vmd.morphs.size()) +
		                                        " morph keys; only the camera is imported here");

	std::string name = opt.name;
	if (name.empty())
	{
		name = SanitizeAscii(PathToUtf8(PathFromUtf8(opt.inputVmd).stem()));
		if (name.empty())
			name = "camera";
	}
	if (SanitizeAscii(name) != name)
		return fail(Error{ "MMD-CAM-NAME", "--name must be ASCII [A-Za-z0-9_]: '" + name + "'" });

	std::size_t          duplicates = 0;
	const camera::Motion motion = CameraMotionFromVmd(vmd, rig.unitScale, &duplicates);
	if (duplicates)
		emit(Severity::Warning, "MMD-CAM-DUPLICATE", std::to_string(duplicates) + " camera keys share a frame with another key; the last one in the file is kept");
	std::size_t ortho = 0, below20 = 0, cuts = 0;
	float       fovMin = 1e9f, fovMax = -1e9f, distMin = 1e9f, distMax = -1e9f;
	for (std::size_t i = 0; i < motion.keys.size(); ++i)
	{
		const camera::Key& k = motion.keys[i];
		ortho += k.perspective ? 0 : 1;
		below20 += k.fovDeg < 20.0f ? 1 : 0;
		fovMin = std::min(fovMin, k.fovDeg);
		fovMax = std::max(fovMax, k.fovDeg);
		distMin = std::min(distMin, k.distance);
		distMax = std::max(distMax, k.distance);
		if (i > 0 && k.frame - motion.keys[i - 1].frame == 1)
			++cuts;
	}
	if (ortho)
		emit(Severity::Warning, "MMD-CAM-ORTHO", std::to_string(ortho) + " keys are orthographic; CRYENGINE cameras are perspective: they are shown in perspective with the key's view angle");
	if (below20)
		emit(Severity::Warning, "MMD-CAM-FOV20", std::to_string(below20) + " keys have a view angle below 20 deg (min " + std::to_string(int(fovMin)) +
		                                         "); the editor viewport's stock camera component shows them at 20 deg (game mode and the launcher are exact)");
	result.keys = motion.keys.size();
	result.cuts = cuts;
	result.lastFrame = static_cast<int>(motion.LastFrame());

	if (opt.outputDir.empty())
		return fail(Error{ "MMD-CAM-OUT", "no output folder" });
	if (auto r = CreateDirectories(opt.outputDir); !r)
		return fail(r.GetError());
	auto outPath = [&](const std::string& f) { return PathToUtf8(std::filesystem::absolute(PathFromUtf8(opt.outputDir) / PathFromUtf8(f))); };
	const std::string modelDir = PathToUtf8(PathFromUtf8(sidecarPath).parent_path());
	bool              inside = false;
	const std::string rel = RelativeGamePath(modelDir, opt.outputDir, inside);
	const std::string relFile = (rel.empty() ? std::string() : rel + "/") + name + ".mmdcam";
	const std::string gamePath = (rig.assetDir.empty() ? std::string() : rig.assetDir + "/") + relFile;
	const std::string camFile = name + ".mmdcam";
	{
		const std::vector<std::uint8_t> bytes = camera::Write(motion);
		const std::string               p = outPath(camFile);
		if (auto r = WriteFileBytes(p, bytes.data(), bytes.size()); !r)
			return fail(r.GetError());
		const std::string meta = CryAssetXml("MmdCamera", gamePath, { camFile }, {}, {});
		if (auto r = WriteFileText(p + ".cryasset", meta); !r)
			return fail(r.GetError());
		result.files.push_back(OutputFile{ p, "MmdCamera" });
	}
	std::size_t errors = 0, warnings = 0;
	for (const Diagnostic& d : listener.all)
	{
		if (d.severity == Severity::Error)
			++errors;
		else if (d.severity == Severity::Warning)
			++warnings;
	}
	JsonWriter j;
	j.BeginObject();
	j.Key("schema").String("mmd-camera-report");
	j.Key("version").Int(1);
	j.Key("name").String(name);
	j.Key("source").String(PathToUtf8(PathFromUtf8(opt.inputVmd).filename()));
	j.Key("model").String(rig.assetName);
	j.Key("file").String(camFile);
	j.Key("gamePath").String(gamePath);
	j.Key("unitScale").Float(rig.unitScale);
	j.Key("keys").UInt(motion.keys.size());
	j.Key("cuts").UInt(cuts);
	j.Key("lastFrame").Int(result.lastFrame);
	j.Key("fovMinDeg").Float(fovMin).Key("fovMaxDeg").Float(fovMax);
	j.Key("distanceMin").Float(distMin).Key("distanceMax").Float(distMax);
	j.Key("orthographicKeys").UInt(ortho);
	j.Key("keysBelow20Deg").UInt(below20);
	j.Key("duplicateKeys").UInt(duplicates);
	j.Key("errors").UInt(errors);
	j.Key("warnings").UInt(warnings);
	j.Key("diagnostics").BeginArray();
	for (const Diagnostic& d : listener.all)
		j.BeginObject().Key("severity").String(SeverityName(d.severity)).Key("code").String(d.code).Key("message").String(d.message).EndObject();
	j.EndArray();
	j.EndObject();
	result.reportJson = j.Str() + "\n";
	{
		const std::string p = outPath(name + ".camera.report.json");
		if (auto r = WriteFileText(p, result.reportJson); !r)
			return fail(r.GetError());
		result.files.push_back(OutputFile{ p, "" });
	}
	if (!opt.reportPath.empty())
		if (auto r = WriteFileText(opt.reportPath, result.reportJson); !r)
			return fail(r.GetError());
	result.hasErrors = errors > 0;
	result.ok = true;
	return result;
}

// ---------------------------------------------------------------- light VMD

light::Motion LightMotionFromVmd(const VmdMotion& vmd, std::size_t* duplicates)
{
	light::Motion m;
	std::vector<std::size_t> order(vmd.lights.size());
	for (std::size_t i = 0; i < order.size(); ++i)
		order[i] = i;
	std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) { return vmd.lights[a].frame < vmd.lights[b].frame; });
	std::size_t dropped = 0;
	for (std::size_t i : order)
	{
		const VmdLightKey& v = vmd.lights[i];
		light::Key         k;
		k.frame = v.frame;
		k.color[0] = v.color.x;
		k.color[1] = v.color.y;
		k.color[2] = v.color.z;
		const float d[3] = { v.direction.x, v.direction.y, v.direction.z };
		light::MmdToCeDir(d, k.dirCe);
		if (!m.keys.empty() && m.keys.back().frame == k.frame)
		{
			m.keys.back() = k;
			++dropped;
		}
		else
			m.keys.push_back(k);
	}
	if (duplicates)
		*duplicates = dropped;
	return m;
}

LightResult ConvertLight(const LightOptions& opt, IConvertListener& callerListener)
{
	LightResult       result;
	RecordingListener listener(callerListener);
	auto fail = [&](const Error& e) {
		listener.OnDiagnostic(Diagnostic{ Severity::Error, e.code, e.message, "" });
		result.ok = false;
		result.hasErrors = true;
		return result;
	};
	auto emit = [&](Severity s, const char* code, const std::string& msg) { listener.OnDiagnostic(Diagnostic{ s, code, msg, "" }); };

	listener.OnProgress("load", 0, 2);
	// the game folder: next to a model (its sidecar's assetDir + the relative path), else --asset-dir, else detected from --out
	std::string gameDir;
	std::string modelName;
	if (opt.outputDir.empty())
		return fail(Error{ "MMD-LIGHT-OUT", "no output folder" });
	if (!opt.model.empty())
	{
		std::string sidecarPath;
		auto        rigE = LoadRig(opt.model, &sidecarPath);
		if (!rigE)
			return fail(rigE.GetError());
		const std::string modelDir = PathToUtf8(PathFromUtf8(sidecarPath).parent_path());
		bool              inside = false;
		const std::string rel = RelativeGamePath(modelDir, opt.outputDir, inside);
		gameDir = rigE.Value().assetDir;
		if (!rel.empty())
			gameDir = gameDir.empty() ? rel : gameDir + "/" + rel;
		modelName = rigE.Value().assetName;
	}
	else
		gameDir = !opt.assetDir.empty() ? opt.assetDir : DetectAssetDir(opt.outputDir);
	auto vmdE = LoadVmdFile(opt.inputVmd, &listener);
	if (!vmdE)
		return fail(vmdE.GetError());
	const VmdMotion& vmd = vmdE.Value();
	listener.OnProgress("load", 2, 2);
	if (vmd.lights.empty())
		return fail(Error{ "MMD-LIGHT-NONE", "the VMD has no light keys (" + std::to_string(vmd.bones.size()) + " bone, " + std::to_string(vmd.morphs.size()) +
		                                      " morph, " + std::to_string(vmd.cameras.size()) + " camera keys)" });
	if (!vmd.bones.empty() || !vmd.morphs.empty() || !vmd.cameras.empty())
		emit(Severity::Info, "MMD-LIGHT-OTHER", "the VMD also has " + std::to_string(vmd.bones.size()) + " bone, " + std::to_string(vmd.morphs.size()) +
		                                        " morph and " + std::to_string(vmd.cameras.size()) + " camera keys; only the light is imported here");

	std::string name = opt.name;
	if (name.empty())
	{
		name = SanitizeAscii(PathToUtf8(PathFromUtf8(opt.inputVmd).stem()));
		if (name.empty())
			name = "light";
	}
	if (SanitizeAscii(name) != name)
		return fail(Error{ "MMD-LIGHT-NAME", "--name must be ASCII [A-Za-z0-9_]: '" + name + "'" });

	std::size_t         duplicates = 0;
	const light::Motion motion = LightMotionFromVmd(vmd, &duplicates);
	if (duplicates)
		emit(Severity::Warning, "MMD-LIGHT-DUPLICATE", std::to_string(duplicates) + " light keys share a frame with another key; the last one in the file is kept");
	std::size_t zero = 0;
	float       cMin = 1e9f, cMax = -1e9f;
	for (const light::Key& k : motion.keys)
	{
		const float l2 = k.dirCe[0] * k.dirCe[0] + k.dirCe[1] * k.dirCe[1] + k.dirCe[2] * k.dirCe[2];
		zero += l2 > 1e-12f ? 0 : 1;
		for (float c : k.color)
		{
			cMin = std::min(cMin, c);
			cMax = std::max(cMax, c);
		}
	}
	if (zero)
		emit(Severity::Warning, "MMD-LIGHT-ZERO", std::to_string(zero) + " light keys have a zero direction; the light keeps the direction it had");
	result.keys = motion.keys.size();
	result.lastFrame = static_cast<int>(motion.LastFrame());

	if (auto r = CreateDirectories(opt.outputDir); !r)
		return fail(r.GetError());
	auto outPath = [&](const std::string& f) { return PathToUtf8(std::filesystem::absolute(PathFromUtf8(opt.outputDir) / PathFromUtf8(f))); };
	const std::string file = name + ".mmdlight";
	const std::string gamePath = (gameDir.empty() ? std::string() : gameDir + "/") + file;
	{
		const std::vector<std::uint8_t> bytes = light::Write(motion);
		const std::string               p = outPath(file);
		if (auto r = WriteFileBytes(p, bytes.data(), bytes.size()); !r)
			return fail(r.GetError());
		const std::string meta = CryAssetXml("MmdLight", gamePath, { file }, {}, {});
		if (auto r = WriteFileText(p + ".cryasset", meta); !r)
			return fail(r.GetError());
		result.files.push_back(OutputFile{ p, "MmdLight" });
	}
	std::size_t errors = 0, warnings = 0;
	for (const Diagnostic& d : listener.all)
	{
		if (d.severity == Severity::Error)
			++errors;
		else if (d.severity == Severity::Warning)
			++warnings;
	}
	JsonWriter j;
	j.BeginObject();
	j.Key("schema").String("mmd-light-report");
	j.Key("version").Int(1);
	j.Key("name").String(name);
	j.Key("source").String(PathToUtf8(PathFromUtf8(opt.inputVmd).filename()));
	j.Key("model").String(modelName);
	j.Key("file").String(file);
	j.Key("gamePath").String(gamePath);
	j.Key("keys").UInt(motion.keys.size());
	j.Key("lastFrame").Int(result.lastFrame);
	j.Key("colorMin").Float(cMin).Key("colorMax").Float(cMax);
	j.Key("duplicateKeys").UInt(duplicates);
	j.Key("zeroDirectionKeys").UInt(zero);
	j.Key("space").String("colour as in the VMD (0..1, MMD default 154/255); direction = travel direction, CE axes (-x, -z, y) of the VMD's");
	j.Key("lights").BeginArray();
	for (std::size_t i = 0; i < vmd.lights.size() && i < 4096; ++i)
	{
		const VmdLightKey& l = vmd.lights[i];
		j.BeginObject();
		j.Key("frame").UInt(l.frame);
		j.Key("color"); { const float a[3] = { l.color.x, l.color.y, l.color.z }; j.Vec(a, 3); }
		j.Key("directionMmd"); { const float a[3] = { l.direction.x, l.direction.y, l.direction.z }; j.Vec(a, 3); }
		j.EndObject();
	}
	j.EndArray();
	j.Key("errors").UInt(errors);
	j.Key("warnings").UInt(warnings);
	j.Key("diagnostics").BeginArray();
	for (const Diagnostic& d : listener.all)
		j.BeginObject().Key("severity").String(SeverityName(d.severity)).Key("code").String(d.code).Key("message").String(d.message).EndObject();
	j.EndArray();
	j.EndObject();
	result.reportJson = j.Str() + "\n";
	{
		const std::string p = outPath(name + ".light.report.json");
		if (auto r = WriteFileText(p, result.reportJson); !r)
			return fail(r.GetError());
		result.files.push_back(OutputFile{ p, "" });
	}
	if (!opt.reportPath.empty())
		if (auto r = WriteFileText(opt.reportPath, result.reportJson); !r)
			return fail(r.GetError());
	result.hasErrors = errors > 0;
	result.ok = true;
	return result;
}

} // namespace mmd
