#include "cumulo_adapter.h"

#include "../agent_config.h"
#include "../model_pick.h"   // runnableRouterPick: a stale saved pick runs the default (CUM-530)
#include "../store.h"
#include "../transport_tls.h"
#include "nimbus/harness/providers.h"
#include "nimbus/orch/router_route.h"   // CUM-369: shared "<upstream>/<model>" split (head parity)

namespace agent {

Capabilities CumuloAdapter::capabilities() const {
  Capabilities c;
  c.typicalLatencySec = 45;   // an extra hop through the router
  return c;
}

// Strip scheme + any path from a stored base, leaving a bare host for connect().
static String bareHost(String h) {
  int sch = h.indexOf("://");
  if (sch >= 0) h = h.substring(sch + 3);
  int sl = h.indexOf('/');
  if (sl >= 0) h = h.substring(0, sl);
  return h;
}

std::string CumuloAdapter::modelRun(const Directive& d) const {
  // "<upstream>/<model>": the model the JobEngine resolved for this spawn (a router
  // pick it accepted, or a keyless provider's model it moved here, CUM-541), else
  // the configured sub model.
  String sel = (d.model && d.model[0]) ? String(d.model) : store::subModel("cumulo");
  if (!sel.length()) sel = store::orchModel("cumulo");
  return agent::model_pick::runnableRouterPick(std::string(sel.c_str()), CUMULO_MODEL);
}

FabricErr CumuloAdapter::dispatch(const Directive& d, char outJobId[72]) {
  if (!store::hasCumuloKey()) return FabricErr::Auth;   // registered before a key exists
  // Resolve the selector through the ONE shared rule the orchestrator head also
  // uses (CUM-369), so both address the router identically: base
  // /router/<upstream>/v1 and only the bare model (the id the router prices).
  const nimbus::orch::RouterRoute route = nimbus::orch::resolveRouterRoute(modelRun(d));
  if (route.model.empty()) return FabricErr::BadRequest;
  String host = store::cumuloBase();
  if (!host.length()) host = CUMULO_HOST_DEFAULT;
  host = bareHost(host);
  providers::CompatEndpoint ep;
  ep.host = host.c_str();
  ep.basePath = route.basePath;
  ep.key = std::string(store::cumuloKey().c_str());
  ep.model = route.model;
  ep.backendTag = "cumulo";
  // The router proxies each upstream on its native wire: Anthropic speaks Messages,
  // everyone else chat-completions.
  ep.wire = (route.upstream == "anthropic") ? providers::CompatWire::AnthropicMessages
                                            : providers::CompatWire::OpenAIChat;
  // CUM-544: a router zai sub-agent carries the same bounded reasoning effort as
  // a direct Z.ai one (the router forwards the body to Z.ai as-is).
  ep.reasoningEffort = providers::reasoningEffortFor(route.upstream);
#if !defined(ARDUINO) || (defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2)
  // Whose key a refusal is about (wire.h noteParkRefusal), so that a new one ends the pause at once.
  providers::ProviderDeps pd = deviceProviderDeps();
  pd.routerKey = [] { return std::string(store::cumuloKey().c_str()); };
  return providers::openaiCompatDispatch(pd, ep, d, outJobId);
#else
  return providers::openaiCompatDispatch(deviceProviderDeps(), ep, d, outJobId);
#endif
}

FabricErr CumuloAdapter::poll(const char* jobId, ResultEnvelope& env) {
  return providers::openaiCompatPoll(deviceProviderDeps(), "cumulo", jobId, env);
}

FabricErr CumuloAdapter::cancel(const char* jobId) {
  return providers::openaiCompatCancel(deviceProviderDeps(), jobId);
}

}  // namespace agent
