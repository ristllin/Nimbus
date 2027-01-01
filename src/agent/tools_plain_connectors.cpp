// tools_plain_connectors.cpp - engine 2's binding of the remote tool servers (lane E2-P-CONN1;
// tools_plain_connectors.h).
#include "tools_plain_connectors.h"

#if !defined(NIMBUS_ENGINE) || NIMBUS_ENGINE != 2
#error "tools_plain_connectors.cpp is engine 2's: build it only in an env with -DNIMBUS_ENGINE=2"
#endif

#include "app_log_store.h"       // the count of what ran after outside content
#include "asks_device.h"   // vouched
#include "connectors.h"          // connectors::mcp::sync - engine 1's reconcile and discovery
#include "file_tools_device.h"   // tools::markOutsideCall
#include "memory_subsystem.h"    // memory::registry - the device's one registry
#include "nimbus/harness/plain/rails.h"   // dispatchAfterOutside

namespace agent::tools::connectorsdev {

void addServer(nimbus::orch::ToolRegistry& reg, const std::string& slug,
               const std::vector<nimbus::orch::mcp::ToolDef>& tools) {
  nimbus::orch::mcp::registerServerTools(
      reg, slug, tools,
      [](const std::string& s, const std::string& tool, ArduinoJson::JsonObjectConst a,
         const nimbus::orch::Principal& who) {
        // Marked even when refused, as web_search (conservative); not an app in which only the owner writes (his tick, E2-ASK2).
        if (!asksdev::vouched("mcp." + s + ".")) markOutsideCall();
        LastCall& last = lastCall();
        last = LastCall{};
        nimbus::orch::ToolResult r = connectors::mcp::callTool(s, tool, a, who, &last.sent, &last.answered);
        // E2-ASK1: what the turn had read before this call was written, not what it or another call of its answer brought. One
        // that went out and was never answered may have done it all the same.
        if (last.sent && plain::dispatchAfterOutside()) applog::ran(s.c_str(), tool);
        return r;
      });
}

LastCall& lastCall() {
  static LastCall last;   // tg_poll only
  return last;
}

void beforeTurn() { connectors::mcp::sync(memory::registry()); }

void idle() { connectors::mcp::sync(memory::registry(), true); }

}  // namespace agent::tools::connectorsdev
