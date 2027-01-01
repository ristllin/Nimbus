#pragma once
#include <ArduinoJson.h>
#include <fcntl.h>
#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <functional>
#include <map>
#include <mutex>
#include <string>

#include "posix_fs.h"

// signin_store - what a browser sign-in at a service left on this Virtual Nimbus (lane E2-SIGN1).
//
// One file of its own, <data>/connector_signins.json: 0600 from creation and replaced whole, as the instance's other
// secrets are. It lies beside the memory folder, not in it, so the copy of the instance that GET /backup gives out has no
// sign-in in it; it goes with the instance's volume. Nothing in here is ever sent to the page, a log or a model.
//
// An entry belongs to a connector's name AND its address. An entry whose connector is gone, or has another address now, is
// dropped by keepOnly (every change of the connectors runs it): a token never goes to a server it was not given for.
// /clear starts a new conversation and touches none of this.
namespace nimbusd {

struct Signin {
  std::string url;            // the tool server this is for
  std::string resource;       // ... as its own metadata names it (RFC 8707)
  std::string tokenUrl;       // the sign-in service's token address
  std::string clientId, clientSecret;
  bool basicAuth = false;     // the client proves itself in the Authorization header, not in the form
  std::string refresh, access;
  uint64_t accessUntil = 0;   // epoch seconds; 0: the service did not say
  std::string who;            // what the service itself called the account, "" when it said nothing
  bool ended = false;         // the service took the sign-in back: sign in again
};

// What a request to a tool server goes out with (signins.h).
struct ServerToken {
  enum class Why : uint8_t { None, Ended, Away };
  std::string token;       // "": the server asks for none
  Why missing = Why::None; // somebody signed in, and there is no token all the same: the service ended it, or gives none just now
};

class SigninStore {
 public:
  void setPath(const std::string& p) {
    std::lock_guard<std::mutex> lk(mu_);
    path_ = p;
    std::string raw;
    if (!fsutil::readFile(path_, raw)) return;
    JsonDocument d;
    if (deserializeJson(d, raw) || !d.is<JsonObject>()) return;
    for (JsonPairConst kv : d.as<JsonObjectConst>()) all_[kv.key().c_str()] = read(kv.value().as<JsonObjectConst>());
  }

  bool get(const std::string& name, const std::string& url, Signin& out) const {
    std::lock_guard<std::mutex> lk(mu_);
    const auto it = all_.find(name);
    if (it == all_.end() || it->second.url != url) return false;
    out = it->second;
    return true;
  }
  // False: the volume did not take it, and the earlier state stands.
  bool put(const std::string& name, const Signin& s) {
    std::lock_guard<std::mutex> lk(mu_);
    auto next = all_;
    next[name] = s;
    return commit(std::move(next));
  }
  // After a refresh: only the entry it started from is replaced, never one of a newer sign-in or of a connector that is gone.
  // True although the volume did not take it: the service has ended the earlier tokens, so the new ones count until a restart.
  bool replace(const std::string& name, const Signin& was, const Signin& now) {
    std::lock_guard<std::mutex> lk(mu_);
    const auto it = all_.find(name);
    if (it == all_.end() || it->second.url != was.url || it->second.refresh != was.refresh || it->second.access != was.access)
      return false;
    auto next = all_;
    next[name] = now;
    if (!commit(next)) all_ = std::move(next);
    return true;
  }
  void keepOnly(const std::function<bool(const std::string& name, const std::string& url)>& stays) {
    std::lock_guard<std::mutex> lk(mu_);
    auto next = all_;
    for (auto it = next.begin(); it != next.end();) it = stays(it->first, it->second.url) ? std::next(it) : next.erase(it);
    if (next.size() == all_.size()) return;
    if (commit(next)) return;
    all_ = std::move(next);   // the volume is full: gone here at least, and the file with them
    ::unlink(path_.c_str());
  }

 private:
  static Signin read(JsonObjectConst o) {
    Signin s;
    s.url = o["url"] | "";
    s.resource = o["res"] | "";
    s.tokenUrl = o["turl"] | "";
    s.clientId = o["cid"] | "";
    s.clientSecret = o["sec"] | "";
    s.basicAuth = o["basic"] | false;
    s.refresh = o["rtok"] | "";
    s.access = o["atok"] | "";
    s.accessUntil = o["until"] | uint64_t(0);
    s.who = o["who"] | "";
    s.ended = o["ended"] | false;
    return s;
  }
  bool commit(std::map<std::string, Signin> next) {
    JsonDocument d;
    d.to<JsonObject>();
    for (const auto& kv : next) {
      const Signin& s = kv.second;
      JsonObject o = d[kv.first].to<JsonObject>();
      o["url"] = s.url;
      o["res"] = s.resource;
      o["turl"] = s.tokenUrl;
      o["cid"] = s.clientId;
      if (!s.clientSecret.empty()) o["sec"] = s.clientSecret;
      if (s.basicAuth) o["basic"] = true;
      o["rtok"] = s.refresh;
      o["atok"] = s.access;
      o["until"] = s.accessUntil;
      o["who"] = s.who;
      if (s.ended) o["ended"] = true;
    }
    std::string text;
    serializeJson(d, text);
    if (!write(text)) return false;
    all_ = std::move(next);
    return true;
  }
  bool write(const std::string& text) const {
    if (path_.empty()) return false;
    const std::string tmp = path_ + ".tmp";
    ::unlink(tmp.c_str());   // never into a file somebody left with other rights
    const int fd = ::open(tmp.c_str(), O_CREAT | O_EXCL | O_WRONLY, 0600);
    if (fd < 0) return false;
    bool ok = ::write(fd, text.data(), text.size()) == ssize_t(text.size());
    ok = ::fsync(fd) == 0 && ok;
    ok = ::close(fd) == 0 && ok;
    if (ok && ::rename(tmp.c_str(), path_.c_str()) == 0) return true;
    ::unlink(tmp.c_str());
    return false;
  }

  mutable std::mutex mu_;
  std::string path_;
  std::map<std::string, Signin> all_;   // by the connector's name
};

}  // namespace nimbusd
