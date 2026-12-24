#!/usr/bin/env node
// lendle from npm. Runs the native lendle from this system's platform
// package (lendle-linux-x64-gnu and so on, installed as optional
// dependencies) if there is one that can run here, and otherwise the
// WebAssembly build, lendle-wasm32-wasi, in this process. Both are the same
// lendle: the same options, output and exit statuses.
//
//   LENDLE_BINARY=path   run that lendle instead
//   LENDLE_WASM=1        run the WebAssembly build even if there's a native one
'use strict';
const { spawn, spawnSync } = require('node:child_process');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const { pathToFileURL } = require('node:url');

const args = process.argv.slice(2);
const include = path.join(__dirname, '..', 'include');

function fail(msg) {
  process.stderr.write(`lendle: ${msg}\n`);
  process.exit(127);
}

function locate(pkg, file) {
  try {
    const f = path.join(path.dirname(require.resolve(`${pkg}/package.json`)), file);
    return fs.existsSync(f) ? f : null;
  } catch {
    return null;
  }
}

// The Linux builds need glibc 2.35 or newer; musl and older glibc get wasm.
function glibcOK() {
  if (process.report) process.report.excludeNetwork = true;
  const v = process.report?.getReport?.().header?.glibcVersionRuntime;
  if (!v) return false;
  const [a, b] = v.split('.').map(Number);
  return a > 2 || (a === 2 && b >= 35);
}

// The FreeBSD build links LLVM 20 from FreeBSD's llvm20 package.
const LLVM20 = '/usr/local/llvm20/lib';
let hint = '';
function freebsdOK(exe) {
  const ok = ['libclang-cpp.so.20.1', 'libLLVM.so.20.1'].every((f) => fs.existsSync(path.join(LLVM20, f))) &&
    spawnSync(exe, ['--version'], { stdio: 'ignore' }).status === 0;
  if (!ok) hint = "lendle: libclang-cpp from llvm20 doesn't load, so this is the slower WebAssembly build; `pkg install llvm20` for the native one\n";
  return ok;
}

// this system's native package, if there is one
let pkg = null;
function native() {
  const { platform: p, arch: a } = process;
  if (p === 'linux' && (a === 'x64' || a === 'arm64') && glibcOK()) pkg = `lendle-linux-${a}-gnu`;
  else if (p === 'darwin' && a === 'arm64') pkg = 'lendle-darwin-arm64';
  else if (p === 'freebsd' && a === 'x64') pkg = 'lendle-freebsd-x64';
  const exe = pkg && locate(pkg, path.join('bin', 'lendle'));
  if (exe && p === 'freebsd' && !freebsdOK(exe)) return null;
  return exe;
}

function run(exe) {
  const child = spawn(exe, args, { stdio: 'inherit' });
  const forward = (sig) => () => { try { child.kill(sig); } catch {} };
  const sigs = ['SIGINT', 'SIGTERM', 'SIGHUP'];
  for (const s of sigs) process.on(s, forward(s));
  child.on('error', (e) => fail(`can't run ${exe}: ${e.message}`));
  child.on('exit', (code, sig) => {
    if (sig) {
      for (const s of sigs) process.removeAllListeners(s);
      process.kill(process.pid, sig);
      setTimeout(() => process.exit(128 + (os.constants.signals[sig] || 0)), 100);
    } else {
      process.exit(code ?? 1);
    }
  });
}

async function wasm() {
  const runner = locate('lendle-wasm32-wasi', 'lendle-wasm.mjs');
  if (!runner)
    fail(`no build of lendle for ${process.platform}-${process.arch} is installed. They come as optional ` +
         `dependencies (${pkg ? `${pkg} or ` : ''}lendle-wasm32-wasi): reinstall lendle without --omit=optional or --no-optional.`);
  if (Number(process.versions.node.split('.')[0]) < 22)
    fail(`the WebAssembly build of lendle needs Node 22 or newer; this is Node ${process.versions.node}`);
  process.stderr.write(hint);
  // the runner lets lendle see the current directory and these; add
  // lendle.h's, so -I to it works from anywhere
  const dirs = process.env.LENDLE_WASM_DIRS;
  process.env.LENDLE_WASM_DIRS = dirs ? `${dirs}${path.delimiter}${include}` : include;
  await import(pathToFileURL(runner).href);
}

const forced = process.env.LENDLE_WASM && process.env.LENDLE_WASM !== '0';
if (process.env.LENDLE_BINARY) run(process.env.LENDLE_BINARY);
else {
  const exe = forced ? null : native();
  if (exe) run(exe);
  else wasm().catch((e) => fail(e?.message ?? String(e)));
}
