// SPDX-License-Identifier: GPL-3.0-only
// Stands in for a file that XNNPACK generates with Python. It only matters for cache files, which aren't used.
#include <stdbool.h>
#include <stddef.h>
#include <string.h>

static const char identifier[] = "gesture-engine";
size_t xnn_experimental_get_build_identifier_size() { return sizeof(identifier); }
const void* xnn_experimental_get_build_identifier_data() { return identifier; }
bool xnn_experimental_check_build_identifier(const void* data, const size_t size) { return size == sizeof(identifier) && !memcmp(data, identifier, size); }
