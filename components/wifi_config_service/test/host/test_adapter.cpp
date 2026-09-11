// SPDX-FileCopyrightText: 2026 Kenta IDA <fuga@fugafuga.org>
// SPDX-License-Identifier: BSL-1.0
// Product adapter + unmodified IDF WebSocket implementation; loopback TCP only.
#include "../../d2b_http_adapter.cpp"
#include "esp_httpd_priv.h"

#include <arpa/inet.h>
#include <cerrno>
#include <chrono>
#include <deque>
#include <fcntl.h>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

#define CHECK(x) do { if (!(x)) throw std::runtime_error(#x); } while (0)

namespace {
struct Harness {
    sock_db socket{};
    std::size_t received{};
    int sends{};
    int fail_send{};
    int releases{};
    bool excluded{};
    bool override_fail{};
    bool release_after_close{};
    std::string pending;
    std::deque<std::pair<void(*)(void*), void*>> work;
} h;
bool legacy{};
constexpr auto hello = R"({"type":"hello","protocol":"d2b-stream","versions":["0.1"]})";
constexpr auto start = R"({"type":"start_stream","stream":"audio-0","profile":"pcm-audio","parameters":{"sample_format":"pcm-s16le-interleaved","channel_count":1,"channel_mask":1,"sample_rate":{"numerator":16000,"denominator":1},"samples_per_frame":256}})";

int receive_socket(httpd_handle_t, int fd, char* bytes, size_t length, int flags)
{
    return static_cast<int>(recv(fd, bytes, length, flags));
}
int send_socket(httpd_handle_t, int fd, const char* bytes, size_t length, int flags)
{
    if (++h.sends == h.fail_send) return -1;
    return static_cast<int>(send(fd, bytes, length, flags | MSG_NOSIGNAL));
}

struct Connection {
    int peer{-1};
    int server{-1};
    httpd_req_aux aux{};
    httpd_req_t req{};
    bool closed{};

    Connection()
    {
        CHECK(!h.excluded);
        h = {};
        const int listener = socket(AF_INET, SOCK_STREAM, 0);
        CHECK(listener >= 0);
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        CHECK(bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0);
        CHECK(listen(listener, 1) == 0);
        socklen_t size = sizeof(address);
        CHECK(getsockname(listener, reinterpret_cast<sockaddr*>(&address), &size) == 0);
        peer = socket(AF_INET, SOCK_STREAM, 0);
        CHECK(connect(peer, reinterpret_cast<sockaddr*>(&address), size) == 0);
        server = accept(listener, nullptr, nullptr);
        close(listener);
        CHECK(server >= 0);
        timeval timeout{1, 0};
        CHECK(setsockopt(peer, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) == 0);
        CHECK(setsockopt(server, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) == 0);
        h.socket = {server, true, false, false, send_socket, receive_socket};
        aux.sd = &h.socket;
        req = {&h, HTTP_GET, &aux};
        using namespace stackchan::wifi_config::d2b_http;
        CHECK(pre_handshake(&req) == ESP_OK);
        CHECK(stream(&req) == ESP_OK);
        CHECK(g.lifecycle.connected() && h.excluded);
        req.method = 0;
    }
    void finish()
    {
        if (closed) return;
        stackchan::wifi_config::d2b_http::session_close(&h, server);
        closed = true;
        CHECK(!stackchan::wifi_config::d2b_http::g.lifecycle.connected());
        CHECK(!h.excluded && h.releases == 1);
        if (!legacy) CHECK(h.release_after_close);
    }
    ~Connection()
    {
        if (!closed) stackchan::wifi_config::d2b_http::session_close(&h, server);
        close(peer);
    }
    static std::string wire(int opcode, std::string_view payload, bool final = true,
                            std::size_t claimed = 0)
    {
        std::string bytes;
        bytes += static_cast<char>(opcode | (final ? 128 : 0));
        const auto n = claimed ? claimed : payload.size();
        if (n < 126) bytes += static_cast<char>(128 | n);
        else if (n <= 65535) {
            bytes += static_cast<char>(128 | 126);
            bytes += static_cast<char>(n >> 8);
            bytes += static_cast<char>(n);
        } else {
            bytes += static_cast<char>(128 | 127);
            for (int shift = 56; shift >= 0; shift -= 8) bytes += static_cast<char>(n >> shift);
        }
        constexpr unsigned char mask[] = {0x11, 0x22, 0x33, 0x44};
        bytes.append(reinterpret_cast<const char*>(mask), 4);
        for (std::size_t i = 0; i < payload.size(); ++i) bytes += payload[i] ^ mask[i % 4];
        return bytes;
    }
    esp_err_t dispatch()
    {
        CHECK(httpd_ws_get_frame_type(&req) == ESP_OK);
        esp_err_t result = ESP_OK;
        if (aux.ws_type < HTTPD_WS_TYPE_CLOSE)
            result = stackchan::wifi_config::d2b_http::stream(&req);
        if (result != ESP_OK || aux.ws_type == HTTPD_WS_TYPE_CLOSE) finish();
        return result;
    }
    esp_err_t frame(int opcode, std::string_view payload, bool final = true)
    {
        const auto bytes = wire(opcode, payload, final);
        CHECK(send(peer, bytes.data(), bytes.size(), MSG_NOSIGNAL) == static_cast<int>(bytes.size()));
        return dispatch();
    }
    std::string read_closed()
    {
        CHECK(closed);
        std::string bytes;
        char part[4096];
        int n;
        while ((n = recv(peer, part, sizeof(part), 0)) > 0) bytes.append(part, n);
        CHECK(n == 0 || errno == ECONNRESET);
        return bytes;
    }
};

std::vector<std::pair<int, std::string>> decode(std::string_view bytes)
{
    std::vector<std::pair<int, std::string>> frames;
    while (!bytes.empty()) {
        CHECK(bytes.size() >= 2);
        const int opcode = bytes[0] & 15;
        std::size_t n = bytes[1] & 127;
        std::size_t header = 2;
        if (n == 126) {
            CHECK(bytes.size() >= 4);
            n = (static_cast<unsigned char>(bytes[2]) << 8) | static_cast<unsigned char>(bytes[3]);
            header = 4;
        }
        CHECK(n != 127 && bytes.size() >= header + n);
        frames.emplace_back(opcode, bytes.substr(header, n));
        bytes.remove_prefix(header + n);
    }
    return frames;
}

void rejected(int opcode, std::string payload, const char* code, bool pending = false)
{
    Connection c;
    const auto bytes = Connection::wire(opcode, payload);
    if (pending) h.pending = bytes;
    else CHECK(send(c.peer, bytes.data(), bytes.size(), MSG_NOSIGNAL) == static_cast<int>(bytes.size()));
    CHECK(c.dispatch() == ESP_FAIL);
    const auto frames = decode(c.read_closed());
    CHECK(!frames.empty() && frames.front().first == HTTPD_WS_TYPE_TEXT);
    CHECK(frames.front().second.find(code) != std::string::npos);
    const bool early = opcode == HTTPD_WS_TYPE_BINARY || payload.size() > 2048;
    const auto expected = legacy && early ? bytes.size() - payload.size() : bytes.size();
    CHECK(h.received == expected);
    if (!legacy) CHECK(frames.size() == 2 && frames.back().first == HTTPD_WS_TYPE_CLOSE);
    std::printf("reject opcode=%d length=%zu consumed=%zu error_observed=yes close_frame=%s owner_released=yes\n",
                opcode, payload.size(), h.received - (bytes.size() - payload.size()),
                frames.size() == 2 ? "yes" : "no");
}

void run()
{
    using namespace stackchan::wifi_config::d2b_http;
    CHECK(register_routes(&h));
    rejected(2, "test", "invalid_message");
    rejected(1, std::string(2049, 'x'), "frame_too_large");
    rejected(2, "test", "invalid_message", true); // IDF pending bytes, not just socket bytes
    rejected(1, "{}", "invalid_message");
    rejected(1, start, "invalid_state");
    rejected(1, R"({"type":"hello","protocol":"d2b-stream","versions":["0.1"],"authentication":{"scheme":"pairing-token","token":"test-only"}})", "unauthorized");
    for (int fail = 1; fail <= (legacy ? 2 : 4); ++fail) {
        Connection c;
        h.fail_send = fail;
        CHECK(c.frame(2, "test") == ESP_FAIL);
        CHECK(h.sends == fail);
        CHECK(h.releases == 1);
    }
    std::puts("send header/payload failures: cleanup PASS");
    {
        Connection c;
        auto bytes = Connection::wire(2, "x", true, 4);
        CHECK(send(c.peer, bytes.data(), bytes.size(), MSG_NOSIGNAL) == static_cast<int>(bytes.size()));
        CHECK(shutdown(c.peer, SHUT_WR) == 0);
        CHECK(c.dispatch() == ESP_FAIL);
        CHECK(h.releases == 1);
    }
    {
        Connection c;
        auto bytes = Connection::wire(1, "x", true, 12);
        CHECK(send(c.peer, bytes.data(), bytes.size(), MSG_NOSIGNAL) == static_cast<int>(bytes.size()));
        CHECK(shutdown(c.peer, SHUT_WR) == 0);
        CHECK(c.dispatch() == ESP_FAIL);
        CHECK(h.sends == 0 && h.releases == 1);
    }
    std::puts("partial rejected/normal payload disconnect: cleanup PASS");
    if (!legacy) {
        Connection c;
        const auto bytes = Connection::wire(1, "", true, 1024 * 1024);
        CHECK(send(c.peer, bytes.data(), bytes.size(), MSG_NOSIGNAL) == static_cast<int>(bytes.size()));
        const auto began = std::chrono::steady_clock::now();
        CHECK(c.dispatch() == ESP_FAIL);
        CHECK(std::chrono::steady_clock::now() - began < std::chrono::seconds(1));
        CHECK(h.received == bytes.size());
        CHECK(decode(c.read_closed()).size() == 2);
        std::puts("advertised huge payload: bounded close PASS");
    }
    if (!legacy) {
        Connection c;
        const auto bytes = Connection::wire(2, "", true, 64);
        CHECK(send(c.peer, bytes.data(), bytes.size(), MSG_NOSIGNAL) == static_cast<int>(bytes.size()));
        // Exercise the real wall clock and OS socket, including repeated short
        // reads. A per-read timeout would keep extending while this sends.
        std::thread sender([peer = c.peer] {
            for (int i = 0; i < 25; ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
                if (send(peer, "x", 1, MSG_NOSIGNAL) < 0) break;
            }
        });
        const auto began = std::chrono::steady_clock::now();
        const auto result = c.dispatch();
        const auto elapsed = std::chrono::steady_clock::now() - began;
        sender.join();
        CHECK(result == ESP_FAIL);
        CHECK(elapsed >= std::chrono::milliseconds(200));
        CHECK(elapsed < std::chrono::milliseconds(450));
        CHECK(h.received < bytes.size() + 64);
        std::printf("slow rejected payload: absolute deadline PASS (%lld ms)\n",
                    static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count()));
    }
    if (!legacy) {
        Connection c;
        h.override_fail = true;
        CHECK(c.frame(2, "test") == ESP_FAIL);
        CHECK(h.received == 6 && h.releases == 1);
        std::puts("receive override failure: cleanup PASS");
    }
    {
        Connection c;
        CHECK(c.frame(1, std::string_view(hello).substr(0, 15), false) == ESP_OK);
        CHECK(c.frame(0, std::string_view(hello).substr(15)) == ESP_OK);
        CHECK(c.frame(8, "") == ESP_OK);
    }
    {
        Connection c;
        CHECK(c.frame(1, std::string(2048, 'x'), false) == ESP_OK);
        CHECK(c.frame(0, "x") == ESP_FAIL);
        const auto frames = decode(c.read_closed());
        CHECK(frames.front().second.find("frame_too_large") != std::string::npos);
    }
    std::puts("fragmented hello/aggregate limit: PASS");
    {
        Connection c;
        CHECK(c.frame(1, hello) == ESP_OK);
        CHECK(c.frame(1, start) == ESP_OK);
        const auto id = g.lifecycle.stream_id();
        CHECK(c.frame(1, "{\"type\":\"stop_stream\",\"stream_id\":" + std::to_string(id) + "}") == ESP_OK);
        CHECK(g.lifecycle.producer_ack(0));
        CHECK(enqueue_stream_end());
        while (!h.work.empty()) { auto [fn, arg] = h.work.front(); h.work.pop_front(); fn(arg); }
        CHECK(enqueue_stream_stopped());
        while (!h.work.empty()) { auto [fn, arg] = h.work.front(); h.work.pop_front(); fn(arg); }
        CHECK(g.lifecycle.stage() == stackchan::d2b::TransportLifecycle::Stage::ready);
        CHECK(c.frame(8, "") == ESP_OK);
        const auto frames = decode(c.read_closed());
        CHECK(frames.size() == 5);
        CHECK(frames[2].first == 2 && frames[3].second.find("stream_stopped") != std::string::npos);
    }
    {
        Connection c;
        CHECK(c.frame(1, hello) == ESP_OK);
        CHECK(c.frame(8, "") == ESP_OK);
    }
    std::puts("hello/start/normal stop/close/reconnect: PASS");
    heap_caps_free(g.acquisition_storage);
    heap_caps_free(g.output_storage);
}
} // namespace

int64_t esp_timer_get_time()
{
    return std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}
namespace stackchan::wifi_config::mcp_events {
bool acquire_for_d2b() { if (h.excluded) return false; h.excluded = true; return true; }
bool commit_d2b() { return h.excluded; }
void release_for_d2b()
{
    h.release_after_close = fcntl(h.socket.fd, F_GETFD) < 0 && errno == EBADF;
    h.excluded = false;
    ++h.releases;
}
bool excluded_for_d2b() { return h.excluded; }
}
extern "C" {
int httpd_req_to_sockfd(httpd_req_t* req) { return static_cast<httpd_req_aux*>(req->aux)->sd->fd; }
sock_db* httpd_sess_get(httpd_handle_t, int fd) { return fd == h.socket.fd ? &h.socket : nullptr; }
int httpd_recv_with_opt(httpd_req_t* req, char* out, size_t n, int opt)
{
    size_t done = 0;
    if (!h.pending.empty()) {
        done = std::min(n, h.pending.size());
        std::memcpy(out, h.pending.data(), done);
        h.pending.erase(0, done);
        h.received += done;
    }
    if (done == n) return static_cast<int>(done);
    do {
        const int got = h.socket.recv_fn(req->handle, h.socket.fd, out + done, n - done, 0);
        if (got <= 0) return done ? static_cast<int>(done) : got;
        done += got;
        h.received += got;
    } while (done < n && opt == HTTPD_RECV_OPT_BLOCKING);
    return static_cast<int>(done);
}
esp_err_t httpd_sess_set_recv_override(httpd_handle_t, int, httpd_recv_func_t fn)
{ if (h.override_fail) return ESP_FAIL; h.socket.recv_fn = fn; return ESP_OK; }
esp_err_t httpd_sess_trigger_close(httpd_handle_t hd, int fd)
{ stackchan::wifi_config::d2b_http::session_close(hd, fd); return ESP_OK; }
esp_err_t httpd_queue_work(httpd_handle_t, void(*fn)(void*), void* arg)
{ h.work.emplace_back(fn, arg); return ESP_OK; }
esp_err_t httpd_register_uri_handler(httpd_handle_t, const httpd_uri_t*) { return ESP_OK; }
esp_err_t httpd_unregister_uri_handler(httpd_handle_t, const char*, int) { return ESP_OK; }
esp_err_t httpd_resp_set_type(httpd_req_t*, const char*) { return ESP_OK; }
esp_err_t httpd_resp_set_hdr(httpd_req_t*, const char*, const char*) { return ESP_OK; }
esp_err_t httpd_resp_set_status(httpd_req_t*, const char*) { return ESP_OK; }
esp_err_t httpd_resp_send(httpd_req_t*, const char*, size_t) { return ESP_OK; }
esp_err_t httpd_resp_sendstr(httpd_req_t*, const char*) { return ESP_OK; }
}
int main(int argc, char** argv)
{
    legacy = argc == 2 && std::string_view(argv[1]) == "--expect-legacy";
    try { run(); }
    catch (const std::exception& e) { std::fprintf(stderr, "FAIL: %s\n", e.what()); return 1; }
    std::puts(legacy ? "legacy behavior recorded" : "adapter regression suite PASS");
}
