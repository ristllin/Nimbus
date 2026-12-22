// The calls of the including file's reader, nimbus::docs as that file sees it.
static bool readIt(const std::string& id, std::string& out) {
  const auto* s = nimbus::docs::find(id);
  return s && nimbus::docs::appendBody(*s, out);
}
static std::vector<Hit> searchIt(const std::string& q, size_t max) {
  std::vector<nimbus::docs::DocHit> hits(max);
  const size_t n = nimbus::docs::search(q, hits.data(), max);
  std::vector<Hit> out;
  for (size_t i = 0; n != nimbus::docs::kUnread && i < n; i++) out.push_back({hits[i].section->id, hits[i].snippet});
  return out;
}
static PackUnderTest packUnderTest(const char* name) {
  PackUnderTest p{name, {}, &nimbus::docs::sectionCount, [](size_t i) { return nimbus::docs::section(i).id; },
                  [](size_t i) { return nimbus::docs::section(i).title; }, &readIt, &searchIt};
  for (const nimbus::docs::DocText& t : nimbus::docs::kDocsTexts) p.texts.push_back({t.id, t.title, t.body});
  return p;
}
