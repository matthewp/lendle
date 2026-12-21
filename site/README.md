# The Lendle site

A small project page for Lendle, written as a [cgull](https://cgull.org)
program (Cloudflare Workers in C). The text is HTML in `src/pages/`,
compiled in with C23's `#embed`; `src/main.c` lays it out, `src/render.c`
turns `<h2>` headings into man-page sections, and `src/highlight.c`
highlights C and lendle's diagnostics on the server. No JavaScript.

- `/` is the project page, `/lendle.1` the manual page.
- `public/` holds the stylesheet, the IBM Plex fonts (OFL,
  `public/fonts/LICENSE-IBM-Plex.txt`) and `_headers`. Bump
  `STYLE_VERSION` in `src/main.c` when `public/site.css` changes.
- The examples on the page are real lendle output. If a diagnostic's
  wording changes, rerun them and paste the new output (directory prefixes
  stripped).

```sh
npm install
npx cgull run -i /lendle.1   # one request, no server
npm run dev                  # cf dev, rebuilds on change
npm run build                # then: npm run preview (127.0.0.1:8430)
npm run check                # lendle on the site's own C (after make)
```

It isn't deployed. On homelab2 it runs from the main checkout as the user
units `lendle-site` (vite preview on 127.0.0.1:8430) and
`lendle-site-tunnel` (a cloudflared quick tunnel; the URL is in
`journalctl --user -u lendle-site-tunnel` and changes on every restart).
