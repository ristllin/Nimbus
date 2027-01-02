#pragma once
#include <ArduinoJson.h>
#include <sys/stat.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <ctime>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include "nimbus/orch/ability_route.h"   // abilityTold (E2-DAY1)
#include "nimbus/orch/caps.h"
#include "nimbus/orch/day_start.h"   // RB-REC5: the day start setting (device parity)
#include "nimbus/orch/provider_slots.h"
#include "nimbus/orch/tx/budget.h"   // lane E2-Z9 (G12): engine 2's own settings
#include "posix_fs.h"

// hosted_settings - the owner's settings on a hosted instance (CUM-543), and the
// rule that every field the web app posts is either APPLIED or REFUSED.
//
// Before this, POST /api/orch and POST /api/config answered {"ok":true} for
// every field and stored nothing but keys and models, so the page said "Saved"
// over a dropped write (primary provider, fallback orders, directive, time zone,
// Clear Conversation). The settings a hosted assistant honors now persist on the
// instance volume (<data>/mem/settings.json, the device's NVS role) and take effect
// on the next turn; every other field answers 400 "Not available on a hosted
// Nimbus: <field>", and a device knob posted at its hosted value (the page's Save
// Changes always posts the whole form) is a no-op, never a refusal.
namespace nimbusd {

// The settings a hosted instance applies. Empty strings mean "the default": no
// pinned head, the shipped directive; devTz "" is the operator's TZ, else UTC.
struct HostedSettings {
  std::string orchHost;    // device orchHost ("" = first keyed provider in provPrio)
  std::string provPrio;    // device provPrio (head failover order)
  std::string subPrio;     // device subPrio ("" = same as provPrio)
  std::string devTz;       // POSIX TZ or zoneinfo name ("" = UTC)
  std::string dayStarts;   // device day_starts, "HH:MM" ("" or invalid = 04:00, orch/day_start.h)
  std::string quietEnd;    // E2-SAY1: when quiet hours end, "HH:MM" ("" = 09:00; the device keeps /data/quiet_end)
  std::string directive;   // device sysPrompt ("" = the shipped default)
  std::string devName;     // the instance's display name
  std::string welcome;     // lane E2-PHN1: the page's first-run card: examples sent (s, p, d) and closed (x)
  bool toolLoop = true;    // device orchLoop
  bool trace = true;       // device orchTrace: the tool and turn rows the chat discloses
  // Lane E2-Z9 (G12): engine 2's settings (recent part, summary budget, max rounds, hard time limit), stored
  // under their field names (tx::kSetting*), read through tx::clampSettings; unset reads as the defaults.
  nimbus::orch::tx::EngineSettings e2;
  // Lane E2-HST1 (design v6.5.0 B5): who does an ability and which are off, one number (nimbus/orch/ability_route.h;
  // 0 = everything automatic and on), and the voice choices under the device's names.
  uint32_t abil = 0;
  std::string sttProv, ttsProv, ttsVoice;
  // Lane E2-DAY1: spoken replies, when the person asks for one. `ttsAuto`: nobody chose yet, so they are open while a Cumulo
  // key is there (spoken); a choice on the page or by /voice clears it. `voiceAll`: every reply is spoken too (/voice on).
  bool ttsOn = false, ttsAuto = true, voiceAll = false;
  bool spoken(bool cumuloKey) const { return ttsOn || (ttsAuto && cumuloKey); }
  void chooseSpoken(bool on) { ttsOn = on, ttsAuto = false, voiceAll = voiceAll && on; }
  // The prices were told, and no Telegram chat of the owner's has them yet: there was none, or the message did not go out.
  // Told there too, once it can be.
  bool toldOnPageOnly = false;
  // Lane E2-HAB1: code in Cumulo's sandbox (hosted_can.h): the owner's switch, and the credits he was last told for a run.
  bool codeOn = true;
  int codeTold = -1;
  // Lane E2-CURC: what he was told of his services (NimbusdRig::appLines_): ",github,notion!,", "!" for one routines only read in.
  std::string appsTold;
};

// Thread-safe, durable store: the HTTP thread reads for GET /api/state and
// /api/orch and applies /api/config writes, the engine thread applies /api/orch
// writes and reads per turn, so every accessor copies.
class SettingsStore {
 public:
  void init(const std::string& path, const HostedSettings& defaults) {
    std::lock_guard<std::mutex> lk(mu_);
    path_ = path;
    s_ = defaults;
    std::string blob;
    JsonDocument d;
    if (!fsutil::readFile(path_, blob) || deserializeJson(d, blob) || !d.is<JsonObject>()) return;
    addWhatWasLost(d);
    readStr(d, "orchHost", s_.orchHost);
    readStr(d, "provPrio", s_.provPrio);
    readStr(d, "subPrio", s_.subPrio);
    readStr(d, "devTz", s_.devTz);
    readStr(d, nimbus::orch::day::kSettingKey, s_.dayStarts);
    readStr(d, "quiet_end", s_.quietEnd);
    readStr(d, "directive", s_.directive);
    readStr(d, "devName", s_.devName);
    readStr(d, "welcome", s_.welcome);
    if (d["toolLoop"].is<bool>()) s_.toolLoop = d["toolLoop"].as<bool>();
    if (d["trace"].is<bool>()) s_.trace = d["trace"].as<bool>();
    namespace tx = nimbus::orch::tx;
    if (d[tx::kSettingRecentTokens].is<uint32_t>()) s_.e2.recentTokens = d[tx::kSettingRecentTokens].as<uint32_t>();
    if (d[tx::kSettingSummaryTokens].is<uint32_t>()) s_.e2.summaryTokens = d[tx::kSettingSummaryTokens].as<uint32_t>();
    if (d[tx::kSettingMaxRounds].is<uint16_t>()) s_.e2.maxRounds = d[tx::kSettingMaxRounds].as<uint16_t>();
    if (d[tx::kSettingHardTimeS].is<uint32_t>()) s_.e2.hardTimeS = d[tx::kSettingHardTimeS].as<uint32_t>();
    if (d[tx::kSettingCacheMin].is<uint16_t>()) s_.e2.cacheMin = d[tx::kSettingCacheMin].as<uint16_t>();   // E2-CCH1
    s_.e2 = tx::clampSettings(s_.e2);
    if (d["abil"].is<uint32_t>()) s_.abil = d["abil"].as<uint32_t>();   // E2-HST1
    readStr(d, "sttProv", s_.sttProv);
    readStr(d, "ttsProv", s_.ttsProv);
    readStr(d, "ttsVoice", s_.ttsVoice);
    readSpoken(d);
    s_.toldOnPageOnly = d["toldOnPageOnly"] | s_.toldOnPageOnly;
    s_.codeOn = d["codeOn"] | s_.codeOn;
    s_.codeTold = d["codeTold"] | s_.codeTold;
    readStr(d, "appsTold", s_.appsTold);
  }
  HostedSettings get() const {
    std::lock_guard<std::mutex> lk(mu_);
    return s_;
  }
  // Apply a mutation only if it persists (atomic tmp->rename): a failed write
  // leaves the live settings untouched, so a refusal never hides a half-applied
  // change and a success is always on disk. `fn` only assigns fields.
  bool update(const std::function<void(HostedSettings&)>& fn) {
    std::lock_guard<std::mutex> lk(mu_);
    HostedSettings next = s_;
    fn(next);
    JsonDocument d;
    d["orchHost"] = next.orchHost;
    d["provPrio"] = next.provPrio;
    d["subPrio"] = next.subPrio;
    d["devTz"] = next.devTz;
    d[nimbus::orch::day::kSettingKey] = next.dayStarts;
    d["quiet_end"] = next.quietEnd;
    d["directive"] = next.directive;
    d["devName"] = next.devName;
    if (!next.welcome.empty()) d["welcome"] = next.welcome;
    d["toolLoop"] = next.toolLoop;
    d["trace"] = next.trace;
    writeE2(d, next.e2);
    writeAbilities(d, next);
    if (!next.appsTold.empty()) d["appsTold"] = next.appsTold;
    std::string out;
    serializeJson(d, out);
    if (!fsutil::writeFileAtomic(path_, out)) return false;
    (void)fsutil::writeFileAtomic(copyPath(), out);
    s_ = std::move(next);
    return true;
  }

 private:
  // Lane E2-CURC: an instance can go back to an earlier release for some days. Every release writes the whole file, and an
  // earlier one leaves out what it does not know: the owner's own choices here ("no code runs") and what he was told already.
  // So every save leaves a copy beside it, and a file without "quiet_end", which this release always writes, gets from that
  // copy what it lacks. What the earlier release did write stands.
  std::string copyPath() const { return path_ + ".own"; }
  void addWhatWasLost(JsonDocument& d) const {
    std::string blob;
    JsonDocument own;
    if (!d["quiet_end"].isNull() || !fsutil::readFile(copyPath(), blob) || deserializeJson(own, blob)) return;
    for (JsonPairConst kv : own.as<JsonObjectConst>())
      if (d[kv.key()].isNull()) d[kv.key()] = kv.value();
  }
  // Only a figure the owner moved off its default is written, so an instance that never set one (every engine-1
  // instance) keeps its settings file as it was.
  static void writeE2(JsonDocument& d, const nimbus::orch::tx::EngineSettings& e) {
    namespace tx = nimbus::orch::tx;
    const tx::EngineSettings def;
    if (e.recentTokens != def.recentTokens) d[tx::kSettingRecentTokens] = e.recentTokens;
    if (e.summaryTokens != def.summaryTokens) d[tx::kSettingSummaryTokens] = e.summaryTokens;
    if (e.maxRounds != def.maxRounds) d[tx::kSettingMaxRounds] = e.maxRounds;
    if (e.hardTimeS != def.hardTimeS) d[tx::kSettingHardTimeS] = e.hardTimeS;
    if (e.cacheMin != def.cacheMin) d[tx::kSettingCacheMin] = e.cacheMin;   // E2-CCH1: only 1 hour is written
  }
  // Lane E2-HST1: only what the owner chose or was told, for the same reason.
  static void writeAbilities(JsonDocument& d, const HostedSettings& s) {
    if (s.abil) d["abil"] = s.abil;
    if (!s.sttProv.empty()) d["sttProv"] = s.sttProv;
    if (!s.ttsProv.empty()) d["ttsProv"] = s.ttsProv;
    if (!s.ttsVoice.empty()) d["ttsVoice"] = s.ttsVoice;
    const bool open = s.ttsAuto && !s.ttsOn;
    if (!open) d["ttsOn"] = s.ttsOn;
    else if (nimbus::orch::abilityTold(s.abil, nimbus::orch::Ability::VoiceOut)) d["ttsOn"] = kNotChosen;   // readSpoken
    if (s.voiceAll) d["voiceAll"] = true;
    if (s.toldOnPageOnly) d["toldOnPageOnly"] = true;
    if (!s.codeOn) d["codeOn"] = false;
    if (s.codeTold >= 0) d["codeTold"] = s.codeTold;
  }
  static constexpr char kNotChosen[] = "auto";
  // The releases before this one wrote only "on". Where they told the price of spoken replies, these had been on (or a voice
  // was picked) and are off now by choice; else nobody ever decided. kNotChosen: told, and nobody decided (to those releases
  // a word there is off).
  void readSpoken(const JsonDocument& d) {
    const bool chosen = d["ttsOn"].is<bool>();
    const bool wasOff = d["ttsOn"].isNull() && nimbus::orch::abilityTold(s_.abil, nimbus::orch::Ability::VoiceOut);
    if (chosen || wasOff) s_.chooseSpoken(d["ttsOn"] | false);
    s_.voiceAll = s_.ttsOn && (d["voiceAll"] | false);
  }
  static void readStr(const JsonDocument& d, const char* k, std::string& out) {
    if (d[k].is<const char*>()) out = d[k].as<const char*>();
  }
  mutable std::mutex mu_;
  std::string path_;
  HostedSettings s_;
};

namespace hosted {

// The refusal every unsupported field gets (TASK contract, exact copy).
inline std::string notAvailable(const std::string& field) {
  return "Not available on a hosted Nimbus: " + field;
}

inline std::string trim(std::string s) {
  while (!s.empty() && isspace((unsigned char)s.back())) s.pop_back();
  size_t b = 0;
  while (b < s.size() && isspace((unsigned char)s[b])) b++;
  return s.substr(b);
}

// A head pin: "" (automatic) or a provider this instance can run.
inline bool validHost(const std::string& h) {
  return h.empty() || nimbus::orch::isProviderSlug(h.c_str());
}

// A provider order: only known slugs, each once, in the order given ("" when
// nothing valid survives - the caller refuses it rather than store an empty order).
inline std::string sanitizePriority(const std::string& csv) {
  std::string out;
  std::vector<std::string> seen;
  size_t start = 0;
  while (start <= csv.size()) {
    size_t comma = csv.find(',', start);
    if (comma == std::string::npos) comma = csv.size();
    const std::string t = trim(csv.substr(start, comma - start));
    const bool dup = std::find(seen.begin(), seen.end(), t) != seen.end();
    if (!t.empty() && !dup && nimbus::orch::isProviderSlug(t.c_str())) {
      seen.push_back(t);
      out += (out.empty() ? "" : ",") + t;
    }
    start = comma + 1;
  }
  return out;
}

// POSIX TZ grammar (std offset [dst [offset] [,rule,rule]]), checked loosely but
// completely enough that a typo is refused instead of silently running as UTC. A
// zone name is 3 to kTzNameMax characters (real abbreviations are at most 6), so
// the clock line that prints it (localTime) always has room for it.
constexpr size_t kTzNameMax = 16;
inline bool tzNameFits(size_t n) { return n >= 3 && n <= kTzNameMax; }
inline bool posixName(const std::string& s, size_t& i) {
  if (i < s.size() && s[i] == '<') {
    const size_t close = s.find('>', i);
    if (close == std::string::npos || !tzNameFits(close - i - 1)) return false;
    i = close + 1;
    return true;
  }
  const size_t b = i;
  while (i < s.size() && isalpha((unsigned char)s[i])) i++;
  return tzNameFits(i - b);
}
inline bool posixOffset(const std::string& s, size_t& i) {
  if (i < s.size() && (s[i] == '+' || s[i] == '-')) i++;
  const size_t b = i;
  while (i < s.size() && (isdigit((unsigned char)s[i]) || s[i] == ':')) i++;
  return i > b && isdigit((unsigned char)s[b]);
}
inline bool posixRule(const std::string& r) {
  if (r.empty()) return false;
  for (char ch : r)
    if (!isdigit((unsigned char)ch) && ch != 'M' && ch != 'J' && ch != '.' && ch != '/' && ch != ':' &&
        ch != '+' && ch != '-')
      return false;
  return true;
}
inline bool validPosixTz(const std::string& s) {
  size_t i = 0;
  if (!posixName(s, i) || !posixOffset(s, i)) return false;
  if (i == s.size()) return true;
  if (s[i] != ',') {
    if (!posixName(s, i)) return false;
    if (i < s.size() && s[i] != ',' && !posixOffset(s, i)) return false;
  }
  if (i == s.size()) return true;
  if (s[i] != ',') return false;
  const size_t c2 = s.find(',', i + 1);
  return c2 != std::string::npos && posixRule(s.substr(i + 1, c2 - i - 1)) && posixRule(s.substr(c2 + 1));
}
// A zoneinfo name (Europe/London, UTC) that this host's tz database carries.
inline bool knownZone(const std::string& s, const std::string& zoneDir = "/usr/share/zoneinfo") {
  if (s.empty() || s.find("..") != std::string::npos || s[0] == '/') return false;
  for (char ch : s)
    if (!isalnum((unsigned char)ch) && ch != '/' && ch != '_' && ch != '-' && ch != '+') return false;
  struct stat st;
  return ::stat((zoneDir + "/" + s).c_str(), &st) == 0 && S_ISREG(st.st_mode);
}
inline bool validTz(const std::string& s) {
  if (s.empty()) return true;   // blank = UTC
  if (s.size() > 48) return false;
  return knownZone(s) || validPosixTz(s);
}

// The process time zone is global state (TZ + tzset). Every local-time read the
// daemon makes and every change go through this one lock, so a change never races
// a strftime here. Other threads still call getenv() for OTHER variables (Config,
// libcurl): POSIX calls setenv/getenv racy, so TZ is put in the environment before
// any thread starts (NimbusdRig's constructor) and a later setenv only replaces
// that existing entry - glibc swaps one pointer and never frees the old string, so
// a concurrent getenv reads either value, never freed memory. A change is a rare
// owner action (Settings > Time zone).
inline std::mutex& tzMutex() {
  static std::mutex m;
  return m;
}
inline void applyTz(const std::string& tz) {
  std::lock_guard<std::mutex> lk(tzMutex());
  setenv("TZ", tz.empty() ? "UTC0" : tz.c_str(), 1);
  tzset();
}
// `fmt` rendered in the process zone. When the text does not fit, strftime
// returns 0 and leaves the buffer's contents indeterminate, and the operator's TZ
// is not length-checked like the owner's, so a zone name too long for the line
// renders the time in UTC instead ("" only if even that cannot fit): the string is
// always built from the length strftime returned, never from the raw buffer.
inline std::string localTime(time_t t, const char* fmt) {
  std::lock_guard<std::mutex> lk(tzMutex());
  struct tm lt{};
  localtime_r(&t, &lt);
  char buf[128];
  size_t n = strftime(buf, sizeof buf, fmt, &lt);
  if (n == 0) {
    gmtime_r(&t, &lt);
    n = strftime(buf, sizeof buf, fmt, &lt);
  }
  return std::string(buf, n);
}

// ---- the /api/orch field policy -------------------------------------------
// Device knobs the hosted page shows: GET /api/orch reports these hosted values,
// so the page's Save Changes (which posts the whole form) round-trips them as a
// no-op; any other value is refused with the field name. A blank number or text
// knob is "unchanged" (the form before the first load fills it), and capProbe
// reads "passive" - what a hosted instance does: it marks a key verified when a
// turn on it answers. Values match the page's own defaults where possible.
struct FixedKnob {
  const char* field;
  const char* value;
  bool boolean;
};
inline const std::vector<FixedKnob>& fixedKnobs() {
  static const std::vector<FixedKnob> k = {
      {"midFail", "0", true},       {"codeSbx", "0", true},
      {"tlsVerify", "1", true},     {"loopRounds", "12", false}, {"loopDeadline", "600", false},
      {"compactKB", "48", false},    {"tlsSlots", "1", false},   {"capProbe", "1", false},
      {"capProbeH", "24", false},   {"custBase", "", false},    {"custModel", "", false},
      {"custConv", "openai", false},
  };
  return k;
}
// Secret fields whose EMPTY value means "keep what is set" (the page posts them
// blank on every Save Changes); a non-empty value would set something a hosted
// instance does not store from the page.
inline bool keepIfEmptyField(const std::string& f) {
  return f == "custKey" || f == "tgToken" || f == "clr_custKey" || f == "clr_tgToken";
}
// Secret fields a hosted instance takes only from the portal (VNSELF): the owner
// sets, replaces and removes the bot token in the portal's settings for the
// instance, so a non-empty value posted here is refused with plain copy that names
// no internal field and points at the portal instead.
inline bool portalOnlySecretField(const std::string& f) {
  return f == "tgToken" || f == "clr_tgToken";
}
// The refusal copy for one refused field: portal-only secrets get the plain portal
// pointer (never the internal field name); every other field is named as before.
inline std::string orchRefusal(const std::string& field, const std::string& value) {
  if (portalOnlySecretField(field) && !value.empty())
    return "The Telegram bot token is set in the portal's settings for this instance, not here.";
  return notAvailable(field);
}
inline std::string normBool(const std::string& v) {
  return (v == "1" || v == "true" || v == "on") ? "1" : "0";
}

enum class Verdict { Apply, NoOp, Refuse };

// The fields POST /api/orch applies on a hosted instance: the canonical key
// fields, the per-provider head and sub-agent model picks, routing, the directive,
// the tool loop, the Telegram allowlist and the conversation/memory clears.
inline bool appliedOrchField(const std::string& f) {
  static const char* kApplied[] = {"orchHost", "provPrio", "subPrio", "sysPrompt", "clearConv",
                                   "clearMem", "convReset", "orchLoop", "orchTrace", "tgAllow",
                                   "spendCeil",    // lane DEF: the monthly spend ceiling
                                   "tavKey", "clr_tavKey",    // the web search key
                                   "codeOn",                  // E2-HAB1: code in Cumulo's sandbox
                                   // lane E2-Z9 (G12): engine 2's own settings
                                   nimbus::orch::tx::kSettingRecentTokens, nimbus::orch::tx::kSettingSummaryTokens,
                                   nimbus::orch::tx::kSettingMaxRounds, nimbus::orch::tx::kSettingHardTimeS,
                                   nimbus::orch::tx::kSettingCacheMin};   // E2-CCH1
  for (const char* a : kApplied)
    if (f == a) return true;
  for (const auto& slot : nimbus::orch::kProviderSlots) {
    const std::string slug = slot.slug;
    for (const std::string& n : {std::string(slot.keyField), "orchM_" + slug, "subM_" + slug})
      if (f == n || f == "clr_" + n) return true;
  }
  return false;
}

// What POST /api/orch does with one posted field: the applied set applies; the
// knob and keep-if-empty tables decide the no-ops; everything else is refused.
inline Verdict orchFieldVerdict(const std::string& field, const std::string& value) {
  if (field == "t" || field == "token") return Verdict::NoOp;   // auth, not a setting
  if (appliedOrchField(field)) return Verdict::Apply;
  for (const auto& k : fixedKnobs()) {
    if (field != k.field) continue;
    if (!k.boolean && value.empty()) return Verdict::NoOp;   // blank = unchanged
    const std::string v = k.boolean ? normBool(value) : value;
    return v == k.value ? Verdict::NoOp : Verdict::Refuse;
  }
  if (keepIfEmptyField(field)) return value.empty() ? Verdict::NoOp : Verdict::Refuse;
  return Verdict::Refuse;
}

// What POST /api/config does with one posted field: the name, the time zone and the day
// start apply, "Sync now" is a no-op (the host clock is always synced), the rest are
// device-only (mode, battery, display, onboarding...).
inline Verdict configFieldVerdict(const std::string& field) {
  if (field == "devName" || field == "devTz" || field == "welcome" || field == nimbus::orch::day::kSettingKey)
    return Verdict::Apply;
  if (field == "clockSync" || field == "t" || field == "token") return Verdict::NoOp;
  return Verdict::Refuse;
}

// The first-run card's marks: up to four of s, p, d (an example sent) and x (closed).
inline bool validWelcome(const std::string& w) { return w.size() <= 4 && w.find_first_not_of("spdx") == std::string::npos; }

// A display name: 1-32 printable characters.
inline bool validName(const std::string& n) {
  if (n.empty() || n.size() > 32) return false;
  for (unsigned char ch : n)
    if (ch < 0x20 || ch == 0x7f) return false;
  return true;
}

}  // namespace hosted
}  // namespace nimbusd
