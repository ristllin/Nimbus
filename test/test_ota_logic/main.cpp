#include <unity.h>

#include <cstdio>
#include <cstring>
#include <string>

#include <ArduinoJson.h>

#include "nimbus/ota/ota_logic.h"
#include "nimbus/orch/head_qual.h"
#include "published_v520_manifest.h"

using namespace nimbus::ota;

void setUp() {}
void tearDown() {}

// --- version ----------------------------------------------------------------

static void test_parse_version() {
  int a, b, c;
  TEST_ASSERT_TRUE(parseVersion("v2.10.0", a, b, c));
  TEST_ASSERT_EQUAL_INT(2, a); TEST_ASSERT_EQUAL_INT(10, b); TEST_ASSERT_EQUAL_INT(0, c);
  TEST_ASSERT_TRUE(parseVersion("2.10.0", a, b, c));
  TEST_ASSERT_TRUE(parseVersion("v2.11.0-rc1", a, b, c));
  TEST_ASSERT_EQUAL_INT(11, b);
  TEST_ASSERT_TRUE(parseVersion("v1.2.3+g1234", a, b, c));
  TEST_ASSERT_FALSE(parseVersion("", a, b, c));
  TEST_ASSERT_FALSE(parseVersion(nullptr, a, b, c));
  TEST_ASSERT_FALSE(parseVersion("v2.9", a, b, c));
  TEST_ASSERT_FALSE(parseVersion("v2.9.0.1", a, b, c));   // trailing .1
  TEST_ASSERT_FALSE(parseVersion("abc", a, b, c));
  TEST_ASSERT_FALSE(parseVersion("v2..0", a, b, c));
  TEST_ASSERT_FALSE(parseVersion("v2.9.0rc", a, b, c));   // junk without - or +
}

static void test_compare_versions() {
  TEST_ASSERT_TRUE(compareVersions("v2.10.0", "v2.9.9") > 0);   // 10 > 9 numerically
  TEST_ASSERT_TRUE(compareVersions("v2.9.9", "v2.10.0") < 0);
  TEST_ASSERT_EQUAL_INT(0, compareVersions("v2.10.0", "2.10.0"));
  TEST_ASSERT_EQUAL_INT(0, compareVersions("v2.10.0-rc1", "v2.10.0"));  // suffix ignored
  TEST_ASSERT_TRUE(compareVersions("v3.0.0", "v2.99.99") > 0);
  TEST_ASSERT_TRUE(compareVersions("garbage", "v0.0.1") < 0);   // garbage older
  TEST_ASSERT_TRUE(compareVersions("v0.0.1", "garbage") > 0);
  TEST_ASSERT_EQUAL_INT(0, compareVersions("junk", "junk2"));
}

// --- decoders ---------------------------------------------------------------

static void test_decode_hex() {
  uint8_t out[4];
  TEST_ASSERT_TRUE(decodeHex("deadBEEF", out, 4));
  TEST_ASSERT_EQUAL_HEX8(0xde, out[0]);
  TEST_ASSERT_EQUAL_HEX8(0xef, out[3]);
  TEST_ASSERT_FALSE(decodeHex("dead", out, 4));       // too short
  TEST_ASSERT_FALSE(decodeHex("deadbeef00", out, 4)); // trailing junk
  TEST_ASSERT_FALSE(decodeHex("deadbeeg", out, 4));   // bad nibble
  TEST_ASSERT_FALSE(decodeHex(nullptr, out, 4));
}

static void test_decode_b64() {
  uint8_t out[16];
  // "Man" -> TWFu
  TEST_ASSERT_EQUAL_UINT(3, decodeB64("TWFu", out, sizeof out));
  TEST_ASSERT_EQUAL_UINT8('M', out[0]);
  TEST_ASSERT_EQUAL_UINT8('n', out[2]);
  // padding forms
  TEST_ASSERT_EQUAL_UINT(2, decodeB64("TWE=", out, sizeof out));
  TEST_ASSERT_EQUAL_UINT(1, decodeB64("TQ==", out, sizeof out));
  // malformed
  TEST_ASSERT_EQUAL_UINT(0, decodeB64("TWF", out, sizeof out));    // not %4
  TEST_ASSERT_EQUAL_UINT(0, decodeB64("TW!u", out, sizeof out));   // bad char
  TEST_ASSERT_EQUAL_UINT(0, decodeB64("TQ==TWFu", out, sizeof out)); // data after pad
  TEST_ASSERT_EQUAL_UINT(0, decodeB64("", out, sizeof out));
  TEST_ASSERT_EQUAL_UINT(0, decodeB64("TWFu", out, 2));            // overflow
}

// --- signed message ---------------------------------------------------------

static void test_sig_message_golden() {
  char buf[160];
  const char* sha =
      "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
  size_t n = buildSigMessage(buf, sizeof buf, "v4.3.0", "nimbus-tft", sha);
  // GOLDEN - tools/make_manifest.py --print-message must produce these bytes.
  // Byte-locked to tools/test_make_manifest.py::test_print_message_golden_v2.
  const char* want =
      "nimbus-ota-v2\nv4.3.0\nnimbus-tft\n"
      "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\n";
  TEST_ASSERT_EQUAL_UINT(strlen(want), n);
  TEST_ASSERT_EQUAL_STRING(want, buf);
  // too-small buffer refuses cleanly
  TEST_ASSERT_EQUAL_UINT(0, buildSigMessage(buf, 20, "v4.3.0", "nimbus-tft", sha));
}

static void test_type_allowed_for_board() {
  // Solide build: only nimbus-tft.
  TEST_ASSERT_TRUE(typeAllowedForBoard("nimbus-tft", false));
  TEST_ASSERT_FALSE(typeAllowedForBoard("freenove-28", false));
  // Freenove build: only the freenove sizes.
  TEST_ASSERT_TRUE(typeAllowedForBoard("freenove-28", true));
  TEST_ASSERT_TRUE(typeAllowedForBoard("freenove-35", true));
  TEST_ASSERT_TRUE(typeAllowedForBoard("freenove-40", true));
  TEST_ASSERT_FALSE(typeAllowedForBoard("nimbus-tft", true));
  // Unknown / legacy / untyped slugs never match either family.
  TEST_ASSERT_FALSE(typeAllowedForBoard("", false));
  TEST_ASSERT_FALSE(typeAllowedForBoard("", true));
  TEST_ASSERT_FALSE(typeAllowedForBoard(nullptr, false));
  TEST_ASSERT_FALSE(typeAllowedForBoard("esp32s3", false));   // legacy build tag
  TEST_ASSERT_FALSE(typeAllowedForBoard("freenove-99", true));
}

// Lane E2-Z65 (board session thirteen, Part A4): the classic answered "/update back" with "(none found)". The real
// published v5.2.0 manifest offers nimbus-tft, freenove-28, -35 and -40; a classic whose type never resolved asks for
// its build tag "esp32s3", which the manifest does not carry, so the check settles "variant" (up to date, no version).
static void test_e2z65_the_published_manifest_has_no_image_for_the_build_tag() {
  ManifestInfo m;
  const char* err = nullptr;
  TEST_ASSERT_FALSE(parseManifest(kPublishedV520Manifest, strlen(kPublishedV520Manifest), "esp32s3", m, &err));
  TEST_ASSERT_EQUAL_STRING("variant", err);
  TEST_ASSERT_FALSE(parseManifest(kPublishedV520Manifest, strlen(kPublishedV520Manifest), "test", m, &err));
  TEST_ASSERT_EQUAL_STRING("variant", err);
  ManifestInfo ok;
  TEST_ASSERT_TRUE(parseManifest(kPublishedV520Manifest, strlen(kPublishedV520Manifest), "nimbus-tft", ok, &err));
  TEST_ASSERT_EQUAL_STRING("v5.2.0", ok.version);
}

// The classic as the board agent described it: no otaType and no scrModel stored (flashed by cable, never through the
// web flasher, the screen model never chosen). The firmware's own default for an absent scrModel is the colour panel
// (store::screenModel: "tft" since v4.4), so the transition derivation must read it the same way and resolve
// "nimbus-tft"; only an explicit stored non-"tft" value (a real e-ink board) stays untyped.
static void test_e2z65_a_classic_with_nothing_stored_resolves_nimbus_tft() {
  TypeResolution r = resolveDeviceType("", "", false, "esp32s3", true);
  TEST_ASSERT_EQUAL_STRING("nimbus-tft", r.type);
  TEST_ASSERT_TRUE(r.derived);   // stored once by the glue
  r = resolveDeviceType(nullptr, nullptr, false, "esp32s3", true);
  TEST_ASSERT_EQUAL_STRING("nimbus-tft", r.type);
  r = resolveDeviceType("", "tft", false, "esp32s3", true);
  TEST_ASSERT_EQUAL_STRING("nimbus-tft", r.type);
  // A real e-ink board (an explicit stored value) stays untyped: its build tag, which no manifest carries.
  r = resolveDeviceType("", "eink", false, "esp32s3", true);
  TEST_ASSERT_EQUAL_STRING("esp32s3", r.type);
  TEST_ASSERT_FALSE(r.derived);
  // The web flasher's seed, and a stored type, win; a wrong family's stored type resolves to "" (no update).
  r = resolveDeviceType("nimbus-tft", "", false, "esp32s3", true);
  TEST_ASSERT_EQUAL_STRING("nimbus-tft", r.type);
  TEST_ASSERT_FALSE(r.derived);
  r = resolveDeviceType("freenove-28", "", false, "esp32s3", true);
  TEST_ASSERT_EQUAL_STRING("", r.type);
  // An unseeded Freenove never guesses a size (CUM-417).
  r = resolveDeviceType("", "", true, "cyd", true);
  TEST_ASSERT_EQUAL_STRING("cyd", r.type);
  TEST_ASSERT_FALSE(r.derived);
  // A test image never derives: it keeps its build tag (item 5: test images are never OTA-delivered).
  r = resolveDeviceType("", "", false, "test", false);
  TEST_ASSERT_EQUAL_STRING("test", r.type);
}

// The whole chain on the host: the classic's state, the resolution, the real manifest. Before the fix the resolution was
// the build tag and the check settled "variant"; now it finds v5.2.0.
static void test_e2z65_the_classic_finds_the_published_stable_release() {
  const TypeResolution r = resolveDeviceType("", "", false, "esp32s3", true);
  ManifestInfo m;
  const char* err = nullptr;
  TEST_ASSERT_TRUE_MESSAGE(parseManifest(kPublishedV520Manifest, strlen(kPublishedV520Manifest), r.type, m, &err),
                           err ? err : "");
  TEST_ASSERT_EQUAL_STRING("v5.2.0", m.version);
}

static void test_derive_device_type() {
  char b[24];
  // Solide + TFT -> nimbus-tft (the Solide family has exactly one type).
  TEST_ASSERT_EQUAL_UINT(10, deriveDeviceType(b, sizeof b, false, true));
  TEST_ASSERT_EQUAL_STRING("nimbus-tft", b);
  // Solide + e-ink -> untyped (frozen, no updates).
  TEST_ASSERT_EQUAL_UINT(0, deriveDeviceType(b, sizeof b, false, false));
  TEST_ASSERT_EQUAL_STRING("", b);
  // CUM-417: an unseeded Freenove must NOT guess a size - it derives "" so no
  // update is offered and the board reflashes with an explicit size. Guessing
  // freenove-28 could push a mis-sized image onto a 3.5in/4.0in Freenove.
  TEST_ASSERT_EQUAL_UINT(0, deriveDeviceType(b, sizeof b, true, true));
  TEST_ASSERT_EQUAL_STRING("", b);
  // The Solide derivation must still be one this board is allowed to run.
  deriveDeviceType(b, sizeof b, false, true);
  TEST_ASSERT_TRUE(typeAllowedForBoard(b, false));
  // Too-small buffer refuses cleanly.
  TEST_ASSERT_EQUAL_UINT(0, deriveDeviceType(b, 4, false, true));
  TEST_ASSERT_EQUAL_STRING("", b);
}

// CUM-417 class rule: hardware identity may derive a type ONLY when the board
// family has exactly one valid type. Enumerate every (family, screen) with no
// seed and assert the invariant - a family with more than one size (Freenove:
// 28/35/40) always derives "" (refuse, don't guess); a single-type family
// (Solide: nimbus-tft) may derive that one type. Whatever is derived must pass
// typeAllowedForBoard, and a non-empty derivation implies a single-type family.
static void test_derive_only_when_family_is_unambiguous() {
  struct Case { bool isFreenove; bool screenIsTft; };
  const Case kCases[] = {
      {false, true},   // Solide + tft
      {false, false},  // Solide + eink
      {true, true},    // Freenove + tft (unseeded - three sizes, ambiguous)
      {true, false},   // Freenove + eink
  };
  for (const auto& c : kCases) {
    // How many of the four frozen slugs this board family accepts.
    const char* kAll[] = {kTypeNimbusTft, kTypeFreenove28, kTypeFreenove35,
                          kTypeFreenove40};
    int familyTypes = 0;
    for (const char* t : kAll)
      if (typeAllowedForBoard(t, c.isFreenove)) familyTypes++;

    char b[24];
    size_t n = deriveDeviceType(b, sizeof b, c.isFreenove, c.screenIsTft);
    if (n > 0) {
      // A derivation only happens for a single-type family, and it is valid.
      TEST_ASSERT_EQUAL_UINT(1, familyTypes);
      TEST_ASSERT_TRUE(typeAllowedForBoard(b, c.isFreenove));
    } else {
      // Refused: either a multi-size family (never guess) or a non-tft screen.
      TEST_ASSERT_EQUAL_STRING("", b);
      TEST_ASSERT_TRUE(familyTypes != 1 || !c.screenIsTft);
    }
  }
}

// --- manifest ---------------------------------------------------------------

static const char* kSha64 =
    "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";

static void makeManifestJson(char* buf, size_t cap, const char* schema,
                             const char* url, const char* size,
                             const char* sha, const char* sig,
                             const char* minVersion = "") {
  snprintf(buf, cap,
           "{\"schema\":%s,\"version\":\"v2.11.0\",\"build\":\"v2.11.0-0-gabc\","
           "\"notes\":\"test release\",\"minVersion\":\"%s\",\"variants\":{"
           "\"nimbus-tft\":{\"url\":\"%s\",\"size\":%s,\"sha256\":\"%s\","
           "\"sig\":\"%s\"},"
           "\"freenove-28\":{\"url\":\"https://x/y.bin\",\"size\":3000000,"
           "\"sha256\":\"%s\",\"sig\":\"%s\"}}}",
           schema, minVersion, url, size, sha, sig, kSha64, "TWFuTWFuTWFu");
}

static void test_manifest_valid() {
  char json[900];
  makeManifestJson(json, sizeof json, "2",
                   "https://github.com/x/y/releases/download/v2.11.0/fw.bin",
                   "3014656", kSha64, "TWFuTWFuTWFu");
  ManifestInfo m;
  const char* err = nullptr;
  TEST_ASSERT_TRUE(parseManifest(json, strlen(json), "nimbus-tft", m, &err));
  TEST_ASSERT_EQUAL_STRING("v2.11.0", m.version);
  TEST_ASSERT_EQUAL_STRING("test release", m.notes);
  TEST_ASSERT_EQUAL_UINT32(3014656u, m.v.size);
  TEST_ASSERT_EQUAL_STRING(kSha64, m.v.shaHex);
  TEST_ASSERT_EQUAL_HEX8(0x01, m.v.sha256[0]);
  TEST_ASSERT_EQUAL_HEX8(0xef, m.v.sha256[31]);
  TEST_ASSERT_EQUAL_UINT8(9, m.v.sigLen);  // "ManManMan"
  // the other typed variant parses independently
  ManifestInfo t;
  TEST_ASSERT_TRUE(parseManifest(json, strlen(json), "freenove-28", t, &err));
  TEST_ASSERT_EQUAL_UINT32(3000000u, t.v.size);
  // an untyped device ("") matches no variant -> "no update"
  ManifestInfo u;
  TEST_ASSERT_FALSE(parseManifest(json, strlen(json), "", u, &err));
  TEST_ASSERT_EQUAL_STRING("schema", err);  // empty variant rejected up front
}

static void test_manifest_uppercase_sha_canonicalized() {
  char upper[65];
  for (int i = 0; i < 64; i++) {
    char c = kSha64[i];
    upper[i] = (c >= 'a' && c <= 'f') ? (char)(c - 32) : c;
  }
  upper[64] = '\0';
  char json[900];
  makeManifestJson(json, sizeof json, "2", "https://x/fw.bin", "3014656",
                   upper, "TWFuTWFuTWFu");
  ManifestInfo m;
  TEST_ASSERT_TRUE(parseManifest(json, strlen(json), "nimbus-tft", m));
  TEST_ASSERT_EQUAL_STRING(kSha64, m.v.shaHex);  // lowercased for the message
}

static void test_manifest_rejects() {
  char json[900];
  ManifestInfo m;
  const char* err;

  makeManifestJson(json, sizeof json, "1", "https://x/fw.bin", "3014656",
                   kSha64, "TWFuTWFuTWFu");  // legacy schema 1 now rejected
  TEST_ASSERT_FALSE(parseManifest(json, strlen(json), "nimbus-tft", m, &err));
  TEST_ASSERT_EQUAL_STRING("schema", err);

  makeManifestJson(json, sizeof json, "3", "https://x/fw.bin", "3014656",
                   kSha64, "TWFuTWFuTWFu");  // future schema also rejected
  TEST_ASSERT_FALSE(parseManifest(json, strlen(json), "nimbus-tft", m, &err));
  TEST_ASSERT_EQUAL_STRING("schema", err);

  makeManifestJson(json, sizeof json, "2", "http://x/fw.bin", "3014656",
                   kSha64, "TWFuTWFuTWFu");  // not https
  TEST_ASSERT_FALSE(parseManifest(json, strlen(json), "nimbus-tft", m, &err));
  TEST_ASSERT_EQUAL_STRING("url", err);

  makeManifestJson(json, sizeof json, "2", "https://x/fw.bin", "1000",
                   kSha64, "TWFuTWFuTWFu");  // below floor
  TEST_ASSERT_FALSE(parseManifest(json, strlen(json), "nimbus-tft", m, &err));
  TEST_ASSERT_EQUAL_STRING("size", err);

  makeManifestJson(json, sizeof json, "2", "https://x/fw.bin", "9000000",
                   kSha64, "TWFuTWFuTWFu");  // above one slot
  TEST_ASSERT_FALSE(parseManifest(json, strlen(json), "nimbus-tft", m, &err));
  TEST_ASSERT_EQUAL_STRING("size", err);

  makeManifestJson(json, sizeof json, "2", "https://x/fw.bin", "3014656",
                   "deadbeef", "TWFuTWFuTWFu");  // short sha
  TEST_ASSERT_FALSE(parseManifest(json, strlen(json), "nimbus-tft", m, &err));
  TEST_ASSERT_EQUAL_STRING("sha256", err);

  makeManifestJson(json, sizeof json, "2", "https://x/fw.bin", "3014656",
                   kSha64, "!!bad!!!");  // bad b64
  TEST_ASSERT_FALSE(parseManifest(json, strlen(json), "nimbus-tft", m, &err));
  TEST_ASSERT_EQUAL_STRING("sig", err);

  makeManifestJson(json, sizeof json, "2", "https://x/fw.bin", "3014656",
                   kSha64, "TWFuTWFuTWFu");
  TEST_ASSERT_FALSE(parseManifest(json, strlen(json), "freenove-99", m, &err));
  TEST_ASSERT_EQUAL_STRING("variant", err);  // unknown/absent device type

  makeManifestJson(json, sizeof json, "2", "https://x/fw.bin", "3014656",
                   kSha64, "TWFuTWFuTWFu", "not-a-version");
  TEST_ASSERT_FALSE(parseManifest(json, strlen(json), "nimbus-tft", m, &err));
  TEST_ASSERT_EQUAL_STRING("version", err);  // bad minVersion

  TEST_ASSERT_FALSE(parseManifest("{", 1, "nimbus-tft", m, &err));  // truncated json
}

// CUM-388: the device-side typed lookup REFUSES a manifest entry of another type. A board
// looks up only its OWN type key, so a manifest that carries only other types yields
// "variant" (settled "no update"), never a wrong-pinout image. Iterated over EVERY
// (device type x present-entry) pair so a new type added without its own guard fails here,
// not one hand-picked case - the class rule behind the release mapping gate.
static void test_cross_type_manifest_refused() {
  const char* kAll[] = {kTypeNimbusTft, kTypeFreenove28, kTypeFreenove35, kTypeFreenove40};
  for (const char* present : kAll) {
    char json[400];
    snprintf(json, sizeof json,
             "{\"schema\":2,\"version\":\"v9.9.9\",\"variants\":{"
             "\"%s\":{\"url\":\"https://x/y.bin\",\"size\":3000000,"
             "\"sha256\":\"%s\",\"sig\":\"TWFuTWFuTWFu\"}}}",
             present, kSha64);
    for (const char* device : kAll) {
      ManifestInfo m;
      const char* err = nullptr;
      bool ok = parseManifest(json, strlen(json), device, m, &err);
      if (strcmp(device, present) == 0) {
        TEST_ASSERT_TRUE_MESSAGE(ok, "a device must accept its OWN type's entry");
      } else {
        TEST_ASSERT_FALSE_MESSAGE(ok, "a device must refuse a manifest of ANOTHER type");
        TEST_ASSERT_EQUAL_STRING("variant", err);
      }
    }
  }
}

// CUM-388: typeAllowedForBoard must partition ALL four types into EXACTLY one board family,
// disjointly - so a misseeded NVS type from the wrong family resolves to "" and pulls no
// image (the runtime twin of the compile-time board<->variant static_assert). Class rule
// over every type: a new slug that no board (or both boards) accepts fails this test.
static void test_type_family_partition_total_and_disjoint() {
  const char* kAll[] = {kTypeNimbusTft, kTypeFreenove28, kTypeFreenove35, kTypeFreenove40};
  for (const char* t : kAll) {
    bool solide = typeAllowedForBoard(t, false);
    bool freenove = typeAllowedForBoard(t, true);
    TEST_ASSERT_TRUE_MESSAGE(solide != freenove,
                             "each type must be owned by EXACTLY one board family");
  }
  // The families themselves: the TFT board owns only nimbus-tft; the Freenove owns the sizes.
  TEST_ASSERT_TRUE(typeAllowedForBoard(kTypeNimbusTft, false));
  TEST_ASSERT_TRUE(typeAllowedForBoard(kTypeFreenove28, true));
  TEST_ASSERT_TRUE(typeAllowedForBoard(kTypeFreenove35, true));
  TEST_ASSERT_TRUE(typeAllowedForBoard(kTypeFreenove40, true));
}

// --- state machine ----------------------------------------------------------

static void test_state_machine() {
  TEST_ASSERT_TRUE(canCheck(State::Idle));
  TEST_ASSERT_TRUE(canCheck(State::UpToDate));
  TEST_ASSERT_TRUE(canCheck(State::Available));
  TEST_ASSERT_TRUE(canCheck(State::Error));
  TEST_ASSERT_FALSE(canCheck(State::Checking));
  TEST_ASSERT_FALSE(canCheck(State::Downloading));
  TEST_ASSERT_FALSE(canCheck(State::Verifying));
  TEST_ASSERT_FALSE(canCheck(State::ReadyToReboot));
  TEST_ASSERT_FALSE(canCheck(State::Unsupported));

  TEST_ASSERT_TRUE(canInstall(State::Available));
  TEST_ASSERT_FALSE(canInstall(State::Idle));
  TEST_ASSERT_FALSE(canInstall(State::UpToDate));
  TEST_ASSERT_FALSE(canInstall(State::Downloading));
  TEST_ASSERT_FALSE(canInstall(State::Error));

  TEST_ASSERT_EQUAL_STRING("available", stateStr(State::Available));
  TEST_ASSERT_EQUAL_STRING("unsupported", stateStr(State::Unsupported));
}

// --- eligibility ------------------------------------------------------------

static ManifestInfo mkM(const char* ver, const char* minV = "") {
  ManifestInfo m;
  strncpy(m.version, ver, sizeof(m.version) - 1);
  strncpy(m.minVersion, minV, sizeof(m.minVersion) - 1);
  return m;
}

static void test_eligibility() {
  TEST_ASSERT_EQUAL_INT((int)Eligibility::Newer,
                        (int)eligibility("v2.10.0", mkM("v2.11.0")));
  TEST_ASSERT_EQUAL_INT((int)Eligibility::Same,
                        (int)eligibility("v2.11.0", mkM("v2.11.0")));
  TEST_ASSERT_EQUAL_INT((int)Eligibility::Older,
                        (int)eligibility("v2.12.0", mkM("v2.11.0")));
  // minVersion floor blocks the auto jump
  TEST_ASSERT_EQUAL_INT((int)Eligibility::BlockedMinVersion,
                        (int)eligibility("v1.9.0", mkM("v2.11.0", "v2.0.0")));
  TEST_ASSERT_EQUAL_INT((int)Eligibility::Newer,
                        (int)eligibility("v2.5.0", mkM("v2.11.0", "v2.0.0")));
  TEST_ASSERT_TRUE(autoEligible(Eligibility::Newer));
  TEST_ASSERT_FALSE(autoEligible(Eligibility::Same));
  TEST_ASSERT_FALSE(autoEligible(Eligibility::Older));
  TEST_ASSERT_FALSE(autoEligible(Eligibility::BlockedMinVersion));
}

// --- boot health / rollback -------------------------------------------------

static void test_rollback_policy() {
  TEST_ASSERT_FALSE(shouldRollback(false, 99));   // no pending flag => never
  TEST_ASSERT_FALSE(shouldRollback(true, 1));
  TEST_ASSERT_FALSE(shouldRollback(true, 3));     // third attempt still allowed
  TEST_ASSERT_TRUE(shouldRollback(true, 4));      // exhausted
}

static void test_boot_healthy() {
  TEST_ASSERT_FALSE(bootHealthy(60, true));
  TEST_ASSERT_TRUE(bootHealthy(120, true));
  TEST_ASSERT_FALSE(bootHealthy(120, false));     // no WiFi => longer bar
  TEST_ASSERT_FALSE(bootHealthy(599, false));
  TEST_ASSERT_TRUE(bootHealthy(600, false));
}

// --- auto-install idle window ------------------------------------------------

static IdleSnapshot idle() {
  IdleSnapshot s;
  s.onExternalPower = true;
  s.battPct = 100;
  s.internalFreeB = 40000;
  return s;
}

static void test_auto_install_window() {
  TEST_ASSERT_TRUE(autoInstallAllowed(idle()));
  { IdleSnapshot s = idle(); s.turnInFlight = true;  TEST_ASSERT_FALSE(autoInstallAllowed(s)); }
  { IdleSnapshot s = idle(); s.voiceActive = true;   TEST_ASSERT_FALSE(autoInstallAllowed(s)); }
  { IdleSnapshot s = idle(); s.audioPlaying = true;  TEST_ASSERT_FALSE(autoInstallAllowed(s)); }
  { IdleSnapshot s = idle(); s.internalFreeB = 20000; TEST_ASSERT_FALSE(autoInstallAllowed(s)); }
  // battery: external power excuses a low pack; on battery the floor applies
  { IdleSnapshot s = idle(); s.onExternalPower = false; s.battPct = 49;
    TEST_ASSERT_FALSE(autoInstallAllowed(s)); }
  { IdleSnapshot s = idle(); s.onExternalPower = false; s.battPct = 50;
    TEST_ASSERT_TRUE(autoInstallAllowed(s)); }
  { IdleSnapshot s = idle(); s.battPct = 5;  // charging/full/external => ok
    TEST_ASSERT_TRUE(autoInstallAllowed(s)); }
  // The health ESTIMATE never gates the auto path (advisory, owner decision Oct 2026),
  // on battery or on power, at any value.
  for (int h = 0; h <= 100; ++h) {
    IdleSnapshot s = idle(); s.onExternalPower = false; s.battPct = 90; s.healthPct = (uint8_t)h;
    TEST_ASSERT_TRUE(autoInstallAllowed(s));
    s.onExternalPower = true;
    TEST_ASSERT_TRUE(autoInstallAllowed(s));
  }
  // Counter-test: the level floor it still enforces is not masked by the change.
  { IdleSnapshot s = idle(); s.onExternalPower = false; s.battPct = 49; s.healthPct = 100;
    TEST_ASSERT_FALSE(autoInstallAllowed(s)); }
}

// --- battery / health install gate ------------------------------------------

static void test_install_gate() {
  auto in = [](bool mon, bool ext, int pct, uint8_t h) {
    InstallGateInput g; g.battMonEnabled = mon; g.onExternalPower = ext;
    g.battPct = pct; g.healthPct = h; return g;
  };
  // healthy pack on battery: allowed
  TEST_ASSERT_EQUAL_INT((int)InstallGate::Allowed, (int)installGate(in(true, false, 80, 100)));
  // exactly at the floors: allowed (>=)
  TEST_ASSERT_EQUAL_INT((int)InstallGate::Allowed, (int)installGate(in(true, false, 40, 60)));
  // below level floor -> NeedPower
  TEST_ASSERT_EQUAL_INT((int)InstallGate::NeedPower, (int)installGate(in(true, false, 39, 100)));
  // healthy level but a low health ESTIMATE -> allowed, with the advisory note
  TEST_ASSERT_EQUAL_INT((int)InstallGate::Allowed, (int)installGate(in(true, false, 80, 59)));
  TEST_ASSERT_TRUE(healthAdvisory(in(true, false, 80, 59)));
  TEST_ASSERT_FALSE(healthAdvisory(in(true, false, 80, 60)));
  TEST_ASSERT_FALSE(healthAdvisory(in(true, true, 80, 10)));    // on power: no note
  TEST_ASSERT_FALSE(healthAdvisory(in(false, false, 80, 10)));  // no pack monitored
  // both low: level checked first -> NeedPower
  TEST_ASSERT_EQUAL_INT((int)InstallGate::NeedPower, (int)installGate(in(true, false, 10, 10)));
  // external power excuses everything
  TEST_ASSERT_EQUAL_INT((int)InstallGate::Allowed, (int)installGate(in(true, true, 5, 10)));
  // monitoring disabled: no pack to protect, always allowed
  TEST_ASSERT_EQUAL_INT((int)InstallGate::Allowed, (int)installGate(in(false, false, 5, 10)));
  TEST_ASSERT_EQUAL_STRING("allowed", installGateStr(InstallGate::Allowed));
  TEST_ASSERT_EQUAL_STRING("need-power", installGateStr(InstallGate::NeedPower));
  // The class: over every level and health value, health never decides the verdict -
  // only the level floor, power and monitoring do.
  for (int pct = 0; pct <= 100; pct += 3)
    for (int h = 0; h <= 100; h += 7)
      for (int ext = 0; ext < 2; ++ext)
        for (int mon = 0; mon < 2; ++mon) {
          const InstallGate want = (mon && !ext && pct < kManualBattFloorPct)
                                       ? InstallGate::NeedPower : InstallGate::Allowed;
          TEST_ASSERT_EQUAL_INT((int)want, (int)installGate(in(mon, ext, pct, (uint8_t)h)));
        }
  // The note's copy: plain words, one next step (keep it plugged in), no em dash (copy pass of 15 Dec 2026).
  const std::string note = kHealthAdvisoryNote;
  TEST_ASSERT_TRUE(note.find("plugged in") != std::string::npos);
  TEST_ASSERT_TRUE(note.find("health") == std::string::npos);
  TEST_ASSERT_TRUE(note.find("\xE2\x80\x94") == std::string::npos);
  TEST_ASSERT_TRUE(note.find("recalibrate") == std::string::npos);
}

// --- the rollback guard on a failing store (program 2026-10-18 lane C) ------
// A boot attempt that cannot be stored counts as over budget, so a crash-looping image
// on a full NVS still rolls back; a stored one keeps the 3-attempt budget.
static void test_rollback_counts_an_unstored_attempt_as_over_budget() {
  for (uint8_t boots = 0; boots <= 6; ++boots) {
    TEST_ASSERT_EQUAL(shouldRollback(true, boots), rollbackOnBoot(true, boots, true));
    TEST_ASSERT_TRUE(rollbackOnBoot(true, boots, false));
    TEST_ASSERT_FALSE(rollbackOnBoot(false, boots, false));   // nothing pending: never
  }
  // The bad-image drill on a store that refuses every attempt write: boot 1 rolls back.
  TEST_ASSERT_TRUE(rollbackOnBoot(true, 1, false));
  // ...and on a healthy store it rolls back within 3 boots (the OTASIM leg).
  int boots = 0;
  bool rolled = false;
  while (!rolled && boots < 10) rolled = rollbackOnBoot(true, (uint8_t)++boots, true);
  TEST_ASSERT_TRUE(rolled);
  TEST_ASSERT_TRUE(boots <= kOtaMaxBootAttempts + 1);
}

// The install arms the guard only when every guard key reads back; a failing store
// (any one key that did not land) refuses with storage_full before the flip.
static void test_guard_readback_refuses_on_a_failing_store() {
  GuardReadback ok;
  ok.prevWant = "app0"; ok.prevStored = "app0"; ok.bootsStored = 0; ok.pendStored = 1;
  TEST_ASSERT_TRUE(guardArmed(ok));
  for (int fail = 0; fail < 8; ++fail) {   // every subset of the three keys failing
    if (!fail) continue;
    GuardReadback g = ok;
    if (fail & 1) g.prevStored = "app1";   // the old value stayed
    if (fail & 2) g.bootsStored = 2;
    if (fail & 4) g.pendStored = 0;
    TEST_ASSERT_FALSE(guardArmed(g));
  }
  GuardReadback empty = ok;
  empty.prevStored = "";   // the write of a fresh key did not land
  TEST_ASSERT_FALSE(guardArmed(empty));
  GuardReadback prefix = ok;
  prefix.prevStored = "app";
  TEST_ASSERT_FALSE(guardArmed(prefix));
  TEST_ASSERT_EQUAL_STRING("storage_full", kStorageFullRefusal);
}

// --- definitive check result ------------------------------------------------

static void test_check_result() {
  TEST_ASSERT_EQUAL_INT((int)CheckResult::UpToDate,   (int)checkResult(State::UpToDate, true));
  TEST_ASSERT_EQUAL_INT((int)CheckResult::NewVersion, (int)checkResult(State::Available, true));
  // Error that reached the server = a bad manifest; that didn't = unreachable
  TEST_ASSERT_EQUAL_INT((int)CheckResult::Failed,      (int)checkResult(State::Error, true));
  TEST_ASSERT_EQUAL_INT((int)CheckResult::Unreachable, (int)checkResult(State::Error, false));
  // still-running / never-checked states are Pending, never a false terminal
  TEST_ASSERT_EQUAL_INT((int)CheckResult::Pending, (int)checkResult(State::Checking, true));
  TEST_ASSERT_EQUAL_INT((int)CheckResult::Pending, (int)checkResult(State::Idle, false));
  TEST_ASSERT_EQUAL_STRING("up-to-date", checkResultStr(CheckResult::UpToDate));
  TEST_ASSERT_EQUAL_STRING("new-version", checkResultStr(CheckResult::NewVersion));
  TEST_ASSERT_EQUAL_STRING("unreachable", checkResultStr(CheckResult::Unreachable));
  TEST_ASSERT_EQUAL_STRING("failed", checkResultStr(CheckResult::Failed));
}

// CUM-441: the async, tunnel-safe check contract, locked as a CLASS. POST
// /api/ota/check answers immediately (202) and the manifest fetch + verify run
// OFF the web task, so through the remote relay tunnel the browser gets the fast
// accept, never a raw upstream 5xx while the device finishes. Two pure invariants
// keep that honest, asserted below over EVERY State the firmware knows:
//   (1) single-flight: a check may START only from a settled state, so a second
//       check while one is in flight (any busy state) is refused and can never
//       spin a second fetch;
//   (2) poll-never-hangs: the verdict a client reads from /api/state is Pending
//       while (and only while) the check has not settled to an outcome, then a
//       definitive result - so a poller keeps waiting rather than reading a stale
//       prior verdict or a false terminal mid-check.
// The scan is driven off stateStr()'s default-less switch, not a hand-listed
// array: a NEW enum value forces that switch to name it (a compiler -Wswitch
// break otherwise), which makes it a non-"?" state this loop then REQUIRES to be
// classified below - an unclassified new state FAILS here. That is the class rule
// with teeth (AGENTS.md section 3): a new case with no guard cannot pass green.
static void test_check_async_lifecycle() {
  int seen = 0;
  for (int i = 0; i < 64; i++) {           // State is a uint8_t enum; scan its range
    const State s = static_cast<State>(i);
    const char* name = stateStr(s);
    if (!std::strcmp(name, "?")) continue;  // not a real state the firmware names
    seen++;
    // Every real state must fall into exactly one class the async-check contract
    // understands. A newly-added state that no one classified lands in none of
    // these and trips this assertion, rather than silently defaulting.
    const bool settled = (s == State::Idle || s == State::UpToDate ||
                          s == State::Available || s == State::Error);
    const bool busy = (s == State::Checking || s == State::Downloading ||
                       s == State::Verifying || s == State::ReadyToReboot);
    const bool unsupported = (s == State::Unsupported);
    TEST_ASSERT_TRUE_MESSAGE(settled || busy || unsupported,
        "a new OTA State is unclassified in the async-check contract test (CUM-441)");
    // (1) single-flight: canCheck is true IFF settled. Every busy state and
    // Unsupported refuse, so a click during a check can never launch a 2nd fetch.
    if (settled)
      TEST_ASSERT_TRUE_MESSAGE(canCheck(s), "a settled state must accept a new check");
    else
      TEST_ASSERT_FALSE_MESSAGE(canCheck(s), "a busy/unsupported state must refuse a second check");
    // (2) poll-never-hangs: only a settled check OUTCOME (up-to-date / available /
    // error) is definitive; Idle/Checking and the install states poll as Pending.
    const bool outcome = (s == State::UpToDate || s == State::Available ||
                          s == State::Error);
    if (outcome) {
      TEST_ASSERT_TRUE_MESSAGE(checkResult(s, true) != CheckResult::Pending,
          "a settled check outcome must be a definitive result, never pending");
    } else {
      TEST_ASSERT_EQUAL_INT_MESSAGE((int)CheckResult::Pending, (int)checkResult(s, true),
          "a non-outcome state must poll as pending");
      TEST_ASSERT_EQUAL_INT_MESSAGE((int)CheckResult::Pending, (int)checkResult(s, false),
          "a non-outcome state must poll as pending regardless of reachability");
    }
  }
  TEST_ASSERT_TRUE_MESSAGE(seen >= 9, "stateStr scan found fewer states than expected");

  // The exact transitions the finding names: checking -> {up-to-date | available |
  // failed | unreachable}, each derived from the ONE settled State the check task
  // sets plus whether the fetch reached the server.
  TEST_ASSERT_EQUAL_INT((int)CheckResult::Pending,     (int)checkResult(State::Checking, false));
  TEST_ASSERT_EQUAL_INT((int)CheckResult::UpToDate,    (int)checkResult(State::UpToDate, true));
  TEST_ASSERT_EQUAL_INT((int)CheckResult::NewVersion,  (int)checkResult(State::Available, true));
  TEST_ASSERT_EQUAL_INT((int)CheckResult::Failed,      (int)checkResult(State::Error, true));
  TEST_ASSERT_EQUAL_INT((int)CheckResult::Unreachable, (int)checkResult(State::Error, false));

  // While checking, the state is exposed honestly (the web UI shows "Checking for
  // updates..." and keeps polling) and offers no Install - never a stale verdict.
  TEST_ASSERT_EQUAL_STRING("checking", stateStr(State::Checking));
  TEST_ASSERT_EQUAL_INT((int)State::Checking, (int)stateFromStr("checking"));
  UpdateView chk = updateView(State::Checking, -1, "v9.9.9", "", "v1.0.0");
  TEST_ASSERT_TRUE(chk.busy);
  TEST_ASSERT_FALSE(chk.showInstall);
  TEST_ASSERT_EQUAL_STRING("Checking for updates...", chk.line);
}

static void test_state_from_str_roundtrips() {
  const State all[] = {State::Idle, State::Checking, State::UpToDate, State::Available,
                       State::Downloading, State::Verifying, State::ReadyToReboot,
                       State::Error, State::Unsupported};
  for (State s : all)
    TEST_ASSERT_EQUAL_INT((int)s, (int)stateFromStr(stateStr(s)));
  TEST_ASSERT_EQUAL_INT((int)State::Idle, (int)stateFromStr("bogus"));
  TEST_ASSERT_EQUAL_INT((int)State::Idle, (int)stateFromStr(nullptr));
}

// CUM-193: the device screen + web UI describe the update state from this one
// pure view. Locks the owner-facing copy and the affordance flags per state.
static void test_update_view() {
  UpdateView idle = updateView(State::Idle, -1, "", "", "v4.4.0");
  TEST_ASSERT_EQUAL_STRING("", idle.line);   // Idle keeps the control's default help
  TEST_ASSERT_FALSE(idle.busy);
  TEST_ASSERT_FALSE(idle.showInstall);

  UpdateView chk = updateView(State::Checking, -1, "", "", "v4.4.0");
  TEST_ASSERT_EQUAL_STRING("Checking for updates...", chk.line);
  TEST_ASSERT_TRUE(chk.busy);                // the in-progress affordance
  TEST_ASSERT_FALSE(chk.showInstall);

  UpdateView utd = updateView(State::UpToDate, -1, "", "", "v4.4.0");
  TEST_ASSERT_EQUAL_STRING("Up to date - v4.4.0", utd.line);
  TEST_ASSERT_FALSE(utd.busy);
  TEST_ASSERT_FALSE(utd.showInstall);

  UpdateView av = updateView(State::Available, -1, "v4.4.1", "", "v4.4.0");
  TEST_ASSERT_EQUAL_STRING("Update available: v4.4.1", av.line);
  TEST_ASSERT_FALSE(av.busy);
  TEST_ASSERT_TRUE(av.showInstall);          // offer Install
  UpdateView av2 = updateView(State::Available, -1, "", "", "v4.4.0");
  TEST_ASSERT_EQUAL_STRING("Update available: a new version", av2.line);
  TEST_ASSERT_TRUE(av2.showInstall);

  UpdateView dl = updateView(State::Downloading, 42, "v4.4.1", "", "v4.4.0");
  TEST_ASSERT_EQUAL_STRING("Installing... 42%", dl.line);
  TEST_ASSERT_TRUE(dl.busy);
  TEST_ASSERT_EQUAL_INT(42, dl.pct);
  UpdateView dl0 = updateView(State::Downloading, -1, "", "", "");
  TEST_ASSERT_EQUAL_STRING("Installing...", dl0.line);

  // The copy pass of 15 Dec 2026: the cause is a slug, so it stays in the log and /api/state; the screen says
  // what happens next and carries the support reference.
  UpdateView err = updateView(State::Error, -1, "", "no-release", "v4.4.0");
  TEST_ASSERT_EQUAL_STRING("Check failed. It tries again later. (ref U04)", err.line);   // a failed check
  TEST_ASSERT_FALSE(err.busy);
  UpdateView err2 = updateView(State::Error, -1, "", "", "v4.4.0");
  TEST_ASSERT_EQUAL_STRING(err.line, err2.line);
  // Review copyc-5: a failed install has its own line and reference, and promises no retry.
  UpdateView inst = updateView(State::Error, -1, "", "sha-fail", "v4.4.0", /*installFailed=*/true);
  TEST_ASSERT_EQUAL_STRING("The update didn't install. (ref U07)", inst.line);

  UpdateView un = updateView(State::Unsupported, -1, "", "", "v4.4.0");
  TEST_ASSERT_EQUAL_STRING("Update by USB: docs.cumulo-nimbus.ai/flash", un.line);

  TEST_ASSERT_TRUE(updateView(State::Verifying, -1, "", "", "").busy);
  TEST_ASSERT_TRUE(updateView(State::ReadyToReboot, -1, "", "", "").busy);

  // Every line fits the device's ~48-char printable-ASCII row.
  const State all[] = {State::Idle, State::Checking, State::UpToDate, State::Available,
                       State::Downloading, State::Verifying, State::ReadyToReboot,
                       State::Error, State::Unsupported};
  for (State s : all) {
    UpdateView v = updateView(s, 100, "v4.4.1", "sha-fail", "v4.4.0");
    for (const char* p = v.line; *p; ++p)
      TEST_ASSERT_TRUE_MESSAGE(*p >= 32 && *p < 127, "update line has a non-ASCII byte");
    TEST_ASSERT_TRUE_MESSAGE(strlen(v.line) < 48, "update line overruns the 48-char row");
  }
}

// CUM-264 #1: the "latest vs available" verdict and the status token must render
// from the SAME state read, so they can never contradict. Both stateStr(s) (the
// panel's Status field) and updateView(s).line (the verdict line) are pure
// functions of ONE State - this property test fails if any State could show a
// "latest/up to date" verdict while the status says "available" (the owner's
// screenshot) or the reverse. The web panel enforces this by re-deriving fwMsg
// from d.ota (== stateStr) on every render; this locks the invariant the panel
// leans on, across EVERY enum value, so a new state cannot reintroduce the drift.
static void test_verdict_status_consistency() {
  const State all[] = {State::Idle, State::Checking, State::UpToDate, State::Available,
                       State::Downloading, State::Verifying, State::ReadyToReboot,
                       State::Error, State::Unsupported};
  for (State s : all) {
    const char* status = stateStr(s);
    UpdateView v = updateView(s, -1, "v4.4.6", "", "v4.4.2");
    std::string line = v.line;
    bool saysAvailable = line.find("available") != std::string::npos ||
                         line.find("Available") != std::string::npos;
    bool saysUpToDate  = line.find("Up to date") != std::string::npos ||
                         line.find("up to date") != std::string::npos ||
                         line.find("latest") != std::string::npos;
    if (!std::strcmp(status, "available")) {
      TEST_ASSERT_TRUE_MESSAGE(saysAvailable, "available status must show an available verdict");
      TEST_ASSERT_FALSE_MESSAGE(saysUpToDate, "available status must NOT show an up-to-date verdict");
      TEST_ASSERT_TRUE_MESSAGE(v.showInstall, "available status must offer Install");
    }
    if (!std::strcmp(status, "up-to-date")) {
      TEST_ASSERT_TRUE_MESSAGE(saysUpToDate, "up-to-date status must show an up-to-date verdict");
      TEST_ASSERT_FALSE_MESSAGE(saysAvailable, "up-to-date status must NOT show an available verdict");
      TEST_ASSERT_FALSE_MESSAGE(v.showInstall, "up-to-date status must NOT offer Install");
    }
    // No non-terminal state may claim either verdict (a stale claim next to a
    // busy/idle status is the same class of contradiction).
    if (std::strcmp(status, "available") && std::strcmp(status, "up-to-date")) {
      TEST_ASSERT_FALSE_MESSAGE(saysAvailable && v.showInstall,
                                "only the available state offers Install with an available verdict");
    }
  }
}

// The review of 15 Dec 2026: every install refusal names its own cause and next step, chosen by the code; only
// the unknown fallback carries (ref U03); /update's lines name the command, the screen and page say "try again".
static void test_install_refusal_copy() {
  const char* codes[] = {"need-power", "no-wifi", "unsupported", "busy", "low-heap", "not-newer", "not-available",
                         "min-version", "task", "", nullptr};
  for (bool chat : {false, true}) {
    for (bool au : {false, true}) {
      for (const char* c : codes) {
        const std::string l = installRefusalCopy(c, chat, au);
        TEST_ASSERT_FALSE(l.empty());
        for (unsigned char ch : l) TEST_ASSERT_TRUE(ch >= 0x20 && ch < 0x7f && ch != '"' && ch != '\\');
        const bool unknown = !c || !*c || !strcmp(c, "task");
        TEST_ASSERT_EQUAL_MESSAGE(unknown, l.find("(ref U03)") != std::string::npos, c ? c : "null");
      }
    }
  }
  auto has = [](const char* l, const char* w) { return std::string(l).find(w) != std::string::npos; };
  // Review copyc2-1: auto-update is off by default, so the default need-power line makes no promise.
  for (bool chat : {false, true}) {
    TEST_ASSERT_FALSE(has(installRefusalCopy("need-power", chat, false), "on its own"));
    TEST_ASSERT_TRUE(has(installRefusalCopy("need-power", chat, true), "installs on its own"));
    TEST_ASSERT_TRUE(has(installRefusalCopy("need-power", chat, false), "Plug the device in"));
  }
  TEST_ASSERT_TRUE(has(installRefusalCopy("need-power", true, false), "/update"));
  TEST_ASSERT_FALSE(has(installRefusalCopy("need-power", false, false), "/update"));
  TEST_ASSERT_TRUE(has(installRefusalCopy("no-wifi", false, false), "Wi-Fi"));
  // Review copyc2-8: "busy" is also a running check.
  TEST_ASSERT_TRUE(has(installRefusalCopy("busy", false, false), "checking or installing"));
  TEST_ASSERT_TRUE(has(installRefusalCopy("not-newer", false, false), "latest version"));
  TEST_ASSERT_TRUE(has(installRefusalCopy("unsupported", true, false), "docs.cumulo-nimbus.ai/flash"));
  TEST_ASSERT_TRUE(has(installRefusalCopy("unsupported", true, false), "settings over"));
}

// CUM-197: a "Check for updates" 409 is always a LOCAL refusal - the copy names
// the real cause and NEVER blames the network.
static void test_check_refusal_copy() {
  TEST_ASSERT_EQUAL_STRING("Not on Wi-Fi. Connect it and try again.", checkRefusalCopy("no-wifi"));
  TEST_ASSERT_EQUAL_STRING("The device is busy. Try again later. (ref U02)", checkRefusalCopy("low-heap"));
  TEST_ASSERT_EQUAL_STRING("Update by USB: docs.cumulo-nimbus.ai/flash",
                           checkRefusalCopy("unsupported"));
  TEST_ASSERT_EQUAL_STRING("An update is running. Try again when it's done.", checkRefusalCopy("busy"));
  TEST_ASSERT_EQUAL_STRING("An update is running. Try again when it's done.", checkRefusalCopy("in-progress"));
  TEST_ASSERT_EQUAL_STRING("Couldn't check right now. Try again. (ref U01)", checkRefusalCopy("weird"));
  TEST_ASSERT_EQUAL_STRING("Couldn't check right now. Try again. (ref U01)", checkRefusalCopy(nullptr));
  const char* reasons[] = {"no-wifi", "low-heap", "unsupported", "busy", "in-progress", "weird", ""};
  for (const char* w : reasons) {
    const char* c = checkRefusalCopy(w);
    TEST_ASSERT_NULL_MESSAGE(strstr(c, "network"), "refusal copy must not blame the network");
    TEST_ASSERT_TRUE_MESSAGE(strlen(c) < 48, "refusal copy overruns the 48-char device row");
  }
}

// CUM-197: a persisted "last result" that names a different version than the one
// running is stale (a later flash bypassed the OTA that wrote it).
static void test_last_result_stale() {
  // ONLY "ok <version>" claims the running image; stale iff that version differs.
  TEST_ASSERT_FALSE(lastResultStale("ok v4.4.0", "v4.4.0"));          // same image
  TEST_ASSERT_TRUE(lastResultStale("ok v4.2.0", "v4.3.0-154-g96b8bb3"));  // the owner's case
  TEST_ASSERT_TRUE(lastResultStale("ok v4.4.0", "v4.2.0"));
  TEST_ASSERT_FALSE(lastResultStale("ok v4.4.0", "v4.4.0-5-gabc"));   // same release, dev suffix
  // Records that intentionally name a NON-running version MUST be kept - a
  // cross-release rollback/dryrun/failed-install is not stale (review finding).
  TEST_ASSERT_FALSE(lastResultStale("rollback v4.4.0", "v4.3.0"));    // rolled back FROM v4.4.0
  TEST_ASSERT_FALSE(lastResultStale("rollback v4.3.0", "v4.3.0"));
  TEST_ASSERT_FALSE(lastResultStale("dryrun ok v4.4.0", "v4.3.0"));   // verified, not installed
  TEST_ASSERT_FALSE(lastResultStale("download v4.4.0", "v4.3.0"));    // failed install of v4.4.0
  TEST_ASSERT_FALSE(lastResultStale("installing v4.4.0", "v4.3.0"));
  // Empty / non-version / non-ok tokens -> leave the record alone.
  TEST_ASSERT_FALSE(lastResultStale("", "v4.4.0"));
  TEST_ASSERT_FALSE(lastResultStale(nullptr, "v4.4.0"));
  TEST_ASSERT_FALSE(lastResultStale("sim-arm app0", "v4.4.0"));
  TEST_ASSERT_FALSE(lastResultStale("rollback-lost", "v4.4.0"));
  TEST_ASSERT_FALSE(lastResultStale("aborted-preflip", "v4.4.0"));
}

// E2-FIX651: "installing <version>" stays on record until the version has run for a while. Whose install is it: one that is
// done, or one that is under way? Every state of the updater, over Wi-Fi and over the cable.
static void test_new_version_runs() {
  for (int i = 0; i <= (int)State::Unsupported; ++i) {
    const State s = (State)i;
    const char* state = stateStr(s);
    TEST_ASSERT_TRUE_MESSAGE(newVersionRuns("installing v6.5.1", "v6.5.1", state), state);
    TEST_ASSERT_TRUE_MESSAGE(newVersionRuns("installing 6.5.1", "v6.5.1", state), state);
    TEST_ASSERT_FALSE_MESSAGE(newVersionRuns("installing v6.5.2", "v6.5.1", state), state);
    const bool underWay = s == State::Downloading || s == State::Verifying || s == State::ReadyToReboot;
    TEST_ASSERT_EQUAL_MESSAGE(!underWay, newVersionRuns("installing usb", "v6.5.1", state), state);
  }
  for (const char* other : {"", "installing", "installing ", "installing v", "installing v6.5.10", "installing v6.5", "ok v6.5.1",
                            "rollback v6.5.1", "dryrun ok v6.5.1", "commit usb", "sim-arm app0"})
    TEST_ASSERT_FALSE_MESSAGE(newVersionRuns(other, "v6.5.1", "idle"), other);
  TEST_ASSERT_FALSE(newVersionRuns(nullptr, "v6.5.1", "idle"));
  TEST_ASSERT_FALSE(newVersionRuns("installing v6.5.1", nullptr, "idle"));
  TEST_ASSERT_TRUE(newVersionRuns("installing usb", "v6.5.1", nullptr));
}

// CUM-264 #2: a HIL simulation "last result" must never reach an owner. The
// class rule (not the instance) - anything carrying kSimResultPrefix is a test
// artifact - so a NEW sim seam that keeps the prefix is caught with no new guard,
// while every real OTA outcome the field can hold is left untouched.
static void test_is_sim_result() {
  using nimbus::ota::isSimResult;
  using nimbus::ota::kSimResultPrefix;
  // Every string the sim seams (simArm) can write today - incl. the owner's
  // exact residue "sim-arm crash" (OTASIM arm crash, see test_l29_release_gate).
  TEST_ASSERT_TRUE(isSimResult("sim-arm app0"));
  TEST_ASSERT_TRUE(isSimResult("sim-arm app1"));
  TEST_ASSERT_TRUE(isSimResult("sim-arm crash"));
  // The class: the prefix itself is the guard - any future "sim-*" label is
  // caught, so a new seam needs no separate rule.
  TEST_ASSERT_TRUE(isSimResult(kSimResultPrefix));
  TEST_ASSERT_TRUE(isSimResult((std::string(kSimResultPrefix) + "whatever-next").c_str()));
  // Every REAL OTA outcome the "last result" field can hold must be preserved.
  TEST_ASSERT_FALSE(isSimResult("ok v4.4.6"));
  TEST_ASSERT_FALSE(isSimResult("rollback v4.4.6"));
  TEST_ASSERT_FALSE(isSimResult("rollback-lost"));
  TEST_ASSERT_FALSE(isSimResult("dryrun ok v4.4.6"));
  TEST_ASSERT_FALSE(isSimResult("installing v4.4.6"));
  TEST_ASSERT_FALSE(isSimResult("download v4.4.6"));
  TEST_ASSERT_FALSE(isSimResult("aborted-preflip"));
  // Empty / null -> nothing to filter.
  TEST_ASSERT_FALSE(isSimResult(""));
  TEST_ASSERT_FALSE(isSimResult(nullptr));
}

// --- RB-OTA1: holdHeads, the candidate channel, fail-closed paths -----------

// A typed manifest for nimbus-tft carrying `holdField` verbatim after "version"
// ("" = no holdHeads field at all).
static void makeHeldJson(char* buf, size_t cap, const char* version, const char* holdField) {
  snprintf(buf, cap,
           "{\"schema\":2,\"version\":\"%s\"%s%s,\"variants\":{"
           "\"nimbus-tft\":{\"url\":\"https://x/fw.bin\",\"size\":3014656,"
           "\"sha256\":\"%s\",\"sig\":\"TWFuTWFuTWFu\"}}}",
           version, holdField[0] ? "," : "", holdField, kSha64);
}

static bool parseHeld(const char* holdField, ManifestInfo& m, const char** err = nullptr) {
  char json[2048];
  makeHeldJson(json, sizeof json, "v5.2.0", holdField);
  return parseManifest(json, strlen(json), "nimbus-tft", m, err);
}

// Older firmware ignores holdHeads: every field the signed message and the install
// use parses the same with and without it, and the signed message is unchanged.
static void test_hold_heads_leave_signed_fields_untouched() {
  ManifestInfo plain, held;
  TEST_ASSERT_TRUE(parseHeld("", plain));
  TEST_ASSERT_TRUE(parseHeld("\"holdHeads\":[\"*/*\",\"!anthropic/claude-sonnet-5-5*\"]", held));
  TEST_ASSERT_EQUAL_STRING(plain.version, held.version);
  TEST_ASSERT_EQUAL_STRING(plain.v.url, held.v.url);
  TEST_ASSERT_EQUAL_UINT32(plain.v.size, held.v.size);
  TEST_ASSERT_EQUAL_STRING(plain.v.shaHex, held.v.shaHex);
  TEST_ASSERT_EQUAL_UINT8(plain.v.sigLen, held.v.sigLen);
  char a[192], b[192];
  TEST_ASSERT_EQUAL_UINT(buildSigMessage(a, sizeof a, plain.version, "nimbus-tft", plain.v.shaHex),
                         buildSigMessage(b, sizeof b, held.version, "nimbus-tft", held.v.shaHex));
  TEST_ASSERT_EQUAL_STRING(a, b);
  TEST_ASSERT_EQUAL_UINT8(0, plain.holdCount);
  TEST_ASSERT_EQUAL_UINT8(2, held.holdCount);
}

static void test_hold_names_head_or_fallback() {
  ManifestInfo m;
  TEST_ASSERT_TRUE(parseHeld("\"holdHeads\":[\"mistral/*\",\"openai/gpt-5.6*\"]", m));
  TEST_ASSERT_TRUE(headHeld(m, "mistral", "mistral-large-4-0"));
  TEST_ASSERT_TRUE(headHeld(m, "openai", "gpt-5.6"));
  TEST_ASSERT_TRUE(headHeld(m, "openai", "gpt-5.6-luna"));
  TEST_ASSERT_FALSE(headHeld(m, "openai", "gpt-5.5"));
  TEST_ASSERT_FALSE(headHeld(m, "anthropic", "claude-sonnet-5-5"));
  TEST_ASSERT_FALSE(headHeld(m, "mistralx", "mistral-large-4-0"));   // host is exact
  // Later entries win: hold everyone, except Sonnet, but hold one dated Sonnet again.
  TEST_ASSERT_TRUE(parseHeld("\"holdHeads\":[\"*/*\",\"!anthropic/claude-sonnet-5-5*\","
                             "\"anthropic/claude-sonnet-5-5-old\"]", m));
  TEST_ASSERT_FALSE(headHeld(m, "anthropic", "claude-sonnet-5-5"));
  TEST_ASSERT_TRUE(headHeld(m, "anthropic", "claude-sonnet-5-5-old"));
  TEST_ASSERT_TRUE(headHeld(m, "anthropic", "claude-haiku-5-5"));
  TEST_ASSERT_TRUE(headHeld(m, "anthropic", "claude-sonnet-5"));   // not the 5-5 family
  TEST_ASSERT_TRUE(headHeld(m, "google", "gemini-9"));   // a host nobody listed
}

// Fail closed: an unknown head (no host or no model) is held by any non-empty hold.
static void test_hold_unknown_head_is_held() {
  ManifestInfo m;
  TEST_ASSERT_TRUE(parseHeld("\"holdHeads\":[\"mistral/*\"]", m));
  TEST_ASSERT_TRUE(headHeld(m, "", "claude-sonnet-5-5"));
  TEST_ASSERT_TRUE(headHeld(m, "anthropic", ""));
  TEST_ASSERT_TRUE(headHeld(m, nullptr, nullptr));
  // No hold at all (or an empty array) holds nothing, unknown heads included.
  TEST_ASSERT_TRUE(parseHeld("", m));
  TEST_ASSERT_FALSE(headHeld(m, "", ""));
  TEST_ASSERT_TRUE(parseHeld("\"holdHeads\":[]", m));
  TEST_ASSERT_FALSE(headHeld(m, "", ""));
}

// Lane E2-FLIP (review A): holdLine names the line a hold guards against moving ONTO. A device
// already running that line is not held by it (an engine-2 device takes the next engine-2 fix);
// a device on another line is. Absent or malformed: the hold applies (fail safe: held), and a
// malformed holdLine never rejects the manifest (older firmware's behaviour, held).
static void test_hold_line_skips_the_line_already_running() {
  ManifestInfo m;
  TEST_ASSERT_TRUE(parseHeld("\"holdHeads\":[\"*/*\"],\"holdLine\":\"e2\"", m));
  TEST_ASSERT_TRUE(headHeld(m, "openai", "gpt-5.6"));
  TEST_ASSERT_FALSE(holdApplies(m, "e2"));   // engine 2 on a held model: not held by an e2 hold
  TEST_ASSERT_TRUE(holdApplies(m, "e1"));    // engine 1 is
  TEST_ASSERT_TRUE(holdApplies(m, ""));
  TEST_ASSERT_TRUE(holdApplies(m, nullptr));
  TEST_ASSERT_TRUE(parseHeld("\"holdHeads\":[\"*/*\"],\"holdLine\":\"e1\"", m));
  TEST_ASSERT_TRUE(holdApplies(m, "e2"));
  TEST_ASSERT_FALSE(holdApplies(m, "e1"));
  TEST_ASSERT_TRUE(parseHeld("\"holdHeads\":[\"*/*\"]", m));   // absent: held
  TEST_ASSERT_TRUE(holdApplies(m, "e2"));
  TEST_ASSERT_TRUE(holdApplies(m, "e1"));
  const char* malformed[] = {"\"E2\"", "\"e3\"", "\"\"", "\"e22\"", "2", "[\"e2\"]", "{\"e2\":1}", "null", "true"};
  for (const char* v : malformed) {
    char field[96];
    snprintf(field, sizeof field, "\"holdHeads\":[\"*/*\"],\"holdLine\":%s", v);
    const char* err = nullptr;
    TEST_ASSERT_TRUE_MESSAGE(parseHeld(field, m, &err), v);   // the manifest stands
    TEST_ASSERT_TRUE_MESSAGE(holdApplies(m, "e2"), v);        // and the hold applies
    TEST_ASSERT_TRUE_MESSAGE(holdApplies(m, "e1"), v);
  }
}

// Review A: v5.2.x ignores the new field. v5.2.1's parser (lib/core/src/ota_logic.cpp at the v5.2.1
// tag, the same at v5.2.0) reads the manifest through this exact filter; a field it does not name is
// dropped before anything reads it, so the v6.0.0 manifest parses there with holdHeads intact.
static void test_v521_filter_drops_hold_line() {
  char json[2048];
  makeHeldJson(json, sizeof json, "v6.0.0",
               "\"holdHeads\":[\"*/*\",\"!anthropic/claude-sonnet-5-5-*\",\"!anthropic/claude-sonnet-5-5\"],"
               "\"holdLine\":\"e2\"");
  JsonDocument filter;   // v5.2.1's filter rules, verbatim
  filter["schema"] = true;
  filter["version"] = true;
  filter["build"] = true;
  filter["notes"] = true;
  filter["minVersion"] = true;
  filter["holdHeads"] = true;
  JsonObject fv = filter["variants"]["nimbus-tft"].to<JsonObject>();
  fv["url"] = true;
  fv["size"] = true;
  fv["sha256"] = true;
  fv["sig"] = true;
  JsonDocument doc;
  TEST_ASSERT_TRUE(deserializeJson(doc, json, strlen(json), DeserializationOption::Filter(filter)) ==
                   DeserializationError::Ok);
  TEST_ASSERT_FALSE(doc["holdLine"].is<const char*>());
  TEST_ASSERT_TRUE(doc.as<JsonObjectConst>()["holdLine"].isNull());
  TEST_ASSERT_EQUAL(3, (int)doc["holdHeads"].as<JsonArrayConst>().size());
  TEST_ASSERT_EQUAL_STRING("v6.0.0", doc["version"] | "");
  // And this tree's parser, which reads the field, parses the same manifest whole.
  ManifestInfo m;
  TEST_ASSERT_TRUE(parseManifest(json, strlen(json), "nimbus-tft", m));
  TEST_ASSERT_EQUAL_UINT8(3, m.holdCount);
}

// Fail closed: a malformed holdHeads rejects the whole manifest (no update), never a
// guessed or partial hold. Every malformed shape, one per row.
static void test_hold_malformed_rejects_manifest() {
  const char* bad[] = {
      "\"holdHeads\":\"mistral/*\"",                 // not an array
      "\"holdHeads\":{\"mistral\":\"*\"}",           // an object
      "\"holdHeads\":[3]",                           // not a string
      "\"holdHeads\":[\"mistral\"]",                 // no slash
      "\"holdHeads\":[\"/x\"]",                      // empty host
      "\"holdHeads\":[\"mistral/\"]",                // empty model
      "\"holdHeads\":[\"Mistral/*\"]",               // host not a slug
      "\"holdHeads\":[\"mi*/*\"]",                   // host glob other than "*"
      "\"holdHeads\":[\"mistral/a*b\"]",             // '*' not last
      "\"holdHeads\":[\"mistral/a b\"]",             // space
      "\"holdHeads\":[\"mistral/a/b\"]",             // second slash
      "\"holdHeads\":[\"!\"]",                       // bare exception
      "\"holdHeads\":[\"\"]",                        // empty entry
      "\"holdHeads\":[\"mistral/aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\"]",  // over 63 B
  };
  for (const char* f : bad) {
    ManifestInfo m;
    const char* err = nullptr;
    TEST_ASSERT_FALSE_MESSAGE(parseHeld(f, m, &err), f);
    TEST_ASSERT_EQUAL_STRING_MESSAGE("holdHeads", err, f);
  }
  // Too many entries.
  std::string many = "\"holdHeads\":[";
  for (int i = 0; i <= kMaxHoldHeads; i++) many += std::string(i ? "," : "") + "\"h" + std::to_string(i) + "/*\"";
  many += "]";
  ManifestInfo m;
  TEST_ASSERT_FALSE(parseHeld(many.c_str(), m));
  // Exactly the maximum parses.
  many = "\"holdHeads\":[";
  for (int i = 0; i < kMaxHoldHeads; i++) many += std::string(i ? "," : "") + "\"h" + std::to_string(i) + "/*\"";
  many += "]";
  TEST_ASSERT_TRUE(parseHeld(many.c_str(), m));
  TEST_ASSERT_EQUAL_UINT8(kMaxHoldHeads, m.holdCount);
  // A device with no image in the manifest still settles on "variant" (no update, not
  // an error) whatever the holdHeads field holds.
  {
    char json[600];
    makeHeldJson(json, sizeof json, "v5.2.0", "\"holdHeads\":3");
    const char* err = nullptr;
    TEST_ASSERT_FALSE(parseManifest(json, strlen(json), "freenove-40", m, &err));
    TEST_ASSERT_EQUAL_STRING("variant", err);
  }
  // A truncated manifest (cut inside holdHeads) is no update either.
  char json[600];
  makeHeldJson(json, sizeof json, "v5.2.0", "\"holdHeads\":[\"*/*\"]");
  TEST_ASSERT_FALSE(parseManifest(json, strlen(json) / 2, "nimbus-tft", m));
}

// The automatic path needs eligibility AND no hold; the hold never changes the
// manual eligibility (the web install stays).
static void test_auto_may_install_needs_no_hold() {
  const Eligibility all[] = {Eligibility::Newer, Eligibility::Same, Eligibility::Older,
                             Eligibility::BlockedMinVersion};
  for (Eligibility e : all) {
    TEST_ASSERT_FALSE(autoMayInstall(e, true));
    TEST_ASSERT_EQUAL(autoEligible(e), autoMayInstall(e, false));
  }
  ManifestInfo m;
  TEST_ASSERT_TRUE(parseHeld("\"holdHeads\":[\"*/*\"]", m));
  TEST_ASSERT_EQUAL_INT((int)Eligibility::Newer, (int)eligibility("v5.1.2", m));
}

static void test_hold_notice_is_one_line() {
  char buf[400];
  TEST_ASSERT_TRUE(holdNotice(buf, sizeof buf, "v5.2.0", "mistral", "mistral-large-4-0", true) > 0);
  TEST_ASSERT_NOT_NULL(strstr(buf, "v5.2.0"));
  TEST_ASSERT_NULL(strstr(buf, "mistral"));   // the model id is a slug: the log names it (copy pass of 15 Dec 2026)
  TEST_ASSERT_NOT_NULL(strstr(buf, "/update"));
  TEST_ASSERT_NOT_NULL(strstr(buf, "web page"));
  TEST_ASSERT_NULL(strchr(buf, '\n'));
  TEST_ASSERT_NULL(strstr(buf, "\xE2\x80\x94"));     // no em dash
  TEST_ASSERT_TRUE(holdNotice(buf, sizeof buf, "v5.2.0", "", "", true) > 0);
  TEST_ASSERT_NULL(strstr(buf, "unknown"));
  // A free-text model id (a custom endpoint) is cut, so the line always fits the
  // device's 384 B buffer and the version's one notice is never lost.
  const std::string longModel(300, 'm');
  TEST_ASSERT_TRUE(holdNotice(buf, 384, "v10.20.30", "anthropic", longModel.c_str(), true) > 0);
  TEST_ASSERT_EQUAL_UINT(0, holdNotice(buf, 20, "v5.2.0", "mistral", "x", true));
  TEST_ASSERT_EQUAL_STRING("", buf);
  // The third read: with automatic updates off nothing installs by itself, so the line gives no hold as a reason;
  // with them on it does. Both say how to install now.
  TEST_ASSERT_TRUE(holdNotice(buf, sizeof buf, "v5.2.0", "mistral", "m", false) > 0);
  TEST_ASSERT_NULL(strstr(buf, "by itself"));
  TEST_ASSERT_NOT_NULL(strstr(buf, "send /update"));
  TEST_ASSERT_TRUE(holdNotice(buf, sizeof buf, "v5.2.0", "mistral", "m", true) > 0);
  TEST_ASSERT_NOT_NULL(strstr(buf, "won't install by itself"));
}

// Third read (copyc3-1): a release whose minimum version is above this one is ready but can't install over
// Wi-Fi here, so its notice offers no /update step: it names the cable way.
static void test_min_version_notice_offers_no_update_step() {
  char buf[400];
  TEST_ASSERT_TRUE(minVersionNotice(buf, sizeof buf, "v6.0.0") > 0);
  TEST_ASSERT_EQUAL_STRING_LEN("Version v6.0.0 is ready. ", buf, 25);
  TEST_ASSERT_NULL(strstr(buf, "/update"));
  TEST_ASSERT_NOT_NULL(strstr(buf, "docs.cumulo-nimbus.ai/flash"));
  TEST_ASSERT_NULL(strchr(buf, '\n'));
  TEST_ASSERT_EQUAL_UINT(0, minVersionNotice(buf, 20, "v6.0.0"));
}

static void test_channel_parse() {
  TEST_ASSERT_EQUAL_INT((int)Channel::Candidate, (int)parseChannel("candidate", 9));
  TEST_ASSERT_EQUAL_INT((int)Channel::Candidate, (int)parseChannel(" candidate\r\n", 12));
  // Missing file (nullptr), empty, and anything else: stable (fail closed).
  const char* stable[] = {"", "stable", "Candidate", "candidates", "candidate x", "cand"};
  for (const char* t : stable)
    TEST_ASSERT_EQUAL_INT_MESSAGE((int)Channel::Stable, (int)parseChannel(t, strlen(t)), t);
  TEST_ASSERT_EQUAL_INT((int)Channel::Stable, (int)parseChannel(nullptr, 0));
  TEST_ASSERT_EQUAL_INT((int)Channel::Stable, (int)parseChannel("candidate", 4));   // a short read
  TEST_ASSERT_EQUAL_STRING("candidate", channelSlug(Channel::Candidate));
  TEST_ASSERT_EQUAL_STRING("stable", channelSlug(Channel::Stable));
}

static void test_candidate_url_beside_stable() {
  char b[256];
  TEST_ASSERT_TRUE(candidateUrl(
      "https://github.com/ristllin/nimbus-fw-releases/releases/latest/download/manifest.json", b, sizeof b));
  TEST_ASSERT_EQUAL_STRING(
      "https://github.com/ristllin/nimbus-fw-releases/releases/latest/download/manifest-candidate.json", b);
  TEST_ASSERT_TRUE(candidateUrl("https://10.0.0.2:8443/manifest.json", b, sizeof b));
  TEST_ASSERT_EQUAL_STRING("https://10.0.0.2:8443/manifest-candidate.json", b);
  TEST_ASSERT_FALSE(candidateUrl("http://x/manifest.json", b, sizeof b));   // not https
  TEST_ASSERT_EQUAL_STRING("", b);
  TEST_ASSERT_FALSE(candidateUrl("https://host-only", b, sizeof b));       // no path
  TEST_ASSERT_FALSE(candidateUrl(nullptr, b, sizeof b));
  TEST_ASSERT_FALSE(candidateUrl("https://x/manifest.json", b, 20));       // does not fit
}

// Missing (404), malformed or unverified candidate manifests contribute nothing; a
// valid one is used only when strictly newer than stable (or stable failed).
static void test_pick_manifest() {
  TEST_ASSERT_EQUAL_INT((int)Pick::Stable, (int)pickManifest(true, "v5.2.0", false, ""));
  TEST_ASSERT_EQUAL_INT((int)Pick::Candidate, (int)pickManifest(true, "v5.2.0", true, "v5.9.0"));
  TEST_ASSERT_EQUAL_INT((int)Pick::Stable, (int)pickManifest(true, "v5.9.0", true, "v5.9.0"));
  TEST_ASSERT_EQUAL_INT((int)Pick::Stable, (int)pickManifest(true, "v6.0.0", true, "v5.9.0"));
  TEST_ASSERT_EQUAL_INT((int)Pick::Candidate, (int)pickManifest(false, "", true, "v5.9.0"));
  TEST_ASSERT_EQUAL_INT((int)Pick::None, (int)pickManifest(false, "", false, "v9.9.9"));
  // The suffix is ignored by the compare, so v6.0.0-rc is not newer than v6.0.0.
  TEST_ASSERT_EQUAL_INT((int)Pick::Stable, (int)pickManifest(true, "v6.0.0", true, "v6.0.0-rc1"));
}

// Fail closed: every download that is not exactly the signed bytes names a failure,
// so the install aborts before the flip and the current image keeps running.
static void test_download_verdict_fails_closed() {
  DownloadOutcome ok;
  ok.slotOpened = true; ok.httpCode = 200; ok.bytes = ok.expected = 3014656; ok.shaMatches = true;
  TEST_ASSERT_NULL(downloadVerdict(ok));
  DownloadOutcome d = ok; d.bytes = 3014655;                     // truncated by one byte
  TEST_ASSERT_EQUAL_STRING("download", downloadVerdict(d));
  d = ok; d.bytes = 1024 * 1024;                                  // cut mid-stream
  TEST_ASSERT_EQUAL_STRING("download", downloadVerdict(d));
  d = ok; d.bytes = 0;                                            // nothing arrived
  TEST_ASSERT_EQUAL_STRING("download", downloadVerdict(d));
  d = ok; d.httpCode = 206;
  TEST_ASSERT_EQUAL_STRING("download", downloadVerdict(d));
  d = ok; d.httpCode = 0;                                         // transport cut
  TEST_ASSERT_EQUAL_STRING("download", downloadVerdict(d));
  d = ok; d.expected = 0; d.bytes = 0;
  TEST_ASSERT_EQUAL_STRING("download", downloadVerdict(d));
  d = ok; d.shaMatches = false;
  TEST_ASSERT_EQUAL_STRING("sha-fail", downloadVerdict(d));
  d = ok; d.writeFailed = true;
  TEST_ASSERT_EQUAL_STRING("flash-write", downloadVerdict(d));
  d = ok; d.slotOpened = false;
  TEST_ASSERT_EQUAL_STRING("slot", downloadVerdict(d));
}

// The table's rendering is a hold the device reads the table's way: for every row,
// a head in that row is held exactly when the row is not qualified on the line, and
// an unknown host is held. Class test over every row and both lines.
static void test_rendered_table_holds_what_the_table_holds() {
  namespace hq = nimbus::orch::headqual;
  size_t n = 0;
  const hq::Row* rows = hq::rows(n);
  for (hq::Line line : {hq::Line::E1, hq::Line::E2}) {
    const std::string arr = hq::renderHoldHeads(line);
    ManifestInfo m;
    const std::string field = "\"holdHeads\":" + arr;
    TEST_ASSERT_TRUE_MESSAGE(parseHeld(field.c_str(), m), arr.c_str());
    for (size_t i = 0; i < n; i++) {
      // A model id the row matches: the family itself, its '*' made concrete.
      std::string model = rows[i].family;
      if (!model.empty() && model.back() == '*') model.back() = 'x';
      if (model == "x") model = "some-unlisted-model";
      const hq::Verdict v = hq::lookup(rows[i].host, model.c_str(), line);
      TEST_ASSERT_EQUAL_MESSAGE(hq::holds(v.state), headHeld(m, rows[i].host, model.c_str()),
                                (std::string(rows[i].host) + "/" + model).c_str());
    }
    // Ids on the boundary between overlapping families agree too.
    const char* probes[][2] = {{"anthropic", "claude-sonnet-5"}, {"anthropic", "claude-sonnet-5-5"},
                               {"anthropic", "claude-sonnet-5-50"}, {"anthropic", "claude-sonnet-5-5-20261001"},
                               {"anthropic", "claude-sonnet-6"},
                               {"openai", "gpt-5.6"}, {"openai", "gpt-5.6-luna"}, {"openai", "gpt-5.60"},
                               {"zai", "glm-5.3-flash"}, {"cumulo", "claude-sonnet-5-5"}};
    for (const auto& p : probes)
      TEST_ASSERT_EQUAL_MESSAGE(hq::holds(hq::lookup(p[0], p[1], line).state), headHeld(m, p[0], p[1]), p[1]);
    TEST_ASSERT_TRUE(headHeld(m, "google", "gemini-9"));
  }
}

// Lane E2-Z66 round two (review claim 2): a board whose battery pin was proven to have
// nothing on it has no pack to protect: the manual gate, the automatic install and the
// way back's power check (the same snapshot) allow it. A driven pin, low: refused.
static nimbus::ota::InstallGate gateOf(const nimbus::ota::IdleSnapshot& s) {
  nimbus::ota::InstallGateInput gi;   // as ota_update.cpp powerRefusal() builds it
  gi.battMonEnabled = s.battMonEnabled;
  gi.onExternalPower = s.onExternalPower;
  gi.battPct = s.battPct;
  gi.healthPct = s.healthPct;
  return nimbus::ota::installGate(gi);
}

static void test_no_pack_on_sense_pin_allows_updates() {
  nimbus::ota::IdleSnapshot s;   // monitoring on, no valid sample: 0%, not external
  s.battMonEnabled = true;
  s.battPct = 0;
  s.onExternalPower = false;
  s.internalFreeB = 40u * 1024u;
  nimbus::ota::IdleSnapshot nothing = s;
  nimbus::ota::noPackOnSensePin(nothing, true);
  TEST_ASSERT_EQUAL(int(nimbus::ota::InstallGate::Allowed), int(gateOf(nothing)));
  TEST_ASSERT_TRUE(nimbus::ota::autoInstallAllowed(nothing));
  nimbus::ota::IdleSnapshot driven = s;   // a real pack read low
  nimbus::ota::noPackOnSensePin(driven, false);
  TEST_ASSERT_EQUAL(int(nimbus::ota::InstallGate::NeedPower), int(gateOf(driven)));
  TEST_ASSERT_FALSE(nimbus::ota::autoInstallAllowed(driven));
}

// Closing check: a pack whose sense lead came loose also reads "not driven"; evidence a
// pack once worked (a valid reading this boot or a counting stored model) keeps the gate.
static void test_loose_lead_on_a_known_pack_keeps_the_gate() {
  nimbus::ota::IdleSnapshot s;
  s.battMonEnabled = true;
  s.battPct = 0;
  s.onExternalPower = false;
  s.internalFreeB = 40u * 1024u;
  nimbus::ota::IdleSnapshot known = s;
  nimbus::ota::noPackOnSensePin(known, nimbus::ota::noPackProven(true, true, /*evidence=*/true));
  TEST_ASSERT_EQUAL(int(nimbus::ota::InstallGate::NeedPower), int(gateOf(known)));
  TEST_ASSERT_FALSE(nimbus::ota::autoInstallAllowed(known));
  nimbus::ota::IdleSnapshot none = s;   // the classic: no pack ever read
  nimbus::ota::noPackOnSensePin(none, nimbus::ota::noPackProven(true, true, false));
  TEST_ASSERT_EQUAL(int(nimbus::ota::InstallGate::Allowed), int(gateOf(none)));
  TEST_ASSERT_TRUE(nimbus::ota::autoInstallAllowed(none));
  TEST_ASSERT_FALSE(nimbus::ota::noPackProven(false, true, false));   // monitoring off: not this path
  TEST_ASSERT_FALSE(nimbus::ota::noPackProven(true, false, false));   // driven pin
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_loose_lead_on_a_known_pack_keeps_the_gate);
  RUN_TEST(test_no_pack_on_sense_pin_allows_updates);
  RUN_TEST(test_parse_version);
  RUN_TEST(test_compare_versions);
  RUN_TEST(test_decode_hex);
  RUN_TEST(test_decode_b64);
  RUN_TEST(test_sig_message_golden);
  RUN_TEST(test_type_allowed_for_board);
  RUN_TEST(test_derive_device_type);
  RUN_TEST(test_e2z65_the_published_manifest_has_no_image_for_the_build_tag);
  RUN_TEST(test_e2z65_a_classic_with_nothing_stored_resolves_nimbus_tft);
  RUN_TEST(test_e2z65_the_classic_finds_the_published_stable_release);
  RUN_TEST(test_derive_only_when_family_is_unambiguous);
  RUN_TEST(test_manifest_valid);
  RUN_TEST(test_manifest_uppercase_sha_canonicalized);
  RUN_TEST(test_manifest_rejects);
  RUN_TEST(test_cross_type_manifest_refused);
  RUN_TEST(test_type_family_partition_total_and_disjoint);
  RUN_TEST(test_state_machine);
  RUN_TEST(test_eligibility);
  RUN_TEST(test_rollback_policy);
  RUN_TEST(test_boot_healthy);
  RUN_TEST(test_auto_install_window);
  RUN_TEST(test_install_gate);
  RUN_TEST(test_rollback_counts_an_unstored_attempt_as_over_budget);
  RUN_TEST(test_guard_readback_refuses_on_a_failing_store);
  RUN_TEST(test_check_result);
  RUN_TEST(test_check_async_lifecycle);
  RUN_TEST(test_state_from_str_roundtrips);
  RUN_TEST(test_update_view);
  RUN_TEST(test_verdict_status_consistency);
  RUN_TEST(test_check_refusal_copy);
  RUN_TEST(test_install_refusal_copy);
  RUN_TEST(test_last_result_stale);
  RUN_TEST(test_new_version_runs);
  RUN_TEST(test_is_sim_result);
  RUN_TEST(test_hold_heads_leave_signed_fields_untouched);
  RUN_TEST(test_hold_names_head_or_fallback);
  RUN_TEST(test_hold_unknown_head_is_held);
  RUN_TEST(test_hold_malformed_rejects_manifest);
  RUN_TEST(test_hold_line_skips_the_line_already_running);
  RUN_TEST(test_v521_filter_drops_hold_line);
  RUN_TEST(test_auto_may_install_needs_no_hold);
  RUN_TEST(test_hold_notice_is_one_line);
  RUN_TEST(test_min_version_notice_offers_no_update_step);
  RUN_TEST(test_channel_parse);
  RUN_TEST(test_candidate_url_beside_stable);
  RUN_TEST(test_pick_manifest);
  RUN_TEST(test_download_verdict_fails_closed);
  RUN_TEST(test_rendered_table_holds_what_the_table_holds);
  return UNITY_END();
}
