// Node graph editor: pan/zoom, block dragging, typed port connections.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_set>

#include "core/GraphPlacement.h"
#include "core/Registry.h"
#include "core/Profile.h"
#include "core/PureFunction.h"
#include "core/Snapping.h"
#include "core/Sorting.h"
#include "render/Palette.h"
#include "ui/App.h"
#include "ui/NodeVisuals.h"

namespace pf {

namespace {

// Block geometry follows the GUI scaling factor so labels always fit their
// boxes; the canvas zoom then scales the whole layout on top of that.
float nodeWidth() { return ui::sWorld(192.0f); }
float headerHeight() { return ui::sWorld(26.0f); }
float portRowHeight() { return ui::sWorld(18.0f); }
float portDotRadius() { return ui::sWorld(6.0f); }
float footerHeight() { return ui::sWorld(18.0f); }
float groupHeaderHeight();

float nodeTotalHeight(const Node &node) {
    const float rows = std::max(1.0f, std::max(static_cast<float>(node.inputPorts().size()),
                                                static_cast<float>(node.outputPorts().size())));
    // Blocks with live content reserve extra body space between the ports and
    // the footer for it.
    return headerHeight() + rows * portRowHeight() + ui::sWorld(nodeVisualHeight(node)) +
           footerHeight();
}

std::vector<int> groupMembersOf(const Node &group);

// Nearby block snapping works in two passes per axis: edge/centre alignment
// with any nearby block, then edge adjacency at a consistent spacing. The grid
// is a fallback only, so it can never override a stronger alignment. Alt
// bypasses the whole function.
Vector2 snapBlockPosition(const Graph &graph, const Node &moving, Vector2 desired,
                          float zoom, bool gridEnabled) {
    if (IsKeyDown(KEY_LEFT_ALT) || IsKeyDown(KEY_RIGHT_ALT)) return desired;
    const float threshold = ui::s(8.0f) / std::max(0.01f, zoom);
    const float width = nodeWidth();
    const float height = nodeTotalHeight(moving);
    std::unordered_set<int> excluded;
    if (isGroupContainer(moving)) {
        const std::vector<int> members = groupMembersOf(moving);
        excluded.insert(members.begin(), members.end());
    }
    std::vector<SnapRect> targets;
    targets.reserve(graph.nodes.size());
    for (const Node &other : graph.nodes) {
        if (other.id == moving.id || !other.def || excluded.count(other.id) != 0) continue;
        const Rectangle box = nodeBounds(graph, other);
        targets.push_back(SnapRect{box.x, box.y, box.width, box.height});
    }
    const SnapResult snapped =
        snapBlock(SnapRect{desired.x, desired.y, width, height}, targets,
                  threshold, ui::sWorld(24.0f), 32.0f, gridEnabled);
    return Vector2{snapped.x, snapped.y};
}

// Fraction of the block height taken by the port rows.
float portAreaFraction(const Node &node) {
    const float rows = std::max(1.0f, std::max(static_cast<float>(node.inputPorts().size()),
                                                static_cast<float>(node.outputPorts().size())));
    return (rows * portRowHeight()) / nodeTotalHeight(node);
}

float visualFraction(const Node &node) {
    return ui::sWorld(nodeVisualHeight(node)) / nodeTotalHeight(node);
}

float portRows(const Node &node) {
    const size_t inputs = node.def ? node.inputPorts().size() : 0;
    const size_t outputs = node.def ? node.outputPorts().size() : 0;
    return static_cast<float>(std::max<size_t>(1, std::max(inputs, outputs)));
}

// Port geometry is expressed as a fraction of the node's box so that it scales
// with the canvas zoom exactly like the block itself.
float headerFraction(const Node &node) {
    return headerHeight() / nodeTotalHeight(node);
}

// Screen rect of a block's live content, shared by the drawing and hit testing.
Rectangle visualRect(const Node &node, const Rectangle &box) {
    if (visualFraction(node) <= 0.0f) return Rectangle{};
    return Rectangle{box.x, box.y + box.height * (headerFraction(node) + portAreaFraction(node)),
                     box.width, box.height * visualFraction(node)};
}

float rowFraction(const Node &node) {
    return portRowHeight() / nodeTotalHeight(node);
}

float footerFraction(const Node &node) {
    return footerHeight() / nodeTotalHeight(node);
}

Vector2 inputPortPosition(Rectangle box, const Node &node, int index, float zoom = 0.0f) {
    if (isPureFunction(node)) {
        const float scale = zoom > 0.0f ? zoom : 1.0f;
        const float top = box.y + groupHeaderHeight() * scale + ui::sWorld(5.0f) * scale;
        return Vector2{box.x, top + portRowHeight() * scale * (static_cast<float>(index) + 0.5f)};
    }
    const float y = box.y + box.height * (headerFraction(node) +
                                          rowFraction(node) * (static_cast<float>(index) + 0.5f));
    return Vector2{box.x, y};
}

Vector2 outputPortPosition(Rectangle box, const Node &node, int index, float zoom = 0.0f) {
    if (isPureFunction(node)) {
        const float scale = zoom > 0.0f ? zoom : 1.0f;
        const float top = box.y + groupHeaderHeight() * scale + ui::sWorld(5.0f) * scale;
        return Vector2{box.x + box.width,
                       top + portRowHeight() * scale * (static_cast<float>(index) + 0.5f)};
    }
    // Outputs are aligned to the bottom of the port area, so the block's live
    // content below them does not push them around.
    const float y = box.y + box.height * (headerFraction(node) + portAreaFraction(node) -
                                          rowFraction(node) * (static_cast<float>(index) + 0.5f));
    return Vector2{box.x + box.width, y};
}

// Radius of a port dot as a fraction of the block width.
float portRadius(const Rectangle &box, float zoom = 0.0f) {
    const float scale = zoom > 0.0f ? zoom : box.width / nodeWidth();
    return portDotRadius() * scale;
}

void drawBezier(Vector2 from, Vector2 to, Color color, float thickness) {
    const float handle = std::clamp(std::fabs(to.x - from.x) * 0.5f, 30.0f, 160.0f);
    Vector2 previous = from;
    const int segments = 26;
    for (int i = 1; i <= segments; ++i) {
        const float t = static_cast<float>(i) / segments;
        const float mt = 1.0f - t;
        const Vector2 p0 = from;
        const Vector2 p1{from.x + handle, from.y};
        const Vector2 p2{to.x - handle, to.y};
        const Vector2 p3 = to;
        const Vector2 point{
            mt * mt * mt * p0.x + 3.0f * mt * mt * t * p1.x + 3.0f * mt * t * t * p2.x +
                t * t * t * p3.x,
            mt * mt * mt * p0.y + 3.0f * mt * mt * t * p1.y + 3.0f * mt * t * t * p2.y +
                t * t * t * p3.y};
        DrawLineEx(previous, point, thickness, color);
        previous = point;
    }
}

Color kindAccent(const std::string &category) {
    if (category == "Source") return Color{236, 176, 78, 255};
    if (category == "DSP") return Color{124, 210, 138, 255};
    if (category == "Timing") return Color{120, 196, 255, 255};
    if (category == "Modulation") return Color{196, 148, 255, 255};
    if (category == "Render") return Color{255, 132, 190, 255};
    return Color{150, 156, 176, 255};
}

// ---------------------------------------------------------------------------
// Sorting: sticky notes and groups
// ---------------------------------------------------------------------------

bool isSortingNode(const Node &node) { return node.def && node.def->category == "Sorting"; }
bool isGroupNode(const Node &node) { return isGroupContainer(node); }

float groupHeaderHeight() { return ui::sWorld(26.0f); }
float groupPadding(const Node &group) {
    return ui::sWorld(std::max(6.0f, group.pfloat("padding", 26.0f)));
}
float groupSpacing(const Node &group) {
    return ui::sWorld(std::max(4.0f, group.pfloat("spacing", 22.0f)));
}

float pureFunctionPortRows(const Node &group) {
    if (!isPureFunction(group)) return 0.0f;
    return static_cast<float>(std::max(group.inputPorts().size(), group.outputPorts().size()));
}

float groupPortBandHeight(const Node &group) {
    if (!isPureFunction(group)) return groupHeaderHeight();
    return groupHeaderHeight() + pureFunctionPortRows(group) * portRowHeight() + ui::sWorld(10.0f);
}

std::vector<int> groupMembersOf(const Node &group) {
    return parseGroupMembers(group.pstr("members"));
}

bool groupAcceptsNode(const Node &group, const Node &node) {
    if (isGroupNode(node) || isPureFunctionBoundary(node)) return false;
    return isPureFunction(group) ? isPureFunctionMemberQualified(node) : true;
}

// Layer key of one canvas element. A block layers by its own id, which is the
// rule the user sees as "a block added later draws on top". A group frame is
// not a block: it sits half a step below its lowest member, so it stays behind
// everything it owns while two overlapping groups still layer by their
// members' ids instead of by the groups' own ids. Ties are impossible - a
// block belongs to at most one group, so no two frames share a lowest member.
long long nodeLayerKey(const Graph &graph, const Node &node) {
    if (!isGroupNode(node)) return static_cast<long long>(node.id) * 2;
    int lowest = 0;
    for (const int id : groupMembersOf(node)) {
        const Node *member = graph.find(id);
        if (!member || isGroupNode(*member)) continue;
        if (lowest == 0 || id < lowest) lowest = id;
    }
    return static_cast<long long>(lowest > 0 ? lowest : node.id) * 2 - 1;
}

// Ascending layer order: earlier entries draw first, later ones on top. Used by
// the cached control layer, the live pass (which repaints the frames above a
// block's content) and the group hit test, so they all agree.
void canvasLayerOrder(const Graph &graph, std::vector<const Node *> &order) {
    std::vector<std::pair<long long, const Node *>> entries;
    entries.reserve(graph.nodes.size());
    for (const Node &node : graph.nodes) entries.emplace_back(nodeLayerKey(graph, node), &node);
    std::stable_sort(entries.begin(), entries.end(),
                     [](const std::pair<long long, const Node *> &a,
                        const std::pair<long long, const Node *> &b) { return a.first < b.first; });
    order.clear();
    order.reserve(entries.size());
    for (const auto &entry : entries) order.push_back(entry.second);
}

// The group's arranged slots: members, their depths and the layer bands the
// Depth tolerance parameter merges.
std::vector<GroupSlot> groupSlots(const Graph &graph, const Node &group) {
    return groupLayerOrder(graph, groupMembersOf(group), group.pint("depthTolerance", 0));
}

// Frame of a group: the members' slots decide its size, so it grows and shrinks
// with what it owns instead of needing a manual resize.
Rectangle groupFrame(const Graph &graph, const Node &group) {
    const float padding = groupPadding(group);
    const float spacing = groupSpacing(group);
    const std::vector<GroupSlot> slots = groupSlots(graph, group);
    int columns = 0;
    std::vector<float> columnHeights;
    for (const GroupSlot &slot : slots) {
        const Node *member = graph.find(slot.id);
        if (!member) continue;
        columns = std::max(columns, slot.column + 1);
        if (static_cast<int>(columnHeights.size()) < slot.column + 1) {
            columnHeights.resize(static_cast<size_t>(slot.column) + 1, 0.0f);
        }
        columnHeights[static_cast<size_t>(slot.column)] += nodeTotalHeight(*member) + spacing;
    }
    if (columns <= 0) {
        // An empty group stays a sensible drop target.
        return Rectangle{group.x, group.y, nodeWidth() * 1.7f,
                         groupPortBandHeight(group) + padding * 2.0f + ui::sWorld(56.0f)};
    }
    float tallest = 0.0f;
    for (const float height : columnHeights) tallest = std::max(tallest, height - spacing);
    const float width = padding * 2.0f + static_cast<float>(columns) * nodeWidth() +
                        static_cast<float>(columns - 1) * spacing;
    const float height = groupPortBandHeight(group) + padding + tallest + padding;
    return Rectangle{group.x, group.y, width, height};
}

// Writes the layered arrangement into the members' positions. Columns follow
// the compacted depth, rows are top aligned and ordered by the layout keys.
void layoutGroup(Graph &graph, Node &group) {
    const std::vector<GroupSlot> slots = groupSlots(graph, group);
    if (slots.empty()) return;
    const float originX = group.x + groupPadding(group);
    const float originY = group.y + groupPortBandHeight(group) + groupPadding(group);
    const float spacing = groupSpacing(group);
    std::vector<float> columnY;
    for (const GroupSlot &slot : slots) {
        Node *member = graph.find(slot.id);
        if (!member) continue;
        if (static_cast<int>(columnY.size()) <= slot.column) {
            columnY.resize(static_cast<size_t>(slot.column) + 1, originY);
        }
        member->x = originX + static_cast<float>(slot.column) * (nodeWidth() + spacing);
        member->y = columnY[static_cast<size_t>(slot.column)];
        columnY[static_cast<size_t>(slot.column)] += nodeTotalHeight(*member) + spacing;
    }
}

// Re-arranges every group and heals its member list (a deleted block, a nested
// group or an id claimed by an earlier group is dropped). A group whose member
// is being dragged is skipped so the drag follows the mouse.
void syncGroups(Graph &graph, int draggingNode) {
    synchronizePureFunctions(graph);
    pruneDisconnectedPureFunctionPairs(graph);
    std::unordered_set<int> claimed;
    for (Node &group : graph.nodes) {
        if (!isGroupNode(group)) continue;
        const std::vector<int> members = groupMembersOf(group);
        std::vector<int> live;
        live.reserve(members.size());
        bool changed = false;
        for (const int id : members) {
            const Node *member = graph.find(id);
            const bool boundaryMember =
                member && isPureFunction(group) && isPureFunctionBoundary(*member) &&
                member->pint("owner", 0) == group.id;
            const bool qualified =
                member && (isPureFunction(group) ? (boundaryMember ||
                                                    isPureFunctionMemberQualified(*member))
                                                  : !isGroupNode(*member));
            if (!member || !qualified || !claimed.insert(id).second) {
                changed = true;
                continue;
            }
            live.push_back(id);
        }
        if (changed) group.setText("members", formatGroupMembers(live));
        if (draggingNode > 0 &&
            std::find(live.begin(), live.end(), draggingNode) != live.end()) {
            continue;
        }
        layoutGroup(graph, group);
    }
}

// The group under a world-space point, ignoring one block (the dragged one).
int groupAtPoint(const Graph &graph, Vector2 point, int excludeId) {
    // The top-most frame wins, which is the layer order the canvas draws in.
    std::vector<const Node *> order;
    canvasLayerOrder(graph, order);
    for (auto it = order.rbegin(); it != order.rend(); ++it) {
        const Node &node = **it;
        if (!isGroupNode(node) || node.id == excludeId) continue;
        if (CheckCollisionPointRec(point, groupFrame(graph, node))) return node.id;
    }
    return 0;
}

// Adds a dropped block to the group under it, or removes it from the group it
// left. A block belongs to at most one group and groups never nest. Returns
// true when a membership list changed.
bool updateGroupMembership(Graph &graph, int nodeId, int targetGroupId) {
    const Node *dropped = graph.find(nodeId);
    if (!dropped || isGroupNode(*dropped) || isPureFunctionBoundary(*dropped)) return false;
    const Node *target = targetGroupId > 0 ? graph.find(targetGroupId) : nullptr;
    if (target && isPureFunction(*target) && !isPureFunctionMemberQualified(*dropped)) {
        return false;
    }
    bool changed = false;
    for (Node &group : graph.nodes) {
        if (!isGroupNode(group) || group.id == nodeId) continue;
        std::vector<int> members = groupMembersOf(group);
        const auto found = std::find(members.begin(), members.end(), nodeId);
        const bool member = found != members.end();
        const bool wanted = group.id == targetGroupId;
        if (member == wanted) continue;
        if (wanted) {
            if (isPureFunction(group) && !isPureFunctionMemberQualified(*dropped)) continue;
            members.push_back(nodeId);
        } else {
            members.erase(found);
        }
        group.setText("members", formatGroupMembers(members));
        changed = true;
    }
    if (changed) {
        synchronizePureFunctions(graph);
        for (Node &group : graph.nodes) {
            if (isGroupNode(group)) layoutGroup(graph, group);
        }
    }
    return changed;
}

// Symbol shown in the empty middle of a block, so the operation is readable
// without opening the inspector.
std::string nodeBadge(const Node &node) {
    if (node.kind == "math.arithmetic") {
        static const char *symbols[] = {"+", "\u2212", "\u00D7", "\u00F7",
                                        "\u2264", "\u2265", "%"};
        const int op = std::clamp(node.pint("op", 0), 0, 6);
        return symbols[op];
    }
    if (node.kind == "mod.automation") return node.pbool("bipolar", false) ? "\u00B1" : "0..1";
    if (node.kind == "math.matrix" || node.kind == "math.determinant") {
        static const char *sizes[] = {"2\u00D72", "3\u00D73", "4\u00D74"};
        return sizes[std::clamp(node.pint("size", 1), 0, 2)];
    }
    return std::string();
}

}  // namespace

Rectangle nodeBounds(const Graph &graph, const Node &node) {
    if (isGroupNode(node)) return groupFrame(graph, node);
    return Rectangle{node.x, node.y, nodeWidth(), nodeTotalHeight(node)};
}

// The view a canvas pass draws with: the scroll-clipped viewport inside the
// panel plus the world -> screen mapping. Both the cached control layer and the
// live layer build one from the same bounds, so they land on the same pixels.
struct CanvasView {
    Graph *graph = nullptr;
    const ViewState *view = nullptr;
    Rectangle viewport{};

    Vector2 toScreen(Vector2 p) const {
        return Vector2{viewport.x + p.x * view->zoom + view->panX,
                       viewport.y + p.y * view->zoom + view->panY};
    }
};

CanvasView makeCanvasView(UiState &state, Rectangle bounds) {
    CanvasView result;
    result.graph = &state.project.graph;
    result.view = &state.project.view;
    result.viewport = Rectangle{bounds.x + 1.0f, bounds.y + 26.0f, bounds.width - 2.0f,
                                bounds.height - 27.0f};
    return result;
}

// A 64-bit FNV-1a over everything the control layer draws from: the view
// transform, the theme, the block frames/ports/labels/badges and the links. A
// per-frame hash of a few hundred values is far cheaper than redrawing them.
uint64_t canvasControlKey(const UiState &state, Rectangle bounds) {
    const Graph &graph = state.project.graph;
    const ViewState &view = state.project.view;
    const ui::Theme &t = ui::theme();
    uint64_t hash = 14695981039346656037ull;
    auto mix = [&hash](uint64_t value) {
        hash ^= value;
        hash *= 1099511628211ull;
    };
    auto mixFloat = [&](float value) {
        uint32_t bits = 0;
        std::memcpy(&bits, &value, sizeof(bits));
        mix(bits);
    };
    auto mixText = [&](const std::string &text) {
        for (const char c : text) mix(static_cast<unsigned char>(c));
        mix(text.size());
    };
    auto mixColour = [&](Color colour) {
        mix(colour.r);
        mix(colour.g);
        mix(colour.b);
        mix(colour.a);
    };
    mixFloat(bounds.x);
    mixFloat(bounds.y);
    mixFloat(bounds.width);
    mixFloat(bounds.height);
    mixFloat(view.panX);
    mixFloat(view.panY);
    mixFloat(view.zoom);
    mixFloat(t.uiScale);
    mixFloat(t.renderScale);
    for (const Color colour : {t.panel, t.panelAlt, t.panelRaised, t.border, t.text, t.textDim,
                               t.accent, t.accentAlt, t.warn, t.danger, t.success, t.controlFill,
                               t.controlFillFlat, t.controlBorder}) {
        mixColour(colour);
    }
    mix(static_cast<uint64_t>(state.selectedNode));
    // Hover and drag states decide the cable highlight and the group drop
    // target, which are part of this layer.
    mix(static_cast<uint64_t>(state.canvas.hoveredPortNode));
    mix(static_cast<uint64_t>(state.canvas.hoveredPortIndex));
    mix(state.canvas.draggingNode ? 1u : 0u);
    mix(static_cast<uint64_t>(state.canvas.dragNodeId));
    mix(graph.nodes.size());
    mix(graph.links.size());
    for (const Node &node : graph.nodes) {
        mix(static_cast<uint64_t>(node.id));
        mixFloat(node.x);
        mixFloat(node.y);
        mix(node.enabled ? 1u : 0u);
        mixFloat(nodeVisualHeight(node) + nodeWidth());
        mixText(node.displayTitle());
        mixText(node.kind);
        for (const PortDesc &port : node.inputPorts()) mixText(port.name);
        for (const PortDesc &port : node.outputPorts()) mixText(port.name);
        // The block's own height is derived from its parameters (a Sticky Note
        // grows with its text), so the whole parameter set belongs in the key.
        for (const Param &param : node.params) {
            mixText(param.key);
            mixFloat(param.value);
            mix(param.boolean ? 1u : 0u);
            mixText(param.text);
            mixColour(param.color);
        }
    }
    for (const Link &link : graph.links) {
        mix(static_cast<uint64_t>(link.fromNode));
        mix(static_cast<uint64_t>(link.fromPort));
        mix(static_cast<uint64_t>(link.toNode));
        mix(static_cast<uint64_t>(link.toPort));
    }
    return hash;
}

// ---- control layer (cached) ------------------------------------------------

// One group's frame: the translucent card drawn behind its members. Shared by
// the cached control layer and the live pass, which repaints the frames that
// layer above a block's live content.
void drawGroupFrame(UiState &state, const Node &group, const CanvasView &canvas, int dropTarget) {
    const Graph &graph = *canvas.graph;
    const ViewState &view = *canvas.view;
    const Rectangle viewport = canvas.viewport;
    const ui::Theme &t = ui::theme();
    const Rectangle world = nodeBounds(graph, group);
    const Vector2 origin = canvas.toScreen(Vector2{world.x, world.y});
    const Rectangle box{origin.x, origin.y, world.width * view.zoom, world.height * view.zoom};
    if (box.x > viewport.x + viewport.width || box.x + box.width < viewport.x ||
        box.y > viewport.y + viewport.height || box.y + box.height < viewport.y) {
        return;
    }
    const SortingColours colours = sortingColours(group.enabled ? 1.0f : 0.55f);
    const float header = std::min(box.height, groupHeaderHeight() * view.zoom);
    const bool selected = group.id == state.selectedNode;
    const bool highlighted = dropTarget == group.id;
    DrawRectangleRounded(box, 0.03f, 6, colours.body);
    DrawRectangleRounded(Rectangle{box.x, box.y, box.width, header}, 0.06f, 6, colours.header);
    DrawRectangleRoundedLines(box, 0.03f, 6,
                              highlighted ? t.accent : (selected ? t.accent : colours.border));
    if (highlighted) {
        DrawRectangleRoundedLines(Rectangle{box.x - 2.0f, box.y - 2.0f, box.width + 4.0f,
                                            box.height + 4.0f},
                                  0.03f, 6, palette::withAlpha(t.accent, 0.65f));
    }
    std::vector<int> members = groupMembersOf(group);
    size_t live = 0;
    for (const int id : members) {
        if (graph.find(id)) ++live;
    }
    char title[160];
    if (live > 0) {
        std::snprintf(title, sizeof(title), "%s  -  %zu blocks", group.displayTitle().c_str(),
                      live);
    } else {
        std::snprintf(title, sizeof(title), "%s  -  drop blocks inside",
                      group.displayTitle().c_str());
    }
    ui::drawTextClipped(
        Rectangle{box.x + 10.0f * view.zoom, box.y, box.width - 20.0f * view.zoom, header}, title,
        ui::pixelText(12.5f * view.zoom), colours.ink, ui::Align::Left, true);

    if (isPureFunction(group)) {
        for (size_t i = 0; i < group.inputPorts().size(); ++i) {
            const PortDesc &port = group.inputPorts()[i];
            const Vector2 position =
                inputPortPosition(box, group, static_cast<int>(i), view.zoom);
            const bool reserved = port.type == PortType::None;
            const bool connected = graph.findInputLink(group.id, static_cast<int>(i)) != nullptr;
            const bool nearby =
                state.canvas.hoveredPortNode == group.id &&
                state.canvas.hoveredPortIndex == static_cast<int>(i) &&
                state.canvas.hoveredPortIsInput;
            DrawCircleV(position, portRadius(box, view.zoom),
                        reserved ? (nearby ? t.accent : t.panelRaised)
                                 : (connected ? portTypeColor(port.type)
                                              : palette::modulate(t.panelAlt, 0.9f)));
            DrawCircleLinesV(position, portRadius(box, view.zoom),
                             reserved && nearby ? t.accent : portTypeColor(port.type));
            if (view.zoom > 0.55f) {
                ui::drawTextClipped(
                    Rectangle{position.x + 10.0f * view.zoom,
                              position.y - portRowHeight() * 0.5f * view.zoom,
                              box.width * 0.46f, portRowHeight() * view.zoom},
                    port.name.c_str(), ui::pixelText(10.0f * view.zoom),
                    reserved ? t.accent : t.text);
            }
        }
        for (size_t i = 0; i < group.outputPorts().size(); ++i) {
            const PortDesc &port = group.outputPorts()[i];
            const Vector2 position =
                outputPortPosition(box, group, static_cast<int>(i), view.zoom);
            const bool connected = [&]() {
                for (const Link &link : graph.links) {
                    if (link.fromNode == group.id && link.fromPort == static_cast<int>(i)) {
                        return true;
                    }
                }
                return false;
            }();
            DrawCircleV(position, portRadius(box, view.zoom),
                        connected ? portTypeColor(port.type)
                                  : palette::modulate(t.panelAlt, 0.9f));
            DrawCircleLinesV(position, portRadius(box, view.zoom), portTypeColor(port.type));
            if (view.zoom > 0.55f) {
                ui::drawTextClipped(
                    Rectangle{position.x - 10.0f * view.zoom - box.width * 0.46f,
                              position.y - portRowHeight() * 0.5f * view.zoom,
                              box.width * 0.46f, portRowHeight() * view.zoom},
                    port.name.c_str(), ui::pixelText(10.0f * view.zoom), t.text,
                    ui::Align::Right);
            }
        }
    }
}

// One block's frame: body, header, title, border, ports, labels and badge.
void drawNodeFrame(UiState &state, const Node &node, const CanvasView &canvas) {
    const Graph &graph = *canvas.graph;
    const ViewState &view = *canvas.view;
    const Rectangle viewport = canvas.viewport;
    const ui::Theme &t = ui::theme();
    const Rectangle world = nodeBounds(graph, node);
    const Vector2 origin = canvas.toScreen(Vector2{world.x, world.y});
    const Rectangle box{origin.x, origin.y, world.width * view.zoom, world.height * view.zoom};
    if (box.x > viewport.x + viewport.width || box.x + box.width < viewport.x ||
        box.y > viewport.y + viewport.height || box.y + box.height < viewport.y) {
        return;
    }
    const bool selected = node.id == state.selectedNode;
    const bool sorting = isSortingNode(node);
    const SortingColours colours =
        sortingColours(node.enabled ? 1.0f : 0.55f, node.kind == "sort.sticky");
    const Color accent = sorting ? colours.ink : kindAccent(node.def->category);
    DrawRectangleRounded(box, 0.06f, 6,
                         sorting ? colours.body
                                 : palette::withAlpha(t.panelRaised, node.enabled ? 0.96f : 0.6f));
    const float headerHeight = box.height * headerFraction(node);
    DrawRectangleRounded(Rectangle{box.x, box.y, box.width, headerHeight}, 0.12f, 6,
                         sorting ? colours.header
                                 : palette::withAlpha(accent, node.enabled ? 0.85f : 0.4f));
    DrawRectangleRoundedLines(box, 0.06f, 6,
                              selected ? t.accent
                                       : (sorting ? colours.border
                                                  : palette::withAlpha(t.border, 0.95f)));
    if (selected) {
        DrawRectangleRoundedLines(Rectangle{box.x - 2.0f, box.y - 2.0f, box.width + 4.0f,
                                            box.height + 4.0f},
                                  0.06f, 6, t.accent);
    }
    ui::drawText(Rectangle{box.x + 8.0f * view.zoom, box.y, box.width - 16.0f, headerHeight},
                 node.displayTitle().c_str(), ui::pixelText(13.0f * view.zoom),
                 sorting ? colours.ink : ui::readableOn(accent), ui::Align::Left, true);
    if (!node.enabled) {
        ui::drawText(Rectangle{box.x, box.y, box.width - 6.0f * view.zoom, headerHeight}, "off",
                     ui::pixelText(11.0f * view.zoom),
                     palette::withAlpha(sorting ? colours.ink : ui::readableOn(accent), 0.85f),
                     ui::Align::Right);
    }
    for (size_t i = 0; i < node.inputPorts().size(); ++i) {
        const PortDesc &port = node.inputPorts()[i];
        const Vector2 position = inputPortPosition(box, node, static_cast<int>(i));
        const bool connected = graph.findInputLink(node.id, static_cast<int>(i)) != nullptr;
        DrawCircleV(position, portRadius(box),
                    connected ? portTypeColor(port.type) : palette::modulate(t.panelAlt, 0.9f));
        DrawCircleLinesV(position, portRadius(box), portTypeColor(port.type));
        if (view.zoom > 0.55f) {
            ui::drawTextClipped(
                Rectangle{position.x + 10.0f * view.zoom,
                          position.y - portRowHeight() * 0.5f * view.zoom, box.width * 0.55f,
                          portRowHeight() * view.zoom},
                port.name.c_str(), ui::pixelText(10.0f * view.zoom), t.text);
        }
    }
    for (size_t i = 0; i < node.outputPorts().size(); ++i) {
        const PortDesc &port = node.outputPorts()[i];
        const Vector2 position = outputPortPosition(box, node, static_cast<int>(i));
        const bool connected = [&]() {
            for (const Link &link : graph.links) {
                if (link.fromNode == node.id && link.fromPort == static_cast<int>(i)) {
                    return true;
                }
            }
            return false;
        }();
        DrawCircleV(position, portRadius(box),
                    connected ? portTypeColor(port.type) : palette::modulate(t.panelAlt, 0.9f));
        DrawCircleLinesV(position, portRadius(box), portTypeColor(port.type));
        if (view.zoom > 0.55f) {
            ui::drawTextClipped(
                Rectangle{position.x - 10.0f * view.zoom - box.width * 0.5f,
                          position.y - portRowHeight() * 0.5f * view.zoom, box.width * 0.5f,
                          portRowHeight() * view.zoom},
                port.name.c_str(), ui::pixelText(10.0f * view.zoom), t.text, ui::Align::Right);
        }
    }
    const std::string badge = visualFraction(node) > 0.0f ? std::string() : nodeBadge(node);
    if (!badge.empty() && view.zoom > 0.5f) {
        const float badgeSize = std::min(18.0f * view.zoom, box.height * 0.35f);
        const Rectangle badgeRect{box.x, box.y + box.height * 0.30f, box.width,
                                  box.height * 0.36f};
        ui::drawText(badgeRect, badge.c_str(), ui::pixelText(badgeSize),
                     palette::withAlpha(t.text, 0.95f), ui::Align::Center, true);
    }
}

// Everything that only changes with the view, the theme or the graph: the links
// and each block's frame, header, title, ports, port labels and badge. Drawn
// into the cache target once, then blitted until the key changes.
void drawCanvasControlLayer(UiState &state, Rectangle bounds) {
    const CanvasView canvas = makeCanvasView(state, bounds);
    const Graph &graph = *canvas.graph;
    const ViewState &view = *canvas.view;

    for (const Link &link : graph.links) {
        const Node *from = graph.find(link.fromNode);
        const Node *to = graph.find(link.toNode);
        if (!from || !to) continue;
        const Rectangle fromBox = nodeBounds(graph, *from);
        const Rectangle toBox = nodeBounds(graph, *to);
        const Vector2 fromScreen = outputPortPosition(
            Rectangle{canvas.toScreen(Vector2{fromBox.x, fromBox.y}).x,
                      canvas.toScreen(Vector2{fromBox.x, fromBox.y}).y, fromBox.width * view.zoom,
                      fromBox.height * view.zoom},
            *from, link.fromPort, view.zoom);
        const Vector2 toScreen = inputPortPosition(
            Rectangle{canvas.toScreen(Vector2{toBox.x, toBox.y}).x,
                      canvas.toScreen(Vector2{toBox.x, toBox.y}).y, toBox.width * view.zoom,
                      toBox.height * view.zoom},
            *to, link.toPort, view.zoom);
        const PortType type = (link.fromPort >= 0 &&
                               link.fromPort < static_cast<int>(from->outputPorts().size()))
                                  ? from->outputPorts()[static_cast<size_t>(link.fromPort)].type
                                  : PortType::Scalar;
        // A port under the cursor lights its cable up; the hover state is part of
        // the cache key, so this stays a cached detail.
        const bool highlight =
            state.canvas.hoveredPortNode == to->id && state.canvas.hoveredPortIndex == link.toPort;
        drawBezier(fromScreen, toScreen,
                   palette::withAlpha(portTypeColor(type), highlight ? 0.95f : 0.6f),
                   highlight ? 3.0f : 2.0f);
    }

    // ---- frames, in layer order --------------------------------------------
    // A group frame is not a block: it draws just below its lowest member, so
    // it stays behind everything it owns while two overlapping groups layer by
    // their members' ids instead of by the groups' own ids.
    // The highlight that shows where a dragged block would land follows the drag
    // state, which is part of the cache key.
    int dropTarget = 0;
    if (state.canvas.draggingNode) {
        const Node *dragged = graph.find(state.canvas.dragNodeId);
        if (dragged && !isGroupNode(*dragged)) {
            const Rectangle draggedBox = nodeBounds(graph, *dragged);
            const Vector2 centre{draggedBox.x + draggedBox.width * 0.5f,
                                 draggedBox.y + draggedBox.height * 0.5f};
            const int target = groupAtPoint(graph, centre, dragged->id);
            const Node *targetGroup = graph.find(target);
            if (targetGroup && groupAcceptsNode(*targetGroup, *dragged)) {
                dropTarget = target;
            }
        }
    }
    std::vector<const Node *> order;
    canvasLayerOrder(graph, order);
    for (const Node *node : order) {
        if (isGroupNode(*node)) {
            drawGroupFrame(state, *node, canvas, dropTarget);
        } else {
            drawNodeFrame(state, *node, canvas);
        }
    }
}

// The parts that change every frame: block visuals and footers.
void drawCanvasLiveLayer(UiState &state, Rectangle bounds) {
    const CanvasView canvas = makeCanvasView(state, bounds);
    Graph &graph = *canvas.graph;
    const ViewState &view = *canvas.view;
    const Rectangle viewport = canvas.viewport;
    const ui::Theme &t = ui::theme();
    std::vector<const Node *> order;
    canvasLayerOrder(graph, order);
    for (size_t index = 0; index < order.size(); ++index) {
        const Node &node = *order[index];
        if (isGroupNode(node)) continue;
        const Rectangle world = nodeBounds(graph, node);
        const Vector2 origin = canvas.toScreen(Vector2{world.x, world.y});
        const Rectangle box{origin.x, origin.y, world.width * view.zoom, world.height * view.zoom};
        if (box.x > viewport.x + viewport.width || box.x + box.width < viewport.x ||
            box.y > viewport.y + viewport.height || box.y + box.height < viewport.y) {
            continue;
        }
        // Everything this block paints live: its visual band and its footer.
        float liveTop = box.y + box.height;
        float liveBottom = box.y;
        if (visualFraction(node) > 0.0f) {
            const Rectangle visual = visualRect(node, box);
            drawNodeVisual(state, node, visual, viewport, view.zoom);
            // drawNodeVisual scissorstamps its own body and ends the scissor when
            // it is done, so the canvas clip has to be re-established or the next
            // block would be free to draw over other panels.
            BeginScissorMode(static_cast<int>(viewport.x), static_cast<int>(viewport.y),
                             static_cast<int>(viewport.width),
                             static_cast<int>(viewport.height));
            liveTop = std::min(liveTop, visual.y);
            liveBottom = std::max(liveBottom, visual.y + visual.height);
        }
        // Sorting blocks carry nothing to evaluate, so their footer stays empty.
        if (!isSortingNode(node)) {
            const float footerHeight = box.height * footerFraction(node);
            const Rectangle footer{box.x + 6.0f * view.zoom, box.y + box.height - footerHeight,
                                   box.width - 12.0f * view.zoom, footerHeight};
            char info[96];
            if (!node.status.empty()) {
                std::snprintf(info, sizeof(info), "%s", node.status.c_str());
                ui::drawTextClipped(footer, info, ui::pixelText(10.0f * view.zoom), t.danger);
            } else {
                std::snprintf(info, sizeof(info), "%s  %.2f ms", node.def->category.c_str(),
                              node.lastEvalMs);
                ui::drawTextClipped(footer, info, ui::pixelText(10.0f * view.zoom),
                                    palette::withAlpha(t.textDim, 0.9f));
            }
            liveTop = std::min(liveTop, footer.y);
            liveBottom = std::max(liveBottom, footer.y + footerHeight);
        }
        // The cached control layer was blitted underneath this pass, so a block
        // that layers above this one would otherwise stay under its live
        // content. Repaint those frames over the overlap, in layer order, so a
        // spectrum or a meter obeys the same "higher id on top" rule as the
        // blocks themselves. Group frames are translucent containers and stay
        // under live content, which is also what keeps their tint single.
        const Rectangle live{box.x, liveTop, box.width, liveBottom - liveTop};
        for (size_t above = index + 1; above < order.size(); ++above) {
            const Node &other = *order[above];
            if (isGroupNode(other)) continue;
            const Rectangle otherWorld = nodeBounds(graph, other);
            const Vector2 otherOrigin =
                canvas.toScreen(Vector2{otherWorld.x, otherWorld.y});
            const Rectangle otherBox{otherOrigin.x, otherOrigin.y, otherWorld.width * view.zoom,
                                     otherWorld.height * view.zoom};
            const float x0 = std::max(live.x, otherBox.x);
            const float y0 = std::max(live.y, otherBox.y);
            const float x1 = std::min(live.x + live.width, otherBox.x + otherBox.width);
            const float y1 = std::min(live.y + live.height, otherBox.y + otherBox.height);
            if (x1 <= x0 || y1 <= y0) continue;
            const float clippedX0 = std::max(x0, viewport.x);
            const float clippedY0 = std::max(y0, viewport.y);
            const float clippedX1 = std::min(x1, viewport.x + viewport.width);
            const float clippedY1 = std::min(y1, viewport.y + viewport.height);
            if (clippedX1 <= clippedX0 || clippedY1 <= clippedY0) continue;
            BeginScissorMode(static_cast<int>(clippedX0), static_cast<int>(clippedY0),
                             static_cast<int>(clippedX1 - clippedX0),
                             static_cast<int>(clippedY1 - clippedY0));
            drawNodeFrame(state, other, canvas);
            EndScissorMode();
            BeginScissorMode(static_cast<int>(viewport.x), static_cast<int>(viewport.y),
                             static_cast<int>(viewport.width),
                             static_cast<int>(viewport.height));
        }
    }
}

void drawGraphCanvas(UiState &state, Rectangle bounds) {
    const ui::Theme &t = ui::theme();
    Graph &graph = state.project.graph;
    ViewState &view = state.project.view;

    ui::panel(bounds);
    ui::beginScroll(Rectangle{bounds.x + 1.0f, bounds.y + 26.0f, bounds.width - 2.0f,
                              bounds.height - 27.0f});

    const Rectangle viewport{bounds.x + 1.0f, bounds.y + 26.0f, bounds.width - 2.0f,
                             bounds.height - 27.0f};
    const Vector2 mouse = GetMousePosition();
    const bool inside = ui::hovered(viewport);

    // ---- background grid -------------------------------------------------
    const float grid = 32.0f * view.zoom;
    if (grid > 6.0f) {
        const float gridOffsetX = std::fmod(view.panX, grid);
        const float gridOffsetY = std::fmod(view.panY, grid);
        for (float x = viewport.x + gridOffsetX; x < viewport.x + viewport.width;
             x += grid) {
            DrawLine(static_cast<int>(x), static_cast<int>(viewport.y), static_cast<int>(x),
                     static_cast<int>(viewport.y + viewport.height),
                     palette::withAlpha(t.border, 0.28f));
        }
        for (float y = viewport.y + gridOffsetY; y < viewport.y + viewport.height;
             y += grid) {
            DrawLine(static_cast<int>(viewport.x), static_cast<int>(y),
                     static_cast<int>(viewport.x + viewport.width), static_cast<int>(y),
                     palette::withAlpha(t.border, 0.28f));
        }
    }
    DrawLine(static_cast<int>(viewport.x), static_cast<int>(viewport.y),
             static_cast<int>(viewport.x + viewport.width), static_cast<int>(viewport.y),
             palette::withAlpha(t.border, 0.9f));

    auto worldToScreen = [&](Vector2 p) {
        return Vector2{viewport.x + (p.x * view.zoom) + view.panX,
                       viewport.y + (p.y * view.zoom) + view.panY};
    };
    auto screenToWorld = [&](Vector2 p) {
        return Vector2{(p.x - viewport.x - view.panX) / view.zoom,
                       (p.y - viewport.y - view.panY) / view.zoom};
    };

    // ---- interaction: pan and zoom ---------------------------------------
    // A dialog or popup owns the input; without this the wheel zoomed the graph
    // while one was open.
    if (inside && !ui::inputBlocked()) {
        const float wheel = GetMouseWheelMove();
        if (wheel != 0.0f && !IsKeyDown(KEY_LEFT_CONTROL)) {
            const Vector2 before = screenToWorld(mouse);
            view.zoom = std::clamp(view.zoom * (1.0f + wheel * 0.12f), 0.2f, 3.0f);
            const Vector2 after = screenToWorld(mouse);
            view.panX += (after.x - before.x) * view.zoom;
            view.panY += (after.y - before.y) * view.zoom;
        }
        if (IsMouseButtonPressed(MOUSE_BUTTON_MIDDLE) ||
            (IsMouseButtonPressed(MOUSE_BUTTON_LEFT) && IsKeyDown(KEY_SPACE))) {
            state.canvas.panning = true;
        }
    }
    if (state.canvas.panning) {
        if (IsMouseButtonDown(MOUSE_BUTTON_MIDDLE) ||
            IsMouseButtonDown(MOUSE_BUTTON_LEFT)) {
            const Vector2 delta = GetMouseDelta();
            view.panX += delta.x;
            view.panY += delta.y;
        } else {
            state.canvas.panning = false;
        }
    }

    // ---- hit testing ------------------------------------------------------
    state.canvas.hoveredNode = -1;
    state.canvas.hoveredPortNode = -1;
    state.canvas.hoveredVisualNode = -1;
    // Groups re-arrange their members before anything looks at their positions,
    // so hit testing and drawing see the same layout.
    syncGroups(graph, state.canvas.draggingNode ? state.canvas.dragNodeId : 0);
    bool overPort = false;
    if (inside) {
        for (auto it = graph.nodes.rbegin(); it != graph.nodes.rend(); ++it) {
            Node &node = *it;
            const Rectangle world = nodeBounds(graph, node);
            const Rectangle box{worldToScreen(Vector2{world.x, world.y}).x,
                                worldToScreen(Vector2{world.x, world.y}).y, world.width * view.zoom,
                                world.height * view.zoom};
            for (size_t i = 0; i < node.inputPorts().size(); ++i) {
                const Vector2 position =
                    inputPortPosition(box, node, static_cast<int>(i), view.zoom);
                if (ui::distance(position, mouse) < portRadius(box, view.zoom) + 4.0f) {
                    state.canvas.hoveredPortNode = node.id;
                    state.canvas.hoveredPortIndex = static_cast<int>(i);
                    state.canvas.hoveredPortIsInput = true;
                    overPort = true;
                    break;
                }
            }
            if (overPort) break;
            for (size_t i = 0; i < node.outputPorts().size(); ++i) {
                const Vector2 position =
                    outputPortPosition(box, node, static_cast<int>(i), view.zoom);
                if (ui::distance(position, mouse) < portRadius(box, view.zoom) + 4.0f) {
                    state.canvas.hoveredPortNode = node.id;
                    state.canvas.hoveredPortIndex = static_cast<int>(i);
                    state.canvas.hoveredPortIsInput = false;
                    overPort = true;
                    break;
                }
            }
            if (overPort) break;
            // Group bodies are only hit in the fallback pass below once every
            // block has been tried; their semantic ports were checked above.
            if (isGroupNode(node)) continue;
            // Blocks with an interactive pivot (Signal Filter) claim the mouse
            // over their live content before the node drag does.
            if (nodeVisualHasPivot(node)) {
                const Rectangle visual = visualRect(node, box);
                if (visual.width > 0.0f && ui::hovered(visual)) {
                    state.canvas.hoveredVisualNode = node.id;
                    break;
                }
            }
            if (ui::hovered(box)) {
                state.canvas.hoveredNode = node.id;
                break;
            }
        }
        // Nothing on top: a group frame under the cursor becomes the hit, which
        // is where clicking its header or padding selects it.
        if (!overPort && state.canvas.hoveredNode <= 0 && state.canvas.hoveredVisualNode <= 0) {
            state.canvas.hoveredNode = groupAtPoint(graph, screenToWorld(mouse), 0);
        }
    }

    // ---- control layer: links and block frames -----------------------------
    // Everything here only changes with the view, the theme or the graph, so it
    // is drawn into a target once and blitted until its key changes; the live
    // parts (block visuals, footers, hover and the drag preview) follow every
    // frame. A render-scaled pass (the export hyper resolution) draws at another
    // size, where a window-sized cache would not line up, so it stays direct.
    bool controlsCached = false;
    if (t.renderScale <= 1.0f && bounds.width > 1.0f && bounds.height > 1.0f) {
        const int cacheWidth = static_cast<int>(bounds.width);
        const int cacheHeight = static_cast<int>(bounds.height);
        if (state.canvasCache.texture.id == 0 ||
            state.canvasCache.texture.width != cacheWidth ||
            state.canvasCache.texture.height != cacheHeight) {
            if (state.canvasCache.texture.id != 0) UnloadRenderTexture(state.canvasCache);
            state.canvasCache = LoadRenderTexture(cacheWidth, cacheHeight);
            if (state.canvasCache.texture.id != 0) {
                // 1:1 blit: point filtering keeps the cached pixels exactly.
                SetTextureFilter(state.canvasCache.texture, TEXTURE_FILTER_POINT);
            }
            state.canvasCacheKey = 0;
        }
        if (state.canvasCache.texture.id != 0) {
            const uint64_t key = canvasControlKey(state, bounds);
            if (key != state.canvasCacheKey) {
                // The scissor set for the panel would clip against the wrong
                // coordinates inside the target; the target itself is the clip.
                EndScissorMode();
                BeginTextureMode(state.canvasCache);
                ClearBackground(BLANK);
                drawCanvasControlLayer(state, Rectangle{0.0f, 0.0f,
                                                        static_cast<float>(cacheWidth),
                                                        static_cast<float>(cacheHeight)});
                EndTextureMode();
                BeginScissorMode(static_cast<int>(viewport.x), static_cast<int>(viewport.y),
                                 static_cast<int>(viewport.width),
                                 static_cast<int>(viewport.height));
                state.canvasCacheKey = key;
            }
            // Render textures are stored bottom-up, so the source rect is flipped.
            DrawTextureRec(state.canvasCache.texture,
                           Rectangle{0.0f, 0.0f, static_cast<float>(cacheWidth),
                                     static_cast<float>(-cacheHeight)},
                           Vector2{bounds.x, bounds.y}, WHITE);
            controlsCached = true;
        }
    }
    if (!controlsCached) {
        drawCanvasControlLayer(state, bounds);
    }
    drawCanvasLiveLayer(state, bounds);

    // ---- drag / connect ---------------------------------------------------
    if (inside && !ui::inputBlocked()) {
        if (IsMouseButtonPressed(MOUSE_BUTTON_LEFT) && !state.canvas.panning) {
            if (overPort && state.canvas.hoveredPortNode > 0 && !state.canvas.hoveredPortIsInput) {
                state.canvas.draggingLink = true;
                state.canvas.linkFromNode = state.canvas.hoveredPortNode;
                state.canvas.linkFromPort = state.canvas.hoveredPortIndex;
                state.canvas.linkReverse = false;
            } else if (overPort && state.canvas.hoveredPortNode > 0 &&
                       state.canvas.hoveredPortIsInput) {
                const Node *node = graph.find(state.canvas.hoveredPortNode);
                const int port = state.canvas.hoveredPortIndex;
                if (node && port >= 0 &&
                    port < static_cast<int>(node->inputPorts().size()) &&
                    isPureFunctionSdt(node->inputPorts()[static_cast<size_t>(port)].type)) {
                    state.canvas.draggingLink = true;
                    state.canvas.linkFromNode = state.canvas.hoveredPortNode;
                    state.canvas.linkFromPort = port;
                    state.canvas.linkReverse = true;
                }
            } else if (state.canvas.hoveredVisualNode > 0) {
                // Pivot drag inside the block: move the parameter, not the block.
                Node *node = graph.find(state.canvas.hoveredVisualNode);
                if (node) {
                    selectNode(state, node->id);
                    state.canvas.visualDragNode = node->id;
                    const Rectangle world = nodeBounds(graph, *node);
                    const Rectangle box{worldToScreen(Vector2{world.x, world.y}).x,
                                        worldToScreen(Vector2{world.x, world.y}).y,
                                        world.width * view.zoom, world.height * view.zoom};
                    nodeVisualPivotDrag(state, *node, visualRect(*node, box), mouse);
                }
            } else if (state.canvas.hoveredNode > 0) {
                selectNode(state, state.canvas.hoveredNode);
                Node *node = graph.find(state.canvas.hoveredNode);
                if (node) {
                    const Vector2 world = screenToWorld(mouse);
                    state.canvas.draggingNode = true;
                    state.canvas.dragNodeId = node->id;
                    state.canvas.dragOffset = Vector2{world.x - node->x, world.y - node->y};
                }
            } else {
                selectNode(state, -1);
            }
        }
        if (IsMouseButtonReleased(MOUSE_BUTTON_LEFT)) {
            if (state.canvas.draggingLink) {
                if (state.canvas.hoveredPortNode > 0 && state.canvas.hoveredPortIsInput) {
                    std::string why;
                    Node *target = graph.find(state.canvas.hoveredPortNode);
                    const bool applyTarget =
                        target && isPureFunction(*target) &&
                        state.canvas.hoveredPortIndex ==
                            static_cast<int>(target->inputPorts().size()) - 1;
                    int pairIndex = -1;
                    bool connected = false;
                    if (state.canvas.linkReverse) {
                        Node *destination = graph.find(state.canvas.linkFromNode);
                        if (applyTarget && destination && state.canvas.linkFromPort >= 0 &&
                            state.canvas.linkFromPort <
                                static_cast<int>(destination->inputPorts().size())) {
                            const PortDesc &destinationPort =
                                destination->inputPorts()[static_cast<size_t>(
                                    state.canvas.linkFromPort)];
                            pairIndex = addPureFunctionPair(
                                graph, *target, destinationPort.type, destinationPort.name, &why);
                            connected =
                                pairIndex >= 0 &&
                                graph.connect(target->id, pairIndex, destination->id,
                                              state.canvas.linkFromPort, &why);
                            if (!connected && pairIndex >= 0) {
                                removePureFunctionPair(graph, *target,
                                                       static_cast<size_t>(pairIndex));
                            }
                        }
                    } else if (applyTarget) {
                        const Node *source = graph.find(state.canvas.linkFromNode);
                        if (!source || state.canvas.linkFromPort < 0 ||
                            state.canvas.linkFromPort >=
                                static_cast<int>(source->outputPorts().size())) {
                            why = "the dragged port no longer exists";
                        } else {
                            const PortDesc &sourcePort =
                                source->outputPorts()[static_cast<size_t>(
                                    state.canvas.linkFromPort)];
                            pairIndex = addPureFunctionPair(graph, *target, sourcePort.type,
                                                           sourcePort.name, &why);
                        }
                        connected =
                            pairIndex >= 0 &&
                            graph.connect(state.canvas.linkFromNode,
                                          state.canvas.linkFromPort, target->id, pairIndex,
                                          &why);
                        if (!connected && pairIndex >= 0) {
                            removePureFunctionPair(graph, *target,
                                                   static_cast<size_t>(pairIndex));
                        }
                    } else {
                        connected = graph.connect(
                            state.canvas.linkFromNode, state.canvas.linkFromPort,
                            state.canvas.hoveredPortNode, state.canvas.hoveredPortIndex, &why);
                    }
                    if (!connected && !why.empty()) {
                        setStatus(state, why, true);
                    } else if (connected) {
                        state.project.dirty = true;
                    }
                }
                state.canvas.draggingLink = false;
                state.canvas.linkReverse = false;
            }
            // A dropped block joins the group under it, or leaves the group it
            // was in; the group then re-arranges its members.
            if (state.canvas.draggingNode) {
                if (Node *node = graph.find(state.canvas.dragNodeId)) {
                    if (!isGroupNode(*node)) {
                        const Rectangle box = nodeBounds(graph, *node);
                        const Vector2 centre{box.x + box.width * 0.5f,
                                             box.y + box.height * 0.5f};
                        if (updateGroupMembership(graph, node->id,
                                                  groupAtPoint(graph, centre, node->id))) {
                            state.project.dirty = true;
                        }
                    }
                }
            }
            state.canvas.draggingNode = false;
            state.canvas.visualDragNode = -1;
        }
        if (state.canvas.visualDragNode > 0) {
            Node *node = graph.find(state.canvas.visualDragNode);
            if (node && IsMouseButtonDown(MOUSE_BUTTON_LEFT)) {
                const Rectangle world = nodeBounds(graph, *node);
                const Rectangle box{worldToScreen(Vector2{world.x, world.y}).x,
                                    worldToScreen(Vector2{world.x, world.y}).y,
                                    world.width * view.zoom, world.height * view.zoom};
                nodeVisualPivotDrag(state, *node, visualRect(*node, box), mouse);
            } else {
                state.canvas.visualDragNode = -1;
            }
        }
        if (state.canvas.draggingNode) {
            Node *node = graph.find(state.canvas.dragNodeId);
            if (node && IsMouseButtonDown(MOUSE_BUTTON_LEFT)) {
                const Vector2 world = screenToWorld(mouse);
                const Vector2 desired{world.x - state.canvas.dragOffset.x,
                                      world.y - state.canvas.dragOffset.y};
                const Vector2 snapped =
                    snapBlockPosition(graph, *node, desired, view.zoom,
                                      state.preferences.snapBlocksToGrid);
                node->x = snapped.x;
                node->y = snapped.y;
                state.project.dirty = true;
            } else {
                state.canvas.draggingNode = false;
            }
        }
        // right click on a link removes it; right click on an input disconnects
        if (IsMouseButtonPressed(MOUSE_BUTTON_RIGHT)) {
            if (state.canvas.hoveredPortNode > 0 && state.canvas.hoveredPortIsInput) {
                Node *node = graph.find(state.canvas.hoveredPortNode);
                if (node && isPureFunction(*node) &&
                    state.canvas.hoveredPortIndex >= 0 &&
                    state.canvas.hoveredPortIndex <
                        static_cast<int>(node->inputPorts().size()) - 1) {
                    if (removePureFunctionPair(
                            graph, *node,
                            static_cast<size_t>(state.canvas.hoveredPortIndex))) {
                        state.project.dirty = true;
                    }
                } else if (node) {
                    graph.disconnectInput(node->id, state.canvas.hoveredPortIndex);
                    state.project.dirty = true;
                }
            } else if (state.canvas.hoveredPortNode > 0 &&
                       !state.canvas.hoveredPortIsInput) {
                // Removing an output consumer never changes a Pure Function's
                // paired input/output schema.
                const size_t before = graph.links.size();
                graph.links.erase(
                    std::remove_if(graph.links.begin(), graph.links.end(),
                                   [&](const Link &link) {
                                       return link.fromNode ==
                                                  state.canvas.hoveredPortNode &&
                                              link.fromPort ==
                                                  state.canvas.hoveredPortIndex;
                                   }),
                    graph.links.end());
                if (graph.links.size() != before) state.project.dirty = true;
            } else if (state.canvas.hoveredNode > 0) {
                selectNode(state, state.canvas.hoveredNode);
            }
        }
    }

    if (state.canvas.draggingLink) {
        const Node *portNode = graph.find(state.canvas.linkFromNode);
        if (portNode) {
            const Rectangle box = nodeBounds(graph, *portNode);
            const Vector2 origin = worldToScreen(Vector2{box.x, box.y});
            const Rectangle screenBox{origin.x, origin.y, box.width * view.zoom, box.height * view.zoom};
            if (state.canvas.linkReverse) {
                const Vector2 start =
                    inputPortPosition(screenBox, *portNode, state.canvas.linkFromPort,
                                      view.zoom);
                const PortType type =
                    portNode->inputPorts()[static_cast<size_t>(
                        state.canvas.linkFromPort)].type;
                drawBezier(start, mouse,
                           palette::withAlpha(portTypeColor(type), 0.9f), 2.5f);
            } else {
                const Vector2 start =
                    outputPortPosition(screenBox, *portNode, state.canvas.linkFromPort,
                                       view.zoom);
                const PortType type =
                    portNode->outputPorts()[static_cast<size_t>(
                        state.canvas.linkFromPort)].type;
                drawBezier(start, mouse,
                           palette::withAlpha(portTypeColor(type), 0.9f), 2.5f);
            }
        }
    }

    ui::endScroll();

    // ---- header / hints ---------------------------------------------------
    char header[192];
    std::snprintf(header, sizeof(header), "Pipeline  -  %d blocks, %d connections  (%.0f%%)",
                  graph.nodeCount(), static_cast<int>(graph.links.size()), view.zoom * 100.0f);
    ui::drawText(Rectangle{bounds.x + 10.0f, bounds.y, bounds.width - 20.0f, 26.0f}, header, 14.0f,
                 t.text, ui::Align::Left);

    if (graph.nodeCount() == 0) {
        ui::drawText(viewport,
                     "Add blocks from the palette on the left", 16.0f,
                     palette::withAlpha(t.textDim, 0.9f), ui::Align::Center);
    }

    if (state.canvas.hoveredPortNode > 0 && !state.canvas.draggingLink) {
        const Node *node = graph.find(state.canvas.hoveredPortNode);
        if (node) {
            const bool isInput = state.canvas.hoveredPortIsInput;
            const std::vector<PortDesc> &ports = isInput ? node->inputPorts() : node->outputPorts();
            const int index = state.canvas.hoveredPortIndex;
            if (index >= 0 && index < static_cast<int>(ports.size())) {
                char text[160];
                const PortDesc &port = ports[static_cast<size_t>(index)];
                if (port.type == PortType::None) {
                    std::snprintf(text, sizeof(text), "%s : any SDT", port.name.c_str());
                } else {
                    std::snprintf(text, sizeof(text), "%s : %s", port.name.c_str(),
                                  portTypeName(port.type));
                }
                ui::drawText(Rectangle{mouse.x + 14.0f, mouse.y - 6.0f, 240.0f, 20.0f}, text, 12.0f,
                             t.text);
            }
        }
    }

}

void deleteSelectedNode(UiState &state) {
    if (state.selectedNode <= 0) return;
    const Node *node = state.project.graph.find(state.selectedNode);
    if (node && isPureFunctionBoundary(*node)) {
        setStatus(state, "Pure Function boundary blocks cannot be deleted", true);
        return;
    }
    state.project.graph.removeNode(state.selectedNode);
    selectNode(state, -1);
    state.project.dirty = true;
    setStatus(state, "Block removed");
}

void addNodeFromKind(UiState &state, const std::string &kind) {
    const int count = state.project.graph.nodeCount();
    Node *node = state.project.graph.addNode(kind, 0.0f, 0.0f);
    if (!node) {
        setStatus(state, "Unknown block kind: " + kind, true);
        return;
    }
    const Rectangle viewport{state.canvasRect.x + 1.0f, state.canvasRect.y + 26.0f,
                             state.canvasRect.width - 2.0f, state.canvasRect.height - 27.0f};
    const Rectangle box = nodeBounds(state.project.graph, *node);
    const ViewState &view = state.project.view;
    const Vector2 spawn =
        graphNodeSpawnPosition(viewport, view.panX, view.panY, view.zoom, box.width, box.height,
                               count, ui::s(10.0f));
    node->x = spawn.x;
    node->y = spawn.y;
    selectNode(state, node->id);
    state.project.dirty = true;
    setStatus(state, "Added " + node->displayTitle());
}

}  // namespace pf
