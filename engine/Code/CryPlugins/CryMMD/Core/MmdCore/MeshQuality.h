// MmdCore - mesh quality findings for the report (never modifies the mesh).
#pragma once

#include "Json.h"
#include "Pmx.h"

#include <cstddef>
#include <string>
#include <vector>

namespace mmd
{

struct MaterialQuality
{
	std::size_t triangles = 0;
	std::size_t indexDegenerate = 0;      //!< two corners use the same vertex index
	std::size_t zeroArea = 0;             //!< distinct indices, but the triangle has (numerically) no area
	std::size_t duplicateSameIndices = 0; //!< extra copies of a triangle with the same indices and winding
	std::size_t duplicateSamePositions = 0; //!< extra copies with different indices but identical positions and winding
	std::size_t oppositeCoincident = 0;   //!< triangles that have an exactly coincident partner with opposite winding
};

struct CoincidentPair
{
	int         materialA = -1, materialB = -1;
	std::size_t count = 0; //!< number of triangle pairs
};

struct MeshQualityReport
{
	std::vector<MaterialQuality> perMaterial;      //!< PMX material order
	std::vector<CoincidentPair>  coincidentPairs;  //!< opposite-winding coincident pairs grouped by material pair
	std::size_t                  orphanVertices = 0; //!< vertices no face references
};

MeshQualityReport AnalyseMeshQuality(const PmxModel& model);

} // namespace mmd
