#pragma once

#include <Cry3DEngine/I3DEngine.h>
#include <Cry3DEngine/IRenderNode.h>
#include <Cry3DEngine/IMaterial.h>
#include <CryRenderer/IRenderMesh.h>

#include <vector>

namespace Cry
{
namespace DefaultComponents
{
//! Parameters of a meld decal, see CMeldDecalRenderNode.
struct SMeldDecalProperties
{
	float m_opacity        = 1.0f;  //!< Overall strength.
	float m_range          = 0.15f; //!< Blend distance: how far from the line where two models intersect their materials reach into each other, in meters.
	float m_border         = 0.3f;  //!< Outer part of the box in which the effect fades out.
	float m_angleInfluence = 1.0f;  //!< 0: the models get equal shares. 1: the model whose surfaces are more parallel to the decal gets more.
	float m_angleSharpness = 1.0f;  //!< Higher values make the more parallel model win faster.
	float m_diffuse        = 1.0f;  //!< How much of the diffuse color is blended.
	float m_normal         = 1.0f;  //!< How much of the normals (normal maps) is blended.
	float m_specular       = 1.0f;  //!< How much of smoothness and reflectance is blended.
};

//! Makes the models inside its box look like one piece around the lines where they intersect. It works like the
//! soft depth test of the terrain layers (%SOFT_DEPTH_TEST in Terrain.cfx), with every model in the role of the terrain:
//!
//! The triangles of the models inside the box are copied and drawn again, where they are, as an overlay into the
//! G-buffer, with the material and the texture coordinates of their model. The shader of the overlay (MeldDecal.cfx,
//! Illum with a soft depth test) depth tests them as if they were closer to the camera, so they also cover what lies up
//! to the blend distance in front of them, and fades them by how close the two surfaces are. So the part of a model
//! which is buried in another model shows through the surface of that model: fully at the intersection line, not at all
//! one blend distance away from it. No geometry is moved or made up, and where nothing intersects nothing changes.
//!
//!   box (the unit box in the matrix) - where this happens. The overlay fades out towards the sides of the box.
//!   blend distance                   - how far from the intersection line the materials reach into each other
//!   rotation                         - only the shares of the models: the one whose surfaces are more parallel to the
//!                                      Z axis of the matrix gets more. At an intersection line both sides show the
//!                                      same mix, by these shares.
//!
//! A copy also covers the model it was copied from, where it draws the same material over itself. The alpha of the
//! layers is set with that in mind (see BuildLayers), which is why the overlay has to look exactly like the model.
//!
//! It is not a decal of the engine, it is only used like one: a render node of its own, which needs nothing but the
//! public interfaces of the engine and the MeldDecal shader. It is created, changed and deleted on the main thread,
//! which is also where it is drawn.
class CMeldDecalRenderNode final : public IRenderNode
{
public:
	CMeldDecalRenderNode();
	virtual ~CMeldDecalRenderNode();

	//! Sets the box and the parameters and puts the node into the scene. The overlay is made again the next time it is drawn.
	void SetParams(const Matrix34& matrix, const SMeldDecalProperties& properties);

	// IRenderNode
	virtual EERType          GetRenderNodeType() const override                 { return eERType_GameEffect; }
	virtual const char*      GetEntityClassName() const override                { return "MeldDecal"; }
	virtual const char*      GetName() const override                           { return "MeldDecal"; }
	virtual Vec3             GetPos(bool bWorldOnly = true) const override      { return m_matrix.GetTranslation(); }
	virtual void             Render(const SRendParams& rParam, const SRenderingPassInfo& passInfo) override;
	virtual IPhysicalEntity* GetPhysics() const override                        { return nullptr; }
	virtual void             SetPhysics(IPhysicalEntity*) override              {}
	virtual void             SetMaterial(IMaterial* pMat) override              {}
	virtual IMaterial*       GetMaterial(Vec3* pHitPos = nullptr) const override;
	virtual IMaterial*       GetMaterialOverride() const override               { return nullptr; }
	virtual float            GetMaxViewDist() const override;
	virtual void             GetMemoryUsage(ICrySizer* pSizer) const override   {}
	virtual const AABB       GetBBox() const override                           { return m_WSBBox; }
	virtual void             FillBBox(AABB& aabb) const override                { aabb = m_WSBBox; }
	virtual void             SetBBox(const AABB& WSBBox) override               { m_WSBBox = WSBBox; }
	virtual void             OffsetPosition(const Vec3& delta) override;
	// the engine must not delete it when a level is unloaded, it belongs to the component
	virtual bool             IsAllocatedOutsideOf3DEngineDLL() override         { return true; }
	// ~IRenderNode

private:
	// An overlay made of the triangles of the models inside the box, one mesh per model and material
	struct SLayer
	{
		_smart_ptr<IMaterial>   pMaterial;   // variant of the model's material which can be drawn as an overlay blended by vertex alpha
		_smart_ptr<IRenderMesh> pRenderMesh;
		int                     sortOffset;  // copies of the same model share one, models are drawn in their order
	};

	// What the overlay was made from. Only compared, to see when it has to be made again.
	struct SSourceState
	{
		const IRenderNode* pNode;
		const IStatObj*    pStatObj;
		const IMaterial*   pMaterial;
		Matrix34           matrix;
	};

	AABB       GetRegionBox() const;
	void       GetSources(std::vector<IRenderNode*>& nodes, std::vector<SSourceState>& states) const;
	bool       HaveSourcesChanged() const;
	void       BuildLayers();
	void       UpdateMaterials();
	IMaterial* GetLayerMaterial(IMaterial* pSourceMaterial);

private:
	Matrix34             m_matrix;
	AABB                 m_WSBBox;
	SMeldDecalProperties m_properties;

	std::vector<SLayer>                                                  m_layers;
	std::vector<std::pair<_smart_ptr<IMaterial>, _smart_ptr<IMaterial>>> m_materialCache; // source material -> overlay variant
	std::vector<SSourceState>                                            m_sourceStates;
	Vec3                 m_origin;
	bool                 m_dirty;
	bool                 m_incomplete;   // a model had no mesh yet (streaming), the build is repeated later
	uint32               m_retryFrameId;
};
}
}
