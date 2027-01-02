// test_doc_text - lane E2-HAB1: the words of Word, Excel and PowerPoint files (nimbus/orch/doc_text.h), offline:
//   (a) each kind: what a person reads in it stands in the text, in order, and what he deleted or never sees does not;
//   (b) hostile files: a bomb, a part larger than it says, a DOCTYPE, an encrypted file, one cut anywhere, one with any byte
//       changed. Each is refused or read, and none of them reads or writes outside its buffers (run with ASAN by the lane);
//   (c) small files that ask for much: each runs in a process of its own with a limit of processor time and of memory, for
//       a hosted Nimbus has one engine thread and 256 MB for everybody.
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstring>
#include <string>

#include "nimbus/cloud/relay_codec.h"   // b64Decode
#include "nimbus/orch/doc_text.h"
#include "office_files.h"
#include "test_util.h"

namespace o = nimbus::orch;
using No = o::DocText::No;
using ndtest::rels;
using ndtest::zipOf;

namespace {

std::string realWord() {
  std::string out;
  (void)nimbus::cloud::b64Decode(ndtest::kRealWordB64, sizeof ndtest::kRealWordB64 - 1, out);
  return out;
}
bool has(const std::string& s, const std::string& what) { return s.find(what) != std::string::npos; }

void caseNames(ndtest::Ctx& c) {
  std::printf("  names\n");
  c.ok(o::docKindForName("a.docx") == o::DocKind::Word && o::docKindForName("inbox/1-A.XLSX") == o::DocKind::Excel &&
           o::docKindForName("x.pptm") == o::DocKind::PowerPoint,
       "by the ending, upper or lower case");
  c.ok(o::docKindForName("docx") == o::DocKind::None && o::docKindForName("a.doc") == o::DocKind::None &&
           o::docKindForName("a.docx.pdf") == o::DocKind::None && o::docKindForName("") == o::DocKind::None,
       "nothing else is one");
}

void caseWord(ndtest::Ctx& c) {
  std::printf("  Word\n");
  const std::string doc =
      "<?xml version=\"1.0\"?><w:document xmlns:w=\"w\"><w:body>"
      "<w:p><w:pPr><w:pStyle w:val=\"berschrift1\"/><w:tabs><w:tab w:val=\"left\"/></w:tabs></w:pPr><w:r><w:t>Plan &amp; Ziel</w:t></w:r></w:p>"
      "<w:p><w:r><w:t xml:space=\"preserve\">Ein </w:t></w:r><w:r><w:t>Satz</w:t><w:tab/><w:t>mit &#228; &#x20AC;</w:t></w:r>"
      "<w:r><w:footnoteReference w:id=\"2\"/></w:r></w:p>"
      "<w:p><w:del><w:r><w:delText>GONE</w:delText></w:r></w:del><w:moveFrom><w:r><w:t>MOVED</w:t></w:r></w:moveFrom></w:p>"
      "<w:p><w:pPr><w:numPr><w:numId w:val=\"1\"/></w:numPr></w:pPr><w:r><w:t>Punkt</w:t></w:r></w:p>"
      "<w:tbl><w:tr><w:tc><w:p><w:r><w:t>A</w:t></w:r></w:p><w:p><w:r><w:t>two</w:t></w:r></w:p></w:tc><w:tc><w:tbl><w:tr><w:tc><w:p>"
      "<w:r><w:t>in</w:t></w:r></w:p></w:tc></w:tr></w:tbl></w:tc></w:tr></w:tbl>"
      "<w:p><w:r><w:t>before</w:t></w:r><w:r><mc:AlternateContent><mc:Choice><w:txbxContent><w:p><w:r><w:t>box</w:t></w:r></w:p>"
      "</w:txbxContent></mc:Choice><mc:Fallback><w:p><w:r><w:t>box</w:t></w:r></w:p></mc:Fallback></mc:AlternateContent></w:r>"
      "<w:r><w:t>after</w:t></w:r></w:p>"
      "</w:body></w:document>";
  const std::string file = zipOf(
      {{"_rels/.rels", rels({{"rId1 officeDocument", "word/document2.xml"}})},
       {"word/_rels/document2.xml.rels", rels({{"rId1 styles", "styles.xml"}, {"rId2 footnotes", "footnotes.xml"}, {"rId3 comments", "/word/comments.xml"}})},
       {"word/document2.xml", doc},
       {"word/styles.xml", "<w:styles><w:style w:styleId=\"berschrift1\"><w:name w:val=\"heading 1\"/></w:style></w:styles>"},
       {"word/footnotes.xml", "<w:footnotes><w:footnote w:type=\"separator\" w:id=\"0\"><w:p><w:r><w:t>LINE</w:t></w:r></w:p></w:footnote>"
                              "<w:footnote w:id=\"2\"><w:p><w:r><w:t>Quelle</w:t></w:r></w:p></w:footnote></w:footnotes>"},
       {"word/comments.xml", "<w:comments><w:comment w:id=\"1\" w:author=\"Ann\"><w:p><w:r><w:t>Wirklich?</w:t></w:r></w:p></w:comment></w:comments>"}});
  const o::DocText t = o::docText(o::DocKind::Word, file);
  c.ok(t.ok() && !t.cut, "it is read");
  c.eq(t.text,
       "# Plan & Ziel\nEin Satz\tmit \xC3\xA4 \xE2\x82\xAC[^2]\n- Punkt\n| A two | in |\nbefore\nbox\nafter\n"
       "\nFootnotes:\n[^2]: Quelle\n\nComments:\nAnn: Wirklich?\n",
       "headings by the style's own name, a list, a table with one inside, a text box once, notes and comments");

  const o::DocText real = o::docText(o::DocKind::Word, realWord());
  c.ok(real.ok() && has(real.text, "Hallo & willkommen bei uns, Gr\xC3\xB6\xC3\x9F" "e 5 < 6.\n"), "one a real program wrote and packed");
}

void caseExcel(ndtest::Ctx& c) {
  std::printf("  Excel\n");
  const std::string sheet =
      "<worksheet><sheetData><row r=\"1\"><c r=\"A1\" t=\"s\"><v>0</v></c><c r=\"C1\" t=\"s\"><v>1</v></c></row>"
      "<row r=\"2\"><c r=\"A2\" s=\"1\"><v>46387</v></c><c r=\"B2\"><v>0.30000000000000004</v></c><c r=\"C2\" s=\"2\"><v>46387.5868055556</v></c></row>"
      "<row r=\"3\"><c r=\"A3\" s=\"3\"><v>1.5</v></c><c r=\"B3\"><f>SUM(B2:B2)</f></c><c r=\"C3\"><f>1+1</f><v>2</v></c></row>"
      "<row r=\"4\"/>"
      "<row r=\"5\"><c r=\"B5\" t=\"inlineStr\"><is><r><t>in</t></r><r><t>line</t></r></is></c><c r=\"C5\" t=\"b\"><v>1</v></c><c t=\"e\"><v>#N/A</v></c></row>"
      "<row r=\"6\"><c r=\"A6\" s=\"1\"><v>59</v></c><c r=\"B6\" s=\"1\"><v>61</v></c><c r=\"C6\" s=\"4\"><v>0.25</v></c></row>"
      "</sheetData></worksheet>";
  const std::string file = zipOf(
      {{"xl/workbook.xml", "<workbook><workbookPr/><sheets><sheet name=\"Kosten &amp; mehr\" r:id=\"rId1\"/><sheet name=\"Alt\" state=\"hidden\" r:id=\"rId2\"/></sheets></workbook>"},
       {"xl/_rels/workbook.xml.rels", rels({{"rId1 worksheet", "worksheets/sheet1.xml"}, {"rId2 worksheet", "/xl/worksheets/sheet2.xml"}, {"rId3 sharedStrings", "sharedStrings.xml"}, {"rId4 styles", "styles.xml"}})},
       {"xl/sharedStrings.xml", "<sst><si><t>Tag</t></si><si><r><t>Preis, </t></r><r><t>\"netto\"</t></r><rPh><t>HINT</t></rPh></si></sst>"},
       {"xl/styles.xml", "<styleSheet><numFmts><numFmt numFmtId=\"164\" formatCode=\"dd/mm/yyyy\\ hh:mm\"/><numFmt numFmtId=\"165\" formatCode=\"[h]:mm\"/><numFmt numFmtId=\"166\" formatCode=\"&quot;day&quot;\\ hh:mm\"/></numFmts>"
                         "<cellStyleXfs><xf numFmtId=\"14\"/></cellStyleXfs><cellXfs><xf numFmtId=\"0\"/><xf numFmtId=\"14\"/><xf numFmtId=\"164\"/><xf numFmtId=\"165\"/><xf numFmtId=\"166\"/></cellXfs></styleSheet>"},
       {"xl/worksheets/sheet1.xml", sheet},
       {"xl/worksheets/sheet2.xml", "<worksheet><sheetData><row r=\"1\"><c r=\"A1\"><v>7</v></c></row></sheetData></worksheet>"}});
  const o::DocText t = o::docText(o::DocKind::Excel, file);
  c.eq(t.text,
       "Sheet: Kosten & mehr\nTag,,\"Preis, \"\"netto\"\"\"\n2026-12-31,0.3,2026-12-31 14:05\n1.5,=SUM(B2:B2),2\n,inline,TRUE,#N/A\n"
       "1900-02-28,1900-03-01,06:00\n\nSheet: Alt (hidden)\n7\n",
       "sheets as CSV: gaps, dates and times by the cell's format, a length of time as it is, formulas, texts in both forms");
  const std::string mac = zipOf({{"xl/workbook.xml", "<workbook><workbookPr date1904=\"1\"/><sheets><sheet name=\"S\" r:id=\"a\"/></sheets></workbook>"},
                                 {"xl/_rels/workbook.xml.rels", rels({{"a worksheet", "worksheets/s.xml"}, {"b styles", "styles.xml"}})},
                                 {"xl/styles.xml", "<styleSheet><cellXfs><xf numFmtId=\"14\"/></cellXfs></styleSheet>"},
                                 {"xl/worksheets/s.xml", "<worksheet><row><c><v>0</v></c><c><v>44925</v></c></row></worksheet>"}});
  c.eq(o::docText(o::DocKind::Excel, mac).text, "Sheet: S\n1904-01-01,2026-12-31\n", "a book that counts from 1904");
}

std::string slide(const std::string& words) {
  return "<p:sld><p:cSld><p:spTree><p:sp><p:txBody><a:p><a:r><a:t>" + words + "</a:t></a:r></a:p></p:txBody></p:sp>"
         "<p:sp><p:nvPr><p:ph type=\"sldNum\"/></p:nvPr><p:txBody><a:p><a:fld><a:t>99</a:t></a:fld></a:p></p:txBody></p:sp></p:spTree></p:cSld></p:sld>";
}
void caseSlides(ndtest::Ctx& c) {
  std::printf("  PowerPoint\n");
  const std::string file = zipOf(
      {{"ppt/presentation.xml", "<p:presentation><p:sldIdLst><p:sldId id=\"256\" r:id=\"rId3\"/><p:sldId id=\"257\" r:id=\"rId2\"/></p:sldIdLst></p:presentation>"},
       {"ppt/_rels/presentation.xml.rels", rels({{"rId2 slide", "slides/slide1.xml"}, {"rId3 slide", "slides/slide2.xml"}})},
       {"ppt/slides/slide1.xml", slide("second")},
       {"ppt/slides/slide2.xml", "<p:sld><p:graphicFrame><a:tbl><a:tr><a:tc><a:p><a:r><a:t>x</a:t></a:r></a:p></a:tc><a:tc><a:p/></a:tc></a:tr></a:tbl></p:graphicFrame></p:sld>"},
       {"ppt/slides/_rels/slide1.xml.rels", rels({{"rId1 notesSlide", "../notesSlides/notesSlide1.xml"}, {"rId2 slideLayout", "../slideLayouts/l.xml"}})},
       {"ppt/notesSlides/notesSlide1.xml", slide("say this")}});
  c.eq(o::docText(o::DocKind::PowerPoint, file).text, "Slide 1\n| x |  |\n\nSlide 2\nsecond\nNotes:\nsay this\n",
       "in the order of the deck, with tables and notes, without slide numbers");
}

void caseHostile(ndtest::Ctx& c) {
  std::printf("  files that mean harm\n");
  const auto word = [](const std::string& body, uint32_t size = 0, int flags = 0) {
    return o::docText(o::DocKind::Word, zipOf({{"word/document.xml", body}}, size, flags));
  };
  const std::string ok = "<w:p><w:r><w:t>hi</w:t></w:r></w:p>";
  c.ok(word(ok).text == "hi\n", "the smallest one is read");
  c.ok(word("<!DOCTYPE x [<!ENTITY a \"aaaa\">]>" + ok).no == No::Unsafe, "a DOCTYPE with an entity");
  c.ok(word(ok + "<!ENTITY a SYSTEM \"file:///etc/passwd\">").no == No::Unsafe, "an entity further down");
  c.eq(word("<w:p><w:r><w:t>&evil;&#0;&#xD800;&#x110000;.</w:t></w:r></w:p>").text, ".\n", "a name or a number that is no character is nothing");
  c.ok(word(ok, 0xFFFFFFF0u).no == No::TooLarge && word(ok, uint32_t(o::kDocPartMax) + 1).no == No::TooLarge, "a part that says it is huge");
  c.ok(word(ok, 1000).no == No::Damaged, "one whose size is not what it says");
  c.ok(word(ok, 0, 1).no == No::Locked && o::docText(o::DocKind::Word, "\xD0\xCF\x11\xE0 rest").no == No::Locked, "a file with a password");
  c.ok(o::docText(o::DocKind::Word, "").no == No::Damaged && o::docText(o::DocKind::Word, std::string(70000, 'x')).no == No::Damaged &&
           o::docText(o::DocKind::Excel, zipOf({{"word/document.xml", ok}})).no == No::Damaged,
       "no zip, and a zip of something else");
  std::string deep;
  for (int i = 0; i < 200000; ++i) deep += "<w:tbl>";
  c.ok(word(deep).no == No::NoWords, "200,000 tables in each other");
  const o::DocText cut = o::docText(o::DocKind::Word, zipOf({{"word/document.xml", "<w:p><w:r><w:t>ab\xC3\xA4" "cd</w:t></w:r></w:p>" + ok}}), 3);
  c.ok(cut.ok() && cut.cut && cut.text == "ab", "a long text is cut on a character, and says so");

  const std::string real = realWord();
  size_t read = 0;
  for (size_t n = 0; n < real.size(); ++n) read += o::docText(o::DocKind::Word, real.substr(0, n)).ok();
  c.eqi(long(read), 0, "cut anywhere it is refused");
  for (size_t i = 0; i < real.size(); ++i) {
    std::string bad = real;
    for (const char to : {char(0), char(0xFF), char(bad[i] ^ 0x10)}) {
      bad[i] = to;
      (void)o::docText(o::DocKind::Word, bad);
    }
  }
  c.ok(true, "with any byte changed it ends");
}

// ---- (c) ----

std::string times(const std::string& s, size_t n) {
  std::string out;
  out.reserve(s.size() * n);
  while (n--) out += s;
  return out;
}
// Four bytes (two for a 16-bit field) of the directory's entry of `part`.
std::string patched(std::string zip, const std::string& part, size_t field, uint32_t v, int bytes = 4) {
  for (size_t at = zip.find("PK\x01\x02"); at != std::string::npos; at = zip.find("PK\x01\x02", at + 4))
    if (zip.compare(at + 46, part.size(), part) == 0)
      for (int i = 0; i < bytes; ++i) zip[at + field + size_t(i)] = char(v >> (8 * i));
  return zip;
}

struct Cost {
  bool ended = false;   // within the limit of processor time, and without a fault
  No no = No::None;
  size_t text = 0;
  double mb = 0;   // the most memory over what stood before
};
// On one page boundary with nothing behind it: a read past the file is a fault, as it is on a server.
Cost costOf(o::DocKind kind, const std::string& file) {
  int pipe[2];
  Cost cost;
  if (::pipe(pipe)) return cost;
  std::fflush(stdout);
  const pid_t pid = ::fork();
  if (pid == 0) {
    const size_t page = size_t(::sysconf(_SC_PAGESIZE)), room = (file.size() / page + 1) * page, behind = size_t(5) << 30;
    char* at = static_cast<char*>(::mmap(nullptr, room + behind, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0));
    if (at == MAP_FAILED || ::mprotect(at, room, PROT_READ | PROT_WRITE)) ::_exit(2);
    std::memcpy(at, file.data(), file.size());
    const rlimit most = {10, 10};
    ::setrlimit(RLIMIT_CPU, &most);
    rusage before, after;
    ::getrusage(RUSAGE_SELF, &before);
    const o::DocText t = o::docText(kind, std::string_view(at, file.size()));
    ::getrusage(RUSAGE_SELF, &after);
#ifdef __APPLE__
    const double unit = 1048576.0;   // bytes there, KB elsewhere
#else
    const double unit = 1024.0;
#endif
    Cost c;
    c.ended = true, c.no = t.no, c.text = t.text.size(), c.mb = double(after.ru_maxrss - before.ru_maxrss) / unit;
    ::_exit(::write(pipe[1], &c, sizeof c) == ssize_t(sizeof c) ? 0 : 3);
  }
  ::close(pipe[1]);
  Cost c;
  int status = 0;
  const bool whole = ::read(pipe[0], &c, sizeof c) == ssize_t(sizeof c);
  ::close(pipe[0]);
  (void)::waitpid(pid, &status, 0);
  return whole && WIFEXITED(status) && WEXITSTATUS(status) == 0 ? c : cost;
}
constexpr double kMostMb = 110;   // what is left of 256 MB beside an instance at work, and some more

std::string saidOf(const Cost& c) {
  return (c.ended ? "ended, no=" + std::to_string(int(c.no)) : std::string("did not end")) + ", " + std::to_string(c.text) + " B of text, " +
         std::to_string(int(c.mb)) + " MB";
}

// A deck and a book whose parts point at `target`, with `n` of each list.
std::string deck(const std::string& ids, const std::string& relations) {
  return zipOf({{"ppt/presentation.xml", ids}, {"ppt/_rels/presentation.xml.rels", relations}, {"ppt/slides/s.xml", slide("a word")}});
}
std::string book(const std::string& sheets, const std::string& relations, const std::string& strings, const std::string& sheet) {
  return zipOf({{"xl/workbook.xml", sheets}, {"xl/_rels/workbook.xml.rels", relations}, {"xl/ss.xml", strings}, {"xl/worksheets/s.xml", sheet}});
}
const char kOneSheet[] = "<sheet name=\"S\" r:id=\"a\"/>";
std::string bookRels() { return rels({{"a worksheet", "worksheets/s.xml"}, {"b sharedStrings", "ss.xml"}}); }

void caseCostly(ndtest::Ctx& c) {
  std::printf("  (c) small files that ask for much\n");
  const size_t mb = 1024 * 1024;
  const auto bounded = [&c](const char* what, o::DocKind kind, const std::string& file, No no) {
    const Cost r = costOf(kind, file);
    c.ok(r.ended && r.no == no && r.mb < kMostMb, std::string(what) + ": " + saidOf(r));
  };
  const std::string ok = "<w:p><w:r><w:t>hi</w:t></w:r></w:p>";
  const std::string one = zipOf({{"word/document.xml", ok}});
  bounded("the directory names a place 4 GB further on", o::DocKind::Word, patched(one, "word/document.xml", 42, 0xFFFFFFF0u), No::Damaged);
  bounded("and one just past the end", o::DocKind::Word, patched(one, "word/document.xml", 42, uint32_t(one.size()) - 8), No::Damaged);

  bounded("60,000 slides and 50,000 relations", o::DocKind::PowerPoint,
          deck(times("<sldId r:id=\"z\"/>", 60000), times("<Relationship Id=\"a\"/>", 50000)), No::TooLarge);
  bounded("60,000 sheets and 50,000 relations", o::DocKind::Excel,
          book(times("<sheet r:id=\"z\"/>", 60000), times("<Relationship Id=\"a\"/>", 50000), "", ""), No::TooLarge);
  bounded("60,000 slides and one relation", o::DocKind::PowerPoint, deck(times("<sldId r:id=\"z\"/>", 60000), rels({{"a slide", "slides/s.xml"}})), No::TooLarge);
  std::string many;
  for (int i = 0; i < 9000; ++i) many += "<Relationship Id=\"r" + std::to_string(i) + "\" Type=\"x/slide\" Target=\"slides/s.xml\"/>";
  Cost r = costOf(o::DocKind::PowerPoint, deck(times("<sldId r:id=\"r8999\"/>", 9000), many));
  c.ok(r.ended && r.no == No::None && r.text > 9000 * 15 && r.mb < kMostMb, "9,000 slides over 9,000 relations are read: " + saidOf(r));
  bounded("300 slides that name one target of 1 MB", o::DocKind::PowerPoint,
          deck(times("<sldId r:id=\"a\"/>", 300), rels({{"a slide", std::string(mb, 't')}})), No::NoWords);
  bounded("a target of a million steps up", o::DocKind::PowerPoint, deck("<sldId r:id=\"a\"/>", rels({{"a slide", times("../", mb)}})), No::NoWords);

  bounded("five million empty texts", o::DocKind::Excel, book(kOneSheet, bookRels(), times("<si/>", 4900000), "<row><c><v>1</v></c></row>"), No::TooLarge);
  bounded("a text of 1 MB that ends 300 times", o::DocKind::Excel,
          book(kOneSheet, bookRels(), "<si><t>" + std::string(mb, 't') + "</t></si>" + times("</si>", 300), "<row><c><v>1</v></c></row>"), No::None);
  r = costOf(o::DocKind::Excel, book(kOneSheet, bookRels(), times("<si><t>ab</t></si>", 1000000), "<row><c t=\"s\"><v>999999</v></c></row>"));
  c.ok(r.ended && r.no == No::None && r.text == 12 && r.mb < kMostMb, "a million texts of a large book are read: " + saidOf(r));
  bounded("a number of 4 MB in a cell that ends 100,000 times", o::DocKind::Excel,
          book(kOneSheet, bookRels(), "", "<row><c><v>" + std::string(4 * mb, '1') + "</v></c>" + times("</c>", 100000) + "</row>"), No::None);

  const auto word = [&bounded](const char* what, const std::string& body, No no) { bounded(what, o::DocKind::Word, zipOf({{"word/document.xml", body}}), no); };
  word("a cell of 1 MB that ends 300 times", "<tbl><tr><tc><p><t>" + std::string(mb, 't') + "</t></p></tc>" + times("</tc>", 300) + "</tr></tbl>", No::None);
  word("one text of 23 MB", "<p><t>" + std::string(23 * mb, 't') + "</t></p>", No::None);
  word("one cell of 23 MB", "<tbl><tr><tc>" + times("<p><t>" + std::string(1000, 't') + "</t></p>", 23000) + "</tc></tr></tbl>", No::None);
  bounded("a footnote of blanks that ends 100,000 times", o::DocKind::Word,
          zipOf({{"word/document.xml", ok},
                 {"word/_rels/document.xml.rels", rels({{"a footnotes", "f.xml"}})},
                 {"word/f.xml", "<footnote id=\"1\"><p><t>a" + std::string(4 * mb, ' ') + "</t></p>" + times("</footnote>", 100000)}}),
          No::None);
  bounded("a style with a name of 4 MB, 100,000 times", o::DocKind::Word,
          zipOf({{"word/document.xml", ok},
                 {"word/_rels/document.xml.rels", rels({{"a styles", "s.xml"}})},
                 {"word/s.xml", "<style styleId=\"" + std::string(4 * mb, 's') + "\"/>" + times("<name val=\"title\"/>", 100000)}}),
          No::None);

  // A slide that unpacks to one byte and holds 1 MB of nothing, 9,000 times.
  const std::string nothing = times(std::string("\0\0\0\xff\xff", 5), mb / 5) + std::string("\1\1\0\xfe\xffx", 6);
  std::string packed = zipOf({{"ppt/presentation.xml", times("<sldId r:id=\"a\"/>", 9000)},
                              {"ppt/_rels/presentation.xml.rels", rels({{"a slide", "s"}})},
                              {"ppt/s", nothing}});
  packed = patched(patched(patched(packed, "ppt/s", 10, 8, 2), "ppt/s", 16, ndtest::zipCrc("x")), "ppt/s", 24, 1);
  bounded("a slide of 1 MB packed and 1 byte unpacked, 9,000 times", o::DocKind::PowerPoint, packed, No::TooLarge);
}

std::string utf16(const std::string& ascii, bool big) {
  std::string out = big ? "\xFE\xFF" : "\xFF\xFE";
  for (const char ch : ascii) out += big ? std::string(1, '\0') + ch : ch + std::string(1, '\0');
  return out;
}
void caseWords(ndtest::Ctx& c) {
  std::printf("  files without words, and words in the other encoding\n");
  const auto no = [](o::DocKind k, const ndtest::Parts& parts) { return o::docText(k, zipOf(parts)).no; };
  c.ok(no(o::DocKind::Word, {{"word/document.xml", "<w:p><w:r><w:drawing/></w:r></w:p>"}}) == No::NoWords, "a Word file with a picture alone");
  c.ok(no(o::DocKind::Excel, {{"xl/workbook.xml", "<sheet name=\"Empty\" r:id=\"a\"/>"}, {"xl/_rels/workbook.xml.rels", rels({{"a worksheet", "worksheets/s.xml"}})}, {"xl/worksheets/s.xml", "<row/>"}}) == No::NoWords,
       "a book of empty sheets");
  c.ok(no(o::DocKind::PowerPoint, {{"ppt/presentation.xml", "<sldId r:id=\"a\"/>"}, {"ppt/_rels/presentation.xml.rels", rels({{"a slide", "s.xml"}})}, {"ppt/s.xml", "<p:pic/>"}}) == No::NoWords,
       "slides that are pictures");
  for (const bool big : {false, true})
    c.eq(o::docText(o::DocKind::Word, zipOf({{"word/document.xml", utf16("<w:p><w:r><w:t>hi &amp; ho</w:t></w:r></w:p>", big)}})).text, "hi & ho\n",
         big ? "UTF-16, the high byte first" : "UTF-16, the low byte first");
  const std::string pair = utf16("<w:p><w:r><w:t>", false) + std::string("\x3D\xD8\x00\xDE\xAC\x20", 6) + utf16("</w:t></w:r></w:p>", false).substr(2);
  c.eq(o::docText(o::DocKind::Word, zipOf({{"word/document.xml", pair}})).text, "\xF0\x9F\x98\x80\xE2\x82\xAC\n", "with a sign of two halves");
}

}  // namespace

int main() {
  std::printf("test_doc_text\n");
  ndtest::Ctx c;
  caseNames(c);
  caseWord(c);
  caseExcel(c);
  caseSlides(c);
  caseHostile(c);
  caseWords(c);
  caseCostly(c);
  std::printf("NIMBUSD-TEST doc_text checks=%d failures=%d\n", c.checks, c.failures);
  return c.failures ? 1 : 0;
}
