// Calls lendle can't see (docs/core.md): a function it has no contract for
// may keep the pointers it is given, so what it gets must live for the
// whole program, or be an owner, which moves in. C library functions only
// borrow, except the ones that keep a pointer (setvbuf, putenv,
// pthread_create, ...). A redeclaration with annotations, or #pragma
// lendle borrows on a header, says what a library does.
#define _GNU_SOURCE
#include <ifaddrs.h>
#include <netdb.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <time.h>
#include "lendle.h"
#include "may_keep_lib.h"
#include "may_keep_trusted.h"
#include "may_keep_legacy.h"

#pragma lendle borrows "may_keep_trusted.h"

static char gbuf[BUFSIZ];
static int gcount;

static void *worker(void *arg) {
  (void)arg;
  return NULL;
}

// --- C library functions that keep a pointer

void setvbuf_local(void) {
  char buf[BUFSIZ];
  setvbuf(stdout, buf, _IOFBF, sizeof buf); // expect-error: 'setvbuf' may keep this pointer after the call
}

void setvbuf_ok(void) {
  setvbuf(stdout, gbuf, _IOFBF, sizeof gbuf);
  setvbuf(stderr, NULL, _IONBF, 0);
  setbuf(stdout, malloc(BUFSIZ)); // an owner moves in
}

void setvbuf_owner(void) {
  char *buf = malloc(BUFSIZ);
  if (!buf)
    return;
  setvbuf(stdout, buf, _IOFBF, BUFSIZ);
  free(buf); // expect-error: use of moved value 'buf'
}

void putenv_borrow(char *s) {
  putenv(s); // expect-error: it points to a borrow with lifetime '_'
}

static char env_a[] = "A=1";

void putenv_ok(void) {
  putenv(env_a);
  char *s = strdup("B=2");
  if (s && putenv(s) != 0)
    free(s); // kept only when putenv succeeds
}

void putenv_unchecked(void) {
  char *s = strdup("B=2");
  if (s)
    putenv(s);
} // expect-error: 's' may leak

void putenv_then_free(void) {
  char *s = strdup("C=3");
  if (!s)
    return;
  putenv(s);
  free(s); // expect-error: use of moved value 's'
}

void thread_local_arg(pthread_t *t) {
  int counter = 0;
  pthread_create(t, NULL, worker, &counter); // expect-error: it points to local variable 'counter'
}

void thread_ok(pthread_t *t) {
  pthread_create(t, NULL, worker, &gcount);
  pthread_create(t, NULL, worker, NULL);
  int *n = malloc(sizeof *n);
  if (!n)
    return;
  if (pthread_create(t, NULL, worker, n) != 0)
    free(n); // no thread: still ours
}

int thread_started(pthread_t *t) {
  int *n = malloc(sizeof *n);
  if (!n)
    return -1;
  int rc = pthread_create(t, NULL, worker, n);
  if (rc == 0)
    free(n); // expect-error: use of moved value 'n'
  return rc; // expect-error: 'n' may leak
}

// the struct is copied, the pointer in it is kept
void timer_local(timer_t *id) {
  int ticks = 0;
  struct sigevent sev = {0};
  sev.sigev_notify = SIGEV_THREAD;
  sev.sigev_value.sival_ptr = &ticks;
  timer_create(CLOCK_MONOTONIC, &sev, id); // expect-error: it points to local variable 'ticks'
}

void epoll_ok(int ep, int fd) {
  struct epoll_event ev = {0};
  ev.events = EPOLLIN;
  ev.data.fd = fd;
  epoll_ctl(ep, EPOLL_CTL_ADD, fd, &ev);
}

// strtok keeps its string between calls
void strtok_local(void) {
  char line[] = "a b";
  for (char *t = strtok(line, " "); t; t = strtok(NULL, " ")) // expect-error: 'strtok' may keep this pointer
    puts(t);
}

// --- C library functions that return owned memory

void realpath_leak(const char *p) {
  char *full = realpath(p, NULL);
  if (!full)
    return;
  puts(full);
} // expect-error: 'full' leaks

void realpath_ok(const char *p) {
  char *full = realpath(p, NULL);
  if (full)
    puts(full);
  free(full);
  char buf[4096];
  if (realpath(p, buf))
    puts(buf);
}

int lookup(const char *host) {
  struct addrinfo hints = {0}, *res;
  if (getaddrinfo(host, "80", &hints, &res) != 0)
    return -1;
  int n = 0;
  for (struct addrinfo *a = res; a; a = a->ai_next)
    n++;
  freeaddrinfo(res);
  return n;
}

int lookup_leak(const char *host) {
  struct addrinfo hints = {0}, *res;
  if (getaddrinfo(host, "80", &hints, &res))
    return -1;
  return res->ai_family; // expect-error: 'res' leaks
}

// getifaddrs fails with -1: a result >= 0 is success
int interfaces(void) {
  struct ifaddrs *head;
  int n = 0;
  if (getifaddrs(&head) >= 0) {
    for (struct ifaddrs *i = head; i; i = i->ifa_next)
      n++;
    freeifaddrs(head);
  }
  return n;
}

int interfaces_eq(void) {
  struct ifaddrs *head;
  if (getifaddrs(&head) == 0) {
    int up = head != NULL;
    freeifaddrs(head);
    return up;
  }
  return 0;
}

int interfaces_err(void) {
  struct ifaddrs *head;
  if (getifaddrs(&head) == -1)
    return -1;
  freeifaddrs(head);
  return 0;
}

int interfaces_if(void) {
  struct ifaddrs *head;
  if (getifaddrs(&head))
    return -1;
  freeifaddrs(head);
  return 0;
}

int interfaces_leak(void) {
  struct ifaddrs *head;
  if (getifaddrs(&head) < 0)
    return -1;
  return head != NULL; // expect-error: 'head' leaks
}

// --- a library lendle has no contract for

void lib_calls(struct lib *h) {
  char buf[64];
  unsigned long got = 0;
  struct lib_point pt = {1, 2};
  struct lib_opts o = {"x", 1};
  lib_set_buf(h, buf);                // expect-error: 'lib_set_buf' may keep this pointer
  lib_set_name(h, "fine");            // const data that holds no pointers: only read
  lib_set_name(h, buf);               // (the same, from a local)
  lib_set_point(h, &pt);              // (likewise)
  lib_set_level(h, 3);                // a scalar
  lib_set_data(h, buf, sizeof buf);   // const void *: bytes, only read
  lib_set_opts(h, &o);                // expect-error: 'lib_set_opts' may keep this pointer
  lib_read(h, buf, sizeof buf, &got); // expect-error: local variable 'buf' // expect-error: local variable 'got'
  lib_on_event(h, NULL, gbuf);        // static data
  lib_close(h);                       // h is a handle: the library's own
}

void lib_handles(void) {
  struct lib *h = lib_open("x");
  if (!h)
    return;
  lib_set_buf(h, gbuf);
  lib_close(h);
}

// through `...`: kept unless a format attribute (or the C library) says
// it only reads them
void lib_variadic(struct lib *h) {
  char buf[16] = "x";
  char *own s = strdup("y");
  lib_setopt(h, 1, 10L);
  lib_setopt(h, 2, "literal");
  lib_setopt(h, 3, buf); // expect-error: 'lib_setopt' may keep the pointers passed in its '...'
  lib_log(h, "%s", buf);
  if (!s)
    return;
  lib_setopt(h, 4, s);
  free(s); // expect-error: use of moved value 's'
}

// an unsafe statement vouches for what the callee does with it
void lib_unsafe(struct lib *h) {
  char buf[64];
  unsafe lib_set_buf(h, buf);
  unsafe lib_setopt(h, 3, buf);
  lib_set_buf(h, NULL);
}

// a function pointer type from a system header is the same
void lib_callback(lib_cb cb) {
  char buf[8] = "";
  cb(NULL, buf); // expect-error: 'function pointer' may keep this pointer
}

// --- #pragma lendle borrows "may_keep_trusted.h": its functions only borrow

void trusted_header(struct tz *z) {
  unsigned char out[64];
  tz_inflate(z, out, sizeof out);
  tz_ctl(z, 1, out);
}

// --- an unsafe(file) header is trusted, and may keep what it is given

void legacy(void) {
  char buf[8] = "x";
  legacy_store(buf); // expect-error: 'legacy_store' may keep this pointer
  legacy_print(buf);
}

// --- a redeclaration says what a library function does: its pointers
// are borrows for the call unless annotated otherwise (own: it takes the
// owner; ref(static): it keeps the pointer for good)

void lib_fill(struct lib *h, char *buf, unsigned long n); // (plain: no claim)
void lib_fill(struct lib *h, char *mut(_) buf, unsigned long n);
void lib_attach(struct lib *h, char *own buf);
void lib_label(struct lib *h, const char *ref(static) label);
int lib_ctl(struct lib *mut(_) h, int op, ...);
char *own lib_dup(struct lib *h, const char *s);
void lib_release(void *own p);

void redeclared(struct lib *h) {
  char buf[16];
  lib_fill(h, buf, sizeof buf);
  char *own a = malloc(16);
  if (!a)
    return;
  lib_attach(h, a);
  free(a); // expect-error: use of moved value 'a'
  lib_label(h, "fine");
  lib_label(h, buf); // expect-error: a 'static' borrow is needed here
  lib_ctl(h, 1, buf); // expect-error: 'lib_ctl' may keep the pointers passed in its '...'
}

int dup_leak(struct lib *h, int quiet) {
  char *s = lib_dup(h, "x");
  if (!s)
    return -1;
  if (quiet)
    return 0; // expect-error: 's' leaks
  lib_release(s);
  return 1;
}
