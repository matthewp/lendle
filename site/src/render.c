// Turns a page's text into HTML (conventions in site.h).

#include <ctype.h>
#include <string.h>

#include "site.h"

// It walks text with plain pointers and indexes, which bounds checking
// refuses outside a slice type, so this file opts out.
#pragma lendle no_bounds

static bool starts(const char *s, const char *prefix) {
	return strncmp(s, prefix, strlen(prefix)) == 0;
}

// "SEE ALSO" -> "see-also"
void slug(cg_res *res, const char *s, size_t n) {
	char out[64];
	size_t len = 0;
	for (size_t i = 0; i < n && len < sizeof out; i++) {
		unsigned char c = (unsigned char)s[i];
		if (isalnum(c)) out[len++] = (char)tolower(c);
		else if (len && out[len - 1] != '-') out[len++] = '-';
	}
	while (len && out[len - 1] == '-') len--;
	cg_write(res, out, len);
}

// The contents list: a link to every <h2> section from here on.
static void contents(cg_res *res, const char *s) {
	cg_puts(res, "<ol class=toc>");
	while ((s = strstr(s, "<h2>"))) {
		const char *title = s + 4;
		const char *end = strstr(title, "</h2>");
		if (!end) break;
		size_t n = (size_t)(end - title);
		cg_puts(res, "<li><a href=\"#");
		slug(res, title, n);
		cg_printf(res, "\">%.*s</a>", (int)n, title);
		s = end + 5;
	}
	cg_puts(res, "</ol>");
}

void render_text(cg_res *res, const char *html) {
	bool open = false, in_dt = false;
	const char *run = html;
	const char *s = html;
	// The current section's title, so a subsection's id can start with it.
	const char *section = "";
	size_t section_len = 0;
#define FLUSH() (cg_write(res, run, (size_t)(s - run)))

	while (*s) {
		if (*s != '<') {
			const char *lt = strchr(s, '<');
			s = lt ? lt : s + strlen(s);
			continue;
		}
		if (starts(s, "<pre")) {
			const char *open_end = strchr(s, '>');
			const char *close = strstr(s, "</pre>");
			if (!open_end || !close) break;
			FLUSH();
			cg_write(res, s, (size_t)(open_end + 1 - s));
			const char *body = open_end + 1;
			if (*body == '\n') body++;  // as HTML itself does
			size_t n = (size_t)(close - body);
			if (starts(s, "<pre class=art")) escape(res, body, n);
			else highlight(res, body, n);
			cg_puts(res, "</pre>");
			s = run = close + 6;
		} else if (starts(s, "<dt>") || starts(s, "</dt>")) {
			in_dt = s[1] != '/';
			s++;
		} else if (in_dt && starts(s, "<code>")) {
			const char *code = s + 6;
			const char *end = strstr(code, "</code>");
			if (!end) break;
			FLUSH();
			cg_puts(res, "<code>");
			highlight_c(res, code, (size_t)(end - code));
			cg_puts(res, "</code>");
			s = run = end + 7;
		} else if (starts(s, "<ol class=toc></ol>")) {
			FLUSH();
			contents(res, s);
			s = run = s + strlen("<ol class=toc></ol>");
		} else if (starts(s, "<h3>")) {
			const char *title = s + 4;
			const char *end = strstr(title, "</h3>");
			if (!end) break;
			size_t n = (size_t)(end - title);
			FLUSH();
			cg_puts(res, "<h3 id=\"");
			slug(res, section, section_len);
			cg_puts(res, "-");
			slug(res, title, n);
			cg_puts(res, "\"><a href=\"#");
			slug(res, section, section_len);
			cg_puts(res, "-");
			slug(res, title, n);
			cg_printf(res, "\">%.*s</a></h3>", (int)n, title);
			s = run = end + 5;
		} else if (starts(s, "<h2>")) {
			const char *title = s + 4;
			const char *end = strstr(title, "</h2>");
			if (!end) break;
			size_t n = (size_t)(end - title);
			section = title;
			section_len = n;
			FLUSH();
			if (open) cg_puts(res, "</div></section>\n");
			cg_puts(res, "<section id=\"");
			slug(res, title, n);
			cg_puts(res, "\"><h2><a href=\"#");
			slug(res, title, n);
			cg_printf(res, "\">%.*s</a></h2><div class=body>", (int)n, title);
			open = true;
			s = run = end + 5;
		} else {
			s++;
		}
	}
	FLUSH();
	if (open) cg_puts(res, "</div></section>\n");
#undef FLUSH
}
