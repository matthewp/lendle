// bc-check core: an ASTConsumer, so it can also be wrapped as a plugin.
#pragma once

#include "clang/AST/ASTConsumer.h"
#include "clang/Basic/SourceLocation.h"
#include "clang/Frontend/CompilerInstance.h"
#include "clang/Lex/Preprocessor.h"

#include <memory>
#include <set>
#include <vector>

namespace bc {

// What the #pragma handlers saw while preprocessing.
struct PragmaInfo {
  std::set<clang::FileID> checkedFiles;            // #pragma bc checked
  std::vector<clang::SourceLocation> uncheckedLocs; // unchecked { ... }
};

struct Options {
  bool debug = false;   // dump per-function CFG states to stderr
  bool profile = false; // print where the time went to stderr
  bool dumpIR = false;  // print the IR instead of checking
  bool oldCore = false; // the original C++ analysis (until the C core matches)
};

void registerPragmas(clang::Preprocessor &PP, std::shared_ptr<PragmaInfo> PI);

std::unique_ptr<clang::ASTConsumer>
makeLoweringConsumer(clang::CompilerInstance &CI, std::shared_ptr<PragmaInfo> PI,
                     Options opts);

std::unique_ptr<clang::ASTConsumer>
makeConsumer(clang::CompilerInstance &CI, std::shared_ptr<PragmaInfo> PI,
             Options opts);

} // namespace bc
