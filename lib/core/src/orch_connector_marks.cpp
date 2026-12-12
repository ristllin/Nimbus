// Lane E2-C2: a connector's tool marks in the registry (connector_registry.h): what a later call needs to
// decide (each tool's name, the provider's read-only mark, whether it takes no required argument).
#include "nimbus/orch/connector_registry.h"

namespace nimbus {
namespace orch {

DiscoveredConnector* ConnectorRegistry::find(const std::string& name) {
  for (auto& c : connectors)
    if (c.name == name) return &c;
  return nullptr;
}

size_t ConnectorRegistry::markCount() const {
  size_t n = 0;
  for (const auto& c : connectors) n += c.marks.size();
  return n;
}

const ConnectorToolMark* DiscoveredConnector::mark(const std::string& tool) const {
  for (const auto& m : marks)
    if (m.name == tool) return &m;
  return nullptr;
}

bool setToolMarks(ConnectorRegistry& r, const std::string& connector, const std::vector<ConnectorToolMark>& marks,
                  size_t listed, int readOnlyListed) {
  DiscoveredConnector* c = r.find(connector);
  if (!c) return false;
  const size_t others = r.markCount() - c->marks.size();
  const size_t room = others >= kRegMaxToolMarks ? 0 : kRegMaxToolMarks - others;
  const size_t bound = room < kRegMaxToolsPerConnector ? room : kRegMaxToolsPerConnector;
  c->marks.clear();
  size_t eligible = 0;
  for (const auto& m : marks) {
    if (!m.readOnly) continue;   // a changing tool is never kept: it can never run
    ++eligible;
    const bool whole = !m.name.empty() && m.name.size() <= kRegMaxToolName;   // whole or not at all
    if (whole && c->marks.size() < bound) c->marks.push_back(m);
  }
  c->marksCut = c->marks.size() < eligible;
  c->marksFull = room < eligible && c->marks.size() == room;
  c->marksRead = true;
  c->tools = (int)listed;
  c->readOnly = readOnlyListed;
  return true;
}

std::string checkTool(const DiscoveredConnector& c) {
  for (const auto& m : c.marks)
    if (m.readOnly && m.noArgs) return m.name;
  return std::string();
}

}  // namespace orch
}  // namespace nimbus
