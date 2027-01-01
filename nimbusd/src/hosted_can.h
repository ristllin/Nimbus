#pragma once
#include <ArduinoJson.h>

#include <cstdint>
#include <string>

#include "hosted_abilities.h"   // CodeOffer
#include "nimbus/orch/ability_route.h"
#include "nimbus/orch/place_words.h"   // thePage

// hosted_can - what stands beside the shared ability table on a hosted instance (lane E2-HAB1): code in Cumulo's sandbox,
// the one ability that only a hosted Nimbus has: its state, its price told first, its card on the page. Words for a person
// only; the assistant's are hosted_code.h and hosted_closed.h. Pure: the rig fills the view.
namespace nimbusd {

// Code in the sandbox, as this instance stands now.
struct CodeView {
  bool on = true;       // the owner's switch
  bool keyed = false;   // a Cumulo key is saved
  bool known = false;   // Cumulo said what this key may do
  bool open = false;    // and the key is not parked, paused or over the owner's limit
  int told = -1;        // the credits the owner was last told for a run; -1: never
  CodeOffer offer;
  int price() const { return offer.route.charged ? offer.route.credits : 0; }
};

// As nimbus/orch/ability_route.h's own states: a run is open only after its price was told, and a higher one is told again.
inline nimbus::orch::AbilityState codeState(const CodeView& v) {
  using nimbus::orch::AbilityState;
  if (!v.on) return AbilityState::Off;
  if (!v.keyed) return AbilityState::NoKey;
  if (!v.offer.route.known) return v.known ? AbilityState::NotOffered : AbilityState::NotRead;
  if (!v.open || !v.offer.open) return AbilityState::Paused;
  return v.told < v.price() ? AbilityState::NotTold : AbilityState::Ok;
}

namespace hosted {

// ---- for a person ----
inline std::string creditsOf(int n) { return std::to_string(n) + (n == 1 ? " credit" : " credits"); }
// Where Cumulo runs it: its page on code runs (docs/llm-router.md there) names the same place.
inline constexpr char kCodeGoes[] = "The code and the files it uses go to OpenAI for that run, and are deleted there after it.";
inline std::string codePriceLine(const CodeView& v) {
  if (!v.keyed || !v.offer.route.known) return std::string();
  return (v.price() ? "About " + creditsOf(v.price()) + " a run" : std::string("Included with your Cumulo key")) + ". " + kCodeGoes;
}
// The one message about it; "" unless its price is still to be told.
inline std::string codeNotice(const CodeView& v) {
  if (codeState(v) != nimbus::orch::AbilityState::NotTold) return std::string();
  const std::string cost = v.price() ? "A run costs about " + creditsOf(v.price()) + " with your Cumulo key."
                                     : std::string("This is included with your Cumulo key.");
  return "Your assistant can now run code in a sandbox: for charts, Word, Excel, PowerPoint and PDF files, and to read a PDF "
         "you send. " + cost + " " + kCodeGoes + " It's used only when needed. To turn it off, open Assistant > Abilities on " +
         nimbus::orch::thePage(nimbus::orch::Place::Instance) + ".";
}
// The body of GET /api/abilities with this card beside the shared ones.
inline std::string withCodeCard(const std::string& json, const CodeView& v) {
  using nimbus::orch::AbilityState;
  JsonDocument d;
  if (deserializeJson(d, json)) return json;
  const AbilityState s = codeState(v);
  JsonObject o = d["abilities"].add<JsonObject>();
  o["id"] = "code";
  o["on"] = v.on;
  o["onField"] = "codeOn";
  o["price"] = codePriceLine(v);
  o["now"] = s == AbilityState::Paused ? "cumulo" : "";
  const char* state = "ok";
  switch (s) {
    case AbilityState::Off: state = "off"; break;
    case AbilityState::NoKey: state = "no_key"; o["why"] = "This needs a Cumulo key. Add one under Models."; break;
    case AbilityState::NotRead: state = "not_read"; o["why"] = "Cumulo hasn't said yet whether your key can do this."; break;
    case AbilityState::NotOffered: state = "not_offered"; break;
    case AbilityState::Paused: state = "paused"; break;
    case AbilityState::NotTold: state = "not_told"; break;
    default: break;
  }
  o["state"] = state;
  std::string out;
  serializeJson(d, out);
  return out;
}

}  // namespace hosted

}  // namespace nimbusd
