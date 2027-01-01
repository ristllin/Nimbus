#pragma once
// connectors_store - the hosted instance's connector registry (CUM-424).
//
// The device keeps its connectors in ONE NVS JSON-array blob (key "connectors",
// shape in src/agent/connectors.h) behind the token-gated /api/connectors
// endpoint. A hosted instance has no NVS, so this is the same blob as a file:
// <mem>/connectors.json on the instance PVC (it rides the /backup tar with the
// rest of the mem tree). The blob carries pasted bearer tokens, so it is written
// with the SECRETS discipline (0600 from creation, then an atomic rename - the
// same rationale as NimbusdRig::saveSecrets, never the 0644 writeFileAtomic).
//
// The web contract (GET sanitization, POST blob/del/patch semantics, the 3500B
// cap, save-time validation, patch-preserves-secrets) mirrors the device handler
// in src/net/webui.cpp byte-for-byte: the SAME web UI drives both, and the HIL
// suite's expectations must hold on either. Parsing and validation are the
// portable helpers in nimbus/orch/connectors_wire.h - nothing here re-derives a
// rule the device already encodes.
//
// Scope: tiers T1 (Studio-authenticated, no secret stored) and T2 (static
// bearer in "tok") resolve here. A browser sign-in is kept apart (signins.h, lane
// E2-SIGN1), outside the /backup tar. An "oauth" object somebody typed into the raw
// list is stored and validated, never minted from: bearerForName returns "" for it,
// and the attach builders already skip an unauthenticated first-party connector
// rather than send a doomed request.
//
// Threading: the web handlers write the registry on the HTTP thread while the engine
// thread reads it mid-turn (catalog + attach), so every public method holds mu_; the
// private helpers assume it is already held.

#include <ArduinoJson.h>
#include <fcntl.h>
#include <unistd.h>

#include <cstdio>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include "nimbus/orch/connectors_wire.h"
#include "nimbus/orch/key_shape.h"   // connectorTokenError - the device's token rule (CUM-514)
#include "posix_fs.h"

namespace nimbusd {

class ConnectorsStore {
 public:
  // Device parity: the same entry cap every firmware consumer uses
  // (agent::connectors::kMaxConnectors) and the same web-endpoint byte cap.
  static constexpr int kMaxConnectors = 24;
  static constexpr size_t kBlobCap = 3500;

  void setPath(const std::string& p) { path_ = p; }

  // Tolerant load: an absent or torn file simply means "no connectors yet".
  void load() {
    std::string raw;
    if (!fsutil::readFile(path_, raw)) return;
    JsonDocument d;
    if (deserializeJson(d, raw) || !d.is<JsonArray>()) return;  // torn -> keep []
    std::lock_guard<std::mutex> lk(mu_);
    blob_ = raw;
  }

  // A copy (never a reference): the HTTP thread may replace the blob concurrently.
  std::string blob() const {
    std::lock_guard<std::mutex> lk(mu_);
    return blob_;
  }
  bool empty() const {
    std::lock_guard<std::mutex> lk(mu_);
    return blob_ == "[]" || blob_.empty();
  }

  // The sanitized configured[] view for GET /api/connectors: secrets are never
  // echoed - tok becomes hasTok, oauth becomes hasOauth (the device's rule, by the same function).
  // When `authOf` is given, each entry also carries the derived credential state
  // `auth` (-1 n/a, 1 ok / listed in the Mistral workspace, 0 sign-in failed, 2
  // missing / not listed / not checked yet), built from the raw entry exactly as the
  // device GET builds it, so the web badge reads the same rule the catalog does.
  using AuthOf = std::function<int8_t(const nimbus::orch::ConnectorInfo&)>;
  void sanitizedConfigured(JsonArray out, const AuthOf& authOf = nullptr) const {
    JsonDocument in;
    {
      std::lock_guard<std::mutex> lk(mu_);
      if (deserializeJson(in, blob_)) return;
    }
    for (JsonObjectConst c : in.as<JsonArrayConst>()) {
      JsonObject o = out.add<JsonObject>();
      const nimbus::orch::ConnectorInfo ci = nimbus::orch::connectorCard(c, o);
      if (authOf) o["auth"] = authOf(ci);
    }
  }

  // POST mode 1: whole-blob replace (the Advanced raw editor). Returns the
  // owner-facing error string, "" on success. Error strings match the device.
  std::string replaceBlob(const std::string& newBlob) {
    std::lock_guard<std::mutex> lk(mu_);
    JsonDocument d;
    if (newBlob.size() > kBlobCap || deserializeJson(d, newBlob) || !d.is<JsonArray>())
      return "blob must be a JSON array (<=3500B)";
    for (JsonObjectConst c : d.as<JsonArrayConst>()) {
      const std::string te = tokenError(c);
      if (!te.empty()) return te;
    }
    std::string err = validateSet(newBlob);
    if (!err.empty()) return err;
    return keep(newBlob);
  }

  // POST mode 2: remove the FIRST entry whose name matches. A missing name is a
  // no-op success, and a removal only shrinks the set: never refused (device parity).
  std::string removeByName(const std::string& name) {
    std::lock_guard<std::mutex> lk(mu_);
    JsonDocument cur = current();
    JsonArray arr = cur.as<JsonArray>();
    for (size_t i = 0; i < arr.size(); i++) {
      if (name == (const char*)(arr[i]["name"] | "")) {
        arr.remove(i);
        break;
      }
    }
    return commit(cur, /*check=*/false);
  }

  // POST mode 3: upsert ONE entry by name. tok/oauth that are null or "" in the
  // patch PRESERVE the stored secret - a card edit never round-trips a secret.
  std::string patchUpsert(const std::string& patchJson) {
    JsonDocument pd;
    if (patchJson.empty() || deserializeJson(pd, patchJson) || !pd.is<JsonObject>())
      return "patch must be a JSON object";
    const char* nm = pd["name"] | "";
    if (!nm[0]) return "patch needs a name";
    const std::string te = tokenError(pd.as<JsonObjectConst>());
    if (!te.empty()) return te;
    std::lock_guard<std::mutex> lk(mu_);
    JsonDocument cur = current();
    JsonArray arr = cur.as<JsonArray>();
    JsonObject dst;  // find existing (preserving its secrets) or append
    for (JsonObject o : arr)
      if (strcmp(nm, (const char*)(o["name"] | "")) == 0) {
        dst = o;
        break;
      }
    if (dst.isNull()) dst = arr.add<JsonObject>();
    // Lane E2-SIGN1: an approval was for the server it was given to: another address waits for a yes of its own.
    if (pd["url"].is<const char*>() && strcmp(pd["url"] | "", dst["url"] | "") != 0) dst.remove("appr");
    for (JsonPairConst kv : pd.as<JsonObjectConst>()) {
      const bool secret =
          !strcmp(kv.key().c_str(), "tok") || !strcmp(kv.key().c_str(), "oauth");
      const bool blank = kv.value().isNull() ||
                         (kv.value().is<const char*>() && !kv.value().as<const char*>()[0]);
      if (secret && blank) continue;  // blank secret -> keep the stored one
      dst[kv.key()] = kv.value();
    }
    return commit(cur);
  }

  // Signed in at the service in the browser (signins.h): the pasted credential goes, and a server this instance calls itself
  // is approved, as the button he pressed for it says. "", or why that could not be stored. Nothing to do when the entry is gone
  // or has another address by now.
  std::string signedIn(const std::string& name, const std::string& url) {
    std::lock_guard<std::mutex> lk(mu_);
    JsonDocument cur = current();
    JsonObject e = entryOf(cur, name);
    if (e.isNull() || url != (const char*)(e["url"] | "")) return {};
    e.remove("tok");
    e.remove("oauth");
    if ((e["dev"] | 0) != 0) e["appr"] = 1;
    if (commit(cur, /*check=*/false).empty()) return {};
    return "The sign-in could not be kept: the list of connectors or the storage of this Virtual Nimbus is full. Removing a "
           "connector you do not need makes room. Then sign in again.";
  }

  // The owner's /mcp approve|deny <name> (the device's src/agent/connectors_approval.cpp): its answer to him.
  std::string approvalCommand(const std::string& args) {
    const size_t from = args.find_first_not_of(" \t\r\n"), to = args.find_last_not_of(" \t\r\n");
    const std::string all = from == std::string::npos ? std::string() : args.substr(from, to - from + 1);
    const size_t gap = all.find_first_of(" \t");
    std::string action = all.substr(0, gap);
    for (char& ch : action) ch = char(std::tolower((unsigned char)ch));
    const size_t at = gap == std::string::npos ? gap : all.find_first_not_of(" \t", gap);
    if ((action != "approve" && action != "deny") || at == std::string::npos)
      return "To let the assistant use a service you added on this instance's page, send /mcp approve and its name. To block "
             "it, send /mcp deny and its name.";
    const std::string name = all.substr(at);
    const bool yes = action == "approve";
    std::lock_guard<std::mutex> lk(mu_);
    JsonDocument cur = current();
    JsonObject e = entryOf(cur, name);
    if (e.isNull() || std::string(e["kind"] | "") != "mcp")
      return "No service called \"" + name + "\" is set up. Add it on this instance's page under Assistant > Connectors first.";
    e["appr"] = yes ? 1 : 0;
    const std::string why = commit(cur, /*check=*/false);
    if (!why.empty()) return why;
    return yes ? "Done. \"" + name + "\" is approved. The assistant can use it from your next message on."
               : "Done. \"" + name + "\" is blocked. The assistant won't use it any more.";
  }

  // The parsed non-secret view for catalog/attach (the single no-silent-drop
  // parser the device also uses). Drops past the cap are loud-logged.
  std::vector<nimbus::orch::ConnectorInfo> parsed() const {
    const std::string snap = blob();
    std::vector<nimbus::orch::ConnectorInfo> cs;
    int total = 0;
    const int n = nimbus::orch::parseConnectorsJson(snap.c_str(), cs, kMaxConnectors, &total);
    if (total > n)
      std::fprintf(stderr, "connectors: %d of %d entries active (cap %d, nameless skipped)\n",
                   n, total, kMaxConnectors);
    return cs;
  }

  // Bearer resolution for the attach seams: the stored static token (T2), else ""
  // (T1 needs none; signins.h answers for a browser sign-in).
  std::string bearerForName(const std::string& name) const {
    JsonDocument in;
    if (deserializeJson(in, blob())) return {};
    for (JsonObjectConst c : in.as<JsonArrayConst>())
      if (name == (const char*)(c["name"] | "")) return (const char*)(c["tok"] | "");
    return {};
  }

 private:
  // CUM-514 (device parity, src/net/webui.cpp): a connector token rides
  // "Authorization: Bearer <tok>" as it is, so a posted token with a space, a line
  // break or another hidden character inside is refused with the device's
  // sentence, which the page shows. A blank or absent token is not checked (a patch
  // keeps the stored one).
  static std::string tokenError(JsonObjectConst c) {
    return nimbus::orch::connectorTokenError(c["name"] | "", std::string(c["tok"] | ""));
  }

  // mu_ held by the caller.
  JsonDocument current() const {
    JsonDocument cur;
    if (deserializeJson(cur, blob_) || !cur.is<JsonArray>()) cur.to<JsonArray>();
    return cur;
  }

  static JsonObject entryOf(JsonDocument& cur, const std::string& name) {
    for (JsonObject o : cur.as<JsonArray>())
      if (name == (const char*)(o["name"] | "")) return o;
    return JsonObject();
  }

  // Serialize + validate + size-check + persist. Shared by del/patch.
  std::string commit(JsonDocument& cur, bool check = true) {
    std::string outBlob;
    serializeJson(cur, outBlob);
    std::string err = check ? validateSet(outBlob) : std::string();
    if (!err.empty()) return err;
    if (outBlob.size() > kBlobCap) return "connector set too large (<=3500B)";
    return keep(outBlob);
  }

  // CUM-255 save-time validation over the FINAL serialized set: reject a
  // misconfigured entry with a clear owner-facing message (the attach guard is
  // still the safety boundary; this is UX, same as the device endpoint).
  std::string validateSet(const std::string& serialized) const {
    std::vector<nimbus::orch::ConnectorInfo> cs;
    nimbus::orch::parseConnectorsJson(serialized.c_str(), cs, kMaxConnectors);
    return nimbus::orch::connectorSetError(cs);
  }

  // `text` is the list from now on, here and after a restart; or neither, and the answer says so (lane E2-SIGN1).
  std::string keep(const std::string& text) {
    if (!persist(text)) return "The storage of this Virtual Nimbus is full, so the change was not saved.";
    blob_ = text;
    return {};
  }

  // Secrets-grade write: 0600 from creation, atomic rename (see header comment).
  bool persist(const std::string& text) const {
    if (path_.empty()) return true;
    const std::string tmp = path_ + ".tmp";
    const int fd = ::open(tmp.c_str(), O_CREAT | O_WRONLY | O_TRUNC, 0600);
    if (fd < 0) return false;
    const ssize_t n = ::write(fd, text.data(), text.size());
    if (::close(fd) == 0 && n == (ssize_t)text.size() && ::rename(tmp.c_str(), path_.c_str()) == 0) return true;
    ::unlink(tmp.c_str());
    return false;
  }

  mutable std::mutex mu_;
  std::string path_;
  std::string blob_ = "[]";
};

}  // namespace nimbusd
