// Lane E2-LAT2: the internal buffer littlefs's small flash reads go through (nimbus/sys/read_bounce.h; the device's use
// is src/sys/lfs_read_bounce.cpp). A flash of known bytes, read at every length and offset, with the buffer free, in use
// and shared by two threads: the destination always holds the flash's bytes, no more than was asked is written, and an
// error ends the read and is returned.
#include <unity.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "nimbus/sys/read_bounce.h"

using Bounce = nimbus::sys::ReadBounce<128>;

namespace {
uint8_t flashByte(uint32_t at) { return (uint8_t)((at * 2654435761u) >> 13); }
struct Flash {
  int reads = 0, direct = 0;
  int failAt = -1;             // the read that fails
  const uint8_t* dst = nullptr;   // a read into [dst, dst + n) is direct
  size_t n = 0;
  int operator()(uint32_t off, void* to, size_t len) {
    if (reads++ == failAt) return -5;
    const uint8_t* p = static_cast<const uint8_t*>(to);
    direct += p >= dst && p < dst + n;
    for (size_t i = 0; i < len; ++i) static_cast<uint8_t*>(to)[i] = flashByte(off + (uint32_t)i);
    return 0;
  }
};
bool holds(const std::vector<uint8_t>& got, uint32_t off, size_t n) {
  for (size_t i = 0; i < n; ++i)
    if (got[i] != flashByte(off + (uint32_t)i)) return false;
  for (size_t i = n; i < got.size(); ++i)
    if (got[i] != 0xEE) return false;   // nothing written past the end
  return true;
}
}  // namespace

void setUp() {}
void tearDown() {}

// Every length to past the bound at aligned and unaligned offsets, into an unaligned destination: small reads never
// reach the destination directly (that is what costs the walk), longer ones go in one direct read.
static void test_every_length_and_offset() {
  static Bounce b;
  for (size_t n = 0; n <= 1100; ++n)
    for (const uint32_t off : {0u, 1u, 127u, 128u, 1000u}) {
      std::vector<uint8_t> got(1 + n + 8, 0xEE);
      Flash f;
      f.dst = got.data() + 1;
      f.n = n;
      TEST_ASSERT_EQUAL_INT(0, b.read(off, got.data() + 1, n, f));
      TEST_ASSERT_EQUAL_UINT8(0xEE, got[0]);
      TEST_ASSERT_TRUE(holds(std::vector<uint8_t>(got.begin() + 1, got.end()), off, n));
      const bool small = n <= Bounce::kWorth;
      TEST_ASSERT_EQUAL_INT(small ? 0 : 1, f.direct);
      TEST_ASSERT_EQUAL_INT(small ? (int)((n + 127) / 128) : 1, f.reads);
    }
}

// An error in any piece is returned, nothing more is read, and the buffer is free again for the next read.
static void test_an_error_ends_the_read() {
  static Bounce b;
  for (int at = 0; at < 4; ++at) {
    std::vector<uint8_t> got(512, 0xEE);
    Flash f;
    f.failAt = at;
    TEST_ASSERT_EQUAL_INT(-5, b.read(7, got.data(), 512, f));
    TEST_ASSERT_EQUAL_INT(at + 1, f.reads);
    Flash after;
    after.dst = got.data();
    after.n = 128;
    TEST_ASSERT_EQUAL_INT(0, b.read(0, got.data(), 128, after));
    TEST_ASSERT_EQUAL_INT(0, after.direct);
  }
}

// A reader that comes while the buffer is in use reads direct, at once, and leaves the buffer's user alone.
static void test_a_second_reader_reads_direct() {
  static Bounce b;
  std::vector<uint8_t> outer(300, 0xEE), inner(200, 0xEE);
  int innerDirect = 0;
  const auto nested = [&](uint32_t off, void* to, size_t n) {
    Flash g;
    g.dst = inner.data();
    g.n = inner.size();
    TEST_ASSERT_EQUAL_INT(0, b.read(5000, inner.data(), inner.size(), g));
    innerDirect += g.direct;
    Flash f;
    return f(off, to, n);
  };
  TEST_ASSERT_EQUAL_INT(0, b.read(40, outer.data(), 300, nested));
  TEST_ASSERT_EQUAL_INT(3, innerDirect);
  TEST_ASSERT_TRUE(holds(outer, 40, 300));
  TEST_ASSERT_TRUE(holds(inner, 5000, 200));
}

// Two tasks at once, without a lock of their own: every read is right.
static void test_two_tasks_at_once() {
  static Bounce b;
  std::atomic<int> wrong{0};
  const auto task = [&wrong](uint32_t seed) {
    for (uint32_t i = 0; i < 40000; ++i) {
      const uint32_t off = (seed + i * 977u) % 100000u;
      const size_t n = 1 + (seed + i * 131u) % 600u;
      std::vector<uint8_t> got(n, 0);
      if (b.read(off, got.data(), n, Flash()) != 0 || !holds(got, off, n)) ++wrong;
    }
  };
  std::thread one(task, 1u), two(task, 70001u);
  one.join();
  two.join();
  TEST_ASSERT_EQUAL_INT(0, wrong.load());
}

// Only an image of the new engine has it: the wrap rides that engine's flags, the file compiles to nothing elsewhere,
// and the hosted daemon does not build src/sys.
static void test_only_the_new_engines_image_has_it() {
  const auto slurp = [](const char* p) {
    std::ifstream in(p, std::ios::binary);
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
  };
  const std::string ini = slurp("platformio.ini"), src = slurp("src/sys/lfs_read_bounce.cpp");
  const std::string wrap = "-Wl,--wrap=littlefs_esp_part_read";
  TEST_ASSERT_TRUE(ini.find("engine_flags = -DNIMBUS_ENGINE=2 " + wrap) != std::string::npos);
  TEST_ASSERT_EQUAL_size_t(ini.find(wrap), ini.rfind(wrap));   // once
  const std::string guard = "#if defined(ARDUINO) && defined(NIMBUS_ENGINE) && NIMBUS_ENGINE == 2";
  TEST_ASSERT_TRUE(src.find(guard) < src.find("#include"));
  const std::string hosted = slurp("nimbusd/Makefile");
  TEST_ASSERT_FALSE(hosted.empty());
  TEST_ASSERT_EQUAL_size_t(std::string::npos, hosted.find("read_bounce"));
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_every_length_and_offset);
  RUN_TEST(test_an_error_ends_the_read);
  RUN_TEST(test_a_second_reader_reads_direct);
  RUN_TEST(test_two_tasks_at_once);
  RUN_TEST(test_only_the_new_engines_image_has_it);
  return UNITY_END();
}
