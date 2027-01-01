// Lane E2-LAT3: one kept session to Telegram for the poll, the typing indicator, getFile and the files
// (nimbus/net/tg_link.h), and the shelf of the items brought in while their page is held (nimbus/net/tg_item.h).
// Over a Telegram that counts its connections:
//   - a photo, and an album of any length, needs no connection beside the poll's own;
//   - a kept session the server closed is opened again once, and the question asked again; never in a loop;
//   - "Connection: close", a body with no length and an answer in chunks are read right, on the next session;
//   - a transfer cut short is an error, never a short file; a resume starts exactly where it was asked to;
//   - an error's short body leaves the session usable; a long unread one closes it, never read as the next answer;
//   - the shelf: each item once, within its bound, nothing left behind;
//   - the whole way through the receive cycle (nimbus/net/tg_receive.h): "typing" at the page's first sight, the photos
//     brought in while it is held, one connection from the poll to the turn, none open when the turn dials its provider.
// Lane E2-LAT4: a message over it. The rule: a message is only ever the first thing on a connection just dialed. The
// server below holds it for every test of this file (send); test_tg_hooks holds it for every sender of the device.
//   - whatever the link was doing, a message gets a connection of its own and is taken once; what is asked next rides;
//   - its status is the proof, in whatever form the answer comes; a lost answer is never asked for again here;
//   - a turn's connections, by kind: the reply's serves the next poll, "typing" rides on the poll's or a peek on typing's.
#define NIMBUS_ENGINE 2   // the shipped engine: its windows and what shows "typing" (the headers below)
#include <unity.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <random>
#include <string>

#include "nimbus/net/tg_item.h"
#include "nimbus/net/tg_link.h"
#include "nimbus/net/tg_poll_sched.h"
#include "nimbus/net/tg_reply_drain.h"
#include "nimbus/net/tg_receive.h"

using nimbus::net::ItemAsk;
using nimbus::net::ItemGot;
using nimbus::net::ItemShelf;
using nimbus::net::LinkHead;
using nimbus::net::LinkSource;
using nimbus::net::TgItem;
using nimbus::net::TgLink;
using nimbus::net::TgSend;
using nimbus::net::TgSendSeen;
using nimbus::tgarc::OpenResult;

namespace {

int g_live = 0;
void* take(size_t n) {
  ++g_live;
  return std::malloc(n);
}
void give(void* p) {
  --g_live;
  std::free(p);
}
const nimbus::net::ItemMem kMem{take, give};

// Telegram behind a socket: getFile, the files, the typing indicator and an empty getUpdates.
struct Server : nimbus::net::LinkSocket {
  std::map<std::string, std::string> files;   // file id -> bytes; its path is "photos/<id>.jpg"
  enum class Body { Length, CloseHeader, NoLength, Chunked, AlwaysChunked } body = Body::Length;
  int  connects = 0, asks = 0;
  bool refuse = false;        // no connection to be had
  bool hangsUp = false;       // it closed the kept session: the next question finds it gone
  bool mute = false;          // takes every question and answers none
  bool headOnly = false;      // answers with the head alone, the session stays open
  long cutAt = -1;            // the next file ends after this many bytes, the session with it
  bool ranges = true;
  long rangeShift = 0;        // a 206 that starts elsewhere
  int  fileStatus = 200;
  std::string getFileError;   // its description, status 400
  std::string lastAsk;
  // Messages (sendMessage): the texts that reached the chat, and what becomes of the next answer.
  std::vector<std::string> chat, edits;
  enum class Told { Ok, LostEnd, LostSilent, Early, Cut } told = Told::Ok;   // taken and no answer (the session ends, or says nothing); a 100 first; as `cut`
  std::string cut;            // all that comes of the answer before the session ends
  uint32_t silence = 0;       // ms waited for an answer that did not come
  int  sayStatus = 200;
  size_t sayBody = 400;       // the answer names the whole message again
  int  onThis = 0;            // questions on this connection
  // The clock, and what a phone sent: (when it arrived, its update). A connection takes 600 ms, a question 150, a
  // photo's bytes 200 a ms.
  uint32_t now = 0;
  std::vector<std::pair<uint32_t, std::string>> sent;
  std::vector<uint32_t> typings;

  bool up() const override { return open; }
  bool connect() override {
    TEST_ASSERT_FALSE_MESSAGE(open, "a second session at once");
    if (refuse) return false;
    ++connects;
    now += 600;
    open = true, at = 0, out.clear(), last = false, onThis = 0;
    return true;
  }
  void close() override { open = false; }
  bool send(const char* text, size_t len) override {
    const std::string s(text, len);
    TEST_ASSERT_TRUE(open);
    TEST_ASSERT_EQUAL_MESSAGE(out.size(), at, "a question while an answer is unread");
    if (last || hangsUp) {
      last = true, hangsUp = false;
      return true;   // the bytes leave; nobody reads them
    }
    lastAsk = s;
    ++asks;
    ++onThis;
    now += 150;
    if (s.rfind("POST /botT/editMessage", 0) == 0) {   // lane E2-ASK2: no new message; done twice it is done once
      edits.push_back(s.substr(s.find("text=") + 5));
      if (!mute) reply(200, "{\"ok\":true}");
      return true;
    }
    if (s.rfind("GET ", 0) != 0) {
      TEST_ASSERT_EQUAL_MESSAGE(1, onThis, "a message on a connection that was used before");
      return take(s);
    }
    if (!mute) answer(s);
    return true;
  }
  int recv(uint8_t* b, size_t cap, uint32_t waitMs) override {
    TEST_ASSERT_TRUE_MESSAGE(open, "read from a closed session");
    if (at == out.size() && !last) silence += waitMs;
    if (at == out.size()) return last ? -1 : 0;
    const size_t n = std::min({cap, out.size() - at, (size_t)(1 + rng() % 1400)});
    out.copy((char*)b, n, at);
    at += n;
    return (int)n;
  }

 private:
  bool take(const std::string& s) {
    if (sayStatus / 100 == 2) chat.push_back(s.substr(s.find("text=") + 5));
    if (told == Told::LostEnd) last = true;
    if (told == Told::LostEnd || told == Told::LostSilent) return true;
    std::string body = sayStatus == 429 ? "{\"ok\":false,\"parameters\":{\"retry_after\":7}}" : "{\"ok\":true,\"result\":\"";
    if (sayStatus / 100 == 2) body += std::string(sayBody, 'm') + "\"}";
    reply(sayStatus, body);
    if (told == Told::Early) out = "HTTP/1.1 100 Continue\r\n\r\n" + out;
    if (told == Told::Cut) out = cut, last = true;
    return true;
  }
  bool open = false, last = false;
  std::string out;
  size_t at = 0;
  std::mt19937 rng{3};

  static std::string between(const std::string& s, const std::string& a, const std::string& b) {
    const size_t i = s.find(a);
    if (i == std::string::npos) return "";
    return s.substr(i + a.size(), s.find(b, i + a.size()) - i - a.size());
  }
  void reply(int status, const std::string& bytes, const std::string& more = "") {
    const bool old = lastAsk.find("HTTP/1.0\r\n") != std::string::npos;
    const Body form = body == Body::Chunked && old ? Body::NoLength : body;
    out = "HTTP/1.1 " + std::to_string(status) + " x\r\nServer: nginx/1.18.0\r\nX-Long: " + std::string(700, 'a') + "\r\n" + more;
    at = 0;
    if (form == Body::Length || form == Body::CloseHeader) out += "Content-Length: " + std::to_string(bytes.size()) + "\r\n";
    if (form == Body::CloseHeader || form == Body::NoLength || old) out += "Connection: close\r\n", last = true;
    if (form == Body::Chunked || form == Body::AlwaysChunked) out += "Transfer-Encoding: chunked\r\n\r\n1\r\n" + bytes.substr(0, 1) + "\r\n";
    else out += "\r\n" + bytes;
    if (headOnly) out.resize(out.size() - bytes.size());
    if (cutAt >= 0 && lastAsk.find("/file/") != std::string::npos) {
      out.resize(out.size() - bytes.size() + (size_t)cutAt);
      last = true, cutAt = -1;
    }
  }
  // getUpdates: what has arrived from the asked id on (a long poll waits for it); anything else: an empty answer.
  std::string page(const std::string& s) {
    if (s.find("sendChatAction") != std::string::npos) typings.push_back(now);
    const std::string offset = between(s, "offset=", "&");
    if (offset.empty()) return "{\"ok\":true,\"result\":[]}";
    std::string list;
    for (size_t i = (size_t)std::stoul(offset); i < sent.size(); ++i) {
      if (list.empty() && s.find("timeout=0") == std::string::npos) now = std::max(now, sent[i].first);
      if (sent[i].first <= now) list += (list.empty() ? "" : ",") + sent[i].second;
    }
    return "{\"ok\":true,\"result\":[" + list + "]}";
  }
  void answer(const std::string& s) {
    const std::string id = between(s, "getFile?file_id=", " HTTP");
    if (!id.empty()) {
      if (!getFileError.empty()) return reply(400, "{\"ok\":false,\"error_code\":400,\"description\":\"" + getFileError + "\"}");
      return reply(200, "{\"ok\":true,\"result\":{\"file_id\":\"" + id + "\",\"file_path\":\"photos/" + id + ".jpg\"}}");
    }
    const std::string path = between(s, "/file/botT/photos/", ".jpg HTTP");
    if (path.empty()) return reply(200, page(s));
    if (fileStatus != 200) return reply(fileStatus, "{\"ok\":false}");
    const std::string& f = files.at(path);
    now += (uint32_t)f.size() / 200;
    const std::string from = between(s, "Range: bytes=", "-");
    if (from.empty() || !ranges) return reply(200, f);
    const size_t n = (size_t)(std::stoul(from) + rangeShift);
    if (n >= f.size()) return reply(416, "", "Content-Range: bytes */" + std::to_string(f.size()) + "\r\n");
    reply(206, f.substr(n), "Content-Range: bytes " + std::to_string(n) + "-" + std::to_string(f.size() - 1) + "/" +
                                std::to_string(f.size()) + "\r\n");
  }
};

std::string photo(size_t n, char seed) {
  std::string s(n, seed);
  for (size_t i = 0; i < n; ++i) s[i] = (char)(seed + i * 31);
  return s;
}
LinkHead ask(TgLink& l, const std::string& path) { return l.get(path.c_str(), "", "", ""); }
std::string drain(TgLink& l) {
  std::string s;
  uint8_t b[600];
  for (int n; (n = l.read(b, sizeof b)) > 0;) s.append((char*)b, (size_t)n);
  return s;
}
// A message, as the device writes one (writeMessage).
void say(TgLink& l, Server& tg, const std::string& text, TgSendSeen& seen) {
  const std::string s = "POST /botT/sendMessage HTTP/1.1\r\n\r\nchat_id=77&text=" + text;
  l.say(seen, [&] { return tg.send(s.data(), s.size()); });
}
// What the poll does on the same session.
void poll(TgLink& l) { TEST_ASSERT_EQUAL_STRING("{\"ok\":true,\"result\":[]}", (ask(l, "/botT/getUpdates"), drain(l)).c_str()); }

ItemGot bring(TgLink& l, const char* id, TgItem& it) {
  LinkSource src(l, "T");
  return nimbus::net::downloadItem(src, ItemAsk{id, 512 * 1024, kMem}, it);
}
void expect(const std::string& want, TgItem& it) {
  TEST_ASSERT_EQUAL_size_t(want.size(), it.len);
  TEST_ASSERT_EQUAL_MEMORY(want.data(), it.data, want.size());
  give(it.data);
  it = TgItem{};
}

nimbus::tg::Update item(int32_t uid, const std::string& fileId) {
  nimbus::tg::Update u;
  u.updateId = uid;
  u.chatId = "77";
  u.attachment.kind = nimbus::tg::Attachment::Kind::Photo;
  u.attachment.fileId = fileId;
  return u;
}

// The device's Telegram task as far as this lane goes: the poll, "typing", the photos of a held page and the turn.
struct Task {
  Server tg;
  TgLink link{tg};
  ItemShelf shelf{kMem};
  nimbus::core::TgOffsetCursor cursor;
  nimbus::orch::MessageBatcher batch;
  nimbus::net::TgGuardStore rtc{};
  nimbus::net::TgGuard guard{rtc};
  nimbus::net::TgReceiver rx{cursor, batch, guard};
  std::vector<std::pair<int32_t, std::string>> media;   // the update and file id of each slot
  std::vector<nimbus::tg::Update> page;
  uint32_t turnAt = 0;
  int turns = 0, photos = 0, late = 0, connectsAtTurn = 0;   // late: fetched by the turn itself
  bool more = false;      // the page names another photo to bring in
  int firstPollAfter = -1, connectsAfter = 0;   // after a turn: ms from its reply to the answered poll, and the connections by then
  int hangUps = 0;        // the server ends the session after this many photos brought in, without a word

  Task() { guard.boot(nimbus::net::BootKind::PowerOn, 1); }
  // A phone's photos, `gap` ms apart, all of `size` bytes.
  void sendPhotos(int n, uint32_t gap, size_t size) {
    tg.sent.assign(1, {0, ""});   // update ids start at 1
    for (int i = 0; i < n; ++i) {
      const std::string id = "p" + std::to_string(i + 1), album = n > 1 ? ",\"media_group_id\":\"9\"" : "";
      tg.files[id] = photo(size, (char)('A' + i));
      tg.sent.push_back({5000 + gap * (uint32_t)i,
                         "{\"update_id\":" + std::to_string(i + 1) + ",\"message\":{\"message_id\":" + std::to_string(i + 1) +
                             album + ",\"date\":1792400000,\"chat\":{\"id\":77},\"from\":{\"id\":77},\"photo\":[{\"file_id\":\"" + id +
                             "\",\"file_unique_id\":\"u" + id + "\",\"width\":800,\"height\":600,\"file_size\":" +
                             std::to_string(size) + "}]}}"});
    }
  }
  void run(int until) {
    for (int i = 0; i < 60 && turns < until; ++i) {
      const auto c = rx.cycle(*this, 30);
      more = false;
      if (c.kind == nimbus::net::TgCycle::Kind::Held) bringOne();
      else shelf.clear();
      if (c.kind == nimbus::net::TgCycle::Kind::FetchError) tg.now += 1500;   // the backoff
      if (c.kind == nimbus::net::TgCycle::Kind::Ran) continue;   // Telegram is asked at once after a turn (AfterTurnLook)
      tg.now += rx.holding() ? nimbus::net::heldPauseMs(rx.settle(), tg.now, more) : 1000;
    }
  }
  void bringOne() {
    auto any = [](const nimbus::tg::Update&) { return true; };
    const nimbus::tg::Update* u = shelf.next(page, any);
    if (!u) return;
    TgItem it;
    bring(link, u->attachment.fileId.c_str(), it);
    shelf.put(u->updateId, it);
    more = it.data && shelf.next(page, any);
    if (hangUps > 0) --hangUps, tg.hangsUp = true;
  }

  // ---- Io ----
  nimbus::net::TgFetch fetch(int32_t offset, int timeoutS, std::vector<nimbus::tg::Update>& out) {
    nimbus::net::TgFetch f;
    f.rp.limit = 10;
    const std::string q = "/botT/getUpdates?offset=" + std::to_string(std::max<int32_t>(offset, 1)) + "&timeout=" + std::to_string(timeoutS);
    const bool again = nimbus::net::askKeptPollAgain(tg.up(), timeoutS);
    std::string body = poll(q);
    if (body.empty() && again) body = poll(q);
    bool ok = false, cut = false;
    nimbus::tg::parseUpdates(body.data(), body.size(), out, ok, cut);
    f.rp.fetchError = !ok || cut;
    f.rp.count = (int)out.size();
    page = out;
    if (ok) gate.looked(tg.now);
    if (firstPollAfter < 0 && turns) firstPollAfter = (int)(tg.now - replyAt), connectsAfter = tg.connects;
    return f;
  }
  // The device's poll: its own question on the socket, never asked again by the link.
  std::string poll(const std::string& path) {
    if (!tg.up() && !tg.connect()) return "";
    const std::string q = "GET " + path + " HTTP/1.1\r\n\r\n";
    tg.send(q.data(), q.size());
    std::string all;
    uint8_t b[600];
    for (int n; (n = tg.recv(b, sizeof b, 1)) > 0;) all.append((char*)b, (size_t)n);
    if (all.empty()) tg.close();
    const size_t at = all.find("\r\n\r\n");
    return at == std::string::npos ? "" : all.substr(at + 4);
  }
  uint32_t nowMs() const { return tg.now; }
  int64_t nowEpoch() const { return 0; }
  uint32_t bestEpoch() const { return 1792400000u + tg.now / 1000; }
  bool allowed(const std::string&) const { return true; }
  bool isOwnerChat(const std::string&) const { return true; }
  nimbus::orch::ClassifiedUpdate classify(const nimbus::tg::Update& u) {
    nimbus::orch::ClassifiedUpdate cu;
    cu.updateId = u.updateId, cu.chatId = u.chatId, cu.from = u.from, cu.text = u.text;
    cu.slot = (int)media.size();
    cu.action = nimbus::orch::ClassifiedUpdate::Action::BatchMedia;
    media.push_back({u.updateId, u.attachment.fileId});
    return cu;
  }
  bool processMedia(size_t, size_t, size_t, int slot, std::string& seg) {
    const std::string& id = media[(size_t)slot].second;
    TgItem it;
    if (!shelf.take(media[(size_t)slot].first, it)) ++late, bring(link, id.c_str(), it);
    expect(tg.files[id], it);
    ++photos;
    seg = "[" + id + "]";
    return true;
  }
  // The turn as the device runs it: at each step "typing" when its gap is over and a peek when it may, both over the
  // link, then a request; the reply; its check on the heads that have one. A dial to the provider closes the link.
  int steps = 1;
  bool person = true, checked = true;
  uint32_t prepareMs = 0, stepMs = 2000, typedAt = 0, replyAt = 0;
  int peeks = 0, connectsAtRequest = 0, soloPeeks = 0;
  nimbus::net::PeekGate gate;
  void provider(uint32_t ms) {
    tg.close();   // beforeTlsDial
    tg.now += 100 + ms;
  }
  void runTurn(const std::string&, const std::string&, const nimbus::orch::PsString&, bool) {
    connectsAtTurn = tg.connects;
    ++turns;
    turnAt = tg.now;
    tg.now += prepareMs;
    for (int i = 0; i < steps; ++i) {
      if (person && tg.now - typedAt >= 4000) typing("77");
      const int before = tg.connects;
      if (gate.due(tg.now, tg.up())) {
        ++peeks;
        ask(link, "/botT/getUpdates?offset=" + std::to_string(std::max<int32_t>(cursor.offset(), 1)) + "&timeout=0");
        drain(link);
        gate.looked(tg.now);
        if (person) soloPeeks += tg.connects - before;
      }
      if (!i) connectsAtRequest = tg.connects;
      provider(stepMs);
    }
    TgSendSeen seen;
    say(link, tg, "reply", seen);
    link.end();
    TEST_ASSERT_TRUE(nimbus::net::classifyTgSend(seen) == TgSend::Ok);
    replyAt = tg.now;
    if (checked) provider(900);
  }
  bool processVoice(int, std::string&) { return false; }
  void mediaFailed(const std::string&, size_t) {}
  void dropMedia() {}
  void skipMedia(size_t, size_t, size_t, int, std::string&) {}
  void typing(const std::string& chat) {
    typedAt = tg.now;
    ask(link, "/botT/sendChatAction?chat_id=" + chat + "&action=typing");
    drain(link);
  }
  void notice(const nimbus::net::TgNotice&) {}
  void checkpoint() {}
  void endPage() { media.clear(); }
};

}  // namespace

void setUp() { g_live = 0; }
void tearDown() { TEST_ASSERT_EQUAL_INT_MESSAGE(0, g_live, "a block was not released"); }

// The poll, "typing", an album of 1 to 10 photos and the poll after it: one connection in all. Before this lane each
// photo cost two of its own and the poll after it a third.
static void test_an_album_needs_no_connection_of_its_own() {
  for (int n = 1; n <= 10; ++n) {
    Server tg;
    TgLink l(tg);
    for (int i = 0; i < n; ++i) tg.files["p" + std::to_string(i)] = photo(60000 + 7001 * (size_t)i, (char)('a' + i));
    poll(l);
    TEST_ASSERT_EQUAL_INT(200, ask(l, "/botT/sendChatAction?chat_id=77&action=typing").status);
    for (int i = 0; i < n; ++i) {
      TgItem it;
      TEST_ASSERT_EQUAL((int)ItemGot::Ok, (int)bring(l, ("p" + std::to_string(i)).c_str(), it));
      expect(tg.files["p" + std::to_string(i)], it);
    }
    poll(l);
    TEST_ASSERT_EQUAL_INT(1, tg.connects);
    TEST_ASSERT_EQUAL_INT(3 + 2 * n, tg.asks);
  }
}

// The server ends a kept session whenever it likes, also between getFile and the file: one more connection, the same
// photo. A server that never answers, or none to be reached: a failure after at most one more try, no loop.
static void test_a_session_the_server_closed_is_opened_again_once() {
  Server tg;
  TgLink l(tg);
  tg.files["p"] = photo(82000, 'k');
  poll(l);
  tg.hangsUp = true;
  LinkSource src(l, "T");
  TEST_ASSERT_TRUE(src.open("p", 0).ok);
  TEST_ASSERT_EQUAL_INT(2, tg.connects);
  src.close();   // an unread photo: its session goes with it
  TEST_ASSERT_FALSE(tg.up());
  TEST_ASSERT_TRUE(src.open("p", 0).ok);   // its path is known: one question
  TEST_ASSERT_EQUAL_INT(3, tg.connects);
  TEST_ASSERT_EQUAL_STRING(tg.files["p"].c_str(), drain(l).c_str());

  tg.mute = true;
  const int before = tg.connects;
  TEST_ASSERT_EQUAL_INT(0, ask(l, "/botT/getUpdates").status);
  TEST_ASSERT_EQUAL_INT(before + 1, tg.connects);
  TEST_ASSERT_FALSE(tg.up());
  tg.refuse = true;
  const OpenResult r = LinkSource(l, "T").open("p", 0);
  TEST_ASSERT_FALSE(r.ok);
  TEST_ASSERT_FALSE(r.permanent);
  TEST_ASSERT_EQUAL_STRING("connect failed", r.err.c_str());
  TEST_ASSERT_EQUAL_INT(before + 1, tg.connects);
}

// Every way a server may end a body gives the same photo and leaves a session the next question can use.
static void test_every_form_of_an_answer_is_read_right() {
  using Body = Server::Body;
  for (const Body form : {Body::Length, Body::CloseHeader, Body::NoLength, Body::Chunked}) {
    Server tg;
    TgLink l(tg);
    tg.body = form;
    for (const size_t size : {size_t{1}, size_t{511}, size_t{16384}, size_t{82041}}) {
      tg.files["p"] = photo(size, 'q');
      TgItem it;
      TEST_ASSERT_EQUAL((int)ItemGot::Ok, (int)bring(l, "p", it));
      expect(tg.files["p"], it);
      poll(l);
    }
    if (form == Body::Length) TEST_ASSERT_EQUAL_INT(1, tg.connects);
  }
  Server tg;   // chunks whatever it is asked: nothing, never the chunks' own bytes as a photo
  TgLink l(tg);
  tg.body = Body::AlwaysChunked;
  tg.files["p"] = photo(500, 'q');
  TgItem it;
  TEST_ASSERT_EQUAL((int)ItemGot::Failed, (int)bring(l, "p", it));
  TEST_ASSERT_EQUAL_INT(0, ask(l, "/botT/getUpdates").status);
  TEST_ASSERT_FALSE(tg.up());
}

// Cut at any byte: never a short photo. The second try brings it whole; the archive's source says so with -1.
static void test_a_cut_transfer_is_never_a_short_file() {
  for (const long at : {0L, 1L, 40000L, 81999L}) {
    Server tg;
    TgLink l(tg);
    tg.files["p"] = photo(82000, 'c');
    tg.cutAt = at;
    TgItem it;
    TEST_ASSERT_EQUAL((int)ItemGot::Ok, (int)bring(l, "p", it));
    expect(tg.files["p"], it);
    TEST_ASSERT_EQUAL_INT(2, tg.connects);

    tg.cutAt = at;
    LinkSource src(l, "T");
    TEST_ASSERT_EQUAL_INT(82000, (int)src.open("p", 0).total);
    uint8_t b[4096];
    int n;
    while ((n = src.read(b, sizeof b)) > 0) {
    }
    TEST_ASSERT_EQUAL_INT(-1, n);
  }
}

// A resume: exactly from the byte asked for, else from the start; a file already whole is said to be.
static void test_a_resume_starts_where_it_was_asked_to() {
  Server tg;
  TgLink l(tg);
  tg.files["p"] = photo(50000, 'r');
  LinkSource src(l, "T");
  OpenResult r = src.open("p", 20000);
  TEST_ASSERT_TRUE(r.ok && r.resumed);
  TEST_ASSERT_EQUAL_INT(30000, (int)r.total);
  TEST_ASSERT_TRUE(tg.files["p"].substr(20000) == drain(l));
  tg.rangeShift = 1;   // a 206 for other bytes
  r = src.open("p", 20000);
  TEST_ASSERT_TRUE(r.ok && !r.resumed);
  TEST_ASSERT_TRUE(tg.files["p"] == drain(l));
  tg.rangeShift = 0;
  r = src.open("p", 50000);   // 416, and the total is what is held
  TEST_ASSERT_TRUE(r.ok && r.resumed);
  TEST_ASSERT_EQUAL_INT(0, (int)r.total);
  r = src.open("p", 60000);   // 416 for another reason
  TEST_ASSERT_TRUE(r.ok && !r.resumed);
  TEST_ASSERT_TRUE(tg.files["p"] == drain(l));
  tg.ranges = false;
  r = src.open("p", 20000);
  TEST_ASSERT_TRUE(r.ok && !r.resumed);
  TEST_ASSERT_TRUE(tg.files["p"] == drain(l));
}

// Telegram's refusals: only "too big" is final. Their words are read away, so the session is kept; an id that could
// change the request is never sent.
static void test_refusals() {
  Server tg;
  TgLink l(tg);
  tg.files["p"] = photo(3000, 'x');
  for (const bool big : {false, true}) {
    tg.getFileError = big ? "Bad Request: file is too big" : "Bad Request: wrong file_id or the file is temporarily unavailable";
    const OpenResult r = LinkSource(l, "T").open("p", 0);
    TEST_ASSERT_FALSE(r.ok);
    TEST_ASSERT_EQUAL(big, r.permanent);
    TEST_ASSERT_EQUAL_STRING(tg.getFileError.c_str(), r.err.c_str());
  }
  tg.getFileError.clear();
  LinkSource src(l, "T");
  tg.fileStatus = 404;
  TEST_ASSERT_EQUAL_STRING("download status 404", src.open("p", 0).err.c_str());
  tg.fileStatus = 200;
  const int asks = tg.asks;
  TEST_ASSERT_TRUE(src.open("p", 0).ok);   // its link had expired: asked for anew
  TEST_ASSERT_EQUAL_INT(asks + 2, tg.asks);
  TEST_ASSERT_TRUE(tg.files["p"] == drain(l));
  TEST_ASSERT_EQUAL_INT(1, tg.connects);
  for (const char* bad : {"", "a b", "a\r\nX: y", "a?b", "a%20b"}) {
    const OpenResult r = LinkSource(l, "T").open(bad, 0);
    TEST_ASSERT_TRUE(!r.ok && r.permanent);
  }
  TEST_ASSERT_EQUAL_INT(asks + 2, tg.asks);
}

// The items of a held page: one a cycle, in their order, an item once whether it came or not, a page that grows goes on
// with its new ones; what the turn takes is the turn's, the rest goes with the page.
static void test_the_shelf_brings_each_item_in_once() {
  Server tg;
  TgLink l(tg);
  ItemShelf shelf(kMem);
  std::vector<nimbus::tg::Update> page;
  auto wanted = [](const nimbus::tg::Update& u) { return u.updateId != 102; };   // a chat that is not allowed
  auto cycle = [&]() -> int32_t {
    const nimbus::tg::Update* u = shelf.next(page, wanted);
    if (!u) return 0;
    TgItem it;
    bring(l, u->attachment.fileId.c_str(), it);
    shelf.put(u->updateId, it);
    return u->updateId;
  };
  tg.files["a"] = photo(80000, 'a'), tg.files["d"] = photo(70000, 'd');
  page = {item(101, "a"), item(102, "b")};
  page.push_back(nimbus::tg::Update{});   // a text
  TEST_ASSERT_EQUAL_INT32(101, cycle());
  TEST_ASSERT_EQUAL_INT32(0, cycle());
  page.push_back(item(104, "d"));
  TEST_ASSERT_EQUAL_INT32(104, cycle());
  tg.getFileError = "Bad Request: wrong file_id or the file is temporarily unavailable";
  page.push_back(item(105, "e"));
  TEST_ASSERT_EQUAL_INT32(105, cycle());
  TEST_ASSERT_EQUAL_INT32(0, cycle());   // it did not come: not asked for on every cycle
  TEST_ASSERT_EQUAL_INT(1, tg.connects);

  TgItem it;
  TEST_ASSERT_TRUE(shelf.take(101, it));
  expect(tg.files["a"], it);
  TEST_ASSERT_FALSE(shelf.take(101, it));
  TEST_ASSERT_FALSE(shelf.take(102, it));
  TEST_ASSERT_FALSE(shelf.take(105, it));   // the turn asks Telegram itself
  shelf.clear();                            // "d" was never taken
  TEST_ASSERT_EQUAL_INT(0, g_live);
}

// It holds no more than its bound and one item over it, whatever a page holds.
static void test_the_shelf_is_bounded() {
  ItemShelf shelf(kMem);
  std::vector<nimbus::tg::Update> page;
  for (int i = 0; i < 10; ++i) page.push_back(item(200 + i, "f" + std::to_string(i)));
  size_t held = 0;
  auto all = [](const nimbus::tg::Update&) { return true; };
  while (const nimbus::tg::Update* u = shelf.next(page, all)) {
    TgItem it;
    it.len = 400 * 1024;
    it.data = (uint8_t*)take(it.len);
    shelf.put(u->updateId, it);
    held += it.len;
  }
  TEST_ASSERT_EQUAL_size_t(3 * 400 * 1024, held);
  TgItem it;
  TEST_ASSERT_TRUE(shelf.take(201, it));
  give(it.data);
  TEST_ASSERT_NOT_NULL(shelf.next(page, all));   // room again
}

// A photo and albums through the receive cycle. One connection from the poll to the turn, each photo fetched once, whole
// and while its page is held: a photo's turn starts at the end of its window, an album's after its last photo's. Red
// before this lane: 5 connections for one photo, 11 for an album of three.
static void test_photos_from_the_poll_to_the_turn() {
  for (int n : {1, 3, 10}) {
    Task t;
    t.sendPhotos(n, 700, 82000);
    t.run(1);
    TEST_ASSERT_EQUAL_INT(1, t.turns);
    TEST_ASSERT_EQUAL_INT(n, t.photos);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, t.connectsAtTurn, "a connection of its own for a photo or for typing");
    TEST_ASSERT_FALSE_MESSAGE(t.tg.up(), "a session to Telegram is open when the provider is dialed");
    TEST_ASSERT_TRUE(!t.tg.typings.empty() && t.tg.typings[0] <= 5000 + 2 * 150 + 1);   // at the first sight
    const uint32_t last = 5000 + 700 * (uint32_t)(n - 1), waited = t.turnAt - last;
    char msg[64];
    std::snprintf(msg, sizeof msg, "%d photos: the turn %u ms after the last", n, (unsigned)waited);
    TEST_MESSAGE(msg);
    if (n > 3) continue;   // a full page goes at once
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, t.late, msg);
    TEST_ASSERT_TRUE_MESSAGE(waited <= (n == 1 ? 1500u : 3000u) + 1500, msg);
  }
}

// Review T8: an album that arrives together is brought in without a pause between two photos, and Telegram is asked between
// them all the same. Before: 3.9 s after an album of three, 5.3 s after five, with 1 and 3 photos fetched by the turn.
static void test_an_album_that_is_here_is_brought_in_without_a_pause() {
  const uint32_t most[] = {3200, 4550, 7400};
  int i = 0;
  for (int n : {3, 5, 9}) {
    Task t;
    t.sendPhotos(n, 0, 82000);
    t.run(1);
    TEST_ASSERT_EQUAL_INT(n, t.photos);
    TEST_ASSERT_EQUAL_INT(1, t.connectsAtTurn);
    char msg[80];
    std::snprintf(msg, sizeof msg, "%d photos at once: the turn %u ms after them, %d fetched by it", n, (unsigned)(t.turnAt - 5000), t.late);
    TEST_MESSAGE(msg);
    TEST_ASSERT_TRUE_MESSAGE(t.turnAt - 5000 <= most[i++], msg);
  }
}

// Review T6: the server ends the kept session after a photo without saying so. The poll is asked once more on a new one:
// the hold goes on, the photo is fetched once. Before: the page anew and the photo again, 4 s later.
static void test_a_session_that_ends_inside_a_hold_costs_a_connection_only() {
  Task t;
  t.hangUps = 1;
  t.sendPhotos(1, 0, 82000);
  t.run(1);
  TEST_ASSERT_EQUAL_INT(1, t.photos);
  TEST_ASSERT_EQUAL_INT(0, t.late);
  TEST_ASSERT_EQUAL_INT(2, t.connectsAtTurn);
  TEST_ASSERT_TRUE_MESSAGE(t.turnAt - 5000 <= 2500, "the hold began anew");
  // A long poll is not asked again: it may have waited, and the loop's backoff is its rule. The earlier engine: never.
  TEST_ASSERT_TRUE(nimbus::net::askKeptPollAgain(true, 0));
  TEST_ASSERT_FALSE(nimbus::net::askKeptPollAgain(true, 30));
  TEST_ASSERT_FALSE(nimbus::net::askKeptPollAgain(false, 0));
}

// The page goes before its photos were all brought in (a full page): the turn fetches the rest over the same session.
static void test_what_was_not_brought_in_is_fetched_by_the_turn() {
  Task t;
  t.sendPhotos(10, 10, 82000);
  t.run(1);
  TEST_ASSERT_EQUAL_INT(10, t.photos);
  TEST_ASSERT_EQUAL_INT(1, t.connectsAtTurn);
}

// ---- lane E2-LAT4: a message over the link ------------------------------------------------

// Whatever the link was doing: closed, in use, left with half an answer, ended by the server without a word. One new
// connection, the message taken once and first on it (the server's own check), and what is asked next rides on it.
static void test_a_message_is_the_first_thing_on_its_connection() {
  for (int state = 0; state < 4; ++state) {
    Server tg;
    TgLink l(tg);
    tg.files["p"] = photo(82000, 's');
    if (state) poll(l);
    if (state == 2) ask(l, "/file/botT/photos/p.jpg");   // its 82 KB unread
    if (state == 3) tg.hangsUp = true, l.get("/botT/getUpdates", "", "", ""), l.end(), tg.hangsUp = true;
    const int before = tg.connects;
    tg.hangsUp = false;
    TgSendSeen seen;
    say(l, tg, "hello", seen);
    TEST_ASSERT_TRUE(seen.connected && seen.wroteAll);
    TEST_ASSERT_EQUAL_INT(200, seen.status);
    l.end();
    TEST_ASSERT_EQUAL_INT_MESSAGE(before + 1, tg.connects, "a message did not dial, or dialed twice");
    TEST_ASSERT_EQUAL_size_t(1, tg.chat.size());
    poll(l);
    ask(l, "/botT/sendChatAction?action=typing&chat_id=77");
    l.end();
    TEST_ASSERT_EQUAL_INT_MESSAGE(before + 1, tg.connects, "what is asked after a message dialed again");
    say(l, tg, "and one more", seen);   // the next part, a notice: never on this one
    TEST_ASSERT_EQUAL_INT(before + 2, tg.connects);
    TEST_ASSERT_EQUAL_size_t(2, tg.chat.size());
  }
}

// Lane E2-ASK2: the new words of a message go over the kept session; one that ended meanwhile is opened again once.
static void test_an_edit_goes_over_the_kept_session() {
  Server tg;
  TgLink l(tg);
  const auto edit = [&] {
    const std::string s = "POST /botT/editMessageText HTTP/1.1\r\n\r\nchat_id=77&message_id=7&text=Approved";
    const LinkHead h = l.change([&] { return tg.send(s.data(), s.size()); });
    l.end();
    return h.status;
  };
  poll(l);
  TEST_ASSERT_EQUAL_INT(200, edit());
  TEST_ASSERT_EQUAL_INT(1, tg.connects);
  tg.hangsUp = true;
  TEST_ASSERT_EQUAL_INT(200, edit());
  TEST_ASSERT_EQUAL_INT(2, tg.connects);
  TEST_ASSERT_EQUAL_size_t(2, tg.edits.size());
  poll(l);
  TEST_ASSERT_EQUAL_INT(2, tg.connects);
  tg.mute = true;   // silent for good: asked twice, never for ever
  TEST_ASSERT_EQUAL_INT(0, edit());
  TEST_ASSERT_EQUAL_INT(3, tg.connects);
  tg.close();
  tg.refuse = true;
  TEST_ASSERT_EQUAL_INT(0, edit());
  TEST_ASSERT_TRUE(tg.chat.empty());
}

// The status is the proof, in whatever form the answer comes: chunks or a body with no length are no lost answer (it would
// be sent again). A long message's answer names it whole: read away, the session is kept; past the bound it goes.
static void test_a_message_is_proved_by_its_status() {
  using Body = Server::Body;
  for (const Body form : {Body::Length, Body::CloseHeader, Body::NoLength, Body::Chunked, Body::AlwaysChunked})
    for (const size_t size : {size_t{10}, size_t{20000}, size_t{60000}})
      for (const auto told : {Server::Told::Ok, Server::Told::Early}) {
        Server tg;
        TgLink l(tg);
        tg.body = form, tg.sayBody = size, tg.told = told;
        TgSendSeen seen;
        say(l, tg, "x", seen);
        TEST_ASSERT_EQUAL_INT(200, seen.status);
        l.end();
        TEST_ASSERT_EQUAL(form == Body::Length && size < 32000, tg.up());
        tg.body = Body::Length;
        poll(l);
        TEST_ASSERT_EQUAL_size_t(1, tg.chat.size());
      }
  Server tg;   // a refusal carries its words: how long to wait
  TgLink l(tg);
  tg.sayStatus = 429;
  TgSendSeen seen;
  say(l, tg, "x", seen);
  const std::string body = drain(l);
  const nimbus::net::TgTry t = nimbus::net::tgTryOf(seen, body.c_str());
  TEST_ASSERT_TRUE(t.r == TgSend::NotSent);
  TEST_ASSERT_EQUAL_UINT32(7, t.retryAfterS);
}

// Taken, and the answer lost, both ways: the link says so and asks nothing again. What the device then does is the rule it
// had (tg_reply_drain.h): one more copy of a reply, on a connection of its own, never a third.
static void test_a_lost_answer_is_not_asked_for_again() {
  for (const auto told : {Server::Told::LostEnd, Server::Told::LostSilent}) {
    Server tg;
    TgLink l(tg);
    poll(l);
    tg.told = told;
    TgSendSeen seen;
    say(l, tg, "x", seen);
    TEST_ASSERT_TRUE(nimbus::net::classifyTgSend(seen) == TgSend::Unconfirmed);
    TEST_ASSERT_EQUAL_size_t(1, tg.chat.size());
    TEST_ASSERT_EQUAL_INT(2, tg.connects);
    TEST_ASSERT_FALSE(tg.up());
    nimbus::net::TgPartTries tries;
    const auto end = nimbus::net::sendTgPartTried(
        [&] {
          say(l, tg, "x", seen);
          l.end();
          return nimbus::net::tgTryOf(seen, nullptr);
        },
        [&] { return tg.now; }, [&](uint32_t ms) { tg.now += ms; }, tries);
    TEST_ASSERT_TRUE(end == nimbus::net::TgPartEnd::LeftAsSent);
    TEST_ASSERT_EQUAL_size_t(1 + 2, tg.chat.size());
    TEST_ASSERT_EQUAL_INT(2 + 2, tg.connects);
  }
}

// An answer cut inside its status line (review O3): "20" of a 200 is no refusal, so no plain copy follows a message that
// may be in the chat. Three digits are the proof, whatever is missing after them.
static void test_a_status_cut_inside_its_number_is_a_lost_answer() {
  for (const char* cut : {"HTTP/1.1", "HTTP/1.1 ", "HTTP/1.1 2", "HTTP/1.1 20", "HTTP/1.1 99", "HTTP/1.1 700 x\r\n\r\n", "nonsense"}) {
    Server tg;
    TgLink l(tg);
    tg.told = Server::Told::Cut, tg.cut = cut;
    TgSendSeen seen;
    const TgSend r = nimbus::net::sendTgPart([&](bool) {
      say(l, tg, "x", seen);
      l.end();
      return nimbus::net::classifyTgSend(seen);
    });
    TEST_ASSERT_TRUE_MESSAGE(r == TgSend::Unconfirmed, cut);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, seen.status, cut);
    TEST_ASSERT_EQUAL_size_t_MESSAGE(1, tg.chat.size(), cut);
    TEST_ASSERT_FALSE_MESSAGE(tg.up(), cut);
  }
  Server tg;
  TgLink l(tg);
  tg.told = Server::Told::Cut, tg.cut = "HTTP/1.1 200";
  TgSendSeen seen;
  say(l, tg, "x", seen);
  TEST_ASSERT_EQUAL_INT(200, seen.status);
}

// "Typing" is a hint (review O2): a kept session that stays silent costs one wait and no connection, and is closed; one
// that had ended is dialed anew. What somebody needs, a file, is asked again after silence too: a kept session dropped
// without a word shows no other way.
static void test_a_hint_is_not_asked_again_after_silence() {
  const nimbus::net::LinkAsk hint{0, 1500, true};
  Server tg;
  TgLink l(tg);
  poll(l);
  tg.mute = true;
  TEST_ASSERT_EQUAL_INT(0, l.get("/botT/sendChatAction?action=typing&chat_id=", "", "", "77", hint).status);
  l.end();
  TEST_ASSERT_EQUAL_INT(1, tg.connects);
  TEST_ASSERT_EQUAL_UINT32(1500, tg.silence);
  TEST_ASSERT_FALSE(tg.up());
  tg.mute = false;
  poll(l);
  TEST_ASSERT_EQUAL_INT(2, tg.connects);
  tg.hangsUp = true;
  TEST_ASSERT_EQUAL_INT(200, l.get("/botT/sendChatAction?action=typing&chat_id=", "", "", "77", hint).status);
  l.end();
  TEST_ASSERT_EQUAL_INT(3, tg.connects);
  tg.mute = true, tg.silence = 0;
  TEST_ASSERT_EQUAL_INT(0, l.get("/botT/getFile?file_id=", "", "", "p").status);
  TEST_ASSERT_EQUAL_INT(4, tg.connects);
  TEST_ASSERT_EQUAL_UINT32(2 * nimbus::net::kLinkHeadMs, tg.silence);
}

// A head with a length and no body (review X1): the hint's bound holds for it too, once, and the link is closed. The next
// question's body is waited for as long as before, and a message's as a message's.
static void test_a_hints_body_is_waited_for_no_longer_than_its_head() {
  Server tg;
  TgLink l(tg);
  tg.headOnly = true;
  const auto waited = [&](const char* path, const nimbus::net::LinkAsk& how) {
    tg.silence = 0;
    TEST_ASSERT_EQUAL_INT(200, l.get(path, "", "", "7", how).status);
    l.end();
    TEST_ASSERT_FALSE(tg.up());
    return tg.silence;
  };
  TEST_ASSERT_EQUAL_UINT32(1500, waited("/botT/sendChatAction?action=typing&chat_id=", {0, 1500, true}));
  TEST_ASSERT_EQUAL_UINT32(nimbus::net::kLinkBodyMs, waited("/botT/getFile?file_id=", {}));
  TEST_ASSERT_EQUAL_UINT32(1500, waited("/botT/sendChatAction?action=typing&chat_id=", {0, 1500, true}));
  tg.silence = 0;
  TgSendSeen seen;
  say(l, tg, "x", seen);
  l.end();
  TEST_ASSERT_EQUAL_INT(200, seen.status);
  TEST_ASSERT_EQUAL_UINT32(nimbus::net::kLinkSaidMs, tg.silence);
}

// A request that did not go out whole, or whose writer was thrown out of it: nothing was taken, and nobody asks on after
// half a request. No connection to be had: said so.
static void test_half_a_message_leaves_no_session() {
  Server tg;
  TgLink l(tg);
  TgSendSeen seen;
  l.say(seen, [] { return false; });
  TEST_ASSERT_TRUE(nimbus::net::classifyTgSend(seen) == TgSend::NotSent);
  TEST_ASSERT_TRUE(seen.connected && !seen.wroteAll);
  TEST_ASSERT_FALSE(tg.up());
  try {
    l.say(seen, []() -> bool { throw std::bad_alloc(); });
    TEST_FAIL();
  } catch (const std::bad_alloc&) {
  }
  TEST_ASSERT_TRUE(seen.connected && !seen.wroteAll);
  TEST_ASSERT_FALSE(tg.up());
  poll(l);
  tg.refuse = true;
  say(l, tg, "x", seen);
  TEST_ASSERT_FALSE(seen.connected);
  TEST_ASSERT_EQUAL_size_t(0, tg.chat.size());
}

// The connections of a turn, from the poll that brought the message to the one after it. Before this lane the reply, the
// poll after it, every "typing" and every peek dialed one each.
static void test_the_connections_of_a_turn() {
  struct Case {
    const char* what;
    int photos, steps;
    bool person, checked;
    uint32_t prepareMs, stepMs;
    int beforeRequest, all;   // connections: when the first request goes out; at the answered poll after the turn
  };
  const Case cases[] = {
      {"a photo, no check", 1, 1, true, false, 0, 2000, 1, 2},
      {"a photo, the reply checked", 1, 1, true, true, 0, 2000, 1, 3},
      {"an album of three, 2.6 s before its request", 3, 1, true, false, 2600, 5000, 1, 2},
      {"an album of three, checked", 3, 1, true, true, 2600, 5000, 1, 3},
      {"two requests", 1, 2, true, false, 0, 4500, 1, 3},
      {"eight requests, 36 s", 1, 8, true, false, 0, 4500, 1, 9},
      {"a report, eight requests", 1, 8, false, false, 0, 4500, 1, 4},
  };
  for (const Case& c : cases) {
    Task t;
    t.steps = c.steps, t.person = c.person, t.checked = c.checked, t.prepareMs = c.prepareMs, t.stepMs = c.stepMs;
    t.sendPhotos(c.photos, 700, 82000);
    t.run(1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, t.turns, c.what);
    std::vector<nimbus::tg::Update> after;
    t.fetch(t.cursor.offset(), 0, after);   // the look after a turn
    char msg[200];
    std::snprintf(msg, sizeof msg, "%s: %d connections before the request, %d in all, %d peeks, the next poll answered %d ms after the reply",
                  c.what, t.connectsAtRequest, t.connectsAfter, t.peeks, t.firstPollAfter);
    TEST_MESSAGE(msg);
    TEST_ASSERT_EQUAL_INT_MESSAGE(c.beforeRequest, t.connectsAtRequest, msg);
    TEST_ASSERT_EQUAL_INT_MESSAGE(c.all, t.connectsAfter, msg);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, t.soloPeeks, msg);
    TEST_ASSERT_TRUE_MESSAGE(c.checked || t.firstPollAfter < 600, msg);
    TEST_ASSERT_EQUAL_size_t(1, t.tg.chat.size());
  }
}

// However long the steps of a person's turn are: no peek dials for itself, and after every step Telegram was asked within
// the gap, as before.
static void test_a_peek_rides_on_typing() {
  std::mt19937 rng(7);
  for (int run = 0; run < 300; ++run) {
    nimbus::net::PeekGate gate;
    uint32_t t = 1000, typed = t, looked = t;
    gate.looked(t);
    for (int step = 0; step < 40; ++step) {
      t += 100 + rng() % 9000;
      const bool typing = t - typed >= 4000;
      if (typing) typed = t;
      if (gate.due(t, typing)) {
        TEST_ASSERT_TRUE_MESSAGE(typing, "a peek dialed a connection of its own");
        looked = t;
      }
      TEST_ASSERT_TRUE(t - looked < nimbus::net::PeekGate::kGapMs);
    }
  }
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_an_album_needs_no_connection_of_its_own);
  RUN_TEST(test_a_session_the_server_closed_is_opened_again_once);
  RUN_TEST(test_every_form_of_an_answer_is_read_right);
  RUN_TEST(test_a_cut_transfer_is_never_a_short_file);
  RUN_TEST(test_a_resume_starts_where_it_was_asked_to);
  RUN_TEST(test_refusals);
  RUN_TEST(test_the_shelf_brings_each_item_in_once);
  RUN_TEST(test_the_shelf_is_bounded);
  RUN_TEST(test_photos_from_the_poll_to_the_turn);
  RUN_TEST(test_an_album_that_is_here_is_brought_in_without_a_pause);
  RUN_TEST(test_a_session_that_ends_inside_a_hold_costs_a_connection_only);
  RUN_TEST(test_what_was_not_brought_in_is_fetched_by_the_turn);
  RUN_TEST(test_a_message_is_the_first_thing_on_its_connection);
  RUN_TEST(test_an_edit_goes_over_the_kept_session);
  RUN_TEST(test_a_message_is_proved_by_its_status);
  RUN_TEST(test_a_lost_answer_is_not_asked_for_again);
  RUN_TEST(test_a_status_cut_inside_its_number_is_a_lost_answer);
  RUN_TEST(test_a_hint_is_not_asked_again_after_silence);
  RUN_TEST(test_a_hints_body_is_waited_for_no_longer_than_its_head);
  RUN_TEST(test_half_a_message_leaves_no_session);
  RUN_TEST(test_the_connections_of_a_turn);
  RUN_TEST(test_a_peek_rides_on_typing);
  return UNITY_END();
}
