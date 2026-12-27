// lendle --dump-ir: print the IR a translation unit was lowered to.
#include <stdio.h>
#include <stdlib.h>

#include "core.h"

static const char *ref(static) const kind_names[] = {
    "other", "var", "member", "unary", "index", "icast", "ecast", "binary", "cond",
    "call", "string", "initlist", "complit", "scalar", "implicit", "full", "decl", "return"};
static const char *ref(static) const unop_names[] = {"other", "&", "*", "incdec"};
static const char *ref(static) const binop_names[] = {"other", "=", "op=", ",", "+-", "==", "!="};
static const char *ref(static) const cast_names[] = {
    "other", "ltor", "decay", "null", "func", "noop", "lbitcast", "bitcast", "ptrtoint", "ptrtobool"};
static const char *ref(static) const pk_names[] = {"", "own", "ref", "mut", "raw"};
static const char *ref(static) const rel_names[] = {"?", "==", "!=", "<", "<=", ">", ">="};

#define NAME(tab, i) ir_str(strs_of(tab, sizeof tab / sizeof tab[0]), (uint32_t)(i))

static const char *ref(static) str(const struct lendle_tu *tu, lendle_id s) {
  return s >= 0 && (uint32_t)s < tu->strs.n ? ir_str(tu->strs, s) : "";
}

static void print_list(const struct lendle_tu *tu, struct lendle_list l, bool strings) {
  for (uint32_t i = 0; i < l.n; i++) {
    if (strings)
      printf("%s%s", i ? "," : "", str(tu, ir_id(l, i)));
    else
      printf("%s%d", i ? " " : "", ir_id(l, i));
  }
}

static void print_type(const struct lendle_tu *tu, lendle_id t) {
  if (t < 0) {
    printf("-");
    return;
  }
  const struct lendle_type *ty = ir_type(tu->types, t);
  printf("t%d", t);
  if (ty->is_array)
    printf("[]");
  if (ty->is_ptr) {
    printf(" ptr");
    if (ty->kind)
      printf(" %s", NAME(pk_names, ty->kind));
    if (ty->lt >= 0)
      printf("(%s)", str(tu, ty->lt));
    if (ty->pointee_const)
      printf(" const");
    if (ty->fn_ptr)
      printf(" fn");
    if (ty->is_clear)
      printf(" clear");
    if (ty->when)
      printf(" %s", ty->when == LENDLE_WHEN_OK ? "on_ok" : "on_err");
  }
  if (ty->rec >= 0)
    printf(" struct %s", str(tu, ir_record(tu->records, ty->rec)->name));
  if (ty->args.n) {
    printf("<");
    print_list(tu, ty->args, true);
    printf(">");
  }
}

static void print_node(const struct lendle_tu *tu, const struct lendle_fn *fn, lendle_id id) {
  const struct lendle_node *n = ir_node(fn->nodes, id);
  printf("n%d %s", id, NAME(kind_names, n->kind));
  switch (n->kind) {
  case LENDLE_N_VAR:
    printf(" v%d", n->var);
    break;
  case LENDLE_N_MEMBER:
    printf(" n%d%s%s", n->a, n->op ? "->" : ".",
           n->field >= 0 ? str(tu, ir_field(tu->fields, n->field)->name) : "?");
    break;
  case LENDLE_N_UNARY:
    printf(" %s n%d", NAME(unop_names, n->op), n->a);
    break;
  case LENDLE_N_INDEX:
  case LENDLE_N_COMPLIT:
    printf(" n%d", n->a);
    if (n->var >= 0)
      printf(" v%d", n->var);
    break;
  case LENDLE_N_FULL:
    printf(" n%d", n->a);
    break;
  case LENDLE_N_ICAST:
  case LENDLE_N_ECAST:
    printf(" %s n%d", NAME(cast_names, n->op), n->a);
    if (n->free_sig >= 0)
      printf(" arg-of %s", str(tu, ir_sig(tu->sigs, n->free_sig)->name));
    break;
  case LENDLE_N_BINARY:
    printf(" n%d %s n%d", n->a, NAME(binop_names, n->op), n->b);
    break;
  case LENDLE_N_COND:
    printf(" ? n%d : n%d", n->a, n->b);
    break;
  case LENDLE_N_CALL:
    printf(" %s(", n->sig >= 0 ? str(tu, ir_sig(tu->sigs, n->sig)->name) : "<fnptr>");
    for (uint32_t i = 0; i + 1 < n->list.n; i += 2)
      printf("%sn%d", i ? " " : "", ir_id(n->list, i));
    printf(")");
    break;
  case LENDLE_N_INITLIST:
    printf(" {");
    print_list(tu, n->list, false);
    printf("}");
    break;
  case LENDLE_N_DECL:
    for (uint32_t i = 0; i + 1 < n->list.n; i += 2)
      printf(" v%d=n%d", ir_id(n->list, i), ir_id(n->list, i + 1));
    break;
  case LENDLE_N_RETURN:
    if (n->a >= 0)
      printf(" n%d", n->a);
    break;
  default:
    break;
  }
  if (n->flags & LENDLE_F_NPC)
    printf(" npc");
  if (n->flags & LENDLE_F_ASSIGN_LHS)
    printf(" lhs");
  if (n->flags & LENDLE_F_DEREF_BASE)
    printf(" deref-base");
  if (n->flags & LENDLE_F_DISCARDED)
    printf(" discarded");
  if (n->flags & LENDLE_F_ICONST)
    printf(" =%lld", (long long)n->ival);
  if (n->flags2 & LENDLE_F2_KONST)
    printf(" konst %lld", (long long)n->ival);
  if (n->flags2 & LENDLE_F2_LOOP)
    printf(" loop %lld..%lld", (long long)n->ilo, (long long)n->ival);
  if (n->type >= 0) {
    printf("  : ");
    print_type(tu, n->type);
  }
  printf("  @%u\n", n->loc);
}

static void print_fn(const struct arena *A, const struct lendle_tu *tu,
                     const struct lendle_fn *fn) {
  printf("\nfn %s (sig %d) params:", str(tu, fn->name), fn->sig);
  for (uint32_t i = 0; i < fn->params.n; i++)
    printf(" v%d", ir_id(fn->params, i));
  printf("  entry B%d exit B%d%s", fn->entry, fn->exit, fn->bounds ? " bounds" : "");
  for (uint32_t i = 0; i < fn->impls.n; i++)
    printf(" slice_impl(%s)", str(tu, ir_record(tu->records, ir_id(fn->impls, i))->name));
  printf("\n");
  for (uint32_t v = 0; v < fn->vars.n; v++) {
    const struct lendle_var *var = ir_var(fn->vars, v);
    printf("  v%u %s%s%s%s : ", v, str(tu, var->name), var->param >= 0 ? " param" : "",
           var->local ? "" : " global", var->addr_taken ? " addr-taken" : "");
    print_type(tu, var->type);
    printf("  @%u\n", var->loc);
  }
  for (uint32_t b = fn->blocks.n; b-- > 0;) {
    const struct lendle_block *bb = ir_block(fn->blocks, b);
    printf("  B%u succs:", b);
    for (uint32_t i = 0; i < bb->succs.n; i++)
      printf(" %s%d", ir_id(bb->succs, i) >= 0 ? "B" : "", ir_id(bb->succs, i));
    printf(" preds:");
    for (uint32_t i = 0; i < bb->preds.n; i++)
      printf(" %s%d", ir_id(bb->preds, i) >= 0 ? "B" : "", ir_id(bb->preds, i));
    if (bb->null_node >= 0)
      printf("  null-test n%d (null when %s)", bb->null_node,
             bb->null_when_true ? "true" : "false");
    if (bb->no_return)
      printf("  noreturn");
    if (bb->cond_node >= 0 && bb->case_k.n && bb->case_kind.n) {
      printf("  switch n%d:", bb->cond_node);
      for (uint32_t i = 0; i < bb->succs.n; i++) {
        if (ir_byte(bb->case_kind, i) == 1)
          printf(" %lld", (long long)ir_i64(bb->case_k, i));
        else
          printf(" %s", ir_byte(bb->case_kind, i) == 2 ? "default" : "?");
      }
    } else if (bb->cond_node >= 0 && bb->cond_rel < 7) {
      printf("  status-test n%d %s %lld", bb->cond_node, NAME(rel_names, bb->cond_rel),
             (long long)bb->cond_k);
    }
    printf("\n");
    for (uint32_t i = 0; i < bb->elems.n; i++) {
      const struct lendle_elem *el = ir_elem(bb->elems, i);
      if (el->kind == LENDLE_E_END) {
        printf("    end v%d @%u%s\n", el->var, el->loc, el->triggered ? "" : " (untriggered)");
        continue;
      }
      printf("    ");
      print_node(tu, fn, el->node);
    }
  }
  printf("  operand nodes (not evaluated by an element of their own):\n");
  struct bools used = bools_znew(A, fn->nodes.n + 1);
  for (uint32_t b = 0; b < fn->blocks.n; b++)
    for (uint32_t i = 0; i < ir_block(fn->blocks, b)->elems.n; i++)
      if (ir_elem(ir_block(fn->blocks, b)->elems, i)->kind == LENDLE_E_STMT)
        *bools_at(&used, ir_elem(ir_block(fn->blocks, b)->elems, i)->node) = true;
  for (uint32_t id = 0; id < fn->nodes.n; id++)
    if (!bools_get(&used, id)) {
      printf("    ");
      print_node(tu, fn, (lendle_id)id);
    }
}

void lendle_dump_ir(const struct lendle_tu *tu) {
  printf("types:\n");
  for (uint32_t t = 0; t < tu->types.n; t++) {
    printf("  ");
    print_type(tu, (lendle_id)t);
    if (ir_type(tu->types, t)->pointee >= 0)
      printf("  -> t%d", ir_type(tu->types, t)->pointee);
    printf("\n");
  }
  printf("records:\n");
  for (uint32_t r = 0; r < tu->records.n; r++) {
    const struct lendle_record *rec = ir_record(tu->records, r);
    printf("  %s%s", str(tu, rec->name), rec->has_def ? "" : " (no definition)");
    if (rec->lts.n) {
      printf(" lifetimes(");
      print_list(tu, rec->lts, true);
      printf(")");
    }
    printf(" {");
    for (uint32_t i = 0; i < rec->fields.n; i++) {
      const struct lendle_field *f = ir_field(tu->fields, ir_id(rec->fields, i));
      printf(" %s: ", str(tu, f->name));
      print_type(tu, f->type);
      printf(";");
    }
    printf(" }");
    if (rec->slice_ptr >= 0 && rec->slice_len >= 0)
      printf(" slice(%s, %s)", str(tu, ir_field(tu->fields, rec->slice_ptr)->name),
             str(tu, ir_field(tu->fields, rec->slice_len)->name));
    printf("\n");
  }
  printf("signatures:\n");
  for (uint32_t s = 0; s < tu->sigs.n; s++) {
    const struct lendle_sig *sig = ir_sig(tu->sigs, s);
    printf("  s%u %s(", s, str(tu, sig->name));
    for (uint32_t i = 0; i < sig->params.n; i++) {
      printf("%s", i ? ", " : "");
      print_type(tu, ir_id(sig->params, i));
    }
    printf("%s) -> ", sig->variadic ? ", ..." : "");
    print_type(tu, sig->ret);
    printf("%s%s%s", sig->annotated ? "" : " (unannotated)", sig->mark ? " region_mark" : "",
           sig->release ? " region_release" : "");
    if (sig->ok_rel != LENDLE_REL_NONE && sig->ok_rel < 7)
      printf(" ok when %s %lld", NAME(rel_names, sig->ok_rel), (long long)sig->ok_k);
    static const char *ref(static) const alloc_names[] = {"", " alloc_like", " zalloc_like",
                                                           " realloc_like", " dealloc_like"};
    if (sig->alloc < 5)
      printf("%s", NAME(alloc_names, sig->alloc));
    printf("\n");
  }
  printf("declarations: %u\n", tu->decls.n);
  struct arena *A = arena_new();
  for (uint32_t i = 0; i < tu->fns.n; i++)
    print_fn(A, tu, ir_fn(tu->fns, i));
  arena_free(A);
}
