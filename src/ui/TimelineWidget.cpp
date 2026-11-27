// Timeline: audio overview, time ruler and playhead scrubbing.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

#include "render/Palette.h"
#include "ui/App.h"

namespace pf {

namespace {

float kRulerHeight() { return ui::s(22.0f); }
float kWaveHeight() { return ui::s(70.0f); }
float kLaneHeight() { return ui::s(34.0f); }
float kHandleWidth() { return ui::s(9.0f); }
// Left margin: the time ruler starts here, and the automation lanes use it for their
// names.
float kGutter() { return ui::s(128.0f); }

std::string formatTime(double seconds) {
    const int minutes = static_cast<int>(seconds) / 60;
    const double rest = seconds - minutes * 60;
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%d:%05.2f", minutes, rest);
    return buffer;
}

float automationY(const Rectangle &lane, float value) {
    const float pad = ui::s(4.0f);
    return lane.y + lane.height - pad -
           std::clamp(value, 0.0f, 1.0f) * std::max(0.0f, lane.height - pad * 2.0f);
}

void drawAutomationCurve(const Rectangle &lane, const Rectangle &area, const Param &curve,
                         bool slice, bool loop, double start, double finish, double duration,
                         double loopFraction, Color colour) {
    auto timeToX = [&](double seconds) {
        return area.x + static_cast<float>(seconds / std::max(1e-6, duration)) * area.width;
    };
    const auto drawDomain = [&](double domainStart, double domainEnd, double curveSpan) {
        if (std::fabs(domainEnd - domainStart) < 1.0e-9) return;
        const float x0 = timeToX(domainStart);
        const float x1 = timeToX(domainEnd);
        const int points = std::clamp(
            static_cast<int>(std::ceil(std::fabs(x1 - x0) / std::max(1.0f, ui::s(2.0f)))),
            16, 128);
        Vector2 previous{};
        for (int i = 0; i <= points; ++i) {
            const double amount = static_cast<double>(i) / points;
            const double time = domainStart + (domainEnd - domainStart) * amount;
            const double position =
                std::clamp((time - domainStart) /
                               (std::fabs(curveSpan) > 1.0e-9 ? curveSpan : 1.0),
                           0.0, 1.0);
            const Vector2 point{timeToX(time), automationY(lane, curve.evalCurve(position))};
            if (i > 0) DrawLineEx(previous, point, ui::s(1.6f), colour);
            previous = point;
        }
    };
    const auto marker = [&](double seconds, double normalizedTime) {
        const float x = timeToX(seconds);
        const float y = automationY(lane, curve.evalCurve(normalizedTime));
        DrawCircleV(Vector2{x, y}, ui::s(2.7f), colour);
        DrawCircleLinesV(Vector2{x, y}, ui::s(2.7f), palette::withAlpha(BLACK, 0.65f));
    };

    if (slice) {
        drawDomain(start, finish, finish - start);
        for (const Keyframe &key : curve.keys) {
            marker(start + key.time * (finish - start), key.time);
        }
    } else if (loop) {
        const double loopSpan = std::max(1.0e-4, loopFraction) * duration;
        for (double domainStart = 0.0; domainStart < duration - 1.0e-9;
             domainStart += loopSpan) {
            const double domainEnd = std::min(duration, domainStart + loopSpan);
            drawDomain(domainStart, domainEnd, loopSpan);
            for (const Keyframe &key : curve.keys) {
                const double markerTime = domainStart + key.time * loopSpan;
                if (markerTime <= domainEnd + 1.0e-9) marker(markerTime, key.time);
            }
        }
    } else {
        drawDomain(0.0, duration, duration);
        for (const Keyframe &key : curve.keys) marker(key.time * duration, key.time);
    }
}

}  // namespace

void drawTimeline(UiState &state, Rectangle bounds) {
    const ui::Theme &t = ui::theme();
    Project &project = state.project;
    const double duration = project.effectiveDuration(state.clip.duration());

    ui::panel(bounds);
    char header[160];
    std::snprintf(header, sizeof(header), "Timeline  -  %.2f s @ %.0f fps  -  %d frames",
                  duration, project.video.fps,
                  static_cast<int>(std::ceil(duration * project.video.fps)));
    ui::drawText(Rectangle{bounds.x + ui::s(10.0f), bounds.y, bounds.width - ui::s(20.0f), ui::s(26.0f)}, header, 14.0f,
                 t.text, ui::Align::Left);

    const Rectangle area{bounds.x + kGutter(), bounds.y + ui::s(28.0f),
                         bounds.width - kGutter() - ui::s(12.0f),
                         bounds.height - ui::s(34.0f)};
    if (area.width < ui::s(40.0f) || area.height < ui::s(40.0f)) return;
    const Rectangle ruler{area.x, area.y, area.width, kRulerHeight()};
    const Rectangle wave{area.x, area.y + kRulerHeight(), area.width,
                         std::min(kWaveHeight(), area.height - kRulerHeight() - ui::s(4.0f))};
    const Rectangle lanes{area.x, wave.y + wave.height + ui::s(4.0f), area.width,
                          std::max(0.0f, area.y + area.height -
                                             (wave.y + wave.height + ui::s(4.0f)))};

    auto timeToX = [&](double seconds) {
        return area.x + static_cast<float>(seconds / std::max(1e-6, duration)) * area.width;
    };
    auto xToTime = [&](float x) {
        return std::clamp(static_cast<double>((x - area.x) / area.width) * duration, 0.0, duration);
    };

    // ---- ruler ------------------------------------------------------------
    DrawRectangleRounded(ruler, 0.3f, 4, palette::modulate(t.panelAlt, 0.9f));
    const double fps = std::max(1.0, project.video.fps);
    double step = 1.0;
    const double candidates[] = {0.1, 0.25, 0.5, 1.0, 2.0, 5.0, 10.0, 15.0, 30.0, 60.0};
    for (double candidate : candidates) {
        if (static_cast<float>(candidate / duration) * area.width > ui::s(64.0f)) {
            step = candidate;
            break;
        }
        step = candidate;
    }
    for (double time = 0.0; time <= duration + 1e-9; time += step) {
        const float x = timeToX(time);
        DrawLine(static_cast<int>(x), static_cast<int>(ruler.y + ruler.height * 0.45f),
                 static_cast<int>(x), static_cast<int>(ruler.y + ruler.height),
                 palette::withAlpha(t.textDim, 0.85f));
        ui::drawText(Rectangle{x, ruler.y, ui::s(60.0f), ruler.height * 0.55f},
                     formatTime(time).c_str(), 10.0f, t.textDim);
    }

    // ---- waveform ---------------------------------------------------------
    DrawRectangleRounded(wave, 0.06f, 4, palette::modulate(t.panelAlt, 0.8f));
    const int buckets = state.clip.overviewBuckets();
    if (buckets > 0) {
        const float centerY = wave.y + wave.height * 0.5f;
        const float half = wave.height * 0.46f;
        const int columns = std::max(1, static_cast<int>(wave.width));
        const double clipDuration = state.clip.duration();
        for (int i = 0; i < columns; ++i) {
            const double timelineTime =
                (static_cast<double>(i) + 0.5) / static_cast<double>(columns) * duration;
            const int bucket =
                project.audioOverviewBucketAt(timelineTime, clipDuration, buckets);
            const float x = wave.x + static_cast<float>(i);
            if (bucket < 0) {
                DrawLine(static_cast<int>(x), static_cast<int>(centerY - 1.0f),
                         static_cast<int>(x), static_cast<int>(centerY + 1.0f),
                         palette::withAlpha(t.textDim, 0.22f));
                continue;
            }
            const float lo = state.clip.overviewMin(bucket);
            const float hi = state.clip.overviewMax(bucket);
            if (hi - lo < 0.002f) {
                DrawLine(static_cast<int>(x), static_cast<int>(centerY - 1.0f),
                         static_cast<int>(x), static_cast<int>(centerY + 1.0f),
                         palette::withAlpha(t.accent, 0.35f));
                continue;
            }
            DrawLine(static_cast<int>(x), static_cast<int>(centerY - hi * half),
                     static_cast<int>(x), static_cast<int>(centerY - lo * half),
                     palette::withAlpha(palette::mix(t.accent, t.accentAlt, 0.35f), 0.75f));
        }
    } else {
        ui::drawText(wave, "No audio loaded - use Load audio or drop a file path in the inspector",
                     12.0f, palette::withAlpha(t.textDim, 0.85f), ui::Align::Center);
    }

    // ---- automation lanes ------------------------------------------------
    // Every Automation gets a lane. A full-timeline automation spans the ruler,
    // a Loop repeats its cycle and a Slice shows its Start..Finish region with
    // two draggable boundaries. The curve and keys are rendered in every mode.
    const float laneStep = kLaneHeight() + ui::s(4.0f);
    int automationLanes = 0;
    for (const Node &node : project.graph.nodes) {
        if (node.kind == "mod.automation") ++automationLanes;
    }
    const float laneContent = static_cast<float>(automationLanes) * laneStep;
    const float laneMaxScroll = std::max(0.0f, laneContent - lanes.height);
    // Accept the wheel anywhere below the header, including the gutter with the
    // lane names, so the panel behaves like one list.
    const Rectangle laneViewport{bounds.x, lanes.y, bounds.width, lanes.height};
    if (laneMaxScroll > 0.0f && !ui::inputBlocked() && ui::hovered(laneViewport) &&
        GetMouseWheelMove() != 0.0f) {
        state.timelineScroll -= GetMouseWheelMove() * ui::s(48.0f);
    }
    state.timelineScroll = std::clamp(state.timelineScroll, 0.0f, laneMaxScroll);
    ui::beginScroll(laneViewport);
    float laneY = lanes.y - state.timelineScroll;
    const auto laneHandle = [&](const Rectangle &lane, float x, int end, const Node &node,
                                Color colour) {
        const Rectangle handle{x - kHandleWidth() * 0.5f, lane.y + ui::s(1.0f), kHandleWidth(),
                               lane.height - ui::s(2.0f)};
        const Rectangle grab{handle.x - ui::s(4.0f), lane.y, handle.width + ui::s(8.0f),
                             lane.height};
        const bool active = state.sliceDragNode == node.id && state.sliceDragEnd == end;
        const bool hot =
            active || (!ui::inputBlocked() && ui::hovered(grab) &&
                       GetMouseY() >= laneViewport.y &&
                       GetMouseY() < laneViewport.y + laneViewport.height);
        DrawRectangleRounded(handle, 0.6f, 3, palette::withAlpha(colour, hot ? 1.0f : 0.8f));
        if (!hot) return;
        char label[32];
        std::snprintf(label, sizeof(label), "%.2f s",
                      static_cast<double>(node.pfloat(end == 0 ? "start" : "finish", 0.0f)));
        const Rectangle labelRect{x - ui::s(30.0f), lane.y + ui::s(1.0f), ui::s(60.0f),
                                  lane.height - ui::s(2.0f)};
        DrawRectangleRounded(labelRect, 0.4f, 3, palette::withAlpha(BLACK, 0.6f));
        ui::drawText(labelRect, label, 10.0f, colour, ui::Align::Center);
    };
    for (Node &node : project.graph.nodes) {
        if (node.kind != "mod.automation") continue;
        if (laneY > lanes.y + lanes.height) break;  // below the visible list
        if (laneY + kLaneHeight() < lanes.y) {      // above it (scrolled past)
            laneY += laneStep;
            continue;
        }
        const Rectangle lane{lanes.x, laneY, lanes.width, kLaneHeight()};
        const Color colour = node.pcolor("sliceColor");
        const bool slice = node.pbool("slice", false);
        const bool loop = node.pbool("loop", false);
        const bool selected = state.selectedNode == node.id;
        DrawRectangleRounded(lane, 0.35f, 3,
                             palette::withAlpha(palette::modulate(t.panelAlt, 0.72f), 0.8f));
        if (selected) {
            DrawRectangleRoundedLines(lane, 0.35f, 3, palette::withAlpha(t.accent, 0.9f));
        }
        const double start =
            slice ? std::clamp(static_cast<double>(node.pfloat("start", 0.0f)), 0.0, duration)
                  : 0.0;
        const double finish =
            slice ? std::clamp(static_cast<double>(node.pfloat("finish", 0.0f)), 0.0, duration)
                  : duration;
        // Handles outside the visible timeline (a slice dragged past the end,
        // or a project with no media yet) park on the nearest edge so they stay
        // reachable.
        const float startX = std::clamp(timeToX(start), area.x, area.x + area.width);
        const float finishX = std::clamp(timeToX(finish), area.x, area.x + area.width);
        const float leftX = std::min(startX, finishX);
        const float rightX = std::max(startX, finishX);
        char laneName[112];
        const bool defaultTitle =
            node.title.empty() || (node.def && node.title == node.def->label);
        const char *suffix = !slice && loop ? " [loop]" : "";
        if (defaultTitle) {
            // Several automations usually share the default name; the block id
            // is what the Inspector shows, so it tells them apart.
            std::snprintf(laneName, sizeof(laneName), "%s #%d%s",
                          node.displayTitle().c_str(), node.id, suffix);
        } else {
            std::snprintf(laneName, sizeof(laneName), "%s%s", node.displayTitle().c_str(),
                          suffix);
        }
        ui::drawTextClipped(Rectangle{bounds.x + ui::s(4.0f), lane.y,
                                      kGutter() - ui::s(10.0f), lane.height},
                            laneName, 10.5f, palette::withAlpha(colour, 0.95f),
                            ui::Align::Right);
        if (slice) {
            DrawRectangleRounded(Rectangle{leftX, lane.y + ui::s(2.0f),
                                           std::max(ui::s(2.0f), rightX - leftX),
                                           lane.height - ui::s(4.0f)},
                                 0.6f, 3, palette::withAlpha(colour, 0.22f));
        }
        const Param *curve = node.find("curve");
        if (curve && !curve->keys.empty()) {
            const Color curveColour =
                palette::mix(colour, selected ? t.text : t.accent, selected ? 0.45f : 0.25f);
            drawAutomationCurve(lane, area, *curve, slice, loop, start, finish, duration,
                                std::clamp(static_cast<double>(node.pfloat("loopLength", 1.0f)),
                                           1.0e-4, 1.0),
                                curveColour);
        }
        if (slice) {
            laneHandle(lane, startX, 0, node, colour);
            laneHandle(lane, finishX, 1, node, colour);
        }
        if (!ui::inputBlocked() && IsMouseButtonPressed(MOUSE_BUTTON_LEFT) &&
            ui::hovered(lane) && GetMouseY() >= laneViewport.y &&
            GetMouseY() < laneViewport.y + laneViewport.height) {
            selectNode(state, node.id);
        }
        if (slice && !ui::inputBlocked() && IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) {
            const Rectangle grabs[2] = {
                Rectangle{startX - kHandleWidth() * 0.5f - ui::s(4.0f), lane.y,
                          kHandleWidth() + ui::s(8.0f), lane.height},
                Rectangle{finishX - kHandleWidth() * 0.5f - ui::s(4.0f), lane.y,
                          kHandleWidth() + ui::s(8.0f), lane.height}};
            for (int end = 0; end < 2; ++end) {
                if (!ui::hovered(grabs[end])) continue;
                // A lane can be half scrolled out; only its visible part takes
                // clicks, otherwise the window above would drag it.
                if (std::min(grabs[end].y + grabs[end].height, lanes.y + lanes.height) <=
                    std::max(grabs[end].y, lanes.y)) {
                    continue;
                }
                state.sliceDragNode = node.id;
                state.sliceDragEnd = end;
                state.sliceDragGrab =
                    static_cast<float>(GetMouseX()) - (end == 0 ? startX : finishX);
                selectNode(state, node.id);
                break;
            }
        }
        laneY += laneStep;
    }
    ui::endScroll();
    if (laneMaxScroll > 0.0f) {
        ui::scrollbar(Rectangle{lanes.x + lanes.width + ui::s(2.0f), lanes.y, ui::s(7.0f),
                                lanes.height},
                      &state.timelineScroll, laneContent, lanes.height);
    }
    // Dragging a handle writes the block's Start/Finish; the handles snap to
    // video frames so a slice boundary lands on a rendered frame.
    if (state.sliceDragNode != 0 && !ui::inputBlocked() &&
        IsMouseButtonDown(MOUSE_BUTTON_LEFT)) {
        if (Node *node = project.graph.find(state.sliceDragNode)) {
            const double fps = std::max(1.0, project.video.fps);
            double value = xToTime(static_cast<float>(GetMouseX()) - state.sliceDragGrab);
            value = std::round(value * fps) / fps;
            node->setFloat(state.sliceDragEnd == 0 ? "start" : "finish",
                           static_cast<float>(value));
            project.dirty = true;
        } else {
            state.sliceDragNode = 0;
        }
    }
    if (ui::inputBlocked() || IsMouseButtonReleased(MOUSE_BUTTON_LEFT)) {
        state.sliceDragNode = 0;
    }
    // ---- loop / trim markers ---------------------------------------------
    const double trimStart = project.video.useAudioDuration ? project.video.trimStart : 0.0;
    const float trimX = timeToX(static_cast<double>(trimStart));
    DrawLine(static_cast<int>(trimX), static_cast<int>(ruler.y), static_cast<int>(trimX),
             static_cast<int>(wave.y + wave.height), palette::withAlpha(t.warn, 0.9f));

    // ---- playhead and scrubbing ------------------------------------------
    const float playX = timeToX(state.playhead);
    DrawLine(static_cast<int>(playX), static_cast<int>(ruler.y), static_cast<int>(playX),
             static_cast<int>(area.y + area.height), t.danger);
    DrawTriangle(Vector2{playX - ui::s(6.0f), ruler.y - ui::s(2.0f)},
                 Vector2{playX + ui::s(6.0f), ruler.y - ui::s(2.0f)},
                 Vector2{playX, ruler.y + ui::s(8.0f)}, t.danger);

    static bool sScrub = false;
    // A popup owns the mouse while it is open, so the timeline stays inert.
    if (!ui::inputBlocked() && IsMouseButtonPressed(MOUSE_BUTTON_LEFT) &&
        (ui::hovered(ruler) || ui::hovered(wave))) {
        sScrub = true;
    }
    if (ui::inputBlocked() || !IsMouseButtonDown(MOUSE_BUTTON_LEFT)) sScrub = false;
    if (sScrub) {
        state.playhead = xToTime(GetMouseX());
        state.clip.seek(state.playhead + trimStart);
    }

    // A clip that is still being decoded owns the panel: it is greyed out and
    // its widgets ignore the mouse (the app blocks the rect for that).
    if (state.audioLoading) {
        DrawRectangleRounded(bounds, ui::roundness(bounds, ui::s(9.0f)), 6,
                             palette::withAlpha(BLACK, 0.5f));
        ui::drawText(bounds, "Loading audio...", 13.0f, palette::withAlpha(WHITE, 0.9f),
                     ui::Align::Center);
    }
}

}  // namespace pf
