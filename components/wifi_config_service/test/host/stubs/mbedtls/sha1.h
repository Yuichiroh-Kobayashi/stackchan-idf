// SPDX-FileCopyrightText: 2026 Kenta IDA <fuga@fugafuga.org>
// SPDX-License-Identifier: BSL-1.0
#pragma once
#include <stddef.h>
typedef struct { int unused; } mbedtls_sha1_context;
void mbedtls_sha1_init(mbedtls_sha1_context*);
int mbedtls_sha1_starts(mbedtls_sha1_context*);
int mbedtls_sha1_update(mbedtls_sha1_context*,const unsigned char*,size_t);
int mbedtls_sha1_finish(mbedtls_sha1_context*,unsigned char*);
void mbedtls_sha1_free(mbedtls_sha1_context*);
