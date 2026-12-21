#include "Annotations.h"

using namespace clang;

namespace lendle {

std::vector<std::string> splitList(llvm::StringRef s) {
  std::vector<std::string> out;
  llvm::SmallVector<llvm::StringRef, 4> parts;
  s.split(parts, ',', -1, false);
  for (auto p : parts) {
    p = p.trim();
    if (!p.empty())
      out.push_back(p.str());
  }
  return out;
}

static std::string stringArg(Expr *E) {
  if (!E)
    return "";
  E = E->IgnoreParenImpCasts();
  if (auto *CE = dyn_cast<ConstantExpr>(E))
    E = CE->getSubExpr()->IgnoreParenImpCasts();
  if (auto *SL = dyn_cast<StringLiteral>(E))
    return SL->getString().str();
  return "";
}

// Peel sugar off T, collecting the annotate_type attributes on this level.
static QualType peel(QualType T, std::vector<const AnnotateTypeAttr *> *out) {
  while (!T.isNull()) {
    const Type *ty = T.getTypePtr();
    if (auto *AT = dyn_cast<AttributedType>(ty)) {
      if (out)
        if (auto *A = dyn_cast_or_null<AnnotateTypeAttr>(AT->getAttr()))
          out->push_back(A);
      T = AT->getModifiedType();
      continue;
    }
    // a parameter declared as an array (T p[], T p[N], T p[static N]) is
    // the pointer it decays to
    if (auto *AdT = dyn_cast<AdjustedType>(ty)) {
      T = AdT->getAdjustedType();
      continue;
    }
    if (auto *ET = dyn_cast<ElaboratedType>(ty)) {
      T = ET->getNamedType();
      continue;
    }
    if (auto *PT = dyn_cast<ParenType>(ty)) {
      T = PT->getInnerType();
      continue;
    }
    if (auto *MQ = dyn_cast<MacroQualifiedType>(ty)) {
      T = MQ->getUnderlyingType();
      continue;
    }
    if (auto *TT = dyn_cast<TypedefType>(ty)) {
      T = TT->getDecl()->getUnderlyingType();
      continue;
    }
    if (auto *TO = dyn_cast<TypeOfExprType>(ty)) {
      T = TO->getUnderlyingExpr()->getType();
      continue;
    }
    // typeof(T), typeof_unqual(T)
    if (auto *TO = dyn_cast<TypeOfType>(ty)) {
      T = TO->getUnmodifiedType();
      continue;
    }
    // C23 auto, __auto_type: the type deduced from the initializer, with
    // its sugar (so `auto p = (char *own)q` keeps the annotation)
    if (auto *DT = dyn_cast<DeducedType>(ty)) {
      if (DT->getDeducedType().isNull())
        break;
      T = DT->getDeducedType();
      continue;
    }
    // _Atomic(T *), T *_Atomic: tracked as the pointer it holds
    if (auto *AtT = dyn_cast<AtomicType>(ty)) {
      T = AtT->getValueType();
      continue;
    }
    if (auto *DcT = dyn_cast<DecltypeType>(ty)) {
      T = DcT->getUnderlyingType();
      continue;
    }
    if (auto *UT = dyn_cast<UsingType>(ty)) {
      T = UT->getUnderlyingType();
      continue;
    }
    if (auto *CA = dyn_cast<CountAttributedType>(ty)) {
      T = CA->desugar();
      continue;
    }
    if (auto *BT = dyn_cast<BTFTagAttributedType>(ty)) {
      T = BT->getWrappedType();
      continue;
    }
    break;
  }
  return T;
}

static void applyPtrAttrs(const std::vector<const AnnotateTypeAttr *> &attrs,
                          PK &kind, std::string &lt, bool *isUninit = nullptr,
                          bool *isDrop = nullptr, bool *isClear = nullptr,
                          int *when = nullptr, std::string *lt2 = nullptr,
                          bool *mixed = nullptr) {
  bool isRaw = false, other = false;
  for (auto *A : attrs) {
    llvm::StringRef an = A->getAnnotation();
    if (an == "lendle.raw")
      isRaw = true;
    else if (an.starts_with("lendle.") && an != "lendle.args")
      other = true;
  }
  if (mixed && isRaw && other)
    *mixed = true;
  for (auto *A : attrs) {
    llvm::StringRef n = A->getAnnotation();
    if (n == "lendle.on_ok" || n == "lendle.on_err") {
      if (when)
        *when = n == "lendle.on_ok" ? 1 : 2;
    } else if (n == "lendle.uninit" || n == "lendle.drop" || n == "lendle.clear") {
      // a mutable borrow (of the elided lifetime unless mut(a) says which)
      if (kind == PK::None) {
        kind = PK::Mut;
        lt = "_";
      }
      bool *flag = n == "lendle.uninit" ? isUninit : n == "lendle.drop" ? isDrop : isClear;
      if (flag)
        *flag = true;
    } else if (n == "lendle.raw") {
      kind = PK::Raw;
    } else if (n == "lendle.own") {
      kind = PK::Own;
    } else if (n == "lendle.ref" || n == "lendle.mut") {
      kind = n == "lendle.ref" ? PK::Ref : PK::Mut;
      lt = A->args_size() ? stringArg(*A->args_begin()) : "_";
      if (lt.empty())
        lt = "_";
      // ref(x, return): the lifetime it comes in with, and the one it
      // leaves with (more than two stay one name, which is undeclared)
      auto parts = splitList(lt);
      if (parts.size() == 2) {
        lt = parts[0];
        if (lt2)
          *lt2 = parts[1];
        else
          lt = parts[0] + ", " + parts[1];
      }
    }
  }
}

static void applyArgs(const std::vector<const AnnotateTypeAttr *> &attrs,
                      std::vector<std::string> &args) {
  for (auto *A : attrs)
    if (A->getAnnotation() == "lendle.args" && A->args_size())
      args = splitList(stringArg(*A->args_begin()));
}

QualType pointeeOf(QualType T) {
  T = peel(T, nullptr);
  if (T.isNull())
    return T;
  if (auto *PT = dyn_cast<PointerType>(T.getTypePtr()))
    return PT->getPointeeType();
  if (auto *AT = dyn_cast<ArrayType>(T.getTypePtr()))
    return AT->getElementType();
  return QualType();
}

// A struct with lifetime parameters named without LT(...) takes '_' for
// each, as in Rust's elision (struct holder == struct LT(holder, _)):
// fresh lifetimes in a signature, inferred in a function body, and an
// error in a struct field.
static void elideArgs(Ann &r) {
  if (r.rec && r.args.empty()) {
    r.args.assign(declLifetimes(r.rec).size(), "_");
    r.argsElided = !r.args.empty();
  }
}

Ann readAnn(QualType T) {
  Ann r;
  if (T.isNull())
    return r;
  std::vector<const AnnotateTypeAttr *> attrs;
  T = peel(T, &attrs);
  if (auto *AT = dyn_cast<ArrayType>(T.getTypePtr())) {
    Ann e = readAnn(AT->getElementType());
    e.isArray = true;
    return e;
  }
  // a pointer in sugar lendle doesn't know: read as the plain pointer it
  // is, and flagged, so a declaration of one is an error (fail closed)
  if (!isa<PointerType>(T.getTypePtr()) && T->isPointerType()) {
    Ann c = readAnn(T.getCanonicalType());
    c.unknown = true;
    return c;
  }
  if (auto *PT = dyn_cast<PointerType>(T.getTypePtr())) {
    r.isPtr = true;
    applyPtrAttrs(attrs, r.kind, r.lt, &r.isUninit, &r.isDrop, &r.isClear, &r.when, &r.lt2,
                  &r.mixed);
    QualType pe = PT->getPointeeType();
    r.pointeeConst = pe.getCanonicalType().isConstQualified();
    r.fnPtr = pe->isFunctionType();
    std::vector<const AnnotateTypeAttr *> pattrs;
    QualType inner = peel(pe, &pattrs);
    applyArgs(pattrs, r.args);
    if (!inner.isNull()) {
      if (isa<PointerType>(inner.getTypePtr())) {
        std::string dummy, dummy2;
        applyPtrAttrs(pattrs, r.innerKind, dummy, nullptr, nullptr, nullptr, nullptr, &dummy2);
      }
      r.rec = inner->getAsRecordDecl();
      elideArgs(r);
    }
    return r;
  }
  applyArgs(attrs, r.args);
  r.rec = T->getAsRecordDecl();
  elideArgs(r);
  return r;
}

std::vector<std::string> declLifetimes(const Decl *D) {
  std::vector<std::string> out;
  for (const Decl *R : D->redecls())
    for (auto *A : R->specific_attrs<AnnotateAttr>())
      if (A->getAnnotation() == "lendle.lt" && A->args_size())
        for (auto &s : splitList(stringArg(*A->args_begin())))
          if (std::find(out.begin(), out.end(), s) == out.end())
            out.push_back(s);
  return out;
}

const AnnotateAttr *declAnnotation(const Decl *D, llvm::StringRef name) {
  for (const Decl *R : D->redecls())
    for (auto *A : R->specific_attrs<AnnotateAttr>())
      if (A->getAnnotation() == name)
        return A;
  return nullptr;
}

bool hasDeclAnnotation(const Decl *D, llvm::StringRef name) {
  for (const Decl *R : D->redecls())
    for (auto *A : R->specific_attrs<AnnotateAttr>())
      if (A->getAnnotation() == name)
        return true;
  return false;
}

} // namespace lendle
