#pragma once
#include <string>
#include <vector>

// One engine's docs reader and the readable text it must answer. The native build links engine 1's reader
// (lib/core/src/docs_pack.cpp without NIMBUS_ENGINE); engine2_pack.cpp compiles the same file a second time as an
// engine-2 image does, under another namespace name. This header names no docs_pack.h type, so both can include it.
struct ReadableSection {
  const char* id;
  const char* title;
  const char* body;
};
struct PackUnderTest {
  const char* name;
  std::vector<ReadableSection> texts;
  size_t (*count)();
  const char* (*id)(size_t);
  const char* (*title)(size_t);
  bool (*read)(const std::string& id, std::string& out);
  std::vector<std::string> (*search)(const std::string& q, size_t max);
  std::string (*snippet)(const std::string& id, const std::string& q);
};
PackUnderTest engine1Pack();
PackUnderTest engine2Pack();
