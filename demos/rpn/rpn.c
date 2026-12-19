// rpn: a reverse-Polish calculator on a linked-list stack.
//
//   echo "3 4 + p 5 * p dup * p show" | rpn
//
// Numbers are pushed; + - * / pop two and push the result; p prints the
// top, dup duplicates it, drop pops it, show prints the whole stack.
//
// Ownership: the stack owns its nodes through `next` pointers. pop moves a
// node out of the list (and must put the rest back), and freeing a node is
// only allowed once its `next` has been moved out.
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lendle.h"
#pragma lendle checked

struct node {
  long value;
  struct node *own next;
};

struct stack {
  struct node *own head;
  size_t depth;
};

static struct stack *own stack_new(void) {
  struct stack *own s = malloc(sizeof *s);
  if (!s) {
    perror("malloc");
    exit(1);
  }
  s->head = NULL;
  s->depth = 0;
  return s;
}

static void push(struct stack *mut(_) s, long v) {
  struct node *own n = malloc(sizeof *n);
  if (!n) {
    perror("malloc");
    exit(1);
  }
  n->value = v;
#ifndef BUG_PUSH_OVERWRITE
  n->next = s->head;
#endif
  s->head = n; // expect-error(BUG_PUSH_OVERWRITE): assigning to 's->head' leaks // expect-error(BUG_PUSH_OVERWRITE): cannot move 'n' while 'n->next' is moved out or uninitialized
  s->depth++;
}

static bool pop(struct stack *mut(_) s, long *mut(_) out) {
  if (!s->head)
    return false;
  struct node *own n = s->head;
#ifdef BUG_POP_LOSE_REST
  *out = n->value;
  free(n); // expect-error(BUG_POP_LOSE_REST): freeing 'n' leaks 'n->next', which it owns
  s->depth--;
  return true; // expect-error(BUG_POP_LOSE_REST): 's->head' is moved out of a borrowed struct
#else
  s->head = n->next;
#ifdef BUG_POP_UAF
  free(n);
  *out = n->value; // expect-error(BUG_POP_UAF): use of 'n' after it was freed
#else
  *out = n->value;
  free(n);
#endif
  s->depth--;
  return true;
#endif
}

static bool peek(const struct stack *ref(_) s, long *mut(_) out) {
  if (!s->head)
    return false;
  *out = s->head->value;
  return true;
}

static void show(const struct stack *ref(_) s) {
  printf("[%zu]", s->depth);
  for (const struct node *ref(_) n = s->head; n; n = n->next)
    printf(" %ld", n->value);
  printf("\n");
}

static void stack_free(struct stack *own s) {
  struct node *own n = s->head;
  while (n) {
#ifdef BUG_FREE_LOOP_UAF
    free(n); // expect-error(BUG_FREE_LOOP_UAF): freeing 'n' leaks 'n->next'
    n = n->next; // expect-error(BUG_FREE_LOOP_UAF): use of 'n' after it was freed
#else
    struct node *own next = n->next;
    free(n);
    n = next;
#endif
  }
  free(s);
}

static int binop(struct stack *mut(_) s, char op) {
  long a, b;
  if (!pop(s, &b) || !pop(s, &a)) {
    fprintf(stderr, "stack underflow at '%c'\n", op);
    return -1;
  }
  switch (op) {
  case '+': push(s, a + b); break;
  case '-': push(s, a - b); break;
  case '*': push(s, a * b); break;
  case '/':
    if (b == 0) {
      fprintf(stderr, "division by zero\n");
      return -1;
    }
    push(s, a / b);
    break;
  }
  return 0;
}

int main(void) {
  struct stack *own s = stack_new();
  char tok[64];
  while (scanf("%63s", tok) == 1) {
    long v;
    if (strchr("+-*/", tok[0]) && tok[1] == '\0') {
      if (binop(s, tok[0]) != 0) {
#ifndef BUG_LEAK_ON_ERROR
        stack_free(s);
#endif
        return 1; // expect-error(BUG_LEAK_ON_ERROR): 's' leaks
      }
    } else if (!strcmp(tok, "p")) {
      if (peek(s, &v))
        printf("%ld\n", v);
    } else if (!strcmp(tok, "dup")) {
      if (peek(s, &v))
        push(s, v);
    } else if (!strcmp(tok, "drop")) {
      pop(s, &v);
    } else if (!strcmp(tok, "show")) {
      show(s);
    } else {
      push(s, strtol(tok, NULL, 10));
    }
  }
#ifdef BUG_USE_AFTER_FREE_STACK
  stack_free(s);
  show(s); // expect-error(BUG_USE_AFTER_FREE_STACK): use of moved value 's'
#else
  show(s);
  stack_free(s);
#endif
  return 0;
}
