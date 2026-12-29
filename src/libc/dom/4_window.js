
// ---- Bytes ----
const bytesOf = v => v instanceof ArrayBuffer ? new Uint8Array(v) : ArrayBuffer.isView(v) ? new Uint8Array(v.buffer, v.byteOffset, v.byteLength) : null;
const glue = list => { let n = 0; for (const b of list) n += b.length; const r = new Uint8Array(n); n = 0; for (const b of list) { r.set(b, n); n += b.length; } return r; };
let blobBytes;
class Blob {
    #b; #t;
    static { blobBytes = b => b.#b; }
    constructor(list = [], o = {}) { this.#b = glue([...list].map(p => p instanceof Blob ? p.#b : bytesOf(p) || $.bytes(String(p)))); this.#t = String((o && o.type) || '').toLowerCase(); }
    get size() { return this.#b.length; } get type() { return this.#t; } slice(a, b, t) { return new Blob([this.#b.slice(a, b)], { type: t }); }
    text() { return Promise.resolve($.string(this.#b)); } arrayBuffer() { return Promise.resolve(this.#b.slice().buffer); } bytes() { return Promise.resolve(this.#b.slice()); } stream() { return streamOf(this.#b); }
}
tag(Blob, 'Blob');
class File extends Blob { constructor(p, n, o = {}) { super(p, o); this.name = String(n); this.lastModified = o.lastModified || 0; this.webkitRelativePath = ''; } }
class FileReader extends EventTarget {
    readyState = 0; result = null; error = null;
    #go(b, f) { this.readyState = 1; later(() => { this.readyState = 2; this.result = f(blobBytes(b)); for (const t of ['load', 'loadend']) tell(this, t, { loaded: b.size, total: b.size }, ProgressEvent); }); }
    readAsText(b) { this.#go(b, x => $.string(x)); } readAsArrayBuffer(b) { this.#go(b, x => x.slice().buffer); } readAsBinaryString(b) { this.#go(b, x => $.latin(x)); } readAsDataURL(b) { this.#go(b, x => 'data:' + (b.type || 'application/octet-stream') + ';base64,' + btoa($.latin(x))); } abort() { this.readyState = 2; }
}
handlers(FileReader.prototype, 'load loadend loadstart error abort progress');
const B64 = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/', B64AT = Object.fromEntries([...B64].map((c, i) => [c, i]));
const btoa = t => {
    const b = $.latin(String(t));
    if (!b) throw oops('InvalidCharacterError', 'a letter outside Latin-1');
    let r = '';
    for (let i = 0; i < b.length; i += 3) { const v = b[i] << 16 | (b[i + 1] || 0) << 8 | (b[i + 2] || 0); r += B64[v >> 18] + B64[v >> 12 & 63] + (i + 1 < b.length ? B64[v >> 6 & 63] : '=') + (i + 2 < b.length ? B64[v & 63] : '='); }
    return r;
};
const atob = t => {
    t = String(t).replace(/[ \t\n\f\r]/g, '');
    if (t.length % 4 === 0) t = t.replace(/==?$/, '');
    if (t.length % 4 === 1 || /[^A-Za-z0-9+\/]/.test(t)) throw oops('InvalidCharacterError', 'this is not base64');
    const r = new Uint8Array(t.length * 3 >> 2);
    for (let i = 0, k = 0, v = 0, n = 0; i < t.length; i++) { v = (v << 6 | B64AT[t[i]]) & 0xFFFFFF; n += 6; if (n >= 8) { n -= 8; r[k++] = v >> n; } }
    return $.latin(r);
};
function readLocal(url) { // data: and blob:
    if (url.startsWith('blob:')) { const b = blobs.get(url); return b instanceof Blob ? Promise.resolve({ bytes: blobBytes(b), type: b.type }) : Promise.reject(new TypeError('this address is gone')); }
    const m = /^data:([^,]*),([^]*)$/.exec(url);
    if (!m) return Promise.reject(new TypeError('a malformed address'));
    try { const t = decodeURIComponent(m[2].replace(/#.*$/, '')); return Promise.resolve({ bytes: /;\s*base64\s*$/i.test(m[1]) ? $.latin(atob(t)) : $.bytes(t), type: m[1].replace(/;\s*base64\s*$/i, '') || 'text/plain;charset=US-ASCII' }); } catch (e) { return Promise.reject(e); }
}
class TextEncoder { get encoding() { return 'utf-8'; } encode(t = '') { return $.bytes(t); } encodeInto(t, to) { const b = $.bytes(t); let n = Math.min(b.length, to.length); while (n < b.length && (b[n] & 0xC0) === 0x80) n--; to.set(b.subarray(0, n)); return { read: n === b.length ? t.length : $.string(b.subarray(0, n)).length, written: n }; } }
class TextDecoder {
    #c; #left = [];
    constructor(c = 'utf-8', o = {}) { this.#c = String(c).toLowerCase(); this.fatal = !!o.fatal; this.ignoreBOM = !!o.ignoreBOM; } get encoding() { return this.#c === 'utf8' ? 'utf-8' : this.#c; }
    decode(v, o) {
        let b = v === undefined ? new Uint8Array(0) : bytesOf(v);
        if (!b) throw new TypeError('bytes were expected');
        if (this.#left.length) { b = glue([new Uint8Array(this.#left), b]); this.#left = []; }
        if (o && o.stream && /utf-?8/.test(this.#c)) { // half a letter waits for the rest
            let k = b.length - 1;
            while (k > 0 && k > b.length - 4 && (b[k] & 0xC0) === 0x80) k--;
            const need = b[k] >= 0xF0 ? 4 : b[k] >= 0xE0 ? 3 : b[k] >= 0xC0 ? 2 : 1;
            if (k >= 0 && b.length - k < need) { this.#left = [...b.subarray(k)]; b = b.subarray(0, k); }
        }
        const t = $.string(b, this.#c);
        if (this.fatal && t.includes('\uFFFD')) throw new TypeError('these bytes are not text');
        return t;
    }
}
class FormData {
    #l = [];
    constructor(f, by) {
        if (f) for (const e of fieldsOf(f)) {
            const n = e.getAttribute('name'), t = e.type;
            if (!n || e.disabled || /^(FIELDSET|OUTPUT)$/.test(e.tagName)) continue;
            if (e.tagName === 'BUTTON' || /^(submit|image|reset|button)$/.test(t)) { if (e === by) this.append(n, e.value); }
            else if (TICKS.test(t)) { if (e.checked) this.append(n, e.value); } else if (e.tagName === 'SELECT') { for (const o of e.selectedOptions) this.append(n, o.value); } else this.append(n, t === 'file' ? new File([], '') : e.value);
        }
    }
    #v(v, n) { return v instanceof Blob ? v instanceof File && n === undefined ? v : new File([v], n ?? v.name ?? 'blob', { type: v.type }) : String(v); }
    append(k, v, n) { this.#l.push([String(k), this.#v(v, n)]); } delete(k) { this.#l = this.#l.filter(p => p[0] !== String(k)); } get(k) { const p = this.#l.find(p => p[0] === String(k)); return p ? p[1] : null; } getAll(k) { return this.#l.filter(p => p[0] === String(k)).map(p => p[1]); } has(k) { return this.#l.some(p => p[0] === String(k)); }
    set(k, v, n) { const p = this.#l.find(p => p[0] === String(k)); if (!p) { this.append(k, v, n); return; } p[1] = this.#v(v, n); this.#l = this.#l.filter(q => q === p || q[0] !== p[0]); }
    forEach(f, s) { for (const [k, v] of this.#l) f.call(s, v, k, this); } *entries() { for (const p of this.#l) yield [p[0], p[1]]; } *keys() { for (const p of this.#l) yield p[0]; } *values() { for (const p of this.#l) yield p[1]; } [Symbol.iterator]() { return this.entries(); }
}
tag(FormData, 'FormData');
const packForm = v => {
    const mark = '----geckoformboundary' + crypto.randomUUID().replace(/-/g, ''), out = [], q = s => s.replace(/"/g, '%22').replace(/\r?\n/g, '%0D%0A');
    for (const [k, x] of v) if (x instanceof File) out.push($.bytes('--' + mark + '\r\nContent-Disposition: form-data; name="' + q(k) + '"; filename="' + q(x.name) + '"\r\nContent-Type: ' + (x.type || 'application/octet-stream') + '\r\n\r\n'), blobBytes(x), $.bytes('\r\n')); else out.push($.bytes('--' + mark + '\r\nContent-Disposition: form-data; name="' + q(k) + '"\r\n\r\n' + x + '\r\n'));
    out.push($.bytes('--' + mark + '--\r\n'));
    return [glue(out), 'multipart/form-data; boundary=' + mark];
};
const packBody = v => v == null ? [null, ''] : v instanceof Blob ? [blobBytes(v), v.type] : v instanceof URLSearchParams ? [$.bytes(v.toString()), 'application/x-www-form-urlencoded;charset=UTF-8'] : v instanceof FormData ? packForm(v) : bytesOf(v) ? [bytesOf(v).slice(), ''] : [$.bytes(String(v)), 'text/plain;charset=UTF-8'];

// ---- Streams, as far as pages read answers with them ----
class ReadableStream {
    #q = []; #wait = []; #done = false; #bad = null; #src; #busy = false; #c; locked = false;
    constructor(src) {
        this.#src = src || {};
        this.#c = { enqueue: v => { this.#q.push(v); this.#give(); }, close: () => { this.#done = true; this.#give(); }, error: e => { this.#bad = { e }; this.#give(); }, desiredSize: 1, byobRequest: null };
        if (this.#src.start) { const r = this.#src.start(this.#c); if (r && r.then) r.then(nothing, e => this.#c.error(e)); }
    }
    #give() {
        while (this.#wait.length && (this.#q.length || this.#done || this.#bad)) { const w = this.#wait.shift(); if (this.#q.length) w.ok({ value: this.#q.shift(), done: false }); else if (this.#bad) w.no(this.#bad.e); else w.ok({ value: undefined, done: true }); }
        if (this.#wait.length && this.#src.pull && !this.#busy) { this.#busy = true; Promise.resolve().then(() => this.#src.pull(this.#c)).then(() => { this.#busy = false; this.#give(); }, e => this.#c.error(e)); }
    }
    #read() { return new Promise((ok, no) => { this.#wait.push({ ok, no }); this.#give(); }); }
    getReader() { if (this.locked) throw new TypeError('somebody reads this already'); this.locked = true; return { read: () => this.#read(), releaseLock: () => { this.locked = false; }, cancel: r => this.cancel(r), closed: new Promise(nothing) }; }
    cancel(r) { this.#done = true; this.#q = []; if (this.#src.cancel) this.#src.cancel(r); this.#give(); return Promise.resolve(); }
    tee() { const c = [], r = [0, 1].map(i => new ReadableStream({ start(k) { c[i] = k; } })), from = this.getReader(); (async () => { for (;;) { const x = await from.read(); for (const k of c) if (x.done) k.close(); else k.enqueue(x.value); if (x.done) return; } })().catch(e => { for (const k of c) k.error(e); }); return r; }
    pipeThrough(t) { this.pipeTo(t.writable).catch(nothing); return t.readable; } async pipeTo(w) { const r = this.getReader(), k = w.getWriter(); for (;;) { const x = await r.read(); if (x.done) break; await k.write(x.value); } await k.close(); }
    async *[Symbol.asyncIterator]() { const r = this.getReader(); for (;;) { const x = await r.read(); if (x.done) return; yield x.value; } }
}
class WritableStream { #s; locked = false; constructor(s) { this.#s = s || {}; if (this.#s.start) this.#s.start({ error: nothing }); } getWriter() { const s = this.#s; return { write: async v => s.write && s.write(v, {}), close: async () => s.close && s.close(), abort: async r => s.abort && s.abort(r), releaseLock: nothing, ready: Promise.resolve(), closed: Promise.resolve(), desiredSize: 1 }; } }
class TransformStream {
    constructor(t) {
        t = t || {};
        let c;
        this.readable = new ReadableStream({ start(k) { c = k; } });
        const k = { enqueue: v => c.enqueue(v), terminate: () => c.close(), error: e => c.error(e), desiredSize: 1 };
        if (t.start) t.start(k);
        this.writable = new WritableStream({ write: v => t.transform ? t.transform(v, k) : c.enqueue(v), close: async () => { if (t.flush) await t.flush(k); c.close(); } });
    }
}
class TextDecoderStream extends TransformStream { constructor(c) { const d = new TextDecoder(c); super({ transform: (v, k) => { const t = d.decode(v, { stream: true }); if (t) k.enqueue(t); }, flush: k => { const t = d.decode(); if (t) k.enqueue(t); } }); } }
class TextEncoderStream extends TransformStream { constructor() { super({ transform: (v, k) => k.enqueue($.bytes(v)) }); } }
const streamOf = b => new ReadableStream({ start(c) { if (b.length) c.enqueue(b.slice()); c.close(); } });

// ---- Requests ----
class AbortSignal extends EventTarget {
    aborted = false; reason = undefined; throwIfAborted() { if (this.aborted) throw this.reason; }
    static abort(r) { const c = new AbortController(); c.abort(r); return c.signal; } static timeout(ms) { const c = new AbortController(); later(() => c.abort(oops('TimeoutError', 'it took too long')), ms); return c.signal; }
    static any(l) { const c = new AbortController(); for (const s of l) if (s.aborted) c.abort(s.reason); else s.addEventListener('abort', () => c.abort(s.reason), { once: true }); return c.signal; }
}
handlers(AbortSignal.prototype, 'abort');
class AbortController { #s = new AbortSignal(); get signal() { return this.#s; } abort(r) { const s = this.#s; if (s.aborted) return; s.aborted = true; s.reason = r === undefined ? oops('AbortError', 'The operation was aborted') : r; tell(s, 'abort'); } }
const TOKEN = /^[!#$%&'*+\-.^_`|~0-9A-Za-z]+$/, FORBIDDEN = /^(accept-charset|accept-encoding|access-control-request-.*|connection|content-length|cookie2?|date|dnt|expect|host|keep-alive|origin|referer|set-cookie|te|trailer|transfer-encoding|upgrade|via|proxy-.*|sec-.*|user-agent)$/;
class Headers {
    #m = new Map();
    constructor(i) { if (i != null) for (const [k, v] of i[Symbol.iterator] ? i : Object.entries(i)) this.append(k, v); }
    #k(k) { k = String(k); if (!TOKEN.test(k)) throw new TypeError('"' + k + '" is no name for a header'); return k.toLowerCase(); } #v(v) { v = String(v).trim(); if (/[\0\r\n]/.test(v)) throw new TypeError('this is no value for a header'); return v; }
    append(k, v) { k = this.#k(k); v = this.#v(v); this.#m.set(k, this.#m.has(k) ? this.#m.get(k) + ', ' + v : v); } set(k, v) { this.#m.set(this.#k(k), this.#v(v)); } get(k) { return this.#m.get(this.#k(k)) ?? null; } has(k) { return this.#m.has(this.#k(k)); } delete(k) { this.#m.delete(this.#k(k)); } getSetCookie() { return []; }
    forEach(f, s) { for (const [k, v] of this) f.call(s, v, k, this); } *entries() { for (const k of [...this.#m.keys()].sort()) yield [k, this.#m.get(k)]; } *keys() { for (const [k] of this) yield k; } *values() { for (const [, v] of this) yield v; } [Symbol.iterator]() { return this.entries(); }
}
tag(Headers, 'Headers');
const readHead = t => { const h = new Headers(); for (const l of t.split(/\r?\n/).slice(1)) { const i = l.indexOf(':'); if (i > 0 && !/^set-cookie2?$/i.test(l.slice(0, i))) try { h.append(l.slice(0, i).trim(), l.slice(i + 1)); } catch {} } return h; };
const reasonIn = head => (/^HTTP\/\S+ \d+ ?([^\r\n]*)/.exec(head) || [])[1] || '';
let bodyOf, bodySet, bodyCopy;
class Body {
    #b = null; #s = null; bodyUsed = false; // #b undefined: only the stream knows
    static {
        bodyOf = b => b.#b;
        bodySet = (b, v) => { if (v instanceof ReadableStream) { b.#s = v; b.#b = undefined; return ''; } const [x, t] = packBody(v); b.#b = x; return t; };
        bodyCopy = (from, to) => { if (from.#b === undefined) { const [a, b] = from.#s.tee(); from.#s = a; to.#s = b; } to.#b = from.#b; };
    }
    async #all() { if (this.bodyUsed) throw new TypeError('the body was read already'); this.bodyUsed = true; if (this.#b === undefined) { const l = []; for await (const x of this.#s) l.push(bytesOf(x) || $.bytes(x)); this.#b = glue(l); } return this.#b || new Uint8Array(0); }
    get body() { return this.#b === null ? null : this.#s ||= streamOf(this.#b); }
    async text() { return $.string(await this.#all()); } async json() { return JSON.parse(await this.text()); } async arrayBuffer() { return (await this.#all()).slice().buffer; } async bytes() { return (await this.#all()).slice(); } async blob() { return new Blob([await this.#all()], { type: this.headers.get('content-type') || '' }); }
    async formData() { const f = new FormData(); for (const [k, v] of new URLSearchParams(await this.text())) f.append(k, v); return f; }
}
class Request extends Body {
    constructor(i, o) {
        super();
        o = o || {};
        const r = i instanceof Request ? i : null, u = r ? null : split(i, baseOf());
        if (!r && !u) throw new TypeError('this address is malformed: ' + i);
        if (u && (u.user || u.pass)) throw new TypeError('no names or passwords in addresses');
        const pick = (k, usual) => o[k] ?? (r ? r[k] : usual);
        this.url = r ? r.url : join(u); this.method = String(pick('method', 'GET')); if (/^(get|post|put|head|delete|options)$/i.test(this.method)) this.method = this.method.toUpperCase();
        if (!TOKEN.test(this.method) || /^(CONNECT|TRACE|TRACK)$/i.test(this.method)) throw new TypeError('this method is not possible');
        this.headers = new Headers(pick('headers')); this.mode = pick('mode', 'cors'); this.credentials = pick('credentials', 'same-origin'); this.redirect = pick('redirect', 'follow'); this.cache = pick('cache', 'default'); this.signal = pick('signal') || new AbortSignal();
        this.referrer = ''; this.referrerPolicy = 'no-referrer'; this.integrity = ''; this.keepalive = false; this.destination = ''; this.duplex = 'half';
        if (o.body != null) { if (this.method === 'GET' || this.method === 'HEAD') throw new TypeError('such a request has no body'); const t = bodySet(this, o.body); if (t && !this.headers.has('content-type')) this.headers.set('content-type', t); } else if (r) bodyCopy(r, this);
    }
    clone() { return new Request(this); }
}
tag(Request, 'Request');
class Response extends Body {
    constructor(b = null, o) {
        super();
        o = o || {};
        const s = o.status ?? 200;
        if (!(s >= 200 && s <= 599)) throw new RangeError('this status is not possible');
        this.status = s; this.statusText = String(o.statusText ?? ''); this.headers = new Headers(o.headers); this.type = 'default'; this.url = ''; this.redirected = false;
        const t = bodySet(this, b);
        if (t && !this.headers.has('content-type')) this.headers.set('content-type', t);
    }
    get ok() { return this.status >= 200 && this.status < 300; } clone() { if (this.bodyUsed) throw new TypeError('the body was read already'); const r = new Response(null, { headers: this.headers, statusText: this.statusText }); for (const k of ['status', 'url', 'type', 'redirected']) r[k] = this[k]; bodyCopy(this, r); return r; }
    static json(v, o) { const r = new Response(JSON.stringify(v), o); r.headers.set('content-type', 'application/json'); return r; } static error() { const r = new Response(); r.status = 0; r.type = 'error'; return r; } static redirect(u, s = 302) { return new Response(null, { status: s, headers: { location: full(u) } }); }
}
tag(Response, 'Response');
const headText = h => { let t = ''; for (const [k, v] of h) if (!FORBIDDEN.test(k)) t += k + ': ' + v + '\r\n'; return t; };
const unreachable = () => new TypeError('NetworkError when attempting to fetch resource.');
async function fetch(i, o) {
    const q = new Request(i, o), u = split(q.url, null);
    if (q.signal.aborted) throw q.signal.reason;
    if (/^(data|blob):$/.test(u.protocol)) { const l = await readLocal(q.url), r = new Response(l.bytes, { headers: { 'content-type': l.type, 'content-length': String(l.bytes.length) } }); r.url = q.url; return r; }
    if (!/^https?:$/.test(u.protocol)) throw unreachable();
    if (bodyOf(q) === undefined) bodySet(q, await q.arrayBuffer());
    if (!q.headers.has('accept')) q.headers.set('accept', '*/*');
    return new Promise((ok, no) => {
        const quit = () => { requests.delete(id); $.cancel(id); no(q.signal.reason); };
        const id = send(false, q.url.replace(/#.*$/, ''), q.method, headText(q.headers), bodyOf(q), q.credentials === 'include' || (q.credentials !== 'omit' && sameOrigin(u)), (status, url, head, body) => {
            q.signal.removeEventListener('abort', quit);
            const near = sameOrigin(split(url, null) || u);
            if (q.mode === 'no-cors' && !near) { const r = new Response(); r.status = 0; r.type = 'opaque'; ok(r); return; }
            if (!status) { no(unreachable()); return; }
            const r = new Response(status === 204 || status === 304 || q.method === 'HEAD' ? null : body, { statusText: reasonIn(head), headers: readHead(head) });
            r.status = status; r.url = url; r.redirected = url !== q.url.replace(/#.*$/, ''); r.type = near ? 'basic' : 'cors';
            ok(r);
        });
        q.signal.addEventListener('abort', quit, { once: true });
    });
}
class XMLHttpRequestEventTarget extends EventTarget {}
handlers(XMLHttpRequestEventTarget.prototype, 'loadstart progress abort error load timeout loadend');
class XMLHttpRequest extends XMLHttpRequestEventTarget {
    #u; #m; #h; #id = 0; #b = new Uint8Array(0); #head = null; #mime = ''; #value; #done = false;
    readyState = 0; status = 0; statusText = ''; responseURL = ''; responseType = ''; timeout = 0; withCredentials = false; upload = new XMLHttpRequestEventTarget();
    #to(s) { this.readyState = s; tell(this, 'readystatechange'); }
    #stop() { if (this.#id) { requests.delete(this.#id); $.cancel(this.#id); this.#id = 0; } }
    #end(t) { const n = this.#b.length, p = { loaded: n, total: n, lengthComputable: t === 'load' }; this.#done = true; this.#to(4); if (t === 'load') tell(this, 'progress', p, ProgressEvent); tell(this, t, p, ProgressEvent); tell(this, 'loadend', p, ProgressEvent); }
    open(m, u, async = true) {
        this.#stop();
        this.#u = split(u, baseOf());
        if (!this.#u) throw oops('SyntaxError', 'this address is malformed');
        if (!async) say('w', ['A request that wants to block the page is answered later instead: ' + u]);
        this.#m = String(m).toUpperCase(); this.#h = new Headers(); this.#head = null; this.#b = new Uint8Array(0); this.#value = undefined; this.#done = false; this.status = 0; this.statusText = '';
        this.#to(1);
    }
    setRequestHeader(k, v) { if (this.readyState !== 1) throw oops('InvalidStateError', 'open() comes first'); if (!FORBIDDEN.test(String(k).toLowerCase())) this.#h.append(k, v); }
    send(b = null) {
        if (this.readyState !== 1) throw oops('InvalidStateError', 'open() comes first');
        const [body, type] = this.#m === 'GET' || this.#m === 'HEAD' ? [null, ''] : packBody(b), url = join(this.#u).replace(/#.*$/, '');
        if (type && !this.#h.has('content-type')) this.#h.set('content-type', type);
        if (!this.#h.has('accept')) this.#h.set('accept', '*/*');
        tell(this, 'loadstart', {}, ProgressEvent);
        const got = (status, last, head, bytes) => {
            this.#id = 0;
            if (this.readyState !== 1) return;
            if (!status) { this.#end('error'); return; }
            this.status = status; this.responseURL = last; this.statusText = reasonIn(head); this.#head = readHead(head);
            this.#to(2); this.#b = bytes; this.#to(3); this.#end('load');
        };
        if (/^(data|blob):$/.test(this.#u.protocol)) { readLocal(url).then(l => got(200, url, 'HTTP/1.1 200 OK\ncontent-type: ' + l.type, l.bytes), () => got(0)); return; }
        const id = this.#id = send(false, url, this.#m, headText(this.#h), body, this.withCredentials || sameOrigin(this.#u), got);
        if (this.timeout) later(() => { if (this.#id === id) { this.#stop(); this.#end('timeout'); } }, this.timeout);
    }
    abort() { const was = this.#id; this.#stop(); if (was) this.#end('abort'); this.readyState = 0; } overrideMimeType(t) { this.#mime = String(t); }
    getResponseHeader(k) { return this.#head ? this.#head.get(k) : null; } getAllResponseHeaders() { let t = ''; if (this.#head) for (const [k, v] of this.#head) t += k + ': ' + v + '\r\n'; return t; }
    get #text() { return $.string(this.#b, (/charset="?([^;"]+)/i.exec(this.#mime || this.getResponseHeader('content-type') || '') || [])[1]); }
    get responseText() { if (this.responseType !== '' && this.responseType !== 'text') throw oops('InvalidStateError', 'the answer is no text'); return this.#text; }
    get response() {
        const t = this.responseType;
        if (t === '' || t === 'text') return this.#text;
        if (!this.#done || !this.status) return null;
        if (this.#value === undefined) try { this.#value = t === 'arraybuffer' ? this.#b.slice().buffer : t === 'blob' ? new Blob([this.#b], { type: this.getResponseHeader('content-type') || '' }) : t === 'json' ? JSON.parse(this.#text) : apart(this.#text); } catch { this.#value = null; }
        return this.#value;
    }
    get responseXML() { return this.#done && /xml|html/.test(this.getResponseHeader('content-type') || '') ? apart(this.#text.replace(/<\?xml[^>]*>/, '')) : null; }
}
handlers(XMLHttpRequest.prototype, 'readystatechange');
for (const o of [XMLHttpRequest, XMLHttpRequest.prototype]) hide(o, { UNSENT: 0, OPENED: 1, HEADERS_RECEIVED: 2, LOADING: 3, DONE: 4 });
// Lines that stay open are not supported; pages are told so at once and use something else.
class WebSocket extends EventTarget {
    readyState = 0; bufferedAmount = 0; extensions = ''; protocol = ''; binaryType = 'blob';
    constructor(u) { super(); const x = split(u, baseOf()); if (!x) throw oops('SyntaxError', 'this address is malformed'); this.url = join(x); later(() => { if (this.readyState) return; this.readyState = 3; tell(this, 'error'); tell(this, 'close', { code: 1006 }, KINDS.CloseEvent); }, 50); }
    send() { if (!this.readyState) throw oops('InvalidStateError', 'not connected yet'); } close() { this.readyState = 3; }
}
handlers(WebSocket.prototype, 'open message error close');
for (const o of [WebSocket, WebSocket.prototype]) hide(o, { CONNECTING: 0, OPEN: 1, CLOSING: 2, CLOSED: 3 });
class EventSource extends EventTarget { readyState = 0; withCredentials = false; constructor(u) { super(); this.url = full(u); later(() => { this.readyState = 2; tell(this, 'error'); }, 50); } close() { this.readyState = 2; } }
handlers(EventSource.prototype, 'open message error');
class Worker extends EventTarget { constructor() { super(); later(() => tell(this, 'error', { message: 'workers are not supported' }, ErrorEvent)); } postMessage() {} terminate() {} }
handlers(Worker.prototype, 'message messageerror error');
let tie, lend, borrow; // lend: this port lives on in another page, and here only passes things on; borrow: such a one from there
const listOf = o => Array.isArray(o) ? o : (o && o.transfer) || [];
class MessagePort extends EventTarget {
    #to = null; #far = null; #relay = null; #on = false; #q = [];
    static {
        tie = (a, b) => { a.#to = b; b.#to = a; };
        lend = (p, far) => { p.#relay = far; for (const [d, l] of p.#q.splice(0)) far(d, l); return (d, l) => p.#send(d, l); };
        borrow = (p, far) => { p.#far = far; return (d, l) => p.#got(d, l); };
    }
    #got(data, ports) { if (this.#relay) this.#relay(data, ports); else if (this.#on) tell(this, 'message', { data, ports }, MessageEvent); else this.#q.push([data, ports]); }
    #send(data, ports) { const t = this.#to; if (t) later(() => t.#got(data, ports)); else if (this.#far) this.#far(data, ports); }
    postMessage(v, o) { const l = [...listOf(o)].filter(p => p instanceof MessagePort); if (this.#to || this.#far) this.#send(structuredClone(v), l); }
    start() { if (this.#on) return; this.#on = true; for (const [d, l] of this.#q.splice(0)) later(() => this.#got(d, l)); } close() { this.#to = this.#far = null; }
}
handlers(MessagePort.prototype, 'message messageerror');
{ const d = Object.getOwnPropertyDescriptor(MessagePort.prototype, 'onmessage'); both(MessagePort.prototype, 'onmessage', d.get, function (f) { d.set.call(this, f); this.start(); }); }
class MessageChannel { constructor() { this.port1 = Object.setPrototypeOf(new MessagePort(), MessagePort.prototype); this.port2 = new MessagePort(); tie(this.port1, this.port2); } }
class BroadcastChannel extends EventTarget { constructor(n) { super(); this.name = String(n); } postMessage() {} close() {} }
handlers(BroadcastChannel.prototype, 'message messageerror');
// ---- Other pages: the one around this, those inside it ----
// What they say to each other goes as a text, since each has scripts of its own.
const VIEWS = { Uint8Array, Int8Array, Uint8ClampedArray, Uint16Array, Int16Array, Uint32Array, Int32Array, Float32Array, Float64Array, BigInt64Array, BigUint64Array, DataView };
const lent = new Map(); // ports that lead to another page, by name
const pack = (value, list, to) => {
    const seen = new Map(), all = [], given = list.filter(p => p instanceof MessagePort), ports = given.map(p => {
        const name = $.me[0] + '.' + $.random(new Uint32Array(2)).join('.');
        lent.set(name, lend(p, (d, l) => $.post(to, pack(d, l || [], to), '*', name)));
        return name;
    });
    const put = x => {
        if (x === null || typeof x === 'boolean' || typeof x === 'string') return x;
        if (x === undefined) return ['u'];
        if (typeof x === 'number') return Number.isFinite(x) ? x : ['n', String(x)];
        if (typeof x === 'bigint') return ['b', String(x)];
        if (typeof x !== 'object' || $.bag(x)) throw oops('DataCloneError', 'this cannot be copied');
        if (seen.has(x)) return ['r', seen.get(x)];
        const i = all.length, bytes = () => $.latin(new Uint8Array(x.buffer, x.byteOffset, x.byteLength));
        seen.set(x, i); all.push(null);
        all[i] = given.includes(x) ? ['p', given.indexOf(x)] : x instanceof Date ? ['D', x.getTime()] : x instanceof RegExp ? ['X', x.source, x.flags] : x instanceof ArrayBuffer ? ['A', $.latin(new Uint8Array(x))]
            : ArrayBuffer.isView(x) ? ['V', x.constructor.name, bytes()] : x instanceof Blob ? ['B', x.type, $.latin(blobBytes(x))] : x instanceof ImageData ? ['I', x.width, x.height, $.latin(x.data)]
            : x instanceof Boolean || x instanceof Number || x instanceof String ? ['P', put(x.valueOf())] : x instanceof Map ? ['M', ...[...x].flat().map(put)] : x instanceof Set ? ['S', ...[...x].map(put)]
            : x instanceof Error ? ['E', x.name, x.message] : Array.isArray(x) ? ['L', ...Array.from(x, put)] : ['O', ...Object.keys(x).flatMap(k => [k, put(x[k])])];
        return ['r', i];
    };
    const v = put(value);
    return JSON.stringify([v, all, ports]);
};
const unpack = (text, from) => { // [value, ports]
    const [v, all, names] = JSON.parse(text), made = [], ports = names.map(name => { const p = new MessagePort(); lent.set(name, borrow(p, (d, l) => $.post(from, pack(d, l || [], from), '*', name))); return p; });
    const get = x => {
        if (!Array.isArray(x)) return x;
        const [k, a] = x;
        if (k === 'u') return undefined; if (k === 'n') return Number(a); if (k === 'b') return BigInt(a);
        if (a in made) return made[a];
        const [t, ...r] = all[a], keep = o => made[a] = o;
        switch (t) {
            case 'p': return keep(ports[r[0]]); case 'D': return keep(new Date(r[0] ?? NaN)); case 'X': return keep(new RegExp(r[0], r[1])); case 'A': return keep($.latin(r[0]).buffer);
            case 'V': return keep(new (VIEWS[r[0]] || Uint8Array)($.latin(r[1]).buffer)); case 'B': return keep(new Blob([$.latin(r[1])], { type: r[0] })); case 'I': return keep(new ImageData(new Uint8ClampedArray($.latin(r[2]).buffer), r[0], r[1]));
            case 'P': return keep(Object(get(r[0]))); case 'E': return keep(new ({ TypeError, RangeError, SyntaxError, ReferenceError, EvalError, URIError }[r[0]] || Error)(r[1]));
            case 'M': { const o = keep(new Map()); for (let i = 0; i < r.length; i += 2) o.set(get(r[i]), get(r[i + 1])); return o; }
            case 'S': { const o = keep(new Set()); for (const w of r) o.add(get(w)); return o; }
            case 'L': { const o = keep([]); for (const w of r) o.push(get(w)); return o; }
        }
        const o = keep({});
        for (let i = 0; i < r.length; i += 2) Object.defineProperty(o, r[i], { value: get(r[i + 1]), writable: true, enumerable: true, configurable: true });
        return o;
    };
    return [get(v), ports];
};
const windows = new Map(); // by number: what stands for the window of another page here
const windowOf = id => {
    if (id === $.me[0]) return G;
    if (windows.has(id)) return windows.get(id);
    const kin = () => $.kin(id), barred = k => { throw oops('SecurityError', `Permission denied to access property "${String(k)}" on cross-origin object`); };
    const go = (v, replace) => { const u = split(String(v), baseOf()); if (!u) throw oops('SyntaxError', 'this address is malformed'); $.goFar(id, join(u), !!replace); };
    const place = new Proxy({ replace: v => go(v, true) }, { get: (t, k) => k === 'replace' ? t.replace : typeof k === 'symbol' || k === 'then' ? undefined : barred(k), set: (_, k, v) => { if (k !== 'href') barred(k); go(v); return true; }, getPrototypeOf: () => null });
    const own = {
        postMessage(v, o, l) { const list = [...(Array.isArray(l) ? l : listOf(o))], to = typeof o === 'string' ? o : (o && o.targetOrigin) || '/'; let want = to; if (to !== '*' && to !== '/') { const u = split(to, null); if (!u) throw oops('SyntaxError', 'the target is malformed'); want = originOf(u); } $.post(id, pack(v, list, id), want, ''); },
        focus: nothing, blur: nothing, close: nothing
    };
    const w = new Proxy(own, {
        get(_, k) {
            if (k === 'window' || k === 'self' || k === 'frames') return w;
            if (k === 'location') return place;
            if (k in own && Object.hasOwn(own, k)) return own[k];
            if (typeof k === 'symbol' || k === 'then') return undefined;
            const n = kin();
            if (k === 'closed') return !n;
            if (k === 'opener') return null;
            if (!n) return k === 'length' ? 0 : k === 'parent' || k === 'top' ? null : undefined;
            if (k === 'parent') return windowOf(n[0]); if (k === 'top') return windowOf(n[1]); if (k === 'length') return n[3].length;
            if (/^\d+$/.test(k)) return k < n[3].length ? windowOf(n[3][k]) : undefined;
            for (const c of n[3]) { const q = $.kin(c); if (q && q[2] === k) return windowOf(c); }
            return barred(k);
        },
        set(_, k, v) { if (k !== 'location') barred(k); go(v); return true; }, has: (_, k) => k in own || ['window', 'self', 'frames', 'location', 'closed', 'length', 'parent', 'top', 'opener'].includes(k), getPrototypeOf: () => null, deleteProperty: (_, k) => barred(k), defineProperty: (_, k) => barred(k)
    });
    windows.set(id, w);
    return w;
};
const mailed = (from, origin, text, port) => {
    if (port) { const f = lent.get(port); if (f) f(...unpack(text, from)); return; }
    const [data, ports] = unpack(text, from);
    tell(G, 'message', { data, origin, source: windowOf(from), ports }, MessageEvent);
};
const structuredClone = v => {
    const seen = new Map(), copy = x => {
        if (typeof x === 'function' || typeof x === 'symbol') throw oops('DataCloneError', 'a function cannot be copied');
        if (x === null || typeof x !== 'object') return x;
        if (seen.has(x)) return seen.get(x);
        const keep = r => { seen.set(x, r); return r; };
        if (x instanceof Date) return keep(new Date(x.getTime()));
        if (x instanceof RegExp) return keep(new RegExp(x.source, x.flags));
        if (x instanceof ArrayBuffer) return keep(x.slice(0));
        if (ArrayBuffer.isView(x)) return keep(new x.constructor(x.buffer.slice(x.byteOffset, x.byteOffset + x.byteLength)));
        if (x instanceof Blob || x instanceof MessagePort || x instanceof ImageData) return keep(x);
        if (x instanceof Boolean || x instanceof Number || x instanceof String) return keep(Object(x.valueOf()));
        if ($.bag(x)) throw oops('DataCloneError', 'a node cannot be copied');
        if (x instanceof Map) { const r = keep(new Map()); for (const [k, w] of x) r.set(copy(k), copy(w)); return r; }
        if (x instanceof Set) { const r = keep(new Set()); for (const w of x) r.add(copy(w)); return r; }
        if (x instanceof Error) return keep(new ({ TypeError, RangeError, SyntaxError, ReferenceError, EvalError, URIError }[x.name] || Error)(x.message));
        const r = keep(Array.isArray(x) ? new Array(x.length) : {});
        for (const k of Object.keys(x)) r[k] = copy(x[k]);
        return r;
    };
    return copy(v);
};

// ---- Sound and video ----
class TimeRanges { #l; constructor(k, l) { if (k !== HOLDS) illegal(); this.#l = l; } get length() { return this.#l.length; } #at(i, k) { if (!this.#l[i]) throw oops('IndexSizeError', 'no such range'); return this.#l[i][k]; } start(i) { return this.#at(i, 0); } end(i) { return this.#at(i, 1); } }
// What the player does for an element; the numbers are those of `play` in dom.cpp.
const film = $.play, playing = new Map(), sources = new WeakMap(), rangesOf = (e, feed) => { const l = film(e, 21, feed), r = []; for (let i = 0; i < l.length; i += 2) r.push([l[i], l[i + 1]]); return new TimeRanges(HOLDS, r); };
const MEDIA_CODES = ['', 'MEDIA_ERR_ABORTED', 'MEDIA_ERR_NETWORK', 'MEDIA_ERR_DECODE', 'MEDIA_ERR_SRC_NOT_SUPPORTED'];
class MediaError { constructor(k, code, message) { if (k !== HOLDS) illegal(); this.code = code; this.message = message; } }
for (const o of [MediaError, MediaError.prototype]) hide(o, Object.fromEntries(MEDIA_CODES.map((n, i) => [n, i]).slice(1)));
const settle = (e, error) => { const l = bag(e).plays; if (!l) return; bag(e).plays = null; for (const [ok, no] of l) error ? no(error) : ok(); };
let detach;
function mediaChanged(e, anew) { // it has come, or has another source
    const b = bag(e);
    let src = e.getAttribute('src');
    if (b.source && !anew) return;
    if (src === null) for (const s of e.querySelectorAll('source')) { const t = s.type; if (s.getAttribute('src') && (!t || film(null, 0, t))) { src = s.getAttribute('src'); break; } }
    if (b.from) { const m = b.from; b.from = null; detach(m); }
    b.told = null;
    if (!src) { if (b.source) { b.source = ''; film(e, 2, ''); } else if (e.querySelector('source')) later(() => tell(e.querySelector('source') || e, 'error')); return; }
    const url = b.source = full(src);
    settle(e, oops('AbortError', 'another film was asked for'));
    film(e, 7, e.muted); film(e, 18, e.loop);
    later(() => { if (b.source === url) { tell(e, 'emptied'); tell(e, 'loadstart'); } });
    if (url.startsWith('blob:')) attach(e, blobs.get(url)); else if (url.startsWith('data:')) readLocal(url).then(r => film(e, 22, r.bytes), nothing); else film(e, 2, url);
}
function mediaTold(e, anew) { // from the browser: another src, or events to pass on
    if (!e) return fill(null); // the user wants the window back
    if (anew) return mediaChanged(e, true);
    for (const t of film(e, 17)) {
        if (t === 'playing') settle(e); else if (t === 'pause') settle(e, oops('AbortError', 'it was paused')); else if (t === 'error') settle(e, oops('NotSupportedError', film(e, 1)[7] || 'this cannot be played'));
        tell(e, t);
    }
}
const loud = e => { later(() => tell(e, 'volumechange')); };
element('Media', '', '@src preload ?autoplay ?controls ?defaultMuted:muted crossOrigin', {
    get loop() { return this.hasAttribute('loop'); }, set loop(v) { this.toggleAttribute('loop', !!v); film(this, 18, !!v); },
    get paused() { return film(this, 1)[1]; }, get ended() { return film(this, 1)[2]; }, get seeking() { return film(this, 1)[3]; }, get duration() { return film(this, 1)[4]; }, get readyState() { return film(this, 1)[0]; },
    get networkState() { const s = film(this, 1); return !bag(this).source ? 0 : s[6] === 4 ? 3 : s[15] ? 2 : 1; }, get error() { const s = film(this, 1); return s[6] ? once(this, 'told', () => new MediaError(HOLDS, s[6], s[7])) : null; }, get currentSrc() { return bag(this).source || ''; },
    get currentTime() { return film(this, 1)[5]; }, set currentTime(v) { v = +v; if (!isFinite(v)) throw new TypeError('a time was expected'); film(this, 5, v); }, fastSeek(v) { this.currentTime = v; },
    get volume() { return film(this, 1)[10]; }, set volume(v) { v = +v; if (!(v >= 0 && v <= 1)) throw oops('IndexSizeError', 'the volume lies between 0 and 1'); if (v !== this.volume) { film(this, 6, v); loud(this); } }, get muted() { return bag(this).muted ?? this.hasAttribute('muted'); }, set muted(v) { v = !!v; if (v === this.muted) return; bag(this).muted = v; film(this, 7, v); loud(this); },
    get playbackRate() { return film(this, 1)[12]; }, set playbackRate(v) { v = +v; if (v !== this.playbackRate) { film(this, 8, v); later(() => tell(this, 'ratechange')); } }, get defaultPlaybackRate() { return 1; }, set defaultPlaybackRate(v) {},
    get buffered() { return rangesOf(this, -1); }, get seekable() { const d = this.duration; return new TimeRanges(HOLDS, d > 0 ? [[0, d === Infinity ? Number.MAX_SAFE_INTEGER / 1e6 : d]] : []); }, get played() { const t = this.currentTime; return new TimeRanges(HOLDS, t > 0 ? [[0, t]] : []); },
    get textTracks() { return once(this, 'tracks', () => Object.assign(new EventTarget(), { length: 0, getTrackById: () => null })); }, get audioTracks() { return undefined; }, get videoTracks() { return undefined; },
    get srcObject() { return bag(this).object || null; }, set srcObject(v) { bag(this).object = v; if (v instanceof MediaSource || v instanceof Blob) { bag(this).source = 'blob:'; attach(this, v); } },
    load() { mediaChanged(this, true); }, pause() { film(this, 4); },
    play() {
        if (!bag(this).source) mediaChanged(this);
        const s = film(this, 1);
        if (s[6]) return Promise.reject(oops('NotSupportedError', s[7]));
        if (!film(this, 3)) return Promise.reject(oops('NotAllowedError', 'sound starts only after the user did something on this page'));
        if (!s[1] && s[0] >= 3) return Promise.resolve();
        return new Promise((ok, no) => { (bag(this).plays ||= []).push([ok, no]); });
    },
    canPlayType(t) { t = String(t); return !film(null, 0, t) ? '' : /codecs/i.test(t) ? 'probably' : 'maybe'; }, addTextTrack(kind = 'subtitles', label = '', language = '') { return Object.assign(new EventTarget(), { kind, label, language, id: '', mode: 'disabled', cues: [], activeCues: [], addCue: nothing, removeCue: nothing }); }, setMediaKeys() { return Promise.resolve(); }, get mediaKeys() { return null; }, setSinkId() { return refuse(); }, captureStream() { throw oops('NotSupportedError', 'not available'); }
});
for (const o of [H.HTMLMediaElement, H.HTMLMediaElement.prototype]) hide(o, { HAVE_NOTHING: 0, HAVE_METADATA: 1, HAVE_CURRENT_DATA: 2, HAVE_FUTURE_DATA: 3, HAVE_ENOUGH_DATA: 4, NETWORK_EMPTY: 0, NETWORK_IDLE: 1, NETWORK_LOADING: 2, NETWORK_NO_SOURCE: 3 });
hide(H.HTMLMediaElement.prototype, { preservesPitch: true });
element('Video', 'video', '#width #height @poster ?playsInline ?disablePictureInPicture', { get videoWidth() { return film(this, 1)[8]; }, get videoHeight() { return film(this, 1)[9]; }, getVideoPlaybackQuality() { const s = film(this, 1); return { totalVideoFrames: s[13] + s[14], droppedVideoFrames: s[14], corruptedVideoFrames: 0, creationTime: G.performance.now() }; },
    requestVideoFrameCallback(f) { return G.requestAnimationFrame(now => { const s = film(this, 1); f(now, { presentationTime: now, expectedDisplayTime: now, width: s[8], height: s[9], mediaTime: s[5], presentedFrames: s[13] }); }); }, cancelVideoFrameCallback(i) { G.cancelAnimationFrame(i); }, requestPictureInPicture() { return refuse('NotSupportedError'); } }, H.HTMLMediaElement);
element('Audio', 'audio', '', null, H.HTMLMediaElement);

// Films that scripts bring piece by piece.
let openIt, closeIt, ownerOf, gone;
class SourceBufferList extends EventTarget { constructor(k) { super(); if (k !== HOLDS) illegal(); } length = 0; [Symbol.iterator]() { return Array.prototype[Symbol.iterator].call(this); } }
handlers(SourceBufferList.prototype, 'addsourcebuffer removesourcebuffer');
const setList = (l, now) => { for (let i = 0; i < l.length; i++) delete l[i]; now.forEach((b, i) => { l[i] = b; }); l.length = now.length; };
class SourceBuffer extends EventTarget {
    #ms; #feed; #e; #mode = 'segments'; #offset = 0; #from = 0; #to = Infinity; #updating = false; #run = 0;
    constructor(k, ms, e, feed) { super(); if (k !== HOLDS) illegal(); this.#ms = ms; this.#e = e; this.#feed = feed; this.audioTracks = []; this.videoTracks = []; this.textTracks = []; }
    static { gone = b => { b.#ms = null; b.#run++; b.#updating = false; }; }
    #set() { film(this.#e, 13, this.#feed, this.#offset, this.#from, this.#to, this.#mode === 'sequence'); }
    #free() { if (!this.#ms) throw oops('InvalidStateError', 'this buffer was removed'); if (this.#updating) throw oops('InvalidStateError', 'the buffer is still at work'); }
    #work(f) { this.#updating = true; const run = ++this.#run; later(() => { if (run !== this.#run) return; tell(this, 'updatestart'); f(); this.#updating = false; tell(this, 'update'); tell(this, 'updateend'); }); }
    get updating() { return this.#updating; } get mode() { return this.#mode; } set mode(v) { this.#free(); if (v === 'segments' || v === 'sequence') { this.#mode = v; this.#set(); } }
    get buffered() { if (!this.#ms) throw oops('InvalidStateError', 'this buffer was removed'); return rangesOf(this.#e, this.#feed); }
    get timestampOffset() { return this.#offset; } set timestampOffset(v) { this.#free(); this.#offset = +v; this.#set(); }
    get appendWindowStart() { return this.#from; } set appendWindowStart(v) { this.#free(); this.#from = +v; this.#set(); } get appendWindowEnd() { return this.#to; } set appendWindowEnd(v) { this.#free(); this.#to = +v; this.#set(); }
    appendBuffer(v) {
        this.#free();
        const b = bytesOf(v);
        if (!b) throw new TypeError('bytes were expected');
        openIt(this.#ms);
        const r = film(this.#e, 10, this.#feed, b);
        if (r === 2) throw oops('QuotaExceededError', 'the buffer is full');
        if (!r) return this.#work(nothing);
        this.#updating = true;
        later(() => { this.#updating = false; tell(this, 'error'); tell(this, 'updateend'); });
    }
    appendBufferAsync(v) { this.appendBuffer(v); return new Promise(ok => this.addEventListener('updateend', () => ok(), { once: true })); }
    remove(a, b) { this.#free(); if (!(a >= 0) || !(b > a)) throw new TypeError('a stretch of time was expected'); openIt(this.#ms); this.#work(() => film(this.#e, 11, this.#feed, a, b)); }
    abort() { if (!this.#ms) throw oops('InvalidStateError', 'this buffer was removed'); if (this.#updating) { this.#run++; this.#updating = false; later(() => { tell(this, 'abort'); tell(this, 'updateend'); }); } film(this.#e, 12, this.#feed); this.#from = 0; this.#to = Infinity; this.#set(); }
    changeType(t) { this.#free(); if (!film(null, 0, String(t))) throw oops('NotSupportedError', 'this kind of film cannot be played'); film(this.#e, 12, this.#feed); }
}
handlers(SourceBuffer.prototype, 'updatestart update updateend error abort');
class MediaSource extends EventTarget {
    #state = 'closed'; #e = null; #all = []; sourceBuffers = new SourceBufferList(HOLDS); activeSourceBuffers = new SourceBufferList(HOLDS);
    static {
        openIt = m => { if (m.#state === 'ended') { m.#state = 'open'; film(m.#e, 20, false); later(() => tell(m, 'sourceopen')); } };
        ownerOf = (m, e) => { if (m.#e) return false; m.#e = e; later(() => { if (m.#e === e) { m.#state = 'open'; tell(m, 'sourceopen'); } }); return true; };
        closeIt = m => { if (!m.#e) return; m.#e = null; m.#state = 'closed'; for (const b of m.#all.splice(0)) gone(b); m.#lists(); later(() => tell(m, 'sourceclose')); };
    }
    static isTypeSupported(t) { return /codecs/i.test(t) && film(null, 0, String(t)); } static canConstructInDedicatedWorker = false;
    #lists() { setList(this.sourceBuffers, this.#all); setList(this.activeSourceBuffers, this.#all); }
    #open() { if (this.#state !== 'open') throw oops('InvalidStateError', 'the source is not open'); if (this.#all.some(b => b.updating)) throw oops('InvalidStateError', 'a buffer is still at work'); }
    get readyState() { return this.#state; } get duration() { return this.#e ? film(this.#e, 1)[4] : NaN; } set duration(v) { v = +v; if (!(v >= 0)) throw new TypeError('a length was expected'); this.#open(); film(this.#e, 19, v); }
    addSourceBuffer(t) {
        if (!t) throw new TypeError('a type was expected');
        if (!MediaSource.isTypeSupported(t)) throw oops('NotSupportedError', 'this kind of film cannot be played');
        if (this.#state !== 'open') throw oops('InvalidStateError', 'the source is not open');
        const feed = film(this.#e, 9);
        if (feed < 0) throw oops('QuotaExceededError', 'too many buffers');
        const b = new SourceBuffer(HOLDS, this, this.#e, feed);
        this.#all.push(b); this.#lists();
        later(() => tell(this.sourceBuffers, 'addsourcebuffer'));
        return b;
    }
    removeSourceBuffer(b) { const i = this.#all.indexOf(b); if (i < 0) throw oops('NotFoundError', 'this buffer belongs to another source'); film(this.#e, 11, i, 0, Infinity); this.#all.splice(i, 1); gone(b); this.#lists(); later(() => tell(this.sourceBuffers, 'removesourcebuffer')); }
    endOfStream(why) { this.#open(); this.#state = 'ended'; if (!why) film(this.#e, 20, true); later(() => tell(this, 'sourceended')); } setLiveSeekableRange() {} clearLiveSeekableRange() {}
}
handlers(MediaSource.prototype, 'sourceopen sourceended sourceclose');
detach = m => closeIt(m);
function attach(e, what) {
    const b = bag(e);
    if (what instanceof Blob) { film(e, 22, blobBytes(what)); return; }
    film(e, 2, null);
    if (what instanceof MediaSource && ownerOf(what, e)) b.from = what; else later(() => tell(e, 'error'));
}

// ---- What is kept: only in memory, only for this site, gone with the window ----
class Storage {
    constructor(k) { if (k !== HOLDS) illegal(); }
    getItem(k) { return $.store(bag(this).add, String(k)); } setItem(k, v) { if (!$.store(bag(this).add + 1, String(k), String(v))) throw oops('QuotaExceededError', 'there is no more room'); } removeItem(k) { $.store(bag(this).add + 2, String(k)); } clear() { $.store(bag(this).add + 3, ''); } key(i) { return $.store(bag(this).add + 4, '', i >>> 0); }
    get length() { let n = 0; while (this.key(n) !== null) n++; return n; }
}
tag(Storage, 'Storage');
const storage = add => {
    const s = new Storage(HOLDS), names = () => { const l = []; for (let i = 0, k; (k = s.key(i)) !== null; i++) l.push(k); return l; };
    bag(s).add = add;
    const p = new Proxy(s, {
        get: (t, k) => typeof k !== 'string' || k in t ? Reflect.get(t, k) : t.getItem(k) ?? undefined, set: (t, k, v) => { t.setItem(k, v); return true; }, has: (t, k) => k in t || t.getItem(k) !== null, deleteProperty: (t, k) => { t.removeItem(k); return true; },
        ownKeys: names, getOwnPropertyDescriptor: (t, k) => { const v = typeof k === 'string' ? t.getItem(k) : null; return v === null ? undefined : { value: v, writable: true, enumerable: true, configurable: true }; }
    });
    bag(p).add = add;
    return p;
};
const localStorage = storage(0), sessionStorage = storage(8);

// ---- Where the page is ----
let states = [{ state: null, url: join(here) }], at = 0;
const moved = () => $.go(4, join(here), at | (states.length - 1) << 16);
const toHash = () => {
    let id = here.hash || '';
    try { id = decodeURIComponent(id); } catch {}
    const e = id ? document.getElementById(id) || document.querySelector('a[name="' + CSS.escape(id) + '"]') : null;
    if (e) e.scrollIntoView(); else if (!id || id === 'top') $.scroll(0, 0);
};
const pushAt = (e, replace) => { if (replace) states[at] = e; else { states.length = at + 1; states.push(e); at++; if (states.length > 200) { states.shift(); at--; } } moved(); };
function jump(u, replace) { // to another part of this page
    const oldURL = join(here), newURL = join(u);
    here = u;
    pushAt({ state: null, url: newURL }, replace);
    toHash();
    if (oldURL !== newURL) later(() => { tell(G, 'popstate', { state: null }, PopStateEvent); tell(G, 'hashchange', { oldURL, newURL }, HashChangeEvent); });
}
const noHash = u => join({ ...u, hash: null });
const goTo = (v, replace) => {
    const u = split(v, baseOf());
    if (!u) throw oops('SyntaxError', 'this address is malformed');
    if (u.protocol === 'javascript:') attempt(() => (0, eval)(decodeURIComponent(u.path + (u.query !== null ? '?' + u.query : ''))));
    else if (u.hash !== null && noHash(u) === noHash(here)) jump(u, replace || join(u) === join(here)); else $.go(replace ? 1 : 0, join(u));
};
function back(by, url) { // from the window: a step in the history, or a link to a part of the page
    if (url !== undefined) { if (/^javascript:/i.test(url)) goTo(url); else { const u = split(url, here); if (u) jump(u, join(u) === join(here)); } return true; }
    if (!by || at + by < 0 || at + by >= states.length) return false;
    const old = here;
    at += by; here = split(states[at].url, null) || here;
    moved();
    tell(G, 'popstate', { state: states[at].state }, PopStateEvent);
    if (old.hash !== here.hash) { toHash(); tell(G, 'hashchange', { oldURL: join(old), newURL: join(here) }, HashChangeEvent); }
    return true;
}
class Location { constructor(k) { if (k !== HOLDS) illegal(); } }
tag(Location, 'Location');
const location = new Location(HOLDS);
for (const k of ['href', 'protocol', 'host', 'hostname', 'port', 'pathname', 'search', 'hash', 'origin']) Object.defineProperty(location, k, { enumerable: true, get: () => new URL(join(here))[k], set: k === 'origin' ? undefined : k === 'href' ? v => goTo(v) : v => { const u = new URL(join(here)); u[k] = v; goTo(k === 'hash' && !u.hash ? u.href.replace(/#$/, '') + '#' : u.href); } });
hide(location, { assign(v) { goTo(v); }, replace(v) { goTo(v, true); }, reload() { $.go(2, ''); }, toString() { return join(here); }, ancestorOrigins: [] });
class History {
    constructor(k) { if (k !== HOLDS) illegal(); } get length() { return states.length; } get state() { return states[at].state; } get scrollRestoration() { return bag(this).how || 'auto'; } set scrollRestoration(v) { bag(this).how = v; }
    #set(s, url, replace) { let u = here; if (url != null) { u = split(url, baseOf()); if (!u || originOf(u) !== originOf(here)) throw oops('SecurityError', 'this address belongs to another site'); } const e = { state: structuredClone(s), url: join(u) }; here = u; pushAt(e, replace); }
    pushState(s, _, u) { this.#set(s, u, false); } replaceState(s, _, u) { this.#set(s, u, true); } go(n = 0) { n |= 0; if (!n) $.go(2, ''); else later(() => { if (!back(n)) $.go(3, '', n); }); } back() { this.go(-1); } forward() { this.go(1); }
}
tag(History, 'History');

// ---- The same for every user ----
const AGENT = 'Mozilla/5.0 (Windows NT 10.0; rv:140.0) Gecko/20100101 Firefox/140.0';
const refuse = (n = 'NotAllowedError') => Promise.reject(oops(n, 'this is not available'));
class Navigator { constructor(k) { if (k !== HOLDS) illegal(); } } class Screen { constructor(k) { if (k !== HOLDS) illegal(); } } class Performance extends EventTarget {} class MediaQueryList extends EventTarget {} class Crypto { constructor(k) { if (k !== HOLDS) illegal(); } } class SubtleCrypto { constructor(k) { if (k !== HOLDS) illegal(); } }
const LANGS = Object.freeze(['en-US', 'en']), PLUGINS = Object.assign([], { item: () => null, namedItem: () => null, refresh: nothing });
const PARTS = { // one of each: pages compare them
    plugins: PLUGINS, mimeTypes: PLUGINS, languages: LANGS, clipboard: { writeText: () => Promise.resolve(), readText: () => refuse(), write: () => Promise.resolve(), read: () => refuse() },
    permissions: { query: q => Promise.resolve(Object.assign(new EventTarget(), { state: 'denied', name: q && q.name, onchange: null })) }, locks: { request: async (n, o, f) => (f || o)({ name: n, mode: 'exclusive' }), query: async () => ({ held: [], pending: [] }) },
    storage: { estimate: async () => ({ quota: 10737418240, usage: 0 }), persist: async () => false, persisted: async () => false }, mediaSession: { metadata: null, playbackState: 'none', setActionHandler: nothing, setPositionState: nothing },
    userActivation: { hasBeenActive: true, isActive: true }, mediaCapabilities: { decodingInfo: async c => { const v = c && c.video, a = c && c.audio, supported = !!(v || a) && !c.keySystemConfiguration && (!v || (film(null, 0, v.contentType) && v.width * v.height <= 2100000)) && (!a || film(null, 0, a.contentType)); return { supported, smooth: supported, powerEfficient: false }; } },
    userAgent: AGENT, appVersion: '5.0 (Windows)', appName: 'Netscape', appCodeName: 'Mozilla', product: 'Gecko', productSub: '20100101', vendor: '', vendorSub: '', platform: 'Win32', oscpu: 'Windows NT 10.0; Win64; x64', language: 'en-US', onLine: true, cookieEnabled: true, hardwareConcurrency: 2, maxTouchPoints: 0, doNotTrack: 'unspecified', globalPrivacyControl: true, webdriver: false, pdfViewerEnabled: true, buildID: '20181001000000'
};
for (const k in PARTS) both(Navigator.prototype, k, () => PARTS[k]);
hide(Navigator.prototype, { javaEnabled() { return false; }, sendBeacon() { return true; }, vibrate() { return false; }, registerProtocolHandler() {}, share() { return refuse(); }, canShare() { return false; }, taintEnabled() { return false; } }); // what sendBeacon is asked to report stays here
tag(Navigator, 'Navigator'); tag(Screen, 'Screen'); tag(Crypto, 'Crypto'); tag(Performance, 'Performance');
const ORIENTATION = Object.assign(new EventTarget(), { type: 'landscape-primary', angle: 0, onchange: null, lock: () => refuse('NotSupportedError'), unlock: nothing });
getters(Screen.prototype, { width: () => $.view()[2], height: () => $.view()[3], availWidth: () => $.view()[2], availHeight: () => $.view()[3], availLeft: () => 0, availTop: () => 0, left: () => 0, top: () => 0, colorDepth: () => 24, pixelDepth: () => 24, orientation: () => ORIENTATION });
const marks = [], begunAt = Date.now();
const mark = (name, entryType, startTime, duration, detail = null) => { const e = { name, entryType, startTime, duration, detail, toJSON() { return { ...this }; } }; marks.push(e); if (marks.length > 500) marks.shift(); return e; };
const timeOf = x => typeof x === 'string' ? (marks.findLast(m => m.name === x) || { startTime: 0 }).startTime : typeof x === 'number' ? x : undefined;
const TIMING = Object.fromEntries('navigationStart fetchStart domainLookupStart domainLookupEnd connectStart connectEnd requestStart responseStart responseEnd domLoading domInteractive domContentLoadedEventStart domContentLoadedEventEnd domComplete loadEventStart loadEventEnd'.split(' ').map(k => [k, begunAt]).concat('unloadEventStart unloadEventEnd redirectStart redirectEnd secureConnectionStart'.split(' ').map(k => [k, 0])));
hide(Performance.prototype, {
    now() { return clock(); }, mark(n, o) { return mark(String(n), 'mark', (o && o.startTime) ?? clock(), 0, o && o.detail); },
    measure(n, a, b) { const o = a && typeof a === 'object' ? a : { start: a, end: b }, s = timeOf(o.start) ?? 0; return mark(String(n), 'measure', s, (timeOf(o.end) ?? clock()) - s, o.detail); }, clearMarks() {}, clearMeasures() {}, clearResourceTimings() {}, setResourceTimingBufferSize() {}, toJSON() { return {}; },
    getEntries() { return marks.slice(); }, getEntriesByName(n) { return marks.filter(m => m.name === n); }, getEntriesByType(t) { return t === 'navigation' ? [{ name: join(here), entryType: 'navigation', type: 'navigate', startTime: 0, duration: 0, responseStart: 0, domInteractive: 0, domContentLoadedEventEnd: 0, loadEventEnd: 0, activationStart: 0, redirectCount: 0, transferSize: 0, toJSON() { return {}; } }] : marks.filter(m => m.entryType === t); }
});
getters(Performance.prototype, { timeOrigin: () => begunAt, timing: () => TIMING, navigation: () => ({ type: 0, redirectCount: 0 }), eventCounts: () => new Map() });
hide(SubtleCrypto.prototype, { async digest(a, b) { const n = String((a && a.name) || a).toUpperCase(), r = $.digest(n, bytesOf(b)); if (!r) throw oops('NotSupportedError', n + ' is not supported'); return r.buffer; } });
for (const k of ['encrypt', 'decrypt', 'sign', 'verify', 'generateKey', 'importKey', 'exportKey', 'deriveBits', 'deriveKey', 'wrapKey', 'unwrapKey']) hide(SubtleCrypto.prototype, { [k]: () => refuse('NotSupportedError') });
const subtle = new SubtleCrypto(HOLDS);
getters(Crypto.prototype, { subtle: () => subtle });
hide(Crypto.prototype, {
    getRandomValues(a) { if (!ArrayBuffer.isView(a)) throw new TypeError('an array of whole numbers was expected'); if (a.byteLength > 65536) throw oops('QuotaExceededError', 'too much at once'); $.random(a); return a; },
    randomUUID() { const b = $.random(new Uint8Array(16)); b[6] = (b[6] & 15) | 64; b[8] = (b[8] & 63) | 128; let t = ''; for (let i = 0; i < 16; i++) t += (i === 4 || i === 6 || i === 8 || i === 10 ? '-' : '') + (b[i] < 16 ? '0' : '') + b[i].toString(16); return t; }
});
const crypto = new Crypto(HOLDS), navigator = new Navigator(HOLDS), performance = new Performance(), screen = new Screen(HOLDS);
const queries = new Set();
const matchMedia = q => {
    q = String(q);
    const m = new MediaQueryList();
    let was = $.media(q);
    bag(m).q = q;
    queries.add(() => { const is = $.media(q); if (is !== was) { was = is; tell(m, 'change', { matches: is, media: q }, KINDS.MediaQueryListEvent); } });
    return m;
};
getters(MediaQueryList.prototype, { matches() { return $.media(bag(this).q); }, media() { return bag(this).q; } });
hide(MediaQueryList.prototype, { addListener(f) { this.addEventListener('change', f); }, removeListener(f) { this.removeEventListener('change', f); } });
handlers(MediaQueryList.prototype, 'change');
const known = p => isProp.has(p) || p.startsWith('--');
const CSS = {
    escape: t => String(t).replace(/^-?\d|^-$|[\0-,.\/:-@\[-^`{-\x7F]/g, c => /\d/.test(c) ? (c.length > 1 ? '-' : '') + '\\3' + c.at(-1) + ' ' : c < ' ' || c === '\x7F' ? '\\' + c.charCodeAt(0).toString(16) + ' ' : '\\' + c),
    supports: (p, v) => v !== undefined ? known(String(p)) : !/selector\(/.test(p) && [...String(p).matchAll(/\(\s*([a-z-]+)\s*:/g)].every(m => known(m[1])), px: v => ({ value: v, unit: 'px' }), registerProperty: nothing
};

// ---- The window ----
class Window extends EventTarget { constructor() { super(); illegal(); } }
tag(Window, 'Window');
Object.setPrototypeOf(G, Window.prototype);
handlers(G, EVENTS + ' afterprint beforeprint beforeunload hashchange languagechange message messageerror offline online pagehide pageshow popstate rejectionhandled storage unhandledrejection unload orientationchange');
const con = {};
for (const [k, c] of Object.entries({ log: 'l', info: 'l', debug: 'd', warn: 'w', error: 'e', trace: 'd', dir: 'l', table: 'l', group: 'l', groupCollapsed: 'l' })) con[k] = { [k](...a) {
    if (typeof a[0] === 'string' && a[0].includes('%')) { let i = 1; const t = a[0].replace(/%[sdifoOc%]/g, m => m === '%%' ? '%' : i >= a.length ? m : m === '%c' ? (i++, '') : $.show(a[i++])); a.splice(0, i, t); }
    say(c, a);
} }[k];
Object.assign(con, { groupEnd: nothing, time: nothing, timeEnd: nothing, timeLog: nothing, timeStamp: nothing, count: nothing, countReset: nothing, clear: nothing, profile: nothing, profileEnd: nothing, assert(ok, ...a) { if (!ok) say('e', ['Assertion failed', ...a]); } });
Object.defineProperty(con, Symbol.toStringTag, { value: 'console', configurable: true });
Object.defineProperty(G, 'window', { value: G, enumerable: true });
Object.defineProperty(G, 'top', { value: windowOf($.me[2]), enumerable: true });
Object.defineProperty(G, 'document', { value: document, enumerable: true });
Object.defineProperty(G, 'location', { get: () => location, set: v => goTo(v), enumerable: true });
const replaceable = names => { for (const k in names) both(G, k, names[k], v => { Object.defineProperty(G, k, { value: v, writable: true, enumerable: true, configurable: true }); }); };
const VIEW = new EventTarget();
getters(VIEW, { width: () => $.view()[2], height: () => $.view()[3], scale: () => 1, offsetLeft: () => 0, offsetTop: () => 0, pageLeft: () => $.view()[0], pageTop: () => $.view()[1] });
replaceable({ self: () => G, frames: () => G, parent: () => windowOf($.me[1]), screenX: () => 0, screenY: () => 0, screenLeft: () => 0, screenTop: () => 0, innerWidth: () => $.view()[2], innerHeight: () => $.view()[3], outerWidth: () => $.view()[2], outerHeight: () => $.view()[3], devicePixelRatio: () => 1, scrollX: () => $.view()[0], scrollY: () => $.view()[1], pageXOffset: () => $.view()[0], pageYOffset: () => $.view()[1], length: () => document.querySelectorAll('iframe').length, closed: () => false, isSecureContext: () => here.protocol === 'https:' || here.host.endsWith('.onion'), origin: () => originOf(here), crossOriginIsolated: () => false, event: () => undefined, visualViewport: () => VIEW, frameElement: () => null });
const bar = { visible: true };
Object.assign(G, { name: $.me[3], status: '', opener: null, external: {}, history: new History(HOLDS), navigator, screen, performance, crypto, localStorage, sessionStorage, customElements, console: con, clientInformation: navigator, locationbar: bar, menubar: bar, personalbar: bar, scrollbars: bar, statusbar: bar, toolbar: bar });
const maker = (name, tagName, f) => { const c = { [name]: function (...a) { const e = $.element(tagName); f(e, ...a); return e; } }[name]; c.prototype = H['HTML' + name + 'Element'].prototype; return c; };
const scroller = add => (x, y) => { const v = $.view(), o = x && typeof x === 'object' ? x : { left: x, top: y }, base = add ? v : [0, 0]; $.scroll(o.left == null ? v[0] : base[0] + +o.left, o.top == null ? v[1] : base[1] + +o.top); };
const SVGS = {};
for (const n of ['SVGGraphicsElement', 'SVGSVGElement', 'SVGPathElement', 'SVGGElement', 'SVGTextElement', 'SVGUseElement', 'SVGCircleElement', 'SVGRectElement', 'SVGLineElement', 'SVGImageElement']) SVGS[n] = { [n]: class extends SVGElement {} }[n];
class SVGAnimatedString {} class SVGAnimatedLength {}
class Path2D {} for (const k of ['addPath', 'moveTo', 'lineTo', 'closePath', 'arc', 'arcTo', 'rect', 'roundRect', 'ellipse', 'bezierCurveTo', 'quadraticCurveTo']) hide(Path2D.prototype, { [k]: nothing });
hide(G, {
    ...KINDS, ...H, ...SVGS, SVGAnimatedString, SVGAnimatedLength, DOMException, EventTarget, Window, Node, Element, CharacterData, Text, CDATASection, ProcessingInstruction, DocumentType, Comment, DocumentFragment, ShadowRoot, Document, HTMLDocument, XMLDocument, Attr, NamedNodeMap, NodeList, HTMLCollection, HTMLOptionsCollection: HTMLCollection, HTMLFormControlsCollection: HTMLCollection, RadioNodeList: NodeList, DOMTokenList, CSSStyleDeclaration, CSSStyleSheet, StyleSheet: CSSStyleSheet, CSSRule, CSSStyleRule: CSSRule,
    DOMRect, DOMRectReadOnly, DOMMatrix, DOMMatrixReadOnly: DOMMatrix, URL, webkitURL: URL, URLSearchParams, Blob, File, FileReader, FileList: class FileList {}, FormData, Headers, Request, Response, fetch, XMLHttpRequest, XMLHttpRequestUpload: XMLHttpRequestEventTarget, XMLHttpRequestEventTarget, AbortController, AbortSignal, ReadableStream, WritableStream, TransformStream, TextDecoderStream, TextEncoderStream, TextEncoder, TextDecoder, atob, btoa, structuredClone, WebSocket, EventSource, Worker, MessageChannel, MessagePort, BroadcastChannel,
    MutationObserver, WebKitMutationObserver: MutationObserver, MutationRecord: class MutationRecord {}, IntersectionObserver, IntersectionObserverEntry: class IntersectionObserverEntry { get isIntersecting() { return false; } get intersectionRatio() { return 0; } }, ResizeObserver, ResizeObserverEntry: class ResizeObserverEntry {}, PerformanceObserver, Performance, PerformanceEntry: class PerformanceEntry {}, DOMParser, XMLSerializer, TreeWalker, NodeIterator: TreeWalker, NodeFilter, Range, StaticRange: Range, Selection, Storage, Location, History, Navigator, Screen, MediaQueryList, matchMedia, Crypto, SubtleCrypto, CryptoKey: class CryptoKey {}, CustomElementRegistry, CSS,
    Animation, KeyframeEffect, CanvasRenderingContext2D, ImageData, OffscreenCanvas, Path2D, TimeRanges, MediaSource, SourceBuffer, SourceBufferList, MediaError, FontFace: class FontFace { constructor(f) { this.family = f; this.status = 'loaded'; this.loaded = Promise.resolve(this); } load() { return this.loaded; } },
    Image: maker('Image', 'img', (e, w, h) => { if (w !== undefined) e.width = w; if (h !== undefined) e.height = h; }), Audio: maker('Audio', 'audio', (e, s) => { if (s !== undefined) e.src = s; }), Option: maker('Option', 'option', (e, t = '', v, d, s) => { e.textContent = t; if (v !== undefined) e.value = v; if (d) e.setAttribute('selected', ''); if (s) e.selected = true; }),
    getComputedStyle(e) { if (!$.bag(e) || e.nodeType !== 1) throw new TypeError('an element was expected'); return styleOf(e, n => $.computed(e, n)); }, getSelection: () => selection, scrollTo: scroller(false), scroll: scroller(false), scrollBy: scroller(true),
    alert(t = '') { $.log('a', String(t)); }, confirm(t = '') { $.log('a', String(t)); return true; }, prompt(t = '', v = null) { $.log('a', String(t)); return v; }, print() {}, focus() {}, blur() {}, stop() {}, close() {}, moveTo() {}, moveBy() {}, resizeTo() {}, resizeBy() {}, find() { return false; }, open(u) { if (u) $.go(5, full(u)); return null; }, createImageBitmap() { return refuse('InvalidStateError'); },
    postMessage(v, o, l) { const data = structuredClone(v), ports = [...(Array.isArray(l) ? l : listOf(o))].filter(p => p instanceof MessagePort), to = typeof o === 'string' ? o : (o && o.targetOrigin) || '/'; if (to === '*' || to === '/' || originOf(split(to, null) || here) === originOf(here)) later(() => tell(G, 'message', { data, origin: originOf(here), source: G, ports }, MessageEvent)); }
});
// Names that pages compare with, or that are only made by the browser.
for (const n of 'AbstractRange AnimationTimeline AnimationEffect BarProp CSSAnimation CSSTransition CanvasGradient CanvasPattern DOMImplementation DOMQuad DOMRectList DOMStringList DOMStringMap DataTransferItem DataTransferItemList DocumentTimeline ElementInternals FontFaceSet HTMLAllCollection HTMLDataListElement HTMLFrameElement HTMLFrameSetElement HTMLMarqueeElement HTMLParamElement HTMLDirectoryElement ImageBitmap MathMLElement MimeType MimeTypeArray PerformanceEventTiming PerformanceMark PerformanceMeasure PerformanceNavigation PerformanceNavigationTiming PerformanceObserverEntryList PerformancePaintTiming PerformanceResourceTiming PerformanceServerTiming PerformanceTiming PermissionStatus Permissions Plugin PluginArray ReadableStreamDefaultReader ReadableStreamDefaultController ReadableByteStreamController WritableStreamDefaultWriter WritableStreamDefaultController ResizeObserverSize SVGPoint SVGMatrix SVGTransform SVGNumber SVGLength SVGAngle SVGAnimatedTransformList SVGAnimatedNumber SVGAnimatedRect SVGAnimatedEnumeration SVGAnimatedBoolean SVGAnimatedInteger SVGTextContentElement SVGTSpanElement SVGEllipseElement SVGPolygonElement SVGPolylineElement SVGDefsElement SVGSymbolElement SVGStopElement SVGLinearGradientElement SVGRadialGradientElement SVGClipPathElement SVGMaskElement SVGForeignObjectElement ScreenOrientation StyleSheetList MediaList CSSRuleList CSSGroupingRule CSSConditionRule CSSMediaRule CSSSupportsRule CSSKeyframesRule CSSKeyframeRule CSSFontFaceRule CSSImportRule CSSLayerBlockRule TextMetrics Touch TouchList ValidityState VisualViewport XPathResult XPathExpression StorageManager LockManager Lock UserActivation Clipboard'.split(' ')) if (!(n in G)) hide(G, { [n]: { [n]: class { constructor() { illegal(); } } }[n] });
Object.setPrototypeOf(IMPLEMENTATION, G.DOMImplementation.prototype); Object.setPrototypeOf(FONTS, G.FontFaceSet.prototype);
class DOMPoint { constructor(x = 0, y = 0, z = 0, w = 1) { Object.assign(this, { x, y, z, w }); } matrixTransform() { return this; } toJSON() { return { ...this }; } static fromPoint(p = {}) { return new DOMPoint(p.x, p.y, p.z, p.w); } }
class DataTransfer {
    #d = new Map(); dropEffect = 'none'; effectAllowed = 'none'; files = [];
    get types() { return [...this.#d.keys()]; } get items() { return this.types.map(type => ({ kind: 'string', type, getAsString: f => later(() => f(this.#d.get(type))), getAsFile: () => null })); }
    getData(t) { return this.#d.get(t === 'text' ? 'text/plain' : String(t).toLowerCase()) ?? ''; } setData(t, v) { this.#d.set(t === 'text' ? 'text/plain' : String(t).toLowerCase(), String(v)); } clearData(t) { if (t) this.#d.delete(t); else this.#d.clear(); } setDragImage() {}
}
class ClipboardItem { constructor(o) { this.o = o; } get types() { return Object.keys(this.o); } async getType(t) { const v = await this.o[t]; return v instanceof Blob ? v : new Blob([v], { type: t }); } static supports(t) { return /^text\/(plain|html)$/.test(t); } }
class CountQueuingStrategy { constructor(o) { this.highWaterMark = o.highWaterMark; } size() { return 1; } }
class ByteLengthQueuingStrategy { constructor(o) { this.highWaterMark = o.highWaterMark; } size(c) { return c.byteLength; } }
hide(G, { DOMPoint, DOMPointReadOnly: DOMPoint, DataTransfer, ClipboardItem, CountQueuingStrategy, ByteLengthQueuingStrategy });
hide(Element.prototype, { scrollIntoViewIfNeeded() { this.scrollIntoView(); }, moveBefore(n, r) { this.insertBefore(n, r); } });
hide(Document.prototype, { createAttributeNS(_, n) { return this.createAttribute(n); } });
Object.defineProperties(SVGElement.prototype, parts({
    getBBox() { const b = $.box(this); return new DOMRect(0, 0, b ? b[2] : 0, b ? b[3] : 0); }, get ownerSVGElement() { const p = this.parentElement; return p ? p.closest('svg') : null; }, get viewportElement() { return this.ownerSVGElement; }, getTotalLength() { return 0; }, getPointAtLength() { return { x: 0, y: 0 }; }, getScreenCTM() { return new DOMMatrix(); }, getCTM() { return new DOMMatrix(); }, createSVGPoint() { return { x: 0, y: 0, matrixTransform() { return this; } }; },
    get width() { return { baseVal: { value: parseFloat(this.getAttribute('width')) || 0 } }; }, get height() { return { baseVal: { value: parseFloat(this.getAttribute('height')) || 0 } }; }, get href() { return { baseVal: this.getAttribute('href') || this.getAttribute('xlink:href') || '' }; },
    get className() { const e = this; return { get baseVal() { return e.getAttribute('class') || ''; }, set baseVal(v) { e.setAttribute('class', v); }, get animVal() { return this.baseVal; }, toString() { return this.baseVal; } }; }, set className(v) { this.setAttribute('class', v); }
}));

// ---- What happens outside ----
const CLASSES = { m: PointerEvent, k: KeyboardEvent, i: InputEvent, f: FocusEvent, e: Event };
function fire(node, type, k, init) {
    const t = node || G;
    if (type === 'focus') focused = node; else if (type === 'blur' && focused === node) focused = null;
    init.view = G;
    if (type === 'click' && node) { const e = new PointerEvent(type, init); inner(e).trusted = true; return dispatch(t, e); }
    if (type === 'submit') { init.submitter = focused && /^(BUTTON|INPUT)$/.test(focused.tagName) ? focused : null; return tell(t, type, init, SubmitEvent); }
    if (type === 'wheel') { init.deltaY = init.detail; init.detail = 0; return tell(t, type, init, KINDS.WheelEvent); }
    return tell(t, type, init, type.startsWith('mouse') ? MouseEvent : CLASSES[k] || Event);
}
function placed(what) {
    const other = $.slots();
    if (other) for (const k of other) attempt(() => tell(k, 'slotchange', { bubbles: true }));
    if (what === 1) tell(document, 'scroll', { bubbles: true });
    else if (what === 2) { tell(G, 'resize'); tell(VIEW, 'resize'); for (const q of queries) q(); }
    else if (what === 3) { resourcesIn = true; pump(); }
    lookSoon();
}
const pictured = (node, ok) => { tell(node, ok ? 'load' : 'error'); };
return [fire, due, answer, begin, inserted, removed, note, placed, pictured, back, (name, message) => oops(name, message), report, mediaTold, mailed];
})
