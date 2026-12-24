#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

// long_answer.h - a model's answer read into a body of a fixed size (lane E2-BIG1).
//
// A connector the provider runs can put a text of any length into an answer. An answer that fits stays as it came. Only
// where the next bytes would pass the limit are its longest strings shortened, in the body itself and with no second
// buffer: each to half the limit, and again to three quarters of that each time the room runs out, never under 4 KB. What
// still comes of a shortened string is counted and dropped, so the rest of the answer (what the model said, its usage) is read.
//
// It knows JSON strings, not providers. A shortened string ends in kCutMark and the number of its bytes that were left out.
// The mark is a control byte, which no JSON string may hold, so every strict reader refuses it: plain_json_reader.h takes it
// only where a wire allows one, inside a connector's result.

namespace agent {

inline constexpr char kCutMark = '\x1A';

class LongAnswer {
 public:
  LongAnswer(std::string& body, size_t limit) : b_(body), limit_(limit) {}
  // The next bytes of the answer. False: they have no room even so, or hold a raw kCutMark; nothing more is to be read.
  bool add(const char* p, size_t n);
  bool shortened() const { return keep_ != 0; }
  // Why it cannot be read, if it cannot: the device had no room for it, or what it lost was needed. Not of one that was
  // shortened and then broke off, before its last bracket: it would have had room.
  bool tooLong() const { return full_ || (keep_ && !depth_ && !in_); }
  size_t arrived() const { return arrived_; }

 private:
  bool shorten();
  void put(char c);
  void inString(char c);
  void escaped(char c);
  void close();

  std::string& b_;
  const size_t limit_;
  size_t arrived_ = 0;
  size_t keep_ = 0;     // what a string may hold now (0: nothing was shortened yet)
  size_t w_ = 0;        // the body is written up to here
  // The string being read: where it begins, the last place it can end inside keep_ (never in an escape, a character or a
  // surrogate pair), its bytes so far, and what an earlier mark says it lost.
  size_t from_ = 0, safe_ = 0, len_ = 0, before_ = 0;
  bool in_ = false, cut_ = false, marked_ = false;
  bool full_ = false;   // there was no room, with every string at its shortest
  int depth_ = 0;       // the brackets open outside strings, once a string was shortened
  uint8_t esc_ = 0;     // inside an escape: 1 after the backslash, then 5 to 2 for the four digits to come
  bool high_ = false;   // the escape before was the first half of a pair
};

}  // namespace agent
