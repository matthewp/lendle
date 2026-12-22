// lendle: command line driver.
//
//   lendle [--debug] [--profile] [--dump-ir] file.c... [-- extra compiler flags]
//   lendle --version
//
// Each file is parsed as C23 with __LENDLE__ defined, so lendle.h turns
// the annotations into clang attributes.

#include "Frontend.h"

#include "clang/Frontend/FrontendAction.h"
#include "clang/Tooling/CompilationDatabase.h"
#include "clang/Tooling/Tooling.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/raw_ostream.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#ifdef __wasi__
#include <unistd.h>
#endif

using namespace clang;

#ifndef LENDLE_RESOURCE_DIR
#define LENDLE_RESOURCE_DIR ""
#endif
#ifndef LENDLE_VERSION
#define LENDLE_VERSION "dev"
#endif
#ifndef LENDLE_LLVM_VERSION
#define LENDLE_LLVM_VERSION "?"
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
  llvm::errs() << "usage: lendle [--debug] [--profile] [--dump-ir] file.c... [-- compiler flags]\n"
                  "       lendle --version\n";
}

// Clang's own headers (stddef.h, stdarg.h, ...). An installed lendle keeps
// them next to itself, in <prefix>/lib/clang/<major>, which is where clang
// looks by default; a build tree uses the LLVM it was built against.
static std::string resourceDir(const char *argv0) {
#ifdef __wasi__
  (void)argv0;
  return "/lendle/clang";
#endif
  std::string exe = llvm::sys::fs::getMainExecutable(argv0, (void *)&usage);
  if (!exe.empty()) {
    llvm::SmallString<256> dir(llvm::sys::path::parent_path(
        llvm::sys::path::parent_path(exe)));
    llvm::sys::path::append(dir, "lib", "clang");
    llvm::SmallString<256> ver(dir);
    llvm::sys::path::append(ver, llvm::StringRef(LENDLE_LLVM_VERSION).split('.').first);
    llvm::SmallString<256> probe(ver);
    llvm::sys::path::append(probe, "include", "stddef.h");
    if (llvm::sys::fs::exists(probe))
      return std::string(ver);
  }
  return LENDLE_RESOURCE_DIR;
}

// macOS keeps the C library headers in an SDK, which Apple's clang finds
// through xcrun; a plain Clang needs -isysroot (or SDKROOT) to see them.
static std::string macSDK(const std::vector<std::string> &flags) {
#ifdef __APPLE__
  for (const std::string &f : flags)
    if (f.rfind("-isysroot", 0) == 0 || f.rfind("--sysroot", 0) == 0)
      return "";
  const char *env = getenv("SDKROOT");
  if (env && *env)
    return "";
  std::string path;
  if (FILE *p = popen("xcrun --show-sdk-path 2>/dev/null", "r")) {
    char buf[1024];
    while (fgets(buf, sizeof buf, p))
      path += buf;
    pclose(p);
  }
  while (!path.empty() && (path.back() == '\n' || path.back() == '\r'))
    path.pop_back();
  return path;
#else
  (void)flags;
  return "";
#endif
}

#ifdef __wasi__
// The WebAssembly build carries its system headers inside it (tools/wasm/
// embed.py): Clang's own headers under /lendle/clang/include and musl's C
// library headers as a sysroot under /lendle/sysroot. They are mapped into
// the tool's virtual file system, so the wasm needs no header files on
// disk, and code is checked as x86_64 Linux code. A later --target,
// --sysroot or -resource-dir in the flags overrides these.
extern "C" {
struct lendle_vfile {
  const char *path;
  unsigned offset, size;
};
extern const struct lendle_vfile lendle_vfiles[];
extern const unsigned lendle_nvfiles;
extern const unsigned char lendle_vblob[];
}
static const char *wasiArgs[] = {"--target=x86_64-unknown-linux-musl",
                                 "--sysroot=/lendle/sysroot"};
#endif

int main(int argc, char **argv) {
#ifdef __wasi__
  // A WASI program starts in "/". The wrappers preopen the directory they
  // were run from under its own path and pass it as PWD, so relative and
  // absolute paths both mean what they mean outside.
  if (const char *pwd = getenv("PWD"))
    if (*pwd == '/' && chdir(pwd) != 0)
      llvm::errs() << "lendle: can't enter " << pwd << " (not preopened?)\n";
#endif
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
    } else if (!strcmp(argv[i], "--version")) {
      llvm::outs() << "lendle " << LENDLE_VERSION << " (LLVM "
                   << LENDLE_LLVM_VERSION
#ifdef __wasi__
                   << ", wasm32-wasi"
#endif
                   << ")\n";
      return 0;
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
#ifdef __wasi__
  args.insert(args.end(), std::begin(wasiArgs), std::end(wasiArgs));
#endif
  std::string res = resourceDir(argv[0]);
  if (!res.empty())
    args.push_back("-resource-dir=" + res);
  std::string sdk = macSDK(flags);
  if (!sdk.empty()) {
    args.push_back("-isysroot");
    args.push_back(sdk);
  }
  args.insert(args.end(), flags.begin(), flags.end());
  tooling::FixedCompilationDatabase DB(".", args);
  tooling::ClangTool Tool(DB, files);
#ifdef __wasi__
  for (unsigned i = 0; i < lendle_nvfiles; i++) {
    const lendle_vfile &f = lendle_vfiles[i];
    Tool.mapVirtualFile(f.path, llvm::StringRef((const char *)lendle_vblob + f.offset, f.size));
  }
#endif
  Factory F;
  F.opts = opts;
  return Tool.run(&F);
}
