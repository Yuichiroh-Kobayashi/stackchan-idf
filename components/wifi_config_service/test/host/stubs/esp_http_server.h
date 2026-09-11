// SPDX-FileCopyrightText: 2026 Kenta IDA <fuga@fugafuga.org>
// SPDX-License-Identifier: BSL-1.0
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef void* httpd_handle_t;
typedef enum {HTTPD_WS_TYPE_CONTINUE=0,HTTPD_WS_TYPE_TEXT=1,HTTPD_WS_TYPE_BINARY=2,HTTPD_WS_TYPE_CLOSE=8,HTTPD_WS_TYPE_PING=9,HTTPD_WS_TYPE_PONG=10} httpd_ws_type_t;
typedef struct {bool final; bool fragmented; httpd_ws_type_t type; uint8_t* payload; size_t len;} httpd_ws_frame_t;
typedef enum {HTTPD_WS_CLIENT_INVALID,HTTPD_WS_CLIENT_HTTP,HTTPD_WS_CLIENT_WEBSOCKET} httpd_ws_client_info_t;
typedef struct httpd_req {httpd_handle_t handle; int method; void* aux;} httpd_req_t;
typedef int (*httpd_recv_func_t)(httpd_handle_t,int,char*,size_t,int);
typedef int (*httpd_send_func_t)(httpd_handle_t,int,const char*,size_t,int);
typedef void (*transfer_complete_cb)(esp_err_t,int,void*);
typedef struct {const char* uri; int method; esp_err_t (*handler)(httpd_req_t*); void* user_ctx; bool is_websocket; bool handle_ws_control_frames; const char* supported_subprotocol; esp_err_t (*ws_pre_handshake_cb)(httpd_req_t*);} httpd_uri_t;
#define HTTP_GET 1
#define HTTPD_SOCK_ERR_TIMEOUT -3
#define HTTPD_SOCK_ERR_FAIL -1
int httpd_req_to_sockfd(httpd_req_t*);
esp_err_t httpd_ws_recv_frame(httpd_req_t*,httpd_ws_frame_t*,size_t);
esp_err_t httpd_ws_send_frame(httpd_req_t*,httpd_ws_frame_t*);
esp_err_t httpd_ws_send_frame_async(httpd_handle_t,int,httpd_ws_frame_t*);
httpd_ws_client_info_t httpd_ws_get_fd_info(httpd_handle_t,int);
esp_err_t httpd_sess_set_recv_override(httpd_handle_t,int,httpd_recv_func_t);
esp_err_t httpd_sess_trigger_close(httpd_handle_t,int);
esp_err_t httpd_queue_work(httpd_handle_t,void(*)(void*),void*);
esp_err_t httpd_register_uri_handler(httpd_handle_t,const httpd_uri_t*);
esp_err_t httpd_unregister_uri_handler(httpd_handle_t,const char*,int);
esp_err_t httpd_resp_set_type(httpd_req_t*,const char*);
esp_err_t httpd_resp_set_hdr(httpd_req_t*,const char*,const char*);
esp_err_t httpd_resp_set_status(httpd_req_t*,const char*);
esp_err_t httpd_resp_send(httpd_req_t*,const char*,size_t);
esp_err_t httpd_resp_sendstr(httpd_req_t*,const char*);
esp_err_t httpd_req_get_hdr_value_str(httpd_req_t*,const char*,char*,size_t);
#ifdef __cplusplus
}
#endif
