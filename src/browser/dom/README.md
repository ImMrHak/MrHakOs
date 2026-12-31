# The browser's own scripts

What pages find on top of the language, such as `document` and `fetch`, as far as it can be written in JavaScript. The four files are one function, in the order of their numbers.

**Start reading at** `1_base.js`.

| File | What it does |
|---|---|
| `1_base.js` | Tools, events |
| `2_nodes.js` | Nodes, elements, styles |
| `3_document.js` | The document, observers, elements of the page's own making |
| `4_window.js` | Requests, streams, storage, timers |

## Good to know

`$` holds what `dom.cpp` offers, and never reaches a page. `scripts/build/strip_scripts.py` removes remarks when building.

---
[All folders](../../README.md) · [Architecture](../../../docs/ARCHITECTURE.md)
