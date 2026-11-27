// View-space placement helpers for newly spawned graph blocks.
#pragma once

#include <algorithm>

#include "raylib.h"

namespace pf {

// Returns the world-space top-left for a block so its screen-space rectangle
// stays inside the visible canvas. Pan is in screen pixels; node dimensions and
// the returned position are in world units.
inline Vector2 graphNodeSpawnPosition(Rectangle viewport, float panX, float panY, float zoom,
                                      float nodeWidth, float nodeHeight, int sequence,
                                      float screenMargin) {
    zoom = std::max(0.05f, zoom);
    screenMargin = std::max(0.0f, screenMargin);
    const float staggerX = static_cast<float>(sequence % 7 - 3) * 4.0f;
    const float staggerY = static_cast<float>(sequence % 5 - 2) * 6.0f;
    const float screenCentreX = viewport.x + viewport.width * 0.5f + staggerX;
    const float screenCentreY = viewport.y + viewport.height * 0.5f + staggerY;

    float x = (screenCentreX - viewport.x - panX) / zoom - nodeWidth * 0.5f;
    float y = (screenCentreY - viewport.y - panY) / zoom - nodeHeight * 0.5f;
    const float margin = screenMargin / zoom;
    const float visibleWidth = viewport.width / zoom;
    const float visibleHeight = viewport.height / zoom;

    auto keepVisible = [&](float position, float nodeSize, float visibleSize, float pan) {
        const float visibleStart = -pan / zoom;
        if (nodeSize + margin * 2.0f <= visibleSize) {
            return std::clamp(position, visibleStart + margin,
                              visibleStart + visibleSize - margin - nodeSize);
        }
        // At extreme zoom an oversized block cannot fit completely; centre it
        // so as much of its body as possible remains visible.
        return visibleStart + (visibleSize - nodeSize) * 0.5f;
    };
    x = keepVisible(x, nodeWidth, visibleWidth, panX);
    y = keepVisible(y, nodeHeight, visibleHeight, panY);
    return Vector2{x, y};
}

}  // namespace pf
