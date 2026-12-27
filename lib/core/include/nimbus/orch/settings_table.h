#pragma once
// settings_table - every setting of the owner's web page, classed for the assistant (lane E2-SET1, v6.1.0 T1).
//
// ONE table, data only, read by the web page's handlers and by engine 2's device.control: a row names the web field
// (the key), the assistant's older name where it differs (the alias), the kind and range, the check, the writer's id
// and the class. Classes (docs/settings-classes.md):
//   Open      the owner's chat, also a routine he set up and after outside content (looks and comfort);
//   Attended  the owner writing now (no routine, no sub-agent report, nothing after outside content);
//   Confirm   money: a tightening applies at once, anything else is a proposal the device sends the owner and only his
//             typed /budget confirm applies (E2-SPD1's proposal path);
//   Never     not from the chat (kNever, and the credential backstop isProtectedConfigKey): the web page only, or
//             (Why::NoPage) a limit the page has no control for, which only the device's API takes.
// A key in neither list is not a setting: refused (default-deny). A group chat, a member or a guest changes nothing;
// a voice note and a chat-less turn change no money setting (E2-SPD1's rule).
//
// Portable (no Arduino): the device's writer (src/agent/settings_apply.cpp) fills Writer with the store setters the
// web page calls, so each setting has one writer. Engine-2 images and the host only (tools/engine/engine2_only.txt).
// No model-facing words live here: refusals and fits are enums, worded by the tool (plain/texts.h).
#include <ArduinoJson.h>

#include <cstddef>
#include <cstdint>
#include <string>

#include "nimbus/param_stage.h"   // Staged

namespace nimbus {
namespace orch {
namespace settings {

enum class Class : uint8_t { Never = 0, Open, Attended, Confirm };

// Int: a whole number in [min, max]. Bool: true/false, [min, max] in 0..1 (1..1: an action that takes only true).
// Choice: one of `choices` ("a|b|c"); its value is the index, or the number itself when the choices are numbers.
// Text: printable ASCII up to `max` bytes (`min` 1: not empty). Param: a ring/attention param p_<n>, its range from
// nimbus::paramMeta.
enum class Kind : uint8_t { Int = 0, Bool, Choice, Text, Param };

// A Text value's own rule, beyond its length (portable ones run here, the device's in its setter).
enum class Check : uint8_t {
  None = 0,
  DevName,     // identity::sanitizeName keeps it as it is (blank: the next boot names the device)
  Tz,          // posixTzError (blank = UTC)
  DayStart,    // day::parseStart (blank = 04:00)
  Clock,       // a local time "HH:MM", never blank (the end of quiet hours)
  Theme,       // a slug of themeList()
  Priority,    // provider slugs, comma separated: cleaned by priorityList
  ModelRate,   // "prov:microIn:microOut:model" (mrate) or the cache form (mrate2): parseModelRateField
  Rates,       // "prov:centsPerMIn:centsPerMOut:centsPerKCalls" (rates): parseProviderRates
  ProviderCents,   // "prov:cents" (a provider's dollar limit): parseProviderCents
  ModelPick,   // a model id; the device asks the model check the page asks (store::modelSelectable)
  VoiceProv,   // a voice provider; the device asks whether it has a key
  Cap,         // a spend cap in cents: 0 (none) or at least SpendCeiling::kMinLimitMicro
};

// A Confirm row: which change is a tightening (applied at once). Every: none is. Lower: a lower non-zero value, or
// setting one where 0 (none) was.
enum class Tighten : uint8_t { Every = 0, Lower };

// The writer's index (one store setter each; src/agent/settings_apply.cpp). A row group shares one id when its
// setter takes the key (the e2 settings, the params, the spend figures, the model picks).
enum class Id : uint8_t {
  Profile = 0, ClockSync, ScrFlip, SaverMin, LbRing, LbSaver, Param, ParamClear, RevertOverrides,
  SfxVol, SfxLvlN, SfxLvlO, SfxTheme, Theme,
  DevName, DevTz, DayStart, SleepOvr, BrightOvr, TtsOn, TtsVoice, TtsProv, SttProv, HeadModel, SubModel, SubPrio,
  MidFail, OrchTrace, LoopRounds, E2Setting, CustModel, CapProbe, CapProbeH,
  SpendFigure, ProviderLimit, Rates, ModelRate, LoopDeadline,
  QuietEnd,   // E2-SAY1: when quiet hours end (they start at orch::kQuietHoursStart)
  SearchOn, SearchBy, ImageOn, ImageBy, VoiceInOn,   // E2-ABL1: parts of one stored number (nimbus/orch/ability_route.h)
  Count
};

// Row flags.
inline constexpr uint8_t kPrefix = 1;   // the key is a prefix: "<key><suffix>" (a param number or a provider slug)
inline constexpr uint8_t kMoney = 2;    // a money setting: never by voice, never without the owner's own chat
inline constexpr uint8_t kRisk = 4;     // carries a physical risk: the owner's reply says so (sleepOvr, brightOvr)
inline constexpr uint8_t kNames = 8;    // a Choice taken by its name only (the page posts the name, never an index)
inline constexpr uint8_t kAction = 16;  // an action, no value held (a clock sync, the Tune revert): done, never told

struct Row {
  const char* key;       // the web field (frozen: an NVS key or a page field); its alias and choices: aliasOf, choicesOf
  int32_t min;
  int32_t max;
  Id id;
  Kind kind;
  Class cls;
  Check check;
  Tighten tighten;       // Confirm rows only
  uint8_t flags;
};

// Why a key is not changed from the chat (the refusal's reason; docs/settings-classes.md words them for the owner).
// NoPage: the page has no control for it (the device's API takes it), so the assistant does not change it either.
enum class Why : uint8_t { Keys = 0, People, Directive, Routing, Security, Moderation, Updates, Erase, Battery, Hardware,
                           Mode, NoEffect, NoPage, Count };
struct NeverRow {
  const char* key;
  Why why;
};

const Row* rows(size_t& count);
// The keys not from the chat, by index (0 to neverCount() - 1).
size_t neverCount();
NeverRow neverRow(size_t i);

// The row of `key` (its key, its alias, or a prefix row with a valid suffix), else nullptr.
const Row* find(const std::string& key);
// A key the assistant never changes: true and why (the list, then the credential backstop).
bool never(const std::string& key, Why& why);
// The name the assistant knows a row by (its alias, else its key).
// The assistant's older name for a row (device.control), or nullptr; a Choice row's choices ("a|b|c"), else nullptr.
const char* aliasOf(const Row& r);
const char* choicesOf(const Row& r);
inline const char* knownName(const Row& r) {
  const char* a = aliasOf(r);
  return a ? a : r.key;
}

// A setting's value: `i` for every kind but Text, `s` for Text (and a Choice's choice).
struct Value {
  int32_t i = 0;
  std::string s;
};

// Why a value does not fit its row.
enum class Fault : uint8_t { None = 0, Type, Range, Choice, Length, Text, Check };
// The JSON value the assistant gave, or the text a web form posted, as the row reads it. Fault::None and `out`
// when it fits (Priority and Text are cleaned: `out.s` is what is stored).
Fault fromJson(const Row& r, const std::string& key, ArduinoJson::JsonVariantConst v, Value& out);
Fault fromText(const Row& r, const std::string& key, const char* text, Value& out);
// A Param or ParamClear row's param number from its key ("p_7", "clr_7"), -1 when none.
int paramIndex(const Row& r, const std::string& key);
// The range a value of `key` must fall in (Param rows: the param's own).
void rangeOf(const Row& r, const std::string& key, int32_t& min, int32_t& max);

// The portable checks the page's handlers share (one rule each).
// subPrio: comma-separated provider slugs, "( ... )" text dropped, lower case, each once, unknown ones dropped.
std::string priorityList(const std::string& raw);
// "prov:centsPerMIn:centsPerMOut:centsPerKCalls" with a known provider (or custom, tavily), each figure all digits up to
// UINT32_MAX / 10000.
bool parseProviderRates(const std::string& text, std::string& prov, uint32_t& in, uint32_t& out, uint32_t& calls);
// "prov:cents", a provider /budget takes, cents all digits.
bool parseProviderCents(const std::string& text, std::string& prov, uint64_t& cents);

// The owner's words for a You-confirm change the assistant asked for (the device's proposal, the applied line and the
// change record, lib/core/src/orch_budget_text.cpp): `what` the setting ("the price of gpt-x (openai)"), `to` the value
// ("$3.00 in and $15.00 out per million tokens"). False for a key or a value no You-confirm row reads.
bool confirmWords(const std::string& key, const std::string& value, std::string& what, std::string& to);
// The owner's line for a change the assistant applied (the change record and the device line, E2-SPD1's
// noteAssistantChange): "<setting> set to <value> by the assistant" (a param by its page label).
std::string changeRecord(const Row& r, const std::string& key, const Value& v);
// A value as the page posts it (fromText reads it back): a Choice's name, a Bool's 1 or 0, a number, the text.
std::string valueText(const Row& r, const Value& v);

// Whether every key of a config object (its "type" aside; the {"key","value"} form by its key) is an Open row: the
// rails read it as ambient (a routine, and a turn after outside content, may run it). A key alone (a read) is ambient;
// an empty object or any other key is a setting (fail closed).
bool allOpen(ArduinoJson::JsonObjectConst cfg);

// Who asks. owner: the owner's principal (a member, a guest or the LAN is not). unattended: a routine, a wakeup, a
// sub-agent report or another automatic turn. outside: the turn read outside content (a web page, a file, a
// forwarded message) before this call. group: a group chat. voice: the message was a voice note. chat: the turn's
// chat ("" = none).
struct Caller {
  bool owner = false;
  bool unattended = false;
  bool outside = false;
  bool group = false;
  bool voice = false;
  std::string chat;
};

enum class Verdict : uint8_t { Apply = 0, Propose, Refuse };
enum class Refusal : uint8_t { None = 0, Unknown, Never, NotOwner, Group, Unattended, Outside, Spoken, NoChat, Fit, Mixed };

// Whether a Confirm row's change from `now` to `next` loosens it (Tighten). Every other row: false.
bool loosens(const Row& r, const Value& now, const Value& next);
// The class decided for this caller. `loosening`: loosens() of the change (Confirm rows).
Verdict decide(const Row& r, const Caller& c, bool loosening, Refusal& why);

// The device's writer: the value in force (false: none to compare, e.g. an action) and the store setter (false: not
// stored; err: the setter's own refusal in the page's words, or "").
struct Writer {
  // The value a write compares with (false: none, the write goes ahead); a Tune param's is its override (paramValue).
  bool (*get)(Id id, const std::string& key, Value& out) = nullptr;
  bool (*set)(Id id, const std::string& key, const Value& v, std::string& err) = nullptr;
  // The value in force as a read shows it (a param's effective value); null: get.
  bool (*shown)(Id id, const std::string& key, Value& out) = nullptr;
};
// A main-task edit staged and not yet drained (the web surface's ParamStage, drained by loopWeb).
using Staged = nimbus::Staged;
// A Tune param's value as the next drain leaves it: a staged Set is its pin, a staged Clear none; else its override when
// the owner pinned one (false when none, so pressing Set with the battery mode's own value still pins it, as the page
// always did). With `inForce` the effective value (a read). So a later key of one action (or a page post before the
// drain) compares with what the earlier one staged: {"revert_overrides":true,"p_1":40} pins 40.
bool paramValue(const nimbus::Config& c, int param, Staged staged, int32_t stagedV, bool inForce, int32_t& out);
// The battery mode as the next drain leaves it: a staged one, else the owner's choice in force.
inline int32_t profileValue(bool staged, int32_t stagedV, int32_t chosen) { return staged ? stagedV : chosen; }
enum class Outcome : uint8_t { Applied = 0, Unchanged, NotSaved };
// One value through the writer: Unchanged (nothing written) when it is the value in force.
Outcome write(const Row& r, const std::string& key, const Value& v, const Writer& w, std::string& err);

// One key of an assistant's config action and what became of it.
struct Step {
  std::string key;          // as the assistant named it
  const Row* row = nullptr;
  Value value;
  Verdict verdict = Verdict::Refuse;
  Refusal refusal = Refusal::None;
  Why why = Why::Keys;      // Refusal::Never
  Fault fault = Fault::None;   // Refusal::Fit
  Outcome outcome = Outcome::NotSaved;   // Verdict::Apply
  std::string err;          // the setter's refusal
};
// The most keys one action carries (more refuse it whole).
inline constexpr size_t kMaxKeys = 8;
struct Steps {   // fixed, in place: no allocation beyond the keys' and values' own text
  Step at[kMaxKeys];
  uint8_t n = 0;
  size_t size() const { return n; }
  bool empty() const { return n == 0; }
  const Step& operator[](size_t i) const { return at[i]; }
  const Step* begin() const { return at; }
  const Step* end() const { return at + n; }
};
struct Run {
  bool whole = false;   // refused as a whole: nothing was written (`steps` holds the keys that refused it)
  Steps steps;          // in the action's order ("type" left out)
};
// The assistant's config object ({"type":"config", key: value, ...}): every key is found and every value checked
// before anything is written; an unknown or web-page-only key, a value that does not fit, a Confirm row beside
// another key, two names of one row or more than kMaxKeys keys refuse the whole action. Then each key by its class
// for `c`, every key before any write: one refused for `c` refuses the whole action (nothing written); otherwise each
// is applied through `w` or proposed (the caller sends the proposal; a proposal rides alone).
void run(ArduinoJson::JsonObjectConst cfg, const Caller& c, const Writer& w, Run& out);

}  // namespace settings
}  // namespace orch
}  // namespace nimbus
