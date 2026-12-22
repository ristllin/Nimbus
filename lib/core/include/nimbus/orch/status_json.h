#pragma once
#include <cstdio>
#include <string>

// status_json.h - the text fields of the hand-built status objects (device.status: src/main.cpp deviceStatus over
// src/hw/selftest.cpp deviceStatusJson; lane E2-FIX610). A board name holds a quote ('2.8" ILI9341'), and a name, a
// zone, a voice or a provider list is a stored text: each goes through addText, so the object always parses.
// Templates, so the firmware adds to an Arduino String and the host tests drive the same code on std::string.

namespace nimbus {
namespace orch {

// `"<value>"` onto `out`: quotes and backslashes escaped, a control character as a space.
template <class Str>
__attribute__((noinline)) void addQuoted(Str& out, const char* value) {
  out += '"';
  for (const char* p = value ? value : ""; *p; ++p) {
    if (*p == '"' || *p == '\\') out += '\\';
    out += (unsigned char)*p < 0x20 ? ' ' : *p;
  }
  out += '"';
}

// `,"<key>":"<value>"` onto `out`. `key` is a literal.
template <class Str>
__attribute__((noinline)) void addText(Str& out, const char* key, const char* value) {
  out += ",\"";
  out += key;
  out += "\":";
  addQuoted(out, value);
}

// The members of `object` (one whole JSON object, as ArduinoJson writes it) onto `out`, after a comma: its braces stay
// out, so its members are the outer object's own. "{}" and "" add nothing.
template <class Str>
void addMembers(Str& out, const std::string& object) {
  if (object.size() <= 2) return;
  out += ',';
  out += object.substr(1, object.size() - 2).c_str();
}

// The board's hardware as data (G54): its name, its ring (an LED count, 0: drawn on the screen) and what works now.
struct BoardFacts {
  const char* name = "";
  int ringLeds = 0;
  bool display = false, mic = false, speaker = false, voiceReplies = false;
};
template <class Str>
void addBoardFacts(Str& out, const BoardFacts& b) {
  addText(out, "board", b.name);
  char ring[16];
  snprintf(ring, sizeof ring, "%d-LED", b.ringLeds);
  addText(out, "ring", b.ringLeds > 0 ? ring : "on-screen");
  const auto flag = [&out](const char* key, bool on) {
    out += ",\"";
    out += key;
    out += on ? "\":true" : "\":false";
  };
  flag("display", b.display);
  flag("mic", b.mic);
  flag("speaker", b.speaker);
  flag("voiceReplies", b.voiceReplies);
}

}  // namespace orch
}  // namespace nimbus
