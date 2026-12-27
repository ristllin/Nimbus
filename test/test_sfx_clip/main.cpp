#include <unity.h>

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "nimbus/inflate.h"
#include "nimbus/sfx_clip.h"
#include "nimbus/sfx_map.h"
#include "nimbus/util/sha256.h"
#include "sfx/sfx_basic_data.h"   // the header the firmware links, not a copy

// The built-in sounds are packed in flash and unpacked right before they play (lane E2-SFX1). This runs the
// firmware's own unpacking (nimbus/sfx_clip.h) over the firmware's own clips: every sample as it was, and nothing at
// all from a damaged clip.
using namespace nimbus::sfx;

void setUp() {}
void tearDown() {}

namespace {

// The samples of every clip before they were packed: SHA-256 over the samples as 16-bit little-endian, read from
// src/sfx/sfx_basic_data.h of commit 628284030, where they stood as plain numbers (git show, each k_<slug>[] array
// parsed, struct.pack("<%dh"), hashlib.sha256). A sound changed on purpose changes its line here.
struct Want {
  const char* slug;
  uint32_t samples;
  uint32_t rate;
  const char* sha256;
};
const Want kWant[] = {
    {"agent_done", 7475, 16000, "981e0241a7e64ebafe03bb058635543de3682a1daaa9c9bac24088ffae6d1dd5"},
    {"agent_spawn", 4192, 16000, "af4acd5f1b3b84703e7238bdab45bc62a67c1b5c039c6430dea8e2a80ed0387e"},
    {"ble_bond", 8077, 16000, "f6a9b73ffdd7ac777908a6845106f9afcd6e29c3cdbd4f7908331ac8e76e468d"},
    {"ble_down", 5896, 16000, "99e3d1a8c4c2b9466d87c93045a9b44d089b65869aefbd052b3e9c583e377bcb"},
    {"ble_up", 5915, 16000, "e2eee15b0118ca6d86f7317becd4c2b08017f2539598b5646d6003fb690bf786"},
    {"boot", 14596, 16000, "63b5ab4b42358b6d9694dae35bbf38bb8e05bb3be24fc048ea9f10674063a222"},
    {"error", 8170, 16000, "ad6baef64ff07a90d5f314768da507289c52f6cf0e891b02a16a31a4d3118f67"},
    {"low_battery", 8374, 16000, "670d6cb833e6ed8d5dd2cfc7535d4ffa9fdfec670dcfecfe3b73587c1a5d5574"},
    {"mode_switch", 8160, 16000, "ab837a0e00b510aefc6b8887eaf35646d74d148f787ff293846042aa401eb3ce"},
    {"needs_you", 8901, 16000, "c66f58318c4a0652897273a35c70792b63ed0d872c60f49a8ceafd1b518e023b"},
    {"wifi_down", 5450, 16000, "286dc11de8e75c193bae89250640f510c65a1210a8aba29f7a414dbfb721811a"},
    {"wifi_up", 5560, 16000, "e3017ca9fbf9693681398ca59a0e5c94ba14568b35a182db85184943571971de"},
};

std::string sha256Of(const int16_t* pcm, size_t n) {
  nimbus::crypto::Sha256 h;
  std::vector<uint8_t> le(n * 2);
  for (size_t i = 0; i < n; i++) {
    le[2 * i] = (uint8_t)((uint16_t)pcm[i] & 0xff);
    le[2 * i + 1] = (uint8_t)((uint16_t)pcm[i] >> 8);
  }
  h.update(le.data(), le.size());
  uint8_t d[nimbus::crypto::Sha256::kDigestLen];
  h.final(d);
  std::string hex;
  for (uint8_t b : d) {
    hex += "0123456789abcdef"[b >> 4];
    hex += "0123456789abcdef"[b & 15];
  }
  return hex;
}

// The device's two seams, counted: memory with a guard around it, and a speaker that keeps what it was given.
struct Bench {
  static constexpr size_t kGuard = 64;
  bool memory = true, opens = true;
  int allocs = 0, releases = 0, plays = 0;
  size_t bytes = 0;
  bool inside = true;   // nothing was written outside the memory asked for
  std::vector<uint8_t> room;
  std::vector<int16_t> heard;
  uint32_t rate = 0;

  void* alloc(size_t n) {
    allocs++;
    if (!memory) return nullptr;
    bytes = n;
    room.assign(n + 2 * kGuard, 0xA5);
    return room.data() + kGuard;
  }
  void release(void* p) {
    releases++;
    inside = inside && p == room.data() + kGuard;
    for (size_t i = 0; i < kGuard; i++) inside = inside && room[i] == 0xA5 && room[kGuard + bytes + i] == 0xA5;
    std::memset(room.data(), 0xEE, room.size());   // what is played is played before the memory goes back
  }
  bool play(const int16_t* pcm, size_t n, uint32_t hz) {
    plays++;
    if (!opens) return false;
    heard.assign(pcm, pcm + n);
    rate = hz;
    return true;
  }
  ClipPlay run(const PackedClip& c) {
    return playClip(c, [this](size_t n) { return alloc(n); }, [this](void* p) { release(p); },
                    [this](const int16_t* pcm, size_t n, uint32_t hz) { return play(pcm, n, hz); });
  }
};

// A clip packed here, in one stored block (RFC 1951, 3.2.4), so a test can say what lies in it.
struct OwnClip {
  std::vector<uint8_t> gz;
  uint32_t samples;
  PackedClip clip() const { return {"own", gz.data(), (uint32_t)gz.size(), samples, 16000}; }
};

uint32_t crc32Of(const std::vector<uint8_t>& v) {
  uint32_t c = ~0u;
  for (uint8_t b : v) {
    c ^= b;
    for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1)));
  }
  return ~c;
}

OwnClip stored(const std::vector<uint8_t>& body, uint32_t samples) {
  const uint32_t n = (uint32_t)body.size(), crc = crc32Of(body);
  std::vector<uint8_t> gz = {0x1f, 0x8b, 8, 0, 0, 0, 0, 0, 2, 255, 1};
  for (uint32_t v : {n, ~n})
    for (int s : {0, 8}) gz.push_back((uint8_t)(v >> s));
  gz.insert(gz.end(), body.begin(), body.end());
  for (uint32_t v : {crc, n})
    for (int s : {0, 8, 16, 24}) gz.push_back((uint8_t)(v >> s));
  return {gz, samples};
}

// The packing's own rule, written from the description in sfx_clip.h.
std::vector<uint8_t> bodyOf(std::vector<int16_t> pcm, int order) {
  for (int k = 0; k < order; k++)
    for (size_t i = pcm.size() - 1; i > 0; i--) pcm[i] = (int16_t)(uint16_t)(pcm[i] - pcm[i - 1]);
  std::vector<uint8_t> body(1 + 2 * pcm.size());
  body[0] = (uint8_t)order;
  for (size_t i = 0; i < pcm.size(); i++) {
    const int v = pcm[i];
    const uint32_t folded = v < 0 ? (uint32_t)(-v) * 2 - 1 : (uint32_t)v * 2;
    body[1 + i] = (uint8_t)(folded & 0xff);
    body[1 + pcm.size() + i] = (uint8_t)(folded >> 8);
  }
  return body;
}

const PackedClip& smallest() {
  const PackedClip* s = &sfx_basic::kClips[0];
  for (const PackedClip& c : sfx_basic::kClips)
    if (c.gzBytes < s->gzBytes) s = &c;
  return *s;
}

// Plays a changed copy of a clip. Whatever was done to it, the speaker gets the clip's own samples or nothing.
// Returns whether it played.
bool playsOnlyTheTruth(const PackedClip& c, const std::vector<uint8_t>& gz, const std::string& sha) {
  Bench b;
  const ClipPlay r = b.run({c.slug, gz.data(), (uint32_t)gz.size(), c.samples, c.rate});
  TEST_ASSERT_EQUAL_INT(1, b.releases);
  TEST_ASSERT_TRUE_MESSAGE(b.inside, "written outside the working memory");
  if (r == ClipPlay::Played) {
    TEST_ASSERT_EQUAL_STRING(sha.c_str(), sha256Of(b.heard.data(), b.heard.size()).c_str());
    return true;
  }
  TEST_ASSERT_TRUE(r == ClipPlay::Damaged);
  TEST_ASSERT_EQUAL_INT(0, b.plays);
  return false;
}

std::string shaOf(const char* slug) {
  for (const Want& w : kWant)
    if (!std::strcmp(w.slug, slug)) return w.sha256;
  return "";
}

}  // namespace

static void test_every_clip_plays_the_samples_it_always_had() {
  TEST_ASSERT_EQUAL_UINT32(sizeof(kWant) / sizeof(kWant[0]), sfx_basic::kClipCount);
  for (size_t i = 0; i < sfx_basic::kClipCount; i++) {
    const PackedClip& c = sfx_basic::kClips[i];
    const Want& w = kWant[i];
    TEST_ASSERT_EQUAL_STRING(w.slug, c.slug);
    Ev e;
    TEST_ASSERT_TRUE_MESSAGE(parseSlug(c.slug, e), c.slug);   // the device finds the clip by its event's slug
    Bench b;
    TEST_ASSERT_TRUE_MESSAGE(b.run(c) == ClipPlay::Played, c.slug);
    TEST_ASSERT_EQUAL_UINT32(w.samples, b.heard.size());
    TEST_ASSERT_EQUAL_UINT32(w.rate, b.rate);
    TEST_ASSERT_EQUAL_STRING_MESSAGE(w.sha256, sha256Of(b.heard.data(), b.heard.size()).c_str(), c.slug);
    TEST_ASSERT_EQUAL_INT(1, b.plays);
    TEST_ASSERT_EQUAL_INT(1, b.allocs);
    TEST_ASSERT_EQUAL_INT(1, b.releases);
    TEST_ASSERT_TRUE(b.inside);
  }
}

// The working memory of the largest clip, so that nobody grows it unseen: one piece of PSRAM while it plays.
static void test_the_working_memory_is_bounded() {
  size_t most = 0;
  for (const PackedClip& c : sfx_basic::kClips) most = clipMemory(c) > most ? clipMemory(c) : most;
  TEST_ASSERT_EQUAL_UINT32(sizeof(nimbus::gz::Tables) + 4 * 14596 + 1, most);
  TEST_ASSERT_LESS_THAN_UINT32(60000, most);
}

static void test_no_memory_plays_nothing() {
  for (const PackedClip& c : sfx_basic::kClips) {
    Bench b;
    b.memory = false;
    TEST_ASSERT_TRUE(b.run(c) == ClipPlay::NoMemory);
    TEST_ASSERT_EQUAL_INT(1, b.allocs);   // asked once, not again and again
    TEST_ASSERT_EQUAL_INT(0, b.releases);
    TEST_ASSERT_EQUAL_INT(0, b.plays);
  }
}

static void test_a_speaker_that_does_not_open_gives_the_memory_back() {
  Bench b;
  b.opens = false;
  TEST_ASSERT_TRUE(b.run(smallest()) == ClipPlay::NotOpened);
  TEST_ASSERT_EQUAL_INT(1, b.plays);
  TEST_ASSERT_EQUAL_INT(1, b.releases);
}

// Cut at every length, from nothing to one byte short.
static void test_a_cut_clip_plays_nothing() {
  const PackedClip& c = smallest();
  const std::string sha = shaOf(c.slug);
  for (uint32_t n = 0; n < c.gzBytes; n++)
    TEST_ASSERT_FALSE(playsOnlyTheTruth(c, std::vector<uint8_t>(c.gz, c.gz + n), sha));
  for (const PackedClip& d : sfx_basic::kClips)
    for (uint32_t less : {1u, 4u, 8u, 9u, d.gzBytes / 2})
      TEST_ASSERT_FALSE(playsOnlyTheTruth(d, std::vector<uint8_t>(d.gz, d.gz + d.gzBytes - less), shaOf(d.slug)));
}

// Every single bit of one clip, and some of every other. What still plays has the right samples: only the bits that
// say nothing about them (the member's time stamp and system, 48 bits, and the filling of the last byte) may do that.
static void test_a_flipped_bit_never_makes_a_wrong_sound() {
  constexpr int kIdleBits = 6 * 8 + 7;
  for (const PackedClip& c : sfx_basic::kClips) {
    const std::string sha = shaOf(c.slug);
    std::vector<uint8_t> gz(c.gz, c.gz + c.gzBytes);
    int played = 0;
    const size_t step = &c == &smallest() ? 1 : 211;
    for (size_t bit = 0; bit < gz.size() * 8; bit += step) {
      gz[bit / 8] ^= (uint8_t)(1 << bit % 8);
      played += playsOnlyTheTruth(c, gz, sha) ? 1 : 0;
      gz[bit / 8] ^= (uint8_t)(1 << bit % 8);
    }
    TEST_ASSERT_LESS_OR_EQUAL_INT_MESSAGE(kIdleBits, played, c.slug);
  }
}

// The table and the packed bytes disagree about the length: no sound, in both directions.
static void test_a_wrong_length_plays_nothing() {
  for (const PackedClip& c : sfx_basic::kClips) {
    for (uint32_t samples : {0u, 1u, c.samples / 2, c.samples - 1, c.samples + 1, c.samples * 2}) {
      Bench b;
      TEST_ASSERT_TRUE(b.run({c.slug, c.gz, c.gzBytes, samples, c.rate}) == ClipPlay::Damaged);
      TEST_ASSERT_EQUAL_INT(0, b.plays);
      TEST_ASSERT_EQUAL_INT(1, b.releases);
      TEST_ASSERT_TRUE(b.inside);
    }
  }
}

// Any samples in any order come back, the largest steps included (all sums wrap at 16 bits), so new sounds need no
// new code. An order the code does not know is refused although its checksum is right.
static void test_any_samples_come_back_in_every_order() {
  uint32_t seed = 11;
  auto next = [&seed] { return seed = seed * 1664525u + 1013904223u; };
  for (int order = 0; order <= kClipMaxOrder; order++) {
    for (size_t n : {size_t(1), size_t(2), size_t(9), size_t(700)}) {
      std::vector<int16_t> pcm(n);
      for (size_t i = 0; i < n; i++) pcm[i] = i % 7 == 0 ? INT16_MIN : i % 7 == 1 ? INT16_MAX : (int16_t)(next() >> 16);
      const OwnClip own = stored(bodyOf(pcm, order), (uint32_t)n);
      Bench b;
      TEST_ASSERT_TRUE(b.run(own.clip()) == ClipPlay::Played);
      TEST_ASSERT_EQUAL_UINT32(n, b.heard.size());
      TEST_ASSERT_EQUAL_INT16_ARRAY(pcm.data(), b.heard.data(), n);
      TEST_ASSERT_TRUE(b.inside);
    }
  }
  for (int order : {kClipMaxOrder + 1, 255}) {
    std::vector<uint8_t> body = bodyOf(std::vector<int16_t>(16, 5), 1);
    body[0] = (uint8_t)order;
    Bench b;
    const OwnClip own = stored(body, 16);
    TEST_ASSERT_TRUE(b.run(own.clip()) == ClipPlay::Damaged);
    TEST_ASSERT_EQUAL_INT(0, b.plays);
  }
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_every_clip_plays_the_samples_it_always_had);
  RUN_TEST(test_the_working_memory_is_bounded);
  RUN_TEST(test_no_memory_plays_nothing);
  RUN_TEST(test_a_speaker_that_does_not_open_gives_the_memory_back);
  RUN_TEST(test_a_cut_clip_plays_nothing);
  RUN_TEST(test_a_flipped_bit_never_makes_a_wrong_sound);
  RUN_TEST(test_a_wrong_length_plays_nothing);
  RUN_TEST(test_any_samples_come_back_in_every_order);
  return UNITY_END();
}
