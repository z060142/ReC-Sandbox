#include "MmdCore/Rig.h"

#include "MmdCore/JsonReader.h"

#include <algorithm>

namespace mmd
{

namespace
{
Vec3 ReadVec3(const JsonValue& a)
{
	return Vec3(a[0].AsFloat(), a[1].AsFloat(), a[2].AsFloat());
}

void AssignPhysicsModes(MmdRig& rig, const std::vector<std::pair<int, int>>& bodies)
{
	for (const auto& b : bodies)
	{
		if (b.first < 0 || b.first >= static_cast<int>(rig.bones.size()))
			continue;
		int& mode = rig.bones[static_cast<std::size_t>(b.first)].physicsMode;
		mode = std::max(mode, b.second);
	}
}

PmxMorphType MorphTypeFromName(const std::string& s, bool& ok)
{
	ok = true;
	for (int t = 0; t <= static_cast<int>(PmxMorphType::Impulse); ++t)
		if (s == MorphTypeName(static_cast<PmxMorphType>(t)))
			return static_cast<PmxMorphType>(t);
	ok = false;
	return PmxMorphType::Vertex;
}
} // namespace

MmdRig RigFromPmx(const PmxModel& model)
{
	MmdRig rig;
	rig.bones.resize(model.bones.size());
	for (std::size_t i = 0; i < model.bones.size(); ++i)
	{
		const PmxBone& b = model.bones[i];
		RigBone&       r = rig.bones[i];
		r.name = b.name;
		r.parent = b.parent;
		r.position = b.position;
		r.flags = b.flags;
		r.layer = b.layer;
		if (b.flags & (PMX_BONE_APPEND_ROTATE | PMX_BONE_APPEND_TRANSLATE))
		{
			r.appendParent = b.appendParent;
			r.appendRatio = b.appendRatio;
		}
		if (b.flags & PMX_BONE_FIXED_AXIS)
			r.fixedAxis = b.fixedAxis;
		if (b.flags & PMX_BONE_IK)
		{
			r.ikTarget = b.ikTarget;
			r.ikLoopCount = b.ikLoopCount;
			r.ikLimitAngle = b.ikLimitAngle;
			for (const PmxIkLink& l : b.ikLinks)
			{
				RigIkLink rl;
				rl.bone = l.bone;
				rl.hasLimits = l.hasLimits;
				if (l.hasLimits)
				{
					rl.lower = l.lowerLimit;
					rl.upper = l.upperLimit;
				}
				r.ikLinks.push_back(rl);
			}
		}
	}
	std::vector<std::pair<int, int>> bodies;
	for (const PmxRigidBody& rb : model.rigidBodies)
		bodies.emplace_back(rb.bone, static_cast<int>(rb.mode));
	AssignPhysicsModes(rig, bodies);

	rig.morphs.resize(model.morphs.size());
	for (std::size_t i = 0; i < model.morphs.size(); ++i)
	{
		const PmxMorph& m = model.morphs[i];
		RigMorph&       r = rig.morphs[i];
		r.name = m.name;
		r.type = m.type;
		for (const PmxGroupOffset& g : m.groupOffsets)
			r.groupOffsets.push_back(RigGroupOffset{ g.morph, g.weight });
		for (const PmxBoneOffset& b : m.boneOffsets)
			r.boneOffsets.push_back(RigBoneOffset{ b.bone, b.translation, b.rotation });
	}
	return rig;
}

Expected<MmdRig> RigFromSidecar(const JsonValue& s)
{
	if (s.Get("schema").AsString() != "mmd-sidecar")
		return Error{ "MMD-SIDECAR", "not an MMD sidecar (schema '" + s.Get("schema").AsString() + "')" };
	if (s.Get("version").AsInt() != 1)
		return Error{ "MMD-SIDECAR", "unsupported sidecar version " + std::to_string(s.Get("version").AsInt()) };
	MmdRig rig;
	rig.unitScale = s.Get("unitScale").AsFloat(0.08f);
	rig.assetName = s.Get("assetName").AsString();
	rig.assetDir = s.Get("assetDir").AsString();
	rig.sourceFile = s.Get("source").Get("file").AsString();
	const std::string orient = s.Get("bindOrientation").AsString();
	if (orient != "identity for every joint" && orient != "per joint: ceRotation (x,y,z,w), identity when absent")
		return Error{ "MMD-SIDECAR", "sidecar joint bind orientation '" + orient + "' is not supported" };

	const JsonValue& joints = s.Get("joints");
	if (!joints.IsArray() || joints.Size() == 0)
		return Error{ "MMD-SIDECAR", "sidecar has no joints" };

	// PMX bone count = number of bone joints; indices come from pmxIndex.
	std::size_t boneCount = 0;
	for (const JsonValue& j : joints.Items())
		if (j.Get("kind").AsString() == "bone")
			++boneCount;
	rig.bones.resize(boneCount);
	std::vector<char> seen(boneCount, 0);
	rig.joints.resize(joints.Size());
	for (std::size_t ji = 0; ji < joints.Size(); ++ji)
	{
		const JsonValue& j = joints[ji];
		if (j.Get("index").AsInt(-1) != static_cast<std::int64_t>(ji))
			return Error{ "MMD-SIDECAR", "sidecar joint " + std::to_string(ji) + " has index " + std::to_string(j.Get("index").AsInt(-1)) };
		RigJoint& rj = rig.joints[ji];
		rj.name = j.Get("name").AsString();
		rj.controllerId = static_cast<std::uint32_t>(j.Get("controllerId").AsInt());
		rj.parent = static_cast<int>(j.Get("parent").AsInt(-1));
		rj.cePosition = ReadVec3(j.Get("cePosition"));
		if (j.Has("ceRotation"))
		{
			const JsonValue& q = j.Get("ceRotation");
			rj.ceRotation = DQuat(q[0].AsDouble(), q[1].AsDouble(), q[2].AsDouble(), q[3].AsDouble());
			rig.hasOrientedJoints = true;
		}
		const std::string kind = j.Get("kind").AsString();
		if (kind == "bone")
		{
			const std::int64_t bi = j.Get("pmxIndex").AsInt(-1);
			if (bi < 0 || bi >= static_cast<std::int64_t>(boneCount) || seen[static_cast<std::size_t>(bi)])
				return Error{ "MMD-SIDECAR", "sidecar joint " + std::to_string(ji) + " has an invalid or duplicate pmxIndex" };
			seen[static_cast<std::size_t>(bi)] = 1;
			rj.pmxBone = static_cast<int>(bi);
			RigBone& b = rig.bones[static_cast<std::size_t>(bi)];
			b.name = j.Get("originalName").AsString();
			b.parent = static_cast<int>(j.Get("pmxParent").AsInt(-1));
			b.position = ReadVec3(j.Get("pmxPosition"));
			b.flags = static_cast<std::uint16_t>(j.Get("flags").AsInt());
			b.layer = static_cast<int>(j.Get("transformLayer").AsInt());
			const JsonValue& ap = j.Get("append");
			if (ap.IsObject())
			{
				b.appendParent = static_cast<int>(ap.Get("parent").AsInt(-1));
				b.appendRatio = ap.Get("ratio").AsFloat();
			}
			if (j.Has("fixedAxis"))
				b.fixedAxis = ReadVec3(j.Get("fixedAxis"));
		}
		else if (kind == "morph")
		{
			rj.pmxMorph = static_cast<int>(j.Get("pmxMorph").AsInt(-1));
		}
		else if (kind == "tip" || kind == "collider" || kind == "anchor")
			rj.synthetic = true; // no PMX bone: chain tip / extra collider / grid anchor, fixed under its parent
		else if (kind != "root")
			return Error{ "MMD-SIDECAR", "sidecar joint " + std::to_string(ji) + " has unknown kind '" + kind + "'" };
	}

	for (const JsonValue& c : s.Get("ikChains").Items())
	{
		const std::int64_t bi = c.Get("bone").AsInt(-1);
		if (bi < 0 || bi >= static_cast<std::int64_t>(boneCount))
			return Error{ "MMD-SIDECAR", "sidecar IK chain refers to bone " + std::to_string(bi) };
		RigBone& b = rig.bones[static_cast<std::size_t>(bi)];
		b.ikTarget = static_cast<int>(c.Get("target").AsInt(-1));
		b.ikLoopCount = static_cast<int>(c.Get("loopCount").AsInt());
		b.ikLimitAngle = c.Get("limitAngle").AsFloat();
		for (const JsonValue& l : c.Get("links").Items())
		{
			RigIkLink rl;
			rl.bone = static_cast<int>(l.Get("bone").AsInt(-1));
			rl.hasLimits = l.Get("hasLimits").AsBool();
			if (rl.hasLimits)
			{
				rl.lower = ReadVec3(l.Get("lower"));
				rl.upper = ReadVec3(l.Get("upper"));
			}
			b.ikLinks.push_back(rl);
		}
	}

	std::vector<std::pair<int, int>> bodies;
	for (const JsonValue& rb : s.Get("rigidBodies").Items())
		bodies.emplace_back(static_cast<int>(rb.Get("bone").AsInt(-1)), static_cast<int>(rb.Get("mode").AsInt()));
	AssignPhysicsModes(rig, bodies);

	const JsonValue& morphs = s.Get("morphs");
	rig.morphs.resize(morphs.Size());
	for (std::size_t mi = 0; mi < morphs.Size(); ++mi)
	{
		const JsonValue& m = morphs[mi];
		if (m.Get("index").AsInt(-1) != static_cast<std::int64_t>(mi))
			return Error{ "MMD-SIDECAR", "sidecar morph " + std::to_string(mi) + " has a different index" };
		RigMorph& r = rig.morphs[mi];
		r.name = m.Get("originalName").AsString();
		bool ok = false;
		r.type = MorphTypeFromName(m.Get("type").AsString(), ok);
		if (!ok)
			return Error{ "MMD-SIDECAR", "sidecar morph " + std::to_string(mi) + " has unknown type '" + m.Get("type").AsString() + "'" };
		if (r.type == PmxMorphType::Group || r.type == PmxMorphType::Flip)
			for (const JsonValue& o : m.Get("offsets").Items())
				r.groupOffsets.push_back(RigGroupOffset{ static_cast<int>(o.Get("morph").AsInt(-1)), o.Get("weight").AsFloat() });
		else if (r.type == PmxMorphType::Bone)
			for (const JsonValue& o : m.Get("offsets").Items())
			{
				RigBoneOffset bo;
				bo.bone = static_cast<int>(o.Get("bone").AsInt(-1));
				bo.translation = ReadVec3(o.Get("translation"));
				const JsonValue& q = o.Get("rotation");
				bo.rotation = Quat{ q[0].AsFloat(), q[1].AsFloat(), q[2].AsFloat(), q[3].AsFloat(1.0f) };
				r.boneOffsets.push_back(bo);
			}
	}
	for (const RigJoint& j : rig.joints)
		if (j.pmxMorph >= static_cast<int>(rig.morphs.size()))
			return Error{ "MMD-SIDECAR", "sidecar morph joint '" + j.name + "' refers to a missing morph" };
	auto v = rig.Validate();
	if (!v)
		return v.GetError();
	return rig;
}

Expected<bool> MmdRig::Validate() const
{
	const int n = static_cast<int>(bones.size());
	for (int i = 0; i < n; ++i)
	{
		const RigBone& b = bones[static_cast<std::size_t>(i)];
		if (b.parent < -1 || b.parent >= n || b.parent == i)
			return Error{ "MMD-RIG", "bone " + std::to_string(i) + " has an invalid parent " + std::to_string(b.parent) };
		if ((b.AppendRotate() || b.AppendTranslate()) && (b.appendParent < -1 || b.appendParent >= n))
			return Error{ "MMD-RIG", "bone " + std::to_string(i) + " has an invalid append parent " + std::to_string(b.appendParent) };
		if (b.IsIk())
		{
			if (b.ikTarget >= n)
				return Error{ "MMD-RIG", "IK bone " + std::to_string(i) + " has an invalid target " + std::to_string(b.ikTarget) };
			for (const RigIkLink& l : b.ikLinks)
				if (l.bone < 0 || l.bone >= n)
					return Error{ "MMD-RIG", "IK bone " + std::to_string(i) + " has an invalid link " + std::to_string(l.bone) };
		}
	}
	// Parent cycles.
	for (int i = 0; i < n; ++i)
	{
		int p = bones[static_cast<std::size_t>(i)].parent;
		for (int steps = 0; p >= 0; ++steps)
		{
			if (steps > n)
				return Error{ "MMD-RIG", "the bone hierarchy contains a parent cycle (bone " + std::to_string(i) + ")" };
			p = bones[static_cast<std::size_t>(p)].parent;
		}
	}
	for (std::size_t m = 0; m < morphs.size(); ++m)
	{
		for (const RigGroupOffset& g : morphs[m].groupOffsets)
			if (g.morph < -1 || g.morph >= static_cast<int>(morphs.size()))
				return Error{ "MMD-RIG", "group morph " + std::to_string(m) + " refers to morph " + std::to_string(g.morph) };
		for (const RigBoneOffset& b : morphs[m].boneOffsets)
			if (b.bone < -1 || b.bone >= n)
				return Error{ "MMD-RIG", "bone morph " + std::to_string(m) + " refers to bone " + std::to_string(b.bone) };
	}
	for (std::size_t j = 0; j < joints.size(); ++j)
	{
		const RigJoint& rj = joints[j];
		if ((j == 0) != (rj.parent == -1) || rj.parent >= static_cast<int>(j))
			return Error{ "MMD-RIG", "CE joint " + std::to_string(j) + " has parent " + std::to_string(rj.parent) + " (parents must come first, one root)" };
		if (rj.pmxBone >= n)
			return Error{ "MMD-RIG", "CE joint " + std::to_string(j) + " refers to a missing bone" };
	}
	return true;
}

} // namespace mmd
