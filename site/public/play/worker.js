// The playground's checker: runs lendle.wasm, a WASI program, in this Web
// Worker. The page sends {type: "load", base} once, where base is
// "/play/lendle-<version>" (and module, if it already has one compiled),
// then {type: "check", id, name, source} for each check. The worker
// answers {type: "progress", got, size} while lendle.wasm downloads,
// {type: "ready", module}, and {type: "result", id, output, status, ms}.
//
// lendle sees one directory, /lendle-playground, holding the file being
// checked and include/lendle.h. Clang's own headers and the C library's
// are built into lendle.wasm, so nothing else is needed. The module is
// compiled once and instantiated fresh for every check, since a WASI
// program's main runs only once.

const ROOT = "/lendle-playground";
let module = null;
let header = null;

self.onmessage = async (e) => {
	const m = e.data;
	try {
		if (m.type === "load") await load(m);
		else if (m.type === "check") check(m);
	} catch (err) {
		self.postMessage({ type: "error", id: m.id, message: String((err && err.message) || err) });
	}
};

async function get(url) {
	const res = await fetch(url);
	if (!res.ok) throw new Error(`${url}: HTTP ${res.status}`);
	return res;
}

async function load({ base, module: compiled }) {
	const [info, h] = await Promise.all([get(base + ".json").then((r) => r.json()), get(base + ".h")]);
	header = new Uint8Array(await h.arrayBuffer());
	if (compiled) {
		module = compiled;
	} else {
		// lendle.wasm comes in parts (see play-wasm.mjs), fetched together
		// and read in order, as one stream. The browser undoes the
		// compression, so the count goes up to the full size.
		const dir = base.slice(0, base.lastIndexOf("/") + 1);
		const parts = info.parts.map((p) => get(dir + p));
		let i = 0, reader = null, got = 0;
		const joined = new ReadableStream({
			async pull(ctl) {
				for (;;) {
					if (!reader) {
						if (i === parts.length) return ctl.close();
						reader = (await parts[i++]).body.getReader();
					}
					const { done, value } = await reader.read();
					if (done) {
						reader = null;
						continue;
					}
					got += value.byteLength;
					self.postMessage({ type: "progress", got, size: info.size });
					return ctl.enqueue(value);
				}
			},
		});
		module = await WebAssembly.compileStreaming(
			new Response(joined, { headers: { "Content-Type": "application/wasm" } }));
	}
	self.postMessage({ type: "ready", module, version: info.version });
}

function check({ id, name, source }) {
	const t0 = performance.now();
	const fs = dir({
		[name]: new TextEncoder().encode(source),
		include: dir({ "lendle.h": header }),
	});
	const out = [];
	const wasi = new Wasi(["lendle", name, "--", "-Iinclude"], ["PWD=" + ROOT], { [ROOT]: fs }, out);
	const instance = new WebAssembly.Instance(module, { wasi_snapshot_preview1: wasi.imports });
	const status = wasi.start(instance);
	// lendle names files by their full path; show them as given, the way
	// the site's examples do.
	const output = new TextDecoder().decode(concat(out)).split(ROOT + "/").join("");
	self.postMessage({ type: "result", id, output, status, ms: Math.round(performance.now() - t0) });
}

function concat(chunks) {
	let n = 0;
	for (const c of chunks) n += c.length;
	const all = new Uint8Array(n);
	n = 0;
	for (const c of chunks) all.set(c, n), n += c.length;
	return all;
}

// A small in-memory WASI preview1, enough for lendle: read-only files in
// preopened directories, stdout and stderr collected together (as a
// terminal shows them), the clocks and random numbers. Everything else
// fails with an error code, never silently.

const E = { SUCCESS: 0, ACCES: 2, BADF: 8, EXIST: 20, INVAL: 28, ISDIR: 31, NOENT: 44, NOSYS: 52, NOTDIR: 54, NOTEMPTY: 55, NOTSUP: 58, PERM: 63, ROFS: 69, SPIPE: 70 };
const FT = { CHAR: 2, DIR: 3, FILE: 4 };

function dir(entries) {
	for (const [k, v] of Object.entries(entries))
		if (v instanceof Uint8Array) entries[k] = { kind: FT.FILE, data: v };
	return { kind: FT.DIR, entries };
}

class Exit { constructor(code) { this.code = code; } }

class Wasi {
	constructor(args, env, preopens, out) {
		this.args = args.map((a) => new TextEncoder().encode(a + "\0"));
		this.env = env.map((a) => new TextEncoder().encode(a + "\0"));
		this.out = out;
		// fd 0-2 are stdin, stdout, stderr; preopens follow from 3.
		this.fds = [{ std: 0 }, { std: 1 }, { std: 2 }];
		for (const [path, node] of Object.entries(preopens))
			this.fds.push({ node, preopen: path, pos: 0 });
		this.memory = null;
		this.imports = this.makeImports();
	}

	start(instance) {
		this.memory = instance.exports.memory;
		try {
			instance.exports._start();
			return 0;
		} catch (e) {
			if (e instanceof Exit) return e.code;
			throw e;
		}
	}

	get view() { return new DataView(this.memory.buffer); }
	get bytes() { return new Uint8Array(this.memory.buffer); }
	str(p, n) { return new TextDecoder().decode(this.bytes.subarray(p, p + n)); }

	lookup(fd, path) {
		const base = this.fds[fd];
		if (!base || !base.node) return { err: E.BADF };
		let node = base.node;
		for (const part of path.split("/")) {
			if (part === "" || part === ".") continue;
			if (node.kind !== FT.DIR) return { err: E.NOTDIR };
			if (part === "..") return { err: E.PERM }; // never above a preopen
			node = node.entries[part];
			if (!node) return { err: E.NOENT };
		}
		return { node };
	}

	// struct filestat: dev, ino, filetype, nlink, size, atim, mtim, ctim
	filestat(p, node) {
		const v = this.view;
		v.setBigUint64(p, 0n, true);
		v.setBigUint64(p + 8, BigInt(inode(node)), true);
		v.setUint8(p + 16, node.kind);
		v.setBigUint64(p + 24, 1n, true);
		v.setBigUint64(p + 32, BigInt(node.kind === FT.FILE ? node.data.length : 0), true);
		v.setBigUint64(p + 40, 0n, true);
		v.setBigUint64(p + 48, 0n, true);
		v.setBigUint64(p + 56, 0n, true);
	}

	makeImports() {
		const w = this;
		const list = (items) => ({
			sizes(countp, sizep) {
				w.view.setUint32(countp, items.length, true);
				w.view.setUint32(sizep, items.reduce((n, a) => n + a.length, 0), true);
				return E.SUCCESS;
			},
			get(ptrs, buf) {
				for (const a of items) {
					w.view.setUint32(ptrs, buf, true);
					w.bytes.set(a, buf);
					ptrs += 4;
					buf += a.length;
				}
				return E.SUCCESS;
			},
		});
		const args = list(w.args), env = list(w.env);
		const iovecs = (iovs, n) => {
			const r = [];
			for (let i = 0; i < n; i++)
				r.push([w.view.getUint32(iovs + i * 8, true), w.view.getUint32(iovs + i * 8 + 4, true)]);
			return r;
		};
		const readInto = (f, iovs, n, pos) => {
			let total = 0;
			for (const [p, len] of iovecs(iovs, n)) {
				const chunk = f.node.data.subarray(pos + total, pos + total + len);
				w.bytes.set(chunk, p);
				total += chunk.length;
				if (chunk.length < len) break;
			}
			return total;
		};
		const file = (fd) => {
			const f = w.fds[fd];
			if (!f) return null;
			return f;
		};
		return {
			args_sizes_get: args.sizes, args_get: args.get,
			environ_sizes_get: env.sizes, environ_get: env.get,
			clock_res_get(id, p) { w.view.setBigUint64(p, 1000n, true); return E.SUCCESS; },
			clock_time_get(id, prec, p) {
				const ns = id === 0
					? BigInt(Date.now()) * 1000000n
					: BigInt(Math.round(performance.now() * 1e6));
				w.view.setBigUint64(p, ns, true);
				return E.SUCCESS;
			},
			random_get(p, n) {
				for (let i = 0; i < n; i += 65536)
					crypto.getRandomValues(w.bytes.subarray(p + i, p + Math.min(n, i + 65536)));
				return E.SUCCESS;
			},
			proc_exit(code) { throw new Exit(code); },
			sched_yield() { return E.SUCCESS; },
			poll_oneoff() { return E.NOTSUP; },

			fd_write(fd, iovs, n, nwritten) {
				const f = file(fd);
				if (!f) return E.BADF;
				if (f.std !== 1 && f.std !== 2) return E.BADF;
				let total = 0;
				for (const [p, len] of iovecs(iovs, n)) {
					w.out.push(w.bytes.slice(p, p + len));
					total += len;
				}
				w.view.setUint32(nwritten, total, true);
				return E.SUCCESS;
			},
			fd_read(fd, iovs, n, nread) {
				const f = file(fd);
				if (!f) return E.BADF;
				if (f.std === 0) { w.view.setUint32(nread, 0, true); return E.SUCCESS; }
				if (!f.node || f.node.kind !== FT.FILE) return f.node ? E.ISDIR : E.BADF;
				const got = readInto(f, iovs, n, f.pos);
				f.pos += got;
				w.view.setUint32(nread, got, true);
				return E.SUCCESS;
			},
			fd_pread(fd, iovs, n, offset, nread) {
				const f = file(fd);
				if (!f || !f.node) return E.BADF;
				if (f.node.kind !== FT.FILE) return E.ISDIR;
				w.view.setUint32(nread, readInto(f, iovs, n, Number(offset)), true);
				return E.SUCCESS;
			},
			fd_seek(fd, offset, whence, p) {
				const f = file(fd);
				if (!f) return E.BADF;
				if (!f.node || f.node.kind !== FT.FILE) return f.node ? E.ISDIR : E.SPIPE;
				const base = whence === 0 ? 0 : whence === 1 ? f.pos : f.node.data.length;
				const pos = base + Number(offset);
				if (pos < 0) return E.INVAL;
				f.pos = pos;
				w.view.setBigUint64(p, BigInt(pos), true);
				return E.SUCCESS;
			},
			fd_tell(fd, p) {
				const f = file(fd);
				if (!f || !f.node) return E.BADF;
				w.view.setBigUint64(p, BigInt(f.pos), true);
				return E.SUCCESS;
			},
			fd_close(fd) {
				if (!w.fds[fd] || w.fds[fd].preopen) return E.BADF;
				w.fds[fd] = undefined;
				return E.SUCCESS;
			},
			// struct fdstat: filetype u8, flags u16, rights_base u64,
			// rights_inheriting u64. stdout and stderr say they can seek,
			// so isatty() is false and lendle prints no colours.
			fd_fdstat_get(fd, p) {
				const f = file(fd);
				if (!f) return E.BADF;
				const v = w.view;
				v.setUint8(p, f.node ? f.node.kind : FT.CHAR);
				v.setUint16(p + 2, 0, true);
				v.setBigUint64(p + 8, 0xffffffffffffffffn, true);
				v.setBigUint64(p + 16, 0xffffffffffffffffn, true);
				return E.SUCCESS;
			},
			fd_fdstat_set_flags(fd) { return file(fd) ? E.SUCCESS : E.BADF; },
			fd_filestat_get(fd, p) {
				const f = file(fd);
				if (!f) return E.BADF;
				w.filestat(p, f.node || { kind: FT.CHAR });
				return E.SUCCESS;
			},
			fd_prestat_get(fd, p) {
				const f = file(fd);
				if (!f || !f.preopen) return E.BADF;
				w.view.setUint8(p, 0);
				w.view.setUint32(p + 4, new TextEncoder().encode(f.preopen).length, true);
				return E.SUCCESS;
			},
			fd_prestat_dir_name(fd, p, n) {
				const f = file(fd);
				if (!f || !f.preopen) return E.BADF;
				w.bytes.set(new TextEncoder().encode(f.preopen).subarray(0, n), p);
				return E.SUCCESS;
			},
			// struct dirent: next u64, ino u64, namlen u32, type u8, then
			// the name. Entries are cut off when the buffer is full, as
			// the ABI allows; the caller asks again from that cookie.
			fd_readdir(fd, buf, len, cookie, used) {
				const f = file(fd);
				if (!f || !f.node) return E.BADF;
				if (f.node.kind !== FT.DIR) return E.NOTDIR;
				const names = [".", "..", ...Object.keys(f.node.entries)];
				const out = [];
				for (let i = Number(cookie); i < names.length; i++) {
					const name = new TextEncoder().encode(names[i]);
					const node = i < 2 ? f.node : f.node.entries[names[i]];
					const ent = new Uint8Array(24 + name.length);
					const v = new DataView(ent.buffer);
					v.setBigUint64(0, BigInt(i + 1), true);
					v.setBigUint64(8, BigInt(inode(node)), true);
					v.setUint32(16, name.length, true);
					v.setUint8(20, node.kind);
					ent.set(name, 24);
					out.push(ent);
				}
				const all = concat(out).subarray(0, len);
				w.bytes.set(all, buf);
				w.view.setUint32(used, all.length, true);
				return E.SUCCESS;
			},
			path_open(fd, dirflags, path, pathlen, oflags, rbase, rinherit, fdflags, newfd) {
				const r = w.lookup(fd, w.str(path, pathlen));
				const CREAT = 1, DIRECTORY = 2, EXCL = 4, TRUNC = 8;
				if (r.err === E.NOENT && oflags & CREAT) return E.ROFS;
				if (r.err) return r.err;
				if (oflags & EXCL) return E.EXIST;
				if (oflags & TRUNC) return E.ROFS;
				if (oflags & DIRECTORY && r.node.kind !== FT.DIR) return E.NOTDIR;
				// FD_WRITE is rights bit 6: there is nowhere to write
				if (rbase & 64n && r.node.kind === FT.FILE) return E.ROFS;
				w.fds.push({ node: r.node, pos: 0 });
				w.view.setUint32(newfd, w.fds.length - 1, true);
				return E.SUCCESS;
			},
			path_filestat_get(fd, flags, path, pathlen, p) {
				const r = w.lookup(fd, w.str(path, pathlen));
				if (r.err) return r.err;
				w.filestat(p, r.node);
				return E.SUCCESS;
			},
			path_readlink() { return E.INVAL; }, // nothing is a link
			path_create_directory() { return E.ROFS; },
			path_remove_directory() { return E.ROFS; },
			path_rename() { return E.ROFS; },
			path_symlink() { return E.ROFS; },
			path_unlink_file() { return E.ROFS; },
			path_filestat_set_times() { return E.ROFS; },
			fd_filestat_set_size() { return E.ROFS; },
			fd_filestat_set_times() { return E.ROFS; },
			fd_sync() { return E.SUCCESS; },
			fd_datasync() { return E.SUCCESS; },
			fd_advise() { return E.SUCCESS; },
			fd_allocate() { return E.ROFS; },
			fd_renumber() { return E.NOTSUP; },
			proc_raise() { return E.NOSYS; },
			sock_accept() { return E.NOTSUP; },
			sock_recv() { return E.NOTSUP; },
			sock_send() { return E.NOTSUP; },
			sock_shutdown() { return E.NOTSUP; },
		};
	}
}

// Stable inode numbers, so Clang can tell files apart.
const inodes = new WeakMap();
let nextInode = 1;
function inode(node) {
	if (!inodes.has(node)) inodes.set(node, nextInode++);
	return inodes.get(node);
}
