// r19 (curl trial): building a list through a tail cursor, where the add
// takes the string only on success (cookie_list() with
// Curl_slist_add_nodup; the trial marked the function unsafe). `char *own
// on_ok str` says so.
#include <stdlib.h>
#include "lendle.h"

struct sl {
  char *own data;
  struct sl *own next;
};
ok_if(0) int add_nodup(struct sl *own *plist, char *own on_ok str);
char *own fmt(int i);
void free_all(struct sl *own l);
struct sl *own build(int n) {
  struct sl *own list = NULL;
  struct sl *own *tail = &list;
  for (int i = 0; i < n; i++) {
    char *own line = fmt(i);
    if (!line) {
      free_all(list);
      return NULL;
    }
    if (add_nodup(tail, line)) {
      free(line);
      free_all(list);
      return NULL;
    }
    tail = &(*tail)->next;
  }
  return list;
}
