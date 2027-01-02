#include "MmdCore/Character.h"

#include <algorithm>

namespace mmd
{

namespace
{
constexpr int kMaxJointsLoad = 1024;   // MAX_JOINT_AMOUNT: >= is rejected by LoaderCHR / LoaderSKIN
constexpr int kMaxJointsRender = 768;  // skinning constant buffer size per character
constexpr int kWarnJoints = 700;

void Diag(IConvertListener* l, Severity s, const char* code, const std::string& msg, const std::string& where = std::string())
{
	if (l)
		l->OnDiagnostic(Diagnostic{ s, code, msg, where });
}
} // namespace

bool HasMaterialMorphJoint(const PmxModel& model, std::size_t morph)
{
	if (morph >= model.morphs.size() || model.morphs[morph].type != PmxMorphType::Material)
		return false;
	for (const PmxMaterialOffset& o : model.morphs[morph].materialOffsets)
		if (o.material == -1 || (o.material >= 0 && static_cast<std::size_t>(o.material) < model.materials.size()))
			return true;
	return false;
}

Expected<CeSkeleton> BuildSkeleton(const PmxModel& model, const CoordSpace& space, const std::vector<bool>& morphHasFrame,
                                   IConvertListener* listener, const SkeletonExtras* extras)
{
	CeSkeleton    skel;
	NameAllocator names;

	CeJoint root;
	root.name = "mmd_root";
	root.originalName = "";
	root.nameSource = NameSource::Fixed;
	names.TryTake(root.name);

	// Stable topological order: PMX order, a bone is taken once its parent has been taken. This order is
	// only used to detect parent cycles and to allocate names (so names never depend on the joint order
	// below); the joint order written to the files is built afterwards.
	const int        n = static_cast<int>(model.bones.size());
	std::vector<int> parentOf(static_cast<std::size_t>(n), -1);
	for (int i = 0; i < n; ++i)
	{
		const int p = model.bones[static_cast<std::size_t>(i)].parent;
		if (p >= 0 && p < n && p != i)
			parentOf[static_cast<std::size_t>(i)] = p;
		else if (p != -1)
			Diag(listener, Severity::Warning, "MMD-BONE-PARENT", "bone has an invalid parent index " + std::to_string(p) + "; attached to mmd_root", "bone:" + std::to_string(i));
	}
	std::vector<int> topo;
	std::vector<bool> emitted(static_cast<std::size_t>(n), false);
	topo.reserve(static_cast<std::size_t>(n));
	bool progress = true;
	while (static_cast<int>(topo.size()) < n && progress)
	{
		progress = false;
		for (int i = 0; i < n; ++i)
		{
			if (emitted[static_cast<std::size_t>(i)])
				continue;
			const int p = parentOf[static_cast<std::size_t>(i)];
			if (p < 0 || emitted[static_cast<std::size_t>(p)])
			{
				emitted[static_cast<std::size_t>(i)] = true;
				topo.push_back(i);
				progress = true;
			}
		}
	}
	if (static_cast<int>(topo.size()) != n)
		return Error{ "MMD-BONE-CYCLE", "the PMX bone hierarchy contains a parent cycle" };

	// Physics renames (rope-safe names, Physics.cpp) are reserved first, so no other bone takes them.
	std::vector<std::string> renameOf(static_cast<std::size_t>(n));
	if (extras)
		for (const auto& r : extras->renames)
			if (r.first >= 0 && r.first < n)
			{
				if (!names.TryTake(r.second))
					return Error{ "MMD-PHYS-NAME", "physics joint name '" + r.second + "' is not unique" };
				renameOf[static_cast<std::size_t>(r.first)] = r.second;
			}
	if (extras)
		for (const ExtraJoint& e : extras->joints)
			if (!names.TryTake(e.name))
				return Error{ "MMD-PHYS-NAME", "physics joint name '" + e.name + "' is not unique" };

	// Bone joints by PMX index (names in topological order, as always allocated them).
	std::vector<CeJoint> boneJoints(static_cast<std::size_t>(n));
	for (int i : topo)
	{
		const PmxBone& b = model.bones[static_cast<std::size_t>(i)];
		CeJoint&       j = boneJoints[static_cast<std::size_t>(i)];
		const NameChoice choice = ChooseName(b.name, b.nameEn, "bone", i);
		j.name = renameOf[static_cast<std::size_t>(i)].empty() ? names.TakeUnique(choice.ascii, i) : renameOf[static_cast<std::size_t>(i)];
		j.nameSource = renameOf[static_cast<std::size_t>(i)].empty() ? choice.source : NameSource::Fixed;
		j.originalName = b.name;
		j.bindPosition = space.Position(b.position);
		j.pmxBone = i;
	}

	// Morph pseudo-joints: "<id>_blendWeightVertex", child of mmd_root at the origin. The skin frame is
	// stored as "#<id>"; the runtime drops the first character and looks the joint up by name.
	NameAllocator morphNames;
	std::vector<CeJoint> morphJoints;
	skel.morphAsciiNames.assign(model.morphs.size(), std::string());
	skel.morphNameSources.assign(model.morphs.size(), NameSource::Fallback);
	for (std::size_t m = 0; m < model.morphs.size(); ++m)
	{
		const PmxMorph& mo = model.morphs[m];
		// a material morph gets a weight joint too ("<id>_mmdMaterial", same layout): the baked motion carries its
		// weight (group morphs expanded) and the CryMMD component reads it and applies the material offsets per instance
		const bool      materialJoint = HasMaterialMorphJoint(model, m);
		NameChoice      choice = ChooseName(mo.name, mo.nameEn, "morph", static_cast<int>(m));
		std::string     base = choice.ascii;
		if (base.size() > kMaxAsciiNameLength - 19)
			base.resize(kMaxAsciiNameLength - 19);
		std::string id = base;
		for (int attempt = 0;; ++attempt)
		{
			if (attempt == 1)
				id = base + "_" + std::to_string(m);
			else if (attempt > 1)
				id = base + "_" + std::to_string(m) + "_" + std::to_string(attempt);
			if (!morphNames.IsFree(id))
				continue;
			if (morphHasFrame.size() > m && morphHasFrame[m] && !names.IsFree(id + "_blendWeightVertex"))
				continue;
			if (materialJoint && !names.IsFree(id + kMaterialMorphJointSuffix))
				continue;
			break;
		}
		morphNames.TryTake(id);
		skel.morphAsciiNames[m] = id;
		skel.morphNameSources[m] = choice.source;
		if ((morphHasFrame.size() > m && morphHasFrame[m]) || materialJoint)
		{
			CeJoint j;
			j.name = id + (materialJoint ? kMaterialMorphJointSuffix : "_blendWeightVertex");
			names.TryTake(j.name);
			j.originalName = mo.name;
			j.nameSource = NameSource::Fixed;
			j.pmxMorph = static_cast<int>(m);
			morphJoints.push_back(j);
		}
	}

	// ---- joint order (engine canonical order)
	// CDefaultSkeleton::VerifyHierarchy (CryAnimation/Model.cpp:81-176), run by LoadNewSKEL, assumes that
	// the children of a joint are consecutive indices (the sibling links are built as firstChild + s) and
	// walks "next sibling, then first child"; anything else is a fatal error. The engine's own
	// linearisation of a hierarchy, CharacterManager.cpp lh.rebuild/lh.parse (used for every extended
	// skeleton), visits each node as: the node, its next sibling (recursively), then its first child. That
	// produces: root, the root's children block, then the children blocks of those children from the LAST
	// child to the first, recursively. We emit exactly that order, so (a) every parent precedes its
	// children (LoaderCHR, Skeleton.cpp absolute pose), (b) siblings are consecutive (VerifyHierarchy,
	// GetJointChildIDAtIndexByID, PoseModifierHelper), and (c) the order is a fixed point of the engine's
	// re-linearisation: an extended skeleton built from this file keeps every joint index.
	// Sibling order: PMX roots in PMX order, then the morph joints in morph order (children of mmd_root);
	// bone children in PMX index order.
	// Synthetic physics joints (tips, extra colliders) are children of a bone, after its PMX children.
	std::vector<CeJoint> extraJoints;
	if (extras)
		for (const ExtraJoint& e : extras->joints)
		{
			if (e.parentBone < 0 || e.parentBone >= n)
				return Error{ "MMD-PHYS-PARENT", "physics joint '" + e.name + "' has an invalid parent bone" };
			CeJoint j;
			j.name = e.name;
			j.originalName = "";
			j.nameSource = NameSource::Fixed;
			j.bindPosition = e.bindPosition;
			j.syntheticKind = e.kind;
			j.syntheticParentBone = e.parentBone;
			j.pmxBody = e.pmxBody;
			j.bindRotation = e.bindRotation;
			extraJoints.push_back(j);
		}
	const int        morphBase = n;
	const int        extraBase = n + static_cast<int>(morphJoints.size());
	const int        nodeCount = extraBase + static_cast<int>(extraJoints.size()); // bones, morph joints, extras
	// Grid anchors (Physics.h sheets): an extra joint can become the parent of a PMX bone.
	std::vector<int> reparentTo(static_cast<std::size_t>(n), -1); // PMX bone -> extra node id
	if (extras)
		for (const auto& r : extras->reparent)
		{
			if (r.first < 0 || r.first >= n)
				return Error{ "MMD-PHYS-PARENT", "physics reparent of an invalid bone to '" + r.second + "'" };
			for (int k = 0; k < static_cast<int>(extraJoints.size()); ++k)
				if (extraJoints[static_cast<std::size_t>(k)].name == r.second)
					reparentTo[static_cast<std::size_t>(r.first)] = extraBase + k;
			if (reparentTo[static_cast<std::size_t>(r.first)] < 0)
				return Error{ "MMD-PHYS-PARENT", "physics reparent target '" + r.second + "' is not an extra joint" };
		}
	std::vector<std::vector<int>> children(static_cast<std::size_t>(nodeCount));
	std::vector<int> rootChildren;
	for (int i = 0; i < n; ++i)
	{
		const int p = parentOf[static_cast<std::size_t>(i)];
		if (reparentTo[static_cast<std::size_t>(i)] >= 0)
			continue;
		if (p < 0)
			rootChildren.push_back(i);
		else
			children[static_cast<std::size_t>(p)].push_back(i);
	}
	if (extras)
		for (int b : extras->leadChildren)
		{
			const int p = b >= 0 && b < n ? parentOf[static_cast<std::size_t>(b)] : -1;
			if (p < 0 || reparentTo[static_cast<std::size_t>(b)] >= 0)
				continue;
			auto& sib = children[static_cast<std::size_t>(p)];
			const auto it = std::find(sib.begin(), sib.end(), b);
			if (it != sib.end())
				std::rotate(sib.begin(), it, it + 1);
		}
	for (int k = 0; k < static_cast<int>(morphJoints.size()); ++k)
		rootChildren.push_back(morphBase + k);
	for (int k = 0; k < static_cast<int>(extraJoints.size()); ++k)
		children[static_cast<std::size_t>(extraJoints[static_cast<std::size_t>(k)].syntheticParentBone)].push_back(extraBase + k);
	for (int i = 0; i < n; ++i)
		if (reparentTo[static_cast<std::size_t>(i)] >= 0)
			children[static_cast<std::size_t>(reparentTo[static_cast<std::size_t>(i)])].push_back(i);
	if (extras)
		for (const auto& r : extras->rotations)
			if (r.first >= 0 && r.first < n)
				boneJoints[static_cast<std::size_t>(r.first)].bindRotation = r.second;

	std::vector<int> order; // node ids in joint order, after mmd_root
	order.reserve(static_cast<std::size_t>(nodeCount));
	// Explicit stack instead of recursion: a PMX chain can be hundreds of bones deep.
	std::vector<const std::vector<int>*> pending;
	pending.push_back(&rootChildren);
	while (!pending.empty())
	{
		const std::vector<int>* block = pending.back();
		pending.pop_back();
		for (int node : *block)
			order.push_back(node);
		// Children blocks from the first child to the last pushed, so the last child's block pops first.
		for (int node : *block)
			if (!children[static_cast<std::size_t>(node)].empty())
				pending.push_back(&children[static_cast<std::size_t>(node)]);
	}
	if (static_cast<int>(order.size()) != nodeCount)
		return Error{ "MMD-BONE-CYCLE", "the PMX bone hierarchy could not be linearised" };

	skel.joints.reserve(static_cast<std::size_t>(nodeCount) + 1);
	skel.joints.push_back(root);
	skel.pmxBoneToJoint.assign(static_cast<std::size_t>(n), -1);
	skel.pmxMorphToJoint.assign(model.morphs.size(), -1);
	for (int node : order)
	{
		const int ji = static_cast<int>(skel.joints.size());
		if (node < n)
		{
			skel.pmxBoneToJoint[static_cast<std::size_t>(node)] = ji;
			skel.joints.push_back(boneJoints[static_cast<std::size_t>(node)]);
		}
		else if (node >= extraBase)
			skel.joints.push_back(extraJoints[static_cast<std::size_t>(node - extraBase)]);
		else
		{
			const CeJoint& mj = morphJoints[static_cast<std::size_t>(node - morphBase)];
			skel.pmxMorphToJoint[static_cast<std::size_t>(mj.pmxMorph)] = ji;
			skel.joints.push_back(mj);
		}
	}
	for (std::size_t ji = 1; ji < skel.joints.size(); ++ji)
	{
		CeJoint& j = skel.joints[ji];
		const int p = j.pmxBone >= 0 ? parentOf[static_cast<std::size_t>(j.pmxBone)] : j.syntheticParentBone;
		j.parent = p < 0 ? 0 : skel.pmxBoneToJoint[static_cast<std::size_t>(p)];
		if (j.pmxBone >= 0 && reparentTo[static_cast<std::size_t>(j.pmxBone)] >= 0)
		{
			const std::string& anchor = extraJoints[static_cast<std::size_t>(reparentTo[static_cast<std::size_t>(j.pmxBone)] - extraBase)].name;
			for (std::size_t k = 1; k < skel.joints.size(); ++k)
				if (skel.joints[k].name == anchor)
					j.parent = static_cast<int>(k);
		}
	}

	for (CeJoint& j : skel.joints)
		j.controllerId = Crc32(j.name);

	const int count = static_cast<int>(skel.joints.size());
	if (count >= kMaxJointsLoad)
		return Error{ "MMD-JOINT-LIMIT", "skeleton has " + std::to_string(count) + " joints; the engine rejects 1024 or more" };
	if (count > kMaxJointsRender)
		return Error{ "MMD-JOINT-LIMIT", "skeleton has " + std::to_string(count) + " joints; GPU skinning supports at most 768 per character" };
	if (count > kWarnJoints)
		Diag(listener, Severity::Warning, "MMD-JOINT-COUNT", "skeleton has " + std::to_string(count) + " joints, close to the 768 GPU limit");
	return skel;
}

std::vector<VertexWeights> BuildVertexWeights(const PmxModel& model, const CeSkeleton& skel, IConvertListener* listener,
                                              std::size_t& sdefCount, std::size_t& qdefCount, std::size_t& unweightedCount,
                                              std::size_t& invalidBoneRefs)
{
	(void)listener;
	sdefCount = qdefCount = unweightedCount = invalidBoneRefs = 0;
	std::vector<VertexWeights> out(model.vertices.size());
	const int boneCount = static_cast<int>(model.bones.size());
	for (std::size_t vi = 0; vi < model.vertices.size(); ++vi)
	{
		const PmxVertex& v = model.vertices[vi];
		int              nIn = 1;
		switch (v.weightType)
		{
		case PmxWeightType::BDEF1: nIn = 1; break;
		case PmxWeightType::BDEF2: nIn = 2; break;
		case PmxWeightType::SDEF:  nIn = 2; ++sdefCount; break; // fallback: BDEF2 with the same bones and weight
		case PmxWeightType::BDEF4: nIn = 4; break;
		case PmxWeightType::QDEF:  nIn = 4; ++qdefCount; break; // fallback: BDEF4
		}
		// Merge by joint, drop invalid / non-positive.
		std::pair<int, double> inf[4];
		int                    nInf = 0;
		for (int k = 0; k < nIn; ++k)
		{
			const int   b = v.bones[k];
			const float w = v.weights[k];
			if (b < 0 || b >= boneCount)
			{
				if (b >= boneCount || (b < -1) || (b == -1 && w > 0.0f))
					++invalidBoneRefs;
				continue;
			}
			if (!(w > 0.0f))
				continue;
			const int joint = skel.pmxBoneToJoint[static_cast<std::size_t>(b)];
			bool      merged = false;
			for (int q = 0; q < nInf; ++q)
				if (inf[q].first == joint)
				{
					inf[q].second += w;
					merged = true;
				}
			if (!merged)
				inf[nInf++] = { joint, static_cast<double>(w) };
		}
		VertexWeights& r = out[vi];
		if (nInf == 0)
		{
			r.count = 1;
			r.joints[0] = 0;
			r.weights[0] = 1.0f;
			r.quantised[0] = 255;
			r.unweighted = true;
			++unweightedCount;
			continue;
		}
		std::stable_sort(inf, inf + nInf, [](const auto& a, const auto& b) {
			if (a.second != b.second)
				return a.second > b.second;
			return a.first < b.first;
		});
		double sum = 0.0;
		for (int q = 0; q < nInf; ++q)
			sum += inf[q].second;
		// Largest remainder quantisation to exactly 255.
		int    q8[4] = { 0, 0, 0, 0 };
		double frac[4] = { 0, 0, 0, 0 };
		int    total = 0;
		for (int q = 0; q < nInf; ++q)
		{
			const double w = inf[q].second / sum;
			const double scaled = w * 255.0;
			q8[q] = static_cast<int>(scaled);
			frac[q] = scaled - q8[q];
			total += q8[q];
		}
		while (total < 255)
		{
			int best = 0;
			for (int q = 1; q < nInf; ++q)
				if (frac[q] > frac[best])
					best = q;
			++q8[best];
			frac[best] = -1.0;
			++total;
		}
		// Influences that quantise to 0 are kept (joint id with weight 0 in the bone mapping), so the
		// float weights of the internal vertex still describe the PMX data exactly.
		r.count = 0;
		for (int q = 0; q < nInf; ++q)
		{
			r.joints[r.count] = static_cast<std::uint16_t>(inf[q].first);
			r.weights[r.count] = static_cast<float>(inf[q].second / sum);
			r.quantised[r.count] = static_cast<std::uint8_t>(q8[q]);
			++r.count;
		}
	}
	return out;
}

} // namespace mmd
