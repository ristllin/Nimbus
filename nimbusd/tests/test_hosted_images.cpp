// test_hosted_images - lane E2-HST1 part 3 (design v6.5.0 B4, B9): a picture made on a Virtual Nimbus, end to end over the
// daemon's own parts and offline (a scripted head, an injected transport; no key is real, nothing is paid):
//   (a) in the web chat: the request over Cumulo, the stored file, and the answer that shows it: in GET /api/chat,
//       GET /api/replies and, after a reload, GET /api/mem/episodic;
//   (b) no request before the price was told, while paid calls are paused, or with no room for another picture;
//   (c) an answer that is no picture is never stored or shown, but counted; one over 3 MB neither;
//   (d) a stored picture is never replaced, a name is never given twice, also not after a delete, and its ending
//       follows its bytes, never the asked name;
//   (e) refusals by status and code: a way Cumulo does not have closes it until its next list, an empty wallet pauses
//       Cumulo, an own key's missing model gives way to the next one, no answer in time is counted and not asked again;
//   (f) in a Telegram chat the picture waits for `send`, the page shows nothing, and the file is its person's;
//   (g) two pictures in one turn, and a picture whose turn says nothing after it: each is shown once;
//   (j), (k) a picture or a photo read in words: over a Cumulo key alone too, and booked under who was asked;
//   (l) a photo nobody could read: no promise, no word of the owner's account to a member, and asked again in time;
//   (m) a service that takes too long over Cumulo, which ends the request in time and charges nothing;
//   (n) a small picture in an answer many times its size (OpenAI's "encrypted_edit_state") is kept and counted.
#include <algorithm>
#include <string>
#include <vector>

#include "ability_instance.h"
#include "nimbus/harness/plain/image_tool.h"
#include "report_turn.h"

namespace sp = harness_test::scripted;
namespace o = nimbus::orch;
namespace it = agent::plain::image_tool::tool_results;
namespace tr = agent::plain::texts::tool_results;
using harness_test::Exchange;
using ndtest::answer;
using ndtest::count;
using ndtest::has;
using o::Ability;
using o::AbilityState;

namespace {

const char kList[] =
    "{\"v\":1,\"abilities\":[{\"id\":\"image\",\"open\":true,\"via\":[{\"upstream\":\"openai\",\"path\":"
    "\"/v1/images/generations\",\"model\":\"gpt-image-2.5-flare\",\"quality\":\"medium\",\"micro_usd\":13200,\"credits\":2,"
    "\"credits_max\":8}]}]}";
const char kImages[] = "/v1/images/generations";
const char kUsage[] = "{\"input_tokens\":20,\"output_tokens\":439,\"total_tokens\":459}";
const std::string kJpeg = std::string("\xFF\xD8\xFF\xE0\x00\x10JFIF", 10) + std::string(300, 'j');
const std::string kPng = std::string("\x89PNG\r\n\x1A\n", 8) + std::string(300, 'p');

std::string base64(const std::string& raw) {
  std::string out;
  for (size_t i = 0; i < agent::base64Len(raw.size()); ++i)
    out += agent::detail::b64At(reinterpret_cast<const uint8_t*>(raw.data()), raw.size(), i);
  return out;
}
// `state`: how long OpenAI's "encrypted_edit_state" is, which stands between the picture and the usage (28 Dec 2026).
Exchange picture(const std::string& bytes, const char* host = nimbusd::kCumuloHost, bool usage = true, size_t state = 0) {
  return answer(host, kImages, 200, "{\"created\":1,\"data\":[{\"b64_json\":\"" + base64(bytes) + "\"" +
                                       (state ? ",\"encrypted_edit_state\":\"" + std::string(state, 'A') + "\"" : std::string()) + "}]" +
                                       (usage ? std::string(",\"usage\":") + kUsage : std::string()) + "}");
}

struct Inst : ndtest::AbilityInst {
  explicit Inst(const std::string& tag, const char* env = "CUMULO_API_KEY") : AbilityInst(tag, env) { http.slowPath = kImages; }
  void list(int status = 200, const std::string& body = kList) { AbilityInst::list(status, body); }
  void ready() {
    list();
    told();
  }
  static std::string ask(const std::string& args) { return "{\"name\":\"image_generate\",\"args\":" + args + "}"; }
  // One turn in which the head asks for a picture and then says `reply`. The tool's result, as the head read it.
  std::string turn(const std::string& args, const std::string& chat = "owner", const std::string& reply = "Here it is.") {
    model.push(sp::call("more", ask(args)));
    model.push(sp::say(reply));
    (void)host->say(chat, "Make me a picture.", chat == "owner" ? "web" : "tg");
    return ndtest::plain(model.last().body);
  }
  std::string ring() const { return ndtest::plain(AbilityInst::ring()); }
  size_t paid() const { return sentTo(kImages); }
  const agent::HttpRequest& lastPaid() const { return lastTo(kImages); }
  std::vector<std::string> stored() const {
    std::vector<std::string> out;
    for (const auto* e : rig->files().store().list("images")) out.push_back("images/" + ndtest::plain(o::plainCopy(e->name)));
    return out;
  }
  bool holds(const std::string& name, const std::string& bytes) const {
    for (const std::string& n : named(name)) {
      std::string got;
      if (rig->files().fetch("images", n, got) && got == bytes) return true;
    }
    return false;
  }
  // The stored names in images/ whose readable part is `name`.
  std::vector<std::string> named(const std::string& name) const {
    std::vector<std::string> out;
    for (const auto* e : rig->files().store().list("images"))
      if (ndtest::plain(o::plainCopy(e->name)) == name) out.push_back(o::plainCopy(e->name));
    return out;
  }
};

const char kCat[] = "{\"prompt\":\"A red cat\",\"path\":\"images/cat.png\"}";

// A message sent on the page, and what the page reads once its turn is over.
std::string askedOnPage(Inst& i, const std::string& form) {
  i.eng->start();
  JsonDocument d;
  (void)deserializeJson(d, i.call("POST", "/api/chat", form).body);
  const std::string turn = std::to_string(d["turn"] | 0u);
  std::string got;
  for (int k = 0; k < 400 && !has(got, "\"done\":true"); ++k) {
    std::this_thread::sleep_for(std::chrono::milliseconds(25));
    got = i.call("GET", "/api/chat?turn=" + turn).body;
  }
  i.eng->stop();
  return ndtest::plain(got);
}

void requestOverCumulo(ndtest::Ctx& c, const agent::HttpRequest& r) {
  c.ok(r.host == nimbusd::kCumuloHost && r.path == "/router/openai/v1/images/generations" && r.method == "POST", "over Cumulo: " + r.host + r.path);
  c.ok(has(r.body, "\"model\":\"gpt-image-2.5-flare\"") && has(r.body, "\"quality\":\"medium\"") &&
           has(r.body, "\"size\":\"1536x1024\"") && has(r.body, "\"output_format\":\"jpeg\""),
       "Cumulo's own picture model, whatever the assistant named: " + r.body);
  bool keyed = false;
  for (const auto& h : r.headers) keyed = keyed || (h.first == "Authorization" && h.second == "Bearer cumulo_sk_test_ability");
  c.ok(keyed, "with the Cumulo key");
  c.ok(r.timeoutMs <= 90000 && r.timeoutMs > 80000, "and 90 seconds at most");
  c.eq(ndtest::deadlineOf(r), std::to_string(r.timeoutMs - 5000), "Cumulo is told to end it before nobody waits any more");
}

void caseWeb(ndtest::Ctx& c) {
  std::printf("  (a) a picture in the web chat\n");
  Inst i("him-a");
  c.eq(i.started, "", "the host starts");
  i.ready();
  c.ok(i.rig->abilityState(Ability::ImageMake) == AbilityState::Ok, "with Cumulo's list and the price told, pictures are open");
  i.http.script.push_back(picture(kJpeg));
  i.model.push(sp::call("more", Inst::ask("{\"prompt\":\"A red cat\",\"model\":\"gpt-image-1\",\"size\":\"1536x1024\"}")));
  i.model.push(sp::say("Here is your cat."));
  const std::string got = askedOnPage(i, "text=draw%20a%20cat");
  c.eqi((long)i.paid(), 1, "one request");
  requestOverCumulo(c, i.lastPaid());
  c.ok(i.stored() == std::vector<std::string>{"images/a-red-cat.jpg"} && i.holds("a-red-cat.jpg", kJpeg),
       "it is stored under the words it was asked with");
  c.ok(has(ndtest::plain(i.model.last().body), "saved images/a-red-cat.jpg (310 bytes, 1536x1024, ") && has(i.model.last().body, "It shows in this chat with the answer."),
       "the head reads where it is and that it shows");
  c.ok(has(got, "\"reply\":\"Here is your cat.\"") && has(got, "\"file\":\"images/a-red-cat.jpg\""), "the answer of this turn carries it: " + got);
  const std::string ring = i.call("GET", "/api/replies").status == 404 ? i.ring() : ndtest::plain(i.call("GET", "/api/replies").body);
  c.ok(has(ring, "\"text\":\"Here is your cat.\",\"file\":\"images/a-red-cat.jpg\""), "and so does its entry: " + ring);
  i.eng.reset(new nimbusd::EngineThread(i.rig.get()));
  i.api.reset(new nimbusd::WebApi(i.rig.get(), i.eng.get(), &i.replies));
  i.eng->start();
  const std::string rows = ndtest::plain(i.call("GET", "/api/mem/episodic?limit=20").body);
  c.eqi((long)count(rows, "\"file\":\"images/a-red-cat.jpg\""), 1, "after a reload its row still names it, once: " + rows);
  c.ok(i.counted() == 1 && i.meter().second == "cumulo", "and it counts once toward the limits, as Cumulo's");
  c.eqi((long)i.counts(), 20000 - 13270, "with what the two credits it takes are more than its tokens cost");
}

void caseNoRequest(ndtest::Ctx& c) {
  std::printf("  (b) no request: not told, paused, no room\n");
  Inst i("him-b");
  std::string r = i.turn(kCat);
  c.ok(has(r, tr::kAbilityPaused), "Cumulo's list was not read yet: a call by name reads that it is not there for now");
  i.list(404, "{}");
  r = i.turn(kCat);
  c.ok(has(r, tr::kImageNotOffered), "no list: a call by name reads that Cumulo does not offer it");
  i.list();
  r = i.turn(kCat);
  c.ok(has(r, tr::kAbilityNotTold) && i.paid() == 0, "the price was not told yet: no request");
  i.told();
  std::string err;
  const std::string big(3u * 1024 * 1024, 'x');
  for (int k = 0; k < 16; ++k) c.ok(i.rig->files().put("photos", "p" + std::to_string(k) + ".bin", big, err), "a big file is stored " + err);
  r = i.turn(kCat);
  c.ok(i.paid() == 0 && has(r, "there is no room for more pictures"), "48 MB of files: no request");
  for (int k = 0; k < 2; ++k) (void)i.rig->files().remove("photos", "p" + std::to_string(k) + ".bin");
  i.http.script.push_back(picture(kJpeg));
  r = i.turn(kCat);
  c.ok(i.paid() == 1 && has(r, "saved images/cat.jpg"), "with room again it is made");
  i.limitAt() = 1;
  o::Principal owner;
  owner.role = o::Role::Admin;
  owner.owner = true;
  JsonDocument a;
  (void)deserializeJson(a, kCat);
  const o::ToolResult paused = i.host->registry().dispatch("image_generate", a.as<JsonObjectConst>(), owner);
  c.ok(!paused.success && i.paid() == 1, "paid calls paused: no request: " + paused.error);
}

void caseNoPicture(ndtest::Ctx& c) {
  std::printf("  (c) an answer that is no picture\n");
  Inst i("him-c");
  i.ready();
  const std::string html = "<!DOCTYPE html><script>alert(1)</script>";
  const std::string svg = "<svg xmlns=\"http://www.w3.org/2000/svg\"><script>1</script></svg>";
  for (const std::string& bad : {html, svg}) {
    const int before = i.counted();
    i.http.script.push_back(picture(bad));
    const std::string r = i.turn(kCat);
    c.ok(has(r, "no picture made: the answer held no picture"), "the head reads that there is none");
    c.ok(i.stored().empty() && !has(i.ring(), "\"file\""), "nothing is stored, nothing is shown");
    c.eqi(i.counted(), before + 1, "it was paid, so it is counted");
  }
  const int before = i.counted();
  i.http.script.push_back(picture(kJpeg + std::string(3u * 1024 * 1024, 'j')));
  c.ok(has(i.turn(kCat), "it is larger than 3 MB") && i.stored().empty() && i.counted() == before + 1, "over 3 MB: not stored, counted");
}

// What OpenAI sends beside a picture can be many times its size: the picture counts, not the answer around it.
void caseLongAnswer(ndtest::Ctx& c) {
  std::printf("  (n) a small picture in a long answer\n");
  Inst i("him-n", "OPENAI_API_KEY");
  i.told();
  const struct { size_t state; bool usage; const char* what; } rows[] = {
      {1333964, true, "1.3 MB beside it, as a picture in medium"},
      {2538000, true, "2.5 MB, as a wide one in high"},
      {8u * 1024 * 1024, true, "8 MB"},
      {20u * 1024 * 1024, false, "20 MB, where the reading stops before the usage"}};
  for (const auto& row : rows) {
    const int before = i.counted();
    const size_t had = i.stored().size();
    i.http.script.push_back(picture(kJpeg, "api.openai.com", true, row.state));
    const std::string r = i.turn(kCat);
    c.ok(has(r, "saved images/cat") && i.stored().size() == had + 1, std::string("kept: ") + row.what);
    c.ok(!has(r, "larger than"), std::string("and not called too large: ") + row.what);
    c.eqi(i.counted(), before + 1, std::string("counted once: ") + row.what);
    c.eqi((long)i.counts(), row.usage ? 0 : 13200, std::string("by its usage where that was read, else what the table says: ") + row.what);
  }
}

void caseNames(ndtest::Ctx& c) {
  std::printf("  (d) names\n");
  Inst i("him-d");
  i.ready();
  std::string err;
  c.ok(i.rig->files().put("images", "cat.jpg", "the owner's own", err), "a file of that name is there " + err);
  i.http.script.push_back(picture(kJpeg));
  std::string own;
  c.ok(has(i.turn(kCat), "saved images/cat.jpg") && i.named("cat.jpg").size() == 2 && i.holds("cat.jpg", kJpeg) &&
           i.rig->files().fetch("images", "cat.jpg", own) && own == "the owner's own",
       "it takes a free name; the file that was there stays");
  const std::string before = i.ring();
  i.http.script.push_back(picture(kPng));
  const std::string r = i.turn("{\"prompt\":\"x\",\"path\":\"art/dog.jpg\"}");
  c.ok(has(r, "saved art/dog.png"), "a PNG is a .png whatever was asked");
  c.ok(has(r.substr(r.rfind("saved art/dog.png")), "It is in the Files list on ") && !has(i.ring(), "art/dog.png") && has(i.ring(), "Here it is."),
       "in a folder the page does not draw: the assistant reads where it is, and the answer names no picture: " + i.ring());
}

// The name is asked for after the picture was paid for: the store takes it, however long the words were.
void caseLongName(ndtest::Ctx& c) {
  std::printf("  (d) a long prompt\n");
  Inst i("him-d3");
  i.ready();
  const std::string words = "an old lighthouse on a cliff in heavy rain at night with a red door and two gulls";
  i.http.script.push_back(picture(kJpeg));
  const std::string r = i.turn("{\"prompt\":\"" + words + "\"}");
  c.ok(i.stored().size() == 1 && has(r, "saved images/an-old-lighthouse-on-a-cliff"), "it is stored, under the beginning of its words: " + r.substr(r.rfind("tool_result")));
}

// An answer names its picture. When that one is deleted, the next picture of the same words, in another person's chat,
// does not take its name: the old answer would show it.
void caseNeverTwice(ndtest::Ctx& c) {
  std::printf("  (d) a deleted picture's name is not given again\n");
  for (const char* ask : {"{\"prompt\":\"A red cat\"}", kCat}) {
    Inst i("him-d2");
    i.ready();
    std::string err;
    (void)i.rig->telegramAccess().approve("777", "Sam", err);
    const std::string stem = ask == kCat ? "cat.jpg" : "a-red-cat.jpg";
    std::vector<std::string> given;
    for (int k = 0; k < 3; ++k) {
      i.http.script.push_back(picture(kJpeg + std::to_string(k)));
      (void)i.turn(ask, k ? "777" : "owner");
      const std::vector<std::string> now = i.named(stem);
      c.eqi((long)now.size(), 1, "one is stored as " + stem);
      if (now.empty()) return;
      c.ok(std::count(given.begin(), given.end(), now[0]) == 0, "under a name of its own: " + now[0]);
      given.push_back(now[0]);
      c.ok(i.rig->files().remove("images", now[0]), "and is deleted");
    }
    i.eng->start();
    const std::string rows = i.call("GET", "/api/mem/episodic?limit=20").body;
    const int got = i.call("GET", "/api/files/dl?project=images&name=" + given[0]).status;
    i.eng->stop();
    c.ok(has(rows, "\"file\":\"images/" + given[0] + "\"") && got == 404, "the first answer still names the first one, which is gone: " + std::to_string(got));
  }
}

void refusedByCumulo(ndtest::Ctx& c) {
  Inst i("him-e1");
  i.ready();
  i.http.script.push_back(answer(nimbusd::kCumuloHost, kImages, 403, "{\"error\":\"forbidden\",\"reason\":\"model_not_priced\"}"));
  const std::string r = i.turn(kCat);
  c.ok(has(r, "no picture made: ") && i.paid() == 1, "Cumulo has no price for it: one request, one plain line");
  c.ok(i.rig->abilityState(Ability::ImageMake) != AbilityState::Ok && !o::providerPark().isParked("cumulo"),
       "pictures are closed; Cumulo itself is not paused");
  i.list();
  c.ok(i.rig->abilityState(Ability::ImageMake) == AbilityState::Ok, "its next list opens them again");
  i.http.script.push_back(answer(nimbusd::kCumuloHost, kImages, 402, "{\"error\":\"payment_required\",\"reason\":\"insufficient_credits\"}"));
  (void)i.turn(kCat);
  c.ok(i.paid() == 2 && o::providerPark().isParked("cumulo") && i.counted() == 0, "an empty wallet pauses Cumulo; nothing is counted");
  (void)i.turn(kCat);
  c.ok(i.paid() == 2, "and it is not asked again");
  o::AbilityRoute way;
  way.known = true;
  way.who = o::Who::Cumulo;
  way.path = kImages;
  const nimbusd::PaidAnswer a = nimbusd::postPaid(i.rig->paidDoor(), way, o::PaidSeam::ImageGen, nimbusd::PaidPost());
  c.ok(a.end == nimbusd::PaidAnswer::End::Parked && a.account && !a.parked.empty() && i.paid() == 2, "a request that was on its way when the pause came is not sent either: " + a.parked);
}

// What Cumulo says of the account is the owner's to read.
void refusedToMember(ndtest::Ctx& c) {
  Inst i("him-e3");
  i.ready();
  std::string err;
  c.ok(i.rig->telegramAccess().approve("777", "Sam", err), "a member " + err);
  const Exchange held = answer(nimbusd::kCumuloHost, kImages, 429, "{\"error\":\"rate_limited\",\"reason\":\"credits_held_in_flight\"}");
  i.http.script.push_back(held);
  std::string r = i.turn(kCat, "777");
  c.ok(i.paid() == 1 && has(r, "tool unavailable: image_generate") && !has(r, "credits_held_in_flight") && !has(r.substr(r.rfind("tool_result")), "Cumulo"),
       "a member's assistant does not: " + r.substr(r.rfind("tool_result")));
  i.http.script.push_back(held);
  r = i.turn(kCat);
  c.ok(i.paid() == 2 && has(r, "credits_held_in_flight"), "his own does");
}

void refusedByOpenAi(ndtest::Ctx& c) {
  {
    Inst i("him-e4", "OPENAI_API_KEY");
    i.told();
    i.http.script.push_back(answer("api.openai.com", kImages, 403, "{\"error\":{\"code\":\"model_not_found\"}}"));
    i.http.script.push_back(picture(kJpeg, "api.openai.com"));
    c.ok(has(i.turn(kCat), "saved images/cat.jpg") && i.paid() == 2, "403 for one model: the next one is asked, the key is not paused");
  }
  {
    Inst i("him-e2", "OPENAI_API_KEY");
    c.ok(has(i.turn(kCat), tr::kAbilityNotTold) && i.paid() == 0, "an own OpenAI key: an instance never made a picture, so its price comes first");
    i.told();
    c.ok(i.rig->abilityState(Ability::ImageMake) == AbilityState::Ok && has(i.ring(), "with your OpenAI key"), "then they are open");
    i.http.script.push_back(answer("api.openai.com", kImages, 404, "{\"error\":{\"code\":\"model_not_found\",\"message\":\"no\"}}"));
    i.http.script.push_back(picture(kJpeg, "api.openai.com"));
    c.ok(has(i.turn(kCat), "saved images/cat.jpg") && i.paid() == 2 && i.lastPaid().path == kImages, "a model that is gone gives way to the next one");
    const int before = i.counted();
    i.http.script.push_back(harness_test::transportCut(0, "Timeout was reached: no response"));
    c.ok(has(i.turn(kCat), "no answer in time") && i.paid() == 3 && i.counted() == before + 1, "no answer in time: said, counted, not asked again");
    i.http.script.push_back(harness_test::transportCut(0, "connect failed: no route"));
    c.ok(has(i.turn(kCat), "no picture made: ") && i.paid() == 4 && i.counted() == before + 1, "a request that never left is not counted");
    i.http.script.push_back(answer("api.openai.com", kImages, 400, "{\"error\":{\"code\":\"moderation_blocked\",\"message\":\"no\"}}"));
    c.ok(has(i.turn(kCat), "moderation_blocked") && i.paid() == 5 && !o::providerPark().isParked("openai"),
         "a prompt that is refused: its code, and no pause");
  }
}

// Pictures are refused for the owner's own key: pictures close, the chat does not, and only the owner reads why.
void refusedKey(ndtest::Ctx& c) {
  {
    Inst i("him-e6", "OPENAI_API_KEY");
    i.told();
    i.http.script.push_back(answer("api.openai.com", kImages, 403, "{\"error\":{\"code\":\"insufficient_permissions\"}}"));
    (void)i.turn(kCat);
    c.ok(i.paid() == 1 && i.rig->abilityState(Ability::ImageMake) == AbilityState::Paused, "a key that may not make pictures: they are paused, as on a device");
    c.ok(i.rig->abilityState(Ability::Search) == AbilityState::Ok, "the chat and the search over the same key are not");
    const std::string r = i.turn(kCat);
    c.ok(i.paid() == 1 && has(r.substr(r.rfind("tool_result")), tr::kAbilityPaused), "a call by name reads that, without a request: " + r.substr(r.rfind("tool_result")));
  }
  for (const char* chat : {"777", "owner"}) {
    Inst i("him-e7", "OPENAI_API_KEY");
    i.told();
    std::string err;
    (void)i.rig->telegramAccess().approve("777", "Sam", err);
    for (int k = 0; k < 2; ++k) i.http.script.push_back(answer("api.openai.com", kImages, 403, "{\"error\":{\"code\":\"model_not_found\"}}"));
    std::string r = i.turn(kCat, chat);
    r = r.substr(r.rfind("tool_result"));
    if (std::string(chat) == "owner") c.ok(i.paid() == 2 && has(r, "HTTP 403 (model_not_found)"), "no picture model for this key: the owner's assistant reads it: " + r);
    else c.ok(i.paid() == 2 && has(r, "tool unavailable: image_generate") && !has(r, "403") && !has(r, "model_not_found"), "a member's reads the neutral words: " + r);
  }
}

// A model the assistant names on an own key is asked for once and first, then the table's own.
void namedModel(ndtest::Ctx& c) {
  Inst i("him-e5", "OPENAI_API_KEY");
  i.told();
  const Exchange gone = answer("api.openai.com", kImages, 404, "{\"error\":{\"code\":\"model_not_found\"}}");
  i.http.script.push_back(gone);
  i.http.script.push_back(gone);
  i.http.script.push_back(picture(kJpeg, "api.openai.com"));
  c.ok(has(i.turn("{\"prompt\":\"A red cat\",\"model\":\"gpt-image-9\"}"), "saved images/a-red-cat.jpg"), "a picture all the same");
  std::string asked;
  for (const agent::HttpRequest& r : i.http.seen) {
    JsonDocument d;
    if (r.path == kImages && !deserializeJson(d, r.body)) asked += (d["model"] | "") + std::string(" ");
  }
  c.eq(asked, "gpt-image-9 " + o::abilityRoute(Ability::ImageMake, i.rig->abilityView(), 0).model + " " +
                  o::abilityRoute(Ability::ImageMake, i.rig->abilityView(), 1).model + " ", "the named one once, then each of the table's");
}

void caseRefusals(ndtest::Ctx& c) {
  std::printf("  (e) refusals\n");
  refusedByCumulo(c);
  refusedToMember(c);
  refusedByOpenAi(c);
  refusedKey(c);
  namedModel(c);
}

void caseTelegram(ndtest::Ctx& c) {
  std::printf("  (f) in a Telegram chat\n");
  Inst i("him-f");
  i.ready();
  std::string err;
  c.ok(i.rig->telegramAccess().approve("777", "Sam", err), "a member " + err);
  i.http.script.push_back(picture(kJpeg));
  const std::string r = i.turn(kCat, "777");
  c.ok(has(r, "saved images/cat.jpg") && has(r, "its path works with send, kind photo"), "the head reads that it is not sent yet");
  c.eqi((long)i.signs.size(), 3, "the chat shows typing before each of the two requests and before the picture");
  for (const auto& s : i.signs) c.ok(s.first == "777" && s.second == "typing", "in that chat alone: " + s.first + " " + s.second);
  c.ok(!has(i.ring(), "\"file\""), "no entry of the page carries it");
  const std::vector<std::string> cat = i.named("cat.jpg");
  c.eqi((long)cat.size(), 1, "one is stored");
  if (cat.empty()) return;
  const o::FileEntry* e = i.rig->files().store().find("images", cat[0].c_str());
  c.ok(e && !e->owner.empty(), "the file is the member's, not the owner's");
  i.model.push(sp::call("send", "{\"kind\":\"photo\",\"path\":\"images/" + cat[0] + "\"}"));
  i.model.push(sp::say("Sent."));
  (void)i.host->say("777", "send it", "tg");
  c.ok(i.uploads == std::vector<std::string>{"777 photo " + cat[0]}, "send takes the path");
  i.signs.clear();
  i.http.script.push_back(picture(kPng));
  (void)i.turn(kCat);
  c.ok(i.signs.empty(), "the web chat has its own sign");
}

void caseSeveral(ndtest::Ctx& c) {
  std::printf("  (g) several, and one without an answer\n");
  Inst i("him-g");
  i.ready();
  i.http.script.push_back(picture(kJpeg));
  i.http.script.push_back(picture(kPng));
  i.model.push(sp::call("more", Inst::ask("{\"prompt\":\"one\"}")));
  i.model.push(sp::call("more", Inst::ask("{\"prompt\":\"two\"}")));
  i.model.push(sp::say("Two of them."));
  (void)i.host->say("owner", "two pictures", "web");
  std::string ring = i.ring();
  c.ok(count(ring, "\"file\":\"images/one.jpg\"") == 1 && has(ring, "\"text\":\"Two of them.\",\"file\":\"images/two.png\""),
       "each is shown once, the last with the answer: " + ring);
  i.http.script.push_back(picture(kJpeg));
  i.model.push(sp::call("more", Inst::ask("{\"prompt\":\"three\"}")));
  (void)i.host->say("owner", "and a third", "web");   // the script has no answer for the head: the turn fails
  i.model.push(sp::say("Hello."));
  (void)i.host->say("owner", "hi", "web");
  ring = i.ring();
  c.ok(count(ring, "\"file\":\"images/three.jpg\"") == 1 && !has(ring, "\"text\":\"Hello.\",\"file\""),
       "a turn that broke off still shows its picture, and the next answer does not: " + ring);
}

void caseShown(ndtest::Ctx& c) {
  std::printf("  (h) where a picture shows, and where it does not\n");
  {   // the picture that reaches the limit: the turn stops, what was paid for is still shown
    Inst i("him-h1");
    i.ready();
    i.limitAt() = 1;
    i.http.script.push_back(picture(kJpeg));
    (void)i.turn(kCat);
    c.ok(count(i.ring(), "\"file\":\"images/cat.jpg\"") == 1 && has(i.ring(), nimbusd::kPausedLine), "it shows with the pause line: " + i.ring());
    i.eng->start();
    const std::string rows = ndtest::plain(i.call("GET", "/api/mem/episodic?limit=20").body);
    i.eng->stop();
    c.eqi((long)count(rows, "\"file\":\"images/cat.jpg\""), 1, "and once in the history: " + rows);
  }
  {   // a call from no turn, a helper's report turn that says nothing
    Inst i("him-h2");
    i.ready();
    i.http.script.push_back(picture(kJpeg));
    o::Principal owner;
    owner.role = o::Role::Admin;
    owner.owner = true;
    const std::string out = ndtest::plain(i.host->mcpCall("{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"tools/call\",\"params\":" +
                                                std::string("{\"name\":\"image_generate\",\"arguments\":") + kCat + "}}", owner));
    c.ok(has(out, "saved images/cat.jpg") && has(out, "It is in the Files list on "), "from no turn it is in the Files list: " + out);
    c.ok(!has(i.ring(), "\"file\""), "and in no chat");
    i.http.script.push_back(picture(kPng));
    i.model.push(sp::call("more", Inst::ask("{\"prompt\":\"quiet\"}")));
    i.model.push(sp::say(" \n"));
    (void)ndtest::reportTurn(*i.host, "owner", "job0007", "Three shops sell oolong.");
    c.ok(i.holds("quiet.png", kPng) && !has(i.ring(), "\"text\":\"images/quiet.png\""), "a turn nobody started never sends a picture alone: " + i.ring());
    c.ok(!nimbusd::replyPictures().waiting("owner"), "and leaves none for the next answer");
  }
  {   // only an answer's row can name one, and only a picture
    Inst i("him-h3");
    (void)i.rig->captureEngine2Row("owner", "user", "hi", "from:Eve,file:images/x.jpg,e2");
    (void)i.rig->captureEngine2Row("owner", "assistant", "a", "e2,file:notes/x.html");
    (void)i.rig->captureEngine2Row("owner", "assistant", "b", "e2,file:../x.jpg");
    i.eng->start();
    const std::string rows = i.call("GET", "/api/mem/episodic?limit=20").body;
    i.eng->stop();
    c.ok(has(rows, "from:Eve") && !has(rows, "\"file\":"), "no person's row, no page, no path outside: " + rows);
  }
}

void caseDescribe(ndtest::Ctx& c) {
  std::printf("  (i) describe, and one clock\n");
  Inst i("him-i", "OPENAI_API_KEY");
  i.told();
  i.http.script.push_back(picture(kJpeg, "api.openai.com"));
  i.http.script.push_back(answer("api.openai.com", "/v1/", 200,
                                 "{\"output\":[{\"type\":\"message\",\"content\":[{\"type\":\"output_text\",\"text\":\"A red cat on a wall.\"}]}],"
                                 "\"choices\":[{\"message\":{\"content\":\"A red cat on a wall.\"}}],\"usage\":{\"input_tokens\":9,\"output_tokens\":5}}"));
  std::string r = i.turn("{\"prompt\":\"A red cat\",\"path\":\"images/cat.png\",\"describe\":true}");
  c.ok(has(r, "bytes, 1024x1024, ") && has(r, ")\\nA red cat on a wall."), "the head reads what it shows: " + r.substr(r.size() > 900 ? r.size() - 900 : 0));
  i.http.script.push_back(answer("api.openai.com", kImages, 404, "{\"error\":{\"code\":\"model_not_found\"}}"));
  i.http.takesS = 70;
  i.http.script.push_back(picture(kJpeg, "api.openai.com"));
  (void)i.turn(kCat);
  c.ok(i.lastPaid().timeoutMs <= 20000 && i.lastPaid().timeoutMs > 11000, "a second try has what is left of the 90 seconds: " + std::to_string(i.lastPaid().timeoutMs));
  c.eq(ndtest::deadlineOf(i.lastPaid()), "", "OpenAI itself is told no deadline");
  i.http.script.push_back(answer("api.openai.com", kImages, 404, "{\"error\":{\"code\":\"model_not_found\"}}"));
  i.http.takesS = 81;
  const size_t before = i.paid();
  r = i.turn(kCat);
  c.ok(i.paid() == before + 1 && has(r.substr(r.rfind("tool_result")), it::kNoAnswer), "nine seconds are too few for one");
}

// The service took too long, and Cumulo ended the request at the time it was given.
void caseTooSlow(ndtest::Ctx& c) {
  std::printf("  (m) too slow over Cumulo\n");
  Inst i("him-m");
  i.ready();
  std::string err;
  c.ok(i.rig->telegramAccess().approve("777", "Sam", err), "a member " + err);
  for (const char* chat : {"owner", "777"}) {
    const size_t before = i.paid();
    i.http.script.push_back(answer(nimbusd::kCumuloHost, kImages, 504, ndtest::timedOut()));
    const std::string r = i.turn(kCat, chat), result = r.substr(r.rfind("tool_result"));
    c.ok(i.paid() == before + 1 && i.counted() == 0 && has(result, it::kNoAnswer) && !has(result, "refused"),
         std::string(chat) + ": no answer in time, asked once, nothing counted: " + result);
  }
  c.ok(i.rig->abilityState(Ability::ImageMake) == AbilityState::Ok, "and pictures go on");
}

// What a photo read in words costs, booked as it is paid, on the service that was asked: no turn of engine 2 takes it later.
struct Booked {
  static std::vector<std::string>& all() {
    static std::vector<std::string> v;
    return v;
  }
  Booked() {
    all().clear();
    o::installSeamMeter(+[](o::SpendSeam seam, const char* provider, const o::TurnSpend& t, uint64_t) {
      for (size_t k = 0; seam == o::SpendSeam::VisionFallback && k < t.n; ++k)
        all().push_back(std::string(provider) + " " + t.slot[k].model + " " + std::to_string(t.slot[k].in) + "+" + std::to_string(t.slot[k].out));
    });
  }
  ~Booked() { o::installSeamMeter(nullptr); }
  static std::string text() {
    std::string out;
    for (const std::string& s : all()) out += s + ";";
    return out;
  }
};
const char kSaid[] = "{\"choices\":[{\"message\":{\"content\":\"A red cat.\"}}],\"usage\":{\"prompt_tokens\":900,\"completion_tokens\":50}}";
const char kRead[] = "/router/openai/v1/chat/completions";
// Who reads a photo in words, as its cost is booked: over Cumulo the model of Cumulo's own row (ruling 710).
std::string reader(bool routed) { return routed ? "cumulo openai/gpt-5.6-luna" : std::string("openai ") + agent::vision::captionModel("openai"); }

void caseBooked(ndtest::Ctx& c) {
  std::printf("  (j) a picture read in words, on an OpenAI key and on a Cumulo key alone\n");
  for (const bool routed : {false, true}) {
    const char* const host = routed ? nimbusd::kCumuloHost : "api.openai.com";
    Inst i(routed ? "him-j2" : "him-j1", routed ? "CUMULO_API_KEY" : "OPENAI_API_KEY");
    if (routed) i.list();
    i.told();
    const Booked booked;
    i.http.script.push_back(picture(kJpeg, host));
    i.http.script.push_back(answer(host, routed ? kRead : "/v1/chat/completions", 200, kSaid));
    const std::string r = i.turn("{\"prompt\":\"A red cat\",\"describe\":true}");
    c.ok(has(r, "(310 bytes") && has(r, ")\\nA red cat."), "it is described: " + r.substr(r.rfind("tool_result")));
    c.eq(booked.text(), reader(routed) + " 900+50;", "booked once, under the name of the upstream that was asked");
    o::TurnSpend later;
    o::takeVisionSpend(later);
    c.ok(later.empty(), "nothing is left for a turn to take");
  }
}

// An instance whose chats run on `model` of `head`, and one message with a photo to it.
struct PhotoInst : Inst {
  PhotoInst(const std::string& tag, const char* env, const std::string& onHead, const std::string& onModel) : Inst(tag, env) {
    head = onHead;
    headModel = onModel;
    if (head == "cumulo") rig->setRouterPick(headModel);
    model = sp::ScriptedProvider();
    if (has(headModel, "glm")) model.chatShape = sp::ChatShape::Zai;
  }
  // The request the chat's model got ("" none).
  std::string photo(const std::string& chat = "owner", const std::string& bytes = kJpeg) {
    const size_t before = model.requests().size();
    model.push(sp::say("It is a cat."));
    nimbusd::PhotoIn p;
    p.bytes = std::make_shared<const std::string>(bytes);
    nimbusd::engine2Route(*rig, *host, [](const std::string&, const std::string&) {}).say(chat, "What is this?", {p});
    return model.requests().size() == before + 1 ? model.last().body : std::string();
  }
};

// A photo sent in the chat (rulings 709, 710): the model that sees it gets the photo itself and nobody is paid to read it,
// the one that does not gets one reading in words. Over Cumulo its own model list says which, as on the board.
void casePhotoForItsModel(ndtest::Ctx& c) {
  std::printf("  (k) a photo goes to a model that sees, its words to one that does not\n");
  enum { NoList = -1, ListedBlind = 0, ListedSeeing = 1 };
  const struct { const char *env, *head, *model; int list; bool reads; } cases[] = {
      {"CUMULO_API_KEY", "cumulo", "zai/glm-5.3", NoList, true},
      {"CUMULO_API_KEY", "cumulo", "openai/gpt-5.6", NoList, false},
      {"CUMULO_API_KEY", "cumulo", "zai/glm-4.6v", ListedSeeing, false},      // no table and no name rule knows it
      {"CUMULO_API_KEY", "cumulo", "zai/glm-4.6v", NoList, true},
      {"CUMULO_API_KEY", "cumulo", "zai/glm-5.3-flash", ListedBlind, true},   // our table takes it for a seeing one
      {"CUMULO_API_KEY", "cumulo", "zai/glm-5.3-flash", NoList, false},
      {"OPENAI_API_KEY", "openai", "gpt-5.6", NoList, false},
      {"OPENAI_API_KEY", "zai", "glm-5.3", NoList, true}};
  for (const auto& k : cases) {
    const bool routed = std::string(k.head) == "cumulo";
    const std::string what = std::string(k.model) + (k.list == NoList ? "" : k.list ? ", listed as seeing" : ", listed as blind") + ": ";
    PhotoInst i("him-k", k.env, k.head, k.model);
    if (k.list != NoList) {
      i.models = std::string("{\"object\":\"list\",\"data\":[{\"id\":\"") + k.model + "\",\"object\":\"model\",\"owned_by\":\"zai\",\"vision\":" +
                 (k.list ? "true}]}" : "false}]}");
      i.list();
    }
    i.http.script.push_back(answer(routed ? nimbusd::kCumuloHost : "api.openai.com", "/v1/chat/completions", 200, kSaid));
    const Booked booked;
    const std::string body = i.photo();
    c.ok(!body.empty(), what + "one request to the chat model");
    c.eqi((long)i.sentTo("/v1/chat/completions"), k.reads, what + "paid readings");
    c.ok(has(body, "A red cat.") == k.reads && !has(body, "no provider can read photos"),
         what + "the words are in the request, or no words: " + body.substr(body.size() > 900 ? body.size() - 900 : 0));
    c.ok(has(body, base64(kJpeg)) != k.reads, what + "the photo itself is in it only for a model that sees");
    c.eq(booked.text(), k.reads ? reader(routed) + " 900+50;" : "", what + "what is booked for it");
    if (k.reads) c.eq(ndtest::deadlineOf(i.lastTo("/v1/chat/completions")), routed ? "55000" : "", what + "Cumulo is told when to end the reading");
  }
}

// A photo nobody could read (ruling 710): nothing here reads it later, so nothing promises it; whose account it was is the
// owner's to know; and a refusal ends when its time is over.
void caseNotRead(ndtest::Ctx& c) {
  std::printf("  (l) a photo that could not be read\n");
  const std::string again = "; it is not read again by itself. The person can send it again)";
  {
    PhotoInst i("him-l1", "CUMULO_API_KEY", "cumulo", "zai/glm-5.3");
    i.http.script.push_back(harness_test::transportCut(0));
    const std::string body = i.photo();
    c.ok(has(body, "(not read: cumulo did not answer" + again) && !has(body, "re-read"), "no promise to read it later: " + body.substr(std::min(body.size(), body.find("(not read"))).substr(0, 200));
  }
  {
    PhotoInst i("him-l2", "CUMULO_API_KEY", "cumulo", "zai/glm-5.3");
    std::string err;
    c.ok(i.rig->telegramAccess().approve("777", "Sam", err), "a member " + err);
    const Exchange little = answer(nimbusd::kCumuloHost, kRead, 402,
                                   "{\"error\":\"insufficient_credits_for_call\",\"reason\":\"insufficient_credits_for_call\",\"charged\":false,"
                                   "\"retryable\":false,\"maxAffordableOutputTokens\":1,\"retryHint\":\"lower_max_output\"}");
    i.http.script.push_back(little);
    const std::string theirs = i.photo("777");
    c.ok(has(theirs, "(not read: provider error)") && !has(theirs, "credit"), "a member's assistant hears nothing of the owner's credits");
    i.http.script.push_back(little);
    c.ok(has(i.photo(), "(not read: this request is larger than the remaining credits allow)"), "the owner's does");
  }
  PhotoInst i("him-l3", "OPENAI_API_KEY", "zai", "glm-5.3");
  i.http.script.push_back(answer("api.openai.com", "/v1/chat/completions", 403, "{\"error\":{\"message\":\"no access to this model\",\"code\":\"model_not_found\"}}"));
  c.ok(has(i.photo(), "(not read: ") && i.sentTo("/v1/chat/completions") == 1, "the key may not use the reader");
  (void)i.photo("owner", kJpeg + "2");
  c.eqi((long)i.sentTo("/v1/chat/completions"), 1, "it is not asked again at once");
  nimbusd::vclock::advance(31 * 60);
  i.http.script.push_back(answer("api.openai.com", "/v1/chat/completions", 200, kSaid));
  c.ok(has(i.photo("owner", kJpeg + "3"), "A red cat.") && i.sentTo("/v1/chat/completions") == 2, "after half an hour it is, and reads the photo");
}

}  // namespace

int main() {
  ndtest::Ctx c;
  c.suite = "pictures on a hosted instance";
  std::printf("=== %s ===\n", c.suite);
  setenv("NIMBUSD_TEST_CLOCK", "1", 1);
  caseWeb(c);
  caseNoRequest(c);
  caseNoPicture(c);
  caseLongAnswer(c);
  caseNames(c);
  caseNeverTwice(c);
  caseLongName(c);
  caseRefusals(c);
  caseTelegram(c);
  caseSeveral(c);
  caseShown(c);
  caseDescribe(c);
  caseBooked(c);
  casePhotoForItsModel(c);
  caseNotRead(c);
  caseTooSlow(c);
  std::printf("%d checks, %d failures\n", c.checks, c.failures);
  return c.failures ? 1 : 0;
}
