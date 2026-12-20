// The module's header: the contract is annotated here, once.
#include <stdbool.h>
#include <stddef.h>
#include "lendle.h"

struct sb {
  char *own s;
  size_t len;
};

void sb_init(struct sb *uninit b);            // fills every owned field
void sb_free(struct sb *drop b);              // releases every owned field
void sb_reset(struct sb *clear b);            // releases and leaves NULL
int sb_dup(const struct sb *b, char *own *uninit out); // always sets *out
ok_if(true) bool sb_adopt(struct sb *b, char *own on_ok s); // takes s only on success
