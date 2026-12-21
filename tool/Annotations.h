// Reading lendle.* annotations out of clang types and declarations.
#pragma once

#include "clang/AST/Attr.h"
#include "clang/AST/Decl.h"
#include "clang/AST/Expr.h"
#include "clang/AST/Type.h"

#include <string>
#include <vector>

namespace lendle {

// Pointer kind of one pointer level.
enum class PK { None, Own, Ref, Mut, Raw }; // the order of enum lendle_pk

// What we know about a declared type, from the outside in.
struct Ann {
  bool isPtr = false;       // outermost level (after arrays) is a pointer
  bool isArray = false;     // declared as an array of the thing described
  bool fnPtr = false;       // pointer to function (never needs annotations)
  PK kind = PK::None;       // ownership of the outermost pointer
  std::string lt;           // its lifetime name: "a", "_", "static", "region"
  std::string lt2;          // ref(x, return): the lifetime it leaves with
  bool pointeeConst = false;
  PK innerKind = PK::None;  // second level, for T *own *own and friends
  bool isUninit = false;    // T *uninit p: a mutable borrow of storage to initialize
  bool isDrop = false;      // T *drop p: a mutable borrow whose owned fields the callee releases
  bool isClear = false;     // T *clear p: ...and leaves null (the struct stays usable)
  int when = 0;             // on_ok (1) / on_err (2): the effect happens only then
  bool unknown = false;     // a pointer whose spelling lendle can't read (fail closed)
  bool mixed = false;       // raw together with another kind, an effect or a lifetime (an error)
  // Lifetime arguments of a struct, either the struct value itself or the
  // struct pointed to: struct LT(iter, a) it;  struct LT(iter, a) *mut(b) p;
  std::vector<std::string> args;
  bool argsElided = false; // args are the '_'s of a struct named without LT(...)
  const clang::RecordDecl *rec = nullptr; // that struct (value or pointee)

  bool isBorrow() const { return isPtr && (kind == PK::Ref || kind == PK::Mut); }
  bool isOwn() const { return isPtr && kind == PK::Own; }
};

Ann readAnn(clang::QualType T);

// The type one pointer/array level down, keeping sugar (and so annotations).
clang::QualType pointeeOf(clang::QualType T);

// lendle.lt list on a function or struct declaration ("a, b" split).
std::vector<std::string> declLifetimes(const clang::Decl *D);
bool hasDeclAnnotation(const clang::Decl *D, llvm::StringRef name);
const clang::AnnotateAttr *declAnnotation(const clang::Decl *D, llvm::StringRef name);

std::vector<std::string> splitList(llvm::StringRef s);

} // namespace lendle
