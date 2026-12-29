// lendle frontend: lower the clang AST of a translation unit to the C IR
// in include/lendle_ir.h, run the C checker core on it, and turn the core's
// diagnostics back into clang diagnostics.
//
// The frontend does everything that needs clang: pragmas, reading the
// annotations out of types and declarations, building the CFG, and the
// syntactic facts about an expression's parent (ParentMap). It makes no
// borrow-checking decisions; those are all in core/.

#include "Annotations.h"
#include "Frontend.h"

#include "clang/AST/ASTContext.h"
#include "clang/AST/ParentMap.h"
#include "clang/AST/RecursiveASTVisitor.h"
#include "clang/Analysis/CFG.h"
#include "clang/Basic/Builtins.h"
#include "clang/Basic/DiagnosticIDs.h"
#include "clang/Lex/Lexer.h"
#include "clang/Lex/Pragma.h"
#include "clang/Lex/Preprocessor.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/Support/Format.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <chrono>
#include <deque>
#include <map>
#include <set>
#include <functional>
#include <tuple>
#include <unordered_map>

#include "lendle_ir.h"
// lendle.h's annotation macros mean nothing to C++; don't let them leak.
#undef own
#undef ref
#undef mut
#undef lifetimes
#undef unchecked
#undef unsafe
#undef LT
#undef region_mark
#undef region_release
#undef uninit
#undef drop
#undef clear
#undef on_ok
#undef on_err
#undef ok_if
#undef ok_unless
#undef alloc_like
#undef zalloc_like
#undef realloc_like
#undef dealloc_like
#undef slice
#undef slice_impl

using namespace clang;

namespace lendle {

// ---------------------------------------------------------------------------
// Pragmas. Every file is checked by default. `#pragma lendle unsafe(file)`
// opts a whole file out. The unsafe macro expands to _Pragma("lendle
// unsafe"); whether it marks a block or a function is decided later, from
// what follows it in the source. `#pragma lendle checked` is accepted and
// ignored (it was the old opt-in), and `unchecked` is an old name for
// unsafe. Bounds are checked by default too: `#pragma lendle no_bounds`
// turns that off for the file it is in (as --no-bounds does for every
// file), and `#pragma lendle bounds` keeps it on for its file even under
// --no-bounds (a file with both is checked). `#pragma lendle borrows`
// says the functions declared in its file only borrow their pointer
// arguments; `#pragma lendle borrows <zlib.h>` says it of a header's
// (found as #include would find it).

namespace {
class LendlePragma : public PragmaHandler {
  std::shared_ptr<PragmaInfo> PI;
  bool unsafe;
  int bounds; // 1: bounds, -1: no_bounds

  bool borrows = false;

  void handleBorrows(Preprocessor &PP, SourceLocation L, const std::vector<std::string> &rest) {
    SourceManager &SM = PP.getSourceManager();
    if (rest.empty()) {
      PI->borrowsFiles.insert(SM.getFileID(L));
      return;
    }
    // <dir/name.h> comes as tokens; "name.h" as one string literal
    std::string name;
    bool angled = false, ok = false;
    if (rest.size() == 1 && rest[0].size() >= 2 && rest[0].front() == '"' &&
        rest[0].back() == '"') {
      name = rest[0].substr(1, rest[0].size() - 2);
      ok = !name.empty();
    } else if (rest.size() >= 3 && rest.front() == "<" && rest.back() == ">") {
      angled = true;
      for (size_t i = 1; i + 1 < rest.size(); i++)
        name += rest[i];
      ok = !name.empty();
    }
    DiagnosticsEngine &DE = PP.getDiagnostics();
    if (!ok) {
      DE.Report(L, DE.getCustomDiagID(DiagnosticsEngine::Error,
                                      "#pragma lendle borrows takes a header name, as #include "
                                      "does (<zlib.h> or \"zlib.h\"), or nothing for its own file"));
      return;
    }
    OptionalFileEntryRef FE =
        PP.LookupFile(L, name, angled, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
                      nullptr, nullptr);
    if (!FE) {
      DE.Report(L, DE.getCustomDiagID(DiagnosticsEngine::Error,
                                      "#pragma lendle borrows: header '%0' not found"))
          << name;
      return;
    }
    PI->borrowsHeaders.insert(&FE->getFileEntry());
  }

public:
  LendlePragma(llvm::StringRef name, std::shared_ptr<PragmaInfo> PI, bool u, int b = 0)
      : PragmaHandler(name), PI(std::move(PI)), unsafe(u), bounds(b), borrows(name == "borrows") {}
  void HandlePragma(Preprocessor &PP, PragmaIntroducer Intro, Token &Tok) override {
    SourceManager &SM = PP.getSourceManager();
    SourceLocation L = SM.getExpansionLoc(Intro.Loc);
    std::vector<std::string> rest; // the tokens after the pragma's name
    Token T = Tok;
    PP.Lex(T);
    while (T.isNot(tok::eod)) {
      rest.push_back(PP.getSpelling(T));
      PP.Lex(T);
    }
    if (borrows) {
      handleBorrows(PP, L, rest);
      return;
    }
    if (bounds > 0)
      PI->boundsFiles.insert(SM.getFileID(L));
    else if (bounds < 0)
      PI->noBoundsFiles.insert(SM.getFileID(L));
    if (!unsafe)
      return;
    if (rest.size() >= 3 && rest[0] == "(" && rest[1] == "file" && rest[2] == ")")
      PI->unsafeFiles.insert(SM.getFileID(L));
    else {
      PI->unsafeLocs.push_back(L);
      // inside a macro's body: the unsafe macro's own invocation there
      SourceLocation B;
      if (Intro.Loc.isMacroID()) {
        SourceLocation E1 = SM.getImmediateExpansionRange(Intro.Loc).getBegin();
        if (E1.isMacroID())
          B = SM.getSpellingLoc(E1);
      }
      PI->unsafeBody.push_back(B);
      // through a project's own macro: the name written in the source is
      // the outermost macro's
      if (Intro.Loc.isMacroID()) {
        unsigned n = Lexer::MeasureTokenLength(L, SM, PP.getLangOpts());
        if (n)
          PI->unsafeLen[L.getRawEncoding()] = n;
      }
    }
  }
};
} // namespace

void registerPragmas(Preprocessor &PP, std::shared_ptr<PragmaInfo> PI) {
  PP.AddPragmaHandler("lendle", new LendlePragma("checked", PI, false));
  PP.AddPragmaHandler("lendle", new LendlePragma("unsafe", PI, true));
  PP.AddPragmaHandler("lendle", new LendlePragma("unchecked", PI, true));
  PP.AddPragmaHandler("lendle", new LendlePragma("bounds", PI, false, 1));
  PP.AddPragmaHandler("lendle", new LendlePragma("no_bounds", PI, false, -1));
  PP.AddPragmaHandler("lendle", new LendlePragma("borrows", PI, false));
}

// Diagnostic texts, indexed by enum lendle_diag_kind.
struct DiagSpec {
  DiagnosticsEngine::Level level;
  const char *text;
};

static const DiagSpec kDiags[] = {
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
    {DiagnosticsEngine::Error, "cannot borrow '%0' while '%1' is moved out or freed"},
    {DiagnosticsEngine::Error, "cannot advance owned pointer '%0': free() needs the pointer the allocation returned; advance a borrow of it instead (char *q = %0;)"},
    {DiagnosticsEngine::Error, "cannot move out of '%0', which is behind a shared reference"},
    {DiagnosticsEngine::Error, "'%0' is moved out of a borrowed struct and not replaced before returning"},
    {DiagnosticsEngine::Error, "'%0' is moved out of a borrowed struct and not replaced before '%1' changes or goes out of scope"},
    {DiagnosticsEngine::Error, "'%0' is not initialized before returning, but '%1' is an uninit parameter"},
    {DiagnosticsEngine::Error, "'%0' still holds an owned pointer when the function returns, but '%1' is a drop parameter: free it, move it out or set it to NULL"},
    {DiagnosticsEngine::Error, "'%0' still holds an owned pointer when the function returns, but '%1' is a clear parameter: free it and set it to NULL"},
    {DiagnosticsEngine::Error, "'%0' is freed or moved out but not set to NULL when the function returns, but '%1' is a clear parameter: the caller may use it again"},
    {DiagnosticsEngine::Error, "owned parameter '%0' is moved or freed, but the caller keeps it on a return that %1"},
    {DiagnosticsEngine::Error, "'%0' holds an owned pointer on a return that %1, but the caller doesn't take it then: free it or set it to NULL"},
    {DiagnosticsEngine::Error, "'%0' is set on a return that %1, but the caller takes it to be left alone then"},
    {DiagnosticsEngine::Error, "'%0' returns %1, but with ok_unless of a negative value a status is that value or not negative (the POSIX convention callers' tests rely on)"},
    {DiagnosticsEngine::Error, "passing '%0' as uninit leaks '%1', which still holds an owned pointer"},
    {DiagnosticsEngine::Error, "'%0' doesn't match the function pointer type it is converted to: %1"},
    {DiagnosticsEngine::Error, "cannot store a borrowed pointer in owned '%0'"},
    {DiagnosticsEngine::Error, "cannot take ownership of a pointer returned by unannotated '%0'"},
    {DiagnosticsEngine::Error, "cannot take ownership of an unannotated pointer (a global needs 'own' in its declaration to hold owned memory)"},
    {DiagnosticsEngine::Error, "'%0' is an owned pointer, but '%1' may store a borrowed one in it: declare the parameter 'T *own *'"},
    {DiagnosticsEngine::Error, "owned pointer returned by '%0' is discarded (leak)"},
    {DiagnosticsEngine::Error, "owned pointer returned by '%0' is only borrowed, so it is never freed (leak)"},
    {DiagnosticsEngine::Error, "returning '%0' as 'void *own' leaks '%1', which it owns: callers take a 'void *own' result for fresh memory"},
    {DiagnosticsEngine::Error, "'%0' is %1 but returns a struct whose owned fields hold values: callers take its result for fresh memory"},
    {DiagnosticsEngine::Error, "'%0' is zalloc_like but returns memory that isn't zeroed: callers take what it points to for zero (owned fields NULL)"},
    {DiagnosticsEngine::Error, "leaks the owned pointer returned by '%0' when '%1' doesn't take it (it takes it on one outcome only): keep it in a variable and free it then"},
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
    {DiagnosticsEngine::Error, "cannot borrow the result of '%0' as mutable: it is a shared reference"},
    {DiagnosticsEngine::Error, "cannot assign through shared reference '%0'"},
    {DiagnosticsEngine::Error, "returning a reference to local variable '%0'"},
    {DiagnosticsEngine::Error, "returning a reference to data owned by '%0', which is freed or moved by the caller's rules"},
    {DiagnosticsEngine::Error, "returned borrow has lifetime '%0' but the signature promises '%1'"},
    {DiagnosticsEngine::Error, "returning memory from a region opened in this function"},
    {DiagnosticsEngine::Error, "storing a reference to local variable '%0' where the caller can see it"},
    {DiagnosticsEngine::Error, "storing a reference to data owned by '%0' where the caller can see it"},
    {DiagnosticsEngine::Error, "stored borrow has lifetime '%0' but the field needs '%1'"},
    {DiagnosticsEngine::Error, "storing memory from a region opened in this function where the caller can see it"},
    {DiagnosticsEngine::Error, "borrow stored through an out-parameter has lifetime '%0' but the pointer it points to has lifetime '%1'"},
    {DiagnosticsEngine::Error, "a 'static' borrow is needed here, but this one borrows local variable '%0'"},
    {DiagnosticsEngine::Error, "a 'static' borrow is needed here, but this one borrows data owned by '%0'"},
    {DiagnosticsEngine::Error, "a 'static' borrow is needed here, but this one has lifetime '%0'"},
    {DiagnosticsEngine::Error, "a 'static' borrow is needed here, but this one points into a region"},
    {DiagnosticsEngine::Error, "a 'region' borrow is needed here, but this one borrows local variable '%0', which doesn't live as long as the region"},
    {DiagnosticsEngine::Error, "a 'region' borrow is needed here, but this one borrows data owned by '%0'"},
    {DiagnosticsEngine::Error, "a 'region' borrow is needed here, but this one has lifetime '%0'"},
    {DiagnosticsEngine::Error, "'%0' is an arena (a 'region borrow of a struct that holds no region memory), not region memory, so it can't be kept here: callers may pass a local arena for it"},
    {DiagnosticsEngine::Error, "region released while '%0' still points into it"},
    {DiagnosticsEngine::Error, "cannot tell which region '%0' releases: pass the value returned by a region_mark function"},
    {DiagnosticsEngine::Error, "region released by '%0' is not open here (already released?)"},
    {DiagnosticsEngine::Error, "open regions differ between the paths that meet here"},
    {DiagnosticsEngine::Error, "region opened here is still open when the function returns"},
    {DiagnosticsEngine::Error, "pointer '%0' needs an ownership annotation: own, ref(..) or mut(..)"},
    {DiagnosticsEngine::Error, "lifetime '%0' is not declared; add it to lifetimes(...)"},
    {DiagnosticsEngine::Error, "cannot infer the lifetime of the borrow returned by '%0': name it with lifetimes(...)"},
    {DiagnosticsEngine::Error, "cannot infer what the pointer returned by '%0' points to: it has no pointer parameter to borrow from; write 'own' if the caller must free it, or 'ref(static)'"},
    {DiagnosticsEngine::Error, "cannot infer which parameter the pointer returned by '%0' borrows from: it has several; annotate the return type (own, or ref(a)/mut(a) with lifetimes(a)) or mark the function unsafe"},
    {DiagnosticsEngine::Error, "'%0' returns owned memory, but its return type has no 'own' (an unannotated pointer result is a borrow of its pointer parameter); write 'own' after the '*'"},
    {DiagnosticsEngine::Error, "field '%0' needs lifetime arguments for 'struct %1', which has lifetime parameters: write LT(%1, a) with lifetimes(a) on the containing struct"},
    {DiagnosticsEngine::Error, "this declaration of '%0' doesn't have the annotations of its definition: code that sees only this declaration is checked against a different signature"},
    {DiagnosticsEngine::Error, "'%0' has on_ok or on_err parameters but doesn't return a pointer: say what success is with ok_if(K) or ok_unless(K)"},
    {DiagnosticsEngine::Error, "on_ok/on_err on parameter '%0' of '%1' changes nothing: it applies to own, uninit, drop and clear parameters and T *own *uninit out-parameters"},
    {DiagnosticsEngine::Error, "'%0' is %1 but has no pointer parameter to take"},
    {DiagnosticsEngine::Error, "in '%0': %1 [annotation-arg]"},
    {DiagnosticsEngine::Error, "lendle gave up on '%0': its dataflow did not settle within the iteration limit, so it is not fully checked"},
    {DiagnosticsEngine::Error, "lendle can't track the owned pointer read through %0, so it can't %1 it: name the owner as a plain place (x, x.f, p->f, *p, a[i]) or use unsafe [untracked-place]"},
    {DiagnosticsEngine::Error, "lendle can't track the owner this assigns to (reached through %0), so it can't tell what it overwrites: name it as a plain place (x, x.f, p->f, *p, a[i]) or use unsafe [untracked-place]"},
    {DiagnosticsEngine::Error, "lendle can't tell what this argument (%0) points to, so it can't apply '%1' to it: pass a plain place (&x, p, &s->f) or use unsafe [untracked-effect]"},
    {DiagnosticsEngine::Error, "lendle can't read the pointer type of '%0' (%1): write the type out or use unsafe [untracked-type]"},
    {DiagnosticsEngine::Error, "lendle can't evaluate the argument of %0 on '%1': write an integer constant (0, -1, an enumerator) or NULL [annotation-arg]"},
    {DiagnosticsEngine::Error, "lendle can't tell which function %0 is, so it can't check its conversion to a function pointer type with annotations: convert the function by name or use unsafe [untracked-fnptr]"},
    {DiagnosticsEngine::Error, "'%0' has a contract ('%1') about what the caller passed, so lendle can't check it once '%0' points elsewhere or past its first element: use another variable for the new target [repointed-param]"},
    {DiagnosticsEngine::Error, "'%0' holds owned fields nested more than %1 structs deep by value, past what lendle tracks: flatten it, or hold the inner struct by pointer [nesting-depth]"},
    {DiagnosticsEngine::Error, "lendle can't tell whether '%1' takes the owner passed in its '...' (%0; only libc and printf- or scanf-style functions are known to lend them): pass it as a named parameter or use unsafe [untracked-effect]"},
    {DiagnosticsEngine::Error, "lendle can't follow what this atomic builtin does to the pointer it reaches ('%0'; it has no signature lendle can check): use a plain load or store, or unsafe [untracked-effect]"},
    {DiagnosticsEngine::Error, "the result of '%0' is what %1 borrows from (ref(return)), so it must be assigned to a variable or a field, or returned: lendle can't follow it anywhere else [untracked-place]"},
    {DiagnosticsEngine::Error, "'%0' borrows from '%1', which this return doesn't return: what a ref(return) out-parameter points to must be inside the result"},
    {DiagnosticsEngine::Error, "dereferencing raw pointer '%0' needs unsafe: lendle doesn't track what it points to; write 'unsafe' before the statement, or put it in an unsafe block [raw-deref]"},
    {DiagnosticsEngine::Error, "making %1 of raw pointer '%0' needs unsafe: lendle doesn't track what it points to; write 'unsafe' before the statement, or keep it raw [raw-deref]"},
    {DiagnosticsEngine::Error, "'raw' on '%0' can't go with %1: a raw pointer has no ownership, lifetime or effect [annotation-arg]"},
    {DiagnosticsEngine::Error, "'%0' points to %1: that needs unsafe, since a raw pointer and an owner or a borrow can't be read or stored through each other's slots; write 'unsafe' before the statement, or make the two slot types agree [raw-deref]"},
    {DiagnosticsEngine::Error, "'%1' may keep this pointer after the call (lendle has no contract that says it doesn't), but it points to %0: pass an owner, which moves in, or static data; if '%1' only borrows it, redeclare '%1' with mut(_) or ref(_) on that parameter, or write 'unsafe' before the statement [may-keep]"},
    {DiagnosticsEngine::Error, "'%1' may keep the pointers passed in its '...', but this one points to %0: pass an owner, which moves in, or static data; if '%1' only reads them, give it a format attribute or mark its header with #pragma lendle borrows, or write 'unsafe' before the statement [may-keep]"},
    {DiagnosticsEngine::Error, "indexing '%0' needs a slice type: lendle can't tell how many elements it points to; index through a slice type's functions (slice_impl), or write 'unsafe' before the statement [bounds]"},
    {DiagnosticsEngine::Error, "pointer arithmetic on '%0' needs a slice type: lendle can't tell how many elements it points to; go through a slice type's functions (slice_impl), or write 'unsafe' before the statement [bounds]"},
    {DiagnosticsEngine::Error, "%0 is out of bounds: %1 [bounds]"},
    {DiagnosticsEngine::Error, "index into '%0' (%1) isn't a constant or a counting loop's variable, so lendle can't check it: count with for (i = 0; i < N; i++), N a constant no bigger than the array, and leave i alone in the loop; or go through a slice type's functions (slice_impl), or write 'unsafe' before the statement [bounds]"},
    {DiagnosticsEngine::Error, "'%0' is the %1: only the type's own functions (slice_impl) may index, offset or dereference it; call one of them, or write 'unsafe' before the statement [bounds]"},
    {DiagnosticsEngine::Error, "'%0' is the %1: only the type's own functions (slice_impl) may set it or take its address, so that the pointer and the length stay in step; call one of them, or write 'unsafe' before the statement [slice-field]"},
    {DiagnosticsEngine::Error, "%0 can be out of bounds: %1 [bounds]"},
    {DiagnosticsEngine::Note, "moved here"},
    {DiagnosticsEngine::Note, "freed here"},
    {DiagnosticsEngine::Note, "borrow of '%0' created here"},
    {DiagnosticsEngine::Note, "borrow later used here"},
    {DiagnosticsEngine::Note, "'%0' declared here"},
    {DiagnosticsEngine::Note, "allocated from the region here"},
    {DiagnosticsEngine::Note, "region opened here"},
    {DiagnosticsEngine::Note, "%0"},
};
static_assert(sizeof kDiags / sizeof kDiags[0] == LENDLE_D_Count,
              "one text per enum lendle_diag_kind");

namespace {

using Clock = std::chrono::steady_clock;
static double since(Clock::time_point t) {
  return std::chrono::duration<double>(Clock::now() - t).count();
}

// Owns every array the lendle_tu points into.
struct TUBuilder {
  ASTContext &C;
  SourceManager &SM;

  std::deque<std::string> strStore;
  std::vector<const char *> strs;
  std::unordered_map<std::string, lendle_id> strIds;
  std::deque<std::vector<lendle_id>> lists;
  std::deque<std::vector<lendle_param>> paramLists;
  std::deque<std::vector<lendle_var>> varLists;
  std::deque<std::vector<lendle_node>> nodeLists;
  std::deque<std::vector<lendle_elem>> elemLists;
  std::deque<std::vector<lendle_block>> blockLists;
  std::deque<std::vector<int64_t>> caseKs;
  std::deque<std::vector<uint8_t>> caseKinds;

  std::vector<lendle_type> types;
  llvm::DenseMap<void *, lendle_id> typeIds;
  std::vector<lendle_record> records;
  llvm::DenseMap<const RecordDecl *, lendle_id> recIds;
  std::vector<lendle_field> fields;
  llvm::DenseMap<const FieldDecl *, lendle_id> fieldIds;
  std::vector<lendle_sig> sigs;
  llvm::DenseMap<const FunctionDecl *, lendle_id> sigIds;
  std::vector<lendle_decl> decls;
  std::vector<lendle_id> fnconv; // (loc, function sig, pointer type sig)...
  std::set<std::tuple<lendle_id, lendle_id, lendle_id>> fnconvSeen;
  std::vector<lendle_fn> fns;
  std::vector<unsigned> locRaw{0};
  llvm::DenseMap<unsigned, lendle_loc> locIds;
  std::vector<unsigned char> locUnchecked;
  // unsafe blocks (no diagnostics inside), and unsafe statements (only
  // what unsafe permits: raw pointers and what lendle can't follow, d05)
  std::vector<std::pair<SourceLocation, SourceLocation>> uncheckedRanges, unsafeStmtRanges;

  lendle_tu tu{};
  const PragmaInfo &PI;
  bool boundsAll = true; // false: --no-bounds
  llvm::DenseMap<const FunctionDecl *, bool> unsafeFnCache;
  // per canonical declaration: what is merged from all its redeclarations
  // (computed once, so a function declared n times costs O(n), p06)
  llvm::DenseMap<const FunctionDecl *, const FunctionDecl *> bestCache;
  llvm::DenseMap<std::pair<const FunctionDecl *, int>, const FunctionDecl *> slotCache;
  std::deque<std::vector<lendle_list>> nameLists;
  llvm::DenseMap<const FunctionDecl *, lendle_list> ltsCache;
  lendle_list fnLifetimes(const FunctionDecl *FD) {
    const FunctionDecl *key = FD->getCanonicalDecl();
    auto it = ltsCache.find(key);
    if (it != ltsCache.end())
      return it->second;
    lendle_list l = strList(declLifetimes(FD));
    ltsCache[key] = l;
    return l;
  }
  // where every function declaration's name is written (file, offset),
  // sorted: an unsafe marks only the first function after it (h52)
  std::vector<std::pair<unsigned, unsigned>> fnNameLocs;
  bool fnNameLocsDone = false;
  bool fnNameBetween(SourceLocation U, SourceLocation N) {
    if (!fnNameLocsDone) {
      fnNameLocsDone = true;
      for (const Decl *D : C.getTranslationUnitDecl()->decls())
        if (auto *FD = dyn_cast<FunctionDecl>(D)) {
          SourceLocation L = SM.getExpansionLoc(FD->getLocation());
          if (L.isValid())
            fnNameLocs.push_back({SM.getFileID(L).getHashValue(), SM.getFileOffset(L)});
        }
      std::sort(fnNameLocs.begin(), fnNameLocs.end());
    }
    unsigned f = SM.getFileID(U).getHashValue();
    auto it = std::upper_bound(fnNameLocs.begin(), fnNameLocs.end(),
                               std::make_pair(f, SM.getFileOffset(U)));
    return it != fnNameLocs.end() && it->first == f && it->second < SM.getFileOffset(N);
  }
  std::vector<char> unsafeUsed; // unsafe macros that marked a block, statement or function

  // The unsafe marks by file and offset, so finding the one right before a
  // statement is a binary search (p09: a scan of every mark per statement
  // was quadratic). Expansion locations: (file, offset, index); macro
  // bodies (f27): (file, offset, expansion, index).
  bool marksIndexed = false;
  std::vector<std::tuple<unsigned, unsigned, unsigned>> marksAt;
  std::vector<std::tuple<unsigned, unsigned, unsigned, unsigned>> bodyMarksAt;
  void indexMarks() {
    if (marksIndexed)
      return;
    marksIndexed = true;
    unsafeUsed.assign(PI.unsafeLocs.size(), 0);
    for (unsigned i = 0; i < PI.unsafeLocs.size(); i++) {
      SourceLocation U = PI.unsafeLocs[i];
      marksAt.push_back({SM.getFileID(U).getHashValue(), SM.getFileOffset(U), i});
      SourceLocation B = i < PI.unsafeBody.size() ? PI.unsafeBody[i] : SourceLocation();
      if (B.isValid())
        bodyMarksAt.push_back(
            {SM.getFileID(B).getHashValue(), SM.getFileOffset(B), U.getRawEncoding(), i});
    }
    std::sort(marksAt.begin(), marksAt.end());
    std::sort(bodyMarksAt.begin(), bodyMarksAt.end());
  }
  // The mark closest before offset lo in L's file, or -1.
  int markBefore(SourceLocation L, unsigned lo) {
    indexMarks();
    unsigned f = SM.getFileID(L).getHashValue();
    auto it = std::lower_bound(marksAt.begin(), marksAt.end(), std::make_tuple(f, lo, 0u));
    if (it == marksAt.begin())
      return -1;
    --it;
    return std::get<0>(*it) == f ? (int)std::get<2>(*it) : -1;
  }
  // The unsafe macro right before L in the text: in the file, or inside the
  // body of the macro L was expanded from (with the mark from the same
  // expansion, f27).
  int unsafeRightBefore(SourceLocation L) {
    SourceLocation X = SM.getExpansionLoc(L);
    unsigned lo = SM.getFileOffset(X);
    indexMarks();
    // (the macro's own first: `unsafe M(a);` at the use is the caller's)
    int k = L.isMacroID() && !bodyMarksAt.empty() ? unsafeInBody(L, X) : -1;
    if (k >= 0)
      return k;
    int i = markBefore(X, lo);
    if (i >= 0 && unsafeWord(PI.unsafeLocs[i]) && skipBlank(PI.unsafeLocs[i], lo) == lo)
      return i;
    return -1;
  }
  int unsafeInBody(SourceLocation L, SourceLocation X) {
    unsigned x = X.getRawEncoding();
    for (int depth = 0; L.isMacroID() && depth < 16; depth++) {
      SourceLocation S = SM.getSpellingLoc(L);
      unsigned f = SM.getFileID(S).getHashValue(), so = SM.getFileOffset(S);
      auto it = std::lower_bound(bodyMarksAt.begin(), bodyMarksAt.end(),
                                 std::make_tuple(f, so, 0u, 0u));
      if (it != bodyMarksAt.begin() && std::get<0>(*(it - 1)) == f) {
        unsigned bo = std::get<1>(*(it - 1));
        auto jt = std::lower_bound(bodyMarksAt.begin(), bodyMarksAt.end(),
                                   std::make_tuple(f, bo, x, 0u));
        if (jt != bodyMarksAt.end() && std::get<0>(*jt) == f && std::get<1>(*jt) == bo &&
            std::get<2>(*jt) == x) {
          unsigned k = std::get<3>(*jt);
          SourceLocation B = PI.unsafeBody[k];
          if (unsafeWord(B) && skipBlank(B, so) == so)
            return (int)k;
        }
      }
      L = SM.getImmediateExpansionRange(L).getBegin();
    }
    return -1;
  }

  TUBuilder(ASTContext &C, const PragmaInfo &PI) : C(C), SM(C.getSourceManager()), PI(PI) {
    // The core compares lifetimes with these, so they always exist.
    str("_");
    str("static");
    str("region");
  }

  // Where a declaration comes from: system headers are trusted, and so are
  // files marked unsafe(file); everything else is checked.
  bool inSystem(SourceLocation L) const {
    return L.isValid() && SM.isInSystemHeader(SM.getExpansionLoc(L));
  }
  bool inUnsafeFile(SourceLocation L) const {
    return L.isValid() && PI.unsafeFiles.count(SM.getFileID(SM.getExpansionLoc(L))) > 0;
  }
  // A file whose functions only borrow (#pragma lendle borrows).
  bool inBorrowsFile(SourceLocation L) const {
    if (L.isInvalid())
      return false;
    FileID F = SM.getFileID(SM.getExpansionLoc(L));
    if (PI.borrowsFiles.count(F))
      return true;
    if (PI.borrowsHeaders.empty())
      return false;
    OptionalFileEntryRef FE = SM.getFileEntryRefForID(F);
    return FE && PI.borrowsHeaders.count(&FE->getFileEntry()) > 0;
  }
  // The C library's functions (tools/libc-names.py), and the reserved
  // names (a leading underscore), which belong to the implementation.
  static bool libcName(llvm::StringRef n) {
    static const char *const names[] = {
#include "LibcNames.inc"
    };
    if (n.empty() || n[0] == '_')
      return !n.empty();
    auto it = std::lower_bound(std::begin(names), std::end(names), n,
                               [](const char *a, llvm::StringRef b) { return b.compare(a) > 0; });
    return it != std::end(names) && n == *it;
  }
  // Bounds are checked in code written in any file, except under
  // --no-bounds or in a file with #pragma lendle no_bounds; a file with
  // #pragma lendle bounds is checked either way.
  bool boundsAt(SourceLocation L) const {
    if (L.isInvalid())
      return boundsAll;
    FileID F = SM.getFileID(SM.getExpansionLoc(L));
    if (PI.boundsFiles.count(F))
      return true;
    if (PI.noBoundsFiles.count(F))
      return false;
    return boundsAll;
  }

  // slice_impl(a, b): the slice types (records) a function implements, from
  // all its declarations. A name that is no struct (tag or typedef) sets
  // err to 1, one that isn't a slice type to 2, and bad to the name.
  // (only: just FD's own attributes, for its declaration's errors)
  std::vector<lendle_id> sliceImpls(const FunctionDecl *FD, uint8_t &err, std::string &bad,
                                    bool only = false) {
    std::vector<lendle_id> out;
    err = 0;
    for (const FunctionDecl *R : FD->redecls()) {
      if (only && R != FD)
        continue;
      for (auto *A : R->specific_attrs<AnnotateAttr>()) {
        if (A->getAnnotation() != "lendle.slice_impl")
          continue;
        std::string arg;
        if (A->args_size())
          if (auto *SL = dyn_cast<StringLiteral>((*A->args_begin())->IgnoreParenImpCasts()))
            arg = SL->getString().str();
        auto names = splitList(arg);
        if (names.empty() && !err) {
          err = 1;
          bad = "";
        }
        for (const std::string &nm : names) {
          const RecordDecl *RD = recordNamed(nm);
          if (!RD) {
            if (!err) {
              err = 1;
              bad = nm;
            }
            continue;
          }
          lendle_id r = recId(RD);
          if (records[r].slice_ptr < 0) {
            if (!err) {
              err = 2;
              bad = nm;
            }
            continue;
          }
          if (std::find(out.begin(), out.end(), r) == out.end())
            out.push_back(r);
        }
      }
    }
    return out;
  }

  // The struct a slice_impl argument names: a tag (`buf`, `struct buf`)
  // or a typedef of a struct, declared at file scope.
  const RecordDecl *recordNamed(llvm::StringRef nm) {
    nm = nm.trim();
    bool tagOnly = nm.consume_front("struct ");
    nm = nm.trim();
    if (nm.empty())
      return nullptr;
    const RecordDecl *tag = nullptr, *td = nullptr;
    for (NamedDecl *ND : C.getTranslationUnitDecl()->lookup(&C.Idents.get(nm))) {
      if (auto *RD = dyn_cast<RecordDecl>(ND))
        tag = RD;
      else if (auto *TD = dyn_cast<TypedefNameDecl>(ND))
        if (const RecordDecl *RD = TD->getUnderlyingType()->getAsRecordDecl())
          td = RD;
    }
    if (tagOnly)
      return tag;
    return tag ? tag : td;
  }

  bool isChecked(SourceLocation L) const {
    if (L.isInvalid())
      return false;
    L = SM.getExpansionLoc(L);
    if (SM.isWrittenInBuiltinFile(L) || SM.isWrittenInCommandLineFile(L))
      return false;
    return !inSystem(L) && !inUnsafeFile(L);
  }

  // Length of the unsafe / unchecked macro name written at U, else 0.
  unsigned unsafeWord(SourceLocation U) const {
    bool bad = false;
    const char *p = SM.getCharacterData(U, &bad);
    if (bad || !p)
      return 0;
    auto word = [&](const char *w, unsigned n) {
      return !strncmp(p, w, n) && !isalnum((unsigned char)p[n]) && p[n] != '_';
    };
    if (word("unsafe", 6))
      return 6;
    if (word("unchecked", 9))
      return 9;
    auto it = PI.unsafeLen.find(U.getRawEncoding());
    return it != PI.unsafeLen.end() ? it->second : 0;
  }

  // Offset of the first character after the macro name at U that isn't
  // whitespace or a comment, looking no further than `end`.
  unsigned skipBlank(SourceLocation U, unsigned end) const {
    unsigned uo = SM.getFileOffset(U);
    const char *p = SM.getCharacterData(U);
    auto at = [&](unsigned k) { return p[k - uo]; };
    unsigned k = uo + unsafeWord(U);
    while (k < end) {
      if (isspace((unsigned char)at(k))) {
        k++;
      } else if (at(k) == '\\' && k + 1 < end && (at(k + 1) == '\n' || at(k + 1) == '\r')) {
        k += 2; // (a line continuation in a macro body)
      } else if (at(k) == '/' && k + 1 < end && at(k + 1) == '/') {
        while (k < end && at(k) != '\n')
          k++;
      } else if (at(k) == '/' && k + 1 < end && at(k + 1) == '*') {
        k += 2;
        while (k + 1 < end && !(at(k) == '*' && at(k + 1) == '/'))
          k++;
        k += 2;
      } else {
        break;
      }
    }
    return k;
  }

  // `unsafe { ... }`: the unsafe macro right before this block.
  bool unsafeBlock(SourceLocation lbrace) {
    int i = unsafeRightBefore(lbrace);
    if (i < 0)
      return false;
    unsafeUsed[i] = 1;
    return true;
  }

  // `unsafe stmt;`: the unsafe macro right before this statement of a
  // block (not a block itself: unsafeBlock), which it marks as one.
  bool unsafeStmt(SourceLocation begin) { return unsafeBlock(begin); }

  // `unsafe T f(...)`: the closest unsafe macro before the function's name
  // (in any of its declarations), with nothing in between that ends a
  // declaration or opens a block.
  bool markedUnsafe(const FunctionDecl *FD) {
    FD = FD->getCanonicalDecl();
    auto it = unsafeFnCache.find(FD);
    if (it != unsafeFnCache.end())
      return it->second;
    bool r = false;
    for (const FunctionDecl *R : FD->redecls()) {
      SourceLocation N = SM.getExpansionLoc(R->getLocation());
      if (N.isInvalid() || PI.unsafeLocs.empty())
        continue;
      unsigned no = SM.getFileOffset(N);
      int bi = markBefore(N, no);
      if (bi < 0)
        continue;
      SourceLocation best = PI.unsafeLocs[bi];
      if (!unsafeWord(best))
        continue;
      unsigned bo = SM.getFileOffset(best);
      const char *p = SM.getCharacterData(best);
      unsigned k = skipBlank(best, no);
      if (k < no && p[k - bo] == '{')
        continue; // an unsafe block
      bool clean = !fnNameBetween(best, N); // (a function macro-generated in between)
      for (unsigned j = k; j < no && clean; j++)
        if (p[j - bo] == ';' || p[j - bo] == '{' || p[j - bo] == '}')
          clean = false;
      if (clean) {
        unsafeUsed[bi] = 1;
        r = true;
        break;
      }
    }
    unsafeFnCache[FD] = r;
    return r;
  }

  lendle_id str(llvm::StringRef s) {
    auto it = strIds.find(s.str());
    if (it != strIds.end())
      return it->second;
    strStore.push_back(s.str());
    strs.push_back(strStore.back().c_str());
    return strIds[s.str()] = (lendle_id)strs.size() - 1;
  }

  lendle_list list(std::vector<lendle_id> v) {
    if (v.empty())
      return {nullptr, 0};
    lists.push_back(std::move(v));
    return {lists.back().data(), (uint32_t)lists.back().size()};
  }

  lendle_list strList(const std::vector<std::string> &v) {
    std::vector<lendle_id> r;
    for (auto &s : v)
      r.push_back(str(s));
    return list(std::move(r));
  }

  lendle_loc loc(SourceLocation L) {
    if (L.isInvalid())
      return 0;
    L = SM.getExpansionLoc(L);
    auto r = locIds.try_emplace(L.getRawEncoding(), (lendle_loc)locRaw.size());
    if (r.second)
      locRaw.push_back(L.getRawEncoding());
    return r.first->second;
  }

  lendle_id typeId(QualType T) {
    if (T.isNull())
      return -1;
    auto it = typeIds.find(T.getAsOpaquePtr());
    if (it != typeIds.end())
      return it->second;
    Ann a = readAnn(T);
    lendle_type t{};
    t.is_ptr = a.isPtr;
    t.is_array = a.isArray;
    t.fn_ptr = a.fnPtr;
    t.pointee_const = a.pointeeConst;
    t.is_void = T->isVoidType();
    if (t.is_void) {
      const Type *ty = T.getTypePtr();
      while (auto *ET = dyn_cast<ElaboratedType>(ty))
        ty = ET->getNamedType().getTypePtr();
      t.handle = isa<TypedefType>(ty);
    }
    t.unknown = a.unknown;
    t.raw_mixed = a.mixed;
    t.is_uninit = a.isUninit;
    t.is_drop = a.isDrop;
    t.is_clear = a.isClear;
    t.when = (uint8_t)a.when;
    t.kind = (uint8_t)a.kind;
    t.inner_kind = (uint8_t)a.innerKind;
    t.lt = a.lt.empty() ? -1 : str(a.lt);
    t.lt2 = a.lt2.empty() ? -1 : str(a.lt2);
    t.args = strList(a.args);
    t.rec = -1;
    t.pointee = -1;
    if (auto *CAT = dyn_cast<ConstantArrayType>(T.getCanonicalType().getTypePtr()))
      t.count = (uint32_t)std::min<uint64_t>(CAT->getSize().getZExtValue(), UINT32_MAX);
    lendle_id id = (lendle_id)types.size();
    types.push_back(t);
    typeIds[T.getAsOpaquePtr()] = id;
    lendle_id rec = a.rec ? recId(a.rec) : -1;
    lendle_id pe = typeId(pointeeOf(T));
    types[id].rec = rec;
    types[id].pointee = pe;
    return id;
  }

  lendle_id recId(const RecordDecl *RD) {
    RD = cast<RecordDecl>(RD->getCanonicalDecl());
    auto it = recIds.find(RD);
    if (it != recIds.end())
      return it->second;
    lendle_id id = (lendle_id)records.size();
    records.push_back(lendle_record{});
    recIds[RD] = id;
    const RecordDecl *Def = RD->getDefinition();
    lendle_record r{};
    r.name = str(RD->getName());
    r.lts = strList(declLifetimes(RD));
    r.has_def = Def != nullptr;
    r.is_union = Def && Def->isUnion();
    std::vector<lendle_id> fs;
    if (Def)
      for (const FieldDecl *F : Def->fields())
        if (!F->isUnnamedBitField()) // (no initializer goes to one, h81)
          fs.push_back(fieldId(F));
    r.fields = list(std::move(fs));
    // slice(ptr, len): the struct's pointer and length fields
    r.slice_ptr = r.slice_len = -1;
    r.slice_bad = -1;
    if (const AnnotateAttr *A = declAnnotation(RD, "lendle.slice")) {
      std::string arg;
      if (A->args_size())
        if (auto *SL = dyn_cast<StringLiteral>((*A->args_begin())->IgnoreParenImpCasts()))
          arg = SL->getString().str();
      auto names = splitList(arg);
      auto field = [&](const std::string &nm) -> const FieldDecl * {
        if (Def)
          for (const FieldDecl *F : Def->fields())
            if (F->getName() == nm)
              return F;
        return nullptr;
      };
      if (names.size() != 2) {
        r.slice_err = LENDLE_SLICE_ARGS;
      } else if (!field(names[0]) || !field(names[1])) {
        r.slice_err = LENDLE_SLICE_NOFIELD;
        r.slice_bad = str(field(names[0]) ? names[1] : names[0]);
      } else {
        QualType PT = field(names[0])->getType().getCanonicalType();
        QualType LT = field(names[1])->getType().getCanonicalType();
        // the elements: a data pointer, or an array the struct holds (a
        // fixed-size buffer, a flexible array member) of which the first
        // len are in use
        bool arr = PT->isConstantArrayType() || PT->isIncompleteArrayType();
        if (!arr && (!PT->isPointerType() || PT->isFunctionPointerType()))
          r.slice_err = LENDLE_SLICE_NOTPTR;
        else if (!LT->isIntegerType())
          r.slice_err = LENDLE_SLICE_NOTINT;
        else {
          r.slice_ptr = fieldId(field(names[0]));
          r.slice_len = fieldId(field(names[1]));
        }
      }
    }
    records[id] = r;
    return id;
  }

  lendle_id fieldId(const FieldDecl *F) {
    auto it = fieldIds.find(F);
    if (it != fieldIds.end())
      return it->second;
    lendle_id id = (lendle_id)fields.size();
    fields.push_back(lendle_field{});
    fieldIds[F] = id;
    lendle_field f{};
    f.name = str(F->getName());
    f.loc = loc(F->getLocation());
    f.rec = recId(F->getParent());
    f.type = typeId(F->getType());
    fields[id] = f;
    return id;
  }

  // The result type as this declaration writes it. In C, clang gives a
  // redeclaration the type merged with the earlier declarations'
  // (Sema::MergeFunctionDecl), which drops the sugar that carries
  // annotations on the result; the TypeSourceInfo keeps what was written.
  // (Parameters keep their own declarations' types.)
  static QualType writtenResult(const FunctionDecl *FD) {
    if (const TypeSourceInfo *TSI = FD->getTypeSourceInfo())
      if (const auto *FT = TSI->getType()->getAs<FunctionType>())
        return FT->getReturnType();
    return FD->getReturnType();
  }

  static bool annotatedAt(QualType T) {
    Ann a = readAnn(T);
    // (a struct with lifetime parameters named plainly isn't annotated: its
    // '_'s are elision, so a header's LT(ent, a) binds a definition that
    // says ent)
    return a.kind != PK::None || (!a.args.empty() && !a.argsElided) || a.isUninit || a.isDrop ||
           a.isClear || a.when;
  }

  // T or the pointer it points to carries an annotation (T *own *out has
  // one only on the pointer *out).
  static bool annotatedDeep(QualType T) {
    if (T.isNull())
      return false;
    if (annotatedAt(T))
      return true;
    if (const auto *PT = T->getAs<PointerType>())
      return annotatedAt(PT->getPointeeType());
    return false;
  }

  static bool sigHasAnn(const FunctionDecl *FD) {
    if (annotatedAt(writtenResult(FD)))
      return true;
    for (auto *P : FD->parameters())
      if (annotatedAt(P->getType()))
        return true;
    return false;
  }

  // The signature as the declaration FD sees it: the definition's
  // annotations if it has any, else the first annotated redeclaration in
  // the source (one outside system headers before one inside), else the
  // first declaration. So `char *ref(static) getenv(const char *);` after
  // <stdlib.h> is what calls to getenv are checked against.
  const FunctionDecl *bestDecl(const FunctionDecl *FD) {
    const FunctionDecl *key = FD->getCanonicalDecl();
    auto it = bestCache.find(key);
    if (it != bestCache.end())
      return it->second;
    const FunctionDecl *best = bestDeclUncached(FD);
    bestCache[key] = best;
    return best;
  }
  const FunctionDecl *bestDeclUncached(const FunctionDecl *FD) {
    const FunctionDecl *best = FD;
    const FunctionDecl *Def = FD->getDefinition();
    if (Def && sigHasAnn(Def)) {
      best = Def;
    } else {
      const FunctionDecl *pick = nullptr;
      for (const FunctionDecl *R : FD->redecls()) {
        if (!sigHasAnn(R))
          continue;
        bool rs = inSystem(R->getLocation());
        if (!pick) {
          pick = R;
          continue;
        }
        bool ps = inSystem(pick->getLocation());
        if ((ps && !rs) || (ps == rs && SM.isBeforeInTranslationUnit(R->getLocation(),
                                                                    pick->getLocation())))
          pick = R;
      }
      if (pick)
        best = pick;
    }
    return best;
  }

  // The function's contract is one signature for the declaration and its
  // redeclarations, used both for calls and for checking the definition's
  // body (see docs/core.md). Each slot (a parameter, or the result when i
  // is -1) comes from the definition if it annotates that slot, else from
  // the first redeclaration that does (outside system headers first), else
  // from bestDecl. So a header that says `T *uninit p` binds a definition
  // that says `T *p`.
  QualType slotType(const FunctionDecl *FD, int i) {
    const FunctionDecl *R = slotDecl(FD, i);
    if (i < 0)
      return writtenResult(R);
    return (unsigned)i < R->getNumParams() ? R->getParamDecl(i)->getType() : QualType();
  }
  // The declaration slot i's annotations come from.
  const FunctionDecl *slotDecl(const FunctionDecl *FD, int i) {
    auto key = std::make_pair(FD->getCanonicalDecl(), i);
    auto it = slotCache.find(key);
    if (it != slotCache.end())
      return it->second;
    const FunctionDecl *R = slotDeclUncached(FD, i);
    slotCache[key] = R;
    return R;
  }
  const FunctionDecl *slotDeclUncached(const FunctionDecl *FD, int i) {
    auto at = [&](const FunctionDecl *R) -> QualType {
      if (i < 0)
        return writtenResult(R);
      return (unsigned)i < R->getNumParams() ? R->getParamDecl(i)->getType() : QualType();
    };
    const FunctionDecl *Def = FD->getDefinition();
    if (Def && annotatedDeep(at(Def)))
      return Def;
    const FunctionDecl *pick = nullptr;
    for (const FunctionDecl *R : FD->redecls()) {
      if (!annotatedDeep(at(R)))
        continue;
      if (!pick) {
        pick = R;
        continue;
      }
      bool rs = inSystem(R->getLocation()), ps = inSystem(pick->getLocation());
      if ((ps && !rs) ||
          (ps == rs && SM.isBeforeInTranslationUnit(R->getLocation(), pick->getLocation())))
        pick = R;
    }
    return pick ? pick : bestDecl(FD);
  }
  // The parameter names a lifetime in slot i may name (ref(bk)): those of
  // the declaration the slot comes from, -1 for one that is also a
  // declared lifetime (lifetimes(...) wins).
  lendle_list slotNames(const FunctionDecl *FD, int i) {
    const FunctionDecl *R = slotDecl(FD, i);
    lendle_list lts = fnLifetimes(FD);
    std::vector<lendle_id> v;
    for (unsigned k = 0; k < R->getNumParams(); k++) {
      std::string nm = R->getParamDecl(k)->getNameAsString();
      lendle_id id = nm.empty() ? -1 : str(nm);
      for (uint32_t j = 0; j < lts.n && id >= 0; j++)
        if (lts.v[j] == id)
          id = -1;
      v.push_back(id);
    }
    return list(std::move(v));
  }

  // ok_if / ok_unless and the allocator attributes written on R itself.
  struct DeclAttrs {
    uint8_t ok_rel = LENDLE_REL_NONE;
    int64_t ok_k = 0;
    uint8_t alloc = LENDLE_ALLOC_NONE;
    int bad_arg = 0; // an ok_if (1) / ok_unless (2) whose argument can't be evaluated
  };
  DeclAttrs ownAttrs(const FunctionDecl *R) {
    DeclAttrs d;
    for (auto *A : R->specific_attrs<AnnotateAttr>()) {
      llvm::StringRef nm = A->getAnnotation();
      if ((nm == "lendle.ok_if" || nm == "lendle.ok_unless") && A->args_size()) {
        const Expr *K = *A->args_begin();
        // clang keeps the argument as a ConstantExpr: NULL is (void *)0
        // inside one, which isNullPointerConstant doesn't look through (h70)
        const Expr *KS = K->IgnoreParens();
        if (auto *CE = dyn_cast<ConstantExpr>(KS))
          KS = CE->getSubExpr()->IgnoreParens();
        int64_t k = 0;
        Expr::EvalResult ER;
        if (K->EvaluateAsInt(ER, C))
          k = ER.Val.getInt().getExtValue();
        else if (!KS->isNullPointerConstant(C, Expr::NPC_ValueDependentIsNotNull) &&
                 !K->isNullPointerConstant(C, Expr::NPC_ValueDependentIsNotNull)) {
          // fail closed: a status lendle can't read is an error, not none
          d.bad_arg = nm == "lendle.ok_if" ? 1 : 2;
          continue;
        }
        d.ok_rel = nm == "lendle.ok_if" ? LENDLE_REL_EQ : LENDLE_REL_NE;
        d.ok_k = k;
        // a bool result: true is anything but 0
        if (writtenResult(R)->isBooleanType() && k != 0) {
          d.ok_rel = d.ok_rel == LENDLE_REL_EQ ? LENDLE_REL_NE : LENDLE_REL_EQ;
          d.ok_k = 0;
        }
      } else if (nm == "lendle.alloc_like")
        d.alloc = LENDLE_ALLOC_ALLOC;
      else if (nm == "lendle.zalloc_like")
        d.alloc = LENDLE_ALLOC_ZALLOC;
      else if (nm == "lendle.realloc_like")
        d.alloc = LENDLE_ALLOC_REALLOC;
      else if (nm == "lendle.dealloc_like")
        d.alloc = LENDLE_ALLOC_DEALLOC;
    }
    return d;
  }
  // The contract's: each attribute from the first declaration in the
  // source that writes it (the header's prototype, usually); a later one
  // that says otherwise is an error (contractMismatch).
  llvm::DenseMap<const FunctionDecl *, DeclAttrs> contractCache;
  DeclAttrs contractAttrs(const FunctionDecl *FD) {
    const FunctionDecl *key = FD->getCanonicalDecl();
    auto it = contractCache.find(key);
    if (it != contractCache.end())
      return it->second;
    DeclAttrs c = contractAttrsUncached(FD);
    contractCache[key] = c;
    return c;
  }
  DeclAttrs contractAttrsUncached(const FunctionDecl *FD) {
    std::vector<const FunctionDecl *> rs(FD->redecls_begin(), FD->redecls_end());
    std::sort(rs.begin(), rs.end(), [&](const FunctionDecl *a, const FunctionDecl *b) {
      return SM.isBeforeInTranslationUnit(a->getLocation(), b->getLocation());
    });
    DeclAttrs c;
    bool okSet = false, allocSet = false;
    for (const FunctionDecl *R : rs) {
      DeclAttrs d = ownAttrs(R);
      if (!okSet && d.ok_rel != LENDLE_REL_NONE) {
        c.ok_rel = d.ok_rel;
        c.ok_k = d.ok_k;
        okSet = true;
      }
      if (!allocSet && d.alloc != LENDLE_ALLOC_NONE) {
        c.alloc = d.alloc;
        allocSet = true;
      }
    }
    return c;
  }
  bool contractMismatch(const FunctionDecl *R) {
    DeclAttrs d = ownAttrs(R), c = contractAttrs(R);
    return (d.ok_rel != LENDLE_REL_NONE && (d.ok_rel != c.ok_rel || d.ok_k != c.ok_k)) ||
           (d.alloc != LENDLE_ALLOC_NONE && d.alloc != c.alloc);
  }

  lendle_id sigId(const FunctionDecl *FD) {
    // (one signature for a function and all its redeclarations: each part
    // of it is merged from all of them)
    FD = FD->getCanonicalDecl();
    auto it = sigIds.find(FD);
    if (it != sigIds.end())
      return it->second;
    const FunctionDecl *best = bestDecl(FD);
    lendle_sig s{};
    s.name = str(FD->getNameAsString());
    s.annotated = sigHasAnn(best);
    s.system_first = inSystem(FD->getFirstDecl()->getLocation());
    s.variadic = FD->isVariadic();
    for (const FunctionDecl *R : FD->redecls())
      for (const auto *FA : R->specific_attrs<FormatAttr>()) {
        llvm::StringRef k = FA->getType()->getName();
        if (k.contains("printf") || k == "NSString" || k == "strftime" || k == "strfmon")
          s.format = LENDLE_FMT_PRINTF;
        else if (k.contains("scanf"))
          s.format = LENDLE_FMT_SCANF;
      }
    s.mark = hasDeclAnnotation(FD, "lendle.region_mark");
    s.release = hasDeclAnnotation(FD, "lendle.region_release");
    s.system = inSystem(best->getLocation());
    // an unannotated redeclaration of a libc function (a project header
    // may redeclare strcpy to mark it deprecated) changes nothing: it is
    // still the system function, whichever declaration comes first
    // (such a header may come before the system headers)
    if (!s.annotated && !s.system)
      for (const FunctionDecl *R : FD->redecls())
        if (inSystem(R->getLocation())) {
          s.system = true;
          break;
        }
    s.unsafe_file = inUnsafeFile(best->getLocation());
    s.unsafe_fn = markedUnsafe(FD);
    s.libc = libcName(FD->getName());
    for (const FunctionDecl *R : FD->redecls())
      if (inBorrowsFile(R->getLocation()))
        s.lends = true;
    s.is_main = FD->isMain();
    s.ret = typeId(slotType(FD, -1));
    DeclAttrs ca = contractAttrs(FD);
    s.ok_rel = ca.ok_rel;
    s.ok_k = ca.ok_k;
    s.alloc = ca.alloc;
    std::vector<lendle_id> ps;
    for (unsigned i = 0; i < best->getNumParams(); i++)
      ps.push_back(typeId(slotType(FD, (int)i)));
    s.params = list(std::move(ps));
    nameLists.emplace_back();
    for (unsigned i = 0; i <= best->getNumParams(); i++)
      nameLists.back().push_back(slotNames(FD, i < best->getNumParams() ? (int)i : -1));
    s.pnames.v = nameLists.back().data();
    s.pnames.n = nameLists.back().size();
    lendle_id id = (lendle_id)sigs.size();
    sigs.push_back(s);
    sigIds[FD] = id;
    return id;
  }

  // The signature of a call through a function pointer: the pointer
  // type's parameter and result types, with their annotations (written on
  // the pointer's declaration, a typedef or a struct field). Unannotated
  // pointers take the defaults, as in a checked declaration, unless the
  // type comes from a system header.
  llvm::DenseMap<void *, lendle_id> fnTypeSigIds;
  lendle_id fnTypeSigId(QualType T) {
    if (T.isNull())
      return -1;
    auto it = fnTypeSigIds.find(T.getAsOpaquePtr());
    if (it != fnTypeSigIds.end())
      return it->second;
    bool system = false, sawPtr = false, lends = false;
    const FunctionProtoType *FPT = nullptr;
    QualType Q = T;
    while (!Q.isNull() && !FPT) {
      const Type *ty = Q.getTypePtr();
      if (auto *TT = dyn_cast<TypedefType>(ty)) {
        if (inSystem(TT->getDecl()->getLocation()))
          system = true;
        if (inBorrowsFile(TT->getDecl()->getLocation()))
          lends = true;
        Q = TT->getDecl()->getUnderlyingType();
      } else if (auto *AT = dyn_cast<AttributedType>(ty)) {
        Q = AT->getModifiedType();
      } else if (auto *PT = dyn_cast<ParenType>(ty)) {
        Q = PT->getInnerType();
      } else if (auto *ET = dyn_cast<ElaboratedType>(ty)) {
        Q = ET->getNamedType();
      } else if (auto *MQ = dyn_cast<MacroQualifiedType>(ty)) {
        Q = MQ->getUnderlyingType();
      } else if (auto *AdT = dyn_cast<AdjustedType>(ty)) {
        // a function-typed parameter: the pointer it decays to
        Q = AdT->getAdjustedType();
      } else if (auto *TO = dyn_cast<TypeOfType>(ty)) {
        Q = TO->getUnmodifiedType();
      } else if (auto *TE = dyn_cast<TypeOfExprType>(ty)) {
        Q = TE->getUnderlyingExpr()->getType();
      } else if (auto *DT = dyn_cast<DeducedType>(ty)) {
        if (DT->getDeducedType().isNull())
          break;
        Q = DT->getDeducedType();
      } else if (auto *AtT = dyn_cast<AtomicType>(ty)) {
        Q = AtT->getValueType();
      } else if (auto *PT = dyn_cast<PointerType>(ty)) {
        if (sawPtr)
          break;
        sawPtr = true;
        Q = PT->getPointeeType();
      } else if (auto *F = dyn_cast<FunctionProtoType>(ty)) {
        FPT = F;
      } else {
        break;
      }
    }
    lendle_id id = -1;
    if (FPT) {
      lendle_sig s{};
      s.name = str("function pointer");
      bool ann = false;
      auto annotated = [](QualType X) {
        Ann a = readAnn(X);
        return a.kind != PK::None || !a.args.empty();
      };
      ann = annotated(FPT->getReturnType());
      std::vector<lendle_id> ps;
      for (QualType P : FPT->getParamTypes()) {
        ps.push_back(typeId(P));
        ann = ann || annotated(P);
      }
      s.annotated = ann;
      s.variadic = FPT->isVariadic();
      s.system = system;
      s.lends = lends;
      s.ret = typeId(FPT->getReturnType());
      s.params = list(std::move(ps));
      id = (lendle_id)sigs.size();
      sigs.push_back(s);
    }
    fnTypeSigIds[T.getAsOpaquePtr()] = id;
    return id;
  }

  // The ranges by file, sorted and merged: (file, start, end).
  using Spans = std::vector<std::tuple<unsigned, unsigned, unsigned>>;
  Spans spans(const std::vector<std::pair<SourceLocation, SourceLocation>> &rs) const {
    Spans v;
    for (auto &r : rs)
      if (SM.getFileID(r.first) == SM.getFileID(r.second))
        v.push_back({SM.getFileID(r.first).getHashValue(), SM.getFileOffset(r.first),
                     SM.getFileOffset(r.second)});
    std::sort(v.begin(), v.end());
    Spans m;
    for (auto &t : v) {
      if (!m.empty() && std::get<0>(m.back()) == std::get<0>(t) &&
          std::get<1>(t) <= std::get<2>(m.back())) {
        std::get<2>(m.back()) = std::max(std::get<2>(m.back()), std::get<2>(t));
        continue;
      }
      m.push_back(t);
    }
    return m;
  }
  static bool inSpans(const Spans &m, unsigned f, unsigned o) {
    auto it = std::upper_bound(m.begin(), m.end(), std::make_tuple(f, o, ~0u));
    if (it == m.begin())
      return false;
    --it;
    return std::get<0>(*it) == f && o >= std::get<1>(*it) && o <= std::get<2>(*it);
  }

  void finish() {
    locUnchecked.assign(locRaw.size(), 0);
    if (!uncheckedRanges.empty() || !unsafeStmtRanges.empty()) {
      Spans full = spans(uncheckedRanges), part = spans(unsafeStmtRanges);
      for (size_t i = 1; i < locRaw.size(); i++) {
        SourceLocation L = SM.getExpansionLoc(SourceLocation::getFromRawEncoding(locRaw[i]));
        unsigned f = SM.getFileID(L).getHashValue(), o = SM.getFileOffset(L);
        locUnchecked[i] = inSpans(full, f, o) ? 1 : inSpans(part, f, o) ? 2 : 0;
      }
    }
    tu.strs.v = strs.data();
    tu.strs.n = strs.size();
    tu.types.v = types.data();
    tu.types.n = types.size();
    tu.records.v = records.data();
    tu.records.n = records.size();
    tu.fields.v = fields.data();
    tu.fields.n = fields.size();
    tu.sigs.v = sigs.data();
    tu.sigs.n = sigs.size();
    tu.decls.v = decls.data();
    tu.decls.n = decls.size();
    tu.fns.v = fns.data();
    tu.fns.n = fns.size();
    tu.loc_unchecked.v = locUnchecked.data();
    tu.loc_unchecked.n = locRaw.size();
    tu.fnconv.v = fnconv.data();
    tu.fnconv.n = fnconv.size();
  }
};

// Lowers one function body.
// An integer constant as an int64_t, saturating (a huge unsigned index
// stays huge: getExtValue would assert).
static int64_t clampInt(const llvm::APSInt &v) {
  if (v.isSigned()) {
    if (v.getSignificantBits() > 64)
      return v.isNegative() ? INT64_MIN : INT64_MAX;
    return v.getExtValue();
  }
  if (v.getActiveBits() > 63)
    return INT64_MAX;
  return (int64_t)v.getZExtValue();
}

class FnLowerer {
  TUBuilder &T;
  ASTContext &C;
  const FunctionDecl *FD;
  std::unique_ptr<CFG> cfg;
  std::unique_ptr<ParentMap> PM;
  llvm::DenseMap<const VarDecl *, lendle_id> varIds;
  std::vector<lendle_var> vars;
  llvm::DenseMap<const Stmt *, lendle_id> nodeIds;
  std::vector<lendle_node> nodes;
  // counting loops (findCountingLoops): an index or offset expression's
  // smallest and largest value
  llvm::DenseMap<const Expr *, std::pair<int64_t, int64_t>> loopRange;

public:
  FnLowerer(TUBuilder &T, const FunctionDecl *FD) : T(T), C(T.C), FD(FD) {}

  // Builds the CFG and lowers it; false if clang couldn't build a CFG.
  bool run(double &cfgTime) {
    auto t0 = Clock::now();
    CFG::BuildOptions BO;
    BO.AddLifetime = true;
    BO.AddScopes = false;
    BO.setAllAlwaysAdd();
    cfg = CFG::buildCFG(FD, FD->getBody(), &C, BO);
    if (!cfg)
      return false;
    PM = std::make_unique<ParentMap>(FD->getBody());
    cfgTime += since(t0);
    collectVars();
    if (T.boundsAt(FD->getBody()->getBeginLoc()))
      findCountingLoops();
    lower();
    return true;
  }

private:
  // ---------------------------------------------------------------------
  // Counting loops, for bounds (docs/core.md, "Slice types and bounds"):
  //
  //   for (i = k; i < n; i++) body
  //
  // with k >= 0 and n integer constants (also i <= n, n > i, n >= i; ++i,
  // i += 1; `int i = k` declared there), i a local integer variable that
  // isn't volatile, whose address is never taken in the function, and
  // that can't wrap (n fits its type), the body writing neither i nor
  // anything a jump could land on from outside (a label, a case of a
  // switch around the loop) and holding no asm. In the body i is then
  // between k and n - 1: an index or offset (p[e], p + e, e + p, p - e)
  // whose e is i, i + c or i - c (c a constant; i + c can't overflow
  // its type) gets that range in loopRange. The core compares it with
  // the size of the array p decays from. Anything else is no counting
  // loop and stays an error.

  static const VarDecl *refTo(const Expr *E) {
    if (auto *DRE = dyn_cast<DeclRefExpr>(E->IgnoreParenImpCasts()))
      return dyn_cast<VarDecl>(DRE->getDecl());
    return nullptr;
  }

  bool intConst(const Expr *E, int64_t &v) const {
    Expr::EvalResult R;
    if (E->isValueDependent() || !E->EvaluateAsInt(R, C))
      return false;
    v = clampInt(R.Val.getInt());
    return true;
  }

  // The largest value of integer type Ty (saturated).
  int64_t intMax(QualType Ty) const {
    unsigned w = C.getIntWidth(Ty);
    unsigned bits = Ty->isSignedIntegerType() ? w - 1 : w;
    return bits >= 63 ? INT64_MAX : (int64_t)((uint64_t(1) << bits) - 1);
  }

  // Something in S that keeps a loop over V from counting: a write to V
  // (or its address), a label or a case a jump from outside could land
  // on, asm.
  static bool spoils(const Stmt *S, const VarDecl *V, bool inSwitch) {
    if (!S)
      return false;
    if (isa<LabelStmt>(S) || isa<AsmStmt>(S) || (isa<SwitchCase>(S) && !inSwitch))
      return true;
    if (auto *BO = dyn_cast<BinaryOperator>(S))
      if (BO->isAssignmentOp() && refTo(BO->getLHS()) == V)
        return true;
    if (auto *UO = dyn_cast<UnaryOperator>(S))
      if ((UO->isIncrementDecrementOp() || UO->getOpcode() == UO_AddrOf) &&
          refTo(UO->getSubExpr()) == V)
        return true;
    bool sw = inSwitch || isa<SwitchStmt>(S);
    for (const Stmt *K : S->children())
      if (spoils(K, V, sw))
        return true;
    return false;
  }

  void findCountingLoops() {
    struct W : RecursiveASTVisitor<W> {
      FnLowerer *L;
      bool VisitForStmt(ForStmt *S) {
        L->countingLoop(S);
        return true;
      }
    } w;
    w.L = this;
    w.TraverseStmt(FD->getBody());
  }

  void countingLoop(const ForStmt *S) {
    const auto *Cond = S->getCond() ? dyn_cast<BinaryOperator>(S->getCond()->IgnoreParens()) : nullptr;
    if (!Cond || !S->getInit() || !S->getInc() || !S->getBody())
      return;
    // the test: i < n, i <= n, n > i, n >= i
    const Expr *VE, *NE;
    bool incl;
    switch (Cond->getOpcode()) {
    case BO_LT: VE = Cond->getLHS(); NE = Cond->getRHS(); incl = false; break;
    case BO_LE: VE = Cond->getLHS(); NE = Cond->getRHS(); incl = true; break;
    case BO_GT: VE = Cond->getRHS(); NE = Cond->getLHS(); incl = false; break;
    case BO_GE: VE = Cond->getRHS(); NE = Cond->getLHS(); incl = true; break;
    default: return;
    }
    const VarDecl *V = refTo(VE);
    if (!V || !V->hasLocalStorage() || V->hasAttr<BlocksAttr>())
      return;
    QualType VT = V->getType();
    if (!VT->isIntegerType() || VT->isBooleanType() || VT->isEnumeralType() ||
        VT.isVolatileQualified())
      return;
    auto vit = varIds.find(V);
    if (vit == varIds.end() || vars[vit->second].addr_taken)
      return;
    // n, past the last value (n + 1 for <=); i++ can't wrap below it
    int64_t n;
    if (!intConst(NE, n) || (incl && n == INT64_MAX))
      return;
    if (incl)
      n++;
    if (n > intMax(VT))
      return;
    // the start: int i = k, or i = k (among comma-separated expressions)
    int64_t k = -1;
    const Stmt *Init = S->getInit();
    if (auto *DS = dyn_cast<DeclStmt>(Init)) {
      for (const Decl *D : DS->decls())
        if (D == V && V->getInit() && !intConst(V->getInit(), k))
          return;
      if (spoils(DS, V, false))
        return;
    } else if (auto *IE = dyn_cast<Expr>(Init)) {
      std::vector<const Expr *> parts{IE->IgnoreParens()};
      for (size_t j = 0; j < parts.size(); j++)
        if (auto *BO = dyn_cast<BinaryOperator>(parts[j]); BO && BO->getOpcode() == BO_Comma) {
          parts[j] = BO->getLHS()->IgnoreParens();
          parts.insert(parts.begin() + j + 1, BO->getRHS()->IgnoreParens());
          j--;
        }
      int sets = 0;
      for (const Expr *P : parts) {
        auto *BO = dyn_cast<BinaryOperator>(P);
        if (BO && BO->getOpcode() == BO_Assign && refTo(BO->getLHS()) == V) {
          if (sets++ || !intConst(BO->getRHS(), k) || spoils(BO->getRHS(), V, false))
            return;
        } else if (spoils(P, V, false)) {
          return;
        }
      }
    }
    if (k < 0)
      return;
    // the step: i++, ++i, i += 1
    const Expr *Inc = S->getInc()->IgnoreParens();
    bool step = false;
    if (auto *UO = dyn_cast<UnaryOperator>(Inc))
      step = UO->isIncrementOp() && refTo(UO->getSubExpr()) == V;
    else if (auto *CA = dyn_cast<CompoundAssignOperator>(Inc)) {
      int64_t one;
      step = CA->getOpcode() == BO_AddAssign && refTo(CA->getLHS()) == V &&
             intConst(CA->getRHS(), one) && one == 1;
    }
    if (!step || spoils(S->getBody(), V, false))
      return;
    // i is between k and n - 1 in the body: so is each index or offset
    // that is i, i + c, c + i or i - c
    int64_t lo = k, hi = n - 1;
    auto mark = [&](const Expr *E) {
      const Expr *X = E->IgnoreParenImpCasts();
      int64_t c = 0, a, b;
      if (refTo(X) != V) {
        auto *B = dyn_cast<BinaryOperator>(X);
        if (!B || (B->getOpcode() != BO_Add && B->getOpcode() != BO_Sub) ||
            !B->getType()->isIntegerType())
          return;
        if (refTo(B->getLHS()) == V && intConst(B->getRHS(), c))
          c = B->getOpcode() == BO_Add ? c : (c == INT64_MIN ? INT64_MAX : -c);
        else if (B->getOpcode() == BO_Add && refTo(B->getRHS()) == V && intConst(B->getLHS(), c))
          ;
        else
          return;
      }
      if (__builtin_add_overflow(lo, c, &a) || __builtin_add_overflow(hi, c, &b) ||
          a == INT64_MIN || b > intMax(X->getType()))
        return;
      loopRange[E] = {a, b};
    };
    std::function<void(const Stmt *)> walk = [&](const Stmt *X) {
      if (!X)
        return;
      if (auto *AS = dyn_cast<ArraySubscriptExpr>(X)) {
        mark(AS->getIdx());
      } else if (auto *BO = dyn_cast<BinaryOperator>(X)) {
        if ((BO->getOpcode() == BO_Add || BO->getOpcode() == BO_Sub) &&
            BO->getType()->isPointerType()) {
          if (BO->getRHS()->getType()->isIntegerType())
            mark(BO->getRHS());
          else if (BO->getOpcode() == BO_Add && BO->getLHS()->getType()->isIntegerType())
            mark(BO->getLHS());
        }
      }
      for (const Stmt *K : X->children())
        walk(K);
    };
    walk(S->getBody());
  }

  // Variables are numbered in VarDecl address order: the original checker
  // iterated std::set<const VarDecl *>, and that order decides which
  // variable a diagnostic names when several hold the same loan.
  void collectVars() {
    struct V : RecursiveASTVisitor<V> {
      std::vector<const VarDecl *> *out;
      bool VisitVarDecl(VarDecl *D) {
        out->push_back(D);
        return true;
      }
      bool VisitDeclRefExpr(DeclRefExpr *E) {
        if (auto *VD = dyn_cast<VarDecl>(E->getDecl()))
          out->push_back(VD);
        return true;
      }
      std::set<const VarDecl *> *taken;
      bool VisitUnaryOperator(UnaryOperator *U) {
        if (U->getOpcode() == UO_AddrOf)
          if (auto *DRE = dyn_cast<DeclRefExpr>(U->getSubExpr()->IgnoreParenImpCasts()))
            if (auto *VD = dyn_cast<VarDecl>(DRE->getDecl()))
              taken->insert(VD);
        return true;
      }
    } vis;
    std::vector<const VarDecl *> all;
    std::set<const VarDecl *> taken;
    vis.out = &all;
    vis.taken = &taken;
    for (auto *P : FD->parameters())
      all.push_back(P);
    vis.TraverseStmt(FD->getBody());
    for (const CFGBlock *B : *cfg)
      for (const CFGElement &El : *B)
        if (auto LE = El.getAs<CFGLifetimeEnds>())
          all.push_back(LE->getVarDecl());
    std::sort(all.begin(), all.end());
    all.erase(std::unique(all.begin(), all.end()), all.end());
    for (const VarDecl *VD : all)
      addVar(VD);
    for (const VarDecl *VD : taken)
      vars[addVar(VD)].addr_taken = true;
  }

  lendle_id addVar(const VarDecl *VD) {
    auto it = varIds.find(VD);
    if (it != varIds.end())
      return it->second;
    lendle_var v{};
    v.name = T.str(VD->getName());
    v.type = T.typeId(VD->getType());
    v.loc = T.loc(VD->getLocation());
    v.param = -1;
    for (unsigned i = 0; i < FD->getNumParams(); i++)
      if (FD->getParamDecl(i) == VD) {
        v.param = (lendle_id)i;
        // the body sees its parameters as the contract says (a header's
        // annotations bind an unannotated definition)
        v.type = T.typeId(T.slotType(FD, (int)i));
      }
    v.local = VD->hasLocalStorage();
    lendle_id id = (lendle_id)vars.size();
    vars.push_back(v);
    varIds[VD] = id;
    return id;
  }

  // The variable standing for a compound literal (after every VarDecl, so
  // the numbering of real variables doesn't change).
  lendle_id addTempVar(const CompoundLiteralExpr *CL) {
    lendle_var v{};
    v.name = T.str("compound literal");
    v.type = T.typeId(CL->getType());
    v.loc = T.loc(CL->getBeginLoc());
    v.param = -1;
    v.local = true;
    lendle_id id = (lendle_id)vars.size();
    vars.push_back(v);
    return id;
  }

  // The variable standing for the memory an alloca call returns (it lives
  // until the function returns).
  lendle_id addFrameVar(const CallExpr *CE) {
    lendle_var v{};
    v.name = T.str("alloca memory");
    v.type = T.typeId(C.getIncompleteArrayType(C.CharTy, ArraySizeModifier::Normal, 0));
    v.loc = T.loc(CE->getBeginLoc());
    v.param = -1;
    v.local = true;
    lendle_id id = (lendle_id)vars.size();
    vars.push_back(v);
    return id;
  }

  lendle_id sigOf(const FunctionDecl *F) { return T.sigId(F->getFirstDecl()); }

  static uint8_t castKind(CastKind k) {
    switch (k) {
    case CK_LValueToRValue: return LENDLE_C_LTOR;
    case CK_ArrayToPointerDecay: return LENDLE_C_DECAY;
    case CK_NullToPointer: return LENDLE_C_NULL;
    case CK_FunctionToPointerDecay: return LENDLE_C_FUNC;
    case CK_NoOp:
    // (reading or writing an _Atomic object: the value it holds)
    case CK_AtomicToNonAtomic:
    case CK_NonAtomicToAtomic: return LENDLE_C_NOOP;
    case CK_LValueBitCast: return LENDLE_C_LBITCAST;
    case CK_BitCast: return LENDLE_C_BITCAST;
    case CK_PointerToIntegral: return LENDLE_C_PTRTOINT;
    case CK_PointerToBoolean: return LENDLE_C_PTRTOBOOL;
    default: return LENDLE_C_OTHER;
    }
  }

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

  // The call this value is an argument of (through casts and parens).
  lendle_id freeSig(const Expr *E) {
    const Stmt *P = PM->getParent(E);
    while (P && (isa<ImplicitCastExpr>(P) || isa<ParenExpr>(P) ||
                 isa<CStyleCastExpr>(P)))
      P = PM->getParent(P);
    if (auto *CE = dyn_cast_or_null<CallExpr>(P))
      if (auto *F = CE->getDirectCallee())
        return sigOf(F);
    return -1;
  }

  bool discarded(const Expr *CE, int depth = 0) {
    const Stmt *P = PM->getParentIgnoreParenImpCasts(const_cast<Expr *>(CE));
    while (P && isa<CStyleCastExpr>(P))
      P = PM->getParentIgnoreParenImpCasts(const_cast<Stmt *>(P));
    // the left of a comma is thrown away, and so is the right of one
    // whose value is; `!f()` keeps only whether it was null (h83)
    if (auto *BO = dyn_cast_or_null<BinaryOperator>(P); BO && BO->getOpcode() == BO_Comma) {
      if (T.SM.isBeforeInTranslationUnit(CE->getBeginLoc(), BO->getOperatorLoc()))
        return true;
      return depth < 64 && discarded(BO, depth + 1);
    }
    if (auto *UO = dyn_cast_or_null<UnaryOperator>(P); UO && UO->getOpcode() == UO_LNot)
      return true;
    return !P || isa<CompoundStmt>(P) || isa<IfStmt>(P) || isa<WhileStmt>(P) ||
           isa<ForStmt>(P) || isa<DoStmt>(P) || isa<SwitchStmt>(P) ||
           isa<CaseStmt>(P) || isa<DefaultStmt>(P) || isa<LabelStmt>(P) ||
           (isa<CastExpr>(P) && cast<CastExpr>(P)->getType()->isVoidType());
  }

  lendle_id newNode(const Stmt *S, uint8_t kind) {
    lendle_id id = (lendle_id)nodes.size();
    lendle_node n{};
    n.kind = kind;
    n.type = -1;
    n.a = n.b = n.var = n.field = n.sig = n.free_sig = -1;
    n.loc = T.loc(S->getBeginLoc());
    nodes.push_back(n);
    nodeIds[S] = id;
    return id;
  }

  lendle_id node(const Expr *E) {
    if (!E)
      return -1;
    E = E->IgnoreParens();
    auto it = nodeIds.find(E);
    if (it != nodeIds.end())
      return it->second;
    lendle_id id = newNode(E, LENDLE_N_OTHER);
    uint8_t flags = 0;
    if (E->isNullPointerConstant(C, Expr::NPC_ValueDependentIsNotNull))
      flags |= LENDLE_F_NPC;
    if (E->getType()->isIntegerType())
      flags |= LENDLE_F_INT;
    if (E->getType()->isPointerType())
      flags |= LENDLE_F_PTR;
    lendle_id type = T.typeId(E->getType());
    uint8_t kind = LENDLE_N_OTHER, op = 0, flags2 = 0;
    lendle_id a = -1, b = -1, var = -1, field = -1, sig = -1, fsig = -1;
    lendle_list lst{nullptr, 0};
    int64_t konst = 0; // LENDLE_F2_KONST: the constant index or offset
    int64_t loopLo = 0; // LENDLE_F2_LOOP: its smallest value (konst: largest)

    if (auto *DRE = dyn_cast<DeclRefExpr>(E)) {
      if (auto *VD = dyn_cast<VarDecl>(DRE->getDecl())) {
        kind = LENDLE_N_VAR;
        var = addVar(VD);
        const Stmt *P = PM->getParentIgnoreParens(const_cast<DeclRefExpr *>(DRE));
        if (auto *BO = dyn_cast_or_null<BinaryOperator>(P))
          if (BO->getOpcode() == BO_Assign && BO->getLHS()->IgnoreParens() == DRE)
            flags |= LENDLE_F_ASSIGN_LHS;
      }
    } else if (auto *ME = dyn_cast<MemberExpr>(E)) {
      kind = LENDLE_N_MEMBER;
      op = ME->isArrow();
      a = node(ME->getBase());
      if (auto *F = dyn_cast<FieldDecl>(ME->getMemberDecl()))
        field = T.fieldId(F);
    } else if (auto *UO = dyn_cast<UnaryOperator>(E)) {
      kind = LENDLE_N_UNARY;
      switch (UO->getOpcode()) {
      case UO_AddrOf: op = LENDLE_U_ADDR; break;
      case UO_Deref: op = LENDLE_U_DEREF; break;
      case UO_PreInc: case UO_PreDec: case UO_PostInc: case UO_PostDec:
        op = LENDLE_U_INCDEC; break;
      default: op = LENDLE_U_OTHER;
      }
      a = node(UO->getSubExpr());
    } else if (auto *AS = dyn_cast<ArraySubscriptExpr>(E)) {
      kind = LENDLE_N_INDEX;
      a = node(AS->getBase());
      node(AS->getIdx());
      // p[i] with i not the constant 0: p points to more than one element
      // (p[0] is *p)
      Expr::EvalResult IR;
      bool kidx = !AS->getIdx()->isValueDependent() && AS->getIdx()->EvaluateAsInt(IR, C);
      if (!(kidx && IR.Val.getInt().isZero()))
        flags2 |= LENDLE_F2_INDEXED;
      // (a constant index, or a counting loop's: checked against an
      // array's size)
      if (kidx) {
        flags2 |= LENDLE_F2_KONST;
        konst = clampInt(IR.Val.getInt());
      } else if (auto it = loopRange.find(AS->getIdx()); it != loopRange.end()) {
        flags2 |= LENDLE_F2_LOOP;
        loopLo = it->second.first;
        konst = it->second.second;
      }
    } else if (auto *CE = dyn_cast<CastExpr>(E)) {
      kind = isa<ImplicitCastExpr>(CE) ? LENDLE_N_ICAST : LENDLE_N_ECAST;
      op = castKind(CE->getCastKind());
      a = node(CE->getSubExpr());
      if (kind == LENDLE_N_ICAST && op == LENDLE_C_LTOR) {
        if (isDerefBase(E))
          flags |= LENDLE_F_DEREF_BASE;
        fsig = freeSig(E);
      }
    } else if (auto *BO = dyn_cast<BinaryOperator>(E)) {
      kind = LENDLE_N_BINARY;
      if (BO->getOpcode() == BO_Assign)
        op = LENDLE_B_ASSIGN;
      else if (BO->isCompoundAssignmentOp())
        op = LENDLE_B_COMPOUND;
      else if (BO->getOpcode() == BO_Comma)
        op = LENDLE_B_COMMA;
      else if (BO->isAdditiveOp())
        op = LENDLE_B_ADDITIVE;
      else if (BO->getOpcode() == BO_EQ)
        op = LENDLE_B_EQ;
      else if (BO->getOpcode() == BO_NE)
        op = LENDLE_B_NE;
      a = node(BO->getLHS());
      b = node(BO->getRHS());
      // p + k, k + p, p - k, p += k, p -= k with k a constant: the offset
      // (bounds mode checks it against an array's size)
      BinaryOperatorKind bk = BO->getOpcode();
      bool sub = bk == BO_Sub || bk == BO_SubAssign;
      if (bk == BO_Add || bk == BO_Sub || bk == BO_AddAssign || bk == BO_SubAssign) {
        const Expr *K = nullptr;
        if (BO->getLHS()->getType()->isPointerType() && BO->getRHS()->getType()->isIntegerType())
          K = BO->getRHS();
        else if (!sub && BO->getRHS()->getType()->isPointerType() &&
                 BO->getLHS()->getType()->isIntegerType())
          K = BO->getLHS();
        Expr::EvalResult KR;
        if (K && !K->isValueDependent() && K->EvaluateAsInt(KR, C)) {
          flags2 |= LENDLE_F2_KONST;
          konst = clampInt(KR.Val.getInt());
          if (sub)
            konst = konst == INT64_MIN ? INT64_MAX : -konst;
        } else if (auto it = K && (bk == BO_Add || bk == BO_Sub) ? loopRange.find(K)
                                                                   : loopRange.end();
                   it != loopRange.end()) {
          // (a counting loop's variable: p - e takes -e's range)
          flags2 |= LENDLE_F2_LOOP;
          loopLo = sub ? -it->second.second : it->second.first;
          konst = sub ? -it->second.first : it->second.second;
        }
      }
    } else if (auto *BCO = dyn_cast<BinaryConditionalOperator>(E)) {
      // a ?: b: the true value is a itself (evaluated once, as the test)
      kind = LENDLE_N_COND;
      a = node(BCO->getCommon());
      b = node(BCO->getFalseExpr());
    } else if (auto *CO = dyn_cast<AbstractConditionalOperator>(E)) {
      kind = LENDLE_N_COND;
      a = node(CO->getTrueExpr());
      b = node(CO->getFalseExpr());
      // the test, if a status (`rc ? 1 : 0`): the read of rc, whose value
      // carries rc's status, or the call
      if (statusNode(CO->getCond()) >= 0) {
        const Expr *Cnd = CO->getCond()->IgnoreParens();
        while (auto *IC = dyn_cast<ImplicitCastExpr>(Cnd)) {
          if (IC->getCastKind() == CK_LValueToRValue)
            break;
          Cnd = IC->getSubExpr()->IgnoreParens();
        }
        field = node(Cnd);
      }
    } else if (auto *SE = dyn_cast<StmtExpr>(E)) {
      // ({ ...; x; }) has the value of its last expression statement
      const CompoundStmt *CS = SE->getSubStmt();
      if (CS && !CS->body_empty())
        if (auto *Last = dyn_cast<Expr>(CS->body_back())) {
          kind = LENDLE_N_FULL;
          a = node(Last);
          // ({ T t = ...; t; }): t ends with the braces, its value goes on
          // (f20: TAKE_PTR, g_steal_pointer)
          const Expr *L = Last->IgnoreParens();
          if (discarded(SE))
            L = nullptr; // (its value goes nowhere: t leaks at the braces)
          if (auto *IC = dyn_cast_or_null<ImplicitCastExpr>(L); IC && IC->getCastKind() == CK_LValueToRValue)
            if (auto *DRE = dyn_cast<DeclRefExpr>(IC->getSubExpr()->IgnoreParens()))
              if (auto *VD = dyn_cast<VarDecl>(DRE->getDecl()))
                for (const Stmt *St : CS->body())
                  if (auto *DS = dyn_cast<DeclStmt>(St))
                    for (const Decl *Dl : DS->decls())
                      if (Dl == VD)
                        nodes[node(IC)].flags2 |= LENDLE_F2_YIELD;
        }
    } else if (auto *CE = dyn_cast<CallExpr>(E)) {
      kind = LENDLE_N_CALL;
      if (auto *F = CE->getDirectCallee()) {
        sig = sigOf(F);
        // alloca: memory of this function's frame, like a local array (h68)
        switch (F->getBuiltinID()) {
        case Builtin::BIalloca:
        case Builtin::BI__builtin_alloca:
        case Builtin::BI__builtin_alloca_uninitialized:
        case Builtin::BI__builtin_alloca_with_align:
        case Builtin::BI__builtin_alloca_with_align_uninitialized:
          var = addFrameVar(CE);
          break;
        default:
          break;
        }
      }
      else
        sig = T.fnTypeSigId(CE->getCallee()->getType());
      // (argument node, where the argument begins as written)
      std::vector<lendle_id> args;
      for (unsigned i = 0; i < CE->getNumArgs(); i++) {
        args.push_back(node(CE->getArg(i)));
        args.push_back((lendle_id)T.loc(CE->getArg(i)->getBeginLoc()));
      }
      lst = T.list(std::move(args));
      if (discarded(CE))
        flags |= LENDLE_F_DISCARDED;
    } else if (isa<StringLiteral>(E)) {
      kind = LENDLE_N_STRING;
    } else if (auto *IL = dyn_cast<InitListExpr>(E)) {
      kind = LENDLE_N_INITLIST;
      std::vector<lendle_id> inits;
      for (unsigned i = 0; i < IL->getNumInits(); i++)
        inits.push_back(node(IL->getInit(i)));
      lst = T.list(std::move(inits));
    } else if (auto *CL = dyn_cast<CompoundLiteralExpr>(E)) {
      kind = LENDLE_N_COMPLIT;
      a = node(CL->getInitializer());
      // A block-scope compound literal is an unnamed local object: give it
      // a variable of its own, so it is a place (it can be borrowed, and
      // its owned fields move out of it).
      if (!CL->isFileScope())
        var = addTempVar(CL);
    } else if (isa<IntegerLiteral>(E) || isa<CharacterLiteral>(E) || isa<CXXBoolLiteralExpr>(E) ||
               isa<FloatingLiteral>(E) || isa<UnaryExprOrTypeTraitExpr>(E)) {
      kind = LENDLE_N_SCALAR;
    } else if (isa<ImplicitValueInitExpr>(E)) {
      kind = LENDLE_N_IMPLICIT;
    } else if (auto *FE = dyn_cast<FullExpr>(E)) {
      kind = LENDLE_N_FULL;
      a = node(FE->getSubExpr());
    } else if (isa<VAArgExpr>(E)) {
      flags2 |= LENDLE_F2_VAARG;
    } else if (auto *AE = dyn_cast<AtomicExpr>(E)) {
      // type-generic builtins with no prototype: on an integer object they
      // touch no pointer lendle tracks; on a pointer (or a struct) they
      // read or write one with no contract (h76)
      QualType OT = AE->getPtr()->getType()->getPointeeType();
      if (!OT.isNull() && (OT->isPointerType() || OT->isRecordType())) {
        flags2 |= LENDLE_F2_ATOMIC;
        a = node(AE->getPtr());
      }
    }
    // integer constants as written (CURLE_OK, -1, 0): what a status is
    int64_t ival = 0;
    {
      // (through implicit conversions: `ok = true` converts 1 to bool)
      const Expr *L = E->IgnoreParenImpCasts();
      if (auto *UO = dyn_cast<UnaryOperator>(L); UO && UO->getOpcode() == UO_Minus)
        L = UO->getSubExpr()->IgnoreParenImpCasts();
      bool leaf = isa<IntegerLiteral>(L) || isa<CharacterLiteral>(L) || isa<CXXBoolLiteralExpr>(L);
      if (auto *DRE = dyn_cast<DeclRefExpr>(L))
        leaf = isa<EnumConstantDecl>(DRE->getDecl());
      Expr::EvalResult ER;
      if (leaf && E->getType()->isIntegralOrEnumerationType() && !E->isValueDependent() &&
          E->EvaluateAsInt(ER, C)) {
        flags |= LENDLE_F_ICONST;
        ival = ER.Val.getInt().getExtValue();
      }
    }
    // a value of unsigned type, converted: a count, never a negative status
    if (E->getType()->isIntegerType() && !(flags & LENDLE_F_ICONST)) {
      const Expr *L = E;
      for (int d = 0; L && d < 16; d++) {
        L = L->IgnoreParens();
        QualType LT = L->getType();
        if (LT->isUnsignedIntegerType() && !LT->isBooleanType()) {
          flags |= LENDLE_F_NONNEG;
          break;
        }
        auto *CE = dyn_cast<CastExpr>(L);
        if (!CE || !CE->getSubExpr()->getType()->isIntegerType())
          break;
        L = CE->getSubExpr();
      }
    }
    if (flags2 & (LENDLE_F2_KONST | LENDLE_F2_LOOP))
      ival = konst;
    if ((kind == LENDLE_N_INDEX || kind == LENDLE_N_BINARY || kind == LENDLE_N_UNARY ||
         kind == LENDLE_N_MEMBER) &&
        E->getBeginLoc().isMacroID() && T.SM.isInSystemHeader(T.SM.getSpellingLoc(E->getBeginLoc())))
      flags2 |= LENDLE_F2_SYSMACRO;
    lendle_node &n = nodes[id];
    n.kind = kind;
    n.op = op;
    n.flags = flags;
    n.flags2 |= flags2;
    n.ival = ival;
    n.type = type;
    n.a = a;
    n.b = b;
    n.var = var;
    n.field = field;
    n.sig = sig;
    n.free_sig = fsig;
    n.ilo = (int32_t)std::clamp<int64_t>(loopLo, INT32_MIN, INT32_MAX);
    n.list = lst;
    return id;
  }

  // A node with no statement of its own (a cleanup call lendle adds).
  lendle_id synthNode(uint8_t kind, QualType Ty, SourceLocation L) {
    lendle_id id = (lendle_id)nodes.size();
    lendle_node n{};
    n.kind = kind;
    n.type = T.typeId(Ty);
    n.a = n.b = n.var = n.field = n.sig = n.free_sig = -1;
    n.loc = T.loc(L);
    if (Ty->isPointerType())
      n.flags |= LENDLE_F_PTR;
    nodes.push_back(n);
    return id;
  }

  // fn(&v), for v's cleanup attribute, at L (where its scope ends).
  lendle_id cleanupCall(const VarDecl *V, const FunctionDecl *CF, SourceLocation L) {
    lendle_id var = synthNode(LENDLE_N_VAR, V->getType(), L);
    nodes[var].var = addVar(V);
    QualType PT = C.getPointerType(V->getType());
    lendle_id addr = synthNode(LENDLE_N_UNARY, PT, L);
    nodes[addr].op = LENDLE_U_ADDR;
    nodes[addr].a = var;
    QualType RT = CF->getReturnType();
    lendle_id call = synthNode(LENDLE_N_CALL, RT, L);
    nodes[call].sig = sigOf(CF);
    nodes[call].list = T.list({addr, (lendle_id)T.loc(L)});
    nodes[call].flags |= LENDLE_F_DISCARDED;
    return call;
  }

  lendle_id declNode(const DeclStmt *DS) {
    auto it = nodeIds.find(DS);
    if (it != nodeIds.end())
      return it->second;
    lendle_id id = newNode(DS, LENDLE_N_DECL);
    std::vector<lendle_id> l;
    for (const Decl *Dl : DS->decls()) {
      auto *VD = dyn_cast<VarDecl>(Dl);
      if (!VD || !VD->hasLocalStorage())
        continue;
      l.push_back(addVar(VD));
      l.push_back(node(VD->getInit()));
    }
    lendle_id single = -1;
    if (DS->isSingleDecl())
      if (auto *VD = dyn_cast<VarDecl>(DS->getSingleDecl()))
        single = addVar(VD);
    nodes[id].list = T.list(std::move(l));
    nodes[id].var = single;
    return id;
  }

  lendle_id returnNode(const ReturnStmt *RS) {
    auto it = nodeIds.find(RS);
    if (it != nodeIds.end())
      return it->second;
    lendle_id id = newNode(RS, LENDLE_N_RETURN);
    lendle_id v = node(RS->getRetValue());
    nodes[id].a = v;
    // return CURLE_OK; and the like: which outcome it is (status effects)
    if (v >= 0) {
      const Expr *R = RS->getRetValue();
      Expr::EvalResult ER;
      if (R->getType()->isIntegralOrEnumerationType() && !R->isValueDependent() &&
          R->EvaluateAsInt(ER, C)) {
        nodes[v].flags |= LENDLE_F_ICONST;
        nodes[v].ival = ER.Val.getInt().getExtValue();
      }
    }
    return id;
  }

  // A branch on `p`, `!p`, `p == NULL`, `NULL != p`, `(p = f()) == NULL`,
  // ...: which pointer,
  // and whether it is null when the condition is true.
  void nullTest(const CFGBlock *B, lendle_block &out) {
    out.null_node = -1;
    if (B->succ_size() != 2)
      return;
    const Stmt *Tm = B->getTerminatorStmt();
    if (!Tm || isa<SwitchStmt>(Tm))
      return;
    const Expr *Cd = dyn_cast_or_null<Expr>(B->getTerminatorCondition(false));
    if (!Cd)
      return;
    Cd = Cd->IgnoreParenImpCasts();
    bool neg = false;
    for (;;) {
      if (auto *UO = dyn_cast<UnaryOperator>(Cd); UO && UO->getOpcode() == UO_LNot) {
        neg = !neg;
        Cd = UO->getSubExpr()->IgnoreParenImpCasts();
        continue;
      }
      // unlikely(!p): __builtin_expect(!!(!p), 0) tests what its first argument does
      if (auto *CE = dyn_cast<CallExpr>(Cd); CE && CE->getNumArgs() >= 1 &&
          (CE->getBuiltinCallee() == Builtin::BI__builtin_expect ||
           CE->getBuiltinCallee() == Builtin::BI__builtin_expect_with_probability)) {
        Cd = CE->getArg(0)->IgnoreParenImpCasts();
        continue;
      }
      break;
    }
    bool nullIfTrue = false;
    const Expr *X = Cd;
    if (auto *BO = dyn_cast<BinaryOperator>(Cd); BO && BO->getOpcode() != BO_Assign &&
                                                  BO->getOpcode() != BO_Comma) {
      if (BO->getOpcode() != BO_EQ && BO->getOpcode() != BO_NE)
        return;
      const Expr *l = BO->getLHS(), *r = BO->getRHS();
      if (r->isNullPointerConstant(C, Expr::NPC_ValueDependentIsNotNull))
        X = l;
      else if (l->isNullPointerConstant(C, Expr::NPC_ValueDependentIsNotNull))
        X = r;
      else
        return;
      nullIfTrue = BO->getOpcode() == BO_EQ;
      X = X->IgnoreParenImpCasts();
    }
    // (p = malloc(n)) == NULL, !(p = malloc(n)), while ((w = next())) test
    // p; so do (void *)p == NULL and (f(), p) (f17)
    for (int d = 0; d < 16; d++) {
      if (auto *AO = dyn_cast<BinaryOperator>(X);
          AO && (AO->getOpcode() == BO_Assign || AO->getOpcode() == BO_Comma)) {
        X = (AO->getOpcode() == BO_Assign ? AO->getLHS() : AO->getRHS())->IgnoreParenImpCasts();
        continue;
      }
      if (auto *CE = dyn_cast<CStyleCastExpr>(X);
          CE && (CE->getCastKind() == CK_BitCast || CE->getCastKind() == CK_NoOp) &&
          CE->getSubExpr()->getType()->isPointerType()) {
        X = CE->getSubExpr()->IgnoreParenImpCasts();
        continue;
      }
      break;
    }
    if (!X->getType()->isPointerType())
      return;
    out.null_node = node(X);
    out.null_when_true = nullIfTrue != neg;
  }

  static uint8_t negRel(uint8_t r) {
    switch (r) {
    case LENDLE_REL_EQ: return LENDLE_REL_NE;
    case LENDLE_REL_NE: return LENDLE_REL_EQ;
    case LENDLE_REL_LT: return LENDLE_REL_GE;
    case LENDLE_REL_LE: return LENDLE_REL_GT;
    case LENDLE_REL_GT: return LENDLE_REL_LE;
    case LENDLE_REL_GE: return LENDLE_REL_LT;
    default: return LENDLE_REL_NONE;
    }
  }
  static uint8_t swapRel(uint8_t r) { // K < x is x > K
    switch (r) {
    case LENDLE_REL_LT: return LENDLE_REL_GT;
    case LENDLE_REL_LE: return LENDLE_REL_GE;
    case LENDLE_REL_GT: return LENDLE_REL_LT;
    case LENDLE_REL_GE: return LENDLE_REL_LE;
    default: return r;
    }
  }

  // An integer constant (or a null pointer constant, 0).
  bool constOf(const Expr *E, int64_t &k) {
    if (E->isValueDependent())
      return false;
    Expr::EvalResult R;
    if (E->getType()->isIntegralOrEnumerationType() && E->EvaluateAsInt(R, C)) {
      k = R.Val.getInt().getExtValue();
      return true;
    }
    if (E->getType()->isPointerType() &&
        E->isNullPointerConstant(C, Expr::NPC_ValueDependentIsNotNull)) {
      k = 0;
      return true;
    }
    return false;
  }

  // What a status test tests: a local variable (through (v = f()) too) or
  // a call, else -1.
  lendle_id statusNode(const Expr *X) {
    X = X->IgnoreParenImpCasts();
    while (auto *AO = dyn_cast<BinaryOperator>(X)) {
      if (AO->getOpcode() != BO_Assign)
        break;
      X = AO->getLHS()->IgnoreParenImpCasts();
    }
    if (auto *DRE = dyn_cast<DeclRefExpr>(X)) {
      auto *VD = dyn_cast<VarDecl>(DRE->getDecl());
      if (!VD || !VD->hasLocalStorage())
        return -1;
      return node(X);
    }
    if (isa<CallExpr>(X) && !cast<CallExpr>(X)->getBuiltinCallee())
      return node(X);
    return -1;
  }

  // A branch on a status: `if (rc)`, `if (!ok)`, `if (f(&out) != CURLE_OK)`,
  // `if ((rc = f()) < 0)`, `switch (rc)`: what it tests and how.
  void condTest(const CFGBlock *B, lendle_block &out) {
    out.cond_node = -1;
    out.cond_rel = LENDLE_REL_NONE;
    out.cond_k = 0;
    out.case_k = {};
    out.case_kind = {};
    const Stmt *Tm = B->getTerminatorStmt();
    if (!Tm)
      return;
    if (auto *SW = dyn_cast<SwitchStmt>(Tm)) {
      if (!SW->getCond())
        return;
      lendle_id x = statusNode(SW->getCond());
      if (x < 0)
        return;
      std::vector<int64_t> ks;
      std::vector<uint8_t> kinds;
      unsigned i = 0, n = B->succ_size();
      for (const CFGBlock *S : B->succs()) {
        int64_t k = 0;
        uint8_t kind = 0;
        const Stmt *L = S ? S->getLabel() : nullptr;
        if (auto *CS = dyn_cast_or_null<CaseStmt>(L)) {
          if (!CS->getRHS() && constOf(CS->getLHS(), k))
            kind = 1;
        } else if (i + 1 == n) {
          kind = 2; // default, or past the switch when no case matched
        }
        ks.push_back(k);
        kinds.push_back(kind);
        i++;
      }
      // Like a Rust match, a switch on an enum is taken to see only its
      // enumerators: a default that is left exactly one of them is that
      // case.
      if (!kinds.empty() && kinds.back() == 2) {
        QualType CT = SW->getCond()->IgnoreParenImpCasts()->getType();
        if (auto *ET = CT->getAs<EnumType>()) {
          std::set<int64_t> seen;
          for (const SwitchCase *SC = SW->getSwitchCaseList(); SC; SC = SC->getNextSwitchCase())
            if (auto *CS = dyn_cast<CaseStmt>(SC)) {
              int64_t k;
              if (CS->getRHS() || !constOf(CS->getLHS(), k))
                goto done;
              seen.insert(k);
            }
          {
            int left = 0;
            int64_t only = 0;
            for (auto *EC : ET->getDecl()->enumerators()) {
              int64_t v = EC->getInitVal().getExtValue();
              if (!seen.count(v) && (left == 0 || v != only)) {
                left++;
                only = v;
              }
            }
            if (left == 1) {
              kinds.back() = 1;
              ks.back() = only;
            }
          }
        }
      }
    done:
      T.caseKs.push_back(std::move(ks));
      T.caseKinds.push_back(std::move(kinds));
      out.cond_node = x;
      out.case_k.v = T.caseKs.back().data();
      out.case_k.n = T.caseKs.back().size();
      out.case_kind.v = T.caseKinds.back().data();
      out.case_kind.n = T.caseKinds.back().size();
      return;
    }
    if (B->succ_size() != 2)
      return;
    const Expr *Cd = dyn_cast_or_null<Expr>(B->getTerminatorCondition(false));
    if (!Cd)
      return;
    Cd = Cd->IgnoreParenImpCasts();
    // `if (a && f(&out))`: the block that branches on the whole condition
    // is the one that evaluated its last operand (the earlier operands
    // branch in blocks of their own, on the operator), so its outcome is
    // that operand's
    if (!isa<BinaryOperator>(Tm) || !cast<BinaryOperator>(Tm)->isLogicalOp())
      while (auto *LO = dyn_cast<BinaryOperator>(Cd)) {
        if (!LO->isLogicalOp())
          break;
        Cd = LO->getRHS()->IgnoreParenImpCasts();
      }
    bool neg = false;
    for (;;) {
      if (auto *UO = dyn_cast<UnaryOperator>(Cd); UO && UO->getOpcode() == UO_LNot) {
        neg = !neg;
        Cd = UO->getSubExpr()->IgnoreParenImpCasts();
        continue;
      }
      if (auto *CE = dyn_cast<CallExpr>(Cd); CE && CE->getNumArgs() >= 1 &&
          (CE->getBuiltinCallee() == Builtin::BI__builtin_expect ||
           CE->getBuiltinCallee() == Builtin::BI__builtin_expect_with_probability)) {
        Cd = CE->getArg(0)->IgnoreParenImpCasts();
        continue;
      }
      break;
    }
    uint8_t rel = LENDLE_REL_NE;
    int64_t k = 0;
    const Expr *X = Cd;
    if (auto *BO = dyn_cast<BinaryOperator>(Cd); BO && BO->isComparisonOp()) {
      switch (BO->getOpcode()) {
      case BO_EQ: rel = LENDLE_REL_EQ; break;
      case BO_NE: rel = LENDLE_REL_NE; break;
      case BO_LT: rel = LENDLE_REL_LT; break;
      case BO_LE: rel = LENDLE_REL_LE; break;
      case BO_GT: rel = LENDLE_REL_GT; break;
      case BO_GE: rel = LENDLE_REL_GE; break;
      default: return;
      }
      if (constOf(BO->getRHS(), k))
        X = BO->getLHS();
      else if (constOf(BO->getLHS(), k)) {
        X = BO->getRHS();
        rel = swapRel(rel);
      } else
        return;
      // ok == true on a bool is ok != 0
      if (X->IgnoreParenImpCasts()->getType()->isBooleanType() && k != 0 &&
          (rel == LENDLE_REL_EQ || rel == LENDLE_REL_NE)) {
        rel = negRel(rel);
        k = 0;
      }
    } else if (auto *BO = dyn_cast<BinaryOperator>(Cd); BO && BO->isLogicalOp()) {
      return;
    }
    lendle_id x = statusNode(X);
    if (x < 0)
      return;
    out.cond_node = x;
    out.cond_rel = neg ? negRel(rel) : rel;
    out.cond_k = k;
  }

  void lower() {
    unsigned nb = cfg->getNumBlockIDs();
    std::vector<lendle_block> blocks(nb);
    for (const CFGBlock *B : *cfg) {
      lendle_block &bb = blocks[B->getBlockID()];
      std::vector<lendle_elem> elems;
      bool sawStmt = false;
      for (const CFGElement &El : *B) {
        if (auto LE = El.getAs<CFGLifetimeEnds>()) {
          const VarDecl *V = LE->getVarDecl();
          const Stmt *trig = LE->getTriggerStmt();
          SourceLocation L = trig ? trig->getBeginLoc() : V->getLocation();
          if (auto *CS = dyn_cast_or_null<CompoundStmt>(trig))
            L = CS->getRBracLoc();
          // __attribute__((cleanup(fn))): fn(&v) runs as v goes out of
          // scope (h69), checked like any call
          if (auto *CA = V->getAttr<CleanupAttr>())
            if (const FunctionDecl *CF = CA->getFunctionDecl()) {
              lendle_id call = cleanupCall(V, CF, L);
              // its operands first, as the CFG orders a written call
              lendle_id addr = nodes[call].list.v[0];
              for (lendle_id x : {nodes[addr].a, addr, call}) {
                lendle_elem c{};
                c.kind = LENDLE_E_STMT;
                c.node = x;
                c.var = -1;
                c.loc = nodes[x].loc;
                elems.push_back(c);
              }
            }
          lendle_elem e{};
          e.kind = LENDLE_E_END;
          e.triggered = trig != nullptr;
          e.node = -1;
          e.var = addVar(V);
          e.loc = T.loc(L);
          elems.push_back(e);
          continue;
        }
        auto CS = El.getAs<CFGStmt>();
        if (!CS)
          continue;
        const Stmt *S = CS->getStmt();
        if (!sawStmt)
          bb.first_loc = T.loc(S->getBeginLoc());
        sawStmt = true;
        lendle_id n = -1;
        if (auto *DS = dyn_cast<DeclStmt>(S))
          n = declNode(DS);
        else if (auto *RS = dyn_cast<ReturnStmt>(S))
          n = returnNode(RS);
        else if (auto *E = dyn_cast<Expr>(S)) {
          if (E->IgnoreParens() != E)
            continue; // a paren: nothing of its own
          n = node(E);
        } else
          continue;
        lendle_elem e{};
        e.kind = LENDLE_E_STMT;
        e.node = n;
        e.var = -1;
        e.loc = nodes[n].loc;
        elems.push_back(e);
      }
      T.elemLists.push_back(std::move(elems));
      bb.elems.v = T.elemLists.back().data();
      bb.elems.n = T.elemLists.back().size();
      std::vector<lendle_id> succs, preds;
      for (const CFGBlock *S : B->succs())
        succs.push_back(S ? (lendle_id)S->getBlockID() : -1);
      for (const CFGBlock *P : B->preds())
        preds.push_back(P ? (lendle_id)P->getBlockID() : -1);
      bb.succs = T.list(std::move(succs));
      bb.preds = T.list(std::move(preds));
      if (const Stmt *Tm = B->getTerminatorStmt())
        bb.term_loc = T.loc(Tm->getBeginLoc());
      bb.no_return = B->hasNoReturnElement();
      nullTest(B, bb);
      condTest(B, bb);
    }
    lendle_fn f{};
    f.name = T.str(FD->getName());
    f.sig = sigOf(FD);
    if (auto *CS = dyn_cast<CompoundStmt>(FD->getBody()))
      f.rbrace = T.loc(CS->getRBracLoc());
    std::vector<lendle_id> ps;
    for (auto *P : FD->parameters())
      ps.push_back(addVar(P));
    f.params = T.list(std::move(ps));
    T.varLists.push_back(std::move(vars));
    f.vars.v = T.varLists.back().data();
    f.vars.n = T.varLists.back().size();
    T.nodeLists.push_back(std::move(nodes));
    f.nodes.v = T.nodeLists.back().data();
    f.nodes.n = T.nodeLists.back().size();
    T.blockLists.push_back(std::move(blocks));
    f.blocks.v = T.blockLists.back().data();
    f.blocks.n = T.blockLists.back().size();
    f.entry = cfg->getEntry().getBlockID();
    f.exit = cfg->getExit().getBlockID();
    f.bounds = T.boundsAt(FD->getBody()->getBeginLoc());
    {
      uint8_t err;
      std::string bad;
      f.impls = T.list(T.sliceImpls(FD, err, bad));
    }
    T.fns.push_back(f);
  }
};

// The core reports in the order it analyses things (CFG blocks), which
// shifts with how macros expand, system headers' too: musl's isdigit has a
// ?: in it and glibc's doesn't. So diagnostics are collected and printed
// in source order once the check is done, each error with its notes.
struct PendingDiag {
  int kind;
  lendle_loc loc;
  int nargs;
  std::string a0, a1;
};

struct EmitCtx {
  DiagnosticsEngine &DE;
  TUBuilder &T;
  unsigned ids[LENDLE_D_Count];
  std::vector<PendingDiag> pending;

  SourceLocation at(lendle_loc loc) const {
    return SourceLocation::getFromRawEncoding(T.locRaw[loc]);
  }

  void flush() {
    // Groups: an error (or warning) and the notes that follow it.
    std::vector<std::pair<size_t, size_t>> groups; // [begin, end) in pending
    for (size_t i = 0; i < pending.size(); i++) {
      bool note = pending[i].kind >= LENDLE_N_MovedHere;
      if (note && !groups.empty())
        groups.back().second = i + 1;
      else
        groups.push_back({i, i + 1});
    }
    SourceManager &SM = T.SM;
    auto before = [&](const std::pair<size_t, size_t> &x, const std::pair<size_t, size_t> &y) {
      const PendingDiag &a = pending[x.first], &b = pending[y.first];
      SourceLocation la = at(a.loc), lb = at(b.loc);
      if (la != lb) {
        if (la.isInvalid() || lb.isInvalid())
          return la.isInvalid();
        return SM.isBeforeInTranslationUnit(la, lb);
      }
      return std::tie(a.kind, a.a0, a.a1) < std::tie(b.kind, b.a0, b.a1);
    };
    std::stable_sort(groups.begin(), groups.end(), before);
    for (auto [b, e] : groups)
      for (size_t i = b; i < e; i++) {
        const PendingDiag &d = pending[i];
        auto DB = DE.Report(at(d.loc), ids[d.kind]);
        if (d.nargs > 0)
          DB << d.a0;
        if (d.nargs > 1)
          DB << d.a1;
      }
    pending.clear();
  }
};

extern "C" void emitDiag(void *ctx, int kind, lendle_loc loc, int nargs,
                         const char *a0, const char *a1) {
  auto *E = static_cast<EmitCtx *>(ctx);
  E->pending.push_back({kind, loc, nargs, nargs > 0 ? std::string(a0) : std::string(),
                        nargs > 1 ? std::string(a1) : std::string()});
}

// Functions whose body, or a function it calls in this translation unit,
// stores into a ref(region) global (a global's 'region field counts too).
// A callee's 'region is its caller's current region, so a call to one made
// while a region opened in the caller is open may leave that region's
// memory in the global after the release (h56). Callees without a body
// here aren't known to. The flag passes to callers, except through one that
// opens regions itself: its calls are taken to be inside its own region,
// where the store is reported at the call (a call it makes outside them is
// missed).
static bool regionLhs(const Expr *E) {
  bool region = false;
  for (int depth = 0; E && depth < 64; depth++) {
    E = E->IgnoreParenImpCasts();
    if (auto *DR = dyn_cast<DeclRefExpr>(E)) {
      auto *VD = dyn_cast<VarDecl>(DR->getDecl());
      if (!VD || !VD->hasGlobalStorage())
        return false;
      return region || readAnn(VD->getType()).lt == "region";
    }
    if (auto *ME = dyn_cast<MemberExpr>(E)) {
      if (!region)
        if (auto *FD = dyn_cast<FieldDecl>(ME->getMemberDecl()))
          region = readAnn(FD->getType()).lt == "region";
      E = ME->getBase();
    } else if (auto *AS = dyn_cast<ArraySubscriptExpr>(E)) {
      E = AS->getBase();
    } else if (auto *UO = dyn_cast<UnaryOperator>(E); UO && UO->getOpcode() == UO_Deref) {
      E = UO->getSubExpr();
    } else {
      return false;
    }
  }
  return false;
}

static llvm::DenseSet<const FunctionDecl *> regionGlobalStorers(ASTContext &C) {
  // (nothing to find without a file-scope 'region global: skip the walk)
  bool any = false;
  for (const Decl *D : C.getTranslationUnitDecl()->decls())
    if (auto *VD = dyn_cast<VarDecl>(D)) {
      if (readAnn(VD->getType()).lt == "region")
        any = true;
      else if (auto *RD = VD->getType()->getAsRecordDecl())
        for (const FieldDecl *FD : RD->fields())
          any |= readAnn(FD->getType()).lt == "region";
    }
  if (!any)
    return {};
  struct RG : RecursiveASTVisitor<RG> {
    const FunctionDecl *cur = nullptr;
    llvm::DenseMap<const FunctionDecl *, std::vector<const FunctionDecl *>> callers;
    llvm::DenseSet<const FunctionDecl *> found, marks;
    bool TraverseFunctionDecl(FunctionDecl *F) {
      const FunctionDecl *saved = cur;
      if (F->doesThisDeclarationHaveABody())
        cur = F->getCanonicalDecl();
      bool r = RecursiveASTVisitor<RG>::TraverseFunctionDecl(F);
      cur = saved;
      return r;
    }
    bool VisitBinaryOperator(BinaryOperator *BO) {
      if (cur && BO->isAssignmentOp() && regionLhs(BO->getLHS()))
        found.insert(cur);
      return true;
    }
    bool VisitCallExpr(CallExpr *CE) {
      if (cur)
        if (const FunctionDecl *FD = CE->getDirectCallee()) {
          callers[FD->getCanonicalDecl()].push_back(cur);
          if (hasDeclAnnotation(FD, "lendle.region_mark"))
            marks.insert(cur);
        }
      return true;
    }
  } v;
  v.TraverseDecl(C.getTranslationUnitDecl());
  std::vector<const FunctionDecl *> work(v.found.begin(), v.found.end());
  while (!work.empty()) {
    const FunctionDecl *f = work.back();
    work.pop_back();
    auto it = v.callers.find(f);
    if (it == v.callers.end())
      continue;
    for (const FunctionDecl *g : it->second)
      if (!v.marks.count(g) && v.found.insert(g).second)
        work.push_back(g);
  }
  return v.found;
}

class Consumer : public ASTConsumer {
  std::shared_ptr<PragmaInfo> PI;
  Options opts;

public:
  Consumer(std::shared_ptr<PragmaInfo> PI, Options o) : PI(std::move(PI)), opts(o) {}

  void HandleTranslationUnit(ASTContext &C) override {
    SourceManager &SM = C.getSourceManager();
    if (C.getDiagnostics().hasErrorOccurred())
      return; // don't pile borrow errors on top of compile errors
    auto t0 = Clock::now();
    TUBuilder T(C, *PI);
    T.boundsAll = opts.bounds;
    auto isChecked = [&](SourceLocation L) { return T.isChecked(L); };

    struct V : RecursiveASTVisitor<V> {
      std::function<void(Decl *)> onDecl;
      std::function<void(CompoundStmt *)> onCompound;
      // a value converted to type Dst (a function becoming a function pointer)
      std::function<void(const Expr *, QualType)> onConv;
      ASTContext *Ctx = nullptr;
      const FunctionDecl *curFn = nullptr;
      bool TraverseFunctionDecl(FunctionDecl *F) {
        const FunctionDecl *saved = curFn;
        curFn = F;
        bool r = RecursiveASTVisitor<V>::TraverseFunctionDecl(F);
        curFn = saved;
        return r;
      }
      bool VisitDecl(Decl *D) {
        onDecl(D);
        return true;
      }
      bool VisitCompoundStmt(CompoundStmt *CS) {
        onCompound(CS);
        return true;
      }
      bool VisitVarDecl(VarDecl *VD) {
        if (VD->getInit())
          onConv(VD->getInit(), VD->getType());
        return true;
      }
      bool VisitBinaryOperator(BinaryOperator *BO) {
        if (BO->getOpcode() == BO_Assign)
          onConv(BO->getRHS(), BO->getLHS()->getType());
        return true;
      }
      std::function<void(const ReturnStmt *, const FunctionDecl *)> onReturn;
      bool VisitReturnStmt(ReturnStmt *RS) {
        if (curFn && RS->getRetValue()) {
          onConv(RS->getRetValue(), curFn->getReturnType());
          onReturn(RS, curFn);
        }
        return true;
      }
      bool VisitCStyleCastExpr(CStyleCastExpr *CE) {
        onConv(CE->getSubExpr(), CE->getTypeAsWritten());
        return true;
      }
      bool VisitCallExpr(CallExpr *CE) {
        if (const FunctionDecl *FD = CE->getDirectCallee()) {
          if (Ctx->getSourceManager().isInSystemHeader(FD->getLocation()))
            return true; // trusted, like its calls
          for (unsigned i = 0; i < CE->getNumArgs() && i < FD->getNumParams(); i++)
            onConv(CE->getArg(i), FD->getParamDecl(i)->getType());
          return true;
        }
        const FunctionProtoType *FPT = nullptr;
        if (auto *PT = CE->getCallee()->getType()->getAs<PointerType>())
          FPT = PT->getPointeeType()->getAs<FunctionProtoType>();
        if (FPT)
          for (unsigned i = 0; i < CE->getNumArgs() && i < FPT->getNumParams(); i++)
            onConv(CE->getArg(i), FPT->getParamType(i));
        return true;
      }
      bool VisitInitListExpr(InitListExpr *ILE) {
        // the semantic form says which field each value is for
        if (!ILE->isSemanticForm() && ILE->getSemanticForm())
          ILE = ILE->getSemanticForm();
        QualType Ty = ILE->getType();
        if (auto *RT = Ty->getAs<RecordType>()) {
          const RecordDecl *RD = RT->getDecl();
          if (RD->isUnion()) {
            if (const FieldDecl *Fd = ILE->getInitializedFieldInUnion())
              if (ILE->getNumInits() == 1)
                onConv(ILE->getInit(0), Fd->getType());
            return true;
          }
          unsigned i = 0;
          for (const FieldDecl *Fd : RD->fields()) {
            if (Fd->isUnnamedBitField())
              continue;
            if (i >= ILE->getNumInits())
              break;
            onConv(ILE->getInit(i++), Fd->getType());
          }
        } else if (const ArrayType *AT = Ctx->getAsArrayType(Ty)) {
          for (unsigned i = 0; i < ILE->getNumInits(); i++)
            onConv(ILE->getInit(i), AT->getElementType());
        }
        return true;
      }
    } vis;
    vis.Ctx = &C;
    // Converting a function to a function pointer type whose parameters or
    // result are annotated differently (an `own` parameter where the type
    // lends it): recorded for the checker to compare the two signatures.
    // A parameter of a system header's function is trusted, as its calls are.
    // A status enum is closed for its callers (a switch's default that is
    // left one enumerator is that one), so a body may only return its
    // enumerators: not (enum code)7 or (enum code)rc (h54).
    unsigned enumRetId = C.getDiagnostics().getCustomDiagID(
        DiagnosticsEngine::Error,
        "'%0' returns a value converted to 'enum %1' that %select{isn't|may not be}2 one of its "
        "enumerators: its callers take its status for one of them");
    vis.onReturn = [&](const ReturnStmt *RS, const FunctionDecl *FD) {
      if (!isChecked(RS->getBeginLoc()) || T.markedUnsafe(FD))
        return;
      auto *ET = FD->getReturnType()->getAs<EnumType>();
      if (!ET || T.contractAttrs(FD).ok_rel == LENDLE_REL_NONE)
        return;
      auto *CE = dyn_cast<ExplicitCastExpr>(RS->getRetValue()->IgnoreParens());
      if (!CE)
        return;
      const Expr *Sub = CE->getSubExpr()->IgnoreParenImpCasts();
      if (Sub->getType()->getAs<EnumType>() == ET)
        return;
      Expr::EvalResult ER;
      bool konst = Sub->getType()->isIntegralOrEnumerationType() && !Sub->isValueDependent() &&
                   Sub->EvaluateAsInt(ER, C);
      if (konst) {
        int64_t k = ER.Val.getInt().getExtValue();
        for (auto *EC : ET->getDecl()->enumerators())
          if (EC->getInitVal().getExtValue() == k)
            return;
      }
      C.getDiagnostics().Report(CE->getBeginLoc(), enumRetId)
          << FD->getName() << ET->getDecl()->getName() << (konst ? 0 : 1);
    };
    // Every function value converted to a function pointer type is
    // compared with it: a function named in any spelling (f, &f, *f, (f),
    // c ? f : g, ({ f; }), a cast of it), and otherwise the value's own
    // function pointer type (o->destroy, a call's result, an element).
    // One lendle can't read either way is an error (b12).
    vis.onConv = [&](const Expr *E, QualType Dst) {
      if (!Dst->isFunctionPointerType() && !Dst->isFunctionType())
        return;
      SourceLocation L0 = E->getBeginLoc();
      if (!isChecked(L0) || (vis.curFn && T.markedUnsafe(vis.curFn)))
        return;
      lendle_id dst = T.fnTypeSigId(Dst);
      if (dst < 0)
        return;
      auto add = [&](SourceLocation L, lendle_id src) {
        lendle_id l = (lendle_id)T.loc(L);
        if (src == dst || !T.fnconvSeen.insert({l, src, dst}).second)
          return;
        T.fnconv.push_back(l);
        T.fnconv.push_back(src);
        T.fnconv.push_back(dst);
      };
      std::function<void(const Expr *, int)> walk = [&](const Expr *X, int depth) {
        if (!X || depth > 64)
          return;
        X = X->IgnoreParenImpCasts();
        if (auto *UO = dyn_cast<UnaryOperator>(X);
            UO && (UO->getOpcode() == UO_AddrOf || UO->getOpcode() == UO_Deref) &&
            UO->getSubExpr()->IgnoreParenImpCasts()->getType()->isFunctionType())
          return walk(UO->getSubExpr(), depth + 1);
        if (auto *DR = dyn_cast<DeclRefExpr>(X))
          if (auto *FD = dyn_cast<FunctionDecl>(DR->getDecl()))
            return add(X->getBeginLoc(), T.sigId(FD));
        if (auto *CO = dyn_cast<AbstractConditionalOperator>(X)) {
          if (auto *BCO = dyn_cast<BinaryConditionalOperator>(CO))
            walk(BCO->getCommon(), depth + 1);
          else
            walk(CO->getTrueExpr(), depth + 1);
          return walk(CO->getFalseExpr(), depth + 1);
        }
        if (auto *BO = dyn_cast<BinaryOperator>(X); BO && BO->getOpcode() == BO_Comma)
          return walk(BO->getRHS(), depth + 1);
        if (auto *SE = dyn_cast<StmtExpr>(X)) {
          const CompoundStmt *CS = SE->getSubStmt();
          if (CS && !CS->body_empty())
            if (auto *Last = dyn_cast<Expr>(CS->body_back()))
              return walk(Last, depth + 1);
        }
        if (auto *CE = dyn_cast<CStyleCastExpr>(X);
            CE && CE->getSubExpr()->IgnoreParenImpCasts()->getType()->isFunctionType())
          return walk(CE->getSubExpr(), depth + 1);
        // a function pointer value: its own type says what it is
        QualType ST = X->getType();
        if (!ST->isFunctionPointerType() && !ST->isFunctionType()) {
          // NULL: nothing to compare. Another pointer or an integer made
          // into a function pointer type with annotations (dlsym's void *):
          // which function it is can't be told (fail closed)
          const lendle_sig &ds = T.sigs[dst];
          if ((ST->isPointerType() || ST->isIntegerType()) && ds.annotated && !ds.system &&
              !X->isNullPointerConstant(*vis.Ctx, Expr::NPC_ValueDependentIsNotNull))
            add(X->getBeginLoc(), -1);
          return;
        }
        lendle_id src = T.fnTypeSigId(ST);
        add(X->getBeginLoc(), src); // -1: lendle can't read it (fail closed)
      };
      walk(E, 0);
    };

    std::vector<const FunctionDecl *> fns;
    vis.onCompound = [&](CompoundStmt *CS) {
      SourceLocation lb = SM.getExpansionLoc(CS->getLBracLoc());
      if (isChecked(lb) && T.unsafeBlock(CS->getLBracLoc()))
        T.uncheckedRanges.push_back({lb, SM.getExpansionLoc(CS->getRBracLoc())});
      // `unsafe x = n->prev->next;`: one statement (a declaration stays in
      // scope after it, so a raw pointer can be made a borrow for the rest
      // of the block)
      // (also the body of an if, else or loop written without braces:
      // `if (p) unsafe p->prev->next = n;`)
      std::function<void(Stmt *, int)> mark = [&](Stmt *St, int depth) {
        if (!St || isa<CompoundStmt>(St) || isa<NullStmt>(St) || depth > 64)
          return;
        if (T.unsafeStmt(St->getBeginLoc())) {
          T.unsafeStmtRanges.push_back({SM.getExpansionLoc(St->getBeginLoc()),
                                       SM.getExpansionRange(St->getEndLoc()).getEnd()});
          return;
        }
        if (auto *IS = dyn_cast<IfStmt>(St)) {
          mark(IS->getThen(), depth + 1);
          mark(IS->getElse(), depth + 1);
        } else if (auto *WS = dyn_cast<WhileStmt>(St)) {
          mark(WS->getBody(), depth + 1);
        } else if (auto *FS = dyn_cast<ForStmt>(St)) {
          mark(FS->getBody(), depth + 1);
        } else if (auto *DS = dyn_cast<DoStmt>(St)) {
          mark(DS->getBody(), depth + 1);
        } else if (auto *LS = dyn_cast<LabelStmt>(St)) {
          mark(LS->getSubStmt(), depth + 1);
        } else if (auto *SC = dyn_cast<SwitchCase>(St)) {
          mark(SC->getSubStmt(), depth + 1);
        }
      };
      if (isChecked(lb))
        for (Stmt *St : CS->body())
          mark(St, 0);
    };
    vis.onDecl = [&](Decl *Dl) {
      if (!isChecked(Dl->getLocation()))
        return;
      if (auto *F = dyn_cast<FunctionDecl>(Dl)) {
        lendle_decl d{};
        d.kind = LENDLE_DECL_FUNC;
        d.name = T.str(F->getNameAsString());
        d.loc = T.loc(F->getLocation());
        d.type = T.typeId(TUBuilder::writtenResult(F));
        d.sig = T.sigId(F);
        // a declaration in another file (a header) than the annotated
        // definition the signature comes from: code that includes only the
        // header is checked against what it says, so it must agree
        {
          const FunctionDecl *B = T.bestDecl(F);
          if (B != F && B->isThisDeclarationADefinition() &&
              T.SM.getFileID(T.SM.getExpansionLoc(B->getLocation())) !=
                  T.SM.getFileID(T.SM.getExpansionLoc(F->getLocation())))
            d.sig_loc = T.loc(B->getLocation());
        }
        d.attr_mismatch = T.contractMismatch(F);
        d.bad_ann_arg = (uint8_t)T.ownAttrs(F).bad_arg;
        d.rec = -1;
        d.is_main = F->isMain();
        {
          std::string bad;
          T.sliceImpls(F, d.slice_impl_err, bad, true);
          d.slice_impl_bad = d.slice_impl_err ? T.str(bad) : -1;
        }
        d.lts = T.fnLifetimes(F);
        std::vector<lendle_param> ps;
        for (auto *P : F->parameters())
          ps.push_back(lendle_param{T.str(P->getNameAsString()), T.typeId(P->getType()),
                                T.loc(P->getLocation())});
        T.paramLists.push_back(std::move(ps));
        d.params.v = T.paramLists.back().data();
        d.params.n = T.paramLists.back().size();
        T.decls.push_back(d);
        if (F->doesThisDeclarationHaveABody() && !T.markedUnsafe(F))
          fns.push_back(F);
        return;
      }
      if (auto *RD = dyn_cast<RecordDecl>(Dl)) {
        if (RD->isThisDeclarationADefinition()) {
          lendle_decl d{};
          d.kind = LENDLE_DECL_RECORD;
          d.name = T.str(RD->getName());
          d.loc = T.loc(RD->getLocation());
          d.type = d.sig = -1;
          d.rec = T.recId(RD);
          T.decls.push_back(d);
        }
        return;
      }
      if (auto *VD = dyn_cast<VarDecl>(Dl)) {
        if (isa<ParmVarDecl>(VD) || VD->hasLocalStorage())
          return;
        lendle_decl d{};
        d.kind = LENDLE_DECL_GLOBAL;
        d.name = T.str(VD->getNameAsString());
        d.loc = T.loc(VD->getLocation());
        d.type = T.typeId(VD->getType());
        d.sig = d.rec = -1;
        T.decls.push_back(d);
      }
    };
    vis.TraverseDecl(C.getTranslationUnitDecl());

    double cfgTime = 0;
    for (const FunctionDecl *F : fns) {
      FnLowerer L(T, F);
      L.run(cfgTime);
    }
    {
      auto storers = regionGlobalStorers(C);
      for (auto &[FD, id] : T.sigIds)
        if (storers.count(FD->getCanonicalDecl()))
          T.sigs[id].region_global = true;
    }
    T.finish();

    // An unsafe that marks neither a block nor a function does nothing.
    unsigned unusedId = C.getDiagnostics().getCustomDiagID(
        DiagnosticsEngine::Warning,
        "'unsafe' here applies to nothing: put it right before a block, a statement or a function");
    T.indexMarks();
    for (unsigned i = 0; i < PI->unsafeLocs.size(); i++) {
      SourceLocation U = PI->unsafeLocs[i];
      if (isChecked(U) && !T.unsafeUsed[i])
        C.getDiagnostics().Report(U, unusedId);
    }
    double lowerTime = since(t0);

    if (opts.dumpIR) {
      fflush(stdout);
      lendle_dump_ir(&T.tu);
      fflush(stdout);
      return;
    }

    EmitCtx E{C.getDiagnostics(), T, {}};
    for (int i = 0; i < LENDLE_D_Count; i++)
      E.ids[i] = C.getDiagnostics().getDiagnosticIDs()->getCustomDiagID(
          (DiagnosticIDs::Level)kDiags[i].level, kDiags[i].text);
    lendle_options o{};
    o.emit = emitDiag;
    o.ctx = &E;
    o.debug = opts.debug;
    o.profile = opts.profile;
    if (opts.profile)
      llvm::errs() << llvm::format("lendle frontend: cfg build %.3fs, lowering %.3fs\n",
                                   cfgTime, lowerTime - cfgTime);
    lendle_check(&T.tu, &o);
    E.flush();
  }
};

} // namespace

std::unique_ptr<ASTConsumer> makeConsumer(CompilerInstance &CI,
                                          std::shared_ptr<PragmaInfo> PI, Options opts) {
  return std::make_unique<Consumer>(std::move(PI), opts);
}

} // namespace lendle
