#include "nimbus/ota/ota_logic.h"

#include <cstdio>
#include <cstring>

#include <ArduinoJson.h>

#include "nimbus/orch/head_qual.h"   // patternMatch: the one model-pattern rule
#include "nimbus/orch/price_file.h"  // priceDateOk: the price file's date rule (lane E2-PRC2)
#ifndef NIMBUS_PRICE_FILE
#error "price_file.h defines NIMBUS_PRICE_FILE: an #if on it must never read an undefined name as 0"
#endif

namespace nimbus {
namespace ota {

// --- version ----------------------------------------------------------------

bool parseVersion(const char* s, int& maj, int& min, int& pat) {
  if (!s || !*s) return false;
  if (*s == 'v' || *s == 'V') s++;
  int parts[3] = {0, 0, 0};
  for (int i = 0; i < 3; i++) {
    if (*s < '0' || *s > '9') return false;
    long v = 0;
    while (*s >= '0' && *s <= '9') {
      v = v * 10 + (*s - '0');
      if (v > 100000) return false;
      s++;
    }
    parts[i] = (int)v;
    if (i < 2) {
      if (*s != '.') return false;
      s++;
    }
  }
  // trailing "-rc1" / "+build" is fine; any other trailing junk is not.
  if (*s != '\0' && *s != '-' && *s != '+') return false;
  maj = parts[0]; min = parts[1]; pat = parts[2];
  return true;
}

int compareVersions(const char* a, const char* b) {
  int am, ai, ap, bm, bi, bp;
  bool okA = parseVersion(a, am, ai, ap);
  bool okB = parseVersion(b, bm, bi, bp);
  if (!okA && !okB) return 0;
  if (!okA) return -1;  // garbage compares older
  if (!okB) return 1;
  if (am != bm) return am < bm ? -1 : 1;
  if (ai != bi) return ai < bi ? -1 : 1;
  if (ap != bp) return ap < bp ? -1 : 1;
  return 0;
}

// --- decoding helpers -------------------------------------------------------

static int hexNib(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

bool decodeHex(const char* src, uint8_t* dst, size_t dstLen) {
  if (!src) return false;
  for (size_t i = 0; i < dstLen; i++) {
    int hi = hexNib(src[2 * i]);
    if (hi < 0) return false;
    int lo = hexNib(src[2 * i + 1]);
    if (lo < 0) return false;
    dst[i] = (uint8_t)((hi << 4) | lo);
  }
  return src[2 * dstLen] == '\0';
}

static int b64Val(char c) {
  if (c >= 'A' && c <= 'Z') return c - 'A';
  if (c >= 'a' && c <= 'z') return c - 'a' + 26;
  if (c >= '0' && c <= '9') return c - '0' + 52;
  if (c == '+') return 62;
  if (c == '/') return 63;
  return -1;
}

size_t decodeB64(const char* src, uint8_t* dst, size_t dstCap) {
  if (!src) return 0;
  size_t n = strlen(src);
  if (n == 0 || (n % 4) != 0) return 0;
  size_t out = 0;
  for (size_t i = 0; i < n; i += 4) {
    int v[4];
    int pads = 0;
    for (int k = 0; k < 4; k++) {
      char c = src[i + k];
      if (c == '=') {
        // '=' only in the last two positions of the final quad.
        if (i + 4 != n || k < 2) return 0;
        v[k] = 0;
        pads++;
      } else {
        if (pads) return 0;  // data after padding
        v[k] = b64Val(c);
        if (v[k] < 0) return 0;
      }
    }
    uint32_t trip = ((uint32_t)v[0] << 18) | ((uint32_t)v[1] << 12) |
                    ((uint32_t)v[2] << 6) | (uint32_t)v[3];
    int bytes = 3 - pads;
    for (int k = 0; k < bytes; k++) {
      if (out >= dstCap) return 0;
      dst[out++] = (uint8_t)(trip >> (16 - 8 * k));
    }
  }
  return out;
}

// --- manifest ---------------------------------------------------------------

static void copyStr(char* dst, size_t cap, const char* src) {
  if (!src) { dst[0] = '\0'; return; }
  strncpy(dst, src, cap - 1);
  dst[cap - 1] = '\0';
}

static bool fail(const char** errOut, const char* why) {
  if (errOut) *errOut = why;
  return false;
}

// --- holdHeads ----------------------------------------------------------------

// One entry: ['!'] host '/' model. host is "*" or [a-z0-9_-]+; model is printable
// ASCII without space, quote, backslash or '/', with '*' only as its last char.
static bool holdHostOk(const char* h, size_t n) {
  if (n == 1 && h[0] == '*') return true;
  if (n == 0) return false;
  for (size_t i = 0; i < n; i++) {
    const char c = h[i];
    if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_')) return false;
  }
  return true;
}

static bool holdModelOk(const char* m) {
  if (!*m) return false;
  for (const char* p = m; *p; p++) {
    const char c = *p;
    if (c <= ' ' || c > '~' || c == '"' || c == '\\' || c == '/') return false;
    if (c == '*' && p[1] != '\0') return false;
  }
  return true;
}

static bool holdEntryOk(const char* e) {
  if (!e) return false;
  const size_t len = strlen(e);
  if (len == 0 || len > kHoldEntryMax) return false;
  if (*e == '!') e++;
  const char* slash = strchr(e, '/');
  return slash && holdHostOk(e, (size_t)(slash - e)) && holdModelOk(slash + 1);
}

// Copies a validated holdHeads array into out. False on anything malformed.
static bool parseHoldHeads(JsonVariantConst v, ManifestInfo& out) {
  out.holdCount = 0;
  out.holdHeads[0] = '\0';
  if (v.isNull()) return true;                  // no field: nothing held
  JsonArrayConst a = v.as<JsonArrayConst>();
  if (a.isNull() || a.size() > kMaxHoldHeads) return false;
  size_t used = 0;
  for (JsonVariantConst e : a) {
    const char* s = e.as<const char*>();
    if (!e.is<const char*>() || !holdEntryOk(s)) return false;
    const size_t n = strlen(s);
    if (used + n + 1 >= sizeof(out.holdHeads)) return false;
    if (used) out.holdHeads[used++] = '\n';
    memcpy(out.holdHeads + used, s, n);
    used += n;
    out.holdHeads[used] = '\0';
    out.holdCount++;
  }
  return true;
}

static bool hostMatches(const char* pat, size_t n, const char* host) {
  if (n == 1 && pat[0] == '*') return true;
  return strlen(host) == n && strncmp(pat, host, n) == 0;
}

bool holdApplies(const ManifestInfo& m, const char* runningLine) {
  return !(m.holdLine[0] && runningLine && strcmp(m.holdLine, runningLine) == 0);
}

bool headHeld(const ManifestInfo& m, const char* host, const char* model) {
  if (m.holdCount == 0) return false;
  if (!host || !*host || !model || !*model) return true;   // unknown head: held
  bool held = false;
  char entry[kHoldEntryMax + 1];
  for (const char* p = m.holdHeads; *p;) {
    const char* end = strchr(p, '\n');
    const size_t n = end ? (size_t)(end - p) : strlen(p);
    if (n <= kHoldEntryMax) {
      memcpy(entry, p, n);
      entry[n] = '\0';
      const bool except = entry[0] == '!';
      const char* e = except ? entry + 1 : entry;
      const char* slash = strchr(e, '/');
      if (slash && hostMatches(e, (size_t)(slash - e), host) &&
          nimbus::orch::headqual::patternMatch(slash + 1, model))
        held = !except;
    }
    if (!end) break;
    p = end + 1;
  }
  return held;
}

size_t holdNotice(char* buf, size_t cap, const char* version, const char* host,
                  const char* model, bool autoUpdate) {
  // The copy pass of 15 Dec 2026: the model id is a slug, so it stays in the log (ota_update.cpp
  // finishCheck's "held for <host> <model>" line); the owner reads what it means for him.
  (void)host;
  (void)model;
  // Only with automatic updates on does the hold change anything by itself (third read): with them
  // off nothing installs by itself, so the line names no hold as its reason.
  const int n = snprintf(
      buf, cap,
      autoUpdate ? "Version %s is ready. It hasn't been checked with your AI service yet, so it won't install "
                   "by itself. To install it now, send /update, or press Install Update on the device's web page."
                 : "Version %s is ready. It hasn't been checked with your AI service yet. To install it, send "
                   "/update, or press Install Update on the device's web page.",
      version ? version : "");
  if (n < 0 || (size_t)n >= cap) {
    if (cap) buf[0] = '\0';
    return 0;
  }
  return (size_t)n;
}

// --- update channel -------------------------------------------------------------

Channel parseChannel(const char* text, size_t len) {
  if (!text) return Channel::Stable;
  size_t b = 0, e = len;
  while (b < e && (text[b] == ' ' || text[b] == '\t' || text[b] == '\r' || text[b] == '\n')) b++;
  while (e > b && (text[e - 1] == ' ' || text[e - 1] == '\t' || text[e - 1] == '\r' ||
                   text[e - 1] == '\n'))
    e--;
  static const char kWord[] = "candidate";
  const size_t wl = sizeof(kWord) - 1;
  return (e - b == wl && memcmp(text + b, kWord, wl) == 0) ? Channel::Candidate
                                                           : Channel::Stable;
}

const char* channelSlug(Channel c) { return c == Channel::Candidate ? "candidate" : "stable"; }

bool siblingUrl(const char* stableUrl, const char* name, char* buf, size_t cap) {
  if (cap) buf[0] = '\0';
  if (!stableUrl || !name || strncmp(stableUrl, "https://", 8) != 0) return false;
  const char* slash = strrchr(stableUrl + 8, '/');
  if (!slash) return false;                      // no path: nothing to sit beside
  const size_t keep = (size_t)(slash - stableUrl) + 1;
  const size_t nl = strlen(name) + 1;
  if (keep + nl > cap) return false;
  memcpy(buf, stableUrl, keep);
  memcpy(buf + keep, name, nl);
  return true;
}

bool candidateUrl(const char* stableUrl, char* buf, size_t cap) {
  return siblingUrl(stableUrl, kCandidateManifestName, buf, cap);
}

Pick pickManifest(bool stableOk, const char* stableVersion, bool candOk,
                  const char* candVersion) {
  if (candOk && (!stableOk || compareVersions(candVersion, stableVersion) > 0))
    return Pick::Candidate;
  return stableOk ? Pick::Stable : Pick::None;
}

const char* downloadVerdict(const DownloadOutcome& d) {
  if (!d.slotOpened) return "slot";
  if (d.writeFailed) return "flash-write";
  if (d.httpCode != 200 || d.expected == 0 || d.bytes != d.expected) return "download";
  if (!d.shaMatches) return "sha-fail";
  return nullptr;
}

#if NIMBUS_PRICE_FILE
// The prices entry (lane E2-PRC2). Its shape only: the date, sha256 and signature are checked again, in full,
// when the file is accepted (nimbus/orch/price_file.h acceptStoredPrices). A bad entry is dropped with its reason.
// The device reads date, size and sig: the sha256 is checked by the signature itself, over the computed one.
static const char* pricesRefError(JsonVariantConst p, PricesRef& out) {
  const char* date = p["date"] | "";
  const char* sig = p["sig"] | "";
  out.size = p["size"] | 0u;
  if (!orch::priceDateOk(date) || out.size == 0 || out.size > kPricesMaxBytes || strlen(sig) < 12 ||
      strlen(sig) >= sizeof(out.sig))
    return "prices-entry";
  copyStr(out.date, sizeof(out.date), date);
  copyStr(out.sig, sizeof(out.sig), sig);
  return nullptr;
}

static void parsePricesRef(JsonVariantConst p, PricesRef& out) {
  memset(&out, 0, sizeof out);
  if (p.isNull()) return;
  out.err = pricesRefError(p, out);
  out.present = out.err == nullptr;
}
#endif  // NIMBUS_PRICE_FILE

bool parseManifest(const char* json, size_t len, const char* variant,
                   ManifestInfo& out, const char** errOut) {
  if (errOut) *errOut = nullptr;
  if (!json || !len || !variant || !*variant) return fail(errOut, "schema");

  // Filter: only the fields we consume (the variants map is small - keep all
  // of it filtered to the three per-variant fields + sig).
  JsonDocument filter;
  filter["schema"] = true;
  filter["version"] = true;
  filter["build"] = true;
  filter["notes"] = true;
  filter["minVersion"] = true;
  filter["holdHeads"] = true;
  filter["holdLine"] = true;
#if NIMBUS_PRICE_FILE
  filter["prices"] = true;
#endif
  JsonObject fv = filter["variants"][variant].to<JsonObject>();
  fv["url"] = true;
  fv["size"] = true;
  fv["sha256"] = true;
  fv["sig"] = true;

  JsonDocument doc;
  DeserializationError err =
      deserializeJson(doc, json, len, DeserializationOption::Filter(filter));
  if (err) return fail(errOut, "schema");
  if ((doc["schema"] | 0) != 2) return fail(errOut, "schema");

  const char* ver = doc["version"] | (const char*)nullptr;
  int mj, mi, pa;
  if (!ver || !parseVersion(ver, mj, mi, pa)) return fail(errOut, "version");
  copyStr(out.version, sizeof(out.version), ver);
  copyStr(out.build, sizeof(out.build), doc["build"] | "");
  copyStr(out.notes, sizeof(out.notes), doc["notes"] | "");
  const char* minV = doc["minVersion"] | "";
  if (*minV && !parseVersion(minV, mj, mi, pa)) return fail(errOut, "version");
  copyStr(out.minVersion, sizeof(out.minVersion), minV);
#if NIMBUS_PRICE_FILE
  parsePricesRef(doc["prices"], out.prices);
#endif

  JsonObject v = doc["variants"][variant];
  if (v.isNull()) return fail(errOut, "variant");   // settled "no update" stays first

  if (!parseHoldHeads(doc["holdHeads"], out)) return fail(errOut, "holdHeads");
  const char* line = doc["holdLine"].is<const char*>() ? doc["holdLine"].as<const char*>() : "";
  copyStr(out.holdLine, sizeof(out.holdLine), (!strcmp(line, "e1") || !strcmp(line, "e2")) ? line : "");

  const char* url = v["url"] | (const char*)nullptr;
  if (!url || strncmp(url, "https://", 8) != 0 ||
      strlen(url) >= sizeof(out.v.url))
    return fail(errOut, "url");
  copyStr(out.v.url, sizeof(out.v.url), url);

  uint32_t size = v["size"] | 0u;
  if (size < kMinFwBytes || size > kMaxFwBytes) return fail(errOut, "size");
  out.v.size = size;

  const char* sha = v["sha256"] | (const char*)nullptr;
  if (!sha || strlen(sha) != 64 || !decodeHex(sha, out.v.sha256, 32))
    return fail(errOut, "sha256");
  copyStr(out.v.shaHex, sizeof(out.v.shaHex), sha);
  // Canonicalize to lowercase - the signed message uses the hex string.
  for (char* p = out.v.shaHex; *p; p++)
    if (*p >= 'A' && *p <= 'F') *p += 'a' - 'A';

  const char* sig = v["sig"] | (const char*)nullptr;
  if (!sig) return fail(errOut, "sig");
  size_t sl = decodeB64(sig, out.v.sig, sizeof(out.v.sig));
  if (sl < 8 || sl > kMaxSigLen) return fail(errOut, "sig");
  out.v.sigLen = (uint8_t)sl;
  return true;
}

// --- device type ------------------------------------------------------------

bool typeAllowedForBoard(const char* type, bool isFreenove) {
  if (!type || !*type) return false;
  if (isFreenove)
    return strcmp(type, kTypeFreenove28) == 0 ||
           strcmp(type, kTypeFreenove35) == 0 ||
           strcmp(type, kTypeFreenove40) == 0;
  return strcmp(type, kTypeNimbusTft) == 0;
}

size_t deriveDeviceType(char* buf, size_t cap, bool isFreenove,
                        bool screenIsTft) {
  // A Freenove family has THREE sizes (28/35/40) and hardware identity alone
  // cannot tell them apart, so an unseeded Freenove derives "" (untyped -> no
  // update offered): guessing a size could push a mis-sized image. The flasher
  // seeds the exact size on every real install, so this only ever refuses a
  // Freenove that reached the typed scheme with no seed - which reflashes with
  // an explicit size rather than being guessed (CUM-417). The Solide family has
  // exactly one type, so a Solide+tft board can still be derived unambiguously.
  const char* t = isFreenove ? ""
                             : (screenIsTft ? kTypeNimbusTft : "");
  size_t n = strlen(t);
  if (cap < n + 1) { if (cap) buf[0] = '\0'; return 0; }
  memcpy(buf, t, n + 1);
  return n;
}

// An absent scrModel is the colour panel, as store::screenModel reads it (e-ink left in v4.4): a classic flashed by
// cable that never stored the key is a TFT board. Only an explicit stored non-"tft" value is e-ink (lane E2-Z65).
bool storedScreenIsTft(const char* stored) { return !stored || !*stored || strcmp(stored, "tft") == 0; }

CheckSettle settleOf(const char* err) {
  if (!err) return CheckSettle::Found;
  if (strcmp(err, "variant") == 0) return CheckSettle::NoImage;
  if (strcmp(err, "no-release") == 0) return CheckSettle::NoRelease;
  return CheckSettle::Error;
}

const char* typeRefusal(const char* type) { return (type && *type) ? nullptr : "variant"; }

const char* noPickReason(const char* stableErr, const char* candErr, bool onCandidate) {
  const CheckSettle st = settleOf(stableErr);
  if (!onCandidate || !candErr || (st != CheckSettle::NoImage && st != CheckSettle::NoRelease)) return stableErr;
  const CheckSettle cs = settleOf(candErr);
  if (cs == CheckSettle::Error) return candErr;   // a network failure on the channel: retried, never settled
  if (cs == CheckSettle::NoRelease && st == CheckSettle::NoImage) return candErr;
  return stableErr;
}

TypeResolution resolveDeviceType(const char* storedType, const char* storedScreen, bool isFreenove,
                                 const char* buildTag, bool mayDerive) {
  TypeResolution r;
  char t[sizeof r.type] = {0};
  if (storedType) snprintf(t, sizeof t, "%s", storedType);
  if (!t[0] && mayDerive && deriveDeviceType(t, sizeof t, isFreenove, storedScreenIsTft(storedScreen)) > 0)
    r.derived = true;
  if (t[0]) {
    if (typeAllowedForBoard(t, isFreenove)) snprintf(r.type, sizeof r.type, "%s", t);
    else r.derived = false;   // misseeded -> untyped -> no update
  } else {
    snprintf(r.type, sizeof r.type, "%s", buildTag ? buildTag : "");   // dev/HIL fallback
  }
  return r;
}

// --- signed message ---------------------------------------------------------

size_t buildSigMessage(char* buf, size_t cap, const char* version,
                       const char* variant, const char* shaHex) {
  static const char kPrefix[] = "nimbus-ota-v2";
  size_t need = sizeof(kPrefix) - 1 + 1 + strlen(version) + 1 +
                strlen(variant) + 1 + strlen(shaHex) + 1;
  if (cap < need + 1) return 0;
  size_t n = 0;
  memcpy(buf + n, kPrefix, sizeof(kPrefix) - 1);
  n += sizeof(kPrefix) - 1;
  buf[n++] = '\n';
  size_t l = strlen(version); memcpy(buf + n, version, l); n += l;
  buf[n++] = '\n';
  l = strlen(variant); memcpy(buf + n, variant, l); n += l;
  buf[n++] = '\n';
  l = strlen(shaHex); memcpy(buf + n, shaHex, l); n += l;
  buf[n++] = '\n';
  buf[n] = '\0';
  return n;
}

// --- state machine ----------------------------------------------------------

const char* stateStr(State s) {
  switch (s) {
    case State::Idle: return "idle";
    case State::Checking: return "checking";
    case State::UpToDate: return "up-to-date";
    case State::Available: return "available";
    case State::Downloading: return "downloading";
    case State::Verifying: return "verifying";
    case State::ReadyToReboot: return "rebooting";
    case State::Error: return "error";
    case State::Unsupported: return "unsupported";
  }
  return "?";
}

bool canCheck(State s) {
  switch (s) {
    case State::Idle:
    case State::UpToDate:
    case State::Available:
    case State::Error:
      return true;
    default:
      return false;  // Checking, Downloading, Verifying, ReadyToReboot, Unsupported
  }
}

bool canInstall(State s) { return s == State::Available; }

// --- eligibility ------------------------------------------------------------

Eligibility eligibility(const char* currentVersion, const ManifestInfo& m) {
  int cmp = compareVersions(m.version, currentVersion);
  if (cmp < 0) return Eligibility::Older;
  if (cmp == 0) return Eligibility::Same;
  if (m.minVersion[0] && compareVersions(currentVersion, m.minVersion) < 0)
    return Eligibility::BlockedMinVersion;
  return Eligibility::Newer;
}

bool autoEligible(Eligibility e) { return e == Eligibility::Newer; }

// --- boot-health / rollback -------------------------------------------------

bool shouldRollback(bool pending, uint8_t bootCount) {
  return pending && bootCount > kOtaMaxBootAttempts;
}

bool bootHealthy(uint32_t uptimeS, bool wifiEverUp) {
  return uptimeS >= (wifiEverUp ? 120u : 600u);
}

// --- auto-install idle window -----------------------------------------------

bool autoInstallAllowed(const IdleSnapshot& s) {
  if (s.turnInFlight || s.voiceActive || s.audioPlaying) return false;
  if (!s.onExternalPower && s.battPct < kAutoBattFloorPct) return false;
  // The health estimate is advisory and never gates (see installGate).
  return s.internalFreeB >= kAutoHeapFloorB;
}

// --- battery / health install gate ------------------------------------------

InstallGate installGate(const InstallGateInput& in) {
  if (!in.battMonEnabled) return InstallGate::Allowed;   // no pack to protect
  if (in.onExternalPower) return InstallGate::Allowed;   // wall power finishes it
  if (in.battPct < kManualBattFloorPct) return InstallGate::NeedPower;
  return InstallGate::Allowed;   // the health estimate never blocks (healthAdvisory)
}

bool healthAdvisory(const InstallGateInput& in) {
  return in.battMonEnabled && !in.onExternalPower && in.healthPct < kManualHealthFloorPct;
}

const char* installGateStr(InstallGate g) {
  switch (g) {
    case InstallGate::Allowed: return "allowed";
    case InstallGate::NeedPower: return "need-power";
  }
  return "?";
}

// --- definitive check result ------------------------------------------------

CheckResult checkResult(State settled, bool reachedServer) {
  switch (settled) {
    case State::UpToDate: return CheckResult::UpToDate;
    case State::Available: return CheckResult::NewVersion;
    case State::Error: return reachedServer ? CheckResult::Failed : CheckResult::Unreachable;
    default: return CheckResult::Pending;  // Idle/Checking/install states
  }
}

const char* checkResultStr(CheckResult r) {
  switch (r) {
    case CheckResult::Pending: return "pending";
    case CheckResult::UpToDate: return "up-to-date";
    case CheckResult::NewVersion: return "new-version";
    case CheckResult::Unreachable: return "unreachable";
    case CheckResult::Failed: return "failed";
  }
  return "?";
}

State stateFromStr(const char* s) {
  if (!s) return State::Idle;
  if (!std::strcmp(s, "checking")) return State::Checking;
  if (!std::strcmp(s, "up-to-date")) return State::UpToDate;
  if (!std::strcmp(s, "available")) return State::Available;
  if (!std::strcmp(s, "downloading")) return State::Downloading;
  if (!std::strcmp(s, "verifying")) return State::Verifying;
  if (!std::strcmp(s, "rebooting")) return State::ReadyToReboot;
  if (!std::strcmp(s, "error")) return State::Error;
  if (!std::strcmp(s, "unsupported")) return State::Unsupported;
  return State::Idle;
}

// An in-progress affordance shows while a check or an install is running.
static bool updateBusy(State s) {
  return s == State::Checking || s == State::Downloading ||
         s == State::Verifying || s == State::ReadyToReboot;
}

// Format the owner-facing status line for `s` into buf (always UpdateView::line,
// so its fixed capacity is a constant). Split out of updateView, and holding the
// param count at the gate's max, to keep each function within the complexity gate.
static constexpr size_t kUpdateLineCap = sizeof(UpdateView::line);
static void updateLine(char* buf, State s, const char* lat, const char* fw, int pct, bool installFailed) {
  switch (s) {
    case State::Idle:          buf[0] = '\0'; return;   // keep the default help
    case State::Checking:      std::snprintf(buf, kUpdateLineCap, "Checking for updates..."); return;
    case State::UpToDate:      std::snprintf(buf, kUpdateLineCap, "Up to date - %s", fw); return;
    case State::Available:     std::snprintf(buf, kUpdateLineCap, "Update available: %s", lat); return;
    case State::Downloading:
      if (pct >= 0) std::snprintf(buf, kUpdateLineCap, "Installing... %d%%", pct);
      else          std::snprintf(buf, kUpdateLineCap, "Installing...");
      return;
    case State::Verifying:     std::snprintf(buf, kUpdateLineCap, "Verifying update..."); return;
    case State::ReadyToReboot: std::snprintf(buf, kUpdateLineCap, "Restarting to finish..."); return;
    case State::Error:   // the cause (lastError) stays in the log and on /api/state (copy pass of 15 Dec 2026)
      // A failed install is not retried by itself; a failed check runs again with the daily check.
      std::snprintf(buf, kUpdateLineCap, "%s",
                    installFailed ? "The update didn't install. (ref U07)"
                                  : "Check failed. It tries again later. (ref U04)");
      return;
    case State::Unsupported:   std::snprintf(buf, kUpdateLineCap, "Update by USB: docs.cumulo-nimbus.ai/flash"); return;
  }
}

const char* checkRefusalCopy(const char* why) {
  static constexpr char kCouldNot[] = "Couldn't check right now. Try again. (ref U01)";
  if (!why) return kCouldNot;
  if (!std::strcmp(why, "no-wifi"))     return "Not on Wi-Fi. Connect it and try again.";
  if (!std::strcmp(why, "low-heap"))    return "The device is busy. Try again later. (ref U02)";
  if (!std::strcmp(why, "unsupported")) return "Update by USB: docs.cumulo-nimbus.ai/flash";
  if (!std::strcmp(why, "busy") || !std::strcmp(why, "in-progress"))
    return "An update is running. Try again when it's done.";
  return kCouldNot;
}

namespace {
// One row per refusal code: the /update answer (names the command) and the screen and page answer.
struct InstallRefusal { const char* code; const char* chat; const char* here; };
constexpr InstallRefusal kInstallRefusals[] = {
    {"no-wifi", "The device isn't on Wi-Fi. Connect it and try again.", nullptr},
    {"unsupported", "This device can't update over Wi-Fi. Connect it to a computer with a USB cable and open docs.cumulo-nimbus.ai/flash in Chrome or Edge. That install starts the device's settings over.", nullptr},
    // "busy": the one claim an install and a check share (requestInstall's g_taskRunning).
    {"busy", "The device is already checking or installing an update. Try again in a minute.", nullptr},
    {"low-heap", "The device is too busy to update right now. Try again in a few minutes. (ref U02)", nullptr},
    {"not-newer", "You're already on the latest version.", nullptr},
    {"not-available", "No update is waiting. Send /update again to check for one.",
     "No update is waiting. Check for updates first."},
    {"min-version", "This update can't install over Wi-Fi on this version. Connect it to a computer with a USB cable and open docs.cumulo-nimbus.ai/flash in Chrome or Edge. That install starts the device's settings over.", nullptr},
};
// "need-power": the automatic install runs only with auto-update on (store default off), so only then
// does the line say it installs by itself (review copyc2-1).
const char* needPowerCopy(bool chat, bool autoUpdate) {
  if (autoUpdate)
    return chat ? "Battery is low. Plug the device in, then send /update again. It also installs on its own once "
                  "it's plugged in."
                : "Battery is low. Plug the device in, then try Install again. It also installs on its own once "
                  "it's plugged in.";
  return chat ? "Battery is low. Plug the device in, then send /update again."
              : "Battery is low. Plug the device in, then try Install again.";
}
}  // namespace

size_t minVersionNotice(char* buf, size_t cap, const char* version) {
  const int n = snprintf(buf, cap, "Version %s is ready. %s", version ? version : "",
                         installRefusalCopy("min-version", /*chat=*/true, false));
  if (n < 0 || (size_t)n >= cap) {
    if (cap) buf[0] = '\0';
    return 0;
  }
  return (size_t)n;
}

const char* installRefusalCopy(const char* why, bool chat, bool autoUpdate) {
  if (why && !std::strcmp(why, "need-power")) return needPowerCopy(chat, autoUpdate);
  for (const InstallRefusal& r : kInstallRefusals)
    if (why && !std::strcmp(why, r.code)) return chat || !r.here ? r.chat : r.here;
  return chat ? "Couldn't start the update. Send /update again in a few minutes. (ref U03)"
              : "Couldn't start the update. Try again in a few minutes. (ref U03)";
}

bool lastResultStale(const char* lastResult, const char* runningVersion) {
  if (!lastResult || !lastResult[0]) return false;   // nothing to clear
  // Only a SUCCESSFUL-INSTALL record ("ok <version>") claims the device is
  // running that version. rollback / "dryrun ok" / failed-install / mid-operation
  // records intentionally name a PREVIOUS or CANDIDATE version while the device
  // correctly runs a different image, so they must be kept (a cross-release
  // rollback writes "rollback <newVersion>" then boots the OLD image - clearing
  // it would erase the very outcome the owner needs to see). So staleness applies
  // ONLY to "ok <version>" whose version is not the one now running.
  if (std::strncmp(lastResult, "ok ", 3) != 0) return false;
  const char* tok = lastResult + 3;                   // the version after "ok "
  int a, b, c;
  if (!parseVersion(tok, a, b, c)) return false;      // malformed -> leave it
  return compareVersions(tok, runningVersion) != 0;   // claims a different image
}

bool newVersionRuns(const char* lastResult, const char* runningVersion, const char* state) {
  static const char kInstalling[] = "installing ";
  if (!lastResult || !runningVersion || std::strncmp(lastResult, kInstalling, sizeof(kInstalling) - 1) != 0) return false;
  const char* what = lastResult + sizeof(kInstalling) - 1;
  if (std::strcmp(what, "usb") == 0) {
    for (State s : {State::Downloading, State::Verifying, State::ReadyToReboot})
      if (state && std::strcmp(state, stateStr(s)) == 0) return false;
    return true;
  }
  const auto bare = [](const char* v) { return *v == 'v' ? v + 1 : v; };
  return *bare(what) && std::strcmp(bare(what), bare(runningVersion)) == 0;
}

bool isSimResult(const char* lastResult) {
  if (!lastResult || !lastResult[0]) return false;
  return std::strncmp(lastResult, kSimResultPrefix,
                      std::strlen(kSimResultPrefix)) == 0;
}

UpdateView updateView(State s, int pct, const char* latest, const char* err,
                      const char* fwVersion, bool installFailed) {
  UpdateView v;
  v.busy = updateBusy(s);
  v.showInstall = (s == State::Available);
  v.pct = (s == State::Downloading) ? pct : -1;
  const char* lat = (latest && latest[0]) ? latest : "a new version";
  const char* fw  = (fwVersion && fwVersion[0]) ? fwVersion : "this version";
  (void)err;   // the cause is the log's and /api/state's, not the person's line
  updateLine(v.line, s, lat, fw, pct, installFailed);
  return v;
}

}  // namespace ota
}  // namespace nimbus
