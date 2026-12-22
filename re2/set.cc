// Copyright 2010 The RE2 Authors.  All Rights Reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "re2/set.h"

#include <stddef.h>

#include <algorithm>
#include <utility>

#include "re2/support.h"
#include "re2/pod_array.h"
#include "re2/prog.h"
#include "re2/re2.h"
#include "re2/regexp.h"
#include "re2/sparse_set.h"

namespace re2 {

RE2::Set::Set(const RE2::Options& options, RE2::Anchor anchor)
    : options_(options),
      anchor_(anchor),
      compiled_(false),
      size_(0) {
  options_.set_never_capture(true);  // might unblock some optimisations
}

RE2::Set::~Set() = default;

RE2::Set::Set(Set&& other)
    : options_(other.options_),
      anchor_(other.anchor_),
      elem_(std::move(other.elem_)),
      compiled_(other.compiled_),
      size_(other.size_),
      prog_(std::move(other.prog_)) {
  other.elem_.clear();
  other.elem_.shrink_to_fit();
  other.compiled_ = false;
  other.size_ = 0;
}

RE2::Set& RE2::Set::operator=(Set&& other) {
  if (this == &other) return *this;
  this->~Set();
  (void) new (this) Set(std::move(other));
  return *this;
}

int RE2::Set::Size() const {
  if (!compiled_)
    return static_cast<int>(elem_.size());
  return size_;
}

int RE2::Set::Add(re2::StringView pattern, re2::String* error) {
  if (compiled_) {
    RE2_LOG(DFATAL) << "RE2::Set::Add() called after compiling";
    return -1;
  }

  Regexp::ParseFlags pf = static_cast<Regexp::ParseFlags>(
    options_.ParseFlags());
  RegexpStatus status;
  auto re = internal::RegexpRef::Adopt(Regexp::Parse(pattern, pf, &status));
  if (!re) {
    if (error != NULL)
      *error = status.Text();
    if (options_.log_errors())
      RE2_LOG(ERROR) << "Error parsing '" << pattern << "': " << status.Text();
    return -1;
  }

  // Concatenate with match index and push on vector.
  int n = static_cast<int>(elem_.size());
  re2::Regexp* m = re2::Regexp::HaveMatch(n, pf);
  if (re->op() == kRegexpConcat) {
    int nsub = re->nsub();
    PODArray<re2::Regexp*> sub(nsub + 1);
    for (int i = 0; i < nsub; i++)
      sub[i] = internal::RegexpRef::Retain(re->sub()[i]).release();
    sub[nsub] = m;
    re = internal::RegexpRef::Adopt(re2::Regexp::Concat(sub.data(), nsub + 1, pf));
  } else {
    re2::Regexp* sub[2];
    sub[0] = re.release();
    sub[1] = m;
    re = internal::RegexpRef::Adopt(re2::Regexp::Concat(sub, 2, pf));
  }
  elem_.emplace_back(re2::String(pattern), std::move(re));
  return n;
}

bool RE2::Set::Compile() {
  if (compiled_) {
    RE2_LOG(DFATAL) << "RE2::Set::Compile() called more than once";
    return false;
  }
  compiled_ = true;
  size_ = static_cast<int>(elem_.size());

  // Sort the elements by their patterns. This is good enough for now
  // until we have a Regexp comparison function. (Maybe someday...)
  re2::internal::Sort(elem_.begin(), elem_.end(),
                      [](const Elem& a, const Elem& b) -> bool {
                        return a.first < b.first;
                      });

  PODArray<re2::Regexp*> sub(size_);
  for (int i = 0; i < size_; i++)
    sub[i] = elem_[i].second.release();
  elem_.clear();
  elem_.shrink_to_fit();

  Regexp::ParseFlags pf = static_cast<Regexp::ParseFlags>(
    options_.ParseFlags());
  auto re = internal::RegexpRef::Adopt(re2::Regexp::Alternate(sub.data(), size_, pf));

  prog_.reset(Prog::CompileSet(re.get(), anchor_, options_.max_mem()));
  return static_cast<bool>(prog_);
}

bool RE2::Set::Match(re2::StringView text, re2::Vector<int>* v) const {
  return Match(text, v, NULL);
}

bool RE2::Set::Match(re2::StringView text, re2::Vector<int>* v,
                     ErrorInfo* error_info) const {
  if (!compiled_) {
    if (error_info != NULL)
      error_info->kind = kNotCompiled;
    RE2_LOG(DFATAL) << "RE2::Set::Match() called before compiling";
    return false;
  }
  if (!prog_) {
    // Compile() consumed the expressions but could not build a program.
    if (error_info != NULL) error_info->kind = kOutOfMemory;
    return false;
  }
#ifdef RE2_HAVE_THREAD_LOCAL
  hooks::context = NULL;
#endif
  bool dfa_failed = false;
  internal::UniquePtr<SparseSet> matches;
  if (v != NULL) {
    matches.reset(new SparseSet(size_));
    v->clear();
  }
  bool ret = prog_->SearchDFA(text, text, Prog::kAnchored, Prog::kManyMatch,
                              NULL, &dfa_failed, matches.get());
  if (dfa_failed) {
    if (options_.log_errors())
      RE2_LOG(ERROR) << "DFA out of memory: "
                      << "program size " << prog_->size() << ", "
                      << "list count " << prog_->list_count() << ", "
                      << "bytemap range " << prog_->bytemap_range();
    if (error_info != NULL)
      error_info->kind = kOutOfMemory;
    return false;
  }
  if (ret == false) {
    if (error_info != NULL)
      error_info->kind = kNoError;
    return false;
  }
  if (v != NULL) {
    if (matches->empty()) {
      if (error_info != NULL)
        error_info->kind = kInconsistent;
      RE2_LOG(DFATAL) << "RE2::Set::Match() matched, but no matches returned";
      return false;
    }
    v->assign(matches->begin(), matches->end());
  }
  if (error_info != NULL)
    error_info->kind = kNoError;
  return true;
}

}  // namespace re2
