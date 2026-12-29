// lendle frontend: pragmas and an ASTConsumer (so it can also be wrapped
// as a plugin) that lowers each translation unit to the C IR and runs the
// C checker core on it.
#pragma once

#include "clang/AST/ASTConsumer.h"
#include "clang/Basic/SourceLocation.h"
#include "clang/Frontend/CompilerInstance.h"
#include "clang/Lex/Preprocessor.h"

#include <memory>
#include <map>
#include <set>
#include <vector>

namespace lendle {

// What the #pragma handlers saw while preprocessing.
// Every file is checked except system headers and files marked unsafe.
struct PragmaInfo {
  std::set<clang::FileID> unsafeFiles;            // #pragma lendle unsafe(file)
  std::set<clang::FileID> boundsFiles;            // #pragma lendle bounds
  std::set<clang::FileID> noBoundsFiles;          // #pragma lendle no_bounds
  // #pragma lendle borrows: the files whose functions only borrow their
  // pointer arguments (the file the pragma is in, or the header it names)
  std::set<clang::FileID> borrowsFiles;
  std::set<const clang::FileEntry *> borrowsHeaders;
  std::vector<clang::SourceLocation> unsafeLocs;  // the unsafe / unchecked macros
  // for each, where the unsafe macro was written when that is inside
  // another macro's body (`#define SET(n, p) do { unsafe (n)->prev = (p); }
  // while (0)`: f27), as a spelling location; invalid otherwise
  std::vector<clang::SourceLocation> unsafeBody;
  // length of the macro name written there, when it isn't unsafe or
  // unchecked itself (#define MY_UNSAFE unsafe: f15)
  std::map<unsigned, unsigned> unsafeLen;
};

struct Options {
  bool debug = false;   // dump per-function CFG states to stderr
  bool profile = false; // print where the time went to stderr
  bool dumpIR = false;  // print the IR instead of checking
  bool bounds = true;   // check bounds (false: --no-bounds)
};

void registerPragmas(clang::Preprocessor &PP, std::shared_ptr<PragmaInfo> PI);

std::unique_ptr<clang::ASTConsumer>
makeConsumer(clang::CompilerInstance &CI, std::shared_ptr<PragmaInfo> PI,
             Options opts);

} // namespace lendle
