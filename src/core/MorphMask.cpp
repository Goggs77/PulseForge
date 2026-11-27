#include "core/MorphMask.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace pf {

namespace {

constexpr float kTau = 6.28318530718f;

Vector2 add(Vector2 a, Vector2 b) { return Vector2{a.x + b.x, a.y + b.y}; }
Vector2 sub(Vector2 a, Vector2 b) { return Vector2{a.x - b.x, a.y - b.y}; }
Vector2 mul(Vector2 value, float scale) { return Vector2{value.x * scale, value.y * scale}; }
Vector2 mix(Vector2 a, Vector2 b, float t) {
    return Vector2{a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t};
}
float cross(Vector2 a, Vector2 b, Vector2 c) {
    return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
}
float distanceSquared(Vector2 a, Vector2 b) {
    const float dx = b.x - a.x;
    const float dy = b.y - a.y;
    return dx * dx + dy * dy;
}
Vector2 closestOnSegment(Vector2 point, Vector2 a, Vector2 b) {
    const Vector2 segment = sub(b, a);
    const float lengthSquared = segment.x * segment.x + segment.y * segment.y;
    if (lengthSquared <= 1.0e-12f) return a;
    const Vector2 relative = sub(point, a);
    const float t =
        std::clamp((relative.x * segment.x + relative.y * segment.y) / lengthSquared, 0.0f,
                   1.0f);
    return add(a, mul(segment, t));
}
std::vector<Vector2> convexHull(std::vector<Vector2> points) {
    float minX = points.empty() ? 0.0f : points.front().x;
    float maxX = minX;
    float minY = points.empty() ? 0.0f : points.front().y;
    float maxY = minY;
    for (const Vector2 point : points) {
        minX = std::min(minX, point.x);
        maxX = std::max(maxX, point.x);
        minY = std::min(minY, point.y);
        maxY = std::max(maxY, point.y);
    }
    const float extent = std::max(maxX - minX, maxY - minY);
    const float epsilon = std::max(1.0e-6f, extent * 1.0e-5f);
    const float epsilonSquared = epsilon * epsilon;
    std::sort(points.begin(), points.end(), [](Vector2 a, Vector2 b) {
        return a.x < b.x || (a.x == b.x && a.y < b.y);
    });
    points.erase(std::unique(points.begin(), points.end(), [&](Vector2 a, Vector2 b) {
                     return distanceSquared(a, b) <= epsilonSquared;
                 }),
                 points.end());
    if (points.size() < 3) return {};
    auto collinear = [&](Vector2 a, Vector2 b, Vector2 c) {
        const float ab = std::max(epsilonSquared, distanceSquared(a, b));
        const float bc = std::max(epsilonSquared, distanceSquared(b, c));
        const float sineSquared =
            cross(a, b, c) * cross(a, b, c) / (ab * bc);
        constexpr float kSineTolerance = 4.0e-8f;  // sin(angle) ~ 2e-4
        return sineSquared <= kSineTolerance;
    };
    std::vector<Vector2> hull;
    hull.reserve(points.size() * 2);
    for (const Vector2 point : points) {
        while (hull.size() >= 2 &&
               (cross(hull[hull.size() - 2], hull.back(), point) <= 0.0f ||
                collinear(hull[hull.size() - 2], hull.back(), point))) {
            hull.pop_back();
        }
        hull.push_back(point);
    }
    const size_t lowerSize = hull.size();
    for (size_t i = points.size() - 1; i-- > 0;) {
        while (hull.size() > lowerSize &&
               (cross(hull[hull.size() - 2], hull.back(), points[i]) <= 0.0f ||
                collinear(hull[hull.size() - 2], hull.back(), points[i]))) {
            hull.pop_back();
        }
        hull.push_back(points[i]);
    }
    hull.pop_back();
    bool changed = true;
    while (changed && hull.size() >= 3) {
        changed = false;
        for (size_t i = 0; i < hull.size(); ++i) {
            const size_t previous = (i + hull.size() - 1) % hull.size();
            const size_t next = (i + 1) % hull.size();
            if (distanceSquared(hull[previous], hull[i]) <= epsilonSquared ||
                distanceSquared(hull[i], hull[next]) <= epsilonSquared ||
                collinear(hull[previous], hull[i], hull[next])) {
                hull.erase(hull.begin() + static_cast<long>(i));
                changed = true;
                break;
            }
        }
    }
    return hull.size() >= 3 ? hull : std::vector<Vector2>{};
}

float signedArea(const std::vector<Vector2> &points) {
    float area = 0.0f;
    for (size_t i = 0; i < points.size(); ++i) {
        const Vector2 a = points[i];
        const Vector2 b = points[(i + 1) % points.size()];
        area += a.x * b.y - b.x * a.y;
    }
    return area * 0.5f;
}

Vector2 pointOnHull(const std::vector<Vector2> &hull, float arc) {
    float perimeter = 0.0f;
    for (size_t i = 0; i < hull.size(); ++i) {
        const Vector2 segment = sub(hull[(i + 1) % hull.size()], hull[i]);
        perimeter += std::hypot(segment.x, segment.y);
    }
    if (perimeter <= 1.0e-8f) return hull.front();
    arc = std::fmod(arc, perimeter);
    if (arc < 0.0f) arc += perimeter;
    for (size_t i = 0; i < hull.size(); ++i) {
        const Vector2 a = hull[i];
        const Vector2 b = hull[(i + 1) % hull.size()];
        const Vector2 segment = sub(b, a);
        const float length = std::hypot(segment.x, segment.y);
        if (arc <= length) return add(a, mul(segment, arc / std::max(length, 1.0e-8f)));
        arc -= length;
    }
    return hull.front();
}

float hullArcForPoint(const std::vector<Vector2> &hull, Vector2 point) {
    float cumulative = 0.0f;
    float bestArc = 0.0f;
    float bestDistance = std::numeric_limits<float>::max();
    for (size_t i = 0; i < hull.size(); ++i) {
        const Vector2 a = hull[i];
        const Vector2 b = hull[(i + 1) % hull.size()];
        const Vector2 segment = sub(b, a);
        const float length = std::hypot(segment.x, segment.y);
        const Vector2 candidate = closestOnSegment(point, a, b);
        const float distance = distanceSquared(point, candidate);
        if (distance < bestDistance) {
            bestDistance = distance;
            const float t =
                length > 1.0e-8f
                    ? (candidate.x - a.x) * segment.x / (length * length) +
                          (candidate.y - a.y) * segment.y / (length * length)
                    : 0.0f;
            bestArc = cumulative + std::clamp(t, 0.0f, 1.0f) * length;
        }
        cumulative += length;
    }
    return bestArc;
}

Vector2 cubic(Vector2 p0, Vector2 p1, Vector2 p2, Vector2 p3, float t) {
    const float u = 1.0f - t;
    const float w0 = u * u * u;
    const float w1 = 3.0f * u * u * t;
    const float w2 = 3.0f * u * t * t;
    const float w3 = t * t * t;
    return Vector2{
        p0.x * w0 + p1.x * w1 + p2.x * w2 + p3.x * w3,
        p0.y * w0 + p1.y * w1 + p2.y * w2 + p3.y * w3,
    };
}

void setDefaultStar(Param *param) {
    param->regionPoints.clear();
    param->regionTangents.clear();
    constexpr int count = 10;
    for (int i = 0; i < count; ++i) {
        const float angle = -1.57079632679f + kTau * static_cast<float>(i) / count;
        const float radius = i % 2 == 0 ? 0.36f : 0.16f;
        param->regionPoints.push_back(
            Vector2{0.5f + std::cos(angle) * radius, 0.5f + std::sin(angle) * radius});
    }
    for (int i = 0; i < count; ++i) {
        const Vector2 previous = param->regionPoints[static_cast<size_t>((i + count - 1) % count)];
        const Vector2 next = param->regionPoints[static_cast<size_t>((i + 1) % count)];
        param->regionTangents.push_back(mul(sub(next, previous), 0.14f));
    }
}

}  // namespace

Param makeMorphMaskParam(const std::string &key, const std::string &label,
                         const std::string &group) {
    Param param;
    param.key = key;
    param.label = label;
    param.kind = ParamKind::Region;
    param.group = group;
    setDefaultStar(&param);
    return param;
}

void normalizeMorphMask(Param *param) {
    if (!param) return;
    if (param->regionPoints.size() < 3) setDefaultStar(param);
    if (param->regionPoints.size() > static_cast<size_t>(kMorphMaskMaxPoints)) {
        param->regionPoints.resize(static_cast<size_t>(kMorphMaskMaxPoints));
    }
    for (Vector2 &point : param->regionPoints) {
        point.x = std::clamp(std::isfinite(point.x) ? point.x : 0.5f, 0.0f, 1.0f);
        point.y = std::clamp(std::isfinite(point.y) ? point.y : 0.5f, 0.0f, 1.0f);
    }
    param->regionTangents.resize(param->regionPoints.size(), Vector2{});
    for (Vector2 &tangent : param->regionTangents) {
        tangent.x = std::clamp(std::isfinite(tangent.x) ? tangent.x : 0.0f, -1.0f, 1.0f);
        tangent.y = std::clamp(std::isfinite(tangent.y) ? tangent.y : 0.0f, -1.0f, 1.0f);
    }
}

MorphMaskGeometry evaluateMorphMask(const Param &region, float convexity, float scale,
                                    float smoothness, float interpolationSmoothness,
                                    int centreMode) {
    MorphMaskGeometry result;
    const std::vector<Vector2> &source = region.regionPoints;
    const size_t count = std::min<size_t>(source.size(), kMorphMaskMaxPoints);
    if (count < 3) return result;

    convexity = std::clamp(convexity, 0.0f, 1.0f);
    scale = std::clamp(scale, 0.0f, 5.0f);
    smoothness = std::clamp(smoothness, 0.0f, 1.0f);
    interpolationSmoothness = std::clamp(interpolationSmoothness, 0.0f, 1.0f);

    result.points.resize(count);
    result.tangents.resize(count);
    std::vector<Vector2> hull = convexHull(source);
    if (hull.size() >= 3 &&
        ((signedArea(source) < 0.0f) != (signedArea(hull) < 0.0f))) {
        std::reverse(hull.begin(), hull.end());
    }
    float perimeter = 0.0f;
    for (size_t i = 0; i < hull.size(); ++i) {
        const Vector2 segment = sub(hull[(i + 1) % hull.size()], hull[i]);
        perimeter += std::hypot(segment.x, segment.y);
    }
    const float startArc = hull.size() >= 3 ? hullArcForPoint(hull, source[0]) : 0.0f;
    for (size_t i = 0; i < count; ++i) {
        const Vector2 current = source[i];
        const Vector2 convexPoint =
            hull.size() >= 3
                ? pointOnHull(hull, startArc + perimeter * static_cast<float>(i) /
                                                  static_cast<float>(count))
                : current;
        result.points[i] = mix(current, convexPoint, convexity);
        result.tangents[i] =
            i < region.regionTangents.size() ? region.regionTangents[i] : Vector2{};
    }

    result.centre = Vector2{0.5f, 0.5f};
    if (centreMode == 0) {
        result.centre = Vector2{};
        for (const Vector2 point : result.points) {
            result.centre.x += point.x;
            result.centre.y += point.y;
        }
        result.centre = mul(result.centre, 1.0f / static_cast<float>(count));
    }
    for (size_t i = 0; i < count; ++i) {
        result.points[i] =
            add(result.centre, mul(sub(result.points[i], result.centre), scale));
        result.tangents[i] = mul(result.tangents[i], scale);
    }

    const int steps = std::clamp(
        1 + static_cast<int>(std::lround(interpolationSmoothness *
                                         static_cast<float>(kMorphMaskMaxSegmentsPerCurve - 1))),
        1, kMorphMaskMaxSegmentsPerCurve);
    result.boundary.reserve(count * static_cast<size_t>(steps));
    for (size_t i = 0; i < count; ++i) {
        const size_t next = (i + 1) % count;
        const Vector2 p0 = result.points[i];
        const Vector2 p1 = result.points[next];
        const Vector2 c1 = add(p0, mul(result.tangents[i], smoothness));
        const Vector2 c2 = sub(p1, mul(result.tangents[next], smoothness));
        for (int step = 0; step < steps; ++step) {
            const float t = static_cast<float>(step) / static_cast<float>(steps);
            result.boundary.push_back(cubic(p0, c1, c2, p1, t));
        }
    }
    return result;
}

}  // namespace pf
