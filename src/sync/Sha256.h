#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

namespace pl {
// Lower-case hex SHA-256 of a buffer.
std::string sha256Hex(const void* data, size_t size);
}
