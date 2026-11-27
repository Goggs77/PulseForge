// Pure Function containers: a Group-like frame with typed input/output pairs
// around a scalar-only Math subgraph.
#pragma once

#include <string>
#include <vector>

#include "core/Node.h"

namespace pf {

class Graph;

constexpr const char *kPureFunctionKind = "sort.pure_function";
constexpr const char *kPureFunctionInputKind = "pure.input";
constexpr const char *kPureFunctionOutputKind = "pure.output";
constexpr size_t kPureFunctionMaxPairs = 16;

struct PureFunctionPair {
    std::string id;
    std::string name;
    PortType type = PortType::Scalar;
};

bool isPureFunction(const Node &node);
bool isPureFunctionBoundary(const Node &node);
bool isGroupContainer(const Node &node);
bool isPureFunctionSdt(PortType type);
bool isPureFunctionMemberQualified(const Node &node);
int pureFunctionComponentCount(PortType type);

std::vector<PureFunctionPair> pureFunctionPairs(const Node &node);
void refreshPureFunctionPorts(Node &node);
void ensurePureFunctionNodes(Graph &graph, Node &node);
void synchronizePureFunctions(Graph &graph);

const Node *pureFunctionOwnerForMember(const Graph &graph, int memberId);
Node *pureFunctionOwnerForMember(Graph &graph, int memberId);
const Node *pureFunctionInput(const Graph &graph, const Node &group);
const Node *pureFunctionOutput(const Graph &graph, const Node &group);
Node *pureFunctionInput(Graph &graph, const Node &group);
Node *pureFunctionOutput(Graph &graph, const Node &group);

int addPureFunctionPair(Graph &graph, Node &group, PortType type, const std::string &name,
                        std::string *error = nullptr);
bool removePureFunctionPair(Graph &graph, Node &group, size_t index);
bool pruneDisconnectedPureFunctionPairs(Graph &graph);

bool evaluatePureFunction(Graph &graph, Node &node, EvalContext &ctx,
                          const std::vector<Value> &in, std::vector<Value> &out);

}  // namespace pf
