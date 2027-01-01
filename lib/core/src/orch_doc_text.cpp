#include "nimbus/orch/doc_text.h"

#ifndef ARDUINO
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <vector>

#include "nimbus/inflate.h"

// doc_text - see the header (lane E2-HAB1).
namespace nimbus::orch {

namespace {

using No = DocText::No;
using std::string;
using std::string_view;

bool starts(string_view s, string_view with) { return s.substr(0, with.size()) == with; }
bool ends(string_view s, string_view with) { return s.size() >= with.size() && s.substr(s.size() - with.size()) == with; }

// ---- the zip ---------------------------------------------------------------------------------------------------------

uint32_t le16(const char* p) { return uint32_t(uint8_t(p[0])) | uint32_t(uint8_t(p[1])) << 8; }
uint32_t le32(const char* p) { return le16(p) | le16(p + 2) << 16; }
void put32(string& out, uint32_t v) {
  for (int i = 0; i < 4; ++i) out += char(v >> (8 * i));
}

class Zip {
 public:
  explicit Zip(string_view b) : b_(b) {}
  No open() {
    if (starts(b_, "\xD0\xCF\x11\xE0")) return No::Locked;   // an OLE file: encrypted, or the older format
    const size_t end = endRecord();
    if (end == string_view::npos) return No::Damaged;
    const size_t count = le16(&b_[end + 10]);
    if (count == 0xFFFF || count > kDocEntriesMax) return No::TooLarge;
    size_t at = le32(&b_[end + 16]);
    for (size_t i = 0; i < count; ++i)
      if (!entry(at)) return No::Damaged;
    return locked_ ? No::Locked : No::None;
  }
  bool has(const string& name) const { return parts_.count(name) != 0; }
  // One part, unpacked. A part that is not there is Damaged.
  No read(const string& name, string& out) {
    out.clear();
    const auto it = parts_.find(name);
    if (it == parts_.end()) return No::Damaged;
    const Part& p = it->second;
    total_ += std::max(p.size, p.packed);
    if (p.size > kDocPartMax || total_ > kDocPartsMax) return No::TooLarge;
    const size_t at = p.at;   // in size_t: a place near 4 GB must not wrap round to one inside the file
    if (at + 30 > b_.size() || le32(&b_[at]) != 0x04034b50) return No::Damaged;
    const size_t from = at + 30 + le16(&b_[at + 26]) + le16(&b_[at + 28]);
    if (from > b_.size() || p.packed > b_.size() - from) return No::Damaged;
    return unpack(p, b_.substr(from, p.packed), out) ? No::None : No::Damaged;
  }

 private:
  struct Part {
    uint32_t method = 0, crc = 0, packed = 0, size = 0, at = 0;
  };
  size_t endRecord() const {
    if (b_.size() < 22) return string_view::npos;
    const size_t last = b_.size() - 22, first = last > 65535 ? last - 65535 : 0;
    for (size_t at = last + 1; at-- > first;)
      if (le32(&b_[at]) == 0x06054b50) return at;
    return string_view::npos;
  }
  bool entry(size_t& at) {
    if (at + 46 > b_.size() || le32(&b_[at]) != 0x02014b50) return false;
    const size_t name = le16(&b_[at + 28]), rest = le16(&b_[at + 30]) + le16(&b_[at + 32]);
    if (name > b_.size() - at - 46) return false;
    locked_ = locked_ || (le16(&b_[at + 8]) & 1);
    Part p;
    p.method = le16(&b_[at + 10]);
    p.crc = le32(&b_[at + 16]);
    p.packed = le32(&b_[at + 20]);
    p.size = le32(&b_[at + 24]);
    p.at = le32(&b_[at + 42]);
    parts_[string(b_.substr(at + 46, name))] = p;
    at += 46 + name + rest;
    return true;
  }
  // A packed part is the middle of a gzip member, and the zip keeps the same checksum and size its end holds.
  static bool unpack(const Part& p, string_view packed, string& out) {
    if (p.size == 0) return true;
    if (p.method == 0) return p.packed == p.size && (out.assign(packed), true);
    if (p.method != 8) return false;
    string member("\x1f\x8b\x08\0\0\0\0\0\0\xff", 10);
    member.append(packed);
    put32(member, p.crc);
    put32(member, p.size);
    out.resize(p.size);
    const std::unique_ptr<gz::Tables> t(new gz::Tables);
    return gz::unpack(reinterpret_cast<const uint8_t*>(member.data()), member.size(), reinterpret_cast<uint8_t*>(&out[0]),
                      out.size(), *t) == p.size;
  }
  string_view b_;
  std::map<string, Part> parts_;
  size_t total_ = 0;
  bool locked_ = false;
};

// ---- the tags --------------------------------------------------------------------------------------------------------

void putUtf8(string& out, uint32_t c) {
  if (c == 0 || c > 0x10FFFF || (c >= 0xD800 && c < 0xE000)) return;
  if (c < 0x80) {
    out += char(c);
  } else if (c < 0x800) {
    out += char(0xC0 | c >> 6);
    out += char(0x80 | (c & 63));
  } else if (c < 0x10000) {
    out += char(0xE0 | c >> 12);
    out += char(0x80 | (c >> 6 & 63));
    out += char(0x80 | (c & 63));
  } else {
    out += char(0xF0 | c >> 18);
    out += char(0x80 | (c >> 12 & 63));
    out += char(0x80 | (c >> 6 & 63));
    out += char(0x80 | (c & 63));
  }
}

// "&amp;" and its four sisters, and a character by its number. Any other name needs a DOCTYPE, which is refused.
void putEntity(string& out, string_view name) {
  static constexpr struct { const char *name; char c; } kNamed[] = {{"amp", '&'}, {"lt", '<'}, {"gt", '>'}, {"quot", '"'}, {"apos", '\''}};
  for (const auto& n : kNamed)
    if (name == n.name) out += n.c;
  if (name.size() < 2 || name[0] != '#') return;
  const bool hex = name[1] == 'x' || name[1] == 'X';
  putUtf8(out, uint32_t(std::strtoul(string(name.substr(hex ? 2 : 1)).c_str(), nullptr, hex ? 16 : 10)));
}
// `most`: no more than that and one character.
string decoded(string_view s, size_t most = string_view::npos) {
  string out;
  for (size_t i = 0; i < s.size() && out.size() <= most; ++i) {
    const size_t end = s[i] == '&' ? s.substr(i, 12).find(';') : string_view::npos;
    if (end == string_view::npos) {
      out += s[i];
      continue;
    }
    putEntity(out, s.substr(i + 1, end - 1));
    i += end;
  }
  return out;
}

// A part as UTF-8: Office writes that alone, but the format allows UTF-16 too, which begins with its mark.
string utf8Of(string part) {
  const bool low = starts(part, "\xFF\xFE");
  if (!low && !starts(part, "\xFE\xFF")) return part;
  const auto unit = [&](size_t i) { return uint32_t(uint8_t(part[i + (low ? 1 : 0)])) << 8 | uint8_t(part[i + (low ? 0 : 1)]); };
  string out;
  for (size_t i = 2; i + 1 < part.size(); i += 2) {
    uint32_t c = unit(i);
    if (c >= 0xD800 && c < 0xDC00 && i + 3 < part.size() && unit(i + 2) >= 0xDC00 && unit(i + 2) < 0xE000)
      c = 0x10000 + ((c - 0xD800) << 10) + (unit(i += 2) - 0xDC00);
    putUtf8(out, c);
  }
  return out;
}

string_view local(string_view name) { return name.substr(name.find(':') + 1); }   // npos + 1 is 0: no prefix

// One tag or one run of text after the other. An empty tag (<a/>) comes as its start and then its end.
class Xml {
 public:
  enum class Is : uint8_t { Start, End, Text };
  explicit Xml(string_view s) : s_(s) {}
  Is is = Is::Text;
  string_view name;   // without its prefix

  bool next() {
    if (pendingEnd_) return pendingEnd_ = false, is = Is::End, true;
    while (at_ < s_.size()) {
      if (s_[at_] != '<') return run();
      if (starts(s_.substr(at_), "<!--")) {
        if (!past("-->")) return false;
      } else if (starts(s_.substr(at_), "<![CDATA[")) {
        return cdata();
      } else if (s_[at_ + 1 < s_.size() ? at_ + 1 : at_] == '!') {
        return unsafe = true, false;
      } else if (starts(s_.substr(at_), "<?")) {
        if (!past("?>")) return false;
      } else {
        return tag();
      }
    }
    return false;
  }
  string text(size_t most) const { return raw_ ? string(body_.substr(0, most)) : decoded(body_, most); }   // of it: a few more
  // `want` with a prefix: that attribute; without one: the first whose name ends so. "" when there is none.
  string attr(string_view want) const {
    const bool whole = want.find(':') != string_view::npos;
    for (size_t i = 0; i < body_.size();) {
      const size_t eq = body_.find('=', i);
      if (eq == string_view::npos) break;
      const size_t open = body_.find_first_of("\"'", eq);
      if (open == string_view::npos) break;
      const size_t close = body_.find(body_[open], open + 1);
      if (close == string_view::npos) break;
      string_view key = body_.substr(i, eq - i);
      while (!key.empty() && uint8_t(key.front()) <= ' ') key.remove_prefix(1);
      while (!key.empty() && uint8_t(key.back()) <= ' ') key.remove_suffix(1);
      if ((whole ? key : local(key)) == want) return decoded(body_.substr(open + 1, close - open - 1));
      i = close + 1;
    }
    return string();
  }
  bool start(string_view what) const { return is == Is::Start && name == what; }
  bool end(string_view what) const { return is == Is::End && name == what; }
  bool unsafe = false;   // a DOCTYPE, an entity
  bool broken = false;   // a tag without its end

 private:
  bool past(string_view mark) {
    const size_t e = s_.find(mark, at_);
    if (e == string_view::npos) return broken = true, false;
    at_ = e + mark.size();
    return true;
  }
  bool words(bool raw, size_t from, size_t to, size_t next) {
    is = Is::Text;
    raw_ = raw;
    body_ = s_.substr(from, to - from);
    at_ = next;
    return true;
  }
  bool run() {
    const size_t to = std::min(s_.find('<', at_), s_.size());
    return words(false, at_, to, to);
  }
  bool cdata() {
    const size_t from = at_ + 9, to = s_.find("]]>", from);
    if (to == string_view::npos) return broken = true, false;
    return words(true, from, to, to + 3);
  }
  bool tag() {
    size_t to = at_ + 1;
    for (char quote = 0; to < s_.size() && (quote || s_[to] != '>'); ++to) {   // a '>' inside an attribute ends nothing
      if (quote) quote = s_[to] == quote ? 0 : quote;
      else if (s_[to] == '"' || s_[to] == '\'') quote = s_[to];
    }
    if (to >= s_.size()) return broken = true, false;
    string_view in = s_.substr(at_ + 1, to - at_ - 1);
    at_ = to + 1;
    const bool close = starts(in, "/");
    if (close) in.remove_prefix(1);
    pendingEnd_ = !close && ends(in, "/");
    if (pendingEnd_) in.remove_suffix(1);
    const size_t gap = std::min(in.find_first_of(" \t\r\n"), in.size());
    name = local(in.substr(0, gap));
    body_ = in.substr(gap);
    is = close ? Is::End : Is::Start;
    return true;
  }
  string_view s_, body_;
  size_t at_ = 0;
  bool raw_ = false, pendingEnd_ = false;
};

// ---- what the three kinds share --------------------------------------------------------------------------------------

struct Reader {
  Zip& zip;
  const size_t max;
  string out;
  No no = No::None;
  bool words = false;   // some text came out, beside the names of slides and sheets

  bool full() const { return out.size() > max; }
  bool fail(No why) {
    if (no == No::None) no = why;
    return false;
  }
  // Every tag of one part through `one`, until it says that it has enough. False: the file is not read.
  template <class One>
  bool walk(const string& part, One one) {
    string body;
    const No why = zip.read(part, body);
    if (why != No::None) return fail(why);
    body = utf8Of(std::move(body));
    Xml x(body);
    while (no == No::None && !full() && x.next()) one(x);
    return x.unsafe ? fail(No::Unsafe) : x.broken ? fail(No::Damaged) : no == No::None;
  }
  template <class One>
  bool walkIfThere(const string& part, One one) {
    return !zip.has(part) || walk(part, one);
  }
};

// The folder of a part, and a part named from there ("../notesSlides/notesSlide1.xml", "/xl/worksheets/sheet1.xml").
string folderOf(const string& part) { return part.substr(0, part.rfind('/') + 1); }
string resolved(const string& from, const string& to) {
  if (starts(to, "/")) return to.substr(1);
  string dir = folderOf(from);
  size_t up = 0;
  for (; to.compare(up, 3, "../") == 0; up += 3) {
    if (!dir.empty()) dir.pop_back();
    dir = folderOf(dir);
  }
  return dir + to.substr(up);
}
struct Rel {
  string type, target;
};
// What a part points to, by id ("xl/workbook.xml" keeps it in "xl/_rels/workbook.xml.rels"); links out of the file are left
// out. Whoever names a target keeps a pointer to the one here, never a copy: many may name the same long one.
using Rels = std::map<string, Rel>;
Rels relsOf(Reader& r, const string& part) {
  Rels rels;
  const string dir = folderOf(part);
  r.walkIfThere(dir + "_rels/" + part.substr(dir.size()) + ".rels", [&](Xml& x) {
    if (!x.start("Relationship") || x.attr("TargetMode") == "External") return;
    if (rels.size() < kDocListMax) rels.emplace(x.attr("Id"), Rel{x.attr("Type"), resolved(part, x.attr("Target"))});
    else r.fail(No::TooLarge);
  });
  return rels;
}
const string* targetOf(const Rels& rels, const string& id) {
  const auto it = rels.find(id);
  return it == rels.end() ? nullptr : &it->second.target;
}
string ofType(const Rels& rels, string_view type) {
  for (const auto& rel : rels)
    if (ends(rel.second.type, type)) return rel.second.target;
  return string();
}
// The part that holds the document: some programs write word/document2.xml.
string mainPart(Reader& r, const char* usual) {
  const string named = ofType(relsOf(r, string()), "/officeDocument");
  return r.zip.has(named) ? named : string(usual);
}

string trimmed(string s) {
  while (!s.empty() && uint8_t(s.back()) <= ' ') s.pop_back();
  size_t n = 0;
  while (n < s.size() && uint8_t(s[n]) <= ' ') ++n;
  return s.substr(n);
}
// A cell's text on one line of a table.
string inCell(string s) {
  s = trimmed(std::move(s));
  for (char& c : s)
    if (c == '\n' || c == '\r' || c == '\t') c = ' ';
  return s;
}

// The paragraphs and tables of Word's and PowerPoint's text, which share their tags' names.
struct Flow {
  string& out;
  const size_t max;   // past it a buffer takes no more: the text is cut there anyway
  string para, before, row, cell;   // `before`: what stands before the paragraph's words ("# ", "- ")
  int table = 0;                    // how deep: a table inside a cell is that cell's words
  int hidden = 0;                   // inside something that is not shown, and not read
  bool words = false, rules = false;   // inside a run's text; inside a paragraph's settings, which hold tab stops

  Flow(string& o, size_t most) : out(o), max(most) {}
  void take(Xml& x) {
    if (x.is == Xml::Is::Text) {
      if (words && !hidden && para.size() <= max) para += x.text(max);
    } else if (x.is == Xml::Is::Start) {
      start(x);
    } else {
      end(x);
    }
  }

 private:
  // The same words once more, for a program that cannot draw the first ones; words that were moved away from here.
  static bool hides(string_view name) { return name == "Fallback" || name == "moveFrom"; }
  void start(const Xml& x) {
    if (hides(x.name)) ++hidden;
    if (hidden) return;
    if (x.name == "t") words = true;
    else if (x.name == "p") open();
    else if (x.name == "pPr") rules = true;
    else if (x.name == "tbl") ++table;
    else if (x.name == "tr" && table == 1) row.clear();
    else if (x.name == "tc" && table == 1) cell.clear();
    else para += sign(x.name);
  }
  const char* sign(string_view name) const {
    if (name == "tab") return rules ? "" : "\t";
    if (name == "noBreakHyphen") return "-";
    return name == "br" || name == "cr" ? "\n" : "";
  }
  void end(const Xml& x) {
    if (hides(x.name)) return void(hidden -= hidden > 0);
    if (hidden) return;
    if (x.name == "t") words = false;
    else if (x.name == "pPr") rules = false;
    else if (x.name == "p") paragraph();
    else if (x.name == "tc" && table == 1) endCell();
    else if (x.name == "tr" && table == 1) endRow();
    else if (x.name == "tbl") table -= table > 0;
  }
  // Each empties what it moved on: an end tag may come again without its start.
  void endCell() {
    if (row.size() <= max) row += " " + inCell(std::move(cell)) + " |";
    cell.clear();
  }
  void endRow() {
    out += "|" + row + "\n";
    row.clear();
  }
  void open() {   // a text box stands inside a paragraph: that one's words so far are a paragraph of their own
    if (!trimmed(para).empty()) paragraph();
    para.clear();
    before.clear();
  }
  void paragraph() {
    if (table) cell += cell.size() <= max ? para + "\n" : string();
    else if (!trimmed(para).empty()) out += before + para + "\n";
    para.clear();
    before.clear();
  }
};

// ---- Word ------------------------------------------------------------------------------------------------------------

// The heading level of each paragraph style by its id: the id is the language's own ("berschrift1"), the name is not.
std::map<string, int> headingStyles(Reader& r, const string& part) {
  std::map<string, int> level;
  string id;
  r.walkIfThere(part, [&](Xml& x) {
    if (x.start("style")) id = x.attr("styleId");
    if (!x.start("name") || id.empty()) return;
    string name = x.attr("val");
    for (char& c : name) c = char(std::tolower(uint8_t(c)));
    if (name == "title") level[id] = 1;
    if (starts(name, "heading ") && name.size() == 9 && name[8] >= '1' && name[8] <= '9') level[id] = name[8] - '0';
    id.clear();   // a style has one name
    if (level.size() > kDocListMax) r.fail(No::TooLarge);
  });
  return level;
}

// The footnotes or the comments, each with its number or its writer.
void readAside(Reader& r, const string& part, const char* item, const char* title) {
  string all;
  Flow flow(all, r.max);
  string head;
  bool any = false;
  r.walkIfThere(part, [&](Xml& x) {
    if (x.start(item)) {
      const bool note = string_view(item) == "footnote";
      head = note ? "[^" + x.attr("id") + "]: " : x.attr("author") + ": ";
      if (note && !x.attr("type").empty()) head.clear();   // the line between text and footnotes
      all.clear();
      return;
    }
    flow.take(x);
    if (!x.end(item)) return;
    const string words = inCell(std::move(all));
    all.clear();
    if (head.empty() || words.empty()) return;
    if (!any) r.out += string("\n") + title + "\n";
    any = true;
    r.out += head + words + "\n";
  });
}

void readWord(Reader& r) {
  const string doc = mainPart(r, "word/document.xml");
  const Rels rels = relsOf(r, doc);
  const std::map<string, int> levels = headingStyles(r, ofType(rels, "/styles"));
  Flow flow(r.out, r.max);
  r.walk(doc, [&](Xml& x) {
    flow.take(x);
    if (x.start("pStyle")) {
      const auto it = levels.find(x.attr("val"));
      if (it != levels.end()) flow.before = string(size_t(it->second), '#') + " ";
    } else if (x.start("numPr") && flow.before.empty()) {
      flow.before = "- ";
    } else if (x.start("footnoteReference")) {
      flow.para += "[^" + x.attr("id") + "]";
    }
  });
  readAside(r, ofType(rels, "/footnotes"), "footnote", "Footnotes:");
  readAside(r, ofType(rels, "/comments"), "comment", "Comments:");
  r.words = r.out.find_first_not_of(" \t\r\n") != string::npos;
}

// ---- PowerPoint ------------------------------------------------------------------------------------------------------

// One slide's or its notes' words, without the number, the date and the footer that every slide repeats.
void readShapes(Reader& r, const string& part) {
  string shape;
  Flow flow(shape, r.max);
  bool repeated = false;
  r.walk(part, [&](Xml& x) {
    if (x.start("sp")) repeated = false;
    if (x.start("ph")) {
      const string type = x.attr("type");
      repeated = type == "sldNum" || type == "dt" || type == "ftr";
    }
    flow.take(x);
    if (!x.end("sp") && !x.end("graphicFrame")) return;
    if (!repeated) r.out += shape;
    r.words = r.words || (!repeated && !shape.empty());
    shape.clear();
    repeated = false;
  });
}

void readSlides(Reader& r) {
  const string deck = mainPart(r, "ppt/presentation.xml");
  const Rels rels = relsOf(r, deck);
  std::vector<const string*> slides;
  if (!r.walk(deck, [&](Xml& x) {
        if (x.start("sldId")) slides.push_back(targetOf(rels, x.attr("r:id")));
        if (slides.size() > kDocListMax) r.fail(No::TooLarge);
      }))
    return;
  for (size_t i = 0; i < slides.size() && r.no == No::None && !r.full(); ++i) {
    if (!slides[i] || !r.zip.has(*slides[i])) continue;
    r.out += (i ? "\nSlide " : "Slide ") + std::to_string(i + 1) + "\n";
    readShapes(r, *slides[i]);
    const string notes = ofType(relsOf(r, *slides[i]), "/notesSlide");   // a slide has one page of them
    if (notes.empty()) continue;
    const size_t before = r.out.size();
    r.out += "Notes:\n";
    readShapes(r, notes);
    if (r.out.size() == before + 7) r.out.resize(before);
  }
}

// ---- Excel -----------------------------------------------------------------------------------------------------------

enum class Shown : uint8_t { Number, Date, Time, Both };   // how a cell's number reads

// A number format without what it prints as it stands (in quotes, behind a backslash) and without its brackets; its first
// part alone, the one for numbers above zero.
string formatLetters(const string& format) {
  string out;
  char until = 0;
  for (size_t i = 0; i < format.size(); ++i) {
    const char c = format[i];
    if (until) until = c == until ? 0 : until;
    else if (c == ';') break;
    else if (c == '\\') ++i;
    else if (c == '"' || c == '[') until = c == '[' ? ']' : '"';
    else out += char(std::tolower(uint8_t(c)));
  }
  return out;
}
// A number format of the file's own. "[h]:mm" is a length of time, not a time of day: it stays a number.
Shown shownAs(const string& format) {
  for (const char* length : {"[h", "[m", "[s", "[H", "[M", "[S"})
    if (const size_t at = format.find(length); at != string::npos && format.find(']', at) <= at + 3) return Shown::Number;
  const string f = formatLetters(format);
  const bool date = f.find_first_of("yd") != string::npos, time = f.find_first_of("hs") != string::npos;
  return date && time ? Shown::Both : date ? Shown::Date : time ? Shown::Time : Shown::Number;
}
Shown builtinFormat(int id) {
  if ((id >= 14 && id <= 17) || (id >= 27 && id <= 31) || id == 36 || (id >= 50 && id <= 58)) return Shown::Date;
  if (id >= 18 && id <= 21) return Shown::Time;
  return id == 22 ? Shown::Both : Shown::Number;
}

struct Book {
  // The texts the sheets name by number, one behind the other, and where each ends: a text of its own each would take
  // six times the memory of a book of empty ones.
  string texts;
  std::vector<uint32_t> ends;
  std::vector<Shown> styles;     // by a cell's style number
  bool from1904 = false;

  size_t last() const { return ends.empty() ? 0 : ends.back(); }
  string text(size_t i) const {
    const size_t from = i ? ends[i - 1] : 0;
    return texts.substr(from, ends[i] - from);
  }
};

void readStrings(Reader& r, Book& book, const string& part) {
  bool words = false;
  int reading = 0;   // inside a phonetic hint (rPh), which is not the text
  r.walkIfThere(part, [&](Xml& x) {
    if (x.start("si")) book.texts.resize(book.last());
    if (x.end("si")) book.ends.push_back(uint32_t(book.texts.size()));
    if (book.ends.size() > kDocStringsMax) r.fail(No::TooLarge);
    if (x.start("rPh")) ++reading;
    if (x.end("rPh")) --reading;
    if (x.name == "t" && x.is != Xml::Is::Text) words = x.is == Xml::Is::Start;
    if (x.is == Xml::Is::Text && words && !reading) book.texts += x.text(r.max);
  });
}
void readStyles(Reader& r, Book& book, const string& part) {
  std::map<int, Shown> own;
  bool cells = false;
  r.walkIfThere(part, [&](Xml& x) {
    if (x.start("numFmt")) own[std::atoi(x.attr("numFmtId").c_str())] = shownAs(x.attr("formatCode"));
    if (own.size() > kDocListMax) r.fail(No::TooLarge);
    if (x.name == "cellXfs" && x.is != Xml::Is::Text) cells = x.is == Xml::Is::Start;
    if (!cells || !x.start("xf")) return;
    const int id = std::atoi(x.attr("numFmtId").c_str());
    book.styles.push_back(own.count(id) ? own[id] : builtinFormat(id));
  });
}

// "2026-12-31", "2026-12-31 14:05", "14:05:30" of the days since the turn of 1900 (or 1904) Excel counts in.
string dateText(double days, Shown as, bool from1904) {
  if (!(days >= 0 && days <= 2958466)) return string();   // past the year 9999, or no number at all
  long long s = std::llround(days * 86400.0);
  long day = long(s / 86400);
  s %= 86400;
  char buf[40] = {};
  size_t n = 0;
  if (as != Shown::Time) {
    day -= from1904 ? 24107 : day < 60 ? 25568 : 25569;   // to 1970; Excel's 1900 has a 29 February that never was
    const long z = day + 719468, era = (z >= 0 ? z : z - 146096) / 146097;   // the calendar's way back (Hinnant, civil_from_days)
    const unsigned doe = unsigned(z - era * 146097), yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    const unsigned d = doy - (153 * mp + 2) / 5 + 1, m = mp < 10 ? mp + 3 : mp - 9;
    n = size_t(std::snprintf(buf, sizeof buf, "%04ld-%02u-%02u", long(yoe) + era * 400 + (m <= 2), m, d));
  }
  if (as != Shown::Date && (as == Shown::Time || s)) {
    const int h = int(s / 3600), min = int(s / 60 % 60), sec = int(s % 60);
    n += size_t(std::snprintf(buf + n, sizeof buf - n, "%s%02d:%02d", n ? " " : "", h, min));
    if (sec) std::snprintf(buf + n, sizeof buf - n, ":%02d", sec);
  }
  return buf;
}
string numberText(const string& raw, Shown as, bool from1904) {
  char* end = nullptr;
  const double v = std::strtod(raw.c_str(), &end);
  if (raw.empty() || *end) return raw;
  if (as != Shown::Number) {
    const string date = dateText(v, as, from1904);
    if (!date.empty()) return date;
  }
  char buf[32];
  std::snprintf(buf, sizeof buf, "%.15g", v);   // what Excel shows: 0.1 + 0.2 is 0.3
  return buf;
}

string csvField(const string& s) {
  if (s.find_first_of(",\"\r\n") == string::npos) return s;
  string out = "\"";
  for (const char c : s) out += c == '"' ? string("\"\"") : string(1, c);
  return out + "\"";
}

// The column of "BC12", from 0; `next` where the cell names none.
size_t columnOf(const string& ref, size_t next) {
  size_t n = 0;
  for (const char c : ref) {
    if (c < 'A' || c > 'Z') break;
    n = n * 26 + size_t(c - 'A' + 1);
  }
  return n && n <= 16384 ? n - 1 : next;
}

struct Sheet {
  const Book& book;
  string& out;
  const size_t max;   // as Flow's
  bool any = false;   // a cell with something in it
  size_t next = 0;   // the column of the next field
  string ref, type, value, formula, words;
  size_t style = 0;
  string* into = nullptr;

  Sheet(const Book& b, string& o, size_t most) : book(b), out(o), max(most) {}
  void take(Xml& x) {
    if (x.is == Xml::Is::Text) {
      if (into && into->size() <= max) *into += x.text(max);
    } else if (x.is == Xml::Is::Start) {
      start(x);
    } else {
      into = nullptr;
      if (x.name == "c") cell();
      if (x.name == "row" && next) out += '\n';
    }
  }

 private:
  void start(const Xml& x) {
    if (x.name == "row") next = 0;
    if (x.name == "c") {
      ref = x.attr("r");
      type = x.attr("t");
      style = size_t(std::strtoul(x.attr("s").c_str(), nullptr, 10));
      empty();
    }
    into = x.name == "v" ? &value : x.name == "f" ? &formula : x.name == "t" ? &words : into;
  }
  void empty() { value.clear(), formula.clear(), words.clear(); }
  string shown() const {
    if (type == "s") {
      const size_t i = size_t(std::strtoul(value.c_str(), nullptr, 10));
      return i < book.ends.size() ? book.text(i) : string();
    }
    if (type == "inlineStr") return words;
    if (value.empty()) return formula.empty() ? string() : "=" + formula;   // a program wrote it and nothing computed it
    if (type == "b") return value == "1" ? "TRUE" : "FALSE";
    if (!type.empty() && type != "n") return value;   // a formula's text, an error, a date in words
    return numberText(value, style < book.styles.size() ? book.styles[style] : Shown::Number, book.from1904);
  }
  void cell() {
    const string text = shown();
    empty();   // the end tag may come again without its start
    const size_t at = std::max(columnOf(ref, next), next);
    if (text.empty()) return;
    any = true;
    out.append(at - next + (next ? 1 : 0), ',');
    out += csvField(text);
    next = at + 1;
  }
};

void readSheets(Reader& r) {
  const string main = mainPart(r, "xl/workbook.xml");
  const Rels rels = relsOf(r, main);
  struct Named { string name; const string* part; bool hidden; };
  std::vector<Named> sheets;
  Book book;
  if (!r.walk(main, [&](Xml& x) {
        if (x.start("workbookPr")) book.from1904 = x.attr("date1904") == "1" || x.attr("date1904") == "true";
        if (x.start("sheet")) sheets.push_back({x.attr("name"), targetOf(rels, x.attr("r:id")), !x.attr("state").empty() && x.attr("state") != "visible"});
        if (sheets.size() > kDocListMax) r.fail(No::TooLarge);
      }))
    return;
  readStrings(r, book, ofType(rels, "/sharedStrings"));
  readStyles(r, book, ofType(rels, "/styles"));
  bool any = false;
  for (const Named& s : sheets) {
    if (r.no != No::None || r.full()) return;
    if (!s.part || !starts(*s.part, "xl/worksheets/")) continue;   // a chart on a sheet of its own
    r.out += (any ? "\nSheet: " : "Sheet: ") + s.name + (s.hidden ? " (hidden)" : "") + "\n";
    any = true;
    Sheet sheet(book, r.out, r.max);
    r.walk(*s.part, [&](Xml& x) { sheet.take(x); });
    r.words = r.words || sheet.any;
  }
}

}  // namespace

DocKind docKindForName(string_view name) {
  static constexpr struct { const char* ext; DocKind kind; } kRows[] = {
      {".docx", DocKind::Word},  {".docm", DocKind::Word},  {".dotx", DocKind::Word},
      {".xlsx", DocKind::Excel}, {".xlsm", DocKind::Excel}, {".xltx", DocKind::Excel},
      {".pptx", DocKind::PowerPoint}, {".pptm", DocKind::PowerPoint}, {".ppsx", DocKind::PowerPoint}};
  string low(name.substr(name.size() > 5 ? name.size() - 5 : 0));
  for (char& c : low) c = char(std::tolower(uint8_t(c)));
  for (const auto& row : kRows)
    if (low == row.ext) return row.kind;
  return DocKind::None;
}

DocText docText(DocKind kind, string_view bytes, size_t maxText) {
  DocText t;
  Zip zip(bytes);
  t.no = kind == DocKind::None ? No::Damaged : zip.open();
  if (!t.ok()) return t;
  Reader r{zip, maxText, string()};
  if (kind == DocKind::Word) readWord(r);
  else if (kind == DocKind::Excel) readSheets(r);
  else readSlides(r);
  t.no = r.no;
  if (!t.ok()) return t;
  t.cut = r.full();
  if (!t.cut && !r.words) return t.no = No::NoWords, t;
  t.text = std::move(r.out);
  if (!t.cut) return t;
  size_t at = maxText;
  while (at && (uint8_t(t.text[at]) & 0xC0) == 0x80) --at;   // never inside a character
  t.text.resize(at);
  t.text.shrink_to_fit();   // the caller keeps it
  return t;
}

}  // namespace nimbus::orch
#endif
