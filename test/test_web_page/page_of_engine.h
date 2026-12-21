#pragma once
#include <ESPAsyncWebServer.h>

#include <string>

// What one engine's image compiles: the page from its fragments (include/web_pages.h, by this compiler) and the
// routes that send the stored bodies (src/net/web_page.cpp). One translation unit per engine (engine1.cpp, engine2.cpp).
struct EnginePage {
  std::string html;      // every fragment but the last
  std::string script;    // the last fragment, with its <script> tags
  void (*sendPage)(AsyncWebServerRequest*);
  void (*sendScript)(AsyncWebServerRequest*);
  void (*logo)(AsyncWebServerRequest*);
};
EnginePage engine1Page();
EnginePage engine2Page();
