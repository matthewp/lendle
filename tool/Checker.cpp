// bc-check: an ownership and borrow checker for annotated C.
//
// Per function we build a clang CFG (with lifetime-end markers) and run two
// analyses over its elements:
//
//   * backward liveness of local variables, remembering one later use of
//     each live variable (for "later used here" notes);
//   * a forward dataflow whose state holds the ownership state of every
//     owned place (init / moved / freed / null / uninit, as a may-set), the
//     set of loans each variable's value may carry, the integer "mark" tags
//     returned by region_mark functions, and the stack of open regions.
//
// A loan is created when a value flows into a ref/mut destination (a
// variable, a parameter, a return value).  A loan is in scope at a point
// when some variable that is live after that point may hold it: that's
// non-lexical lifetimes, computed Polonius-style from loan sets instead of
// explicit region variables.  Every access (read, write, move, free, borrow,
// storage end, region release) is checked against the loans in scope.
//
// Calls are checked against the callee's signature only.  Lifetime names in
// a signature unify the loans flowing in through parameters with that name,
// and those flow out through the return value (and into mut parameters whose
// pointee struct carries that lifetime).

#include "Checker.h"
#include "Annotations.h"

#include "clang/AST/ASTContext.h"
#include "clang/AST/ParentMap.h"
#include "clang/AST/RecursiveASTVisitor.h"
#include "clang/Analysis/CFG.h"
#include "clang/Basic/DiagnosticIDs.h"
#include "clang/Lex/Pragma.h"
#include "clang/Lex/Preprocessor.h"
#include "llvm/ADT/BitVector.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/Support/Format.h"
#include "llvm/Support/raw_ostream.h"

#include <chrono>
#include <deque>
#include <map>
#include <set>
#include <unordered_map>

using namespace clang;

namespace bc {

// ---------------------------------------------------------------------------
// --profile: coarse timers and counters

struct Prof {
  double t[8] = {};
  long n[8] = {};
};
static Prof prof;
enum { P_CFG, P_LIVE, P_FIX, P_REPORT, P_JOIN, P_TRANSFER, P_SCOPE, P_DECLS };
static const char *profNames[] = {"cfg build", "liveness", "fixpoint", "report pass",
                                  "join/copy/compare", "transfer", "loans in scope", "decl checks"};
struct Timer {
  int k;
  std::chrono::steady_clock::time_point s = std::chrono::steady_clock::now();
  explicit Timer(int k) : k(k) {}
  ~Timer() {
    prof.t[k] += std::chrono::duration<double>(std::chrono::steady_clock::now() - s).count();
    prof.n[k]++;
  }
};

// ---------------------------------------------------------------------------
// Pragmas

namespace {
class BCPragma : public PragmaHandler {
  std::shared_ptr<PragmaInfo> PI;
  bool unchecked;

public:
  BCPragma(llvm::StringRef name, std::shared_ptr<PragmaInfo> PI, bool u)
      : PragmaHandler(name), PI(std::move(PI)), unchecked(u) {}
  void HandlePragma(Preprocessor &PP, PragmaIntroducer Intro,
                    Token &Tok) override {
    SourceManager &SM = PP.getSourceManager();
    SourceLocation L = SM.getExpansionLoc(Intro.Loc);
    if (unchecked)
      PI->uncheckedLocs.push_back(L);
    else
      PI->checkedFiles.insert(SM.getFileID(L));
    Token T = Tok;
    while (T.isNot(tok::eod))
      PP.Lex(T);
  }
};
} // namespace

void registerPragmas(Preprocessor &PP, std::shared_ptr<PragmaInfo> PI) {
  PP.AddPragmaHandler("bc", new BCPragma("checked", PI, false));
  PP.AddPragmaHandler("bc", new BCPragma("unchecked", PI, true));
}

// ---------------------------------------------------------------------------
// Diagnostics

enum DiagKind {
  // ownership
  D_UseMoved, D_UseFreed, D_UseUninit, D_DoubleFree, D_Leak, D_LeakMaybe,
  D_LeakParam, D_Overwrite, D_FreeLeaksField, D_MovePartial,
  D_MoveOutOfRef, D_MovedOutOfBorrow, D_OwnFromBorrow, D_OwnFromRaw,
  D_OwnTempDiscarded, D_OwnTempBorrowed,
  // borrows
  D_UseWhileMut, D_AssignBorrowed, D_MoveBorrowed, D_FreeBorrowed,
  D_SharedWhileMut, D_MutWhileShared, D_MutTwice, D_NotLongEnough,
  D_ArgMutTwice, D_ArgMutShared, D_MutFromRef, D_AssignThroughRef,
  D_ReturnLocal, D_ReturnOwnedLocal, D_ReturnLtMismatch, D_ReturnRegion,
  D_StoreLocal, D_StoreOwnedLocal, D_StoreLtMismatch, D_StoreRegion,
  // regions
  D_RegionReleased, D_RegionUnknown, D_RegionAlreadyReleased,
  D_RegionMismatch, D_RegionOpenAtReturn,
  // declarations
  D_NeedAnn, D_NeedAnnRet, D_NeedAnnLocal, D_UndeclaredLt, D_ElideFail,
  // notes
  N_MovedHere, N_FreedHere, N_BorrowHere, N_UsedLater, N_DeclaredHere,
  N_AllocHere, N_RegionOpened, N_Info,
  D_Count
};

struct DiagSpec {
  DiagnosticsEngine::Level level;
  const char *text;
};

static const DiagSpec kDiags[D_Count] = {
    {DiagnosticsEngine::Error, "use of moved value '%0'"},
    {DiagnosticsEngine::Error, "use of '%0' after it was freed"},
    {DiagnosticsEngine::Error, "use of uninitialized owned pointer '%0'"},
    {DiagnosticsEngine::Error, "double free of '%0'"},
    {DiagnosticsEngine::Error, "'%0' leaks: owned pointer is not freed or moved before the end of its scope"},
    {DiagnosticsEngine::Error, "'%0' may leak: owned pointer is freed or moved on some paths but not others"},
    {DiagnosticsEngine::Error, "owned parameter '%0' leaks: it is not freed or moved before returning"},
    {DiagnosticsEngine::Error, "assigning to '%0' leaks the owned pointer it held"},
    {DiagnosticsEngine::Error, "freeing '%0' leaks '%1', which it owns"},
    {DiagnosticsEngine::Error, "cannot move '%0' while '%1' is moved out or uninitialized"},
    {DiagnosticsEngine::Error, "cannot move out of '%0', which is behind a shared reference"},
    {DiagnosticsEngine::Error, "'%0' is moved out of a borrowed struct and not replaced before returning"},
    {DiagnosticsEngine::Error, "cannot store a borrowed pointer in owned '%0'"},
    {DiagnosticsEngine::Error, "cannot take ownership of a pointer returned by unannotated '%0'"},
    {DiagnosticsEngine::Error, "owned pointer returned by '%0' is discarded (leak)"},
    {DiagnosticsEngine::Error, "owned pointer returned by '%0' is only borrowed, so it is never freed (leak)"},
    {DiagnosticsEngine::Error, "cannot use '%0' because it is mutably borrowed"},
    {DiagnosticsEngine::Error, "cannot assign to '%0' because it is borrowed"},
    {DiagnosticsEngine::Error, "cannot move out of '%0' because it is borrowed"},
    {DiagnosticsEngine::Error, "cannot free '%0' because it is borrowed"},
    {DiagnosticsEngine::Error, "cannot borrow '%0' as shared because it is also borrowed as mutable"},
    {DiagnosticsEngine::Error, "cannot borrow '%0' as mutable because it is also borrowed as shared"},
    {DiagnosticsEngine::Error, "cannot borrow '%0' as mutable more than once at a time"},
    {DiagnosticsEngine::Error, "'%0' does not live long enough"},
    {DiagnosticsEngine::Error, "cannot borrow '%0' as mutable more than once in the same call"},
    {DiagnosticsEngine::Error, "cannot borrow '%0' as mutable because another argument of the same call borrows it"},
    {DiagnosticsEngine::Error, "cannot borrow '%0' as mutable: it is a shared reference"},
    {DiagnosticsEngine::Error, "cannot assign through shared reference '%0'"},
    {DiagnosticsEngine::Error, "returning a reference to local variable '%0'"},
    {DiagnosticsEngine::Error, "returning a reference to data owned by '%0', which is freed or moved by the caller's rules"},
    {DiagnosticsEngine::Error, "returned borrow has lifetime '%0' but the signature promises '%1'"},
    {DiagnosticsEngine::Error, "returning memory from a region opened in this function"},
    {DiagnosticsEngine::Error, "storing a reference to local variable '%0' where the caller can see it"},
    {DiagnosticsEngine::Error, "storing a reference to data owned by '%0' where the caller can see it"},
    {DiagnosticsEngine::Error, "stored borrow has lifetime '%0' but the field needs '%1'"},
    {DiagnosticsEngine::Error, "storing memory from a region opened in this function where the caller can see it"},
    {DiagnosticsEngine::Error, "region released while '%0' still points into it"},
    {DiagnosticsEngine::Error, "cannot tell which region '%0' releases: pass the value returned by a region_mark function"},
    {DiagnosticsEngine::Error, "region released by '%0' is not open here (already released?)"},
    {DiagnosticsEngine::Error, "open regions differ between the paths that meet here"},
    {DiagnosticsEngine::Error, "region opened here is still open when the function returns"},
    {DiagnosticsEngine::Error, "pointer '%0' needs an ownership annotation: own, ref(..) or mut(..)"},
    {DiagnosticsEngine::Error, "return type of '%0' is a pointer without an ownership annotation"},
    {DiagnosticsEngine::Error, "local pointer '%0' needs an ownership annotation: own, ref(..) or mut(..)"},
    {DiagnosticsEngine::Error, "lifetime '%0' is not declared; add it to lifetimes(...)"},
    {DiagnosticsEngine::Error, "cannot infer the lifetime of the borrow returned by '%0': name it with lifetimes(...)"},
    {DiagnosticsEngine::Note, "moved here"},
    {DiagnosticsEngine::Note, "freed here"},
    {DiagnosticsEngine::Note, "borrow of '%0' created here"},
    {DiagnosticsEngine::Note, "borrow later used here"},
    {DiagnosticsEngine::Note, "'%0' declared here"},
    {DiagnosticsEngine::Note, "allocated from the region here"},
    {DiagnosticsEngine::Note, "region opened here"},
    {DiagnosticsEngine::Note, "%0"},
};

class Diags {
  DiagnosticsEngine &DE;
  SourceManager &SM;
  unsigned ids[D_Count];
  std::set<std::pair<unsigned, int>> seen;
  std::vector<std::pair<unsigned, unsigned>> uncheckedRanges; // raw offsets
  FileID uncheckedFile;
  bool lastReported = false;

public:
  Diags(DiagnosticsEngine &DE, SourceManager &SM) : DE(DE), SM(SM) {
    for (int i = 0; i < D_Count; i++)
      ids[i] = DE.getDiagnosticIDs()->getCustomDiagID(
          (DiagnosticIDs::Level)kDiags[i].level, kDiags[i].text);
  }
  void addUnchecked(SourceLocation b, SourceLocation e) {
    uncheckedRanges.push_back({b.getRawEncoding(), e.getRawEncoding()});
  }
  bool inUnchecked(SourceLocation L) const {
    if (L.isInvalid())
      return false;
    L = SM.getExpansionLoc(L);
    for (auto &r : uncheckedRanges) {
      SourceLocation b = SourceLocation::getFromRawEncoding(r.first);
      SourceLocation e = SourceLocation::getFromRawEncoding(r.second);
      if (SM.getFileID(b) != SM.getFileID(L))
        continue;
      unsigned o = SM.getFileOffset(L);
      if (o >= SM.getFileOffset(b) && o <= SM.getFileOffset(e))
        return true;
    }
    return false;
  }
  // Report an error (deduplicated by location and kind). Notes attach to the
  // last error and are dropped if it was suppressed.
  bool error(SourceLocation L, DiagKind k, std::vector<std::string> args = {}) {
    L = SM.getExpansionLoc(L);
    lastReported = false;
    if (inUnchecked(L))
      return false;
    if (!seen.insert({L.getRawEncoding(), (int)k}).second)
      return false;
    auto DB = DE.Report(L, ids[k]);
    for (auto &a : args)
      DB << a;
    lastReported = true;
    return true;
  }
  void note(SourceLocation L, DiagKind k, std::vector<std::string> args = {}) {
    if (!lastReported || L.isInvalid())
      return;
    L = SM.getExpansionLoc(L);
    auto DB = DE.Report(L, ids[k]);
    for (auto &a : args)
      DB << a;
  }
};

// ---------------------------------------------------------------------------
// Places: a local variable and a path of field / deref / index projections.

struct Proj {
  enum K : uint8_t { Deref, Field, Index } k;
  const FieldDecl *fd = nullptr;
  bool operator==(const Proj &o) const { return k == o.k && fd == o.fd; }
};

struct Place {
  const VarDecl *root = nullptr;
  std::vector<Proj> proj;

  bool valid() const { return root != nullptr; }
  Place with(Proj p) const {
    Place r = *this;
    r.proj.push_back(p);
    return r;
  }
  Place deref() const { return with({Proj::Deref, nullptr}); }
  Place field(const FieldDecl *f) const { return with({Proj::Field, f}); }
  Place index() const { return with({Proj::Index, nullptr}); }
  Place prefix(size_t n) const {
    Place r;
    r.root = root;
    r.proj.assign(proj.begin(), proj.begin() + n);
    return r;
  }
  bool hasDeref() const {
    for (auto &p : proj)
      if (p.k == Proj::Deref)
        return true;
    return false;
  }
  std::string key() const {
    std::string s = std::to_string((uintptr_t)root);
    for (auto &p : proj) {
      if (p.k == Proj::Deref)
        s += "/*";
      else if (p.k == Proj::Index)
        s += "/[]";
      else
        s += "/" + std::to_string((uintptr_t)p.fd);
    }
    return s;
  }
  std::string name() const {
    if (!root)
      return "?";
    std::string s = root->getName().str();
    for (size_t i = 0; i < proj.size(); i++) {
      const Proj &p = proj[i];
      if (p.k == Proj::Deref && i + 1 < proj.size() &&
          proj[i + 1].k == Proj::Field) {
        s += "->" + proj[i + 1].fd->getName().str();
        i++;
      } else if (p.k == Proj::Deref) {
        s = "*" + s;
      } else if (p.k == Proj::Field) {
        s += "." + p.fd->getName().str();
      } else {
        s += "[]";
      }
    }
    return s;
  }
};

static bool isPrefix(const Place &a, const Place &b) {
  if (a.root != b.root || a.proj.size() > b.proj.size())
    return false;
  for (size_t i = 0; i < a.proj.size(); i++)
    if (!(a.proj[i] == b.proj[i]))
      return false;
  return true;
}
static bool overlap(const Place &a, const Place &b) {
  return isPrefix(a, b) || isPrefix(b, a);
}

static QualType typeAt(const Place &P, size_t n) {
  QualType T = P.root->getType();
  for (size_t i = 0; i < n && !T.isNull(); i++) {
    if (P.proj[i].k == Proj::Field)
      T = P.proj[i].fd->getType();
    else
      T = pointeeOf(T);
  }
  return T;
}
static Ann placeAnn(const Place &P) { return readAnn(typeAt(P, P.proj.size())); }

// ---------------------------------------------------------------------------
// Loans and dataflow state

using LoanSet = std::set<int>;

struct Loan {
  Place place;
  bool mut = false;
  SourceLocation loc;
  int region = -1;                   // region loan: index of the region
  const ParmVarDecl *param = nullptr; // loan held by the caller (parameter)
  std::string lt;                    // lifetime of a parameter loan
};

enum OwnBits : uint8_t {
  UNINIT = 1, INIT = 2, MOVED = 4, FREED = 8, NUL = 16, UNKNOWN = 32,
};
static const uint8_t VALID = INIT | NUL | UNKNOWN;

// Places are numbered densely per function, so the ownership state can be a
// flat sorted vector of small records (cheap to copy and to merge).
struct PlaceTable {
  std::unordered_map<std::string, int> ids;
  std::vector<Place> places;
  // Local variables, numbered in pointer order (so bit order = the order
  // std::set<const VarDecl *> used to iterate in).
  std::vector<const VarDecl *> vars;
  llvm::DenseMap<const VarDecl *, unsigned> varIds;
  int varId(const VarDecl *V) const {
    auto it = varIds.find(V);
    return it == varIds.end() ? -1 : (int)it->second;
  }
  int id(const Place &P) {
    auto r = ids.emplace(P.key(), (int)places.size());
    if (r.second)
      places.push_back(P);
    return r.first->second;
  }
};
static PlaceTable *gPlaces = nullptr; // the function being analyzed

struct OwnInfo {
  uint8_t bits = 0;
  SourceLocation where; // last move / free
  int pid = -1;
  const Place &place() const { return gPlaces->places[pid]; }
};

// Sorted by place id.
struct OwnMap {
  using value_type = std::pair<int, OwnInfo>;
  std::vector<value_type> v;
  using iterator = std::vector<value_type>::iterator;
  using const_iterator = std::vector<value_type>::const_iterator;
  iterator begin() { return v.begin(); }
  iterator end() { return v.end(); }
  const_iterator begin() const { return v.begin(); }
  const_iterator end() const { return v.end(); }
  size_t size() const { return v.size(); }
  static bool less(const value_type &a, int k) { return a.first < k; }
  iterator find(int k) {
    auto it = std::lower_bound(v.begin(), v.end(), k, less);
    return it != v.end() && it->first == k ? it : v.end();
  }
  const_iterator find(int k) const {
    auto it = std::lower_bound(v.begin(), v.end(), k, less);
    return it != v.end() && it->first == k ? it : v.end();
  }
  OwnInfo &operator[](int k) {
    auto it = std::lower_bound(v.begin(), v.end(), k, less);
    if (it == v.end() || it->first != k)
      it = v.insert(it, {k, OwnInfo{}});
    return it->second;
  }
  iterator erase(iterator it) { return v.erase(it); }
  void erase(int k) {
    auto it = find(k);
    if (it != v.end())
      v.erase(it);
  }
};

// A sorted vector of variables: std::set's interface, one allocation.
struct VarSet {
  std::vector<const VarDecl *> v;
  using iterator = std::vector<const VarDecl *>::iterator;
  using const_iterator = std::vector<const VarDecl *>::const_iterator;
  iterator begin() { return v.begin(); }
  iterator end() { return v.end(); }
  const_iterator begin() const { return v.begin(); }
  const_iterator end() const { return v.end(); }
  size_t size() const { return v.size(); }
  size_t count(const VarDecl *x) const {
    return std::binary_search(v.begin(), v.end(), x);
  }
  void insert(const VarDecl *x) {
    auto it = std::lower_bound(v.begin(), v.end(), x);
    if (it == v.end() || *it != x)
      v.insert(it, x);
  }
  void insert(const_iterator b, const_iterator e) {
    std::vector<const VarDecl *> r;
    r.reserve(v.size() + (e - b));
    std::set_union(v.begin(), v.end(), b, e, std::back_inserter(r));
    v.swap(r);
  }
  void erase(const VarDecl *x) {
    auto it = std::lower_bound(v.begin(), v.end(), x);
    if (it != v.end() && *it == x)
      v.erase(it);
  }
  iterator erase(iterator it) { return v.erase(it); }
  bool operator==(const VarSet &o) const { return v == o.v; }
  bool operator!=(const VarSet &o) const { return v != o.v; }
};

struct State {
  bool reached = false;
  OwnMap own;
  VarSet fresh; // pointee fields uninitialized (malloc'd)
  std::map<const VarDecl *, LoanSet> outer, inner;
  std::map<const VarDecl *, std::set<int>> marks;
  std::vector<int> regions;

  bool operator==(const State &o) const {
    if (reached != o.reached || fresh != o.fresh || outer != o.outer ||
        inner != o.inner || marks != o.marks || regions != o.regions ||
        own.size() != o.own.size())
      return false;
    for (auto &kv : own) {
      auto it = o.own.find(kv.first);
      if (it == o.own.end() || it->second.bits != kv.second.bits)
        return false;
    }
    return true;
  }
};

static void unionInto(LoanSet &a, const LoanSet &b) { a.insert(b.begin(), b.end()); }

// Read a per-variable entry without inserting an empty one.
template <class M>
static const typename M::mapped_type &get(const M &m, const VarDecl *V) {
  static const typename M::mapped_type empty{};
  auto it = m.find(V);
  return it == m.end() ? empty : it->second;
}

static OwnInfo lookupOwn(const State &S, const Place &P) {
  int pid = gPlaces->id(P);
  auto it = S.own.find(pid);
  if (it != S.own.end())
    return it->second;
  OwnInfo o;
  o.pid = pid;
  if (P.proj.empty())
    o.bits = UNKNOWN;
  else if (P.proj.size() == 2 && P.proj[0].k == Proj::Deref &&
           P.proj[1].k == Proj::Field && S.fresh.count(P.root))
    o.bits = UNINIT;
  else if (P.hasDeref())
    o.bits = INIT;
  else
    o.bits = UNKNOWN;
  return o;
}

static void setOwn(State &S, const Place &P, uint8_t bits, SourceLocation w = {}) {
  int pid = gPlaces->id(P);
  OwnInfo &o = S.own[pid];
  o.bits = bits;
  o.where = w;
  o.pid = pid;
}

static void eraseSub(State &S, const Place &P) {
  for (auto it = S.own.begin(); it != S.own.end();) {
    const Place &Q = it->second.place();
    if (Q.proj.size() > P.proj.size() && isPrefix(P, Q))
      it = S.own.erase(it);
    else
      ++it;
  }
}

// Join `from` into `into`; returns whether `into` changed (ignoring the
// move/free locations, like State::operator==). Both own maps are sorted by
// key, so they are walked side by side; a key on one side only is joined
// with the other side's default for that place.
static bool joinInto(State &into, const State &from) {
  if (!from.reached)
    return false;
  if (!into.reached) {
    into = from;
    return true;
  }
  bool changed = false;
  std::vector<OwnInfo> added; // keys only in `from`
  auto a = into.own.begin();
  auto b = from.own.begin();
  while (a != into.own.end() || b != from.own.end()) {
    if (b == from.own.end() || (a != into.own.end() && a->first < b->first)) {
      uint8_t nb = a->second.bits | lookupOwn(from, a->second.place()).bits;
      if (nb != a->second.bits) {
        a->second.bits = nb;
        changed = true;
      }
      ++a;
    } else if (a == into.own.end() || b->first < a->first) {
      OwnInfo d = lookupOwn(into, b->second.place());
      OwnInfo m;
      m.pid = b->second.pid;
      m.bits = d.bits | b->second.bits;
      m.where = d.where.isValid() ? d.where : b->second.where;
      added.push_back(m);
      changed = true;
      ++b;
    } else {
      uint8_t nb = a->second.bits | b->second.bits;
      if (nb != a->second.bits) {
        a->second.bits = nb;
        changed = true;
      }
      if (!a->second.where.isValid())
        a->second.where = b->second.where;
      ++a;
      ++b;
    }
  }
  for (auto &m : added)
    into.own[m.pid] = m;
  size_t nf = into.fresh.size();
  into.fresh.insert(from.fresh.begin(), from.fresh.end());
  changed |= into.fresh.size() != nf;
  auto unionMap = [&](auto &dst, const auto &src) {
    for (auto &kv : src) {
      if (kv.second.empty())
        continue;
      auto &d = dst[kv.first];
      size_t n = d.size();
      d.insert(kv.second.begin(), kv.second.end());
      changed |= d.size() != n;
    }
  };
  unionMap(into.outer, from.outer);
  unionMap(into.inner, from.inner);
  unionMap(into.marks, from.marks);
  return changed;
}

// ---------------------------------------------------------------------------
// Abstract values of expressions

struct AbsVal {
  enum Kind { Unknown, Null, Scalar, Own, Borrow, Raw } k = Unknown;
  bool hasPlace = false; // value read from `place` (a move source)
  Place place;
  bool hasAddr = false; // &addr, or an array decayed to a pointer
  Place addr;
  bool derived = false; // pointer arithmetic on the place's value
  bool ownTemp = false; // owned pointer from a call, not held anywhere
  bool fresh = false;   // ...from an allocator
  Ann ann;
  LoanSet outer, inner;
  const VarDecl *innerOwner = nullptr;
  std::set<int> marks;
  uint8_t bits = 0;
  std::string calleeName;
};

// ---------------------------------------------------------------------------
// Function signatures

enum Builtin { B_None, B_Alloc, B_OwnRet, B_Free, B_Realloc };

struct FnSig {
  const FunctionDecl *fd = nullptr;
  std::vector<Ann> params;
  std::vector<std::string> plt;               // resolved top lifetimes
  std::vector<std::vector<std::string>> pargs; // resolved struct args
  Ann ret;
  std::string rlt;
  std::vector<std::string> rargs;
  bool variadic = false;
  bool mark = false, release = false;
  Builtin builtin = B_None;
  bool elisionFailed = false;
  std::string name;
};

static bool sigHasAnn(const FunctionDecl *FD) {
  Ann r = readAnn(FD->getReturnType());
  if (r.kind != PK::None || !r.args.empty())
    return true;
  for (auto *P : FD->parameters()) {
    Ann a = readAnn(P->getType());
    if (a.kind != PK::None || !a.args.empty())
      return true;
  }
  return false;
}

static FnSig buildSig(const FunctionDecl *FD) {
  FnSig s;
  s.fd = FD;
  s.name = FD->getNameAsString();
  const FunctionDecl *best = FD;
  if (const FunctionDecl *Def = FD->getDefinition())
    if (sigHasAnn(Def))
      best = Def;
  if (!sigHasAnn(best))
    for (const FunctionDecl *R : FD->redecls())
      if (sigHasAnn(R)) {
        best = R;
        break;
      }
  bool annotated = sigHasAnn(best);
  s.variadic = FD->isVariadic();
  s.mark = hasDeclAnnotation(FD, "bc.region_mark");
  s.release = hasDeclAnnotation(FD, "bc.region_release");
  s.ret = readAnn(best->getReturnType());
  for (auto *P : best->parameters())
    s.params.push_back(readAnn(P->getType()));

  if (!annotated) {
    llvm::StringRef n = FD->getName();
    if (n == "malloc" || n == "calloc" || n == "aligned_alloc")
      s.builtin = B_Alloc;
    else if (n == "strdup" || n == "strndup" || n == "fopen" ||
             n == "fdopen" || n == "tmpfile" || n == "open_memstream")
      s.builtin = B_OwnRet;
    else if (n == "free" || n == "fclose")
      s.builtin = B_Free;
    else if (n == "realloc" || n == "reallocarray")
      s.builtin = B_Realloc;
    if (s.builtin == B_Alloc || s.builtin == B_OwnRet ||
        s.builtin == B_Realloc)
      s.ret.kind = PK::Own;
    if ((s.builtin == B_Free || s.builtin == B_Realloc) && !s.params.empty())
      s.params[0].kind = PK::Own;
  }

  // Resolve elided lifetimes: each '_' input is distinct; an '_' output takes
  // the single input lifetime, if there is exactly one.
  std::vector<std::string> inputs;
  auto addInput = [&](const std::string &l) {
    if (l == "static" || l == "region")
      return;
    if (std::find(inputs.begin(), inputs.end(), l) == inputs.end())
      inputs.push_back(l);
  };
  for (size_t i = 0; i < s.params.size(); i++) {
    const Ann &a = s.params[i];
    std::string l = a.lt;
    if (a.isBorrow() && l == "_")
      l = "_" + std::to_string(i);
    s.plt.push_back(a.isBorrow() ? l : "");
    if (a.isBorrow())
      addInput(l);
    std::vector<std::string> args;
    for (size_t j = 0; j < a.args.size(); j++) {
      std::string x = a.args[j];
      if (x == "_")
        x = "_" + std::to_string(i) + "." + std::to_string(j);
      args.push_back(x);
      addInput(x);
    }
    s.pargs.push_back(args);
  }
  auto resolveOut = [&](const std::string &l) -> std::string {
    if (l != "_")
      return l;
    if (inputs.size() == 1)
      return inputs[0];
    s.elisionFailed = true;
    return "?";
  };
  if (s.ret.isBorrow())
    s.rlt = resolveOut(s.ret.lt);
  for (auto &x : s.ret.args)
    s.rargs.push_back(resolveOut(x));
  return s;
}

// ---------------------------------------------------------------------------
// Per-function analysis

// A set of local variables as a bit vector over PlaceTable::vars.
struct LiveSet {
  llvm::BitVector b;
  bool count(const VarDecl *V) const {
    int i = gPlaces->varId(V);
    return i >= 0 && (unsigned)i < b.size() && b.test(i);
  }
  bool operator==(const LiveSet &o) const { return b == o.b; }
  bool operator!=(const LiveSet &o) const { return b != o.b; }
};

// What one CFG element reads (gen) and overwrites or ends (def).
struct UseDef {
  llvm::SmallVector<std::pair<const VarDecl *, const Stmt *>, 1> gen;
  const VarDecl *def = nullptr;
  llvm::SmallVector<unsigned, 1> genIds;
  int defId = -1;
};

enum Acc { A_Read, A_ReadShallow, A_Write, A_Move, A_Free, A_Dead, A_BorrowShared, A_BorrowMut };

class FunctionAnalyzer {
  ASTContext &Ctx;
  SourceManager &SM;
  Diags &D;
  std::map<const FunctionDecl *, FnSig> &sigs;
  const FunctionDecl *FD;
  FnSig self;
  std::unique_ptr<CFG> cfg;
  std::unique_ptr<ParentMap> PM;
  Options opts;

  std::vector<Loan> loans;
  std::map<std::string, int> loanIds;
  std::map<const Stmt *, int> regionIds;
  std::vector<SourceLocation> regionLocs;
  std::unordered_map<const Expr *, AbsVal> vals;

  std::vector<LiveSet> liveIn, liveOut; // by block id
  std::vector<std::vector<UseDef>> ud;  // by block id, element

  // Per-element context during transfer.
  bool reporting = false;
  bool reportedMismatch = false;
  const LiveSet *liveAfter = nullptr;
  const CFGBlock *curBlock = nullptr;
  size_t curIdx = 0;
  const VarDecl *defVar = nullptr;

public:
  FunctionAnalyzer(ASTContext &C, Diags &D,
                   std::map<const FunctionDecl *, FnSig> &sigs,
                   const FunctionDecl *FD, Options o)
      : Ctx(C), SM(C.getSourceManager()), D(D), sigs(sigs), FD(FD), opts(o) {}

  const FnSig &sigOf(const FunctionDecl *F) {
    F = F->getFirstDecl();
    auto it = sigs.find(F);
    if (it != sigs.end())
      return it->second;
    return sigs[F] = buildSig(F);
  }

  PlaceTable placeTable;

  void run() {
    gPlaces = &placeTable;
    self = sigOf(FD);
    CFG::BuildOptions BO;
    BO.AddLifetime = true;
    BO.AddScopes = false;
    BO.setAllAlwaysAdd();
    {
      Timer t(P_CFG);
      cfg = CFG::buildCFG(FD, FD->getBody(), &Ctx, BO);
      if (!cfg)
        return;
      PM = std::make_unique<ParentMap>(FD->getBody());
    }
    {
      Timer t(P_LIVE);
      computeUseDef();
      computeLiveness();
    }
    dataflow();
  }

private:
  // ---- loans ----
  int mkLoan(const Stmt *site, const Place &P, bool mut) {
    std::string k = std::to_string((uintptr_t)site) + "|" + P.key() + "|" +
                    (mut ? "m" : "s");
    auto it = loanIds.find(k);
    if (it != loanIds.end())
      return it->second;
    Loan L;
    L.place = P;
    L.mut = mut;
    L.loc = site->getBeginLoc();
    loans.push_back(L);
    return loanIds[k] = (int)loans.size() - 1;
  }
  int mkParamLoan(const ParmVarDecl *P, const std::string &lt) {
    std::string k = "param|" + std::to_string((uintptr_t)P) + "|" + lt;
    auto it = loanIds.find(k);
    if (it != loanIds.end())
      return it->second;
    Loan L;
    L.param = P;
    L.lt = lt;
    L.loc = P->getLocation();
    loans.push_back(L);
    return loanIds[k] = (int)loans.size() - 1;
  }
  int mkRegionLoan(const Stmt *site, int region) {
    std::string k = "region|" + std::to_string((uintptr_t)site) + "|" +
                    std::to_string(region);
    auto it = loanIds.find(k);
    if (it != loanIds.end())
      return it->second;
    Loan L;
    L.region = region;
    L.loc = site->getBeginLoc();
    loans.push_back(L);
    return loanIds[k] = (int)loans.size() - 1;
  }
  int regionIdFor(const Stmt *site) {
    auto it = regionIds.find(site);
    if (it != regionIds.end())
      return it->second;
    regionLocs.push_back(site->getBeginLoc());
    return regionIds[site] = (int)regionLocs.size() - 1;
  }

  // ---- places ----
  Place placeOf(const Expr *E) {
    E = E->IgnoreParens();
    if (auto *DRE = dyn_cast<DeclRefExpr>(E)) {
      if (auto *VD = dyn_cast<VarDecl>(DRE->getDecl()))
        if (VD->hasLocalStorage())
          return Place{VD, {}};
      return {};
    }
    if (auto *ME = dyn_cast<MemberExpr>(E)) {
      auto *FDl = dyn_cast<FieldDecl>(ME->getMemberDecl());
      if (!FDl)
        return {};
      Place b;
      if (ME->isArrow()) {
        bool arr = false;
        b = placeOfPtr(ME->getBase(), arr);
        if (!b.valid())
          return {};
        b = arr ? b.index() : b.deref();
      } else {
        b = placeOf(ME->getBase());
        if (!b.valid())
          return {};
      }
      return b.field(FDl);
    }
    if (auto *UO = dyn_cast<UnaryOperator>(E)) {
      if (UO->getOpcode() == UO_Deref) {
        bool arr = false;
        Place b = placeOfPtr(UO->getSubExpr(), arr);
        if (!b.valid())
          return {};
        return arr ? b.index() : b.deref();
      }
      return {};
    }
    if (auto *AS = dyn_cast<ArraySubscriptExpr>(E)) {
      bool arr = false;
      Place b = placeOfPtr(AS->getBase(), arr);
      if (!b.valid())
        return {};
      return arr ? b.index() : b.deref();
    }
    if (auto *IC = dyn_cast<ImplicitCastExpr>(E))
      if (IC->getCastKind() == CK_NoOp || IC->getCastKind() == CK_LValueBitCast)
        return placeOf(IC->getSubExpr());
    return {};
  }
  // The place whose value a pointer rvalue is (or the array it decays from).
  Place placeOfPtr(const Expr *E, bool &isArray) {
    E = E->IgnoreParens();
    if (auto *IC = dyn_cast<CastExpr>(E)) {
      if (IC->getCastKind() == CK_LValueToRValue) {
        isArray = false;
        return placeOf(IC->getSubExpr());
      }
      if (IC->getCastKind() == CK_ArrayToPointerDecay) {
        isArray = true;
        return placeOf(IC->getSubExpr());
      }
      if (IC->getCastKind() == CK_NoOp || IC->getCastKind() == CK_BitCast)
        return placeOfPtr(IC->getSubExpr(), isArray);
      return {};
    }
    if (auto *BO = dyn_cast<BinaryOperator>(E)) {
      if (BO->isAdditiveOp()) {
        const Expr *p = BO->getLHS()->getType()->isPointerType() ? BO->getLHS()
                                                                  : BO->getRHS();
        return placeOfPtr(p, isArray);
      }
    }
    return {};
  }

  bool isBorrowVar(const VarDecl *V) { return readAnn(V->getType()).isBorrow(); }

  // ---- values ----
  AbsVal val(const Expr *E) {
    if (!E)
      return {};
    E = E->IgnoreParens();
    auto it = vals.find(E);
    if (it != vals.end())
      return it->second;
    if (auto *CE = dyn_cast<ConstantExpr>(E))
      return val(CE->getSubExpr());
    if (auto *FE = dyn_cast<FullExpr>(E))
      return val(FE->getSubExpr());
    if (auto *IC = dyn_cast<ImplicitCastExpr>(E))
      if (IC->getCastKind() != CK_LValueToRValue)
        return val(IC->getSubExpr());
    if (E->isNullPointerConstant(Ctx, Expr::NPC_ValueDependentIsNotNull)) {
      AbsVal v;
      v.k = AbsVal::Null;
      return v;
    }
    return {};
  }

  // ---- liveness ----
  void useDef(const CFGElement &El,
              llvm::SmallVectorImpl<std::pair<const VarDecl *, const Stmt *>> &gen,
              const VarDecl *&def) {
    def = nullptr;
    if (auto LE = El.getAs<CFGLifetimeEnds>()) {
      def = LE->getVarDecl();
      return;
    }
    auto CS = El.getAs<CFGStmt>();
    if (!CS)
      return;
    const Stmt *S = CS->getStmt();
    if (auto *DRE = dyn_cast<DeclRefExpr>(S)) {
      auto *VD = dyn_cast<VarDecl>(DRE->getDecl());
      if (!VD || !VD->hasLocalStorage())
        return;
      const Stmt *P = PM->getParentIgnoreParens(DRE);
      if (auto *BO = dyn_cast_or_null<BinaryOperator>(P))
        if (BO->getOpcode() == BO_Assign &&
            BO->getLHS()->IgnoreParens() == DRE)
          return;
      gen.push_back({VD, DRE});
      return;
    }
    if (auto *BO = dyn_cast<BinaryOperator>(S)) {
      if (BO->getOpcode() == BO_Assign)
        if (auto *DRE = dyn_cast<DeclRefExpr>(BO->getLHS()->IgnoreParens()))
          if (auto *VD = dyn_cast<VarDecl>(DRE->getDecl()))
            def = VD;
      return;
    }
    if (auto *DS = dyn_cast<DeclStmt>(S))
      if (DS->isSingleDecl())
        def = dyn_cast<VarDecl>(DS->getSingleDecl());
  }

  static void liveStep(const UseDef &u, LiveSet &L) {
    if (u.defId >= 0)
      L.b.reset(u.defId);
    for (unsigned g : u.genIds)
      L.b.set(g);
  }

  void computeUseDef() {
    ud.assign(cfg->getNumBlockIDs(), {});
    for (const CFGBlock *B : *cfg) {
      auto &v = ud[B->getBlockID()];
      v.resize(B->size());
      size_t i = 0;
      for (const CFGElement &El : *B) {
        useDef(El, v[i].gen, v[i].def);
        i++;
      }
    }
    // number the variables, in pointer order
    std::vector<const VarDecl *> all;
    for (auto &blk : ud)
      for (auto &e : blk) {
        if (e.def)
          all.push_back(e.def);
        for (auto &g : e.gen)
          all.push_back(g.first);
      }
    std::sort(all.begin(), all.end());
    all.erase(std::unique(all.begin(), all.end()), all.end());
    gPlaces->vars = all;
    for (unsigned k = 0; k < all.size(); k++)
      gPlaces->varIds[all[k]] = k;
    for (auto &blk : ud)
      for (auto &e : blk) {
        e.defId = e.def ? (int)gPlaces->varIds[e.def] : -1;
        for (auto &g : e.gen)
          e.genIds.push_back(gPlaces->varIds[g.first]);
      }
  }

  // The nearest later use of V after the current element: breadth-first
  // over the CFG, successors in order, stopping at redefinitions (the same
  // rule rustc uses for "borrow later used here"). Only computed for notes.
  const Stmt *laterUse(const VarDecl *V) {
    if (!curBlock)
      return nullptr;
    std::vector<const CFGBlock *> queue;
    std::set<const CFGBlock *> seen;
    auto scan = [&](const CFGBlock *B, size_t from,
                    bool &killed) -> const Stmt * {
      const auto &u = ud[B->getBlockID()];
      for (size_t i = from; i < u.size(); i++) {
        for (auto &g : u[i].gen)
          if (g.first == V)
            return g.second;
        if (u[i].def == V) {
          killed = true;
          return nullptr;
        }
      }
      return nullptr;
    };
    auto pushSuccs = [&](const CFGBlock *B) {
      for (const CFGBlock *S : B->succs())
        if (S && seen.insert(S).second)
          queue.push_back(S);
    };
    bool killed = false;
    if (const Stmt *u = scan(curBlock, curIdx + 1, killed))
      return u;
    if (killed)
      return nullptr;
    pushSuccs(curBlock);
    for (size_t q = 0; q < queue.size(); q++) {
      killed = false;
      if (const Stmt *u = scan(queue[q], 0, killed))
        return u;
      if (!killed)
        pushSuccs(queue[q]);
    }
    return nullptr;
  }

  // Backward liveness to a fixpoint: a worklist seeded in post-order (each
  // block after its successors), revisiting a block's predecessors only
  // when its live-in set changes. (An earlier version swept the blocks in
  // a fixed order with a cap of 100 sweeps; information crossed one block
  // per sweep against that order, so long loop bodies were cut short.)
  void computeLiveness() {
    unsigned n = cfg->getNumBlockIDs();
    unsigned nv = gPlaces->vars.size();
    LiveSet empty;
    empty.b.resize(nv);
    liveIn.assign(n, empty);
    liveOut.assign(n, empty);
    auto order = rpo();
    std::deque<const CFGBlock *> work(order.begin(), order.end());
    std::vector<char> queued(n, 0);
    for (const CFGBlock *B : work)
      queued[B->getBlockID()] = 1;
    bool first = true;
    while (!work.empty()) {
      const CFGBlock *B = work.back(); // post-order first
      work.pop_back();
      queued[B->getBlockID()] = 0;
      LiveSet out = empty;
      for (const CFGBlock *S : B->succs())
        if (S)
          out.b |= liveIn[S->getBlockID()].b;
      LiveSet in = out;
      const auto &u = ud[B->getBlockID()];
      for (size_t e = u.size(); e-- > 0;)
        liveStep(u[e], in);
      unsigned id = B->getBlockID();
      if (first || in != liveIn[id] || out != liveOut[id]) {
        bool inChanged = first || in != liveIn[id];
        first = false;
        liveIn[id] = std::move(in);
        liveOut[id] = std::move(out);
        if (inChanged)
          for (const CFGBlock *P : B->preds())
            if (P && !queued[P->getBlockID()]) {
              queued[P->getBlockID()] = 1;
              work.push_front(P);
            }
      }
    }
  }

  // ---- loans in scope ----
  // loan id -> a variable holding it (live after this element)
  std::map<int, const VarDecl *> inScope(const State &S) {
    Timer st(P_SCOPE);
    std::map<int, const VarDecl *> r;
    if (!liveAfter)
      return r;
    for (unsigned vi : liveAfter->b.set_bits()) {
      const VarDecl *V = gPlaces->vars[vi];
      if (V == defVar)
        continue;
      auto add = [&](const std::map<const VarDecl *, LoanSet> &m) {
        auto it = m.find(V);
        if (it != m.end())
          for (int l : it->second)
            r.emplace(l, V);
      };
      add(S.outer);
      add(S.inner);
    }
    return r;
  }

  bool err(SourceLocation L, DiagKind k, std::vector<std::string> a = {}) {
    if (!reporting)
      return false;
    return D.error(L, k, std::move(a));
  }
  void note(SourceLocation L, DiagKind k, std::vector<std::string> a = {}) {
    if (reporting)
      D.note(L, k, std::move(a));
  }

  // Check an access to P against loans in scope (and loans carried by other
  // arguments of the same call).
  void access(State &S, const Place &P, Acc a, const Stmt *site,
              int selfLoan = -1) {
    if (!reporting || !P.valid())
      return;
    auto scope = inScope(S);
    for (auto &kv : scope) {
      int id = kv.first;
      if (id == selfLoan)
        continue;
      const Loan &L = loans[id];
      if (L.param || L.region >= 0 || !L.place.valid())
        continue;
      if (!overlap(L.place, P))
        continue;
      if (a == A_Dead && L.place.hasDeref())
        continue;
      // Reading a pointer just to go through it: the access to what it
      // points to is checked by the consumer.
      if (a == A_ReadShallow && L.place.proj.size() > P.proj.size())
        continue;
      DiagKind k;
      switch (a) {
      case A_Read:
      case A_ReadShallow:
        if (!L.mut)
          continue;
        k = D_UseWhileMut;
        break;
      case A_BorrowShared:
        if (!L.mut)
          continue;
        k = D_SharedWhileMut;
        break;
      case A_BorrowMut:
        k = L.mut ? D_MutTwice : D_MutWhileShared;
        break;
      case A_Write:
        k = D_AssignBorrowed;
        break;
      case A_Move:
        k = D_MoveBorrowed;
        break;
      case A_Free:
        k = D_FreeBorrowed;
        break;
      case A_Dead:
        k = D_NotLongEnough;
        break;
      }
      SourceLocation loc = site->getBeginLoc();
      if (a == A_Dead)
        loc = site->getEndLoc();
      if (err(loc, k, {P.name()})) {
        note(L.loc, N_BorrowHere, {L.place.name()});
        if (const Stmt *u = laterUse(kv.second))
          note(u->getBeginLoc(), N_UsedLater);
      }
      return; // one error per access
    }
  }

  // Check that every owned pointer on the way to P (and P itself, if
  // `self`) still holds a value.
  void ownUse(State &S, const Place &P, const Stmt *site, bool self,
              bool freeArg = false) {
    size_t n = P.proj.size();
    for (size_t k = 0; k <= n; k++) {
      if (k == n && !self)
        break;
      Place Pk = P.prefix(k);
      Ann a = readAnn(typeAt(Pk, k));
      if (!a.isOwn())
        continue;
      OwnInfo o = lookupOwn(S, Pk);
      SourceLocation L = site->getBeginLoc();
      if (o.bits & FREED) {
        if (k == n && freeArg) {
          if (err(L, D_DoubleFree, {Pk.name()}))
            note(o.where, N_FreedHere);
        } else if (err(L, D_UseFreed, {Pk.name()}))
          note(o.where, N_FreedHere);
        return;
      }
      if (o.bits & MOVED) {
        if (err(L, D_UseMoved, {Pk.name()}))
          note(o.where, N_MovedHere);
        return;
      }
      if (o.bits & UNINIT) {
        err(L, D_UseUninit, {Pk.name()});
        return;
      }
    }
  }

  // The place passes through a shared reference.
  bool throughRef(const Place &P, size_t upto) {
    for (size_t k = 0; k < upto && k < P.proj.size(); k++)
      if (P.proj[k].k == Proj::Deref) {
        Ann a = readAnn(typeAt(P, k));
        if (a.isPtr && a.kind == PK::Ref)
          return true;
      }
    return false;
  }

  // Loans that a borrow of Q also depends on: anything reached through a
  // pointer stored in Q's root variable.
  LoanSet inherited(const State &S, const Place &Q) {
    LoanSet r;
    if (!Q.hasDeref())
      return r;
    if (isBorrowVar(Q.root)) {
      auto it = S.outer.find(Q.root);
      if (it != S.outer.end())
        r = it->second;
    }
    auto it = S.inner.find(Q.root);
    if (it != S.inner.end())
      unionInto(r, it->second);
    return r;
  }

  // ---- moves ----
  // Own fields of the struct P points to must be moved/freed/null before P
  // is freed, and valid before P is moved.
  void checkFields(State &S, const Place &P, bool freeing, const Stmt *site) {
    Ann a = placeAnn(P);
    if (!a.isOwn() || !a.rec)
      return;
    const RecordDecl *RD = a.rec->getDefinition();
    if (!RD)
      return;
    if (S.fresh.count(P.root) && P.proj.empty() && freeing)
      return; // nothing stored yet
    for (const FieldDecl *F : RD->fields()) {
      Ann fa = readAnn(F->getType());
      if (!fa.isOwn())
        continue;
      Place FP = P.deref().field(F);
      OwnInfo o = lookupOwn(S, FP);
      if (freeing) {
        if (o.bits & (INIT | UNKNOWN)) {
          err(site->getBeginLoc(), D_FreeLeaksField, {P.name(), FP.name()});
          return;
        }
      } else if (o.bits & (MOVED | FREED | UNINIT)) {
        if (err(site->getBeginLoc(), D_MovePartial, {P.name(), FP.name()}))
          if (o.where.isValid())
            note(o.where, o.bits & FREED ? N_FreedHere : N_MovedHere);
        return;
      }
    }
  }

  void doMove(State &S, const Place &P, const Stmt *site, bool freeing) {
    if (throughRef(P, P.proj.size())) {
      err(site->getBeginLoc(), D_MoveOutOfRef, {P.name()});
      return;
    }
    access(S, P, freeing ? A_Free : A_Move, site);
    OwnInfo o = lookupOwn(S, P);
    checkFields(S, P, freeing, site);
    uint8_t nb = freeing ? FREED : MOVED;
    if (o.bits == NUL)
      nb = NUL;
    eraseSub(S, P);
    if (P.proj.empty())
      S.fresh.erase(P.root);
    setOwn(S, P, nb, site->getBeginLoc());
  }

  // Value flows into an owned destination. Returns the new ownership bits.
  uint8_t flowOwn(State &S, const AbsVal &v, const std::string &destName,
                  const Stmt *site) {
    if (v.k == AbsVal::Null)
      return NUL;
    if (v.hasPlace && v.ann.isOwn() && !v.derived) {
      OwnInfo o = lookupOwn(S, v.place);
      doMove(S, v.place, site, false);
      uint8_t b = o.bits & VALID;
      return b ? b : INIT;
    }
    if (v.ownTemp)
      return INIT;
    if (v.k == AbsVal::Borrow || v.hasAddr || v.derived ||
        (v.hasPlace && v.ann.isBorrow())) {
      err(site->getBeginLoc(), D_OwnFromBorrow, {destName});
      return UNKNOWN;
    }
    if (v.k == AbsVal::Raw) {
      err(site->getBeginLoc(), D_OwnFromRaw,
          {v.calleeName.empty() ? "?" : v.calleeName});
      return INIT;
    }
    return UNKNOWN;
  }

  // Value flows into a borrow destination (or a temporary borrow for an
  // unannotated parameter). Creates the loan(s). Returns the outer loans.
  LoanSet flowBorrow(State &S, const AbsVal &v, bool mutDest, const Stmt *site,
                     std::vector<int> *created = nullptr) {
    LoanSet r;
    if (v.k == AbsVal::Null)
      return r;
    if (v.ownTemp) {
      err(site->getBeginLoc(), D_OwnTempBorrowed, {v.calleeName});
      return r;
    }
    auto borrowAt = [&](const Place &Q) {
      int id = mkLoan(site, Q, mutDest);
      if (throughRef(Q, Q.proj.size()) && mutDest)
        err(site->getBeginLoc(), D_MutFromRef, {Q.prefix(Q.proj.size() - 1).name()});
      else
        access(S, Q, mutDest ? A_BorrowMut : A_BorrowShared, site, id);
      r.insert(id);
      if (created)
        created->push_back(id);
      unionInto(r, inherited(S, Q));
    };
    if (v.hasAddr) {
      borrowAt(v.addr);
      return r;
    }
    if (v.hasPlace) {
      if (v.ann.isOwn() || (v.ann.isPtr && v.ann.kind == PK::Mut)) {
        borrowAt(v.place.deref());
        unionInto(r, v.outer);
        return r;
      }
      if (v.ann.isPtr && v.ann.kind == PK::Ref && mutDest) {
        err(site->getBeginLoc(), D_MutFromRef, {v.place.name()});
        return v.outer;
      }
      return v.outer;
    }
    if (mutDest && v.k == AbsVal::Borrow && v.ann.kind == PK::Ref) {
      err(site->getBeginLoc(), D_MutFromRef,
          {v.calleeName.empty() ? "value" : v.calleeName});
    }
    return v.outer;
  }

  // ---- transfer ----
  void transfer(const CFGElement &El, State &S) {
    Timer tt(P_TRANSFER);
    if (auto LE = El.getAs<CFGLifetimeEnds>()) {
      lifetimeEnds(S, LE->getVarDecl(), LE->getTriggerStmt());
      return;
    }
    auto CS = El.getAs<CFGStmt>();
    if (!CS)
      return;
    const Stmt *St = CS->getStmt();
    bool savedRep = reporting;
    if (reporting && D.inUnchecked(St->getBeginLoc()))
      reporting = false;
    stmt(St, S);
    reporting = savedRep;
  }

  void stmt(const Stmt *St, State &S) {
    if (auto *DS = dyn_cast<DeclStmt>(St)) {
      declStmt(DS, S);
      return;
    }
    if (auto *RS = dyn_cast<ReturnStmt>(St)) {
      returnStmt(RS, S);
      return;
    }
    const Expr *E = dyn_cast<Expr>(St);
    if (!E)
      return;
    AbsVal v;
    if (auto *IC = dyn_cast<ImplicitCastExpr>(E)) {
      switch (IC->getCastKind()) {
      case CK_LValueToRValue:
        v = readPlace(IC, S);
        break;
      case CK_ArrayToPointerDecay: {
        Place P = placeOf(IC->getSubExpr());
        if (P.valid()) {
          v.k = AbsVal::Borrow;
          v.hasAddr = true;
          v.addr = P;
          v.inner = get(S.inner, P.root);
          v.innerOwner = P.root;
        } else {
          v = val(IC->getSubExpr());
          if (isa<StringLiteral>(IC->getSubExpr()->IgnoreParens()))
            v.k = AbsVal::Borrow;
        }
        break;
      }
      case CK_NullToPointer:
        v.k = AbsVal::Null;
        break;
      case CK_FunctionToPointerDecay:
        break;
      default:
        v = val(IC->getSubExpr());
        if (IC->getCastKind() == CK_PointerToIntegral ||
            IC->getCastKind() == CK_PointerToBoolean) {
          v.k = AbsVal::Scalar;
          v.hasPlace = false;
        }
      }
    } else if (auto *CE = dyn_cast<ExplicitCastExpr>(E)) {
      v = val(CE->getSubExpr());
      if (CE->getCastKind() == CK_NullToPointer)
        v.k = AbsVal::Null;
    } else if (auto *UO = dyn_cast<UnaryOperator>(E)) {
      switch (UO->getOpcode()) {
      case UO_AddrOf: {
        Place P = placeOf(UO->getSubExpr());
        if (P.valid()) {
          v.k = AbsVal::Borrow;
          v.hasAddr = true;
          v.addr = P;
          v.inner = get(S.inner, P.root);
          if (P.proj.empty())
            unionInto(v.inner, get(S.outer, P.root));
          v.innerOwner = P.root;
        }
        break;
      }
      case UO_PreInc:
      case UO_PreDec:
      case UO_PostInc:
      case UO_PostDec: {
        Place P = placeOf(UO->getSubExpr());
        if (P.valid()) {
          ownUse(S, P, UO, false);
          if (throughRef(P, P.proj.size()))
            err(UO->getBeginLoc(), D_AssignThroughRef, {P.name()});
          access(S, P, A_Write, UO);
          if (P.proj.empty()) {
            // p++ on a borrow keeps its loans
            v.outer = get(S.outer, P.root);
          }
        }
        v.k = AbsVal::Scalar;
        break;
      }
      case UO_Deref:
        break; // lvalue: handled by the consumer
      default:
        v.k = AbsVal::Scalar;
      }
    } else if (auto *BO = dyn_cast<BinaryOperator>(E)) {
      if (BO->getOpcode() == BO_Assign) {
        v = assign(BO, S);
      } else if (BO->isCompoundAssignmentOp()) {
        Place P = placeOf(BO->getLHS());
        if (P.valid()) {
          ownUse(S, P, BO, false);
          if (throughRef(P, P.proj.size()))
            err(BO->getBeginLoc(), D_AssignThroughRef, {P.name()});
          access(S, P, A_Read, BO);
          access(S, P, A_Write, BO);
        }
        v.k = AbsVal::Scalar;
      } else if (BO->getOpcode() == BO_Comma) {
        v = val(BO->getRHS());
      } else if (BO->isAdditiveOp() && E->getType()->isPointerType()) {
        const Expr *p = BO->getLHS()->getType()->isPointerType() ? BO->getLHS()
                                                                  : BO->getRHS();
        v = val(p);
        v.derived = true;
      } else {
        v.k = AbsVal::Scalar;
      }
    } else if (auto *CO = dyn_cast<AbstractConditionalOperator>(E)) {
      AbsVal a = val(CO->getTrueExpr()), b = val(CO->getFalseExpr());
      v = a.k == AbsVal::Null ? b : a;
      v.hasPlace = false;
      unionInto(v.outer, b.outer);
      unionInto(v.inner, b.inner);
      v.marks.insert(b.marks.begin(), b.marks.end());
      if (a.k == AbsVal::Null && b.k == AbsVal::Null)
        v.k = AbsVal::Null;
    } else if (auto *CE = dyn_cast<CallExpr>(E)) {
      v = call(CE, S);
    } else if (isa<StringLiteral>(E)) {
      v.k = AbsVal::Borrow;
      v.ann.isPtr = true;
      v.ann.kind = PK::Ref;
      v.ann.lt = "static";
    } else if (auto *IL = dyn_cast<InitListExpr>(E)) {
      for (unsigned i = 0; i < IL->getNumInits(); i++) {
        AbsVal x = val(IL->getInit(i));
        unionInto(v.inner, x.outer);
        unionInto(v.inner, x.inner);
      }
      v.k = AbsVal::Scalar;
    } else if (auto *CL = dyn_cast<CompoundLiteralExpr>(E)) {
      v = val(CL->getInitializer());
    } else if (isa<IntegerLiteral>(E) || isa<CharacterLiteral>(E) ||
               isa<FloatingLiteral>(E) || isa<UnaryExprOrTypeTraitExpr>(E)) {
      v.k = AbsVal::Scalar;
    }
    if (E->isNullPointerConstant(Ctx, Expr::NPC_ValueDependentIsNotNull) &&
        !E->getType()->isIntegerType())
      v.k = AbsVal::Null;
    vals[E] = v;
  }

  // Is this L2R read the argument of a free-like call?
  bool isFreeArg(const Expr *E) {
    const Stmt *P = PM->getParent(E);
    while (P && (isa<ImplicitCastExpr>(P) || isa<ParenExpr>(P) ||
                 isa<CStyleCastExpr>(P)))
      P = PM->getParent(P);
    if (auto *CE = dyn_cast_or_null<CallExpr>(P))
      if (auto *F = CE->getDirectCallee()) {
        const FnSig &s = sigOf(F);
        return s.builtin == B_Free || s.builtin == B_Realloc;
      }
    return false;
  }

  // The value is only used as the base of *p, p->f or p[i].
  bool isDerefBase(const Expr *E) {
    const Stmt *P = PM->getParentIgnoreParens(const_cast<Expr *>(E));
    if (auto *UO = dyn_cast_or_null<UnaryOperator>(P))
      return UO->getOpcode() == UO_Deref;
    if (auto *ME = dyn_cast_or_null<MemberExpr>(P))
      return ME->isArrow();
    if (auto *AS = dyn_cast_or_null<ArraySubscriptExpr>(P))
      return AS->getBase()->IgnoreParens() == E;
    return false;
  }

  AbsVal readPlace(const ImplicitCastExpr *IC, State &S) {
    AbsVal v;
    const Expr *sub = IC->getSubExpr();
    Place P = placeOf(sub);
    Ann a = readAnn(sub->getType());
    v.ann = a;
    if (!P.valid()) {
      AbsVal b = val(sub);
      if (a.isOwn())
        v.k = AbsVal::Own;
      else if (a.isBorrow())
        v.k = AbsVal::Borrow;
      else if (a.isPtr)
        v.k = AbsVal::Raw;
      else
        v.k = AbsVal::Scalar;
      v.outer = b.inner;
      return v;
    }
    ownUse(S, P, IC, true, isFreeArg(IC));
    // A pointer is read to be dereferenced, moved or borrowed from; the
    // consumer checks that deeper access, so the read itself is shallow.
    access(S, P, isDerefBase(IC) || a.isPtr ? A_ReadShallow : A_Read, IC);
    v.hasPlace = true;
    v.place = P;
    if (a.isOwn()) {
      v.k = AbsVal::Own;
      v.bits = lookupOwn(S, P).bits;
    } else if (a.isBorrow()) {
      v.k = AbsVal::Borrow;
    } else if (a.isPtr) {
      v.k = AbsVal::Raw;
    } else {
      v.k = AbsVal::Scalar;
    }
    if (P.proj.empty()) {
      v.outer = get(S.outer, P.root);
      v.inner = get(S.inner, P.root);
      v.marks = get(S.marks, P.root);
      v.innerOwner = P.root;
    } else {
      v.outer = fieldLoans(S, P, a);
      v.inner = get(S.inner, P.root);
      v.innerOwner = P.root;
      // A mut pointer read through a borrow is a reborrow and can't outlive
      // it. A shared one is copied out with its own lifetime.
      if (a.isPtr && a.kind == PK::Mut && P.proj[0].k == Proj::Deref &&
          isBorrowVar(P.root))
        unionInto(v.outer, get(S.outer, P.root));
    }
    if (!a.isPtr && !a.rec && !a.isArray) {
      v.outer.clear(); // plain scalars carry no loans
      v.inner.clear();
    }
    return v;
  }

  // Loans a borrow field read out of a struct may carry. Parameter loans
  // carry a lifetime name; keep only those that match the lifetime the
  // struct instance gives this field.
  LoanSet fieldLoans(const State &S, const Place &P, const Ann &a) {
    LoanSet all;
    auto it = S.inner.find(P.root);
    if (it != S.inner.end())
      all = it->second;
    if (!a.isBorrow() || P.proj.back().k != Proj::Field)
      return all;
    const FieldDecl *F = P.proj.back().fd;
    auto declared = declLifetimes(F->getParent());
    auto k = std::find(declared.begin(), declared.end(), a.lt);
    if (k == declared.end())
      return all;
    Ann inst = readAnn(typeAt(P, P.proj.size() - 1));
    size_t idx = k - declared.begin();
    if (idx >= inst.args.size() || inst.args[idx] == "_")
      return all;
    const std::string &want = inst.args[idx];
    LoanSet r;
    for (int l : all)
      if (!loans[l].param || loans[l].lt == want)
        r.insert(l);
    return r;
  }

  // Store a value into place P (already checked).
  void store(State &S, const Place &P, const Ann &a, const AbsVal &v,
             const Stmt *site) {
    if (a.isOwn() && !a.isArray) {
      OwnInfo old = lookupOwn(S, P);
      if (old.bits & INIT)
        err(site->getBeginLoc(), D_Overwrite, {P.name()});
      uint8_t nb = flowOwn(S, v, P.name(), site);
      eraseSub(S, P);
      setOwn(S, P, nb);
      if (P.proj.empty()) {
        if (v.fresh)
          S.fresh.insert(P.root);
        else
          S.fresh.erase(P.root);
      }
    }
    LoanSet outer;
    if (a.isBorrow())
      outer = flowBorrow(S, v, a.kind == PK::Mut, site);
    else if (!a.isOwn() && (a.isPtr || a.rec || a.isArray))
      outer = v.outer;
    checkStoreEscape(S, P, a, outer, v, site);
    if (P.proj.empty() && !a.isArray) {
      S.outer[P.root] = outer;
      S.inner[P.root] = v.inner;
      S.marks[P.root] = v.marks;
    } else {
      unionInto(S.inner[P.root], outer);
      unionInto(S.inner[P.root], v.inner);
    }
  }

  // p->field = borrow, where p is a borrowed parameter: the borrow ends up
  // in the caller's struct, so it must have the field's lifetime there.
  void checkStoreEscape(State &S, const Place &P, const Ann &a,
                        const LoanSet &outer, const AbsVal &v,
                        const Stmt *site) {
    if (!a.isBorrow() || P.proj.size() != 2 || P.proj[0].k != Proj::Deref ||
        P.proj[1].k != Proj::Field)
      return;
    auto *PV = dyn_cast<ParmVarDecl>(P.root);
    if (!PV || !readAnn(PV->getType()).isBorrow())
      return;
    unsigned i = 0;
    while (i < FD->getNumParams() && FD->getParamDecl(i) != PV)
      i++;
    if (i >= self.pargs.size())
      return;
    auto declared = declLifetimes(P.proj[1].fd->getParent());
    auto k = std::find(declared.begin(), declared.end(), a.lt);
    if (k == declared.end() || size_t(k - declared.begin()) >= self.pargs[i].size())
      return;
    LoanSet ls = outer;
    unionInto(ls, v.inner);
    checkReturnLoans(S, ls, {self.pargs[i][k - declared.begin()]}, site, false);
  }

  AbsVal assign(const BinaryOperator *BO, State &S) {
    AbsVal v = val(BO->getRHS());
    Place P = placeOf(BO->getLHS());
    if (!P.valid())
      return v;
    Ann a = readAnn(BO->getLHS()->getType());
    if (throughRef(P, P.proj.size()))
      err(BO->getBeginLoc(), D_AssignThroughRef, {P.name()});
    ownUse(S, P, BO, false);
    access(S, P, A_Write, BO);
    store(S, P, a, v, BO);
    return v;
  }

  void declStmt(const DeclStmt *DS, State &S) {
    for (const Decl *Dl : DS->decls()) {
      auto *VD = dyn_cast<VarDecl>(Dl);
      if (!VD || !VD->hasLocalStorage())
        continue;
      Ann a = readAnn(VD->getType());
      if (a.isPtr && a.kind == PK::None && !a.fnPtr)
        err(VD->getLocation(), D_NeedAnnLocal, {VD->getNameAsString()});
      Place P{VD, {}};
      const Expr *init = VD->getInit();
      S.outer.erase(VD);
      S.inner.erase(VD);
      S.marks.erase(VD);
      S.fresh.erase(VD);
      eraseSub(S, P);
      if (a.isOwn() && !a.isArray) {
        setOwn(S, P, UNINIT);
        if (init)
          store(S, P, a, val(init), DS);
        continue;
      }
      if (!init)
        continue;
      if (auto *IL = dyn_cast<InitListExpr>(init->IgnoreParens())) {
        initList(S, P, IL, DS);
        continue;
      }
      store(S, P, a, val(init), DS);
    }
  }

  void initList(State &S, const Place &P, const InitListExpr *IL,
                const Stmt *site) {
    Ann a = placeAnn(P);
    if (a.isArray) {
      for (unsigned i = 0; i < IL->getNumInits(); i++) {
        AbsVal x = val(IL->getInit(i));
        if (a.isBorrow())
          unionInto(S.inner[P.root], flowBorrow(S, x, a.kind == PK::Mut, site));
        unionInto(S.inner[P.root], x.inner);
      }
      return;
    }
    const RecordDecl *RD = a.rec ? a.rec->getDefinition() : nullptr;
    if (!RD || RD->isUnion())
      return;
    unsigned i = 0;
    for (const FieldDecl *F : RD->fields()) {
      if (i >= IL->getNumInits())
        break;
      const Expr *init = IL->getInit(i++);
      Ann fa = readAnn(F->getType());
      Place FP = P.field(F);
      if (auto *Sub = dyn_cast<InitListExpr>(init->IgnoreParens())) {
        initList(S, FP, Sub, site);
        continue;
      }
      AbsVal x = val(init);
      if (isa<ImplicitValueInitExpr>(init))
        x.k = AbsVal::Null;
      if (fa.isOwn()) {
        setOwn(S, FP, flowOwn(S, x, FP.name(), site));
      } else if (fa.isBorrow()) {
        unionInto(S.inner[P.root], flowBorrow(S, x, fa.kind == PK::Mut, site));
        unionInto(S.inner[P.root], x.inner);
      } else {
        unionInto(S.inner[P.root], x.inner);
      }
    }
  }

  // ---- calls ----
  AbsVal call(const CallExpr *CE, State &S) {
    AbsVal res;
    const FunctionDecl *F = CE->getDirectCallee();
    FnSig sig;
    if (F)
      sig = sigOf(F);
    else
      sig.name = "function pointer";
    unsigned n = CE->getNumArgs();
    std::vector<AbsVal> av(n);
    std::vector<LoanSet> argLoans(n);
    std::vector<std::vector<int>> created(n);
    std::vector<bool> createdMut(n, false);
    std::map<std::string, LoanSet> byLt;
    LoanSet allPtrLoans;

    for (unsigned i = 0; i < n; i++) {
      const Expr *A = CE->getArg(i);
      av[i] = val(A);
      const AbsVal &v = av[i];
      Ann pa;
      bool known = F && i < sig.params.size();
      if (known)
        pa = sig.params[i];
      else if (A->getType()->isPointerType()) {
        pa.isPtr = true;
        pa.pointeeConst = true; // variadic / unknown: assume read only
      }
      if (pa.isPtr && pa.kind == PK::Own) {
        if (sig.builtin == B_Free) {
          if (v.hasPlace && v.ann.isOwn())
            doMove(S, v.place, CE, true);
          else if (v.k != AbsVal::Null && !v.ownTemp)
            flowOwn(S, v, "parameter of " + sig.name, A);
        } else {
          flowOwn(S, v, "parameter of " + sig.name, A);
        }
        for (size_t j = 0; j < sig.pargs[i].size(); j++)
          unionInto(byLt[sig.pargs[i][j]], v.inner);
        continue;
      }
      if (pa.isPtr) {
        bool mutDest = pa.kind == PK::Mut ||
                       (pa.kind == PK::None && !pa.pointeeConst);
        argLoans[i] = flowBorrow(S, v, mutDest, A, &created[i]);
        createdMut[i] = mutDest;
        unionInto(allPtrLoans, argLoans[i]);
        if (known && pa.isBorrow())
          unionInto(byLt[sig.plt[i]], argLoans[i]);
        if (known)
          for (size_t j = 0; j < sig.pargs[i].size(); j++)
            unionInto(byLt[sig.pargs[i][j]], v.inner);
        // a mut borrow lets the callee rewrite owned fields of the pointee
        if (mutDest) {
          Place Q;
          if (v.hasAddr)
            Q = v.addr;
          else if (v.hasPlace && (v.ann.isOwn() || v.ann.kind == PK::Mut))
            Q = v.place.deref();
          if (Q.valid()) {
            eraseSub(S, Q);
            if (Q.proj.size() == 1)
              S.fresh.erase(Q.root);
          }
        }
        continue;
      }
      if (known && !sig.pargs[i].empty())
        for (auto &x : sig.pargs[i])
          unionInto(byLt[x], v.inner);
      if (v.ownTemp && reporting)
        err(A->getBeginLoc(), D_OwnTempBorrowed, {v.calleeName});
    }

    // two arguments of one call that conflict
    if (reporting)
      for (unsigned i = 0; i < n; i++) {
        if (!createdMut[i])
          continue;
        for (int id : created[i]) {
          const Loan &L = loans[id];
          for (unsigned j = 0; j < n; j++) {
            if (j == i)
              continue;
            LoanSet other = argLoans[j];
            unionInto(other, av[j].outer);
            bool hit = false;
            for (int o : other) {
              const Loan &M = loans[o];
              if (M.place.valid() && overlap(M.place, L.place)) {
                if (err(CE->getArg(j)->getBeginLoc(),
                        createdMut[j] ? D_ArgMutTwice : D_ArgMutShared,
                        {L.place.name()}))
                  note(L.loc, N_BorrowHere, {L.place.name()});
                hit = true;
                break;
              }
            }
            if (hit)
              break;
          }
        }
      }

    // regions
    if (sig.mark) {
      int r = regionIdFor(CE);
      S.regions.push_back(r);
      res.marks.insert(r);
    }
    if (sig.release) {
      std::set<int> ms;
      for (auto &v : av)
        ms.insert(v.marks.begin(), v.marks.end());
      if (ms.empty()) {
        err(CE->getBeginLoc(), D_RegionUnknown, {sig.name});
      } else {
        size_t idx = S.regions.size();
        for (size_t k = 0; k < S.regions.size(); k++)
          if (ms.count(S.regions[k])) {
            idx = k;
            break;
          }
        if (idx == S.regions.size()) {
          err(CE->getBeginLoc(), D_RegionAlreadyReleased, {sig.name});
        } else {
          std::set<int> popped(S.regions.begin() + idx, S.regions.end());
          if (reporting) {
            for (auto &kv : inScope(S)) {
              const Loan &L = loans[kv.first];
              if (L.region >= 0 && popped.count(L.region)) {
                if (err(CE->getBeginLoc(), D_RegionReleased,
                        {kv.second->getNameAsString()})) {
                  note(L.loc, N_AllocHere);
                  if (const Stmt *u = laterUse(kv.second))
                    note(u->getBeginLoc(), N_UsedLater);
                }
                break;
              }
            }
          }
          S.regions.resize(idx);
        }
      }
    }

    // loans flowing into mut parameters whose pointee carries a lifetime
    for (unsigned i = 0; i < n && F && i < sig.params.size(); i++) {
      const Ann &pa = sig.params[i];
      if (!pa.isPtr || pa.pointeeConst || sig.pargs[i].empty())
        continue;
      if (pa.kind == PK::Ref)
        continue;
      const VarDecl *owner = av[i].hasAddr ? av[i].addr.root : av[i].innerOwner;
      if (!owner)
        continue;
      for (auto &x : sig.pargs[i]) {
        auto it = byLt.find(x);
        if (it != byLt.end())
          unionInto(S.inner[owner], it->second);
      }
    }

    // result
    res.calleeName = sig.name;
    const Ann &r = sig.ret;
    res.ann = r;
    if (r.isPtr) {
      if (r.kind == PK::Own) {
        res.k = AbsVal::Own;
        res.ownTemp = true;
        res.fresh = sig.builtin == B_Alloc;
        if (sig.builtin == B_Realloc && n > 0)
          res.inner = av[0].inner; // the block keeps what was stored in it
        for (auto &x : sig.rargs)
          unionInto(res.inner, byLt[x]);
      } else if (r.isBorrow()) {
        res.k = AbsVal::Borrow;
        res.outer = byLt[sig.rlt];
        if (sig.rlt == "region" && !S.regions.empty())
          res.outer.insert(mkRegionLoan(CE, S.regions.back()));
        for (auto &x : sig.rargs)
          unionInto(res.inner, byLt[x]);
      } else {
        res.k = AbsVal::Raw;
        res.outer = allPtrLoans;
        for (auto &v : av)
          unionInto(res.outer, v.outer);
      }
    } else if (!sig.rargs.empty()) {
      res.k = AbsVal::Scalar;
      for (auto &x : sig.rargs) {
        unionInto(res.inner, byLt[x]);
        if (x == "region" && !S.regions.empty())
          res.inner.insert(mkRegionLoan(CE, S.regions.back()));
      }
    } else {
      res.k = AbsVal::Scalar;
    }

    if (res.ownTemp) {
      const Stmt *P = PM->getParentIgnoreParenImpCasts(const_cast<CallExpr *>(CE));
      while (P && isa<CStyleCastExpr>(P))
        P = PM->getParentIgnoreParenImpCasts(const_cast<Stmt *>(P));
      if (!P || isa<CompoundStmt>(P) || isa<IfStmt>(P) || isa<WhileStmt>(P) ||
          isa<ForStmt>(P) || isa<DoStmt>(P) || isa<SwitchStmt>(P) ||
          isa<CaseStmt>(P) || isa<DefaultStmt>(P) || isa<LabelStmt>(P) ||
          (isa<CastExpr>(P) && cast<CastExpr>(P)->getType()->isVoidType()))
        err(CE->getBeginLoc(), D_OwnTempDiscarded, {sig.name});
    }
    return res;
  }

  // ---- return ----
  void returnStmt(const ReturnStmt *RS, State &S) {
    const Expr *E = RS->getRetValue();
    if (!E)
      return;
    AbsVal v = val(E);
    const Ann &r = self.ret;
    if (r.isOwn()) {
      flowOwn(S, v, "return value", RS);
      return;
    }
    if (r.isBorrow()) {
      LoanSet ls = flowBorrow(S, v, r.kind == PK::Mut, RS);
      checkReturnLoans(S, ls, {self.rlt}, RS);
      return;
    }
    if (!self.rargs.empty()) {
      LoanSet ls = v.inner;
      unionInto(ls, v.outer);
      checkReturnLoans(S, ls, self.rargs, RS);
    }
  }

  // Loans escaping the function, through the return value (ret) or a store
  // into memory the caller can see, must have one of the allowed lifetimes.
  void checkReturnLoans(State &S, const LoanSet &ls,
                        const std::vector<std::string> &allowed,
                        const Stmt *RS, bool ret = true) {
    DiagKind kLocal = ret ? D_ReturnLocal : D_StoreLocal,
             kOwned = ret ? D_ReturnOwnedLocal : D_StoreOwnedLocal,
             kLt = ret ? D_ReturnLtMismatch : D_StoreLtMismatch,
             kRegion = ret ? D_ReturnRegion : D_StoreRegion;
    auto ok = [&](const std::string &l) {
      return l == "static" ||
             std::find(allowed.begin(), allowed.end(), l) != allowed.end();
    };
    for (int id : ls) {
      const Loan &L = loans[id];
      if (L.region >= 0) {
        err(RS->getBeginLoc(), kRegion);
        return;
      }
      if (L.param) {
        if (!ok(L.lt)) {
          err(RS->getBeginLoc(), kLt,
              {prettyLt(L.lt), prettyLt(allowed.empty() ? "?" : allowed[0])});
          return;
        }
        continue;
      }
      const VarDecl *root = L.place.root;
      if (!root || root->hasGlobalStorage())
        continue;
      bool viaDeref = !L.place.proj.empty() && L.place.proj[0].k == Proj::Deref;
      Ann ra = readAnn(root->getType());
      if (auto *PV = dyn_cast<ParmVarDecl>(root)) {
        if (viaDeref && ra.isBorrow()) {
          // reborrow through a parameter: lifetime of that parameter
          for (unsigned i = 0; i < FD->getNumParams(); i++)
            if (FD->getParamDecl(i) == PV && i < self.plt.size() &&
                !ok(self.plt[i])) {
              err(RS->getBeginLoc(), kLt,
                  {prettyLt(self.plt[i]),
                   prettyLt(allowed.empty() ? "?" : allowed[0])});
              return;
            }
          continue;
        }
        if (viaDeref && ra.isOwn()) {
          err(RS->getBeginLoc(), kOwned, {root->getNameAsString()});
          return;
        }
      }
      if (viaDeref && ra.isBorrow())
        continue; // its own loans are in the set too
      if (viaDeref && ra.isOwn()) {
        err(RS->getBeginLoc(), kOwned, {root->getNameAsString()});
        return;
      }
      if (viaDeref)
        continue;
      if (err(RS->getBeginLoc(), kLocal, {L.place.name()}))
        note(root->getLocation(), N_DeclaredHere, {root->getNameAsString()});
      return;
    }
  }

  static std::string prettyLt(const std::string &l) {
    if (!l.empty() && l[0] == '_')
      return "_";
    return l;
  }

  // ---- scope end ----
  void lifetimeEnds(State &S, const VarDecl *V, const Stmt *trigger) {
    SourceLocation L = trigger ? trigger->getBeginLoc() : V->getLocation();
    const Stmt *siteStmt = trigger;
    if (auto *CS = dyn_cast_or_null<CompoundStmt>(trigger))
      L = CS->getRBracLoc();
    bool savedRep = reporting;
    if (reporting && D.inUnchecked(V->getLocation()))
      reporting = false;
    Ann a = readAnn(V->getType());
    Place P{V, {}};
    if (a.isOwn() && !a.isArray) {
      OwnInfo o = lookupOwn(S, P);
      if (o.bits & INIT) {
        bool maybe = o.bits & (MOVED | FREED); // null on other paths: still a leak
        if (err(L, maybe ? D_LeakMaybe : D_Leak, {V->getNameAsString()}))
          note(V->getLocation(), N_DeclaredHere, {V->getNameAsString()});
      }
    }
    // owned fields of a local struct value
    for (auto &kv : S.own) {
      const OwnInfo &o = kv.second;
      const Place &OP = o.place();
      if (OP.root != V || OP.proj.empty() || OP.hasDeref())
        continue;
      if (o.bits & INIT) {
        if (err(L, D_Leak, {OP.name()}))
          note(V->getLocation(), N_DeclaredHere, {V->getNameAsString()});
        break;
      }
    }
    if (siteStmt)
      accessDead(S, P, L); // storage ends: loans on V itself must be dead
    reporting = savedRep;
    S.outer.erase(V);
    S.inner.erase(V);
    S.marks.erase(V);
    S.fresh.erase(V);
    eraseSub(S, P);
    S.own.erase(gPlaces->id(P));
  }

  void accessDead(State &S, const Place &P, SourceLocation L) {
    if (!reporting)
      return;
    for (auto &kv : inScope(S)) {
      const Loan &Ln = loans[kv.first];
      if (Ln.param || Ln.region >= 0 || !Ln.place.valid())
        continue;
      if (!overlap(Ln.place, P) || Ln.place.hasDeref())
        continue;
      if (kv.second == P.root)
        continue;
      if (err(L, D_NotLongEnough, {P.name()})) {
        note(Ln.loc, N_BorrowHere, {Ln.place.name()});
        if (const Stmt *u = laterUse(kv.second))
          note(u->getBeginLoc(), N_UsedLater);
      }
      return;
    }
  }

  // ---- function exit ----
  void exitChecks(State &S, const CFGBlock *B) {
    SourceLocation L;
    for (auto e = B->rbegin(); e != B->rend(); ++e)
      if (auto CS = e->getAs<CFGStmt>())
        if (isa<ReturnStmt>(CS->getStmt())) {
          L = CS->getStmt()->getBeginLoc();
          break;
        }
    if (L.isInvalid())
      if (auto *CS = dyn_cast<CompoundStmt>(FD->getBody()))
        L = CS->getRBracLoc();
    bool savedRep = reporting;
    if (reporting && D.inUnchecked(L))
      reporting = false;
    for (unsigned i = 0; i < FD->getNumParams(); i++) {
      const ParmVarDecl *P = FD->getParamDecl(i);
      Ann a = readAnn(P->getType());
      if (a.isOwn() && !a.isArray) {
        OwnInfo o = lookupOwn(S, Place{P, {}});
        if (o.bits & INIT)
          if (err(L, D_LeakParam, {P->getNameAsString()}))
            note(P->getLocation(), N_DeclaredHere, {P->getNameAsString()});
      }
    }
    for (auto &kv : S.own) {
      const OwnInfo &o = kv.second;
      const Place &OP = o.place();
      auto *PV = dyn_cast_or_null<ParmVarDecl>(OP.root);
      if (!PV || OP.proj.empty() || !(o.bits & (MOVED | FREED)))
        continue;
      Ann ra = readAnn(PV->getType());
      if (!ra.isBorrow())
        continue;
      if (err(L, D_MovedOutOfBorrow, {OP.name()}))
        note(o.where, o.bits & FREED ? N_FreedHere : N_MovedHere);
    }
    if (!S.regions.empty())
      if (err(regionLocs[S.regions.back()], D_RegionOpenAtReturn))
        note(L, N_Info, {"function returns here"});
    reporting = savedRep;
  }

  // ---- null refinement on branch edges ----
  void refine(State &S, const CFGBlock *B, unsigned succIdx) {
    if (B->succ_size() != 2)
      return;
    const Stmt *T = B->getTerminatorStmt();
    if (!T || isa<SwitchStmt>(T))
      return;
    const Expr *C = dyn_cast_or_null<Expr>(B->getTerminatorCondition(false));
    if (!C)
      return;
    C = C->IgnoreParenImpCasts();
    bool neg = false;
    while (auto *UO = dyn_cast<UnaryOperator>(C)) {
      if (UO->getOpcode() != UO_LNot)
        break;
      neg = !neg;
      C = UO->getSubExpr()->IgnoreParenImpCasts();
    }
    bool nullIfTrue = false;
    const Expr *X = C;
    if (auto *BO = dyn_cast<BinaryOperator>(C)) {
      if (BO->getOpcode() != BO_EQ && BO->getOpcode() != BO_NE)
        return;
      const Expr *l = BO->getLHS(), *r = BO->getRHS();
      if (r->isNullPointerConstant(Ctx, Expr::NPC_ValueDependentIsNotNull))
        X = l;
      else if (l->isNullPointerConstant(Ctx, Expr::NPC_ValueDependentIsNotNull))
        X = r;
      else
        return;
      nullIfTrue = BO->getOpcode() == BO_EQ;
      X = X->IgnoreParenImpCasts();
    }
    if (!X->getType()->isPointerType())
      return;
    Place P = placeOf(X);
    if (!P.valid())
      return;
    bool nullWhenTrue = nullIfTrue != neg;
    bool isNull = (succIdx == 0) == nullWhenTrue;
    Ann a = placeAnn(P);
    if (a.isOwn()) {
      OwnInfo o = lookupOwn(S, P);
      if (isNull) {
        if (o.bits & (INIT | UNKNOWN | NUL)) {
          eraseSub(S, P);
          setOwn(S, P, NUL, o.where);
        }
      } else {
        uint8_t b = o.bits & ~NUL;
        if (!b)
          b = INIT;
        setOwn(S, P, b, o.where);
      }
    } else if (a.isBorrow() && isNull && P.proj.empty()) {
      S.outer[P.root].clear();
    }
  }

  // ---- driver ----
  State entryState() {
    State S;
    S.reached = true;
    for (unsigned i = 0; i < FD->getNumParams(); i++) {
      const ParmVarDecl *P = FD->getParamDecl(i);
      Ann a = readAnn(P->getType());
      if (a.isOwn())
        setOwn(S, Place{P, {}}, INIT);
      if (a.isBorrow() && i < self.plt.size())
        S.outer[P].insert(mkParamLoan(P, self.plt[i]));
      if (i < self.pargs.size())
        for (auto &x : self.pargs[i])
          S.inner[P].insert(mkParamLoan(P, x));
    }
    return S;
  }

  std::vector<const CFGBlock *> rpo() {
    std::vector<const CFGBlock *> order;
    std::set<const CFGBlock *> seen;
    std::function<void(const CFGBlock *)> dfs = [&](const CFGBlock *B) {
      if (!B || !seen.insert(B).second)
        return;
      for (const CFGBlock *S : B->succs())
        dfs(S);
      order.push_back(B);
    };
    dfs(&cfg->getEntry());
    std::reverse(order.begin(), order.end());
    return order;
  }

  // Forget what can't matter any more: at the start of B, a variable that
  // isn't live there is never read again before being redefined (or going
  // out of scope), so the loans and mark tags its value carried can go. So
  // can its ownership entries, unless one still holds a value (INIT), which
  // the leak check at the end of its scope needs. Parameters keep their
  // ownership entries for the checks at return. This keeps the state the
  // size of the live set instead of growing with every variable declared.
  void prune(State &S, const CFGBlock *B) {
    const LiveSet &L = liveIn[B->getBlockID()];
    auto erase = [&](auto &m) {
      for (auto it = m.begin(); it != m.end();)
        if (!L.count(it->first))
          it = m.erase(it);
        else
          ++it;
    };
    erase(S.outer);
    erase(S.inner);
    erase(S.marks);
    std::set<const VarDecl *> keep;
    for (auto &kv : S.own) {
      const VarDecl *V = kv.second.place().root;
      if (isa<ParmVarDecl>(V) || L.count(V) || (kv.second.bits & INIT))
        keep.insert(V);
    }
    for (auto it = S.own.begin(); it != S.own.end();)
      if (!keep.count(it->second.place().root))
        it = S.own.erase(it);
      else
        ++it;
    for (auto it = S.fresh.begin(); it != S.fresh.end();)
      if (!L.count(*it) && !keep.count(*it))
        it = S.fresh.erase(it);
      else
        ++it;
  }

  void runBlock(const CFGBlock *B, State &S, bool rep) {
    prune(S, B);
    reporting = rep;
    const auto &u = ud[B->getBlockID()];
    // Live-after sets for each element: one backward walk records what each
    // step changed, then the forward walk undoes those changes in turn, so
    // only one set is kept.
    LiveSet cur;
    struct Undo {
      int def = -1; // re-add this after removing the gens
      llvm::SmallVector<unsigned, 2> added;
    };
    std::vector<Undo> undo;
    if (rep) {
      cur = liveOut[B->getBlockID()];
      undo.resize(B->size());
      for (size_t i = B->size(); i-- > 0;) {
        if (u[i].defId >= 0 && cur.b.test(u[i].defId)) {
          undo[i].def = u[i].defId;
          cur.b.reset(u[i].defId);
        }
        for (unsigned g : u[i].genIds)
          if (!cur.b.test(g)) {
            undo[i].added.push_back(g);
            cur.b.set(g);
          }
      }
    }
    curBlock = B;
    size_t i = 0;
    for (const CFGElement &El : *B) {
      if (rep) {
        for (unsigned g : undo[i].added)
          cur.b.reset(g);
        if (undo[i].def >= 0)
          cur.b.set(undo[i].def);
        liveAfter = &cur;
      }
      curIdx = i;
      defVar = u[i].def;
      transfer(El, S);
      i++;
    }
    liveAfter = nullptr;
    curBlock = nullptr;
    // An empty loan set means the same as none; drop them so states stay
    // small to copy and compare.
    auto dropEmpty = [](auto &m) {
      for (auto it = m.begin(); it != m.end();)
        if (it->second.empty())
          it = m.erase(it);
        else
          ++it;
    };
    dropEmpty(S.outer);
    dropEmpty(S.inner);
    dropEmpty(S.marks);
    defVar = nullptr;
    reporting = false;
  }

  void dataflow() {
    auto order = rpo();
    std::map<std::pair<unsigned, unsigned>, State> edge; // (pred, succ id)
    std::set<int> diffRegions;
    auto inOf = [&](const CFGBlock *B, bool *mismatch) {
      Timer jt(P_JOIN);
      State in;
      if (B == &cfg->getEntry())
        return entryState();
      bool first = true;
      std::vector<int> stack;
      for (const CFGBlock *P : B->preds()) {
        if (!P)
          continue;
        auto it = edge.find({P->getBlockID(), B->getBlockID()});
        if (it == edge.end() || !it->second.reached)
          continue;
        if (first) {
          stack = it->second.regions;
          first = false;
        } else if (stack != it->second.regions && mismatch) {
          *mismatch = true;
          std::set<int> a(stack.begin(), stack.end()),
              b(it->second.regions.begin(), it->second.regions.end());
          for (int r : a)
            if (!b.count(r))
              diffRegions.insert(r);
          for (int r : b)
            if (!a.count(r))
              diffRegions.insert(r);
        }
        joinInto(in, it->second);
      }
      return in;
    };
    auto propagate = [&](const CFGBlock *B, const State &out) {
      Timer jt(P_JOIN);
      bool changed = false;
      unsigned idx = 0;
      for (const CFGBlock *Sb : B->succs()) {
        if (Sb) {
          State es = out;
          refine(es, B, idx);
          auto key = std::make_pair(B->getBlockID(), Sb->getBlockID());
          auto it = edge.find(key);
          if (it == edge.end()) {
            edge[key] = es;
            changed = true;
          } else {
            State j = it->second;
            if (joinInto(j, es) && !(j == it->second)) {
              it->second = std::move(j);
              changed = true;
            }
          }
        }
        idx++;
      }
      return changed;
    };

    bool changed = true;
    int iter = 0;
    Timer *fixT = new Timer(P_FIX);
    while (changed && iter++ < 60) {
      changed = false;
      for (const CFGBlock *B : order) {
        State S = inOf(B, nullptr);
        if (!S.reached)
          continue;
        runBlock(B, S, false);
        if (propagate(B, S))
          changed = true;
      }
    }

    delete fixT;
    Timer repT(P_REPORT);
    // reporting pass
    for (const CFGBlock *B : order) {
      bool mismatch = false;
      State S = inOf(B, &mismatch);
      if (!S.reached)
        continue;
      if (mismatch && B != &cfg->getExit() && !reportedMismatch) {
        reportedMismatch = true;
        SourceLocation L;
        for (const CFGElement &El : *B)
          if (auto CS = El.getAs<CFGStmt>()) {
            L = CS->getStmt()->getBeginLoc();
            break;
          }
        if (L.isInvalid())
          if (const Stmt *T = B->getTerminatorStmt())
            L = T->getBeginLoc();
        if (L.isInvalid())
          for (const CFGBlock *P : B->preds())
            if (P && P->getTerminatorStmt()) {
              L = P->getTerminatorStmt()->getBeginLoc();
              break;
            }
        reporting = true;
        if (err(L, D_RegionMismatch) && !diffRegions.empty())
          note(regionLocs[*diffRegions.begin()], N_Info,
               {"this region is open on one path but not the other"});
        reporting = false;
      }
      runBlock(B, S, true);
      if (opts.debug)
        dumpState(B, S);
      bool toExit = false;
      for (const CFGBlock *Sb : B->succs())
        if (Sb == &cfg->getExit())
          toExit = true;
      if (toExit && !B->hasNoReturnElement()) {
        reporting = true;
        exitChecks(S, B);
        reporting = false;
      }
    }
  }

  void dumpState(const CFGBlock *B, const State &S) {
    llvm::errs() << "  [B" << B->getBlockID() << "] out:";
    for (auto &kv : S.own)
      llvm::errs() << " " << kv.second.place().name() << "="
                   << (int)kv.second.bits;
    for (auto &kv : S.outer) {
      llvm::errs() << " " << kv.first->getName() << ":{";
      for (int l : kv.second)
        llvm::errs() << l << ",";
      llvm::errs() << "}";
    }
    for (auto &kv : S.inner) {
      llvm::errs() << " " << kv.first->getName() << "^{";
      for (int l : kv.second)
        llvm::errs() << l << ",";
      llvm::errs() << "}";
    }
    llvm::errs() << " regions=" << S.regions.size() << "\n";
  }
};

// ---------------------------------------------------------------------------
// Declaration checks and the consumer

class Consumer : public ASTConsumer {
  [[maybe_unused]] CompilerInstance &CI;
  std::shared_ptr<PragmaInfo> PI;
  Options opts;

public:
  Consumer(CompilerInstance &CI, std::shared_ptr<PragmaInfo> PI, Options o)
      : CI(CI), PI(std::move(PI)), opts(o) {}

  void HandleTranslationUnit(ASTContext &C) override {
    SourceManager &SM = C.getSourceManager();
    Diags D(C.getDiagnostics(), SM);
    std::map<const FunctionDecl *, FnSig> sigs;

    if (C.getDiagnostics().hasErrorOccurred())
      return; // don't pile borrow errors on top of compile errors
    if (PI->checkedFiles.empty()) {
      unsigned id = C.getDiagnostics().getCustomDiagID(
          DiagnosticsEngine::Warning,
          "no '#pragma bc checked' in this translation unit; nothing checked");
      C.getDiagnostics().Report(SM.getLocForStartOfFile(SM.getMainFileID()), id);
      return;
    }

    auto isChecked = [&](SourceLocation L) {
      if (L.isInvalid())
        return false;
      return PI->checkedFiles.count(SM.getFileID(SM.getExpansionLoc(L))) > 0;
    };

    struct V : RecursiveASTVisitor<V> {
      std::function<void(Decl *)> onDecl;
      std::function<void(CompoundStmt *)> onCompound;
      bool VisitDecl(Decl *D) {
        onDecl(D);
        return true;
      }
      bool VisitCompoundStmt(CompoundStmt *CS) {
        onCompound(CS);
        return true;
      }
    } vis;

    std::vector<const FunctionDecl *> fns;
    vis.onCompound = [&](CompoundStmt *CS) {
      SourceLocation lb = SM.getExpansionLoc(CS->getLBracLoc());
      if (!isChecked(lb))
        return;
      for (SourceLocation U : PI->uncheckedLocs) {
        if (SM.getFileID(U) != SM.getFileID(lb))
          continue;
        unsigned uo = SM.getFileOffset(U), lo = SM.getFileOffset(lb);
        if (uo >= lo)
          continue;
        const char *p = SM.getCharacterData(U);
        if (strncmp(p, "unchecked", 9) != 0)
          continue;
        bool ws = true;
        for (unsigned k = uo + 9; k < lo; k++) {
          char c = p[k - uo];
          if (!isspace((unsigned char)c))
            ws = false;
        }
        if (ws)
          D.addUnchecked(lb, SM.getExpansionLoc(CS->getRBracLoc()));
      }
    };
    vis.onDecl = [&](Decl *Dl) {
      if (!isChecked(Dl->getLocation()))
        return;
      if (auto *F = dyn_cast<FunctionDecl>(Dl)) {
        checkFunctionDecl(F, D, sigs);
        if (F->doesThisDeclarationHaveABody())
          fns.push_back(F);
        return;
      }
      if (auto *RD = dyn_cast<RecordDecl>(Dl)) {
        if (RD->isThisDeclarationADefinition())
          checkRecord(RD, D);
        return;
      }
      if (auto *VD = dyn_cast<VarDecl>(Dl)) {
        if (isa<ParmVarDecl>(VD) || VD->hasLocalStorage())
          return;
        Ann a = readAnn(VD->getType());
        if (a.isPtr && a.kind == PK::None && !a.fnPtr)
          D.error(VD->getLocation(), D_NeedAnn, {VD->getNameAsString()});
      }
    };
    vis.TraverseDecl(C.getTranslationUnitDecl());

    for (const FunctionDecl *F : fns) {
      if (opts.debug)
        llvm::errs() << "== " << F->getName() << "\n";
      FunctionAnalyzer FA(C, D, sigs, F, opts);
      FA.run();
    }
    if (opts.profile) {
      llvm::errs() << "bc-check profile (" << fns.size() << " functions):\n";
      for (int k = 0; k < 8; k++)
        if (prof.n[k])
          llvm::errs() << llvm::format("  %-20s %8.3fs  %9ld calls\n", profNames[k],
                                       prof.t[k], prof.n[k]);
    }
  }

  void checkLts(const std::vector<std::string> &declared,
                const std::string &lt, SourceLocation L, Diags &D) {
    if (lt.empty() || lt == "_" || lt == "static" || lt == "region")
      return;
    if (std::find(declared.begin(), declared.end(), lt) == declared.end())
      D.error(L, D_UndeclaredLt, {lt});
  }

  void checkFunctionDecl(const FunctionDecl *F, Diags &D,
                         std::map<const FunctionDecl *, FnSig> &sigs) {
    auto declared = declLifetimes(F);
    bool isMain = F->isMain();
    for (auto *P : F->parameters()) {
      Ann a = readAnn(P->getType());
      if (a.isPtr && a.kind == PK::None && !a.fnPtr && !isMain)
        D.error(P->getLocation(), D_NeedAnn, {P->getNameAsString()});
      checkLts(declared, a.lt, P->getLocation(), D);
      for (auto &x : a.args)
        checkLts(declared, x, P->getLocation(), D);
    }
    Ann r = readAnn(F->getReturnType());
    if (r.isPtr && r.kind == PK::None && !r.fnPtr)
      D.error(F->getLocation(), D_NeedAnnRet, {F->getNameAsString()});
    checkLts(declared, r.lt, F->getLocation(), D);
    for (auto &x : r.args)
      checkLts(declared, x, F->getLocation(), D);
    FnSig s = buildSig(F);
    if (s.elisionFailed)
      D.error(F->getLocation(), D_ElideFail, {F->getNameAsString()});
  }

  void checkRecord(const RecordDecl *RD, Diags &D) {
    auto declared = declLifetimes(RD);
    for (const FieldDecl *F : RD->fields()) {
      Ann a = readAnn(F->getType());
      if (a.isPtr && a.kind == PK::None && !a.fnPtr)
        D.error(F->getLocation(), D_NeedAnn, {F->getNameAsString()});
      if (a.isBorrow() && a.lt == "_")
        D.error(F->getLocation(), D_UndeclaredLt, {"_"});
      checkLts(declared, a.lt, F->getLocation(), D);
      for (auto &x : a.args)
        checkLts(declared, x, F->getLocation(), D);
    }
  }
};

std::unique_ptr<ASTConsumer> makeConsumer(CompilerInstance &CI,
                                          std::shared_ptr<PragmaInfo> PI,
                                          Options opts) {
  return std::make_unique<Consumer>(CI, std::move(PI), opts);
}

} // namespace bc
