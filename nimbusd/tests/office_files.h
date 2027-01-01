#pragma once
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

// Word, Excel and PowerPoint files for the offline tests (lane E2-HAB1): a zip written here with its parts as they are, and
// one that a real program packed.
namespace ndtest {

inline uint32_t zipCrc(const std::string& s) {
  uint32_t c = 0xffffffffu;
  for (const char ch : s) {
    c ^= uint8_t(ch);
    for (int k = 0; k < 8; ++k) c = (c >> 1) ^ (c & 1 ? 0xedb88320u : 0);
  }
  return ~c;
}

using Parts = std::vector<std::pair<std::string, std::string>>;   // name, content

// `size`: the unpacked size the directory names for every part, 0 for the true one. `flags`: 1 = encrypted.
inline std::string zipOf(const Parts& parts, uint32_t size = 0, int flags = 0) {
  std::string out, dir;
  const auto put = [](std::string& to, uint32_t v, int bytes) {
    for (int i = 0; i < bytes; ++i) to += char(v >> (8 * i));
  };
  for (const auto& p : parts) {
    const uint32_t at = uint32_t(out.size()), crc = zipCrc(p.second), n = uint32_t(p.second.size());
    put(out, 0x04034b50, 4);
    put(out, 20, 2), put(out, uint32_t(flags), 2), put(out, 0, 2), put(out, 0, 4);
    put(out, crc, 4), put(out, n, 4), put(out, n, 4);
    put(out, uint32_t(p.first.size()), 2), put(out, 0, 2);
    out += p.first + p.second;
    put(dir, 0x02014b50, 4);
    put(dir, 20, 2), put(dir, 20, 2), put(dir, uint32_t(flags), 2), put(dir, 0, 2), put(dir, 0, 4);
    put(dir, crc, 4), put(dir, n, 4), put(dir, size ? size : n, 4);
    put(dir, uint32_t(p.first.size()), 2), put(dir, 0, 2), put(dir, 0, 2), put(dir, 0, 2), put(dir, 0, 2), put(dir, 0, 4);
    put(dir, at, 4);
    dir += p.first;
  }
  const uint32_t at = uint32_t(out.size());
  out += dir;
  put(out, 0x06054b50, 4), put(out, 0, 4);
  put(out, uint32_t(parts.size()), 2), put(out, uint32_t(parts.size()), 2);
  put(out, uint32_t(dir.size()), 4), put(out, at, 4), put(out, 0, 2);
  return out;
}

inline std::string rels(const Parts& idTypeTarget) {   // {"rId1 styles", "styles.xml"}
  std::string s = "<?xml version=\"1.0\"?><Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">";
  for (const auto& r : idTypeTarget) {
    const size_t gap = r.first.find(' ');
    s += "<Relationship Id=\"" + r.first.substr(0, gap) +
         "\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/" + r.first.substr(gap + 1) +
         "\" Target=\"" + r.second + "\"/>";
  }
  return s + "</Relationships>";
}

// A Word file with one paragraph, enough for the tests of what happens to a file.
inline std::string wordFile(const std::string& words) {
  return zipOf({{"word/document.xml", "<w:document><w:body><w:p><w:r><w:t>" + words + "</w:t></w:r></w:p></w:body></w:document>"}});
}

// Written by macOS's textutil, packed with deflate: a heading, a paragraph with an entity and an umlaut, a list, a table.
inline constexpr char kRealWordB64[] =
    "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"
    "LnhtbFBLBQYAAAAACAAIAAICAABIDAAAAAA="
    ;

}  // namespace ndtest
