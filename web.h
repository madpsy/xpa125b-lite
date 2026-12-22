// The web page and its API (see README for the endpoints), live status over a WebSocket, and firmware upload.
#pragma once

#include "ptt.h"

namespace web {

void begin();
void loop();
// A PTT transition (or a refused or ignored one): sent to the open pages at once.
void event(const ptt::Event &e);

}  // namespace web
