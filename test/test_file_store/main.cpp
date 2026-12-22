#include <cstdio>
#include <cstring>
#include <unity.h>

#include <string>
#include <vector>

#include "nimbus/orch/blob_store.h"   // BlobHasher - the streamed content hash
#include "nimbus/orch/file_store.h"

using namespace nimbus::orch;

void setUp() {}
void tearDown() {}

static FileEntry mk(const char* proj, const char* name, uint32_t bytes,
                    uint64_t hash = 0x1234) {
  FileEntry e;
  e.project = proj; e.name = name; e.bytes = bytes;
  e.createdAt = 1700000000; e.kind = fileKindForName(name); e.hash = hash;
  return e;
}

// ---- path safety: THE traversal gate ---------------------------------------

static void test_segment_safety_rejects_traversal() {
  TEST_ASSERT_FALSE(FileStore::validSegment("..", 48));
  TEST_ASSERT_FALSE(FileStore::validSegment(".", 48));
  TEST_ASSERT_FALSE(FileStore::validSegment("a/b", 48));
  TEST_ASSERT_FALSE(FileStore::validSegment("a\\b", 48));
  TEST_ASSERT_FALSE(FileStore::validSegment("..evil", 48));      // leading dot
  TEST_ASSERT_FALSE(FileStore::validSegment(".hidden", 48));
  TEST_ASSERT_FALSE(FileStore::validSegment("", 48));
  TEST_ASSERT_FALSE(FileStore::validSegment("a:b", 48));         // FAT quirks
  TEST_ASSERT_FALSE(FileStore::validSegment("a b", 48));         // spaces
  TEST_ASSERT_FALSE(FileStore::validSegment("a\tb", 48));        // tab (format-critical)
  TEST_ASSERT_FALSE(FileStore::validSegment("a\nb", 48));
  TEST_ASSERT_FALSE(FileStore::validSegment("caf\xC3\xA9", 48)); // non-ASCII
  TEST_ASSERT_FALSE(FileStore::validSegment("aaaaaaaaaaaaaaaaa", 16));  // too long
  TEST_ASSERT_TRUE(FileStore::validSegment("report-2026_v1.pdf", 48));
  TEST_ASSERT_TRUE(FileStore::validSegment("trading", 24));
}

static void test_relpath_validates_both_segments() {
  FileStore s;
  TEST_ASSERT_EQUAL_STRING("proj/a.md", s.relPath("proj", "a.md").c_str());
  TEST_ASSERT_TRUE(s.relPath("..", "a.md").empty());
  TEST_ASSERT_TRUE(s.relPath("proj", "../etc").empty());
}

// ---- kinds -------------------------------------------------------------------

static void test_kind_inference() {
  TEST_ASSERT_EQUAL(int(FileKind::Doc),   int(fileKindForName("report.PDF")));
  TEST_ASSERT_EQUAL(int(FileKind::Doc),   int(fileKindForName("notes.md")));
  TEST_ASSERT_EQUAL(int(FileKind::Image), int(fileKindForName("chart.png")));
  TEST_ASSERT_EQUAL(int(FileKind::Audio), int(fileKindForName("memo.ogg")));
  TEST_ASSERT_EQUAL(int(FileKind::Data),  int(fileKindForName("blob.bin")));
  TEST_ASSERT_EQUAL(int(FileKind::Data),  int(fileKindForName("noext")));
  TEST_ASSERT_EQUAL_STRING("image", fileKindName(FileKind::Image));
}

// ---- add / quota / durability ------------------------------------------------

static void test_add_find_replace_remove() {
  FileStore s;
  std::string err;
  TEST_ASSERT_TRUE(s.add(mk("proj", "a.md", 100), err));
  TEST_ASSERT_TRUE(s.add(mk("proj", "b.md", 200), err));
  TEST_ASSERT_EQUAL(2, int(s.count()));
  TEST_ASSERT_EQUAL(300, int(s.totalBytes()));

  const FileEntry* e = s.find("proj", "a.md");
  TEST_ASSERT_NOT_NULL(e);
  TEST_ASSERT_EQUAL(100, int(e->bytes));

  // Replace same project+name: entry count stays, bytes update.
  TEST_ASSERT_TRUE(s.add(mk("proj", "a.md", 150, 0x9999), err));
  TEST_ASSERT_EQUAL(2, int(s.count()));
  TEST_ASSERT_EQUAL(350, int(s.totalBytes()));
  TEST_ASSERT_EQUAL_UINT64(0x9999, s.find("proj", "a.md")->hash);

  TEST_ASSERT_TRUE(s.remove("proj", "a.md"));
  TEST_ASSERT_FALSE(s.remove("proj", "a.md"));   // already gone
  TEST_ASSERT_EQUAL(1, int(s.count()));
}

static void test_quotas_refuse_never_evict() {
  FileStore::Limits lim;
  lim.maxEntries = 2; lim.maxFileBytes = 1000; lim.maxTotalBytes = 1500;
  FileStore s(lim);
  std::string err;
  TEST_ASSERT_TRUE(s.add(mk("p", "a.bin", 900), err));
  // Per-file cap.
  TEST_ASSERT_FALSE(s.add(mk("p", "big.bin", 1001), err));
  TEST_ASSERT_EQUAL_STRING("file too large", err.c_str());
  // Total cap: 900 + 700 > 1500.
  TEST_ASSERT_FALSE(s.add(mk("p", "b.bin", 700), err));
  TEST_ASSERT_TRUE(err.find("full") != std::string::npos);
  TEST_ASSERT_TRUE(s.add(mk("p", "b.bin", 500), err));
  // Entry cap.
  TEST_ASSERT_FALSE(s.add(mk("p", "c.bin", 10), err));
  TEST_ASSERT_TRUE(err.find("too many") != std::string::npos);
  // Replacement is allowed at the entry cap (same name) and re-budgets bytes.
  TEST_ASSERT_TRUE(s.add(mk("p", "a.bin", 950), err));
  TEST_ASSERT_EQUAL(2, int(s.count()));
  // Nothing was silently evicted at any point.
  TEST_ASSERT_NOT_NULL(s.find("p", "b.bin"));
}

static void test_would_exceed_precheck_for_streaming() {
  FileStore::Limits lim;
  lim.maxFileBytes = 1000; lim.maxTotalBytes = 1500; lim.maxEntries = 8;
  FileStore s(lim);
  std::string err;
  TEST_ASSERT_TRUE(s.add(mk("p", "a.bin", 900), err));
  TEST_ASSERT_TRUE(s.wouldExceed("p", "new.bin", 700, err));      // total would blow
  TEST_ASSERT_FALSE(s.wouldExceed("p", "new.bin", 500, err));     // fits
  TEST_ASSERT_FALSE(s.wouldExceed("p", "a.bin", 1000, err));      // replacing a.bin frees 900
  TEST_ASSERT_TRUE(s.wouldExceed("p", "../x", 10, err));          // safety in the precheck too
}

// ---- provider file_id cache ----------------------------------------------------

static void test_provider_id_cache() {
  FileStore s;
  std::string err;
  TEST_ASSERT_TRUE(s.add(mk("p", "r.pdf", 100), err));
  TEST_ASSERT_FALSE(s.setProviderId("p", "nope.pdf", "anthropic", "file_x"));
  TEST_ASSERT_TRUE(s.setProviderId("p", "r.pdf", "anthropic", "file_abc123"));
  TEST_ASSERT_EQUAL_STRING("file_abc123", s.find("p", "r.pdf")->providerFileId.c_str());
  // Replacing the entry (new content) resets the cache - a stale file_id must not
  // survive a content change.
  TEST_ASSERT_TRUE(s.add(mk("p", "r.pdf", 120, 0xBEEF), err));
  TEST_ASSERT_EQUAL_STRING("", s.find("p", "r.pdf")->providerFileId.c_str());
}

// ---- persistence ----------------------------------------------------------------

static void test_dump_load_roundtrip() {
  FileStore s;
  std::string err;
  FileEntry a = mk("trading", "q3-report.pdf", 4096, 0xDEADBEEF12345678ull);
  a.providerTag = "anthropic"; a.providerFileId = "file_xyz";
  TEST_ASSERT_TRUE(s.add(a, err));
  TEST_ASSERT_TRUE(s.add(mk("notes", "todo.md", 88), err));

  FileStore s2;
  TEST_ASSERT_TRUE(s2.load(s.dump()));
  TEST_ASSERT_EQUAL(2, int(s2.count()));
  const FileEntry* e = s2.find("trading", "q3-report.pdf");
  TEST_ASSERT_NOT_NULL(e);
  TEST_ASSERT_EQUAL(4096, int(e->bytes));
  TEST_ASSERT_EQUAL_UINT64(0xDEADBEEF12345678ull, e->hash);
  TEST_ASSERT_EQUAL_STRING("anthropic", e->providerTag.c_str());
  TEST_ASSERT_EQUAL_STRING("file_xyz", e->providerFileId.c_str());
  TEST_ASSERT_EQUAL(int(FileKind::Doc), int(e->kind));
}

static void test_load_tolerates_garbage_and_revalidates() {
  FileStore s2;
  // Wrong header -> refuse outright.
  TEST_ASSERT_FALSE(s2.load("NOTFILES\nx"));
  // Good header, one good line, one malformed, one traversal smuggle.
  std::string blob = "FILESv1\n";
  blob += "p\tok.md\t10\t0\t0\t0000000000000001\t\t\n";
  blob += "broken line no tabs\n";
  blob += "..\tevil.md\t10\t0\t0\t0000000000000002\t\t\n";   // re-validated on load
  TEST_ASSERT_TRUE(s2.load(blob));
  TEST_ASSERT_EQUAL(1, int(s2.count()));
  TEST_ASSERT_NOT_NULL(s2.find("p", "ok.md"));
}

static void test_list_and_projects() {
  FileStore s;
  std::string err;
  TEST_ASSERT_TRUE(s.add(mk("b-proj", "x.md", 1), err));
  TEST_ASSERT_TRUE(s.add(mk("a-proj", "y.md", 1), err));
  TEST_ASSERT_TRUE(s.add(mk("a-proj", "z.md", 1), err));
  TEST_ASSERT_EQUAL(3, int(s.list().size()));
  TEST_ASSERT_EQUAL(2, int(s.list("a-proj").size()));
  auto p = s.projects();
  TEST_ASSERT_EQUAL(2, int(p.size()));
  TEST_ASSERT_EQUAL_STRING("a-proj", p[0].c_str());   // sorted
}

// ---- v3.7.0 per-principal artifact boundary -----------------------------------
static void test_owner_boundary_read_and_overwrite() {
  FileStore st;
  std::string err;
  FileEntry mine;  mine.project = "notes"; mine.name = "plan.md";
  mine.owner = "chat:alice"; mine.bytes = 10;
  TEST_ASSERT_TRUE(st.add(mine, err));
  FileEntry ownerFile; ownerFile.project = "notes"; ownerFile.name = "secret.md";
  ownerFile.owner = nimbus::orch::kOwnerNs; ownerFile.bytes = 10;
  TEST_ASSERT_TRUE(st.add(ownerFile, err));

  TEST_ASSERT_TRUE(st.ownedBy(*st.find("notes", "plan.md"), "chat:alice", false));
  TEST_ASSERT_FALSE(st.ownedBy(*st.find("notes", "secret.md"), "chat:alice", false));
  TEST_ASSERT_TRUE(st.ownedBy(*st.find("notes", "secret.md"), nimbus::orch::kOwnerNs, true));

  // A legacy row (no owner recorded) belongs to the device owner, not to all.
  FileEntry legacy; legacy.project = "old"; legacy.name = "a.txt"; legacy.bytes = 1;
  TEST_ASSERT_TRUE(st.add(legacy, err));
  TEST_ASSERT_FALSE(st.ownedBy(*st.find("old", "a.txt"), "chat:alice", false));
  TEST_ASSERT_TRUE(st.ownedBy(*st.find("old", "a.txt"), "chat:alice", true));

  // The destroy-by-replace hazard: (project,name) is the identity and add()
  // REPLACES, so a write onto someone else's path must be refused BEFORE it
  // reaches the filesystem.
  TEST_ASSERT_FALSE(st.writeAllowed("notes", "secret.md", "chat:alice", false));
  TEST_ASSERT_TRUE(st.writeAllowed("notes", "plan.md", "chat:alice", false));
  TEST_ASSERT_TRUE(st.writeAllowed("notes", "brand-new.md", "chat:alice", false));
  TEST_ASSERT_TRUE(st.writeAllowed("notes", "secret.md", nimbus::orch::kOwnerNs, true));
}

static void test_index_owner_field_roundtrip_and_legacy_load() {
  FileStore st;
  std::string err;
  FileEntry e; e.project = "p"; e.name = "n.txt"; e.bytes = 5;
  e.owner = "chat:bob"; e.providerTag = "openai"; e.providerFileId = "file_9";
  TEST_ASSERT_TRUE(st.add(e, err));
  FileStore back;
  TEST_ASSERT_TRUE(back.load(st.dump()));
  TEST_ASSERT_EQUAL_STRING("chat:bob", back.find("p", "n.txt")->owner.c_str());
  TEST_ASSERT_EQUAL_STRING("file_9", back.find("p", "n.txt")->providerFileId.c_str());

  // A PRE-v3.7 index (eight fields) still loads with every real column intact -
  // the migration must never trigger the rebuild-by-scan that erases createdAt,
  // hashes and provider ids.
  const std::string legacy =
      "FILESv1\nq\tm.txt\t42\t1700000000\t0\t00000000000000ff\tanthropic\tfile_1\n";
  FileStore old;
  TEST_ASSERT_TRUE(old.load(legacy));
  const FileEntry* le = old.find("q", "m.txt");
  TEST_ASSERT_NOT_NULL(le);
  TEST_ASSERT_EQUAL_UINT32(42, le->bytes);
  TEST_ASSERT_EQUAL_UINT32(1700000000, le->createdAt);
  TEST_ASSERT_EQUAL_STRING("file_1", le->providerFileId.c_str());
  TEST_ASSERT_TRUE(le->owner.empty());
}

// v3.7.0 sharing: read-only, per-artifact, owner-granted - and it must survive
// the index round-trip without a new column (rollback safety).
static void test_sharing_is_read_only_and_survives_roundtrip() {
  FileStore st;
  std::string err;
  FileEntry doc; doc.project = "docs"; doc.name = "menu.md";
  doc.owner = "chat:alice"; doc.bytes = 100; doc.shared = true;
  TEST_ASSERT_TRUE(st.add(doc, err));

  // Bob can READ a shared file he does not own...
  TEST_ASSERT_TRUE(st.readableBy(*st.find("docs", "menu.md"), "chat:bob", false));
  // ...but never WRITE it: sharing grants no authority to replace or delete.
  TEST_ASSERT_FALSE(st.writeAllowed("docs", "menu.md", "chat:bob", false));
  TEST_ASSERT_TRUE(st.writeAllowed("docs", "menu.md", "chat:alice", false));
  TEST_ASSERT_TRUE(st.writeAllowed("docs", "menu.md", "anyone", true));   // admin

  // An UNshared file stays invisible to everyone but its owner and admins.
  FileEntry priv; priv.project = "docs"; priv.name = "private.md";
  priv.owner = "chat:alice"; priv.bytes = 10;
  TEST_ASSERT_TRUE(st.add(priv, err));
  TEST_ASSERT_FALSE(st.readableBy(*st.find("docs", "private.md"), "chat:bob", false));

  // Round-trip: the shared flag rides the owner field, and a reload preserves
  // BOTH the owner and the flag.
  FileStore back;
  TEST_ASSERT_TRUE(back.load(st.dump()));
  TEST_ASSERT_TRUE(back.find("docs", "menu.md")->shared);
  TEST_ASSERT_EQUAL_STRING("chat:alice", back.find("docs", "menu.md")->owner.c_str());
  TEST_ASSERT_FALSE(back.find("docs", "private.md")->shared);
  TEST_ASSERT_EQUAL_STRING("chat:alice", back.find("docs", "private.md")->owner.c_str());
}

// Lane E2-REP4: a fetched file's outside mark survives the index round trip as a tenth field written
// only when set (other rows keep their bytes) and keeps the owner and shared fields; a row written
// before the mark existed loads unmarked. (The image before reads nine fields and drops the tenth.)
static void test_a_fetched_files_outside_mark_survives_the_index() {
  FileStore st;
  std::string err;
  FileEntry got; got.project = "recipes"; got.name = "page.html";
  got.owner = "chat:alice"; got.bytes = 900; got.outside = true; got.shared = true;
  TEST_ASSERT_TRUE(st.add(got, err));
  FileEntry own; own.project = "recipes"; own.name = "mine.md"; own.owner = "chat:alice"; own.bytes = 9;
  TEST_ASSERT_TRUE(st.add(own, err));
  const std::string dump = st.dump();
  TEST_ASSERT_TRUE(dump.find("chat:alice|shared\toutside\n") != std::string::npos);
  TEST_ASSERT_TRUE(dump.find("mine.md\t9\t") != std::string::npos);
  FileStore back;
  TEST_ASSERT_TRUE(back.load(dump));
  TEST_ASSERT_TRUE(back.find("recipes", "page.html")->outside);
  TEST_ASSERT_TRUE(back.find("recipes", "page.html")->shared);
  TEST_ASSERT_EQUAL_STRING("chat:alice", back.find("recipes", "page.html")->owner.c_str());
  TEST_ASSERT_FALSE(back.find("recipes", "mine.md")->outside);
  // A nine-field row (written before the mark existed) loads unmarked.
  std::string old = dump;
  old.erase(old.find("\toutside"), 8);
  FileStore prior;
  TEST_ASSERT_TRUE(prior.load(old));
  TEST_ASSERT_FALSE(prior.find("recipes", "page.html")->outside);
  TEST_ASSERT_TRUE(prior.find("recipes", "page.html")->shared);
  // A later write of the same path replaces the entry: the mark goes with it.
  FileEntry rewrite = own; rewrite.name = "page.html";
  TEST_ASSERT_TRUE(st.add(rewrite, err));
  TEST_ASSERT_FALSE(st.find("recipes", "page.html")->outside);
}

static void test_bytes_are_counted_per_namespace() {
  FileStore st;
  std::string err;
  FileEntry a; a.project = "p"; a.name = "a"; a.owner = "chat:alice"; a.bytes = 1000;
  FileEntry b; b.project = "p"; b.name = "b"; b.owner = "chat:bob";   b.bytes = 250;
  FileEntry c; c.project = "p"; c.name = "c"; c.owner = "chat:alice"; c.bytes = 500;
  st.add(a, err); st.add(b, err); st.add(c, err);
  TEST_ASSERT_EQUAL_UINT32(1500, st.bytesFor("chat:alice"));
  TEST_ASSERT_EQUAL_UINT32(250, st.bytesFor("chat:bob"));
  // A legacy row (no owner) counts against the device owner.
  FileEntry old; old.project = "p"; old.name = "old"; old.bytes = 7;
  st.add(old, err);
  TEST_ASSERT_EQUAL_UINT32(7, st.bytesFor(nimbus::orch::kOwnerNs));
}

// v4.1 provider file capture - the binary register seam. A mocked "fetch"
// (a byte buffer standing in for GET /v1/files/<id>/content, WITH embedded NUL
// and high bytes so it is genuinely binary) streams in chunks to a sink using
// BYTE LENGTHS (a C-string path would truncate at the first NUL), accumulating
// the same BlobHasher the device's finishWrite uses, then registers a FileEntry.
// This exercises the real portable primitives the device seam relies on
// (BlobHasher + fileKindForName + FileStore.add + dump/load), and proves the
// pipeline is binary-safe end to end.
static void test_binary_fetch_write_and_register() {
  // A minimal fake PDF payload: magic, then a NUL, a 0xFF, and more bytes.
  std::string src = "%PDF-1.4\n";
  src.push_back('\x00');
  src.push_back('\xFF');
  src += "1 0 obj<<>>endobj\n";
  src.push_back('\x00');
  src += "%%EOF\n";
  const size_t srcLen = src.size();
  TEST_ASSERT_TRUE(srcLen > strlen(src.c_str()));   // sanity: a NUL is really embedded

  // Mock the fetch: hand out the payload in 3 uneven chunks (one splits a NUL run).
  std::vector<std::string> chunks = {src.substr(0, 5), src.substr(5, 8), src.substr(13)};

  // The "SD write": append each chunk by LENGTH (binary-safe) + hash it, exactly
  // as files::writeChunk does (f.write(data,len) + hasher.update(data,len)).
  std::string sink;
  BlobHasher hasher;
  size_t written = 0;
  for (const auto& c : chunks) {
    sink.append(c.data(), c.size());
    hasher.update(reinterpret_cast<const uint8_t*>(c.data()), c.size());
    written += c.size();
  }

  // Binary-safe: every byte survived, including the NULs.
  TEST_ASSERT_EQUAL(srcLen, written);
  TEST_ASSERT_EQUAL(srcLen, sink.size());
  TEST_ASSERT_EQUAL(0, memcmp(sink.data(), src.data(), srcLen));
  // Streaming hash == whole-blob hash over the same bytes.
  TEST_ASSERT_EQUAL_STRING(blobHash(src).c_str(), hasher.hex().c_str());

  // Register it - the finishWrite build path (owner/project/name/bytes/kind/hash).
  FileStore store;
  FileEntry e;
  e.owner = "chat:42";
  e.project = "reports";
  e.name = "report.pdf";
  e.bytes = (uint32_t)written;
  e.createdAt = 1700000000;
  e.kind = fileKindForName(e.name);
  e.hash = strtoull(hasher.hex().c_str(), nullptr, 16);
  std::string err;
  TEST_ASSERT_TRUE_MESSAGE(store.add(e, err), err.c_str());

  // A PDF classifies as a document; files.list/files.send see it via the index.
  const FileEntry* got = store.find("reports", "report.pdf");
  TEST_ASSERT_NOT_NULL(got);
  TEST_ASSERT_EQUAL((int)FileKind::Doc, (int)got->kind);
  TEST_ASSERT_EQUAL(srcLen, got->bytes);
  TEST_ASSERT_TRUE(got->hash != 0);
  TEST_ASSERT_EQUAL_STRING("chat:42", got->owner.c_str());

  // Index persistence round-trips the binary entry (bytes/hash/kind/owner).
  FileStore reloaded;
  TEST_ASSERT_TRUE(reloaded.load(store.dump()));
  const FileEntry* r = reloaded.find("reports", "report.pdf");
  TEST_ASSERT_NOT_NULL(r);
  TEST_ASSERT_EQUAL(srcLen, r->bytes);
  TEST_ASSERT_EQUAL(e.hash, r->hash);
  TEST_ASSERT_EQUAL((int)FileKind::Doc, (int)r->kind);
}

static std::string slurp(const char* path) {
  FILE* f = std::fopen(path, "rb");
  TEST_ASSERT_NOT_NULL_MESSAGE(f, path);
  std::string out;
  char buf[4096];
  size_t n;
  while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) out.append(buf, n);
  std::fclose(f);
  return out;
}

// E2-FIX611: device.status told 2,212,495,360 bytes free for a card with 15.1 billion. The figures are whole on every
// card size, and never below zero.
static void test_status_figures_are_whole() {
  using FS = FileStore;
  const uint64_t GB = 1024ull * 1024 * 1024;
  for (const uint64_t card : {1 * GB, 4 * GB, 5 * GB, 16 * GB, 64 * GB, 1024 * GB}) {
    FS s;
    FS::Limits lim;
    lim.maxTotalBytes = FS::quotaForCard(card);
    lim.maxFileBytes = card;
    s.setLimits(lim);
    std::string err;
    FileEntry e;
    e.project = "a";
    for (const char* name : {"one", "two"}) {   // two files whose sum passes 32 bits where the card has the room
      e.name = name;
      e.bytes = (uint32_t)std::min<uint64_t>(3 * GB, lim.maxTotalBytes / 4);
      TEST_ASSERT_TRUE_MESSAGE(s.add(e, err), err.c_str());
    }
    const uint64_t used = 2 * std::min<uint64_t>(3 * GB, lim.maxTotalBytes / 4);
    TEST_ASSERT_EQUAL_UINT64(used, s.totalBytes());
    TEST_ASSERT_EQUAL_UINT64(lim.maxTotalBytes - used, s.freeBytes());
    lim.maxTotalBytes = used - 1;   // a smaller card in the slot than the index was made on
    s.setLimits(lim);
    TEST_ASSERT_EQUAL_UINT64(0, s.freeBytes());
  }
  // device.status takes them whole: the device's getter hands out 64 bits (a reference: the caller's too), from the
  // store's own figure, and the text cuts neither.
  const std::string dev = slurp("src/agent/files_subsystem.cpp"), status = slurp("src/main.cpp");
  TEST_ASSERT_TRUE(dev.find("void stats(bool& present, uint32_t& count, uint64_t& bytes, uint64_t& freeBytes) {") !=
                   std::string::npos);
  TEST_ASSERT_TRUE(dev.find("freeBytes = g_store.freeBytes();") != std::string::npos);
  TEST_ASSERT_TRUE(status.find("s += \",\\\"bytes\\\":\"; s += String(fb);") != std::string::npos);
  TEST_ASSERT_TRUE(status.find("s += \",\\\"freeBytes\\\":\"; s += String(ffree);") != std::string::npos);
}

// CUM-7: SD quota = card - 512 MB reserve; cards < 1 GB are unsupported.
static void test_sd_quota_and_supported_card() {
  using FS = nimbus::orch::FileStore;
  const uint64_t MB = 1024ull * 1024, GB = 1024 * MB;
  // Unsupported below 1 GB (quota 0), supported at/above.
  TEST_ASSERT_FALSE(FS::sdCardSupported(512 * MB));
  TEST_ASSERT_FALSE(FS::sdCardSupported(1 * GB - 1));
  TEST_ASSERT_TRUE(FS::sdCardSupported(1 * GB));
  TEST_ASSERT_EQUAL_UINT64(0, FS::quotaForCard(512 * MB));   // unsupported -> 0
  // 1 GB card: quota = 1 GB - 512 MB reserve = 512 MB.
  TEST_ASSERT_EQUAL_UINT64(512 * MB, FS::quotaForCard(1 * GB));
  // 16 GB card: quota = 16 GB - 512 MB.
  TEST_ASSERT_EQUAL_UINT64(16 * GB - 512 * MB, FS::quotaForCard(16 * GB));
  // A supported card exactly at the reserve boundary never underflows.
  TEST_ASSERT_EQUAL_UINT64(0, FS::quotaForCard(0));

  // A store limited to the unsupported-card quota (0) refuses a real save.
  FS::Limits lim; lim.maxTotalBytes = 0;
  FS store(lim);
  std::string err;
  TEST_ASSERT_TRUE(store.wouldExceed("p", "f", 100, err));  // any real add refused
}

// RB-REC1 (owner ruling 41): no file name is reserved for one use case. A table a person
// keeps is an ordinary file in any project, a food log, an expenses log and a training log
// alike: a member may create one under any free name, and only ownership refuses a write
// (an existing file of the owner's is refused to the member in any letter case).
void test_no_name_is_reserved_for_one_use_case() {
  const char* tables[][2] = {{"food", "food-log.csv"}, {"money", "expenses.csv"}, {"gym", "training.csv"}};
  for (const auto& t : tables) {
    FileStore st;
    TEST_ASSERT_TRUE_MESSAGE(st.writeAllowed(t[0], t[1], "chat:42", false), t[1]);
    TEST_ASSERT_TRUE_MESSAGE(st.writeAllowed(t[0], t[1], nimbus::orch::kOwnerNs, true), t[1]);
    FileEntry own;
    own.project = t[0];
    own.name = t[1];
    own.bytes = 1;
    own.owner = nimbus::orch::kOwnerNs;
    std::string err;
    TEST_ASSERT_TRUE(st.add(own, err));
    std::string upper = t[1];
    for (char& c : upper) c = (c >= 'a' && c <= 'z') ? char(c - 'a' + 'A') : c;
    TEST_ASSERT_FALSE_MESSAGE(st.writeAllowed(t[0], t[1], "chat:42", false), t[1]);
    TEST_ASSERT_FALSE_MESSAGE(st.writeAllowed(t[0], upper, "chat:42", false), upper.c_str());
    TEST_ASSERT_TRUE_MESSAGE(st.writeAllowed(t[0], t[1], nimbus::orch::kOwnerNs, true), t[1]);
  }
}

// CUM-836: the card's FAT is case-blind, so the INDEX must resolve identity the
// same way. A member writing "SECRET.MD" used to be a brand-new file to the
// case-sensitive index while the card then wrote the owner's "secret.md".
void test_identity_is_case_blind_like_fat() {
  FileStore st;
  std::string err;
  FileEntry e; e.project = "notes"; e.name = "secret.md";
  e.owner = nimbus::orch::kOwnerNs; e.bytes = 5;
  TEST_ASSERT_TRUE(st.add(e, err));

  // The owner's file is FOUND (and so refused to a member) through ANY case
  // variant of the project and the name - the card opens them all as one file.
  TEST_ASSERT_NOT_NULL(st.find("NOTES", "SECRET.MD"));
  TEST_ASSERT_NOT_NULL(st.find("notes", "Secret.Md"));
  TEST_ASSERT_FALSE(st.writeAllowed("Notes", "SECRET.MD", "chat:alice", false));
  TEST_ASSERT_TRUE(st.writeAllowed("notes", "secret.MD", nimbus::orch::kOwnerNs, true));

  // add() with a case variant REPLACES the one entry (one FAT file, one index
  // row) instead of leaving two rows that disagree about who owns the file.
  FileEntry v = e; v.name = "SECRET.MD"; v.bytes = 9;
  TEST_ASSERT_TRUE(st.add(v, err));
  TEST_ASSERT_EQUAL_UINT32(1, st.count());
  TEST_ASSERT_EQUAL_UINT32(9, st.find("notes", "secret.md")->bytes);

  // remove() and readableBy() resolve case-blind too.
  TEST_ASSERT_TRUE(st.readableBy(*st.find("notes", "SeCrEt.md"), nimbus::orch::kOwnerNs, true));
  TEST_ASSERT_TRUE(st.remove("NOTES", "secret.md"));
  TEST_ASSERT_EQUAL_UINT32(0, st.count());

  // Two entries that differ ONLY by case can never coexist through add() (a
  // case-variant add REPLACES the first match: one FAT file, one index row).
  // A PRE-FIX index can still carry such a pair - load() collapses it; see
  // test_load_collapses_case_variant_rows_to_owner_control below.
  FileEntry a = e, b = e;
  a.name = "plan.md"; b.name = "PLAN.md";
  b.owner = "chat:alice";
  TEST_ASSERT_TRUE(st.add(a, err));
  TEST_ASSERT_TRUE(st.add(b, err));
  TEST_ASSERT_EQUAL_UINT32(1, st.count());
  TEST_ASSERT_EQUAL_STRING("chat:alice", st.find("notes", "plan.MD")->owner.c_str());
}

// CUM-836 follow-up (review finding 2): a pre-fix, case-sensitive index can
// hold TWO rows for one FAT file - the member saved "SECRET.MD" first (their
// row landed first), then the owner's "secret.md" write landed in that same
// physical file and appended the owner's row SECOND. load() must collapse the
// pair to ONE row, and to the row that keeps the DEVICE OWNER in control -
// never to the member's row, or the member keeps readableBy() over the
// physical file that now holds the OWNER's bytes (cross-tenant read), and the
// pair never self-heals (add() replaces only the first match).
void test_load_collapses_case_variant_rows_to_owner_control() {
  // The poisoned order: the MEMBER's row first, the owner's second.
  FileStore st;
  std::string blob = "FILESv1\n";
  blob += "notes\tSECRET.MD\t5\t0\t0\t0000000000000001\t\t\tchat:alice\n";
  blob += "notes\tsecret.md\t9\t0\t0\t0000000000000002\t\t\t\n";
  TEST_ASSERT_TRUE(st.load(blob));
  TEST_ASSERT_EQUAL(1, int(st.count()));                 // one FAT file, one row
  const FileEntry* e = st.find("notes", "secret.md");
  TEST_ASSERT_NOT_NULL(e);
  TEST_ASSERT_EQUAL_UINT32(9, e->bytes);                 // the OWNER's row survived
  TEST_ASSERT_FALSE(st.readableBy(*e, "chat:alice", false));   // member cannot read the owner's file
  TEST_ASSERT_FALSE(st.writeAllowed("notes", "SECRET.MD", "chat:alice", false));
  TEST_ASSERT_TRUE(st.readableBy(*e, nimbus::orch::kOwnerNs, true));
  TEST_ASSERT_TRUE(st.writeAllowed("notes", "secret.md", nimbus::orch::kOwnerNs, true));

  // The typical pre-fix order (owner's row first, the member's variant second)
  // collapses the same way: the owner keeps the file, the member loses the row.
  FileStore st2;
  std::string blob2 = "FILESv1\n";
  blob2 += "notes\tsecret.md\t9\t0\t0\t0000000000000002\t\t\t\n";
  blob2 += "notes\tSECRET.MD\t5\t0\t0\t0000000000000001\t\t\tchat:alice\n";
  TEST_ASSERT_TRUE(st2.load(blob2));
  TEST_ASSERT_EQUAL(1, int(st2.count()));
  const FileEntry* e2 = st2.find("NOTES", "SeCrEt.Md");
  TEST_ASSERT_NOT_NULL(e2);
  TEST_ASSERT_EQUAL_UINT32(9, e2->bytes);
  TEST_ASSERT_FALSE(st2.readableBy(*e2, "chat:alice", false));

  // No owner row in the group (two members fought over one name pre-fix):
  // the FIRST row wins - pre-fix first-writer semantics, fail-closed for the
  // later dup; the loser is refused, the winner keeps their row.
  FileStore st3;
  std::string blob3 = "FILESv1\n";
  blob3 += "notes\tPLAN.MD\t5\t0\t0\t0000000000000001\t\t\tchat:alice\n";
  blob3 += "notes\tplan.md\t7\t0\t0\t0000000000000003\t\t\tchat:bob\n";
  TEST_ASSERT_TRUE(st3.load(blob3));
  TEST_ASSERT_EQUAL(1, int(st3.count()));
  const FileEntry* e3 = st3.find("notes", "plan.md");
  TEST_ASSERT_NOT_NULL(e3);
  TEST_ASSERT_EQUAL_STRING("chat:alice", e3->owner.c_str());
  TEST_ASSERT_FALSE(st3.readableBy(*e3, "chat:bob", false));
  TEST_ASSERT_TRUE(st3.readableBy(*e3, "chat:alice", false));
}

// Is a stored file readable as text for the model? By kind, then by content.
static void test_text_readable_rule() {
  using nimbus::orch::fileReadableAsText;
  const std::string png("\x89PNG\r\n\x1a\n\0\0\0\rIHDR", 16);
  TEST_ASSERT_FALSE(fileReadableAsText("photo.png", "looks like text"));   // the name decides first
  TEST_ASSERT_FALSE(fileReadableAsText("photo.JPG", "looks like text"));
  TEST_ASSERT_FALSE(fileReadableAsText("clip.mp3", "looks like text"));
  TEST_ASSERT_FALSE(fileReadableAsText("disguised.txt", png));             // the content decides next
  TEST_ASSERT_FALSE(fileReadableAsText("noext", png));
  TEST_ASSERT_TRUE(fileReadableAsText("notes.md", "# plain\nrow one\n"));
  TEST_ASSERT_TRUE(fileReadableAsText("notes.yaml", "a: 1\n"));
  TEST_ASSERT_TRUE(fileReadableAsText("empty.txt", ""));
  TEST_ASSERT_TRUE(fileReadableAsText("accents.txt", "caf\xC3\xA9 \xE2\x82\xAC 12\n"));
  TEST_ASSERT_TRUE(fileReadableAsText("tabs.csv", "a\tb\r\nc\td\r\n"));
  // One stray byte in long text is a text file with a blemish, not a binary one: the
  // wire layer repairs and escapes it. A NUL is never text; a run of noise is not either.
  std::string blemish(4000, 'a');
  blemish[100] = '\x01';
  blemish[200] = '\xFF';
  TEST_ASSERT_TRUE(fileReadableAsText("log.txt", blemish));
  std::string nul(4000, 'a');
  nul[3000] = '\0';
  TEST_ASSERT_FALSE(fileReadableAsText("log.txt", nul));
  std::string noise;
  for (int i = 0; i < 1000; i++) noise += (char)((i % 16) + 1);
  TEST_ASSERT_FALSE(fileReadableAsText("noise.txt", noise));
  std::string latin(1000, 'a');   // Latin-1 text: mostly ASCII, some bytes not UTF-8
  for (int i = 0; i < 1000; i += 25) latin[(size_t)i] = '\xE9';
  TEST_ASSERT_TRUE(fileReadableAsText("latin.txt", latin));
  // Only the head of a file is looked at, so a big file costs the same: noise after
  // the sample does not change the answer.
  std::string late(nimbus::orch::kTextSniffBytes + 16, 'a');
  late[nimbus::orch::kTextSniffBytes + 8] = '\0';
  TEST_ASSERT_TRUE(fileReadableAsText("late.txt", late));
}

// A photo received twice is one file: the second copy costs nothing against the sender's
// limit, and the rule cannot be used to read or claim anyone else's file.
static void test_same_content_finds_only_the_senders_own_copy() {
  nimbus::orch::FileStore st;
  nimbus::orch::FileEntry e;
  e.project = "chat-7"; e.name = "photo-1.jpg"; e.bytes = 2000; e.hash = 0xABCD; e.owner = "7";
  std::string err;
  TEST_ASSERT_TRUE(st.add(e, err));
  TEST_ASSERT_NOT_NULL(st.sameContent("chat-7", 0xABCD, "7"));
  TEST_ASSERT_EQUAL_STRING("photo-1.jpg", st.sameContent("chat-7", 0xABCD, "7")->name.c_str());
  TEST_ASSERT_NULL(st.sameContent("chat-7", 0xABCE, "7"));   // other bytes
  TEST_ASSERT_NULL(st.sameContent("chat-8", 0xABCD, "7"));   // another chat's project
  TEST_ASSERT_NULL(st.sameContent("chat-7", 0xABCD, "8"));   // another sender
  TEST_ASSERT_NULL(st.sameContent("chat-7", 0, "7"));        // no hash known decides nothing
  nimbus::orch::FileEntry unknown = e;
  unknown.name = "edited.txt"; unknown.hash = 0;             // an edited file: hash unknown
  TEST_ASSERT_TRUE(st.add(unknown, err));
  TEST_ASSERT_NULL(st.sameContent("chat-7", 0, "7"));
}

// The charge the rule protects, through the store the way the receive path drives it
// (src/agent/files_subsystem.cpp saveStream; the wiring is pinned by
// tests/hil/test_device_wiring_host.py): an album re-sent whole adds no bytes, and only
// new bytes spend the limit.
static void test_a_resent_album_costs_nothing_against_the_limit() {
  nimbus::orch::FileStore st;
  std::string err;
  const auto receive = [&](const char* name, uint64_t hash) {
    if (st.sameContent("chat-7", hash, "7")) return false;   // a copy: not stored again
    nimbus::orch::FileEntry e;
    e.project = "chat-7"; e.name = name; e.bytes = 2000; e.hash = hash; e.owner = "7";
    TEST_ASSERT_TRUE(st.add(e, err));
    return true;
  };
  TEST_ASSERT_TRUE(receive("photo-1.jpg", 0xA1));
  TEST_ASSERT_TRUE(receive("photo-2.jpg", 0xA2));
  TEST_ASSERT_EQUAL_UINT32(4000, st.bytesFor("7"));
  TEST_ASSERT_FALSE(receive("photo-3.jpg", 0xA1));   // the same two photos, new update ids
  TEST_ASSERT_FALSE(receive("photo-4.jpg", 0xA2));
  TEST_ASSERT_EQUAL_UINT32(4000, st.bytesFor("7"));
  TEST_ASSERT_NULL(st.find("chat-7", "photo-3.jpg"));
  TEST_ASSERT_TRUE(receive("photo-5.jpg", 0xA3));    // new bytes are charged as ever
  TEST_ASSERT_EQUAL_UINT32(6000, st.bytesFor("7"));
}

// ---- lane E2-Z79: a listing page's whole filtered total ------------------------
static void test_a_page_counts_the_whole_filtered_listing() {
  FileStore s;
  std::string err;
  char name[16];
  for (int i = 0; i < 49; ++i) {
    snprintf(name, sizeof name, "f%02d.txt", i);
    FileEntry e = mk(i % 7 == 0 ? "other" : "proj", name, 10, 0x100 + i);
    if (i % 5 == 0) e.owner = "chat:9";   // another person's, not shared: never counted for the owner's ns
    TEST_ASSERT_TRUE_MESSAGE(s.add(e, err), err.c_str());
  }
  // The owner reads everything (owner=true): 49 files, 42 in "proj" (i % 7 != 0).
  struct Case {
    const char* project;
    size_t offset, limit, shown, total;
  } cases[] = {
      {"", 0, 5, 5, 49},      // a full page
      {"", 45, 10, 4, 49},    // a short page, the last one
      {"", 40, 9, 9, 49},     // the last page, exactly full
      {"proj", 0, 5, 5, 42},  // a project filter
      {"", 60, 5, 0, 49},     // an offset past the end
  };
  for (const auto& k : cases) {
    std::vector<std::string> got;
    const auto c = s.readablePage(k.project, k.offset, k.limit,
                                  [&](const FileEntry& e) { return s.readableBy(e, "owner", true, true); },
                                  [&](const FileEntry& e) { got.push_back(std::string(std::string_view(e.name))); });
    char msg[64];
    snprintf(msg, sizeof msg, "%s %u+%u", k.project, (unsigned)k.offset, (unsigned)k.limit);
    TEST_ASSERT_EQUAL_MESSAGE(k.shown, c.shown, msg);
    TEST_ASSERT_EQUAL_MESSAGE(k.total, c.total, msg);
    TEST_ASSERT_EQUAL_MESSAGE(k.shown, got.size(), msg);
    TEST_ASSERT_EQUAL_MESSAGE(k.offset + k.shown < k.total, c.more(k.offset), msg);   // the last page has no more
  }
  TEST_ASSERT_FALSE(s.readablePage("", 45, 10, [](const FileEntry&) { return true; }, [](const FileEntry&) {}).more(45));
  TEST_ASSERT_FALSE(s.readablePage("", 60, 5, [](const FileEntry&) { return true; }, [](const FileEntry&) {}).more(60));
  TEST_ASSERT_TRUE(s.readablePage("", 40, 5, [](const FileEntry&) { return true; }, [](const FileEntry&) {}).more(40));
  // A person who is not the owner counts only what they may read: their own (i % 5 == 0: 10 files).
  const auto mine = s.readablePage("", 0, 3, [&](const FileEntry& e) { return s.readableBy(e, "chat:9", false, false); },
                                   [](const FileEntry&) {});
  TEST_ASSERT_EQUAL(3, mine.shown);
  TEST_ASSERT_EQUAL(10, mine.total);
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_sd_quota_and_supported_card);
  RUN_TEST(test_status_figures_are_whole);
  RUN_TEST(test_binary_fetch_write_and_register);
  RUN_TEST(test_owner_boundary_read_and_overwrite);
  RUN_TEST(test_index_owner_field_roundtrip_and_legacy_load);
  RUN_TEST(test_sharing_is_read_only_and_survives_roundtrip);
  RUN_TEST(test_bytes_are_counted_per_namespace);
  RUN_TEST(test_segment_safety_rejects_traversal);
  RUN_TEST(test_relpath_validates_both_segments);
  RUN_TEST(test_kind_inference);
  RUN_TEST(test_add_find_replace_remove);
  RUN_TEST(test_quotas_refuse_never_evict);
  RUN_TEST(test_would_exceed_precheck_for_streaming);
  RUN_TEST(test_provider_id_cache);
  RUN_TEST(test_dump_load_roundtrip);
  RUN_TEST(test_load_tolerates_garbage_and_revalidates);
  RUN_TEST(test_list_and_projects);
  RUN_TEST(test_no_name_is_reserved_for_one_use_case);
  RUN_TEST(test_identity_is_case_blind_like_fat);
  RUN_TEST(test_load_collapses_case_variant_rows_to_owner_control);
  RUN_TEST(test_text_readable_rule);
  RUN_TEST(test_same_content_finds_only_the_senders_own_copy);
  RUN_TEST(test_a_resent_album_costs_nothing_against_the_limit);
  RUN_TEST(test_a_fetched_files_outside_mark_survives_the_index);
  RUN_TEST(test_a_page_counts_the_whole_filtered_listing);
  return UNITY_END();
}
