// test_engine2_z35 - lane E2-Z35 (ruling 138 item 2), offline (scripted provider, no model call, no network): the
// hosted engine 2 keeps an album of ten in view at every later turn (engine 1's parity on hosted: its stored v5.2.0
// runs keep all ten), so a view of one of them points at it ("attached above in this request", state c) and sends no
// second copy, and a view never reads "not attached to this request". Before (E2-Z33): four in view, six views.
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
    for (int i = 0; i < 20; ++i) {   // E2-Z45: a second album (series 'b') has its own letters, k to t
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
    o.key = [] { return std::string("sk-fake-e2z35"); };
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
      const std::string& px = bytes[i + (series == 'a' ? 0 : 10)];
      img.bytes = (const uint8_t*)px.data();
      img.len = px.size();
      img.tag = "[image " + std::to_string(i + 1) + "/10 ref=" + img.ref + "]";
      img.segment = img.tag + nimbus::orch::kAttachedSuffix;
      text += " " + img.segment;
      set->items.push_back(img);
      nimbusd::fsutil::writeFileAtomic(nimbus::orch::blobPath(photoDir, img.ref, "bin"), px);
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
// Photo i rides the request: its pixels, or its provider file id.
bool rides(const std::string& body, int i) {
  return body.find(pixels(i)) != std::string::npos || has(body, "\"file_id\":\"file_" + Host::ref(i, 'a'));
}

void caseAlbumStaysInView(ndtest::Ctx& c) {
  std::printf("  (a) an album of ten stays in view at turns 2 to 7; a view of one points at it\n");
  const std::string dir = ndtest::scratchDir("e2z35album");
  Host h(dir);
  c.eq(h.start(), "", "the host starts");
  h.album('a');   // turn 1 and turn 2
  bool all = true;
  for (int turn = 3; turn <= 7; ++turn) {
    h.model.push(sp::say("Noted."));
    (void)h.host->say("owner", "Turn " + std::to_string(turn) + ".", "web");
    const std::string& r = h.model.last().body;
    for (int i = 0; i < 10; ++i) all = all && rides(r, i);
  }
  c.ok(all, "turns 2 to 7: all ten photos ride every request");
  const std::string r = h.viewAfter("p" + Host::ref(6, 'a'));
  c.ok(has(r, "photo p" + Host::ref(6, 'a') + " 7 of 10: attached above in this request"),
       "the view of photo 7 points at it (state c)");
  c.eqi((long)countOf(r, "\"type\":\"image\""), 10, "...and sends no second copy (ten photos, no eleventh)");
  c.ok(!has(r, "not attached to this request"), "no line reads 'not attached to this request'");
  h.host.reset();
  ndtest::rmTree(dir);
}

// E2-Z45 item 13: two albums of ten, a restart, then a view of a photo of the FIRST album: ten in view are the
// second album's, so the view needs a real view place, and the photo's pixels are in the next request.
void caseFirstAlbumAfterARestart(ndtest::Ctx& c) {
  std::printf("  (b) two albums, a restart, a view of the first album's photo 7\n");
  const std::string dir = ndtest::scratchDir("e2z45albums");
  Host h(dir);
  c.eq(h.start(), "", "the host starts");
  h.album('a');
  h.album('b');
  h.host.reset();
  c.eq(h.start(), "", "the host starts again over the stored conversation");
  const std::string r = h.viewAfter("p" + Host::ref(6, 'a'));
  const size_t at = r.rfind("photo p" + Host::ref(6, 'a') + " ");
  const size_t here = at == std::string::npos ? at : r.find(": shown here", at);
  c.ok(here != std::string::npos && here < at + 80, "the view of the first album's photo 7 is shown here");
  c.ok(here != std::string::npos && r.find(pixels(6), here) != std::string::npos, "...and its pixels are in the request");
  c.ok(!has(r, "unreadable"), "no line reads unreadable");
  h.host.reset();
  ndtest::rmTree(dir);
}

// E2-Z64 round two: the test-only device photo caps only under the test clock's gate, and said either way.
void caseDeviceCapsGate(ndtest::Ctx& c) {
  std::printf("  (c) the device photo caps' gate\n");
  std::string line;
  c.ok(!nimbusd::deviceCapsGate("", true, "tok", "127.0.0.1", line) && line.empty(), "unset: off, nothing said");
  c.ok(!nimbusd::deviceCapsGate("1", false, "tok", "127.0.0.1", line) && has(line, "ignored"), "no test clock: ignored, said");
  c.ok(!nimbusd::deviceCapsGate("1", true, "", "127.0.0.1", line) && has(line, "ignored"), "no web token: ignored, said");
  c.ok(!nimbusd::deviceCapsGate("1", true, "tok", "0.0.0.0", line) && has(line, "ignored"), "a public bind: ignored, said");
  c.ok(nimbusd::deviceCapsGate("1", true, "tok", "127.0.0.1", line) && has(line, "TEST DEVICE CAPS ON"), "the gate: on, said");
}

}  // namespace

int main() {
  ndtest::Ctx c;
  std::printf("test_engine2_z35\n");
  for (const char* k : {"OPENAI_API_KEY", "ANTHROPIC_API_KEY", "MISTRAL_API_KEY", "TAVILY_API_KEY", "NIMBUSD_ENGINE"})
    unsetenv(k);
  caseAlbumStaysInView(c);
  caseFirstAlbumAfterARestart(c);
  caseDeviceCapsGate(c);
  std::printf("\n%d checks, %d failures\n", c.checks, c.failures);
  return c.failures ? 1 : 0;
}
