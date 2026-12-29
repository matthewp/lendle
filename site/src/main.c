// The Lendle site, served by cgull. Five pages: the project page at /,
// the guide at /guide, the manual page at /lendle.1, the release notes
// at /releases and the playground at /playground. Their text is HTML in
// pages/, built in with C23's #embed; this file wraps it in the layout.
// The playground is the one page with a script (public/play/).

#include <string.h>

// The annotations, from the repo: empty here, read by lendle.
#include "../../include/lendle.h"
#include "site.h"

static const char text_home[] = {
#embed "pages/home.html"
	, 0};
static const char text_guide[] = {
#embed "pages/guide.html"
	, 0};
static const char text_man[] = {
#embed "pages/lendle.1.html"
	, 0};
static const char text_releases[] = {
#embed "pages/releases.html"
	, 0};

// Bump when public/site.css changes, so browsers fetch the new one.
#define STYLE_VERSION "5"

// The latest release, as the running head and foot show it; both link to
// the release notes.
#define VERSION "0.2.1"
#define EDITION "<a href=/releases>Lendle " VERSION "</a>"
#define DATE "December 2026"

// The lendle the playground runs: the lendle-wasm32-wasi.tar.gz of this
// release, which play-wasm.mjs fetches at build time. Bump it once that
// release's downloads are up (see README.md).
#define PLAY_VERSION "0.1.5"
// Bump when public/play/play.js or worker.js changes.
#define PLAY_SCRIPT_VERSION "1"

#define DESCRIPTION                                                          \
	"Lendle is a borrow checker for C. It finds use after free, double "  \
	"frees, leaks, dangling pointers and unchecked indexing before the "   \
	"program runs, with annotations that vanish in a normal build."

// head: the man-page running head, left, middle and right. current: which
// page this is in the nav ("home", "guide", "man", "play", "releases", or
// "").
static void page_start(cg_res *res, const char *current, const char *title,
                       const char *description, const char *head_l, const char *head_m,
                       const char *head_r) {
	cg_printf(res,
	          "<!doctype html>\n<html lang=en>\n<meta charset=utf-8>\n"
	          "<meta name=viewport content=\"width=device-width, initial-scale=1\">\n"
	          "<title>%s</title>\n"
	          "<meta name=description content=\"%s\">\n"
	          "<meta name=color-scheme content=\"light dark\">\n"
	          "<link rel=preload href=/fonts/ibm-plex-mono-400-normal.woff2 as=font "
	          "type=font/woff2 crossorigin>\n"
	          "<link rel=preload href=/fonts/ibm-plex-sans-400-normal.woff2 as=font "
	          "type=font/woff2 crossorigin>\n"
	          "<link rel=stylesheet href=\"/site.css?v=" STYLE_VERSION "\">\n"
	          "<link rel=icon href=/favicon.svg>\n"
	          "<a class=skip href=#main>Skip to the text</a>\n"
	          "<header class=running><span>%s</span><span class=mid>%s</span><span>%s</span></header>\n"
	          "<nav class=top aria-label=Site>"
	          "<a href=/%s>home</a>"
	          "<a href=/#getting-started>start</a>"
	          "<a href=/guide%s>guide</a>"
	          "<a href=/lendle.1%s>lendle(1)</a>"
	          "<a href=/playground%s>playground</a>"
	          "<a href=/#status>status</a>"
	          "<a href=/releases%s>releases</a>"
	          "</nav>\n"
	          "<main id=main>\n",
	          cg_esc(title), cg_esc(description), head_l, head_m, head_r,
	          strcmp(current, "home") == 0 ? " aria-current=page" : "",
	          strcmp(current, "guide") == 0 ? " aria-current=page" : "",
	          strcmp(current, "man") == 0 ? " aria-current=page" : "",
	          strcmp(current, "play") == 0 ? " aria-current=page" : "",
	          strcmp(current, "releases") == 0 ? " aria-current=page" : "");
}

// script: what the colophon says about JavaScript.
static void page_end_with(cg_res *res, const char *foot_r, const char *script) {
	cg_printf(res,
	          "</main>\n<footer class=running><span>" EDITION "</span>"
	          "<span class=mid>" DATE "</span><span>%s</span></footer>\n"
	          "<p class=colophon>This page is a C program, built with "
	          "<a href=\"https://cgull.org\">cgull</a> %s, and its C passes "
	          "<code>lendle</code>. Set in IBM Plex. %s</p>\n"
	          "</html>\n",
	          foot_r, CGULL_VERSION, script);
}

static void page_end(cg_res *res, const char *foot_r) {
	page_end_with(res, foot_r, "No JavaScript, no trackers.");
}

static void home(cg_req *req, cg_res *res) {
	page_start(res, "home", "Lendle: a borrow checker for C", DESCRIPTION, "LENDLE",
	           "Borrow checking for C",
	           "<a href=/releases>VERSION " VERSION "</a>");
	render_text(res, text_home);
	page_end(res, "LENDLE");
}

static void guide(cg_req *req, cg_res *res) {
	page_start(res, "guide", "The Lendle guide: borrow checking for C",
	           "How to run lendle on C code: ownership, borrowing, lifetimes, "
	           "and the annotations for init functions, destructors, status "
	           "codes, allocators and arenas.",
	           "LENDLE GUIDE", "Using Lendle", "GUIDE");
	render_text(res, text_guide);
	page_end(res, "GUIDE");
}

static void man(cg_req *req, cg_res *res) {
	page_start(res, "man", "lendle(1): check C for ownership, borrowing and bounds errors",
	           "The manual page for lendle, a borrow checker for C: options, "
	           "annotations, defaults and limits.",
	           "LENDLE(1)", "General Commands Manual", "LENDLE(1)");
	render_text(res, text_man);
	page_end(res, "LENDLE(1)");
}

static void releases(cg_req *req, cg_res *res) {
	page_start(res, "releases", "Lendle release notes",
	           "What changed in each version of Lendle, a borrow checker for C, "
	           "with links to the downloads.",
	           "LENDLE", "Release Notes", "RELEASES");
	render_text(res, text_releases);
	page_end(res, "RELEASES");
}

// The playground: an editor, the examples from the other pages, and
// lendle itself, compiled to WebAssembly and run by public/play/play.js.
static void playground(cg_req *req, cg_res *res) {
	static const char *const pages[] = {text_home, text_guide};
	static const char *const urls[] = {"/", "/guide"};
	static const char *const groups[] = {"Home page", NULL};
	page_start(res, "play", "Lendle playground: check C in your browser",
	           "Try lendle, a borrow checker for C, in your browser: write or "
	           "paste C, or pick an example, and see what it reports.",
	           "LENDLE", "Playground", "PLAYGROUND");
	cg_puts(res,
	        "<section id=playground><h2><a href=#playground>PLAYGROUND</a></h2>"
	        "<div class=body>\n"
	        "<p>Write C here, or pick an example, and check it with "
	        "<code>lendle</code>. It runs in your browser: what you write "
	        "isn&rsquo;t sent anywhere.</p>\n"
	        "<div class=play-bar>");
	play_examples(res, pages, urls, groups, 2, "catches.c");
	cg_puts(res,
	        "<button id=check type=button disabled>Check</button>"
	        "<button id=share type=button>Share</button>"
	        "</div>\n"
	        "<div class=editor id=editor><pre class=lines aria-hidden=true></pre>"
	        "<div class=code><pre class=hl aria-hidden=true></pre>"
	        "<textarea id=source wrap=off spellcheck=false autocapitalize=off "
	        "autocomplete=off autocorrect=off aria-label=\"C source\"></textarea>"
	        "</div></div>\n"
	        "<p class=play-note><span id=from></span>"
	        "<span class=keys><kbd>Ctrl</kbd>+<kbd>Enter</kbd> checks</span></p>\n"
	        "<p class=play-status id=status role=status>"
	        "<span id=status-text>Loading lendle&hellip;</span> "
	        "<progress id=progress hidden></progress></p>\n"
	        "<pre class=\"terminal play-out\" id=output aria-live=polite hidden></pre>\n"
	        "<noscript><p class=play-status>The playground needs JavaScript "
	        "and WebAssembly. Without them, <a href=/guide>the guide</a> has "
	        "every example with its output.</p></noscript>\n"
	        "</div></section>\n");
	cg_puts(res,
	        "<section id=about><h2><a href=#about>ABOUT</a></h2><div class=body>\n"
	        "<p>This is <code>lendle</code> " PLAY_VERSION ", built for "
	        "WebAssembly: the <code>lendle-wasm32-wasi</code> download from "
	        "<a href=/releases>the releases</a>, which gives the same "
	        "diagnostics as the native builds. Each check runs it on one file, "
	        "with the flags <code>-- -Iinclude</code>:</p>\n"
	        "<ul><li>The C library&rsquo;s headers (<code>&lt;stdio.h&gt;</code>, "
	        "<code>&lt;stdlib.h&gt;</code>, <code>&lt;string.h&gt;</code> and the "
	        "rest) are built in, and so is "
	        "<a href=\"https://github.com/matthewp/lendle/blob/main/include/lendle.h\">"
	        "<code>lendle.h</code></a>, for <code>#include \"lendle.h\"</code>.</li>\n"
	        "<li>The first visit downloads about 8&nbsp;MB; after that, your "
	        "browser keeps it.</li>\n"
	        "<li><b>Share</b> copies a link with your code in it, compressed, "
	        "after the <code>#</code>. Nothing is stored anywhere else.</li></ul>\n"
	        "<p>To check your own project, <a href=/#getting-started>install "
	        "it</a>.</p>\n"
	        "</div></section>\n");
	cg_puts(res, "<script type=module src=\"/play/play.js?v=" PLAY_SCRIPT_VERSION
	             "\" data-version=\"" PLAY_VERSION "\" data-worker=\"/play/worker.js?v="
	             PLAY_SCRIPT_VERSION "\"></script>\n");
	page_end_with(res, "PLAYGROUND",
	              "Its one script runs <code>lendle</code> in your browser. No trackers.");
}

static void not_found(cg_req *req, cg_res *res) {
	const char *path = cg_esc(cg_path(req));
	cg_status(res, 404);
	page_start(res, "", "Not found · Lendle", DESCRIPTION, "LENDLE", "Not found", "404");
	cg_printf(res,
	          "<section id=error><h2>ERROR</h2><div class=body>"
	          "<pre class=terminal><span class=prompt>$</span> <span class=cmd>cat %s</span>\n"
	          "cat: %s: No such file or directory</pre>\n"
	          "<p>Try <a href=/>the project page</a>, <a href=/guide>the "
	          "guide</a> or <a href=/lendle.1>the manual</a>.</p></div></section>\n",
	          path, path);
	page_end(res, "404");
}

// Drops a trailing slash, so /lendle.1/ and /lendle.1 are one page, and
// lets browsers keep pages for a while.
static bool tidy(cg_req *req, cg_res *res) {
	const char *path = cg_path(req);
	size_t len = strlen(path);
	unsafe bool slash = len > 1 && path[len - 1] == '/'; // (len is strlen's)
	if (slash) {
		cg_redirect(res, 301, cg_sprintf("%.*s", (int)(len - 1), path));
		return false;
	}
	cg_set_header(res, "Cache-Control", "public, max-age=300");
	return true;
}

static void to_man(cg_req *req, cg_res *res) {
	cg_redirect(res, 301, "/lendle.1");
}

int main(void) {
	cg_use(tidy);
	cg_get("/", home);
	cg_get("/guide", guide);
	cg_get("/lendle.1", man);
	cg_get("/releases", releases);
	cg_get("/playground", playground);
	cg_get("/man", to_man);
	cg_not_found(not_found);
	return cg_run();
}
