// connectors_approval.cpp - the owner's /mcp approve|deny <name> (CUM-33), shared by both engines'
// /mcp (lane E2-P-CONN1 moved it here from engine 1's dispatcher unchanged; connectors.h). Owner-facing
// device copy, never sent to a model.
#include <ArduinoJson.h>

#include <algorithm>
#include <cstring>

#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
#include "app_log_store.h"          // the tool list an approval was given to
#include "nimbus/harness/plain/ask_words.h"   // serverAsk
#endif
#include "connectors.h"
#include "nimbus/orch/connectors_wire.h"
#include "nimbus/orch/file_aids.h"    // join
#include "nimbus/orch/mcp_client.h"   // slugifyServer
#include "nimbus/store/persist.h"   // kStorageFullMessage
#include "store.h"                  // connectorsJson, setConnectorsJson

namespace agent {
namespace connectors {
namespace mcp {

namespace {

using nimbus::orch::aids::detail::join;

// The named tool server's entry in the blob; null: none.
ArduinoJson::JsonObject entryNamed(JsonDocument& blob, const std::string& name) {
  if (!deserializeJson(blob, store::connectorsJson()) && blob.is<ArduinoJson::JsonArray>())   // truthy == error
    for (ArduinoJson::JsonObject e : blob.as<ArduinoJson::JsonArray>())
      if (strcmp(e["kind"] | "", "mcp") == 0 && name == (e["name"] | "")) return e;
  return ArduinoJson::JsonObject();
}

// Reply only after the change landed: an approval a full NVS refused would
// otherwise read as done and silently revert at the next restart.
bool storeAnswer(JsonDocument& blob, ArduinoJson::JsonObject e, bool yes) {
  e["appr"] = yes ? 1 : 0;
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  if (!yes && !e["dev"].as<bool>()) e["en"] = 0;   // one an AI provider calls: only switched off it isn't used
#endif
  String out;
  serializeJson(blob, out);
  return store::setConnectorsJson(out);
}

}  // namespace

bool answerServer(const std::string& name, bool yes, std::string& line) {
  JsonDocument blob;
  ArduinoJson::JsonObject e = entryNamed(blob, name);
  if (e.isNull()) {
    line = join({"No service called \"", name, "\" is set up. Add it on the device's web page under Connected apps first."});
    return false;
  }
  line = nimbus::store::kStorageFullMessage;
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  // Lane E2-ASK2: a yes to another tool list starts a new approval: what he let run without asking ends with the old one.
  const std::string slug = nimbus::orch::mcp::slugifyServer(name);
  const bool anew = yes && applog::listChanged(slug.c_str());
  if (anew) {
    e.remove("free");
    e.remove("own");
  }
#endif
  if (!storeAnswer(blob, e, yes)) return false;
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
  if (anew) applog::accept(slug.c_str());
#endif
  line = join({"Done. \"", name, yes ? "\" is approved. The assistant can use it in a minute." : "\" is blocked. The assistant won't use it any more."});
  return true;
}

#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2
void waitingServers(std::vector<plain::AskThing>& out) {
  JsonDocument blob;
  if (deserializeJson(blob, store::connectorsJson())) return;
  for (ArduinoJson::JsonObject e : blob.as<ArduinoJson::JsonArray>()) {
    const nimbus::orch::ConnectorInfo c = nimbus::orch::connectorEntry(e);
    if (c.kind != "mcp" || !c.enabled || c.url.empty()) continue;
    const std::string slug = nimbus::orch::mcp::slugifyServer(c.name);
    const bool changed = nimbus::orch::deviceAsks(c) && applog::listChanged(slug.c_str());
    if (!changed && (!c.deviceDialed || !e["appr"].isNull())) continue;   // he answered: 0 is his no
    for (const char* own : {"appr", "tok", "oauth", "free", "own"}) e.remove(own);   // not what he says yes to; a sign-in renews by itself
    std::string rest;
    serializeJson(e, rest);
    plain::serverAsk(c.name, c.url, rest, changed ? applog::listSum(slug.c_str()) : std::string(),
                     changed ? applog::news(slug.c_str()) : std::vector<std::string>(), out);
  }
}

bool ownerLets(const std::string& slug, const std::string& tool) {
  std::vector<nimbus::orch::ConnectorInfo> all;
  nimbus::orch::parseConnectorsJson(store::connectorsJson().c_str(), all, kMaxConnectors);
  for (const nimbus::orch::ConnectorInfo& c : all)
    if (nimbus::orch::deviceAsks(c) && nimbus::orch::mcp::slugifyServer(c.name) == slug)
      return tool.empty() ? c.ownOnly : std::find(c.freeTools.begin(), c.freeTools.end(), tool) != c.freeTools.end();
  return false;
}
#endif

std::string approvalCommand(const std::string& args) {
  // Cross-lane (CUM-33): owner approves/denies a device-dialed MCP server so
  // its tools can be discovered. Flips the `appr` bit on the mcp entry in the
  // connectors blob - the SAME NVS rail as the token-gated /api/connectors
  // write. Enforcement (discovery/retraction) lives in N4's connectors sync.
  String rest = String(args.c_str()); rest.trim();
  int sp = rest.indexOf(' ');
  String action = (sp < 0) ? rest : rest.substring(0, sp); action.toLowerCase();
  String name = (sp < 0) ? String("") : rest.substring(sp + 1); name.trim();
  if ((action != "approve" && action != "deny") || name.length() == 0)
    return "To let the assistant use a service you added on the web page, send /mcp approve and its name. To block it, "
           "send /mcp deny and its name.";
  std::string line;
  (void)answerServer(name.c_str(), action == "approve", line);
  return line;
}

}  // namespace mcp
}  // namespace connectors
}  // namespace agent
