#include "StdAfx.h"
#include "MeldDecalComponent.h"

#include <CryRenderer/IRenderAuxGeom.h>

namespace Cry
{
namespace DefaultComponents
{
void CMeldDecalComponent::Register(Schematyc::CEnvRegistrationScope& componentScope)
{
}

void CMeldDecalComponent::Initialize()
{
	Spawn();
}

void CMeldDecalComponent::ProcessEvent(const SEntityEvent& event)
{
	switch (event.event)
	{
	case ENTITY_EVENT_XFORM:
	case ENTITY_EVENT_COMPONENT_PROPERTY_CHANGED:
	case ENTITY_EVENT_HIDE:
	case ENTITY_EVENT_UNHIDE:
	case ENTITY_EVENT_INVISIBLE:
	case ENTITY_EVENT_VISIBLE:
		{
			Spawn();
		}
		break;
	}
}

Cry::Entity::EventFlags CMeldDecalComponent::GetEventMask() const
{
	Cry::Entity::EventFlags bitFlags = ENTITY_EVENT_XFORM;
	bitFlags |= ENTITY_EVENT_COMPONENT_PROPERTY_CHANGED;
	bitFlags |= ENTITY_EVENT_HIDE;
	bitFlags |= ENTITY_EVENT_UNHIDE;
	bitFlags |= ENTITY_EVENT_INVISIBLE;
	bitFlags |= ENTITY_EVENT_VISIBLE;

	return bitFlags;
}

void CMeldDecalComponent::Spawn()
{
	if (!m_pRenderNode)
		m_pRenderNode.reset(new CMeldDecalRenderNode());

	// The node is not in a slot of the entity, so the component passes on what a slot would
	const bool bHidden = m_pEntity->IsHidden() || m_pEntity->IsInvisible();
	m_pRenderNode->SetRndFlags(ERF_HIDDEN, bHidden);

	SMeldDecalProperties properties;
	properties.m_opacity = m_opacity;
	properties.m_range = max(m_range.value, 0.001f);
	properties.m_border = max(m_border.value, 0.01f);
	properties.m_angleInfluence = m_angleInfluence;
	properties.m_angleSharpness = max(m_angleSharpness.value, 0.05f);
	properties.m_diffuse = m_diffuseOpacity;
	properties.m_normal = m_normalOpacity;
	properties.m_specular = m_specularOpacity;

	// the box of the decal is the unit box in this transform
	m_pRenderNode->SetParams(GetWorldTransformMatrix(), properties);
}

void CMeldDecalComponent::Remove()
{
	m_pRenderNode.reset();
}

#ifndef RELEASE
void CMeldDecalComponent::Render(const IEntity& entity, const IEntityComponent& component, SEntityPreviewContext& context) const
{
	if (context.bSelected)
	{
		const ColorB color = context.debugDrawInfo.color;
		const ColorB areaColor = ColorB(255, 160, 0);

		const Matrix34 volumeTransform = GetWorldTransformMatrix();

		IRenderAuxGeom* pAuxRenderer = gEnv->pAuxGeomRenderer;

		// The box in which the models are melded, and its inner part where the effect has its full strength
		const float inner = 1.0f - clamp_tpl(m_border.value, 0.01f, 1.0f);
		pAuxRenderer->DrawAABB(AABB(Vec3(-1, -1, -1), Vec3(1, 1, 1)), volumeTransform, false, color, eBBD_Faceted);
		pAuxRenderer->DrawAABB(AABB(Vec3(-inner, -inner, -inner), Vec3(inner, inner, inner)), volumeTransform, false, areaColor, eBBD_Faceted);

		// Normal of the decal: the model whose surfaces face it more gets the bigger share
		const Vec3 center = volumeTransform.GetTranslation();
		pAuxRenderer->DrawLine(center, areaColor, center + volumeTransform.GetColumn2(), areaColor, 3.0f);
	}
}
#endif
}
}
