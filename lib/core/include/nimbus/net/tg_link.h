#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

#include "nimbus/tg_archive.h"

// tg_link - the one kept session to api.telegram.org and what goes over it (lane E2-LAT3). The poll, the typing
// indicator, getFile and a file's bytes are questions to one host, asked one after the other by one task: over the poll's
// own keep-alive connection a photo costs no handshake (it cost three: two for the file, one for the poll after it).
// The task has one TLS session at a time, so it closes this one before it dials a provider.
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

class TgLink {
 public:
  explicit TgLink(LinkSocket& s) : s_(s) {}
  // GET the path that is `where` + `token` + `what` + `name`, from byte `from` on. A kept session that ended before it answered is opened again once: nothing was
  // answered, and a GET may be asked twice. After it read() gives the body and end() leaves the rest of it.
  LinkHead get(const char* where, const char* token, const char* what, const char* name, uint64_t from = 0);
  int  read(uint8_t* buf, size_t cap);   // more than 0; 0 at the body's end; -1 cut short or silent
  void end();

 private:
  LinkHead head();
  LinkHead begin(LinkHead h);
  int  line(char* buf, int cap);
  LinkSocket& s_;
  int64_t left_ = 0;        // of the body; -1: it ends with the session
  bool    close_ = false;   // the session ends with this answer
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
  LinkHead file(uint64_t from) { return link_.get("/file/bot", token_.c_str(), "/", path_.c_str(), from); }
  TgLink&     link_;
  std::string token_, pathFor_, path_;   // the download path of the file asked for last (Telegram keeps it an hour)
};

// A file id or path that cannot change the request line it goes into.
bool linkPathSafe(const std::string& s);

}  // namespace nimbus::net
