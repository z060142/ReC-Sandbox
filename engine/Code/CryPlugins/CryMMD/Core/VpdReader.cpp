// MmdCore - VPD pose -> a VmdMotion that holds the pose. The text parsing is MmdCore/Vpd.h (header only, shared
// with EditorMMD); this file decodes the Shift-JIS names and builds the two keys per track.
#include "MmdCore/Vmd.h"
#include "MmdCore/Vpd.h"

#include "MmdCore/FileIo.h"
#include "MmdCore/Sjis.h"

namespace mmd
{

namespace
{

//! VMD's linear interpolation: control points (20, 20) and (107, 107) for every channel.
void LinearInterpolation(std::uint8_t (&ip)[64])
{
	for (int i = 0; i < 64; ++i)
		ip[i] = (i % 16) < 8 ? 20 : 107;
}

} // namespace

Expected<VmdMotion> ParseVpdAsMotion(const std::uint8_t* data, std::size_t size, IConvertListener* listener)
{
	const VpdPose pose = ParseVpd(data, size);
	if (!pose.ok)
		return Error{ pose.code, pose.error };
	VmdMotion m;
	m.header = "Vocaloid Pose Data file";
	m.version = 0;
	m.sections = VMD_SECTION_BONE | VMD_SECTION_MORPH;
	bool valid = true;
	m.modelName = SjisFieldToUtf8(reinterpret_cast<const std::uint8_t*>(pose.sjisParent.data()), pose.sjisParent.size(), &valid);
	const std::uint32_t frames[2] = { 0, kPoseHoldFrames };
	for (const VpdBone& b : pose.bones)
	{
		VmdBoneKey k;
		k.name = SjisFieldToUtf8(reinterpret_cast<const std::uint8_t*>(b.sjisName.data()), b.sjisName.size(), &valid);
		if (!valid)
			++m.undecodableNames;
		k.position = Vec3{ float(b.t[0]), float(b.t[1]), float(b.t[2]) };
		k.rotation.x = float(b.q[0]);
		k.rotation.y = float(b.q[1]);
		k.rotation.z = float(b.q[2]);
		k.rotation.w = float(b.q[3]);
		LinearInterpolation(k.interpolation);
		for (std::uint32_t f : frames)
		{
			k.frame = f;
			m.bones.push_back(k);
		}
	}
	for (const VpdMorph& mo : pose.morphs)
	{
		VmdMorphKey k;
		k.name = SjisFieldToUtf8(reinterpret_cast<const std::uint8_t*>(mo.sjisName.data()), mo.sjisName.size(), &valid);
		if (!valid)
			++m.undecodableNames;
		k.weight = float(mo.weight);
		for (std::uint32_t f : frames)
		{
			k.frame = f;
			m.morphs.push_back(k);
		}
	}
	if (listener)
	{
		if (pose.declaredBones >= 0 && std::size_t(pose.declaredBones) != pose.bones.size())
			listener->OnDiagnostic(Diagnostic{ Severity::Warning, "MMD-VPD-COUNT",
			                                   "the VPD header declares " + std::to_string(pose.declaredBones) + " pose bones, the file has " +
			                                       std::to_string(pose.bones.size()) + "; all " + std::to_string(pose.bones.size()) + " are used", "" });
		if (m.undecodableNames)
			listener->OnDiagnostic(Diagnostic{ Severity::Warning, "MMD-VPD-NAME", std::to_string(m.undecodableNames) + " names are not valid Shift-JIS (code page 932)", "" });
	}
	return m;
}

Expected<VmdMotion> LoadVpdFile(const std::string& utf8Path, IConvertListener* listener)
{
	auto bytes = ReadFileBytes(utf8Path);
	if (!bytes)
		return bytes.GetError();
	return ParseVpdAsMotion(bytes.Value().data(), bytes.Value().size(), listener);
}

} // namespace mmd
