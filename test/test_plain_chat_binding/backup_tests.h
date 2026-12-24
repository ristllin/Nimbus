// Lane E2-FBK1: when the main services are gone, a backup answers and sees the photos. Included by main.cpp.
// The model store here is made as the device makes it: the provider's /v1/models answer through the harvest, serialized,
// and read back by storeImageInput (src/agent/store.cpp modelImageInput).
#pragma once
#include "nimbus/harness/plain/photo_sight.h"
#include "nimbus/harness/plain/route.h"   // resolveRoute: the request's own row

namespace fbk1 {
namespace orch = nimbus::orch;

// Mistral's own list with GLM 5.4 on it: the recorded row's shape (models_2026-11/mistral.json), vision true.
const char kMistralList[] =
    R"({"object":"list","data":[)"
    R"({"id":"zai-glm-5-4","object":"model","created":1792347947,"owned_by":"mistralai","capabilities":)"
    R"({"completion_chat":true,"function_calling":true,"reasoning":true,"completion_fim":false,"fine_tuning":false,)"
    R"("vision":true,"ocr":false,"classification":false,"moderation":false,"audio":false},"name":"zai-glm-5-4",)"
    R"("description":"Official Z.ai GLM 5.4 model","max_context_length":1048576,"aliases":[],"deprecation":null,)"
    R"("type":"base"},)"
    R"({"id":"mistral-large-latest","object":"model","created":1792347947,"owned_by":"mistralai","capabilities":)"
    R"({"completion_chat":true,"function_calling":true,"reasoning":true,"completion_fim":false,"fine_tuning":false,)"
    R"("vision":true,"ocr":false,"classification":false,"moderation":false,"audio":false},"name":"mistral-large-4",)"
    R"("description":"Mistral Large 4","max_context_length":262144,"aliases":[],"deprecation":null,"type":"base"}]})";

bool sees(const std::string& provider, const std::string& model, uint32_t nowMs = 0) {
  return plain::seesPhotos(provider, model, nowMs);
}

std::map<std::string, std::string> s_store;   // the device's stored lists, by provider
int storeSays(const char* host, const char* model) {
  const auto it = s_store.find(host);
  return it == s_store.end() ? -2 : orch::storeImageInput(host, it->second, model);
}
struct Listed {   // the stores in place for one test
  explicit Listed(const std::string& mistral) {
    (void)add("mistral", mistral);
    orch::installImageInputLookup(&storeSays);
  }
  ~Listed() {
    orch::installImageInputLookup(nullptr);
    s_store.clear();
    plain::forgetPhotoSightForTest();
  }
  std::vector<orch::ModelInfo> add(const std::string& provider, const std::string& body) {
    orch::ModelHarvest h;
    h.provider = provider;
    h.now = (uint32_t)kEpoch0;
    orch::harvestBody(h, body.data(), body.size());
    orch::finishHarvest(h);
    orch::ModelStoreMeta meta;
    meta.fw = "test";
    s_store[provider] = orch::serializeModelStore(meta, h.rows);
    return h.rows;
  }
};

struct Seen {   // what the last request to Mistral held
  size_t asked = 0, pixels = 0, lines = 0;
  std::string line;   // the first photo's, where it went as one
};
Seen seenByMistral(Device& dev) {
  Seen s;
  s.asked = askedOf(dev, "api.mistral.ai");
  const std::string& body = dev.model.last().body;
  s.pixels = count(body, "\"image_url\"") - count(body, "\"image_url\":{");   // the part's type, not its field
  s.lines = count(body, "[photo p");
  if (s.lines) s.line = body.substr(body.find("[photo p"), 120);
  return s;
}
void twoPhotos(orch::TurnImages& set) {
  onePhoto(set);
  onePhoto(set);
  set.items[1].ref = "fedcba9876543210";
}
const char kTwo[] = "[image 1/2 ref=0123456789abcdef] [image 2/2 ref=fedcba9876543210] what are these?";

// Lumi, 24 Dec 2026, 13:15Z: Claude held by the device's own monthly limit, OpenAI refused, so the turn starts on `model`
// at Mistral with two new photos.
Seen standInWithPhotos(const std::string& model) {
  Device dev;
  dev.parkHead = true;
  dev.fileIds = true;
  dev.fallbacks = {{"openai", "gpt-5.6-luna"}, {"mistral", model}};
  TEST_ASSERT_TRUE(dev.boot().ok());
  orch::providerPark().pause("anthropic", orch::kPauseProviderLimit);
  orch::providerPark().park("openai", orch::PaidSeam::Chat, 0, orch::ParkKind::Billing, 429, dev.ms);
  orch::TurnImages set;
  twoPhotos(set);
  dev.photos = &set;
  answerByHost(dev, {{"api.mistral.ai", sp::say("Two pictures.")}});
  const plain::MessageGate g = message(dev, kTwo);
  dev.photos = nullptr;
  orch::providerPark().clear();
  TEST_ASSERT_EQUAL((int)plain::GateVerdict::StandIn, (int)g.verdict);
  TEST_ASSERT_EQUAL_STRING("api.mistral.ai", dev.model.last().req.host.c_str());
  TEST_ASSERT_EQUAL_STRING("Two pictures.", dev.out.text.c_str());
  return seenByMistral(dev);
}

// The path itself (the held head, the start on the backup, the photos chosen at the open, the chat wire) carries both.
static void test_fbk1_a_backup_with_a_row_of_its_own_gets_both_photos() {
  Listed list(kMistralList);
  TEST_ASSERT_TRUE(sees("mistral", "mistral-large-latest"));
  const Seen s = standInWithPhotos("mistral-large-latest");
  TEST_ASSERT_EQUAL(1, (int)s.asked);
  TEST_ASSERT_EQUAL(2, (int)s.pixels);
  TEST_ASSERT_EQUAL(0, (int)s.lines);
}

// The same turn on a model the device knows from Mistral's own list alone, which says it takes images.
static void test_fbk1_a_backup_its_providers_list_says_sees_gets_both_photos() {
  Listed list(kMistralList);
  TEST_ASSERT_EQUAL(1, orch::storeImageInput("mistral", s_store["mistral"], "zai-glm-5-4"));
  TEST_ASSERT_TRUE_MESSAGE(sees("mistral", "zai-glm-5-4"), "the binding's own question");
  const Seen s = standInWithPhotos("zai-glm-5-4");
  TEST_ASSERT_EQUAL(1, (int)s.asked);
  if (s.lines) std::printf("fbk1: the model reads instead: %s\n", s.line.c_str());
  TEST_ASSERT_EQUAL_MESSAGE(2, (int)s.pixels, "photos in the request as images");
  TEST_ASSERT_EQUAL_MESSAGE(0, (int)s.lines, "photos in the request as a line");
}

// No backup in it: the same model as the person's own main head.
static void test_fbk1_a_main_head_its_providers_list_says_sees_gets_both_photos() {
  Listed list(kMistralList);
  Device dev;
  dev.provider = dev.headHost = "mistral";
  dev.headModel = "zai-glm-5-4";
  TEST_ASSERT_TRUE(dev.boot("zai-glm-5-4").ok());
  orch::TurnImages set;
  twoPhotos(set);
  dev.photos = &set;
  answerByHost(dev, {{"api.mistral.ai", sp::say("Two pictures.")}});
  TEST_ASSERT_TRUE(dev.say(kTwo).ok());
  dev.photos = nullptr;
  const Seen s = seenByMistral(dev);
  TEST_ASSERT_EQUAL_MESSAGE(2, (int)s.pixels, "photos in the request as images");
  TEST_ASSERT_EQUAL_MESSAGE(0, (int)s.lines, "photos in the request as a line");
}

// The class: for every model the person can pick from a provider's recorded list, direct and over the router, the binding's
// answer (plain::seesPhotos: the message's parts, a fall-back's target) and the request's own row (preflight's photo rule)
// are one, and a model said to see has limits its photos fit.
std::string fileText(const std::string& path) {
  std::ifstream f(path);
  std::stringstream ss;
  ss << f.rdbuf();
  return ss.str();
}
bool rowSees(Device& dev, const std::string& provider, const std::string& model) {
  plain::HeadSlot slot;
  TEST_ASSERT_TRUE_MESSAGE(plain::headSlotFor(dev.slots(), provider, model, slot).ok(), model.c_str());
  plain::TurnCtx turn;
  turn.host = slot.turnHost();
  turn.model = slot.model;
  turn.dialect = slot.dialect;
  plain::Route r;
  TEST_ASSERT_TRUE_MESSAGE(plain::resolveRoute(slot.endpoint, turn, r).ok(), model.c_str());
  const bool sees = (r.caps.row.inputKinds & orch::caps::input::kImage) != 0;
  if (sees) TEST_ASSERT_TRUE_MESSAGE(r.caps.row.imagesMax >= 2 && r.caps.row.imageMaxKiB >= 1024, model.c_str());
  return sees;
}
static void test_fbk1_one_answer_to_whether_a_model_sees() {
  Listed list(kMistralList);
  Device dev;
  std::string blindRow, blindBinding;
  size_t models = 0;
  const std::pair<const char*, const char*> lists[] = {
      {"mistral", ""},   // GLM 5.4 and Large, as above
      {"mistral", "test/support/fixtures/models_2026-11/mistral.json"},
      {"anthropic", "test/support/fixtures/models_2026-10/anthropic.json"},
      {"openai", "test/support/fixtures/models_2026-10/openai.json"},
      {"zai", "test/support/fixtures/models_2026-10/zai.json"}};
  for (const auto& l : lists) {
    const std::vector<orch::ModelInfo> rows = list.add(l.first, *l.second ? fileText(l.second) : std::string(kMistralList));
    TEST_ASSERT_FALSE_MESSAGE(rows.empty(), l.second);
    for (const orch::ModelInfo& m : rows) {
      if (!orch::rowOffered(m, orch::RoleOrchestrator, (uint32_t)kEpoch0)) continue;
      for (const bool routed : {false, true}) {
        const std::string p = routed ? "cumulo" : l.first, id = routed ? std::string(l.first) + "/" + m.id : m.id;
        const bool binding = sees(p, id), row = rowSees(dev, p, id);
        ++models;
        if (binding && !row) blindRow += " " + p + ":" + id;
        if (!binding && row) blindBinding += " " + p + ":" + id;
      }
    }
  }
  std::printf("fbk1: %u heads; the binding says it sees, the row does not:%s\nfbk1: the row says it sees, the binding does not:%s\n",
              (unsigned)models, blindRow.c_str(), blindBinding.c_str());
  TEST_ASSERT_EQUAL_STRING_MESSAGE("", blindRow.c_str(), "said to see, sent as a line");
  TEST_ASSERT_EQUAL_STRING_MESSAGE("", blindBinding.c_str(), "said not to see, the row sends pixels");
}

// ---- a refusal is remembered for the model, for a day ------------------------------------------------------------------
// A head that refuses every request with a photo in it (400, no reason the device reads) and answers the others.
void refusesPhotos(Device& dev, const std::string& reply = "Noted.") {
  dev.model.respondWith([reply](const sp::Recorded& r, size_t) {
    const bool photo = has(r.body, "\"image_url\"") || has(r.body, "\"type\":\"image\"");
    return photo ? sp::httpError(400, R"({"object":"error","message":"no","type":"invalid_request_error"})") : sp::say(reply);
  });
}
Seen photosTo(Device& dev, const std::string& r0, const std::string& r1, const std::string& text = "") {   // two new ones
  orch::TurnImages set;
  twoPhotos(set);
  set.items[0].ref = r0;
  set.items[1].ref = r1;
  dev.photos = &set;
  const size_t before = askedOf(dev, "api.mistral.ai");
  TEST_ASSERT_TRUE(dev.say("[image 1/2 ref=" + r0 + "] [image 2/2 ref=" + r1 + "] " + text).ok());
  dev.photos = nullptr;
  Seen s = seenByMistral(dev);
  s.asked -= before;
  return s;
}
void mistralHead(Device& dev, const std::string& model) {
  dev.provider = dev.headHost = "mistral";
  dev.headModel = model;
  TEST_ASSERT_TRUE(dev.boot(model).ok());
}

// A list that says yes where the model takes none: one refused request, not one for each photo and not one a message.
static void test_fbk1_a_wrong_yes_costs_one_refused_request() {
  Listed list(kMistralList);
  Device dev;
  mistralHead(dev, "zai-glm-5-4");
  refusesPhotos(dev);
  Seen s = photosTo(dev, "00000000000000a1", "00000000000000a2");
  TEST_ASSERT_EQUAL_MESSAGE(2, (int)s.asked, "refused, then the same one without its photos");
  TEST_ASSERT_EQUAL(0, (int)s.pixels);
  TEST_ASSERT_FALSE(sees("mistral", "zai-glm-5-4"));
  TEST_ASSERT_FALSE_MESSAGE(sees("cumulo", "mistral/zai-glm-5-4"), "the same model over the router");
  for (int i = 0; i < 3; ++i) {   // new photos every time
    dev.ms += 60000;
    const std::string n = std::to_string(i);
    s = photosTo(dev, "00000000000000b" + n, "00000000000000c" + n);
    TEST_ASSERT_EQUAL_MESSAGE(1, (int)s.asked, "asked with the photos again");
    TEST_ASSERT_TRUE(s.lines >= 2);
  }
  dev.ms += plain::kPhotoRefusalMs - 5 * 60000;   // still inside the day
  TEST_ASSERT_EQUAL(1, (int)photosTo(dev, "00000000000000d1", "00000000000000d2").asked);
  dev.ms += 10 * 60000;   // a day after it: the refusal may have had another cause
  TEST_ASSERT_EQUAL_MESSAGE(2, (int)photosTo(dev, "00000000000000d3", "00000000000000d4").asked, "asked once more");
  dev.ms += 60000;
  TEST_ASSERT_EQUAL_MESSAGE(1, (int)photosTo(dev, "00000000000000d5", "00000000000000d6").asked, "and remembered for another");
  plain::forgetPhotoSightForTest();   // a restart asks once more
  dev.ms += 60000;
  TEST_ASSERT_EQUAL(2, (int)photosTo(dev, "00000000000000e1", "00000000000000e2").asked);
  dev.ms += 60000;
  TEST_ASSERT_EQUAL(1, (int)photosTo(dev, "00000000000000e3", "00000000000000e4").asked);
}

// The day over the millisecond clock's end (49.7 days), for a refusal at any time of it; an answer with photos has no end.
static void test_fbk1_a_refusal_lapses_after_a_day_of_the_clock() {
  Listed list(kMistralList);
  constexpr uint32_t kDay = 24u * 3600u * 1000u, kMin = 60000u;
  static_assert(plain::kPhotoRefusalMs == kDay, "a day");
  for (const uint32_t at : {1u, kDay, 0x7FFFFFFFu, 0x80000000u, 0u - kDay - 1u, 0u - kDay, 0u - kDay / 2, 0u - kMin, 0u - 1u}) {
    plain::forgetPhotoSightForTest();
    const std::string m = std::to_string(at);
    TEST_ASSERT_TRUE_MESSAGE(plain::photosRefusedBy("mistral", "zai-glm-5-4", at), m.c_str());
    for (const uint32_t after : {0u, kMin, kDay / 2, kDay - 1u})
      if (at + after) TEST_ASSERT_FALSE_MESSAGE(sees("mistral", "zai-glm-5-4", at + after), m.c_str());
    if (at > kMin) TEST_ASSERT_FALSE_MESSAGE(sees("mistral", "zai-glm-5-4", at - kMin), "a turn that began before it");
    TEST_ASSERT_FALSE_MESSAGE(sees("mistral", "zai-glm-5-4", 0), "no clock: no lapse");
    const uint32_t over = at + kDay ? at + kDay : 1;
    (void)sees("anthropic", "claude-haiku-5-5", over);   // any question lets it go
    for (const uint32_t after : {kDay, kDay + kMin, 0x80000000u, 0u - kMin, 0u, kMin})   // so it is not back when the clock is
      TEST_ASSERT_TRUE_MESSAGE(sees("mistral", "zai-glm-5-4", at + after), m.c_str());
    TEST_ASSERT_TRUE_MESSAGE(plain::photosRefusedBy("mistral", "zai-glm-5-4", over), "judged anew");
    TEST_ASSERT_FALSE(sees("mistral", "zai-glm-5-4", over + kMin));
    plain::forgetPhotoSightForTest();
    plain::photosAnswered("mistral", "zai-glm-5-4", at);
    for (const uint32_t after : {kMin, kDay + kMin, 0x80000000u}) {
      TEST_ASSERT_FALSE_MESSAGE(plain::photosRefusedBy("mistral", "zai-glm-5-4", at + after), "it answered with photos");
      TEST_ASSERT_TRUE(sees("mistral", "zai-glm-5-4", at + after));
    }
  }
}

// ---- at the sizes he met (24 Dec 2026) ---------------------------------------------------------------------------------
// About 90,000 B of conversation with four earlier photos in it, and two new ones of 130,000 B each; Claude held, OpenAI
// refused, so the turn starts on zai-glm-5-4: a model with no row of its own, four images at the most.
static void test_fbk1_two_large_photos_in_a_long_conversation_reach_the_backup() {
  Listed list(kMistralList);
  static std::vector<uint8_t> px(130000, 0x55);
  std::memcpy(px.data(), kJpeg, sizeof(kJpeg));
  auto add = [](orch::TurnImages& set, const std::string& ref, size_t len) {
    onePhoto(set);
    set.items.back().ref = ref;
    set.items.back().bytes = px.data();
    set.items.back().len = len;
  };
  orch::TurnImages card;   // every photo, as the card holds them
  Device dev;
  dev.parkHead = true;
  dev.fileIds = true;
  dev.fallbacks = {{"openai", "gpt-5.6-luna"}, {"mistral", "zai-glm-5-4"}};
  dev.stored = &card;
  dev.moreDeps = [&card](plain::ChatBindingDeps& d) {   // the device's view capacity, sizes and inline photo hook
    d.viewCapacity = plain::deviceViewCapacity();
    d.photoInline = [&card](const std::string& ref, plain::PhotoBytes& o) { return plain::photoBytesFrom(&card, ref, o); };
    d.photoSize = [&card](const std::string& ref, size_t& len, std::string& mime) {
      plain::PhotoBytes o;
      const plain::Status st = plain::photoBytesFrom(&card, ref, o);
      len = o.len;
      mime = o.mime;
      return st;
    };
  };
  TEST_ASSERT_TRUE(dev.boot().ok());
  dev.model.respondWith([](const sp::Recorded&, size_t) { return sp::say("Noted. " + std::string(11000, 'n')); });
  for (int i = 0; i < 4; ++i) {
    orch::TurnImages set;
    const std::string ref = "00000000000000a" + std::to_string(i);
    add(set, ref, 100000);
    add(card, ref, 100000);
    dev.photos = &set;
    TEST_ASSERT_TRUE(dev.say("[image 1/1 ref=" + ref + "] " + std::string(11000, 'w')).ok());
    dev.photos = nullptr;
    dev.ms += 60000;
  }
  TEST_ASSERT_EQUAL_MESSAGE(4, (int)count(dev.model.last().body, "\"type\":\"image\""), "all four in view on Claude");
  orch::providerPark().pause("anthropic", orch::kPauseProviderLimit);
  orch::providerPark().park("openai", orch::PaidSeam::Chat, 0, orch::ParkKind::Billing, 429, dev.ms);
  orch::TurnImages two;
  for (const char* ref : {"00000000000000b1", "00000000000000b2"}) add(two, ref, px.size()), add(card, ref, px.size());
  dev.photos = &two;
  answerByHost(dev, {{"api.mistral.ai", sp::say("Two pictures.")}});
  const plain::MessageGate g = message(dev, "[image 1/2 ref=00000000000000b1] [image 2/2 ref=00000000000000b2] what are these?");
  dev.photos = nullptr;
  orch::providerPark().clear();
  TEST_ASSERT_EQUAL((int)plain::GateVerdict::StandIn, (int)g.verdict);
  TEST_ASSERT_EQUAL_STRING("Two pictures.", dev.out.text.c_str());
  const Seen s = seenByMistral(dev);
  const agent::HttpRequest& req = dev.model.last().req;
  tx::HeadBudget b;
  TEST_ASSERT_TRUE(tx::budgetFor(tx::HeadKey{"mistral", "zai-glm-5-4", false}, tx::kDefaultProfile, b).ok());
  // The cap's own measure (plain_exchange.cpp capLength): the body without the photos' base64, and each photo its share.
  // The recorded body holds that base64: the two new ones and the newest two of before.
  const size_t base64 = 2 * ((px.size() + 2) / 3 * 4) + 2 * ((100000 + 2) / 3 * 4), text = req.body.size() - base64;
  const size_t capped = text + s.pixels * tx::kPhotoCapBytes;
  std::printf("fbk1: %u B of text, %u images (%u B of base64), %u lines, %u B by the cap's measure of %u B\n", (unsigned)text,
              (unsigned)s.pixels, (unsigned)base64, (unsigned)s.lines, (unsigned)capped, (unsigned)b.bodyCap);
  TEST_ASSERT_TRUE_MESSAGE(text > 85000 && text < 100000, "the conversation of the size he had");
  TEST_ASSERT_EQUAL_MESSAGE(1, (int)s.asked, "one request, nothing refused or shed");
  for (const char* ref : {"00000000000000b1", "00000000000000b2"})
    TEST_ASSERT_FALSE_MESSAGE(has(req.body, std::string("[photo p") + ref), "a new photo went as its line");
  TEST_ASSERT_EQUAL_MESSAGE(4, (int)s.pixels, "the unknown row's limit");
  for (const char* ref : {"00000000000000a0", "00000000000000a1"})
    TEST_ASSERT_TRUE_MESSAGE(has(req.body, std::string("[photo p") + ref), "the oldest give way");
  TEST_ASSERT_EQUAL(2, (int)s.lines);
  TEST_ASSERT_TRUE(capped <= b.bodyCap);
}

// The model is judged, never the photos: a head that sees gets them after it.
static void test_fbk1_a_models_refusal_is_not_kept_against_the_photos() {
  Listed list(kMistralList);
  Device dev;
  mistralHead(dev, "zai-glm-5-4");
  refusesPhotos(dev);
  orch::TurnImages set;
  onePhoto(set);
  dev.photos = &set;
  TEST_ASSERT_TRUE(dev.say("[image 1/1 ref=0123456789abcdef] what is this?").ok());
  TEST_ASSERT_FALSE(sees("mistral", "zai-glm-5-4"));
  dev.model.respondWith([](const sp::Recorded&, size_t) { return sp::say("A picture."); });
  mistralHead(dev, "mistral-large-latest");   // he picks one that sees
  dev.ms += 60000;
  TEST_ASSERT_TRUE(dev.say("and now?").ok());
  dev.photos = nullptr;
  const Seen s = seenByMistral(dev);
  TEST_ASSERT_EQUAL_MESSAGE(2, (int)s.pixels, "the message before's and this one's");
  TEST_ASSERT_EQUAL(0, (int)s.lines);
}

// One bad photo stays that photo's: at a model whose own row says it sees, and at one that answered photos since the start.
static void test_fbk1_one_bad_photo_blinds_no_model_that_sees() {
  for (const char* model : {"mistral-large-latest", "zai-glm-5-4"}) {
    Listed list(kMistralList);
    Device dev;
    mistralHead(dev, model);
    dev.model.respondWith([](const sp::Recorded&, size_t) { return sp::say("Two pictures."); });
    TEST_ASSERT_EQUAL_MESSAGE(2, (int)photosTo(dev, "00000000000000a1", "00000000000000a2").pixels, model);
    refusesPhotos(dev);
    dev.ms += 60000;
    TEST_ASSERT_EQUAL_MESSAGE(2, (int)photosTo(dev, "00000000000000b1", "00000000000000b2").asked, model);
    TEST_ASSERT_TRUE_MESSAGE(sees("mistral", model), model);
    dev.model.respondWith([](const sp::Recorded&, size_t) { return sp::say("Two pictures."); });
    dev.ms += 60000;
    const Seen s = photosTo(dev, "00000000000000c1", "00000000000000c2");
    TEST_ASSERT_EQUAL_MESSAGE(1, (int)s.asked, model);
    TEST_ASSERT_TRUE_MESSAGE(s.pixels >= 2, model);
  }
}

// The order of the answer: the list's yes or no, the model's own table row, the name rule.
static void test_fbk1_the_list_then_the_table_then_the_name() {
  TEST_ASSERT_TRUE_MESSAGE(sees("zai", "glm-5.3-flash"), "no list: the table's own row");
  TEST_ASSERT_TRUE(sees("cumulo", "zai/glm-5.3-flash"));
  TEST_ASSERT_FALSE(sees("zai", "glm-5.3"));
  TEST_ASSERT_TRUE_MESSAGE(sees("anthropic", "claude-next-9"), "no list, no row: the name");
  TEST_ASSERT_TRUE(sees("cumulo", "gpt-5.6-luna"));
  TEST_ASSERT_FALSE(sees("mistral", "zai-glm-5-4"));
  TEST_ASSERT_FALSE(sees("custom", "llava"));
  TEST_ASSERT_FALSE(sees("cumulo", "cumulo/x"));
  Listed list(kMistralList);
  TEST_ASSERT_TRUE_MESSAGE(sees("mistral", "zai-glm-5-4"), "the list's yes");
  TEST_ASSERT_TRUE(sees("cumulo", "mistral/zai-glm-5-4"));
  std::string blind = kMistralList;
  for (size_t at; (at = blind.find("\"vision\":true")) != std::string::npos;) blind.replace(at, 13, "\"vision\":false");
  (void)list.add("mistral", blind);
  TEST_ASSERT_FALSE_MESSAGE(sees("mistral", "zai-glm-5-4"), "the list's no");
  TEST_ASSERT_FALSE_MESSAGE(sees("mistral", "mistral-large-latest"), "the list's no, over the table's yes");
}

static void run() {
  RUN_TEST(test_fbk1_the_list_then_the_table_then_the_name);
  RUN_TEST(test_fbk1_a_wrong_yes_costs_one_refused_request);
  RUN_TEST(test_fbk1_a_refusal_lapses_after_a_day_of_the_clock);
  RUN_TEST(test_fbk1_a_models_refusal_is_not_kept_against_the_photos);
  RUN_TEST(test_fbk1_one_bad_photo_blinds_no_model_that_sees);
  RUN_TEST(test_fbk1_one_answer_to_whether_a_model_sees);
  RUN_TEST(test_fbk1_two_large_photos_in_a_long_conversation_reach_the_backup);
  RUN_TEST(test_fbk1_a_backup_with_a_row_of_its_own_gets_both_photos);
  RUN_TEST(test_fbk1_a_backup_its_providers_list_says_sees_gets_both_photos);
  RUN_TEST(test_fbk1_a_main_head_its_providers_list_says_sees_gets_both_photos);
}
}  // namespace fbk1
