// test_routed_deadline - a request over Cumulo says when nobody waits for its answer any more (x-cumulo-deadline-ms), so
// that Cumulo ends it then and charges nothing (lane E2-CUM1):
//   - the line itself (providers::routedDeadlineLine): only on Cumulo's paths, the time left less the way back, and none
//     when less is left than Cumulo needs to ask anybody;
//   - every place in src/ that writes a request itself says it, or is named here with the reason why it need not. The
//     places are found in the source: a new one fails until it stands in the table.
// Pictures and speech are run whole in test_ability_picture and test_ability_speech.
#include <unity.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "nimbus/harness/providers.h"

using agent::providers::routedDeadlineLine;

void setUp() {}
void tearDown() {}

static void test_only_cumulo_is_told_and_what_is_left() {
  bool late = true;
  TEST_ASSERT_EQUAL_STRING("x-cumulo-deadline-ms: 40000\r\n",
                           routedDeadlineLine("/router/openai/v1/audio/transcriptions", 45000, &late).c_str());
  TEST_ASSERT_FALSE(late);
  for (const char* own : {"/v1/embeddings", "/bot123:x/sendVoice", "/v1/router/x", ""}) {
    for (int32_t left : {45000, 100, -5}) {
      late = true;
      TEST_ASSERT_EQUAL_STRING_MESSAGE("", routedDeadlineLine(own, left, &late).c_str(), own);
      TEST_ASSERT_FALSE_MESSAGE(late, "a person's own key is never too late for Cumulo");
    }
  }
}

// Cumulo asks nobody with less than 5 s left (its ROUTER_MIN_ATTEMPT_MS) and answers 504 at once.
static void test_too_little_time_is_said_and_no_line_is_written() {
  bool late = false;
  TEST_ASSERT_EQUAL_STRING("x-cumulo-deadline-ms: 5000\r\n", routedDeadlineLine("/router/x", 10000, &late).c_str());
  TEST_ASSERT_FALSE(late);
  for (int32_t left : {9999, 5000, 0, -1, -60000}) {
    late = false;
    TEST_ASSERT_EQUAL_STRING("", routedDeadlineLine("/router/x", left, &late).c_str());
    TEST_ASSERT_TRUE(late);
  }
  TEST_ASSERT_EQUAL_STRING("", routedDeadlineLine("/router/x", 0).c_str());   // who does not ask is told nothing
}

// ---- every request that src/ writes itself --------------------------------------------------------------------------

namespace {

struct Place {
  const char* file;
  const char* head;   // what tells this request line from the file's others
  const char* says;   // the code in the same function that says it; nullptr: it need not, and `why` is the reason
  const char* why;
};

const char* const kElsewhere = "never to Cumulo's router";
const Place kPlaces[] = {
    {"src/agent/adapters/embeddings.cpp", "\"POST \") + path", "routedDeadlineLine(path.c_str(), left)", "a memory"},
    {"src/agent/adapters/image_make.cpp", "POST %s HTTP/1.0", "routedDeadlineLine(path, ", "a picture"},
    {"src/agent/adapters/url_fetch.cpp", "POST %s HTTP/1.0", "routedDeadlineLine(p.path, ", "the check of a fetched page"},
    {"src/agent/adapters/http_multipart.cpp", "POST %s HTTP/1.0", "sayDeadline(c, path);", "voice in"},
    {"src/agent/adapters/audio_tts.cpp", "POST %s HTTP/1.0", "routedDeadlineLine(prov.path, ", "voice out"},
    {"src/agent/transport_tls.cpp", "req.path.c_str() + \" HTTP/1.0", nullptr,
     "the harness's transport: it writes the headers it is given, and wire::addRoutedDeadline puts it there"},
    // Cumulo, and nobody is asked for an answer that costs anything.
    {"src/agent/ability_device.cpp", "GET /router/abilities", nullptr, "a list, free"},
    {"src/agent/provider_verify.cpp", "\"GET /fallbacks", nullptr, "a list, free"},
    {"src/agent/provider_verify.cpp", "isTav ? \"POST \" : \"GET \"", nullptr, "Cumulo's model list, free; the POST is Tavily's"},
    {"src/net/cloud_mint.cpp", "POST /router/device-key", nullptr, "the device's key: no provider is asked"},
    // Other servers.
    {"src/net/relay_client.cpp", "\"POST \") + path", nullptr, kElsewhere},
    {"src/sfx/sfx_sync.cpp", "\"GET \") + path", nullptr, kElsewhere},
    {"src/sys/ota_update.cpp", "\"GET \") + u.path", nullptr, kElsewhere},
    {"src/agent/tg_archive.cpp", "Host: \" + kHost", nullptr, kElsewhere},
    {"src/agent/tg_archive.cpp", "GET /file/bot", nullptr, kElsewhere},
    {"src/agent/telegram.cpp", "allowed_updates=", nullptr, kElsewhere},
    {"src/agent/telegram.cpp", "GET /bot%s/getFile", nullptr, kElsewhere},
    {"src/agent/telegram.cpp", "GET /file/bot%s", nullptr, kElsewhere},
    {"src/agent/telegram.cpp", "POST /bot%s/sendChatAction", nullptr, kElsewhere},
    {"src/agent/telegram.cpp", "POST /bot%s/editMessageText", nullptr, kElsewhere},
    {"src/agent/telegram.cpp", "GET /bot%s/sendChatAction", nullptr, kElsewhere},
    {"src/agent/connector_tools_dev.cpp", "Host: \" MISTRAL_HOST", nullptr, kElsewhere},
    {"src/agent/connectors.cpp", "\"POST \") + path", nullptr, "a connector's sign-in"},
    {"src/agent/connectors.cpp", "\"POST \") + q.u.path", nullptr, "the owner's connector"},
    {"src/agent/connectors.cpp", "String(q.method)", nullptr, "the owner's connector"},
    {"src/agent/provider_verify.cpp", "ANTHROPIC_HOST", nullptr, kElsewhere},
    {"src/agent/provider_verify.cpp", "\"POST \") + path", nullptr, "the paid check of a key: OpenAI, Anthropic and Mistral only"},
    {"src/agent/provider_verify.cpp", "ZAI_BASE_PATH", nullptr, kElsewhere},
    {"src/agent/provider_verify.cpp", "GET /v1/connectors", nullptr, kElsewhere},
    {"src/agent/provider_verify.cpp", "req.method.c_str()", nullptr, "the owner's own endpoint"},
    {"src/agent/adapters/tts_voices.cpp", "GET /v1/audio/voices", nullptr, kElsewhere},
    {"src/agent/adapters/image_gen.cpp", "POST /v1/images/generations", nullptr, "the earlier engine's, OpenAI only"},
    {"src/agent/adapters/url_fetch.cpp", "GET %s HTTP/1.0", nullptr, "the page itself"},
    {"src/agent/adapters/moderation.cpp", "POST /v1/moderations", nullptr, kElsewhere},
    {"src/agent/adapters/provider_file_fetch.cpp", "\"GET \") + path", nullptr, kElsewhere},
};

std::string slurp(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

// Its line comments blanked out: what stands in one is no request and says nothing.
std::string code(std::string s) {
  for (size_t at = 0; at < s.size();) {
    const size_t end = std::min(s.find('\n', at), s.size());
    size_t from = at;
    while (from < end && (s[from] == ' ' || s[from] == '\t')) ++from;
    if (s.compare(from, 2, "//") == 0) std::fill(s.begin() + long(from), s.begin() + long(end), ' ');
    at = end + 1;
  }
  return s;
}

// Where request lines are written: "HTTP/1.0" or "HTTP/1.1" with its line end, inside a text.
std::vector<size_t> heads(const std::string& src) {
  std::vector<size_t> at;
  for (size_t i = src.find(" HTTP/1."); i != std::string::npos; i = src.find(" HTTP/1.", i + 1))
    if (src.compare(i + 9, 4, "\\r\\n") == 0) at.push_back(i);
  return at;
}

std::string lineAt(const std::string& s, size_t at) {
  const size_t from = s.rfind('\n', at) + 1;
  return s.substr(from, s.find('\n', at) - from);
}

// The function around `at`: this repository closes one with a brace in the first column.
std::string functionAround(const std::string& s, size_t at) {
  const size_t from = s.rfind("\n}", at), to = s.find("\n}", at);
  return s.substr(from == std::string::npos ? 0 : from, to - (from == std::string::npos ? 0 : from));
}

// What is wrong with one file, "" for nothing.
std::string faults(const std::string& file, const std::string& src) {
  std::string out;
  for (size_t at : heads(src)) {
    const std::string line = lineAt(src, at);
    std::vector<const Place*> known;
    for (const Place& p : kPlaces)
      if (file == p.file && line.find(p.head) != std::string::npos) known.push_back(&p);
    if (known.size() != 1)
      out += file + ": " + (known.empty() ? "a request nobody knows" : "a request two rows know") + ": " + line + "\n";
    else if (known[0]->says && functionAround(src, at).find(known[0]->says) == std::string::npos)
      out += file + ": over Cumulo it does not say when to end it: " + line + "\n";
  }
  return out;
}

std::vector<std::string> sources() {
  std::vector<std::string> out;
  for (const auto& e : std::filesystem::recursive_directory_iterator("src")) {
    const std::string ext = e.path().extension().string();
    if (e.is_regular_file() && (ext == ".cpp" || ext == ".h" || ext == ".ino")) out.push_back(e.path().generic_string());
  }
  std::sort(out.begin(), out.end());
  return out;
}

}  // namespace

static void test_every_request_over_cumulo_says_when_to_end_it() {
  std::string wrong;
  size_t found = 0;
  for (const std::string& f : sources()) {
    const std::string src = code(slurp(f));
    found += heads(src).size();
    wrong += faults(f, src);
    for (const char* other : {"HTTPClient", "esp_http_client"})   // a second way to write one, which the table would not see
      if (src.find(other) != std::string::npos) wrong += f + ": " + other + "\n";
  }
  TEST_ASSERT_EQUAL_STRING("", wrong.c_str());
  TEST_ASSERT_EQUAL_MESSAGE(std::size(kPlaces), found, "a row whose request is gone");
}

// The shared upload says it through a function of its own; the harness's requests get it before the transport writes them.
static void test_the_two_ways_round_end_in_the_line() {
  const std::string mp = code(slurp("src/agent/adapters/http_multipart.cpp"));
  const size_t at = mp.find("static void sayDeadline(");
  TEST_ASSERT_TRUE(at != std::string::npos);
  TEST_ASSERT_TRUE(mp.substr(at, mp.find("\n}", at) - at).find("routedDeadlineLine(path, kAnswerMs)") != std::string::npos);
  TEST_ASSERT_TRUE_MESSAGE(mp.find("millis() + kAnswerMs") != std::string::npos, "the window that is waited is the one that is said");
  TEST_ASSERT_TRUE(slurp("lib/harness/src/providers/wire.h").find("if (paidRequest) addRoutedDeadline(") != std::string::npos);
}

static void test_the_search_finds_what_it_must() {
  const std::string file = "src/agent/adapters/embeddings.cpp";
  std::string src = code(slurp(file));
  TEST_ASSERT_EQUAL_STRING("", faults(file, src).c_str());
  const size_t say = src.find("routedDeadlineLine(");
  TEST_ASSERT_TRUE(say != std::string::npos);
  TEST_ASSERT_FALSE_MESSAGE(faults(file, std::string(src).erase(say, 10)).empty(), "one that stopped saying it");
  const std::string more = "\nvoid another(Client& c) {\n  c.print(\"POST /router/openai/v1/new HTTP/1.0\\r\\n\");\n}\n";
  TEST_ASSERT_FALSE_MESSAGE(faults(file, src + more).empty(), "a new one");
  TEST_ASSERT_FALSE_MESSAGE(faults("src/agent/new.cpp", more).empty(), "a new file");
  TEST_ASSERT_TRUE_MESSAGE(faults(file, code("  // GET /x HTTP/1.0\\r\\n\n")).empty(), "a comment");
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_only_cumulo_is_told_and_what_is_left);
  RUN_TEST(test_too_little_time_is_said_and_no_line_is_written);
  RUN_TEST(test_every_request_over_cumulo_says_when_to_end_it);
  RUN_TEST(test_the_two_ways_round_end_in_the_line);
  RUN_TEST(test_the_search_finds_what_it_must);
  return UNITY_END();
}
