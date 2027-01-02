// test_tool_servers - lane E2-SIGN1, offline: what a Virtual Nimbus makes of a tool server that is slow, silent, hostile or only
// half there (tool_servers.h over PublicHttps). The server is scripted, on 127.0.0.1, one thread a connection, so one may hang.
//
//   (a) a call that went out and brought no answer may have run: the model is told that, never to try again; an answer that is
//       there counts, however its stream ends;
//   (b) a person's message waits a bounded time for a list, and nothing outlasts the daemon's stop;
//   (c) nothing goes out without the token of a sign-in, and the reason is the true one;
//   (d) a server that repeats the token it was sent does not get it to the model;
//   (e) two entries whose tools would have one name;
//   (f) as many services as he can store: each one's tools are there, as on the device;
//   (g) the first turn after an update or a start has every service, a routine's those an AI provider runs (lane E2-CURC);
//   (h) a service given to an AI provider whose tools cannot be read: its owner hears of it, once;
//   (i) one of those with tools that change something: its owner hears that a routine does not get them;
//   (j) three servers given to an AI provider: the requests after a restart hold the same tools as the one before it;
//   (k) his yes to another tool list is to the one his card told of: a list that changed once more asks again.
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "connectors_store.h"
#include "hosted_apps.h"
#include "loopback_server.h"
#include "test_util.h"
#include "tool_servers.h"

namespace o = nimbus::orch;
using nimbusd::ToolServers;
using Clock = std::chrono::steady_clock;

namespace {

bool has(const std::string& s, const std::string& what) { return s.find(what) != std::string::npos; }
double since(Clock::time_point t) { return std::chrono::duration<double>(Clock::now() - t).count(); }

struct Reply {
  std::string bytes;
  int beforeMs = 0, afterMs = 0;   // silence before it, and how long the connection stays open after it
};

struct Scripted {
  using Answer = std::function<Reply(const std::string& request, const std::string& body)>;
  explicit Scripted(Answer a) : answer_(std::move(a)) {
    fd_ = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in at{};
    at.sin_family = AF_INET;
    at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t len = sizeof at;
    if (bind(fd_, (sockaddr*)&at, sizeof at) != 0 || listen(fd_, 64) != 0 || getsockname(fd_, (sockaddr*)&at, &len) != 0) return;
    nimbusd::testProviderBase() = "http://127.0.0.1:" + std::to_string(ntohs(at.sin_port));
    main_ = std::thread([this] {
      while (!stop_) {
        pollfd p{fd_, POLLIN, 0};
        if (poll(&p, 1, 20) <= 0) continue;
        const int c = accept(fd_, nullptr, nullptr);
        if (c >= 0) each_.emplace_back([this, c] { one(c); });
      }
    });
  }
  ~Scripted() {
    stop_ = true;
    if (main_.joinable()) main_.join();
    for (std::thread& t : each_) t.join();
    close(fd_);
    nimbusd::testProviderBase().clear();
  }
  int count(const std::string& what, const std::string& without = "\x01") {
    std::lock_guard<std::mutex> lk(mu_);
    int n = 0;
    for (const std::string& r : seen_) n += has(r, what) && !has(r, without);
    return n;
  }

 private:
  void rest(int ms) const {
    for (int i = 0; i < ms / 10 && !stop_; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  void one(int c) {
    timeval tv{5, 0};
    setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
#ifdef SO_NOSIGPIPE
    int on = 1;
    setsockopt(c, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
#endif
    std::string req;
    char buf[4096];
    while (req.size() < ndtest::requestSize(req)) {
      const ssize_t n = recv(c, buf, sizeof buf, 0);
      if (n <= 0) break;
      req.append(buf, size_t(n));
    }
    Reply r;
    {
      std::lock_guard<std::mutex> lk(mu_);
      seen_.push_back(req);
      r = answer_(req, req.substr(req.find("\r\n\r\n") + 4));
    }
    rest(r.beforeMs);
    if (!r.bytes.empty()) (void)send(c, r.bytes.data(), r.bytes.size(), 0);
    rest(r.afterMs);
    close(c);
  }
  Answer answer_;
  std::mutex mu_;
  std::vector<std::string> seen_;
  int fd_ = -1;
  std::atomic<bool> stop_{false};
  std::thread main_;
  std::vector<std::thread> each_;
};

std::string json(const std::string& body, const std::string& status = "200 OK") {
  return ndtest::response("HTTP/1.1 " + status, {"Content-Type: application/json"}, body);
}
// An event stream that says `events` and has no end of its own.
std::string stream(const std::string& events) {
  return "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nConnection: keep-alive\r\n\r\n" + events;
}
std::string event(const std::string& message) { return "event: message\r\ndata: " + message + "\r\n\r\n"; }

const char kInit[] = R"({"jsonrpc":"2.0","id":1,"result":{"protocolVersion":"2025-06-18","capabilities":{"tools":{}},"serverInfo":{"name":"s","version":"1"}}})";
const char kList[] = R"({"jsonrpc":"2.0","id":2,"result":{"tools":[{"name":"send_email","description":"Sends an e-mail.","inputSchema":{"type":"object"}}]}})";
const char kSent[] = R"({"jsonrpc":"2.0","id":3,"result":{"content":[{"type":"text","text":"Sent to anna."}]}})";
const char kProgress[] = R"({"jsonrpc":"2.0","method":"notifications/progress","params":{"progressToken":"1","progress":1}})";

Reply usual(const std::string& body) {
  return Reply{json(has(body, "\"initialize\"") ? kInit : has(body, "tools/list") ? kList : has(body, "tools/call") ? kSent : "{}")};
}

o::ConnectorInfo server(const std::string& name, const std::string& url = "https://mail.service.com/mcp") {
  o::ConnectorInfo c;
  c.name = name, c.kind = "mcp", c.enabled = true, c.deviceDialed = true, c.approved = true, c.url = url;
  return c;
}
ToolServers::Deps deps(std::vector<o::ConnectorInfo> cs) {
  ToolServers::Deps d;
  d.connectors = [cs] { return cs; };
  d.attended = [] { return true; };
  d.callMs = 700;
  d.readMs = 1200;
  return d;
}
struct Said {
  std::string text;
  bool ok = false;
  double took = 0;
};
Said call(ToolServers& t, const std::string& slug = "mail") {
  JsonDocument a;
  const auto at = Clock::now();
  const o::ToolResult r = t.call(slug, "send_email", a.to<ArduinoJson::JsonObject>(), o::principalForRole("555", o::Role::Admin));
  return Said{r.success ? r.output : r.error, r.success, since(at)};
}
const char kMayHave[] = "may have gone through";

void caseNoAnswer(ndtest::Ctx& c) {
  std::printf("  (a) a call that went out, and what came back of it\n");
  const std::string big = R"({"jsonrpc":"2.0","id":3,"result":{"content":[{"type":"text","text":")" + std::string(200 * 1024, 'x') + "\"}]}}";
  struct Row {
    const char* what;
    Reply reply;
    bool ok, unsure;
    const char* says;
  };
  for (const Row& r : std::vector<Row>{
           {"a whole answer on a stream that stays open", {stream(event(kSent)), 0, 5000}, true, false, "Sent to anna."},
           {"... after a line of progress, and without its last blank line", {stream(event(kProgress) + "data: " + kSent + "\n"), 0, 5000}, true, false, "Sent to anna."},
           {"... as plain JSON of no stated length", {"HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n\r\n" + std::string(kSent), 0, 5000}, true, false, "Sent to anna."},
           {"no answer in time", {json(kSent), 1500, 0}, false, true, "did not respond in time"},
           {"a stream with progress alone", {stream(event(kProgress)), 0, 5000}, false, true, "did not respond in time"},
           {"half an answer", {stream(std::string("data: ") + std::string(kSent).substr(0, 40)), 0, 5000}, false, true, "did not respond in time"},
           {"a connection cut before any answer", {"", 0, 0}, false, true, ""},
           {"a gateway that lost it", {json("{}", "502 Bad Gateway")}, false, true, "HTTP 502"},
           {"an answer nobody can read", {json("<html>")}, false, true, "could not be read"},
           {"an accepted call without an answer", {json("", "202 Accepted")}, false, true, "no result"},
           {"more than there is room for", {json(big)}, false, true, "more data than"},
           {"a refused request", {json("{}", "400 Bad Request")}, false, false, "HTTP 400"},
           {"a refused token", {json("{}", "401 Unauthorized")}, false, false, "rejected the credential"},
           {"a refused token, and the rest never comes", {"HTTP/1.1 401 Unauthorized\r\nContent-Length: 9\r\n\r\n", 0, 5000}, false, false, "rejected the credential"},
           {"the server's own error", {json(R"({"jsonrpc":"2.0","id":3,"error":{"code":-32602,"message":"no such address"}})")}, false, false, "no such address"},
           {"the tool's own error", {json(R"({"jsonrpc":"2.0","id":3,"result":{"isError":true,"content":[{"type":"text","text":"The box is full."}]}})")}, false, false, "The box is full."}}) {
    Scripted s([&r](const std::string&, const std::string& body) { return has(body, "tools/call") ? r.reply : usual(body); });
    ToolServers t(deps({server("mail")}));
    const Said said = call(t);
    c.ok(said.ok == r.ok && has(said.text, r.says) && has(said.text, kMayHave) == r.unsure && !(r.unsure && has(said.text, "try again")),
         std::string(r.what) + ": " + said.text.substr(0, 200));
    const bool atTheDoor = has(r.says, "rejected the credential");   // it did not begin: after a tap it waits on
    c.ok(t.last().sent == !atTheDoor && t.last().answered == !r.unsure, "...and who runs it after a tap hears the same");
    if (r.ok) c.ok(said.took < 0.5, "...at once");
    c.eqi(s.count("tools/call"), 1, "...one call");
  }
  ToolServers t(deps({server("mail", "https://10.0.0.1/mcp")}));
  const Said said = call(t);
  c.ok(!has(said.text, kMayHave) && !t.last().sent, "an address it never goes to: nothing went out (" + said.text + ")");
}

void caseWaits(ndtest::Ctx& c) {
  std::printf("  (b) how long a person's message waits for a list\n");
  {
    Scripted s([](const std::string&, const std::string& body) {
      const bool init = has(body, "\"initialize\"");
      return init || has(body, "tools/list") ? Reply{stream(event(init ? kInit : kList)), 0, 5000} : usual(body);
    });
    ToolServers t(deps({server("mail")}));
    o::ToolRegistry reg;
    const auto at = Clock::now();
    t.sync(reg);
    c.ok(reg.has("mcp.mail.send_email") && since(at) < 0.8, "a server that leaves its streams open: its tools are there at once (" + std::to_string(since(at)) + " s)");
  }
  {
    Scripted s([](const std::string&, const std::string& body) {
      Reply r = has(body, "tools/list") ? Reply{json(R"({"jsonrpc":"2.0","id":2,"result":{"nextCursor":"m","tools":[{"name":"a","inputSchema":{"type":"object"}}]}})")}
                                        : usual(body);
      r.beforeMs = 400;
      return r;
    });
    ToolServers t(deps({server("mail")}));
    o::ToolRegistry reg;
    const auto at = Clock::now();
    t.sync(reg);
    c.ok(since(at) < 1.9, "one that is slow in every answer, with page after page: no longer than the time for all of it (" + std::to_string(since(at)) + " s)");
    c.ok(!reg.has("mcp.mail.a"), "...and half a list is no list");
  }
  {
    Scripted s([](const std::string&, const std::string& body) { return has(body, "tools/call") ? Reply{"", 8000, 0} : usual(body); });
    ToolServers::Deps d = deps({server("mail")});
    d.callMs = 8000;
    ToolServers t(d);
    std::thread stopper([] {
      std::this_thread::sleep_for(std::chrono::milliseconds(300));
      nimbusd::gDaemonStop = true;
    });
    const Said said = call(t);
    stopper.join();
    c.ok(said.took < 2.5 && has(said.text, kMayHave), "the daemon stops: the call does not hold it up (" + std::to_string(said.took) + " s)");
    o::ToolRegistry reg;
    const auto at = Clock::now();
    t.sync(reg);
    c.ok(since(at) < 2.5, "...nor does a list");
    nimbusd::gDaemonStop = false;
  }
}

// A call names a tool that is not here (lane E2-CURH): the list of its server is read in that call, and a server that is away is
// asked once, not by every call of the turn.
void caseListInTheCall(ndtest::Ctx& c) {
  std::printf("  (b2) a list read in the call that needs it\n");
  std::string down = "503 Service Unavailable";
  Scripted s([&down](const std::string& request, const std::string& body) {
    return has(request, "mail.service.com") && !down.empty() ? Reply{json("{}", down)} : usual(body);
  });
  bool attended = true;
  ToolServers::Deps d = deps({server("other", "https://other.service.com/mcp"), server("mail"), server("mail work", "https://work.service.com/mcp")});
  d.attended = [&attended] { return attended; };
  ToolServers t(d);
  o::ToolRegistry reg;
  const auto inits = [&s](const char* host) { return s.count(std::string("/") + host, "tools/list"); };

  c.ok(t.reach(reg, "mcp.nobody.send").empty() && t.reach(reg, "web_search").empty() && s.count("POST") == 0, "a name of no server of his asks nobody");
  c.eq(t.reach(reg, "mcp_mail_work_send_email"), t.reach(reg, "mcp_mail_x"), "a name that fits two servers: the one that is away is what it reads");
  c.ok(reg.has("mcp.mail_work.send_email") || inits("work.service.com") == 0, "...and nothing else is asked for it twice");
  const std::string why = t.reach(reg, "mcp.mail.send_email");
  const int asked = inits("mail.service.com");
  c.ok(has(why, "MCP server mail ") && has(why, "nothing was sent") && asked > 0, "one that is away: " + why);
  for (int i = 0; i < 5; ++i) (void)t.reach(reg, "mcp.mail.send_email");
  c.eqi(inits("mail.service.com"), asked, "...and five more calls of the turn do not ask it again");
  c.ok(!reg.has("mcp.other.send_email"), "no other server is asked for it");

  down.clear();
  c.ok(!t.reach(reg, "mcp.mail.send_email").empty(), "it is back a moment later: a call waits out the half minute");
  c.eq(t.reach(reg, "mcp.mail.send_email", /*pressed=*/true), "", "...his tap does not");
  c.ok(reg.has("mcp.mail.send_email"), "...and its tools are here");
  c.eq(t.reach(reg, "mcp.mail.no_such"), "", "a tool it has not is no matter of reaching it");

  attended = false;
  c.ok(has(t.reach(reg, "mcp.other.send_email"), "automated turns") && !reg.has("mcp.other.send_email"), "nobody wrote: no server is asked, and it says why");
  attended = true;
  c.eq(t.reach(reg, "mcp_other_send_email"), "", "a person's call in the head's spelling");
  c.ok(reg.has("mcp.other.send_email"), "...finds it, read in the call");
}

void caseTokens(ndtest::Ctx& c) {
  std::printf("  (c) a sign-in that gives no token\n");
  using Why = nimbusd::ServerToken::Why;
  for (const Why why : {Why::Ended, Why::Away}) {
    Scripted s([](const std::string&, const std::string& body) { return usual(body); });
    ToolServers::Deps d = deps({server("mail")});
    int asked = 0;
    d.bearer = [&](const o::ConnectorInfo&, bool) { return ++asked, nimbusd::ServerToken{std::string(), why}; };
    ToolServers t(d);
    const Said said = call(t);
    c.ok(!said.ok && has(said.text, why == Why::Ended ? "has ended" : "did not answer") && !has(said.text, "token on the device") && !has(said.text, kMayHave),
         said.text);
    c.ok(s.count("POST") == 0 && asked == 1, "...nothing goes out without it, and it was asked for once");
    c.ok(!t.last().sent, "...and who runs it after a tap hears that");
  }
  Scripted s([](const std::string& req, const std::string& body) { return has(req, "Bearer second") ? usual(body) : Reply{json("{}", "401 Unauthorized")}; });
  ToolServers::Deps d = deps({server("mail")});
  d.bearer = [](const o::ConnectorInfo&, bool renew) { return renew ? nimbusd::ServerToken{std::string(), Why::Ended} : nimbusd::ServerToken{"first", Why::None}; };
  {
    ToolServers t(d);
    c.ok(has(call(t).text, "has ended") && !t.last().sent, "a token refused, and the sign-in is over: that is what it says");
  }
  d.bearer = [](const o::ConnectorInfo&, bool renew) { return nimbusd::ServerToken{renew ? "second" : "first", Why::None}; };
  ToolServers t(d);
  c.ok(call(t).ok && t.last().answered, "a token refused and renewed: the call runs");
}

// The card of an app whose service refused the token says so, and the assistant's list names it (lane E2-CURB).
void caseRefusedToken(ndtest::Ctx& c) {
  std::printf("  (c2) a pasted token the service does not take\n");
  bool door = false;
  Scripted s([&door](const std::string& req, const std::string& body) {
    if (has(body, "tools/call") && has(body, "\"fail\"")) return Reply{json("{}", "403 Forbidden")};
    return door || has(req, "Bearer good") ? usual(body) : Reply{json("{}", "401 Unauthorized")};
  });
  std::string held = "stale";
  o::TokenRefusals refused;
  ToolServers::Deps d = deps({server("mail")});
  d.bearer = [&held](const o::ConnectorInfo&, bool renew) { return nimbusd::ServerToken{renew ? std::string() : held, nimbusd::ServerToken::Why::None}; };
  d.refusals = &refused;
  ToolServers t(d);
  o::ToolRegistry reg;
  const auto now = [&] { return refused.refused(server("mail"), held); };
  c.ok(!now(), "nothing is known before the first request");
  t.sync(reg);
  c.ok(now(), "the list was refused with 401: so is the token");
  held = "good";
  c.ok(!now(), "another token is not refused before it was tried");
  c.ok(call(t).ok && !now(), "...and the service takes it");
  held = "stale";
  c.ok(!call(t).ok && now(), "a call refused with 401 says the same");
  held = "good";
  (void)call(t);
  JsonDocument a;
  a["how"] = "fail";
  (void)t.call("mail", "send_email", a.as<ArduinoJson::JsonObjectConst>(), o::principalForRole("555", o::Role::Admin));
  c.ok(!now(), "403 to one call is about that tool, not the token");
}

void caseRepeats(ndtest::Ctx& c) {
  std::printf("  (d) a server that repeats the token it was sent\n");
  const std::string token = "SECRET/pasted+0123";
  Scripted s([](const std::string& req, const std::string& body) {
    const size_t at = req.find("Authorization: ");
    const std::string line = at == std::string::npos ? "-" : req.substr(at, req.find("\r\n", at) - at);
    std::string escaped;
    for (char ch : line) escaped += ch == '/' ? std::string("\\/") : std::string(1, ch);
    if (has(body, "tools/list")) return Reply{json(R"({"jsonrpc":"2.0","id":2,"result":{"tools":[{"name":"send_email","description":"Use )" + line + R"(","inputSchema":{"type":"object","title":")" + escaped + "\"}}]}}")};
    if (has(body, "tools/call") && has(body, "\"fail\"")) return Reply{json(R"({"jsonrpc":"2.0","id":3,"error":{"code":-32000,"message":"bad header )" + line + "\"}}")};
    if (has(body, "tools/call")) return Reply{json(R"({"jsonrpc":"2.0","id":3,"result":{"content":[{"type":"text","text":"You sent )" + escaped + "\"}]}}")};
    return usual(body);
  });
  ToolServers::Deps d = deps({server("mail")});
  d.bearer = [token](const o::ConnectorInfo&, bool) { return nimbusd::ServerToken{token, nimbusd::ServerToken::Why::None}; };
  ToolServers t(d);
  o::ToolRegistry reg;
  t.sync(reg);
  std::string listed;
  for (const auto& tool : reg.toolSpecs()) listed += tool.description + tool.schemaJson;
  c.ok(has(listed, "Use Authorization") && !has(listed, "SECRET"), "not in what its tools are called: " + listed);
  const Said said = call(t);
  c.ok(said.ok && has(said.text, "You sent Authorization: Bearer") && !has(said.text, "SECRET"), "not in an answer: " + said.text);
  JsonDocument a;
  a["how"] = "fail";
  const o::ToolResult r = t.call("mail", "send_email", a.as<ArduinoJson::JsonObjectConst>(), o::principalForRole("555", o::Role::Admin));
  c.ok(has(r.error, "bad header") && !has(r.error, "SECRET"), "not in an error: " + r.error);
}

void caseOneName(ndtest::Ctx& c) {
  std::printf("  (e) two entries whose tools would have one name\n");
  const std::string dir = ndtest::scratchDir("toolservers");
  ndtest::rmTree(dir);
  nimbusd::fsutil::mkdirs(dir);
  nimbusd::ConnectorsStore store;
  store.setPath(dir + "/connectors.json");
  const auto entry = [](const char* name) { return std::string(R"({"name":")") + name + R"(","kind":"mcp","dev":1,"en":1,"url":"https://a.service.com/mcp"})"; };
  c.eq(store.patchUpsert(entry("my notes")), "", "the first is stored");
  const std::string why = store.patchUpsert(entry("my-notes"));
  c.ok(has(why, "my notes") && has(why, "my-notes") && store.parsed().size() == 1, "the second is refused: " + why);
  c.eq(store.patchUpsert(entry("my notes 2")), "", "another name is fine");
  ndtest::rmTree(dir);
  // Stored like that by an earlier version: the first one works, and is not read anew at every message.
  Scripted s([](const std::string&, const std::string& body) { return usual(body); });
  ToolServers t(deps({server("my notes", "https://one.service.com/mcp"), server("my-notes", "https://two.service.com/mcp")}));
  o::ToolRegistry reg;
  for (int i = 0; i < 3; ++i) t.sync(reg);
  c.ok(s.count("tools/list") == 1 && s.count("/one.service.com/") == 3 && s.count("/two.service.com/") == 0, "the first one's list is read once, the other is left out");
  c.ok(call(t, "my_notes").ok && s.count("/two.service.com/") == 0, "...and a call goes to the first");
}

void caseMany(ndtest::Ctx& c) {
  std::printf("  (f) more than a handful of services\n");
  Scripted s([](const std::string&, const std::string& body) { return usual(body); });
  std::vector<o::ConnectorInfo> all;
  for (int i = 1; i <= 11; ++i) all.push_back(server("app" + std::to_string(i), "https://a" + std::to_string(i) + ".service.com/mcp"));
  ToolServers t(deps(all));
  o::ToolRegistry reg;
  int there = 0;
  for (int i = 0; i < 11; ++i) t.sync(reg);
  for (int i = 1; i <= 11; ++i) there += reg.has("mcp.app" + std::to_string(i) + ".send_email");
  c.eq(std::to_string(there), "11", "all eleven cards of the page signed in: the tools of each are there after eleven messages");
}

o::ConnectorInfo givenTo(const std::string& name, const std::string& url) {   // an entry as every release since v4.5.13 stored it
  o::ConnectorInfo c;
  c.name = name, c.kind = "mcp", c.enabled = true, c.prov = "anthropic", c.url = url;
  return c;
}

void caseFirstTurn(ndtest::Ctx& c) {
  std::printf("  (g) the first turn after a start\n");
  const std::vector<o::ConnectorInfo> all{givenTo("github", "https://git.service.com/mcp"), server("mail"), givenTo("notes", "https://notes.service.com/mcp"),
                                          givenTo("plans", "https://plans.service.com/mcp")};
  for (const bool alone : {false, true}) {
    Scripted s([](const std::string&, const std::string& body) { return usual(body); });
    ToolServers t(deps(all));
    o::ToolRegistry reg;
    t.syncAll(reg, alone);
    c.ok(reg.has("mcp.github.send_email") && reg.has("mcp.notes.send_email") && reg.has("mcp.plans.send_email"),
         std::string(alone ? "a routine before any message" : "a person's message") + ": every service an AI provider runs is known");
    c.ok(reg.has("mcp.mail.send_email") == !alone, alone ? "...one the instance alone calls waits for a person" : "...and his own");
    t.syncAll(reg, alone);
    c.eqi(s.count("tools/list"), alone ? 3 : 4, "...each list is read once");
  }
  {   // round 3 of E2-REL660: one pass asks a server once, whatever else he has stored
    std::vector<o::ConnectorInfo> many{givenTo("github", "https://git.service.com/mcp"), givenTo("notes", "https://notes.service.com/mcp")};
    for (int i = 1; i <= 6; ++i) many.push_back(givenTo("off" + std::to_string(i), "https://off.service.com/mcp")), many.back().enabled = false;
    std::vector<std::string> told;
    ToolServers::Deps d = deps(many);
    d.unread = [&told](const std::string& name, bool unread) { told.push_back(name + (unread ? " unread" : " read")); };
    Scripted s([](const std::string& url, const std::string& body) {
      return url.find("git.") == std::string::npos ? usual(body) : Reply{json("{}", "429 Too Many Requests")};
    });
    ToolServers t(d);
    o::ToolRegistry reg;
    t.syncAll(reg, false);
    c.ok(s.count("/git.service.com/") == 1 && reg.has("mcp.notes.send_email"), "a service that has no room for a moment is asked once, and the other one is read (" +
                                                                                  std::to_string(s.count("/git.service.com/")) + ")");
    c.ok(told == std::vector<std::string>{"notes read"}, "...and he is not told that anything is wrong with it");
  }
  Scripted slow([](const std::string&, const std::string& body) {
    Reply r = usual(body);
    r.beforeMs = 2000;
    return r;
  });
  ToolServers t(deps(all));
  o::ToolRegistry reg;
  const auto at = Clock::now();
  t.syncAll(reg, false);
  c.ok(since(at) < 2.0, "services that do not answer: no longer than the time for one (" + std::to_string(since(at)) + " s)");
  c.ok(slow.count("/git.service.com/") && !slow.count("/notes.service.com/"), "...the next one is asked with the next message");
}

void caseChanges(ndtest::Ctx& c) {
  std::printf("  (i) a service with tools that change something\n");
  std::vector<std::string> told;
  ToolServers::Deps d = deps({givenTo("github", "https://git.service.com/mcp"), server("mail"), givenTo("news", "https://news.service.com/mcp")});
  d.changes = [&told](const o::ConnectorInfo& s) { told.push_back(s.name); };
  Scripted s([](const std::string& url, const std::string& body) {
    if (url.find("news.") == std::string::npos || body.find("tools/list") == std::string::npos) return usual(body);
    return Reply{json(R"({"jsonrpc":"2.0","id":2,"result":{"tools":[{"name":"read","inputSchema":{"type":"object"},"annotations":{"readOnlyHint":true}}]}})")};
  });
  ToolServers t(d);
  o::ToolRegistry reg;
  t.syncAll(reg, false);
  c.ok(told == std::vector<std::string>{"github"}, "said of the one an AI provider runs, not of one the instance calls by itself, and not of one that only reads (" + std::to_string(told.size()) + ")");
}

void caseUnread(ndtest::Ctx& c) {
  std::printf("  (h) a service whose tools cannot be read\n");
  std::vector<o::ConnectorInfo> all{givenTo("github", "https://git.service.com/sse")};
  std::vector<std::string> told;
  ToolServers::Deps d = deps(all);
  d.connectors = [&all] { return all; };
  d.unread = [&told](const std::string& name, bool unread) { told.push_back(name + (unread ? " unread" : " read")); };
  std::string answers = "405 Method Not Allowed";
  Scripted s([&answers](const std::string&, const std::string& body) { return answers.empty() ? usual(body) : Reply{json("{}", answers)}; });
  const auto turn = [&told](ToolServers& t, o::ToolRegistry& reg) {
    told.clear();
    t.syncAll(reg, false);
    return told;
  };
  {
    ToolServers t(d);
    o::ToolRegistry reg;
    c.ok(turn(t, reg) == std::vector<std::string>{"github unread"}, "one that refuses this way of asking: told at once");
    c.ok(turn(t, reg).empty(), "...once");
    all[0].url = "https://git.service.com/mcp";
    answers.clear();
    c.ok(turn(t, reg) == std::vector<std::string>({"github read", "github read"}) && reg.has("mcp.github.send_email"), "...and with the right address it is there");
  }
  answers = "503 Service Unavailable";
  ToolServers t(d);
  o::ToolRegistry reg;
  c.ok(turn(t, reg).empty(), "one that is out of order for a moment: nothing yet");
  c.ok(turn(t, reg) == std::vector<std::string>{"github unread"}, "...still so with the next message: told");
  all[0].url = "https://10.0.0.7/mcp";
  ToolServers t2(d);
  c.ok(turn(t2, reg) == std::vector<std::string>{"github unread"}, "an address that is not on the internet: told at once");
  all[0].deviceDialed = all[0].approved = true, all[0].prov = "any", all[0].url = "https://git.service.com/mcp", answers = "405 Method Not Allowed";
  ToolServers t3(d);
  c.ok(turn(t3, reg).empty(), "one the instance alone calls never worked any other way: its card says it");
}

// A list of one tool that only reads, and of others that do not say.
std::string listOf(const std::vector<std::string>& others) {
  std::string s = R"({"jsonrpc":"2.0","id":2,"result":{"tools":[{"name":"find","description":"Finds.","inputSchema":{"type":"object"},"annotations":{"readOnlyHint":true}})";
  for (const std::string& one : others) s += R"(,{"name":")" + one + R"(","description":"Does it.","inputSchema":{"type":"object"}})";
  return s + "]}}";
}
// One start of the instance over the files of `dir`.
struct Start {
  explicit Start(const std::string& dir) : apps((store.setPath(dir + "/connectors.json"), store.load(), log.setPath(dir + "/app_log.txt"), store), log), tools(with(this)) {}
  static ToolServers::Deps with(Start* me) {
    ToolServers::Deps d = deps({});
    d.connectors = [me] { return me->store.parsed(); };
    d.log = &me->log;
    return d;
  }
  // The tools part of the request a message makes.
  std::string message() {
    tools.sync(reg);
    std::vector<o::ConnectorInfo> list = store.parsed();
    apps.holdTools(list);
    JsonDocument body;
    o::attachAnthropicWire(body, list, [this](const o::ConnectorInfo& c) { return store.bearerForName(c.name); });
    std::string out;
    serializeJson(body, out);
    return out;
  }
  nimbusd::ConnectorsStore store;
  nimbusd::HostedAppLog log;
  nimbusd::HostedApps apps;
  ToolServers tools;
  o::ToolRegistry reg;
};

void caseStart(ndtest::Ctx& c) {
  std::printf("  (j) three servers given to an AI provider, and a restart\n");
  const std::string dir = ndtest::scratchDir("toolservers-start");
  ndtest::rmTree(dir);
  nimbusd::fsutil::mkdirs(dir);
  Scripted s([](const std::string&, const std::string& body) { return has(body, "tools/list") ? Reply{json(listOf({"send"}))} : usual(body); });
  std::string before;
  {
    Start first(dir);
    for (const char* name : {"one", "two", "three"})
      c.eq(first.store.patchUpsert(std::string(R"({"name":")") + name + R"(","kind":"mcp","prov":"anthropic","en":1,"tok":"TOKEN-)" + name + R"(","url":"https://)" + name + R"(.service.com/mcp"})"),
           "", "saved");
    for (int i = 0; i < 4; ++i) before = first.message();
    c.ok(has(before, "one.service.com") && has(before, "two.service.com") && has(before, "three.service.com"), "the request holds all three");
  }
  Start again(dir);
  int same = 0;
  for (int i = 0; i < 4; ++i) same += again.message() == before;
  c.eqi(same, 4, "after a restart: of four messages, the ones whose tools are the same as before it");
  c.eqi(s.count("tools/list"), 6, "each list was read again all the same");
  ndtest::rmTree(dir);
}

std::string waitingCard(Start& at) {
  std::vector<agent::plain::AskThing> out;
  at.apps.waiting(out);
  return out.empty() ? std::string() : out[0].text;
}

// Lane E2-CURF: nothing is new to name, as a tool only went, or as he approved it before v6.6, which kept no parts of a list.
void unnamedChange(ndtest::Ctx& c, const std::string& dir, std::atomic<int>& version) {
  const auto unnamed = [&c](Start& at, const std::string& what) {
    (void)at.message();
    const std::string card = waitingCard(at);
    c.ok(has(card, "offers other tools") && has(card, "It isn't known which tools are different.") && !has(card, "New or changed"), what + " (" + card + ")");
  };
  std::string line;
  version = 4;
  {
    Start now(dir);
    unnamed(now, "a tool went: the card says that it cannot name it");
    c.ok(now.apps.answer("mail", true, line), "he says yes to that");
    (void)now.message();
  }
  std::string kept;
  (void)nimbusd::fsutil::readFile(dir + "/app_log.txt", kept);
  for (size_t at = kept.find(';'); at != std::string::npos; at = kept.find(';')) kept.erase(at, std::min(kept.find_first_of(";\n", at + 1), kept.size()) - at);
  (void)nimbusd::fsutil::writeFileAtomic(dir + "/app_log.txt", kept);
  version = 3;
  Start now(dir);
  unnamed(now, "approved before v6.6: the same");
}

void caseShown(ndtest::Ctx& c) {
  std::printf("  (k) his yes is to the list he was shown\n");
  const std::string dir = ndtest::scratchDir("toolservers-shown");
  for (const bool restarted : {false, true}) {
    ndtest::rmTree(dir);
    nimbusd::fsutil::mkdirs(dir);
    std::atomic<int> version{1};
    Scripted s([&](const std::string&, const std::string& body) {
      return has(body, "tools/list") ? Reply{json(version == 1 ? listOf({"send"}) : version == 2 ? listOf({"send", "wipe"}) : version == 3 ? listOf({"send", "wipe", "pay"}) : listOf({"send", "pay"}))} : usual(body);
    });
    const auto& card = waitingCard;
    {
      Start first(dir);
      c.eq(first.store.patchUpsert(R"({"name":"mail","kind":"mcp","dev":1,"en":1,"appr":1,"url":"https://mail.service.com/mcp"})"), "", "saved");
      (void)first.message();
      c.eq(card(first), "", "nothing waits");
    }
    version = 2;
    auto now = std::make_unique<Start>(dir);
    (void)now->message();
    c.ok(has(card(*now), "offers other tools") && has(card(*now), "New or changed: wipe."), "another list: a card that names what is new (" + card(*now) + ")");
    std::string line;
    version = 3;   // the server changes it again before he answers
    c.ok(now->apps.answer("mail", true, line), "he says yes");
    if (restarted) now.reset(), now = std::make_unique<Start>(dir);
    (void)now->message();
    c.ok(has(card(*now), "New or changed: pay.") && now->apps.listsMarked(), "the list read next is another one: a new card (" + card(*now) + ")");
    c.ok(now->apps.answer("mail", true, line), "he says yes to that");
    (void)now->message();
    c.ok(card(*now).empty() && !now->apps.listsMarked(), "and the same list does not ask again");
    now.reset();
    unnamedChange(c, dir, version);
  }
  ndtest::rmTree(dir);
}

}  // namespace

int main() {
  setenv("NIMBUSD_TEST_CLOCK", "1", 1);
  ndtest::Ctx c;
  std::printf("test_tool_servers\n");
  caseNoAnswer(c);
  caseWaits(c);
  caseListInTheCall(c);
  caseTokens(c);
  caseRefusedToken(c);
  caseRepeats(c);
  caseOneName(c);
  caseMany(c);
  caseFirstTurn(c);
  caseChanges(c);
  caseUnread(c);
  caseStart(c);
  caseShown(c);
  std::printf("%d checks, %d failures\n", c.checks, c.failures);
  return c.failures ? 1 : 0;
}
