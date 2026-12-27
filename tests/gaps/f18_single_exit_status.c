// f18 FIXED (was a false positive): a status local whose constant differs
// on the two sides of a join is pending on the function's own test (a
// pseudo call site), so `return rc` is checked per outcome.
//
// f18 FALSE POSITIVE (as found): the single-exit style with a status local. A
// function with a status-correlated parameter (`T *own *uninit on_ok out`,
// `T *uninit on_ok`) has each `return` classified as success or failure.
// `return 0;` and `return -1;` are classified; `return rc;` is too when
// every path into it assigned rc the same way, or rc forwards a callee's
// status. But when `rc` starts as the failure value and is set to success
// next to the store (or the reverse, with `goto out`), the join of the
// two paths makes the return "either", and it is checked against both
// outcomes: '*out' is "not initialized before returning" AND "holds an
// owned pointer on a return that fails". The value of rc and the state of
// *out are correlated on every path; the checker joins them separately.
// This is the house style of curl (`CURLcode result = CURLE_OK; ... out:
// return result;`), the kernel, and most C with cleanup labels.
// Rust: the value travels with the status (`Result<String, E>`), so the
// correlation is the type: accepted.
// Matrix: `status_test__*` rows enumerate how a *caller* tests a status;
// `contract_out_on_ok` checks the body with constant returns only.
// Missing row: how the *body* returns its status (constant, status local
// assigned on each path, local joined at a cleanup label, forwarded
// callee status, `c ? 0 : -1`) x each on_ok / on_err effect.
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

// (not a bounds test: its indexing and pointer arithmetic go unchecked)
#pragma lendle no_bounds

struct pair {
  char *own key;
  char *own val;
};

// constant returns: understood
ok_if(0) int dup_const(char *own *uninit on_ok out, const char *s) {
  char *own tmp = strdup(s);
  if (!tmp)
    return -1;
  *out = tmp;
  return 0;
}

// (a) rc starts as failure, set next to the store
ok_if(0) int dup_rc(char *own *uninit on_ok out, const char *s) {
  int rc = -1;
  char *own tmp = strdup(s);
  if (tmp) {
    *out = tmp;
    rc = 0;
  }
  return rc;
}

// (b) goto out
ok_if(0) int dup_goto(char *own *uninit on_ok out, const char *s) {
  int rc = -1;
  char *own tmp = NULL;
  if (!*s)
    goto out;
  tmp = strdup(s);
  if (!tmp)
    goto out;
  *out = tmp;
  rc = 0;
out:
  return rc;
}

// (c) an enum status that starts as success (curl's shape), one cleanup label
typedef enum { E_OK = 0, E_NOMEM, E_BAD } err_t;
ok_if(E_OK) err_t pair_parse(struct pair *uninit on_ok p, const char *s) {
  err_t result = E_OK;
  char *own k = NULL, *own v = NULL;
  const char *eq = strchr(s, '=');
  if (!eq) {
    result = E_BAD;
    goto out;
  }
  k = strndup(s, (size_t)(eq - s));
  v = strdup(eq + 1);
  if (!k || !v) {
    result = E_NOMEM;
    goto out;
  }
  p->key = k;
  p->val = v;
  k = NULL;
  v = NULL;
out:
  free(k);
  free(v);
  return result;
}

// (d) a bool flag
ok_if(true) bool dup_flag(char *own *uninit on_ok out, const char *s) {
  bool ok = false;
  char *own tmp = strdup(s);
  if (tmp) {
    *out = tmp;
    ok = true;
  }
  return ok;
}

// The same correlation must not outlive the values it was about: these
// are still caught.
// the status set the wrong way round
ok_if(0) int bad_swap(char *own *uninit on_ok out, const char *s) {
  int rc = 0;
  char *own tmp = strdup(s);
  if (tmp) {
    *out = tmp;
    rc = -1;
  }
  return rc; // expect-error: '*out' is not initialized before returning // expect-error: '*out' holds an owned pointer on a return that fails
}
// rc set again after the join, apart from the store
ok_if(0) int bad_again(char *own *uninit on_ok out, const char *s, int d) {
  int rc = -1;
  char *own tmp = strdup(s);
  if (tmp) {
    *out = tmp;
    rc = 0;
  }
  rc = -1;
  if (d)
    rc = 0;
  return rc; // expect-error: '*out' is not initialized before returning // expect-error: '*out' holds an owned pointer on a return that fails
}
// a copy of the old status, returned after rc changes
ok_if(0) int bad_copy(char *own *uninit on_ok out, const char *s, int d) {
  int rc = -1;
  char *own tmp = strdup(s);
  if (tmp) {
    *out = tmp;
    rc = 0;
  }
  int r2 = rc;
  rc = -1;
  if (d)
    rc = 0;
  (void)rc;
  return r2; // expect-error: '*out' is not initialized before returning // expect-error: '*out' holds an owned pointer on a return that fails
}
// success with nothing stored on one path
ok_if(0) int bad_miss(char *own *uninit on_ok out, const char *s) {
  int rc = -1;
  char *own tmp = strdup(s);
  if (tmp) {
    *out = tmp;
    rc = 0;
  } else if (*s) {
    rc = 0;
  }
  return rc; // expect-error: '*out' is not initialized before returning
}
// tested status, then returned
ok_if(0) int good_tested(char *own *uninit on_ok out, const char *s) {
  int rc = -1;
  char *own tmp = strdup(s);
  if (tmp) {
    *out = tmp;
    rc = 0;
  }
  if (rc)
    return rc;
  return 0;
}

int main(void) {
  char *own a;
  if (dup_const(&a, "const") == 0) {
    puts(a);
    free(a);
  }
  if (dup_rc(&a, "rc") == 0) {
    puts(a);
    free(a);
  }
  if (dup_goto(&a, "goto") == 0) {
    puts(a);
    free(a);
  }
  if (dup_flag(&a, "flag")) {
    puts(a);
    free(a);
  }
  struct pair p;
  if (pair_parse(&p, "k=v") == E_OK) {
    printf("%s=%s\n", p.key, p.val);
    free(p.key);
    free(p.val);
  }
  return 0;
}
