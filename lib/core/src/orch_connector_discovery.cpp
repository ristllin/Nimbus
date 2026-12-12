// Stub (red first): lane E2-C1 fills this in.
#include "nimbus/orch/connector_discovery.h"
#include "nimbus/orch/connectors_wire.h"
namespace nimbus {
namespace orch {
const char* accountStateWords(AccountState) { return ""; }
size_t ConnectorRegistry::accountCount() const { return 0; }
size_t ConnectorRegistry::connectedCount() const { return 0; }
size_t ConnectorRegistry::checkedCount() const { return 0; }
const DiscoveredConnector* ConnectorRegistry::find(const std::string&) const { return nullptr; }
std::string regClip(const std::string& s, size_t) { return s; }
std::string dumpRegistry(const ConnectorRegistry&) { return ""; }
bool loadRegistry(const std::string&, const std::string&, ConnectorRegistry&) { return true; }
std::string registryJson(const ConnectorRegistry&, bool) { return "{}"; }
void JsonScan::reset() {}
void JsonScan::feed(const char*, size_t) {}
void HttpAnswer::feed(const char*, size_t) {}
DiscoveryJob::DiscoveryJob(ConnectorRegistry& reg) : reg_(reg), scan_(nullptr, nullptr) {}
void DiscoveryJob::start() {}
void DiscoveryJob::resume() {}
void DiscoveryJob::askTools(const std::string&) {}
bool DiscoveryJob::next(std::string&) const { return false; }
void DiscoveryJob::begin() {}
void DiscoveryJob::feed(const char*, size_t) {}
DiscoveryJob::Step DiscoveryJob::finish(int, bool, uint64_t) { return Step::Done; }
void DiscoveryJob::abandon() {}
std::string pathSegment(const std::string& s) { return s; }
void workspaceFromRegistry(const ConnectorRegistry&, MistralWorkspace&) {}
}  // namespace orch
}  // namespace nimbus
