# The Lendle site

A small project site for Lendle, written as a [cgull](https://cgull.org)
program (Cloudflare Workers in C). The text is HTML in `src/pages/`,
compiled in with C23's `#embed`; `src/main.c` lays it out, `src/render.c`
turns `<h2>` headings into man-page sections, and `src/highlight.c`
highlights C and lendle's diagnostics on the server. No JavaScript, except
on the playground page.

- `/` is the project page, `/guide` the user's guide, `/lendle.1` the
  manual page, `/releases` the release notes and `/playground` the
  playground.
- Page conventions (in `src/site.h`): `<h2>` starts a section, `<h3>` a
  subsection (id `section-title`), `<ol class=toc></ol>` becomes a list of
  the sections after it, `<figure><figcaption>name.c</figcaption><pre>`
  is a listing, and `<pre class=terminal>` a shell session (`class="terminal
  pass"` for a run that prints nothing).
- `public/` holds the stylesheet, the IBM Plex fonts (OFL,
  `public/fonts/LICENSE-IBM-Plex.txt`) and `_headers`. Bump
  `STYLE_VERSION` in `src/main.c` when `public/site.css` changes.
- What the site says is for users: how to use lendle and what it does.
  Development history, test counts and trial results belong in the repo,
  not here. Rust is mentioned only in the home page's pitch; the guide
  explains every idea in C terms.

## The examples are real

Every listing is a whole file, and the output under it is what lendle
prints. `npm run examples` (after `make` in the repo) writes each listing
to a scratch directory, runs every `$ lendle file.c ...` block shown, and
reports any difference. When a diagnostic's wording changes, rerun it and
paste the new output.

```sh
npm install
npx cgull run -i /guide      # one request, no server
npm run dev                  # cf dev, rebuilds on change
npm run build                # then: npm run preview (127.0.0.1:8430)
npm run check                # lendle on the site's own C (after make)
npm run examples             # the page examples against lendle (after make)
```

## The playground

`/playground` checks C in the browser with lendle built for WebAssembly.
It is the one page with a script, and the script stays on that page.

- The page is `playground()` in `src/main.c`. Its examples menu
  (`src/play.c`) is made from the listings on the home page and in the
  guide: every whole `.c` file that needs no header of its own but
  `lendle.h`, grouped by section, so it changes when they do.
- `public/play/play.js` is the editor (a textarea over a highlighted copy),
  the menu, share links (`#f=<file>&c=<code>`, the code deflate-raw
  compressed and base64url encoded: nothing is stored on a server) and the
  output, highlighted as the site's terminal blocks are. Each location in
  the output jumps to that place in the code.
- `public/play/worker.js` runs lendle in a Web Worker, with a small WASI
  shim of its own: one directory, `/lendle-playground`, holding the file
  and `include/lendle.h`; the C library's and Clang's headers are built
  into `lendle.wasm`. It compiles the module once and starts a fresh
  instance for each check (`lendle <file> -- -Iinclude`). Bump
  `PLAY_SCRIPT_VERSION` in `src/main.c` when either script changes: they
  are cached for a year.
- lendle itself is fetched when the site is built: `play-wasm.mjs` (run by
  `vite.config.ts` before each build, or by hand with `node
  play-wasm.mjs`) downloads `lendle-wasm32-wasi.tar.gz` of release
  `PLAY_VERSION` from GitHub, checks it against the release's
  `SHA256SUMS`, and writes `public/play/lendle-<version>-1.wasm`, `-2.wasm`,
  `lendle-<version>.h` and `lendle-<version>.json` (not in git). lendle.wasm
  is 33 MB and a static asset may be at most 25 MiB, so it is cut in two;
  the worker fetches both parts at once and compiles them as one stream.
  Cloudflare compresses them on the way (about 8 MB in all); storing them
  pre-compressed doesn't work, since Cloudflare compresses them again.
  They have versioned names and are cached for a year.
- After a release, bump `PLAY_VERSION` once its downloads are up. Until
  then, the playground keeps running the previous release.

## Deploying

The site is the Worker `lendle-site` at https://lendle.cgull.org
(`cloudflare.config.ts`). Workers Builds deploys it on every push to `main`
that changes something here: root directory `site`, deploy command
`npx cf deploy` (Workers Builds installs the packages first, and cgull
downloads wasi-sdk itself). Node is pinned in `.node-version`. Building
needs no lendle binary; only `check` and `examples` do.

Other branches get previews at `https://<branch>.previews.lendle.cgull.org`
(deploy command `npx cf previews deploy`). To deploy by hand, run
`npx cf deploy` here.

Build status and logs are under the Worker's Deployments tab in the
Cloudflare dashboard, or with `cf builds list --worker <tag>`.
