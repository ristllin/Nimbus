// The wire of each dialect (plain/wire.h), lane RB-B0a. Router design section 2 C13 (lane E2-R4a):
// each codec lane changes its own one line below, and no two of those lines are next to each other:
// the Responses codec (R7) its case line, the Chat codec (R6) the pending line under its case (Flat
// maps there).
#include "nimbus/harness/plain/wire.h"

#include <cctype>

#include "nimbus/orch/tx/rules.h"

namespace agent {
namespace plain {

// Each codec's file defines its own; the two not yet built are declared here so their lanes change
// only their case line.
const WireCodec& responsesWire();   // providers/plain_wire_openai.cpp (lane R7)
const WireCodec& anthropicWire();   // providers/plain_wire_anthropic.cpp (render RB-W1a, parse RB-W1b)
const WireCodec& chatWire();        // providers/plain_wire_chat.cpp (lane R6)

namespace {
Status found(const WireCodec& w, const WireCodec*& out) {
  out = &w;
  return Status::success();
}
}  // namespace

std::string ranName(const std::string& connector, const std::string& tool) {
  std::string out = connector;
  (out += "__") += tool;
  if (out.size() > 64) out.resize(64);
  for (char& c : out)
    if (!std::isalnum((unsigned char)c) && c != '_' && c != '-') c = '_';
  return out;
}

void addText(ParsedStep& step, const std::string& more) {
  std::string& text = step.text;
  const bool afterCall = !step.ran.empty() && step.ran.back().textBefore == text.size();
  if (afterCall && !text.empty() && !more.empty() && text.back() != '\n' && more.front() != '\n') text += '\n';
  text += more;
}

void sayLeftOut(RanCall& c, uint32_t leftOut) {
  if (!leftOut) return;
  const std::string line = nimbus::orch::tx::textNotKept(leftOut);
  c.result += line;
  c.tail = (uint8_t)line.size();
  c.leftOut = leftOut;
}

Status wireFor(Dialect dialect, const WireCodec*& out) {
  out = nullptr;
  switch (dialect) {
    case Dialect::OpenAIResponses: return found(responsesWire(), out);   // lane R7
    case Dialect::AnthropicMessages: return found(anthropicWire(), out);
    case Dialect::Flat:   // the Chat codec with the row's tools bit off (router design section 2 C10)
    case Dialect::ChatCompletions:   // lane R6
      return found(chatWire(), out);
  }
  return Status::fail(Err::InvalidArgument, "plain::wireFor");
}

Status renderWireFor(Dialect dialect, const WireCodec*& out) {
  return wireFor(dialect, out);   // every landed render belongs to a complete wire
}

}  // namespace plain
}  // namespace agent
