// The search in stored files (nimbus/orch/file_search.h, lane E2-SAY1, ruling 693): every file a person may read is
// searched to its end, or it is named as not searched. Before it a file counted as scanned when only its first 64 KB
// were read, or when its ending was not on a short list.
#include <unity.h>

#include <map>
#include <string>
#include <vector>

#include "nimbus/orch/file_search.h"

using namespace nimbus::orch;

void setUp() {}
void tearDown() {}

namespace {
struct Store {
  FileStore index;
  std::map<std::string, std::string> bytes;
  std::vector<std::string> broken;   // the card gives none of these
  int reads = 0, steps = 0, stopAfter = -1;
  size_t longest = 0;

  void put(const std::string& project, const std::string& name, const std::string& body, uint32_t at = 1700000000,
           const char* owner = "", bool outside = false) {
    FileEntry e;
    e.project = project.c_str();
    e.name = name.c_str();
    e.bytes = uint32_t(body.size());
    e.createdAt = at;
    e.kind = fileKindForName(name);
    e.hash = 1;
    e.owner = owner;
    e.outside = outside;
    std::string err;
    TEST_ASSERT_TRUE_MESSAGE(index.add(e, err), err.c_str());
    bytes[project + "/" + name] = body;
  }
  FileSearchFound find(const std::string& query, const std::string& project = "", bool owner = true, const std::string& ns = "owner") {
    Principal who;
    who.ns = ns;
    who.owner = owner;
    who.role = owner ? Role::Admin : Role::User;
    FileSearchIo io;
    io.read = [this](const FileEntry& e, uint64_t at, size_t len, std::string& out) {
      ++reads;
      longest = std::max(longest, len);
      const std::string path = std::string(e.project.c_str()) + "/" + e.name.c_str();
      for (const std::string& b : broken)
        if (b == path) return false;
      const std::string& body = bytes[path];
      TEST_ASSERT_TRUE_MESSAGE(at + len <= body.size(), "a read past the file's end");
      out = body.substr(size_t(at), len);
      return true;
    };
    io.goOn = [this] { return stopAfter < 0 || ++steps <= stopAfter; };
    return searchFiles(index, who, project, query, io);
  }
};
std::string filler(size_t n) {
  std::string s;
  while (s.size() < n) s += "plain words that say nothing here\n";
  s.resize(n);
  return s;
}
}  // namespace

// The class: a word is found wherever it stands in the file, at any size and across any slice's edge.
static void test_a_word_is_found_wherever_it_stands() {
  const size_t kEdge = kFileSearchSlice;
  for (size_t at : {size_t(0), size_t(100), kEdge - 9, kEdge - 4, kEdge - 1, kEdge, kEdge + 1, 2 * kEdge - 3, size_t(70000), size_t(299000)}) {
    Store s;
    std::string body = filler(300000);
    body.replace(at, 10, " zanzibar ");
    s.put("docs", "long.md", body);
    const FileSearchFound f = s.find("zanzibar");
    const std::string msg = "at " + std::to_string(at);
    TEST_ASSERT_EQUAL_MESSAGE(1, (int)f.hits.size(), msg.c_str());
    TEST_ASSERT_TRUE_MESSAGE(f.hits[0].excerpt.find("zanzibar") != std::string::npos, (msg + ": " + f.hits[0].excerpt).c_str());
    TEST_ASSERT_TRUE_MESSAGE(f.hits[0].excerpt.find('\n') == std::string::npos, msg.c_str());
    TEST_ASSERT_EQUAL_MESSAGE(0, (int)f.unread, msg.c_str());
    TEST_ASSERT_TRUE_MESSAGE(s.longest <= kFileSearchSlice, "a slice at a time, never the whole file");
  }
}

// One long line with no blank in it (data): the slices overlap, so a word across an edge is not lost.
static void test_a_long_line_without_blanks_is_searched_too() {
  Store s;
  std::string body(3 * kFileSearchSlice, '-');
  body.replace(kFileSearchSlice - 4, 8, "zanzibar");
  s.put("data", "row.json", body);
  TEST_ASSERT_EQUAL(1, (int)s.find("zanzibar").hits.size());
}

// Every file read_file takes for text is searched, whatever its ending; a file without text, or one the card does not
// give, is named; a picture or a recording is neither.
static void test_each_file_is_searched_or_named() {
  Store s;
  for (const char* name : {"a.md", "b.txt", "c.csv", "d.json", "e.html", "f.py", "g.log", "h.yaml", "i.ics", "j.conf", "plain"})
    s.put("mix", name, "the zanzibar line\n");
  const size_t text = s.bytes.size();
  s.put("mix", "scan.pdf", "%PDF-1.4 zanzibar");
  s.put("mix", "UPPER.PDF", "%PDF-1.4 zanzibar");
  s.put("mix", "letter.docx", std::string("PK\x03\x04\0\0\0zanzibar", 15));
  s.put("mix", "gone.txt", "zanzibar");
  s.broken.push_back("mix/gone.txt");
  s.put("mix", "photo.jpg", "zanzibar");
  s.put("mix", "note.ogg", "zanzibar");
  const FileSearchFound f = s.find("zanzibar");
  TEST_ASSERT_EQUAL((int)text, (int)f.hits.size());
  TEST_ASSERT_EQUAL((int)text + 4, (int)f.candidates);
  TEST_ASSERT_EQUAL((int)f.candidates, (int)f.scanned);
  TEST_ASSERT_EQUAL(4, (int)f.unread);
  // The first three by name (one moment: by name), the fourth in the count.
  TEST_ASSERT_EQUAL_STRING("mix/UPPER.PDF, mix/gone.txt, mix/letter.docx", f.unreadNames.c_str());
}

// Best first, the newer one before of two alike; the project narrows it; a member reads only what is theirs.
static void test_order_project_and_who_may_read() {
  Store s;
  s.put("a", "old.md", "zanzibar", 1000);
  s.put("a", "new.md", "zanzibar", 3000);
  s.put("b", "both.md", "zanzibar and the harbour", 2000);
  s.put("b", "theirs.md", "zanzibar", 4000, "777");
  FileSearchFound f = s.find("zanzibar harbour");
  TEST_ASSERT_EQUAL(4, (int)f.hits.size());
  TEST_ASSERT_EQUAL_STRING("b/both.md", f.hits[0].path.c_str());
  TEST_ASSERT_EQUAL_STRING("b/theirs.md", f.hits[1].path.c_str());
  TEST_ASSERT_TRUE_MESSAGE(f.hits[1].outside, "another person's file is outside content");
  TEST_ASSERT_EQUAL_STRING("a/new.md", f.hits[2].path.c_str());
  TEST_ASSERT_EQUAL_STRING("a/old.md", f.hits[3].path.c_str());
  TEST_ASSERT_FALSE(f.hits[2].outside);
  TEST_ASSERT_EQUAL(2, (int)s.find("zanzibar", "a").hits.size());
  f = s.find("zanzibar", "", false, "777");
  TEST_ASSERT_EQUAL(1, (int)f.hits.size());
  TEST_ASSERT_EQUAL_STRING("b/theirs.md", f.hits[0].path.c_str());
  TEST_ASSERT_EQUAL_MESSAGE(1, (int)f.candidates, "a file they may not read is not counted either");
}

// Out of time: the file it stopped in is named, and the files after it are not said to be done.
static void test_a_search_that_runs_out_of_time_says_so() {
  Store s;
  s.put("a", "big.md", filler(10 * kFileSearchSlice), 3000);
  s.put("a", "later.md", "zanzibar", 2000);
  s.stopAfter = 3;
  const FileSearchFound f = s.find("zanzibar");
  TEST_ASSERT_EQUAL(0, (int)f.hits.size());
  TEST_ASSERT_EQUAL(1, (int)f.scanned);
  TEST_ASSERT_EQUAL(2, (int)f.candidates);
  TEST_ASSERT_EQUAL(1, (int)f.unread);
  TEST_ASSERT_EQUAL_STRING("a/big.md", f.unreadNames.c_str());
  TEST_ASSERT_EQUAL_UINT64(3000, f.oldestT);
  TEST_ASSERT_EQUAL(4, s.reads);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_a_word_is_found_wherever_it_stands);
  RUN_TEST(test_a_long_line_without_blanks_is_searched_too);
  RUN_TEST(test_each_file_is_searched_or_named);
  RUN_TEST(test_order_project_and_who_may_read);
  RUN_TEST(test_a_search_that_runs_out_of_time_says_so);
  return UNITY_END();
}
