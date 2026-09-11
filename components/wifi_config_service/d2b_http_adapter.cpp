// SPDX-License-Identifier: BSL-1.0
// Thin ESP-IDF adapter. Protocol and lifecycle policy live in d2b_stream.
#include "d2b_http_adapter.hpp"

#include <d2b_stream/control_session.hpp>
#include <d2b_stream/pcm_session.hpp>
#include <d2b_stream/protocol.hpp>
#include <d2b_stream/transport_lifecycle.hpp>
#include <d2b_synthetic_source/synthetic_source.hpp>
#include <wifi_config_service/mcp_events.hpp>

#include <array>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <string>

#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/idf_additions.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <lwip/sockets.h>

namespace stackchan::wifi_config::d2b_http {
namespace {

constexpr const char* kTag = "d2b-http";
constexpr std::size_t kAcquisitionCapacity = 4;
constexpr std::size_t kOutputCapacity = 2;
// Rejection is a terminal, bounded operation on this plain-HTTP service.
// Covers the 2049-byte boundary case without allocating attacker-sized storage.
constexpr std::size_t kRejectedPayloadCapacity = 4096;
constexpr std::int64_t kRejectedReceiveBudgetUs = 250000;

enum class OutputKind : std::uint8_t { data, stream_end, stream_stopped };

struct AcquisitionRecord {
    std::uint32_t generation{};
    d2b::PcmBlock block{};
};

struct OutputRecord {
    int fd{-1};
    std::uint32_t generation{};
    OutputKind kind{};
    std::uint16_t length{};
    std::array<std::uint8_t, d2b::kMaximumBinaryFrameSize> bytes{};
};

struct DrainWorkContext {
    d2b::TransportLifecycle::Token token{};
    bool in_use{};
};

static_assert(sizeof(OutputRecord::bytes) == 544);
static_assert(d2b::kMaximumBinaryFrameSize <= UINT16_MAX);

class EspClock final : public d2b::Clock {
public:
    std::uint64_t now_us() override
    {
        return static_cast<std::uint64_t>(esp_timer_get_time());
    }
};

struct Service {
    httpd_handle_t server{};
    QueueHandle_t acquisition{};
    QueueHandle_t output{};
    StaticQueue_t acquisition_cb{};
    StaticQueue_t output_cb{};
    StaticSemaphore_t session_mutex_cb{};
    StaticSemaphore_t pcm_mutex_cb{};
    SemaphoreHandle_t session_mutex{};
    SemaphoreHandle_t pcm_mutex{};
    std::uint8_t* acquisition_storage{};
    std::uint8_t* output_storage{};
    TaskHandle_t producer_task{};
    TaskHandle_t consumer_task{};
    portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
    int provisional_fd{-1};
    bool close_pending{};
    bool close_queued{};
    int close_fd{-1};
    std::uint32_t close_generation{};
    std::int64_t reject_receive_deadline_us{}; // HTTP server task only
    std::atomic<bool> available{false};
    std::atomic<std::uint64_t> producer_drop_count{0};
    std::atomic<std::uint64_t> output_drop_count{0};
    std::uint64_t producer_drop_seen{};
    d2b::ControlSession control{};
    d2b::StreamIdAllocator ids{};
    d2b::PcmSession pcm{1, 0};
    d2b::synthetic::SyntheticSource source{};
    EspClock clock{};
    d2b::FragmentAssembler fragments{};
    d2b::TransportLifecycle lifecycle{};
    std::array<DrainWorkContext, 2> work_contexts{};
    OutputRecord scratch{};
};

Service g;

void lock_session() { xSemaphoreTake(g.session_mutex, portMAX_DELAY); }
void unlock_session() { xSemaphoreGive(g.session_mutex); }
void lock_pcm() { xSemaphoreTake(g.pcm_mutex, portMAX_DELAY); }
void unlock_pcm() { xSemaphoreGive(g.pcm_mutex); }

void saturating_add_samples(std::atomic<std::uint64_t>& counter)
{
    std::uint64_t old = counter.load(std::memory_order_relaxed);
    while (old != UINT64_MAX) {
        const auto increment = static_cast<std::uint64_t>(d2b::kPcmSamplesPerBlock);
        const std::uint64_t next = old > UINT64_MAX - increment ? UINT64_MAX : old + increment;
        if (counter.compare_exchange_weak(old, next, std::memory_order_relaxed)) return;
    }
}

bool owner_snapshot(int& fd, std::uint32_t& generation)
{
    taskENTER_CRITICAL(&g.lock);
    const bool connected = g.lifecycle.connected();
    fd = g.lifecycle.fd();
    generation = g.lifecycle.generation();
    taskEXIT_CRITICAL(&g.lock);
    return connected && fd >= 0;
}

void release_session(bool request_socket_close = false)
{
    lock_session();
    g.fragments.reset();
    g.control.close();
    unlock_session();

    taskENTER_CRITICAL(&g.lock);
    const bool was_connected = g.lifecycle.connected();
    const bool had_provisional = g.provisional_fd >= 0;
    const int old_fd = g.lifecycle.fd();
    const std::uint32_t old_generation = g.lifecycle.generation();
    g.provisional_fd = -1;
    (void)g.lifecycle.disconnect();
    if (request_socket_close && was_connected) {
        g.close_pending = true;
        g.close_queued = false;
        g.close_fd = old_fd;
        g.close_generation = old_generation;
    }
    taskEXIT_CRITICAL(&g.lock);

    if (g.acquisition) xQueueReset(g.acquisition);
    if (g.output) xQueueReset(g.output);
    if (g.producer_task) xTaskNotifyGive(g.producer_task);
    if (g.consumer_task) xTaskNotifyGive(g.consumer_task);
    if (was_connected || had_provisional || mcp_events::excluded_for_d2b()) {
        mcp_events::release_for_d2b();
    }
}

void retry_pending_close()
{
    int fd = -1;
    std::uint32_t generation = 0;
    taskENTER_CRITICAL(&g.lock);
    if (g.close_pending && !g.close_queued) {
        fd = g.close_fd;
        generation = g.close_generation;
    }
    taskEXIT_CRITICAL(&g.lock);
    if (fd < 0) return;
    if (httpd_ws_get_fd_info(g.server, fd) != HTTPD_WS_CLIENT_WEBSOCKET) {
        taskENTER_CRITICAL(&g.lock);
        if (g.close_pending && g.close_fd == fd && g.close_generation == generation) {
            g.close_pending = false;
            g.close_fd = -1;
        }
        taskEXIT_CRITICAL(&g.lock);
        return;
    }
    if (httpd_sess_trigger_close(g.server, fd) == ESP_OK) {
        taskENTER_CRITICAL(&g.lock);
        if (g.close_pending && g.close_fd == fd && g.close_generation == generation) {
            g.close_queued = true;
        }
        taskEXIT_CRITICAL(&g.lock);
    }
}

void abort_session()
{
    release_session(true);
    retry_pending_close();
}

DrainWorkContext* reserve_work_context(
    const d2b::TransportLifecycle::Token& token)
{
    for (auto& context : g.work_contexts) {
        if (!context.in_use) {
            context.in_use = true;
            context.token = token;
            return &context;
        }
    }
    return nullptr;
}

void schedule_drain();

void drain_work(void* argument)
{
    auto* context = static_cast<DrainWorkContext*>(argument);
    const auto token = context->token;

    taskENTER_CRITICAL(&g.lock);
    const bool current = g.lifecycle.token_current(token);
    taskEXIT_CRITICAL(&g.lock);
    if (!current) {
        taskENTER_CRITICAL(&g.lock);
        context->in_use = false;
        taskEXIT_CRITICAL(&g.lock);
        return;
    }

    OutputRecord record{};
    if (xQueueReceive(g.output, &record, 0) != pdTRUE) {
        taskENTER_CRITICAL(&g.lock);
        (void)g.lifecycle.complete_token(token);
        context->in_use = false;
        taskEXIT_CRITICAL(&g.lock);
        return;
    }

    if (record.fd != token.fd || record.generation != token.generation ||
        httpd_ws_get_fd_info(g.server, token.fd) != HTTPD_WS_CLIENT_WEBSOCKET) {
        taskENTER_CRITICAL(&g.lock);
        (void)g.lifecycle.complete_token(token);
        context->in_use = false;
        taskEXIT_CRITICAL(&g.lock);
        schedule_drain();
        return;
    }

    g.scratch = record;
    httpd_ws_frame_t frame{};
    frame.type = record.kind == OutputKind::stream_stopped
                     ? HTTPD_WS_TYPE_TEXT
                     : HTTPD_WS_TYPE_BINARY;
    frame.payload = g.scratch.bytes.data();
    frame.len = g.scratch.length;
    const esp_err_t sent = httpd_ws_send_frame_async(g.server, token.fd, &frame);

    taskENTER_CRITICAL(&g.lock);
    const bool completed = g.lifecycle.complete_token(token);
    if (completed && sent == ESP_OK) {
        if (record.kind == OutputKind::stream_end) {
            (void)g.lifecycle.end_send_succeeded();
        } else if (record.kind == OutputKind::stream_stopped) {
            (void)g.lifecycle.stopped_send_succeeded();
        }
    }
    context->in_use = false;
    taskEXIT_CRITICAL(&g.lock);

    if (!completed || sent != ESP_OK) {
        abort_session();
        return;
    }
    if (record.kind == OutputKind::stream_stopped) {
        lock_session();
        g.control.finish_stop();
        unlock_session();
    }
    xTaskNotifyGive(g.consumer_task);
    schedule_drain();
}

void schedule_drain()
{
    if (!g.output) return;
    const bool pending = uxQueueMessagesWaiting(g.output) != 0;
    const auto now = static_cast<std::uint32_t>(xTaskGetTickCount());
    d2b::TransportLifecycle::Token token{};
    DrainWorkContext* context = nullptr;

    taskENTER_CRITICAL(&g.lock);
    if (g.lifecycle.schedule(token, now, pending)) {
        context = reserve_work_context(token);
        if (!context) (void)g.lifecycle.queue_work_failed(token, now);
    }
    taskEXIT_CRITICAL(&g.lock);
    if (!context) return;

    if (httpd_queue_work(g.server, drain_work, context) != ESP_OK) {
        taskENTER_CRITICAL(&g.lock);
        context->in_use = false;
        (void)g.lifecycle.queue_work_failed(token, now);
        taskEXIT_CRITICAL(&g.lock);
    }
}

void producer_entry(void*)
{
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);

        taskENTER_CRITICAL(&g.lock);
        const bool start = g.lifecycle.producer_should_run();
        const std::uint32_t generation = g.lifecycle.generation();
        const bool acknowledged = !start &&
                                  g.lifecycle.stage() ==
                                      d2b::TransportLifecycle::Stage::stop_intent &&
                                  g.lifecycle.producer_ack(g.lifecycle.next_sequence());
        taskEXIT_CRITICAL(&g.lock);
        if (!start) {
            g.source.stop();
            if (acknowledged) xTaskNotifyGive(g.consumer_task);
            continue;
        }
        if (!g.source.start()) {
            abort_session();
            continue;
        }

        std::uint64_t next_sequence = 0;
        TickType_t cadence_wake = xTaskGetTickCount();
        for (;;) {
            taskENTER_CRITICAL(&g.lock);
            const bool run = g.lifecycle.producer_should_run() &&
                             g.lifecycle.generation() == generation;
            const bool stop = g.lifecycle.stage() ==
                              d2b::TransportLifecycle::Stage::stop_intent;
            taskEXIT_CRITICAL(&g.lock);
            if (!run) {
                g.source.stop();
                if (stop) {
                    taskENTER_CRITICAL(&g.lock);
                    (void)g.lifecycle.producer_ack(next_sequence);
                    taskEXIT_CRITICAL(&g.lock);
                    xTaskNotifyGive(g.consumer_task);
                }
                break;
            }

            AcquisitionRecord record{};
            record.generation = generation;
            if (!g.source.next(record.block, g.clock)) {
                abort_session();
                break;
            }
            if (!d2b::checked_add(record.block.sequence,
                                  d2b::kPcmSamplesPerBlock, next_sequence)) {
                abort_session();
                break;
            }
            taskENTER_CRITICAL(&g.lock);
            const bool accepted_generation =
                g.lifecycle.note_produced(generation, next_sequence);
            taskEXIT_CRITICAL(&g.lock);
            if (!accepted_generation) continue;

            if (xQueueSend(g.acquisition, &record, 0) != pdTRUE) {
                AcquisitionRecord oldest{};
                const bool dropped_oldest = xQueueReceive(g.acquisition, &oldest, 0) == pdTRUE;
                if (xQueueSend(g.acquisition, &record, 0) != pdTRUE) {
                    abort_session();
                    break;
                }
                if (dropped_oldest) {
                    saturating_add_samples(g.producer_drop_count);
                }
            }
            xTaskNotifyGive(g.consumer_task);
            xTaskDelayUntil(&cadence_wake, pdMS_TO_TICKS(16));
        }
    }
}

bool enqueue_stream_end()
{
    int fd{};
    std::uint32_t generation{};
    if (!owner_snapshot(fd, generation)) return false;

    taskENTER_CRITICAL(&g.lock);
    const auto next = g.lifecycle.next_sequence();
    const auto recognized = g.lifecycle.recognition_us();
    taskEXIT_CRITICAL(&g.lock);

    d2b::OutboundFrame encoded{};
    lock_pcm();
    const bool encoded_ok = g.pcm.encode_end(next, recognized, encoded);
    unlock_pcm();
    if (!encoded_ok) {
        abort_session();
        return false;
    }
    OutputRecord record{};
    record.fd = fd;
    record.generation = generation;
    record.kind = OutputKind::stream_end;
    record.length = static_cast<std::uint16_t>(encoded.size);
    std::memcpy(record.bytes.data(), encoded.bytes.data(), encoded.size);
    if (xQueueSend(g.output, &record, 0) != pdTRUE) return false;

    taskENTER_CRITICAL(&g.lock);
    const bool advanced = g.lifecycle.acquisition_drained();
    taskEXIT_CRITICAL(&g.lock);
    if (!advanced) return false;
    schedule_drain();
    return true;
}

bool enqueue_stream_stopped()
{
    int fd{};
    std::uint32_t generation{};
    if (!owner_snapshot(fd, generation)) return false;
    taskENTER_CRITICAL(&g.lock);
    const std::uint32_t stream_id = g.lifecycle.stream_id();
    taskEXIT_CRITICAL(&g.lock);

    OutputRecord record{};
    record.fd = fd;
    record.generation = generation;
    record.kind = OutputKind::stream_stopped;
    const int length = std::snprintf(
        reinterpret_cast<char*>(record.bytes.data()), record.bytes.size(),
        "{\"type\":\"stream_stopped\",\"stream_id\":%u,\"reason\":\"client_stop\"}",
        static_cast<unsigned>(stream_id));
    if (length <= 0 || static_cast<std::size_t>(length) >= record.bytes.size()) return false;
    record.length = static_cast<std::uint16_t>(length);
    if (xQueueSend(g.output, &record, 0) != pdTRUE) return false;

    taskENTER_CRITICAL(&g.lock);
    const bool advanced = g.lifecycle.stopped_enqueued();
    taskEXIT_CRITICAL(&g.lock);
    if (!advanced) return false;
    schedule_drain();
    return true;
}

void consumer_entry(void*)
{
    for (;;) {
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(25));
        retry_pending_close();

        AcquisitionRecord acquired{};
        while (xQueueReceive(g.acquisition, &acquired, 0) == pdTRUE) {
            taskENTER_CRITICAL(&g.lock);
            const bool live = g.lifecycle.streaming_or_stopping();
            const auto generation = g.lifecycle.generation();
            taskEXIT_CRITICAL(&g.lock);
            if (!live || acquired.generation != generation) continue;

            lock_pcm();
            const auto producer_drop_snapshot =
                g.producer_drop_count.load(std::memory_order_acquire);
            if (producer_drop_snapshot != g.producer_drop_seen &&
                g.pcm.has_positive_gap(acquired.block.sequence)) {
                g.pcm.producer_loss();
                g.producer_drop_seen = producer_drop_snapshot;
            }
            d2b::OutboundFrame encoded{};
            if (!g.pcm.encode_data(acquired.block, encoded)) {
                unlock_pcm();
                abort_session();
                break;
            }
            int fd{};
            std::uint32_t owner_generation{};
            if (!owner_snapshot(fd, owner_generation) || owner_generation != acquired.generation) {
                unlock_pcm();
                break;
            }
            OutputRecord output{};
            output.fd = fd;
            output.generation = owner_generation;
            output.kind = OutputKind::data;
            output.length = static_cast<std::uint16_t>(encoded.size);
            std::memcpy(output.bytes.data(), encoded.bytes.data(), encoded.size);
            if (xQueueSend(g.output, &output, 0) != pdTRUE) {
                const bool recoverable = g.pcm.output_loss();
                saturating_add_samples(g.output_drop_count);
                if (!recoverable) {
                    unlock_pcm();
                    abort_session();
                    break;
                }
            } else {
                g.pcm.commit_output_accept();
            }
            unlock_pcm();
            if (uxQueueMessagesWaiting(g.output) != 0) schedule_drain();
        }

        taskENTER_CRITICAL(&g.lock);
        const auto stage = g.lifecycle.stage();
        taskEXIT_CRITICAL(&g.lock);
        if (stage == d2b::TransportLifecycle::Stage::producer_acked &&
            uxQueueMessagesWaiting(g.acquisition) == 0) {
            (void)enqueue_stream_end();
        } else if (stage == d2b::TransportLifecycle::Stage::end_sent) {
            (void)enqueue_stream_stopped();
        }

        const bool pending = uxQueueMessagesWaiting(g.output) != 0;
        const auto now = static_cast<std::uint32_t>(xTaskGetTickCount());
        taskENTER_CRITICAL(&g.lock);
        const bool retry = g.lifecycle.retry_due(now, pending);
        taskEXIT_CRITICAL(&g.lock);
        if (retry) schedule_drain();
    }
}

esp_err_t send_json(httpd_req_t* req, const std::string& json)
{
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, json.data(), json.size());
}

esp_err_t send_unavailable(httpd_req_t* req)
{
    httpd_resp_set_status(req, "503 Service Unavailable");
    return httpd_resp_sendstr(req, "D2B unavailable");
}

esp_err_t root(httpd_req_t* req)
{
    if (!g.available.load(std::memory_order_acquire)) {
        return send_unavailable(req);
    }
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, R"({"protocol":"d2b-stream","version":"0.1"})");
}

esp_err_t capabilities(httpd_req_t* req)
{
    if (!g.available.load(std::memory_order_acquire)) {
        return send_unavailable(req);
    }
    return send_json(req, d2b::capabilities_json());
}

esp_err_t status(httpd_req_t* req)
{
    if (!g.available.load(std::memory_order_acquire)) {
        return send_unavailable(req);
    }
    taskENTER_CRITICAL(&g.lock);
    const bool streaming = g.lifecycle.streaming_or_stopping();
    const bool connected = g.lifecycle.connected();
    taskEXIT_CRITICAL(&g.lock);
    return send_json(req, d2b::public_status_json(
                              streaming, static_cast<std::uint64_t>(esp_timer_get_time()),
                              g.producer_drop_count.load(), g.output_drop_count.load(),
                              uxQueueMessagesWaiting(g.acquisition) * d2b::kPcmSamplesPerBlock,
                              connected ? 1 : 0));
}

esp_err_t pre_handshake(httpd_req_t* req)
{
    if (!g.available.load(std::memory_order_acquire)) return ESP_FAIL;
    const int fd = httpd_req_to_sockfd(req);
    taskENTER_CRITICAL(&g.lock);
    const bool free = !g.lifecycle.connected() && g.provisional_fd < 0 && !g.close_pending;
    if (free) g.provisional_fd = fd;
    taskEXIT_CRITICAL(&g.lock);
    if (!free) return ESP_FAIL;
    if (!mcp_events::acquire_for_d2b()) {
        taskENTER_CRITICAL(&g.lock);
        if (g.provisional_fd == fd) g.provisional_fd = -1;
        taskEXIT_CRITICAL(&g.lock);
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t send_control(httpd_req_t* req, httpd_ws_frame_t& frame,
                       const char* data, std::size_t length)
{
    frame.type = HTTPD_WS_TYPE_TEXT;
    frame.payload = reinterpret_cast<std::uint8_t*>(const_cast<char*>(data));
    frame.len = length;
    return httpd_ws_send_frame(req, &frame);
}

int receive_rejected_payload(httpd_handle_t, int fd, char* buffer,
                             std::size_t length, int flags)
{
    // The per-session override is used only until the failed handler closes
    // this socket. IDF still handles its pending bytes and frame unmasking.
    // SO_RCVTIMEO alone would restart the timeout on every short read.
    for (;;) {
        const auto remaining = g.reject_receive_deadline_us - esp_timer_get_time();
        if (remaining <= 0) return HTTPD_SOCK_ERR_TIMEOUT;
        timeval timeout{};
        timeout.tv_sec = remaining / 1000000;
        timeout.tv_usec = remaining % 1000000;
        fd_set readable;
        FD_ZERO(&readable);
        FD_SET(fd, &readable);
        const int ready = select(fd + 1, &readable, nullptr, nullptr, &timeout);
        if (ready == 0) return HTTPD_SOCK_ERR_TIMEOUT;
        if (ready < 0) {
            if (errno == EINTR) continue;
            return HTTPD_SOCK_ERR_FAIL;
        }
        const int received = recv(fd, buffer, length, flags | MSG_DONTWAIT);
        if (received >= 0) return received;
        if (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK)
            return HTTPD_SOCK_ERR_FAIL;
    }
}

esp_err_t consume_rejected_payload(httpd_req_t* req, httpd_ws_frame_t frame)
{
    if (frame.len == 0) return ESP_OK;
    if (frame.len > kRejectedPayloadCapacity) return ESP_ERR_INVALID_SIZE;
    g.reject_receive_deadline_us = esp_timer_get_time() + kRejectedReceiveBudgetUs;
    const auto installed = httpd_sess_set_recv_override(
        req->handle, httpd_req_to_sockfd(req), receive_rejected_payload);
    if (installed != ESP_OK) return installed;
    std::array<std::uint8_t, kRejectedPayloadCapacity> discard{};
    frame.payload = discard.data();
    // One full-frame read, never a sequence of fabricated chunk reads.
    return httpd_ws_recv_frame(req, &frame, discard.size());
}

esp_err_t reject_control(httpd_req_t* req, httpd_ws_frame_t& frame,
                         d2b::ControlError error, bool payload_unread = false)
{
    char response[160];
    const int length = std::snprintf(
        response, sizeof(response),
        "{\"type\":\"error\",\"code\":\"%s\",\"message\":\"request rejected\"}",
        d2b::control_error_code(error));
    httpd_ws_frame_t response_frame{};
    esp_err_t sent = ESP_FAIL;
    esp_err_t consumed = ESP_OK;
    esp_err_t close_sent = ESP_FAIL;
    if (length > 0 && static_cast<std::size_t>(length) < sizeof(response)) {
        sent = send_control(req, response_frame, response, static_cast<std::size_t>(length));
    }
    if (sent == ESP_OK) {
        if (payload_unread) consumed = consume_rejected_payload(req, frame);
        // Error then Close on the same stream. A successful send is not proof
        // of peer receipt, particularly after a receive timeout/capacity limit.
        std::array<std::uint8_t, 2> code{
            0x03, static_cast<std::uint8_t>(
                      error == d2b::ControlError::frame_too_large ? 0xf1 : 0xf0)};
        httpd_ws_frame_t closing{};
        closing.type = HTTPD_WS_TYPE_CLOSE;
        closing.payload = code.data();
        closing.len = code.size();
        close_sent = httpd_ws_send_frame(req, &closing);
    }
    ESP_LOGW(kTag, "reject opcode=%u length=%u error=%s send=%d receive=%d close=%d",
             static_cast<unsigned>(frame.type), static_cast<unsigned>(frame.len),
             d2b::control_error_code(error), sent, consumed, close_sent);
    // IDF v5.5.4 closes failed WS handlers via close_fn. Keep ownership until
    // that callback closes the socket, including every send/receive failure.
    return ESP_FAIL;
}

esp_err_t stream(httpd_req_t* req)
{
    if (req->method == HTTP_GET) {
        const int fd = httpd_req_to_sockfd(req);
        if (!mcp_events::commit_d2b()) return ESP_FAIL;
        taskENTER_CRITICAL(&g.lock);
        const bool expected_fd = g.provisional_fd == fd;
        g.provisional_fd = -1;
        const bool connected = expected_fd && g.lifecycle.connect(fd);
        taskEXIT_CRITICAL(&g.lock);
        if (!connected) {
            mcp_events::release_for_d2b();
            return ESP_FAIL;
        }
        lock_session();
        g.control = d2b::ControlSession{};
        g.fragments.reset();
        unlock_session();
        return ESP_OK;
    }

    const int fd = httpd_req_to_sockfd(req);
    taskENTER_CRITICAL(&g.lock);
    const bool owner = g.lifecycle.connected() && g.lifecycle.fd() == fd;
    taskEXIT_CRITICAL(&g.lock);
    if (!owner) return ESP_FAIL;

    httpd_ws_frame_t frame{};
    if (httpd_ws_recv_frame(req, &frame, 0) != ESP_OK) {
        return ESP_FAIL;
    }
    // With handle_ws_control_frames=false, IDF v5.5.4 handles PING/PONG/CLOSE.
    if (frame.type == HTTPD_WS_TYPE_BINARY) {
        return reject_control(req, frame, d2b::ControlError::invalid_message, true);
    }

    if (frame.len > d2b::kMaximumControlMessageSize) {
        return reject_control(req, frame, d2b::ControlError::frame_too_large, true);
    }

    std::array<std::uint8_t, d2b::kMaximumControlMessageSize> part{};
    if (frame.len != 0) {
        frame.payload = part.data();
        if (httpd_ws_recv_frame(req, &frame, part.size()) != ESP_OK) {
            return ESP_FAIL;
        }
    }
    std::string_view complete{};
    lock_session();
    taskENTER_CRITICAL(&g.lock);
    const bool same_owner = g.lifecycle.connected() && g.lifecycle.fd() == fd;
    taskEXIT_CRITICAL(&g.lock);
    if (!same_owner) {
        unlock_session();
        return ESP_FAIL;
    }
    const auto opcode = frame.type == HTTPD_WS_TYPE_TEXT
                            ? d2b::FragmentAssembler::Opcode::text
                            : frame.type == HTTPD_WS_TYPE_CONTINUE
                                  ? d2b::FragmentAssembler::Opcode::continuation
                                  : d2b::FragmentAssembler::Opcode::other;
    const bool appended = g.fragments.append(
        opcode, {reinterpret_cast<const char*>(part.data()), frame.len}, frame.final,
        complete);
    if (!appended) {
        const auto fragment_error = g.fragments.last_error();
        unlock_session();
        return reject_control(req, frame,
                              fragment_error == d2b::FragmentAssembler::Error::too_large
                                  ? d2b::ControlError::frame_too_large
                                  : d2b::ControlError::invalid_message);
    }
    if (!frame.final) {
        unlock_session();
        return ESP_OK;
    }
    auto result = g.control.receive(complete);
    unlock_session();
    taskENTER_CRITICAL(&g.lock);
    const bool still_owner = g.lifecycle.connected() && g.lifecycle.fd() == fd;
    taskEXIT_CRITICAL(&g.lock);
    if (!still_owner) return ESP_FAIL;
    if (result.error != d2b::ControlError::none) {
        return reject_control(req, frame, result.error);
    }

    if (!result.reply.empty()) {
        if (send_control(req, frame, result.reply.data(), result.reply.size()) != ESP_OK) {
            return ESP_FAIL;
        }
        taskENTER_CRITICAL(&g.lock);
        if (g.lifecycle.stage() == d2b::TransportLifecycle::Stage::connected) {
            (void)g.lifecycle.hello_accepted();
        }
        taskEXIT_CRITICAL(&g.lock);
    }

    if (result.start) {
        auto id = g.ids.allocate();
        if (!id) {
            return ESP_FAIL;
        }
        char started[320];
        const int length = std::snprintf(
            started, sizeof(started),
            "{\"type\":\"stream_started\",\"stream\":\"audio-0\",\"profile\":\"pcm-audio\","
            "\"parameters\":{\"sample_format\":\"pcm-s16le-interleaved\",\"channel_count\":1,"
            "\"channel_mask\":1,\"sample_rate\":{\"numerator\":16000,\"denominator\":1},"
            "\"samples_per_frame\":256},\"stream_id\":%u}", static_cast<unsigned>(*id));
        if (length <= 0 || static_cast<std::size_t>(length) >= sizeof(started) ||
            send_control(req, frame, started, static_cast<std::size_t>(length)) != ESP_OK) {
            return ESP_FAIL;
        }
        lock_pcm();
        g.pcm = d2b::PcmSession(*id, 0);
        g.producer_drop_seen =
            g.producer_drop_count.load(std::memory_order_acquire);
        unlock_pcm();
        lock_session();
        g.control.assign_stream(*id);
        unlock_session();
        taskENTER_CRITICAL(&g.lock);
        const bool started_state = g.lifecycle.stream_started(*id);
        taskEXIT_CRITICAL(&g.lock);
        if (!started_state) {
            return ESP_FAIL;
        }
        xTaskNotifyGive(g.producer_task);
    }

    if (result.stop) {
        const auto recognized = static_cast<std::uint64_t>(esp_timer_get_time());
        taskENTER_CRITICAL(&g.lock);
        const bool accepted = g.lifecycle.request_stop(recognized);
        taskEXIT_CRITICAL(&g.lock);
        if (!accepted) return ESP_FAIL;
        xTaskNotifyGive(g.producer_task);
        xTaskNotifyGive(g.consumer_task);
    }
    return ESP_OK;
}

void close_fn(httpd_handle_t, int fd)
{
    taskENTER_CRITICAL(&g.lock);
    const bool owner = g.lifecycle.connected() && g.lifecycle.fd() == fd;
    const bool provisional = g.provisional_fd == fd;
    if (g.close_pending && g.close_fd == fd) {
        g.close_pending = false;
        g.close_queued = false;
        g.close_fd = -1;
    }
    taskEXIT_CRITICAL(&g.lock);
    close(fd);
    if (owner || provisional) release_session();
}

bool start_resources()
{
    g.session_mutex = xSemaphoreCreateMutexStatic(&g.session_mutex_cb);
    g.pcm_mutex = xSemaphoreCreateMutexStatic(&g.pcm_mutex_cb);
    if (!g.session_mutex || !g.pcm_mutex) return false;
    g.acquisition_storage = static_cast<std::uint8_t*>(heap_caps_malloc(
        kAcquisitionCapacity * sizeof(AcquisitionRecord), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    g.output_storage = static_cast<std::uint8_t*>(heap_caps_malloc(
        kOutputCapacity * sizeof(OutputRecord), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!g.acquisition_storage || !g.output_storage) return false;
    g.acquisition = xQueueCreateStatic(kAcquisitionCapacity, sizeof(AcquisitionRecord),
                                       g.acquisition_storage, &g.acquisition_cb);
    g.output = xQueueCreateStatic(kOutputCapacity, sizeof(OutputRecord),
                                  g.output_storage, &g.output_cb);
    if (!g.acquisition || !g.output) return false;
    if (xTaskCreatePinnedToCoreWithCaps(producer_entry, "d2b-producer", 4096, nullptr,
                                        tskIDLE_PRIORITY + 5, &g.producer_task, 1,
                                        MALLOC_CAP_SPIRAM) != pdPASS) return false;
    if (xTaskCreatePinnedToCoreWithCaps(consumer_entry, "d2b-consumer", 4096, nullptr,
                                        tskIDLE_PRIORITY + 3, &g.consumer_task, 0,
                                        MALLOC_CAP_SPIRAM) != pdPASS) {
        vTaskDeleteWithCaps(g.producer_task);
        g.producer_task = nullptr;
        return false;
    }
    g.available.store(true, std::memory_order_release);
    return true;
}

} // namespace

bool register_routes(httpd_handle_t server)
{
#if !CONFIG_STACKCHAN_D2B_SYNTHETIC_SOURCE
    (void)server;
    return false;
#else
    g.available.store(false, std::memory_order_release);
    const httpd_uri_t routes[] = {
        {.uri = "/d2b/v0/", .method = HTTP_GET, .handler = root, .user_ctx = nullptr},
        {.uri = "/d2b/v0/capabilities", .method = HTTP_GET, .handler = capabilities,
         .user_ctx = nullptr},
        {.uri = "/d2b/v0/status", .method = HTTP_GET, .handler = status,
         .user_ctx = nullptr},
        {.uri = "/d2b/v0/stream", .method = HTTP_GET, .handler = stream,
         .user_ctx = nullptr, .is_websocket = true, .handle_ws_control_frames = false,
         .supported_subprotocol = nullptr, .ws_pre_handshake_cb = pre_handshake},
    };
    std::size_t added = 0;
    for (const auto& route : routes) {
        if (httpd_register_uri_handler(server, &route) != ESP_OK) {
            while (added) {
                --added;
                httpd_unregister_uri_handler(server, routes[added].uri, routes[added].method);
            }
            ESP_LOGE(kTag, "D2B route registration failed; rolled back");
            return false;
        }
        ++added;
    }
    g.server = server;
    if (start_resources()) return true;
    while (added) {
        --added;
        httpd_unregister_uri_handler(server, routes[added].uri, routes[added].method);
    }
    if (g.acquisition_storage) heap_caps_free(g.acquisition_storage);
    if (g.output_storage) heap_caps_free(g.output_storage);
    g.server = nullptr;
    g.acquisition = nullptr;
    g.output = nullptr;
    g.acquisition_storage = nullptr;
    g.output_storage = nullptr;
    g.producer_task = nullptr;
    g.consumer_task = nullptr;
    g.session_mutex = nullptr;
    g.pcm_mutex = nullptr;
    ESP_LOGE(kTag, "D2B resource allocation failed; routes rolled back");
    return false;
#endif
}

void session_close(httpd_handle_t server, int fd) { close_fn(server, fd); }

} // namespace stackchan::wifi_config::d2b_http
