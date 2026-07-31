# The documentation site

A static site built from the Markdown the tools already carry — the top-level
`README.md` and `NOTES.md`, and everything under `src/vax11-*/`. Nothing is
duplicated here: editing a document is the only step, and there is no second
copy to keep in step with the first.

```
gh-pages/
  site.json        the site model: metadata, the tool groups and the tool list,
                   and the curated top-level + apsim pages (a tool's own README,
                   docs/design.md and docs/user-guide.md are discovered)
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

## Reading it locally over Apache

This machine's shared development vhost serves the built site alongside the
other projects' docs, at **<http://localhost/vax11-xdev/>** (and the same path
over HTTPS, behind the self-signed cert). Plain HTTP is deliberate — it is the
same arrangement `tappty` and `forterp` use, so reading the docs does not mean
clicking through a certificate warning.

The vhost points at `gh-pages/public/` **directly**, so it serves whatever was
built last. After editing any Markdown, rebuild or the page will not change:

```sh
python3 gh-pages/build_site.py && python3 gh-pages/check_links.py
```

The wiring lives outside this repo, in two places:

| File | Contains |
|---|---|
| `/etc/apache2/conf-available/vax11-xdev-repo.conf` | `Define VAX11_XDEV_REPO` — the path to this checkout |
| `/etc/apache2/sites-available/botshield-dev.conf` | the `Alias`, `<Directory>` and `<Location>` blocks, on both vhosts |

To set it up on another machine, write the `Define` file, `a2enconf
vax11-xdev-repo`, add the four blocks to the vhost the way the neighbouring
tools have them, then `apachectl configtest && systemctl reload apache2`. The
vhost refuses to start with a named error if the `Define` is missing, rather
than falling back to serving something unexpected.

## Adding documentation

A tool's own `README.md`, `docs/design.md` and `docs/user-guide.md` are
**discovered from the tree** — adding one of those files is the only step, and it
appears on the tool's card automatically. Registering a new *tool* is one entry
in `site.json`'s `tools` array (`id`, `name`, `tagline`, `blurb`, and the `group`
it belongs to; the groups themselves are the ordered `groups` array).

Everything else — the top-level pages, the apsim design series, a page in a
non-standard place — is an explicit entry in the `docs` array:

```json
{ "slug": "pcc-lineage", "title": "The pcc lineage", "source": "docs/pcc-lineage.md",
  "summary": "One sentence for the card and the meta description.", "featured": true }
```

`template` is `doc` (a left rail of the page's own H2s, shown one section at a
time) or `page` (one continuous scroll, for indexes and short documents);
`featured` promotes it to a card on the home page. Two pages that resolve to the
same slug fail the build rather than silently overwriting each other.

## What the generator does to a document

- **Cross-document `.md` links are rewritten** to the built page's URL, resolved
  by **path** (not basename — twenty tools each carry a `docs/design.md`), so the
  same link works when the file is read on GitHub and when it is read here.
- **Links to source files** — a probe, a header, a Makefile — are rewritten to
  a GitHub blob URL, because they have no counterpart in the site. A link to a
  file that does not exist is left alone, so it stays visible as the mistake it
  is instead of becoming a plausible dead URL.
- **The first `# H1` is removed** from the body and used as the page title, so
  a document does not show its own title twice.
- **`<!--include: path-->`** is replaced by that file's current contents in a
  fenced block, for showing source without copying it.
