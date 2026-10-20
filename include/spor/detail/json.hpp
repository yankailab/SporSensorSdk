#pragma once

#include "spor/control.hpp"
#include <string>

namespace spor::detail {

// Strict JSON using the existing SDK value type. No third-party JSON dependency.
// Input/output: at most 4 MiB; nesting: at most 64 containers; total values,
// including object keys: at most 262144. Object keys must be unique strings.
// UTF-8 is validated, and JSON escapes/surrogate pairs are decoded.
// Integers must fit int64_t (negative) or uint64_t (nonnegative); floating-point
// numbers must fit a finite double. Floating output uses 17 significant digits.
// Invalid input, invalid Value content, or exceeded limits throw std::runtime_error.
wire::Value parse_json(const std::string& json);
std::string to_json(const wire::Value& value);

} // namespace spor::detail
