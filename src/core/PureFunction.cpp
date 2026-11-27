#include "core/PureFunction.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <deque>
#include <unordered_map>
#include <unordered_set>

#include "core/Graph.h"
#include "core/Json.h"
#include "core/Sorting.h"

namespace pf {

namespace {

constexpr const char *kInputPrefix = "pf.in.";
constexpr const char *kOutputPrefix = "pf.out.";
constexpr const char *kApplyKey = "pf.apply";

std::string uniquePairId(const Node &group) {
    const int sequence = std::max(1, group.pint("portSequence", 1));
    return "p" + std::to_string(sequence);
}

std::vector<PureFunctionPair> parsePairs(const std::string &text) {
    std::vector<PureFunctionPair> pairs;
    json::Value value;
    std::string error;
    if (!json::parse(text, value, &error) || !value.isArray()) return pairs;
    const size_t count = std::min(value.size(), kPureFunctionMaxPairs);
    pairs.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        const json::Value &entry = value.at(i);
        if (!entry.isObject()) continue;
        PureFunctionPair pair;
        pair.id = entry["id"].asString();
        pair.name = entry["name"].asString();
        pair.type = static_cast<PortType>(entry["type"].asInt());
        if (pair.id.empty() || pair.name.empty() || !isPureFunctionSdt(pair.type)) continue;
        if (std::find_if(pairs.begin(), pairs.end(), [&](const PureFunctionPair &other) {
                return other.id == pair.id;
            }) != pairs.end()) {
            continue;
        }
        pairs.push_back(std::move(pair));
    }
    return pairs;
}

void writePairs(Node &group, const std::vector<PureFunctionPair> &pairs) {
    json::Value array = json::Value::makeArray();
    for (const PureFunctionPair &pair : pairs) {
        json::Value entry = json::Value::makeObject();
        entry.set("id", pair.id);
        entry.set("name", pair.name);
        entry.set("type", static_cast<double>(static_cast<int>(pair.type)));
        array.push(std::move(entry));
    }
    group.setText("ports", json::write(array));
}

int ownerId(const Node &node) {
    return node.pint("owner", 0);
}

Node *findOwnedNode(Graph &graph, int groupId, const char *kind) {
    for (Node &node : graph.nodes) {
        if (node.kind == kind && ownerId(node) == groupId) return &node;
    }
    return nullptr;
}

const Node *findOwnedNode(const Graph &graph, int groupId, const char *kind) {
    for (const Node &node : graph.nodes) {
        if (node.kind == kind && ownerId(node) == groupId) return &node;
    }
    return nullptr;
}

void setMembership(Node &group, const std::vector<int> &members) {
    const std::string text = formatGroupMembers(members);
    if (group.pstr("members") != text) group.setText("members", text);
}

void snapshotAllPortLinks(const Graph &graph, int nodeId,
                          std::unordered_map<int, std::string> *inputs,
                          std::unordered_map<int, std::string> *outputs) {
    const Node *node = graph.find(nodeId);
    if (!node) return;
    for (const Link &link : graph.links) {
        if (link.toNode == nodeId && link.toPort >= 0 &&
            link.toPort < static_cast<int>(node->inputPorts().size())) {
            (*inputs)[link.toPort] =
                node->inputPorts()[static_cast<size_t>(link.toPort)].identity();
        }
        if (link.fromNode == nodeId && link.fromPort >= 0 &&
            link.fromPort < static_cast<int>(node->outputPorts().size())) {
            (*outputs)[link.fromPort] =
                node->outputPorts()[static_cast<size_t>(link.fromPort)].identity();
        }
    }
}

void remapAllPortLinks(Graph &graph, int nodeId,
                       const std::unordered_map<int, std::string> &inputs,
                       const std::unordered_map<int, std::string> &outputs) {
    const Node *node = graph.find(nodeId);
    if (!node) return;
    for (Link &link : graph.links) {
        if (link.toNode == nodeId) {
            const auto found = inputs.find(link.toPort);
            if (found == inputs.end()) continue;
            link.toPort = -1;
            for (size_t i = 0; i < node->inputPorts().size(); ++i) {
                if (node->inputPorts()[i].identity() == found->second) {
                    link.toPort = static_cast<int>(i);
                    break;
                }
            }
        }
        if (link.fromNode == nodeId) {
            const auto found = outputs.find(link.fromPort);
            if (found == outputs.end()) continue;
            link.fromPort = -1;
            for (size_t i = 0; i < node->outputPorts().size(); ++i) {
                if (node->outputPorts()[i].identity() == found->second) {
                    link.fromPort = static_cast<int>(i);
                    break;
                }
            }
        }
    }
    graph.links.erase(std::remove_if(graph.links.begin(), graph.links.end(),
                                     [&](const Link &link) {
                                         return (link.toNode == nodeId && link.toPort < 0) ||
                                                (link.fromNode == nodeId && link.fromPort < 0);
                                     }),
                      graph.links.end());
}

std::vector<int> internalEvaluationOrder(const Graph &graph, const Node &group) {
    std::unordered_set<int> members;
    for (const int id : parseGroupMembers(group.pstr("members"))) {
        const Node *node = graph.find(id);
        if (!node) continue;
        if (node->kind == kPureFunctionInputKind ||
            node->kind == kPureFunctionOutputKind ||
            (node->def && node->def->category == "Math")) {
            members.insert(id);
        }
    }
    std::unordered_map<int, int> indegree;
    std::unordered_map<int, std::vector<int>> outgoing;
    for (const int id : members) indegree[id] = 0;
    for (const Link &link : graph.links) {
        if (members.count(link.fromNode) == 0 || members.count(link.toNode) == 0) continue;
        outgoing[link.fromNode].push_back(link.toNode);
        ++indegree[link.toNode];
    }
    std::deque<int> ready;
    for (const int id : parseGroupMembers(group.pstr("members"))) {
        if (members.count(id) != 0 && indegree[id] == 0) ready.push_back(id);
    }
    std::vector<int> order;
    while (!ready.empty()) {
        const int id = ready.front();
        ready.pop_front();
        order.push_back(id);
        for (const int next : outgoing[id]) {
            if (--indegree[next] == 0) ready.push_back(next);
        }
    }
    return order.size() == members.size() ? order : std::vector<int>{};
}

float internalOutputValue(const Graph &graph, const Node &output) {
    const Link *link = graph.findInputLink(output.id, 0);
    if (!link) return 0.0f;
    const Node *source = graph.find(link->fromNode);
    if (!source || link->fromPort < 0 ||
        link->fromPort >= static_cast<int>(source->outputs.size())) {
        return 0.0f;
    }
    return source->outputs[static_cast<size_t>(link->fromPort)].asScalar(0.0f);
}

void gatherInternalInputs(const Graph &graph, Node &node, std::vector<Value> &inputs) {
    const std::vector<PortDesc> &ports = node.inputPorts();
    inputs.assign(ports.size(), Value{});
    for (size_t port = 0; port < ports.size(); ++port) {
        const Link *link = graph.findInputLink(node.id, static_cast<int>(port));
        if (!link) continue;
        const Node *source = graph.find(link->fromNode);
        if (!source || link->fromPort < 0 ||
            link->fromPort >= static_cast<int>(source->outputs.size())) {
            continue;
        }
        inputs[port] =
            convertValue(source->outputs[static_cast<size_t>(link->fromPort)], ports[port].type);
    }
}

void evaluateInternalGraph(Graph &graph, const Node &group, float input,
                           const std::vector<int> &order, EvalContext &ctx) {
    for (const int id : order) {
        Node *node = graph.find(id);
        if (!node) continue;
        node->outputs.assign(node->outputPorts().size(), Value{});
    }
    Node *inputNode = pureFunctionInput(graph, group);
    if (!inputNode || inputNode->outputs.empty()) return;
    inputNode->outputs[0] = Value::makeScalar(input);

    for (const int id : order) {
        if (id == inputNode->id) continue;
        Node *node = graph.find(id);
        if (!node || !node->enabled || !node->def || !node->def->evaluate) continue;
        gatherInternalInputs(graph, *node, node->inputScratch);
        node->def->evaluate(*node, ctx, node->inputScratch, node->outputs);
    }
}

std::array<float, 16> unpackValue(const Value &value, PortType type) {
    std::array<float, 16> components{};
    switch (type) {
        case PortType::Scalar:
        case PortType::Trigger: components[0] = value.asScalar(0.0f); break;
        case PortType::Vec2:
            components[0] = value.vec2.x;
            components[1] = value.vec2.y;
            break;
        case PortType::Vec3:
            components[0] = value.vec3.x;
            components[1] = value.vec3.y;
            components[2] = value.vec3.z;
            break;
        case PortType::Vec4:
            components[0] = value.vec4.x;
            components[1] = value.vec4.y;
            components[2] = value.vec4.z;
            components[3] = value.vec4.w;
            break;
        case PortType::Color:
            components[0] = value.color.r / 255.0f;
            components[1] = value.color.g / 255.0f;
            components[2] = value.color.b / 255.0f;
            components[3] = value.color.a / 255.0f;
            break;
        case PortType::Matrix:
            components = {value.matrix.m0,  value.matrix.m1,  value.matrix.m2,
                          value.matrix.m3,  value.matrix.m4,  value.matrix.m5,
                          value.matrix.m6,  value.matrix.m7,  value.matrix.m8,
                          value.matrix.m9,  value.matrix.m10, value.matrix.m11,
                          value.matrix.m12, value.matrix.m13, value.matrix.m14,
                          value.matrix.m15};
            break;
        default: break;
    }
    return components;
}

unsigned char colorByte(float value) {
    return static_cast<unsigned char>(
        std::lround(std::clamp(std::isfinite(value) ? value : 0.0f, 0.0f, 1.0f) * 255.0f));
}

Value packValue(PortType type, const std::array<float, 16> &components) {
    switch (type) {
        case PortType::Scalar: return Value::makeScalar(components[0]);
        case PortType::Vec2:
            return Value::makeVec2(Vector2{components[0], components[1]});
        case PortType::Vec3:
            return Value::makeVec3(Vector3{components[0], components[1], components[2]});
        case PortType::Vec4:
            return Value::makeVec4(
                Vector4{components[0], components[1], components[2], components[3]});
        case PortType::Color:
            return Value::makeColor(Color{colorByte(components[0]), colorByte(components[1]),
                                          colorByte(components[2]), colorByte(components[3])});
        case PortType::Matrix: {
            Value value;
            value.type = PortType::Matrix;
            value.matrix = Matrix{
                components[0],  components[1],  components[2],  components[3],
                components[4],  components[5],  components[6],  components[7],
                components[8],  components[9],  components[10], components[11],
                components[12], components[13], components[14], components[15]};
            return value;
        }
        default: return Value{};
    }
}

}  // namespace

bool isPureFunction(const Node &node) { return node.kind == kPureFunctionKind; }

bool isPureFunctionBoundary(const Node &node) {
    return node.kind == kPureFunctionInputKind || node.kind == kPureFunctionOutputKind;
}

bool isGroupContainer(const Node &node) {
    return node.kind == "sort.group" || isPureFunction(node);
}

bool isPureFunctionSdt(PortType type) {
    return type == PortType::Scalar || type == PortType::Vec2 || type == PortType::Vec3 ||
           type == PortType::Vec4 || type == PortType::Matrix || type == PortType::Color;
}

bool isPureFunctionMemberQualified(const Node &node) {
    return node.def && node.def->category == "Math" && !isGroupContainer(node);
}

int pureFunctionComponentCount(PortType type) {
    switch (type) {
        case PortType::Scalar:
        case PortType::Trigger: return 1;
        case PortType::Vec2: return 2;
        case PortType::Vec3: return 3;
        case PortType::Vec4:
        case PortType::Color: return 4;
        case PortType::Matrix: return 16;
        default: return 0;
    }
}

std::vector<PureFunctionPair> pureFunctionPairs(const Node &node) {
    return isPureFunction(node) ? parsePairs(node.pstr("ports"))
                                : std::vector<PureFunctionPair>{};
}

void refreshPureFunctionPorts(Node &node) {
    if (!isPureFunction(node)) return;
    const std::vector<PureFunctionPair> pairs = parsePairs(node.pstr("ports"));
    std::vector<PortDesc> inputs;
    std::vector<PortDesc> outputs;
    inputs.reserve(pairs.size() + 1);
    outputs.reserve(pairs.size());
    for (const PureFunctionPair &pair : pairs) {
        inputs.push_back(PortDesc{pair.name, pair.type, "component-wise input",
                                  std::string(kInputPrefix) + pair.id});
        outputs.push_back(PortDesc{pair.name, pair.type, "component-wise output",
                                   std::string(kOutputPrefix) + pair.id});
    }
    inputs.push_back(PortDesc{"Drag here to apply function", PortType::None,
                              "drop a Scalar, Vector, Matrix or Color port", kApplyKey});
    node.setInputPorts(std::move(inputs));
    node.setOutputPorts(std::move(outputs));
    node.outputs.resize(node.outputPorts().size());
}

void ensurePureFunctionNodes(Graph &graph, Node &group) {
    if (!isPureFunction(group)) return;
    Node *input = findOwnedNode(graph, group.id, kPureFunctionInputKind);
    if (!input) {
        input = graph.addNode(kPureFunctionInputKind, group.x + 30.0f, group.y + 90.0f);
        if (input) {
            input->setInt("owner", group.id);
            input->title = "Input";
        }
    }
    Node *output = findOwnedNode(graph, group.id, kPureFunctionOutputKind);
    if (!output) {
        output = graph.addNode(kPureFunctionOutputKind, group.x + 260.0f, group.y + 90.0f);
        if (output) {
            output->setInt("owner", group.id);
            output->title = "Output";
        }
    }
    std::vector<int> members = parseGroupMembers(group.pstr("members"));
    if (input && std::find(members.begin(), members.end(), input->id) == members.end()) {
        members.push_back(input->id);
    }
    if (output && std::find(members.begin(), members.end(), output->id) == members.end()) {
        members.push_back(output->id);
    }
    setMembership(group, members);
    refreshPureFunctionPorts(group);
}

void synchronizePureFunctions(Graph &graph) {
    std::vector<int> groupIds;
    for (const Node &node : graph.nodes) {
        if (isPureFunction(node)) groupIds.push_back(node.id);
    }
    for (const int id : groupIds) {
        if (Node *group = graph.find(id)) ensurePureFunctionNodes(graph, *group);
    }
    for (Node &group : graph.nodes) {
        if (!isPureFunction(group)) continue;
        std::vector<int> members = parseGroupMembers(group.pstr("members"));
        std::vector<int> live;
        live.reserve(members.size());
        for (const int id : members) {
            const Node *member = graph.find(id);
            if (!member) continue;
            const bool ownedBoundary =
                isPureFunctionBoundary(*member) && ownerId(*member) == group.id;
            if (!ownedBoundary && !isPureFunctionMemberQualified(*member)) continue;
            if (std::find(live.begin(), live.end(), id) == live.end()) live.push_back(id);
        }
        Node *input = findOwnedNode(graph, group.id, kPureFunctionInputKind);
        Node *output = findOwnedNode(graph, group.id, kPureFunctionOutputKind);
        if (input && std::find(live.begin(), live.end(), input->id) == live.end()) {
            live.push_back(input->id);
        }
        if (output && std::find(live.begin(), live.end(), output->id) == live.end()) {
            live.push_back(output->id);
        }
        setMembership(group, live);
        refreshPureFunctionPorts(group);
    }
    // A block moved into or out of a Pure Function cannot keep links that now
    // cross its semantic boundary. Those links must be re-established through
    // the container's typed pairs.
    graph.links.erase(
        std::remove_if(graph.links.begin(), graph.links.end(),
                       [&](const Link &link) {
                           const Node *sourceOwner =
                               pureFunctionOwnerForMember(graph, link.fromNode);
                           const Node *targetOwner =
                               pureFunctionOwnerForMember(graph, link.toNode);
                           if (!sourceOwner && !targetOwner) return false;
                           return !sourceOwner || !targetOwner ||
                                  sourceOwner->id != targetOwner->id;
                       }),
        graph.links.end());
}

const Node *pureFunctionOwnerForMember(const Graph &graph, int memberId) {
    for (const Node &group : graph.nodes) {
        if (!isPureFunction(group)) continue;
        const std::vector<int> members = parseGroupMembers(group.pstr("members"));
        if (std::find(members.begin(), members.end(), memberId) != members.end()) {
            return &group;
        }
    }
    return nullptr;
}

Node *pureFunctionOwnerForMember(Graph &graph, int memberId) {
    return const_cast<Node *>(pureFunctionOwnerForMember(static_cast<const Graph &>(graph), memberId));
}

const Node *pureFunctionInput(const Graph &graph, const Node &group) {
    return findOwnedNode(graph, group.id, kPureFunctionInputKind);
}

const Node *pureFunctionOutput(const Graph &graph, const Node &group) {
    return findOwnedNode(graph, group.id, kPureFunctionOutputKind);
}

Node *pureFunctionInput(Graph &graph, const Node &group) {
    return findOwnedNode(graph, group.id, kPureFunctionInputKind);
}

Node *pureFunctionOutput(Graph &graph, const Node &group) {
    return findOwnedNode(graph, group.id, kPureFunctionOutputKind);
}

int addPureFunctionPair(Graph &graph, Node &group, PortType type, const std::string &name,
                        std::string *error) {
    if (!isPureFunction(group) || !isPureFunctionSdt(type)) {
        if (error) *error = "Pure Function only accepts Scalar, Vector, Matrix or Color data";
        return -1;
    }
    std::vector<PureFunctionPair> pairs = parsePairs(group.pstr("ports"));
    if (pairs.size() >= kPureFunctionMaxPairs) {
        if (error) *error = "Pure Function has reached its port-pair limit";
        return -1;
    }
    std::unordered_map<int, std::string> inputKeys;
    std::unordered_map<int, std::string> outputKeys;
    snapshotAllPortLinks(graph, group.id, &inputKeys, &outputKeys);
    PureFunctionPair pair;
    pair.id = uniquePairId(group);
    pair.name = name.empty() ? std::string(portTypeName(type)) : name;
    pair.type = type;
    group.setInt("portSequence", group.pint("portSequence", 1) + 1);
    pairs.push_back(std::move(pair));
    writePairs(group, pairs);
    refreshPureFunctionPorts(group);
    remapAllPortLinks(graph, group.id, inputKeys, outputKeys);
    return static_cast<int>(pairs.size()) - 1;
}

bool removePureFunctionPair(Graph &graph, Node &group, size_t index) {
    std::vector<PureFunctionPair> pairs = parsePairs(group.pstr("ports"));
    if (!isPureFunction(group) || index >= pairs.size()) return false;
    std::unordered_map<int, std::string> inputKeys;
    std::unordered_map<int, std::string> outputKeys;
    snapshotAllPortLinks(graph, group.id, &inputKeys, &outputKeys);
    graph.disconnectInput(group.id, static_cast<int>(index));
    graph.links.erase(std::remove_if(graph.links.begin(), graph.links.end(),
                                     [&](const Link &link) {
                                         return link.fromNode == group.id &&
                                                link.fromPort == static_cast<int>(index);
                                     }),
                      graph.links.end());
    inputKeys.erase(static_cast<int>(index));
    outputKeys.erase(static_cast<int>(index));
    pairs.erase(pairs.begin() + static_cast<long>(index));
    writePairs(group, pairs);
    refreshPureFunctionPorts(group);
    remapAllPortLinks(graph, group.id, inputKeys, outputKeys);
    return true;
}

bool pruneDisconnectedPureFunctionPairs(Graph &graph) {
    bool changed = false;
    for (Node &group : graph.nodes) {
        if (!isPureFunction(group)) continue;
        std::vector<PureFunctionPair> pairs = parsePairs(group.pstr("ports"));
        for (size_t index = pairs.size(); index-- > 0;) {
            if (!graph.findInputLink(group.id, static_cast<int>(index))) {
                changed = removePureFunctionPair(graph, group, index) || changed;
                pairs = parsePairs(group.pstr("ports"));
            }
        }
    }
    return changed;
}

bool evaluatePureFunction(Graph &graph, Node &node, EvalContext &ctx,
                          const std::vector<Value> &in, std::vector<Value> &out) {
    if (!isPureFunction(node)) return false;
    const std::vector<PureFunctionPair> pairs = parsePairs(node.pstr("ports"));
    const std::vector<int> order = internalEvaluationOrder(graph, node);
    out.assign(pairs.size(), Value{});
    if (pairs.empty()) return true;
    if (order.empty()) {
        node.status = "function graph contains an invalid cycle";
        return true;
    }
    if (!pureFunctionOutput(graph, node)) {
        node.status = "function Output block is missing";
        return true;
    }

    for (size_t pairIndex = 0; pairIndex < pairs.size(); ++pairIndex) {
        const PureFunctionPair &pair = pairs[pairIndex];
        const Value inputValue = pairIndex < in.size() ? in[pairIndex] : Value{};
        const std::array<float, 16> components = unpackValue(inputValue, pair.type);
        std::array<float, 16> result{};
        const int componentCount = pureFunctionComponentCount(pair.type);
        for (int component = 0; component < componentCount; ++component) {
            evaluateInternalGraph(graph, node, components[static_cast<size_t>(component)], order,
                                  ctx);
            const Node *renderedOutput = pureFunctionOutput(graph, node);
            result[static_cast<size_t>(component)] =
                renderedOutput ? internalOutputValue(graph, *renderedOutput) : 0.0f;
        }
        out[pairIndex] = packValue(pair.type, result);
        if (pair.type == PortType::Scalar && inputValue.carrier) {
            out[pairIndex].carrier = inputValue.carrier;
        }
    }
    node.status.clear();
    return true;
}

}  // namespace pf
