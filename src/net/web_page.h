#pragma once

// web_page - the answers of the page routes: GET / (the HTML and its script tag), GET /app.js
// (the page script) and GET /logo.svg (the mark). See web_page.cpp.

class AsyncWebServerRequest;

namespace nimbus::net {

void sendConfigPage(AsyncWebServerRequest* r);
void sendPageScript(AsyncWebServerRequest* r);
void sendLogo(AsyncWebServerRequest* r);

}  // namespace nimbus::net
