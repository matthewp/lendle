// Status-correlated effects: ok_if(K) / ok_unless(K) say what success is
// (the result == K, or != K); on_ok / on_err on a parameter make its effect
// happen only on that outcome. The caller learns which one happened from
// a test of the result, directly or through a status variable, and the
// callee is checked to do each effect only on its returns of that outcome.
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

// (not a bounds test: its indexing and pointer arithmetic go unchecked)
#pragma lendle no_bounds

enum code { OK, FAILED, MISSING };

// out-param written only on success
ok_if(OK) enum code get(int what, char *own *uninit on_ok out);
// pointer result: success is non-NULL unless said otherwise
char *own pop(char *own *uninit on_ok rest);
// takes p only on success (a bool true)
ok_if(true) bool give(char *own on_ok p);
// takes p only on failure
ok_if(0) int send_or_free(char *own on_err p);

int direct(void) {
  char *own d;
  if (get(1, &d) != OK)
    return -1;
  int n = (int)strlen(d);
  free(d);
  return n;
}

int through_var(void) {
  char *own d;
  enum code rc = get(1, &d);
  if (rc)
    return rc;
  free(d);
  return 0;
}

int goto_fail(void) {
  char *own a;
  char *own b;
  if (get(1, &a) != OK)
    goto fail;
  if (get(2, &b) != OK)
    goto fail_a;
  free(b);
  free(a);
  return 0;
fail_a:
  free(a);
fail:
  return -1;
}

int switched(void) {
  char *own d;
  switch (get(1, &d)) {
  case OK:
    free(d);
    return 0;
  case MISSING:
    return 1;
  default:
    return 2;
  }
}

int switched_var(void) {
  char *own d;
  enum code rc = get(1, &d);
  switch (rc) {
  case FAILED:
  case MISSING:
    return 1;
  default:
    break;
  }
  free(d);
  return 0;
}

int expected(void) {
  char *own d;
  if (__builtin_expect(get(1, &d) != OK, 0))
    return -1;
  free(d);
  return 0;
}

void pointer_result(void) {
  char *own rest;
  char *own head = pop(&rest);
  if (!head)
    return;
  free(head);
  free(rest);
}

void taken_on_ok(char *own p) {
  if (!give(p))
    free(p);
}

void taken_on_err(char *own p) {
  if (send_or_free(p) == 0)
    free(p); // the caller kept p on success
}

void not_checked(void) {
  char *own d;
  get(1, &d);
  free(d); // expect-error: use of uninitialized owned pointer 'd'
}

void wrong_branch(void) {
  char *own d;
  if (get(1, &d) == OK)
    return; // expect-error: 'd' leaks
}

void double_give(char *own p) {
  if (give(p))
    free(p); // expect-error: use of moved value 'p'
} // expect-error: owned parameter 'p' leaks

// past 255 status call sites in one function, outcomes aren't tracked: an
// on_ok effect is only "maybe" (not taken for sure, as it once was)
#define X4(x) x x x x
#define X256(x) X4(X4(X4(X4(x))))
void too_many_sites(char *own p) {
  X256(give(NULL);)
  if (!give(p))
    free(p); // expect-error: use of moved value 'p'
} // expect-error: owned parameter 'p' leaks

enum code other(void);
void stale(void) {
  char *own d;
  enum code rc = get(1, &d);
  rc = other(); // the status is lost
  if (rc)
    return; // expect-error: 'd' leaks
  free(d); // expect-error: use of uninitialized owned pointer 'd'
}

void addr_taken(void) {
  char *own d;
  enum code rc = get(1, &d);
  enum code *prc = &rc;
  if (*prc)
    return; // expect-error: 'd' leaks
  free(d); // expect-error: use of uninitialized owned pointer 'd'
}

// a chain of calls through one status variable (curl's `result =
// curlx_dyn_add(..); if(!result) result = curlx_dyn_add(..); if(result)
// goto fail;`): a decided failure joins the next call's outcome
struct dyn {
  char *own bufr;
  size_t len;
};
void dyn_init(struct dyn *uninit s);
ok_if(0) int dyn_add(struct dyn *clear on_err s, const char *str);
char *own dyn_take(struct dyn *clear s);

char *own chain(const char *a, int amp) {
  struct dyn d;
  int result;
  dyn_init(&d);
  result = dyn_add(&d, a);
  if (!result && amp)
    result = dyn_add(&d, "&");
  if (!result)
    result = dyn_add(&d, a);
  if (result)
    goto nomem;
  return dyn_take(&d);
nomem:
  return NULL;
}

char *own chain_not_status(const char *a, int x) {
  struct dyn d;
  int result;
  dyn_init(&d);
  result = dyn_add(&d, a);
  if (!result)
    result = x; // not a status
  if (result)
    return NULL; // expect-error: 'd.bufr' leaks
  return dyn_take(&d);
}

ok_if(0) int chain_forward(struct dyn *clear on_err d, const char *a) {
  int result = dyn_add(d, a);
  if (!result)
    result = dyn_add(d, a);
  return result;
}

// the call as the last operand of && or ||
char *own logical(const char *a, int n) {
  struct dyn d;
  dyn_init(&d);
  if (dyn_add(&d, a))
    return NULL;
  if (n && dyn_add(&d, "/"))
    return NULL;
  if (!n || dyn_add(&d, "x"))
    return NULL; // expect-error: 'd.bufr' leaks
  return dyn_take(&d);
}

// c ? f(&b) : g(&b) with the same test
ok_if(0) int dyn_addc(struct dyn *clear on_err s, char c);
char *own conditional(const char *p, char sep) {
  struct dyn d;
  dyn_init(&d);
  for (; *p; p++) {
    int result = (*p == sep) ? dyn_add(&d, "%2F") : dyn_addc(&d, *p);
    if (result)
      return NULL;
  }
  return dyn_take(&d);
}

void constant(void) {
  char *own d;
  enum code rc = get(1, &d);
  rc = OK;
  if (rc)
    return; // never taken: rc is OK
  free(d); // expect-error: use of uninitialized owned pointer 'd'
}

// a loop that appends until it fails, and `return result ? 1 : 0`
// (curl's dedotdotify)
size_t dyn_len(const struct dyn *s);
void dyn_free(struct dyn *clear s);
ok_if(0) int dedot(const char *in, int n, char *own *uninit on_ok outp) {
  struct dyn out;
  int result = 0;
  *outp = NULL;
  dyn_init(&out);
  while (n && !result) {
    result = dyn_add(&out, in);
    n--;
  }
  if (!result) {
    if (dyn_len(&out))
      *outp = dyn_take(&out);
    else {
      dyn_free(&out);
      *outp = strdup("");
      if (!*outp)
        return 1;
    }
  }
  return result ? 1 : 0;
}

// --- callee side

ok_if(0) int dup_ok(const char *s, char *own *uninit on_ok out) {
  char *own p = malloc(strlen(s) + 1);
  if (!p)
    return -1;
  strcpy(p, s);
  *out = p;
  return 0;
}

ok_if(0) int dup_fails_full(const char *s, char *own *uninit on_ok out) {
  char *own p = malloc(strlen(s) + 1);
  if (!p)
    return -1;
  strcpy(p, s);
  *out = p;
  return 1; // expect-error: '*out' holds an owned pointer on a return that fails
}

ok_if(0) int dup_skips(const char *s, char *own *uninit on_ok out) {
  if (!s)
    return 0; // expect-error: '*out' is not initialized before returning
  return dup_ok(s, out);
}

ok_if(0) int forward(const char *s, char *own *uninit on_ok out) {
  return dup_ok(s, out);
}

ok_if(0) int forward_var(const char *s, char *own *uninit on_ok out) {
  int rc = dup_ok(s, out);
  if (rc)
    return rc;
  return 0;
}

ok_if(0) int unknown_ret(const char *s, char *own *uninit on_ok out) {
  *out = strdup(s);
  return *out ? 0 : -1; // expect-error: '*out' holds an owned pointer on a return that fails
}

ok_if(true) bool give(char *own on_ok p) {
  if (strlen(p) > 3) {
    free(p);
    return true;
  }
  return false;
}

ok_if(true) bool give_wrong(char *own on_ok p) {
  free(p);
  return false; // expect-error: owned parameter 'p' is moved or freed, but the caller keeps it on a return that fails
}

ok_if(0) int send_or_free(char *own on_err p) {
  if (!*p) {
    free(p);
    return -1;
  }
  return 0;
}

char *own pop(char *own *uninit on_ok rest) {
  char *own head = malloc(4);
  if (!head)
    return NULL;
  *rest = malloc(4);
  if (!*rest) {
    free(head);
    return NULL;
  }
  return head;
}

// --- declarations

int no_pred(char *own on_ok p); // expect-error: 'no_pred' has on_ok or on_err parameters but doesn't return a pointer
ok_if(0) int no_effect(int *on_ok p); // expect-error: no_effect
