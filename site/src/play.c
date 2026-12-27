// The playground's examples menu, made from the listings on the other
// pages, so it always shows the same files the guide explains.

#include <ctype.h>
#include <string.h>

// The annotations, from the repo: empty here, read by lendle.
#include "../../include/lendle.h"
#include "site.h"

// It walks text with plain pointers and indexes, which bounds checking
// refuses outside a slice type, so this file opts out.
#pragma lendle no_bounds

static bool starts(const char *s, const char *prefix) {
	return strncmp(s, prefix, strlen(prefix)) == 0;
}

static bool ends(const char *s, size_t n, const char *suffix) {
	size_t k = strlen(suffix);
	return n >= k && memcmp(s + n - k, suffix, k) == 0;
}

// "OUT-PARAMETERS" -> "Out-parameters"
static void sentence(cg_res *res, const char *s, size_t n) {
	for (size_t i = 0; i < n; i++) {
		char c = i ? (char)tolower((unsigned char)s[i]) : s[i];
		cg_write(res, &c, 1);
	}
}

// A listing can be checked on its own if it's a .c file whose only
// header of its own is lendle.h (which the playground provides).
static bool standalone(const char *name, size_t name_n, const char *body, size_t n) {
	if (!ends(name, name_n, ".c") || memchr(name, '/', name_n)) return false;
	const char *end = body + n;
	for (const char *s = body; s < end && (s = strstr(s, "#include \"")) && s < end; s++)
		if (!starts(s + 10, "lendle.h\"")) return false;
	return true;
}

// The text of "<open>...</close>" at s, or NULL if that isn't there; *n is
// its length.
lifetimes(a) static const char *ref(a) tagged(const char *ref(a) s, const char *open,
                                             const char *close, size_t *n) {
	if (!starts(s, open)) return NULL;
	const char *text = s + strlen(open);
	const char *end = strstr(text, close);
	if (!end) return NULL;
	*n = (size_t)(end - text);
	return text;
}

// One pass over the pages: the menu's options, or (templates) the text
// of each example. Both number the examples the same way.
static void walk(cg_res *res, const char *const pages[], const char *const urls[],
                 const char *const groups[], size_t npages, const char *selected,
                 bool templates) {
	size_t count = 0;
	bool chosen = false;
	for (size_t p = 0; p < npages; p++) {
		const char *h2 = "", *h3 = "";
		size_t h2n = 0, h3n = 0;
		bool group_open = false, group_new = true;
		const char *s = pages[p];
		while ((s = strchr(s, '<'))) {
			size_t n;
			const char *text;
			if ((text = tagged(s, "<h2>", "</h2>", &n))) {
				h2 = text;
				h2n = n;
				h3n = 0;
				if (!groups[p]) group_new = true;
				s = text + n;
				continue;
			}
			if ((text = tagged(s, "<h3>", "</h3>", &n))) {
				h3 = text;
				h3n = n;
				s = text + n;
				continue;
			}
			const char *name = tagged(s, "<figure><figcaption>", "</figcaption>", &n);
			if (!name) {
				s++;
				continue;
			}
			size_t name_n = n;
			s = name + n + strlen("</figcaption>");
			while (*s == '\n' || *s == ' ') s++;
			if (!starts(s, "<pre>\n")) continue;
			const char *body = s + 6;
			const char *body_end = strstr(body, "</pre>");
			if (!body_end) break;
			s = body_end;
			n = (size_t)(body_end - body);
			if (!standalone(name, name_n, body, n)) continue;
			count++;
			if (templates) {
				cg_printf(res, "<template id=example-%zu>", count);
				escape(res, body, n);
				cg_puts(res, "</template>\n");
				continue;
			}
			if (group_new) {
				if (group_open) cg_puts(res, "</optgroup>");
				cg_puts(res, "<optgroup label=\"");
				if (groups[p]) cg_puts(res, groups[p]);
				else sentence(res, h2, h2n);
				cg_puts(res, "\">");
				group_open = true;
				group_new = false;
			}
			cg_printf(res, "<option value=%zu data-file=\"%.*s\" data-href=\"%s#", count,
			          (int)name_n, name, urls[p]);
			slug(res, h2, h2n);
			if (h3n) {
				cg_puts(res, "-");
				slug(res, h3, h3n);
			}
			cg_puts(res, "\"");
			if (!chosen && strlen(selected) == name_n && memcmp(selected, name, name_n) == 0) {
				cg_puts(res, " selected");
				chosen = true;
			}
			cg_printf(res, ">%.*s", (int)name_n, name);
			if (h3n) cg_printf(res, " &middot; %.*s", (int)h3n, h3);
			cg_puts(res, "</option>");
		}
		if (group_open) cg_puts(res, "</optgroup>");
	}
}

void play_examples(cg_res *res, const char *const pages[], const char *const urls[],
                   const char *const groups[], size_t n, const char *selected) {
	cg_puts(res, "<select id=examples aria-label=Examples>"
	             "<option value=0 data-file=example.c>Your code</option>");
	walk(res, pages, urls, groups, n, selected, false);
	cg_puts(res, "</select>\n");
	walk(res, pages, urls, groups, n, selected, true);
}
