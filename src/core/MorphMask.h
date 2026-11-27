// Persisted point/tangent geometry and CPU tessellation for the Morph Mask block.
#pragma once

#include <vector>

#include "core/Port.h"

namespace pf {

constexpr int kMorphMaskMaxPoints = 12;
constexpr int kMorphMaskMaxSegmentsPerCurve = 100;

struct MorphMaskGeometry {
    std::vector<Vector2> points;
    std::vector<Vector2> tangents;
    std::vector<Vector2> boundary;
    Vector2 centre{};
};

Param makeMorphMaskParam(const std::string &key, const std::string &label,
                         const std::string &group = std::string());
void normalizeMorphMask(Param *param);
MorphMaskGeometry evaluateMorphMask(const Param &region, float convexity, float scale,
                                    float smoothness, float interpolationSmoothness,
                                    int centreMode);

}  // namespace pf
