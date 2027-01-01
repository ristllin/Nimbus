#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

#include "nimbus/net/tg_reply_drain.h"   // TgSendSeen
#include "nimbus/tg_archive.h"

// tg_link - the one kept session to api.telegram.org and what goes over it (lane E2-LAT3). The poll, the typing
// indicator, getFile and a file's bytes are questions to one host, asked one after the other by one task: over the poll's
// own keep-alive connection a photo costs no handshake (it cost three: two for the file, one for the poll after it).
// The task has one TLS session at a time, so it closes this one before it dials a provider.
//
// THE RULE (lane E2-LAT4): a message is only ever the first thing on a connection just dialed. After it come questions
// alone, which may be asked twice (getUpdates at the same offset, "typing", getFile, a file). sendMessage may not: a kept
// session that ends under it leaves open whether the message arrived, and asking again would put it into the chat twice.
// So say() closes what is open and dials, and nothing else here can send one: get() writes a GET.
namespace nimbus::net {

// The TLS session behind the link.
class LinkSocket {
 public:
  virtual ~LinkSocket() = default;
  virtual bool up() const = 0;     // a session is open
  virtual bool connect() = 0;      // opens one
  virtual void close() = 0;
  virtual bool send(const char* text, size_t len) = 0;
  // Up to `cap` bytes: more than 0 read, 0 none came within `waitMs`, -1 the session ended.
  virtual int recv(uint8_t* buf, size_t cap, uint32_t waitMs) = 0;
};

// An answer's head: -1 for a figure the server did not name.
struct LinkHead {
  int     status = 0;   // 0: no answer
  int64_t length = -1, rangeStart = -1, rangeTotal = -1;
  bool    close = false, chunked = false;
};

constexpr uint32_t kLinkHeadMs = 15000;   // the longest silence before and inside an answer's head
constexpr uint32_t kLinkBodyMs = 20000;   // and inside its body
constexpr uint32_t kLinkSaidMs = 10000;   // a message's answer: the person waits for what comes after it
constexpr int64_t  kLinkRestMax = 1024, kLinkSaidRestMax = 32 * 1024;   // read away to keep the session: more is a new dial's worth

// How a question is asked.
struct LinkAsk {
  uint64_t from = 0;                 // a file from this byte on
  uint32_t headMs = kLinkHeadMs;     // the longest silence before and inside the answer's head
  // Nobody needs the answer: a kept session that stays silent is closed, and not asked again on a new one; a body that does
  // not come is waited for as long as the head.
  bool     hint = false;
  uint32_t bodyMs() const { return hint ? headMs : kLinkBodyMs; }
};

class TgLink {
 public:
  explicit TgLink(LinkSocket& s) : s_(s) {}
  // GET the path that is `where` + `token` + `what` + `name`. A kept session that ended or stayed silent before it answered
  // is opened again once: nothing was answered, and a GET may be asked twice. After it read() gives the body and end()
  // leaves the rest of it.
  LinkHead get(const char* where, const char* token, const char* what, const char* name, const LinkAsk& how = LinkAsk());
  // A message, by the rule above: a new connection, `write()` puts the request on it (true: every byte of it), the answer's
  // status. Never asked again here. `seen` is filled step by step: who is thrown out of it still knows what was proved.
  // After it read() and end() as above; the session stays open for the next question.
  template <class Write>
  void say(TgSendSeen& seen, Write&& write) {
    seen = TgSendSeen();
    said_ = false, left_ = 0;
    s_.close();
    if (!(seen.connected = s_.connect())) return;
    struct Whole {
      LinkSocket& s;
      bool ok = false;
      ~Whole() { if (!ok) s.close(); }   // a short request: Telegram took nothing, and nobody may ask on after it
    } sent{s_};
    sent.ok = seen.wroteAll = write();
    if (sent.ok) answered(seen);
  }
  // New words for a message that is there, or its buttons gone (lane E2-ASK2): done twice it is done once, so it is asked as a
  // question is, also over a kept session. `write()` puts the whole request on it.
  template <class Write>
  LinkHead change(Write&& write) {
    end();
    said_ = false, bodyMs_ = kLinkBodyMs;
    LinkHead h;
    for (bool kept = true; kept && !h.status;) {
      if (!(kept = s_.up()) && !s_.connect()) return LinkHead{};
      if (write()) h = head(kLinkHeadMs);
      if (!h.status) s_.close();
    }
    return begin(h);
  }
  int  read(uint8_t* buf, size_t cap);   // more than 0; 0 at the body's end; -1 cut short or silent
  void end();

 private:
  LinkHead head(uint32_t waitMs);
  LinkHead begin(LinkHead h);
  void answered(TgSendSeen& seen);
  int  line(char* buf, int cap, uint32_t waitMs);
  LinkSocket& s_;
  int64_t left_ = 0;        // of the body; -1: it ends with the session
  bool    close_ = false;   // the session ends with this answer
  bool    said_ = false;    // it is a message's
  uint32_t bodyMs_ = kLinkBodyMs;   // the longest silence inside it (a message's: kLinkSaidMs)
  bool    silent_ = false;  // the last line ended with nothing coming, not with the session
};

// getFile, then the file, over the link.
class LinkSource : public tgarc::Source {
 public:
  LinkSource(TgLink& link, std::string token) : link_(link), token_(std::move(token)) {}
  ~LinkSource() override { link_.end(); }
  tgarc::OpenResult open(const std::string& fileId, uint64_t resumeAt) override;
  int  read(uint8_t* buf, size_t cap) override { return link_.read(buf, cap); }
  void close() override { link_.end(); }

 private:
  bool resolve(const std::string& fileId, tgarc::OpenResult& r);
  LinkHead file(uint64_t from) { return link_.get("/file/bot", token_.c_str(), "/", path_.c_str(), LinkAsk{from}); }
  TgLink&     link_;
  std::string token_, pathFor_, path_;   // the download path of the file asked for last (Telegram keeps it an hour)
};

// A file id or path that cannot change the request line it goes into.
bool linkPathSafe(const std::string& s);

}  // namespace nimbus::net
