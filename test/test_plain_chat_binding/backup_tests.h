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

bool sees(const std::string& provider, const std::string& model) { return plain::seesPhotos(provider, model); }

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

// An optional field the model does not take is refused once and left out: the row made anew for it still sees.
static void test_fbk1_a_refused_field_takes_no_photo_with_it() {
  Listed list(kMistralList);
  Device dev;
  dev.provider = dev.headHost = "mistral";
  dev.headModel = "zai-glm-5-4";
  TEST_ASSERT_TRUE(dev.boot("zai-glm-5-4").ok());
  dev.model.respondWith([](const sp::Recorded& r, size_t) {
    return has(r.body, "\"max_tokens\"")
               ? sp::httpError(400, R"({"error":{"message":"Unsupported parameter","code":"unsupported_parameter","param":"max_tokens"}})")
               : sp::say("Two pictures.");
  });
  orch::TurnImages set;
  twoPhotos(set);
  dev.photos = &set;
  TEST_ASSERT_TRUE(dev.say(kTwo).ok());
  dev.photos = nullptr;
  const Seen s = seenByMistral(dev);
  TEST_ASSERT_EQUAL_MESSAGE(2, (int)s.asked, "refused for its field, then once more without it");
  TEST_ASSERT_EQUAL(2, (int)s.pixels);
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
struct OneAnswer {
  Device dev;
  std::string blindRow, blindBinding;
  size_t models = 0;
  void ask(const std::string& p, const std::string& id) {
    const bool binding = sees(p, id), row = rowSees(dev, p, id);
    ++models;
    if (binding && !row) blindRow += " " + p + ":" + id;
    if (!binding && row) blindBinding += " " + p + ":" + id;
  }
};
static void test_fbk1_one_answer_to_whether_a_model_sees() {
  Listed list(kMistralList);
  OneAnswer one;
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
      one.ask(l.first, m.id);
      one.ask("cumulo", std::string(l.first) + "/" + m.id);
    }
  }
  for (const orch::ModelInfo& m : list.add("cumulo", fileText("test/support/fixtures/router_vision_rule_f7d43981.json"))) {
    if (orch::rowOffered(m, orch::RoleOrchestrator, (uint32_t)kEpoch0)) one.ask("cumulo", m.upstream + "/" + m.id);
  }
  std::printf("fbk1: %u heads; the binding says it sees, the row does not:%s\nfbk1: the row says it sees, the binding does not:%s\n",
              (unsigned)one.models, one.blindRow.c_str(), one.blindBinding.c_str());
  TEST_ASSERT_EQUAL_STRING_MESSAGE("", one.blindRow.c_str(), "said to see, sent as a line");
  TEST_ASSERT_EQUAL_STRING_MESSAGE("", one.blindBinding.c_str(), "said not to see, the row sends pixels");
}

// ---- a refusal is the photo's and the turn's, never the model's ---------------------------------------------------------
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

// The first photos after a start are refused (a damaged file, a moment's fault): the next ones go as images, in every chat.
static void test_fbk1_a_bad_photo_first_after_a_start_blinds_nobody() {
  Listed list(kMistralList);
  orch::TurnImages card;   // every photo, as the card holds them
  for (const char* ref : {"00000000000000a1", "00000000000000a2", "00000000000000b1", "00000000000000b2"}) {
    onePhoto(card);
    card.items.back().ref = ref;
  }
  Device dev;
  dev.stored = &card;
  mistralHead(dev, "zai-glm-5-4");
  refusesPhotos(dev);
  Seen s = photosTo(dev, "00000000000000a1", "00000000000000a2");
  TEST_ASSERT_EQUAL_MESSAGE(2, (int)s.asked, "refused, then the same one without its photos");
  TEST_ASSERT_EQUAL(0, (int)s.pixels);
  TEST_ASSERT_TRUE_MESSAGE(sees("mistral", "zai-glm-5-4"), "the model was judged by one refusal");
  dev.model.respondWith([](const sp::Recorded&, size_t) { return sp::say("Two pictures."); });
  dev.ms += 60000;
  s = photosTo(dev, "00000000000000b1", "00000000000000b2");
  TEST_ASSERT_EQUAL(1, (int)s.asked);
  TEST_ASSERT_EQUAL_MESSAGE(4, (int)s.pixels, "the new two, and the two before, which nothing says are bad");
}

// How likely a wrong yes is: the name rule against the router's own (visionFromModelName, run over the recorded ids of 13 Oct
// 2026; the fixture names its commit). The router puts a price feed's answer first, which is not in it. A wrong yes costs a
// refused request with each message that brings photos; a wrong no costs the photos.
static void test_fbk1_the_name_rule_against_the_routers_list() {
  orch::installImageInputLookup(nullptr);
  orch::ModelHarvest h;
  h.provider = "cumulo";
  h.now = (uint32_t)kEpoch0;
  const std::string body = fileText("test/support/fixtures/router_vision_rule_f7d43981.json");
  orch::harvestBody(h, body.data(), body.size());
  orch::finishHarvest(h);
  std::string wrongYes, wrongNo;
  std::map<std::string, int> held;
  for (const orch::ModelInfo& m : h.rows) {
    if (m.upstream == "anthropic") continue;
    ++held[m.upstream];
    const bool byName = orch::headTakesImages(m.upstream, m.id), listed = m.hasCap(orch::CapVision);
    if (byName && !listed) wrongYes += " " + m.upstream + "/" + m.id;
    if (!byName && listed) wrongNo += " " + m.upstream + "/" + m.id;
  }
  std::printf("fbk1: %d OpenAI, %d Mistral, %d Z.ai models; name yes, list no:%s\nfbk1: name no, list yes:%s\n", held["openai"],
              held["mistral"], held["zai"], wrongYes.c_str(), wrongNo.c_str());
  TEST_ASSERT_TRUE(held["openai"] > 80 && held["mistral"] > 10 && held["zai"] > 10);
  TEST_ASSERT_EQUAL_STRING("", wrongYes.c_str());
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

// ---- a main head that takes no photos, a backup that does ---------------------------------------------------------------
// GLM 5.3 by its row, zai-glm-5-4 by a list that says no. Each photo has a description made for the main head. The backup,
// Claude, gets the images themselves: the two new ones and the earlier one still in view, wherever the turn moves to it.
struct Blind {
  const char *provider, *model, *host;
};
enum class Moves : uint8_t { Held, AtOnce, AfterARound };
void onABlindMain(const Blind& b, Moves how) {
  char what[96];
  std::snprintf(what, sizeof what, "%s, %s", b.model,
                how == Moves::Held ? "held: the turn starts on the backup" : how == Moves::AtOnce ? "failed at once" : "failed after a tool round");
  std::string no = kMistralList;
  for (size_t at; (at = no.find("\"vision\":true")) != std::string::npos;) no.replace(at, 13, "\"vision\":false");
  Listed list(no);
  orch::TurnImages card, one, two;
  auto add = [&card](orch::TurnImages& set, const std::string& ref) {
    for (orch::TurnImages* s : {&card, &set}) {
      onePhoto(*s);
      s->items.back().ref = ref;
      s->items.back().tag = "[image ref=" + ref + "]";
      s->items.back().segment = s->items.back().tag + orch::kAttachedSuffix;
      s->transcribe = [](orch::TurnImage& it) { return it.tag + " (transcribed by mistral) A red bicycle."; };
    }
  };
  add(one, "00000000000000a1");
  add(two, "00000000000000b1");
  add(two, "00000000000000b2");
  Device dev;
  dev.provider = dev.headHost = b.provider;
  dev.headModel = b.model;
  dev.fallbacks = {{"anthropic", "claude-haiku-5-5"}};
  dev.stored = &card;
  addReadFile(dev.reg);
  TEST_ASSERT_TRUE(dev.boot(b.model).ok());
  dev.model.respondWith([](const sp::Recorded&, size_t) { return sp::say("Noted."); });
  dev.photos = &one;
  TEST_ASSERT_TRUE(dev.say("this one " + one.items[0].segment).ok());
  const std::string alone = dev.model.last().body;
  TEST_ASSERT_TRUE_MESSAGE(has(alone, "(transcribed by mistral) A red bicycle.") && !has(alone, "\"image_url\""), what);
  dev.ms += 60000;
  int asked = 0;
  dev.model.respondWith([&asked, b, how](const sp::Recorded& r, size_t) {
    if (r.req.host != b.host) return sp::say("Three bicycles.");
    return how == Moves::AfterARound && !asked++ ? sp::call("read_file", R"({"path":"notes/a.md"})") : sp::httpError(503);
  });
  dev.standIn = how == Moves::Held;
  dev.photos = &two;
  TEST_ASSERT_TRUE_MESSAGE(dev.say("and these? " + two.items[0].segment + " " + two.items[1].segment).ok(), what);
  dev.standIn = false;
  dev.photos = nullptr;
  TEST_ASSERT_EQUAL_STRING_MESSAGE("api.anthropic.com", dev.model.last().req.host.c_str(), what);
  TEST_ASSERT_EQUAL_STRING("Three bicycles.", dev.out.text.c_str());
  const std::string body = dev.model.last().body;
  TEST_ASSERT_EQUAL_MESSAGE(3, (int)count(body, "\"type\":\"image\""), what);
  TEST_ASSERT_FALSE_MESSAGE(has(body, "this model cannot see photos") || has(body, "(transcribed by mistral)"), what);
  // Back on his main head: their lines again, and nothing says they were refused.
  dev.ms += 60000;
  dev.model.respondWith([](const sp::Recorded&, size_t) { return sp::say("Noted."); });
  TEST_ASSERT_TRUE(dev.say("thanks").ok());
  TEST_ASSERT_EQUAL_STRING_MESSAGE(b.host, dev.model.last().req.host.c_str(), what);
  TEST_ASSERT_EQUAL_MESSAGE(0, (int)count(dev.model.last().body, "\"image_url\""), what);
  TEST_ASSERT_TRUE_MESSAGE(has(dev.model.last().body, "(transcribed by mistral) A red bicycle."), what);
  TEST_ASSERT_FALSE_MESSAGE(has(dev.model.last().body, "refused this photo"), what);
}
static void test_fbk1_a_backup_that_sees_gets_the_photos_of_a_main_head_that_does_not() {
  for (const Blind& b : {Blind{"zai", "glm-5.3", "api.z.ai"}, Blind{"mistral", "zai-glm-5-4", "api.mistral.ai"}})
    for (const Moves how : {Moves::Held, Moves::AtOnce, Moves::AfterARound}) onABlindMain(b, how);
}

// The main head sees, refuses the two photos (400), then fails on the same request without them. That refusal is its own: the
// backup gets both images. A backup that refuses them too is asked once more without them.
static void test_fbk1_a_main_heads_refusal_of_the_photos_is_not_the_backups() {
  for (const bool backupRefuses : {false, true}) {
    const char* what = backupRefuses ? "the backup refuses them too" : "the backup takes them";
    Device dev;
    dev.fallbacks = {{"mistral", "mistral-large-latest"}};
    TEST_ASSERT_TRUE(dev.boot().ok());
    orch::TurnImages set;
    twoPhotos(set);
    dev.photos = &set;
    dev.model.respondWith([backupRefuses](const sp::Recorded& r, size_t) {
      const bool photo = has(r.body, "\"image_url\"") || has(r.body, "\"type\":\"image\"");
      if (r.req.host == "api.mistral.ai" && !(photo && backupRefuses)) return sp::say("Two pictures.");
      return photo ? sp::httpError(400, R"({"type":"error","error":{"type":"invalid_request_error","message":"no"}})") : sp::httpError(503);
    });
    TEST_ASSERT_TRUE_MESSAGE(dev.say(kTwo).ok(), what);
    dev.photos = nullptr;
    TEST_ASSERT_EQUAL_STRING_MESSAGE("Two pictures.", dev.out.text.c_str(), what);
    const Seen s = seenByMistral(dev);
    TEST_ASSERT_EQUAL_MESSAGE(backupRefuses ? 2 : 1, (int)s.asked, what);
    TEST_ASSERT_EQUAL_MESSAGE(backupRefuses ? 0 : 2, (int)s.pixels, what);
    TEST_ASSERT_EQUAL_MESSAGE(backupRefuses ? 2 : 0, (int)s.lines, what);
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

// Over the router its own list is asked where the upstream's says nothing (no key there, or a list without the fact), and a
// row of it without "vision" says nothing either: the device's guess about a new row is no word of the router's.
static void test_fbk1_the_routers_own_list_where_the_upstreams_says_nothing() {
  Listed list(kMistralList);
  std::string routers = fileText("test/support/fixtures/router_vision_rule_f7d43981.json");
  const size_t rows0 = routers.find("\"data\":[");   // and one made up, whose name and table row say yes and the router no
  routers.insert(rows0 + 8, R"({"id":"openai/gpt-6-made-up","object":"model","owned_by":"openai","size_class":"medium","vision":false},)");
  TEST_ASSERT_TRUE(sees("cumulo", "openai/gpt-6-made-up"));
  (void)list.add("cumulo", routers);
  Device dev;
  for (const char* m : {"zai/glm-4.6v", "zai/glm-5v-turbo", "openai/o3-pro", "openai/gpt-4-turbo"}) {
    TEST_ASSERT_TRUE_MESSAGE(sees("cumulo", m), m);
    TEST_ASSERT_TRUE_MESSAGE(rowSees(dev, "cumulo", m), m);
  }
  TEST_ASSERT_FALSE_MESSAGE(sees("zai", "glm-4.6v"), "his own Z.ai key: the router's list is not asked");
  for (const char* m : {"openai/gpt-6-made-up", "gpt-6-made-up"}) TEST_ASSERT_FALSE_MESSAGE(sees("cumulo", m), m);
  std::string no = kMistralList;
  for (size_t at; (at = no.find("\"vision\":true")) != std::string::npos;) no.replace(at, 13, "\"vision\":false");
  TEST_ASSERT_TRUE(sees("cumulo", "mistral/mistral-large-4-0"));
  (void)list.add("mistral", no);
  TEST_ASSERT_FALSE_MESSAGE(sees("cumulo", "mistral/mistral-large-latest"), "the upstream's own word comes first");
  // The list of 13 Oct 2026: a size for each of its rows, "vision" for none.
  const std::vector<orch::ModelInfo> rows = list.add("cumulo", fileText("test/support/fixtures/router_models_2026-10-13.json"));
  TEST_ASSERT_TRUE(rows.size() > 100);
  for (const orch::ModelInfo& m : rows)
    TEST_ASSERT_EQUAL_MESSAGE(-1, storeSays("cumulo", (m.upstream + "/" + m.id).c_str()), m.id.c_str());
  for (const char* m : {"openai/gpt-4.1", "openai/o3", "zai/glm-5.3-flash"}) TEST_ASSERT_TRUE_MESSAGE(sees("cumulo", m), m);
}

// ---- a backup that sees the photos first; one that did not get them says so (step 3) -------------------------------------
const std::string kGlm = "glm-5.3";   // at Z.ai: takes no images (the table, the name)
struct Shots : orch::TurnImages {
  explicit Shots(std::initializer_list<const char*> refs) {
    for (const char* ref : refs) {
      onePhoto(*this);
      items.back().ref = ref;
    }
  }
};
std::string bracketsOf(const orch::TurnImages& set, const std::string& text) {
  std::string s;
  for (size_t i = 0; i < set.items.size(); ++i)
    s += "[image " + std::to_string(i + 1) + "/" + std::to_string(set.items.size()) + " ref=" + set.items[i].ref + "] ";
  return s + text;
}
// Claude is the main head and held; Z.ai's GLM 5.3, which sees nothing, stands before Mistral Large, which sees.
void blindFirst(Device& dev, bool mainHeld = true) {
  dev.parkHead = true;
  dev.fileIds = true;
  dev.fallbacks = {{"zai", kGlm}, {"mistral", "mistral-large-latest"}};
  TEST_ASSERT_TRUE(dev.boot().ok());
  if (mainHeld) orch::providerPark().pause("anthropic", orch::kPauseProviderLimit);
  answerByHost(dev, {{"api.z.ai", sp::say("From Z.ai.")}, {"api.mistral.ai", sp::say("From Mistral.")}});
}
void sendPhotos(Device& dev, orch::TurnImages& set, const std::string& text = "what are these?") {
  dev.photos = &set;
  (void)message(dev, bracketsOf(set, text));
  dev.photos = nullptr;
}
std::string lastLine(const Device& dev) { return dev.sent.empty() ? std::string() : dev.sent.back(); }

static void test_fbk1_photos_go_to_a_backup_that_sees_them_first() {
  Device dev;
  blindFirst(dev);
  TEST_ASSERT_EQUAL((int)plain::GateVerdict::StandIn, (int)message(dev, "hello").verdict);
  TEST_ASSERT_EQUAL_STRING_MESSAGE("From Z.ai.", dev.out.text.c_str(), "no photos: his own order");
  dev.ms += 60000;
  Shots set({"00000000000000a1", "00000000000000a2"});
  sendPhotos(dev, set);
  TEST_ASSERT_EQUAL_STRING_MESSAGE("From Mistral.", dev.out.text.c_str(), "the one that sees, over his order");
  TEST_ASSERT_EQUAL(2, (int)seenByMistral(dev).pixels);
  TEST_ASSERT_EQUAL_STRING("1001|From Mistral.", lastLine(dev).c_str());   // nothing to say
  dev.ms += 60000;
  dev.stored = &set;
  (void)message(dev, "and what about the weather?");
  TEST_ASSERT_EQUAL_STRING_MESSAGE("From Z.ai.", dev.out.text.c_str(), "photos of an earlier message change nothing");
  TEST_ASSERT_EQUAL_STRING_MESSAGE("1001|From Z.ai.", lastLine(dev).c_str(), "nor is anything said about them");
  orch::providerPark().clear();
}

// The same inside a turn: Claude answers, calls a tool, and fails; the round moves to the one that sees.
static void test_fbk1_a_round_with_photos_moves_to_a_backup_that_sees_first() {
  for (const bool photos : {true, false}) {
    Device dev;
    blindFirst(dev, false);
    Shots set({"00000000000000b1"});
    if (photos) sendPhotos(dev, set);
    else (void)message(dev, "hello");
    TEST_ASSERT_EQUAL_STRING(photos ? "From Mistral." : "From Z.ai.", dev.out.text.c_str());
    TEST_ASSERT_EQUAL_STRING(photos ? "1001|From Mistral." : "1001|From Z.ai.", lastLine(dev).c_str());
    orch::providerPark().clear();
  }
}

// None that sees is open: the answer comes, and the device says that the photos did not reach it.
static void test_fbk1_a_backup_that_saw_no_photo_is_said_by_the_device() {
  Device dev;
  blindFirst(dev);
  dev.fallbacks = {{"zai", kGlm}};   // read at each turn
  Shots one({"00000000000000c1"}), two({"00000000000000c2", "00000000000000c3"});
  sendPhotos(dev, one);
  const char kOne[] = "Heads-up: a backup answered without seeing your photo. Ask again when the main AI service is back.";
  const char kMany[] = "Heads-up: a backup answered without seeing your photos. Ask again when the main AI service is back.";
  TEST_ASSERT_EQUAL_STRING("From Z.ai.", dev.out.text.c_str());
  TEST_ASSERT_EQUAL_STRING((std::string("1001|") + kOne).c_str(), lastLine(dev).c_str());
  TEST_ASSERT_EQUAL_STRING_MESSAGE((std::string("1001|") + kOne).c_str(), dev.recorded.back().c_str(), "the conversation has it");
  dev.ms += 60000;
  sendPhotos(dev, two);
  TEST_ASSERT_EQUAL_STRING((std::string("1001|") + kMany).c_str(), lastLine(dev).c_str());
  dev.ms += 60000;
  const size_t before = dev.sent.size();
  (void)message(dev, "thanks");
  TEST_ASSERT_EQUAL_MESSAGE(before + 1, dev.sent.size(), "the answer alone: this message has no photos");
  orch::providerPark().clear();
}

// Six photos to a head with a limit of four: how many it had.
static void test_fbk1_a_backup_that_saw_some_of_the_photos_says_how_many() {
  Listed list(kMistralList);
  Device dev;
  dev.parkHead = true;
  dev.fallbacks = {{"mistral", "zai-glm-5-4"}};
  TEST_ASSERT_TRUE(dev.boot().ok());
  orch::providerPark().pause("anthropic", orch::kPauseProviderLimit);
  answerByHost(dev, {{"api.mistral.ai", sp::say("Pictures.")}});
  Shots set({"00000000000000d1", "00000000000000d2", "00000000000000d3", "00000000000000d4",
                                   "00000000000000d5", "00000000000000d6"});
  sendPhotos(dev, set);
  TEST_ASSERT_EQUAL(4, (int)seenByMistral(dev).pixels);
  TEST_ASSERT_EQUAL_STRING(
      "1001|Heads-up: a backup answered with only 4 of your 6 photos. Ask again when the main AI service is back.",
      lastLine(dev).c_str());
  orch::providerPark().clear();
}

// A refused key is told in the same message, the cause first; the notice of the episode still counts as told once.
static void test_fbk1_the_cause_and_the_photos_stand_in_one_message() {
  Device dev;
  blindFirst(dev, false);
  dev.fallbacks = {{"zai", kGlm}};   // read at each turn
  orch::providerPark().park("anthropic", orch::PaidSeam::Chat, 0, orch::ParkKind::Billing, 402, dev.ms);
  Shots set({"00000000000000e1"});
  sendPhotos(dev, set);
  const std::string line = lastLine(dev);
  TEST_ASSERT_TRUE_MESSAGE(has(line, "A backup answers for now."), line.c_str());
  TEST_ASSERT_TRUE_MESSAGE(has(line, "\nHeads-up: a backup answered without seeing your photo."), line.c_str());
  dev.ms += 60000;
  Shots again({"00000000000000e2"});
  sendPhotos(dev, again);
  TEST_ASSERT_EQUAL_STRING(
      "1001|Heads-up: a backup answered without seeing your photo. Ask again when the main AI service is back.",
      lastLine(dev).c_str());
  orch::providerPark().clear();
}

// Anyone else in the house is told no more of the backup than elsewhere.
static void test_fbk1_a_member_is_told_that_his_photo_was_not_seen() {
  Device dev;
  dev.parkHead = true;
  dev.fallbacks = {{"zai", kGlm}};
  TEST_ASSERT_TRUE(dev.boot("claude-haiku-5-5", "2002").ok());
  orch::providerPark().pause("anthropic", orch::kPauseProviderLimit);
  answerByHost(dev, {{"api.z.ai", sp::say("From Z.ai.")}});
  Shots set({"00000000000000e5"});
  dev.photos = &set;
  (void)message(dev, bracketsOf(set, "what is this?"), "2002");
  dev.photos = nullptr;
  TEST_ASSERT_EQUAL_STRING("From Z.ai.", dev.out.text.c_str());
  TEST_ASSERT_EQUAL_STRING("2002|Heads-up: this answer was written without seeing your photo. Ask again later.",
                           lastLine(dev).c_str());
  orch::providerPark().clear();
}

// A restart in the middle: the photos stand in the stored message, and the turn that is taken up again says the same.
static void test_fbk1_a_resumed_turn_says_that_its_photos_were_not_seen() {
  Device dev;
  dev.fallbacks = {{"zai", kGlm}};
  appendRuns = 0;
  addAppend(dev.reg);
  TEST_ASSERT_TRUE(dev.boot().ok());
  dev.model.push(sp::call("append_file", R"({"path":"budget/week47.csv","text":"2026-11-24,market,5.55\n"})"));
  dev.model.cutAt = 1;
  Shots set({"00000000000000e6", "00000000000000e7"});
  dev.photos = &set;
  bool cut = false;
  try {
    (void)dev.say(bracketsOf(set, "add the receipt"));
  } catch (const Cut&) {
    cut = true;
  }
  dev.photos = nullptr;
  TEST_ASSERT_TRUE(cut);
  dev.binding.release();   // the restart
  dev.ms += 30000;
  dev.stored = &set;
  answerByHost(dev, {{"api.z.ai", sp::say("Added.")}});
  TEST_ASSERT_TRUE(dev.boot().ok());
  TEST_ASSERT_EQUAL_INT((int)nimbus::orch::intents::BootAction::Resume, (int)dev.binding->lastResume().action);
  TEST_ASSERT_EQUAL(1, appendRuns);
  TEST_ASSERT_EQUAL_STRING(
      "1001|Heads-up: a backup answered without seeing your photos. Ask again when the main AI service is back.",
      lastLine(dev).c_str());
  orch::providerPark().clear();
}

// His own pick takes no photos: each came with its description, which the backup reads too. Nothing was lost by it.
static void test_fbk1_a_described_photo_is_not_missed() {
  Device dev;
  dev.provider = dev.headHost = "zai";
  dev.headModel = kGlm;
  dev.fallbacks = {{"mistral", "codestral-latest"}};
  TEST_ASSERT_TRUE(dev.boot(kGlm).ok());
  answerByHost(dev, {{"api.mistral.ai", sp::say("From Mistral.")}});
  Shots set({"00000000000000f1"});
  sendPhotos(dev, set);
  TEST_ASSERT_EQUAL_STRING("From Mistral.", dev.out.text.c_str());
  TEST_ASSERT_EQUAL_STRING("1001|From Mistral.", lastLine(dev).c_str());
  // One that sees stands behind it: it goes first, as it gets the photo itself.
  dev.ms += 60000;
  dev.fallbacks = {{"mistral", "codestral-latest"}, {"anthropic", "claude-haiku-5-5"}};   // read at each turn
  answerByHost(dev, {{"api.mistral.ai", sp::say("From Mistral.")}, {"api.anthropic.com", sp::say("From Claude.")}});
  Shots next({"00000000000000f2"});
  sendPhotos(dev, next);
  TEST_ASSERT_EQUAL_STRING("From Claude.", dev.out.text.c_str());
  TEST_ASSERT_TRUE(count(dev.model.last().body, "\"type\":\"image\"") >= 1);
  TEST_ASSERT_EQUAL_STRING("1001|From Claude.", lastLine(dev).c_str());
  orch::providerPark().clear();
}

// ---- nobody answers: he is told the whole of it, in one message (step 2) ---------------------------------------------------
const char kAppendCall[] = R"({"path":"budget/week47.csv","text":"2026-11-24,market,5.55\n"})";
const char kNoQuota[] = R"({"error":{"message":"QUOTA-WORDS","type":"insufficient_quota","code":"insufficient_quota"}})";

// The evening of 24 December: the main service at his monthly limit, one out of credit, one that does not answer, one with a
// fault. One message, each service once, no service's words.
static void test_fbk1_nobody_answers_and_he_reads_why_of_each() {
  Device dev;
  dev.parkHead = true;
  dev.fallbacks = {{"openai", "gpt-5.6-luna"}, {"mistral", "mistral-large-latest"}, {"zai", kGlm}};
  TEST_ASSERT_TRUE(dev.boot().ok());
  orch::providerPark().pause("anthropic", orch::kPauseProviderLimit);
  answerByHost(dev, {{"api.openai.com", sp::httpError(429, kNoQuota)}, {"api.mistral.ai", sp::transportCut(170000)}});
  TEST_ASSERT_EQUAL((int)plain::GateVerdict::StandIn, (int)message(dev, "what did I eat today?").verdict);
  TEST_ASSERT_EQUAL(1, (int)dev.sent.size());
  TEST_ASSERT_EQUAL_STRING(
      "1001|There's a problem at the AI service (Z.ai) right now. Try again in a minute. (ref A03-500)\n"
      "No other service answered. Anthropic is at the monthly limit you set. OpenAI is refusing this account, usually for its "
      "credit or a limit set on it. Mistral gave no answer in time.",
      lastLine(dev).c_str());
  TEST_ASSERT_EQUAL_STRING_MESSAGE(lastLine(dev).c_str(), dev.recorded.back().c_str(), "the conversation has it whole");
  for (const auto& kv : dev.card.files) TEST_ASSERT_FALSE_MESSAGE(has(kv.second, "QUOTA-WORDS"), kv.first.c_str());
  orch::providerPark().clear();
}

// What the turn had done is named from its stored calls. A member reads that too, and nothing of the services.
static void test_fbk1_what_was_done_before_nobody_answered_is_named() {
  for (const bool owner : {true, false}) {
    Device dev;
    appendRuns = 0;
    addAppend(dev.reg);
    dev.fallbacks = {{"openai", "gpt-5.6-luna"}};
    TEST_ASSERT_TRUE(dev.boot("claude-haiku-5-5", owner ? "1001" : "2002").ok());
    dev.model.push(sp::call("append_file", kAppendCall));
    dev.model.respondWith([](const sp::Recorded&, size_t) { return sp::httpError(500); });
    (void)message(dev, "add the market", owner ? "1001" : "2002");
    TEST_ASSERT_EQUAL(1, appendRuns);
    const std::string line = lastLine(dev), done = "\nAlready done: budget/week47.csv changed.";
    TEST_ASSERT_TRUE_MESSAGE(line.size() > done.size() && line.compare(line.size() - done.size(), done.size(), done) == 0, line.c_str());
    TEST_ASSERT_EQUAL_MESSAGE(owner, has(line, "\nNo other service answered. Anthropic has a problem right now."), line.c_str());
    TEST_ASSERT_EQUAL(1, (int)dev.sent.size());
    orch::providerPark().clear();
  }
}

// After three minutes of waiting for services that gave nothing no further one is started, and he reads that.
static void test_fbk1_after_three_minutes_of_waiting_no_further_service_is_asked() {
  Device dev;
  dev.fallbacks = {{"openai", "gpt-5.6-luna"}, {"mistral", "mistral-large-latest"}};
  TEST_ASSERT_TRUE(dev.boot().ok());
  answerByHost(dev, {{"api.anthropic.com", sp::transportCut(181000)}, {"api.openai.com", sp::say("Too late.")}});
  (void)message(dev, "hello");
  const std::vector<std::string> asked = hostsAsked(dev);
  TEST_ASSERT_EQUAL(1, (int)asked.size());
  TEST_ASSERT_EQUAL_STRING(
      "1001|No answer came from the AI service (Anthropic) in time. Send your message again. (ref A02)\n"
      "No other service answered. OpenAI wasn't asked, because it had taken too long. Mistral wasn't asked, because it had taken "
      "too long.",
      lastLine(dev).c_str());
  orch::providerPark().clear();
}

// A conversation over what the backup takes at once: it is passed over, and he reads that.
static void test_fbk1_a_backup_too_small_for_the_conversation_is_named() {
  Device dev;
  dev.fallbacks = {{"cumulo", "zai/glm-5.3"}};
  TEST_ASSERT_TRUE(dev.boot("claude-sonnet-5-5").ok());
  tx::HeadBudget small;
  TEST_ASSERT_TRUE(tx::budgetFor(tx::HeadKey{"cumulo", "zai/glm-5.3", true}, tx::kDefaultProfile, small).ok());
  dev.model.respondWith([](const sp::Recorded&, size_t) { return sp::say("Noted. " + std::string(11000, 'n')); });
  for (int i = 0; i < 12 && (i == 0 || dev.model.last().body.size() <= small.bodyCap); ++i) {
    TEST_ASSERT_TRUE(dev.say(std::string(11000, 'w')).ok());
    dev.ms += 60000;
  }
  TEST_ASSERT_TRUE_MESSAGE(dev.model.last().body.size() > small.bodyCap, "the conversation did not grow over the backup's size");
  answerByHost(dev, {});
  (void)message(dev, "and now?");
  TEST_ASSERT_EQUAL_STRING("1001|There's a problem at the AI service (Anthropic) right now. Try again in a minute. (ref A03-500)\n"
                           "No other service answered. Cumulo Nimbus can't take a conversation this long.",
                           lastLine(dev).c_str());
  orch::providerPark().clear();
}

// What a backup alone refuses, the size by its own count or the request, does not end the turn: the next one is asked.
static void test_fbk1_a_backup_that_refuses_the_request_is_passed() {
  struct {
    int status;
    const char* code;
  } const cases[] = {{400, "context_length_exceeded"}, {422, "unprocessable"}, {400, "bad_request"}};
  for (const auto& c : cases) {
    Device dev;
    dev.fallbacks = {{"openai", "gpt-5.6-luna"}, {"mistral", "mistral-large-latest"}};
    TEST_ASSERT_TRUE(dev.boot().ok());
    const std::string body = std::string(R"({"error":{"message":"No.","type":"invalid_request_error","code":")") + c.code + "\"}}";
    answerByHost(dev, {{"api.openai.com", sp::httpError(c.status, body)}, {"api.mistral.ai", sp::say("From Mistral.")}});
    (void)message(dev, "hello");
    TEST_ASSERT_EQUAL_STRING_MESSAGE("From Mistral.", dev.out.text.c_str(), c.code);
    orch::providerPark().clear();
  }
}

// With the setting off his other services are not asked, by his choice: the line of the one that failed stands alone.
static void test_fbk1_with_the_switch_off_the_failed_service_is_named_alone() {
  Device dev;
  dev.midFail = false;
  dev.fallbacks = {{"openai", "gpt-5.6-luna"}};
  TEST_ASSERT_TRUE(dev.boot().ok());
  answerByHost(dev, {});
  (void)message(dev, "hello");
  TEST_ASSERT_EQUAL_STRING("1001|There's a problem at the AI service (Anthropic) right now. Try again in a minute. (ref A03-500)",
                           lastLine(dev).c_str());
  orch::providerPark().clear();
}

// No service can be asked at all: his own message is told so each time, with why of each; a member's as before.
static void test_fbk1_a_message_nobody_can_answer_is_told_each_time() {
  Device dev;
  dev.parkHead = true;
  dev.fallbacks = {{"openai", "gpt-5.6-luna"}, {"mistral", "mistral-large-latest"}};
  TEST_ASSERT_TRUE(dev.boot().ok());
  orch::providerPark().pause("anthropic", orch::kPauseProviderLimit);
  orch::providerPark().pause("openai", orch::kPauseOwner);
  orch::providerPark().park("mistral", orch::PaidSeam::Chat, 0, orch::ParkKind::Billing, 402, dev.ms);
  dev.overBudget = true;
  const std::string whole =
      "Not answered: the monthly limit you set for the AI service (Anthropic) is reached. Raise it on the device's web page under "
      "Assistant > Usage.\nNo other service answered. OpenAI is paused. Mistral is out of credit.";
  for (int i = 0; i < 2; ++i) {
    const plain::MessageGate g = message(dev, "hello");
    TEST_ASSERT_EQUAL((int)plain::GateVerdict::Held, (int)g.verdict);
    TEST_ASSERT_EQUAL_STRING(whole.c_str(), g.line.c_str());
    TEST_ASSERT_EQUAL_STRING("", g.kept.c_str());
  }
  TEST_ASSERT_EQUAL_STRING(orch::frozenReplyTextOther().c_str(), message(dev, "hello", "2002").line.c_str());
  TEST_ASSERT_EQUAL_STRING("", message(dev, "hello?", "2002").line.c_str());
  TEST_ASSERT_EQUAL(0, (int)dev.model.requests().size());
  orch::providerPark().clear();
}

// The words of the done line, from the calls and their results as the conversation stores them.
static void test_fbk1_the_done_line_is_made_from_the_stored_calls() {
  std::vector<tx::Item> w;
  const auto add = [&w](const char* tool, const char* args, bool ok = true) {
    tx::Item c, r;
    c.kind = tx::ItemKind::Call;
    c.eff = true;
    r.kind = tx::ItemKind::Result;
    r.ok = ok;
    c.turn = r.turn = 7;
    c.n = r.n = tool;
    c.args = args;
    c.id = r.id = "c" + std::to_string(w.size());
    r.x = "the tool's own words";
    w.push_back(c), w.push_back(r);
  };
  TEST_ASSERT_EQUAL_STRING("", plain::doneLine(w).c_str());
  add("schedule", R"({"op":"list"})");
  TEST_ASSERT_EQUAL_STRING_MESSAGE("", plain::doneLine(w).c_str(), "a list changes nothing");
  add("append_file", R"({"path":"food/log.csv","text":"x"})");
  add("append_file", R"({"path":"food/log.csv","text":"y"})");
  add("send", R"({"kind":"text","chat":"2002","text":"private words"})");
  TEST_ASSERT_EQUAL_STRING("\nAlready done: food/log.csv changed, a message sent.", plain::doneLine(w).c_str());
  for (const char* p : {"a.txt", "b.txt", "c.txt", "d.txt"})
    add("write_file", (std::string(R"({"path":")") + p + R"(","text":"z"})").c_str());
  add("send", R"({"kind":"text","chat":"2002","text":"more"})");
  add("note", R"({"text":"n"})");
  add("schedule", R"({"op":"create","text":"r"})");
  add("device_control", R"({"action":{"type":"cfg","volume":3}})");
  add("agent_start", R"({"task":"t"})");
  add("send", R"({"kind":"text","chat":"2002","text":"lost"})", false);
  TEST_ASSERT_EQUAL_STRING(
      "\nAlready done: food/log.csv changed, a.txt changed, b.txt changed, 2 more files changed, 2 messages sent, a note changed, a "
      "reminder or routine changed, a setting changed, something else started or changed.",
      plain::doneLine(w).c_str());
}

static void run() {
  RUN_TEST(test_fbk1_nobody_answers_and_he_reads_why_of_each);
  RUN_TEST(test_fbk1_what_was_done_before_nobody_answered_is_named);
  RUN_TEST(test_fbk1_after_three_minutes_of_waiting_no_further_service_is_asked);
  RUN_TEST(test_fbk1_a_backup_too_small_for_the_conversation_is_named);
  RUN_TEST(test_fbk1_a_backup_that_refuses_the_request_is_passed);
  RUN_TEST(test_fbk1_with_the_switch_off_the_failed_service_is_named_alone);
  RUN_TEST(test_fbk1_a_message_nobody_can_answer_is_told_each_time);
  RUN_TEST(test_fbk1_the_done_line_is_made_from_the_stored_calls);
  RUN_TEST(test_fbk1_photos_go_to_a_backup_that_sees_them_first);
  RUN_TEST(test_fbk1_a_round_with_photos_moves_to_a_backup_that_sees_first);
  RUN_TEST(test_fbk1_a_backup_that_saw_no_photo_is_said_by_the_device);
  RUN_TEST(test_fbk1_a_backup_that_saw_some_of_the_photos_says_how_many);
  RUN_TEST(test_fbk1_the_cause_and_the_photos_stand_in_one_message);
  RUN_TEST(test_fbk1_a_member_is_told_that_his_photo_was_not_seen);
  RUN_TEST(test_fbk1_a_resumed_turn_says_that_its_photos_were_not_seen);
  RUN_TEST(test_fbk1_a_described_photo_is_not_missed);
  RUN_TEST(test_fbk1_the_list_then_the_table_then_the_name);
  RUN_TEST(test_fbk1_a_bad_photo_first_after_a_start_blinds_nobody);
  RUN_TEST(test_fbk1_the_name_rule_against_the_routers_list);
  RUN_TEST(test_fbk1_a_backup_that_sees_gets_the_photos_of_a_main_head_that_does_not);
  RUN_TEST(test_fbk1_a_main_heads_refusal_of_the_photos_is_not_the_backups);
  RUN_TEST(test_fbk1_the_routers_own_list_where_the_upstreams_says_nothing);
  RUN_TEST(test_fbk1_one_answer_to_whether_a_model_sees);
  RUN_TEST(test_fbk1_two_large_photos_in_a_long_conversation_reach_the_backup);
  RUN_TEST(test_fbk1_a_backup_with_a_row_of_its_own_gets_both_photos);
  RUN_TEST(test_fbk1_a_backup_its_providers_list_says_sees_gets_both_photos);
  RUN_TEST(test_fbk1_a_main_head_its_providers_list_says_sees_gets_both_photos);
  RUN_TEST(test_fbk1_a_refused_field_takes_no_photo_with_it);
}
}  // namespace fbk1
