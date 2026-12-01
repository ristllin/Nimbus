// test_engine2_z33 - lane E2-Z33, offline (scripted provider, no model call, no network): on the hosted engine 2 more
// photos viewed in one round than one request carries (the 1 Dec re-run, album-ten): the newest views take the
// request's photo places, the others say how many fit and that they are shown when viewed in the next step, and
// viewing them again shows them; a third round goes back to the first ones. Red before: the first four views kept
// the places, so photos 5 and 6 answered "not attached" every time.
#include <sys/stat.h>
#include <unistd.h>

#include <string>
#include <vector>

#include "../../test/support/scripted_provider/scripted_provider.h"
#include "engine2_route.h"
#include "test_util.h"

namespace sp = harness_test::scripted;

namespace {

bool has(const std::string& s, const std::string& what) { return s.find(what) != std::string::npos; }
size_t countOf(const std::string& hay, const std::string& needle) {
  size_t n = 0;
  for (size_t at = hay.find(needle); at != std::string::npos; at = hay.find(needle, at + 1)) ++n;
  return n;
}

struct Host {
  std::string dir, photoDir;
  nimbusd::PosixFiles files;
  sp::ScriptedProvider model{sp::Dialect::Anthropic};
  std::unique_ptr<nimbusd::Engine2Host> host;
  std::vector<std::string> bytes;

  explicit Host(const std::string& d) : dir(d), photoDir(d + "/mem/photos"), files(d + "/mem/files") {
    ::mkdir((d + "/mem").c_str(), 0755);
    ::mkdir(photoDir.c_str(), 0755);
    for (int i = 0; i < 10; ++i) {
      std::string b("\xFF\xD8\xFF\xE0", 4);
      b.resize(3000, char('a' + i));   // photo i's pixels: its own letter
      bytes.push_back(b);
    }
  }
  std::string start() {
    nimbusd::Engine2Options o;
    o.dataDir = dir;
    o.files = &files;
    o.head = [] { return std::string("anthropic"); };
    o.model = [] { return std::string("claude-haiku-5-5"); };
    o.summarizerModel = [] { return std::string("claude-haiku-5-5"); };
    o.key = [] { return std::string("sk-fake-e2z33"); };
    o.utcOffsetMin = [](uint32_t) { return 0; };
    o.dayStartMin = [] { return uint16_t(240); };
    o.transport = &model;
    o.photoDir = photoDir;
    host.reset(new nimbusd::Engine2Host(o));
    return host->start();
  }
  static std::string ref(int i, char series) { return std::string(14, '0') + series + char('0' + i); }
  // The album as the channel offers it: each photo kept by its ref in photoDir, the set in the shared slot.
  void album(char series) {
    auto set = std::unique_ptr<nimbus::orch::TurnImages>(new nimbus::orch::TurnImages());
    set->nonce = "0123456789abcdef";
    std::string text = "Ten jar photos:";
    for (int i = 0; i < 10; ++i) {
      nimbus::orch::TurnImage img;
      img.ref = ref(i, series);
      img.mime = "image/jpeg";
      img.bytes = (const uint8_t*)bytes[i].data();
      img.len = bytes[i].size();
      img.tag = "[image " + std::to_string(i + 1) + "/10 ref=" + img.ref + "]";
      img.segment = img.tag + nimbus::orch::kAttachedSuffix;
      text += " " + img.segment;
      set->items.push_back(img);
      nimbusd::fsutil::writeFileAtomic(nimbus::orch::blobPath(photoDir, img.ref, "bin"), bytes[i]);
    }
    nimbus::orch::offerTurnImages("owner", text, std::move(set));
    model.push(sp::say("Ten jars."));
    (void)host->say("owner", text, "web");
    model.push(sp::say("Noted."));
    (void)host->say("owner", "Which jar is heaviest?", "web");   // a later turn: four photos stay in view
  }
  // A view of `id` and the request after it.
  std::string viewAfter(const std::string& id) {
    model.push(sp::call("view", "{\"id\":\"" + id + "\"}"));
    model.push(sp::say("Jar 1 reads 540 g."));
    (void)host->say("owner", "Look at jar 10 again.", "web");
    return model.last().body;
  }
};

// Photo i's pixels ('a' + i, three bytes a group) as base64, past the JPEG header: in a body only with its photo.
std::string pixels(int i) {
  static const char* kB64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  const unsigned ch = (unsigned char)('a' + i), v = (ch << 16) | (ch << 8) | ch;
  std::string g;
  for (int k = 18; k >= 0; k -= 6) g += kB64[(v >> k) & 63];
  return g + g + g;
}
// The view result of photo i in `body` carries its pixels (its line says "shown here").
bool shown(const std::string& body, int i) {
  const size_t at = body.rfind("photo p" + Host::ref(i, 'a') + " ");
  const size_t here = at == std::string::npos ? at : body.find(": shown here", at);
  return here != std::string::npos && here < at + 64 && body.find(pixels(i), here) != std::string::npos;
}
sp::Call view(int i, const std::string& id) { return sp::Call{"view", "{\"id\":\"p" + Host::ref(i, 'a') + "\"}", id}; }

void caseSixInOneRound(ndtest::Ctx& c) {
  std::printf("  (a) six views in one round, then the two left out, then two of the first\n");
  const std::string dir = ndtest::scratchDir("e2z33six");
  Host h(dir);
  c.eq(h.start(), "", "the host starts");
  h.album('a');
  h.model.push(sp::calls({view(0, "v0"), view(1, "v1"), view(2, "v2"), view(3, "v3"), view(4, "v4"), view(5, "v5")}));
  h.model.push(sp::calls({view(0, "w0"), view(1, "w1")}));
  h.model.push(sp::calls({view(2, "x2"), view(3, "x3")}));
  h.model.push(sp::say("Six jars read."));
  (void)h.host->say("owner", "Read jars 1 to 6 again.", "web");
  const auto& reqs = h.model.requests();
  const size_t n = reqs.size();
  c.ok(n >= 4, "four requests in the turn");
  if (n < 4) return;
  const std::string& r1 = reqs[n - 3].body;
  const std::string& r2 = reqs[n - 2].body;
  const std::string& r3 = reqs[n - 1].body;
  c.ok(shown(r1, 2) && shown(r1, 3) && shown(r1, 4) && shown(r1, 5), "round 1: the newest four asked for are shown");
  c.ok(has(r1, "photo p" + Host::ref(0, 'a') + ": one request carries 4 photos; shown now: "),
       "the two left out say how many fit and which are shown");
  const std::string views1 = r1.substr(r1.find("\"tool_use_id\":\"v0\""));
  c.ok(!has(views1, "not attached to this request"), "...never 'not attached' for a view");
  c.ok(shown(r2, 0) && shown(r2, 1), "round 2: the two left out are shown when asked for again");
  c.ok(shown(r3, 2) && shown(r3, 3), "round 3: two of the first are shown again");
  h.host.reset();
  ndtest::rmTree(dir);
}

}  // namespace

int main() {
  ndtest::Ctx c;
  std::printf("test_engine2_z33\n");
  for (const char* k : {"OPENAI_API_KEY", "ANTHROPIC_API_KEY", "MISTRAL_API_KEY", "TAVILY_API_KEY", "NIMBUSD_ENGINE"})
    unsetenv(k);
  caseSixInOneRound(c);
  std::printf("\n%d checks, %d failures\n", c.checks, c.failures);
  return c.failures ? 1 : 0;
}
