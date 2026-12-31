(function ($) {
'use strict';
// What pages get on top of the language: see dom.cpp. The files in this folder are one
// function, in order. `$` holds what dom.cpp made and never reaches a page. Everything
// that could tell one computer from another gives the same answer everywhere.
const G = globalThis, named = $.named, listening = $.listening, weak = new WeakMap(), nothing = () => {};
const bag = t => { let b = $.bag(t); if (!b && !(b = weak.get(t))) weak.set(t, b = {}); return b; };
const hide = (o, names) => { for (const k in names) Object.defineProperty(o, k, { value: names[k], writable: true, enumerable: false, configurable: true }); };
const getters = (o, names) => { for (const k in names) Object.defineProperty(o, k, { get: names[k], set: undefined, enumerable: true, configurable: true }); };
const both = (o, k, get, set) => Object.defineProperty(o, k, { get, set, enumerable: true, configurable: true });
const tag = (c, name) => Object.defineProperty(c.prototype, Symbol.toStringTag, { value: name, configurable: true });
const parts = o => Object.getOwnPropertyDescriptors(o);
const illegal = () => { throw new TypeError('Illegal constructor'); };
const begun = $.clock(), clock = () => Math.floor(($.clock() - begun) / 16) * 16;
const HOLDS = {}; // opens constructors that pages may not call

Object.defineProperty(Array.prototype, Symbol.unscopables, { configurable: true, value: Object.assign(Object.create(null), Object.fromEntries('at copyWithin entries fill find findIndex findLast findLastIndex flat flatMap includes keys toReversed toSorted toSpliced values'.split(' ').map(k => [k, true]))) });
// ---- Exact sums ----
const sumOf = (list, scale) => { // the parts never overlap, so nothing is lost; null: too large on the way
    let parts = [];
    for (let x of list) {
        x *= scale;
        const next = [];
        for (let y of parts) {
            if (Math.abs(x) < Math.abs(y)) [x, y] = [y, x];
            const high = x + y, low = y - (high - x);
            if (!Number.isFinite(high)) return null;
            if (low) next.push(low);
            x = high;
        }
        next.push(x);
        parts = next;
    }
    let n = parts.length - 1, high = n < 0 ? 0 : parts[n], low = 0;
    while (n > 0) { const x = high, y = parts[--n]; high = x + y; low = y - (high - x); if (low) break; }
    if (n > 0 && low < 0 === parts[n - 1] < 0 && parts[n - 1]) { const y = low * 2, x = high + y; if (y === x - high) high = x; } // exactly between two numbers: the rest decides
    return high;
};
hide(Math, { sumPrecise(items) {
    const list = [];
    let odd = 0, zero = true;
    for (const x of items) {
        if (typeof x !== 'number') throw new TypeError('only numbers can be added');
        if (!Number.isFinite(x)) odd += x; else { list.push(x); if (!Object.is(x, -0)) zero = false; }
    }
    if (odd !== 0) return odd;
    if (zero) return -0;
    return sumOf(list, 1) ?? sumOf(list, 2 ** -100) * 2 ** 100;
} });

// ---- Languages ----
const LIKELY = { ar: 'Arab-EG', bg: 'Cyrl-BG', bn: 'Beng-BD', cs: 'Latn-CZ', da: 'Latn-DK', de: 'Latn-DE', el: 'Grek-GR', en: 'Latn-US', es: 'Latn-ES', fa: 'Arab-IR', fi: 'Latn-FI', fr: 'Latn-FR', he: 'Hebr-IL', hi: 'Deva-IN', hu: 'Latn-HU', id: 'Latn-ID', it: 'Latn-IT', ja: 'Jpan-JP', ko: 'Kore-KR', nb: 'Latn-NO', nl: 'Latn-NL', pa: 'Guru-IN', pl: 'Latn-PL', pt: 'Latn-BR', ro: 'Latn-RO', ru: 'Cyrl-RU', sr: 'Cyrl-RS', sv: 'Latn-SE', ta: 'Taml-IN', th: 'Thai-TH', tr: 'Latn-TR', uk: 'Cyrl-UA', ur: 'Arab-PK', vi: 'Latn-VN', zh: 'Hans-CN' };
class Locale {
    #p; #u;
    constructor(tag, options) {
        if (typeof tag !== 'string' && !(tag && typeof tag === 'object')) throw new TypeError('a language was expected');
        const o = options || {}, m = /^([a-z]{2,3}|[a-z]{5,8})(?:-([a-z]{4}))?(?:-([a-z]{2}|\d{3}))?((?:-(?:[a-z\d]{5,8}|\d[a-z\d]{3}))*)((?:-[a-z\d](?:-[a-z\d]{2,8})+)*)$/i.exec(String(tag));
        if (!m) throw new RangeError('this is no language: ' + tag);
        const script = o.script || m[2], region = o.region || m[3];
        this.#p = [String(o.language || m[1]).toLowerCase(), script && script[0].toUpperCase() + script.slice(1).toLowerCase(), region && region.toUpperCase(), m[4].slice(1).toLowerCase()];
        this.#u = {};
        const ext = /-u((?:-[a-z\d]{2,8})+)/i.exec(m[5]);
        if (ext) for (const k of ext[1].toLowerCase().matchAll(/-([a-z\d]{2})((?:-[a-z\d]{3,8})*)/g)) this.#u[k[1]] = k[2].slice(1);
        for (const [k, name] of [['ca', 'calendar'], ['co', 'collation'], ['hc', 'hourCycle'], ['kf', 'caseFirst'], ['kn', 'numeric'], ['nu', 'numberingSystem']]) if (o[name] !== undefined) this.#u[k] = k === 'kn' ? (o[name] ? '' : 'false') : String(o[name]);
    }
    get language() { return this.#p[0]; } get script() { return this.#p[1]; } get region() { return this.#p[2]; } get baseName() { return this.#p.filter(x => x).join('-'); }
    get calendar() { return this.#u.ca; } get collation() { return this.#u.co; } get hourCycle() { return this.#u.hc; } get caseFirst() { return this.#u.kf; } get numberingSystem() { return this.#u.nu; } get numeric() { return this.#u.kn === '' || this.#u.kn === 'true'; }
    #with(script, region) { const l = new Locale(this.toString()); l.#p[1] = script; l.#p[2] = region; return l; }
    maximize() {
        const [l, s, r] = this.#p, [a, b] = (LIKELY[l] || '-').split('-');
        return this.#with(s || (l === 'zh' && /^(TW|HK|MO)$/.test(r) ? 'Hant' : l === 'pa' && r === 'PK' ? 'Arab' : a) || undefined, r || (l === 'zh' && s === 'Hant' ? 'TW' : l === 'pa' && s === 'Arab' ? 'PK' : b) || undefined);
    }
    minimize() {
        const all = this.maximize().toString();
        for (const [s, r] of [[], [undefined, this.#p[2]], [this.#p[1], undefined]]) { const l = this.#with(s, r); if (l.maximize().toString() === all) return l; }
        return this.#with(this.#p[1], this.#p[2]);
    }
    toString() { const u = Object.keys(this.#u).sort().map(k => '-' + k + (this.#u[k] ? '-' + this.#u[k] : '')).join(''); return this.baseName + (u && '-u' + u); }
    getTextInfo() { return { direction: /^(Arab|Hebr|Thaa|Syrc|Nkoo|Adlm)$/.test(this.maximize().script) ? 'rtl' : 'ltr' }; } get textInfo() { return this.getTextInfo(); }
    getWeekInfo() { const r = this.maximize().region; return { firstDay: /^(US|CA|MX|BR|JP|IL|IN|KR|TW|HK)$/.test(r) ? 7 : /^(EG|AE|DZ|IR|IQ|JO|KW|LY|SY)$/.test(r) ? 6 : 1, weekend: r === 'IR' ? [5] : [6, 7], minimalDays: 1 }; } get weekInfo() { return this.getWeekInfo(); }
}
Object.defineProperty(Locale.prototype, Symbol.toStringTag, { value: 'Intl.Locale', configurable: true });
hide(Intl, { Locale, supportedValuesOf(k) { const v = { calendar: ['gregory', 'iso8601'], collation: ['default'], currency: ['CAD', 'CNY', 'EUR', 'GBP', 'JPY', 'MAD', 'USD'], numberingSystem: ['latn'], timeZone: ['UTC'], unit: ['byte', 'day', 'hour', 'kilobyte', 'meter', 'minute', 'percent', 'second'] }[k]; if (!v) throw new RangeError('this list does not exist'); return v; } });

// ---- Errors ----
const CODES = { IndexSizeError: 1, HierarchyRequestError: 3, InvalidCharacterError: 5, NotFoundError: 8, NotSupportedError: 9, InvalidStateError: 11, SyntaxError: 12, NamespaceError: 14, SecurityError: 18, NetworkError: 19, AbortError: 20, QuotaExceededError: 22, TimeoutError: 23, DataCloneError: 25 };
class DOMException extends Error {
    #n;
    constructor(message = '', name = 'Error') { super(message); this.#n = String(name); }
    get name() { return this.#n; }
    get code() { return CODES[this.#n] || 0; }
}
tag(DOMException, 'DOMException');
const oops = (name, message) => new DOMException(message, name);

// ---- Events ----
let inner; // the hidden part of an event
class Event {
    #d;
    static { inner = e => e.#d; }
    constructor(type, init) {
        if (!arguments.length) throw new TypeError('an event needs a type');
        const i = init || {};
        this.#d = { type: String(type), bubbles: !!i.bubbles, cancelable: !!i.cancelable, composed: !!i.composed, target: null, current: null, phase: 0, stop: 0, prevented: false, time: clock(), trusted: false, passive: false, path: [] };
    }
    get type() { return this.#d.type; } get bubbles() { return this.#d.bubbles; } get cancelable() { return this.#d.cancelable; } get composed() { return this.#d.composed; }
    get target() { return this.#d.target; } get srcElement() { return this.#d.target; } get currentTarget() { return this.#d.current; } get eventPhase() { return this.#d.phase; }
    get defaultPrevented() { return this.#d.prevented; } get timeStamp() { return this.#d.time; } get isTrusted() { return this.#d.trusted; }
    get returnValue() { return !this.#d.prevented; } set returnValue(v) { if (!v) this.preventDefault(); }
    get cancelBubble() { return this.#d.stop > 0; } set cancelBubble(v) { if (v) this.stopPropagation(); }
    preventDefault() { if (this.#d.cancelable && !this.#d.passive) this.#d.prevented = true; }
    stopPropagation() { if (!this.#d.stop) this.#d.stop = 1; }
    stopImmediatePropagation() { this.#d.stop = 2; }
    composedPath() { return this.#d.path.slice(); }
    initEvent(type, bubbles, cancelable) { this.#d.type = String(type); this.#d.bubbles = !!bubbles; this.#d.cancelable = !!cancelable; }
}
for (const o of [Event, Event.prototype]) hide(o, { NONE: 0, CAPTURING_PHASE: 1, AT_TARGET: 2, BUBBLING_PHASE: 3 });
tag(Event, 'Event');
const KINDS = { Event };
const kind = (name, base, fields) => {
    const c = { [name]: class extends base { constructor(type, init) { super(type, init); const d = inner(this); for (const k in fields) d['_' + k] = init && init[k] !== undefined ? init[k] : fields[k]; } } }[name];
    for (const k in fields) both(c.prototype, k, function () { return inner(this)['_' + k]; });
    tag(c, name);
    return KINDS[name] = c;
};
const held = { ctrlKey: false, shiftKey: false, altKey: false, metaKey: false };
const UIEvent = kind('UIEvent', Event, { detail: 0, view: null });
const MouseEvent = kind('MouseEvent', UIEvent, { clientX: 0, clientY: 0, screenX: 0, screenY: 0, button: 0, buttons: 0, relatedTarget: null, movementX: 0, movementY: 0, ...held });
const boxUnder = e => e.target && $.bag(e.target) && e.target !== document ? $.box(e.target) : null;
getters(MouseEvent.prototype, {
    pageX() { return this.clientX + $.view()[0]; }, pageY() { return this.clientY + $.view()[1]; }, x() { return this.clientX; }, y() { return this.clientY; }, which() { return this.button + 1; },
    offsetX() { const b = boxUnder(this); return b ? this.pageX - b[0] : this.clientX; }, offsetY() { const b = boxUnder(this); return b ? this.pageY - b[1] : this.clientY; }
});
hide(MouseEvent.prototype, { getModifierState(k) { return !!this[{ Control: 'ctrlKey', Shift: 'shiftKey', Alt: 'altKey', Meta: 'metaKey' }[k]]; }, initMouseEvent(t, b, c) { this.initEvent(t, b, c); } });
const PointerEvent = kind('PointerEvent', MouseEvent, { pointerId: 1, width: 1, height: 1, pressure: 0, tiltX: 0, tiltY: 0, pointerType: 'mouse', isPrimary: true });
kind('WheelEvent', MouseEvent, { deltaX: 0, deltaY: 0, deltaZ: 0, deltaMode: 0 });
kind('DragEvent', MouseEvent, { dataTransfer: null });
const KeyboardEvent = kind('KeyboardEvent', UIEvent, { key: '', code: '', location: 0, repeat: false, isComposing: false, keyCode: 0, charCode: 0, ...held });
getters(KeyboardEvent.prototype, { which() { return this.keyCode; } });
hide(KeyboardEvent.prototype, { getModifierState: MouseEvent.prototype.getModifierState });
const InputEvent = kind('InputEvent', UIEvent, { data: null, inputType: '', isComposing: false, dataTransfer: null });
const FocusEvent = kind('FocusEvent', UIEvent, { relatedTarget: null });
kind('CompositionEvent', UIEvent, { data: '' });
kind('TouchEvent', UIEvent, { touches: [], targetTouches: [], changedTouches: [], ...held });
const CustomEvent = kind('CustomEvent', Event, { detail: null });
hide(CustomEvent.prototype, { initCustomEvent(t, b, c, d) { this.initEvent(t, b, c); inner(this)._detail = d; } });
const MessageEvent = kind('MessageEvent', Event, { data: null, origin: '', lastEventId: '', source: null, ports: [] });
const ProgressEvent = kind('ProgressEvent', Event, { lengthComputable: false, loaded: 0, total: 0 });
const ErrorEvent = kind('ErrorEvent', Event, { message: '', filename: '', lineno: 0, colno: 0, error: null });
const PromiseRejectionEvent = kind('PromiseRejectionEvent', Event, { promise: null, reason: undefined });
const PopStateEvent = kind('PopStateEvent', Event, { state: null, hasUAVisualTransition: false });
const HashChangeEvent = kind('HashChangeEvent', Event, { oldURL: '', newURL: '' });
const SubmitEvent = kind('SubmitEvent', Event, { submitter: null });
kind('AnimationEvent', Event, { animationName: '', elapsedTime: 0, pseudoElement: '' });
kind('TransitionEvent', Event, { propertyName: '', elapsedTime: 0, pseudoElement: '' });
kind('StorageEvent', Event, { key: null, oldValue: null, newValue: null, url: '', storageArea: null });
kind('PageTransitionEvent', Event, { persisted: false });
kind('CloseEvent', Event, { wasClean: false, code: 0, reason: '' });
kind('MediaQueryListEvent', Event, { matches: false, media: '' });
kind('FormDataEvent', Event, { formData: null });
kind('ToggleEvent', Event, { oldState: '', newState: '' });
kind('ClipboardEvent', Event, { clipboardData: null });
kind('BeforeUnloadEvent', Event, {});
kind('SecurityPolicyViolationEvent', Event, {});

const say = (what, words) => $.log(what, words.map(w => typeof w === 'string' ? w : $.look(w)).join(' '));
let reporting = false;
let hush; // not worth a word: a worker that starts again
function report(e, waited) {
    if (hush && e === hush) return;
    const text = $.show(e), stack = e && typeof e === 'object' && typeof e.stack === 'string' ? e.stack : '';
    say('e', [(waited ? 'Unhandled: ' : '') + text + (stack ? '\n' + stack : '')]);
    if (reporting) return;
    reporting = true;
    try {
        if (waited) dispatch(G, new PromiseRejectionEvent('unhandledrejection', { cancelable: true, reason: e, promise: Promise.resolve() }));
        else {
            const at = /([^\s(]+):(\d+):(\d+)/.exec(stack) || [];
            dispatch(G, new ErrorEvent('error', { cancelable: true, message: 'Uncaught ' + text, filename: at[1] || '', lineno: +at[2] || 0, colno: +at[3] || 0, error: e }));
        }
    } finally { reporting = false; }
}
const attempt = (f, self, ...a) => { try { return f.apply(self, a); } catch (e) { report(e); } };
const compiled = new Map();
function handlerOf(node, type) { // onclick="..." in the page
    const text = $.bag(node) && node.nodeType === 1 && node.getAttribute('on' + type);
    if (!text) return null;
    let f = compiled.get(text);
    if (f === undefined) { try { f = new Function('event', text); } catch (e) { f = null; report(e); } compiled.set(text, f); }
    return f;
}
function invoke(at, e, d, phase) {
    d.current = at; d.phase = phase;
    const b = $.bag(at) || weak.get(at), list = b && b.on && b.on[d.type];
    const run = (f, self, on) => {
        try {
            const oddOne = on && d.type === 'error' && at === G, r = oddOne ? f.call(self, e.message, e.filename, e.lineno, e.colno, e.error) : f.call(self, e);
            if (on && (oddOne ? r === true : r === false || (d.type === 'beforeunload' && r != null))) e.preventDefault();
        } catch (x) { report(x); }
    };
    if (phase !== 1 && !(b && b.set && d.type in b.set)) { const f = handlerOf(at, d.type); if (f) run(f, at, true); }
    if (list) for (const l of list.slice()) {
        if (d.stop === 2) break;
        if (l.gone || (phase === 1 ? !l.capture : phase === 3 && l.capture)) continue;
        if (l.once) drop(at, d.type, l);
        d.passive = l.passive;
        if (typeof l.f === 'function') run(l.f, at, l.on); else if (l.f && typeof l.f.handleEvent === 'function') run(l.f.handleEvent, l.f);
        d.passive = false;
    }
}
const drop = (t, type, l) => { l.gone = true; const list = bag(t).on[type], i = list.indexOf(l); if (i >= 0) list.splice(i, 1); };
const treeOf = n => { while (n.parentNode) n = n.parentNode; return n; };
const above = (n, out = true) => n.assignedSlot0 || n.parentNode || (out && bag(n).host || null); // through the slot that shows it, and out of a shadow tree to its element
const seenFrom = (t, at) => { // what of a shadow tree is told outside of it: the element
    for (;;) {
        const r = treeOf(t), h = bag(r).host;
        if (!h) return t;
        for (let k = at; k && $.bag(k);) { const q = treeOf(k); if (q === r) return t; k = bag(q).host; }
        t = h;
    }
};
function dispatch(target, e) {
    const d = inner(e), path = [target];
    d.target = target; d.stop = 0;
    if ($.bag(target)) {
        const own = d.composed ? null : treeOf(target);
        for (let n = above(target, d.composed); n; n = above(n, d.composed || n !== own)) path.push(n);
        if (d.type !== 'load' && path[path.length - 1] === document) path.push(G);
    }
    d.path = path;
    const deep = $.bag(target) && bag(treeOf(target)).host, at = deep ? (i, p) => { d.target = seenFrom(target, path[i]); invoke(path[i], e, d, d.target === path[i] ? 2 : p); } : (i, p) => invoke(path[i], e, d, p);
    for (let i = path.length - 1; i > 0 && !d.stop; i--) at(i, 1);
    if (!d.stop) invoke(target, e, d, 2);
    if (d.bubbles) for (let i = 1; i < path.length && !d.stop; i++) at(i, 3);
    if (deep) d.target = seenFrom(target, document);
    d.phase = 0; d.current = null; d.path = [];
    return !d.prevented;
}
class EventTarget {
    addEventListener(type, f, o) {
        if (f == null) return;
        const self = this ?? G, on = bag(self).on ||= {}, capture = typeof o === 'boolean' ? o : !!(o && o.capture), signal = o && o.signal;
        type = String(type);
        const list = on[type] ||= [];
        if ((signal && signal.aborted) || list.some(l => l.f === f && l.capture === capture && !l.on)) return;
        const l = { f, capture, once: !!(o && o.once), passive: !!(o && o.passive), on: false, gone: false };
        list.push(l);
        listening[type] = 1;
        if (signal) signal.addEventListener('abort', () => drop(self, type, l), { once: true });
    }
    removeEventListener(type, f, o) {
        const self = this ?? G, on = bag(self).on, capture = typeof o === 'boolean' ? o : !!(o && o.capture), l = on && on[type] && on[type].find(l => l.f === f && l.capture === capture && !l.on);
        if (l) drop(self, type, l);
    }
    dispatchEvent(e) {
        if (!(e instanceof Event)) throw new TypeError('an Event was expected');
        const self = this ?? G;
        if (e.type === 'click' && $.bag(self) && self.nodeType === 1 && !inner(e).trusted) return clicked(self, e);
        return dispatch(self, e);
    }
}
tag(EventTarget, 'EventTarget');
const handlers = (proto, names) => {
    for (const type of names.split(' ')) both(proto, 'on' + type,
        function () { const t = this ?? G, s = bag(t).set; return s && type in s ? s[type] && s[type].f : handlerOf(t, type); },
        function (f) {
            const t = this ?? G, b = bag(t), set = b.set ||= {}, on = b.on ||= {};
            if (set[type]) drop(t, type, set[type]);
            set[type] = null;
            if (typeof f !== 'function' && !(f && typeof f === 'object')) return;
            (on[type] ||= []).push(set[type] = { f, capture: false, once: false, passive: false, on: true, gone: false });
            listening[type] = 1;
        });
};
const tell = (t, type, init, c = Event) => { const e = new c(type, init); inner(e).trusted = true; return dispatch(t, e); };
for (const t of 'click dblclick auxclick contextmenu mousedown mouseup pointerdown pointerup submit change input beforeinput keydown keyup keypress focus blur focusin focusout load error resize scroll'.split(' ')) listening[t] = 1;

// ---- Timers ----
let timers = [], lastId = 0, frames = [], frameAt = 0, depth = 0;
const wake = () => {
    let t = -1;
    for (const k of timers) if (t < 0 || k.at < t) t = k.at;
    if (frames.length && (t < 0 || frameAt < t)) t = frameAt;
    $.wake(t);
};
const start = (f, ms, args, every) => {
    ms = Math.max(+ms || 0, depth > 4 ? 4 : 0);
    if (ms > 2147483647) ms = 0;
    const t = { id: ++lastId, f, args, every, ms, at: $.clock() + ms, depth: depth + 1 };
    timers.push(t); wake();
    return t.id;
};
const stop = id => { const i = timers.findIndex(t => t.id == id); if (i >= 0) { timers.splice(i, 1); wake(); } };
function due() { // one at a time, so the window can answer in between
    const now = $.clock();
    if (frames.length && now >= frameAt) {
        const list = frames, t = clock();
        frames = []; frameAt = now + 16;
        for (const k of list) if (k.f) attempt(k.f, G, t);
        wake();
        return;
    }
    let first = null;
    for (const t of timers) if (t.at <= now && (!first || t.at < first.at)) first = t;
    if (first) {
        if (first.every) first.at = now + Math.max(first.ms, 4); else timers.splice(timers.indexOf(first), 1);
        depth = first.depth;
        if (typeof first.f === 'function') attempt(first.f, G, ...first.args); else attempt(() => (0, eval)(String(first.f)));
        depth = 0;
    }
    wake();
}
const later = (f, ms = 0) => start(f, ms, []);
hide(G, {
    setTimeout(f, ms, ...a) { return start(f, ms, a, false); }, setInterval(f, ms, ...a) { return start(f, ms, a, true); }, clearTimeout(id) { stop(id); }, clearInterval(id) { stop(id); },
    requestAnimationFrame(f) { if (!frames.length) frameAt = Math.max(frameAt, $.clock() + 1); frames.push({ id: ++lastId, f }); wake(); return lastId; },
    cancelAnimationFrame(id) { for (const k of frames) if (k.id === id) k.f = null; },
    requestIdleCallback(f) { return later(() => f({ didTimeout: false, timeRemaining: () => 30 }), 1); }, cancelIdleCallback(id) { stop(id); }, reportError(e) { report(e); }
});

// ---- Addresses ----
const PORTS = { 'http:': '80', 'https:': '443', 'ws:': '80', 'wss:': '443', 'ftp:': '21', 'file:': '' };
const hexes = s => { let r = ''; for (const b of $.bytes(s)) r += '%' + (b < 16 ? '0' : '') + b.toString(16).toUpperCase(); return r; };
const quote = (s, set) => s.replace(set, hexes);
const IN_PATH = /[^!$-;=@-_a-z|~%\[\]]+|[`^]/g, IN_QUERY = /[^!$-&(-;=?-~%]+/g, IN_HASH = /[^!#-;=?-_a-~%]+/g, IN_USER = /[^!$-.0-9A-Z_a-z~%]+/g;
function split(text, base) { // null: not valid
    let s = String(text).replace(/^[\0- ]+|[\0- ]+$|[\t\n\r]/g, ''), m = /^([a-z][a-z0-9+.\-]*):/i.exec(s);
    const u = { protocol: '', user: '', pass: '', host: '', port: '', path: '', query: null, hash: null, plain: false };
    let i = s.indexOf('#');
    if (i >= 0) { u.hash = quote(s.slice(i + 1), IN_HASH); s = s.slice(0, i); }
    if (m) {
        u.protocol = m[1].toLowerCase() + ':';
        s = s.slice(m[0].length);
        if (u.protocol in PORTS && base && base.protocol === u.protocol && !/^[\/\\]/.test(s)) m = null;
    }
    if (!m) {
        if (!base) return null;
        u.protocol = base.protocol;
        if (base.plain) return s ? null : { ...base, hash: u.hash };
    }
    const web = u.protocol in PORTS;
    if (web) { i = s.indexOf('?'); s = i < 0 ? s.replace(/\\/g, '/') : s.slice(0, i).replace(/\\/g, '/') + s.slice(i); }
    i = s.indexOf('?');
    if (m && !web && s[0] !== '/') { if (i >= 0) { u.query = s.slice(i + 1); s = s.slice(0, i); } u.plain = true; u.path = s; return u; }
    if (i >= 0) { u.query = quote(s.slice(i + 1), IN_QUERY); s = s.slice(0, i); }
    if (m && web && u.protocol !== 'file:') s = '//' + s.replace(/^\/+/, '');
    if (s.startsWith('//')) {
        s = s.slice(2);
        i = s.indexOf('/');
        let a = i < 0 ? s : s.slice(0, i);
        s = i < 0 ? '' : s.slice(i);
        i = a.lastIndexOf('@');
        if (i >= 0) { const c = a.slice(0, i), k = c.indexOf(':'); u.user = quote(k < 0 ? c : c.slice(0, k), IN_USER); u.pass = k < 0 ? '' : quote(c.slice(k + 1), IN_USER); a = a.slice(i + 1); }
        const p = /^(\[[0-9a-f:.]+\]|[^:]*)(?::(\d*))?$/i.exec(a);
        if (!p || (web && u.protocol !== 'file:' && !p[1]) || +p[2] > 65535) return null;
        try { u.host = web ? decodeURIComponent(p[1]).toLowerCase() : p[1]; } catch { return null; }
        if (/[\0- #%\/:<>?@\\^|]/.test(u.host) && u.host[0] !== '[') return null;
        u.port = p[2] ? String(+p[2]) : '';
        if (u.port === PORTS[u.protocol]) u.port = '';
    } else {
        if (base && (!m || base.protocol === u.protocol)) { u.host = base.host; u.port = base.port; u.user = base.user; u.pass = base.pass; }
        if (!m && s[0] !== '/') {
            if (!s) { u.path = base.path; if (u.query === null) u.query = base.query; return u; }
            s = base.path.slice(0, base.path.lastIndexOf('/') + 1) + s;
        }
    }
    const out = [], pieces = s.split('/').slice(1);
    pieces.forEach((p, n) => {
        const dots = p.replace(/%2e/gi, '.'), last = n === pieces.length - 1;
        if (dots === '..') { out.pop(); if (last) out.push(''); } else if (dots === '.') { if (last) out.push(''); } else out.push(quote(p, IN_PATH));
    });
    u.path = (out.length || web ? '/' : '') + out.join('/');
    return u;
}
const join = u => u.protocol + (u.plain ? '' : u.host || u.protocol === 'file:' ? '//' + (u.user || u.pass ? u.user + (u.pass ? ':' + u.pass : '') + '@' : '') + u.host + (u.port ? ':' + u.port : '') : '') + u.path + (u.query !== null ? '?' + u.query : '') + (u.hash !== null ? '#' + u.hash : '');
const originOf = u => u.protocol in PORTS && u.protocol !== 'file:' ? u.protocol + '//' + u.host + (u.port ? ':' + u.port : '') : 'null';
const form = s => encodeURIComponent(s.toWellFormed()).replace(/%20/g, '+').replace(/[!'()~]/g, c => '%' + c.charCodeAt(0).toString(16).toUpperCase());
const unform = s => { s = s.replace(/\+/g, ' '); try { return decodeURIComponent(s); } catch { return s.replace(/(?:%[0-9a-f]{2})+/gi, h => $.string(new Uint8Array(h.slice(1).split('%').map(x => parseInt(x, 16))))); } };
let paramsOf, paramsAgain;
class URLSearchParams {
    #l = []; #u = null;
    static { paramsOf = (text, changed) => { const p = new URLSearchParams(text); p.#u = changed; return p; }; paramsAgain = (p, text) => p.#read(text); }
    #read(t) { this.#l = t.split('&').filter(x => x).map(x => { const i = x.indexOf('='); return i < 0 ? [unform(x), ''] : [unform(x.slice(0, i)), unform(x.slice(i + 1))]; }); }
    constructor(init = '') {
        if (init === null || typeof init !== 'object') this.#read(String(init).replace(/^\?/, ''));
        else if (init[Symbol.iterator]) for (const [a, b] of init) this.#l.push([String(a), String(b)]);
        else for (const k of Object.keys(init)) this.#l.push([k, String(init[k])]);
    }
    #did() { if (this.#u) this.#u(this.toString()); }
    append(k, v) { this.#l.push([String(k), String(v)]); this.#did(); }
    delete(k, v) { this.#l = this.#l.filter(p => p[0] !== String(k) || (v !== undefined && p[1] !== String(v))); this.#did(); }
    get(k) { const p = this.#l.find(p => p[0] === String(k)); return p ? p[1] : null; }
    getAll(k) { return this.#l.filter(p => p[0] === String(k)).map(p => p[1]); }
    has(k, v) { return this.#l.some(p => p[0] === String(k) && (v === undefined || p[1] === String(v))); }
    set(k, v) { k = String(k); const p = this.#l.find(p => p[0] === k); if (p) { p[1] = String(v); this.#l = this.#l.filter(q => q === p || q[0] !== k); } else this.#l.push([k, String(v)]); this.#did(); }
    sort() { this.#l.sort((a, b) => a[0] < b[0] ? -1 : a[0] > b[0] ? 1 : 0); this.#did(); }
    forEach(f, self) { for (const [k, v] of this.#l.slice()) f.call(self, v, k, this); }
    *entries() { for (const p of this.#l) yield [p[0], p[1]]; } *keys() { for (const p of this.#l) yield p[0]; } *values() { for (const p of this.#l) yield p[1]; }
    [Symbol.iterator]() { return this.entries(); }
    get size() { return this.#l.length; }
    toString() { return this.#l.map(p => form(p[0]) + '=' + form(p[1])).join('&'); }
}
tag(URLSearchParams, 'URLSearchParams');
const blobs = new Map();
class URL {
    #u; #p = null;
    constructor(text, base) {
        const b = base === undefined ? null : split(base, null);
        this.#u = base !== undefined && !b ? null : split(text, b);
        if (!this.#u) throw new TypeError('Invalid URL: ' + text);
    }
    static canParse(text, base) { return URL.parse(text, base) !== null; }
    static parse(text, base) { try { return new URL(text, base); } catch { return null; } }
    static createObjectURL(b) { const u = 'blob:' + originOf(here) + '/' + crypto.randomUUID(); blobs.set(u, b); return u; }
    static revokeObjectURL(u) { blobs.delete(String(u)); }
    #set(f) { f(this.#u); if (this.#p) paramsAgain(this.#p, this.#u.query || ''); }
    get href() { return join(this.#u); } set href(v) { const u = split(v, null); if (!u) throw new TypeError('Invalid URL'); this.#set(() => { this.#u = u; }); }
    get origin() { return this.#u.protocol === 'blob:' ? originOf(split(this.#u.path, null) || this.#u) : originOf(this.#u); }
    get protocol() { return this.#u.protocol; } set protocol(v) { v = String(v).replace(/:.*/, '').toLowerCase() + ':'; if (v in PORTS && this.#u.protocol in PORTS) this.#u.protocol = v; }
    get username() { return this.#u.user; } set username(v) { this.#u.user = quote(String(v), IN_USER); }
    get password() { return this.#u.pass; } set password(v) { this.#u.pass = quote(String(v), IN_USER); }
    get host() { return this.#u.host + (this.#u.port ? ':' + this.#u.port : ''); } set host(v) { const u = split(this.#u.protocol + '//' + v, null); if (u) { this.#u.host = u.host; if (u.port) this.#u.port = u.port; } }
    get hostname() { return this.#u.host; } set hostname(v) { const u = split(this.#u.protocol + '//' + v, null); if (u) this.#u.host = u.host; }
    get port() { return this.#u.port; } set port(v) { v = String(v); if (v === '' || +v <= 65535) this.#u.port = v === '' || String(+v) === PORTS[this.#u.protocol] ? '' : String(+v); }
    get pathname() { return this.#u.path; } set pathname(v) { if (this.#u.plain) return; const u = split((String(v)[0] === '/' ? '' : '/') + String(v).replace(/[?#]/g, hexes), this.#u); if (u) this.#u.path = u.path; }
    get search() { return this.#u.query ? '?' + this.#u.query : ''; } set search(v) { v = String(v).replace(/^\?/, ''); this.#set(u => { u.query = v ? quote(v.replace(/#/g, '%23'), IN_QUERY) : null; }); }
    get hash() { return this.#u.hash ? '#' + this.#u.hash : ''; } set hash(v) { v = String(v).replace(/^#/, ''); this.#u.hash = v ? quote(v, IN_HASH) : null; }
    get searchParams() { return this.#p ||= paramsOf(this.#u.query || '', q => { this.#u.query = q || null; }); }
    toString() { return this.href; } toJSON() { return this.href; }
}
tag(URL, 'URL');
let here = split($.url, null) || split('about:blank', null);
const baseOf = () => { const b = document.querySelector('base[href]'); return (b && split(b.getAttribute('href'), here)) || here; };
const full = t => { const u = split(t, baseOf()); return u ? join(u) : String(t); };
const sameOrigin = u => originOf(u) === originOf(here);
