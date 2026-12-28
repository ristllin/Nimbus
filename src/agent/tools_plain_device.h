#pragma once
// tools_plain_device.h - engine 2's device, people, models and docs groups behind more (lane
// E2-P-TOOLS, CUM-1003). Engine 1's handlers are bound as they are: each registers under its
// engine-1 registry name (device.status, tenant.set_role, ...; the model spells them with '_'),
// so the shared taint, action-rule, admin-only and group tables apply unchanged, with the
// engine-2 declaration of the same name (plain/texts.h kBehindMore). device_control runs the
// shared applier (nimbus/harness/device_apply.h); a restart or a head switch it accepts is asked
// of the turn as a deferred effect (plain/turn.h deferredCode) and runs once the reply is sent.
//
// This header is portable (test_plain_device_tools registers it over fakes); the device's
// handlers and deps are bound in tools_plain_device.cpp.
#include <ArduinoJson.h>

#include <cstring>
#include <functional>
#include <string>
#include <utility>

#include "nimbus/harness/device_apply.h"
#include "nimbus/harness/plain/arg_types.h"   // argTypeText - a non-object action (E2-OWN1)
#include "tools_plain_lights.h"                 // lightUnread, lightApplied - led and lights as written (E2-OWN1)
#include "nimbus/harness/output_caps.h"     // modelFitNote - a head unfit for daily use (G86)
#include "nimbus/harness/plain/request.h"   // toolDecl, declSchema
#include "nimbus/harness/plain/texts.h"     // tool_results::kControl*
#include "nimbus/harness/plain/turn.h"      // Deferred, deferredCode
#include "nimbus/orch/action_rules.h"       // actionRefusal, actionCaller
#include "nimbus/ota/ota_logic.h"           // newVersionRuns
#include "nimbus/orch/budget_command.h"    // kSpendFigureKeys, spendChangeNeedsConfirm (E2-SPD1)
#include "nimbus/orch/settings_table.h"    // the classed settings (E2-SET1)
#include "nimbus/orch/tool_registry.h"

namespace nimbus {
namespace orch {
struct ModelsToolHandlers;
}  // namespace orch
}  // namespace nimbus

namespace agent {

// The engine-1 handlers this file binds, defined where engine 1 registers them.
namespace tools {
namespace bound {   // src/main.cpp
nimbus::orch::ToolResult deviceStatus(ArduinoJson::JsonObjectConst a, const nimbus::orch::Principal& who);
nimbus::orch::ToolResult otaStatus(ArduinoJson::JsonObjectConst a, const nimbus::orch::Principal& who);
nimbus::orch::ToolResult selfTest(ArduinoJson::JsonObjectConst a, const nimbus::orch::Principal& who);
}  // namespace bound

// The device's registrations (tools_plain_device.cpp): the groups from registerMemoryFamilies,
// models.list from registerModelsFamily (tools_plain.cpp, one line each).
void registerPlainDevice(nimbus::orch::ToolRegistry& reg);
void registerPlainModels(nimbus::orch::ToolRegistry& reg, const nimbus::orch::ModelsToolHandlers& h);
// A head switch device_control deferred ("provider/model"), after the turn: the head setting is
// written by engine 1's executor. False for an argument of another shape or a refused write.
bool switchHead(const std::string& providerModel);
}  // namespace tools
namespace memory {
namespace bound {   // src/agent/memory_subsystem.cpp
nimbus::orch::ToolResult docsList(ArduinoJson::JsonObjectConst a, const nimbus::orch::Principal& who);
nimbus::orch::ToolResult docsSearch(ArduinoJson::JsonObjectConst a, const nimbus::orch::Principal& who);
nimbus::orch::ToolResult docsRead(ArduinoJson::JsonObjectConst a, const nimbus::orch::Principal& who);
nimbus::orch::ToolResult systemHealth(ArduinoJson::JsonObjectConst a, const nimbus::orch::Principal& who);
nimbus::orch::ToolResult tenantList(ArduinoJson::JsonObjectConst a, const nimbus::orch::Principal& who);
nimbus::orch::ToolResult tenantSetRole(ArduinoJson::JsonObjectConst a, const nimbus::orch::Principal& who);
nimbus::orch::ToolResult tenantSetQuota(ArduinoJson::JsonObjectConst a, const nimbus::orch::Principal& who);
}  // namespace bound
}  // namespace memory

namespace plaindevice {

using Handler = nimbus::orch::ToolHandler;

// The handlers of the bound groups; an empty one leaves its tool unregistered.
struct Handlers {
  Handler status, log, ota, selftest, health;
  Handler docsList, docsSearch, docsRead;
  Handler tenantList, tenantSetRole, tenantSetQuota;
  Handler modelsList;
};

// Lane E2-SPD1: the spending figures device_control takes (nimbus/orch/budget_command.h kSpendFigureKeys, USD cents;
// the web page's fields and setters): a warning, and a cap set where there was none or lowered, apply at once; a
// cap's raise or removal is the owner's /budget proposal, applied only by his typed confirm.
struct SpendControl {   // plain functions: no copy, nothing allocated
  uint64_t (*current)(int figure) = nullptr;                  // micro-USD; spendCeil: the cap in force (0 = off)
  bool (*set)(int figure, uint64_t micro) = nullptr;          // false: not stored
  bool (*allowed)(const std::string& chat) = nullptr;         // a chat that may change money settings now
  // A cap's raise or removal (`day`: the daily cap): the device sends the owner its proposal; whether it went.
  bool (*propose)(const std::string& chat, bool day, uint64_t micro) = nullptr;
  // A figure applied at once: the change record and one device line to the owner (`what`: the record's words).
  void (*applied)(const std::string& chat, const std::string& what) = nullptr;
};

// Lane E2-SET1: the settings table's writer (src/agent/settings_apply.cpp: the web page's store setters) and the
// device's facts. Unset (writer.set null): a config action takes engine 1's shared applier.
struct SettingsControl {   // plain functions: no copy, nothing allocated
  nimbus::orch::settings::Writer writer;
  bool (*spoken)(const std::string& chat) = nullptr;   // the turn's message was spoken (a voice note, hold-to-talk)
  // A You-confirm change: the device sends the owner its own proposal (E2-SPD1's /budget window); whether it went.
  bool (*propose)(const std::string& chat, const std::string& key, const std::string& value) = nullptr;
  // A change applied: the change record and one device line to the owner (E2-SPD1's noteAssistantChange).
  void (*applied)(const std::string& chat, const std::string& what) = nullptr;
  bool (*outside)() = nullptr;   // the turn read outside content (plain::dispatchTainted): Your-message keys refuse
};

// What device_control reads at call time: the turn's unattended flag and chat, and the executors.
struct ControlDeps {
  std::function<bool()> unattended;
  std::function<std::string()> chat;
  std::function<DeviceApplyDeps()> apply;
  // E2-OWN1: where a light shows now (the board table's LED ring, the drawn ring while the screen is up, or neither)
  // and the owner's brightness override (the shown brightness is capped without it). Unset: an LED ring, capped.
  std::function<LightPlace()> lightPlace;
  std::function<bool()> brightOvr;
  uint32_t (*lightHoldMs)() = nullptr;   // E2-SAY1: how long a led pattern holds (Param::AttnHoldMs in force)
  SpendControl spend;   // E2-SPD1 (unset: the figures are not keys of this device)
  SettingsControl settings;   // E2-SET1
};

// `name` with its engine-2 declaration over `h`; false when either is missing.
inline bool bindDeclared(nimbus::orch::ToolRegistry& reg, const char* name, Handler h) {
  const auto* d = plain::toolDecl(name);
  if (!d || !h) return false;
  reg.add(d->name, d->description, std::move(h), plain::declSchema(*d, false));
  return true;
}

// The keys device_control's action takes: its declaration's own words for the action argument
// (texts.h kBehindMore), so an unknown key's answer names them (E2-BFIX4, bench 24 Nov: Haiku
// sent {"speaker_volume":1} and read "applied: unsupported").
inline constexpr char kControlName[] = "device.control";
inline std::string controlKeys() {
  const auto* d = plain::toolDecl(kControlName);
  ArduinoJson::JsonDocument s;
  if (!d || deserializeJson(s, d->schema)) return std::string();
  return s["properties"]["action"]["description"] | "";
}

// E2-CFIX2 (bench 24 Nov): a config object as its knobs read it. {"key":K,"value":V} names the knob K (the field
// "key" alone reads as a credential and refuses the action), and "volume" is the speaker volume, sfxVol, the
// knob engine 1's own volume command sets (test_console "volume", the menu's Volume row).
inline constexpr char kKnobKey[] = "key", kKnobValue[] = "value", kVolume[] = "volume", kSfxVol[] = "sfxVol",
                      kConfig[] = "config";
inline void knobForm(ArduinoJson::JsonObject o) {
  if (o[kKnobKey].is<const char*>() && !o[kKnobValue].isNull()) {
    const std::string k = o[kKnobKey].as<const char*>();
    ArduinoJson::JsonDocument v;
    v.set(o[kKnobValue]);
    o.remove(kKnobKey);
    o.remove(kKnobValue);
    o[k] = v.as<ArduinoJson::JsonVariantConst>();
  }
  if (!o[kVolume].isNull() && o[kSfxVol].isNull()) {
    o[kSfxVol] = o[kVolume];
    o.remove(kVolume);
  }
}

// A key no action reads, or one only the owner may set, is never "applied": the answer names what the
// tool takes (E2-BFIX4; E2-CFIX2 for the refused key, which was answered "applied: protected-BLOCKED").
inline bool keyRefused(const nimbus::orch::ValidatedAction& va) {
  return va.kind == nimbus::orch::ActionKind::Unknown || (va.kind == nimbus::orch::ActionKind::Config && !va.allowed);
}

// The keys of an allowed config action that no knob reads ("" for any other action).
inline std::string unreadKeys(const nimbus::orch::ValidatedAction& va, ArduinoJson::JsonVariantConst action) {
  return va.kind == nimbus::orch::ActionKind::Config && va.allowed ? nimbus::orch::unknownConfigKeys(action)
                                                                   : std::string();
}

// The part of the action no executor would read as written (a led or lights field, or a key no action reads),
// "" when it all reads (E2-OWN1: never coerced).
inline std::string notReadPart(ArduinoJson::JsonVariantConst action, const nimbus::orch::ValidatedAction& va) {
  const std::string coerced = lightUnread(action);
  if (!coerced.empty()) return coerced;
  return keyRefused(va) ? va.reason : std::string();
}

// A led or lights action the sink staged: its result says what it shows, not the applier's token (E2-OWN1).
inline bool stagedLight(const nimbus::orch::ValidatedAction& va, const DeviceOutcome& dev) {
  const bool light = va.kind == nimbus::orch::ActionKind::Led || va.kind == nimbus::orch::ActionKind::Lights;
  return light && (dev.summary == "led " || dev.summary == "lights ");
}

// Where a light shows, from the device's facts (an LED ring when it gives none).
inline LightPlace placeOf(const ControlDeps* facts) {
  return facts && facts->lightPlace ? facts->lightPlace() : LightPlace::LedRing;
}

// The figures a config object carries (a bit per SpendFigure).
inline unsigned spendFiguresIn(ArduinoJson::JsonObjectConst cfg) {
  unsigned bits = 0;
  for (int k = 0; k < nimbus::orch::kSpendFigureCount; ++k)
    if (!cfg[nimbus::orch::kSpendFigureKeys[k]].isNull()) bits |= 1u << k;
  return bits;
}
// One spending figure: applied at once, or (a cap raised or removed) the owner's proposal, which the device sends
// him itself. The result names the key and the amount only; the owner's words are the device's (never the model's).
inline std::string spendFigure(int k, ArduinoJson::JsonVariantConst v, const std::string& chat, const SpendControl& s) {
  namespace tr = plain::texts::tool_results;
  const std::string key = nimbus::orch::kSpendFigureKeys[k];
  if (!v.is<uint64_t>() || v.as<uint64_t>() > 10000000ULL) return tr::kControlNotApplied + key + tr::kSetCents;
  const uint64_t micro = v.as<uint64_t>() * 10000ULL;   // at most 100,000 USD (no overflow)
  const uint64_t now = s.current ? s.current(k) : 0;
  if (nimbus::orch::spendChangeNeedsConfirm(k, now, micro)) {
    const bool sent = s.propose && s.propose(chat, k == nimbus::orch::kFigDailyCap, micro);
    return tr::kControlNotApplied + key + (sent ? tr::kSpendSent : "");
  }
  const bool tooLow = nimbus::orch::spendFigureIsCap(k) && micro && micro < nimbus::orch::SpendCeiling::kMinLimitMicro;
  if (tooLow) return tr::kControlNotApplied + key + tr::kSetCents;
  if (!s.set || !s.set(k, micro)) return tr::kControlNotApplied + key + tr::kSetNotStored;
  if (s.applied && micro != now) s.applied(chat, nimbus::orch::figureChangeText(k, micro));   // a change, not a repeat
  // 0 reads as the declaration says (a warning's built-in rule, no cap), never as a $0 figure.
  return tr::kControlApplied + key + ' ' + (micro ? nimbus::orch::formatUsd(micro) : std::string(1, '0'));
}

// E2-SPD1: a config action carrying spending figures, alone (its "type" aside); each figure under its own action rule.
inline nimbus::orch::ToolResult spendControl(ArduinoJson::JsonObjectConst cfg, unsigned bits, bool typed,
                                             const nimbus::orch::ActionCaller& caller, const std::string& chat,
                                             const SpendControl& s) {
  namespace tr = plain::texts::tool_results;
  size_t n = typed ? 1 : 0;   // the typed form's own "type"
  for (unsigned b = bits; b; b &= b - 1) ++n;
  if (n != cfg.size()) return nimbus::orch::ToolResult::fail(tr::kControlNotApplied + std::string(tr::kControlKeys) + controlKeys());
  const bool allowed = s.allowed && s.allowed(chat);   // never a group, a member, a voice turn or no chat
  // E2-SML2: the reason a table key gets for the same caller (settingsctl::refusalWords); the rule below names a member's.
  const char* why = chat.empty() || chat[0] == '-' ? tr::kSetOwnerChat : tr::kSetSpoken;
  std::string out;
  for (int k = 0; k < nimbus::orch::kSpendFigureCount; ++k) {
    if (!(bits >> k & 1)) continue;
    const char* key = nimbus::orch::kSpendFigureKeys[k];
    const std::string rule = nimbus::orch::actionRefusal(nimbus::orch::configKnobKey(key), caller);
    if (!out.empty()) out += '\n';
    out += !rule.empty() ? tr::kControlNotApplied + rule
           : allowed     ? spendFigure(k, cfg[key], chat, s)
                         : std::string(tr::kControlNotApplied) + key + why;
  }
  return nimbus::orch::ToolResult::ok(out);
}

// A config object in its knobs' form (knobForm), keyed or typed (`typed`); null for any other action.
inline ArduinoJson::JsonObject configKnobForm(ArduinoJson::JsonDocument& doc, bool& typed) {
  ArduinoJson::JsonObject cfg;
  if (doc[kConfig].is<ArduinoJson::JsonObject>()) knobForm(cfg = doc[kConfig].as<ArduinoJson::JsonObject>());
  else if ((typed = doc["type"] == kConfig)) knobForm(cfg = doc.as<ArduinoJson::JsonObject>());
  return cfg;
}

// E2-SPD1: the spending figures a config action carries, on a device that takes them (0: none).
inline unsigned spendFigures(const ControlDeps* facts, ArduinoJson::JsonObjectConst cfg) {
  return facts && facts->spend.set ? spendFiguresIn(cfg) : 0;   // a null object reads none
}

// ---- lane E2-SET1: every other setting through the classed table ----------------------------------------------------
namespace settingsctl {
namespace st = nimbus::orch::settings;

// The form a money text row or the end of quiet hours takes (null for any other row).
inline const char* format(const st::Row& r) {   // mrate and mrate2 are rows of their own
  namespace tr = plain::texts::tool_results;
  switch (r.check) {
    case st::Check::ProviderCents: return tr::kSetFmtCents;
    case st::Check::Rates:         return tr::kSetFmtRates;
    case st::Check::Clock:         return tr::kSetFmtQuiet;
    case st::Check::ModelRate:     return std::strcmp(r.key, "mrate2") ? tr::kSetFmtRate : tr::kSetFmtRate2;
    default:                       return nullptr;
  }
}

// The values a row takes, from the table itself: "0-100", "true or false", "dark|calm|full", "text up to 24".
inline std::string range(const st::Row& r, const std::string& key) {
  namespace tr = plain::texts::tool_results;
  if (const char* f = format(r)) return f;
  int32_t lo = 0, hi = 0;
  st::rangeOf(r, key, lo, hi);
  switch (r.kind) {
    case st::Kind::Bool:   return lo == hi ? std::string("true") : std::string(tr::kSetBool);
    case st::Kind::Choice: return st::choicesOf(r);
    case st::Kind::Text:   return tr::kSetText + std::to_string(r.max);
    default:               return std::to_string(lo) + "-" + std::to_string(hi);
  }
}

inline const char* whyWords(st::Why w) {
  namespace tr = plain::texts::tool_results;
  static const char* const kWords[] = {tr::kSetWhyKeys,     tr::kSetWhyPeople,  tr::kSetWhyDirective,
                                       tr::kSetWhyRouting,  tr::kSetWhySecurity, tr::kSetWhyModeration,
                                       tr::kSetWhyUpdates,  tr::kSetWhyErase,   tr::kSetWhyBattery,
                                       tr::kSetWhyHardware, tr::kSetWhyMode,    tr::kSetWhyNoEffect};
  return (size_t)w < sizeof(kWords) / sizeof(kWords[0]) ? kWords[(size_t)w] : tr::kSetWhyKeys;
}

// Why a key was not applied, after it: "(not a setting)", "(takes 0-100)", "(only in a message the owner writes)".
inline std::string refusalWords(const st::Step& s) {
  namespace tr = plain::texts::tool_results;
  using R = st::Refusal;
  switch (s.refusal) {
    case R::Unknown: return tr::kSetNotSetting;
    case R::Never:   return s.why == st::Why::NoPage ? std::string(tr::kSetNoPage)
                                                     : std::string(tr::kSetPageOnly) + whyWords(s.why) + ")";
    case R::Fit:
      return tr::kSetTakes + (s.fault == st::Fault::Check && !format(*s.row) ? std::string(tr::kSetValid)
                                                                                    : range(*s.row, s.key)) + ")";
    case R::Mixed:   return tr::kSetAlone;
    case R::Spoken:  return tr::kSetSpoken;
    case R::Unattended:
    case R::Outside: return tr::kSetOwnerWrites;
    default:         return tr::kSetOwnerChat;   // NotOwner, Group, NoChat
  }
}

// A value as the result names it.
inline std::string valueWords(const st::Row& r, const st::Value& v) {
  if (r.kind == st::Kind::Bool) return v.i ? "true" : "false";
  return r.kind == st::Kind::Text || r.kind == st::Kind::Choice ? v.s : std::to_string(v.i);
}

// "settings (...): sfxVol 0-100, ttsOn true or false*, ..." from the rows (their own names and ranges).
inline std::string list() {
  size_t n = 0;
  const st::Row* rows = st::rows(n);
  std::string out = plain::texts::tool_results::kSetList;
  for (size_t i = 0; i < n; ++i) {
    const st::Row& r = rows[i];
    const char* suffix = !(r.flags & st::kPrefix)      ? ""
                         : r.id == st::Id::ParamClear ? plain::texts::tool_results::kSetParamNo
                                                      : plain::texts::tool_results::kSetProvider;
    if (i) out += ", ";
    out += st::knownName(r);
    out += suffix;
    out += ' ';
    out += range(r, r.key);
    out += r.cls == st::Class::Attended ? "*" : r.cls == st::Class::Confirm ? "$" : "";
  }
  return out;
}

// One key alone: its value now and what it takes (a key not from the chat is never read).
inline nimbus::orch::ToolResult read(const std::string& key, const SettingsControl& c) {
  namespace tr = plain::texts::tool_results;
  if (key == tr::kSetListKey) return nimbus::orch::ToolResult::ok(list());
  st::Step s;
  s.key = key;
  s.row = st::find(key);
  if (!s.row) {
    s.refusal = st::never(key, s.why) ? st::Refusal::Never : st::Refusal::Unknown;
    return nimbus::orch::ToolResult::fail(tr::kControlNotApplied + key + refusalWords(s));
  }
  const std::string wkey = (s.row->flags & st::kPrefix) ? key : std::string(s.row->key);
  st::Value v;
  const auto shown = c.writer.shown ? c.writer.shown : c.writer.get;   // a param's effective value
  const bool known = shown && shown(s.row->id, wkey, v);
  std::string out = key;
  if (known) {
    out += ' ';
    out += valueWords(*s.row, v);
  }
  out += " (";
  out += range(*s.row, wkey);
  out += ')';
  return nimbus::orch::ToolResult::ok(out);
}

// One key's line: applied (told to the owner when it moved), proposed to the owner, or not applied and why.
inline std::string line(const st::Step& s, const std::string& chat, const SettingsControl& c) {
  namespace tr = plain::texts::tool_results;
  if (s.verdict == st::Verdict::Refuse) return tr::kControlNotApplied + s.key + refusalWords(s);
  if (s.verdict == st::Verdict::Propose) {
    const bool sent = c.propose && c.propose(chat, s.key, st::valueText(*s.row, s.value));
    return tr::kControlNotApplied + s.key + (sent ? tr::kSpendSent : "");
  }
  // Not stored: the device's own check in the page's words (a model its provider does not list, a voice provider with no
  // key, a price for a model the Prices table does not show; lane E2-SAY1), else the store refused it.
  if (s.outcome == st::Outcome::NotSaved)
    return tr::kControlNotApplied + s.key + (s.err.empty() ? std::string(tr::kSetNotStored) : ": " + s.err);
  // An action (a clock sync, the Tune page's revert) holds no value to change: done, never recorded or told.
  const bool action = s.row->flags & st::kAction;
  if (s.outcome == st::Outcome::Applied && c.applied && !action) c.applied(chat, st::changeRecord(*s.row, s.key, s.value));
  std::string out = tr::kControlApplied + s.key + ' ' + valueWords(*s.row, s.value);
  if ((s.row->flags & st::kRisk) && s.value.i) out += s.row->id == st::Id::SleepOvr ? tr::kSetRiskSleep : tr::kSetRiskBright;
  if (s.row->id == st::Id::DevName) out += tr::kSetRestart;
  return out;
}

// Who asks, in the table's terms (a group chat id starts with '-'; spoken: a voice note or hold-to-talk).
inline st::Caller caller(const nimbus::orch::Principal& who, bool unattended, const std::string& chat,
                         const SettingsControl& c) {
  st::Caller k;
  k.owner = nimbus::orch::actionCaller(who, unattended).owner();
  k.unattended = unattended;
  k.group = !chat.empty() && chat[0] == '-';
  k.voice = chat == "voice" || (c.spoken && c.spoken(chat));
  k.outside = c.outside && c.outside();
  k.chat = chat;
  return k;
}
}  // namespace settingsctl

// E2-SET1: a config action on the classed table (src/agent/settings_apply.cpp's writer): a key alone reads it ("list"
// lists them all), otherwise every key is found and checked before any write, then each by its class for this caller.
inline nimbus::orch::ToolResult settingsControl(ArduinoJson::JsonObjectConst cfg, bool typed,
                                                const nimbus::orch::Principal& who, bool unattended,
                                                const std::string& chat, const SettingsControl& c) {
  namespace st = nimbus::orch::settings;
  namespace tr = plain::texts::tool_results;
  const st::Caller k = settingsctl::caller(who, unattended, chat, c);
  if (cfg[kKnobKey].is<const char*>() && cfg[kKnobValue].isNull() && cfg.size() == (typed ? 2u : 1u)) {
    // A read or the list: the owner's own chat only (a group sees no setting's value; a voice note may read).
    const std::string key = cfg[kKnobKey].as<const char*>();
    if (!k.owner || k.group) return nimbus::orch::ToolResult::fail(tr::kControlNotApplied + key + tr::kSetOwnerChat);
    return settingsctl::read(key, c);
  }
  st::Run run;
  st::run(cfg, k, c.writer, run);
  std::string out;
  for (const st::Step& s : run.steps) {
    if (!out.empty()) out += '\n';
    out += run.whole ? tr::kControlNotApplied + s.key + settingsctl::refusalWords(s) : settingsctl::line(s, chat, c);
  }
  if (run.whole) {
    // E2-BFIX4: a key that is no setting, or no key at all, is answered with what the tool takes.
    bool unknown = run.steps.empty();
    for (const st::Step& s : run.steps) unknown = unknown || s.refusal == st::Refusal::Unknown;
    if (unknown) out += (out.empty() ? std::string(tr::kControlNotApplied) : std::string()) + tr::kControlKeys + controlKeys();
    return nimbus::orch::ToolResult::fail(out);
  }
  return nimbus::orch::ToolResult::ok(out);
}

// E2-SET1: a config action on a device whose settings go through the table (every other setting than E2-SPD1's figures).
inline bool byTable(const ArduinoJson::JsonObject& cfg, const ControlDeps* facts) {
  return !cfg.isNull() && facts && facts->settings.writer.set;
}

// What the applier did (defined after deviceControl, which reads it).
inline std::string appliedText(const DeviceOutcome& dev, const std::string& unknown, const std::string& risk);

// A restart or a head switch the action asked for runs after the reply: said in the result, asked of the turn.
inline void deferAfterReply(nimbus::orch::ToolResult& r, bool restart, const std::string& head) {
  if (!restart && head.empty()) return;
  r.output += plain::texts::tool_results::kControlAfterReply;
  r.code = restart ? plain::deferredCode(plain::Deferred::Restart) : plain::deferredCode(plain::Deferred::HeadSwitch, head);
}

// The light as it shows on this device (without its facts: an LED ring, the capped brightness, no word of how long).
inline std::string lightShown(const nimbus::orch::ValidatedAction& va, const ControlDeps* facts) {
  if (!facts) return lightApplied(va, LightPlace::LedRing, false);
  return lightApplied(va, placeOf(facts), facts->brightOvr && facts->brightOvr(), facts->lightHoldMs ? facts->lightHoldMs() : 0);
}

// One device action now, by the shared applier (engine 1's device.control, the same caller rules
// and summary); a restart or a model switch it accepts is recorded and asked of the turn instead.
inline nimbus::orch::ToolResult deviceControl(ArduinoJson::JsonObjectConst a, const nimbus::orch::Principal& who,
                                              bool unattended, const std::string& chat, DeviceApplyDeps d,
                                              const ControlDeps* facts = nullptr) {
  namespace tr = plain::texts::tool_results;
  using nimbus::orch::ToolResult;
  const std::string refused =
      nimbus::orch::actionRefusal(kControlName, nimbus::orch::actionCaller(who, unattended));
  if (!refused.empty()) return ToolResult::fail(refused);
  const ArduinoJson::JsonVariantConst given = a["action"];
  // E2-OWN1 (B1b): the registry refuses a non-object action first; this answers a direct call the same way.
  if (!given.is<ArduinoJson::JsonObjectConst>()) return ToolResult::fail(plain::argTypeText("action", "object", controlKeys()));
  ArduinoJson::JsonDocument doc;
  doc.set(given);   // a config object in its knobs' form (knobForm), keyed or typed
  bool typed = false;
  const ArduinoJson::JsonObject cfg = configKnobForm(doc, typed);
  if (const unsigned figures = spendFigures(facts, cfg))
    return spendControl(cfg, figures, typed, nimbus::orch::actionCaller(who, unattended), chat, facts->spend);
  if (byTable(cfg, facts)) return settingsControl(cfg, typed, who, unattended, chat, facts->settings);
  const ArduinoJson::JsonVariantConst action = doc.as<ArduinoJson::JsonVariantConst>();
  const nimbus::orch::ValidatedAction va = nimbus::orch::validateAction(action);
  const std::string notRead = notReadPart(action, va);
  if (!notRead.empty()) return ToolResult::fail(tr::kControlNotApplied + notRead + tr::kControlKeys + controlKeys());
  const std::string unknown = unreadKeys(va, action);
  bool restart = false;
  std::string head;   // provider/model of an accepted switch
  const auto stage = d.stageDevice;
  d.stageDevice = [&restart, stage](const nimbus::orch::ValidatedAction& va) {
    if (va.kind == nimbus::orch::ActionKind::Reboot) restart = true;
    else if (stage) stage(va);
  };
  d.setOrchHostModel = [&head](const std::string& p, const std::string& m) {
    head = p + "/" + m;
    return true;   // deferred: written after the reply (switchHead)
  };
  std::string json, risk;
  serializeJson(action, json);
  const DeviceOutcome dev = applyDeviceAction(json, who, unattended, chat, d, &risk);
  if (dev.refusedWhole) return ToolResult::fail(tr::kControlNotApplied + dev.refusals);
  ToolResult r = ToolResult::ok(appliedText(dev, unknown, risk));
  if (stagedLight(va, dev))
    r.output = tr::kControlApplied + lightShown(va, facts) + risk + dev.replyNote;
  // G86 (E2-Z8): engine 1's fitness note on an accepted head switch (apply.cpp), once, in the result.
  const size_t slash = head.find('/');
  if (slash != std::string::npos) {
    const char* fit = providers::modelFitNote(head.substr(0, slash), head.substr(slash + 1));
    if (fit && *fit) r.output += std::string("\n\n") + fit;
  }
  deferAfterReply(r, restart, head);
  return r;
}

// What the applier did: the summary, its refusals, the keys no knob read, the risk and the reply note.
inline std::string appliedText(const DeviceOutcome& dev, const std::string& unknown, const std::string& risk) {
  namespace tr = plain::texts::tool_results;
  std::string out = tr::kControlApplied + dev.summary;
  if (!dev.refusals.empty()) out += "\n" + std::string(tr::kControlNotApplied) + dev.refusals;
  if (!unknown.empty()) out += "\n" + std::string(tr::kControlNotApplied) + unknown + tr::kControlKeys + controlKeys();
  return out + risk + dev.replyNote;
}

// ota_status's lastResult (src/main.cpp otaStatus): no "installing" for a version that runs. The stored result keeps that
// word for about two minutes, until the device has marked the new version good (E2-FIX651).
inline std::string otaLastWords(const char* last, const char* runs, const char* state) {
  return nimbus::ota::newVersionRuns(last, runs, state) ? std::string(runs) + plain::texts::tool_results::kOtaRuns : last;
}

// Every bound tool on `reg` (the people group admin only, as on engine 1), device_control over `c`.
inline void registerDeviceFamilies(nimbus::orch::ToolRegistry& reg, const Handlers& h, const ControlDeps& c) {
  bindDeclared(reg, "device.status", h.status);
  bindDeclared(reg, "device.log", h.log);
  bindDeclared(reg, "ota.status", h.ota);
  bindDeclared(reg, "device.selftest", h.selftest);
  bindDeclared(reg, "system.health", h.health);
  bindDeclared(reg, "docs.list", h.docsList);
  bindDeclared(reg, "docs.search", h.docsSearch);
  bindDeclared(reg, "docs.read", h.docsRead);
  for (const auto& t : {std::make_pair("tenant.list", h.tenantList), std::make_pair("tenant.set_role", h.tenantSetRole),
                        std::make_pair("tenant.set_quota", h.tenantSetQuota)})
    if (bindDeclared(reg, t.first, t.second)) reg.setAdminOnly(t.first);
  bindDeclared(reg, "models.list", h.modelsList);
  if (!c.apply) return;
  bindDeclared(reg, kControlName, [c](ArduinoJson::JsonObjectConst a, const nimbus::orch::Principal& who) {
    return deviceControl(a, who, c.unattended && c.unattended(), c.chat ? c.chat() : std::string(), c.apply(), &c);
  });
}

// A head switch device_control deferred ("provider/model"), written through `d` after the turn. False
// for an argument of another shape, a device with no writer, or a store that refused the write
// (E2-REP1: the chat is told the truth).
inline bool switchHeadWith(const std::string& providerModel, const DeviceApplyDeps& d) {
  const size_t slash = providerModel.find('/');
  if (slash == std::string::npos || slash == 0 || slash + 1 >= providerModel.size()) return false;
  return d.setOrchHostModel && d.setOrchHostModel(providerModel.substr(0, slash), providerModel.substr(slash + 1));
}

}  // namespace plaindevice
}  // namespace agent
