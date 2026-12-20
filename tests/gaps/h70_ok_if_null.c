// h70 HOLE (and false positive): `ok_if(NULL)` on a function that returns
// a pointer is silently ignored. The convention "returns an error message
// (or error object), NULL on success" needs it, and `ok_if(0)` and
// `ok_if(nullptr)` do work. Spelled with the NULL macro, `((void *)0)`,
// the attribute's argument is neither an integer constant nor recognised
// as a null pointer constant, so the attribute is dropped without a
// diagnostic, and the built-in rule for pointer results takes over: "a
// pointer result succeeds when it isn't NULL", the exact opposite. Then
//   * the wrong caller (reads the out-parameter when an error came back)
//     and the wrong body (reports success without setting it) are accepted;
//   * the right caller and the right body are rejected.
// (With `ok_if(nullptr)` one false positive remains: `return "message";`
// in the body isn't classified as non-NULL, see parse_np.)
// Rust: fn parse(s: &str) -> Result<String, &'static str>; reading the
// value on the Err arm doesn't type-check (E0308 / E0425).
// Matrix: `status_test__*` and `contract_*_on_ok` use an int status with
// ok_if(0) throughout. Missing column: the status's type and spelling
// (int, bool, enum, pointer with the implicit rule, pointer with
// ok_if(NULL) / ok_if(nullptr) / ok_unless(NULL)), and a diagnostic for
// an ok_if argument that can't be evaluated.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"

// returns an error message, or NULL on success; *out is set on success
ok_if(NULL) const char *ref(static) parse(const char *in, char *own *uninit on_ok out);

// right: rejected
static void right(const char *in) {
  char *own v;
  const char *err = parse(in, &v);
  if (err) {
    puts(err);
    return; // known-fp: 'v' leaks
  }
  puts(v); // known-fp: use of uninitialized owned pointer 'v'
  free(v); // known-fp: use of uninitialized owned pointer 'v'
}

// wrong: accepted
static void wrong(const char *in) {
  char *own v;
  const char *err = parse(in, &v);
  if (err) {
    puts(v); // v was never set // known-gap: use of uninitialized owned pointer 'v'
    free(v);
    return;
  }
} // ...and on success v leaks // known-gap: 'v' leaks

// a wrong body: success without setting *out
ok_if(NULL) const char *ref(static) parse_lazy(const char *in, char *own *uninit on_ok out) {
  (void)in;
  (void)out;
  return NULL; // known-gap: '*out' is not initialized before returning
}

// the same contract spelled with nullptr is understood...
ok_if(nullptr) const char *ref(static) parse_np(const char *in, char *own *uninit on_ok out) {
  if (!*in)
    return "empty input"; // ...except that a string literal isn't known to be non-NULL // known-fp: '*out' is not initialized before returning
  *out = strdup(in);
  return nullptr;
}
static void right_np(const char *in) {
  char *own v;
  const char *err = parse_np(in, &v);
  if (err) {
    puts(err);
    return;
  }
  puts(v);
  free(v);
}

int main(int argc, char **argv) {
  (void)argv;
  if (argc == 1) {
    wrong(""); // parse fails: reads and frees an uninitialized pointer
  } else {
    right("ok");
    right_np("ok");
  }
  return 0;
}

ok_if(NULL) const char *ref(static) parse(const char *in, char *own *uninit on_ok out) {
  if (!*in)
    return "empty input"; // known-fp: '*out' is not initialized before returning
  *out = strdup(in);
  return NULL; // known-fp: '*out' holds an owned pointer on a return that fails
}
