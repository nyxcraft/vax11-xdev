# The documentation site

A static site built from the Markdown the tools already carry — the top-level
`README.md` and `NOTES.md`, and everything under `src/vax11-*/`. Nothing is
duplicated here: editing a document is the only step, and there is no second
copy to keep in step with the first.

```
gh-pages/
  site.json        the site model: the three tools, and one entry per page
  build_site.py    the generator (markdown-it-py); writes public/
  check_links.py   fails if the built site links to something it lacks
  templates/       home.html, doc.html, page.html
  assets/          site.css, logo-vax11.svg
  public/          build output — gitignored, published by Actions
```

## Build it locally

```sh
pip install markdown-it-py
python3 gh-pages/build_site.py
python3 gh-pages/check_links.py
python3 -m http.server -d gh-pages/public 8000   # then open localhost:8000
```

## Adding a page

Add an entry to `site.json`'s `docs` array:

```json
{ "slug": "das-guide", "title": "Command guide", "source": "src/vax11-das/docs/GUIDE.md",
  "summary": "One sentence for the card and the meta description.", "tool": "das",
  "featured": true }
```

`tool` groups the page under one of the three programs on the home page and in
the header; omit it for a page about the toolchain as a whole. `template` is
`doc` (a left rail of the page's own H2s, shown one section at a time) or
`page` (one continuous scroll, for indexes and short documents). `featured`
promotes it to a card on the home page.

## What the generator does to a document

- **Cross-document `.md` links are rewritten** to the built page's URL, so the
  same link works when the file is read on GitHub and when it is read here.
- **Links to source files** — a probe, a header, a Makefile — are rewritten to
  a GitHub blob URL, because they have no counterpart in the site. A link to a
  file that does not exist is left alone, so it stays visible as the mistake it
  is instead of becoming a plausible dead URL.
- **The first `# H1` is removed** from the body and used as the page title, so
  a document does not show its own title twice.
- **`<!--include: path-->`** is replaced by that file's current contents in a
  fenced block, for showing source without copying it.

## A tool with no documentation

`vax11-das` has none yet, and the home page says so in the place its pages
would be. That is deliberate: an empty section is a question someone can answer,
where a missing section is not visible at all.
