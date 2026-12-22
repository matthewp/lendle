// The Lendle site: pages of HTML in pages/, built into the program
// with C23's #embed, laid out by main.c and rendered by render.c.

#ifndef SITE_H
#define SITE_H

#include <cgull.h>
#include <stddef.h>

// Writes a page's text. The text is plain HTML with two conventions:
//
//   <h2>NAME</h2>   starts a section, man-page style: the heading hangs in
//                   the left margin, and the section gets an id ("name")
//                   and a link to itself
//   <h3>Moving</h3> a subsection, with an id made of both titles
//                   ("ownership-moving") and a link to itself
//   <ol class=toc></ol>
//                   becomes the contents: a link to every <h2> after it
//   <pre>...</pre>  is escaped and highlighted (highlight.c), so code and
//                   terminal output are written as they are; <pre
//                   class=art> is escaped only
//   <code> in <dt>  is highlighted as C too, so an annotation is drawn
//                   the same way in a list as in a listing
void render_text(cg_res *res, const char *html);

// Writes n bytes of a <pre> block, escaped and highlighted. A block that
// starts with "$ " is a terminal session (commands and lendle's
// diagnostics); anything else is C.
void highlight(cg_res *res, const char *s, size_t n);

// Writes n bytes of C, escaped and highlighted.
void highlight_c(cg_res *res, const char *s, size_t n);

// Writes the id render_text gives a heading: "SEE ALSO" -> "see-also".
void slug(cg_res *res, const char *s, size_t n);

// Writes the playground's examples menu: an <option> for every listing of
// a whole .c file on the given pages that needs no header but lendle.h,
// and a <template id=example-N> holding each one's text. Options are
// grouped under groups[i], or by section where that is NULL, and link to
// their section at urls[i]. The file named selected is chosen.
void play_examples(cg_res *res, const char *const pages[], const char *const urls[],
                   const char *const groups[], size_t n, const char *selected);

// Writes n bytes escaped for HTML.
void escape(cg_res *res, const char *s, size_t n);

#endif
