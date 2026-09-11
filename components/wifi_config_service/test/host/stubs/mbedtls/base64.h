// SPDX-FileCopyrightText: 2026 Kenta IDA <fuga@fugafuga.org>
// SPDX-License-Identifier: BSL-1.0
#pragma once
#include <stddef.h>
int mbedtls_base64_encode(unsigned char*,size_t,size_t*,const unsigned char*,size_t);
