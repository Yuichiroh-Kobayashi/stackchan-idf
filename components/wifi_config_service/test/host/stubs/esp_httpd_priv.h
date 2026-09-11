// SPDX-FileCopyrightText: 2026 Kenta IDA <fuga@fugafuga.org>
// SPDX-License-Identifier: BSL-1.0
#pragma once
#include "esp_http_server.h"
#ifdef __cplusplus
extern "C" {
#endif
struct sock_db {int fd; bool ws_handshake_done; bool ws_control_frames; bool ws_close; httpd_send_func_t send_fn; httpd_recv_func_t recv_fn;};
struct httpd_req_aux {struct sock_db* sd; httpd_ws_type_t ws_type; bool ws_final; uint8_t mask_key[4];};
#define HTTPD_RECV_OPT_NONE 0
#define HTTPD_RECV_OPT_BLOCKING 1
struct sock_db* httpd_sess_get(httpd_handle_t,int);
int httpd_recv_with_opt(httpd_req_t*,char*,size_t,int);
int httpd_send(httpd_req_t*,const char*,size_t);
esp_err_t httpd_ws_get_frame_type(httpd_req_t*);
#ifdef __cplusplus
}
#endif
