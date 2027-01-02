#include "connector_tools_dev.h"

// Lane E2-C2: engine 2 only.
#if defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2

#include <Arduino.h>
#include <WiFiClientSecure.h>
#include <freertos/FreeRTOS.h>

#include <memory>

#include "../sys/agent_log.h"
#include "../sys/net_util.h"      // tlsSetup, connectHost, tlsClose
#include "../sys/tls_arbiter.h"   // the one work slot
#include "agent_config.h"         // MISTRAL_HOST
#include "connector_discovery_dev.h"
#include "connectors.h"           // attachList: the hand-entered cards
#include "nimbus/harness/plain/request.h"   // toolDecl, declSchema
#include "nimbus/harness/turn_memory.h"   // PsramFirstScope
#include "store.h"

namespace agent::connectortools {

namespace orch = nimbus::orch;
namespace plain = agent::plain;

namespace {

constexpr uint32_t kSlotMs = 5000;     // the work slot's wait, inside the 20 s
constexpr uint32_t kHandshakeS = 12;
constexpr uint32_t kReadWaitMs = 3000;   // one socket wait while reading (under the 4 s pace rule)   // the head's own transport's handshake bound (transport_tls.cpp)
nimbus::orch::tx::PaceFn s_pace = nullptr;   // the binding's pace (orchestrator_plain.cpp turnPace)   // a handshake or one socket wait: under the 4 s pace rule

bool keyed(const std::string& p) {
  if (p == "mistral") return store::hasMistralKey();
  if (p == "openai") return store::hasOpenaiKey();
  if (p == "anthropic") return store::hasAnthropicKey();
  if (p == "zai") return store::hasZaiKey();
  return p == "any";
}

// One request's TLS session and work slot, released on every path (the guard's destructor included).
struct DevIo {
  std::unique_ptr<arbiter::WorkSlot> slot;
  WiFiClientSecure client;
  bool open = false;
  ~DevIo() { end(); }
  void end() {
    if (open) tlsClose(client);
    open = false;
    slot.reset();
  }
};

plain::ConnectorToolDeps deps(DevIo& io) {
  plain::ConnectorToolDeps d;
  d.snapshot = [](orch::ConnectorRegistry& out) { return discovery::snapshot(out); };
  d.update = [](const std::function<void(orch::ConnectorRegistry&)>& fn) { discovery::update(fn); };
  d.requestSweep = [] { (void)discovery::requestSweep(); };   // the pump starts it between turns
  d.overBudget = [](const std::string& p) { return store::providerOverBudget(p.c_str()); };
  d.log = [](const std::string& line) { alog(line.c_str()); };   // statuses and counts only
  d.io.nowMs = [] { return (uint32_t)millis(); };
  d.io.pace = s_pace;
  d.io.idle = [] { delay(5); };
  d.io.open = [&io](const std::string& method, const std::string& path, const std::string& body,
                    uint32_t deadline) -> plain::ConnectorOpen {
    const uint32_t start = millis();
    if ((int32_t)(deadline - start) <= 0) return plain::ConnectorOpen::Busy;
    io.slot.reset(new arbiter::WorkSlot(deadline - start < kSlotMs ? deadline - start : kSlotMs));
    if (!*io.slot) return plain::ConnectorOpen::Busy;
    // Ruling 158 A6: the head's own transport bounds (transport_tls.cpp: a 12 s handshake, the socket's wait to
    // what is left), inside the call's 20 s. The turn task is not watched by the task watchdog (E2-Z72): the
    // head's own connection blocks the same task the same way; the pace runs again once the request is sent.
    const uint32_t left = deadline - millis();
    if ((int32_t)left <= 0) return plain::ConnectorOpen::Busy;
    tlsSetup(io.client);
    io.client.setHandshakeTimeout(left / 1000 < kHandshakeS ? (left + 999) / 1000 : kHandshakeS);
    io.client.setConnectionTimeout(left);
    WiFiClientSecure& client = io.client;   // the request's one TLS client (net_util.h connectHost: SNI)
    if (!connectHost(client, MISTRAL_HOST, 443, (int32_t)left)) return plain::ConnectorOpen::NoConnect;
    io.client.setConnectionTimeout(kReadWaitMs);   // each read of the answer waits at most this: paced between
    io.open = true;
    sendRequest(io.client, store::mistralKey(), method, path, body);
    return plain::ConnectorOpen::Sent;
  };
  d.io.read = [&io](char* dst, size_t want) -> int { return readSome(io.client, dst, want); };
  d.io.close = [&io] { io.end(); };
  return d;
}

}  // namespace

void sendRequest(WiFiClientSecure& client, const String& key, const std::string& method, const std::string& path,
                 const std::string& body) {
  String req = String(method.c_str()) + " " + path.c_str() + " HTTP/1.0\r\nHost: " MISTRAL_HOST
               "\r\nAuthorization: Bearer " + key +
               "\r\nAccept: application/json\r\nAccept-Encoding: identity\r\nUser-Agent: Nimbus\r\nConnection: close\r\n";
  if (!body.empty()) req += String("Content-Type: application/json\r\nContent-Length: ") + String((unsigned)body.size()) + "\r\n";
  req += "\r\n";
  client.print(req);
  if (!body.empty()) client.write((const uint8_t*)body.data(), body.size());
}

int readSome(WiFiClientSecure& client, char* dst, size_t want) {
  const int r = client.read((uint8_t*)dst, want);
  if (r > 0) return r;
  return (!client.connected() && client.available() == 0) ? -1 : 0;
}

void registerTools(orch::ToolRegistry& reg) {
  // Their registry handlers refuse (the two are answered through the turn, never by the LAN or outside a turn).
  const orch::ToolHandler refuse = plain::connectorRegistryHandler();
  const auto* lister = plain::toolDecl(plain::kConnectorToolsName);
  const auto* caller = plain::toolDecl(plain::kConnectorCallName);
  if (!lister || !caller) return;
  reg.add("connector_tools", lister->description, refuse, plain::declSchema(*lister, false));
  reg.add("connector_call", caller->description, refuse, plain::declSchema(*caller, false));
  reg.setAdminOnly(plain::kConnectorToolsName);   // never offered to the LAN or a member
  reg.setAdminOnly(plain::kConnectorCallName);
}

bool answer(const plain::ToolCall& call, const plain::TurnCtx& turn, plain::ToolOutput& out) {
  if (call.name != plain::kConnectorToolsName && call.name != plain::kConnectorCallName) return false;
  const PsramFirstScope psram;   // the registry copy and the answer's bounded text off internal SRAM
  DevIo io;
  plain::ConnectorTools tools(deps(io));
  return tools.answer(call, turn, out);
}

plain::ConnectorFacts facts() {
  const PsramFirstScope psram;
  const auto list = connectors::attachList();
  plain::ConnectorFacts f = discovery::facts(plain::workingCards(list, keyed));
  f.refused = plain::refusedApps(list);   // lane E2-CURB
  return f;
}

void usePace(nimbus::orch::tx::PaceFn pace) { s_pace = pace; }

bool share(const std::string& connectorProvider) {
  return connectorProvider == plain::kConnectorProvider && discovery::shareOtherHeads();
}

}  // namespace agent::connectortools

#endif   // NIMBUS_ENGINE == 2
