// Copyright 2026 The RE2 Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license.
//
// Bridges rutlang-ai/safecpp (range_int, checked_arithmetic, byte_span, trap)
// into runtime-free RE2 with zero C++ stdlib runtime dependencies, no
// exceptions, and no RTTI.

#ifndef RE2_SAFECPP_RE2_H_
#define RE2_SAFECPP_RE2_H_

#if defined(RE2_USE_SAFECPP)

#include "safecpp/byte_span.h"
#include "safecpp/checked_arithmetic.h"
#include "safecpp/checked_index_range.h"
#include "safecpp/integer_conversion.h"
#include "safecpp/integer_types.h"
#include "safecpp/modular_int.h"
#include "safecpp/range_int.h"
#include "safecpp/trap.h"

#include <stddef.h>
#include <stdint.h>

namespace re2::safe {

using safecpp::i32;
using safecpp::i64;
using safecpp::u16;
using safecpp::u32;
using safecpp::u64;
using safecpp::u8;

using safecpp::add_overflow;
using safecpp::mul_overflow;
using safecpp::range_constant;
using safecpp::range_int;
using safecpp::sub_overflow;

using NonNegativeInt = range_int<0, static_cast<__int128_t>(INT32_MAX) + 1>;

[[nodiscard, gnu::always_inline]] inline bool checked_mul_size(
    size_t a, size_t b, size_t* out) noexcept {
  return !mul_overflow(a, b, out);
}

[[nodiscard, gnu::always_inline]] inline bool checked_add_size(
    size_t a, size_t b, size_t* out) noexcept {
  return !add_overflow(a, b, out);
}

[[nodiscard, gnu::always_inline]] inline bool checked_sub_size(
    size_t a, size_t b, size_t* out) noexcept {
  return !sub_overflow(a, b, out);
}

[[nodiscard, gnu::always_inline]] inline bool ptr_within(
    const void* base, size_t capacity, const void* ptr, size_t len) noexcept {
  return safecpp::byte_span_within(
      static_cast<const char*>(base), capacity,
      static_cast<const char*>(ptr), len);
}

}  // namespace re2::safe

#endif  // defined(RE2_USE_SAFECPP)

#endif  // RE2_SAFECPP_RE2_H_
