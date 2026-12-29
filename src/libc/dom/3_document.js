
// ---- The document ----
let focused = null, ready = 'loading', current = null, written = '';
class DocumentType {}
const DOCTYPE = { __proto__: DocumentType.prototype, nodeType: 10, name: 'html', nodeName: 'html', publicId: '', systemId: '', parentNode: null, remove: nothing };
class Document extends Node {
    get documentElement() { return $.html(); } get head() { return $.head(); } get body() { return $.body(); } set body(v) { const b = $.body(); if (b) b.replaceWith(v); else $.html().appendChild(v); }
    get doctype() { return DOCTYPE; } get URL() { return join(here); } get documentURI() { return join(here); } get location() { return location; } set location(v) { location.href = v; } get domain() { return here.host; } set domain(v) {} get referrer() { return $.me[4]; }
    get characterSet() { return 'UTF-8'; } get charset() { return 'UTF-8'; } get inputEncoding() { return 'UTF-8'; } get contentType() { return 'text/html'; } get compatMode() { return 'CSS1Compat'; } get lastModified() { return '01/01/1970 00:00:00'; }
    get readyState() { return ready; } get currentScript() { return current; } get defaultView() { return G; } get visibilityState() { return 'visible'; } get hidden() { return false; } get activeElement() { return focused && focused.isConnected ? seenFrom(focused, document) : $.body(); } hasFocus() { return true; }
    get designMode() { return 'off'; } set designMode(v) {} get dir() { return $.html().dir; } set dir(v) { $.html().dir = v; } get fullscreenElement() { return filled; } get fullscreenEnabled() { return true; } get webkitFullscreenElement() { return filled; } get webkitFullscreenEnabled() { return true; } exitFullscreen() { fill(null); return Promise.resolve(); } webkitExitFullscreen() { fill(null); } get pictureInPictureElement() { return null; } get pictureInPictureEnabled() { return false; } get pointerLockElement() { return null; }
    get scrollingElement() { return $.html(); } get timeline() { return { currentTime: clock() }; } get prerendering() { return false; } get wasDiscarded() { return false; } get implementation() { return IMPLEMENTATION; }
    get title() { const t = this.querySelector('head title') || this.querySelector('title'); return t ? t.textContent.trim().replace(/\s+/g, ' ') : ''; }
    set title(v) { let t = this.querySelector('head title'); if (!t) { if (!$.head()) return; t = $.head().appendChild($.element('title')); } t.textContent = v; $.title(this.title); }
    get cookie() { return $.cookie(); } set cookie(v) { $.cookie(String(v)); }
    get forms() { return this.getElementsByTagName('form'); } get images() { return this.getElementsByTagName('img'); } get scripts() { return this.getElementsByTagName('script'); } get links() { return this.querySelectorAll('a[href],area[href]'); } get anchors() { return this.querySelectorAll('a[name]'); } get embeds() { return this.getElementsByTagName('embed'); } get all() { return this.getElementsByTagName('*'); }
    get styleSheets() { const l = [...this.querySelectorAll('style,link[rel~=stylesheet]')].map(e => e.sheet).filter(s => s); hide(l, { item: i => l[i] || null }); return l; } get adoptedStyleSheets() { return adoptedOf(this, $.head()); } set adoptedStyleSheets(l) { adopt(this, $.head(), l); }
    get fonts() { return FONTS; } get featurePolicy() { return { allowsFeature: () => false, features: () => [] }; }
    createElement(n) {
        n = String(n);
        if (!/^[a-z_:][^\0\t\n\f\r \/>]*$/i.test(n)) throw oops('InvalidCharacterError', 'this is no name for an element');
        const c = n.includes('-') && customs.get(n.toLowerCase());
        if (c) try { return new c.c(); } catch (e) { report(e); }
        return $.element(n);
    }
    createElementNS(ns, n) { return ns === SVG ? $.element(String(n).replace(/^svg:/, ''), true) : this.createElement(n); }
    createTextNode(t) { return $.text(t); } createComment(t) { return $.comment(t); } createDocumentFragment() { return $.fragment(); } createCDATASection(t) { return $.text(t); } createAttribute(n) { return new Attr(null, String(n).toLowerCase()); }
    createEvent(k) { const c = KINDS[{ HTMLEvents: 'Event', Events: 'Event', MouseEvents: 'MouseEvent', UIEvents: 'UIEvent', KeyEvents: 'KeyboardEvent' }[k] || k]; if (!c) throw oops('NotSupportedError', 'an unknown kind of event'); return new c(''); }
    createRange() { return new Range(); } createTreeWalker(r, w, f) { return new TreeWalker(r, w, f); } createNodeIterator(r, w, f) { return new TreeWalker(r, w, f, true); }
    importNode(n, deep) { const c = $.clone(n, deep); if (customs.size) $.dashed(c).forEach(upgrade); return c; } adoptNode(n) { if (n.parentNode) n.parentNode.removeChild(n); return n; }
    elementFromPoint(x, y) { const v = $.view(); return x < 0 || y < 0 || x >= v[2] || y >= v[3] ? null : $.at(x + v[0], y + v[1]) || $.html(); } elementsFromPoint(x, y) { const r = []; for (let e = this.elementFromPoint(x, y); e; e = e.parentElement) r.push(e); return r; }
    caretRangeFromPoint() { return null; } caretPositionFromPoint() { return null; } getSelection() { return selection; } getElementsByTagNameNS(_, n) { return this.getElementsByTagName(n); }
    write(...t) { written += t.join(''); if (!current) writeOut(null); } writeln(...t) { this.write(...t, '\n'); } open() { return this; } close() {}
    execCommand() { return false; } queryCommandSupported() { return false; } queryCommandEnabled() { return false; } queryCommandState() { return false; } hasStorageAccess() { return Promise.resolve(false); } requestStorageAccess() { return refuse(); } exitPictureInPicture() { return Promise.resolve(); } exitPointerLock() {} getAnimations() { return []; }
    startViewTransition(f) { const g = typeof f === 'function' ? f : f && f.update, r = Promise.resolve(g ? g() : undefined); return { finished: r, ready: r, updateCallbackDone: r, skipTransition: nothing }; }
}
class HTMLDocument extends Document {} class XMLDocument extends Document {}
$.install({ d: Document.prototype }); hide(Document.prototype, upper); tag(Document, 'Document'); tag(HTMLDocument, 'HTMLDocument');
handlers(Document.prototype, EVENTS + ' readystatechange visibilitychange fullscreenchange fullscreenerror pointerlockchange DOMContentLoaded');
$.proto('#document', HTMLDocument.prototype);
const document = $.document();
const FONTS = Object.assign(new EventTarget(), { status: 'loaded', size: 0, load: () => Promise.resolve([]), check: () => true, add: nothing, delete: nothing, clear: nothing, has: () => false, forEach: nothing, values: () => [][Symbol.iterator](), [Symbol.iterator]: () => [][Symbol.iterator]() });
FONTS.ready = Promise.resolve(FONTS);
// A document that is not shown: a fragment that answers the same questions.
function apart(text) {
    const f = $.parse(String(text).replace(/<!doctype[^>]*>/i, '')), top = $.fragment(), root = $.element('html'), head = $.element('head'), body = $.element('body');
    top.appendChild(root); root.appendChild(head); root.appendChild(body);
    let open = true;
    while (f.firstChild) { const n = f.firstChild; if ((n.nodeType === 1 && !/^(TITLE|META|LINK|STYLE|SCRIPT|BASE|TEMPLATE)$/.test(n.tagName)) || (n.nodeType === 3 && n.data.trim())) open = false; (open ? head : body).appendChild(n); }
    const d = Object.create(Document.prototype), names = {};
    for (const k of ['querySelector', 'querySelectorAll', 'appendChild', 'removeChild', 'insertBefore', 'contains', 'getElementById']) names[k] = (...a) => top[k](...a);
    hide(d, { ...names, getElementsByTagName: n => root.getElementsByTagName(n), getElementsByClassName: n => root.getElementsByClassName(n), addEventListener: nothing, removeEventListener: nothing, open: () => d, close: nothing, write: t => { body.appendChild($.parse(t)); } });
    getters(d, { documentElement: () => root, head: () => head, body: () => body, defaultView: () => null, childNodes: () => top.childNodes, children: () => top.children, firstChild: () => root, firstElementChild: () => root, nodeType: () => 9, nodeName: () => '#document', parentNode: () => null, readyState: () => 'complete' });
    return d;
}
const IMPLEMENTATION = { hasFeature: () => true, createHTMLDocument: t => apart('<title>' + escapeText(String(t ?? '')) + '</title>'), createDocument: () => apart(''), createDocumentType: () => DOCTYPE };
class DOMParser { parseFromString(t, kind) { return apart(kind && kind !== 'text/html' ? String(t).replace(/<\?xml[^>]*>/, '') : t); } }
class XMLSerializer { serializeToString(n) { return n.nodeType === 1 ? outer(n) : n.nodeType === 9 ? outer(n.documentElement) : n.nodeType === 3 ? escapeText(n.data) : [...n.childNodes].map(k => this.serializeToString(k)).join(''); } }
const NodeFilter = { FILTER_ACCEPT: 1, FILTER_REJECT: 2, FILTER_SKIP: 3, SHOW_ALL: 0xFFFFFFFF, SHOW_ELEMENT: 1, SHOW_ATTRIBUTE: 2, SHOW_TEXT: 4, SHOW_COMMENT: 128, SHOW_DOCUMENT: 256, SHOW_DOCUMENT_FRAGMENT: 1024 };
class TreeWalker {
    #flat;
    constructor(root, what = 0xFFFFFFFF, filter = null, flat = false) { this.root = root; this.whatToShow = what; this.filter = filter; this.currentNode = root; this.#flat = flat ? 1 : 0; }
    #ask(n) { if (!(this.whatToShow >>> (n.nodeType - 1) & 1)) return 3; const f = this.filter; return f ? typeof f === 'function' ? f(n) : f.acceptNode(n) : 1; }
    nextNode() {
        let n = this.currentNode, r = 1;
        if (this.#flat === 1) { this.#flat = 2; if (this.#ask(n) === 1) return n; }
        for (;;) {
            if (r !== 2 && n.firstChild) n = n.firstChild; else { while (n && n !== this.root && !n.nextSibling) n = n.parentNode; if (!n || n === this.root) return null; n = n.nextSibling; }
            r = this.#ask(n);
            if (r === 1) return this.currentNode = n;
            if (this.#flat) r = 3;
        }
    }
    previousNode() { let n = this.currentNode; while (n !== this.root) { let p = n.previousSibling; if (p) { while (p.lastChild) p = p.lastChild; n = p; } else n = n.parentNode; if (!n) return null; if (this.#ask(n) === 1) return this.currentNode = n; } return null; }
    parentNode() { let n = this.currentNode; while (n && n !== this.root) { n = n.parentNode; if (n && this.#ask(n) === 1) return this.currentNode = n; } return null; }
    #step(k, next) { let n = this.currentNode[k]; while (n) { if (this.#ask(n) === 1) return this.currentNode = n; n = n[next]; } return null; }
    firstChild() { return this.#step('firstChild', 'nextSibling'); } lastChild() { return this.#step('lastChild', 'previousSibling'); } nextSibling() { return this.#step('nextSibling', 'nextSibling'); } previousSibling() { return this.#step('previousSibling', 'previousSibling'); } detach() {}
}
const indexOf = n => [...n.parentNode.childNodes].indexOf(n);
class Range {
    constructor() { this.startContainer = this.endContainer = document; this.startOffset = this.endOffset = 0; }
    get collapsed() { return this.startContainer === this.endContainer && this.startOffset === this.endOffset; } get commonAncestorContainer() { let n = this.startContainer; while (n && !n.contains(this.endContainer)) n = n.parentNode; return n || document; }
    setStart(n, i) { this.startContainer = n; this.startOffset = i; if (this.endContainer === document) this.setEnd(n, i); } setEnd(n, i) { this.endContainer = n; this.endOffset = i; if (this.startContainer === document) this.setStart(n, i); }
    collapse(start) { if (start) { this.endContainer = this.startContainer; this.endOffset = this.startOffset; } else { this.startContainer = this.endContainer; this.startOffset = this.endOffset; } }
    setStartBefore(n) { this.setStart(n.parentNode, indexOf(n)); } setStartAfter(n) { this.setStart(n.parentNode, indexOf(n) + 1); } setEndBefore(n) { this.setEnd(n.parentNode, indexOf(n)); } setEndAfter(n) { this.setEnd(n.parentNode, indexOf(n) + 1); }
    selectNode(n) { this.startContainer = this.endContainer = n.parentNode; this.startOffset = indexOf(n); this.endOffset = this.startOffset + 1; } selectNodeContents(n) { this.startContainer = this.endContainer = n; this.startOffset = 0; this.endOffset = n.nodeType === 3 ? n.data.length : n.childNodes.length; }
    #take(remove) { // of one container only, or of its direct children
        const f = $.fragment(), n = this.startContainer, m = this.endContainer;
        if (n === m && n.nodeType === 3) { f.appendChild($.text(n.data.slice(this.startOffset, this.endOffset))); if (remove) n.data = n.data.slice(0, this.startOffset) + n.data.slice(this.endOffset); }
        else {
            const up = this.commonAncestorContainer, l = [...up.childNodes], a = n === up ? this.startOffset : l.findIndex(k => k.contains(n)), b = m === up ? this.endOffset : l.findIndex(k => k.contains(m)) + 1;
            for (const k of l.slice(a, b)) f.appendChild(remove ? k : k.cloneNode(true));
        }
        if (remove) this.collapse(true);
        return f;
    }
    deleteContents() { this.#take(true); } extractContents() { return this.#take(true); } cloneContents() { return this.#take(false); } surroundContents(e) { e.appendChild(this.#take(true)); this.insertNode(e); }
    insertNode(n) { const c = this.startContainer; if (c.nodeType === 3) c.parentNode.insertBefore(n, this.startOffset ? c.splitText(this.startOffset) : c); else c.insertBefore(n, c.childNodes[this.startOffset] || null); }
    cloneRange() { return Object.assign(new Range(), { startContainer: this.startContainer, startOffset: this.startOffset, endContainer: this.endContainer, endOffset: this.endOffset }); } toString() { return this.#take(false).textContent; } createContextualFragment(t) { return $.parse(t, true); } detach() {}
    getBoundingClientRect() { const n = this.startContainer; return n !== document ? rectOf(n) : new DOMRect(); } getClientRects() { return [this.getBoundingClientRect()]; } compareBoundaryPoints() { return 0; } intersectsNode() { return false; } isPointInRange() { return false; } comparePoint() { return 0; }
}
hide(Range, { START_TO_START: 0, START_TO_END: 1, END_TO_END: 2, END_TO_START: 3 }); hide(Range.prototype, { START_TO_START: 0, START_TO_END: 1, END_TO_END: 2, END_TO_START: 3 });
class Selection {
    #r = null; get rangeCount() { return this.#r ? 1 : 0; } get anchorNode() { return this.#r && this.#r.startContainer; } get focusNode() { return this.#r && this.#r.endContainer; } get anchorOffset() { return this.#r ? this.#r.startOffset : 0; } get focusOffset() { return this.#r ? this.#r.endOffset : 0; } get isCollapsed() { return !this.#r || this.#r.collapsed; } get type() { return this.#r ? this.#r.collapsed ? 'Caret' : 'Range' : 'None'; }
    getRangeAt(i) { if (i || !this.#r) throw oops('IndexSizeError', 'no such range'); return this.#r; } addRange(r) { this.#r = r; } removeAllRanges() { this.#r = null; } removeRange() { this.#r = null; } empty() { this.#r = null; } collapse(n, i = 0) { if (!n) { this.#r = null; return; } const r = new Range(); r.setStart(n, i); this.#r = r; } setPosition(n, i) { this.collapse(n, i); }
    collapseToStart() { if (this.#r) this.#r.collapse(true); } collapseToEnd() { if (this.#r) this.#r.collapse(false); } extend(n, i = 0) { if (this.#r) this.#r.setEnd(n, i); } selectAllChildren(n) { this.#r = new Range(); this.#r.selectNodeContents(n); } setBaseAndExtent(a, i, b, j) { this.#r = new Range(); this.#r.setStart(a, i); this.#r.setEnd(b, j); } modify() {} containsNode() { return false; } deleteFromDocument() { if (this.#r) this.#r.deleteContents(); } toString() { return this.#r ? this.#r.toString() : ''; }
}
const selection = new Selection();

// ---- Observers ----
const watchers = new Set(), KEEP = {}; // KEEP stands for custom elements that want to hear of attributes
let notes = false, noteTo, giveTo;
class MutationObserver {
    #f; #on = []; #q = [];
    static {
        noteTo = (w, r) => {
            for (const { n, o } of w.#on) {
                if (!o[r.type] || (n !== r.target && !(o.subtree && n.contains(r.target))) || (r.type === 'attributes' && o.attributeFilter && !o.attributeFilter.includes(r.attributeName))) continue;
                w.#q.push((r.type === 'attributes' ? o.attributeOldValue : o.characterDataOldValue) ? r : { ...r, oldValue: null });
                if (!notes) { notes = true; queueMicrotask(() => { notes = false; for (const k of [...watchers]) if (k !== KEEP) giveTo(k); }); }
                return;
            }
        };
        giveTo = w => { const q = w.takeRecords(); if (q.length) attempt(w.#f, w, q, w); };
    }
    constructor(f) { if (typeof f !== 'function') throw new TypeError('a function was expected'); this.#f = f; }
    observe(n, o = {}) {
        if (!$.bag(n)) throw new TypeError('a node was expected');
        o = { ...o };
        if (o.attributes === undefined && (o.attributeOldValue || o.attributeFilter)) o.attributes = true;
        if (o.characterData === undefined && o.characterDataOldValue) o.characterData = true;
        if (!o.childList && !o.attributes && !o.characterData) throw new TypeError('nothing to observe');
        this.#on = this.#on.filter(x => x.n !== n); this.#on.push({ n, o });
        watchers.add(this); $.watch(true);
    }
    disconnect() { this.#on = []; this.#q = []; watchers.delete(this); if (!watchers.size) $.watch(false); } takeRecords() { const q = this.#q; this.#q = []; return q; }
}
function note(type, target, a, b, c, d) { // childList: added, removed, before, after; attributes: name, old; characterData: d is the old text
    const r = { type, target, addedNodes: [], removedNodes: [], previousSibling: null, nextSibling: null, attributeName: null, attributeNamespace: null, oldValue: null };
    if (type === 'childList') { if (a) r.addedNodes.push(a); if (b) r.removedNodes.push(b); r.previousSibling = c; r.nextSibling = d; }
    else if (type === 'attributes') {
        r.attributeName = a; r.oldValue = b;
        const k = customs.get(target.localName);
        if (k && k.watch.includes(a) && bag(target).custom === 1 && target.attributeChangedCallback) attempt(target.attributeChangedCallback, target, a, b, target.getAttribute(a), null);
    } else r.oldValue = d;
    for (const w of watchers) if (w !== KEEP) noteTo(w, r);
}
const seers = new Set(), sizers = new Set();
let looking = false, seeOf, sizeOf;
const lookSoon = () => { if (!looking && (seers.size || sizers.size)) { looking = true; later(look, 1); } };
function look() { looking = false; const v = $.view(true); for (const s of [...sizers]) sizeOf(s); for (const s of [...seers]) seeOf(s, v); }
class IntersectionObserver {
    #f; #on = new Map();
    static {
        seeOf = (s, v) => {
            const m = s.rootMargin.trim().split(/\s+/).map(x => x.endsWith('%') ? parseFloat(x) * v[3] / 100 : parseFloat(x) || 0), t = m[0], r = m[1] ?? t, b = m[2] ?? t, l = m[3] ?? r, q = [];
            for (const [e, was] of s.#on) {
                const box = e.isConnected && $.box(e), at = box ? new DOMRect(box[0] - v[0], box[1] - v[1], box[2], box[3]) : new DOMRect(), x0 = Math.max(at.left, -l), y0 = Math.max(at.top, -t), x1 = Math.min(at.right, v[2] + r), y1 = Math.min(at.bottom, v[3] + b), hit = !!box && x1 >= x0 && y1 >= y0;
                const part = hit ? at.width * at.height ? (x1 - x0) * (y1 - y0) / (at.width * at.height) : 1 : 0, step = hit ? 1 + s.thresholds.filter(k => part >= k).length : 0;
                if (step === was) continue;
                s.#on.set(e, step);
                q.push({ target: e, isIntersecting: hit, intersectionRatio: part, boundingClientRect: at, intersectionRect: hit ? new DOMRect(x0, y0, x1 - x0, y1 - y0) : new DOMRect(), rootBounds: new DOMRect(0, 0, v[2], v[3]), time: clock() });
            }
            if (q.length) attempt(s.#f, s, q, s);
        };
    }
    constructor(f, o) { o = o || {}; this.#f = f; this.root = o.root || null; this.rootMargin = o.rootMargin || '0px 0px 0px 0px'; this.thresholds = [].concat(o.threshold ?? 0); }
    observe(e) { if (!this.#on.has(e)) this.#on.set(e, -1); seers.add(this); lookSoon(); } unobserve(e) { this.#on.delete(e); } disconnect() { this.#on.clear(); seers.delete(this); } takeRecords() { return []; }
}
class ResizeObserver {
    #f; #on = new Map();
    static {
        sizeOf = s => {
            const q = [];
            for (const [e, was] of s.#on) {
                const w = e.clientWidth || 0, h = e.clientHeight || 0, k = w + 'x' + h;
                if (k === was) continue;
                s.#on.set(e, k);
                const size = [{ inlineSize: w, blockSize: h }];
                q.push({ target: e, contentRect: new DOMRect(0, 0, w, h), contentBoxSize: size, borderBoxSize: size, devicePixelContentBoxSize: size });
            }
            if (q.length) attempt(s.#f, s, q, s);
        };
    }
    constructor(f) { this.#f = f; } observe(e) { this.#on.set(e, ''); sizers.add(this); lookSoon(); } unobserve(e) { this.#on.delete(e); } disconnect() { this.#on.clear(); sizers.delete(this); }
}
class PerformanceObserver { observe() {} disconnect() {} takeRecords() { return []; } }
hide(PerformanceObserver, { supportedEntryTypes: [] });

// ---- Elements of the page's own making ----
const customs = new Map(), awaited = new Map();
function upgrade(e) {
    const c = customs.get(e.localName);
    if (!c) return;
    const b = bag(e);
    if (!b.custom) {
        b.custom = 1;
        making.push({ e, c: c.c, done: false });
        try { new c.c(); } catch (x) { b.custom = 2; report(x); } finally { making.pop(); }
        if (b.custom === 1 && e.attributeChangedCallback) for (const a of c.watch) if (e.hasAttribute(a)) attempt(e.attributeChangedCallback, e, a, null, e.getAttribute(a), null);
    }
    if (b.custom === 1 && e.isConnected && !b.in) { b.in = true; if (e.connectedCallback) attempt(e.connectedCallback, e); }
}
$.clone = Function.prototype.call.bind(Node.prototype.cloneNode);
Node.prototype.cloneNode = parts({ cloneNode(deep) { const c = $.clone(this, deep); if (customs.size) $.dashed(c, this).forEach(upgrade); return c; } }).cloneNode.value;
Object.defineProperty(Node.prototype, 'cloneNode', { enumerable: false });
const removed = list => { for (const e of list) { const b = bag(e); if (b.in && !e.isConnected) { b.in = false; if (e.disconnectedCallback) attempt(e.disconnectedCallback, e); } } };
class CustomElementRegistry {
    define(n, c) {
        n = String(n);
        if (!/^[a-z][^A-Z]*-/.test(n)) throw oops('SyntaxError', 'this is no name for a custom element');
        if (typeof c !== 'function') throw new TypeError('a class was expected');
        if (customs.has(n) || byClass.has(c)) throw oops('NotSupportedError', n + ' is defined already');
        const watch = [...c.observedAttributes || []].map(a => String(a).toLowerCase());
        customs.set(n, { c, watch }); byClass.set(c, n); $.custom(true);
        if (watch.length) { watchers.add(KEEP); $.watch(true); }
        for (const e of [...document.querySelectorAll(n)]) upgrade(e);
        const w = awaited.get(n);
        if (w) { awaited.delete(n); w.ok(c); }
    }
    get(n) { const c = customs.get(n); return c && c.c; } getName(c) { return byClass.get(c) ?? null; } upgrade(r) { for (const e of [r, ...r.querySelectorAll('*')]) if (e.localName) upgrade(e); }
    whenDefined(n) { const c = customs.get(n); if (c) return Promise.resolve(c.c); let w = awaited.get(n); if (!w) { w = {}; w.p = new Promise(r => { w.ok = r; }); awaited.set(n, w); } return w.p; }
}
const customElements = new CustomElementRegistry();

// ---- Scripts of the page ----
const requests = new Map();
let requestId = 0;
const send = (script, url, method, head, body, cookies, done) => {
    const id = ++requestId;
    requests.set(id, done);
    if (!$.send(id, script, url, method, head, body, cookies)) { requests.delete(id); later(() => done(0, url, '', new Uint8Array(0))); }
    return id;
};
function answer(id, status, url, head, body) { const f = requests.get(id); if (f) { if (status >= 0) requests.delete(id); f(status, url, head, body); } }
const queue = [], ordered = [], early = []; // of the page; added by scripts with async = false; async ones that are here
let asyncs = 0, loaded = false, resourcesIn = false, imports = null, pumping = false;
const typeOf = s => {
    const t = (s.getAttribute('type') ?? '').trim().toLowerCase(), l = s.getAttribute('language');
    if (!t) return !l || /^(java|ecma)script/i.test(l) ? 'js' : '';
    return t === 'module' ? 'module' : t === 'importmap' ? 'map' : /^(text|application)\/(x-)?(java|ecma|j)script/.test(t) ? 'js' : '';
};
function writeOut(after) { // document.write
    if (!written) return;
    const f = $.parse(written, true), p = after && after.parentNode;
    written = '';
    if (p && p !== $.head()) p.insertBefore(f, after.nextSibling); else if ($.body()) $.body().insertBefore(f, p ? $.body().firstChild : null);
}
function runText(s, text, url) { const was = current; current = s; attempt(() => { $.run(text, url, 1); }); current = was; if (!was) writeOut(s); }
function prepare(s, parsed) { // what is left to be done with it, or null
    if ($.begun(s) || !s.isConnected) return null;
    const t = typeOf(s), src = s.hasAttribute('src');
    if (!t || (!src && !s.textContent.trim())) return null;
    $.begun(s, true);
    if (t === 'js' && s.hasAttribute('nomodule')) return null;
    if (t === 'map') { if (!imports) attempt(() => { imports = JSON.parse(s.textContent); }); return null; }
    const k = { s, t, src, ready: !src && t === 'js', later: t === 'module' || (src && s.hasAttribute('defer')), run: null };
    const alone = (src || t === 'module') && (parsed ? s.hasAttribute('async') : bag(s).async !== false);
    const here_ = () => { k.ready = true; if (alone) early.push(k); pump(); };
    if (alone) asyncs++;
    if (t === 'module') {
        const url = src ? full(s.getAttribute('src')) : join(here) + '#' + ++requestId, got = (src ? getModule(url) : makeModule(s.textContent, url)).then(m => joined(m));
        k.run = () => { got.then(m => $.runModule(m)).then(() => { if (src) tell(s, 'load'); }, e => { report(e); tell(s, 'error'); }); };
        got.then(here_, here_);
    } else if (src) {
        const u = split(s.getAttribute('src'), baseOf());
        const done = (text, url) => { k.run = () => { if (text === null) { tell(s, 'error'); return; } runText(s, text, url); tell(s, 'load'); }; here_(); };
        if (!u || !s.getAttribute('src')) later(() => done(null, ''));
        else if (u.protocol === 'data:' || u.protocol === 'blob:') readLocal(join(u)).then(r => done(r.bytes, join(u)), () => done(null, ''));
        else send(true, join(u), 'GET', '', null, false, (status, last, _, body) => done(status >= 200 && status < 300 ? body : null, last || join(u)));
    } else k.run = () => runText(s, s.textContent, join(here));
    return alone ? null : k;
}
const pump = () => { if (!pumping) { pumping = true; later(go); } };
function go() { // one step
    pumping = false;
    while (ordered.length && ordered[0].ready) ordered.shift().run();
    if (queue.length) {
        const at = Math.max(0, queue.findIndex(q => !q.later));
        if (queue[at].ready) { queue.splice(at, 1)[0].run(); pump(); return; }
    }
    if (early.length) { asyncs--; early.shift().run(); pump(); return; } // after what stood before them and was ready
    if (queue.length) return;
    if (ready === 'loading') { ready = 'interactive'; tell(document, 'readystatechange'); tell(document, 'DOMContentLoaded', { bubbles: true }); pump(); }
    else if (!loaded && !asyncs && resourcesIn) { loaded = true; ready = 'complete'; tell(document, 'readystatechange'); tell(G, 'load'); tell(G, 'pageshow', {}, KINDS.PageTransitionEvent); lookSoon(); }
}
const linked = l => { if (/preload|prefetch|preconnect/.test(l.rel) && !/stylesheet/.test(l.rel) && l.href) later(() => tell(l, 'load')); };
function begin() {
    for (const e of ['mouseover', 'mouseout', 'mouseenter', 'mouseleave', 'mousemove', 'pointerover', 'pointerout', 'pointermove', 'wheel']) if (document.querySelector('[on' + e + ']')) listening[e] = 1;
    for (const s of [...document.querySelectorAll('script')]) { bag(s).parsed = true; const k = prepare(s, true); if (k) queue.push(k); }
    for (const l of document.querySelectorAll('link')) linked(l);
    for (const e of document.querySelectorAll('iframe')) if (!$.frame(e)) later(() => tell(e, 'load'));
    for (const e of document.querySelectorAll('video,audio')) mediaChanged(e);
    later(() => { resourcesIn = true; pump(); }, 12000);
    pump();
}
function inserted(list) {
    for (const e of list) {
        const t = e.tagName;
        if (t === 'SCRIPT') { const k = prepare(e, false); if (k) { if (k.ready) k.run(); else { ordered.push(k); pump(); } } }
        else if (t === 'LINK') linked(e); else if (t === 'IFRAME') { if (!$.frame(e)) later(() => tell(e, 'load')); } else if (t === 'STYLE' && bag(e).on) later(() => tell(e, 'load')); else if (t === 'VIDEO' || t === 'AUDIO') mediaChanged(e); else if (t === 'SOURCE') { if (e.parentNode && e.parentNode.canPlayType) mediaChanged(e.parentNode); }
        else if (e.localName.includes('-')) upgrade(e);
    }
}
// Modules: every one is fetched once, with all it needs, before it runs.
const modules = new Map();
const findModule = (name, from) => {
    const maps = imports ? [...Object.entries(imports.scopes || {}).filter(([k]) => from.startsWith(full(k))).map(([, v]) => v), imports.imports || {}] : [];
    const u = /^(\.{0,2}\/|[a-z][a-z0-9+.\-]*:)/i.test(name) ? split(name, split(from, null) || here) : null, asked = u ? join(u) : name;
    for (const m of maps) {
        for (const k of [name, asked]) if (typeof m[k] === 'string') return full(m[k]);
        let best = '';
        for (const k in m) if (k.endsWith('/') && k.length > best.length && name.startsWith(k)) best = k;
        if (best) return full(m[best]) + name.slice(best.length);
    }
    if (!u) throw new TypeError('"' + name + '" is not an address and no import map explains it');
    return asked;
};
async function makeModule(text, url) {
    const m = { m: $.module(text, url), needs: [], joined: null };
    for (const name of $.requests(m.m)) m.needs.push([name, getModule(findModule(name, url.replace(/#\d+$/, '')))]);
    return m;
}
function getModule(url) {
    let p = modules.get(url);
    if (p) return p;
    p = /^(data|blob):/.test(url) ? readLocal(url).then(r => makeModule(r.bytes, url)) : new Promise((ok, no) => {
        send(true, url, 'GET', '', null, false, (status, last, head, body) => {
            if (status < 200 || status > 299) no(new TypeError('The module ' + url + ' did not load'));
            else makeModule(/\bcontent-type:[^\n]*json/i.test(head) ? 'export default ' + $.string(body) : body, last || url).then(ok, no);
        });
    });
    modules.set(url, p);
    p.catch(nothing);
    return p;
}
async function joined(m) { // everything below it is here: link them, then hand it out
    const all = new Set([m]);
    for (const k of all) for (const [, p] of k.needs) all.add(await p);
    for (const k of all) if (!k.joined) { k.joined = true; for (const [name, p] of k.needs) { const n = await p; $.link(k.m, name, n.m); } }
    return m.m;
}
named.import = async (from, name) => { const m = await joined(await getModule(findModule(String(name), (from || join(here)).replace(/#\d+$/, '')))); await $.runModule(m); return m; };
