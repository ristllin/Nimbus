// The body of engine1.cpp and engine2.cpp: the macros above it name the engine's own functions.
#include "page_of_engine.h"

#include "../../include/web_pages.h"
#include "../../src/net/web_page.cpp"

EnginePage PAGE_FN() {
  EnginePage p;
  for (size_t i = 0; i + 1 < CONFIG_HTML_PART_COUNT; i++) p.html += CONFIG_HTML_PARTS[i];
  p.script = CONFIG_HTML_PARTS[CONFIG_HTML_PART_COUNT - 1];
  p.sendPage = &nimbus::net::sendConfigPage;
  p.sendScript = &nimbus::net::sendPageScript;
  p.logo = &nimbus::net::sendLogo;
  return p;
}
