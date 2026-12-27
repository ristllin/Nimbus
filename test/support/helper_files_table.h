#pragma once
// helper_files_table (lane E2-SUB1): every kind of file a helper can be given, times every provider that can run it. One table
// for the job engine (test_plain_helper_files) and the hosted daemon (nimbusd/tests/test_engine2_sub1.cpp): each cell says
// either that the file's own bytes are in the request that starts the run, or the words of the answer that says why nothing
// was sent. A kind or a provider without its cells fails.
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace helper_table {

// ---- the kinds ---------------------------------------------------------------------------------------------------------------

struct Kind {
  std::string id;      // of the row
  std::string name;    // as the assistant names it
  std::string bytes;   // "" with `there`: an empty file
  bool there = true;       // on the card
  bool others = false;     // another person's
  bool photo = false;      // stored under its ref with a message of the chat, not a file by name
  bool media = false;      // a part of its own, not in the brief's text
  bool marked = false;     // a stored photo asked for as the chat shows it, not by "p<ref>"
};

// What the assistant writes in `files` for it; the request, the answer and the reasons always say `name`.
inline std::string asked(const Kind& k) { return k.marked ? "[image 1/1 ref=" + k.name.substr(1) + "]" : k.name; }

inline std::string filled(const std::string& head, size_t n) {
  std::string s = head;
  for (size_t i = s.size(); i < n; ++i) s += (char)(uint8_t)(i * 37 + (i >> 8) * 11);
  return s;
}
// Lines with everything a JSON string escapes, and characters of two to four bytes.
inline std::string prose(size_t n) {
  static const std::string kLine = "Said \"yes\" \\ no\tthen\r\n\x01 caf\xC3\xA9, \xE2\x82\xAC 5, \xF0\x9F\x8C\x99\n";
  std::string s;
  while (s.size() + kLine.size() + 12 < n) s += std::to_string(s.size()) + ": " + kLine;
  return s + std::string(n - s.size(), '.');
}

inline constexpr char kRef[] = "0123456789abcdef";

inline const std::vector<Kind>& kinds() {
  static const std::string png("\x89PNG\r\n\x1A\n", 8), webp("RIFF\x10\x27\0\0WEBPVP8 ", 16), jpg("\xFF\xD8\xFF\xE0\0\x10JFIF\0", 11),
      elf("\x7F" "ELF\2\1\1\0", 8), gif("GIF89a\x40\0\x40\0\0\0\0", 13),
      moving = gif + std::string("\x21\xFF\x0BNETSCAPE2.0\3\1\0\0\0", 19);
  static const std::vector<Kind> k = {
      {"jpg", "house/front.jpg", filled(jpg, 150001), true, false, false, true},
      {"png", "house/plan.png", filled(png, 40000), true, false, false, true},
      {"webp", "house/roof.webp", filled(webp, 30002), true, false, false, true},
      {"gif", "house/door.gif", filled(gif, 9000), true, false, false, true},
      {"movinggif", "house/gate.gif", filled(moving, 9000)},
      {"pdf", "house/deed.pdf", filled("%PDF-1.7\n", 90000), true, false, false, true},
      {"md", "house/notes.md", prose(3000)},
      {"csv", "house/costs.csv", "item,eur\nroof,\"12,000\"\ndoor,800\n"},
      {"source", "house/heat.py", "def heat(t):\n\treturn t * 1.5  # \"warm\"\n"},
      {"text100k", "house/log.txt", prose(100 * 1024)},
      {"binary", "house/tool.bin", filled(elf, 5000)},
      {"empty", "house/empty.md", ""},
      {"missing", "house/none.md", "", false},
      {"others", "diary/secret.md", "not yours", true, true},
      {"ref", std::string("p") + kRef, filled(jpg, 20000), true, false, true, true},
      {"refmark", std::string("p") + kRef, filled(jpg, 21000), true, false, true, true, true},
  };
  return k;
}

// ---- the cells ---------------------------------------------------------------------------------------------------------------

// "" = its bytes are in the request; else words of the refusal.
using Row = std::map<std::string, std::string>;   // provider -> cell

inline const std::map<std::string, Row>& cells() {
  static const Row all = {{"anthropic", ""}, {"openai", ""}, {"mistral", ""}, {"zai", ""}, {"cumulo", ""}, {"custom", ""}};
  const auto none = [](const char* why) {
    Row r = all;
    for (auto& c : r) c.second = why;
    return r;
  };
  static const char kBlind[] = "sees no photos", kNoPdf[] = "no PDF can be sent there", kForm[] = "takes no photo of this type";
  static const Row photo = {{"anthropic", ""}, {"openai", ""}, {"mistral", ""}, {"zai", ""}, {"cumulo", ""}, {"custom", kBlind}};
  static const Row webp = {{"anthropic", ""}, {"openai", ""}, {"mistral", ""}, {"zai", kForm}, {"cumulo", ""}, {"custom", kBlind}};
  static const Row pdf = {{"anthropic", ""}, {"openai", ""}, {"mistral", kNoPdf}, {"zai", ""}, {"cumulo", ""}, {"custom", kNoPdf}};
  static const std::map<std::string, Row> t = {
      {"jpg", photo}, {"png", photo}, {"webp", webp}, {"gif", webp}, {"pdf", pdf}, {"ref", photo}, {"refmark", photo},
      {"md", all}, {"csv", all}, {"source", all}, {"text100k", all},
      {"binary", none("cannot go to a helper")}, {"movinggif", none("cannot go to a helper")}, {"empty", none("the file is empty")},
      {"missing", none("no such file")}, {"others", none("no such file")},
  };
  return t;
}

// ---- what a request holds ----------------------------------------------------------------------------------------------------

// The JSON string whose characters begin at `at`, decoded, up to its closing quote.
inline std::string jsonText(const std::string& body, size_t at) {
  std::string out;
  for (; at < body.size() && body[at] != '"'; ++at) {
    if (body[at] != '\\') { out += body[at]; continue; }
    const char c = body[++at];
    if (c == 'u') out += (char)std::stoi(body.substr(at + 1, 4), nullptr, 16), at += 4;
    else out += c == 'n' ? '\n' : c == 't' ? '\t' : c == 'r' ? '\r' : c == 'b' ? '\b' : c == 'f' ? '\f' : c;
  }
  return out;
}

inline std::string fromBase64(const std::string& body, size_t at) {
  static const std::string kSet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  uint32_t acc = 0;
  int bits = 0;
  for (size_t v; at < body.size() && (v = kSet.find(body[at])) != std::string::npos; ++at) {
    acc = acc << 6 | (uint32_t)v, bits += 6;
    if (bits >= 8) out += (char)(uint8_t)(acc >> (bits -= 8));
  }
  return out;
}

// The bytes of `k` as the request holds them behind the line that names it; "" when it does not name it.
inline std::string bytesIn(const std::string& body, const Kind& k) {
  const std::string line = "[ATTACHED: " + k.name + "]";
  const size_t at = body.find(line);
  if (at == std::string::npos) return std::string();
  const size_t from = at + line.size();
  if (!k.media) return body.compare(from, 2, "\\n") ? std::string() : jsonText(body, from + 2);
  const size_t part = body.find('{', from);   // the part right behind its line
  const size_t data = body.find("base64,", part), plain = body.find("\"data\":\"", part);
  const size_t b = data < plain ? data + 7 : plain == std::string::npos ? plain : plain + 8;
  return b == std::string::npos ? std::string() : fromBase64(body, b);
}

// The request with each long run of base64 as "<n>": its shape, short enough to read.
inline std::string shapeOf(const std::string& body) {
  std::string out;
  for (size_t i = 0; i < body.size();) {
    size_t j = i;
    while (j < body.size() && (isalnum((unsigned char)body[j]) || body[j] == '+' || body[j] == '/' || body[j] == '=')) ++j;
    if (j - i > 200) out += "<" + std::to_string(j - i) + ">";
    else out.append(body, i, j - i);
    if (j < body.size()) out += body[j++];
    i = j;
  }
  return out;
}

}  // namespace helper_table
