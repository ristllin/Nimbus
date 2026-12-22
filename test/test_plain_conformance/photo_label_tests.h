#pragma once
// Lane E2-ALB1: which picture is which. Every picture of a request has its own label directly before it, on every
// provider's wire (Anthropic Messages, OpenAI Responses, chat completions for Mistral and Z.ai, the router), as bytes and
// by file id; a picture sent as its line names its place in that line. The check reads the body itself, so a
// wire that writes its pictures another way fails here.
#include <ArduinoJson.h>

#include "nimbus/orch/media_label.h"
#include "nimbus/orch/msg_batch.h"
#include "photo_tests.h"

namespace photo_label_tests {

namespace tx = nimbus::orch::tx;
namespace plain = agent::plain;
namespace sp = harness_test::scripted;
using photo_tests::has;
using photo_tests::jpeg;
using photo_tests::lastBody;
using photo_tests::photoPart;
using photo_tests::pixelsOf;

struct Shown {
  std::string label;    // the text part directly before the picture ("" when it is no text)
  std::string source;   // the picture's bytes, URL or file id
};

inline bool isPicture(ArduinoJson::JsonVariantConst v) {
  const std::string t = v["type"] | "";
  return t == "image" || t == "input_image" || t == "image_url";
}
inline std::string sourceOf(ArduinoJson::JsonVariantConst v) {
  std::string s;
  ArduinoJson::serializeJson(v, s);
  return s;
}
// Every picture of the body, in order, at any depth (a tool result's content included).
inline void walk(ArduinoJson::JsonVariantConst v, std::vector<Shown>& out) {
  if (v.is<ArduinoJson::JsonObjectConst>())
    for (ArduinoJson::JsonPairConst kv : v.as<ArduinoJson::JsonObjectConst>()) walk(kv.value(), out);
  if (!v.is<ArduinoJson::JsonArrayConst>()) return;
  std::string before;
  for (ArduinoJson::JsonVariantConst e : v.as<ArduinoJson::JsonArrayConst>()) {
    if (isPicture(e)) out.push_back(Shown{before, sourceOf(e)});
    else walk(e, out);
    before = e["text"] | "";
  }
}
inline std::vector<Shown> picturesOf(const std::string& body) {
  ArduinoJson::JsonDocument d;
  TEST_ASSERT_FALSE_MESSAGE(ArduinoJson::deserializeJson(d, body, ArduinoJson::DeserializationOption::NestingLimit(30)), "the body did not parse");
  std::vector<Shown> out;
  walk(d.as<ArduinoJson::JsonVariantConst>(), out);
  return out;
}

inline std::string hexRef(int i) {
  char b[20];
  std::snprintf(b, sizeof b, "%016x", 0xa1b2c300u + (unsigned)i);
  return b;
}
// An album's text as the device's batch writes it: the labels together, the caption with the first.
inline std::string albumText(int n, const std::string& caption) {
  nimbus::orch::MessageBatcher batch;
  for (int i = 0; i < n; ++i) batch.addMedia("1001", "Owner", i == 0 ? caption : "", i, i + 1);
  for (int i = 0; i < n; ++i) {
    nimbus::orch::MediaLabel l;
    l.k = i + 1;
    l.n = n;
    l.ref = hexRef(i);
    l.cls = nimbus::orch::MediaClass::Attached;
    batch.setMediaText(0, (size_t)i, nimbus::orch::mediaSegment(l));
  }
  return batch.render(0).c_str();
}

// One picture, then an album of three, then a question with no picture, then the same after a restart: on every table
// row whose model takes pictures.
inline void test_every_picture_has_its_own_label_directly_before_it_on_every_wire() {
  int wires = 0;
  for (const txb::Row& row : txb::tableRows()) {
    txb::Battery b(row);
    plain::TurnOutcome out;
    b.photoStore["pfeedfacefeedface"] = jpeg('z', 20000);
    b.model.push(sp::say("A jar."));
    TXB_OK(b.owner("[image 1/1 ref=feedfacefeedface] (attached: the photo itself is in this message)\n\nThey wrote: what is it?", out,
                   {photoPart("pfeedfacefeedface", 20000)}));
    if (picturesOf(lastBody(b)).empty()) continue;   // a head without image input
    std::vector<tx::Part> parts;
    for (int i = 0; i < 3; ++i) {
      b.photoStore["p" + hexRef(i)] = jpeg((char)('a' + i), 20000);
      parts.push_back(photoPart("p" + hexRef(i), 20000));
    }
    b.advance(60);
    b.model.push(sp::say("Three jars."));
    TXB_OK(b.owner(albumText(3, "which is which?"), out, parts));
    const auto check = [&](const char* when) {
      const std::vector<Shown> seen = picturesOf(lastBody(b));
      const std::string ctx = std::string(row.name) + ", " + when;
      TEST_ASSERT_EQUAL_MESSAGE(4, (int)seen.size(), ctx.c_str());
      const char* want[] = {"[photo 1 of 1]", "[photo 1 of 3]", "[photo 2 of 3]", "[photo 3 of 3]"};
      const char fill[] = {'z', 'a', 'b', 'c'};
      for (int i = 0; i < 4; ++i) {
        TEST_ASSERT_EQUAL_STRING_MESSAGE(want[i], seen[(size_t)i].label.c_str(), ctx.c_str());
        TEST_ASSERT_TRUE_MESSAGE(has(seen[(size_t)i].source, pixelsOf(fill[i])), (ctx + ": the label names another picture").c_str());
      }
    };
    check("the album's turn");
    b.advance(60);
    b.model.push(sp::say("ok"));
    TXB_OK(b.owner("thanks", out));
    check("a later turn");
    TXB_OK(b.powerCycle());
    b.advance(60);
    b.model.push(sp::say("ok"));
    TXB_OK(b.owner("still there?", out));
    check("after a restart");
    ++wires;
  }
  TEST_ASSERT_TRUE_MESSAGE(wires >= 4, "the rows no longer cover the wires");
}

// A label never stands without its picture: past the row's photo count the picture goes as its line, which names the
// place itself, and no bare "[photo 9 of 10]" is left in front of it.
inline void test_a_picture_sent_as_its_line_leaves_no_bare_label() {
  txb::Row row;
  for (const txb::Row& r : txb::tableRows())
    if (r.slot == nimbus::orch::caps::Slot::Mistral && !r.routed) row = r;
  txb::Battery b(row);
  b.modelOverride = "mistral-small-latest";   // its row takes eight pictures
  std::vector<tx::Part> parts;
  for (int i = 0; i < 10; ++i) {
    b.photoStore["p" + hexRef(i)] = jpeg((char)('a' + i), 20000);
    parts.push_back(photoPart("p" + hexRef(i), 20000));
  }
  b.model.push(sp::say("Ten jars."));
  plain::TurnOutcome out;
  TXB_OK(b.owner(albumText(10, "ten"), out, parts));
  const std::string& body = lastBody(b);
  const std::vector<Shown> seen = picturesOf(body);
  TEST_ASSERT_EQUAL(8, (int)seen.size());
  for (int i = 0; i < 8; ++i)
    TEST_ASSERT_EQUAL_STRING(("[photo " + std::to_string(i + 1) + " of 10]").c_str(), seen[(size_t)i].label.c_str());
  for (int k = 9; k <= 10; ++k) {
    const std::string place = std::to_string(k) + " of 10";
    TEST_ASSERT_FALSE_MESSAGE(has(body, "[photo " + place + "]"), "a label without its picture");
    TEST_ASSERT_TRUE_MESSAGE(has(body, "[photo p" + hexRef(k - 1) + " " + place + " "), "its line does not name its place");
  }
}

inline void run() {
  RUN_TEST(test_every_picture_has_its_own_label_directly_before_it_on_every_wire);
  RUN_TEST(test_a_picture_sent_as_its_line_leaves_no_bare_label);
}

}  // namespace photo_label_tests
