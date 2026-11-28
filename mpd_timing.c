/*
 * mpd_timing.c - wall-clock time of the media in a capture, from DASH segment
 * numbering / decode times and the MPD availabilityStartTime. See mpd_timing.h.
 *
 * Self-contained: it reassembles the SLS (TSI 0) objects it needs on its own and
 * parses MPD / S-TSID with libxml2, so it does not depend on the rest of RENDER's
 * signaling state.
 *
 * Part of RENDER. GPLv3.
 */
#define _GNU_SOURCE
#include "mpd_timing.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <zlib.h>
#include <libxml/parser.h>
#include <libxml/tree.h>

#define MAX_SLS_OBJECT   (2 * 1024 * 1024)
#define MAX_PENDING_OBJS 64
#define MAX_SEGS_PER_CH  200000

/* ------------------------------------------------------------------ storage */

typedef struct { uint64_t toi; int64_t tfdt; } Seg;            /* tfdt -1 = unknown */

typedef struct {
    char ip[40], port[16];
    uint32_t tsi;
    Seg* segs;
    uint32_t n, cap;
    uint64_t max_toi;
} Channel;

typedef struct { uint64_t number; int64_t t, d; } TlEntry;

typedef struct {
    char id[128];
    char kind[8];
    char media[256];
    int64_t timescale, duration, pto;      /* duration 0 = SegmentTimeline */
    uint64_t start_number;
    TlEntry* tl;
    uint32_t tl_n, tl_cap;
} Rep;

typedef struct {
    char ip[40], port[16], tsi_ip[40], tsi_port[16];
    uint32_t tsi;
    char rep_id[128];
    char ctype[16];
    char tmpl[256];
    uint64_t init_toi[8];
    int n_init;
} Ls;

typedef struct {
    char ip[40], port[16];           /* SLS destination */
    int have_mpd;
    double ast;                      /* availabilityStartTime, Unix seconds */
    double period_start;
    Rep* reps; int n_reps;
    Ls* ls; int n_ls;
} Flow;

typedef struct {
    char ip[40], port[16];
    uint64_t toi;
    uint8_t* buf;
    size_t len, cap, tol;
    int closed;
    size_t contig;                   /* bytes contiguous from offset 0 */
} Pending;

static Channel* g_ch = NULL;   static int g_nch = 0, g_capch = 0;
static Flow*    g_fl = NULL;   static int g_nfl = 0, g_capfl = 0;
static Pending  g_pend[MAX_PENDING_OBJS];
static int      g_pend_next = 0;
static int      g_frozen = 0;
static int      g_last_ch = -1;

/* ------------------------------------------------------------------ helpers */

static void scopy(char* d, size_t n, const char* s) {
    if (!s) s = "";
    snprintf(d, n, "%s", s);
}

static double parse_iso_datetime(const char* s) {
    /* YYYY-MM-DDThh:mm:ss[.fff][Z|+hh:mm|-hh:mm] -> Unix seconds, NAN on failure */
    int Y, M, D, h, m; double sec;
    int used = 0;
    if (!s || sscanf(s, "%d-%d-%dT%d:%d:%lf%n", &Y, &M, &D, &h, &m, &sec, &used) < 6) return NAN;
    struct tm tm = {0};
    tm.tm_year = Y - 1900; tm.tm_mon = M - 1; tm.tm_mday = D;
    tm.tm_hour = h; tm.tm_min = m; tm.tm_sec = 0;
    double t = (double)timegm(&tm) + sec;
    const char* z = s + used;
    if (*z == '+' || *z == '-') {
        int oh = 0, om = 0;
        sscanf(z + 1, "%d:%d", &oh, &om);
        double off = oh * 3600.0 + om * 60.0;
        t -= (*z == '+') ? off : -off;
    }
    return t;
}

static double parse_iso_duration(const char* s) {
    /* PnDTnHnMn.nS -> seconds (years/months not used by DASH here) */
    if (!s || *s != 'P') return 0.0;
    double total = 0.0; int in_time = 0;
    const char* p = s + 1;
    while (*p) {
        if (*p == 'T') { in_time = 1; p++; continue; }
        char* end; double v = strtod(p, &end);
        if (end == p) break;
        switch (*end) {
            case 'D': total += v * 86400.0; break;
            case 'H': total += v * 3600.0; break;
            case 'M': total += in_time ? v * 60.0 : v * 30.0 * 86400.0; break;
            case 'S': total += v; break;
            default: return total;
        }
        p = end + 1;
    }
    return total;
}

static char* prop(xmlNodePtr n, const char* name) {
    return n ? (char*)xmlGetProp(n, (const xmlChar*)name) : NULL;
}

static xmlNodePtr child(xmlNodePtr n, const char* name) {
    for (xmlNodePtr c = n ? n->children : NULL; c; c = c->next)
        if (c->type == XML_ELEMENT_NODE && strcmp((const char*)c->name, name) == 0) return c;
    return NULL;
}

/* ------------------------------------------------------------------ flows */

static Flow* get_flow(const char* ip, const char* port) {
    for (int i = 0; i < g_nfl; i++)
        if (!strcmp(g_fl[i].ip, ip) && !strcmp(g_fl[i].port, port)) return &g_fl[i];
    if (g_nfl == g_capfl) {
        int nc = g_capfl ? g_capfl * 2 : 16;
        Flow* nf = realloc(g_fl, nc * sizeof(Flow));
        if (!nf) return NULL;
        g_fl = nf; g_capfl = nc;
    }
    Flow* f = &g_fl[g_nfl++];
    memset(f, 0, sizeof(*f));
    scopy(f->ip, sizeof(f->ip), ip);
    scopy(f->port, sizeof(f->port), port);
    return f;
}

static Rep* get_rep(Flow* f, const char* id) {
    for (int i = 0; i < f->n_reps; i++)
        if (!strcmp(f->reps[i].id, id)) return &f->reps[i];
    Rep* nr = realloc(f->reps, (f->n_reps + 1) * sizeof(Rep));
    if (!nr) return NULL;
    f->reps = nr;
    Rep* r = &f->reps[f->n_reps++];
    memset(r, 0, sizeof(*r));
    scopy(r->id, sizeof(r->id), id);
    return r;
}

static void tl_add(Rep* r, uint64_t number, int64_t t, int64_t d) {
    for (uint32_t i = r->tl_n; i-- > 0;) {             /* recent entries are at the end */
        if (r->tl[i].number == number) { r->tl[i].t = t; r->tl[i].d = d; return; }
        if (r->tl_n - i > 4096) break;
    }
    if (r->tl_n == r->tl_cap) {
        uint32_t nc = r->tl_cap ? r->tl_cap * 2 : 64;
        TlEntry* n = realloc(r->tl, nc * sizeof(TlEntry));
        if (!n) return;
        r->tl = n; r->tl_cap = nc;
    }
    r->tl[r->tl_n++] = (TlEntry){ number, t, d };
}

/* SegmentTemplate attributes, inner level overriding outer */
typedef struct {
    char media[256];
    int64_t timescale, duration, pto;
    uint64_t start_number;
    xmlNodePtr timeline;
} Tmpl;

static void tmpl_apply(Tmpl* t, xmlNodePtr level) {
    xmlNodePtr st = child(level, "SegmentTemplate");
    if (!st) return;
    char* v;
    if ((v = prop(st, "media")))  { scopy(t->media, sizeof(t->media), v); xmlFree(v); }
    if ((v = prop(st, "timescale"))) { t->timescale = strtoll(v, NULL, 10); xmlFree(v); }
    if ((v = prop(st, "duration"))) { t->duration = strtoll(v, NULL, 10); xmlFree(v); }
    if ((v = prop(st, "presentationTimeOffset"))) { t->pto = strtoll(v, NULL, 10); xmlFree(v); }
    if ((v = prop(st, "startNumber"))) { t->start_number = strtoull(v, NULL, 10); xmlFree(v); }
    xmlNodePtr tl = child(st, "SegmentTimeline");
    if (tl) t->timeline = tl;
}

static void parse_mpd_text(Flow* f, const char* text, size_t len) {
    xmlDocPtr doc = xmlReadMemory(text, (int)len, NULL, NULL,
                                  XML_PARSE_NONET | XML_PARSE_NOERROR | XML_PARSE_NOWARNING);
    if (!doc) return;
    xmlNodePtr root = xmlDocGetRootElement(doc);
    char* ast = prop(root, "availabilityStartTime");
    xmlNodePtr period = child(root, "Period");
    if (ast && period) {
        double a = parse_iso_datetime(ast);
        char* ps = prop(period, "start");
        if (!isnan(a)) {
            f->ast = a;
            f->period_start = parse_iso_duration(ps);
            f->have_mpd = 1;
            for (xmlNodePtr as = period->children; as; as = as->next) {
                if (as->type != XML_ELEMENT_NODE || strcmp((const char*)as->name, "AdaptationSet")) continue;
                char* mt = prop(as, "mimeType");
                char* ct = prop(as, "contentType");
                const char* kind = "";
                if ((mt && strstr(mt, "video")) || (ct && strstr(ct, "video"))) kind = "video";
                else if ((mt && strstr(mt, "audio")) || (ct && strstr(ct, "audio"))) kind = "audio";
                for (xmlNodePtr rp = as->children; rp; rp = rp->next) {
                    if (rp->type != XML_ELEMENT_NODE || strcmp((const char*)rp->name, "Representation")) continue;
                    char* id = prop(rp, "id");
                    if (!id) continue;
                    Tmpl t = { .timescale = 1, .start_number = 1 };
                    tmpl_apply(&t, period);
                    tmpl_apply(&t, as);
                    tmpl_apply(&t, rp);
                    Rep* r = get_rep(f, id);
                    if (r) {
                        scopy(r->kind, sizeof(r->kind), kind);
                        if (!*kind) {
                            char* rmt = prop(rp, "mimeType");
                            if (rmt && strstr(rmt, "video")) scopy(r->kind, sizeof(r->kind), "video");
                            else if (rmt && strstr(rmt, "audio")) scopy(r->kind, sizeof(r->kind), "audio");
                            if (rmt) xmlFree(rmt);
                        }
                        scopy(r->media, sizeof(r->media), t.media);
                        r->timescale = t.timescale > 0 ? t.timescale : 1;
                        r->duration = t.timeline ? 0 : t.duration;
                        r->pto = t.pto;
                        r->start_number = t.start_number;
                        if (t.timeline) {
                            uint64_t n = t.start_number;
                            int64_t cur = 0;
                            xmlNodePtr s = t.timeline->children;
                            for (; s; s = s->next) {
                                if (s->type != XML_ELEMENT_NODE || strcmp((const char*)s->name, "S")) continue;
                                char *vt = prop(s, "t"), *vd = prop(s, "d"), *vr = prop(s, "r");
                                if (vt) cur = strtoll(vt, NULL, 10);
                                int64_t d = vd ? strtoll(vd, NULL, 10) : 0;
                                long rr = vr ? strtol(vr, NULL, 10) : 0;
                                if (rr < 0) {                       /* repeat until next S@t */
                                    rr = 0;
                                    for (xmlNodePtr nx = s->next; nx; nx = nx->next) {
                                        if (nx->type != XML_ELEMENT_NODE) continue;
                                        char* nt = prop(nx, "t");
                                        if (nt && d > 0) rr = (long)((strtoll(nt, NULL, 10) - cur) / d) - 1;
                                        if (nt) xmlFree(nt);
                                        break;
                                    }
                                    if (rr < 0) rr = 0;
                                }
                                for (long k = 0; k <= rr && d > 0; k++) {
                                    tl_add(r, n++, cur, d);
                                    cur += d;
                                }
                                if (vt) xmlFree(vt);
                                if (vd) xmlFree(vd);
                                if (vr) xmlFree(vr);
                            }
                        }
                    }
                    xmlFree(id);
                }
                if (mt) xmlFree(mt);
                if (ct) xmlFree(ct);
            }
        }
        if (ps) xmlFree(ps);
    }
    if (ast) xmlFree(ast);
    xmlFreeDoc(doc);
}

static void parse_stsid_text(Flow* f, const char* text, size_t len) {
    xmlDocPtr doc = xmlReadMemory(text, (int)len, NULL, NULL,
                                  XML_PARSE_NONET | XML_PARSE_NOERROR | XML_PARSE_NOWARNING);
    if (!doc) return;
    xmlNodePtr root = xmlDocGetRootElement(doc);
    for (xmlNodePtr rs = root ? root->children : NULL; rs; rs = rs->next) {
        if (rs->type != XML_ELEMENT_NODE || strcmp((const char*)rs->name, "RS")) continue;
        char* dip = prop(rs, "dIpAddr");
        char* dpt = prop(rs, "dPort");
        for (xmlNodePtr ls = rs->children; ls; ls = ls->next) {
            if (ls->type != XML_ELEMENT_NODE || strcmp((const char*)ls->name, "LS")) continue;
            char* tsi = prop(ls, "tsi");
            if (!tsi) continue;
            uint32_t tsi_v = (uint32_t)strtoul(tsi, NULL, 10);
            xmlFree(tsi);
            Ls* e = NULL;
            for (int i = 0; i < f->n_ls; i++)
                if (f->ls[i].tsi == tsi_v &&
                    !strcmp(f->ls[i].tsi_ip, dip ? dip : f->ip) &&
                    !strcmp(f->ls[i].tsi_port, dpt ? dpt : f->port)) { e = &f->ls[i]; break; }
            if (!e) {
                Ls* nl = realloc(f->ls, (f->n_ls + 1) * sizeof(Ls));
                if (!nl) continue;
                f->ls = nl;
                e = &f->ls[f->n_ls++];
                memset(e, 0, sizeof(*e));
                e->tsi = tsi_v;
                scopy(e->tsi_ip, sizeof(e->tsi_ip), dip ? dip : f->ip);
                scopy(e->tsi_port, sizeof(e->tsi_port), dpt ? dpt : f->port);
            }
            xmlNodePtr src = child(ls, "SrcFlow");
            xmlNodePtr fdt = child(child(src, "EFDT"), "FDT-Instance");
            char* tm = prop(fdt, "fileTemplate");
            if (tm) { scopy(e->tmpl, sizeof(e->tmpl), tm); xmlFree(tm); }
            for (xmlNodePtr fl = fdt ? fdt->children : NULL; fl; fl = fl->next) {
                if (fl->type != XML_ELEMENT_NODE || strcmp((const char*)fl->name, "File")) continue;
                char* toi = prop(fl, "TOI");
                if (toi) {
                    uint64_t v = strtoull(toi, NULL, 10);
                    int dup = 0;
                    for (int k = 0; k < e->n_init; k++) dup |= (e->init_toi[k] == v);
                    if (!dup && e->n_init < 8) e->init_toi[e->n_init++] = v;
                    xmlFree(toi);
                }
            }
            xmlNodePtr mi = child(child(src, "ContentInfo"), "MediaInfo");
            char* rid = prop(mi, "repId");
            char* ct = prop(mi, "contentType");
            if (rid) { scopy(e->rep_id, sizeof(e->rep_id), rid); xmlFree(rid); }
            if (ct)  { scopy(e->ctype, sizeof(e->ctype), ct); xmlFree(ct); }
        }
        if (dip) xmlFree(dip);
        if (dpt) xmlFree(dpt);
    }
    xmlFreeDoc(doc);
}

/* Find "<[prefix:]TAG ...>...</[prefix:]TAG>" in buf; returns start, sets *len */
static const char* find_doc(const char* buf, size_t n, const char* tag, size_t* len) {
    size_t tl = strlen(tag);
    for (const char* p = buf; (p = memchr(p, '<', n - (p - buf))) != NULL; p++) {
        const char* q = p + 1;
        const char* colon = NULL;
        for (const char* r = q; r < buf + n && (isalnum((unsigned char)*r) || *r == '-' || *r == '_' || *r == ':'); r++)
            if (*r == ':') colon = r;
        const char* name = colon ? colon + 1 : q;
        if ((size_t)(buf + n - name) > tl && !strncmp(name, tag, tl) &&
            (isspace((unsigned char)name[tl]) || name[tl] == '>')) {
            char close[80];
            snprintf(close, sizeof(close), "%s>", tag);
            const char* e = name;
            while ((e = memmem(e, n - (e - buf), close, strlen(close))) != NULL) {
                if (e - 1 >= buf && (e[-1] == '/' || e[-1] == ':')) {
                    *len = (size_t)(e + strlen(close) - p);
                    return p;
                }
                e++;
            }
            return NULL;
        }
        if ((size_t)(p - buf) + 1 >= n) break;
    }
    return NULL;
}

static void sls_object_complete(const char* ip, const char* port, const uint8_t* data, size_t len) {
    uint8_t* inflated = NULL;
    if (len > 2 && data[0] == 0x1f && data[1] == 0x8b) {
        z_stream zs = {0};
        if (inflateInit2(&zs, 15 + 32) == Z_OK) {
            size_t cap = len * 8 + 4096, out = 0;
            inflated = malloc(cap);
            zs.next_in = (Bytef*)data; zs.avail_in = (uInt)len;
            int rc = Z_OK;
            while (inflated && rc == Z_OK) {
                if (out == cap) {
                    if (cap >= MAX_SLS_OBJECT * 4) break;
                    uint8_t* g = realloc(inflated, cap * 2);
                    if (!g) break;
                    inflated = g; cap *= 2;
                }
                zs.next_out = inflated + out; zs.avail_out = (uInt)(cap - out);
                rc = inflate(&zs, Z_NO_FLUSH);
                out = cap - zs.avail_out;
            }
            inflateEnd(&zs);
            if (inflated) { data = inflated; len = out; }
        }
    }
    const char* text = (const char*)data;
    size_t dl;
    const char* d;
    if ((d = find_doc(text, len, "MPD", &dl)) != NULL) {
        Flow* f = get_flow(ip, port);
        if (f) parse_mpd_text(f, d, dl);
    }
    if ((d = find_doc(text, len, "S-TSID", &dl)) != NULL) {
        Flow* f = get_flow(ip, port);
        if (f) parse_stsid_text(f, d, dl);
    }
    free(inflated);
}

/* ------------------------------------------------------------------ media channels */

static Channel* get_channel(const char* ip, const char* port, uint32_t tsi) {
    if (g_last_ch >= 0) {
        Channel* c = &g_ch[g_last_ch];
        if (c->tsi == tsi && !strcmp(c->ip, ip) && !strcmp(c->port, port)) return c;
    }
    for (int i = 0; i < g_nch; i++)
        if (g_ch[i].tsi == tsi && !strcmp(g_ch[i].ip, ip) && !strcmp(g_ch[i].port, port)) {
            g_last_ch = i;
            return &g_ch[i];
        }
    if (g_nch == g_capch) {
        int nc = g_capch ? g_capch * 2 : 32;
        Channel* n = realloc(g_ch, nc * sizeof(Channel));
        if (!n) return NULL;
        g_ch = n; g_capch = nc;
    }
    Channel* c = &g_ch[g_nch];
    memset(c, 0, sizeof(*c));
    scopy(c->ip, sizeof(c->ip), ip);
    scopy(c->port, sizeof(c->port), port);
    c->tsi = tsi;
    g_last_ch = g_nch++;
    return c;
}

static Seg* get_seg(Channel* c, uint64_t toi) {
    if (c->n && toi <= c->max_toi) {                   /* usual case (new TOI > all seen) skips this */
        for (uint32_t i = c->n, k = 0; i-- > 0 && k < 64; k++)
            if (c->segs[i].toi == toi) return &c->segs[i];
        if (c->n > 64)
            for (uint32_t i = 0; i < c->n - 64; i++)
                if (c->segs[i].toi == toi) return &c->segs[i];
    }
    if (c->n >= MAX_SEGS_PER_CH) return NULL;
    if (c->n == c->cap) {
        uint32_t nc = c->cap ? c->cap * 2 : 64;
        Seg* n = realloc(c->segs, nc * sizeof(Seg));
        if (!n) return NULL;
        c->segs = n; c->cap = nc;
    }
    if (!c->n || toi > c->max_toi) c->max_toi = toi;
    c->segs[c->n] = (Seg){ toi, -1 };
    return &c->segs[c->n++];
}

/* tfdt from the start of a media segment (styp/sidx/prft/emsg/moof...) */
static int64_t find_tfdt(const uint8_t* b, size_t n, int depth) {
    size_t i = 0;
    while (i + 8 <= n) {
        uint64_t size = ((uint64_t)b[i] << 24) | (b[i+1] << 16) | (b[i+2] << 8) | b[i+3];
        const uint8_t* typ = b + i + 4;
        size_t hdr = 8;
        if (size == 1 && i + 16 <= n) {
            size = 0;
            for (int k = 0; k < 8; k++) size = (size << 8) | b[i + 8 + k];
            hdr = 16;
        } else if (size == 0) {
            size = n - i;
        }
        if (size < hdr) return -1;
        size_t end = (i + size > n) ? n : (size_t)(i + size);  /* box may run past the packet */
        if (!memcmp(typ, "tfdt", 4) && end - i >= hdr + 8) {
            const uint8_t* p = b + i + hdr;
            if (p[0] == 1 && end - i >= hdr + 12) {
                int64_t v = 0;
                for (int k = 0; k < 8; k++) v = (v << 8) | p[4 + k];
                return v;
            }
            return ((int64_t)p[4] << 24) | (p[5] << 16) | (p[6] << 8) | p[7];
        }
        if (depth < 2 && (!memcmp(typ, "moof", 4) || !memcmp(typ, "traf", 4))) {
            int64_t v = find_tfdt(b + i + hdr, end - i - hdr, depth + 1);
            if (v >= 0) return v;
        }
        if (!memcmp(typ, "mdat", 4)) return -1;
        i += (size_t)size;
    }
    return -1;
}

/* ------------------------------------------------------------------ feed */

void segtime_feed(const char* ip, const char* port, const uint8_t* p, int len) {
    if (g_frozen || !p || len < 12 || (p[0] >> 4) != 1) return;
    int C = (p[0] >> 2) & 3, S = p[1] >> 7, O = (p[1] >> 5) & 3, H = (p[1] >> 4) & 1;
    int close = p[1] & 1;
    int hlen = p[2] * 4;
    if (hlen < 8 || len < hlen + 4) return;
    int i = 4 + 4 * (C + 1);
    int n = 4 * S + 2 * H;
    uint64_t tsi = 0, toi = 0;
    for (int k = 0; k < n; k++) tsi = (tsi << 8) | p[i++];
    n = 4 * O + 2 * H;
    for (int k = 0; k < n; k++) toi = (toi << 8) | p[i++];
    size_t tol = 0;
    while (i < hlen) {
        int het = p[i], hel;
        if (het >= 128) {
            hel = 4;
            if (het == 194) tol = ((size_t)p[i+1] << 16) | (p[i+2] << 8) | p[i+3];
        } else {
            hel = p[i + 1] * 4;
            if (hel == 0 || i + hel > hlen) break;
            if ((het == 64 || het == 67) && hel >= 8) {
                tol = 0;
                for (int k = 0; k < 6; k++) tol = (tol << 8) | p[i + 2 + k];
            }
        }
        i += hel;
    }
    uint32_t off = ((uint32_t)p[hlen] << 24) | (p[hlen+1] << 16) | (p[hlen+2] << 8) | p[hlen+3];
    const uint8_t* data = p + hlen + 4;
    size_t dlen = (size_t)(len - hlen - 4);

    if (tsi == 0) {                                     /* SLS: reassemble whole object */
        Pending* o = NULL;
        for (int k = 0; k < MAX_PENDING_OBJS; k++)
            if (g_pend[k].buf && g_pend[k].toi == toi && !strcmp(g_pend[k].ip, ip) && !strcmp(g_pend[k].port, port)) {
                o = &g_pend[k]; break;
            }
        if (!o) {
            o = &g_pend[g_pend_next];
            g_pend_next = (g_pend_next + 1) % MAX_PENDING_OBJS;
            free(o->buf);
            memset(o, 0, sizeof(*o));
            scopy(o->ip, sizeof(o->ip), ip);
            scopy(o->port, sizeof(o->port), port);
            o->toi = toi;
            o->cap = 4096;
            o->buf = malloc(o->cap);
            if (!o->buf) return;
        }
        if (tol) o->tol = tol;
        if (close) o->closed = 1;
        if ((size_t)off + dlen > MAX_SLS_OBJECT) return;
        if (off + dlen > o->cap) {
            size_t nc = o->cap;
            while (nc < off + dlen) nc *= 2;
            uint8_t* g = realloc(o->buf, nc);
            if (!g) return;
            o->buf = g; o->cap = nc;
        }
        if (off <= o->contig) {                          /* extends the contiguous prefix */
            memcpy(o->buf + off, data, dlen);
            if (off + dlen > o->contig) o->contig = off + dlen;
        } else {
            return;                                      /* out of order: wait for a repeat */
        }
        size_t want = o->tol ? o->tol : (o->closed ? o->contig : 0);
        if (want && o->contig >= want) {
            sls_object_complete(ip, port, o->buf, want);
            free(o->buf);
            memset(o, 0, sizeof(*o));
        }
        return;
    }

    if (toi == 0) return;                               /* EFDT / non-media object */
    Channel* c = get_channel(ip, port, (uint32_t)tsi);
    if (!c) return;
    Seg* s = get_seg(c, toi);
    if (s && off == 0 && s->tfdt < 0) s->tfdt = find_tfdt(data, dlen, 0);
}

void segtime_prescan_ethernet_pcap(const uint8_t* pcap, size_t size) {
    size_t pos = 24;
    char ip[40], port[16];
    while (pos + 16 <= size) {
        uint32_t incl;
        memcpy(&incl, pcap + pos + 8, 4);
        if (pos + 16 + incl > size) break;
        const uint8_t* f = pcap + pos + 16;
        pos += 16 + incl;
        if (incl < 14 + 28 || f[12] != 0x08 || f[13] != 0x00) continue;
        const uint8_t* v4 = f + 14;
        if ((v4[0] >> 4) != 4 || v4[9] != 17) continue;
        if (((v4[6] << 8) | v4[7]) & 0x3fff) continue;      /* fragment */
        int ihl = (v4[0] & 15) * 4;
        int tot = (v4[2] << 8) | v4[3];
        if (tot > (int)incl - 14 || tot < ihl + 8) tot = (int)incl - 14;
        const uint8_t* u = v4 + ihl;
        int ulen = tot - ihl - 8;
        if (ulen <= 0) continue;
        snprintf(ip, sizeof(ip), "%u.%u.%u.%u", v4[16], v4[17], v4[18], v4[19]);
        snprintf(port, sizeof(port), "%u", (u[2] << 8) | u[3]);
        if (!strcmp(ip, "224.0.23.60")) continue;             /* LLS */
        segtime_feed(ip, port, u + 8, ulen);
    }
    g_frozen = 1;
}

/* ------------------------------------------------------------------ results */

static int seg_cmp_t(const void* a, const void* b) {
    const int64_t* x = a; const int64_t* y = b;
    return (x[0] > y[0]) - (x[0] < y[0]);
}

static int cmp_u64(const void* a, const void* b) {
    uint64_t x = *(const uint64_t*)a, y = *(const uint64_t*)b;
    return (x > y) - (x < y);
}

/* Segment numbers run on one by one, so a damaged TOI (a bit error the
 * capture kept) lands far from the rest: 14721948 read as 283157511 puts the
 * media's end in 2043. The run of numbers holding most segments, where no two
 * neighbours are more than STRAY_GAP apart, is kept; the rest are set aside. */
#define STRAY_GAP 10
static void main_run(const Channel* c, const Ls* ls, uint64_t* lo, uint64_t* hi) {
    *lo = 0; *hi = UINT64_MAX;
    uint64_t* n = malloc(c->n * sizeof(uint64_t));
    if (!n) return;
    uint32_t k = 0;
    for (uint32_t i = 0; i < c->n; i++) {
        int is_init = 0;
        for (int j = 0; j < ls->n_init; j++) is_init |= (ls->init_toi[j] == c->segs[i].toi);
        if (!is_init) n[k++] = c->segs[i].toi;
    }
    if (k) {
        qsort(n, k, sizeof(uint64_t), cmp_u64);
        uint32_t best_s = 0, best_len = 0;
        for (uint32_t s0 = 0, i = 1; i <= k; i++)
            if (i == k || n[i] - n[i - 1] > STRAY_GAP) {
                if (i - s0 > best_len) { best_len = i - s0; best_s = s0; }
                s0 = i;
            }
        *lo = n[best_s]; *hi = n[best_s + best_len - 1];
    }
    free(n);
}

static int compute(Flow* f, Rep* r, SegTimeResult* out) {
    if (!f->have_mpd || !r) return 0;
    Ls* ls = NULL;
    for (int i = 0; i < f->n_ls && !ls; i++) if (!strcmp(f->ls[i].rep_id, r->id)) ls = &f->ls[i];
    for (int i = 0; i < f->n_ls && !ls; i++) if (f->ls[i].tmpl[0] && strstr(f->ls[i].tmpl, r->id)) ls = &f->ls[i];
    if (!ls) return 0;
    Channel* c = NULL;
    for (int i = 0; i < g_nch; i++)
        if (g_ch[i].tsi == ls->tsi && !strcmp(g_ch[i].ip, ls->tsi_ip) && !strcmp(g_ch[i].port, ls->tsi_port)) {
            c = &g_ch[i]; break;
        }
    if (!c || c->n == 0) return 0;

    int uses_number = strstr(r->media, "$Number") != NULL;
    int64_t typ_d = r->duration;
    if (!typ_d && r->tl_n) {                            /* median segment duration */
        int64_t* ds = malloc(r->tl_n * sizeof(int64_t));
        if (ds) {
            for (uint32_t i = 0; i < r->tl_n; i++) ds[i] = r->tl[i].d;
            qsort(ds, r->tl_n, sizeof(int64_t), seg_cmp_t);
            typ_d = ds[r->tl_n / 2];
            free(ds);
        }
    }
    if (typ_d <= 0) return 0;

    memset(out, 0, sizeof(*out));
    out->tsi = ls->tsi;
    uint64_t run_lo = 0, run_hi = UINT64_MAX;
    if (uses_number) main_run(c, ls, &run_lo, &run_hi);
    scopy(out->kind, sizeof(out->kind), r->kind);
    int have = 0;
    int64_t t_min = 0, t_max = 0, d_last = typ_d;
    uint64_t n_min = UINT64_MAX, n_max = 0;
    double max_diff = 0;
    for (uint32_t i = 0; i < c->n; i++) {
        Seg* s = &c->segs[i];
        int is_init = 0;
        for (int k = 0; k < ls->n_init; k++) is_init |= (ls->init_toi[k] == s->toi);
        if (is_init) continue;
        if (s->toi < run_lo || s->toi > run_hi) { out->strays++; continue; }
        out->segments++;
        if (s->toi < n_min) n_min = s->toi;
        if (s->toi > n_max) n_max = s->toi;

        int have_num = 0;
        int64_t tn = 0, dn = typ_d;
        if (uses_number) {
            if (r->tl_n) {
                uint32_t best = 0; uint64_t bd = UINT64_MAX;
                for (uint32_t k = 0; k < r->tl_n; k++) {
                    uint64_t dd = r->tl[k].number > s->toi ? r->tl[k].number - s->toi : s->toi - r->tl[k].number;
                    if (dd < bd) { bd = dd; best = k; }
                    if (dd == 0) break;
                }
                tn = r->tl[best].t + ((int64_t)s->toi - (int64_t)r->tl[best].number) * typ_d;
                if (bd == 0) dn = r->tl[best].d;
            } else {
                tn = ((int64_t)s->toi - (int64_t)r->start_number) * r->duration + r->pto;
            }
            have_num = 1;
        }
        int64_t t;
        int from_tfdt;
        if (s->tfdt >= 0) {
            t = s->tfdt; from_tfdt = 1;
            if (have_num) {
                out->tfdt_checked++;
                int64_t diff = s->tfdt - tn;
                double ds = (double)diff / r->timescale;
                if (fabs(ds) > fabs(max_diff)) max_diff = ds;
                if (llabs(diff) * 2 < dn) out->tfdt_agree++;
            }
        } else if (have_num) {
            t = tn; from_tfdt = 0;
        } else {
            continue;
        }
        if (!have || t < t_min) { t_min = t; out->start_from_tfdt = from_tfdt; }
        if (!have || t > t_max) { t_max = t; d_last = dn; out->end_from_tfdt = from_tfdt; }
        have = 1;
    }
    if (!have) return 0;
    out->first_number = n_min;
    out->last_number = n_max;
    if (uses_number && n_max >= n_min) {
        uint64_t span = n_max - n_min + 1;
        out->gaps = span > out->segments ? (uint32_t)(span - out->segments) : 0;
    }
    out->tfdt_max_diff_s = max_diff;
    double base = f->ast + f->period_start;
    out->start_utc = base + (double)(t_min - r->pto) / r->timescale;
    out->end_utc = base + (double)(t_max + d_last - r->pto) / r->timescale;
    return 1;
}

int segtime_lookup(const char* sls_ip, const char* sls_port, const char* rep_id, SegTimeResult* out) {
    for (int i = 0; i < g_nfl; i++) {
        Flow* f = &g_fl[i];
        if (strcmp(f->ip, sls_ip) || strcmp(f->port, sls_port)) continue;
        for (int k = 0; k < f->n_reps; k++)
            if (!strcmp(f->reps[k].id, rep_id)) return compute(f, &f->reps[k], out);
    }
    return 0;
}

int segtime_capture_span(SegTimeResult* out, char* which, size_t which_len) {
    int found = 0;
    SegTimeResult r;
    for (int i = 0; i < g_nfl; i++) {
        Flow* f = &g_fl[i];
        for (int k = 0; k < f->n_reps; k++) {
            if (!compute(f, &f->reps[k], &r)) continue;
            if (!found || r.segments > out->segments ||
                (r.segments == out->segments && r.end_utc - r.start_utc > out->end_utc - out->start_utc)) {
                *out = r;
                if (which) snprintf(which, which_len, "%s:%s %s", f->ip, f->port, f->reps[k].id);
                found = 1;
            }
        }
    }
    return found;
}

void segtime_format_local(double t, char* buf, size_t n) {
    time_t s = (time_t)floor(t);
    int ms = (int)lround((t - floor(t)) * 1000.0);
    if (ms >= 1000) { s++; ms -= 1000; }
    struct tm tmv;
    localtime_r(&s, &tmv);
    char a[32], z[16];
    strftime(a, sizeof(a), "%Y-%m-%d %H:%M:%S", &tmv);
    strftime(z, sizeof(z), "%Z", &tmv);
    snprintf(buf, n, "%s.%03d %s", a, ms, z);
}

void segtime_free(void) {
    for (int i = 0; i < g_nch; i++) free(g_ch[i].segs);
    free(g_ch); g_ch = NULL; g_nch = g_capch = 0; g_last_ch = -1;
    for (int i = 0; i < g_nfl; i++) {
        for (int k = 0; k < g_fl[i].n_reps; k++) free(g_fl[i].reps[k].tl);
        free(g_fl[i].reps);
        free(g_fl[i].ls);
    }
    free(g_fl); g_fl = NULL; g_nfl = g_capfl = 0;
    for (int k = 0; k < MAX_PENDING_OBJS; k++) { free(g_pend[k].buf); g_pend[k].buf = NULL; }
    g_frozen = 0;
}
