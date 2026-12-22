// Copyright 2009 The RE2 Authors.  All Rights Reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "re2/filtered_re2.h"

#include <stddef.h>

#include <utility>

#include "re2/support.h"
#include "re2/prefilter.h"
#include "re2/prefilter_tree.h"

namespace re2 {

FilteredRE2::FilteredRE2()
    : compiled_(false),
      prefilter_tree_(internal::AllocateOwned<PrefilterTree>()) {
}

FilteredRE2::FilteredRE2(int min_atom_len)
    : compiled_(false),
      prefilter_tree_(internal::AllocateOwned<PrefilterTree>(min_atom_len)) {
}

FilteredRE2::~FilteredRE2() = default;

FilteredRE2::FilteredRE2(FilteredRE2&& other)
    : re2_vec_(std::move(other.re2_vec_)),
      compiled_(other.compiled_),
      prefilter_tree_(std::move(other.prefilter_tree_)) {
  other.re2_vec_.clear();
  other.re2_vec_.shrink_to_fit();
  other.compiled_ = false;
  other.prefilter_tree_ = internal::AllocateOwned<PrefilterTree>();
}

FilteredRE2& FilteredRE2::operator=(FilteredRE2&& other) {
  if (this == &other) return *this;
  this->~FilteredRE2();
  (void) new (this) FilteredRE2(std::move(other));
  return *this;
}

RE2::ErrorCode FilteredRE2::Add(re2::StringView pattern,
                                const RE2::Options& options, int* id) {
  auto re = internal::AllocateOwned<RE2>(pattern, options);
  RE2::ErrorCode code = re->error_code();

  if (!re->ok()) {
    if (options.log_errors()) {
      RE2_LOG(ERROR) << "Couldn't compile regular expression, skipping: "
                      << pattern << " due to error " << re->error();
    }
  } else {
    *id = static_cast<int>(re2_vec_.size());
    re2_vec_.push_back(std::move(re));
  }

  return code;
}

void FilteredRE2::Compile(re2::Vector<re2::String>* atoms) {
  if (compiled_) {
    RE2_LOG(ERROR) << "Compile called already.";
    return;
  }

  // Similarly to PrefilterTree::Compile(), make compiling
  // a no-op if it's attempted before adding any patterns.
  if (re2_vec_.empty()) {
    return;
  }

  for (size_t i = 0; i < re2_vec_.size(); i++) {
    prefilter_tree_->Add(Prefilter::FromRE2(re2_vec_[i].get()));
  }
  atoms->clear();
  prefilter_tree_->Compile(atoms);
  compiled_ = true;
}

int FilteredRE2::SlowFirstMatch(re2::StringView text) const {
  for (size_t i = 0; i < re2_vec_.size(); i++)
    if (RE2::PartialMatch(text, *re2_vec_[i]))
      return static_cast<int>(i);
  return -1;
}

int FilteredRE2::FirstMatch(re2::StringView text,
                            const re2::Vector<int>& atoms) const {
  if (!compiled_) {
    RE2_LOG(DFATAL) << "FirstMatch called before Compile.";
    return -1;
  }
  re2::Vector<int> regexps;
  prefilter_tree_->RegexpsGivenStrings(atoms, &regexps);
  for (size_t i = 0; i < regexps.size(); i++)
    if (RE2::PartialMatch(text, *re2_vec_[regexps[i]]))
      return regexps[i];
  return -1;
}

bool FilteredRE2::AllMatches(re2::StringView text,
                             const re2::Vector<int>& atoms,
                             re2::Vector<int>* matching_regexps) const {
  matching_regexps->clear();
  re2::Vector<int> regexps;
  prefilter_tree_->RegexpsGivenStrings(atoms, &regexps);
  for (size_t i = 0; i < regexps.size(); i++)
    if (RE2::PartialMatch(text, *re2_vec_[regexps[i]]))
      matching_regexps->push_back(regexps[i]);
  return !matching_regexps->empty();
}

void FilteredRE2::AllPotentials(const re2::Vector<int>& atoms,
                                re2::Vector<int>* potential_regexps) const {
  prefilter_tree_->RegexpsGivenStrings(atoms, potential_regexps);
}

void FilteredRE2::RegexpsGivenStrings(const re2::Vector<int>& matched_atoms,
                                      re2::Vector<int>* passed_regexps) {
  prefilter_tree_->RegexpsGivenStrings(matched_atoms, passed_regexps);
}

void FilteredRE2::PrintPrefilter(int regexpid) {
  prefilter_tree_->PrintPrefilter(regexpid);
}

}  // namespace re2
