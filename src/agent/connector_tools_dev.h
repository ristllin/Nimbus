#pragma once
#include <WiFiClientSecure.h>

#include <string>

#include "nimbus/harness/plain/connectors.h"
#include "nimbus/orch/tx/search.h"   // PaceFn (lane E2-Z72)
#include "nimbus/orch/tool_registry.h"

// connector_tools_dev - the device binding of lane E2-C2's connector line and its two tools
// (nimbus/harness/plain/connectors.h). Engine 2 only (tools/engine/engine2_only.txt).
//
// The tools run on the turn task, inside the turn like every other tool and outside the memory lock (the
// binding's turnTool runs before any registry dispatch). Each request takes the one TLS work slot for its length
// only: the head's own request has finished and closed its connection before a tool runs (every provider
// exchange is Connection: close and gives the slot back when it ends), so the call never opens a second session.
// The deadline is 20 s in all, the slot wait (at most 5 s) and the connection included (the head's own transport's
// bounds: a 12 s handshake; the turn task is not watched by the task watchdog, as for the head's own request);
// each socket wait while reading is at most 3 s and the read loop checks the clock, with E2-Z72's one-tick pace
// after the request and at every chunk
// (the E2-Z72 rule).
namespace agent::connectortools {

// The two tools on `reg`, owner only for the listing (their registry handlers refuse: they are answered through
// the turn, never by the LAN or a call outside a turn).
void registerTools(nimbus::orch::ToolRegistry& reg);
// ChatBindingDeps::turnTool, ahead of search and view.
bool answer(const agent::plain::ToolCall& call, const agent::plain::TurnCtx& turn, agent::plain::ToolOutput& out);
// ChatBindingDeps::connectorFacts: the last finished sweep and the working hand-entered cards.
agent::plain::ConnectorFacts facts();
// ChatBindingDeps::connectorShare.
bool share(const std::string& connectorProvider);
// Lane E2-Z72's pace (the binding's EngineDeps::pace): the call yields with it.
void usePace(nimbus::orch::tx::PaceFn pace);

// Lane E2-C6: the one request writer of the connector call and the discovery request (provider_verify.cpp) on an
// open connection to api.mistral.ai (HTTP/1.0, Connection: close, a JSON body when there is one), and the one read
// (>0 bytes, 0 nothing yet, -1 closed and drained).
void sendRequest(WiFiClientSecure& client, const String& key, const std::string& method, const std::string& path,
                 const std::string& body);
int readSome(WiFiClientSecure& client, char* dst, size_t want);

}  // namespace agent::connectortools
