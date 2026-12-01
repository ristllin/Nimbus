// test_engine2_z31 - lane E2-Z31, offline (scripted provider, no model call, no network): on the hosted engine 2 a
// photo that left the view is shown again by view, as on the device (the paid suite's album-ten defect).
//   (a) ten photos in one album; a later turn keeps all ten (E2-Z35, the hosted caps); view of photo 10 points at it
//       ("attached above in this request") and its pixels are in the next request (never "stored copy unreadable");
//   (b) the same after a daemon restart (a new host on the same data dir);
//   (c) after /clear: a photo of the new conversation is viewable again; one sent in the earlier conversation is
//       not this conversation's (the device's rule: view reads this conversation), and says so, not "unreadable";
//   (d) a photo whose stored copy is gone (the store's bound) gets the true line, "stored copy unreadable".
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
    o.key = [] { return std::string("sk-fake-e2z31"); };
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

// Photo 10 (index 9; a later turn keeps the first four): its pixels, "jjj..." -> base64 "ampq".
const char kPhoto1Pixels[] = "ampqampqampq";

void caseAlbum(ndtest::Ctx& c) {
  std::printf("  (a) and (b): view of a photo past the four, then after a restart\n");
  const std::string dir = ndtest::scratchDir("e2z31album");
  Host h(dir);
  c.eq(h.start(), "", "the host starts");
  h.album('a');
  // E2-Z35 (ruling 138 item 2): hosted keeps all ten in view (engine 1's parity), so a view of photo 10 points at it.
  c.eq(std::to_string(countOf(h.model.last().body, "\"type\":\"image\"")), "10", "a later turn keeps all ten photos");
  c.ok(has(h.model.last().body, kPhoto1Pixels), "...photo 10 among them");
  const std::string body = h.viewAfter("p" + Host::ref(9, 'a'));
  c.ok(has(body, "10 of 10: attached above in this request") && !has(body, "unreadable"),
       "view answers attached above, never unreadable");
  c.ok(has(body, kPhoto1Pixels), "photo 10's pixels are in the next request");
  // (b) a restart: a new host on the same data dir and photo store.
  h.host.reset();
  c.eq(h.start(), "", "the host starts again over the stored conversation");
  const std::string again = h.viewAfter("p" + Host::ref(9, 'a'));
  c.ok(has(again, "10 of 10: attached above in this request") && has(again, kPhoto1Pixels),
       "after a restart photo 10 is still in view and the view points at it");
  h.host.reset();
  ndtest::rmTree(dir);
}

void caseClear(ndtest::Ctx& c) {
  std::printf("  (c) after /clear\n");
  const std::string dir = ndtest::scratchDir("e2z31clear");
  Host h(dir);
  c.eq(h.start(), "", "the host starts");
  h.album('a');
  c.eq(h.host->clearCommand("yes"), nimbusd::kClearDoneLine, "/clear starts a new conversation");
  h.album('b');
  const std::string fresh = h.viewAfter("p" + Host::ref(9, 'b'));
  c.ok(has(fresh, "10 of 10: attached above in this request") && has(fresh, kPhoto1Pixels),
       "a photo of the new conversation is in view and the view points at it");
  const std::string earlier = h.viewAfter("p" + Host::ref(9, 'a'));
  c.ok(!has(earlier, "unreadable") && has(earlier, agent::plain::texts::tool_results::kViewNoItem),
       "one from the earlier conversation is not this conversation's: the true line, as on the device");
  h.host.reset();
  ndtest::rmTree(dir);
}

void caseGone(ndtest::Ctx& c) {
  std::printf("  (d) a photo whose stored copy is gone\n");
  const std::string dir = ndtest::scratchDir("e2z31gone");
  Host h(dir);
  c.eq(h.start(), "", "the host starts");
  h.album('a');
  ::unlink(nimbus::orch::blobPath(h.photoDir, Host::ref(9, 'a'), "bin").c_str());
  const std::string body = h.viewAfter("p" + Host::ref(9, 'a'));
  c.ok(has(body, "unreadable") && !has(body, kPhoto1Pixels), "the true line, and no pixels");
  h.host.reset();
  ndtest::rmTree(dir);
}

}  // namespace

int main() {
  ndtest::Ctx c;
  std::printf("test_engine2_z31\n");
  for (const char* k : {"OPENAI_API_KEY", "ANTHROPIC_API_KEY", "MISTRAL_API_KEY", "TAVILY_API_KEY", "NIMBUSD_ENGINE"})
    unsetenv(k);
  caseAlbum(c);
  caseClear(c);
  caseGone(c);
  std::printf("\n%d checks, %d failures\n", c.checks, c.failures);
  return c.failures ? 1 : 0;
}
