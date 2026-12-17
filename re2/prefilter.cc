// Copyright 2009 The RE2 Authors.  All Rights Reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

#include "re2/prefilter.h"

#include <stddef.h>

#include <utility>

#include "re2/support.h"
#include "re2/re2.h"
#include "re2/regexp.h"
#include "re2/unicode_casefold.h"
#include "re2/walker-inl.h"
#include "util/utf.h"

namespace re2 {

static const bool ExtraDebug = false;

// Initializes a Prefilter, allocating subs_ as necessary.
Prefilter::Prefilter(Op op) {
  op_ = op;
  if (op_ == AND || op_ == OR)
    subs_ = internal::AllocateOwned<Children>();
}

Prefilter::~Prefilter() = default;

// Consume redundant wrappers without recursive self-deletion.
Prefilter::Owner Prefilter::Simplify(Owner node) {
  while (node->op_ == AND || node->op_ == OR) {
    if (node->subs_->empty()) {
      node->op_ = node->op_ == AND ? ALL : NONE;
      break;
    }
    if (node->subs_->size() != 1) break;
    node = std::move((*node->subs_)[0]);
  }
  return node;
}

// Consume both inputs, leaving only the simplified tree.
Prefilter::Owner Prefilter::AndOr(Op op, Owner left, Owner right) {
  auto a = Simplify(std::move(left));
  auto b = Simplify(std::move(right));
  if (a->op() > b->op()) std::swap(a, b);

  // ALL and NONE sort before any other node.
  if (a->op() == ALL || a->op() == NONE) {
    if ((a->op() == ALL && op == AND) ||
        (a->op() == NONE && op == OR))
      return b;
    return a;
  }

  if (a->op() != op && b->op() == op) std::swap(a, b);
  if (a->op() == op) {
    if (b->op() == op) {
      for (auto& child : *b->subs())
        a->subs()->push_back(std::move(child));
    } else {
      a->subs()->push_back(std::move(b));
    }
    return a;
  }

  auto result = internal::AllocateOwned<Prefilter>(op);
  result->subs()->push_back(std::move(a));
  result->subs()->push_back(std::move(b));
  return result;
}

void Prefilter::SimplifyStringSet(SSet* ss) {
  // Now make sure that the strings aren't redundant.  For example, if
  // we know "ab" is a required string, then it doesn't help at all to
  // know that "abc" is also a required string, so delete "abc". This
  // is because, when we are performing a string search to filter
  // regexps, matching "ab" will already allow this regexp to be a
  // candidate for match, so further matching "abc" is redundant.
  // Note that we must ignore "" because find() would find it at the
  // start of everything and thus we would end up erasing everything.
  //
  // The SSet sorts strings by length, then lexicographically. Note that
  // smaller strings appear first and all strings must be unique. These
  // observations let us skip string comparisons when possible.
  // B-tree erasure can relocate every iterator. Filter a snapshot first.
  re2::Vector<re2::String> keep;
  for (const auto& candidate : *ss) {
    bool redundant = false;
    for (const auto& shorter : keep) {
      if (!shorter.empty() && shorter.size() < candidate.size() &&
          candidate.find(shorter) != re2::String::npos) {
        redundant = true;
        break;
      }
    }
    if (!redundant) keep.push_back(candidate);
  }
  ss->clear();
  for (auto& str : keep) ss->insert(std::move(str));
}

Prefilter::Owner Prefilter::OrStrings(SSet* ss) {
  auto or_prefilter = internal::AllocateOwned<Prefilter>(NONE);
  SimplifyStringSet(ss);
  for (SSIter i = ss->begin(); i != ss->end(); ++i)
    or_prefilter = AndOr(OR, std::move(or_prefilter), FromString(*i));
  return or_prefilter;
}

static Rune ToLowerRune(Rune r) {
  if (r < Runeself) {
    if ('A' <= r && r <= 'Z')
      r += 'a' - 'A';
    return r;
  }

  const CaseFold *f = LookupCaseFold(unicode_tolower, num_unicode_tolower, r);
  if (f == NULL || r < f->lo)
    return r;
  return ApplyFold(f, r);
}

static Rune ToLowerRuneLatin1(Rune r) {
  if ('A' <= r && r <= 'Z')
    r += 'a' - 'A';
  return r;
}

Prefilter::Owner Prefilter::FromString(const re2::String& str) {
  auto m = internal::AllocateOwned<Prefilter>(ATOM);
  m->atom_ = str;
  return m;
}

// Information about a regexp used during computation of Prefilter.
// Can be thought of as information about the set of strings matching
// the given regular expression.
class Prefilter::Info {
 public:
  Info();
  ~Info();

  // These operations consume the intermediate results.
  static InfoOwner Alt(InfoOwner a, InfoOwner b);
  static InfoOwner Concat(InfoOwner a, InfoOwner b);
  static InfoOwner And(InfoOwner a, InfoOwner b);
  static InfoOwner Plus(InfoOwner a);
  static InfoOwner EmptyString();
  static InfoOwner NoMatch();
  static InfoOwner AnyCharOrAnyByte();
  static InfoOwner CClass(CharClass* cc, bool latin1);
  static InfoOwner Literal(Rune r);
  static InfoOwner LiteralLatin1(Rune r);
  static InfoOwner AnyMatch();

  // Format Info as a string.
  re2::String ToString();

  // Caller takes ownership of the Prefilter.
  Owner TakeMatch();

  SSet& exact() { return exact_; }

  bool is_exact() const { return is_exact_; }

  class Walker;

 private:
  SSet exact_;

  // When is_exact_ is true, the strings that match
  // are placed in exact_. When it is no longer an exact
  // set of strings that match this RE, then is_exact_
  // is false and the match_ contains the required match
  // criteria.
  bool is_exact_;

  // Accumulated Prefilter query that any
  // match for this regexp is guaranteed to match.
  Owner match_;
};


Prefilter::Info::Info()
  : is_exact_(false) {
}

Prefilter::Info::~Info() = default;

Prefilter::Owner Prefilter::Info::TakeMatch() {
  if (is_exact_) {
    match_ = Prefilter::OrStrings(&exact_);
    is_exact_ = false;
  }
  return std::move(match_);
}

// Format a Info in string form.
re2::String Prefilter::Info::ToString() {
  if (is_exact_) {
    int n = 0;
    re2::String s;
    for (SSIter i = exact_.begin(); i != exact_.end(); ++i) {
      if (n++ > 0)
        s += ",";
      s += *i;
    }
    return s;
  }

  if (match_)
    return match_->DebugString();

  return "";
}

void Prefilter::CrossProduct(const SSet& a, const SSet& b, SSet* dst) {
  for (ConstSSIter i = a.begin(); i != a.end(); ++i)
    for (ConstSSIter j = b.begin(); j != b.end(); ++j)
      dst->insert(*i + *j);
}

// Concats a and b. Requires that both are exact sets.
// Forms an exact set that is a crossproduct of a and b.
Prefilter::InfoOwner Prefilter::Info::Concat(InfoOwner a, InfoOwner b) {
  if (!a)
    return b;
  RE2_DCHECK(a->is_exact_);
  RE2_DCHECK(b && b->is_exact_);
  auto ab = internal::AllocateOwned<Info>();

  CrossProduct(a->exact_, b->exact_, &ab->exact_);
  ab->is_exact_ = true;

  return ab;
}

// Constructs an inexact Info for ab given a and b.
// Used only when a or b is not exact or when the
// exact cross product is likely to be too big.
Prefilter::InfoOwner Prefilter::Info::And(InfoOwner a, InfoOwner b) {
  if (!a)
    return b;
  if (!b)
    return a;

  auto ab = internal::AllocateOwned<Info>();

  ab->match_ = AndOr(AND, a->TakeMatch(), b->TakeMatch());
  ab->is_exact_ = false;
  return ab;
}

// Constructs Info for a|b given a and b.
Prefilter::InfoOwner Prefilter::Info::Alt(InfoOwner a, InfoOwner b) {
  auto ab = internal::AllocateOwned<Info>();

  if (a->is_exact_ && b->is_exact_) {
    // Avoid string copies by moving the larger exact_ set into
    // ab directly, then merge in the smaller set.
    if (a->exact_.size() < b->exact_.size()) {
      using std::swap;
      swap(a, b);
    }
    ab->exact_ = std::move(a->exact_);
    ab->exact_.insert(b->exact_.begin(), b->exact_.end());
    ab->is_exact_ = true;
  } else {
    // Either a or b has is_exact_ = false. If the other
    // one has is_exact_ = true, we move it to match_ and
    // then create a OR of a,b. The resulting Info has
    // is_exact_ = false.
    ab->match_ = AndOr(OR, a->TakeMatch(), b->TakeMatch());
    ab->is_exact_ = false;
  }

  return ab;
}

// Constructs Info for a+ given a. If a was exact set, it isn't
// anymore.
Prefilter::InfoOwner Prefilter::Info::Plus(InfoOwner a) {
  auto ab = internal::AllocateOwned<Info>();

  ab->match_ = a->TakeMatch();
  ab->is_exact_ = false;

  return ab;
}

static re2::String RuneToString(Rune r) {
  char buf[UTFmax];
  int n = runetochar(buf, &r);
  return re2::String(buf, n);
}

static re2::String RuneToStringLatin1(Rune r) {
  char c = r & 0xff;
  return re2::String(&c, 1);
}

// Constructs Info for literal rune.
Prefilter::InfoOwner Prefilter::Info::Literal(Rune r) {
  auto info = internal::AllocateOwned<Info>();
  info->exact_.insert(RuneToString(ToLowerRune(r)));
  info->is_exact_ = true;
  return info;
}

// Constructs Info for literal rune for Latin1 encoded string.
Prefilter::InfoOwner Prefilter::Info::LiteralLatin1(Rune r) {
  auto info = internal::AllocateOwned<Info>();
  info->exact_.insert(RuneToStringLatin1(ToLowerRuneLatin1(r)));
  info->is_exact_ = true;
  return info;
}

// Constructs Info for dot (any character) or \C (any byte).
Prefilter::InfoOwner Prefilter::Info::AnyCharOrAnyByte() {
  auto info = internal::AllocateOwned<Info>();
  info->match_ = internal::AllocateOwned<Prefilter>(ALL);
  return info;
}

// Constructs Prefilter::Info for no possible match.
Prefilter::InfoOwner Prefilter::Info::NoMatch() {
  auto info = internal::AllocateOwned<Info>();
  info->match_ = internal::AllocateOwned<Prefilter>(NONE);
  return info;
}

// Constructs Prefilter::Info for any possible match.
// This Prefilter::Info is valid for any regular expression,
// since it makes no assertions whatsoever about the
// strings being matched.
Prefilter::InfoOwner Prefilter::Info::AnyMatch() {
  auto info = internal::AllocateOwned<Info>();
  info->match_ = internal::AllocateOwned<Prefilter>(ALL);
  return info;
}

// Constructs Prefilter::Info for just the empty string.
Prefilter::InfoOwner Prefilter::Info::EmptyString() {
  auto info = internal::AllocateOwned<Info>();
  info->is_exact_ = true;
  info->exact_.insert("");
  return info;
}

// Constructs Prefilter::Info for a character class.
typedef CharClass::iterator CCIter;
Prefilter::InfoOwner Prefilter::Info::CClass(CharClass* cc, bool latin1) {
  if (ExtraDebug) {
    RE2_LOG(ERROR) << "CharClassInfo:";
    for (CCIter i = cc->begin(); i != cc->end(); ++i)
      RE2_LOG(ERROR) << "  " << i->lo << "-" << i->hi;
  }

  // If the class is too large, it's okay to overestimate.
  if (cc->size() > 10)
    return AnyCharOrAnyByte();

  auto a = internal::AllocateOwned<Info>();
  for (CCIter i = cc->begin(); i != cc->end(); ++i)
    for (Rune r = i->lo; r <= i->hi; r++) {
      if (latin1) {
        a->exact_.insert(RuneToStringLatin1(ToLowerRuneLatin1(r)));
      } else {
        a->exact_.insert(RuneToString(ToLowerRune(r)));
      }
    }


  a->is_exact_ = true;

  if (ExtraDebug)
    RE2_LOG(ERROR) << " = " << a->ToString();

  return a;
}

class Prefilter::Info::Walker : public Regexp::Walker<Prefilter::Info*> {
 public:
  Walker(bool latin1) : latin1_(latin1) {}

  virtual Info* PostVisit(
      Regexp* re, Info* parent_arg,
      Info* pre_arg,
      Info** child_args, int nchild_args);

  virtual Info* ShortVisit(
      Regexp* re,
      Info* parent_arg);

  bool latin1() { return latin1_; }
 private:
  bool latin1_;

  Walker(const Walker&) = delete;
  Walker& operator=(const Walker&) = delete;
};

Prefilter::InfoOwner Prefilter::BuildInfo(Regexp* re) {
  if (ExtraDebug)
    RE2_LOG(ERROR) << "BuildPrefilter::Info: " << re->ToString();

  bool latin1 = (re->parse_flags() & Regexp::Latin1) != 0;
  Prefilter::Info::Walker w(latin1);
  InfoOwner info(w.WalkExponential(re, NULL, 100000));
  if (w.stopped_early()) return {};

  return info;
}

Prefilter::Info* Prefilter::Info::Walker::ShortVisit(
    Regexp* re, Prefilter::Info* parent_arg) {
  return AnyMatch().release();
}

// Constructs the Prefilter::Info for the given regular expression.
// Assumes re is simplified.
Prefilter::Info* Prefilter::Info::Walker::PostVisit(
    Regexp* re, Prefilter::Info* parent_arg,
    Prefilter::Info* pre_arg, Prefilter::Info** child_args,
    int nchild_args) {
  // Walker transfers each child result to PostVisit. Adopt each slot
  // exactly once and only release the final result back to Walker.
  auto take = [child_args](int i) {
    return InfoOwner(std::exchange(child_args[i], nullptr));
  };
  InfoOwner info;
  switch (re->op()) {
    default:
    case kRegexpRepeat:
      for (int i = 0; i < nchild_args; ++i) take(i).reset();
      info = EmptyString();
      RE2_LOG(DFATAL) << "Bad regexp op " << re->op();
      break;

    case kRegexpNoMatch:
      info = NoMatch();
      break;

    // These ops match the empty string:
    case kRegexpEmptyMatch:      // anywhere
    case kRegexpBeginLine:       // at beginning of line
    case kRegexpEndLine:         // at end of line
    case kRegexpBeginText:       // at beginning of text
    case kRegexpEndText:         // at end of text
    case kRegexpWordBoundary:    // at word boundary
    case kRegexpNoWordBoundary:  // not at word boundary
      info = EmptyString();
      break;

    case kRegexpLiteral:
      if (latin1()) {
        info = LiteralLatin1(re->rune());
      }
      else {
        info = Literal(re->rune());
      }
      break;

    case kRegexpLiteralString:
      if (re->nrunes() == 0) {
        info = NoMatch();
        break;
      }
      if (latin1()) {
        info = LiteralLatin1(re->runes()[0]);
        for (int i = 1; i < re->nrunes(); i++) {
          info = Concat(std::move(info), LiteralLatin1(re->runes()[i]));
        }
      } else {
        info = Literal(re->runes()[0]);
        for (int i = 1; i < re->nrunes(); i++) {
          info = Concat(std::move(info), Literal(re->runes()[i]));
        }
      }
      break;

    case kRegexpConcat: {
      // Accumulate in info.
      // Exact is concat of recent contiguous exact nodes.
      InfoOwner exact;
      for (int i = 0; i < nchild_args; i++) {
        auto ci = take(i);
        if (!ci->is_exact() ||
            (exact && ci->exact().size() * exact->exact().size() > 16)) {
          // Exact run is over.
          info = And(std::move(info), std::move(exact));
          // Add this child's info.
          info = And(std::move(info), std::move(ci));
        } else {
          // Append to exact run.
          exact = Concat(std::move(exact), std::move(ci));
        }
      }
      info = And(std::move(info), std::move(exact));
    }
      break;

    case kRegexpAlternate:
      info = take(0);
      for (int i = 1; i < nchild_args; i++)
        info = Alt(std::move(info), take(i));
      break;

    case kRegexpStar:
    case kRegexpQuest:
      // Optional children impose no filtering constraint.
      take(0).reset();
      info = AnyMatch();
      break;

    case kRegexpPlus:
      info = Plus(take(0));
      break;

    case kRegexpAnyChar:
    case kRegexpAnyByte:
      // Claim nothing, except that it's not empty.
      info = AnyCharOrAnyByte();
      break;

    case kRegexpCharClass:
      info = CClass(re->cc(), latin1());
      break;

    case kRegexpCapture:
      // These don't affect the set of matching strings.
      info = take(0);
      break;
  }

  if (ExtraDebug)
    RE2_LOG(ERROR) << "BuildInfo " << re->ToString()
                    << ": " << (info ? info->ToString() : "");

  return info.release();
}

Prefilter::Owner Prefilter::FromRegexp(Regexp* re) {
  if (!re) return {};
  internal::RegexpRef simple(re->Simplify());
  if (!simple) return {};
  auto info = BuildInfo(simple.get());
  if (!info) return {};
  return info->TakeMatch();
}

re2::String Prefilter::DebugString() const {
  switch (op_) {
    default:
      RE2_LOG(DFATAL) << "Bad op in Prefilter::DebugString: " << op_;
      return re2::internal::StrFormat("op%d", op_);
    case NONE:
      return "*no-matches*";
    case ATOM:
      return atom_;
    case ALL:
      return "";
    case AND: {
      re2::String s = "";
      for (size_t i = 0; i < subs_->size(); i++) {
        if (i > 0)
          s += " ";
        Prefilter* sub = (*subs_)[i].get();
        s += sub ? sub->DebugString() : "<nil>";
      }
      return s;
    }
    case OR: {
      re2::String s = "(";
      for (size_t i = 0; i < subs_->size(); i++) {
        if (i > 0)
          s += "|";
        Prefilter* sub = (*subs_)[i].get();
        s += sub ? sub->DebugString() : "<nil>";
      }
      s += ")";
      return s;
    }
  }
}

Prefilter::Owner Prefilter::FromRE2(const RE2* re2) {
  return re2 ? FromRegexp(re2->Regexp()) : Owner{};
}

}  // namespace re2
