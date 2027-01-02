// test_plain_long_document - lane E2-CURE: a long document is read to its end and answered, on every kind of head.
//
// The fault: a head through Cumulo took 85,000 B a request, a page of read_file was up to 32,768 B and the ladder shortened
// nothing an outside file had brought, so a document of about forty pages ended the turn without an answer after every page
// was paid for. The real plain engine, the real file tools (lib/core FileTools over files in RAM) and the real wires run
// here; the model is scripted: it reads the next page as long as the last one names a next_offset, then answers.
//
// Checked for each head, document and chat: the answer comes, the request that gave it holds the document's last words, the
// pages put together are the document byte for byte and none was asked for twice, no request is over the head's body cap,
// and at most one summary was paid for.
#include <unity.h>

#include <algorithm>
#include <cstdio>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "../support/cache_prefix.h"
#include "../support/tx_battery/driver.h"
#include "../support/tx_battery/pending.h"
#include "../support/tx_battery/rows.h"
#include "nimbus/orch/blob_store.h"
#include "nimbus/orch/file_store.h"
#include "nimbus/orch/file_tools.h"
#include "nimbus/orch/tx/budget.h"

namespace tx = nimbus::orch::tx;
namespace plain = agent::plain;
namespace sp = harness_test::scripted;
using namespace nimbus::orch;

void setUp() {}
void tearDown() { setRoutedBudgetLiftForTest(-1); }

namespace {

// Files in RAM behind the real file tools.
struct RamFiles : FileToolsIo {
  FileStore store;
  std::map<std::string, std::string> card;
  bool locked(const std::function<void()>& fn) override { return fn(), true; }
  FileStore& index() override { return store; }
  bool readAt(const std::string& p, const std::string& n, uint64_t off, size_t len, std::string& out) override {
    const auto it = card.find(p + "/" + n);
    if (it == card.end() || off > it->second.size()) return false;
    out = it->second.substr((size_t)off, len);
    return true;
  }
  bool append(const std::string&, const std::string&, std::string_view) override { return false; }
  bool partWrite(const std::string&, const std::string&, std::string_view, bool) override { return false; }
  bool partSwap(const std::string&, const std::string&) override { return false; }
  void partDiscard(const std::string&, const std::string&) override {}
  bool persistIndex() override { return true; }
  uint32_t now() override { return 1763380000; }
  bool skillBody(const std::string&, std::string&) override { return false; }

  void put(const std::string& project, const std::string& name, const std::string& bytes) {
    FileEntry e;
    e.project = project;
    e.name = name;
    e.bytes = (uint32_t)bytes.size();
    e.createdAt = 1763000000;
    e.kind = fileKindForName(name);
    e.hash = strtoull(blobHash(bytes).c_str(), nullptr, 16);
    e.owner = "owner";
    std::string err;
    TEST_ASSERT_TRUE_MESSAGE(store.add(e, err), err.c_str());
    card[project + "/" + name] = bytes;
  }
};

constexpr const char* kLastWords = "the last clause is the one about the lighthouse";

// The documents: words as a converted Word file or PDF gives them (paragraphs, page marks), and a table of very short lines.
std::string prose(size_t bytes) {
  std::string t;
  for (int i = 1; t.size() < bytes; ++i)
    t += (i % 30 == 1 ? "--- page " + std::to_string(i / 30 + 1) + " ---\n" : std::string()) + "Paragraph " + std::to_string(i) +
         " of the \"contract\" says what the parties agree on, who pays and until when.\n";
  return t + kLastWords + ".\n";
}
std::string shortRows(size_t bytes) {
  std::string t = "a,b\n";
  for (int i = 0; t.size() < bytes; ++i) t += std::to_string(i % 10) + "," + std::to_string(i * 7 % 10) + "\n";
  return t + "9," + kLastWords + "\n";
}

// The newest result of the request, as the model sees it.
std::string newestResult(const sp::RequestView& v) {
  for (size_t m = v.messages.size(); m-- > 0;)
    for (size_t k = v.messages[m].blocks.size(); k-- > 0;)
      if (v.messages[m].blocks[k].kind == sp::BlockKind::ToolResult) return v.messages[m].blocks[k].text;
  return "";
}
size_t wholePages(const sp::RequestView& v) {
  size_t n = 0;
  for (const auto& m : v.messages)
    for (const auto& k : m.blocks) n += k.kind == sp::BlockKind::ToolResult && k.text.find(" bytes ") != std::string::npos;
  return n;
}

// What a reading of one document did.
struct Reading {
  std::string assembled;          // the pages, put together
  std::set<uint64_t> offsets;     // asked for
  size_t pages = 0, twice = 0;
  std::string sent;               // the request before
  size_t fresh = 0;               // bytes no request before had at its start: what no cache can hold
  bool lastPageInAnswer = false, retried = false;
};

struct Head {
  const char* name;
  const char* row;      // tx_battery/rows.h
  uint32_t cap;         // the body cap this head has
};
// The device link is this process's (request_budget.h: Device unless the daemon installs Server).
const Head kHeads[] = {{"Cumulo, gpt-5.6", "openai routed", 360000},
                       {"Cumulo, Claude", "anthropic routed", 292000},
                       {"a custom endpoint", "custom_chat", 85000},
                       {"GLM on the device's link", "zai", 188000}};

txb::Row rowOf(const char* name) {
  std::string all;
  for (const txb::Row& r : txb::tableRows()) {
    if (r.name == name) return r;
    all += r.name + ", ";
  }
  TEST_FAIL_MESSAGE((std::string(name) + " is none of " + all).c_str());
  return txb::Row{};
}

sp::Step counted(sp::Step s, size_t body, size_t kept) {
  s.usage.input = (uint32_t)((body - kept) / 4);
  s.usage.cacheRead = (uint32_t)(kept / 4);
  return s;
}
// Tokens as a provider counts them, near enough for the turn's guards: 4 B a token, and from the cache only what this request
// has in common with the start of the one before: where the ladder shortened a page, the rest is new again.
sp::Step billed(sp::Step s, const std::string& body, Reading& r) {
  const size_t fresh = nimbus_test::newBytes(r.sent, body);
  r.fresh += fresh;
  r.sent = body;
  return counted(std::move(s), body.size(), body.size() - fresh);
}

// One page further each round, `together` pages a round where the model asks for several at once.
sp::ScriptedProvider::Responder reader(const std::string& path, Reading& r) {
  return [path, &r](const sp::Recorded& q, size_t) {
    const std::string newest = newestResult(q.view);
    const size_t head = newest.find(" bytes ");
    uint64_t from = 0;
    if (r.pages) {
      const size_t at = newest.rfind("\nnext_offset=");
      const size_t text = head == std::string::npos ? head : newest.find('\n', head);
      if (text == std::string::npos && !r.retried) {   // the page a power cut took: asked for once more
        r.retried = true;
        return billed(sp::call("read_file", "{\"path\":\"" + path + "\",\"offset\":" + std::to_string(*r.offsets.rbegin()) + "}"), q.body, r);
      }
      if (text == std::string::npos) return billed(sp::say("No page came: " + newest.substr(0, 200)), q.body, r);
      const size_t end = at != std::string::npos && at >= text ? at : newest.find("\n</", text);
      r.assembled += newest.substr(text + 1, (end == std::string::npos ? newest.size() : end) - text - 1);
      if (at == std::string::npos) {
        r.lastPageInAnswer = newest.find(kLastWords) != std::string::npos;
        return billed(sp::say("HEAVY."), q.body, r);
      }
      from = std::strtoull(newest.c_str() + at + 13, nullptr, 10);
    }
    r.twice += !r.offsets.insert(from).second;
    ++r.pages;
    return billed(sp::call("read_file", "{\"path\":\"" + path + "\",\"offset\":" + std::to_string(from) + "}"), q.body, r);
  };
}

struct Chat {
  RamFiles io;
  FileTools tools;
  txb::Battery b;
  Reading r;
  explicit Chat(const Head& h) : tools(io, FileToolsConfig()), b(rowOf(h.row)) {
    b.toolsVerified = true;
    if (b.dialect == plain::Dialect::AnthropicMessages) b.modelOverride = "anthropic/" + b.modelOverride;   // as a person's choice names it
    b.registryDispatch = true;
    b.outsideTools = {"read_file"};   // what somebody sent is outside content
    b.reg = ToolRegistry();
    tools.registerInto(b.reg, [](const char* t) {
      const auto* d = plain::toolDecl(t);
      return FileToolDecl{d ? d->description : t, d ? plain::declSchema(*d, false) : "{}"};
    });
    tx::HeadBudget hb;   // the chat's memory as the device gives it to this head (chat_binding.h)
    TXB_OK(tx::budgetFor(b.headKey(), tx::Profile::Full, hb));
    b.arenaBytes = tx::arenaBytesFor(hb);
  }
  void talk(int answers) {
    for (int i = 0; i < answers; ++i) {
      b.model.push(sp::say("Answer " + std::to_string(i) + " " + std::string(2990, 'w')));
      b.advance(60);
      plain::TurnOutcome out;
      TXB_OK(b.owner("Tell me more, part " + std::to_string(i), out));
    }
  }
};

enum class Doc { Prose, Rows };

void readsToTheEnd(const Head& h, Doc kind, size_t bytes, int before) {
  Chat c(h);
  const std::string doc = kind == Doc::Prose ? prose(bytes) : shortRows(bytes);
  const std::string name = kind == Doc::Prose ? "contract.txt" : "table.csv";
  c.io.put("inbox", name, doc);
  c.talk(before);
  const size_t asked = c.b.model.requests().size(), summaries = c.b.summarizer.requests().size();
  c.b.model.respondWith(reader("inbox/" + name, c.r));
  c.b.advance(60);
  plain::TurnOutcome out;
  const tx::Status st = c.b.owner("Read it", out);
  size_t largest = 0, all = 0;
  for (size_t i = asked; i < c.b.model.requests().size(); ++i) {
    const size_t n = c.b.model.requests()[i].body.size();
    largest = std::max(largest, n), all += n;
  }
  char what[400];
  std::snprintf(what, sizeof what, "%s, %s of %zu B, after %d answers: %zu pages, %zu requests of %zu B in all (%zu new), largest %zu B, %zu summaries: '%.60s' [%.120s]",
                h.name, name.c_str(), bytes, before, c.r.pages, c.b.model.requests().size() - asked, all, c.r.fresh, largest,
                c.b.summarizer.requests().size() - summaries, out.text.c_str(), out.statusText.c_str());
  std::printf("  %s\n", what);
  TEST_ASSERT_TRUE_MESSAGE(st.ok(), what);
  TEST_ASSERT_EQUAL_STRING_MESSAGE("HEAVY.", out.text.c_str(), what);
  TEST_ASSERT_TRUE_MESSAGE(c.r.lastPageInAnswer, what);
  TEST_ASSERT_TRUE_MESSAGE(c.r.assembled == doc, what);                                          // next_offset is exact
  TEST_ASSERT_TRUE_MESSAGE(!c.r.retried && !c.r.twice, what);                                          // no page twice
  TEST_ASSERT_EQUAL_MESSAGE((int)c.r.pages + 1, (int)(c.b.model.requests().size() - asked), what);   // and no request twice
  TEST_ASSERT_TRUE_MESSAGE(largest <= h.cap, what);
  TEST_ASSERT_TRUE_MESSAGE(c.b.summarizer.requests().size() - summaries <= 1, what);
  TEST_ASSERT_TRUE_MESSAGE(wholePages(c.b.model.last().view) >= 1, what);
  // Nothing of the conversation was left out for it: what is not there word for word stands in the one summary.
  TEST_ASSERT_EQUAL_MESSAGE(0, (int)c.b.engine->omittedThru(), what);
  size_t whole = 0;
  for (int i = 0; i < before; ++i) whole += c.b.model.last().body.find("Answer " + std::to_string(i) + " www") != std::string::npos;
  TEST_ASSERT_TRUE_MESSAGE(whole == (size_t)before || (whole >= 2 && c.b.summarizer.requests().size() > summaries), (std::to_string(whole) + " answers whole, " + what).c_str());
}

void test_a_long_document_in_a_fresh_chat() {
  for (const Head& h : kHeads)
    for (size_t kb : {100, 500})
      for (Doc d : {Doc::Prose, Doc::Rows}) readsToTheEnd(h, d, kb * 1000, 0);
}
void test_a_long_document_after_twelve_long_answers() {
  for (const Head& h : kHeads)
    for (size_t kb : {100, 500})
      for (Doc d : {Doc::Prose, Doc::Rows}) readsToTheEnd(h, d, kb * 1000, 12);
}

// The heads have the body caps the cases above are for, and a page is a quarter of them or read_file's own.
void test_a_page_is_at_most_a_quarter_of_the_heads_body() {
  for (const Head& h : kHeads) {
    Chat c(h);
    tx::HeadBudget b;
    TXB_OK(tx::budgetFor(c.b.headKey(), tx::Profile::Full, b));
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(h.cap, b.bodyCap, h.name);
    c.io.put("inbox", "contract.txt", prose(100000));
    c.b.model.respondWith(reader("inbox/contract.txt", c.r));
    plain::TurnOutcome out;
    TXB_OK(c.b.owner("Read it", out));
    const size_t page = *std::next(c.r.offsets.begin());   // where the second page starts
    TEST_ASSERT_TRUE_MESSAGE(page <= h.cap / 4, h.name);
    TEST_ASSERT_TRUE_MESSAGE(page > std::min<size_t>(h.cap / 4, 32768) - 200, h.name);   // and not smaller than it must be
  }
}

// Several pages asked for at once, in one round, more than the body holds: together they are at most half of it, so that
// each goes out whole beside the rest (none is called read before the model saw it), and reading goes on where the last one
// ended. Then two such rounds, which do not fit together: the earlier round's are shortened, oldest first and no further than
// needed, and each short form names the file and the place in it.
void test_pages_asked_for_together_never_end_the_turn() {
  for (const Head& h : kHeads) {
    Chat c(h);
    c.io.put("inbox", "contract.txt", prose(900000));
    const auto twelve = [](size_t from) {
      std::vector<sp::Call> out;
      for (size_t i = 0; i < 12; ++i)
        out.push_back(sp::Call{"read_file", "{\"path\":\"inbox/contract.txt\",\"offset\":" + std::to_string(from + i * 33000) + "}", ""});
      return out;
    };
    c.b.model.push(sp::calls(twelve(0)));
    c.b.model.push(sp::calls(twelve(400000)));
    c.b.model.push(sp::say("HEAVY."));
    plain::TurnOutcome out;
    TXB_OK(c.b.owner("Read it", out));
    TEST_ASSERT_EQUAL_STRING_MESSAGE("HEAVY.", out.text.c_str(), (std::string(h.name) + ": " + out.statusText).c_str());
    TEST_ASSERT_EQUAL_MESSAGE(3, (int)c.b.model.requests().size(), h.name);
    size_t stubs[3] = {};
    for (size_t r = 1; r < 3; ++r) {
      const auto& q = c.b.model.requests()[r];
      TEST_ASSERT_TRUE_MESSAGE(q.body.size() <= h.cap, (std::string(h.name) + ": " + std::to_string(q.body.size())).c_str());
      for (const auto& m : q.view.messages)
        for (const auto& k : m.blocks)
          if (k.kind == sp::BlockKind::ToolResult && k.text.find("[stub ") != std::string::npos) {
            ++stubs[r];
            TEST_ASSERT_TRUE_MESSAGE(k.text.find("inbox/contract.txt") != std::string::npos, k.text.c_str());
            TEST_ASSERT_TRUE_MESSAGE(k.text.find("offset") != std::string::npos, k.text.c_str());
          }
      TEST_ASSERT_EQUAL_MESSAGE(12 * (int)r - (int)stubs[r], (int)wholePages(q.view), h.name);
    }
    std::printf("  %s: two rounds of twelve pages, %zu and %zu B, %zu shortened\n", h.name, c.b.model.requests()[1].body.size(),
                c.b.model.requests()[2].body.size(), stubs[2]);
    TEST_ASSERT_EQUAL_MESSAGE(0, (int)stubs[1], h.name);   // nothing the model had not seen
    TEST_ASSERT_TRUE_MESSAGE(stubs[2] >= 1 && stubs[2] < 12, h.name);
  }
}

// The power goes while the twelfth page is read: the turn goes on after the start, its eleven pages still count as its own, and
// the reading ends as it would have.
void test_a_long_document_survives_a_power_cut() {
  for (const Head& h : kHeads) {
    Chat c(h);
    const std::string doc = prose(500000);
    c.io.put("inbox", "contract.txt", doc);
    c.b.model.respondWith(reader("inbox/contract.txt", c.r));
    c.b.killAtDispatch = 11;
    plain::TurnOutcome out;
    (void)c.b.owner("Read it", out);
    TEST_ASSERT_TRUE_MESSAGE(c.b.killed, h.name);
    TXB_OK(c.b.restartAfterCut());
    std::string said;
    for (const auto& m : c.b.sent) said += m.text + "|";
    std::printf("  %s, cut at the twelfth page: %zu pages, said '%.160s'\n", h.name, c.r.pages, said.c_str());
    TEST_ASSERT_TRUE_MESSAGE(said.find("HEAVY.") != std::string::npos, (std::string(h.name) + ": " + said).c_str());
    TEST_ASSERT_TRUE_MESSAGE(c.r.lastPageInAnswer && c.r.assembled == doc, h.name);
    for (const auto& q : c.b.model.requests()) TEST_ASSERT_TRUE_MESSAGE(q.body.size() <= h.cap, h.name);
  }
}

// What an everyday message costs over Cumulo is what it did (ruling 750): an ordinary long chat, with pages of a small
// file, photos and several summaries, sends the same requests byte for byte whether one request may hold 85,000 B, as
// before this lane, or what the model takes. The printed sum lets the same chat be compared with an earlier build's.
struct Ordinary {
  std::vector<std::string> bodies;
  size_t summaries = 0;
};
Ordinary ordinaryChat(const Head& h, uint32_t limit) {
  Chat c(h);
  c.b.bodyCapLimit = limit;
  c.io.put("notes", "plan.md", prose(6000));
  size_t before = 0;
  for (int i = 0; i < 60; ++i) {
    std::vector<tx::Part> parts;
    if (i % 9 == 4) {
      const std::string ref = "pa1b2c3" + std::to_string(10 + i);
      c.b.photoStore[ref] = "\xFF\xD8\xFF\xE0" + std::string(90000, char('a' + i % 20));
      parts.push_back(tx::Part{tx::PartKind::Image, ref, "image/jpeg", (uint32_t)c.b.photoStore[ref].size()});
    }
    bool reads = i % 5 == 2;
    c.b.model.respondWith([&, i](const sp::Recorded& q, size_t) {
      size_t size = q.body.size();   // a photo is billed by its pixels, not by its base64
      for (size_t at = q.body.find("base64"); at != std::string::npos; at = q.body.find("base64", at + 6)) size -= 114000;
      const size_t kept = std::min(before, size);
      before = size;
      if (reads) return reads = false, counted(sp::call("read_file", "{\"path\":\"notes/plan.md\",\"offset\":" + std::to_string(i) + "}"), size, kept);
      return counted(sp::say("Answer " + std::to_string(i) + " " + std::string(400 + i * 37 % 2600, 'w')), size, kept);
    });
    c.b.advance(i % 7 == 6 ? 9000 : 90);
    plain::TurnOutcome out;
    TXB_OK(c.b.owner("Question " + std::to_string(i) + " " + std::string(40 + i * 13 % 500, 'q'), out, parts));
  }
  Ordinary o;
  for (const auto& r : c.b.model.requests()) o.bodies.push_back(r.body);
  for (const auto& r : c.b.summarizer.requests()) o.bodies.push_back(r.body), ++o.summaries;
  return o;
}
void test_an_ordinary_long_chat_over_cumulo_sends_the_same_requests() {
  for (const Head& h : {kHeads[0], kHeads[1]}) {
    const Ordinary held = ordinaryChat(h, 85000), now = ordinaryChat(h, 0);
    size_t bytes = 0;
    std::string all;
    for (const std::string& s : now.bodies) bytes += s.size(), all += s;
    std::printf("  %s, 60 messages: %zu requests, %zu summaries, %zu B in all, sum %s\n", h.name, now.bodies.size(), now.summaries, bytes, blobHash(all).c_str());
    TEST_ASSERT_TRUE_MESSAGE(now.summaries >= 3, h.name);   // the marks were reached
    TEST_ASSERT_EQUAL_MESSAGE(held.bodies.size(), now.bodies.size(), h.name);
    for (size_t i = 0; i < now.bodies.size(); ++i)
      TEST_ASSERT_TRUE_MESSAGE(held.bodies[i] == now.bodies[i], (std::string(h.name) + ", request " + std::to_string(i)).c_str());
  }
}

}  // namespace

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_a_page_is_at_most_a_quarter_of_the_heads_body);
  RUN_TEST(test_a_long_document_in_a_fresh_chat);
  RUN_TEST(test_a_long_document_after_twelve_long_answers);
  RUN_TEST(test_pages_asked_for_together_never_end_the_turn);
  RUN_TEST(test_a_long_document_survives_a_power_cut);
  RUN_TEST(test_an_ordinary_long_chat_over_cumulo_sends_the_same_requests);
  return UNITY_END();
}
