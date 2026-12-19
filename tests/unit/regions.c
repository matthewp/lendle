#include <stddef.h>
#include "lendle.h"
#pragma lendle checked

struct pool { char mem[1024]; size_t used; };
region_mark size_t pool_mark(const struct pool *ref(_) p);
region_release void pool_release(const struct pool *ref(_) p, size_t m);
char *mut(region) pool_alloc(const struct pool *ref(region) p, size_t n);
void use(const char *ref(_) s);

void nested_ok(const struct pool *ref(_) p) {
  size_t outer = pool_mark(p);
  char *mut(_) a = pool_alloc(p, 8);
  size_t inner = pool_mark(p);
  char *mut(_) b = pool_alloc(p, 8);
  use(b);
  pool_release(p, inner);
  use(a);                      // a belongs to the outer region: still fine
  pool_release(p, outer);
}

void release_outer_kills_inner(const struct pool *ref(_) p) {
  size_t outer = pool_mark(p);
  size_t inner = pool_mark(p);
  char *mut(_) b = pool_alloc(p, 8);
  pool_release(p, outer);      // expect-error: region released while 'b' still points into it
  use(b);
  (void)inner;
}

void inner_used_after(const struct pool *ref(_) p) {
  size_t m = pool_mark(p);
  char *mut(_) a = pool_alloc(p, 8);
  pool_release(p, m);          // expect-error: region released while 'a' still points into it
  use(a);
}

void base_region(const struct pool *ref(_) p) {
  char *mut(_) keep = pool_alloc(p, 8);   // no region open: lives as long as the pool
  size_t m = pool_mark(p);
  char *mut(_) tmp = pool_alloc(p, 8);
  use(tmp);
  pool_release(p, m);
  use(keep);
}

void double_release(const struct pool *ref(_) p) {
  size_t m = pool_mark(p);
  pool_release(p, m);
  pool_release(p, m);          // expect-error: region released by 'pool_release' is not open here
}

void unknown_mark(const struct pool *ref(_) p, size_t m) {
  pool_release(p, m);          // expect-error: cannot tell which region 'pool_release' releases
}

void branch_mark(const struct pool *ref(_) p, int c) {
  size_t m = 0;
  if (c)
    m = pool_mark(p);
  use("x");                    // expect-error: open regions differ
  if (c)
    pool_release(p, m);
}

void never_released(const struct pool *ref(_) p) {
  size_t m = pool_mark(p);     // expect-error: region opened here is still open when the function returns
  (void)m;
}

char *mut(region) leak_out(const struct pool *ref(region) p) {
  size_t m = pool_mark(p);
  char *mut(_) a = pool_alloc(p, 8);
  pool_release(p, m);          // expect-error: region released while 'a' still points into it
  return a;                    // expect-error: returning memory from a region opened in this function
}

void loop_ok(const struct pool *ref(_) p) {
  for (int i = 0; i < 3; i++) {
    size_t m = pool_mark(p);
    char *mut(_) s = pool_alloc(p, 16);
    use(s);
    pool_release(p, m);
  }
}
