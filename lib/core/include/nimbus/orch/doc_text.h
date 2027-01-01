#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

// doc_text - the words of a Word, Excel or PowerPoint file (docx, xlsx, pptx), as plain text (lane E2-HAB1). Such a file is
// a zip of XML parts; this unpacks the few parts that hold words and walks their tags once.
//   - docx: paragraphs, headings as "# ", list items as "- ", tables as "| a | b |", footnotes and comments at the end;
//   - xlsx: each sheet as CSV under its name, dates as dates, a formula's stored value (or the formula where none is stored);
//   - pptx: each slide under its number, its tables and its speaker notes.
// Pictures, charts, headers and footers are not in the text, and neither is anything a person deleted.
//
// Anybody can send a file, so it is read as hostile: sizes come from the zip's directory and are checked before a byte is
// unpacked (kPartMax a part, kPartsMax together), a part is unpacked into a buffer of its declared size and never past it, its
// checksum must match, a DOCTYPE or an entity of its own refuses the file, nothing is fetched, and tags are walked without
// recursion. A hosted Nimbus only: the host builds alone compile it.
#ifndef ARDUINO
namespace nimbus::orch {

enum class DocKind : uint8_t { None, Word, Excel, PowerPoint };
// By the name's ending, upper or lower case: .docx .docm .dotx, .xlsx .xlsm .xltx, .pptx .pptm .ppsx.
DocKind docKindForName(std::string_view name);

inline constexpr size_t kDocPartMax = 24u * 1024 * 1024;    // one part, unpacked
inline constexpr size_t kDocPartsMax = 48u * 1024 * 1024;   // all parts read of one file, unpacked
inline constexpr size_t kDocEntriesMax = 10000;             // files in the zip
inline constexpr size_t kDocTextMax = 4u * 1024 * 1024;     // the text given back; more is cut, and `cut` says so

struct DocText {
  enum class No : uint8_t {
    None,       // it was read
    Locked,     // password-protected, or the older binary format (.doc, .xls, .ppt) under a new name
    Damaged,    // no zip, a broken part, or a part that is missing
    TooLarge,   // unpacked it passes the limits above
    Unsafe,     // it declares a DOCTYPE or an entity
  };
  std::string text;
  No no = No::None;
  bool cut = false;
  bool ok() const { return no == No::None; }
};
DocText docText(DocKind kind, std::string_view bytes, size_t maxText = kDocTextMax);

}  // namespace nimbus::orch
#endif
