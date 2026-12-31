# Browser

A web browser from scratch: from the text of a page to pixels.

```
address ─► browser.cpp ─► html.cpp ─► css.cpp ─► layout.cpp ─► paint.cpp ─► window
             (loading)     (tree)     (styles)    (places)      (pixels)
                              ▲
                          dom.cpp + dom/*.js ◄── js/ (scripts)
```

**Start reading at** `page.hpp`, then `html.cpp`.

| File | What it does |
|---|---|
| `cookie_store.cpp` | What the tabs without Tor have in common: a site that knows somebody in one tab knows them in the next |
| `browser.cpp` | Window, tabs, loading, forms, cookies, downloads |
| `loading.inc` | Fetching pages and what belongs to them; cookies |
| `building.inc` | From a document to a page that is laid out |
| `own_pages.inc` | The pages the browser writes itself |
| `html.cpp` | The text of a page to a tree |
| `css.cpp` | Style sheets, and which rule wins |
| `layout.cpp` | Boxes to places on the page |
| `paint.cpp` | Letters, boxes and pictures to pixels |
| `letters.cpp` | Reads the fonts for Chinese, Japanese, Korean and emoji, which are fetched when a page needs them |
| `dom.cpp` | What scripts see of a page |
| `privacy.cpp` | Trackers, adverts, and which address belongs to which site |
| `wasm.cpp` | WebAssembly |
| `devtools.inc` | The developer tools |
| `page.hpp`, `pagefile.hpp` | The engine's functions; files for the browser |

## Good to know

- [`js/`](js/README.md) is the JavaScript engine, [`dom/`](dom/README.md) the part of the browser that is itself written in JavaScript.
- On 64-bit systems all of this runs in a [closed process](../cage/README.md): `mk/sources.mk` lists its files (`CAGE_NAMES`).
- Pages are hostile: sizes and depths are limited everywhere.
- The browser does not pretend to be another one, and does not get around the checks of websites.

---
[All folders](../README.md) · [Architecture](../../docs/ARCHITECTURE.md)
