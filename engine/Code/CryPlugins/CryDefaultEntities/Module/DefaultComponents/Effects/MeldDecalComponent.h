#pragma once

#include "MeldDecalRenderNode.h"

#include <CryRenderer/IRenderer.h>
#include <CryRenderer/IShader.h>

#include <CrySchematyc/MathTypes.h>
#include <CrySchematyc/Env/IEnvRegistrar.h>
#include <CrySerialization/Decorators/Range.h>

class CPlugin_CryDefaultEntities;

namespace Cry
{
	namespace DefaultComponents
	{
		//! Float property with limits like Schematyc::Range, and with a step for the editor: dragging the field changes the
		//! value by one step per pixel, and the default step of 0.1 is far too coarse for values between 0 and 1.
		//! The step is 1 / TStepsPerUnit.
		template<int TMin, int TMax, int TStepsPerUnit>
		struct SMeldRange
		{
			SMeldRange() : value(0) {}
			SMeldRange(float val) : value(val) {}

			operator float() const { return value; }
			operator float&() { return value; }
			void operator=(const float other) { value = other; }
			bool operator==(const SMeldRange& rhs) const { return value == rhs.value; }

			float value;
		};

		template<int TMin, int TMax, int TStepsPerUnit>
		inline void ReflectType(Schematyc::CTypeDesc<SMeldRange<TMin, TMax, TStepsPerUnit>>& desc)
		{
			desc.SetGUID("{6D0C2F4B-8A53-4E0E-9B7A-2C41E6F3A915}"_cry_guid);
			desc.SetLabel("Range");
		}

		template<int TMin, int TMax, int TStepsPerUnit>
		inline bool Serialize(Serialization::IArchive& archive, SMeldRange<TMin, TMax, TStepsPerUnit>& value, const char* szName, const char* szLabel)
		{
			return archive(Serialization::Range(value.value, float(TMin), float(TMax), 1.0f / float(TStepsPerUnit)), szName, szLabel);
		}

		//! Meld decal: placed like a decal over the seam between two or more models, it makes them look like one piece.
		//! It is not a decal of the engine, it is only used like one (see CMeldDecalRenderNode).
		//! It works like the soft depth test of the terrain layers, with every model in the role of the terrain: around
		//! the line where two models intersect, the part of a model which is buried in the other one shows through the
		//! surface of that one, with its own material at that very place. Nothing is moved and no surface is made up, so
		//! models which only touch or lie next to each other are not changed: they have to intersect.
		//!
		//! The transform of the entity controls it:
		//!   Position / Scale - the box in which this happens. Towards its sides the effect fades out.
		//!   Rotation - turns the box, and sets the shares of the models: the one whose surfaces are more parallel to
		//!   the decal (its Z axis is the normal) gets more. The materials themselves do not move with the rotation.
		//! Blend Distance sets how far from the intersection line the materials reach into each other.
		//!
		//! The models have to use the Illum shader and must not have "Ignore Terrain Layer Blending" set.
		class CMeldDecalComponent
			: public IEntityComponent
#ifndef RELEASE
			, public IEntityComponentPreviewer
#endif
		{
		protected:
			friend CPlugin_CryDefaultEntities;
			static void Register(Schematyc::CEnvRegistrationScope& componentScope);

			// IEntityComponent
			virtual void Initialize() final;
			virtual void OnShutDown() final { Remove(); }

			virtual void ProcessEvent(const SEntityEvent& event) final;
			virtual Cry::Entity::EventFlags GetEventMask() const final;
			// ~IEntityComponent

#ifndef RELEASE
			// IEntityComponentPreviewer
			virtual IEntityComponentPreviewer* GetPreviewer() final { return this; }
			virtual void SerializeProperties(Serialization::IArchive& archive) final {}
			virtual void Render(const IEntity& entity, const IEntityComponent& component, SEntityPreviewContext& context) const final;
			// ~IEntityComponentPreviewer
#endif

		public:
			virtual ~CMeldDecalComponent() {}

			static void ReflectType(Schematyc::CTypeDesc<CMeldDecalComponent>& desc)
			{
				desc.SetGUID("{579E89A9-E4C5-4831-B983-48D2F8559959}"_cry_guid);
				desc.SetEditorCategory("Effects");
				desc.SetLabel("Meld Decal");
				desc.SetDescription("Makes the models inside its box look like one piece: around the lines where they intersect, their materials are blended into each other.");
				desc.SetComponentFlags({ IEntityComponent::EFlags::Transform, IEntityComponent::EFlags::Socket, IEntityComponent::EFlags::Attach, IEntityComponent::EFlags::ClientOnly });

				desc.AddMember(&CMeldDecalComponent::m_range, 'rang', "BlendDistance", "Blend Distance", "How far from the line where two models intersect their materials reach into each other, in meters", 0.15f);
				desc.AddMember(&CMeldDecalComponent::m_opacity, 'opac', "Opacity", "Opacity", "Overall strength", 1.f);
				desc.AddMember(&CMeldDecalComponent::m_diffuseOpacity, 'diff', "DiffuseOpacity", "Diffuse", "How much of the diffuse color is blended", 1.f);
				desc.AddMember(&CMeldDecalComponent::m_normalOpacity, 'norm', "NormalOpacity", "Normal", "How much of the normals (normal maps) is blended", 1.f);
				desc.AddMember(&CMeldDecalComponent::m_specularOpacity, 'spec', "SpecularOpacity", "Specular", "How much of smoothness and reflectance is blended", 1.f);
				desc.AddMember(&CMeldDecalComponent::m_border, 'bord', "Border", "Border", "Outer part of the box in which the effect fades out", 0.3f);
				desc.AddMember(&CMeldDecalComponent::m_angleInfluence, 'angi', "AngleInfluence", "Angle Influence", "0: the models get equal shares. 1: the model whose surfaces are more parallel to the decal gets more", 1.f);
				desc.AddMember(&CMeldDecalComponent::m_angleSharpness, 'angs', "AngleSharpness", "Angle Sharpness", "Higher values make the more parallel model win faster", 1.f);
			}

			//! Creates or updates the overlay. Called automatically when the transform or a property changes.
			virtual void Spawn();
			virtual void Remove();

			virtual void SetBlendDistance(float range) { m_range = range; }
			float GetBlendDistance() const { return m_range; }

			virtual void SetOpacity(float opacity) { m_opacity = opacity; }
			float GetOpacity() const { return m_opacity; }

			virtual void SetChannelOpacity(float diffuse, float normal, float specular) { m_diffuseOpacity = diffuse; m_normalOpacity = normal; m_specularOpacity = specular; }
			virtual void SetBorder(float border) { m_border = border; }
			virtual void SetWeighting(float angleInfluence, float angleSharpness) { m_angleInfluence = angleInfluence; m_angleSharpness = angleSharpness; }

		protected:
			// the last number is how many pixels of dragging change the value by 1
			SMeldRange<0, 4, 500>  m_range = 0.15f;
			SMeldRange<0, 1, 250>  m_opacity = 1.f;
			SMeldRange<0, 1, 250>  m_diffuseOpacity = 1.f;
			SMeldRange<0, 1, 250>  m_normalOpacity = 1.f;
			SMeldRange<0, 1, 250>  m_specularOpacity = 1.f;
			SMeldRange<0, 1, 250>  m_border = 0.3f;
			SMeldRange<0, 1, 250>  m_angleInfluence = 1.f;
			SMeldRange<0, 16, 25>  m_angleSharpness = 1.f;

			// the overlay; drawn by the engine, owned by the component
			std::unique_ptr<CMeldDecalRenderNode> m_pRenderNode;
		};
	}
}
