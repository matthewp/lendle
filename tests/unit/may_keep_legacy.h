// A project header that opts out of checking: its declarations are
// trusted, but nothing says what they keep (may_keep.c).
#pragma once
#pragma lendle unsafe(file)

void legacy_store(char *p);
void legacy_print(const char *s);
