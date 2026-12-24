// long_answer.cpp - see long_answer.h (lane E2-BIG1).
#include "nimbus/harness/long_answer.h"

#include <cstring>

namespace agent {

namespace {
constexpr size_t kKeepLeast = 4096;
constexpr size_t kMarkRoom = 16;   // over the length of a mark: a string loses more than its mark takes
}  // namespace

bool LongAnswer::add(const char* p, size_t n) {
  arrived_ += n;
  if (std::memchr(p, kCutMark, n)) return false;   // no JSON string holds one: every mark in the body is this reader's own
  if (!keep_ && b_.size() + n <= limit_) {
    b_.append(p, n);
    return true;
  }
  while (b_.size() + n + kMarkRoom > limit_) {
    if (shorten()) continue;
    full_ = true;
    return false;
  }
  w_ = b_.size();
  b_.resize(w_ + n + kMarkRoom);
  for (size_t i = 0; i < n; ++i) put(p[i]);
  b_.resize(w_);
  return true;
}

// The body once more from its start, written over itself, its strings at three quarters of what they may hold now (at first
// half the limit): in small steps, so that no string is cut that the longer ones could have made room for (review B1).
bool LongAnswer::shorten() {
  const size_t keep = keep_ ? keep_ / 4 * 3 : limit_ / 2, end = b_.size();
  if (keep < kKeepLeast) return false;
  const bool open = in_ && cut_;   // the string that still arrives has lost some already: it goes on where it stood
  const size_t lost = open ? len_ - (w_ - from_) : 0;
  const uint8_t esc = esc_;
  const bool high = high_;
  keep_ = keep;
  w_ = 0;
  depth_ = 0;
  in_ = false;
  for (size_t r = 0; r < end; ++r) put(b_[r]);
  if (open) {
    cut_ = true;
    len_ += lost;
    esc_ = esc;
    high_ = high;
  }
  b_.resize(w_);
  return true;
}

void LongAnswer::put(char c) {
  if (!in_) {
    b_[w_++] = c;
    if (c == '{' || c == '[') ++depth_;
    if (c == '}' || c == ']') --depth_;
    if (c != '"') return;
    in_ = true;
    cut_ = marked_ = high_ = false;
    esc_ = 0;
    len_ = before_ = 0;
    from_ = safe_ = w_;
    return;
  }
  inString(c);
}

void LongAnswer::inString(char c) {
  if (!esc_ && c == '"') return close();
  if (!esc_ && c == kCutMark) {
    marked_ = true;
    return;
  }
  if (marked_ && c >= '0' && c <= '9') {
    before_ = before_ * 10 + (size_t)(c - '0');
    return;
  }
  if (!cut_ && !esc_ && !high_ && (c & 0xC0) != 0x80 && w_ - from_ <= keep_) safe_ = w_;
  escaped(c);
  ++len_;
  if (cut_) return;
  b_[w_++] = c;
  if (w_ - from_ <= keep_ + kMarkRoom) return;
  cut_ = true;
  w_ = safe_;
}

// Where this byte stands in an escape, and whether the escape is the first half of a surrogate pair (\uD800 to \uDBFF).
void LongAnswer::escaped(char c) {
  if (!esc_) {
    if (c == '\\') esc_ = 1;
    else high_ = false;
  } else if (esc_ == 1) {
    esc_ = c == 'u' ? 5 : 0;
    high_ = false;
  } else {
    if (esc_ == 5) high_ = (c | 0x20) == 'd';
    if (esc_ == 4) high_ = high_ && (c == '8' || c == '9' || (c | 0x20) == 'a' || (c | 0x20) == 'b');
    esc_ = esc_ == 2 ? 0 : esc_ - 1;
  }
}

void LongAnswer::close() {
  in_ = false;
  if (cut_ || marked_) {
    size_t lost = len_ - (w_ - from_) + before_, n = 0;
    char digits[20];
    do digits[n++] = (char)('0' + lost % 10);
    while (lost /= 10);
    b_[w_++] = kCutMark;
    while (n) b_[w_++] = digits[--n];
  }
  b_[w_++] = '"';
}

}  // namespace agent
