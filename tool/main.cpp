// lendle: command line driver.
//
//   lendle [--debug] [--profile] [--dump-ir] file.c... [-- extra compiler flags]
//
// Each file is parsed as C23 with __LENDLE__ defined, so lendle.h turns
// the annotations into clang attributes.

#include "Frontend.h"

#include "clang/Frontend/FrontendAction.h"
#include "clang/Tooling/CompilationDatabase.h"
#include "clang/Tooling/Tooling.h"
#include "llvm/Support/raw_ostream.h"

#include <cstring>

using namespace clang;

#ifndef LENDLE_RESOURCE_DIR
#define LENDLE_RESOURCE_DIR ""
#endif

namespace {
struct Action : ASTFrontendAction {
  std::shared_ptr<lendle::PragmaInfo> PI = std::make_shared<lendle::PragmaInfo>();
  lendle::Options opts;
  explicit Action(lendle::Options o) : opts(o) {}
  bool BeginSourceFileAction(CompilerInstance &CI) override {
    lendle::registerPragmas(CI.getPreprocessor(), PI);
    return true;
  }
  std::unique_ptr<ASTConsumer> CreateASTConsumer(CompilerInstance &CI,
                                                 StringRef) override {
    return lendle::makeConsumer(CI, PI, opts);
  }
};

struct Factory : tooling::FrontendActionFactory {
  lendle::Options opts;
  std::unique_ptr<FrontendAction> create() override {
    return std::make_unique<Action>(opts);
  }
};
} // namespace

static void usage() {
  llvm::errs() << "usage: lendle [--debug] [--profile] [--dump-ir] file.c... [-- compiler flags]\n";
}

int main(int argc, char **argv) {
  std::vector<std::string> files, flags;
  lendle::Options opts;
  bool afterDashes = false;
  for (int i = 1; i < argc; i++) {
    if (afterDashes) {
      flags.push_back(argv[i]);
    } else if (!strcmp(argv[i], "--")) {
      afterDashes = true;
    } else if (!strcmp(argv[i], "--debug")) {
      opts.debug = true;
    } else if (!strcmp(argv[i], "--dump-ir")) {
      opts.dumpIR = true;
    } else if (!strcmp(argv[i], "--profile")) {
      opts.profile = true;
    } else if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) {
      usage();
      return 0;
    } else if (argv[i][0] == '-' && argv[i][1] == 'D') {
      flags.push_back(argv[i]); // convenience: -DNAME before --
    } else if (argv[i][0] == '-' && argv[i][1] == 'I') {
      flags.push_back(argv[i]);
    } else {
      files.push_back(argv[i]);
    }
  }
  if (files.empty()) {
    usage();
    return 2;
  }
  std::vector<std::string> args = {"-std=c23", "-D__LENDLE__",
                                   "-Wno-unknown-pragmas",
                                   "-fno-color-diagnostics",
                                   // every borrow error counts: clang's default
                                   // limit of 20 would hide the rest (a later
                                   // -ferror-limit=N in the flags still wins)
                                   "-ferror-limit=0"};
  if (strlen(LENDLE_RESOURCE_DIR))
    args.push_back(std::string("-resource-dir=") + LENDLE_RESOURCE_DIR);
  args.insert(args.end(), flags.begin(), flags.end());
  tooling::FixedCompilationDatabase DB(".", args);
  tooling::ClangTool Tool(DB, files);
  Factory F;
  F.opts = opts;
  return Tool.run(&F);
}
