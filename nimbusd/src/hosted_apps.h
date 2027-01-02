#pragma once
#include <algorithm>
#include <atomic>
#include <cstring>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "connectors_store.h"
#include "nimbus/harness/plain/ask_words.h"   // serverAsk
#include "nimbus/harness/plain/rails.h"       // AppTool
#include "nimbus/orch/connectors_wire.h"
#include "nimbus/orch/mcp_client.h"
#include "tool_servers.h"

// hosted_apps - what this instance knows of the owner's tool servers, for the rule of lane E2-ASK2: reading runs by itself, a
// change written after words from outside waits for his tap (lane E2-SIGN1). What a server says of its tools and the list he
// approved come from HostedAppLog, his approval and his two ticks from the connector's entry. The role
// src/agent/asks_device.cpp, connectors_approval.cpp and connectors.cpp portableList play on a device. Any thread.
namespace nimbusd {

// Lane E2-CURC: what the owner reads when a service he gave to an AI provider is in no request, as this instance could not read its
// tools. Until v6.5 the provider asked the service by itself, so one that refuses an instance worked before an update.
inline std::string unreadAppLine(const std::string& name) {
  return "Your assistant can't use " + name + " right now, because this Virtual Nimbus could not read the list of its tools: open "
         "Connected apps on your Nimbus page and check the address and the key on its card.";
}

// ...and what he reads when his routines may use his services: until v6.5 the provider let them use every tool of this one.
inline std::string onlyReadsLine(const std::string& name) {
  return "Your routines can now only read with " + name + ", not change anything there: when you want something changed, ask your "
         "assistant in the chat.";
}

class HostedApps {
  using ConnectorInfo = nimbus::orch::ConnectorInfo;

 public:
  HostedApps(ConnectorsStore& conns, HostedAppLog& log) : conns_(conns), log_(log) { self() = this; }
  ~HostedApps() {
    const HostedApps* me = this;
    (void)self().compare_exchange_strong(me, nullptr);
  }
  HostedApps(const HostedApps&) = delete;
  HostedApps& operator=(const HostedApps&) = delete;
  std::function<bool(const std::string& name)> signingIn;   // he is at it on the page: that will be his yes

  // RailsDeps::app. `dropped`, `pressed`: he dropped an action, or this app asked, within the last hour.
  agent::plain::AppTool tool(const std::string& name, bool dropped, bool pressed) const {
    const std::string server = nimbus::orch::mcp::serverOf(name), own = name.substr(std::min(name.size(), server.size() + 5));
    agent::plain::AppTool out;
    const bool changed = log_.changed(server);
    out.reads = log_.mark(server, own) == 'r';
    out.asks = changed || dropped || pressed;
    ConnectorInfo c;
    if (!changed && !dropped && entry(server, c)) out.free = std::find(c.freeTools.begin(), c.freeTools.end(), own) != c.freeTools.end();
    return out;
  }
  // The request itself holds words nobody approved: a list that is another than the one he said yes to.
  bool listsMarked() const { return log_.anyChanged(); }
  // EngineDeps::vouched (a plain function: one instance a process). `name` "": the tool lists; else one tool, and its app.
  static bool vouched(const std::string& name) {
    const HostedApps* const a = self().load();
    if (!a) return false;
    if (name.empty()) return !a->listsMarked();
    const std::string server = nimbus::orch::mcp::serverOf(name);
    ConnectorInfo c;
    return a->entry(server, c) && c.ownOnly && !a->log_.changed(server);
  }
  std::string listSum(const std::string& name) const {
    const std::string server = nimbus::orch::mcp::serverOf(name);
    return server.empty() ? std::string() : log_.sum(server);
  }

  std::string otherList(const std::string& name) const { return log_.otherList(nimbus::orch::mcp::serverOf(name)); }

  // What an AI provider may run of each: the tools that only read; nothing of one whose list this instance has not read yet.
  void holdTools(std::vector<ConnectorInfo>& cs) const {
    for (ConnectorInfo& c : cs) {
      if (!nimbus::orch::deviceAsks(c)) continue;
      const bool read = log_.reading(nimbus::orch::mcp::slugifyServer(c.name), c.readers);
      c.tools = c.ownOnly || read ? ConnectorInfo::Tools::Held : ConnectorInfo::Tools::NotHeld;
      if (c.ownOnly) c.readers.clear();   // all of it runs here
    }
  }

  // A service on which nothing was said yet, and which needs nothing else first (appr 0 is his no).
  bool unanswered(const ConnectorInfo& c, JsonObjectConst e) const {
    return c.deviceDialed && e["appr"].isNull() && !signsInFirst(c) && !(signingIn && signingIn(c.name));
  }
  // The cards: a service nobody has said yes or no to, and one that offers other tools than when he did.
  void waiting(std::vector<agent::plain::AskThing>& out) const {
    JsonDocument blob;
    if (deserializeJson(blob, conns_.blob())) return;
    for (JsonObject e : blob.as<JsonArray>()) {
      const ConnectorInfo c = nimbus::orch::connectorEntry(e);
      if (c.kind != "mcp" || !c.enabled || c.url.empty()) continue;
      const std::string slug = nimbus::orch::mcp::slugifyServer(c.name);
      const bool changed = nimbus::orch::deviceAsks(c) && log_.changed(slug);
      if (!changed && !unanswered(c, e)) continue;
      for (const char* his : {"appr", "tok", "oauth", "free", "own"}) e.remove(his);   // not what he says yes to
      std::string rest;
      serializeJson(e, rest);
      agent::plain::serverAsk(c.name, c.url, rest, changed ? log_.sum(slug) : std::string(), changed ? log_.news(slug) : std::vector<std::string>(), out);
    }
  }
  // His answer to one. False: nothing changed. `line`: what he reads.
  bool answer(const std::string& name, bool yes, std::string& line) {
    const std::string slug = nimbus::orch::mcp::slugifyServer(name);
    const bool anew = yes && log_.changed(slug);
    if (!conns_.answer(name, yes, anew, line)) return false;
    if (anew) log_.accept(slug);   // the list this card told of
    log_.approvals(conns_.parsed());
    return true;
  }
  // The owner's /mcp approve|deny <name>: its answer to him.
  std::string command(const std::string& args) {
    const size_t from = args.find_first_not_of(" \t\r\n"), to = args.find_last_not_of(" \t\r\n");
    const std::string all = from == std::string::npos ? std::string() : args.substr(from, to - from + 1);
    const size_t gap = all.find_first_of(" \t");
    std::string action = all.substr(0, gap);
    for (char& ch : action) ch = char(std::tolower((unsigned char)ch));
    const size_t at = gap == std::string::npos ? gap : all.find_first_not_of(" \t", gap);
    if ((action != "approve" && action != "deny") || at == std::string::npos)
      return "To let the assistant use a service you added on this instance's page, send /mcp approve and its name. To block "
             "it, send /mcp deny and its name.";
    std::string line;
    (void)answer(all.substr(at), action == "approve", line);
    return line;
  }

 private:
  static std::atomic<const HostedApps*>& self() {
    static std::atomic<const HostedApps*> it{nullptr};
    return it;
  }
  // The entry behind a tool's server name ("gmail" of mcp.gmail.send). False: this instance does not ask such a server.
  bool entry(const std::string& server, ConnectorInfo& out) const {
    for (ConnectorInfo& c : conns_.parsed()) {
      if (!nimbus::orch::deviceAsks(c) || nimbus::orch::mcp::slugifyServer(c.name) != server) continue;
      out = std::move(c);
      return true;
    }
    return false;
  }
  // A service of the page's own cards where he signs in, and has not yet: that will be his yes.
  static bool signsInFirst(const ConnectorInfo& c) {
    int n = 0;
    const nimbus::orch::KnownConnector* const k = nimbus::orch::knownConnectors(n);
    return !c.hasToken && std::any_of(k, k + n, [&c](const nimbus::orch::KnownConnector& one) { return one.signin && c.url == one.url; });
  }

  ConnectorsStore& conns_;
  HostedAppLog& log_;
};

}  // namespace nimbusd
