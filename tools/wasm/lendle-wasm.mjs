#!/usr/bin/env node
// Run lendle.wasm (next to this file) with Node's WASI (Node 22 or later):
//
//   node lendle-wasm.mjs file.c -- -Iinclude
//
// lendle sees the current directory, under its real path, and the
// directories in LENDLE_WASM_DIRS (separated by colons, or semicolons on
// Windows). It runs in a worker thread, which can have the deep stack
// Clang's parser needs. The npm package lendle runs this too, by importing
// it, when there is no native lendle for the system.
import { readFile } from "node:fs/promises";
import { realpathSync } from "node:fs";
import { delimiter, resolve } from "node:path";
import { setFlagsFromString } from "node:v8";
import { Worker, isMainThread, workerData } from "node:worker_threads";

// WASI paths are POSIX paths. On Windows, C:\src is /c/src inside, both
// in the directories lendle sees and in its arguments (files, -I and the
// like), and backslashes become slashes.
const windows = process.platform === "win32";
function guestPath(p) {
  if (!windows) return p;
  p = p.replace(/\\/g, "/");
  return /^[A-Za-z]:\//.test(p) ? `/${p[0].toLowerCase()}${p.slice(2)}` : p;
}
function guestArg(a) {
  if (!windows) return a;
  a = a.replace(/\\/g, "/");
  return a.replace(/^(-[A-Za-z_-]*=?)?([A-Za-z]):\//, (_, pre, d) => `${pre ?? ""}/${d.toLowerCase()}/`);
}

if (isMainThread) {
  // V8 would compile all 30 MB of lendle.wasm up front, twice (baseline,
  // then optimized), which takes seconds on every run; lendle runs only a
  // little of it, briefly. Compiling functions as they are first called,
  // baseline only, is several times faster overall.
  setFlagsFromString("--wasm-lazy-compilation");
  setFlagsFromString("--liftoff-only");
  const dirs = [process.cwd()];
  for (const d of (process.env.LENDLE_WASM_DIRS || "").split(delimiter))
    if (d) dirs.push(realpathSync(resolve(d)));
  const w = new Worker(new URL(import.meta.url), {
    workerData: {
      args: process.argv.slice(2).map(guestArg),
      dirs: dirs.map((d) => [guestPath(d), d]),
      cwd: guestPath(process.cwd()),
    },
    resourceLimits: { stackSizeMb: 64 },
  });
  w.on("error", (e) => {
    console.error("lendle-wasm:", e?.message ?? e);
    process.exitCode = 70;
  });
  w.on("exit", (code) => {
    if (process.exitCode === undefined) process.exitCode = code;
  });
} else {
  // node:wasi warns that it is experimental; the warning isn't lendle's
  process.removeAllListeners("warning");
  const { WASI } = await import("node:wasi");
  const { args, dirs, cwd } = workerData;
  const preopens = {};
  for (const [guest, host] of dirs) preopens[guest] = host;
  const wasi = new WASI({
    version: "preview1",
    args: ["lendle", ...args],
    env: { PWD: cwd },
    preopens,
    returnOnExit: true,
  });
  const bytes = await readFile(new URL("./lendle.wasm", import.meta.url));
  const { instance } = await WebAssembly.instantiate(bytes, wasi.getImportObject());
  process.exit(wasi.start(instance));
}
