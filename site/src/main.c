// The Lendle site, served by cgull. Four pages: the project page at /,
// the guide at /guide, the manual page at /lendle.1 and the release notes
// at /releases. Their text is
// HTML in pages/, built in with C23's #embed; this file wraps it in the
// layout.

#include <string.h>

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
#define STYLE_VERSION "3"

// The latest release, as the running head and foot show it; both link to
// the release notes.
#define VERSION "0.1.2"
#define EDITION "<a href=/releases>Lendle " VERSION "</a>"
#define DATE "December 2026"

#define DESCRIPTION                                                          \
	"Lendle is a borrow checker for C. It finds use after free, double "  \
	"frees, leaks and dangling pointers before the program runs, with "    \
	"annotations that vanish in a normal build."

// head: the man-page running head, left, middle and right. current: which
// page this is in the nav ("home", "guide", "man", "releases", or "").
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
	          "<a href=/#status>status</a>"
	          "<a href=/releases%s>releases</a>"
	          "</nav>\n"
	          "<main id=main>\n",
	          cg_esc(title), cg_esc(description), head_l, head_m, head_r,
	          strcmp(current, "home") == 0 ? " aria-current=page" : "",
	          strcmp(current, "guide") == 0 ? " aria-current=page" : "",
	          strcmp(current, "man") == 0 ? " aria-current=page" : "",
	          strcmp(current, "releases") == 0 ? " aria-current=page" : "");
}

static void page_end(cg_res *res, const char *foot_r) {
	cg_printf(res,
	          "</main>\n<footer class=running><span>" EDITION "</span>"
	          "<span class=mid>" DATE "</span><span>%s</span></footer>\n"
	          "<p class=colophon>This page is a C program, built with "
	          "<a href=\"https://cgull.org\">cgull</a> %s, and its C passes "
	          "<code>lendle</code>. Set in IBM Plex. No JavaScript, no trackers.</p>\n"
	          "</html>\n",
	          foot_r, CGULL_VERSION);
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
	page_start(res, "man", "lendle(1): check C for ownership and borrowing errors",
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
	if (len > 1 && path[len - 1] == '/') {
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
	cg_get("/man", to_man);
	cg_not_found(not_found);
	return cg_run();
}
