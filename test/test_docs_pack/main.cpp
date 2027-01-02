// Docs pack (W13) - host tests over the GENERATED embedded documentation table
// (tools/gen_docs_pack.py -> nimbus/docs_pack_gz.h) + the portable access
// layer (nimbus/docs_pack.h). The bodies ride packed (lane E2-SIZE1): the last part
// compares everything the reader answers with the readable pack, for both engines.
// Guards the properties the device relies on:
// enough sections, unique ids, bodies under the tool-result clamp, search that
// finds real content and rejects garbage, and valid UTF-8 (the generator must
// never split a body mid-codepoint - an invalid byte can 400 the next provider
// request when the section is fed back as a tool result).

#include <unity.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <string>
#include <vector>

#include <filesystem>

#include "nimbus/docs_online.h"
#include "nimbus/docs_pack.h"
#include "nimbus/orch/connectors_wire.h"
#include "nimbus/inflate.h"
#include "nimbus/orch/lexical.h"
#include "nimbus/orch/psram_alloc.h"
#include "packs.h"

using namespace nimbus::docs;

void setUp() {}
void tearDown() { nimbus::orch::setWorkingAllocators(nullptr, nullptr); }

static std::string bodyOf(const DocSection& s) {
  std::string out;
  TEST_ASSERT_TRUE_MESSAGE(appendBody(s, out), s.id);
  return out;
}

// ---- shape ------------------------------------------------------------------

static void test_pack_has_enough_sections() {
  TEST_ASSERT_GREATER_THAN(100, (int)sectionCount());
  TEST_ASSERT_GREATER_THAN(10, (int)fileCount());
}

static void test_every_id_unique_and_well_formed() {
  std::set<std::string> ids;
  for (size_t i = 0; i < sectionCount(); i++) {
    const DocSection& s = section(i);
    TEST_ASSERT_NOT_NULL(s.id);
    TEST_ASSERT_NOT_NULL(s.title);
    TEST_ASSERT_TRUE_MESSAGE(std::strchr(s.id, '#') != nullptr, s.id);
    TEST_ASSERT_TRUE_MESSAGE(ids.insert(s.id).second, s.id);  // unique
    TEST_ASSERT_GREATER_THAN_MESSAGE(0, (int)bodyOf(s).size(), s.id);
  }
}

static void test_no_body_exceeds_result_clamp() {
  for (size_t i = 0; i < sectionCount(); i++) {
    const DocSection& s = section(i);
    TEST_ASSERT_LESS_OR_EQUAL_MESSAGE(4096, (int)bodyOf(s).size(), s.id);
  }
}

static void test_file_groups_cover_all_sections_contiguously() {
  size_t covered = 0;
  for (size_t i = 0; i < fileCount(); i++) {
    const DocFile& f = file(i);
    TEST_ASSERT_EQUAL_MESSAGE((int)covered, (int)f.first, f.slug);
    TEST_ASSERT_GREATER_THAN_MESSAGE(0, (int)f.count, f.slug);
    // Every section in the run carries the file's slug as its id prefix.
    for (size_t k = f.first; k < (size_t)(f.first + f.count); k++) {
      const DocSection& s = section(k);
      TEST_ASSERT_EQUAL_MESSAGE(
          0, std::strncmp(s.id, f.slug, std::strlen(f.slug)), s.id);
      TEST_ASSERT_EQUAL_CHAR_MESSAGE('#', s.id[std::strlen(f.slug)], s.id);
    }
    covered += f.count;
  }
  TEST_ASSERT_EQUAL((int)sectionCount(), (int)covered);
}

// ---- lookup -----------------------------------------------------------------

static void test_find_known_and_unknown_id() {
  const DocSection& s0 = section(0);
  const DocSection* hit = find(s0.id);
  TEST_ASSERT_NOT_NULL(hit);
  TEST_ASSERT_EQUAL_PTR(&s0, hit);
  TEST_ASSERT_NULL(find("no-such-file#no-such-section"));
}

static void test_find_file_by_slug() {
  TEST_ASSERT_NOT_NULL(findFile("orchestrator-world"));
  TEST_ASSERT_NOT_NULL(findFile("hardware"));
  TEST_ASSERT_NULL(findFile("test-plan"));   // excluded from the curated pack
}

static void test_near_misses_for_wrong_heading() {
  // A wrong heading slug on a real file offers that file's real sections.
  std::string near = nearMisses("hardware#nonexistent-heading", 5);
  TEST_ASSERT_FALSE(near.empty());
  TEST_ASSERT_TRUE(near.find("hardware#") != std::string::npos);
}

// ---- search (the docs.search tool path) -------------------------------------

static void test_search_finds_known_sections() {
  DocHit hits[8];
  size_t n = search("scratchpad", hits, 8);
  TEST_ASSERT_GREATER_THAN(0, (int)n);
  bool anyBodyHasTerm = false;
  for (size_t i = 0; i < n; i++) {
    std::string hay = std::string(hits[i].section->title) + "\n" + bodyOf(*hits[i].section);
    for (char& c : hay) c = (char)tolower((unsigned char)c);
    if (hay.find("scratchpad") != std::string::npos) anyBodyHasTerm = true;
  }
  TEST_ASSERT_TRUE(anyBodyHasTerm);
}

// CUM-515 re-bless (reason): this pinned "multi-word AND: both terms must
// appear", the rule that returned nothing for a natural question. docs.search
// now ranks: any word matches, sections holding MORE of the words come first.
static bool hayHas(const DocSection* s, const char* word) {
  std::string hay = std::string(s->title) + "\n" + bodyOf(*s);
  for (char& c : hay) c = (char)tolower((unsigned char)c);
  return hay.find(word) != std::string::npos;
}

static void test_search_ranks_full_matches_first_and_ignores_case() {
  DocHit hits[8];
  size_t n = search("SPAWN brief", hits, 8);
  TEST_ASSERT_GREATER_THAN(0, (int)n);
  TEST_ASSERT_TRUE(hayHas(hits[0].section, "spawn") && hayHas(hits[0].section, "brief"));
  // Monotone: once a hit lacks a word, no later hit holds both.
  bool sawPartial = false;
  for (size_t i = 0; i < n; i++) {
    const bool both = hayHas(hits[i].section, "spawn") && hayHas(hits[i].section, "brief");
    TEST_ASSERT_TRUE_MESSAGE(!(both && sawPartial), hits[i].section->id);
    if (!both) sawPartial = true;
    TEST_ASSERT_TRUE_MESSAGE(hayHas(hits[i].section, "spawn") || hayHas(hits[i].section, "brief"), hits[i].section->id);
  }
}

// 1 of 3 words is enough; case and punctuation do not matter; common words
// alone find nothing; the snippet anchors on a word that actually matched.
static void test_search_partial_words_punctuation_and_common_words() {
  DocHit base[8];
  DocHit hits[8];
  TEST_ASSERT_GREATER_THAN(0, (int)search("scratchpad", base, 8));
  TEST_ASSERT_GREATER_THAN(0, (int)search("scratchpad zzqxv wibblefrob", hits, 8));
  TEST_ASSERT_EQUAL_STRING(base[0].section->id, hits[0].section->id);
  TEST_ASSERT_GREATER_THAN(0, (int)search("\xE2\x80\x9CSCRATCHPAD?!\xE2\x80\x9D", hits, 8));
  TEST_ASSERT_EQUAL_STRING(base[0].section->id, hits[0].section->id);
  TEST_ASSERT_EQUAL(0, (int)search("what is the", hits, 8));
  TEST_ASSERT_GREATER_THAN(0, (int)search("zzqxv scratchpad", hits, 8));
  std::string snip = hits[0].snippet;
  for (char& c : snip) c = (char)tolower((unsigned char)c);
  TEST_ASSERT_TRUE(snip.find("scratchpad") != std::string::npos);
}

static void test_search_misses_garbage() {
  DocHit hits[8];
  TEST_ASSERT_EQUAL(0, (int)search("zzxqv wibblefrob", hits, 8));
}

static void test_search_respects_max() {
  DocHit hits[3];
  TEST_ASSERT_LESS_OR_EQUAL(3, (int)search("the", hits, 3));
}

static void test_snippet_is_bounded_and_relevant() {
  DocHit hits[1];
  size_t n = search("scratchpad", hits, 1);
  TEST_ASSERT_EQUAL(1, (int)n);
  std::string snip = hits[0].snippet;
  TEST_ASSERT_FALSE(snip.empty());
  TEST_ASSERT_LESS_OR_EQUAL(200, (int)snip.size());
}

// ---- encoding ---------------------------------------------------------------

static bool validUtf8(const char* s) {
  const unsigned char* p = (const unsigned char*)s;
  while (*p) {
    if (*p < 0x80) { p++; continue; }
    int cont;
    if ((*p & 0xE0) == 0xC0) cont = 1;
    else if ((*p & 0xF0) == 0xE0) cont = 2;
    else if ((*p & 0xF8) == 0xF0) cont = 3;
    else return false;   // stray continuation or invalid lead byte
    p++;
    for (int i = 0; i < cont; i++, p++)
      if ((*p & 0xC0) != 0x80) return false;   // includes early NUL = split codepoint
  }
  return true;
}

static void test_every_body_and_title_valid_utf8() {
  for (size_t i = 0; i < sectionCount(); i++) {
    const DocSection& s = section(i);
    TEST_ASSERT_TRUE_MESSAGE(validUtf8(s.title), s.id);
    TEST_ASSERT_TRUE_MESSAGE(validUtf8(bodyOf(s).c_str()), s.id);
  }
}

// ---- the engine-2 pack (lane E2-Z3, gaps G66 and G78) ------------------------------------------
// An engine-2 image links docs_pack_e2_gz.h in place of docs_pack_gz.h. The host build links the
// engine-1 table, so the engine-2 tables are read here inside their own namespace.
namespace e2pack {
namespace nimbus {
namespace docs {
using ::nimbus::docs::DocBlock;
using ::nimbus::docs::DocFile;
using ::nimbus::docs::DocSection;
using ::nimbus::docs::DocText;
using ::nimbus::docs::kDocsBlockMax;
}  // namespace docs
}  // namespace nimbus
#include "nimbus/docs_pack_e2_data.h"
#include "nimbus/docs_pack_e2_gz.h"
}  // namespace e2pack

static const DocText* e2find(const char* id) {
  for (const DocText& t : e2pack::nimbus::docs::kDocsTexts)
    if (std::strcmp(t.id, id) == 0) return &t;
  return nullptr;
}

static void test_the_engine_2_pack_carries_engine_2s_docs_and_guides() {
  using namespace e2pack::nimbus::docs;
  // G66: the deep-research and deliver-pdf guides, for engine 2's tools.
  const DocText* dr = e2find("guides#deep-research");
  const DocText* pdf = e2find("guides#delivering-a-pdf");
  TEST_ASSERT_NOT_NULL(dr);
  TEST_ASSERT_NOT_NULL(pdf);
  TEST_ASSERT_TRUE(std::strstr(dr->body, "agent_start") && std::strstr(dr->body, "16 sub-agents"));
  TEST_ASSERT_TRUE(std::strstr(pdf->body, "pdf_write") && std::strstr(pdf->body, "send"));
  // G78: engine 2's tools, notes and commands, the way back.
  TEST_ASSERT_NOT_NULL(e2find("engine2#tools-that-are-always-on"));
  TEST_ASSERT_NOT_NULL(e2find("engine2#owner-commands"));
  TEST_ASSERT_NOT_NULL(e2find("ota#going-back-to-the-earlier-engine"));
  // Every body under the clamp, every id unique, and no engine-1 tool or contract name anywhere.
  std::set<std::string> ids;
  bool hasUpdateBack = false;
  for (const DocText& s : kDocsTexts) {
    TEST_ASSERT_TRUE_MESSAGE(ids.insert(s.id).second, s.id);
    TEST_ASSERT_LESS_OR_EQUAL_MESSAGE(4096, (int)std::strlen(s.body), s.id);
    for (const char* e1 : {"files.read", "files.append", "files.list", "files.send", "memory.write", "memory.search",
                           "session.spawn", "skill.get", "CAPABILITIES", "mem_write", "orch_turn", "scratchpad.short"})
      TEST_ASSERT_TRUE_MESSAGE(std::strstr(s.body, e1) == nullptr, s.id);
    hasUpdateBack = hasUpdateBack || std::strstr(s.body, "/update back yes") != nullptr;
  }
  TEST_ASSERT_TRUE(hasUpdateBack);
  // E2-Z15 item 14: engine 2's own four pages ride under their own names, and every page a body links to with a
  // bare "(<slug>.md)" is one the pack carries (docs.read reaches what the text names).
  std::set<std::string> slugs;
  for (size_t i = 0; i < kDocsFileCount; i++) slugs.insert(kDocsFiles[i].slug);
  for (const char* own : {"e2-tool-catalog", "e2-tools-and-commands", "e2-memory", "e2-world", "guides", "tables"})
    TEST_ASSERT_TRUE_MESSAGE(slugs.count(own) == 1, own);
  for (const DocText& s : kDocsTexts) {
    const std::string body = s.body;
    for (size_t at = body.find("](e2-"); at != std::string::npos; at = body.find("](e2-", at + 1)) {
      const size_t end = body.find(".md", at);
      TEST_ASSERT_TRUE_MESSAGE(end != std::string::npos && slugs.count(body.substr(at + 2, end - at - 2)) == 1,
                               s.id);
    }
  }
  // The engine-1 pages stay out of it.
  for (size_t i = 0; i < kDocsFileCount; i++)
    for (const char* e1 : {"orchestrator-world", "tool-catalog", "turn-contract", "memory", "turn-anatomy"})
      TEST_ASSERT_TRUE_MESSAGE(std::strcmp(kDocsFiles[i].slug, e1) != 0, e1);
}

// ---- lane E2-KNOW1: a guide for every app, every plain page in the pack, new users' questions ----------------

static void test_every_connector_of_the_catalog_has_its_guide() {
  std::set<std::string> files, ids;
  for (const ReadableSection& t : engine2Pack().texts) {
    ids.insert(t.id);
    files.insert(std::string(t.id).substr(0, std::string(t.id).find('#')));
  }
  int n = 0;
  const auto* known = nimbus::orch::knownConnectors(n);
  TEST_ASSERT_GREATER_THAN(5, n);
  for (int i = 0; i < n; i++) {
    const std::string slug = known[i].docsSlug;
    if (slug == "mistral-builtins")
      TEST_ASSERT_TRUE_MESSAGE(ids.count("connectors#mistral-built-ins-mistral-builtins") == 1, known[i].id);
    else
      TEST_ASSERT_TRUE_MESSAGE(files.count(slug) == 1, known[i].id);
  }
}

static void test_every_plain_page_and_guide_is_in_the_pack() {
  std::set<std::string> files;
  for (const ReadableSection& t : engine2Pack().texts)
    files.insert(std::string(t.id).substr(0, std::string(t.id).find('#')));
  size_t seen = 0;
  for (const char* dir : {"docs/plain", "docs/plain/connect"})
    for (const auto& e : std::filesystem::directory_iterator(dir)) {
      if (e.path().extension() != ".md") continue;
      seen++;
      TEST_ASSERT_TRUE_MESSAGE(files.count(e.path().stem().string()) == 1, e.path().string().c_str());
    }
  TEST_ASSERT_GREATER_THAN(20, (int)seen);
}

// A new person's question, and the pages any of which answers it: one of them among the first three hits.
static void test_new_users_questions_find_their_page() {
  struct Q {
    const char* ask;
    const char* pages;   // space separated
  };
  static const Q kQ[] = {
      {"how do I connect gmail", "gmail"},
      {"can you read my email", "gmail outlook help"},
      {"connect my google calendar", "google-calendar"},
      {"what is on my calendar", "google-calendar outlook"},
      {"connect google drive", "google-drive"},
      {"find a file in my Drive", "google-drive"},
      {"connect outlook", "outlook"},
      {"add notion", "notion"},
      {"conect notion pls", "notion"},
      {"connect linear", "linear"},
      {"create a linear issue", "linear"},
      {"jira tickets", "atlassian"},
      {"confluence pages", "atlassian"},
      {"todoist tasks", "todoist"},
      {"calendly meetings", "calendly"},
      {"fastmail mail", "fastmail"},
      {"sentry errors", "sentry"},
      {"connect github", "github"},
      {"github token", "github"},
      {"stripe payments", "stripe"},
      {"airtable base", "airtable"},
      {"zapier actions", "zapier"},
      {"hubspot deals", "hubspot"},
      {"asana tasks", "asana"},
      {"slack messages", "slack"},
      {"connect slack channel", "slack"},
      {"home assistant lights", "custom-server"},
      {"my own MCP server", "custom-server"},
      {"which key do I need", "which-key"},
      {"do I need my own key or is cumulo enough", "which-key cumulo-key"},
      {"mistral key accounts Studio", "mistral-accounts"},
      {"sign in button browser", "browser-sign-in"},
      {"what can you do out of the box", "help"},
      {"what can you do", "help"},
      {"What can you do for me?", "help"},
      {"how do I approve a skill", "help"},
      {"approve button telegram", "help"},
      {"change the model", "help engine2"},
      {"change the voice", "help"},
      {"set a spending limit", "help spend-ceiling"},
      {"where are the settings on my phone", "help"},
      {"how do I update", "help ota"},
      {"set up telegram bot", "virtual-nimbus-telegram help"},
      {"create a cumulo key", "cumulo-key"},
      {"get an openai key", "provider-keys"},
      {"make a pdf", "guides help"},
      {"remind me tomorrow reminder", "help engine2 e2-tools-and-commands"},
      {"why did my search cost money", "help"},
      {"what does it cost", "help"},
      {"stop a reminder", "help"},
      {"send me a PDF", "guides help"},
      {"talk to you by voice", "help"},
      {"add my wife", "help"},
      {"turn off pictures", "help"},
      {"Wie verbinde ich Gmail?", "gmail"},
      {"Notion verbinden", "notion"},
      {"איך מחברים את Gmail?", "gmail"},
      {"לחבר את Notion", "notion"},
  };
  const PackUnderTest p = engine2Pack();
  std::string missed;
  for (const Q& q : kQ) {
    const std::string pages = std::string(" ") + q.pages + " ";
    bool found = false;
    std::string got;
    for (const Hit& h : p.search(q.ask, 3)) {
      const std::string file = h.id.substr(0, h.id.find('#'));
      got += h.id + " ";
      found = found || pages.find(" " + file + " ") != std::string::npos;
    }
    if (!found) missed += std::string("\n  ") + q.ask + " -> " + got;
  }
  TEST_ASSERT_TRUE_MESSAGE(missed.empty(), missed.c_str());
}

// ---- docs.online: the host and path are the code's, one bounded part, plain facts ------------------------------

static void test_docs_online_reads_a_part_of_a_packed_page() {
  std::string page(9000, 'a');
  page.replace(3498, 4, "\xF0\x9F\x98\x80");   // a code point over the border of part 1
  std::string asked;
  const nimbus::docs::OnlineGet get = [&](const std::string& path, size_t skip, size_t want, std::string& out,
                                          bool& more, std::string&) {
    asked = path;
    out = skip < page.size() ? page.substr(skip, want) : std::string();
    more = page.size() > skip + want;
    return true;
  };
  auto call = [&](const char* args, const nimbus::docs::OnlineGet& g) {
    JsonDocument d;
    deserializeJson(d, args);
    return nimbus::docs::online(d.as<ArduinoJson::JsonObjectConst>(), "v9.9.9", g);
  };
  auto r = call(R"({"page":"connectors"})", get);
  TEST_ASSERT_TRUE(r.success);
  TEST_ASSERT_EQUAL_STRING("/ristllin/Nimbus/main/docs/connectors.md", asked.c_str());
  TEST_ASSERT_TRUE(r.output.find("Running version v9.9.9") == 0);
  TEST_ASSERT_TRUE(r.output.find("part 1 (more in part 2)") != std::string::npos);
  TEST_ASSERT_TRUE_MESSAGE(validUtf8(r.output.c_str()), "part 1");
  TEST_ASSERT_LESS_OR_EQUAL(4096, (int)r.output.size());
  r = call(R"({"page":"connectors","part":2})", get);
  TEST_ASSERT_TRUE_MESSAGE(validUtf8(r.output.c_str()), "part 2");
  r = call(R"({"page":"changelog","part":3})", get);
  TEST_ASSERT_EQUAL_STRING("/ristllin/Nimbus/main/docs/changelog.md", asked.c_str());
  TEST_ASSERT_TRUE(r.output.find("(the last)") != std::string::npos);
  TEST_ASSERT_FALSE(call(R"({"page":"changelog","part":4})", get).success);
  // No address of the model's: an unknown name, a path and a URL are refused before any request.
  asked.clear();
  for (const char* bad : {R"({"page":"../../etc"})", R"({"page":"https://evil.example/x"})", R"({})",
                          R"({"page":"docs/connectors.md"})", R"({"page":"connectors","part":100000})"})
    TEST_ASSERT_FALSE_MESSAGE(call(bad, get).success, bad);
  TEST_ASSERT_TRUE(asked.empty());
  r = call(R"({"page":"connectors"})",
           [](const std::string&, size_t, size_t, std::string&, bool&, std::string& err) {
             err = "HTTP 404";
             return false;
           });
  TEST_ASSERT_FALSE(r.success);
  TEST_ASSERT_TRUE(r.error.find("HTTP 404") != std::string::npos);
}

// ---- the packed pack answers what the readable one says (lane E2-SIZE1) -------------------------------

static std::vector<PackUnderTest> packs() { return {engine1Pack(), engine2Pack()}; }

static void test_every_section_of_both_packs_is_its_readable_text() {
  for (const PackUnderTest& p : packs()) {
    TEST_ASSERT_EQUAL_UINT32_MESSAGE((uint32_t)p.texts.size(), (uint32_t)p.count(), p.name);
    for (size_t i = 0; i < p.texts.size(); i++) {
      const ReadableSection& want = p.texts[i];
      TEST_ASSERT_EQUAL_STRING(want.id, p.id(i));
      TEST_ASSERT_EQUAL_STRING(want.title, p.title(i));
      std::string got = "before ";
      TEST_ASSERT_TRUE_MESSAGE(p.read(want.id, got), want.id);
      TEST_ASSERT_TRUE_MESSAGE(got == std::string("before ") + want.body, want.id);
    }
  }
}

// The reader as it was over readable text (docs_pack.cpp before the lane): the reference for ranks and snippets.
// Since v6.6.0 a question of common words alone ("what can you do") has the first sections of the help page for its hits, where
// the pack has that page.
static std::vector<std::string> helpText(const PackUnderTest& p, size_t max) {
  std::vector<std::string> ids;
  for (const ReadableSection& t : p.texts)
    if (std::strncmp(t.id, "help#", 5) == 0 && ids.size() < max) ids.push_back(t.id);
  return ids;
}

static std::vector<std::string> searchText(const PackUnderTest& p, const std::string& query, size_t max) {
  const auto q = nimbus::orch::lexParse(query);
  if (q.onlyCommonWords()) return helpText(p, std::min<size_t>(max, 3));
  std::vector<std::pair<int, size_t>> ranked;
  for (size_t i = 0; i < p.texts.size(); i++) {
    nimbus::orch::LexTally t;
    nimbus::orch::lexTally(p.texts[i].title, std::strlen(p.texts[i].title), q, t);
    const int inTitle = t.coverage();
    nimbus::orch::lexTally(p.texts[i].body, std::strlen(p.texts[i].body), q, t);
    const int r = nimbus::orch::lexRank(t) ? nimbus::orch::lexRank(t) + inTitle * 1000 + t.coverage() * 8000 : 0;
    if (r > 0) ranked.push_back({r, i});
  }
  std::stable_sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
  std::vector<std::string> ids;
  for (size_t i = 0; i < ranked.size() && i < max; i++) ids.push_back(p.texts[ranked[i].second].id);
  return ids;
}

static size_t floorUtf8(const std::string& s, size_t pos) {
  while (pos > 0 && ((unsigned char)s[pos] & 0xC0) == 0x80) pos--;
  return pos;
}

static std::string snippetText(const std::string& body, const std::string& query) {
  size_t pos = nimbus::orch::lexFirstHit(body.data(), body.size(), nimbus::orch::lexParse(query));
  if (pos == std::string::npos) pos = 0;
  size_t a = pos ? body.rfind('\n', pos - 1) : std::string::npos;
  a = a == std::string::npos ? 0 : a + 1;
  size_t b = std::min(body.find('\n', pos), body.size());
  if (b - a > 160) {
    const size_t start = pos > a + 40 ? floorUtf8(body, pos - 40) : a;
    b = start + 160 >= b ? b : floorUtf8(body, start + 160);
    a = start;
  }
  while (a < b && (body[a] == ' ' || body[a] == '\t')) a++;
  while (b > a && (body[b - 1] == ' ' || body[b - 1] == '\t')) b--;
  return body.substr(a, b - a);
}

static void checkSearch(const PackUnderTest& p, const std::string& q, size_t max) {
  const std::vector<std::string> want = searchText(p, q, max);
  const std::vector<Hit> got = p.search(q, max);
  TEST_ASSERT_EQUAL_UINT32_MESSAGE((uint32_t)want.size(), (uint32_t)got.size(), q.c_str());
  for (size_t i = 0; i < got.size(); i++) {
    TEST_ASSERT_EQUAL_STRING_MESSAGE(want[i].c_str(), got[i].id.c_str(), q.c_str());
    const char* body = nullptr;
    for (const ReadableSection& t : p.texts)
      if (got[i].id == t.id) body = t.body;
    TEST_ASSERT_EQUAL_STRING_MESSAGE(snippetText(body, q).c_str(), got[i].snippet.c_str(), q.c_str());
  }
}

// Every section's own title as a query, and a few of the shapes a model sends, for as many hits as the callers ask
// (6 the page, 8 the tools): the same hits in the same order, and the same snippet of every hit.
static void test_search_and_snippets_match_the_readable_text() {
  for (const PackUnderTest& p : packs()) {
    std::vector<std::string> queries = {"scratchpad", "how do I set the ring brightness", "SPAWN brief", "zzxqv", "the is", ""};
    for (const ReadableSection& t : p.texts) queries.push_back(t.title);
    for (const std::string& q : queries)
      for (size_t max : {1, 6, 8, 16}) checkSearch(p, q, max);
  }
}

// Every block opens, fits the reader's buffer, and its sections cover it end to end.
static void checkBlocks(const DocSection* s, size_t n) {
  std::vector<uint8_t> buf(kDocsBlockMax);
  nimbus::gz::Tables t;
  for (size_t i = 0; i < n;) {
    const DocBlock* b = s[i].block;
    const size_t size = nimbus::gz::unpack(b->gz, b->gzLen, buf.data(), buf.size(), t);
    size_t at = 0;
    for (; i < n && s[i].block == b; at += s[i++].len) TEST_ASSERT_EQUAL_UINT32_MESSAGE((uint32_t)at, s[i].at, s[i].id);
    TEST_ASSERT_EQUAL_UINT32((uint32_t)size, (uint32_t)at);
  }
}

static void test_the_blocks_of_both_packs_are_sound() {
  checkBlocks(&section(0), sectionCount());
  checkBlocks(e2pack::nimbus::docs::kDocsSections, e2pack::nimbus::docs::kDocsSectionCount);
}

// Ruling 2 of the lane: without working memory a read says so. It never answers an empty page, half a page or
// "nothing matches", and it takes and gives back exactly one piece of memory.
static int g_taken = 0, g_given = 0;
static bool g_refuse = false;
static size_t g_size = 0;
static void test_without_memory_a_read_says_so() {
  nimbus::orch::setWorkingAllocators(
      [](size_t n) -> void* {
        g_size = n;
        if (g_refuse) return nullptr;
        g_taken++;
        return std::malloc(n);
      },
      [](void* p) {
        if (p) g_given++;
        std::free(p);
      });
  DocHit hits[8];
  std::string out = "kept";
  g_refuse = true;
  TEST_ASSERT_FALSE(appendBody(section(0), out));
  TEST_ASSERT_EQUAL_STRING("kept", out.c_str());
  TEST_ASSERT_TRUE(search("scratchpad", hits, 8) == kUnread);
  g_refuse = false;
  TEST_ASSERT_TRUE(appendBody(section(0), out));
  TEST_ASSERT_EQUAL_INT(1, g_taken);
  const size_t n = search("scratchpad", hits, 8);
  TEST_ASSERT_TRUE(n == 8 && !hits[7].snippet.empty());
  TEST_ASSERT_EQUAL_INT(2, g_taken);   // one piece for the whole search, the eight snippets included
  TEST_ASSERT_EQUAL_INT(g_taken, g_given);
  TEST_ASSERT_LESS_OR_EQUAL_UINT32(18 * 1024, (uint32_t)g_size);
}

// Every caller that searches or reads the pack handles "no memory right now" (the class: a new caller too).
static void test_every_caller_handles_no_memory() {
  int callers = 0;
  for (const char* path : {"src/agent/memory_subsystem.cpp", "src/net/webui.cpp", "nimbusd/src/rig.h", "nimbusd/src/web_api.h",
                           "tools/harness-lab/src/lab_rig.h", "tools/harness-lab/src/lane_l_live.cpp"}) {
    std::string src;
    FILE* f = std::fopen(path, "rb");
    TEST_ASSERT_NOT_NULL_MESSAGE(f, path);
    char buf[4096];
    for (size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) src.append(buf, n);
    std::fclose(f);
    for (size_t at = src.find("docs::search("); at != std::string::npos; at = src.find("docs::search(", at + 1), callers++)
      TEST_ASSERT_TRUE_MESSAGE(src.substr(at, 200).find("docs::kUnread") != std::string::npos, path);
    for (size_t at = src.find("docs::appendBody("); at != std::string::npos; at = src.find("docs::appendBody(", at + 1), callers++)
      TEST_ASSERT_TRUE_MESSAGE(src.substr(at - 5, 5) == "if (!" || src.substr(at - 13, 13) == "if (!nimbus::", path);
  }
  TEST_ASSERT_EQUAL_INT(10, callers);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_pack_has_enough_sections);
  RUN_TEST(test_every_id_unique_and_well_formed);
  RUN_TEST(test_no_body_exceeds_result_clamp);
  RUN_TEST(test_file_groups_cover_all_sections_contiguously);
  RUN_TEST(test_find_known_and_unknown_id);
  RUN_TEST(test_find_file_by_slug);
  RUN_TEST(test_near_misses_for_wrong_heading);
  RUN_TEST(test_search_finds_known_sections);
  RUN_TEST(test_search_ranks_full_matches_first_and_ignores_case);
  RUN_TEST(test_search_partial_words_punctuation_and_common_words);
  RUN_TEST(test_search_misses_garbage);
  RUN_TEST(test_search_respects_max);
  RUN_TEST(test_snippet_is_bounded_and_relevant);
  RUN_TEST(test_every_body_and_title_valid_utf8);
  RUN_TEST(test_the_engine_2_pack_carries_engine_2s_docs_and_guides);
  RUN_TEST(test_every_section_of_both_packs_is_its_readable_text);
  RUN_TEST(test_search_and_snippets_match_the_readable_text);
  RUN_TEST(test_the_blocks_of_both_packs_are_sound);
  RUN_TEST(test_without_memory_a_read_says_so);
  RUN_TEST(test_every_connector_of_the_catalog_has_its_guide);
  RUN_TEST(test_every_plain_page_and_guide_is_in_the_pack);
  RUN_TEST(test_new_users_questions_find_their_page);
  RUN_TEST(test_docs_online_reads_a_part_of_a_packed_page);
  RUN_TEST(test_every_caller_handles_no_memory);
  return UNITY_END();
}
