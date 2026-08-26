// SPDX-License-Identifier: BSL-1.0
#pragma once
#include <esp_http_server.h>
namespace stackchan::wifi_config::d2b_http {
// Transactional D2B registration for the already running port-80 server.
// False means no D2B URI or task was retained.
bool register_routes(httpd_handle_t server);
void session_close(httpd_handle_t server, int fd);
} // namespace stackchan::wifi_config::d2b_http
