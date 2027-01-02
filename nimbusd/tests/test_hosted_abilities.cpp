// test_hosted_abilities - lane E2-HST1 (design v6.5.0 B4 to B9): web search, pictures and voice on a Virtual Nimbus over
// the one ability table, offline (an injected transport, no key is real):
//   (a) with only a Cumulo key nothing new opens until Cumulo gave its list and the owner was told the price, once, on
//       the web page and in the first Admin's chat, never in a member's; both facts live over a restart;
//   (b) what each answer to GET /router/abilities means: a list is kept, 404 closes it, no answer or an odd one leaves
//       it; a way Cumulo refused is closed until the next list, and the list is read again by itself; another Cumulo
//       key starts without one;
//   (c) a setting that cannot be stored keeps the new tools closed, and the message is not sent again in that start;
//   (d) POST /api/orch: the choices apply, a provider without a key is refused by name before anything changes, a key of
//       the same post counts, a change on the page counts as told only where it could show a price; GET /api/abilities;
//   (e) who had a search before keeps it: Tavily, Mistral, Z.ai, with no message; engine 1 knows none of this;
//   (f) engine 2's tools: web_search is listed only while it may be used, and a call by name reads why it is not.
//   (h) lane E2-CURF: a Mistral key that was refused, by the check or by an answer, gives way to Cumulo's that works, told
//       first and seen on the page; what was set to Mistral by hand stays and says why; a key that works again is as before.
#include <sys/stat.h>

#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "../../test/support/fake_http.h"
#include "../../test/support/scripted_provider/scripted_provider.h"
#include "engine2_route.h"
#include "nimbus/harness/plain/texts.h"
#include "reply_buffer.h"
#include "test_util.h"
#include "web_api.h"

namespace sp = harness_test::scripted;
namespace o = nimbus::orch;
namespace tr = agent::plain::texts::tool_results;
using harness_test::Exchange;
using o::Ability;
using o::AbilityState;

namespace {

bool has(const std::string& s, const std::string& what) { return s.find(what) != std::string::npos; }

const char kModels[] = "{\"object\":\"list\",\"data\":[{\"id\":\"openai/gpt-5.6\",\"object\":\"model\",\"owned_by\":\"openai\"}]}";
const char kList[] =
    "{\"v\":1,\"abilities\":["
    "{\"id\":\"web_search\",\"open\":true,\"via\":[{\"upstream\":\"openai\",\"path\":\"/v1/responses\",\"model\":"
    "\"gpt-6-luna\",\"micro_usd\":12000,\"credits\":2,\"credits_max\":5,\"cap\":2}]},"
    "{\"id\":\"image\",\"open\":true,\"via\":[{\"upstream\":\"openai\",\"path\":\"/v1/images/generations\",\"model\":"
    "\"gpt-image-2.5-flare\",\"quality\":\"medium\",\"micro_usd\":13200,\"credits\":2,\"credits_max\":8}]},"
    "{\"id\":\"voice_in\",\"open\":true,\"via\":[{\"upstream\":\"openai\",\"path\":\"/v1/audio/transcriptions\",\"model\":"
    "\"gpt-4o-mini-transcribe\",\"micro_usd\":3000,\"credits\":1,\"credits_max\":1}]}]}";
const char kNotice[] = "Your assistant can now search the web";
const char kPictures[] = "make pictures";
const char kUnread[] = "Couldn't read Cumulo's list of abilities yet. Press Verify under AI.";

Exchange answer(const char* path, int status, const std::string& body) {
  Exchange e;
  e.expectHost = nimbusd::kCumuloHost;
  e.expectPathContains = path;
  e.status = status;
  e.body = body;
  return e;
}

void clearEnv() {
  for (const char* k : {"OPENAI_API_KEY", "ANTHROPIC_API_KEY", "MISTRAL_API_KEY", "TAVILY_API_KEY", "CUMULO_API_KEY",
                        "Z_AI_TOKEN", "TELEGRAM_BOT_TOKEN", "NIMBUSD_TG_CHAT_ID"})
    unsetenv(k);
}

struct Inst {
  std::string dir;
  harness_test::FakeHttpTransport http;
  std::unique_ptr<nimbusd::NimbusdRig> rig;
  std::vector<std::pair<std::string, std::string>> said;

  explicit Inst(const std::string& tag, int engine = 2, bool fresh = true) : dir(ndtest::scratchDir(tag)) {
    if (fresh) ndtest::rmTree(dir);
    start(engine);
  }
  // Where the instance's own messages go: only in the test's ticks, never in a page call's engine thread (call()).
  void speak(bool on) {
    if (!on) return rig->setDeliver(nullptr);
    rig->setDeliver([this](const std::string& chat, const std::string& t) { said.push_back({chat, t}); });
  }
  void start(int engine = 2) {
    rig.reset();
    nimbusd::Config cfg;
    nimbusd::NimbusdRig::Options opt;
    opt.dataDir = dir;
    opt.embeddings = false;
    opt.embedDims = 64;
    opt.engine = engine;
    rig.reset(new nimbusd::NimbusdRig(cfg, opt, &http));
    speak(true);
  }
  void list(int status, const std::string& body) {
    http.script.push_back(answer("/router/models", 200, kModels));
    http.script.push_back(answer("/router/abilities", status, body));
    (void)rig->verifyProvider("cumulo");
  }
  AbilityState search() const { return rig->abilityState(Ability::Search); }
  size_t told(const std::string& chat) const {
    size_t n = 0;
    for (const auto& s : said) n += s.first == chat && has(s.second, kNotice);
    return n;
  }
  nimbusd::ApiResp call(const std::string& m, const std::string& path, const std::string& body = "") {
    nimbusd::EngineThread eng(rig.get());
    nimbusd::ReplyBuffer replies;
    nimbusd::WebApi api(rig.get(), &eng, &replies);
    speak(false);
    eng.start();
    nimbusd::ApiResp out;
    if (!api.handle(m, path, body, out)) out.status = 404;   // http_control.h answers it so
    (void)eng.dispatchRead([] { return std::string("done"); }).get();   // and what it left to the engine has run
    eng.stop();
    speak(true);
    return out;
  }
};

void ticks(Inst& i, int n = 3) {
  for (int k = 0; k < n; ++k) {
    nimbusd::vclock::advance(30);
    i.rig->spendTick();
  }
}

void caseToldOnce(ndtest::Ctx& c) {
  std::printf("  (a) only a Cumulo key: closed, told once with its price, then open\n");
  clearEnv();
  setenv("CUMULO_API_KEY", "cumulo_sk_test_abilities", 1);
  setenv("TELEGRAM_BOT_TOKEN", "test-bot", 1);
  Inst i("hab-a");
  std::string err;
  c.ok(i.rig->telegramAccess().approve("111", "", err) && i.rig->telegramAccess().approve("222", "", err) &&
           i.rig->telegramAccess().setRole("222", o::Role::Admin, err), "a member, then an admin " + err);
  ticks(i);
  c.ok(i.search() == AbilityState::NotRead && i.said.empty(), "without Cumulo's list nothing is open and nothing is said");
  i.list(200, kList);
  c.ok(i.search() == AbilityState::NotTold && !i.rig->webSearchOpen(), "with the list, still closed: its price was not told");
  const size_t asked = i.http.seen.size();
  ticks(i, 5);
  c.eqi((long)i.told(nimbusd::kWebChatId), 1, "the web page says it once");
  c.eqi((long)i.told("222"), 1, "the admin's chat says it once");
  c.eqi((long)i.told("111"), 0, "a member's chat does not");
  c.ok(!i.said.empty() && has(i.said[0].second, kPictures) && i.rig->abilityState(Ability::ImageMake) == AbilityState::Ok,
       "pictures are in the same message, and open with it");
  c.ok(!i.said.empty() && has(i.said[0].second, "2 credits, 5 at most") && has(i.said[0].second, "with your Cumulo key") &&
           has(i.said[0].second, "Abilities on your Nimbus page"), "with the price, the payer and the way to turn it off");
  c.ok(i.search() == AbilityState::Ok && i.rig->webSearchOpen(), "then it is open");
  c.eqi((long)(i.http.seen.size() - asked), 0, "nothing was asked of a provider for it");
  i.said.clear();
  i.start();
  ticks(i);
  c.ok(i.search() == AbilityState::Ok && i.said.empty(), "after a restart it is open at once and nobody is told again");
  // A bot is reached a moment after a start; until then the message would only stand on the page.
  Inst young("hab-a2");
  c.ok(young.rig->telegramAccess().approve("222", "", err) && young.rig->telegramAccess().setRole("222", o::Role::Admin, err), "an admin " + err);
  young.list(200, kList);
  young.rig->spendTick();
  c.ok(young.said.empty() && young.search() == AbilityState::NotTold, "right after a start the message waits for the bot");
  ticks(young);
  c.ok(young.told("222") == 1 && young.search() == AbilityState::Ok, "then it goes to both");
}

// Told means: this payer's key, at a price (ruling 681).
void casePayer(ndtest::Ctx& c) {
  std::printf("  (a) another payer, or a first charge, is told again\n");
  clearEnv();
  setenv("CUMULO_API_KEY", "cumulo_sk_test_abilities", 1);
  Inst i("hab-p");
  std::string free = kList;
  free.insert(free.find("\"abilities\""), "\"charged\":false,");
  i.list(200, free);
  ticks(i);
  c.ok(i.search() == AbilityState::Ok && i.told(nimbusd::kWebChatId) == 1, "a key Cumulo does not charge: told");
  i.list(200, kList);
  c.ok(i.search() == AbilityState::NotTold, "Cumulo charges it from now on: closed");
  c.ok(i.rig->updateSettings([](nimbusd::HostedSettings& s) { s.abil = o::withBy(s.abil, Ability::Search, o::Who::Cumulo); }), "a choice is stored");
  ticks(i);
  c.ok(i.search() == AbilityState::Ok && i.told(nimbusd::kWebChatId) == 2 && has(i.said.back().second, "2 credits, 5 at most"), "until its price was told");
  c.ok(o::abilityBy(i.rig->settings().abil, Ability::Search) == o::Who::Cumulo, "which leaves the choice as it is");
  c.ok(i.rig->updateSettings([](nimbusd::HostedSettings& s) { s.abil = o::withBy(s.abil, Ability::Search, o::Who::Auto); }) &&
           i.rig->applyProviderKey("cumulo", "") && i.rig->applyProviderKey("anthropic", "sk-ant-test"), "his Anthropic key instead");
  c.ok(i.search() == AbilityState::NotTold, "another payer: closed");
  ticks(i);
  c.ok(i.search() == AbilityState::Ok && i.told(nimbusd::kWebChatId) == 3 && has(i.said.back().second, "with your Anthropic key"), "until told: " + i.said.back().second);
  c.ok(i.rig->applyProviderKey("anthropic", "") && i.rig->applyProviderKey("cumulo", "cumulo_sk_test_abilities"), "and back");
  i.list(200, kList);
  ticks(i, 5);
  c.ok(i.search() == AbilityState::Ok && i.told(nimbusd::kWebChatId) == 3, "Cumulo's price was told before: not again");
}

void caseList(ndtest::Ctx& c) {
  std::printf("  (b) what each answer of Cumulo's list means\n");
  clearEnv();
  setenv("CUMULO_API_KEY", "cumulo_sk_test_abilities", 1);
  Inst i("hab-b");
  i.list(200, kList);
  ticks(i);
  c.ok(i.search() == AbilityState::Ok, "open");
  struct Odd {
    int status;
    const char* body;
    const char* what;
  };
  const Odd odd[] = {{503, "{}", "a fault"}, {0, "", "no answer"}, {401, "{\"error\":\"invalid_router_key\"}", "a refused key"},
                     {200, "<html>", "a page"}, {200, "{\"v\":2,\"abilities\":[]}", "another version"}};
  for (const Odd& x : odd) {
    i.list(x.status, x.body);
    c.ok(i.search() == AbilityState::Ok, std::string(x.what) + " leaves the stored list");
  }
  i.rig->noteAbilityGone(Ability::Search);
  c.ok(i.search() != AbilityState::Ok, "a way Cumulo refused is closed");
  const size_t asked = i.http.seen.size();
  i.http.script.push_back(answer("/router/abilities", 200, kList));
  nimbusd::vclock::advance(7 * 3600);
  ticks(i, 4);
  c.ok(i.search() == AbilityState::Ok && i.http.seen.size() == asked + 1, "the list is read again by itself, once, and opens it");
  // How long until it asks by itself: `after` minutes, then a look. The reads it sent.
  const auto reads = [&i](int after, int status, const char* body) {
    const size_t before = i.http.seen.size();
    i.http.script.push_back(answer("/router/abilities", status, body));
    nimbusd::vclock::advance(after * 60);
    ticks(i, 2);
    const size_t n = i.http.seen.size() - before;
    if (!n) i.http.script.pop_back();
    return (long)n;
  };
  i.rig->noteAbilityGone(Ability::Search);
  c.eqi(reads(50, 200, kList), 0, "a refused way: not within the hour");
  c.eqi(reads(12, 503, "{}"), 1, "after an hour it asks");
  c.eqi(reads(12, 200, kList), 0, "a failed read is not repeated at once");
  c.eqi(reads(50, 200, kList), 1, "but an hour later");
  c.ok(i.search() == AbilityState::Ok, "and that opens it");
  c.eqi(reads(62, 200, kList), 0, "with a good list it waits its six hours");
  i.list(404, "{\"error\":\"not_found\"}");
  c.ok(i.search() == AbilityState::NotOffered, "404: an older router, closed");
  i.start();
  c.ok(i.search() == AbilityState::NotRead, "after a restart it stays closed until it is read again");
  i.list(200, kList);
  c.ok(i.search() == AbilityState::Ok, "a new list opens it again");
  const std::string file = i.dir + "/abilities_cumulo.json";
  std::string blob;
  struct stat st {};
  c.ok(nimbusd::fsutil::readFile(file, blob) && ::stat(file.c_str(), &st) == 0 && (st.st_mode & 0777) == 0600, "the list's file is the daemon's alone");
  bool piece = false;
  const std::string key = "cumulo_sk_test_abilities", mark = blob.substr(0, blob.find('\n'));
  for (size_t k = 0; k + 4 <= key.size(); ++k) piece = piece || has(mark, key.substr(k, 4));
  c.ok(mark.size() == 16 && mark.find_first_not_of("0123456789abcdef") == std::string::npos && !piece, "its first line is a short hash, no piece of the key");
  i.start();
  c.ok(i.search() == AbilityState::Ok, "the same key after a restart: its list stands");
  setenv("CUMULO_API_KEY", "cumulo_sk_test_by_portal", 1);
  i.start();
  c.ok(i.search() == AbilityState::NotRead, "another key at a start: the old key's list and prices are gone");
  i.http.script.push_back(answer("/router/abilities", 0, ""));
  nimbusd::vclock::advance(3700);
  ticks(i, 1);
  i.http.script.push_back(answer("/router/abilities", 200, kList));
  nimbusd::vclock::advance(3700);
  ticks(i, 1);
  c.ok(i.search() == AbilityState::Ok, "a first read that failed is made up for an hour later");
  c.ok(i.rig->applyProviderKey("cumulo", "cumulo_sk_test_another") && i.search() == AbilityState::NotRead,
       "another Cumulo key waits for its own list");
  i.list(200, kList);
  i.start();
  c.ok(i.search() == AbilityState::Ok, "which stands after a restart, as that key's");
  i.http.script.push_back(answer("/router/abilities", 404, "{}"));
  nimbusd::vclock::advance(3700);
  ticks(i, 1);
  const size_t none = i.http.seen.size();
  nimbusd::vclock::advance(2 * 3600);
  ticks(i, 2);
  c.eqi((long)(i.http.seen.size() - none), 0, "404 is an answer: an older router is not asked every hour");
}

// Red before (E2-CUM1): "Cumulo doesn't offer web search for this key yet", for up to an hour after one failed read.
void caseUnread(ndtest::Ctx& c) {
  std::printf("  (b2) Cumulo's list could not be read yet\n");
  clearEnv();
  setenv("CUMULO_API_KEY", "cumulo_sk_test_abilities", 1);
  Inst i("hab-u");
  struct Read {
    int status;
    const char* what;
  };
  for (const Read& r : {Read{0, "no answer"}, Read{503, "a fault of the router"}}) {
    i.list(r.status, "{}");
    for (Ability a : {Ability::Search, Ability::ImageMake})
      c.ok(i.rig->abilityState(a) == AbilityState::NotRead, std::string(r.what) + ": nobody knows yet what this key may do");
    const std::string page = i.call("GET", "/api/abilities").body;
    c.ok(has(page, "\"state\":\"not_read\"") && has(page, kUnread), std::string(r.what) + ": its card says so: " + page.substr(0, 400));
    for (const char* pick : {"searchBy=cumulo", "imageBy=cumulo"}) {
      const nimbusd::ApiResp no = i.call("POST", "/api/orch", pick);
      c.ok(no.status == 400 && has(no.body, kUnread), std::string(pick) + ": " + no.body);
    }
  }
  i.list(404, "{}");
  c.ok(i.search() == AbilityState::NotOffered, "404 is an answer: this Cumulo offers none");
  i.list(503, "{}");
  i.http.script.push_back(answer("/router/models", 200, kModels));
  i.http.script.push_back(answer("/router/abilities", 200, kList));
  c.eqi((long)i.call("POST", "/api/verify", "provider=cumulo").status, 200, "Verify, as the card says");
  c.ok(i.search() == AbilityState::NotTold, "it reads the list again, and what the list says counts");
  // A new Cumulo key and a choice in one post: the list that is there is the old key's.
  const nimbusd::ApiResp both = i.call("POST", "/api/orch", "cumuloKey=cumulo_sk_test_other&searchBy=cumulo");
  c.ok(both.status == 400 && has(both.body, kUnread), "a new key's list was not read: " + both.body);
}

// Red before (E2-CUM1): an ability that Cumulo had closed for a while stayed closed here for six hours; a device looks each hour.
void caseClosedForNow(ndtest::Ctx& c) {
  std::printf("  (b3) an ability that Cumulo closed for now\n");
  clearEnv();
  setenv("CUMULO_API_KEY", "cumulo_sk_test_abilities", 1);
  std::string shut = kList;
  shut.replace(shut.find("\"open\":true"), 11, "\"open\":false");
  std::string free = kList;
  free.insert(free.find("\"abilities\""), "\"charged\":false,");
  struct Row {
    const char* what;
    std::string list;
    int hours;   // until it is asked again
  };
  for (const Row& r : {Row{"one is closed", shut, 1}, Row{"all it lists are open", kList, 6}, Row{"an owner's key, charged nothing", free, 6}}) {
    Inst i("hab-n");
    i.list(200, r.list);
    const size_t before = i.http.seen.size();
    const auto asked = [&](int minutes) {
      nimbusd::vclock::advance(minutes * 60);
      i.http.script.push_back(answer("/router/abilities", 200, r.list));
      ticks(i, 2);
      const long n = long(i.http.seen.size() - before);
      return n;
    };
    c.eqi(asked(r.hours * 60 - 10), 0, std::string(r.what) + ": not before");
    c.eqi(asked(12), 1, std::string(r.what) + ": after " + std::to_string(r.hours) + " h, once");
    c.eqi(asked(r.hours * 60 - 10), 1, std::string(r.what) + ": and not over and over");
    c.eqi(asked(12), 2, std::string(r.what) + ": but again that much later");
  }
}

void caseNotStored(ndtest::Ctx& c) {
  std::printf("  (c) what was told cannot be stored\n");
  clearEnv();
  setenv("CUMULO_API_KEY", "cumulo_sk_test_abilities", 1);
  Inst i("hab-c");
  i.list(200, kList);
  const std::string settings = i.dir + "/mem/settings.json";
  ::unlink(settings.c_str());
  ::mkdir(settings.c_str(), 0755);   // nothing can be renamed onto it
  ticks(i, 6);
  c.ok(i.search() == AbilityState::NotTold, "the tool stays closed");
  c.eqi((long)i.told(nimbusd::kWebChatId), 1, "and the message is not sent over and over");
  ::rmdir(settings.c_str());
  i.said.clear();
  i.start();
  ticks(i);
  c.ok(i.search() == AbilityState::Ok && i.told(nimbusd::kWebChatId) == 1, "the next start tells it again and opens it");
}

void casePage(ndtest::Ctx& c) {
  std::printf("  (d) the page's choices\n");
  clearEnv();
  setenv("CUMULO_API_KEY", "cumulo_sk_test_abilities", 1);
  Inst i("hab-d");
  i.list(200, kList);
  nimbusd::ApiResp r = i.call("GET", "/api/abilities");
  c.ok(r.status == 200 && has(r.body, "\"id\":\"search\"") && has(r.body, "\"state\":\"not_told\"") &&
           has(r.body, "About 2 credits a search, 5 at most"), "GET /api/abilities: the card, its state and its price");
  r = i.call("POST", "/api/orch", "searchBy=anthropic&devX=1");
  c.eqi(r.status, 400, "an unknown field refuses the post");
  struct No {
    const char* body;
    const char* why;
  };
  const No no[] = {{"searchBy=anthropic", "There's no Anthropic key yet. Add one under AI."},
                   {"searchBy=tavily", "There's no Tavily key yet. Add one under Abilities."},
                   {"searchBy=somebody", "Choose one of the services in the list."}};
  for (const No& n : no) {
    r = i.call("POST", "/api/orch", std::string("searchOn=0&") + n.body);
    c.ok(r.status == 400 && has(r.body, n.why), std::string(n.body) + " is refused: " + r.body);
    c.ok(i.rig->settings().abil == 0, "and nothing was stored");
  }
  c.eqi(i.call("POST", "/api/orch", "imageOn=0&imageBy=cumulo").status, 200, "pictures off, and whose they would be");
  c.ok(i.rig->abilityState(Ability::ImageMake) == AbilityState::Off && has(i.call("GET", "/api/abilities").body, "\"by\":\"cumulo\""), "both are kept");
  c.eqi(i.call("POST", "/api/orch", "searchOn=0").status, 200, "search off");
  c.ok(i.search() == AbilityState::Off && has(i.call("GET", "/api/abilities").body, "\"on\":false"), "is off, on the page too");
  ticks(i);
  c.ok(i.told(nimbusd::kWebChatId) == 0, "what is off is not announced");
  c.eqi(i.call("POST", "/api/orch", "searchOn=1").status, 200, "search on again");
  c.ok(i.search() == AbilityState::Ok, "switched on beside its price: told");
  ticks(i);
  c.ok(i.told(nimbusd::kWebChatId) == 0, "so no message for it");
  c.eqi(i.call("POST", "/api/orch", "tavKey=tvly-test-0123456789abcdef&searchBy=tavily").status, 200, "a key and its choice in one post");
  c.ok(o::abilityRoute(Ability::Search, i.rig->abilityView()).who == o::Who::Tavily, "Tavily searches");
  c.eqi(i.call("POST", "/api/orch", "searchBy=cumulo").status, 200, "Cumulo, though a Tavily key is there");
  c.ok(o::abilityRoute(Ability::Search, i.rig->abilityView()).who == o::Who::Cumulo, "Cumulo searches");
  i.start();
  c.ok(o::abilityRoute(Ability::Search, i.rig->abilityView()).who == o::Who::Cumulo && i.search() == AbilityState::Ok,
       "the choice lives over a restart");
  c.eqi(i.call("POST", "/api/orch", "cumuloKey=cumulo_sk_test_other&searchBy=cumulo").status, 200, "the stored choice again is never refused");
  // No price to show: the change is stored, and the message still comes first.
  Inst bare("hab-d2");
  r = bare.call("POST", "/api/orch", "searchBy=cumulo");
  c.ok(r.status == 400 && has(r.body, kUnread), "Cumulo cannot be chosen before its list was read: " + r.body);
  c.ok(has(bare.call("GET", "/api/abilities").body, "\"state\":\"not_read\""), "as its card says");
  c.eqi(bare.call("POST", "/api/orch", "searchOn=0").status, 200, "a choice before the list came");
  c.eqi(bare.call("POST", "/api/orch", "searchOn=1").status, 200, "and back");
  bare.list(200, kList);
  c.ok(bare.search() == AbilityState::NotTold, "is not a yes to a price nobody saw");
}

void caseAsBefore(ndtest::Ctx& c) {
  std::printf("  (e) a search of before, and engine 1\n");
  struct Old {
    const char* env;
    const char* key;
  };
  const Old old[] = {{"TAVILY_API_KEY", "tvly-test"}, {"MISTRAL_API_KEY", "mist-test"}, {"Z_AI_TOKEN", "zai-test"}};
  for (const Old& k : old)
    for (int engine : {1, 2}) {
      clearEnv();
      setenv(k.env, k.key, 1);
      setenv("OPENAI_API_KEY", "sk-test", 1);
      Inst i("hab-e", engine);
      const std::string what = std::string(k.env) + ", engine " + std::to_string(engine);
      c.ok(i.rig->webSearchOpen(), what + ": search is open");
      if (engine == 2) c.ok(i.rig->abilityState(Ability::ImageMake) == AbilityState::NotTold, what + ": an instance never made a picture, so its price comes first");
      ticks(i);
      c.ok(i.told(nimbusd::kWebChatId) == 0, what + ": no message about the search");
      c.ok(i.said.size() == (engine == 2) && (engine == 1 || (has(i.said[0].second, kPictures) && has(i.said[0].second, "with your OpenAI key"))),
           what + ": pictures on the OpenAI key are told, on engine 2 alone");
      const o::Who hears = std::string(k.env) == "MISTRAL_API_KEY" ? o::Who::Mistral : o::Who::OpenAI;
      const uint32_t both = o::withTold(o::withTold(0, Ability::ImageMake, o::Who::OpenAI, true), Ability::VoiceIn, hears, true);
      c.eqi(i.rig->settings().abil, long(engine == 2 ? both : 0), what + ": and only that, with listening to voice notes, is stored");
    }
  clearEnv();
  setenv("OPENAI_API_KEY", "sk-test", 1);
  setenv("CUMULO_API_KEY", "cumulo_sk_test_abilities", 1);
  Inst one("hab-e1", 1);
  one.http.script.push_back(answer("/router/models", 200, kModels));
  (void)one.rig->verifyProvider("cumulo");
  ticks(one);
  c.ok(one.http.seen.size() == 1 && !one.rig->webSearchOpen() && one.said.empty(), "engine 1 asks for no list, says nothing and searches with neither");
  c.ok(one.call("GET", "/api/abilities").status == 404, "engine 1 has no Abilities page");
  const nimbusd::ApiResp r = one.call("POST", "/api/orch", "searchOn=0");
  c.ok(r.status == 400 && has(r.body, "Not available on a hosted Nimbus: searchOn"), "and refuses its fields as before");
  Inst two("hab-e2", 2);
  ticks(two);
  c.ok(two.told(nimbusd::kWebChatId) == 1 && has(two.said[0].second, "with your OpenAI key") && two.rig->webSearchOpen(),
       "engine 2 with an own OpenAI key: told, then open");
}

void caseTool(ndtest::Ctx& c) {
  std::printf("  (f) the tool\n");
  clearEnv();
  setenv("CUMULO_API_KEY", "cumulo_sk_test_abilities", 1);
  Inst i("hab-f");
  sp::ScriptedProvider model{sp::Dialect::Anthropic};
  nimbusd::Engine2Options eo;
  eo.dataDir = i.dir;
  eo.files = &i.rig->files();
  eo.head = [] { return std::string("anthropic"); };
  eo.model = [] { return std::string("claude-haiku-5-5"); };
  eo.summarizerModel = [] { return std::string("claude-haiku-5-5"); };
  eo.key = [] { return std::string("sk-fake-hab"); };
  eo.utcOffsetMin = [](uint32_t) { return 0; };
  eo.dayStartMin = [] { return uint16_t(240); };
  eo.deliver = [](const std::string&, const std::string&) {};
  eo.transport = &model;
  eo.webSearch = i.rig->webSearchDeps();
  std::string err;
  c.ok(i.rig->telegramAccess().approve("777", "Sam", err), "a member " + err);
  eo.roleOf = [&i](const std::string& chat) { return i.rig->telegramAccess().roleOf(chat); };
  nimbusd::bindEngine2Memory(*i.rig, eo);
  nimbusd::Engine2Host host(eo);
  c.eq(host.start(), "", "the host starts");
  const auto offered = [&](const std::string& words) {
    model.push(sp::say("Yes."));
    (void)host.say("owner", words, "web");
    return has(model.last().body, "\"name\":\"web_search\"");
  };
  o::Principal owner;
  owner.role = o::Role::Admin;
  owner.owner = true;
  const auto refusal = [&] {
    JsonDocument a;
    a["query"] = "x";
    const o::ToolResult r = host.registry().dispatch("web_search", a.as<JsonObjectConst>(), owner);
    return r.success ? std::string("(ran)") : r.error;
  };
  c.ok(!offered("one") && has(refusal(), tr::kAbilityPaused), "no list yet: not offered; a call reads that it is not there for now: " + refusal());
  i.list(404, "{}");
  c.ok(!offered("one more") && has(refusal(), tr::kSearchNotOffered), "Cumulo has no list: a call reads that Cumulo does not offer it: " + refusal());
  i.list(200, kList);
  c.ok(!offered("two") && has(refusal(), tr::kAbilityNotTold), "not told: not offered; a call reads that: " + refusal());
  ticks(i);
  c.ok(offered("three"), "told: offered");
  c.ok(i.rig->updateSettings([](nimbusd::HostedSettings& s) { s.abil = o::withOn(s.abil, Ability::Search, false); }), "off");
  c.ok(!offered("four") && has(refusal(), tr::kAbilityOff), "off: not offered; a call reads that: " + refusal());
  // What is missing is the owner's affair: another person's assistant reads the neutral words, as on the device.
  const auto readIn = [&](const std::string& chat) {
    model.push(sp::call("web_search", "{\"query\":\"figs\"}"));
    model.push(sp::say("Yes."));
    (void)host.say(chat, "look it up", "tg");
    const std::string body = model.last().body;
    return body.substr(body.rfind("tool_result"));
  };
  std::string read = readIn("777");
  c.ok(has(read, "tool unavailable: web_search") && !has(read, "owner"), "a member's assistant: " + read);
  read = readIn("owner");
  c.ok(has(read, tr::kAbilityOff), "the owner's: " + read);
}

// Whose key pays for the memory: the page reads a copy, on its own thread, so each change has to reach it.
void caseMemoryPayer(ndtest::Ctx& c) {
  std::printf("  (g) whose key pays for the memory\n");
  clearEnv();
  const std::string dir = ndtest::scratchDir("hab-g");
  ndtest::rmTree(dir);
  harness_test::FakeHttpTransport http;
  nimbusd::Config cfg;
  nimbusd::NimbusdRig::Options opt;
  opt.dataDir = dir;
  opt.engine = 2;
  nimbusd::NimbusdRig rig(cfg, opt, &http);
  c.ok(rig.applyProviderKey("mistral", "test_one"), "a Mistral key is saved");
  c.eq(rig.abilityView().memoryProv, "mistral", "as it is shipped");
  c.ok(rig.applyProviderKey("openai", "sk-test-aaaaaaaaaaaaaaaa"), "an OpenAI key is saved");
  int st = 0;
  c.eq(rig.applyEmbedCfg("openai", "text-embedding-3-small", 1536, true, st), "", "the owner chooses OpenAI");
  c.eq(rig.abilityView().memoryProv, "openai", "chosen on the page");
  rig.applyProviderKey("mistral", "");
  rig.applyProviderKey("openai", "");
  rig.applyProviderKey("cumulo", "cumulo_sk_test_abilities");
  c.eq(rig.abilityView().memoryProv, "cumulo", "with Cumulo's key alone, Cumulo's pays");
  ndtest::rmTree(dir);
}

// A Cumulo key that works, and a Mistral key that its check or an answer refuses.
struct TwoKeys : Inst {
  TwoKeys() : Inst(keys()) {
    list(200, kList);
    ticks(*this);
  }
  static const char* keys() {
    clearEnv();
    o::providerPark().clear();
    setenv("CUMULO_API_KEY", "cumulo_sk_test_abilities", 1);
    setenv("MISTRAL_API_KEY", "mist-test", 1);
    return "hab-h";
  }
  o::Who who(Ability a) { return o::abilityRoute(a, rig->abilityView()).who; }
  bool both(o::Who w) { return who(Ability::Search) == w && who(Ability::VoiceIn) == w; }
  void check(int status) {
    Exchange e;
    e.expectHost = "api.mistral.ai";
    e.expectPathContains = "/v1/models";
    e.status = status;
    e.body = status == 200 ? "{\"data\":[]}" : "{\"message\":\"Unauthorized\"}";
    http.script.push_back(e);
    (void)rig->verifyProvider("mistral");
  }
  void answer(int status) {
    o::providerPark().noteAnswer("mistral", o::PaidSeam::Chat, o::parkKeyFingerprint("mist-test"), status, "{\"message\":\"no\"}", nimbusd::paidNow());
  }
  std::string card(const char* id) {
    const std::string b = call("GET", "/api/abilities").body;
    const size_t at = b.find(std::string("\"id\":\"") + id + "\",\"on\"");
    return at == std::string::npos ? std::string() : b.substr(at, b.find("\"choices\"", at) - at);
  }
};

void refusedByItsCheck(ndtest::Ctx& c, TwoKeys& i) {
  c.ok(i.both(o::Who::Mistral) && i.search() == AbilityState::Ok, "a key that was not checked yet is no refused key");
  i.check(403);
  c.ok(i.both(o::Who::Mistral) && i.search() == AbilityState::Ok, "a key with limited rights may not read the model list: it keeps its place");
  c.eqi(i.call("POST", "/api/orch", "searchBy=mistral").status, 200, "set to Mistral by hand");
  c.ok(has(i.card("search"), "\"now\":\"mistral\",\"state\":\"ok\"") && !has(i.card("search"), "rejected"), "and no card tells him to replace it: " + i.card("search"));
  c.ok(i.rig->updateSettings([](nimbusd::HostedSettings& s) { s.abil = o::withBy(s.abil, Ability::Search, o::Who::Auto); }), "automatic again");
  i.said.clear();
  i.check(401);
  c.ok(i.both(o::Who::Cumulo), "its check said no: Cumulo's key does it");
  c.ok(i.search() == AbilityState::NotTold, "the new payer is told first");
  ticks(i);
  c.ok(i.search() == AbilityState::Ok && i.told(nimbusd::kWebChatId) == 1 && has(i.said[0].second, "listen to voice notes") &&
           has(i.said[0].second, "with your Cumulo key"), "once, then it is open");
  c.ok(has(i.card("search"), "\"now\":\"cumulo\",\"state\":\"ok\"") && has(i.card("voice_in"), "\"by\":\"cumulo\"") &&
           has(i.card("voice_in"), "\"now\":\"cumulo\",\"state\":\"ok\""), "the page shows who does it now: " + i.card("search") + i.card("voice_in"));
  c.eqi(i.call("POST", "/api/orch", "searchBy=mistral&sttProv=mistral").status, 200, "set to Mistral by hand");
  c.ok(i.both(o::Who::Mistral), "it stays there");
  const std::string kWhy = "\"why\":\"Mistral rejected this key. Replace it under AI.\"";
  c.ok(has(i.card("search"), "\"now\":\"mistral\",\"state\":\"paused\"") && has(i.card("voice_in"), "\"now\":\"mistral\",\"state\":\"paused\"") &&
           has(i.card("search"), kWhy) && has(i.card("voice_in"), kWhy), "and the page says why: " + i.card("search") + i.card("voice_in"));
  c.ok(i.rig->updateSettings([](nimbusd::HostedSettings& s) { s.abil = o::withBy(s.abil, Ability::Search, o::Who::Auto), s.sttProv.clear(); }) &&
           i.both(o::Who::Cumulo), "automatic again");
  i.check(200);
  c.ok(i.both(o::Who::Mistral) && i.search() == AbilityState::Ok, "its key works again: as before");
}

// The check passed once, and an answer refuses the key later: a run lasts for weeks.
void refusedByAnAnswer(ndtest::Ctx& c, TwoKeys& i) {
  i.answer(403);
  c.ok(i.both(o::Who::Mistral), "a model it may not use is no refused key");
  o::providerPark().clear();
  i.answer(401);
  c.ok(i.both(o::Who::Cumulo) && i.search() == AbilityState::Ok, "an answer that refuses the key");
  nimbusd::vclock::advance(31 * 60);
  c.ok(i.both(o::Who::Cumulo), "half an hour later too: time proves nothing");
  i.check(200);
  c.ok(i.both(o::Who::Mistral) && i.search() == AbilityState::Ok && !o::providerPark().isParked("mistral"), "a check that passes does");
  i.answer(401);
  c.ok(i.rig->applyProviderKey("mistral", "mist-test-other") && i.both(o::Who::Mistral), "another key was not refused");
}

void caseRefusedKey(ndtest::Ctx& c) {
  std::printf("  (h) a refused key beside one that works\n");
  TwoKeys i;
  refusedByItsCheck(c, i);
  refusedByAnAnswer(c, i);
  ticks(i, 5);
  c.eqi((long)i.told(nimbusd::kWebChatId), 1, "and all of it was told once");
  o::providerPark().clear();
}

}  // namespace

int main() {
  ndtest::Ctx c;
  c.suite = "abilities on a hosted instance";
  std::printf("=== %s ===\n", c.suite);
  setenv("NIMBUSD_TEST_CLOCK", "1", 1);
  // Noon: at night what costs something is told in the morning, when nobody writes (test_hosted_day_one).
  nimbusd::vclock::advance((36 - std::atoi(nimbusd::hosted::localTime((time_t)nimbusd::vclock::epoch(), "%H").c_str())) % 24 * 3600);
  caseToldOnce(c);
  casePayer(c);
  caseList(c);
  caseUnread(c);
  caseClosedForNow(c);
  caseNotStored(c);
  casePage(c);
  caseAsBefore(c);
  caseTool(c);
  caseMemoryPayer(c);
  caseRefusedKey(c);
  clearEnv();
  for (const char* t : {"hab-a", "hab-a2", "hab-b", "hab-u", "hab-n", "hab-c", "hab-d", "hab-d2", "hab-e", "hab-e1", "hab-e2", "hab-f", "hab-h"})
    ndtest::rmTree(ndtest::scratchDir(t));
  std::printf("%d checks, %d failures\n", c.checks, c.failures);
  return c.failures ? 1 : 0;
}
