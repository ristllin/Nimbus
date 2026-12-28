// test_control - offline (T2) proof of the daemon runtime: the engine thread
// (mailbox + snapshot) plus the 127.0.0.1 HTTP control surface, driven over a
// real loopback socket. No provider keys, no external network. Proves the
// contract the Phase-1 sidecar forwards to: health, readiness, snapshot reads
// that don't need the engine, MCP dispatch onto the engine thread, and the
// web-token gate.
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <chrono>
#include <string>
#include <thread>

#include "daemon_http.h"
#include "engine_thread.h"
#include "http_control.h"
#include "reply_buffer.h"
#include "rig.h"
#include "test_util.h"

using namespace nimbusd;

// A loopback GET/POST helper over the daemon's own curl transport.
static bool httpGet(DaemonHttpTransport& c, int port, const std::string& path,
                    const std::string& authToken, int& status, std::string& body) {
  agent::HttpRequest req;
  req.method = "GET";
  req.host = "127.0.0.1";
  req.port = port;
  req.tls = false;
  req.path = path;
  req.timeoutMs = 5000;
  if (!authToken.empty()) req.headers.push_back({"Authorization", "Bearer " + authToken});
  agent::HttpResponse resp;
  std::string err;
  if (!c.exec(req, resp, err)) return false;
  status = resp.status;
  body = resp.body;
  return true;
}

// Out-params for a request, grouped so the helpers stay within the arg-count gate.
struct HttpOut { int status = 0; std::string body; };

static bool httpPost(DaemonHttpTransport& c, int port, const std::string& path,
                     const std::string& authToken, const std::string& reqBody, HttpOut& out) {
  agent::HttpRequest req;
  req.method = "POST";
  req.host = "127.0.0.1";
  req.port = port;
  req.tls = false;
  req.path = path;
  req.timeoutMs = 5000;
  req.headers.push_back({"Content-Type", "application/json"});
  if (!authToken.empty()) req.headers.push_back({"Authorization", "Bearer " + authToken});
  req.body = reqBody;
  agent::HttpResponse resp;
  std::string err;
  if (!c.exec(req, resp, err)) return false;
  out.status = resp.status;
  out.body = resp.body;
  return true;
}

// CUM-543: the page posts its Updates and battery toggles as FormData. Over the real
// socket, with the browser's multipart Content-Type, a device-only toggle is refused
// by its own name (it used to be refused as "------WebKitFormBoundary...") and a
// hosted field applies.
static bool postForm(DaemonHttpTransport& c, int port, const std::string& token,
                     const std::string& field, const std::string& value, HttpOut& out) {
  const std::string b = "----WebKitFormBoundaryN1mbusCtlTest";
  agent::HttpRequest req;
  req.method = "POST";
  req.host = "127.0.0.1";
  req.port = port;
  req.tls = false;
  req.path = "/api/config";
  req.timeoutMs = 5000;
  req.headers.push_back({"Content-Type", "multipart/form-data; boundary=" + b});
  req.headers.push_back({"X-Nimbus-Token", token});
  req.body = "--" + b + "\r\nContent-Disposition: form-data; name=\"" + field + "\"\r\n\r\n" + value +
             "\r\n--" + b + "--\r\n";
  agent::HttpResponse resp;
  std::string err;
  if (!c.exec(req, resp, err)) return false;
  out.status = resp.status;
  out.body = resp.body;
  return true;
}

static void checkFormData(ndtest::Ctx& c, DaemonHttpTransport& client, int port, const std::string& token,
                          NimbusdRig& rig) {
  HttpOut r;
  c.ok(postForm(client, port, token, "autoUpd", "1", r) && r.status == 400,
       "a FormData device-only toggle -> 400");
  c.eq(r.body, R"({"ok":false,"error":"Not available on a hosted Nimbus: autoUpd"})",
       "refused by its real name, never the boundary line");
  c.ok(postForm(client, port, token, "devName", "Form Name", r) && r.status == 200,
       "a FormData hosted field -> 200");
  c.eq(rig.settings().devName, "Form Name", "and it applies");
}

// The whole answer to `req`, as it stands on the socket.
static std::string answerTo(int port, const std::string& req) {
  sockaddr_in to{};
  to.sin_family = AF_INET;
  to.sin_port = htons((uint16_t)port);
  to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  std::string out;
  if (fd >= 0 && ::connect(fd, (sockaddr*)&to, sizeof to) == 0) {
    ::send(fd, req.data(), req.size(), 0);
    char buf[4096];
    for (ssize_t n; (n = ::recv(fd, buf, sizeof buf, 0)) > 0;) out.append(buf, (size_t)n);
  }
  if (fd >= 0) ::close(fd);
  return out;
}
// The head of the answer to GET `path`.
static std::string headOf(int port, const std::string& path) {
  const std::string out = answerTo(port, "GET " + path + " HTTP/1.0\r\n\r\n");
  return out.substr(0, out.find("\r\n\r\n") + 2);
}

// Ruling 710: a file of 2 MiB goes in from the page, and one that is larger is refused with a sentence that names the limit.
// Only that route takes a body so large, and only after its token was checked.
static HttpOut upload(DaemonHttpTransport& client, int port, const std::string& token, size_t bytes) {
  const std::string b = "----WebKitFormBoundaryN1mbusCtlTest";
  agent::HttpRequest req;
  req.method = "POST";
  req.host = "127.0.0.1";
  req.port = port;
  req.tls = false;
  req.path = "/api/files/upload?project=chat&name=plan.pdf";
  req.timeoutMs = 20000;
  req.headers.push_back({"Content-Type", "multipart/form-data; boundary=" + b});
  if (!token.empty()) req.headers.push_back({"X-Nimbus-Token", token});
  req.body = "--" + b + "\r\nContent-Disposition: form-data; name=\"file\"; filename=\"plan.pdf\"\r\nContent-Type: application/pdf\r\n\r\n" +
             std::string(bytes, 'x') + "\r\n--" + b + "--\r\n";
  HttpOut out;
  // Asked again while the engine says it is busy, as its answer asks for: on a loaded machine it can still be putting away the
  // write before this one, whose answer is already here.
  for (int tries = 0; tries == 0 || (out.status == 503 && tries < 50); ++tries) {
    if (tries) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    agent::HttpResponse resp;
    std::string err;
    const bool answered = client.exec(req, resp, err);
    out.status = resp.status;
    out.body = answered || out.status ? resp.body : err;
  }
  return out;
}
static void checkUpload(ndtest::Ctx& c, DaemonHttpTransport& client, int port, const std::string& token, NimbusdRig& rig) {
  const size_t most = 2 * 1024 * 1024;
  HttpOut r = upload(client, port, token, most);
  std::string stored;
  c.ok(r.status == 200 && r.body.find("\"name\":\"plan.pdf\"") != std::string::npos, "a file of 2 MiB goes in: " + std::to_string(r.status) + " " + r.body);
  c.ok(rig.files().fetch("chat", "plan.pdf", stored) && stored.size() == most, "whole: " + std::to_string(stored.size()));
  rig.files().remove("chat", "plan.pdf");
  for (const size_t over : {most + 1, most + 5000, 6 * most}) {
    r = upload(client, port, token, over);
    c.ok(r.status == 413 && r.body == R"({"ok":false,"error":"The file is larger than 2 MB, the most one upload takes here. Choose a smaller one."})",
         std::to_string(over) + " bytes: refused with the limit: " + std::to_string(r.status) + " " + r.body);
    c.ok(!rig.files().fetch("chat", "plan.pdf", stored), "and nothing is stored");
  }
  // Heads alone, with no byte of the body behind them: what is refused by its head is answered at once, before a body is read.
  const auto head = [&](const std::string& path, size_t length, const std::string& key) {
    const std::string out = answerTo(port, "POST " + path + " HTTP/1.0\r\nContent-Length: " + std::to_string(length) + "\r\n" +
                                               (key.empty() ? "" : "X-Nimbus-Token: " + key + "\r\n") + "\r\n");
    return out.substr(0, out.find("\r\n")) + " | " + out.substr(std::min(out.size(), out.find("\r\n\r\n") + 4));
  };
  for (const char* key : {"", "wrong"})
    c.eq(head("/api/files/upload?project=chat&name=a", most, key), "HTTP/1.0 401 Unauthorized | {\"error\":\"unauthorized\"}", "no token, no body is read");
  c.ok(head("/api/files/upload?project=chat&name=a", 3 * most, token).find("HTTP/1.0 413 Payload Too Large | {\"ok\":false,\"error\":\"The file is larger") == 0,
       "one that is too large is refused at its head, too");
  const size_t mib = 1024 * 1024;
  for (const char* path : {"/api/config", "/api/files/delete", "/api/files/upload/x", "/mcp", "/api/message"})
    c.eq(head(path, mib + 1, token), "HTTP/1.0 413 Payload Too Large | request body too large", std::string("as before: ") + path);
}

// The page's script is asked for once per version (nimbus/net/page_split.h), the same rule as on the device.
static void checkScriptCache(ndtest::Ctx& c, int port) {
  const std::string own = std::string("/app.js?v=") + kWebUiScriptV, never = "Cache-Control: no-store\r\n";
  c.ok(headOf(port, own).find("Cache-Control: private, max-age=31536000, immutable\r\n") != std::string::npos,
       "the script of this version may be kept by the browser");
  for (const std::string& path : {std::string("/"), std::string("/app.js"), std::string("/app.js?v=0"), own + "0"})
    c.ok(headOf(port, path).find(never) != std::string::npos, "never kept: " + path);
}

// The web chat surface: the static page (ungated) plus the gated replies route.
// Assumes an owner prompt ("hi") was already posted, so the ring holds one user
// entry to read back. Kept out of main() so each stays within the complexity gate.
static void checkWebChat(ndtest::Ctx& c, DaemonHttpTransport& client, int port,
                         const std::string& token) {
  int status = 0;
  std::string body;
  c.ok(httpGet(client, port, "/", "", status, body) && status == 200,
       "GET / -> 200 without a token (the app shell is ungated)");
  c.ok(body.find("<!doctype html") != std::string::npos, "/ serves an HTML document");
  c.ok(body.find("class=tabs>") != std::string::npos && body.find("id=pane-dash") != std::string::npos,
       "/ serves the REAL Nimbus web app (nav + Home pane), not the bare chat page");
  c.ok(body.find("nimbusTok','" + token + "'") != std::string::npos,
       "the served page seeds this instance's web token (tunnel auto sign-in)");
  // Ordering: the token seed must run BEFORE the app script reads nimbusTok().
  c.ok(body.find("setItem('nimbusTok'") < body.find("function nimbusTok"),
       "the token seed is injected ahead of the app script");
  c.ok(httpGet(client, port, "/logo.svg", "", status, body) && status == 200 &&
           body.find("<svg") != std::string::npos,
       "GET /logo.svg -> 200 SVG (ungated brand mark)");
  c.ok(httpGet(client, port, "/index.html", "", status, body) && status == 200 &&
           body.find("<!doctype html") != std::string::npos,
       "GET /index.html -> 200 HTML (alias of /)");

  // /api/replies is a DATA route: gated exactly like /api/state.
  c.ok(httpGet(client, port, "/api/replies?after=0", "", status, body) && status == 401,
       "GET /api/replies without a token -> 401 (gated)");
  // The owner prompt posted earlier ("hi") was recorded as a user entry.
  c.ok(httpGet(client, port, "/api/replies?after=0", token, status, body) && status == 200,
       "GET /api/replies with token -> 200");
  c.ok(body.find("\"role\":\"user\"") != std::string::npos &&
           body.find("\"text\":\"hi\"") != std::string::npos,
       "the recorded owner prompt is returned (role user, text hi)");
  c.ok(body.find("\"providerConfigured\":false") != std::string::npos,
       "keyless instance reports providerConfigured:false (CUM-211 honest state)");
  size_t p = body.find("\"lastSeq\":");
  long last = p == std::string::npos ? -1 : std::atol(body.c_str() + p + 10);
  c.ok(last >= 1, "lastSeq advanced past the owner prompt");
  const std::string after = "/api/replies?after=" + std::to_string(last);
  c.ok(httpGet(client, port, after, token, status, body) && status == 200 &&
           body.find("\"replies\":[]") != std::string::npos,
       "after=<lastSeq> returns an empty replies set (seq filter works)");
}

// Lane E2-HST1: an MCP call that outlasts its client's wait. One that has started is paid for and runs on, so the client
// hears that and not "busy", which invites the same call again; one that has not started never runs.
static void caseMcpWait(ndtest::Ctx& c, NimbusdRig& rig) {
  EngineThread eng(&rig);
  std::atomic<int> ran{0};
  std::atomic<bool> go{false};
  Engine2Route r;
  r.mcp = [&](const std::string&, const nimbus::orch::Principal&) {
    ++ran;
    while (!go) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    return std::string("{\"jsonrpc\":\"2.0\",\"id\":7,\"result\":{}}");
  };
  eng.setEngine2(r);
  eng.start();
  const std::string call = R"({"jsonrpc":"2.0","id":7,"method":"tools/call","params":{"name":"image_generate","arguments":{"prompt":"a cat"}}})";
  HttpControl::McpReply first{0, ""}, second{0, ""};
  std::thread client([&] { first = HttpControl::mcpReply(eng, call, 300); });
  while (!ran) std::this_thread::sleep_for(std::chrono::milliseconds(2));
  second = HttpControl::mcpReply(eng, call, 50);   // while the first one runs
  client.join();
  go = true;
  (void)eng.dispatchRead([] { return std::string("done"); }).get();
  c.ok(first.status == 200 && first.body.find("\"id\":7") != std::string::npos && first.body.find("still running") != std::string::npos &&
           first.body.find("already be paid for") != std::string::npos && first.body.find("listed under Files") != std::string::npos,
       "a call that has started says so, with its id, and where a picture stands: " + first.body);
  c.ok(first.body.find("Look for") == std::string::npos && first.body.find("before you") == std::string::npos, "facts, no order");
  c.ok(HttpControl::kMcpWaitMs == 24000, "it is said before the sidecar in front of the instance gives up, after 25 seconds");
  c.ok(second.status == 503 && second.body.find("engine busy") != std::string::npos, "one that has not: busy");
  c.eqi(ran.load(), 1, "and it never runs after its client gave up");
  go = false;
  const HttpControl::McpReply other = HttpControl::mcpReply(eng, R"({"jsonrpc":"2.0","id":8,"method":"tools/call","params":{"name":"agent_spawn"}})", 300);
  go = true;
  (void)eng.dispatchRead([] { return std::string("done"); }).get();
  c.ok(other.body.find("still running") != std::string::npos && other.body.find("icture") == std::string::npos, "another call names no picture: " + other.body);
  ran = 1;
  const HttpControl::McpReply third = HttpControl::mcpReply(eng, call, 5000);
  c.ok(third.status == 200 && third.body.find("\"result\"") != std::string::npos && ran == 2, "asked again, it runs once");
  eng.stop();
  std::future<std::string> dropped = std::promise<std::string>().get_future();   // what a stop of the daemon leaves of a call
  std::atomic<bool> ticket{false};
  c.ok(HttpControl::awaitMcp(std::move(dropped), ticket, call, 5000).status == 503, "a call the stop left undone is answered, too");
}

int main() {
  ndtest::Ctx c;
  std::printf("=== daemon control surface (T2, offline, loopback) ===\n");
  for (const char* k : {"OPENAI_API_KEY", "ANTHROPIC_API_KEY", "MISTRAL_API_KEY", "TAVILY_API_KEY"})
    unsetenv(k);

  const std::string dataDir = ndtest::scratchDir("ctl") + "/data";
  ndtest::rmTree(ndtest::scratchDir("ctl"));

  Config cfg;
  NimbusdRig::Options opt;
  opt.dataDir = dataDir;
  opt.embeddings = false;
  opt.embedDims = 64;
  opt.devName = "CtlTest";
  NimbusdRig rig(cfg, opt);

  EngineThread eng(&rig);
  eng.start();

  const std::string token = "s3kret-web-token";
  ReplyBuffer replies;
  HttpControl http(&eng, "127.0.0.1", 0, token, &replies, &rig);
  const int port = http.start();
  c.ok(port > 0, "control surface bound a loopback port");

  DaemonHttpTransport client;
  int status = 0;
  std::string body;

  // ---- health is never gated ------------------------------------------------
  c.ok(httpGet(client, port, "/healthz", "", status, body) && status == 200,
       "GET /healthz -> 200 without a token");
  c.eq(body, "ok", "/healthz body");

  // ---- the gate: no token -> 401 -------------------------------------------
  c.ok(httpGet(client, port, "/api/state", "", status, body) && status == 401,
       "GET /api/state without a token -> 401");

  // ---- with the token: readiness + snapshot --------------------------------
  c.ok(httpGet(client, port, "/readyz", token, status, body) && status == 200,
       "GET /readyz with token -> 200 (engine running)");
  c.ok(httpGet(client, port, "/api/state", token, status, body) && status == 200,
       "GET /api/state with token -> 200");
  c.ok(body.find("\"name\":\"CtlTest\"") != std::string::npos,
       "state JSON carries the instance name");
  c.ok(body.find("\"running\":true") != std::string::npos, "state reports running");

  // ---- MCP dispatch runs on the engine thread ------------------------------
  HttpOut mcp;
  c.ok(httpPost(client, port, "/mcp", token,
                R"({"jsonrpc":"2.0","id":1,"method":"tools/list"})", mcp) &&
           mcp.status == 200,
       "POST /mcp tools/list -> 200");
  c.ok(mcp.body.find("memory.write") != std::string::npos,
       "the MCP tool list includes memory.write (engine dispatch worked)");

  // ---- a snapshot read returns immediately even with a turn queued ----------
  // Queue a (keyless -> fast no-op) message, then read state without blocking.
  HttpOut msg;
  c.ok(httpPost(client, port, "/api/message", token, R"({"chat_id":"owner","text":"hi"})", msg) &&
           msg.status == 202,
       "POST /api/message -> 202 (enqueued, not blocked on)");
  c.ok(httpGet(client, port, "/api/state", token, status, body) && status == 200,
       "GET /api/state still answers immediately (snapshot read)");
  c.ok(body.find("\"provVerified\":false") != std::string::npos,
       "state reports provVerified:false (keyless instance, honest)");
  c.ok(body.find("\"virtual\":true") != std::string::npos,
       "state carries the honest Virtual Nimbus marker");

  // ---- the web chat surface: static page (ungated) + replies (gated) --------
  checkWebChat(c, client, port, token);
  checkScriptCache(c, port);

  // ---- the page's FormData posts (multipart/form-data) ----------------------
  checkFormData(c, client, port, token, rig);
  checkUpload(c, client, port, token, rig);

  // ---- backup: flush-and-stream a consistent tar of the mem tree -----------
  // Seed a vector so the flushed vectors.bin has content, then pull /backup.
  rig.vectors().configure(64);
  { orch::VecEntry e; e.id = "b1"; e.content = "backup me"; e.vec.assign(64, 0); e.vec[1] = 100; rig.vectors().add(e); }
  c.ok(httpGet(client, port, "/backup", token, status, body) && status == 200,
       "GET /backup with token -> 200");
  c.ok(body.size() > 0 && body.find("vectors.bin") != std::string::npos,
       "the backup tar contains mem/vectors.bin");
  c.ok(httpGet(client, port, "/backup", "", status, body) && status == 401,
       "GET /backup without a token -> 401 (gated)");

  http.stop();
  eng.stop();
  caseMcpWait(c, rig);
  ndtest::rmTree(ndtest::scratchDir("ctl"));
  std::printf("\n%d checks, %d failures\n", c.checks, c.failures);
  std::printf("%s\n", c.failures ? "FAILED" : "PASSED");
  return c.failures ? 1 : 0;
}
