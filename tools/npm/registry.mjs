#!/usr/bin/env node
// A minimal npm registry serving the package tarballs in one directory,
// for testing lendle's packages before they're published: npm, pnpm and
// Yarn resolve the optional dependencies from it as they would from
// npmjs.com (os, cpu, libc). Anything else is a 404, so nothing comes from
// the real registry. Read-only, no dependencies.
//
//   node tools/npm/registry.mjs DIR [PORT]
//
// Prints "registry http://127.0.0.1:PORT/" once it's listening (PORT 0, the
// default, picks a free one) and logs each tarball it serves to stderr.
import { createHash } from "node:crypto";
import { readdirSync, readFileSync, statSync } from "node:fs";
import { createServer } from "node:http";
import { join, resolve } from "node:path";
import { gunzipSync } from "node:zlib";

const dir = resolve(process.argv[2] ?? ".");
const port = Number(process.argv[3] ?? 0);

// package/package.json out of an npm tarball (ustar, as npm pack writes)
function manifest(tgz) {
  const tar = gunzipSync(tgz);
  for (let off = 0; off + 512 <= tar.length; ) {
    const h = tar.subarray(off, off + 512);
    if (h.every((b) => b === 0)) break;
    const str = (a, b) => h.subarray(a, b).toString("latin1").replace(/\0.*$/s, "");
    const name = (str(345, 500) ? str(345, 500) + "/" : "") + str(0, 100);
    const size = parseInt(str(124, 136).trim() || "0", 8);
    if (name === "package/package.json")
      return JSON.parse(tar.subarray(off + 512, off + 512 + size).toString("utf8"));
    off += 512 + Math.ceil(size / 512) * 512;
  }
  throw new Error("no package/package.json");
}

const packages = new Map(); // name -> { versions: { v: manifest }, time: { v: date }, files: { file: bytes } }
for (const f of readdirSync(dir).filter((f) => f.endsWith(".tgz"))) {
  const bytes = readFileSync(join(dir, f));
  const m = manifest(bytes);
  const p = packages.get(m.name) ?? { versions: {}, time: {}, files: {} };
  const file = `${m.name.replace(/^@[^/]+\//, "")}-${m.version}.tgz`;
  p.versions[m.version] = {
    ...m,
    _id: `${m.name}@${m.version}`,
    dist: {
      shasum: createHash("sha1").update(bytes).digest("hex"),
      integrity: "sha512-" + createHash("sha512").update(bytes).digest("base64"),
      tarball: `/${m.name}/-/${file}`, // made absolute per request
    },
  };
  p.time[m.version] = statSync(join(dir, f)).mtime.toISOString(); // "published"
  p.files[file] = bytes;
  packages.set(m.name, p);
}

const server = createServer((req, res) => {
  const url = decodeURIComponent(new URL(req.url, "http://x").pathname).slice(1);
  const base = `http://${req.headers.host}`;
  const tgz = url.match(/^(.+)\/-\/([^/]+\.tgz)$/);
  const p = packages.get(tgz ? tgz[1] : url);
  if (req.method !== "GET" && req.method !== "HEAD") {
    res.writeHead(405).end();
  } else if (tgz && p?.files[tgz[2]]) {
    console.error(`registry: ${tgz[2]}`);
    res.writeHead(200, { "content-type": "application/octet-stream" }).end(p.files[tgz[2]]);
  } else if (!tgz && p) {
    const versions = {};
    for (const [v, m] of Object.entries(p.versions))
      versions[v] = { ...m, dist: { ...m.dist, tarball: base + m.dist.tarball } };
    const latest = Object.keys(versions).at(-1);
    res.writeHead(200, { "content-type": "application/json" });
    const times = Object.values(p.time).sort();
    const time = { created: times[0], modified: times.at(-1), ...p.time };
    res.end(JSON.stringify({ name: url, "dist-tags": { latest }, versions, time }));
  } else {
    res.writeHead(404, { "content-type": "application/json" }).end('{"error":"not found"}');
  }
});
server.listen(port, "127.0.0.1", () => {
  console.log(`registry http://127.0.0.1:${server.address().port}/`);
});
