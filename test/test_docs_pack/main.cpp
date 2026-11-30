// Docs pack (W13) - host tests over the GENERATED embedded documentation table
// (tools/gen_docs_pack.py -> nimbus/docs_pack_data.h) + the portable access
// layer (nimbus/docs_pack.h). Guards the properties the device relies on:
// enough sections, unique ids, bodies under the tool-result clamp, search that
// finds real content and rejects garbage, and valid UTF-8 (the generator must
// never split a body mid-codepoint - an invalid byte can 400 the next provider
// request when the section is fed back as a tool result).

#include <unity.h>

#include <cstring>
#include <set>
#include <string>

#include "nimbus/docs_pack.h"

using namespace nimbus::docs;

void setUp() {}
void tearDown() {}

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
    TEST_ASSERT_NOT_NULL(s.body);
    TEST_ASSERT_TRUE_MESSAGE(std::strchr(s.id, '#') != nullptr, s.id);
    TEST_ASSERT_TRUE_MESSAGE(ids.insert(s.id).second, s.id);  // unique
    TEST_ASSERT_GREATER_THAN_MESSAGE(0, (int)std::strlen(s.body), s.id);
  }
}

static void test_no_body_exceeds_result_clamp() {
  for (size_t i = 0; i < sectionCount(); i++) {
    const DocSection& s = section(i);
    TEST_ASSERT_LESS_OR_EQUAL_MESSAGE(4096, (int)std::strlen(s.body), s.id);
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
  const DocSection* hits[8];
  size_t n = search("scratchpad", hits, 8);
  TEST_ASSERT_GREATER_THAN(0, (int)n);
  bool anyBodyHasTerm = false;
  for (size_t i = 0; i < n; i++) {
    std::string hay = std::string(hits[i]->title) + "\n" + hits[i]->body;
    for (char& c : hay) c = (char)tolower((unsigned char)c);
    if (hay.find("scratchpad") != std::string::npos) anyBodyHasTerm = true;
  }
  TEST_ASSERT_TRUE(anyBodyHasTerm);
}

// CUM-515 re-bless (reason): this pinned "multi-word AND: both terms must
// appear", the rule that returned nothing for a natural question. docs.search
// now ranks: any word matches, sections holding MORE of the words come first.
static bool hayHas(const DocSection* s, const char* word) {
  std::string hay = std::string(s->title) + "\n" + s->body;
  for (char& c : hay) c = (char)tolower((unsigned char)c);
  return hay.find(word) != std::string::npos;
}

static void test_search_ranks_full_matches_first_and_ignores_case() {
  const DocSection* hits[8];
  size_t n = search("SPAWN brief", hits, 8);
  TEST_ASSERT_GREATER_THAN(0, (int)n);
  TEST_ASSERT_TRUE(hayHas(hits[0], "spawn") && hayHas(hits[0], "brief"));
  // Monotone: once a hit lacks a word, no later hit holds both.
  bool sawPartial = false;
  for (size_t i = 0; i < n; i++) {
    const bool both = hayHas(hits[i], "spawn") && hayHas(hits[i], "brief");
    TEST_ASSERT_TRUE_MESSAGE(!(both && sawPartial), hits[i]->id);
    if (!both) sawPartial = true;
    TEST_ASSERT_TRUE_MESSAGE(hayHas(hits[i], "spawn") || hayHas(hits[i], "brief"), hits[i]->id);
  }
}

// 1 of 3 words is enough; case and punctuation do not matter; common words
// alone find nothing; the snippet anchors on a word that actually matched.
static void test_search_partial_words_punctuation_and_common_words() {
  const DocSection* base[8];
  const DocSection* hits[8];
  TEST_ASSERT_GREATER_THAN(0, (int)search("scratchpad", base, 8));
  TEST_ASSERT_GREATER_THAN(0, (int)search("scratchpad zzqxv wibblefrob", hits, 8));
  TEST_ASSERT_EQUAL_STRING(base[0]->id, hits[0]->id);
  TEST_ASSERT_GREATER_THAN(0, (int)search("\xE2\x80\x9CSCRATCHPAD?!\xE2\x80\x9D", hits, 8));
  TEST_ASSERT_EQUAL_STRING(base[0]->id, hits[0]->id);
  TEST_ASSERT_EQUAL(0, (int)search("what is the", hits, 8));
  std::string snip = snippet(*base[0], "zzqxv scratchpad");
  for (char& c : snip) c = (char)tolower((unsigned char)c);
  TEST_ASSERT_TRUE(snip.find("scratchpad") != std::string::npos);
}

static void test_search_misses_garbage() {
  const DocSection* hits[8];
  TEST_ASSERT_EQUAL(0, (int)search("zzxqv wibblefrob", hits, 8));
}

static void test_search_respects_max() {
  const DocSection* hits[3];
  TEST_ASSERT_LESS_OR_EQUAL(3, (int)search("the", hits, 3));
}

static void test_snippet_is_bounded_and_relevant() {
  const DocSection* hits[1];
  size_t n = search("scratchpad", hits, 1);
  TEST_ASSERT_EQUAL(1, (int)n);
  std::string snip = snippet(*hits[0], "scratchpad");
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
    TEST_ASSERT_TRUE_MESSAGE(validUtf8(s.body), s.id);
  }
}

// ---- the engine-2 pack (lane E2-Z3, gaps G66 and G78) ------------------------------------------
// An engine-2 image links docs_pack_e2_data.h in place of docs_pack_data.h. The host build links the
// engine-1 table, so the engine-2 table is read here inside its own namespace.
namespace e2pack {
namespace nimbus {
namespace docs {
using ::nimbus::docs::DocFile;
using ::nimbus::docs::DocSection;
}  // namespace docs
}  // namespace nimbus
#include "nimbus/docs_pack_e2_data.h"
}  // namespace e2pack

static const DocSection* e2find(const char* id) {
  for (size_t i = 0; i < e2pack::nimbus::docs::kDocsSectionCount; i++)
    if (std::strcmp(e2pack::nimbus::docs::kDocsSections[i].id, id) == 0) return &e2pack::nimbus::docs::kDocsSections[i];
  return nullptr;
}

static void test_the_engine_2_pack_carries_engine_2s_docs_and_guides() {
  using namespace e2pack::nimbus::docs;
  // G66: the deep-research and deliver-pdf guides, for engine 2's tools.
  const DocSection* dr = e2find("guides#deep-research");
  const DocSection* pdf = e2find("guides#delivering-a-pdf");
  TEST_ASSERT_NOT_NULL(dr);
  TEST_ASSERT_NOT_NULL(pdf);
  TEST_ASSERT_TRUE(std::strstr(dr->body, "agent_start") && std::strstr(dr->body, "16 sub-agents"));
  TEST_ASSERT_TRUE(std::strstr(pdf->body, "pdf_write") && std::strstr(pdf->body, "send"));
  // G78: engine 2's tools, notes and commands, the way back.
  TEST_ASSERT_NOT_NULL(e2find("engine2#tools-that-are-always-on"));
  TEST_ASSERT_NOT_NULL(e2find("engine2#owner-commands"));
  TEST_ASSERT_NOT_NULL(e2find("ota#going-back-to-the-released-engine"));
  // Every body under the clamp, every id unique, and no engine-1 tool or contract name anywhere.
  std::set<std::string> ids;
  bool hasUpdateBack = false;
  for (size_t i = 0; i < kDocsSectionCount; i++) {
    const DocSection& s = kDocsSections[i];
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
  for (size_t i = 0; i < kDocsSectionCount; i++) {
    const std::string body = kDocsSections[i].body;
    for (size_t at = body.find("](e2-"); at != std::string::npos; at = body.find("](e2-", at + 1)) {
      const size_t end = body.find(".md", at);
      TEST_ASSERT_TRUE_MESSAGE(end != std::string::npos && slugs.count(body.substr(at + 2, end - at - 2)) == 1,
                               kDocsSections[i].id);
    }
  }
  // The engine-1 pages stay out of it.
  for (size_t i = 0; i < kDocsFileCount; i++)
    for (const char* e1 : {"orchestrator-world", "tool-catalog", "turn-contract", "memory", "turn-anatomy"})
      TEST_ASSERT_TRUE_MESSAGE(std::strcmp(kDocsFiles[i].slug, e1) != 0, e1);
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
  return UNITY_END();
}
