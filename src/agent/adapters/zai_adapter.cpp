#include "zai_adapter.h"

#include "../agent_config.h"
#include "../store.h"
#include "../transport_tls.h"
#include "nimbus/harness/providers.h"

namespace agent {

Capabilities ZaiAdapter::capabilities() const {
  Capabilities c;
  c.typicalLatencySec = 30;
  return c;
}

std::string ZaiAdapter::modelRun(const Directive& d) const {
  if (d.files && d.model && d.model[0]) return d.model;   // lane E2-SUB1: engine 1 runs its own model, whatever is named
  String model = store::subModel("zai");
  if (!model.length()) model = store::orchModel("zai");
  return std::string(model.c_str());
}

FabricErr ZaiAdapter::dispatch(const Directive& d, char outJobId[72]) {
  if (!store::hasZaiKey()) return FabricErr::Auth;   // registered before a key exists
  String host = store::zaiBase();
  if (!host.length()) host = ZAI_HOST_PRIMARY;
  providers::CompatEndpoint ep;
  ep.host = host.c_str();
  ep.basePath = ZAI_BASE_PATH;
  ep.key = std::string(store::zaiKey().c_str());
  ep.model = modelRun(d);
  ep.backendTag = "zai";
  ep.reasoningEffort = providers::reasoningEffortFor("zai");   // CUM-544: bounded GLM reasoning
  return providers::openaiCompatDispatch(deviceProviderDeps(), ep, d, outJobId);
}

FabricErr ZaiAdapter::poll(const char* jobId, ResultEnvelope& env) {
  return providers::openaiCompatPoll(deviceProviderDeps(), "zai", jobId, env);
}

FabricErr ZaiAdapter::cancel(const char* jobId) {
  return providers::openaiCompatCancel(deviceProviderDeps(), jobId);
}

}  // namespace agent
