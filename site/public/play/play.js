// The playground page: a small editor (a textarea over a highlighted copy
// of its text), the examples menu, share links, and lendle, which runs in
// worker.js. This is the site's only script.
//
// A share link carries the code itself: #f=<file name>&c=<code>, where the
// code is deflate-raw compressed and base64url encoded.

const script = document.querySelector("script[data-version]");
const VERSION = script.dataset.version;
const BASE = `/play/lendle-${VERSION}`;
const WORKER = script.dataset.worker;
const TIMEOUT_MS = 60000;

const $ = (id) => document.getElementById(id);
const source = $("source");
const editor = $("editor");
const hl = editor.querySelector(".hl");
const lines = editor.querySelector(".lines");
const examples = $("examples");
const checkButton = $("check");
const shareButton = $("share");
const statusText = $("status-text");
const progress = $("progress");
const output = $("output");
const from = $("from");

let fileName = "example.c";
let marks = new Map(); // line -> "err" or "note", from the last check

// --- Highlighting, as the site's listings and terminal blocks are drawn ---

const KEYWORDS = new Set("if else for while do return break continue switch case default goto sizeof static const extern struct union enum typedef volatile inline true false NULL".split(" "));
const TYPES = new Set("void char short int long float double unsigned signed bool size_t FILE".split(" "));
const ANNOTATIONS = new Set("own ref mut uninit drop clear on_ok on_err ok_if ok_unless alloc_like zalloc_like realloc_like dealloc_like lifetimes LT region_mark region_release unsafe raw".split(" "));
const TOKEN = /(^[ \t]*#.*)|(\/\/.*)|(\/\*[\s\S]*?(?:\*\/|$(?![\s\S])))|("(?:\\.|[^"\\\n])*"?|'(?:\\.|[^'\\\n])*'?)|(\d[\w.]*)|([A-Za-z_]\w*)/gm;

const escape = (s) => s.replace(/[&<>"]/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;" })[c]);
const span = (cls, s) => `<span class=${cls}>${escape(s)}</span>`;

function highlightC(text) {
	let html = "", last = 0;
	for (const m of text.matchAll(TOKEN)) {
		let cls = m[1] ? "pp" : m[2] || m[3] ? "com" : m[4] ? "str" : m[5] ? "num" : null;
		if (m[6]) cls = ANNOTATIONS.has(m[6]) ? "ann" : KEYWORDS.has(m[6]) ? "kw" : TYPES.has(m[6]) ? "ty" : null;
		if (!cls) continue;
		html += escape(text.slice(last, m.index)) + span(cls, m[0]);
		last = m.index + m[0].length;
	}
	return html + escape(text.slice(last));
}

const message = (s) => s.split(/('[^']*')/).map((p, i) => (i % 2 ? span("q", p) : escape(p))).join("");

// One line of lendle's output. A location becomes a link to that place in
// the editor.
function diagnosticLine(line) {
	let m = line.match(/^([^ :]+):(\d+):(\d+): (error|fatal error|warning|note):(.*)$/);
	if (m) {
		const [, file, ln, col, kind, rest] = m;
		const cls = kind === "note" ? "note" : kind === "warning" ? "warn" : "err";
		const loc = escape(`${file}:${ln}:${col}:`);
		const link = file === fileName
			? `<a class=loc href="#L${ln}" data-line=${ln} data-col=${col}>${loc}</a>`
			: `<span class=loc>${loc}</span>`;
		return `${link} ${span(cls, kind + ":")}${message(rest)}`;
	}
	m = line.match(/^( *\d+ \|)(.*)$/) || line.match(/^( *\|)(.*)$/);
	if (m) return span("gut", m[1]) + (/\d/.test(m[1]) ? highlightC(m[2]) : span("caret", m[2]));
	if (/ generated\.$/.test(line) || line.startsWith("Error while processing")) return span("sum", line);
	return escape(line);
}

// --- The editor ---------------------------------------------------------

function render() {
	const text = source.value;
	// A final newline needs something after it to take up a line, as it
	// does in the textarea.
	hl.innerHTML = highlightC(text) + (text === "" || text.endsWith("\n") ? " " : "");
	const n = text.split("\n").length;
	let nums = "";
	for (let i = 1; i <= n; i++) {
		const mark = marks.get(i);
		nums += mark ? `<span class=${mark}>${i}</span>\n` : `${i}\n`;
	}
	lines.innerHTML = nums;
}

function setCode(text, name) {
	source.value = text;
	fileName = name;
	marks = new Map();
	render();
	editor.scrollTop = editor.scrollLeft = 0;
}

// Where the example comes from: a link to it in the guide or on the home
// page.
function showFrom() {
	const opt = examples.selectedOptions[0];
	const href = opt && opt.dataset.href;
	if (!href) {
		from.textContent = "";
	} else if (href.startsWith("/guide")) {
		const parts = opt.textContent.split(" \u00b7 ");
		const title = parts.length > 1 ? parts.pop() : opt.parentElement.label;
		from.innerHTML = `From the guide: <a href="${escape(href)}">${escape(title)}</a>`;
	} else {
		from.innerHTML = `From <a href="${escape(href)}">the home page</a>`;
	}
}

function pickExample() {
	const opt = examples.selectedOptions[0];
	if (!opt || opt.value === "0") return;
	setCode($("example-" + opt.value).content.textContent, opt.dataset.file);
	showFrom();
	history.replaceState(null, "", location.pathname);
	check();
}

source.addEventListener("input", () => {
	marks = new Map();
	render();
	if (examples.value !== "0") {
		examples.value = "0";
		showFrom();
	}
});

source.addEventListener("keydown", (e) => {
	// Tab indents; after Escape, it leaves the editor as usual.
	if (e.key === "Escape") source.dataset.escaped = "1";
	else if (e.key === "Tab" && !e.shiftKey && !e.ctrlKey && !e.metaKey && !e.altKey && !source.dataset.escaped) {
		e.preventDefault();
		document.execCommand("insertText", false, "  ") ||
			source.setRangeText("  ", source.selectionStart, source.selectionEnd, "end");
		render();
	}
	if (e.key !== "Escape") delete source.dataset.escaped;
});

document.addEventListener("keydown", (e) => {
	if (e.key === "Enter" && (e.ctrlKey || e.metaKey)) {
		e.preventDefault();
		check();
	}
});

// Jump to a diagnostic's place in the code.
output.addEventListener("click", (e) => {
	const a = e.target.closest("a[data-line]");
	if (!a) return;
	e.preventDefault();
	const ln = +a.dataset.line, col = +a.dataset.col;
	const text = source.value.split("\n");
	let at = 0;
	for (let i = 0; i < ln - 1 && i < text.length; i++) at += text[i].length + 1;
	at += Math.min(col - 1, (text[ln - 1] || "").length);
	source.focus({ preventScroll: true });
	source.setSelectionRange(at, at);
	const lh = parseFloat(getComputedStyle(source).lineHeight) || 20;
	const top = (ln - 1) * lh;
	editor.scrollTop = Math.max(0, top - editor.clientHeight / 3);
	editor.scrollIntoView({ block: "nearest", behavior: "smooth" });
});

examples.addEventListener("change", pickExample);

// --- Share links --------------------------------------------------------

async function pipe(bytes, stream) {
	return new Uint8Array(await new Response(new Blob([bytes]).stream().pipeThrough(stream)).arrayBuffer());
}

function toBase64url(bytes) {
	let s = "";
	for (let i = 0; i < bytes.length; i += 0x8000) s += String.fromCharCode(...bytes.subarray(i, i + 0x8000));
	return btoa(s).replace(/\+/g, "-").replace(/\//g, "_").replace(/=+$/, "");
}

function fromBase64url(s) {
	const bin = atob(s.replace(/-/g, "+").replace(/_/g, "/"));
	return Uint8Array.from(bin, (c) => c.charCodeAt(0));
}

async function shareLink() {
	const packed = await pipe(new TextEncoder().encode(source.value), new CompressionStream("deflate-raw"));
	const url = `${location.origin}${location.pathname}#f=${encodeURIComponent(fileName)}&c=${toBase64url(packed)}`;
	history.replaceState(null, "", url);
	try {
		await navigator.clipboard.writeText(url);
		say("Link copied: it has your code in it.");
	} catch {
		say("The address bar has a link with your code in it.");
	}
}

shareButton.addEventListener("click", () => shareLink().catch((e) => say("Couldn't make a link: " + e.message)));

// The code in the address, if there is any.
async function fromHash() {
	const params = new URLSearchParams(location.hash.slice(1));
	const code = params.get("c");
	if (code === null) return false;
	const name = params.get("f") || "";
	try {
		const text = new TextDecoder().decode(await pipe(fromBase64url(code), new DecompressionStream("deflate-raw")));
		setCode(text, /^[\w.-]+\.[ch]$/.test(name) ? name : "example.c");
		examples.value = "0";
		showFrom();
		return true;
	} catch {
		say("That link's code couldn't be read; showing an example instead.");
		return false;
	}
}

window.addEventListener("hashchange", async () => {
	if (await fromHash()) check();
});

// --- lendle ---------------------------------------------------------------

let worker = null;
let compiled = null; // the compiled module, kept to restart the worker
let ready = false;
let pending = null; // {id, timer} of the check in progress
let wanted = false; // a check was asked for before lendle was ready
let nextId = 1;
let loadStart = 0;

function say(text) {
	statusText.textContent = text;
}

function mb(n) {
	return (n / 1e6).toFixed(1);
}

function startWorker() {
	ready = false;
	checkButton.disabled = true;
	worker = new Worker(WORKER);
	worker.onmessage = (e) => {
		const m = e.data;
		if (m.type === "progress") {
			progress.hidden = false;
			progress.max = m.size;
			progress.value = Math.min(m.got, m.size);
			say(`Downloading lendle ${VERSION}: ${mb(m.got)} of ${mb(m.size)} MB`);
		} else if (m.type === "ready") {
			compiled = m.module;
			ready = true;
			progress.hidden = true;
			checkButton.disabled = false;
			say(`lendle ${VERSION} is ready (loaded in ${((performance.now() - loadStart) / 1000).toFixed(1)} s).`);
			if (wanted) check();
		} else if (m.type === "result") {
			if (!pending || m.id !== pending.id) return;
			clearTimeout(pending.timer);
			pending = null;
			showResult(m);
		} else if (m.type === "error") {
			if (pending && m.id === pending.id) {
				clearTimeout(pending.timer);
				pending = null;
				checkButton.disabled = false;
				showOutput(`lendle stopped with an error: ${m.message}\n`, null);
				say("lendle stopped with an error.");
			} else {
				say(`lendle couldn't be loaded: ${m.message}`);
			}
		}
	};
	worker.onerror = (e) => say(`lendle couldn't be loaded: ${e.message || "the worker failed"}`);
	loadStart = performance.now();
	worker.postMessage({ type: "load", base: BASE, module: compiled });
}

function showOutput(html, status) {
	output.hidden = false;
	output.classList.toggle("pass", status === 0 && html === "");
	output.innerHTML =
		`<span class=ln><span class=prompt>$</span> <span class=cmd>${escape(`lendle ${fileName} -- -Iinclude`)}</span>\n</span>` + html;
}

function showResult({ output: text, status, ms }) {
	checkButton.disabled = false;
	marks = new Map();
	const body = text.replace(/\n$/, "").split("\n").map((l) => {
		const m = l.match(/^([^ :]+):(\d+):\d+: (error|fatal error|warning|note):/);
		if (m && m[1] === fileName && !(marks.get(+m[2]) === "err")) marks.set(+m[2], m[3] === "note" ? "note" : "err");
		return `<span class=ln>${diagnosticLine(l)}\n</span>`;
	});
	render();
	showOutput(text ? body.join("") : "", status);
	const errors = (text.match(/^\S+:\d+:\d+: (?:fatal )?error:/gm) || []).length;
	say(status === 0 && !text
		? `No errors. Checked in ${ms} ms.`
		: `${errors} ${errors === 1 ? "error" : "errors"}, exit status ${status}. Checked in ${ms} ms.`);
}

function check() {
	if (!ready) {
		wanted = true;
		return;
	}
	wanted = false;
	if (pending) return;
	const id = nextId++;
	checkButton.disabled = true;
	say("Checking…");
	// A check that never ends can only be stopped by stopping the worker.
	const timer = setTimeout(() => {
		worker.terminate();
		pending = null;
		showOutput(`lendle took more than ${TIMEOUT_MS / 1000} s and was stopped.\n`, null);
		startWorker();
	}, TIMEOUT_MS);
	pending = { id, timer };
	worker.postMessage({ type: "check", id, name: fileName, source: source.value });
}

checkButton.addEventListener("click", check);

// --- Start --------------------------------------------------------------

if (/Mac|iPhone|iPad/.test(navigator.platform)) {
	const key = document.querySelector(".keys kbd");
	if (key) key.textContent = "\u2318";
}

if (typeof WebAssembly !== "object" || typeof Worker !== "function") {
	say("This browser can't run the playground: it needs WebAssembly.");
} else {
	if (!(await fromHash())) {
		const opt = examples.selectedOptions[0];
		if (opt && opt.value !== "0") {
			setCode($("example-" + opt.value).content.textContent, opt.dataset.file);
			showFrom();
		} else render();
	}
	wanted = true; // check what's shown as soon as lendle is ready
	startWorker();
}
