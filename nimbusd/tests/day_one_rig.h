#pragma once
// The whole hosted daemon (main.cpp runDaemon: its threads, its page, its poll loop) against one server on 127.0.0.1 that
// stands in for Telegram, for Cumulo's router and for the model, over the daemon's own test seam (NIMBUSD_TEST_PROVIDER).
// Nothing leaves this machine and no key is real. Lane E2-DAY1: a test sees what a person on Telegram gets, and when.
// The program includes main.cpp first (test_hosted_day_one.cpp).
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "../../test/support/scripted_provider/scripted_provider.h"
#include "fake_router.h"
#include "test_util.h"

namespace dayone {

namespace sp = harness_test::scripted;

inline bool has(const std::string& s, const std::string& what) { return s.find(what) != std::string::npos; }
inline bool ends(const std::string& s, const std::string& tail) { return s.size() >= tail.size() && !s.compare(s.size() - tail.size(), tail.size(), tail); }
inline std::string base64(const std::string& raw) {
  std::string out;
  for (size_t i = 0; i < agent::base64Len(raw.size()); ++i)
    out += agent::detail::b64At(reinterpret_cast<const uint8_t*>(raw.data()), raw.size(), i);
  return out;
}
inline std::string quoted(const std::string& s) {
  JsonDocument d;
  d.set(s);
  std::string out;
  serializeJson(d, out);
  return out;
}

const char kKey[] = "cumulo_sk_test_day_one";
const char kChat[] = "555";     // the owner
const char kMember[] = "777";   // a second person he let in
const char kPageToken[] = "day-one-page-token";

// Cumulo's list for a key that pays, as the router writes it (router-abilities.ts).
inline std::string wholeList() {
  return "{\"v\":1,\"charged\":true,\"abilities\":["
         "{\"id\":\"web_search\",\"open\":true,\"via\":[{\"upstream\":\"openai\",\"path\":\"/v1/responses\",\"model\":\"gpt-6-luna\",\"micro_usd\":12000,\"credits\":2,\"credits_max\":5,\"cap\":2}]},"
         "{\"id\":\"image\",\"open\":true,\"via\":[{\"upstream\":\"openai\",\"path\":\"/v1/images/generations\",\"model\":\"gpt-image-2.5-flare\",\"quality\":\"medium\",\"micro_usd\":13200,\"credits\":2,\"credits_max\":8}]},"
         "{\"id\":\"voice_in\",\"open\":true,\"via\":[{\"upstream\":\"openai\",\"path\":\"/v1/audio/transcriptions\",\"model\":\"gpt-4o-mini-transcribe\",\"unit\":\"minute\",\"micro_usd\":3000,\"credits\":1,\"credits_max\":1}]},"
         "{\"id\":\"voice_out\",\"open\":true,\"via\":[{\"upstream\":\"mistral\",\"path\":\"/v1/audio/speech\",\"model\":\"voxtral-mini-tts-2603\",\"voice\":\"en_paul_happy\",\"unit\":\"minute\",\"micro_usd\":13000,\"credits\":11,\"credits_max\":11}]},"
         "{\"id\":\"code\",\"open\":true,\"via\":[{\"upstream\":\"cumulo\",\"path\":\"/v1/code/run\",\"model\":\"gpt-6-luna\",\"unit\":\"run\",\"micro_usd\":30000,\"credits\":5,\"credits_max\":5}]}]}";
}
// The same with everything closed. Cumulo's own reasons are its switches, its daily limit and a model without a price
// (router-abilities.ts); an account's empty wallet closes nothing there today, and would say so like this.
inline std::string closedList(const std::string& reason = "insufficient_credits") {
  std::string s = wholeList();
  for (size_t at = s.find("\"open\":true"); at != std::string::npos; at = s.find("\"open\":true", at))
    s.replace(at, 11, "\"open\":false,\"reason\":\"" + reason + "\"");
  return s;
}
// What Cumulo answers for an account whose credit ran out, and for one whose credit is too small for this one call.
const char kTooSmall[] = "{\"error\":\"insufficient_credits_for_call\",\"reason\":\"insufficient_credits_for_call\",\"message\":\"This call could cost up to 8 credits and you have 5.\",\"charged\":false,\"retryable\":false,\"balanceCredits\":5,\"neededCredits\":8}";
const char kNoCredit[] = "{\"error\":\"insufficient_credits\",\"reason\":\"insufficient_credits\",\"message\":\"Your balance is 0 credits.\",\"charged\":false,\"retryable\":false,\"balanceCredits\":0}";

const std::string kPicture = std::string("\xFF\xD8\xFF\xE0\x00\x10JFIF", 10) + std::string(300, 'm');
const std::string kPhoto = std::string("\xFF\xD8\xFF\xE0\x00\x10JFIF", 10) + std::string(300, 'j');
const std::string kClip = [] {   // 60 whole MP3 frames
  std::string s;
  for (int i = 0; i < 60; ++i) s += std::string("\xFF\xFB\x90\x00", 4) + std::string(413, '\x11');
  return s;
}();

// What went out to Telegram.
struct Sent {
  std::string how;    // "text", "photo", "document", "voice"
  std::string chat, text;   // the words, or the file's name
  std::string bytes;        // of an upload
};

// A round of the model: computed from the request it answers.
using Round = std::function<sp::Step(const std::string& request)>;
inline Round call(const std::string& tool, const std::string& args) { return [=](const std::string&) { return sp::call(tool.c_str(), args); }; }
inline Round more(const std::string& tool, const std::string& args) { return call("more", "{\"name\":\"" + tool + "\",\"args\":" + args + "}"); }
inline Round say(const std::string& words) { return [=](const std::string&) { return sp::say(words); }; }
// The newest stored file of a folder that the request names: "images/cat-4fk2p9.jpg".
inline std::string fileIn(const std::string& request, const std::string& folder) {
  size_t at = request.rfind(folder + "/");
  if (at == std::string::npos) return std::string();
  size_t e = at;
  while (e < request.size() && (std::isalnum((unsigned char)request[e]) || std::string("/-_.").find(request[e]) != std::string::npos)) ++e;
  std::string out = request.substr(at, e - at);
  while (!out.empty() && out.back() == '.') out.pop_back();
  return out;
}
inline Round sendOf(const std::string& kind, const std::string& folder) {
  return [=](const std::string& request) { return sp::call("send", "{\"kind\":\"" + kind + "\",\"path\":\"" + fileIn(request, folder) + "\"}"); };
}

struct World {
  std::mutex mu;
  std::string abilities = wholeList();
  int abilitiesStatus = 200;
  int modelStatus = 0;              // not 0: what every answer of the model is refused with
  bool creditEnds = false;          // after the next answer of the model there is no credit
  std::string abilityRefusal;       // not "": what every ability is refused with (402), while the model still answers
  std::atomic<int> listHangsMs{0};  // how long the list of the abilities takes to answer
  std::string unsent;               // not "": a message of the bot with these words does not go out (500)
  int unsentTimes = 1000;           // so many times
  std::string writer = kChat;       // who writes, where a line names nobody
  std::string madeFile;             // what the sandbox makes ("" nothing)
  std::vector<Round> rounds;        // the model's, in order; then "Fine."
  std::vector<std::string> asked;   // the bodies of its requests
  std::vector<std::string> paths;   // every request, "<method> <path>"
  std::vector<std::string> helpers; // the bodies of the helpers' requests
  std::vector<std::pair<int, std::string>> updates;
  std::vector<std::pair<std::string, std::string>> files;   // Telegram's, by id
  std::vector<Sent> sent;
  std::function<bool(const ndtest::FakeRouter::Seen&, ndtest::FakeRouter::Answer&)> other;   // another service's answer, asked before Cumulo's
  int nextUpdate = 100;
  sp::ScriptedProvider model{sp::Dialect::Responses};
  std::unique_ptr<ndtest::FakeRouter> server;

  World() {
    server.reset(new ndtest::FakeRouter([this](const ndtest::FakeRouter::Seen& s) { return answer(s); }, /*parallel=*/true));
  }
  std::string base() const { return "http://127.0.0.1:" + std::to_string(server->port()); }

  using Answer = ndtest::FakeRouter::Answer;
  Answer answer(const ndtest::FakeRouter::Seen& s) {
    const std::string tg = "/api.telegram.org/";
    const bool telegram = !s.path.compare(0, tg.size(), tg);
    if (telegram && has(s.path, "/getUpdates")) return polled(s.path);
    if (ends(s.path, "/router/abilities"))
      for (int ms = 0; ms < listHangsMs; ms += 10) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    std::lock_guard<std::mutex> lk(mu);
    paths.push_back(s.method + " " + s.path);
    if (telegram) return toTelegram(s);
    Answer theirs;
    if (other && other(s, theirs)) return theirs;
    if (s.path.compare(0, 23, "/app.cumulo-nimbus.ai/r")) return {401, "{\"message\":\"Unauthorized\"}"};   // nobody else has a key
    return toCumulo(s);
  }
  Answer polled(const std::string& path) {
    const int from = std::atoi(path.c_str() + path.find("offset=") + 7);
    std::string all;
    {
      std::lock_guard<std::mutex> lk(mu);
      for (const auto& u : updates)
        if (u.first >= from) all += (all.empty() ? "" : ",") + u.second;
    }
    if (all.empty()) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    return {200, "{\"ok\":true,\"result\":[" + all + "]}"};
  }
  static std::string part(const std::string& body, const std::string& name) {   // one field of a form
    const size_t at = body.find("name=\"" + name + "\"");
    const size_t from = at == std::string::npos ? at : body.find("\r\n\r\n", at);
    if (from == std::string::npos) return std::string();
    return body.substr(from + 4, body.find("\r\n--nimbusd", from + 4) - from - 4);
  }
  static std::string fileName(const std::string& body) {
    const size_t at = body.find("filename=\"");
    return at == std::string::npos ? std::string() : body.substr(at + 10, body.find('"', at + 10) - at - 10);
  }
  Answer toTelegram(const ndtest::FakeRouter::Seen& s) {
    JsonDocument d;
    if (has(s.path, "/getMe")) return {200, "{\"ok\":true,\"result\":{\"id\":1,\"username\":\"day_one_bot\"}}"};
    if (has(s.path, "/getFile")) {
      const std::string id = s.path.substr(s.path.find("file_id=") + 8);
      return {200, "{\"ok\":true,\"result\":{\"file_id\":\"" + id + "\",\"file_path\":\"" + id + "\"}}"};
    }
    if (has(s.path, "/file/")) {
      for (const auto& f : files)
        if (ends(s.path, "/" + f.first)) return {200, f.second};
      return {404, "{}"};
    }
    if (has(s.path, "/sendMessage") && !deserializeJson(d, s.body)) {
      if (!unsent.empty() && unsentTimes > 0 && has(d["text"] | "", unsent)) return --unsentTimes, Answer{500, "{\"ok\":false}"};
      sent.push_back({"text", std::to_string(d["chat_id"] | 0LL), d["text"] | "", ""});
    }
    const std::pair<const char*, const char*> uploads[] = {{"/sendPhoto", "photo"}, {"/sendDocument", "document"}, {"/sendVoice", "voice"}};
    for (const auto& u : uploads)
      if (has(s.path, u.first)) sent.push_back({u.second, part(s.body, "chat_id"), fileName(s.body), part(s.body, u.second)});
    return {200, "{\"ok\":true,\"result\":{\"message_id\":" + std::to_string(sent.size()) + "}}"};
  }
  static bool ofAnAbility(const ndtest::FakeRouter::Seen& s) {
    for (const char* path : {"/images/generations", "/audio/transcriptions", "/audio/speech", "/code/run"})
      if (ends(s.path, path)) return true;
    return has(s.body, "\"type\":\"web_search");
  }
  Answer ofSound(const ndtest::FakeRouter::Seen& s) const {
    if (ends(s.path, "/audio/speech")) return {200, has(s.path, "/mistral/") ? "{\"audio_data\":\"" + base64(kClip) + "\"}" : kClip};
    if (modelStatus) return {modelStatus, kNoCredit};
    return {200, "{\"text\":\"When do the figs want water?\"}"};
  }
  Answer toCumulo(const ndtest::FakeRouter::Seen& s) {
    if (ends(s.path, "/router/models"))
      return {200, "{\"object\":\"list\",\"data\":[{\"id\":\"openai/gpt-5.6\",\"object\":\"model\",\"owned_by\":\"openai\"}]}"};
    if (ends(s.path, "/router/abilities")) return {abilitiesStatus, abilities};
    if (!abilityRefusal.empty() && ofAnAbility(s)) return {402, abilityRefusal};
    if (ends(s.path, "/images/generations"))
      return {200, "{\"created\":1,\"data\":[{\"b64_json\":\"" + base64(kPicture) + "\"}],\"usage\":{\"input_tokens\":20,\"output_tokens\":439}}"};
    if (has(s.path, "/audio/")) return ofSound(s);
    if (ends(s.path, "/code/run")) return ran();
    if (ends(s.path, "/embeddings")) {
      std::string v = "0.5";
      for (int i = 1; i < 1024; ++i) v += ",0.25";
      return {200, "{\"data\":[{\"embedding\":[" + v + "]}],\"usage\":{\"prompt_tokens\":10}}"};
    }
    if (has(s.body, "\"type\":\"web_search"))
      return {200, "{\"id\":\"resp_1\",\"status\":\"completed\",\"model\":\"gpt-6-luna\",\"output\":[{\"type\":\"web_search_call\",\"id\":\"ws_1\",\"status\":\"completed\","
                   "\"action\":{\"type\":\"search\",\"query\":\"bridge\"}},{\"type\":\"message\",\"id\":\"msg_1\",\"status\":\"completed\",\"role\":\"assistant\",\"content\":[{\"type\":"
                   "\"output_text\",\"text\":\"The bridge opened on 3 May 2026.\",\"annotations\":[]}]}],\"usage\":{\"input_tokens\":5000,\"output_tokens\":100,\"total_tokens\":5100}}"};
    if (has(s.body, "\"name\":\"send\"")) return ofModel(s);
    return ofHelper(s);
  }
  Answer ran() const {
    JsonDocument d;
    d["exit"] = 0;
    d["timed_out"] = false;
    d["stdout"] = "19\n";   // how many characters the PDF's pages had
    d["stderr"] = "";
    d["cut"] = false;
    JsonArray out = d["files"].to<JsonArray>();
    JsonObject e = out.add<JsonObject>();
    const bool reads = madeFile.empty();   // the run that takes the words out of a PDF writes them to out.txt
    e["name"] = reads ? "out.txt" : madeFile;
    e["type"] = "application/octet-stream";
    e["base64"] = base64(reads ? "--- page 1 of 1 ---\nAn offer for a shed\n" : ends(madeFile, ".png") ? "\x89PNG\r\n\x1A\n" + std::string(200, 'c') : "bytes of " + madeFile);
    d["left_out"].to<JsonArray>();
    std::string body;
    serializeJson(d, body);
    return {200, body};
  }
  Answer ofModel(const ndtest::FakeRouter::Seen& s) {
    asked.push_back(s.body);
    if (modelStatus) return {modelStatus, kNoCredit};
    if (creditEnds) modelStatus = 402;
    sp::Step step = sp::say("Fine.");
    if (!rounds.empty()) {
      step = rounds.front()(s.body);
      rounds.erase(rounds.begin());
    }
    step.model = "gpt-5.6";
    model.push(step);
    agent::HttpRequest q;
    q.method = "POST";
    q.path = s.path;
    q.body = s.body;
    agent::HttpResponse r;
    std::string err;
    if (!model.exec(q, r, err)) return {500, err};
    return {r.status, r.body};
  }
  Answer ofHelper(const ndtest::FakeRouter::Seen& s) {
    helpers.push_back(s.body);
    if (modelStatus) return {modelStatus, kNoCredit};   // one wallet pays for all of them
    if (ends(s.path, "/responses"))
      return {200, "{\"id\":\"resp_9\",\"object\":\"response\",\"status\":\"completed\",\"model\":\"gpt-5.6-luna\",\"output\":[{\"type\":\"message\",\"id\":\"m_1\",\"role\":"
                   "\"assistant\",\"status\":\"completed\",\"content\":[{\"type\":\"output_text\",\"text\":\"The notes say: water the figs.\",\"annotations\":[]}]}],\"usage\":"
                   "{\"input_tokens\":100,\"output_tokens\":10,\"total_tokens\":110}}"};
    return {200, "{\"choices\":[{\"message\":{\"content\":\"The notes say: water the figs.\"},\"finish_reason\":\"stop\"}],\"usage\":{\"prompt_tokens\":100,\"completion_tokens\":10}}"};
  }

  // ---- the person on Telegram ----
  void comes(const std::string& fields, const std::string& chat = std::string()) { comeTogether({fields}, chat); }
  // Several messages in one answer of Telegram. A chat that starts with "-" is a group, in which the owner writes.
  void comeTogether(const std::vector<std::string>& all, const std::string& chat = std::string()) {
    std::lock_guard<std::mutex> lk(mu);
    const std::string in = chat.empty() ? writer : chat;
    const bool group = in[0] == '-';
    for (const std::string& fields : all) {
      const std::string id = std::to_string(nextUpdate);
      updates.push_back({nextUpdate++, "{\"update_id\":" + id + ",\"message\":{\"message_id\":" + id + ",\"date\":1792400000,\"from\":{\"id\":" +
                                           (group ? kChat : in) + ",\"first_name\":\"Ann\"},\"chat\":{\"id\":" + in + ",\"type\":\"" +
                                           (group ? "supergroup\",\"title\":\"Family" : "private") + "\"}," + fields + "}}"});
    }
  }
  void writes(const std::string& words, const std::string& chat = std::string()) { comes("\"text\":" + quoted(words), chat); }
  void file(const std::string& id, const std::string& bytes) {
    std::lock_guard<std::mutex> lk(mu);
    files.push_back({id, bytes});
  }
  void script(std::vector<Round> r) {
    std::lock_guard<std::mutex> lk(mu);
    rounds = std::move(r);
  }

  // ---- what reached it ----
  template <class F>
  bool await(F&& f, int ms = 6000) {
    for (int k = 0; k < ms / 10; ++k) {
      {
        std::lock_guard<std::mutex> lk(mu);
        if (f()) return true;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return false;
  }
  bool gets(const std::string& how, const std::string& what, int ms = 6000) {
    return await([&] {
      for (const Sent& s : sent)
        if (s.how == how && (has(s.text, what) || (!s.bytes.empty() && s.bytes == what))) return true;
      return false;
    }, ms);
  }
  std::string all(const std::string& chat = std::string()) {
    std::lock_guard<std::mutex> lk(mu);
    std::string out;
    for (const Sent& s : sent)
      if (chat.empty() || s.chat == chat) out += "[" + s.how + "] " + s.text + "\n";
    return out;
  }
  std::string request(size_t back = 0) {   // the model's last one
    std::lock_guard<std::mutex> lk(mu);
    return asked.size() > back ? asked[asked.size() - 1 - back] : std::string();
  }
  size_t count(const std::string& how, const std::string& what, const std::string& chat = kChat) {
    std::lock_guard<std::mutex> lk(mu);
    size_t n = 0;
    for (const Sent& s : sent) n += s.how == how && s.chat == chat && has(s.text, what);
    return n;
  }
  // Where the first message with `what` stands among all that went out; npos: none.
  size_t place(const std::string& what) {
    std::lock_guard<std::mutex> lk(mu);
    for (size_t i = 0; i < sent.size(); ++i)
      if (has(sent[i].text, what)) return i;
    return std::string::npos;
  }
  template <class F>
  void set(F&& f) {   // how the other side answers from now on
    std::lock_guard<std::mutex> lk(mu);
    f(*this);
  }
  size_t to(const std::string& path) {
    std::lock_guard<std::mutex> lk(mu);
    size_t n = 0;
    for (const std::string& p : paths) n += ends(p, path);
    return n;
  }
  void forget() {
    std::lock_guard<std::mutex> lk(mu);
    sent.clear();
    asked.clear();
    paths.clear();
  }
};

// The daemon as the image runs it, in this process. One at a time.
struct Daemon {
  World& w;
  std::string dir;
  std::string openai;   // his own OpenAI key, set in the portal ("": none)
  int port = 0;
  std::thread th;

  Daemon(World& world, const std::string& tag) : w(world), dir(ndtest::scratchDir(tag)) { ndtest::rmTree(dir); }
  ~Daemon() {
    stop();
    ndtest::rmTree(dir);
  }
  static int freePort() {
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t len = sizeof a;
    (void)bind(fd, (sockaddr*)&a, sizeof a);
    (void)getsockname(fd, (sockaddr*)&a, &len);
    close(fd);
    return ntohs(a.sin_port);
  }
  void start(const char* key) {
    for (const char* k : {"OPENAI_API_KEY", "ANTHROPIC_API_KEY", "MISTRAL_API_KEY", "TAVILY_API_KEY", "CUMULO_API_KEY", "Z_AI_TOKEN",
                          "NIMBUSD_TG_CHAT_ID", "NIMBUSD_PRIORITY", "NIMBUSD_SUB_PRIORITY", "NIMBUSD_ORCH_HOST", "NIMBUSD_EMBED_HOST"})
      unsetenv(k);
    if (key && *key) setenv("CUMULO_API_KEY", key, 1);
    if (!openai.empty()) setenv("OPENAI_API_KEY", openai.c_str(), 1);
    port = freePort();
    setenv("TELEGRAM_BOT_TOKEN", "1:TEST", 1);
    setenv("NIMBUSD_DATA_DIR", dir.c_str(), 1);
    setenv("NIMBUSD_ENGINE", "2", 1);   // as the image sets it
    setenv("NIMBUSD_TEST_CLOCK", "1", 1);
    setenv("NIMBUSD_WEB_TOKEN", kPageToken, 1);
    setenv("NIMBUSD_CONTROL_ADDR", "127.0.0.1", 1);
    setenv("NIMBUSD_CONTROL_PORT", std::to_string(port).c_str(), 1);
    setenv("NIMBUSD_TEST_PROVIDER", w.base().c_str(), 1);
    setenv("TZ", "UTC0", 1);
    nimbus::orch::providerPark().clear();
    g_stop.store(false);
    th = std::thread([] {
      nimbusd::Config cfg;
      (void)runDaemon(cfg);
    });
    for (int k = 0; k < 500 && page("GET", "/healthz").first != 200; ++k) std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  void stop() {
    g_stop.store(true);
    if (th.joinable()) th.join();
    g_stop.store(false);
  }
  // The person's page. 503: busy for a moment, asked again as the page does.
  std::pair<int, std::string> page(const std::string& method, const std::string& path, const std::string& body = std::string()) {
    std::pair<int, std::string> r;
    for (int k = 0; k < 200; ++k) {
      r = once(method, path, body);
      if (r.first != 503) break;
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return r;
  }
  std::pair<int, std::string> once(const std::string& method, const std::string& path, const std::string& body) const {
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons((uint16_t)port);
    timeval tv{20, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    std::string in;
    if (connect(fd, (sockaddr*)&a, sizeof a) == 0) {
      const std::string q = method + " " + path + " HTTP/1.1\r\nHost: 127.0.0.1\r\nX-Nimbus-Token: " + kPageToken +
                            "\r\nContent-Type: application/x-www-form-urlencoded\r\nConnection: close\r\nContent-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
      (void)send(fd, q.data(), q.size(), 0);
      char b[4096];
      for (ssize_t n = recv(fd, b, sizeof b, 0); n > 0; n = recv(fd, b, sizeof b, 0)) in.append(b, size_t(n));
    }
    close(fd);
    const size_t at = in.find("\r\n\r\n");
    return {in.size() > 12 ? std::atoi(in.c_str() + 9) : 0, at == std::string::npos ? std::string() : in.substr(at + 4)};
  }
  // "This is me": the chat is let in, and is the owner's.
  void pairs(const std::string& chat = kChat, bool owner = true) {
    (void)page("POST", "/api/telegram/approve", "id=" + chat + "&name=Ann");
    if (owner) (void)page("POST", "/api/telegram/role", "id=" + chat + "&owner=1");
  }
  int setsKey() { return page("POST", "/api/orch", std::string("cumuloKey=") + kKey).first; }
  void write(const std::string& name, const std::string& bytes) const {
    nimbusd::fsutil::mkdirs(dir + "/mem");
    (void)nimbusd::fsutil::writeFileAtomic(dir + "/" + name, bytes);
  }
};

}  // namespace dayone
