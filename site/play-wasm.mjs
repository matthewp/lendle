// Puts the playground's lendle in public/play/, from the
// lendle-wasm32-wasi.tar.gz of a GitHub release (PLAY_VERSION in
// src/main.c): lendle.h as lendle-<version>.h, and lendle.wasm cut into
// parts, lendle-<version>-1.wasm, -2.wasm..., listed with its size in
// lendle-<version>.json.
//
// lendle.wasm is 33 MB, more than a static asset may be (25 MiB), hence
// the parts; play/worker.js joins them again as they download. Cloudflare
// compresses them on the way (brotli, about 8 MB in all). Storing them
// compressed doesn't work: Cloudflare compresses them again.
//
// vite.config.ts runs this before every build; it does nothing when the
// files are already there. Run it by hand with `node play-wasm.mjs`.
import { createHash } from "node:crypto";
import { execFileSync } from "node:child_process";
import { existsSync, mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";

const HERE = import.meta.dirname;
const REPO = "matthewp/lendle";
const ARCHIVE = "lendle-wasm32-wasi.tar.gz";
const MAX_PART = 24 * 1024 * 1024; // static assets may be up to 25 MiB

export function playVersion() {
	const main = readFileSync(join(HERE, "src", "main.c"), "utf8");
	const m = main.match(/^#define PLAY_VERSION "([^"]+)"/m);
	if (!m) throw new Error("src/main.c has no PLAY_VERSION");
	return m[1];
}

async function get(url) {
	const res = await fetch(url, { redirect: "follow" });
	if (!res.ok) throw new Error(`${url}: HTTP ${res.status}`);
	return Buffer.from(await res.arrayBuffer());
}

export async function playWasm(log = console.log) {
	const version = playVersion();
	const dir = join(HERE, "public", "play");
	const header = join(dir, `lendle-${version}.h`);
	const info = join(dir, `lendle-${version}.json`);
	if (existsSync(header) && existsSync(info)) {
		const { parts } = JSON.parse(readFileSync(info, "utf8"));
		if (parts.every((p) => existsSync(join(dir, p)))) return;
	}

	const base = `https://github.com/${REPO}/releases/download/v${version}`;
	log(`playground: fetching ${ARCHIVE} from lendle ${version}`);
	const [tarball, sums] = await Promise.all([get(`${base}/${ARCHIVE}`), get(`${base}/SHA256SUMS`)]);
	const want = sums.toString().split("\n").map((l) => l.split(/\s+\*?/)).find((f) => f[1] === ARCHIVE);
	const got = createHash("sha256").update(tarball).digest("hex");
	if (!want || want[0] !== got) throw new Error(`${ARCHIVE}: checksum does not match SHA256SUMS`);

	const tmp = mkdtempSync(join(tmpdir(), "lendle-play-"));
	try {
		writeFileSync(join(tmp, ARCHIVE), tarball);
		execFileSync("tar", ["-xzf", ARCHIVE], { cwd: tmp });
		const top = join(tmp, "lendle-wasm32-wasi");
		const raw = readFileSync(join(top, "lendle.wasm"));
		const count = Math.ceil(raw.length / MAX_PART);
		const size = Math.ceil(raw.length / count);
		const parts = [];
		mkdirSync(dir, { recursive: true });
		for (let i = 0; i < count; i++) {
			parts.push(`lendle-${version}-${i + 1}.wasm`);
			writeFileSync(join(dir, parts[i]), raw.subarray(i * size, (i + 1) * size));
		}
		writeFileSync(header, readFileSync(join(top, "include", "lendle.h")));
		// Written last: the others are complete once this is there.
		writeFileSync(info, JSON.stringify({ version, size: raw.length, parts }) + "\n");
		log(`playground: lendle.wasm (${raw.length} bytes) in ${count} parts`);
	} finally {
		rmSync(tmp, { recursive: true, force: true });
	}
}

if (import.meta.url === `file://${process.argv[1]}`) await playWasm();
