// Copyright 2006 The RE2 Authors.  All Rights Reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

// Rewrite POSIX and other features in re
// to use simple extended regular expression features.
// Also sort and simplify character classes.

#include <stddef.h>

#include <algorithm>

#include "re2/support.h"
#include "re2/pod_array.h"
#include "re2/re2.h"
#include "re2/regexp.h"
#include "re2/walker-inl.h"
#include "util/utf.h"

namespace re2 {

// Parses the regexp src and then simplifies it and sets *dst to the
// string representation of the simplified form.  Returns true on success.
// Returns false and sets *error (if error != NULL) on error.
bool Regexp::SimplifyRegexp(re2::StringView src, ParseFlags flags,
                            re2::String* dst, RegexpStatus* status) {
  internal::RegexpRef re(Parse(src, flags, status));
  if (!re)
    return false;
  internal::RegexpRef sre(re->Simplify());
  if (!sre) {
    if (status) {
      status->set_code(kRegexpInternalError);
      status->set_error_arg(src);
    }
    return false;
  }
  *dst = sre->ToString();
  return true;
}

// Assuming the simple_ flags on the children are accurate,
// is this Regexp* simple?
bool Regexp::ComputeSimple() {
  Regexp** subs;
  switch (op_) {
    case kRegexpNoMatch:
    case kRegexpEmptyMatch:
    case kRegexpLiteral:
    case kRegexpLiteralString:
    case kRegexpBeginLine:
    case kRegexpEndLine:
    case kRegexpBeginText:
    case kRegexpWordBoundary:
    case kRegexpNoWordBoundary:
    case kRegexpEndText:
    case kRegexpAnyChar:
    case kRegexpAnyByte:
    case kRegexpHaveMatch:
      return true;
    case kRegexpConcat:
    case kRegexpAlternate:
      // These are simple as long as the subpieces are simple.
      subs = sub();
      for (int i = 0; i < nsub_; i++)
        if (!subs[i]->simple())
          return false;
      return true;
    case kRegexpCharClass:
      // Simple as long as the char class is not empty, not full.
      if (ccb_ != NULL)
        return !ccb_->empty() && !ccb_->full();
      return !cc_->empty() && !cc_->full();
    case kRegexpCapture:
      subs = sub();
      return subs[0]->simple();
    case kRegexpStar:
    case kRegexpPlus:
    case kRegexpQuest:
      subs = sub();
      if (!subs[0]->simple())
        return false;
      switch (subs[0]->op_) {
        case kRegexpStar:
        case kRegexpPlus:
        case kRegexpQuest:
        case kRegexpEmptyMatch:
        case kRegexpNoMatch:
          return false;
        default:
          break;
      }
      return true;
    case kRegexpRepeat:
      return false;
  }
  RE2_LOG(DFATAL) << "Case not handled in ComputeSimple: " << op_;
  return false;
}

// Walker subclass used by Simplify.
// Coalesces runs of star/plus/quest/repeat of the same literal along with any
// occurrences of that literal into repeats of that literal. It also works for
// char classes, any char and any byte.
// PostVisit creates the coalesced result, which should then be simplified.
class CoalesceWalker : public Regexp::Walker<bool, internal::RegexpRef> {
 public:
  CoalesceWalker() {}
  internal::RegexpRef PostVisit(Regexp* re, bool, bool,
                                internal::RegexpRef* children, int count) override;
  internal::RegexpRef Copy(const internal::RegexpRef& re) override;
  internal::RegexpRef ShortVisit(Regexp* re, bool) override;

 private:
  // These functions are declared inside CoalesceWalker so that
  // they can edit the private fields of the Regexps they construct.

  // Returns true if r1 and r2 can be coalesced. In particular, ensures that
  // the parse flags are consistent. (They will not be checked again later.)
  static bool CanCoalesce(Regexp* r1, Regexp* r2);

  // Coalesces left and right. In most cases, the array elements afterwards
  // will be empty match and the coalesced op. In other cases, where part of a
  // literal string was removed to be coalesced, the array elements afterwards
  // will be the coalesced op and the remainder of the literal string.
  static void DoCoalesce(internal::RegexpRef& left, internal::RegexpRef& right);

  CoalesceWalker(const CoalesceWalker&) = delete;
  CoalesceWalker& operator=(const CoalesceWalker&) = delete;
};

// Walker subclass used by Simplify.
// The simplify walk is purely post-recursive: given the simplified children,
// PostVisit creates the simplified result.
// The child results each hold a reference to a simplified Regexp.
class SimplifyWalker : public Regexp::Walker<bool, internal::RegexpRef> {
 public:
  SimplifyWalker() {}
  bool PreVisit(Regexp* re, bool, bool* stop) override;
  internal::RegexpRef SkipChildren(Regexp* re, bool) override;
  internal::RegexpRef PostVisit(Regexp* re, bool, bool,
                                internal::RegexpRef* children, int count) override;
  internal::RegexpRef Copy(const internal::RegexpRef& re) override;
  internal::RegexpRef ShortVisit(Regexp* re, bool) override;

 private:
  // These functions are declared inside SimplifyWalker so that
  // they can edit the private fields of the Regexps they construct.

  // Creates a concatenation of two Regexp, consuming refs to re1 and re2.
  // Caller must Decref return value when done with it.
  static Regexp* Concat2(Regexp* re1, Regexp* re2, Regexp::ParseFlags flags);

  // Simplifies the expression re{min,max} in terms of *, +, and ?.
  // Returns a new regexp.  Does not edit re.  Does not consume reference to re.
  // Caller must Decref return value when done with it.
  static Regexp* SimplifyRepeat(Regexp* re, int min, int max,
                                Regexp::ParseFlags parse_flags);

  // Simplifies a character class by expanding any named classes
  // into rune ranges.  Does not edit re.  Does not consume ref to re.
  // Caller must Decref return value when done with it.
  static Regexp* SimplifyCharClass(Regexp* re);

  SimplifyWalker(const SimplifyWalker&) = delete;
  SimplifyWalker& operator=(const SimplifyWalker&) = delete;
};

// Simplifies a regular expression, returning a new regexp.
// The new regexp uses traditional Unix egrep features only,
// plus the Perl (?:) non-capturing parentheses.
// Otherwise, no POSIX or Perl additions.  The new regexp
// captures exactly the same subexpressions (with the same indices)
// as the original.
// Does not edit current object.
// Caller must Decref() return value when done with it.

Regexp* Regexp::Simplify() {
  CoalesceWalker cw;
  auto cre = cw.Walk(this, false);
  if (!cre || cw.stopped_early()) return NULL;

  SimplifyWalker sw;
  auto sre = sw.Walk(cre.get(), false);
  if (sw.stopped_early()) return NULL;
  return sre.release();
}

#define Simplify DontCallSimplify  // Avoid accidental recursion

// Compare the rewritten children with the original expression.
static bool ChildArgsChanged(Regexp* re, const internal::RegexpRef* children) {
  for (int i = 0; i < re->nsub(); i++) {
    if (children[i].get() != re->sub()[i]) return true;
  }
  return false;
}

internal::RegexpRef CoalesceWalker::Copy(const internal::RegexpRef& re) {
  return internal::RegexpRef(re->Incref());
}

internal::RegexpRef CoalesceWalker::ShortVisit(Regexp* re, bool) {
#ifndef FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION
  RE2_LOG(DFATAL) << "CoalesceWalker::ShortVisit called";
#endif
  return internal::RegexpRef(re->Incref());
}

internal::RegexpRef CoalesceWalker::PostVisit(
    Regexp* re, bool, bool, internal::RegexpRef* children, int) {
  if (re->nsub() == 0)
    return internal::RegexpRef(re->Incref());

  if (re->op() != kRegexpConcat) {
    if (!ChildArgsChanged(re, children))
      return internal::RegexpRef(re->Incref());

    // Something changed. Build a new op.
    internal::RegexpRef nre(new Regexp(re->op(), re->parse_flags()));
    nre->AllocSub(re->nsub());
    Regexp** nre_subs = nre->sub();
    for (int i = 0; i < re->nsub(); i++)
      nre_subs[i] = children[i].release();
    // Repeats and Captures have additional data that must be copied.
    if (re->op() == kRegexpRepeat) {
      nre->min_ = re->min();
      nre->max_ = re->max();
    } else if (re->op() == kRegexpCapture) {
      nre->cap_ = re->cap();
    }
    return nre;
  }

  bool can_coalesce = false;
  for (int i = 0; i < re->nsub(); i++) {
    if (i+1 < re->nsub() &&
        CanCoalesce(children[i].get(), children[i+1].get())) {
      can_coalesce = true;
      break;
    }
  }
  if (!can_coalesce) {
    if (!ChildArgsChanged(re, children))
      return internal::RegexpRef(re->Incref());

    // Something changed. Build a new op.
    internal::RegexpRef nre(new Regexp(re->op(), re->parse_flags()));
    nre->AllocSub(re->nsub());
    Regexp** nre_subs = nre->sub();
    for (int i = 0; i < re->nsub(); i++)
      nre_subs[i] = children[i].release();
    return nre;
  }

  for (int i = 0; i < re->nsub(); i++) {
    if (i+1 < re->nsub() &&
        CanCoalesce(children[i].get(), children[i+1].get()))
      DoCoalesce(children[i], children[i+1]);
  }
  // Determine how many empty matches were left by DoCoalesce.
  int n = 0;
  for (int i = n; i < re->nsub(); i++) {
    if (children[i]->op() == kRegexpEmptyMatch)
      n++;
  }
  // Build a new op.
  internal::RegexpRef nre(new Regexp(re->op(), re->parse_flags()));
  nre->AllocSub(re->nsub() - n);
  Regexp** nre_subs = nre->sub();
  for (int i = 0, j = 0; i < re->nsub(); i++) {
    if (children[i]->op() == kRegexpEmptyMatch) continue;
    nre_subs[j] = children[i].release();
    j++;
  }
  return nre;
}

bool CoalesceWalker::CanCoalesce(Regexp* r1, Regexp* r2) {
  // r1 must be a star/plus/quest/repeat of a literal, char class, any char or
  // any byte.
  if ((r1->op() == kRegexpStar ||
       r1->op() == kRegexpPlus ||
       r1->op() == kRegexpQuest ||
       r1->op() == kRegexpRepeat) &&
      (r1->sub()[0]->op() == kRegexpLiteral ||
       r1->sub()[0]->op() == kRegexpCharClass ||
       r1->sub()[0]->op() == kRegexpAnyChar ||
       r1->sub()[0]->op() == kRegexpAnyByte)) {
    // r2 must be a star/plus/quest/repeat of the same literal, char class,
    // any char or any byte.
    if ((r2->op() == kRegexpStar ||
         r2->op() == kRegexpPlus ||
         r2->op() == kRegexpQuest ||
         r2->op() == kRegexpRepeat) &&
        Regexp::Equal(r1->sub()[0], r2->sub()[0]) &&
        // The parse flags must be consistent.
        ((r1->parse_flags() & Regexp::NonGreedy) ==
         (r2->parse_flags() & Regexp::NonGreedy))) {
      return true;
    }
    // ... OR an occurrence of that literal, char class, any char or any byte
    if (Regexp::Equal(r1->sub()[0], r2)) {
      return true;
    }
    // ... OR a literal string that begins with that literal.
    if (r1->sub()[0]->op() == kRegexpLiteral &&
        r2->op() == kRegexpLiteralString &&
        r2->runes()[0] == r1->sub()[0]->rune() &&
        // The parse flags must be consistent.
        ((r1->sub()[0]->parse_flags() & Regexp::FoldCase) ==
         (r2->parse_flags() & Regexp::FoldCase))) {
      return true;
    }
  }
  return false;
}

void CoalesceWalker::DoCoalesce(internal::RegexpRef& left,
                                internal::RegexpRef& right) {
  Regexp* r1 = left.get();
  Regexp* r2 = right.get();

  internal::RegexpRef nre(Regexp::Repeat(
      r1->sub()[0]->Incref(), r1->parse_flags(), 0, 0));

  switch (r1->op()) {
    case kRegexpStar:
      nre->min_ = 0;
      nre->max_ = -1;
      break;

    case kRegexpPlus:
      nre->min_ = 1;
      nre->max_ = -1;
      break;

    case kRegexpQuest:
      nre->min_ = 0;
      nre->max_ = 1;
      break;

    case kRegexpRepeat:
      nre->min_ = r1->min();
      nre->max_ = r1->max();
      break;

    default:
      RE2_LOG(DFATAL) << "DoCoalesce failed: r1->op() is " << r1->op();
      return;
  }

  switch (r2->op()) {
    case kRegexpStar:
      nre->max_ = -1;
      goto LeaveEmpty;

    case kRegexpPlus:
      nre->min_++;
      nre->max_ = -1;
      goto LeaveEmpty;

    case kRegexpQuest:
      if (nre->max() != -1)
        nre->max_++;
      goto LeaveEmpty;

    case kRegexpRepeat:
      nre->min_ += r2->min();
      if (r2->max() == -1)
        nre->max_ = -1;
      else if (nre->max() != -1)
        nre->max_ += r2->max();
      goto LeaveEmpty;

    case kRegexpLiteral:
    case kRegexpCharClass:
    case kRegexpAnyChar:
    case kRegexpAnyByte:
      nre->min_++;
      if (nre->max() != -1)
        nre->max_++;
      goto LeaveEmpty;

    LeaveEmpty:
      left.reset(new Regexp(kRegexpEmptyMatch, Regexp::NoParseFlags));
      right = std::move(nre);
      break;

    case kRegexpLiteralString: {
      Rune r = r1->sub()[0]->rune();
      // Determine how much of the literal string is removed.
      // We know that we have at least one rune. :)
      int n = 1;
      while (n < r2->nrunes() && r2->runes()[n] == r)
        n++;
      nre->min_ += n;
      if (nre->max() != -1)
        nre->max_ += n;
      if (n == r2->nrunes())
        goto LeaveEmpty;
      left = std::move(nre);
      right.reset(Regexp::LiteralString(
          &r2->runes()[n], r2->nrunes() - n, r2->parse_flags()));
      break;
    }

    default:
      RE2_LOG(DFATAL) << "DoCoalesce failed: r2->op() is " << r2->op();
      return;
  }

}

internal::RegexpRef SimplifyWalker::Copy(const internal::RegexpRef& re) {
  return internal::RegexpRef(re->Incref());
}

internal::RegexpRef SimplifyWalker::ShortVisit(Regexp* re, bool) {
#ifndef FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION
  RE2_LOG(DFATAL) << "SimplifyWalker::ShortVisit called";
#endif
  return internal::RegexpRef(re->Incref());
}

bool SimplifyWalker::PreVisit(Regexp* re, bool, bool* stop) {
  *stop = re->simple();
  return false;
}

internal::RegexpRef SimplifyWalker::SkipChildren(Regexp* re, bool) {
  return internal::RegexpRef(re->Incref());
}

internal::RegexpRef SimplifyWalker::PostVisit(
    Regexp* re, bool, bool, internal::RegexpRef* children, int) {
  switch (re->op()) {
    case kRegexpNoMatch:
    case kRegexpEmptyMatch:
    case kRegexpLiteral:
    case kRegexpLiteralString:
    case kRegexpBeginLine:
    case kRegexpEndLine:
    case kRegexpBeginText:
    case kRegexpWordBoundary:
    case kRegexpNoWordBoundary:
    case kRegexpEndText:
    case kRegexpAnyChar:
    case kRegexpAnyByte:
    case kRegexpHaveMatch:
      // All these are always simple.
      re->simple_ = true;
      return internal::RegexpRef(re->Incref());

    case kRegexpConcat:
    case kRegexpAlternate: {
      // These are simple as long as the subpieces are simple.
      if (!ChildArgsChanged(re, children)) {
        re->simple_ = true;
        return internal::RegexpRef(re->Incref());
      }
      internal::RegexpRef nre(new Regexp(re->op(), re->parse_flags()));
      nre->AllocSub(re->nsub());
      Regexp** nre_subs = nre->sub();
      for (int i = 0; i < re->nsub(); i++)
        nre_subs[i] = children[i].release();
      nre->simple_ = true;
      return nre;
    }

    case kRegexpCapture: {
      auto newsub = std::move(children[0]);
      if (newsub.get() == re->sub()[0]) {
        re->simple_ = true;
        return internal::RegexpRef(re->Incref());
      }
      internal::RegexpRef nre(new Regexp(kRegexpCapture, re->parse_flags()));
      nre->AllocSub(1);
      nre->sub()[0] = newsub.release();
      nre->cap_ = re->cap();
      nre->simple_ = true;
      return nre;
    }

    case kRegexpStar:
    case kRegexpPlus:
    case kRegexpQuest: {
      auto newsub = std::move(children[0]);
      // Special case: repeat the empty string as much as
      // you want, but it's still the empty string.
      if (newsub->op() == kRegexpEmptyMatch)
        return newsub;

      // These are simple as long as the subpiece is simple.
      if (newsub.get() == re->sub()[0]) {
        re->simple_ = true;
        return internal::RegexpRef(re->Incref());
      }

      // These are also idempotent if flags are constant.
      if (re->op() == newsub->op() &&
          re->parse_flags() == newsub->parse_flags())
        return newsub;

      internal::RegexpRef nre(new Regexp(re->op(), re->parse_flags()));
      nre->AllocSub(1);
      nre->sub()[0] = newsub.release();
      nre->simple_ = true;
      return nre;
    }

    case kRegexpRepeat: {
      auto newsub = std::move(children[0]);
      // Special case: repeat the empty string as much as
      // you want, but it's still the empty string.
      if (newsub->op() == kRegexpEmptyMatch)
        return newsub;

      internal::RegexpRef nre(SimplifyRepeat(
          newsub.get(), re->min_, re->max_, re->parse_flags()));
      nre->simple_ = true;
      return nre;
    }

    case kRegexpCharClass: {
      internal::RegexpRef nre(SimplifyCharClass(re));
      nre->simple_ = true;
      return nre;
    }
  }

  RE2_LOG(ERROR) << "Simplify case not handled: " << re->op();
  return internal::RegexpRef(re->Incref());
}

// Creates a concatenation of two Regexp, consuming refs to re1 and re2.
// Returns a new Regexp, handing the ref to the caller.
Regexp* SimplifyWalker::Concat2(Regexp* re1, Regexp* re2,
                                Regexp::ParseFlags parse_flags) {
  Regexp* re = new Regexp(kRegexpConcat, parse_flags);
  re->AllocSub(2);
  Regexp** subs = re->sub();
  subs[0] = re1;
  subs[1] = re2;
  return re;
}

// Returns true if re is an empty-width op.
static bool IsEmptyOp(Regexp* re) {
  return (re->op() == kRegexpBeginLine ||
          re->op() == kRegexpEndLine ||
          re->op() == kRegexpWordBoundary ||
          re->op() == kRegexpNoWordBoundary ||
          re->op() == kRegexpBeginText ||
          re->op() == kRegexpEndText);
}

// Simplifies the expression re{min,max} in terms of *, +, and ?.
// Returns a new regexp.  Does not edit re.  Does not consume reference to re.
// Caller must Decref return value when done with it.
// The result will *not* necessarily have the right capturing parens
// if you call ToString() and re-parse it: (x){2} becomes (x)(x),
// but in the Regexp* representation, both (x) are marked as $1.
Regexp* SimplifyWalker::SimplifyRepeat(Regexp* re, int min, int max,
                                       Regexp::ParseFlags f) {
  // For an empty-width op OR a concatenation or alternation of empty-width
  // ops, cap the repetition count at 1.
  if (IsEmptyOp(re) ||
      ((re->op() == kRegexpConcat ||
        re->op() == kRegexpAlternate) &&
       std::all_of(re->sub(), re->sub() + re->nsub(), IsEmptyOp))) {
    min = std::min(min, 1);
    max = std::min(max, 1);
  }

  // x{n,} means at least n matches of x.
  if (max == -1) {
    // Special case: x{0,} is x*
    if (min == 0)
      return Regexp::Star(re->Incref(), f);

    // Special case: x{1,} is x+
    if (min == 1)
      return Regexp::Plus(re->Incref(), f);

    // General case: x{4,} is xxxx+
    PODArray<Regexp*> nre_subs(min);
    for (int i = 0; i < min-1; i++)
      nre_subs[i] = re->Incref();
    nre_subs[min-1] = Regexp::Plus(re->Incref(), f);
    return Regexp::Concat(nre_subs.data(), min, f);
  }

  // Special case: (x){0} matches only empty string.
  if (min == 0 && max == 0)
    return new Regexp(kRegexpEmptyMatch, f);

  // Special case: x{1} is just x.
  if (min == 1 && max == 1)
    return re->Incref();

  // General case: x{n,m} means n copies of x and m copies of x?.
  // The machine will do less work if we nest the final m copies,
  // so that x{2,5} = xx(x(x(x)?)?)?

  // Build leading prefix: xx.  Capturing only on the last one.
  Regexp* nre = NULL;
  if (min > 0) {
    PODArray<Regexp*> nre_subs(min);
    for (int i = 0; i < min; i++)
      nre_subs[i] = re->Incref();
    nre = Regexp::Concat(nre_subs.data(), min, f);
  }

  // Build and attach suffix: (x(x(x)?)?)?
  if (max > min) {
    Regexp* suf = Regexp::Quest(re->Incref(), f);
    for (int i = min+1; i < max; i++)
      suf = Regexp::Quest(Concat2(re->Incref(), suf, f), f);
    if (nre == NULL)
      nre = suf;
    else
      nre = Concat2(nre, suf, f);
  }

  if (nre == NULL) {
    // Some degenerate case, like min > max, or min < max < 0.
    // This shouldn't happen, because the parser rejects such regexps.
    RE2_LOG(DFATAL) << "Malformed repeat of " << re->ToString()
                     << " min " << min << " max " << max;
    return new Regexp(kRegexpNoMatch, f);
  }

  return nre;
}

// Simplifies a character class.
// Caller must Decref return value when done with it.
Regexp* SimplifyWalker::SimplifyCharClass(Regexp* re) {
  CharClass* cc = re->cc();

  // Special cases
  if (cc->empty())
    return new Regexp(kRegexpNoMatch, re->parse_flags());
  if (cc->full())
    return new Regexp(kRegexpAnyChar, re->parse_flags());

  return re->Incref();
}

}  // namespace re2
