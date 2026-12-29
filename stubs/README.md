# Stub headers

Lendle has no contract for a library's functions unless the code says
what they do: a function it can't check may keep any pointer it is
given, and a pointer it returns is a plain pointer (`docs/core.md`,
"Calls lendle can't see"). These headers say it for a few common
libraries, as annotated redeclarations, so code that uses them is
checked without changing it:

    lendle app.c -- -include stubs/curl.h
    lendle app.c -- -include stubs/zlib.h

Don't put this directory on the include path: `<zlib.h>` would then find
the stub instead of zlib's header.

Each header starts with `#pragma lendle borrows`, so its plain
redeclarations say the function only borrows its pointers; `own` says
which return memory to free and which take it over. A function left out
keeps the default (it may keep what it is given).

`tests/stubs/` checks each one on code that uses the library, where the
library's header is installed.
