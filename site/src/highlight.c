// Highlighting for the site's <pre> blocks, done here rather than in the
// browser (the site has no JavaScript).
//
// C gets spans kw (keywords), ty (types), str, num, com (comments), pp
// (preprocessor lines) and ann: Lendle's annotations, the one thing in a
// listing drawn in the accent colour. A terminal session gets prompt and
// cmd for "$ " lines, and lendle's diagnostics are taken apart the way
// clang prints them: loc, err/warn/note, q for a 'quoted' name, gut for
// the line-number gutter, caret, and sum for the closing summary.

#include <ctype.h>
#include <string.h>

// The annotations, from the repo: empty here, read by lendle.
#include "../../include/lendle.h"
#include "site.h"

// It walks text with plain pointers and indexes, which bounds checking
// refuses outside a slice type, so this file opts out.
#pragma lendle no_bounds

static bool starts(const char *s, const char *end, const char *prefix) {
	size_t n = strlen(prefix);
	return (size_t)(end - s) >= n && memcmp(s, prefix, n) == 0;
}

void escape(cg_res *res, const char *s, size_t n) {
	const char *end = s + n;
	const char *run = s;
	for (const char *c = s; c < end; c++) {
		const char *rep = *c == '<' ? "&lt;" : *c == '>' ? "&gt;" : *c == '&' ? "&amp;" : NULL;
		if (!rep) continue;
		cg_write(res, run, (size_t)(c - run));
		cg_puts(res, rep);
		run = c + 1;
	}
	cg_write(res, run, (size_t)(end - run));
}

static void span(cg_res *res, const char *cls, const char *s, const char *end) {
	cg_printf(res, "<span class=%s>", cls);
	escape(res, s, (size_t)(end - s));
	cg_puts(res, "</span>");
}

static const char *const keywords[] = {
	"if", "else", "for", "while", "do", "return", "break", "continue", "switch", "case",
	"default", "goto", "sizeof", "static", "const", "extern", "struct", "union", "enum",
	"typedef", "volatile", "inline", "true", "false", "NULL", NULL,
};
static const char *const types[] = {
	"void", "char", "short", "int", "long", "float", "double", "unsigned", "signed", "bool",
	"size_t", "FILE", NULL,
};
// Everything lendle.h defines.
static const char *const annotations[] = {
	"own", "ref", "mut", "uninit", "drop", "clear", "on_ok", "on_err", "ok_if", "ok_unless",
	"alloc_like", "zalloc_like", "realloc_like", "dealloc_like", "lifetimes", "LT",
	"region_mark", "region_release", "unsafe", "raw", NULL,
};

static bool in(const char *const *words, const char *s, size_t n) {
	for (; *words; words++)
		if (strlen(*words) == n && memcmp(*words, s, n) == 0) return true;
	return false;
}

// A string or character literal from its opening quote to its close, or
// to the end of the line if it isn't closed.
lifetimes(a) static const char *ref(a) literal_end(const char *ref(a) s,
                                                  const char *ref(a) end) {
	char q = *s++;
	for (; s < end && *s != '\n'; s++) {
		if (*s == '\\' && s + 1 < end) s++;
		else if (*s == q) return s + 1;
	}
	return s;
}

static void c_code(cg_res *res, const char *s, const char *end) {
	const char *run = s;
	bool line_start = true;
#define FLUSH() (escape(res, run, (size_t)(s - run)), run = s)
	while (s < end) {
		const char *t = s;
		if (line_start && *s == '#') {
			while (t < end && *t != '\n') t++;
			FLUSH();
			span(res, "pp", s, t);
		} else if (starts(s, end, "//")) {
			while (t < end && *t != '\n') t++;
			FLUSH();
			span(res, "com", s, t);
		} else if (starts(s, end, "/*")) {
			const char *close = s + 2;
			while (close < end && !starts(close, end, "*/")) close++;
			t = close < end ? close + 2 : end;
			FLUSH();
			span(res, "com", s, t);
		} else if (*s == '"' || *s == '\'') {
			t = literal_end(s, end);
			FLUSH();
			span(res, "str", s, t);
		} else if (isdigit((unsigned char)*s)) {
			while (t < end && (isalnum((unsigned char)*t) || *t == '.')) t++;
			FLUSH();
			span(res, "num", s, t);
		} else if (isalpha((unsigned char)*s) || *s == '_') {
			while (t < end && (isalnum((unsigned char)*t) || *t == '_')) t++;
			size_t n = (size_t)(t - s);
			const char *cls = in(annotations, s, n) ? "ann"
			                  : in(keywords, s, n)  ? "kw"
			                  : in(types, s, n)     ? "ty"
			                                        : NULL;
			if (!cls) {
				s = t;
				line_start = false;
				continue;
			}
			FLUSH();
			span(res, cls, s, t);
		} else {
			if (*s == '\n') line_start = true;
			else if (!isspace((unsigned char)*s)) line_start = false;
			s++;
			continue;
		}
		s = run = t;
		line_start = false;
	}
	FLUSH();
#undef FLUSH
}

// A diagnostic's message, with each 'quoted' name picked out.
static void message(cg_res *res, const char *s, const char *end) {
	while (s < end) {
		const char *q = memchr(s, '\'', (size_t)(end - s));
		const char *close = q ? memchr(q + 1, '\'', (size_t)(end - q - 1)) : NULL;
		if (!close) break;
		escape(res, s, (size_t)(q - s));
		span(res, "q", q, close + 1);
		s = close + 1;
	}
	escape(res, s, (size_t)(end - s));
}

lifetimes(a) static const char *ref(a) find(const char *ref(a) s, const char *ref(a) end,
                                           const char *needle) {
	size_t n = strlen(needle);
	for (; (size_t)(end - s) >= n; s++)
		if (memcmp(s, needle, n) == 0) return s;
	return NULL;
}

// One line of a terminal session.
static void terminal_line(cg_res *res, const char *s, const char *eol) {
	static const struct { const char *ref(static) tag, *ref(static) cls; } kinds[] = {
		{": error: ", "err"}, {": warning: ", "warn"}, {": note: ", "note"},
	};
	if (starts(s, eol, "$ ")) {
		span(res, "prompt", s, s + 1);
		cg_puts(res, " ");
		span(res, "cmd", s + 2, eol);
		return;
	}
	for (size_t k = 0; k < sizeof kinds / sizeof *kinds; k++) {
		const char *at = find(s, eol, kinds[k].tag);
		if (!at || memchr(s, ' ', (size_t)(at - s))) continue;
		const char *word = at + 2;
		const char *colon = memchr(word, ':', (size_t)(eol - word));
		span(res, "loc", s, at + 1);
		cg_puts(res, " ");
		span(res, kinds[k].cls, word, colon + 1);
		message(res, colon + 1, eol);
		return;
	}
	// "  12 |   free(p);" and "     |   ^"
	const char *t = s;
	while (t < eol && *t == ' ') t++;
	const char *digits = t;
	while (t < eol && isdigit((unsigned char)*t)) t++;
	if (starts(t, eol, " |") || (t == digits && starts(t, eol, "|"))) {
		const char *bar = memchr(t, '|', (size_t)(eol - t)) + 1;
		span(res, "gut", s, bar);
		if (t == digits) span(res, "caret", bar, eol);
		else c_code(res, bar, eol);
		return;
	}
	if (find(s, eol, " generated.") || starts(s, eol, "Error while processing")) {
		span(res, "sum", s, eol);
		return;
	}
	escape(res, s, (size_t)(eol - s));
}

void highlight_c(cg_res *res, const char *s, size_t n) {
	c_code(res, s, s + n);
}

void highlight(cg_res *res, const char *s, size_t n) {
	const char *end = s + n;
	if (!starts(s, end, "$ ")) {
		c_code(res, s, end);
		return;
	}
	// One block per line, so a long message wraps under itself instead of
	// running off a phone's screen; the newline is kept for copying.
	while (s < end) {
		const char *eol = memchr(s, '\n', (size_t)(end - s));
		if (!eol) eol = end;
		cg_puts(res, "<span class=ln>");
		terminal_line(res, s, eol);
		cg_puts(res, eol < end ? "\n</span>" : "</span>");
		s = eol + 1;
	}
}
