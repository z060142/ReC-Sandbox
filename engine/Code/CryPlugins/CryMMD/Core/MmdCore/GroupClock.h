// MmdCore - group dance: several MMD Model entities play one timeline, each with an offset.
//
// Header only and without dependencies: the CryMMD runtime component (Module/MmdModelComponent.cpp) and the unit tests share it.
//
// Every member keeps its own clock (the timeline frame: what Frame, Start Frame, the music and the MMD camera follow). A member
// shows the motion at `timeline - offset` (positive offset = it dances later: canon / delayed formation), held at the motion's
// first pose before its start and at its last pose after its end. The group loops when the longest member's timeline ends.
//
// Lock: members advance by the same wall-clock step in the same frame, so clocks started together stay together; a member that
// was held for an update (its own reset: moved in the editor, a physics switch, a late load) takes the group's clock again on its
// next advance. The group keeps the clock of the last advance and the frame id it was made in:
//   - another member advanced in this frame already -> take that clock (exactly the same value);
//   - the group advanced in the previous frame -> advance from the group's clock (a member that was held catches up);
//   - else (the group was held / reset, nothing advanced last frame) -> advance from the member's own clock.
#pragma once

#include <algorithm>
#include <cmath>

namespace mmd
{
namespace group
{

//! The motion frame a member shows at timeline frame `timeline`: timeline - offset, clamped to [0, motionFrames].
inline float LocalFrame(float timeline, float offsetFrames, int motionFrames)
{
	const float f = timeline - offsetFrames;
	return std::min(std::max(f, 0.0f), float(std::max(0, motionFrames)));
}

//! Length of a member's own timeline: its motion shifted by the offset (a negative offset ends earlier), or the camera motion's
//! last frame when that is longer.
inline int MemberEnd(int motionFrames, float offsetFrames, int cameraFrames)
{
	const int shifted = motionFrames > 0 ? std::max(0, int(std::ceil(float(motionFrames) + offsetFrames - 1e-3f))) : 0;
	return std::max(shifted, std::max(0, cameraFrames));
}

//! The group's clock: the timeline frame of the last advance and the frame id it was made in.
struct Clock
{
	int   frameId = -1000;
	float frame = 0.0f;
};

//! The clock of a member that advances in frame `frameId` from its own clock `own` by `step` timeline frames (step >= 0), at most
//! to `end`. Updates the group's clock. `snapWhole`: a value within 0.01 of a whole frame lands on it (fixed-step captures).
inline float Advance(Clock& g, int frameId, float own, float step, float end, bool snapWhole = true)
{
	if (g.frameId == frameId)
		return std::min(end, g.frame);
	const float base = g.frameId == frameId - 1 ? g.frame : own;
	float       next = base + std::max(0.0f, step);
	if (snapWhole)
	{
		const float whole = std::floor(next + 0.5f);
		if (std::fabs(next - whole) < 0.01f)
			next = whole;
	}
	next = std::min(end, next);
	g.frameId = frameId;
	g.frame = next;
	return next;
}

} // namespace group
} // namespace mmd
