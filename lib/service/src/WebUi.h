#pragma once

#include <stddef.h>

// Web pages, embedded into the firmware at build time (board_build.embed_txtfiles in
// platformio.ini): web/index.html (status, settings, service mode) and web/wetter.html (only the
// measured values). Self-contained: no external fonts, scripts or CDNs, they must work without
// internet. Talks to the REST API described in ServiceMode.h.

extern const char webIndexHtmlStart[] asm("_binary_web_index_html_start");
extern const char webIndexHtmlEnd[] asm("_binary_web_index_html_end");
extern const char webWeatherHtmlStart[] asm("_binary_web_wetter_html_start");
extern const char webWeatherHtmlEnd[] asm("_binary_web_wetter_html_end");

namespace webui {

inline const char* indexHtml() { return webIndexHtmlStart; }
// embed_txtfiles appends a terminating 0 byte, which is not part of the page.
inline size_t indexHtmlLen() { return static_cast<size_t>(webIndexHtmlEnd - webIndexHtmlStart) - 1; }
inline const char* weatherHtml() { return webWeatherHtmlStart; }
inline size_t weatherHtmlLen() { return static_cast<size_t>(webWeatherHtmlEnd - webWeatherHtmlStart) - 1; }

}  // namespace webui
