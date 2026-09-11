// SPDX-FileCopyrightText: 2026 Kenta IDA <fuga@fugafuga.org>
// SPDX-License-Identifier: BSL-1.0
#pragma once
#include <cstring>
#include <deque>
#include <vector>
struct StaticQueue_t { size_t capacity{}, width{}; std::deque<std::vector<unsigned char>> items; };
using QueueHandle_t = StaticQueue_t*;
inline QueueHandle_t xQueueCreateStatic(size_t n,size_t width,unsigned char*,StaticQueue_t* q) { q->capacity=n; q->width=width; return q; }
inline int xQueueSend(QueueHandle_t q,const void* p,unsigned) { if(q->items.size()==q->capacity)return 0; const auto* b=(const unsigned char*)p; q->items.emplace_back(b,b+q->width); return 1; }
inline int xQueueReceive(QueueHandle_t q,void* p,unsigned) { if(q->items.empty())return 0; std::memcpy(p,q->items.front().data(),q->width);q->items.pop_front();return 1; }
inline size_t uxQueueMessagesWaiting(QueueHandle_t q) { return q->items.size(); }
inline void xQueueReset(QueueHandle_t q) { q->items.clear(); }
