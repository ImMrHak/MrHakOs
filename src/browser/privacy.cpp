#include <privacy.hpp>
#include <string.hpp>
#include <text.hpp>

// ---------------------------------------------------------------------------
// Sites
// ---------------------------------------------------------------------------
// Second levels under country domains, and services where every customer has a
// name of its own. Not the complete public suffix list: an unknown one only
// makes two customers of the same service look like one site.
static const char SECOND[] = " co com net org gov ac edu gob ne or go gouv govt mil sch nhs police ltd plc me nom ind gen firm asn id in ";
static const char HOSTING[] = " github.io githubusercontent.com gitlab.io pages.dev workers.dev netlify.app vercel.app herokuapp.com web.app firebaseapp.com appspot.com blogspot.com wordpress.com tumblr.com cloudfront.net azurewebsites.net "
    "azureedge.net onrender.com fly.dev surge.sh neocities.org codeberg.page readthedocs.io sourceforge.io translate.goog r2.dev glitch.me repl.co notion.site substack.com deno.dev ";
static bool listed(const char* list, const char* word, size_t n) {
    for (const char* p = list; *p; ) {
        p++;                                // the blank before a word
        size_t k = 0;
        while (k < n && p[k] == word[k]) k++;
        if (n && k == n && p[k] == ' ') return true;
        while (*p && *p != ' ') p++;
    }
    return false;
}
static bool isAddress(const char* h) { if (findText(h, ":")) return true; for (; *h; h++) if (*h != '.' && !(*h >= '0' && *h <= '9')) return false; return true; }
void siteOf(const char* host, char* out, uint32_t cap) {
    size_t n = strlen(host);
    const char* dots[4] = {};               // from the right
    int k = 0;
    for (size_t i = n; i-- > 0 && k < 4;) if (host[i] == '.') dots[k++] = host + i + 1;
    const char* from = host;
    if (!isAddress(host) && k >= 2) {
        from = dots[1];
        bool country = strlen(dots[0]) == 2 && listed(SECOND, dots[1], static_cast<size_t>(dots[0] - dots[1] - 1));
        if (country || listed(HOSTING, dots[1], strlen(dots[1]))) from = k >= 3 ? dots[2] : host;
    }
    copyText(out, cap, from);
}
bool isOnion(const char* host) { return endsWith(host, ".onion"); }

// Advertising, analytics, profiling and session recording.
static const char TRACKERS[] = " doubleclick.net googlesyndication.com googletagmanager.com googletagservices.com google-analytics.com googleadservices.com adservice.google.com analytics.google.com app-measurement.com connect.facebook.net "
    "facebook.com fbcdn.net ads-twitter.com analytics.twitter.com static.ads-twitter.com syndication.twitter.com platform.twitter.com t.co ads.linkedin.com px.ads.linkedin.com snap.licdn.com platform.linkedin.com analytics.tiktok.com "
    "ads.tiktok.com sc-static.net tr.snapchat.com ct.pinterest.com bat.bing.com clarity.ms c.clarity.ms adnxs.com adsrvr.org criteo.com criteo.net taboola.com outbrain.com amazon-adsystem.com advertising.com adform.net rubiconproject.com "
    "pubmatic.com openx.net casalemedia.com indexww.com smartadserver.com bidswitch.net 3lift.com sharethrough.com teads.tv media.net moatads.com adsafeprotected.com doubleverify.com iasds01.com scorecardresearch.com quantserve.com "
    "quantcount.com quantcast.com imrworldwide.com comscore.com chartbeat.com chartbeat.net parsely.com parse.ly hotjar.com hotjar.io mouseflow.com fullstory.com crazyegg.com luckyorange.com inspectlet.com smartlook.com contentsquare.net "
    "sessioncam.com logrocket.io segment.com segment.io mixpanel.com mxpnl.com amplitude.com heap.io heapanalytics.com kissmetrics.io matomo.cloud statcounter.com histats.com newrelic.com nr-data.net omtrdc.net demdex.net everesttech.net "
    "2o7.net adobedtm.com bluekai.com krxd.net rlcdn.com exelator.com eyeota.net agkn.com tapad.com crwdcntrl.net lotame.com liveramp.com id5-sync.com mathtag.com turn.com simpli.fi zemanta.com yieldmo.com gumgum.com sovrn.com lijit.com "
    "spotxchange.com spotx.tv freewheel.tv fwmrm.net tremorhub.com innovid.com serving-sys.com flashtalking.com adroll.com perfectaudience.com adcolony.com applovin.com unityads.unity3d.com vungle.com inmobi.com chartboost.com branch.io "
    "app.link appsflyer.com adjust.com kochava.com singular.net braze.com onesignal.com pushwoosh.com pusher.com intercom.io drift.com hubspot.com hs-analytics.net hs-scripts.com hsadspixel.net marketo.net marketo.com mktoresp.com pardot.com "
    "eloqua.com en25.com klaviyo.com mailchimp.com list-manage.com sail-horizon.com permutive.com permutive.app optimizely.com abtasty.com vwo.com visualwebsiteoptimizer.com dynamicyield.com qualtrics.com foresee.com usabilla.com "
    "trustarc.com onetrust.com cookielaw.org cookiebot.com quantummetric.com bouncex.net cdnwidget.com wunderkind.co attentivemobile.com zergnet.com revcontent.com mgid.com propellerads.com popads.net exoclick.com trafficjunky.net juicyads.com "
    "adsterra.com yandex-metrica.ru mc.yandex.ru an.yandex.ru top-fwz1.mail.ru hm.baidu.com cnzz.com addthis.com addtoany.com sharethis.com disqus.com gravatar.com bugsnag.com sentry.io sentry-cdn.com datadoghq-browser-agent.com "
    "a-ads.com ad-delivery.net ad.gt adblade.com adcash.com adform.com adhigh.net adition.com adkernel.com admixer.net adtelligent.com adthrive.com advertserve.com adventori.com adzerk.net aniview.com aps.amazon.com atdmt.com bidr.io "
    "bidtellect.com brightcom.com buysellads.com buysellads.net carbonads.com carbonads.net clickadu.com clicktale.net clickcease.com connextra.com contextweb.com conversantmedia.com deepintent.com districtm.io dotomi.com emxdgt.com "
    "e-planning.net ezoic.net fastclick.net getclicky.com googleoptimize.com gemius.pl hilltopads.net hadronid.net improvedigital.com infolinks.com ingage.tech inmobi.net ioam.de iubenda.com kargo.com ligatus.com live.rezync.com "
    "loopme.me ltmsphrcl.net mediavine.com mfadsrvr.com monetate.net narrativ.com nativo.com netmng.com nexac.com onaudience.com onesignal.net onetag-sys.com onetag.com openxcdn.net optable.co outbrainimg.com pippio.com plista.com "
    "postrelease.com pubmine.com pubnation.com pubx.ai rfihub.com richaudience.com rtbhouse.com rtbhouse.net rtmark.net seedtag.com semasio.net servedbyadbutler.com sitescout.com smaato.net smilewanted.com sonobi.com strossle.com "
    "summerhamster.com tribalfusion.com triplelift.com trafficstars.com tsyndicate.com unrulymedia.com viglink.com skimresources.com skimlinks.com w55c.net webgains.com webtrends.com weborama.fr xiti.com aticdn.net at-o.net "
    "youborafds01.com nice264.com zeotap.com zedo.com zqtk.net posthog.com plausible.io rudderlabs.com snowplowanalytics.com pendo.io userpilot.io "
    "browser-intake-datadoghq.com cxense.com piano.io tinypass.com sumo.com privy.com yotpo.com tealiumiq.com tiqcdn.com ensighten.com signal.co ipredictive.com stackadapt.com adgrx.com undertone.com connatix.com primis.tech ";
int trackerCount() { int n = 0; for (const char* p = TRACKERS; *p; p++) n += *p == ' ' && p[1]; return n; }
// Some companies spread one site over several names: on their own pages those are not trackers.
bool sameHouse(const char* host, const char* site) {
    static const char* const HOUSES[] = {" facebook.com fbcdn.net instagram.com cdninstagram.com messenger.com threads.net threads.com whatsapp.com whatsapp.net ", " x.com twitter.com twimg.com t.co ", " linkedin.com licdn.com "};
    auto has = [](const char* list, const char* name) { // the name or what is below it
        size_t n = strlen(name);
        for (const char* q = list + 1; *q;) {
            size_t k = 0;
            while (q[k] != ' ') k++;
            if (n >= k && memcmp(name + n - k, q, k) == 0 && (n == k || name[n - k - 1] == '.')) return true;
            q += k + 1;
        }
        return false;
    };
    for (const char* h : HOUSES) if (has(h, site)) return has(h, host);
    return false;
}
bool isTracker(const char* host) {
    for (const char* p = host; p; ) {
        if (listed(TRACKERS, p, strlen(p))) return true;
        p = findText(p, ".");
        if (p) p++;
    }
    return false;
}

bool isAdvert(const char* host, const char* path) {
    // the first part of the name, with a number or not: ads.example.com, pixel2.example.com
    static const char NAMES[] = " ad ads adserver adservice adserv adsrv adimg banner banners pixel pixels tracker tracking track metrics smetrics metric analytics telemetry beacon beacons stats counter ";
    size_t n = 0;
    while (host[n] && host[n] != '.' && !(host[n] >= '0' && host[n] <= '9')) n++;
    const char* rest = host + n;
    while (*rest >= '0' && *rest <= '9') rest++;
    if (n && *rest == '.' && findText(rest + 1, ".") && listed(NAMES, host, n)) return true;
    static const char* const PATHS[] = {"/pagead/", "/adsbygoogle", "/gtag/js", "/gtm.js", "/fbevents.js", "/prebid", "/adserver/", "/doubleclick/", "/securepubads", "/matomo.js", "/piwik.js", "/hotjar-", "/ad-manager/", "/adsystem/", "/show_ads"};
    size_t end = 0;
    while (path[end] && path[end] != '?' && path[end] != '#') end++;
    for (const char* p : PATHS) { const char* at = findText(path, p); if (at && at < path + end) return true; }
    return false;
}
const char ADVERT_SHEET[] =
    "ins.adsbygoogle,[id^='google_ads_'],[id^='div-gpt-ad'],[id^='taboola-'],.trc_related_container,.OUTBRAIN,.ob-widget,[data-ad-slot],[data-ad-unit],[data-google-query-id],[data-freestar-ad],"
    ".ad-slot,.ad-banner,.ad-container,.ad-wrapper,.ad-placeholder,.ad-unit,.advertisement,.adsbox,.dfp-ad,.gpt-ad,.google-ad,.banner-ad,.sticky-ad,#carbonads,"
    "[data-component='ad-slot'],[data-testid='ad-unit'],.dotcom-ad,.ad-slot-header,.ad-slot-header__wrapper,[data-concert],div:has(>[data-concert^='leaderboard']),.leaderboard-ad,.top-ad,.adContainer,.cls-ad-top-center,.cls-ad-rail,[aria-label='Advertisement'],.adsbygoogle-noablate,"
    "#credential_picker_container,#credential_picker_iframe," // Google asks by itself whether to sign in
    "iframe[src*='doubleclick.net'],iframe[src*='googlesyndication'],iframe[src*='amazon-adsystem'],iframe[id^='google_ads']{display:none!important}";

// ---------------------------------------------------------------------------
// Addresses
// ---------------------------------------------------------------------------
struct Text { // a fixed array that is filled
    char* t; uint32_t cap, n; bool full;
    void add(char c) { if (n + 1 < cap) t[n++] = c; else full = true; t[n] = '\0'; }
    void add(const char* s) { while (*s) add(*s++); }
    void hex(uint8_t c) { static const char D[] = "0123456789ABCDEF"; add('%'); add(D[c >> 4]); add(D[c & 15]); }
};
void urlEncode(Buffer& b, const char* t, size_t n, bool form) {
    static const char D[] = "0123456789ABCDEF";
    for (size_t i = 0; i < n; i++) {
        char c = t[i], l = lowerChar(c);
        if ((l >= 'a' && l <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '*') b.append(&c, 1);
        else if (c == ' ' && form) b.append("+", 1);
        else if (c == '\n' && form) b.append("%0D%0A", 6);
        else if (c != '\r' || !form) { char x[3] = {'%', D[static_cast<uint8_t>(c) >> 4], D[c & 15]}; b.append(x, 3); }
    }
}
static size_t schemeOf(const char* u) { // the length of "https:", 0 = none
    size_t i = 0;
    for (; u[i]; i++) { char c = lowerChar(u[i]); if (c == ':') return i ? i + 1 : 0; if (!((c >= 'a' && c <= 'z') || (i && ((c >= '0' && c <= '9') || c == '+' || c == '-' || c == '.')))) return 0; }
    return 0;
}
void urlHost(const char* url, char* out, uint32_t cap) {
    out[0] = '\0';
    const char* p = findText(url, "://");
    if (!p) return;
    p += 3;
    uint32_t n = 0;
    if (*p == '[') { for (p++; *p && *p != ']' && n + 1 < cap; p++) out[n++] = *p; }
    else while (*p && *p != '/' && *p != ':' && *p != '?' && *p != '#' && n + 1 < cap) out[n++] = lowerChar(*p++);
    out[n] = '\0';
}
// One label in letters of another script (RFC 3492).
static void punycode(const char* t, size_t n, Text& out) {
    uint32_t c[64];
    int count = 0, basic = 0;
    for (size_t i = 0; i < n && count < 63;) {
        uint8_t b = static_cast<uint8_t>(t[i]);
        int more = b < 0x80 ? 0 : b < 0xE0 ? 1 : b < 0xF0 ? 2 : 3;
        uint32_t v = more ? b & (0x3F >> more) : static_cast<uint8_t>(lowerChar(t[i]));
        for (i++; more && i < n; i++, more--) v = v << 6 | (static_cast<uint8_t>(t[i]) & 63);
        if ((v >= 0xC0 && v <= 0xDE && v != 0xD7) || (v >= 0x410 && v <= 0x42F)) v += 32; // capitals of the common scripts
        c[count++] = v;
    }
    out.add("xn--");
    for (int i = 0; i < count; i++) if (c[i] < 0x80) { out.add(static_cast<char>(c[i])); basic++; }
    if (basic) out.add('-');
    uint32_t code = 128, delta = 0, bias = 72;
    for (int done = basic; done < count;) {
        uint32_t next = 0xFFFFFFFF;
        for (int i = 0; i < count; i++) if (c[i] >= code && c[i] < next) next = c[i];
        delta += (next - code) * static_cast<uint32_t>(done + 1);
        code = next;
        for (int i = 0; i < count; i++) {
            if (c[i] < code) delta++;
            if (c[i] != code) continue;
            uint32_t q = delta;
            for (uint32_t k = 36; ; k += 36) {
                uint32_t limit = k <= bias ? 1 : k >= bias + 26 ? 26 : k - bias;
                if (q < limit) break;
                uint32_t d = limit + (q - limit) % (36 - limit);
                out.add(static_cast<char>(d < 26 ? 'a' + d : '0' + d - 26));
                q = (q - limit) / (36 - limit);
            }
            out.add(static_cast<char>(q < 26 ? 'a' + q : '0' + q - 26));
            delta = done == basic ? delta / 700 : delta / 2;
            delta += delta / static_cast<uint32_t>(done + 1);
            uint32_t k = 0;
            for (; delta > 455; k += 36) delta /= 35;
            bias = k + 36 * delta / (delta + 38);
            delta = 0;
            done++;
        }
        delta++;
        code++;
    }
}
static void addHost(const char* t, size_t n, Text& out) {
    for (size_t i = 0; i < n;) {
        size_t e = i;
        bool plain = true;
        while (e < n && t[e] != '.') { if (t[e] & 0x80) plain = false; e++; }
        if (plain) for (size_t k = i; k < e; k++) out.add(lowerChar(t[k])); else punycode(t + i, e - i, out);
        if (e < n) out.add('.');
        i = e + 1;
    }
}
static void addRest(const char* p, Text& out) { // path, query and fragment
    for (; *p; p++) {
        uint8_t c = static_cast<uint8_t>(*p);
        if (c == '\n' || c == '\r' || c == '\t') continue;
        if (c <= ' ' || c >= 0x7F || c == '"' || c == '<' || c == '>' || c == '`' || c == '\\' || c == '{' || c == '}' || c == '|' || c == '^') out.hex(c); else out.add(*p);
    }
}
static void tidyPath(char* u) { // a/./b and a/../b
    char* host = const_cast<char*>(findText(u, "://"));
    if (!host) return;
    char* root = host + 3;
    while (*root && *root != '/') { if (*root == '?' || *root == '#') return; root++; }
    if (!*root) return;
    char *w = root, *r = root;
    while (*r && *r != '?' && *r != '#') {
        if (r[0] == '/' && r[1] == '.' && (r[2] == '/' || !r[2] || r[2] == '?' || r[2] == '#')) { r += 2; if (*r != '/') *w++ = '/'; continue; }
        if (r[0] == '/' && r[1] == '.' && r[2] == '.' && (r[3] == '/' || !r[3] || r[3] == '?' || r[3] == '#')) {
            r += 3;
            while (w > root && *--w != '/') {}
            if (*r != '/') *w++ = '/';
            continue;
        }
        *w++ = *r++;
    }
    while (*r) *w++ = *r++;
    *w = '\0';
}
bool urlJoin(const char* base, const char* rel, char* out, uint32_t cap) {
    while (*rel == ' ' || *rel == '\n' || *rel == '\t' || *rel == '\r') rel++;
    Text o = {out, cap, 0, false};
    out[0] = '\0';
    size_t s = schemeOf(rel);
    char scheme[12];
    copyText(scheme, sizeof(scheme), base ? base : "https:");
    if (char* c = const_cast<char*>(findText(scheme, ":"))) c[1] = '\0';
    if (s) {
        bool web = (s == 5 && lowerChar(rel[0]) == 'h') || (s == 6 && lowerChar(rel[0]) == 'h' && lowerChar(rel[4]) == 's');
        if (!web) { while (*rel && !o.full) { if (static_cast<uint8_t>(*rel) >= ' ') o.add(*rel); rel++; } return !o.full; } // data:, mailto:, browser: as they are
        for (size_t i = 0; i < s; i++) o.add(lowerChar(rel[i]));
        rel += s;
        if (rel[0] != '/' || rel[1] != '/') { if (!base) return false; o.n = 0; } // "https:page", an old way to write a relative one
    } else if (rel[0] == '/' && rel[1] == '/') o.add(scheme);
    if (o.n) {
        rel += 2;
        o.add("//");
        size_t n = 0, at = 0;
        while (rel[n] && rel[n] != '/' && rel[n] != '?' && rel[n] != '#' && rel[n] != '\\') { if (rel[n] == '@') at = n + 1; n++; }
        if (rel[at] == '[') for (size_t i = at; i < n; i++) o.add(lowerChar(rel[i])); else addHost(rel + at, n - at, o);
        rel += n;
        if (*rel == '\\') rel++;
        if (*rel != '/') o.add('/');
        addRest(rel, o);
        tidyPath(out);
        return !o.full;
    }
    if (!base) return false;
    const char* host = findText(base, "://");
    if (!host) return false;
    const char* end = host + 3;
    while (*end && *end != '/' && *end != '?' && *end != '#') end++;
    const char *cut = end, *p = end; // keep up to here
    if (rel[0] == '/') cut = end;
    else if (rel[0] == '#' || !rel[0]) { while (*p && *p != '#') p++; cut = p; }
    else if (rel[0] == '?') { while (*p && *p != '?' && *p != '#') p++; cut = p; }
    else for (; *p && *p != '?' && *p != '#'; p++) if (*p == '/') cut = p + 1;
    for (const char* q = base; q < cut; q++) o.add(*q);
    if (cut == end && rel[0] != '/' && !*end) o.add('/');
    addRest(rel, o);
    tidyPath(out);
    return !o.full;
}

static int hexOf(char c) { c = lowerChar(c); return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; }
static bool isMarker(const char* name, size_t n) {
    static const char NAMES[] = " fbclid gclid gclsrc dclid gbraid wbraid msclkid yclid ysclid twclid ttclid li_fat_id igshid igsh mc_cid mc_eid mkt_tok _hsenc _hsmi __hssc __hstc __hsfp hsctatracking vero_id vero_conv oly_enc_id oly_anon_id wickedid "
        "epik irclickid rb_clickid s_cid ml_subscriber ml_subscriber_hash mibextid _openstat ref_src ref_url srsltid _kx ";
    if (n > 4 && (memcmp(name, "utm_", 4) == 0 || memcmp(name, "pk_", 3) == 0 || memcmp(name, "mtm_", 4) == 0 || memcmp(name, "hsa_", 4) == 0)) return true;
    return listed(NAMES, name, n);
}
int cleanUrl(char* url, uint32_t cap) {
    int removed = 0;
    for (int round = 0; round < 3; round++) { // links that only count and pass on
        static const struct { const char *host, *path, *name; } VIA[] = {{"duckduckgo.com", "/l/", "uddg="}, {"duckduckgogg42xjoc72x3sjasowoarfbgcmvfimaftt6twagswzczad.onion", "/l/", "uddg="}, {"google.com", "/url", "q="}, {"google.com", "/url", "url="}, {"l.facebook.com", "/l.php", "u="}, {"lm.facebook.com", "/l.php", "u="},
            {"l.instagram.com", "/", "u="}, {"youtube.com", "/redirect", "q="}, {"out.reddit.com", "/", "url="}, {"steamcommunity.com", "/linkfilter/", "url="}, {"vk.com", "/away.php", "to="}, {"bing.com", "/alink/link", "url="}};
        char host[256];
        urlHost(url, host, sizeof(host));
        const char* h = startsWith(host, "www.") ? host + 4 : host;
        const char* path = findText(url, "://");
        path = path ? findText(path + 3, "/") : nullptr;
        const char* query = path ? findText(path, "?") : nullptr;
        bool found = false;
        if (query) for (auto& v : VIA) {
            if ((strcmp(h, v.host) && !(endsWith(h, v.host) && h[strlen(h) - strlen(v.host) - 1] == '.')) || !startsWith(path, v.path)) continue;
            const char* p = query + 1;
            while (p && !startsWith(p, v.name)) { p = findText(p, "&"); if (p) p++; }
            if (!p) continue;
            p += strlen(v.name);
            if (!startsWith(p, "http")) continue;
            uint32_t n = 0;
            for (; *p && *p != '&' && *p != '#' && n + 1 < cap; p++) { // shorter than before, so in place
                int a = *p == '%' ? hexOf(p[1]) : -1, b = a >= 0 ? hexOf(p[2]) : -1;
                char c = b >= 0 ? static_cast<char>(a * 16 + b) : *p;
                if (b >= 0) p += 2;
                if (static_cast<uint8_t>(c) <= ' ') continue;
                url[n++] = c;
            }
            url[n] = '\0';
            found = true;
            removed++;
            break;
        }
        if (!found) break;
    }
    char* q = const_cast<char*>(findText(url, "?"));
    char* f = const_cast<char*>(findText(url, "#"));
    if (!q || (f && f < q)) return removed;
    char *w = q + 1, *p = q + 1;
    while (*p && *p != '#') {
        size_t n = 0, name = 0;
        while (p[n] && p[n] != '&' && p[n] != '#') { if (p[n] == '=' && !name) name = n; n++; }
        if (isMarker(p, name ? name : n)) removed++;
        else { if (w != q + 1) *w++ = '&'; for (size_t i = 0; i < n; i++) *w++ = p[i]; }
        p += n;
        if (*p == '&') p++;
    }
    if (w == q + 1) w = q;
    while (*p) *w++ = *p++;
    *w = '\0';
    return removed;
}

// ---------------------------------------------------------------------------
// Cookies
// ---------------------------------------------------------------------------
static char* keep(const char* t, size_t n) { char* c = static_cast<char*>(kmallocAny(n + 1)); if (c) { memcpy(c, t, n); c[n] = '\0'; } return c; }
static void drop(Cookie* c) {
    char* const all[4] = {c->domain, c->path, c->name, c->value};
    for (char* t : all) if (t) { memset(t, 0, strlen(t)); kfree(t); }
    kfree(c);
}
static bool below(const char* host, const char* domain) { // host is the domain or lies in it
    size_t a = strlen(host), b = strlen(domain);
    return a == b ? strcmp(host, domain) == 0 : a > b && host[a - b - 1] == '.' && strcmp(host + a - b, domain) == 0;
}
void CookieJar::clear() { while (first) { Cookie* c = first; first = c->next; drop(c); } count = 0; }
int CookieJar::forSite(const char* site) const { int n = 0; for (Cookie* c = first; c; c = c->next) n += below(c->domain, site); return n; }
int64_t cookieDate(const char* t) { // RFC 6265, 5.1.1: the parts may stand in any order
    static const char MONTH[] = "janfebmaraprmayjunjulaugsepoctnovdec";
    int day = 0, month = 0, h = -1, m = 0, s = 0;
    int64_t year = -1;
    while (*t) {
        if (*t >= '0' && *t <= '9') {
            int64_t v = 0;
            int digits = 0;
            for (; *t >= '0' && *t <= '9'; t++) if (++digits < 6) v = v * 10 + *t - '0';
            if (*t == ':' && h < 0) {
                h = static_cast<int>(v);
                int* const part[2] = {&m, &s};
                for (int i = 0; i < 2 && *t == ':'; i++) { t++; int k = 0, n = 0; for (; *t >= '0' && *t <= '9'; t++) if (++n < 4) k = k * 10 + *t - '0'; *part[i] = k; }
            } else if (digits < 3 && !day) day = static_cast<int>(v);
            else if (digits >= 2 && digits <= 4 && year < 0) year = digits > 2 ? v : v < 70 ? v + 2000 : v + 1900;
        } else if (lowerChar(*t) >= 'a' && lowerChar(*t) <= 'z') {
            char w[3] = {};
            int n = 0;
            for (; lowerChar(*t) >= 'a' && lowerChar(*t) <= 'z'; t++) if (n < 3) w[n++] = lowerChar(*t);
            for (int i = 0; i < 12 && !month && n == 3; i++) if (!memcmp(MONTH + i * 3, w, 3)) month = i + 1;
        } else t++;
    }
    if (!day || day > 31 || !month || year < 1601 || h > 23 || m > 59 || s > 60) return -1;
    const int64_t y = year - (month < 3), era = y / 400, e = y - era * 400, d = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1; // days of a year that begins in March
    const int64_t days = era * 146097 + e * 365 + e / 4 - e / 100 + d - 719468, at = days * 86400 + (h < 0 ? 0 : h) * 3600 + m * 60 + s;
    return at < 0 ? 0 : at;
}
// A change as text: one letter for each yes or no, when it ends, and the four parts, each with its zero.
static void recordOf(const Cookie& c, bool gone, Buffer& out) {
    char head[40];
    formatText(head, sizeof(head), "%c%c%c%c%lld", gone ? 'g' : '-', c.whole ? 'w' : '-', c.secure ? 's' : '-', c.http ? 'h' : '-', static_cast<long long>(c.until));
    out.append(head, strlen(head) + 1);
    const char* const all[4] = {c.domain, c.path, c.name, gone ? "" : c.value};
    for (const char* t : all) out.append(t, strlen(t) + 1);
}
void CookieJar::apply(const char* r, size_t n) {
    const char* part[5];
    const char* const end = r + n;
    for (const char*& p : part) { p = r; while (r < end && *r) r++; if (r == end) return; r++; }
    if (strlen(part[0]) < 5) return;
    Cookie* c = static_cast<Cookie*>(kmallocAny(sizeof(Cookie)));
    if (!c) return;
    memset(c, 0, sizeof(*c));
    c->domain = keep(part[1], strlen(part[1])); c->path = keep(part[2], strlen(part[2])); c->name = keep(part[3], strlen(part[3])); c->value = keep(part[4], strlen(part[4]));
    c->whole = part[0][1] == 'w'; c->secure = part[0][2] == 's'; c->http = part[0][3] == 'h';
    for (const char* p = part[0] + 4; *p >= '0' && *p <= '9' && c->until < int64_t{1} << 50; p++) c->until = c->until * 10 + *p - '0';
    if (!c->domain || !c->path || !c->name || !c->value) { drop(c); return; }
    put(c, part[0][0] == 'g');
}
void CookieJar::store(const char* host, const char* path, bool https, const char* line, int64_t now, bool script, Buffer* record) {
    size_t end = 0, eq = 0;
    while (line[end] && line[end] != ';') { if (line[end] == '=' && !eq) eq = end; end++; }
    if (!eq || eq > 256 || end > 4096) return;
    Cookie* c = static_cast<Cookie*>(kmallocAny(sizeof(Cookie)));
    if (!c) return;
    memset(c, 0, sizeof(*c));
    c->name = keep(line, eq);
    size_t from = eq + 1, to = end;
    while (to > from && line[to - 1] == ' ') to--;
    c->value = keep(line + from, to - from);
    c->domain = keep(host, strlen(host));
    size_t cut = 0;
    for (size_t i = 0; path[i] && path[i] != '?'; i++) if (path[i] == '/') cut = i;
    c->path = keep(path, cut ? cut : 1);
    bool bad = !c->name || !c->value || !c->domain || !c->path, gone = false, aged = false; // aged: "max-age" counts more than a date
    for (const char* p = line + end; !bad && *p == ';';) {
        p++;
        while (*p == ' ') p++;
        size_t n = 0;
        while (p[n] && p[n] != ';') n++;
        char part[300];
        copyText(part, static_cast<uint32_t>(n < 299 ? n + 1 : 300), p);
        p += n;
        char* v = const_cast<char*>(findText(part, "="));
        if (v) *v++ = '\0';
        if (sameNoCase(part, "secure")) c->secure = true;
        else if (sameNoCase(part, "httponly")) { c->http = true; bad = script; }
        else if (!v) continue;
        else if (sameNoCase(part, "domain")) {
            if (*v == '.') v++;
            for (char* q = v; *q; q++) *q = lowerChar(*q);
            char site[256];
            siteOf(host, site, sizeof(site));
            if (!*v) continue;
            if (!below(host, v) || !below(v, site)) { bad = true; break; } // neither for others nor for a whole suffix
            kfree(c->domain);
            c->domain = keep(v, strlen(v));
            c->whole = true;
            bad = !c->domain;
        } else if (sameNoCase(part, "path")) { if (*v == '/') { kfree(c->path); c->path = keep(v, strlen(v)); bad = !c->path; } }
        else if (sameNoCase(part, "max-age")) { uint32_t s; aged = true; gone = false; c->until = 0; if (*v == '-' || *v == '0') gone = true; else if (parseNumber(v, &s)) c->until = now + s; }
        else if (sameNoCase(part, "expires") && !aged) { const int64_t when = cookieDate(v); if (when >= 0 && now) { if (when <= now) gone = true; else c->until = when; }  const char* y = findText(v, " 19"); if (y && y[3] >= '0' && y[3] <= '9' && y[4] >= '0' && y[4] <= '9') gone = true; } // 1970: delete
    }
    if (c->secure && !https) bad = true;
    if (!bad && startsWith(c->name, "__Secure-") && !c->secure) bad = true;
    if (!bad && startsWith(c->name, "__Host-") && (!c->secure || c->whole || strcmp(c->path, "/"))) bad = true;
    if (script) for (Cookie* o = first; o && !bad; o = o->next) bad = o->http && strcmp(o->name, c->name) == 0 && strcmp(o->domain, c->domain) == 0;
    if (bad) { drop(c); return; }
    if (record) recordOf(*c, gone, *record);
    put(c, gone);
}
void CookieJar::put(Cookie* c, bool gone) { // instead of the one before it
    for (Cookie** p = &first; *p; p = &(*p)->next) if (strcmp((*p)->name, c->name) == 0 && strcmp((*p)->domain, c->domain) == 0 && strcmp((*p)->path, c->path) == 0) { Cookie* old = *p; *p = old->next; drop(old); count--; break; }
    if (gone) { drop(c); return; }
    if (count >= 300) { // the one not used for longest goes
        Cookie** old = &first;
        for (Cookie** p = &first; *p; p = &(*p)->next) if ((*p)->used < (*old)->used) old = p;
        Cookie* o = *old;
        *old = o->next;
        drop(o);
        count--;
    }
    c->used = ++turn;
    c->next = first;
    first = c;
    count++;
}
void CookieJar::header(const char* host, const char* path, bool https, int64_t now, Buffer& out, bool script) {
    size_t start = out.len;
    for (Cookie* c = first; c; c = c->next) {
        size_t n = strlen(c->path);
        if ((c->whole ? !below(host, c->domain) : strcmp(host, c->domain) != 0) || (c->secure && !https) || (script && c->http) || (c->until && c->until < now)) continue;
        if (strlen(path) < n || memcmp(path, c->path, n) || (n && c->path[n - 1] != '/' && path[n] && path[n] != '/' && path[n] != '?')) continue;
        if (out.len - start > 16000) break;
        c->used = ++turn;
        if (out.len > start) out.append("; ");
        out.append(c->name); out.append("="); out.append(c->value);
    }
}
