
// ---- Nodes ----
class Node extends EventTarget {
    constructor() { super(); illegal(); }
    get baseURI() { return join(baseOf()); }
    getRootNode(o) { let n = this; for (;;) { while (n.parentNode) n = n.parentNode; const h = o && o.composed && bag(n).host; if (!h) return n; n = h; } }
    isSameNode(n) { return n === this; }
    isEqualNode(n) { return !!n && n.nodeType === this.nodeType && (this.nodeType === 1 ? outer(n) === outer(this) : n.textContent === this.textContent); }
    normalize() {
        for (let k = this.firstChild; k;) {
            const n = k.nextSibling;
            if (k.nodeType !== 3) k.normalize(); else if (!k.data) k.remove(); else if (n && n.nodeType === 3) { k.data += n.data; n.remove(); continue; }
            k = n;
        }
    }
    lookupNamespaceURI() { return null; } isDefaultNamespace() { return true; } lookupPrefix() { return null; }
}
const NODE = { ELEMENT_NODE: 1, ATTRIBUTE_NODE: 2, TEXT_NODE: 3, CDATA_SECTION_NODE: 4, PROCESSING_INSTRUCTION_NODE: 7, COMMENT_NODE: 8, DOCUMENT_NODE: 9, DOCUMENT_TYPE_NODE: 10, DOCUMENT_FRAGMENT_NODE: 11,
    DOCUMENT_POSITION_DISCONNECTED: 1, DOCUMENT_POSITION_PRECEDING: 2, DOCUMENT_POSITION_FOLLOWING: 4, DOCUMENT_POSITION_CONTAINS: 8, DOCUMENT_POSITION_CONTAINED_BY: 16, DOCUMENT_POSITION_IMPLEMENTATION_SPECIFIC: 32 };
hide(Node, NODE); hide(Node.prototype, NODE);
const nodesOf = list => { if (list.length === 1 && $.bag(list[0])) return list[0]; const f = $.fragment(); for (const n of list) f.appendChild($.bag(n) ? n : $.text(n)); return f; };
const upper = { // of everything that has children
    append(...n) { this.appendChild(nodesOf(n)); }, prepend(...n) { this.insertBefore(nodesOf(n), this.firstChild); },
    replaceChildren(...n) { const f = nodesOf(n); while (this.lastChild) this.removeChild(this.lastChild); this.appendChild(f); }
};
const lower = { // of everything that has a parent
    before(...n) { const p = this.parentNode; if (p) p.insertBefore(nodesOf(n), this); },
    after(...n) { const p = this.parentNode; let x = this.nextSibling; while (x && n.includes(x)) x = x.nextSibling; if (p) p.insertBefore(nodesOf(n), x); },
    replaceWith(...n) { const p = this.parentNode; if (!p) return; let x = this.nextSibling; while (x && n.includes(x)) x = x.nextSibling; const f = nodesOf(n); if (this.parentNode === p && f !== this) p.removeChild(this); p.insertBefore(f, x); }
};
const born = (c, f) => { // "new Text()" makes a node, which our own classes cannot
    const g = { [c.name]: function (...a) { if (!new.target) throw new TypeError('use new'); const o = f(...a); if (new.target !== g) Object.setPrototypeOf(o, new.target.prototype); return o; } }[c.name];
    g.prototype = c.prototype; Object.setPrototypeOf(g, Object.getPrototypeOf(c)); hide(g.prototype, { constructor: g });
    return g;
};
class CharacterData extends Node {
    get length() { return this.data.length; }
    appendData(t) { this.data += t; } insertData(i, t) { this.replaceData(i, 0, t); } deleteData(i, n) { this.replaceData(i, n, ''); }
    replaceData(i, n, t) { const d = this.data; if (i > d.length) throw oops('IndexSizeError', 'behind the end'); this.data = d.slice(0, i) + t + d.slice(i + n); } substringData(i, n) { return this.data.substr(i, n); }
}
hide(CharacterData.prototype, lower);
const Text = born(class Text extends CharacterData {
    splitText(i) { const t = $.text(this.data.slice(i)); this.data = this.data.slice(0, i); if (this.parentNode) this.parentNode.insertBefore(t, this.nextSibling); return t; }
    get wholeText() { return this.data; } get assignedSlot() { return openSlot(this); } get assignedSlot0() { return slotOf(this); }
}, (t = '') => $.text(t));
class CDATASection extends Text {}
class ProcessingInstruction extends CharacterData {} // HTML has none of these two, but libraries expect the names
const Comment = born(class Comment extends CharacterData {}, (t = '') => $.comment(t));
const DocumentFragment = born(class DocumentFragment extends Node {}, () => $.fragment());
hide(DocumentFragment.prototype, upper);
const shadowOf = n => { // also one that the page was written with
    const b = bag(n);
    if (b.shadow) return b.shadow;
    const s = $.shadowOf(n);
    if (!s) return null;
    Object.setPrototypeOf(s, ShadowRoot.prototype);
    Object.assign(bag(s), { host: n, mode: 'open', written: true });
    return b.shadow = s;
};
const slotOf = n => {
    const h = n.parentNode, s = h && h.nodeType === 1 && shadowOf(h);
    if (!s) return null;
    const name = n.nodeType === 1 ? n.getAttribute('slot') || '' : '';
    for (const k of s.querySelectorAll('slot')) if ((k.getAttribute('name') || '') === name) return k;
    return null;
};
const openSlot = n => { const s = slotOf(n); return s && bag(treeOf(s)).mode === 'open' ? s : null; };
const given = (slot, flat) => {
    const h = bag(treeOf(slot)).host, name = slot.getAttribute('name') || '';
    let l = h ? [...h.childNodes].filter(n => (n.nodeType === 1 ? n.getAttribute('slot') || '' : n.nodeType === 3 ? '' : null) === name && slotOf(n) === slot) : [];
    if (flat && h) { if (!l.length) l = [...slot.childNodes].filter(n => n.nodeType === 1 || n.nodeType === 3); l = l.flatMap(n => n.localName === 'slot' && bag(treeOf(n)).host ? given(n, true) : [n]); }
    return l;
};
class ShadowRoot extends Node {} // a DocumentFragment, but not one that pages can make
Object.setPrototypeOf(ShadowRoot, DocumentFragment); Object.setPrototypeOf(ShadowRoot.prototype, DocumentFragment.prototype);
class DOMRectReadOnly {
    constructor(x = 0, y = 0, width = 0, height = 0) { this.x = x; this.y = y; this.width = width; this.height = height; }
    get left() { return Math.min(this.x, this.x + this.width); } get top() { return Math.min(this.y, this.y + this.height); } get right() { return Math.max(this.x, this.x + this.width); } get bottom() { return Math.max(this.y, this.y + this.height); }
    toJSON() { return { x: this.x, y: this.y, width: this.width, height: this.height, top: this.top, right: this.right, bottom: this.bottom, left: this.left }; }
}
class DOMRect extends DOMRectReadOnly { static fromRect(r = {}) { return new DOMRect(r.x, r.y, r.width, r.height); } }
class NodeList { constructor() { illegal(); } item(i) { return this[i] || null; } }
class HTMLCollection { constructor() { illegal(); } item(i) { return this[i] || null; } namedItem(k) { for (const e of this) if (e.id === k || e.getAttribute('name') === k) return e; return null; } }
for (const c of [NodeList, HTMLCollection]) { Object.defineProperty(c.prototype, Symbol.iterator, { value: Array.prototype[Symbol.iterator], writable: true, configurable: true }); tag(c, c.name); }
hide(NodeList.prototype, { forEach: Array.prototype.forEach, entries: Array.prototype.entries, keys: Array.prototype.keys, values: Array.prototype.values });
named['#nodes'] = NodeList.prototype; named['#collection'] = HTMLCollection.prototype;

class DOMTokenList {
    #e; #a;
    constructor(e, a) { this.#e = e; this.#a = a; }
    get #l() { const t = this.#e.getAttribute(this.#a); return t ? [...new Set(t.split(/[ \t\n\r\f]+/).filter(x => x))] : []; }
    #put(l) { this.#e.setAttribute(this.#a, l.join(' ')); }
    #ok(t) { t = String(t); if (!t) throw oops('SyntaxError', 'an empty name'); if (/[ \t\n\r\f]/.test(t)) throw oops('InvalidCharacterError', 'a blank in a name'); return t; }
    get length() { return this.#l.length; } get value() { return this.#e.getAttribute(this.#a) || ''; } set value(v) { this.#e.setAttribute(this.#a, v); }
    item(i) { return this.#l[i] ?? null; } contains(t) { return this.#l.includes(String(t)); }
    add(...n) { const l = this.#l, k = l.length; for (const t of n) if (!l.includes(this.#ok(t))) l.push(String(t)); if (l.length !== k) this.#put(l); }
    remove(...n) { const l = this.#l, r = l.filter(t => !n.some(x => this.#ok(x) === t)); if (r.length !== l.length) this.#put(r); }
    toggle(t, force) { const l = this.#l, i = l.indexOf(this.#ok(t)); if (i >= 0) { if (force) return true; l.splice(i, 1); this.#put(l); return false; } if (force === false) return false; l.push(String(t)); this.#put(l); return true; }
    replace(a, b) { const l = this.#l, i = l.indexOf(String(a)); if (i < 0) return false; l[i] = this.#ok(b); this.#put([...new Set(l)]); return true; }
    supports(t) { return this.#a !== 'sandbox' || /^allow-(downloads|forms|modals|orientation-lock|pointer-lock|popups|popups-to-escape-sandbox|presentation|same-origin|scripts|top-navigation|top-navigation-by-user-activation|top-navigation-to-custom-protocols)$/i.test(t); } toString() { return this.value; }
    forEach(f, s) { this.#l.forEach((t, i) => f.call(s, t, i, this)); } entries() { return this.#l.entries(); } keys() { return this.#l.keys(); } values() { return this.#l.values(); } [Symbol.iterator]() { return this.#l[Symbol.iterator](); }
}
for (let i = 0; i < 24; i++) Object.defineProperty(DOMTokenList.prototype, i, { get() { return this.item(i) ?? undefined; }, configurable: true });
tag(DOMTokenList, 'DOMTokenList');

// ---- Styles ----
const PROPS = ('align-content align-items align-self all animation animation-delay animation-direction animation-duration animation-fill-mode animation-iteration-count animation-name animation-play-state animation-timing-function appearance aspect-ratio backdrop-filter backface-visibility background background-attachment background-blend-mode background-clip background-color background-image background-origin background-position background-position-x background-position-y background-repeat background-size block-size '
    + 'border border-bottom border-bottom-color border-bottom-left-radius border-bottom-right-radius border-bottom-style border-bottom-width border-collapse border-color border-image border-image-source border-left border-left-color border-left-style border-left-width border-radius border-right border-right-color border-right-style border-right-width border-spacing border-style border-top border-top-color border-top-left-radius border-top-right-radius border-top-style border-top-width border-width bottom box-shadow box-sizing break-after break-before break-inside '
    + 'caption-side caret-color clear clip clip-path clip-rule color color-scheme column-count column-fill column-gap column-rule column-span column-width columns contain container container-name container-type content content-visibility counter-increment counter-reset cursor direction display empty-cells fill fill-opacity fill-rule filter flex flex-basis flex-direction flex-flow flex-grow flex-shrink flex-wrap float flood-color flood-opacity font font-family font-feature-settings font-kerning font-size font-size-adjust font-stretch font-style font-variant font-variant-numeric font-weight '
    + 'gap grid grid-area grid-auto-columns grid-auto-flow grid-auto-rows grid-column grid-column-end grid-column-gap grid-column-start grid-gap grid-row grid-row-end grid-row-gap grid-row-start grid-template grid-template-areas grid-template-columns grid-template-rows height hyphens image-rendering inline-size inset inset-block inset-block-end inset-block-start inset-inline inset-inline-end inset-inline-start isolation justify-content justify-items justify-self left letter-spacing line-break line-height list-style list-style-image list-style-position list-style-type '
    + 'margin margin-block margin-block-end margin-block-start margin-bottom margin-inline margin-inline-end margin-inline-start margin-left margin-right margin-top mask mask-image mask-position mask-repeat mask-size max-block-size max-height max-inline-size max-width min-block-size min-height min-inline-size min-width mix-blend-mode object-fit object-position offset opacity order orphans outline outline-color outline-offset outline-style outline-width overflow overflow-anchor overflow-wrap overflow-x overflow-y overscroll-behavior overscroll-behavior-x overscroll-behavior-y '
    + 'padding padding-block padding-block-end padding-block-start padding-bottom padding-inline padding-inline-end padding-inline-start padding-left padding-right padding-top page-break-after page-break-before page-break-inside paint-order perspective perspective-origin place-content place-items place-self pointer-events position print-color-adjust quotes resize right rotate row-gap scale scroll-behavior scroll-margin scroll-margin-top scroll-padding scroll-snap-align scroll-snap-stop scroll-snap-type scrollbar-color scrollbar-gutter scrollbar-width shape-outside shape-rendering stop-color stop-opacity stroke stroke-dasharray stroke-dashoffset stroke-linecap stroke-linejoin stroke-miterlimit stroke-opacity stroke-width '
    + 'tab-size table-layout text-align text-align-last text-anchor text-decoration text-decoration-color text-decoration-line text-decoration-style text-decoration-thickness text-indent text-overflow text-rendering text-shadow text-size-adjust text-transform text-underline-offset top touch-action transform transform-box transform-origin transform-style transition transition-behavior transition-delay transition-duration transition-property transition-timing-function translate unicode-bidi user-select vertical-align visibility white-space white-space-collapse widows width will-change word-break word-spacing word-wrap writing-mode z-index zoom').split(' ');
const isProp = new Set(PROPS);
const DECL = /([^:;{}]+):((?:[^;"'(]|"(?:[^"\\]|\\[^])*"|'(?:[^'\\]|\\[^])*'|\((?:[^()"']|"[^"]*"|'[^']*'|\((?:[^()]|\([^()]*\))*\))*\))*)/g;
const camel = n => n.replace(/-([a-z])/g, (_, c) => c.toUpperCase());
const propName = n => { n = String(n); return n.startsWith('--') ? n : n.toLowerCase(); };
let styleOf;
class CSSStyleDeclaration {
    #e = null; #seen = null; #m = new Map(); #fixed = null;
    static { styleOf = (e, fixed) => { const s = new CSSStyleDeclaration(HOLDS); s.#e = e; s.#fixed = fixed || null; return s; }; }
    constructor(k) { if (k !== HOLDS) illegal(); }
    #read() {
        const t = this.#e.getAttribute('style') || '';
        if (t === this.#seen) return this.#m;
        this.#seen = t; this.#m = new Map();
        for (const [, k, v] of t.replace(/\/\*[^]*?\*\//g, '').matchAll(DECL)) { const x = v.trim(); if (x) this.#m.set(propName(k.trim()), x); }
        return this.#m;
    }
    #text() { let t = ''; for (const [k, v] of this.#m) t += (t ? ' ' : '') + k + ': ' + v + ';'; return t; }
    getPropertyValue(n) {
        n = propName(n);
        if (this.#fixed) return this.#fixed(n);
        const m = this.#read(), v = m.get(n);
        if (v !== undefined) return v.replace(/\s*!\s*important$/i, '');
        const s = /^(margin|padding)-(top|right|bottom|left)$/.exec(n);
        if (s && m.has(s[1])) { const p = m.get(s[1]).split(/\s+/); return { top: p[0], right: p[1] ?? p[0], bottom: p[2] ?? p[0], left: p[3] ?? p[1] ?? p[0] }[s[2]]; }
        return '';
    }
    getPropertyPriority(n) { return !this.#fixed && /!\s*important$/i.test(this.#read().get(propName(n)) || '') ? 'important' : ''; }
    setProperty(n, v, p) {
        if (this.#fixed) throw oops('NoModificationAllowedError', 'these styles are computed');
        n = propName(n);
        v = v == null ? '' : String(v).trim();
        const m = this.#read();
        if (!v) { if (!m.delete(n)) return; }
        else { const x = v + (p ? ' !important' : ''); if (m.get(n) === x || /[;{}]/.test(v.replace(/"[^"]*"|'[^']*'|\([^)]*\)/g, ''))) return; m.set(n, x); }
        this.#seen = this.#text();
        this.#e.setAttribute('style', this.#seen);
    }
    removeProperty(n) { const v = this.getPropertyValue(n); this.setProperty(n, ''); return v; }
    get cssText() { if (this.#fixed) return ''; this.#read(); return this.#text(); } set cssText(v) { if (!this.#fixed) this.#e.setAttribute('style', String(v)); }
    get length() { return this.#fixed ? PROPS.length : this.#read().size; } item(i) { return (this.#fixed ? PROPS : [...this.#read().keys()])[i] || ''; }
    get parentRule() { return null; } get cssFloat() { return this.getPropertyValue('float'); } set cssFloat(v) { this.setProperty('float', v); }
    *[Symbol.iterator]() { yield* this.#fixed ? PROPS : [...this.#read().keys()]; }
}
const styled = (names, p) => { const get = function () { return this.getPropertyValue(p); }, set = function (v) { this.setProperty(p, v); }; for (const n of names) both(CSSStyleDeclaration.prototype, n, get, set); };
for (const p of PROPS) styled(p.includes('-') ? [camel(p), p] : [p], p);
for (const p of 'transform transition animation user-select appearance transform-origin mask-image line-clamp box-orient tap-highlight-color overflow-scrolling font-smoothing text-size-adjust filter'.split(' ')) styled([camel('webkit-' + p), camel('-webkit-' + p)], isProp.has(p) ? p : '-webkit-' + p);
tag(CSSStyleDeclaration, 'CSSStyleDeclaration');

// ---- Elements ----
const SVG = 'http://www.w3.org/2000/svg', HTML = 'http://www.w3.org/1999/xhtml';
const once = (e, k, f) => { const b = bag(e); return b[k] ||= f(); };
const rectOf = e => { const b = $.box(e); if (!b) return new DOMRect(); const v = $.view(); return new DOMRect(b[0] - v[0], b[1] - v[1], b[2], b[3]); };
const edge = (e, p) => parseFloat($.computed(e, p)) || 0;
const isRoot = e => e === $.html() || e === $.body();
const inside = (e, side) => { // clientWidth and clientHeight
    if (e === $.html()) return $.view()[side];
    const b = $.box(e), [p, q] = side === 2 ? ['left', 'right'] : ['top', 'bottom'];
    return b && $.computed(e, 'display') !== 'inline' ? Math.max(0, b[side] - edge(e, 'border-' + p + '-width') - edge(e, 'border-' + q + '-width')) : 0;
};
const put = (e, where, n) => {
    const p = e.parentNode;
    switch (String(where).toLowerCase()) {
        case 'beforebegin': if (p) p.insertBefore(n, e); break;
        case 'afterbegin': e.insertBefore(n, e.firstChild); break;
        case 'beforeend': e.appendChild(n); break;
        case 'afterend': if (p) p.insertBefore(n, e.nextSibling); break;
        default: throw oops('SyntaxError', 'an unknown place');
    }
    return n;
};
class Attr {
    constructor(e, name) { this.ownerElement = e; this.name = this.localName = this.nodeName = name; this.specified = true; this.namespaceURI = null; this.prefix = null; this.nodeType = 2; }
    get value() { return this.ownerElement ? this.ownerElement.getAttribute(this.name) ?? '' : bag(this).v || ''; } set value(v) { if (this.ownerElement) this.ownerElement.setAttribute(this.name, v); else bag(this).v = String(v); }
    get nodeValue() { return this.value; } get textContent() { return this.value; }
}
class NamedNodeMap {
    #e;
    constructor(e) { this.#e = e; e.getAttributeNames().forEach((n, i) => { Object.defineProperty(this, i, { get: () => this.item(i) || undefined, enumerable: true, configurable: true }); if (!(n in this)) Object.defineProperty(this, n, { get: () => e.getAttributeNode(n) || undefined, configurable: true }); }); } // scripts keep it while they take attributes away
    get length() { return this.#e.getAttributeNames().length; } item(i) { const n = this.#e.getAttributeNames()[i]; return n === undefined ? null : new Attr(this.#e, n); } getNamedItem(n) { return this.#e.getAttributeNode(n); } setNamedItem(a) { this.#e.setAttribute(a.name, a.value); } removeNamedItem(n) { this.#e.removeAttribute(n); }
    *[Symbol.iterator]() { for (const n of this.#e.getAttributeNames()) yield new Attr(this.#e, n); }
}
class Element extends Node {
    get namespaceURI() { return $.svg(this) ? SVG : HTML; } get prefix() { return null; }
    get classList() { return once(this, 'classes', () => new DOMTokenList(this, 'class')); } set classList(v) { this.setAttribute('class', v); } get part() { return once(this, 'parts', () => new DOMTokenList(this, 'part')); }
    get attributes() { return new NamedNodeMap(this); } hasAttributes() { return this.getAttributeNames().length > 0; }
    getAttributeNode(n) { return this.hasAttribute(n) ? new Attr(this, String(n).toLowerCase()) : null; } setAttributeNode(a) { this.setAttribute(a.name, a.value); return null; } removeAttributeNode(a) { this.removeAttribute(a.name); return a; }
    getAttributeNS(_, n) { return this.getAttribute(n) ?? this.getAttribute('xlink:' + n); } setAttributeNS(_, n, v) { this.setAttribute(n, v); } removeAttributeNS(_, n) { this.removeAttribute(n); } hasAttributeNS(_, n) { return this.hasAttribute(n); }
    toggleAttribute(n, force) { const h = this.hasAttribute(n); if (h && force !== true) { this.removeAttribute(n); return false; } if (!h && force !== false) this.setAttribute(n, ''); return h || force !== false; }
    getElementsByTagNameNS(_, n) { return this.getElementsByTagName(n); }
    get outerHTML() { return outer(this); } set outerHTML(t) { const p = this.parentNode; if (p) p.replaceChild($.parse(t), this); }
    insertAdjacentHTML(where, t) { put(this, where, $.parse(t)); } insertAdjacentElement(where, e) { return put(this, where, e); } insertAdjacentText(where, t) { put(this, where, $.text(t)); } setHTMLUnsafe(t) { this.innerHTML = t; } getHTML() { return this.innerHTML; }
    getBoundingClientRect() { return rectOf(this); } getClientRects() { const r = $.box(this) ? [rectOf(this)] : []; r.item = i => r[i] || null; return r; }
    get clientWidth() { return inside(this, 2); } get clientHeight() { return inside(this, 3); } get clientLeft() { return edge(this, 'border-left-width'); } get clientTop() { return edge(this, 'border-top-width'); }
    get scrollWidth() { return isRoot(this) ? $.view(true)[4] : this.clientWidth; } get scrollHeight() { return isRoot(this) ? Math.max($.view(true)[5], $.view()[3]) : this.clientHeight; }
    get scrollTop() { return isRoot(this) ? $.view()[1] : bag(this).sy || 0; } set scrollTop(v) { if (isRoot(this)) $.scroll($.view()[0], v); else bag(this).sy = Math.max(0, +v || 0); }
    get scrollLeft() { return isRoot(this) ? $.view()[0] : bag(this).sx || 0; } set scrollLeft(v) { if (isRoot(this)) $.scroll(v, $.view()[1]); else bag(this).sx = Math.max(0, +v || 0); }
    scrollTo(x, y) { if (isRoot(this)) G.scrollTo(x, y); } scroll(x, y) { this.scrollTo(x, y); } scrollBy(x, y) { if (isRoot(this)) G.scrollBy(x, y); }
    scrollIntoView(o) {
        const b = $.box(this), v = $.view();
        if (!b) return;
        const how = o && typeof o === 'object' ? o.block || 'start' : o === false ? 'end' : 'start', y = b[1] - v[1], low = b[1] + b[3] - v[3];
        if (how === 'nearest' && y >= 0 && y + b[3] <= v[3]) return;
        $.scroll(v[0], how === 'center' ? b[1] - (v[3] - b[3]) / 2 : how === 'end' || (how === 'nearest' && y > 0) ? low : b[1]);
    }
    checkVisibility() { return !!$.box(this); }
    attachShadow(o) {
        const b = bag(this);
        const written = shadowOf(this);
        if (written && bag(written).written) { bag(written).written = false; bag(written).mode = (o && o.mode) || 'open'; while (written.firstChild) written.removeChild(written.firstChild); return written; }
        if (written) throw oops('NotSupportedError', 'there is one already');
        const s = $.shadow(this);
        Object.setPrototypeOf(s, ShadowRoot.prototype);
        Object.assign(bag(s), { host: this, mode: (o && o.mode) || 'open' });
        return b.shadow = s;
    }
    get shadowRoot() { const s = shadowOf(this); return s && bag(s).mode === 'open' ? s : null; } get assignedSlot() { return openSlot(this); } get assignedSlot0() { return slotOf(this); } get slot() { return this.getAttribute('slot') || ''; } set slot(v) { this.setAttribute('slot', v); }
    animate() { const a = new Animation(new KeyframeEffect(this)); a.playState = 'running'; later(() => a.finish()); return a; } getAnimations() { return []; }
    setPointerCapture() {} releasePointerCapture() {} hasPointerCapture() { return false; } requestFullscreen() { fill(this); return Promise.resolve(); } webkitRequestFullscreen() { fill(this); } requestPointerLock() {}
}
class KeyframeEffect {
    #k; #t; constructor(target = null, frames = null, how = {}) { this.target = target; this.#k = frames; this.#t = typeof how === 'object' && how ? how : { duration: +how }; this.composite = 'replace'; this.pseudoElement = null; }
    getKeyframes() { return Array.isArray(this.#k) ? this.#k : []; } setKeyframes(k) { this.#k = k; } getTiming() { return { delay: 0, direction: 'normal', duration: 'auto', easing: 'linear', endDelay: 0, fill: 'auto', iterations: 1, ...this.#t }; }
    getComputedTiming() { return { ...this.getTiming(), progress: null, currentIteration: null, activeDuration: 0, endTime: 0, localTime: 0 }; } updateTiming(t) { Object.assign(this.#t, t); }
}
class Animation extends EventTarget { // over as soon as it begins
    constructor(effect = null) { super(); this.effect = effect; }
    #r; playState = 'idle'; currentTime = 0; startTime = 0; playbackRate = 1; effect = null; id = ''; pending = false; finished = new Promise(r => { this.#r = r; }); ready = Promise.resolve(this);
    finish() { if (this.playState !== 'running') return; this.playState = 'finished'; this.#r(this); tell(this, 'finish'); }
    cancel() { this.playState = 'idle'; } play() { if (this.playState === 'running') return; this.playState = 'running'; later(() => this.finish()); } pause() {} reverse() {} commitStyles() {} persist() {} updatePlaybackRate() {}
}
handlers(Animation.prototype, 'finish cancel remove');
$.install({ n: Node.prototype, c: CharacterData.prototype, e: Element.prototype, f: DocumentFragment.prototype });
const outerGet = Object.getOwnPropertyDescriptor(Element.prototype, '$outer').get, outer = n => Reflect.apply(outerGet, n, []);
delete Element.prototype.$outer;
hide(Element.prototype, lower); hide(Element.prototype, upper);
const escapeText = t => t.replace(/[&<>]/g, c => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;' })[c]);
Object.defineProperties(ShadowRoot.prototype, parts({
    get host() { return bag(this).host; }, get mode() { return bag(this).mode; }, get activeElement() { const e = focused && focused.isConnected && seenFrom(focused, this); return e && treeOf(e) === this ? e : null; }, get styleSheets() { return []; }, get delegatesFocus() { return false; }, elementFromPoint() { return null; }, getSelection() { return selection; },
    get innerHTML() { let t = ''; for (const n of this.childNodes) t += n.nodeType === 1 ? outer(n) : n.nodeType === 3 ? escapeText(n.data) : ''; return t; }, set innerHTML(t) { while (this.lastChild) this.removeChild(this.lastChild); this.appendChild($.parse(t)); dressed(this); },
    replaceChildren(...l) { DocumentFragment.prototype.replaceChildren.apply(this, l); dressed(this); },
    get adoptedStyleSheets() { return adoptedOf(this, this); }, set adoptedStyleSheets(l) { adopt(this, this, l); }
}));

const EVENTS = 'abort animationcancel animationend animationiteration animationstart auxclick beforeinput beforetoggle blur cancel canplay canplaythrough change click close contextmenu copy cuechange cut dblclick drag dragend dragenter dragleave dragover dragstart drop durationchange emptied ended error focus formdata gotpointercapture input invalid keydown keypress keyup load loadeddata loadedmetadata loadstart lostpointercapture mousedown mouseenter mouseleave mousemove mouseout mouseover mouseup paste pause play playing pointercancel pointerdown pointerenter pointerleave pointermove pointerout pointerover pointerup progress ratechange reset resize scroll scrollend securitypolicyviolation seeked seeking select selectionchange selectstart slotchange stalled submit suspend timeupdate toggle touchcancel touchend touchmove touchstart transitioncancel transitionend transitionrun transitionstart volumechange waiting wheel';
const byClass = new Map(), making = []; // custom elements: class to name; those that are being made of existing ones
const construct = target => {
    const m = making[making.length - 1];
    if (m && !m.done && target === m.c) { m.done = true; Object.setPrototypeOf(m.e, target.prototype); return m.e; }
    const name = byClass.get(target);
    if (!name) illegal();
    const e = $.element(name);
    Object.setPrototypeOf(e, target.prototype);
    bag(e).custom = 1;
    return e;
};
function HTMLElement() { return construct(new.target); }
Object.setPrototypeOf(HTMLElement, Element);
HTMLElement.prototype = Object.create(Element.prototype, { constructor: { value: HTMLElement, writable: true, configurable: true } });
class SVGElement extends Element {}
const dataName = k => 'data-' + String(k).replace(/[A-Z]/g, c => '-' + c.toLowerCase());
const dataOf = e => new Proxy({}, {
    getPrototypeOf: () => G.DOMStringMap.prototype,
    get: (_, k) => (typeof k === 'string' ? e.getAttribute(dataName(k)) : null) ?? Reflect.get(G.DOMStringMap.prototype, k), set: (_, k, v) => { e.setAttribute(dataName(k), v); return true; }, has: (_, k) => typeof k === 'string' && e.hasAttribute(dataName(k)),
    deleteProperty: (_, k) => { e.removeAttribute(dataName(k)); return true; }, ownKeys: () => e.getAttributeNames().filter(n => n.startsWith('data-')).map(n => camel(n.slice(5))),
    getOwnPropertyDescriptor: (_, k) => typeof k === 'string' && e.hasAttribute(dataName(k)) ? { value: e.getAttribute(dataName(k)), writable: true, enumerable: true, configurable: true } : undefined
});
const shared = {
    get style() { return once(this, 'style', () => styleOf(this)); }, set style(v) { this.setAttribute('style', v); }, get dataset() { return once(this, 'data', () => dataOf(this)); },
    get tabIndex() { const t = parseInt(this.getAttribute('tabindex')); return isNaN(t) ? /^(A|BUTTON|INPUT|SELECT|TEXTAREA|SUMMARY)$/.test(this.tagName) ? 0 : -1 : t; }, set tabIndex(v) { this.setAttribute('tabindex', v); },
    focus() { if (this.isConnected && !this.disabled) $.focus(this); }, blur() { if (focused === this) $.focus(null); }, get nonce() { return ''; }, set nonce(v) {}, get autofocus() { return this.hasAttribute('autofocus'); }, set autofocus(v) { this.toggleAttribute('autofocus', !!v); }
};
for (const c of [HTMLElement, SVGElement]) { Object.defineProperties(c.prototype, parts(shared)); handlers(c.prototype, EVENTS); }
const BLOCKS = /^(ADDRESS|ARTICLE|ASIDE|BLOCKQUOTE|DD|DIV|DL|DT|FIELDSET|FIGCAPTION|FIGURE|FOOTER|FORM|H[1-6]|HEADER|HR|LI|MAIN|NAV|OL|P|PRE|SECTION|TABLE|TR|UL)$/;
const seenText = e => {
    let t = '';
    const go = n => {
        for (const k of n.childNodes) {
            if (k.nodeType === 3) { t += k.data.replace(/[ \n\t\r]+/g, ' '); continue; }
            if (k.nodeType !== 1 || /^(SCRIPT|STYLE|NOSCRIPT|TEMPLATE)$/.test(k.tagName) || (k.isConnected && $.computed(k, 'display') === 'none')) continue;
            if (k.tagName === 'BR') { t += '\n'; continue; }
            const b = BLOCKS.test(k.tagName);
            if (b && t && !t.endsWith('\n')) t += '\n';
            go(k);
            if (b && !t.endsWith('\n')) t += '\n';
        }
    };
    go(e);
    return t.replace(/ *\n */g, '\n').replace(/^\n+|[\n ]+$/g, '');
};
const parentBox = e => { const p = e.offsetParent; return p && p !== $.body() ? $.box(p) && [$.box(p)[0] + p.clientLeft, $.box(p)[1] + p.clientTop] : [0, 0]; };
Object.defineProperties(HTMLElement.prototype, parts({
    get innerText() { return /^(TEXTAREA|SCRIPT|STYLE)$/.test(this.tagName) ? this.textContent : seenText(this); },
    set innerText(v) { const p = String(v ?? '').split(/\r?\n/); this.textContent = p[0]; for (let i = 1; i < p.length; i++) { this.appendChild($.element('br')); if (p[i]) this.appendChild($.text(p[i])); } },
    get outerText() { return this.innerText; },
    get hidden() { return this.hasAttribute('hidden'); }, set hidden(v) { this.toggleAttribute('hidden', !!v); }, get inert() { return this.hasAttribute('inert'); }, set inert(v) { this.toggleAttribute('inert', !!v); },
    get offsetWidth() { const b = $.box(this); return b ? b[2] : 0; }, get offsetHeight() { const b = $.box(this); return b ? b[3] : 0; },
    get offsetLeft() { const b = $.box(this); return b ? b[0] - parentBox(this)[0] : 0; }, get offsetTop() { const b = $.box(this); return b ? b[1] - parentBox(this)[1] : 0; },
    get offsetParent() { if (!$.box(this) || isRoot(this) || $.computed(this, 'position') === 'fixed') return null; for (let p = this.parentElement; p; p = p.parentElement) if (p === $.body() || $.computed(p, 'position') !== 'static' || /^(T[DH]|TABLE)$/.test(p.tagName)) return p; return null; },
    click() { if (!this.disabled) clicked(this, new PointerEvent('click', { bubbles: true, cancelable: true, composed: true, detail: 1, view: G })); },
    get isContentEditable() { return !!this.closest('[contenteditable=""],[contenteditable=true]'); }, get contentEditable() { return this.getAttribute('contenteditable') || 'inherit'; }, set contentEditable(v) { this.setAttribute('contenteditable', v); },
    get draggable() { return this.getAttribute('draggable') === 'true'; }, set draggable(v) { this.setAttribute('draggable', v); }, get spellcheck() { return false; }, set spellcheck(v) {},
    attachInternals() { return { setFormValue: nothing, setValidity: nothing, checkValidity: () => true, reportValidity: () => true, states: new Set(), form: this.closest('form'), shadowRoot: shadowOf(this) }; },
    showPopover() { this.style.display = 'block'; }, hidePopover() { this.style.display = 'none'; }, togglePopover() { this.style.display = $.computed(this, 'display') === 'none' ? 'block' : 'none'; }
}));
const reflect = (p, list) => { // "name" text, "name:attr", "?name" yes or no, "#name" number, "@name" address
    for (const w of list.split(' ')) {
        const how = /^[?#@]/.test(w) ? w[0] : '', [name, a = name.toLowerCase()] = w.slice(how ? 1 : 0).split(':');
        both(p, name, how === '?' ? function () { return this.hasAttribute(a); } : how === '#' ? function () { return parseInt(this.getAttribute(a)) || 0; } : how === '@' ? function () { const v = this.getAttribute(a); return v === null ? '' : full(v); } : function () { return this.getAttribute(a) ?? ''; },
            how === '?' ? function (v) { this.toggleAttribute(a, !!v); } : function (v) { this.setAttribute(a, v); });
    }
};
reflect(Element.prototype, 'role ariaLabel:aria-label ariaHidden:aria-hidden ariaExpanded:aria-expanded ariaCurrent:aria-current ariaSelected:aria-selected ariaChecked:aria-checked ariaDisabled:aria-disabled');
reflect(HTMLElement.prototype, 'title lang dir accessKey popover enterKeyHint inputMode');
let filled = null; // what fills the window
const fill = e => { if (e === filled) return; const was = filled; filled = e; $.full(e); later(() => tell(e || was, 'fullscreenchange', { bubbles: true })); };
const H = { HTMLElement, SVGElement };
const element = (name, tags, attrs = '', more, base = HTMLElement) => {
    const whole = 'HTML' + name + 'Element', c = { [whole]: function () { return construct(new.target); } }[whole];
    Object.setPrototypeOf(c, base);
    c.prototype = Object.create(base.prototype, { constructor: { value: c, writable: true, configurable: true } });
    if (attrs) reflect(c.prototype, attrs);
    if (more) Object.defineProperties(c.prototype, parts(more));
    tag(c, whole);
    for (const t of tags.split(' ')) if (t) $.proto(t, c.prototype);
    return H[whole] = c;
};
for (const [c, n] of [[HTMLElement, 'HTMLElement'], [SVGElement, 'SVGElement'], [Text, 'Text'], [Comment, 'Comment'], [DocumentFragment, 'DocumentFragment'], [ShadowRoot, 'ShadowRoot']]) tag(c, n);
$.proto('#text', Text.prototype); $.proto('#comment', Comment.prototype); $.proto('#fragment', DocumentFragment.prototype); $.proto('#html', HTMLElement.prototype); $.proto('#svg', SVGElement.prototype);
$.proto('#unknown', element('Unknown', '').prototype);
const relList = { get relList() { return once(this, 'rels', () => new DOMTokenList(this, 'rel')); } };
element('Anchor', 'a', '@href target rel download type hreflang referrerPolicy name', { get text() { return this.textContent; }, set text(v) { this.textContent = v; }, toString() { return this.href; } });
Object.defineProperties(H.HTMLAnchorElement.prototype, parts(relList));
for (const k of ['protocol', 'host', 'hostname', 'port', 'pathname', 'search', 'hash', 'origin', 'username', 'password']) both(H.HTMLAnchorElement.prototype, k, function () { const u = URL.parse(this.href); return u ? u[k] : k === 'protocol' ? ':' : ''; }, k === 'origin' ? undefined : function (v) { const u = URL.parse(this.href); if (u) { u[k] = v; this.href = u.href; } });
for (const w of 'BR,br|HR,hr|Html,html|Head,head|Div,div,align|Span,span|Paragraph,p,align|Pre,pre|Quote,blockquote q,@cite|UList,ul|OList,ol,#start type ?reversed|LI,li,#value|DList,dl|Heading,h1 h2 h3 h4 h5 h6|Map,map,name|Menu,menu|Mod,ins del,@cite dateTime|Time,time,dateTime|Data,data,value|Meta,meta,name content httpEquiv:http-equiv media property|Param,param,name value|Picture,picture|Font,font,color size face|Legend,legend|Embed,embed,@src type|Track,track,@src kind srclang label|Source,source,@src type srcset sizes media|Details,details,?open|TableCaption,caption|TableCol,col colgroup,#span|OptGroup,optgroup,?disabled label|Area,area,@href target alt coords shape rel|Base,base,@href target|Body,body,bgColor text|Template,template'.split('|')) { const [n, t, a] = w.split(','); element(n, t, a); }
$.install({ t: H.HTMLTemplateElement.prototype });
element('Object', 'object', '@data type name', { get contentDocument() { return null; } });
element('Slot', 'slot', 'name', { assignedNodes(o) { return given(this, o && o.flatten); }, assignedElements(o) { return this.assignedNodes(o).filter(n => n.nodeType === 1); }, assign: nothing });
element('Output', 'output', 'name', { get value() { return this.textContent; }, set value(v) { this.textContent = v; } });
element('Title', 'title', '', { get text() { return this.textContent; }, set text(v) { this.textContent = v; $.title(document.title); } });
element('Dialog', 'dialog', '?open', { get returnValue() { return bag(this).result || ''; }, set returnValue(v) { bag(this).result = String(v); }, show() { this.open = true; }, showModal() { this.open = true; }, close(v) { if (!this.open) return; this.open = false; if (v !== undefined) this.returnValue = v; later(() => tell(this, 'close')); }, requestClose(v) { this.close(v); } });
element('Style', 'style', 'media type', { get sheet() { return this.isConnected ? once(this, 'sheet', () => sheetOf(this)) : null; }, get disabled() { return this.media === 'not all'; }, set disabled(v) { this.media = v ? 'not all' : ''; } });
element('Link', 'link', '@href rel media type as crossOrigin integrity hreflang sizes ?disabled', { get sheet() { return this.isConnected && /stylesheet/.test(this.rel) ? once(this, 'sheet', () => new CSSStyleSheet()) : null; } });
Object.defineProperties(H.HTMLLinkElement.prototype, parts(relList));
element('Script', 'script', '@src type charset ?defer crossOrigin integrity ?noModule event htmlFor:for', { get text() { return this.textContent; }, set text(v) { this.textContent = v; }, get async() { return bag(this).async ?? (this.hasAttribute('async') || !bag(this).parsed); }, set async(v) { bag(this).async = !!v; this.toggleAttribute('async', !!v); } });
H.HTMLScriptElement.supports = t => t === 'classic' || t === 'module' || t === 'importmap';
// An <iframe> without an address: scripts look into it, take fresh functions from it, or write a page into it.
const emptyFrame = e => once(e, 'win', () => {
    const doc = IMPLEMENTATION.createHTMLDocument(''), t = new EventTarget();
    let text = null;
    hide(doc, { open() { text = ''; return doc; }, write(...a) { text = (text ?? '') + a.join(''); }, writeln(...a) { this.write(...a, '\n'); }, close() { if (text !== null) $.frame(e, text); text = null; } });
    const place = { get href() { return 'about:blank'; }, set href(v) { e.src = v; }, assign(v) { e.src = v; }, replace(v) { e.src = v; }, reload: nothing, toString: () => 'about:blank', origin: 'null', protocol: 'about:', host: '', hostname: '', pathname: 'blank', search: '', hash: '' };
    const own = { document: doc, parent: G, top: G.top, frameElement: e, location: place, length: 0, closed: false, opener: null, name: e.getAttribute('name') || '', postMessage: nothing, focus: nothing, blur: nothing, close: nothing, stop: nothing };
    const w = new Proxy(t, {
        get: (_, k) => k === 'window' || k === 'self' || k === 'frames' || k === 'globalThis' ? w : k in own ? own[k] : k in t ? typeof t[k] === 'function' && k !== 'constructor' ? t[k].bind(t) : t[k] : G[k],
        set: (_, k, v) => { if (k === 'location') e.src = v; else own[k] = v; return true; }, has: (_, k) => k in own || k in G
    });
    return w;
});
element('IFrame', 'iframe', '@src srcdoc name width height allow loading referrerPolicy frameBorder scrolling marginWidth marginHeight align ?allowFullscreen', { get sandbox() { return once(this, 'sandboxes', () => new DOMTokenList(this, 'sandbox')); }, set sandbox(v) { this.setAttribute('sandbox', v); }, get contentWindow() { if (!this.isConnected) return null; const id = $.frame(this); return id > 0 ? windowOf(id) : emptyFrame(this); }, get contentDocument() { return this.isConnected && $.frame(this) <= 0 ? emptyFrame(this).document : null; } });
element('Image', 'img', '@src alt srcset sizes useMap ?isMap crossOrigin loading decoding referrerPolicy fetchPriority name align', {
    get currentSrc() { return this.src; }, get complete() { return !this.getAttribute('src') || $.picture(this)[0] !== 1; }, get naturalWidth() { return $.picture(this)[1]; }, get naturalHeight() { return $.picture(this)[2]; },
    get width() { const b = $.box(this); return b ? b[2] : parseInt(this.getAttribute('width')) || $.picture(this)[1]; }, set width(v) { this.setAttribute('width', v); }, get height() { const b = $.box(this); return b ? b[3] : parseInt(this.getAttribute('height')) || $.picture(this)[2]; }, set height(v) { this.setAttribute('height', v); },
    decode() { return new Promise((ok, no) => { const s = $.picture(this)[0], bad = () => no(oops('EncodingError', 'this picture cannot be shown')); if (s === 3) bad(); else if (s !== 1) ok(); else { this.addEventListener('load', () => ok(), { once: true }); this.addEventListener('error', bad, { once: true }); } }); }
});

// ---- Forms ----
const fieldsOf = f => [...document.querySelectorAll('input,select,textarea,button,fieldset,output')].filter(e => e.form === f);
const radios = e => [...document.querySelectorAll('input[type=radio]')].filter(r => r === e || (r.name && r.name === e.name && r.form === e.form));
const owned = { get form() { const id = this.getAttribute('form'); return id !== null ? document.getElementById(id) : this.closest('form'); }, get labels() { return [...document.querySelectorAll('label')].filter(l => l.control === this); } };
const valid = {
    get willValidate() { return !this.disabled; }, get validationMessage() { const v = this.validity; return bag(this).bad || (v.valid ? '' : v.valueMissing ? 'Please fill out this field.' : 'Please enter a valid value.'); },
    get validity() {
        const v = this.value, t = this.type, num = parseFloat(v), a = n => this.getAttribute(n);
        const r = { badInput: false, customError: !!bag(this).bad, valueMissing: !this.disabled && this.hasAttribute('required') && (t === 'checkbox' ? !this.checked : t === 'radio' ? !radios(this).some(x => x.checked) : !v), typeMismatch: !!v && (t === 'email' ? !/^[^\s@]+@[^\s@]+$/.test(v) : t === 'url' && !URL.canParse(v)), patternMismatch: false,
            tooShort: !!v && a('minlength') > v.length, tooLong: false, rangeUnderflow: t === 'number' && num < parseFloat(a('min')), rangeOverflow: t === 'number' && num > parseFloat(a('max')), stepMismatch: false };
        if (a('pattern') && v) try { r.patternMismatch = !new RegExp('^(?:' + a('pattern') + ')$', 'u').test(v); } catch {}
        r.valid = !Object.values(r).some(x => x);
        return r;
    },
    setCustomValidity(t) { bag(this).bad = String(t); }, checkValidity() { return this.validity.valid || (tell(this, 'invalid', { cancelable: true }), false); }, reportValidity() { return this.checkValidity(); }
};
const typing = {
    select() { $.field(this, 3, this.value.length); }, setSelectionRange(a, b) { $.field(this, 3, b); }, get selectionStart() { return $.field(this, 3) ?? 0; }, set selectionStart(v) { $.field(this, 3, v); }, get selectionEnd() { return $.field(this, 3) ?? 0; }, set selectionEnd(v) { $.field(this, 3, v); }, get selectionDirection() { return 'none'; },
    setRangeText(t, a = this.selectionStart, b = a) { const v = this.value; this.value = v.slice(0, a) + t + v.slice(b); },
    get maxLength() { return parseInt(this.getAttribute('maxlength') ?? -1); }, set maxLength(v) { this.setAttribute('maxlength', v); }, get minLength() { return parseInt(this.getAttribute('minlength') ?? -1); }, set minLength(v) { this.setAttribute('minlength', v); }
};
const mix = (name, ...from) => { for (const p of from) Object.defineProperties(H['HTML' + name + 'Element'].prototype, parts(p)); };
const INPUTS = /^(hidden|text|search|tel|url|email|password|date|month|week|time|datetime-local|number|range|color|checkbox|radio|file|submit|image|reset|button)$/, TICKS = /^(checkbox|radio)$/, FIXED = /^(submit|image|reset|button|hidden)$/;
element('Input', 'input', 'name placeholder ?required ?readOnly ?disabled min max step pattern accept autocomplete ?multiple ?defaultChecked:checked defaultValue:value alt @src formAction formMethod #size capture', {
    get type() { const t = (this.getAttribute('type') || 'text').toLowerCase(); return INPUTS.test(t) ? t : 'text'; }, set type(v) { this.setAttribute('type', v); },
    get value() { const t = this.type; return TICKS.test(t) ? this.getAttribute('value') ?? 'on' : FIXED.test(t) ? this.getAttribute('value') ?? '' : t === 'file' ? '' : $.field(this, 0); },
    set value(v) { const t = this.type; v = v === null ? '' : String(v); if (TICKS.test(t) || FIXED.test(t)) this.setAttribute('value', v); else if (t !== 'file') $.field(this, 0, v.replace(/[\r\n]/g, '')); },
    get checked() { return $.field(this, 1); }, set checked(v) { if (v && this.type === 'radio') for (const r of radios(this)) if (r !== this) $.field(r, 1, false); $.field(this, 1, !!v); },
    get indeterminate() { return !!bag(this).mid; }, set indeterminate(v) { bag(this).mid = !!v; }, get valueAsNumber() { return this.value === '' ? NaN : +this.value; }, set valueAsNumber(v) { this.value = String(v); }, get valueAsDate() { const d = new Date(this.value); return isNaN(d) ? null : d; },
    get list() { const i = this.getAttribute('list'); return i ? document.getElementById(i) : null; }, get files() { return this.type === 'file' ? once(this, 'files', () => Object.assign([], { item: () => null })) : null; }, set files(v) {},
    stepUp(n = 1) { this.value = String((+this.value || 0) + n * (+this.step || 1)); }, stepDown(n = 1) { this.stepUp(-n); }, showPicker() {}
});
element('TextArea', 'textarea', 'name placeholder ?required ?readOnly ?disabled #rows #cols wrap autocomplete', { get type() { return 'textarea'; }, get value() { return $.field(this, 0); }, set value(v) { $.field(this, 0, v === null ? '' : String(v)); }, get defaultValue() { return this.textContent; }, set defaultValue(v) { this.textContent = v; }, get textLength() { return this.value.length; } });
mix('Input', owned, valid, typing); mix('TextArea', owned, valid, typing);
element('Option', 'option', '?disabled ?defaultSelected:selected label', {
    get value() { return this.getAttribute('value') ?? this.text; }, set value(v) { this.setAttribute('value', v); }, get text() { return this.textContent.trim().replace(/\s+/g, ' '); }, set text(v) { this.textContent = v; }, get form() { return this.closest('form'); }, get index() { const s = this.closest('select'); return s ? [...s.options].indexOf(this) : 0; },
    get selected() { const s = this.closest('select'); return s && !s.multiple ? s.selectedIndex === this.index : bag(this).chosen ?? this.hasAttribute('selected'); },
    set selected(v) { const s = this.closest('select'); bag(this).chosen = !!v; if (s && !s.multiple) { if (v) s.selectedIndex = this.index; else if (s.selectedIndex === this.index) s.selectedIndex = 0; } }
});
const optionsOf = s => new Proxy(s.getElementsByTagName('option'), {
    get: (t, k) => k === 'selectedIndex' ? s.selectedIndex : k === 'add' ? (o, b) => s.add(o, b) : k === 'remove' ? i => s.remove(i) : Reflect.get(t, k),
    set: (t, k, v) => { if (k === 'length') s.length = v; else if (k === 'selectedIndex') s.selectedIndex = v; else if (v === null) s.remove(+k); else if (t[k]) t[k].parentNode.replaceChild(v, t[k]); else s.appendChild(v); return true; }
});
element('Select', 'select', 'name ?required ?disabled ?multiple #size autocomplete', {
    get type() { return this.multiple ? 'select-multiple' : 'select-one'; }, get options() { return once(this, 'options', () => optionsOf(this)); }, get length() { return this.options.length; }, set length(n) { while (this.options.length > n) this.remove(this.options.length - 1); },
    get selectedIndex() { const i = $.field(this, 2), n = this.length; return i < n ? i : n ? 0 : -1; }, set selectedIndex(v) { $.field(this, 2, v); }, get value() { const o = this.options[this.selectedIndex]; return o ? o.value : ''; }, set value(v) { this.selectedIndex = [...this.options].findIndex(o => o.value === String(v)); },
    get selectedOptions() { return this.multiple ? [...this.options].filter(o => o.selected) : [this.options[this.selectedIndex]].filter(o => o); }, item(i) { return this.options[i] || null; }, namedItem(n) { return this.options.namedItem(n); }, showPicker() {},
    add(o, before) { if (typeof before === 'number') before = this.options[before]; if (before && before.parentNode) before.parentNode.insertBefore(o, before); else this.appendChild(o); },
    remove(i) { const o = i === undefined ? this : this.options[i]; if (o && o.parentNode) o.parentNode.removeChild(o); }
});
mix('Select', owned, valid);
element('Button', 'button', 'name value ?disabled formAction formMethod', { get type() { const t = (this.getAttribute('type') || '').toLowerCase(); return t === 'button' || t === 'reset' ? t : 'submit'; }, set type(v) { this.setAttribute('type', v); } });
element('Label', 'label', 'htmlFor:for', { get control() { return this.htmlFor ? document.getElementById(this.htmlFor) : this.querySelector('input,select,textarea,button'); }, get form() { const c = this.control; return c ? c.form : null; } });
element('FieldSet', 'fieldset', 'name ?disabled', { get elements() { return this.querySelectorAll('input,select,textarea,button'); }, get type() { return 'fieldset'; } });
mix('Button', owned, valid); mix('FieldSet', owned, valid); mix('Output', owned);
const amount = { get value() { return +this.getAttribute('value') || 0; }, set value(v) { this.setAttribute('value', v); }, get max() { return +(this.getAttribute('max') ?? 1); }, set max(v) { this.setAttribute('max', v); }, get position() { return this.hasAttribute('value') ? this.value / this.max : -1; } };
element('Progress', 'progress', '', amount); element('Meter', 'meter', '#min #low #high', amount);
element('Form', 'form', 'name target enctype encoding:enctype ?noValidate rel', {
    get action() { return full(this.getAttribute('action') || join(here)); }, set action(v) { this.setAttribute('action', v); }, get method() { const m = (this.getAttribute('method') || '').toLowerCase(); return m === 'post' || m === 'dialog' ? m : 'get'; }, set method(v) { this.setAttribute('method', v); },
    get elements() {
        const l = fieldsOf(this);
        for (const e of l) for (const k of [e.id, e.getAttribute('name')]) if (k && !Object.hasOwn(l, k)) {
            const same = l.filter(x => x.id === k || x.getAttribute('name') === k);
            Object.defineProperty(l, k, { value: same.length > 1 ? Object.assign(same, { value: (same.find(x => x.checked) || {}).value || '' }) : e, configurable: true });
        }
        hide(l, { item: i => l[i] || null, namedItem: k => l[k] || null });
        return l;
    },
    get length() { return fieldsOf(this).length; }, submit() { $.submit(this, null); }, checkValidity() { return !fieldsOf(this).filter(e => e.checkValidity && !e.checkValidity()).length; }, reportValidity() { return this.checkValidity(); },
    requestSubmit(by) { if ((this.noValidate || this.checkValidity()) && tell(this, 'submit', { bubbles: true, cancelable: true, submitter: by || null }, SubmitEvent)) $.submit(this, by || null); },
    reset() {
        if (!tell(this, 'reset', { bubbles: true, cancelable: true })) return;
        for (const e of fieldsOf(this)) if (e.tagName === 'SELECT') e.selectedIndex = Math.max(0, [...e.options].findIndex(o => o.hasAttribute('selected'))); else if (TICKS.test(e.type)) $.field(e, 1, e.hasAttribute('checked')); else if (/^(INPUT|TEXTAREA)$/.test(e.tagName) && !FIXED.test(e.type)) e.value = e.defaultValue;
    }
});

// ---- Tables ----
const rowsOf = t => [...t.querySelectorAll('tr')].filter(r => r.closest('table') === t);
const insertInto = (e, kind, list, i) => { const n = $.element(kind), at = i < 0 ? null : list[i] || null; (at ? at.parentNode : e).insertBefore(n, at); return n; };
const removeFrom = (list, i) => { const e = list[i < 0 ? list.length - 1 : i]; if (e) e.remove(); };
element('TableSection', 'tbody thead tfoot', '', { get rows() { return this.getElementsByTagName('tr'); }, insertRow(i = -1) { return insertInto(this, 'tr', this.rows, i); }, deleteRow(i) { removeFrom(this.rows, i); } });
element('TableRow', 'tr', '', { get cells() { return this.children; }, get rowIndex() { const t = this.closest('table'); return t ? rowsOf(t).indexOf(this) : -1; }, get sectionRowIndex() { return this.parentNode ? [...this.parentNode.children].indexOf(this) : -1; }, insertCell(i = -1) { return insertInto(this, 'td', this.children, i); }, deleteCell(i) { removeFrom(this.children, i); } });
element('TableCell', 'td th', 'headers scope', { get colSpan() { return parseInt(this.getAttribute('colspan')) || 1; }, set colSpan(v) { this.setAttribute('colspan', v); }, get rowSpan() { return parseInt(this.getAttribute('rowspan')) || 1; }, set rowSpan(v) { this.setAttribute('rowspan', v); }, get cellIndex() { return this.parentNode ? [...this.parentNode.children].indexOf(this) : -1; } });
const child = (e, n) => [...e.children].find(c => c.tagName === n) || null;
element('Table', 'table', 'border cellPadding cellSpacing width', {
    get rows() { return rowsOf(this); }, get tBodies() { return [...this.children].filter(c => c.tagName === 'TBODY'); }, get tHead() { return child(this, 'THEAD'); }, get tFoot() { return child(this, 'TFOOT'); }, get caption() { return child(this, 'CAPTION'); },
    createTBody() { return this.appendChild($.element('tbody')); }, createTHead() { return this.tHead || this.insertBefore($.element('thead'), this.firstChild); }, createTFoot() { return this.tFoot || this.appendChild($.element('tfoot')); }, createCaption() { return this.caption || this.insertBefore($.element('caption'), this.firstChild); },
    insertRow(i = -1) { return insertInto(this.tBodies.at(-1) || this.createTBody(), 'tr', this.rows, i); }, deleteRow(i) { removeFrom(this.rows, i); }
});

// What a click does by itself
const act = e => { for (let n = e; n; n = n.parentElement) if (/^(A|BUTTON|INPUT|SELECT|TEXTAREA|LABEL|SUMMARY)$/.test(n.tagName) && (n.tagName !== 'A' || n.hasAttribute('href'))) { $.activate(n); return; } };
function clicked(e, ev) { // checkboxes change before anybody hears of it, and change back if it is not wanted
    const box = e.tagName === 'INPUT' && TICKS.test(e.type) && !e.disabled, was = box && e.checked, before = box && e.type === 'radio' ? radios(e).find(r => r.checked) : null;
    if (box) e.checked = e.type === 'radio' || !was;
    const ok = dispatch(e, ev);
    if (!box) { if (ok) act(e); return ok; }
    if (!ok) { if (before) before.checked = true; else e.checked = was; } else if (e.checked !== was) { tell(e, 'input', { bubbles: true, composed: true }); tell(e, 'change', { bubbles: true }); }
    return ok;
}

// ---- Pictures drawn by scripts: made of shapes that svg.cpp fills. Nothing can be read back, so there is nothing to compare ----
const INK = Symbol('ink'), holds = (o, value) => Object.defineProperty(o, INK, { value, configurable: true }), pixels = font => Math.max(1, Math.round(parseFloat((/([\d.]+)px/.exec(font) || [0, 10])[1]) || 10)), heavy = font => /bold|[6-9]00/.test(font);
const safe = t => String(t).replace(/[&<"]/g, c => '&#' + c.charCodeAt() + ';'), through = (m, x, y) => [m.a * x + m.c * y + m.e, m.b * x + m.d * y + m.f];
const spelled = (way, m) => { let t = ''; for (const s of way) { t += s[0]; for (let i = 1; i < s.length; i += 2) { const [x, y] = m ? through(m, s[i], s[i + 1]) : [s[i], s[i + 1]]; t += +x.toFixed(3) + ' ' + +y.toFixed(3) + ' '; } } return t; };
const lay = (t, c, ...l) => { // one more step of a path
    const k = t[INK];
    l = l.map(Number);
    if (!l.every(Number.isFinite) || (c === 'Z' && !k.way.length)) return;
    const s = [c];
    for (let i = 0; i < l.length; i += 2) s.push(...through(k.m, l[i], l[i + 1]));
    if (c !== 'M' && !k.way.length) k.way.push(['M', s[1], s[2]]);
    k.way.push(s);
    if (c === 'M') k.from = l;
    k.at = c === 'Z' ? k.from || k.at : l.slice(-2);
};
const PATHS = {
    moveTo(x, y) { lay(this, 'M', x, y); }, lineTo(x, y) { lay(this, 'L', x, y); }, closePath() { lay(this, 'Z'); },
    quadraticCurveTo(a, b, x, y) { lay(this, 'Q', a, b, x, y); }, bezierCurveTo(a, b, c, d, x, y) { lay(this, 'C', a, b, c, d, x, y); },
    rect(x, y, w, h) { x = +x; y = +y; w = +w; h = +h; if (!Number.isFinite(x + y + w + h)) return; lay(this, 'M', x, y); lay(this, 'L', x + w, y); lay(this, 'L', x + w, y + h); lay(this, 'L', x, y + h); lay(this, 'Z'); lay(this, 'M', x, y); },
    arc(x, y, r, from, to, back) { this.ellipse(x, y, r, r, 0, from, to, back); },
    ellipse(x, y, rx, ry, turn, from, to, back = false) {
        if (!Number.isFinite(x + y + rx + ry + turn + from + to)) return;
        if (rx < 0 || ry < 0) throw oops('IndexSizeError', 'a circle of less than nothing');
        const all = 2 * Math.PI, { cos, sin } = Math, C = cos(turn), S = sin(turn), p = (u, v) => [x + u * rx * C - v * ry * S, y + u * rx * S + v * ry * C];
        let d = to - from;
        if (back ? -d >= all : d >= all) d = back ? -all : all; else { d %= all; if (back && d > 0) d -= all; if (!back && d < 0) d += all; }
        const n = Math.ceil(Math.abs(d) / all * 4 - 1e-9), s = d / (n || 1), k = 4 / 3 * Math.tan(s / 4);
        lay(this, this[INK].way.length ? 'L' : 'M', ...p(cos(from), sin(from)));
        for (let i = 0, a = from; i < n; i++, a += s) { const b = a + s; lay(this, 'C', ...p(cos(a) - k * sin(a), sin(a) + k * cos(a)), ...p(cos(b) + k * sin(b), sin(b) - k * cos(b)), ...p(cos(b), sin(b))); }
    },
    arcTo(x, y, x2, y2, r) {
        const { way, at } = this[INK];
        if (!way.length) { lay(this, 'M', x, y); return; }
        const ax = at[0] - x, ay = at[1] - y, bx = x2 - x, by = y2 - y, la = Math.hypot(ax, ay), lb = Math.hypot(bx, by), side = ax * by - ay * bx;
        if (!(r > 0 && Math.abs(side) > 1e-9)) { lay(this, 'L', x, y); return; }
        const half = Math.acos((ax * bx + ay * by) / la / lb) / 2, t = r / Math.tan(half), h = r / Math.sin(half), mx = ax / la + bx / lb, my = ay / la + by / lb, ml = Math.hypot(mx, my), cx = x + mx / ml * h, cy = y + my / ml * h;
        this.arc(cx, cy, r, Math.atan2(y + ay / la * t - cy, x + ax / la * t - cx), Math.atan2(y + by / lb * t - cy, x + bx / lb * t - cx), side > 0);
    },
    roundRect(x, y, w, h, r = 0) {
        let [a, b = a, c = a, d = b] = (Array.isArray(r) ? r : [r]).map(v => typeof v === 'object' ? v.x : +v || 0);
        const f = Math.min(1, Math.abs(w) / Math.max(a + b, c + d, 1e-6), Math.abs(h) / Math.max(b + c, d + a, 1e-6)), X = x + w, Y = y + h;
        a *= f; b *= f; c *= f; d *= f;
        lay(this, 'M', x + a, y); this.arcTo(X, y, X, Y, b); this.arcTo(X, Y, x, Y, c); this.arcTo(x, Y, x, y, d); this.arcTo(x, y, X, y, a); lay(this, 'Z'); lay(this, 'M', x, y);
    }
};
class Path2D {
    constructor(p) { const o = p instanceof Path2D && p[INK]; holds(this, { m: new DOMMatrix(), way: o ? [...o.way] : [], raw: o ? o.raw : p === undefined ? '' : String(p) }); }
    addPath(p, m) { const k = this[INK], o = p[INK]; m = DOMMatrix.fromMatrix(m); for (const [c, ...l] of o.way) { const s = [c]; for (let i = 0; i < l.length; i += 2) s.push(...through(m, l[i], l[i + 1])); k.way.push(s); } k.raw += o.raw; }
}
class CanvasGradient {
    constructor(t, l) { holds(this, { t, l: l.map(Number), stops: [] }); }
    addColorStop(at, c) { if (!(at >= 0 && at <= 1)) throw oops('IndexSizeError', 'a place outside of the gradient'); this[INK].stops.push([+at, String(c)]); }
}
class CanvasPattern { setTransform() {} }
const FRESH = { fillStyle: '#000000', strokeStyle: '#000000', lineWidth: 1, lineCap: 'butt', lineJoin: 'miter', miterLimit: 10, lineDashOffset: 0, font: '10px sans-serif', textAlign: 'start', textBaseline: 'alphabetic', globalAlpha: 1, globalCompositeOperation: 'source-over', shadowBlur: 0, shadowColor: 'rgba(0, 0, 0, 0)', shadowOffsetX: 0, shadowOffsetY: 0, imageSmoothingEnabled: true, filter: 'none', direction: 'ltr' };
const cleared = c => { Object.assign(c, FRESH); holds(c, { m: new DOMMatrix(), way: [], at: [0, 0], stack: [], clips: [], open: [], out: [], size: 0, dash: [], bytes: null, w: 0, h: 0, due: false }); };
const board = c => { // the picture itself: colours times their alpha
    const k = c[INK], w = c.canvas.width, h = c.canvas.height;
    if (!k.bytes || k.w !== w || k.h !== h) { k.w = w; k.h = h; k.bytes = w > 0 && h > 0 && w * h <= 16e6 ? new Uint8ClampedArray(w * h * 4) : null; }
    return k.bytes;
};
const inked = c => { // what was drawn since the last time
    const k = c[INK], b = board(c);
    if (b && k.out.length) $.ink(b, k.w, k.h, `<svg width="${k.w}" height="${k.h}" viewBox="0 0 ${k.w} ${k.h}">${k.out.join('')}${'</g>'.repeat(k.open.length)}</svg>`);
    k.out = []; k.open = []; k.size = 0;
};
const soon = c => { const k = c[INK]; if (k.due) return; k.due = true; queueMicrotask(() => { k.due = false; if (c[INK] !== k) return; board(c); inked(c); if (c.canvas.nodeType && k.bytes) $.show(c.canvas, k.bytes, k.w, k.h); }); };
const add = (c, t) => {
    const k = c[INK];
    if (k.open !== k.clips) { t = '</g>'.repeat(k.open.length) + k.clips.map(p => `<clipPath id="${p.id}"><path d="${p.d}"${p.odd}/></clipPath><g clip-path="url(#${p.id})">`).join('') + t; k.open = k.clips; }
    k.out.push(t);
    if ((k.size += t.length) > 300000) inked(c);
    soon(c);
};
let inkId = 0;
const colour = (c, s) => {
    if (typeof s !== 'object') return safe(s);
    if (!(s instanceof CanvasGradient)) return 'none';
    const { t, l, stops } = s[INK], id = 'g' + ++inkId, u = ' gradientUnits="userSpaceOnUse"', [x0, y0, a, b, d, r] = l;
    if (t === 'c' || !stops.length) return stops.length ? safe(stops[0][1]) : 'none';
    const inner = t === 'r' && r > 0 ? a / r : 0, list = [...stops].sort((p, q) => p[0] - q[0]).map(([at, k]) => `<stop offset="${inner + at * (1 - inner)}" stop-color="${safe(k)}"/>`).join('');
    add(c, t === 'l' ? `<linearGradient id="${id}"${u} x1="${x0}" y1="${y0}" x2="${a}" y2="${b}">${list}</linearGradient>` : `<radialGradient id="${id}"${u} cx="${b}" cy="${d}" r="${r}" fx="${x0}" fy="${y0}">${list}</radialGradient>`);
    return `url(#${id})`;
};
const brush = (c, what, head, tail, user) => {
    const k = c[INK], line = what === 'stroke', p = +c.globalAlpha;
    if (!(p > 0) || Math.abs(k.m.a * k.m.d - k.m.b * k.m.c) < 1e-12) return;
    const paint = colour(c, c[what + 'Style']);
    add(c, `${head}${user ? ` transform="${k.m}"` : ''} ${line ? 'fill="none" ' : ''}${what}="${paint}"${p < 1 ? ` ${what}-opacity="${p}"` : ''}${line ? ` stroke-width="${+c.lineWidth || 1}" stroke-linecap="${safe(c.lineCap)}" stroke-linejoin="${safe(c.lineJoin)}" stroke-miterlimit="${+c.miterLimit || 10}"${k.dash.length ? ` stroke-dasharray="${k.dash}" stroke-dashoffset="${+c.lineDashOffset || 0}"` : ''}` : ''}${tail}`);
};
const drawPath = (c, what, p, rule) => {
    if (!(p instanceof Path2D)) { rule = p; p = null; }
    const k = c[INK], user = !!p || what === 'stroke' || typeof c.fillStyle === 'object', d = p ? spelled(p[INK].way) + safe(p[INK].raw) : spelled(k.way, user ? k.m.inverse() : null);
    if (d) brush(c, what, `<path d="${d}"`, (rule === 'evenodd' ? ' fill-rule="evenodd"' : '') + '/>', user);
};
const boxed = (c, x, y, w, h, f) => { const k = c[INK], { way, at, from } = k; k.way = []; c.rect(x, y, w, h); const mine = k.way; if (mine.length) f(mine); k.way = way; k.at = at; k.from = from; };
const around = (k, l) => { // the pixels that these points span, in what may be drawn on
    const xs = l.map(p => p[1]), ys = l.map(p => p[2]), r = [Math.max(0, Math.round(Math.min(...xs))), Math.max(0, Math.round(Math.min(...ys))), Math.min(k.w, Math.round(Math.max(...xs))), Math.min(k.h, Math.round(Math.max(...ys)))];
    for (const { box: b } of k.clips) { r[0] = Math.max(r[0], b[0]); r[1] = Math.max(r[1], b[1]); r[2] = Math.min(r[2], b[2]); r[3] = Math.min(r[3], b[3]); }
    return r;
};
const letters = (c, what, t, x, y, most) => {
    x = +x; y = +y;
    if (!Number.isFinite(x + y)) return;
    const s = pixels(c.font), a = c.textAlign, b = c.textBaseline, wide = c.measureText(t).width;
    if (a === 'center') x -= wide / 2; else if (a === 'right' || a === 'end') x -= wide;
    y += s * (b === 'top' || b === 'hanging' ? 0.8 : b === 'middle' ? 0.3 : b === 'bottom' || b === 'ideographic' ? -0.22 : 0);
    const { m } = c[INK], thin = most > 0 && wide > most ? most / wide : 1;
    if (thin < 1) { c[INK].m = m.multiply({ a: thin, e: x * (1 - thin) }); }
    brush(c, what, `<text x="${x}" y="${y}" style="font-size:${s}px;font-weight:${heavy(c.font) ? 700 : 400};font-style:${/italic|oblique/.test(c.font) ? 'italic' : 'normal'};font-family:${/mono|courier|consol/i.test(c.font) ? 'monospace' : 'sans-serif'}"`, `>${safe(t)}</text>`, true);
    c[INK].m = m;
};
const stamped = (c, src, m, sx, sy, w, h, ow, oh, sw, sh, raw) => { // m: from the part of the picture to the board
    const k = c[INK], q = m.inverse();
    if (!board(c) || !Number.isFinite(q.a + q.b + q.c + q.d + q.e + q.f)) return;
    inked(c);
    const at = around(k, [[0, 0], [w, 0], [0, h], [w, h]].map(p => [0, ...through(m, ...p)]));
    $.stamp(k.bytes, k.w, k.h, src, new Float64Array([q.a, q.b, q.c, q.d, q.e, q.f, sx, sy, w, h, ow, oh, sw, sh, raw ? 1 : Math.min(1, Math.max(0, +c.globalAlpha || 0)), ...at, raw ? 1 : 0]));
    soon(c);
};
class CanvasRenderingContext2D {
    constructor(c) { this.canvas = c; cleared(this); }
    measureText(t) { const s = pixels(this.font), w = $.width(String(t), s, heavy(this.font) ? 1 : 0); return { width: w, actualBoundingBoxLeft: 0, actualBoundingBoxRight: w, actualBoundingBoxAscent: s * 0.75, actualBoundingBoxDescent: s * 0.25, fontBoundingBoxAscent: s * 0.9, fontBoundingBoxDescent: s * 0.25 }; }
    getImageData(x, y, w, h) { return new ImageData(w, h); } createImageData(w, h) { return new ImageData(w.width || w, w.height || h); }
    createLinearGradient(...l) { return new CanvasGradient('l', l); } createRadialGradient(...l) { return new CanvasGradient('r', l); } createConicGradient(...l) { return new CanvasGradient('c', l); } createPattern() { return new CanvasPattern(); }
    save() { const k = this[INK]; if (k.stack.length < 5000) k.stack.push([Object.fromEntries(Object.keys(FRESH).map(n => [n, this[n]])), k.m, k.clips, k.dash]); }
    restore() { const k = this[INK], s = k.stack.pop(); if (s) { Object.assign(this, s[0]); [, k.m, k.clips, k.dash] = s; } }
    reset() { const { bytes, w, h } = this[INK]; cleared(this); if (bytes) { bytes.fill(0); Object.assign(this[INK], { bytes, w, h }); soon(this); } }
    transform(a, b, c, d, e, f) { if (Number.isFinite(a + b + c + d + e + f)) this[INK].m = this[INK].m.multiply({ a, b, c, d, e, f }); }
    setTransform(a, b, c, d, e, f) { this[INK].m = new DOMMatrix(); if (typeof a === 'object') this[INK].m = DOMMatrix.fromMatrix(a); else if (a !== undefined) this.transform(a, b, c, d, e, f); }
    resetTransform() { this.setTransform(); } getTransform() { return DOMMatrix.fromMatrix(this[INK].m); }
    translate(x, y) { this.transform(1, 0, 0, 1, +x, +y); } scale(x, y) { this.transform(+x, 0, 0, +y, 0, 0); } rotate(r) { const c = Math.cos(r), s = Math.sin(r); this.transform(c, s, -s, c, 0, 0); }
    beginPath() { this[INK].way = []; } fill(p, rule) { drawPath(this, 'fill', p, rule); } stroke(p) { drawPath(this, 'stroke', p); }
    clip(p, rule) {
        if (!(p instanceof Path2D)) { rule = p; p = null; }
        const k = this[INK], way = p ? p[INK].way.map(([c, ...l]) => { const s = [c]; for (let i = 0; i < l.length; i += 2) s.push(...through(k.m, l[i], l[i + 1])); return s; }) : k.way, l = [];
        board(this);
        for (const s of way) for (let i = 1; i < s.length; i += 2) l.push([0, s[i], s[i + 1]]);
        k.clips = [...k.clips, { id: 'c' + ++inkId, d: spelled(way) || 'M0 0', odd: rule === 'evenodd' ? ' clip-rule="evenodd"' : '', box: l.length ? around(k, l) : [0, 0, 0, 0] }];
    }
    fillRect(x, y, w, h) { boxed(this, x, y, w, h, () => this.fill()); } strokeRect(x, y, w, h) { boxed(this, x, y, w, h, () => this.stroke()); }
    clearRect(x, y, w, h) {
        boxed(this, x, y, w, h, way => {
            const b = board(this), k = this[INK];
            if (!b) return;
            const [l, t, r, d] = around(k, way.slice(0, 4));
            if (!l && !t && r === k.w && d === k.h) { k.out = []; k.open = []; k.size = 0; b.fill(0); }
            else { inked(this); if (r > l) for (let i = t; i < d; i++) b.fill(0, (i * k.w + l) * 4, (i * k.w + r) * 4); }
            soon(this);
        });
    }
    fillText(t, x, y, most) { letters(this, 'fill', String(t), x, y, most); } strokeText(t, x, y, most) { letters(this, 'stroke', String(t), x, y, most); }
    drawImage(i, ...l) {
        const own = i instanceof HTMLCanvasElement || i instanceof OffscreenCanvas, c = own && bag(i).ctx, ow = i.naturalWidth || i.videoWidth || +i.width, oh = i.naturalHeight || i.videoHeight || +i.height;
        if (own && !c) return;
        l = l.map(Number);
        if (l.length < 8) l = [0, 0, ow, oh, l[0], l[1], l[2] ?? ow, l[3] ?? oh];
        const [sx, sy, sw, sh, x, y, w, h] = l;
        if (!(ow > 0 && oh > 0 && sw && sh && Number.isFinite(x + y + w + h))) return;
        let from = i, k;
        if (c) { inked(c); from = board(c); k = c[INK]; if (!from) return; }
        stamped(this, from, this[INK].m.multiply({ a: w / sw, d: h / sh, e: x, f: y }), sx, sy, sw, sh, ow, oh, k ? k.w : 0, k ? k.h : 0);
    }
    putImageData(d, x, y) { const k = this[INK], { clips } = k; k.clips = []; stamped(this, d.data, new DOMMatrix([1, 0, 0, 1, Math.trunc(x), Math.trunc(y)]), 0, 0, d.width, d.height, d.width, d.height, d.width, d.height, true); k.clips = clips; }
    setLineDash(l) { l = [...l].map(Number); if (l.every(v => v >= 0 && Number.isFinite(v))) this[INK].dash = l.length & 1 ? [...l, ...l] : l; } getLineDash() { return [...this[INK].dash]; }
    isPointInPath(p, x, y, rule) {
        if (!(p instanceof Path2D)) { rule = y; y = x; x = p; p = null; }
        const { m, way } = p ? p[INK] : this[INK];
        if (p) [x, y] = through(this[INK].m.inverse(), x, y);
        let wind = 0, a, b, u, v;
        const side = (X, Y) => { if (b <= y !== Y <= y && (y - b) / (Y - b) * (X - a) + a > x) wind += Y > b ? 1 : -1; a = X; b = Y; };
        for (const [c, ...l] of way) {
            if (c === 'M') { if (u !== undefined) side(u, v); [a, b] = [u, v] = l; } else if (c === 'Z') side(u, v); else if (c === 'L') side(l[0], l[1]);
            else { const q = [a, b, ...l]; for (let i = 1; i <= 12; i++) { const t = i / 12, s = 1 - t, f = n => c === 'Q' ? s * s * q[n] + 2 * s * t * q[n + 2] + t * t * q[n + 4] : s * s * s * q[n] + 3 * s * s * t * q[n + 2] + 3 * s * t * t * q[n + 4] + t * t * t * q[n + 6]; side(f(0), f(1)); } }
        }
        if (u !== undefined) side(u, v);
        return rule === 'evenodd' ? wind % 2 !== 0 : wind !== 0;
    }
    isPointInStroke() { return false; } getContextAttributes() { return { alpha: true }; } drawFocusIfNeeded() {}
}
for (const c of [Path2D, CanvasRenderingContext2D]) hide(c.prototype, PATHS);
class ImageData {
    constructor(a, b, c) {
        if (typeof a === 'object') { this.data = a; this.width = b; this.height = c || a.length / 4 / b; }
        else { if (!(a > 0 && b > 0)) throw oops('IndexSizeError', 'an empty picture'); this.width = a | 0; this.height = b | 0; this.data = new Uint8ClampedArray(this.width * this.height * 4); }
        this.colorSpace = 'srgb';
    }
}
class DOMMatrix { // only what lies in a plane
    constructor(v) {
        let l = [1, 0, 0, 1, 0, 0];
        if (typeof v === 'string') { const m = /^\s*matrix\(([^)]*)\)/.exec(v); if (m) l = m[1].split(',').map(Number); }
        else if (v && v[Symbol.iterator]) { l = [...v].map(Number); if (l.length === 16) l = [l[0], l[1], l[4], l[5], l[12], l[13]]; }
        [this.a, this.b, this.c, this.d, this.e, this.f] = l;
    }
    get m11() { return this.a; } get m12() { return this.b; } get m21() { return this.c; } get m22() { return this.d; } get m41() { return this.e; } get m42() { return this.f; } get m33() { return 1; } get m44() { return 1; }
    get is2D() { return true; } get isIdentity() { return String(this) === 'matrix(1, 0, 0, 1, 0, 0)'; }
    static fromMatrix(m = {}) { return new DOMMatrix([m.a ?? m.m11 ?? 1, m.b ?? m.m12 ?? 0, m.c ?? m.m21 ?? 0, m.d ?? m.m22 ?? 1, m.e ?? m.m41 ?? 0, m.f ?? m.m42 ?? 0]); }
    static fromFloat32Array(l) { return new DOMMatrix(l); } static fromFloat64Array(l) { return new DOMMatrix(l); }
    #set(l) { [this.a, this.b, this.c, this.d, this.e, this.f] = l; return this; }
    multiplySelf(o = {}) { const { a, b, c, d, e, f } = this, m = DOMMatrix.fromMatrix(o); return this.#set([a * m.a + c * m.b, b * m.a + d * m.b, a * m.c + c * m.d, b * m.c + d * m.d, a * m.e + c * m.f + e, b * m.e + d * m.f + f]); }
    preMultiplySelf(o) { return this.#set(Object.values(DOMMatrix.fromMatrix(o).multiplySelf(this))); }
    translateSelf(x = 0, y = 0) { return this.multiplySelf({ e: x, f: y }); }
    scaleSelf(x = 1, y = x, z = 1, ox = 0, oy = 0) { return this.translateSelf(ox, oy).multiplySelf({ a: x, d: y }).translateSelf(-ox, -oy); }
    rotateSelf(x = 0, y, z = y === undefined ? x : 0) { const r = z * Math.PI / 180, c = Math.cos(r), s = Math.sin(r); return this.multiplySelf({ a: c, b: s, c: -s, d: c }); }
    skewXSelf(x = 0) { return this.multiplySelf({ c: Math.tan(x * Math.PI / 180) }); } skewYSelf(y = 0) { return this.multiplySelf({ b: Math.tan(y * Math.PI / 180) }); }
    invertSelf() { const { a, b, c, d, e, f } = this, k = a * d - b * c; return this.#set(k ? [d / k, -b / k, -c / k, a / k, (c * f - d * e) / k, (b * e - a * f) / k] : Array(6).fill(NaN)); }
    inverse() { return DOMMatrix.fromMatrix(this).invertSelf(); } flipX() { return this.scale(-1, 1); } flipY() { return this.scale(1, -1); }
    transformPoint(p = {}) { const { x = 0, y = 0, z = 0, w = 1 } = p; return new DOMPoint(this.a * x + this.c * y + this.e * w, this.b * x + this.d * y + this.f * w, z, w); }
    toFloat64Array() { return new Float64Array([this.a, this.b, 0, 0, this.c, this.d, 0, 0, 0, 0, 1, 0, this.e, this.f, 0, 1]); } toFloat32Array() { return new Float32Array(this.toFloat64Array()); }
    toString() { return `matrix(${this.a}, ${this.b}, ${this.c}, ${this.d}, ${this.e}, ${this.f})`; } toJSON() { const { a, b, c, d, e, f } = this; return { a, b, c, d, e, f }; }
}
for (const k of ['multiply', 'translate', 'scale', 'rotate', 'skewX', 'skewY']) hide(DOMMatrix.prototype, { [k](...l) { return DOMMatrix.fromMatrix(this)[k + 'Self'](...l); } });
const BLANK = 'iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNk+M9QDwADhgGAWjR9awAAAABJRU5ErkJggg==', blank = () => new Blob([$.latin(atob(BLANK))], { type: 'image/png' });
const emptied = e => { const { ctx } = bag(e); if (ctx) { cleared(ctx); soon(ctx); } };
element('Canvas', 'canvas', '', { get width() { return parseInt(this.getAttribute('width') ?? 300); }, set width(v) { this.setAttribute('width', v); emptied(this); }, get height() { return parseInt(this.getAttribute('height') ?? 150); }, set height(v) { this.setAttribute('height', v); emptied(this); }, getContext(k) { return k === '2d' ? once(this, 'ctx', () => new CanvasRenderingContext2D(this)) : null; }, toDataURL() { return 'data:image/png;base64,' + BLANK; }, toBlob(f) { later(() => f(blank())); } });
class OffscreenCanvas extends EventTarget { constructor(w, h) { super(); this.width = w; this.height = h; } getContext(k) { return k === '2d' ? once(this, 'ctx', () => new CanvasRenderingContext2D(this)) : null; } convertToBlob() { return Promise.resolve(blank()); } }

// ---- Style sheets ----
const ruleOf = (t, s) => { const i = t.indexOf('{'), said = t.slice(i + 1, t.endsWith('}') ? -1 : undefined).trim(), style = Object.fromEntries([...said.matchAll(DECL)].map(m => [camel(m[1].trim()), m[2].trim()])); return Object.assign(Object.create(CSSRule.prototype), { cssText: t, parentStyleSheet: s, selectorText: t.slice(0, i).trim(), type: t[0] === '@' ? 4 : 1, style: hide(style, { cssText: said, removeProperty: () => '', getPropertyPriority: () => '', setProperty: nothing, getPropertyValue: n => style[camel(n)] || '' }) || style }); };
class CSSRule { constructor() { illegal(); } }
const rulesOf = t => {
    const r = [];
    let deep = 0, from = 0, q = '';
    for (let i = 0; i < t.length; i++) {
        const c = t[i];
        if (q) { if (c === '\\') i++; else if (c === q) q = ''; } else if (c === '"' || c === "'") q = c; else if (c === '{') deep++;
        else if ((c === '}' && !--deep) || (c === ';' && !deep)) { r.push(t.slice(from, i + 1).trim()); from = i + 1; }
    }
    return r;
};
let sheetOf, sheetText;
class CSSStyleSheet {
    #r = []; #o = null;
    static { sheetOf = o => { const s = new CSSStyleSheet(); s.#r = rulesOf(o.textContent); s.#o = o; return s; }; sheetText = s => s.#r.join('\n'); }
    #did() { if (this.#o) this.#o.textContent = this.#r.join('\n'); for (const e of bag(this).shown || []) e.textContent = this.#r.join('\n'); }
    get ownerNode() { return this.#o; } get cssRules() { const l = this.#r.map(t => ruleOf(t, this)); hide(l, { item: i => l[i] || null }); return l; } get rules() { return this.cssRules; } get href() { return null; } get type() { return 'text/css'; } get disabled() { return false; } set disabled(v) {} get media() { return { mediaText: '', length: 0 }; } get title() { return null; } get ownerRule() { return null; } get parentStyleSheet() { return null; }
    insertRule(t, i = 0) { this.#r.splice(i, 0, String(t)); this.#did(); return i; } deleteRule(i) { this.#r.splice(i, 1); this.#did(); } addRule(s, t) { return this.insertRule(s + '{' + t + '}', this.#r.length); } removeRule(i) { this.deleteRule(i); }
    replaceSync(t) { this.#r = rulesOf(String(t)); this.#did(); } replace(t) { this.replaceSync(t); return Promise.resolve(this); }
}
const dressed = root => { for (const e of bag(root).styles || []) if (e.parentNode !== root) root.appendChild(e); }; // new contents do not take them away
const adoptedOf = (root, to) => once(root, 'adopted', () => new Proxy([], { // scripts add to the list as it is
    get: (_, k) => { const l = bag(root).sheets ||= [], v = l[k]; return typeof v === 'function' && k !== 'constructor' ? (...a) => { const n = [...l], r = v.apply(n, a); if (n.length !== l.length || n.some((x, i) => x !== l[i])) adopt(root, to, n); return r; } : v; },
    set: (_, k, v) => { const l = [...bag(root).sheets || []]; l[k] = v; adopt(root, to, l); return true; }, has: (_, k) => k in (bag(root).sheets || []), ownKeys: () => Reflect.ownKeys(bag(root).sheets || []),
    getOwnPropertyDescriptor: (_, k) => { const d = Object.getOwnPropertyDescriptor(bag(root).sheets || [], k); if (d && k !== 'length') d.configurable = true; return d; }
}));
const adopt = (root, to, list) => { // each one gets a <style> of its own
    const b = bag(root);
    b.sheets = [...list]; b.to = to;
    for (const e of b.styles || []) e.remove();
    b.styles = b.sheets.map(s => { const e = $.element('style'); e.textContent = sheetText(s); (bag(s).shown ||= []).push(e); if (to) to.appendChild(e); return e; });
};
