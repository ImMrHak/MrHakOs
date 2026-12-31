// The pages the browser writes itself. Part of browser.cpp, which includes it.
// ---------------------------------------------------------------------------
// Pages the browser writes itself
// ---------------------------------------------------------------------------
static void addText(Buffer& b, const char* t) { // as text inside HTML
    for (; *t; t++) if (*t == '<') b.append("&lt;"); else if (*t == '&') b.append("&amp;"); else if (*t == '"') b.append("&quot;"); else b.append(t, 1);
}
static void look(Buffer& h) { // our own pages have the colours of the desktop
    appendFormat(h, "<!doctype html><html><head><style>:root{--b:#%06x;--f:#%06x;--l:#%06x;--h:#%06x;--t:#%06x;--s:#%06x;--a:#%06x;--p:#%06x}", ui::BODY, ui::FIELD, ui::LINE, ui::STRONG, ui::TEXT, ui::SOFT, ui::ACCENT, ui::PICK);
    h.append("body{margin:0;background:var(--b);color:var(--t);line-height:1.5}main{max-width:720px;margin:0 auto;padding:48px 28px}h1{font-size:28px;margin:0 0 6px;color:var(--h)}h2{font-size:16px;margin:32px 0 6px;color:var(--h)}"
        "a{color:var(--a);text-decoration:none}p{margin:8px 0}.s{color:var(--s)}.c{border-top:1px solid var(--l);padding:6px 0}.c p{padding:5px 0;margin:0}.b{display:inline-block;background:var(--p);color:#fff;border-radius:10px;padding:6px 16px;margin:4px 8px 4px 0}"
        ".g{background:var(--b);color:var(--t);border:1px solid var(--s);padding:5px 15px}table{width:100%;border-spacing:0}td{padding:7px 8px 7px 0;vertical-align:top;border-bottom:1px solid var(--l)}td:first-child{color:var(--s);width:190px}.f{display:flex;gap:8px;margin:18px 0 8px}"
        "input[type=text]{flex:1;font-size:17px;padding:10px 14px;border-radius:10px;background:var(--f);color:var(--h);border:1px solid var(--s)}input[type=submit]{font-size:16px;padding:10px 22px;border-radius:10px;background:var(--p);border:1px solid var(--p);color:#fff}</style></head><body><main>");
}

static void downloads(char (&dir)[280]) { formatText(dir, sizeof(dir), "%s/Downloads", shellGet("HOME")); }
static void downloadsPage(Buffer& h) {
    look(h);
    h.append("<title>Downloads</title><h1>Downloads</h1>");
    char dir[280];
    downloads(dir);
    const int most = 60;
    PageFile* f = static_cast<PageFile*>(kmallocAny(sizeof(PageFile) * most));
    const int n = f ? pageFolder(dir, f, most) : 0;
    h.append(n ? "<p class=s>What is in your Downloads folder, the newest first. Where it came from is not written down.</p><div class=c>" : "<p class=s>Nothing yet. What you save goes to your Downloads folder.</p>");
    for (int i = 0; i < n; i++) {
        char size[16];
        humanSize(size, sizeof(size), f[i].size);
        const DateTime t = splitTime(clockLocal(f[i].time));
        h.append("<p><a href=\"browser:open/"); addText(h, f[i].name); h.append("\">"); addText(h, f[i].name);
        appendFormat(h, "</a> <span class=s>%s%s, %04d-%02d-%02d %02d:%02d</span></p>", size, f[i].size < 1024 ? " bytes" : "", t.year, t.month, t.day, t.hour, t.minute);
    }
    if (n) h.append("</div>");
    h.append("<p><a class='b g' href='browser:folder'>Show in Files</a></p></main>");
    kfree(f);
}
static bool bookmarks(Buffer& b) {
    char path[300];
    formatText(path, sizeof(path), "%s/.bookmarks", shellGet("HOME"));
    return pageRead(path, b);
}
static void homePage(Buffer& h) {
    look(h);
    appendFormat(h, "<title>New page</title><svg width=44 height=44 viewBox='0 0 256 256' style='margin-top:40px'><path d='M22 204L86 66L128 142L170 66L234 204' fill=none stroke='#%06x' stroke-width=34 stroke-linecap=round stroke-linejoin=round /></svg>", ui::ACCENT);
    if (!g_browserWay) h.append("<h2>How do you want to browse?</h2><div class=c><p><a class=b href='browser:way-normal'>Normal</a> <span class=s>Fast, and nearly every site works. Sites see your address, like in other browsers.</span></p>"
        "<p><a class=b href='browser:way-tor'>Private, through Tor</a> <span class=s>No site sees who you are. Slower, and many sites turn Tor visitors away or ask again and again whether they are robots.</span></p>"
        "<p class=s>You can change this in Settings, Privacy, and switch for a while with the button beside the address.</p></div>");
    h.append("<form class=f action='browser:search' method=get><input type=text name=q autofocus placeholder='Search with ");
    h.append(searchName());
    h.append(", or type an address'><input type=submit value=Search></form><p class=s>");
    h.append(torModeActive() ? "Through Tor: every site gets its own way, and none sees your address. <a href='browser:direct'>Switch to a direct connection</a>" : "Direct: fast, but sites and your network provider can see your address. <a href='browser:tor'>Switch to Tor</a>");
    h.append("</p>");
    Buffer m;
    if (bookmarks(m) && m.len) {
        h.append("<h2>Bookmarks</h2><div class=c>");
        for (const char* p = m.text(); *p;) {
            char line[URL_MAX_LEN + 200];
            uint32_t n = 0;
            for (; *p && *p != '\n'; p++) if (n + 1 < sizeof(line)) line[n++] = *p;
            line[n] = '\0';
            if (*p) p++;
            char* title = const_cast<char*>(findText(line, " "));
            if (title) *title++ = '\0';
            if (!startsWith(line, "http")) continue;
            h.append("<p><a href=\""); addText(h, line); h.append("\">"); addText(h, title && *title ? title : line); h.append("</a> <a class=s style='float:right' href=\"browser:unmark/"); addText(h, line); h.append("\">Remove</a></p>");
        }
        h.append("</div>");
    }
    m.release();
    h.append("<h2>Good starting points</h2><div class=c><p><a href='https://check.torproject.org/'>Am I using Tor?</a> <span class=s>check.torproject.org</span></p><p><a href='https://en.wikipedia.org/'>Wikipedia</a></p><p><a href='https://lite.cnn.com/'>CNN Lite</a>, <a href='https://text.npr.org/'>NPR Text</a> <span class=s>news without scripts</span></p></div>");
    h.append("<p class=s><a href='browser:downloads'>Downloads</a> &#183; <a href='browser:privacy'>What this browser does for your privacy</a></p></main>");
}
static void privacyPage(Browser& b, const Doc* about, Buffer& h) {
    look(h);
    bool on = torModeActive();
    h.append("<title>Privacy</title><h1>Privacy</h1><p class=s>History, cookies and passwords are overwritten when you close the browser.</p>");
    if (about && about->site[0]) {
        h.append("<h2>This page</h2><div class=c><table><tr><td>Site<td><b>"); addText(h, about->site);
        h.append("</b><tr><td>Connection<td>"); addText(h, about->security);
        uint32_t was = g_torSite;
        g_torSite = siteKey(b, about->site);
        TorRelay path[3];
        if (on) {
            h.append("<tr><td>Way through Tor<td>You");
            if (torModePath(path)) for (int i = 0; i < 3; i++) { appendFormat(h, " &#8594; "); addText(h, path[i].nickname); appendFormat(h, " <span class=s>%s</span>", ipText(path[i].ip)); }
            h.append(isOnion(about->site) ? " &#8594; its own three relays &#8594; the site" : " &#8594; the site");
        }
        g_torSite = was;
        appendFormat(h, "<tr><td>Trackers blocked<td>%d<tr><td>Tracking marks removed<td>%d from addresses<tr><td>Cookies<td>%d, only for this site</table>", about->blocked, about->cleaned, b.jar.forSite(about->site));
        if (about->stopped[0]) { h.append("<p class=s>Not contacted: "); for (const char* q = about->stopped; *q; q++) { if (*q == ' ') { if (q[1]) h.append(", "); } else h.append(q, 1); } h.append("</p>"); }
        h.append(blockerOff(b, about) ? "<p>The blocker is <b>off</b> for this site until you close the browser. <a class=b href='browser:block'>Turn it on again</a></p>" : "<p><a class='b g' href='browser:block'>Turn the blocker off for this site</a> <span class=s>if something on it does not work</span></p>");
        if (on) h.append("<p><a class='b g' href='browser:circuit'>New circuit for this site</a></p>");
        h.append("</div>");
    }
    h.append("<h2>Settings</h2><div class=c><p>");
    h.append(on ? "<b>Tor is on.</b> If it cannot connect, nothing is loaded; there is no way around it by accident." : "<b>Tor is off.</b> Sites see your real address, and your provider sees which sites you open.");
    h.append("</p><p>");
    if (b.tor) h.append("<a class='b g' href='browser:direct'>Turn Tor off</a>"); else if (!on) h.append("<a class=b href='browser:tor'>Turn Tor on</a>");
    h.append(b.pictures ? "<a class='b g' href='browser:nopictures'>Do not load pictures</a>" : "<a class='b g' href='browser:pictures'>Load pictures</a>");
    h.append(b.scripts ? "<a class='b g' href='browser:noscripts'>Turn scripts off</a>" : "<a class='b g' href='browser:scripts'>Turn scripts on</a>");
    h.append("<a class=b href='browser:identity'>New identity</a></p><p class=s>A new identity closes all pages, deletes all cookies and uses new circuits. Without scripts there is less to attack and less to measure; pages have to be loaded again to change it.</p></div>");
    appendFormat(h, "<h2>Always on</h2><div class=c><table>"
        "<tr><td>Scripts<td>%s"
        "<tr><td>Trackers<td>%d known services for advertising and tracking are never contacted, nor others that are plainly made for it, and the gaps they leave are closed. %d requests stopped in this window."
        "<tr><td>Addresses<td>Marks like utm_source and fbclid are removed, and links lead straight to their target. %d so far."
        "<tr><td>Cookies<td>A site can only read its own, and one that is shown inside another gets separate ones there. %d held now, none saved."
        "<tr><td>Sites kept apart<td>Each site has its own Tor circuit, so two sites cannot see that the same person visits them."
        "<tr><td>Encryption<td>HTTPS is always tried first. Unencrypted pages open only if you say so."
        "<tr><td>What sites learn<td>No page tells the next one where you came from. Through Tor every user sends the same description, that of Tor Browser. Without Tor the browser says that it is MrHakOS."
        "<tr><td>Traces<td>No history, cache or cookies on any disk.</table></div>", b.scripts ? "They run in an interpreter of our own that makes no machine code. They all see the same computer: English, UTC, two processors, no graphics card, a clock that counts in steps, and drawings that come back empty. They cannot reach your own network." : "Switched off. Sites cannot measure anything, but many show little without them.", trackerCount(), b.blocked, b.cleaned, b.jar.count);
    h.append("<h2>What it cannot hide</h2><div class=c><p>The way it speaks TLS differs from Tor Browser, so an attentive site can tell that you use MrHakOS. For that crowd to hide in, use Tor Browser. What you type into a site, the site knows.</p></div></main>");
}
static void problemPage(const Doc* d, Buffer& h) {
    look(h);
    char host[256];
    urlHost(d->url, host, sizeof(host));
    if (d->state == DOC_PLAIN) {
        h.append("<title>Not encrypted</title><h1>No encrypted connection</h1><p>"); addText(h, host);
        h.append(" did not answer over HTTPS. Without encryption anybody on the way can read and change what you see and send");
        h.append(torModeActive() ? ", including the last Tor relay" : "");
        h.append(".</p><p><a class='b g' href='browser:plain'>Open it unencrypted</a> <a class=b href='browser:back'>Go back</a></p><p class=s>"); addText(h, d->problem); h.append("</p></main>");
        return;
    }
    h.append("<title>Problem</title><h1>This page did not load</h1><p>"); addText(h, d->problem);
    h.append("</p><p><a class=b href='browser:reload'>Try again</a>");
    if (torModeActive() && !isOnion(host)) h.append("<a class='b g' href='browser:circuit'>Try another Tor circuit</a>");
    h.append("</p><p class=s>"); addText(h, d->url);
    h.append("</p>");
    if (torModeActive()) h.append("<p class=s>Some sites refuse visitors from Tor. Nothing was loaded around Tor.</p>");
    h.append("</main>");
}
static void filePage(const Doc* d, Buffer& h) { // something that is not a page
    if (startsWith(d->type, "image/")) { h.append("<title>Picture</title><body style='margin:0;background:#22262e;text-align:center'><img style='max-width:100%' src=\""); addText(h, d->url); h.append("\">"); return; }
    if (startsWith(d->type, "text/") || startsWith(d->type, "application/json") || startsWith(d->type, "application/xml")) { h.append("<title>Text</title><pre style='margin:14px;white-space:pre-wrap'>"); size_t n = d->body.len < 4000000 ? d->body.len : 4000000; for (size_t i = 0; i < n;) { size_t e = i; while (e < n && d->body.data[e] != '<' && d->body.data[e] != '&') e++; h.append(d->body.data + i, e - i); if (e < n) h.append(d->body.data[e] == '<' ? "&lt;" : "&amp;"); i = e + 1; } return; }
    char size[16];
    humanSize(size, sizeof(size), d->body.len);
    look(h);
    char kind[70];
    if (strcmp(d->type, "file")) formatText(kind, sizeof(kind), ", %s", d->type); else kind[0] = '\0';
    const bool opens = startsWith(d->type, "application/pdf") || startsWith(d->type, "audio/") || startsWith(d->type, "video/");
    h.append("<title>File</title><h1>This is a file</h1><p>"); if (d->name[0]) { h.append("<b>"); addText(h, d->name); h.append("</b><br>"); } addText(h, d->url);
    appendFormat(h, "</p><p>%s%s%s</p><p>%s<a class='b%s' href='browser:save'>Save it</a> <a class='b g' href='browser:back'>Go back</a></p><p class=s>It goes to your Downloads folder. Opening files from strangers can give you away even with Tor.</p></main>", size, d->body.len < 1024 ? " bytes" : "", kind, opens ? "<a class=b href='browser:saveopen'>Save and open</a>" : "", opens ? " g" : "");
}
