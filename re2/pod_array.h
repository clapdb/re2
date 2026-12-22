// Copyright 2018 The RE2 Authors.  All Rights Reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#ifndef RE2_POD_ARRAY_H_
#define RE2_POD_ARRAY_H_

#include "re2/support.h"

#include <type_traits>

namespace re2 {

template <typename T>
class PODArray {
 public:
  static_assert(std::is_trivial<T>::value && std::is_standard_layout<T>::value,
                "T must be POD");

  PODArray()
      : ptr_() {}
  explicit PODArray(int len)
      : ptr_(allocate_checked(len), Deleter(len)) {}

  T* data() const {
    return ptr_.get();
  }

  int size() const {
    return ptr_.get_deleter().len_;
  }

  T& operator[](int pos) const {
    return data()[pos];
  }

 private:
  static T* allocate_checked(int len) {
#if defined(RE2_USE_SAFECPP)
    re2::safe::NonNegativeInt bounded_len;
    if (!bounded_len.try_set(len)) {
      SAFECPP_TRAP("re2 PODArray negative length");
    }
    return re2::Allocator<T>().allocate(
        static_cast<size_t>(bounded_len.value()));
#else
    return re2::Allocator<T>().allocate(static_cast<size_t>(len));
#endif
  }
  struct Deleter {
    Deleter()
        : len_(0) {}
    explicit Deleter(int len)
        : len_(len) {}

    void operator()(T* ptr) const {
      re2::Allocator<T>().deallocate(ptr, len_);
    }

    int len_;
  };

  internal::UniquePtr<T, Deleter> ptr_;
};

}  // namespace re2

#endif  // RE2_POD_ARRAY_H_
