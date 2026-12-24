#include "reimpl/asset_manager.h"
#include "utils/logger.h"

#include <pthread.h>
#include <malloc.h>
#include <cstring>
#include <cstdio>
#include <libc_bridge/libc_bridge.h>
#include <string>
#include <fcntl.h>
#include <psp2/io/dirent.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>


/*
 * cocos2d-x prepends its own resource root ("assets/") to the apk path we pass
 * to nativeSetApkPath(), so the engine ends up asking for things like
 *   assets/ux0:data/supercat//script/jsb_boot.js
 * Normalise any such name back to a path relative to DATA_PATH "assets/".
 */
static void normalize_asset_name(std::string &s) {
    const std::string root = DATA_PATH; /* ux0:data/supercat/ */

    size_t p;
    while ((p = s.find(root)) != std::string::npos)
        s.erase(0, p + root.size());

    while (s.rfind("assets/", 0) == 0)
        s.erase(0, 7);
    while (!s.empty() && s[0] == '/')
        s.erase(0, 1);

    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '/' && (out.empty() || out[out.size() - 1] == '/'))
            continue;
        out += s[i];
    }
    s = out;
}


/*
 * Asset index.
 *
 * cocos2d-x builds asset paths from its own search paths, which on this port
 * produces things like
 *     ux0:data/supercat/res/lyStartPage.ccbi        (no assets/)
 *     ux0:data/supercat/assets/res/res/x.ccbi       (doubled dir)
 *     ux0:data/supercat/veewo_logo.png              (no res/)
 * The list below is generated on the PC by m0/gen_asset_list.py, so matching a
 * request costs no I/O at all (a runtime directory walk hung in kernel I/O).
 */
#include "asset_list.h"


/* Hash set of asset *basenames* built once from the compiled-in list: a request
   whose file name is not in the set cannot exist, so we answer without touching
   the filesystem.  The engine probes "<name>.js" three times per script before
   trying "<name>.jsc"; those misses used to cost three card reads each. */
#define BN_BUCKETS 1024

static int16_t g_bn_head[BN_BUCKETS];   /* index+1 into sc_assets, 0 = empty */
static int16_t g_bn_next[SC_ASSET_COUNT];
static int g_bn_ready;

static unsigned bn_hash(const char *s) {
    unsigned h = 2166136261u;
    while (*s) { h ^= (unsigned char) *s++; h *= 16777619u; }
    return h;
}

static const char *bn_of(const char *path) {
    const char *b = strrchr(path, '/');
    return b ? b + 1 : path;
}

static void bn_build(void) {
    if (g_bn_ready)
        return;
    for (int i = 0; i < BN_BUCKETS; ++i) g_bn_head[i] = 0;
    /* fill backwards while prepending: every bucket chain ends up in ascending
       sc_assets order, so idx_find's tie-break (equal score AND equal length ->
       the first entry wins) gives exactly the same result as the old linear scan */
    for (int i = SC_ASSET_COUNT - 1; i >= 0; --i) {
        unsigned h = bn_hash(bn_of(sc_assets[i])) % BN_BUCKETS;
        g_bn_next[i] = g_bn_head[h];
        g_bn_head[h] = (int16_t) (i + 1);
    }
    g_bn_ready = 1;
}

static int bn_has(const char *path) {
    bn_build();
    const char *b = bn_of(path);
    unsigned h = bn_hash(b) % BN_BUCKETS;
    for (int e = g_bn_head[h]; e; e = g_bn_next[e - 1]) {
        if (strcmp(bn_of(sc_assets[e - 1]), b) == 0)
            return 1;
    }
    return 0;
}

/* is there an entry named exactly `name` at the top level of assets/ ? */
static int idx_has_root(const char *name) {
    bn_build();
    unsigned h = bn_hash(name) % BN_BUCKETS;
    for (int e = g_bn_head[h]; e; e = g_bn_next[e - 1]) {
        if (strcmp(sc_assets[e - 1], name) == 0)
            return 1;
    }
    return 0;
}

static const char *idx_find(const char *req) {
    if (!req || !req[0])
        return 0;
    const char *base = strrchr(req, '/');
    base = base ? base + 1 : req;
    if (!base[0])
        return 0;

    bn_build();
    const char *best = 0;
    int best_score = -1;
    size_t rlen = strlen(req);
    /* only entries with the same basename can match: walk that hash bucket
       instead of scanning all 1804 entries (same scoring/tie-break as before) */
    unsigned h = bn_hash(base) % BN_BUCKETS;
    for (int e = g_bn_head[h]; e; e = g_bn_next[e - 1]) {
        const char *c = sc_assets[e - 1];
        const char *cb = bn_of(c);
        if (strcmp(cb, base) != 0)
            continue;
        const char *r = req + rlen - 1;
        const char *cc = c + strlen(c) - 1;
        int score = 0;
        while (r >= req && cc >= c && *r == *cc) {
            if (*r == '/') ++score;
            --r; --cc;
        }
        if (score > best_score ||
            (score == best_score && best && strlen(c) < strlen(best))) {
            best_score = score;
            best = c;
        }
    }
    return best;
}

/* Small direct-mapped cache: raw request string -> resolved file path that
   actually opened.  The engine asks for the same static assets over and over
   (isFileExist probes, scene reloads), so a hit skips normalize + index + the
   failing fopen guesses and costs a single fopen.  `.o` objects live in the
   writable root and can be created at runtime, so they are never cached. */
#define RC_SLOTS 256
typedef struct { char *req; char *path; } rc_entry;
static rc_entry g_rc[RC_SLOTS];
static pthread_mutex_t g_rc_lock = PTHREAD_MUTEX_INITIALIZER;

static unsigned rc_hash(const char *s) {
    unsigned h = 2166136261u;
    while (*s) { h ^= (unsigned char) *s++; h *= 16777619u; }
    return h;
}

static int rc_lookup(const std::string &req, std::string &out) {
    rc_entry *e = &g_rc[rc_hash(req.c_str()) % RC_SLOTS];
    int hit = 0;
    pthread_mutex_lock(&g_rc_lock);
    if (e->req && e->path && strcmp(e->req, req.c_str()) == 0) {
        out = e->path;
        hit = 1;
    }
    pthread_mutex_unlock(&g_rc_lock);
    return hit;
}

static void rc_store(const std::string &req, const std::string &path) {
    char *nr = (char *) malloc(req.size() + 1);
    char *np = (char *) malloc(path.size() + 1);
    if (!nr || !np) { free(nr); free(np); return; }
    strcpy(nr, req.c_str());
    strcpy(np, path.c_str());
    rc_entry *e = &g_rc[rc_hash(req.c_str()) % RC_SLOTS];
    pthread_mutex_lock(&g_rc_lock);
    if (e->req && strcmp(e->req, req.c_str()) == 0) {
        free(e->path);
        e->path = np;
        free(nr);
    } else {
        free(e->req);
        free(e->path);
        e->req = nr;
        e->path = np;
    }
    pthread_mutex_unlock(&g_rc_lock);
}

typedef struct assetManager {
    int dummy = 0; // TODO: mb we will need to store something here in future
    pthread_mutex_t mLock;
} assetManager;

typedef struct aAsset {
    char * filename;
    FILE* f;
    size_t bytesRead;
    size_t fileSize;
    bool opened = false;
    unsigned long long rd_us = 0;      /* time spent inside AAsset_read */
    size_t rd_bytes = 0;
    int pack_fd = -1;                  /* >=0: data served from assetpack.dat */
    unsigned long long pack_off = 0;   /* entry data offset in the pack */
    unsigned long long pack_pos = 0;   /* current read position in the entry */
    const unsigned char *mem = nullptr; /* RAM-backed data (deferred .o saves / ttf cache) */
    size_t mem_len = 0;
    size_t mem_pos = 0;
} asset;

static AAssetManager * g_AAssetManager = nullptr;

AAssetManager * AAssetManager_create() {
    if (g_AAssetManager) return g_AAssetManager;

    assetManager am;

    pthread_mutex_init(&am.mLock, nullptr);

    g_AAssetManager = (AAssetManager *) malloc(sizeof(assetManager));
    memcpy(g_AAssetManager, &am, sizeof(assetManager));

    return g_AAssetManager;
}

/* cheap, I/O-free existence query used by the isFileExistInternal hook:
   every basename in the compiled-in asset list exists in assets/.
   NOTE 2026-12-23 19:xx: a "strict relative path" version of this broke
   the game badly: the engine's search path candidates are
   "ux0:data/supercat/<name>" (no res/), every asset then went through the
   ASSET FIXUP fallback (log flooded, boot frame 13.4s, later 8.8s).
   Reverted: basename answer is what the path resolution above relies on. */
extern "C" int sc_asset_known(const char *path) {
    if (!path || !path[0])
        return 0;
    size_t n = strlen(path);
    if (path[n - 1] == '/')
        return 0;
    if (strstr(path, ".o") != NULL)      /* writable data objects: real check */
        return 0;
    return bn_has(path) ? 1 : 0;
}

static FILE *aa_fopen_t(const char *p, unsigned long long *acc) {
    unsigned long long t = (unsigned long long) sceKernelGetProcessTimeWide();
    FILE *f = sceLibcBridge_fopen(p, "r");
    *acc += (unsigned long long) sceKernelGetProcessTimeWide() - t;
    return f;
}

/* ---- raw asset pack ---------------------------------------------------
   m0/gen_assetpack.py packs every non-PNG/non-MP3 file in assets/ into
   one file (ux0:data/supercat/assetpack.dat).  AAssetManager_open serves
   them with sceIoPread on one persistent fd, so the per-file FAT fopen
   (60-130ms cold on this card) disappears.  Misses fall through to the
   original resolution path unchanged. */
#define AP_PATH "ux0:data/supercat/assetpack.dat"
typedef struct __attribute__((packed)) {
    char magic[8];
    unsigned ver, count, index_off, index_size, names_off, names_size, data_off;
} ap_hdr;
typedef struct __attribute__((packed)) {
    unsigned name_off, name_len, data_off, size;
    unsigned r0, r1, r2, r3;
} ap_ent;

static int g_ap_state = 0;          /* 0 untried, 1 ready, -1 unavailable */
static SceUID g_ap_fd = -1;
static ap_ent *g_ap_ents = nullptr;
static char *g_ap_names = nullptr;
static unsigned g_ap_count = 0;
static int *g_ap_hash = nullptr;
static unsigned g_ap_hsize = 0;
static pthread_mutex_t g_ap_lock = PTHREAD_MUTEX_INITIALIZER;

static unsigned ap_fnv(const char *s, int len) {
    unsigned h = 2166136261u;
    for (int i = 0; i < len; ++i) { h ^= (unsigned char) s[i]; h *= 16777619u; }
    return h;
}

static int ap_init(void) {
    pthread_mutex_lock(&g_ap_lock);
    if (g_ap_state) {
        int r = g_ap_state == 1 ? 0 : -1;
        pthread_mutex_unlock(&g_ap_lock);
        return r;
    }
    g_ap_state = -1;
    SceUID fd = sceIoOpen(AP_PATH, SCE_O_RDONLY, 0);
    if (fd < 0) {
        l_warn("AP: assetpack missing");
        pthread_mutex_unlock(&g_ap_lock);
        return -1;
    }
    ap_hdr h;
    if (sceIoPread(fd, &h, sizeof h, 0) != (int) sizeof h || memcmp(h.magic, "SCAPACK1", 8) != 0
        || h.ver != 1 || h.count == 0 || h.count > 50000 || h.index_size != h.count * 32u
        || h.names_size == 0 || h.names_size > (8u << 20)) {
        l_warn("AP: bad header");
        sceIoClose(fd);
        pthread_mutex_unlock(&g_ap_lock);
        return -1;
    }
    g_ap_ents = (ap_ent *) malloc(h.index_size);
    g_ap_names = (char *) malloc(h.names_size + 1);
    if (!g_ap_ents || !g_ap_names
        || sceIoPread(fd, g_ap_ents, h.index_size, h.index_off) != (int) h.index_size
        || sceIoPread(fd, g_ap_names, h.names_size, h.names_off) != (int) h.names_size) {
        l_warn("AP: read index FAILED");
        if (g_ap_ents) { free(g_ap_ents); g_ap_ents = nullptr; }
        if (g_ap_names) { free(g_ap_names); g_ap_names = nullptr; }
        sceIoClose(fd);
        pthread_mutex_unlock(&g_ap_lock);
        return -1;
    }
    g_ap_names[h.names_size] = 0;
    g_ap_count = h.count;
    unsigned sz = 16;
    while (sz < g_ap_count * 2u) sz <<= 1;
    g_ap_hsize = sz;
    g_ap_hash = (int *) calloc(sz, sizeof(int));
    if (!g_ap_hash) {
        l_warn("AP: hash alloc FAILED");
        sceIoClose(fd);
        pthread_mutex_unlock(&g_ap_lock);
        return -1;
    }
    for (unsigned i = 0; i < g_ap_count; ++i) {
        ap_ent *e = &g_ap_ents[i];
        if (e->name_len == 0 || e->name_off + e->name_len > h.names_size) continue;
        unsigned hsh = ap_fnv(g_ap_names + e->name_off, (int) e->name_len) & (sz - 1);
        while (g_ap_hash[hsh]) hsh = (hsh + 1) & (sz - 1);
        g_ap_hash[hsh] = (int) i + 1;
    }
    g_ap_fd = fd;
    g_ap_state = 1;
    l_warn("AP: assetpack ok count=%u", g_ap_count);
    pthread_mutex_unlock(&g_ap_lock);
    return 0;
}

/* returns 1-based entry index or 0 */
static int ap_lookup(const char *name) {
    int nl = (int) strlen(name);
    if (nl <= 0 || nl > 240 || g_ap_state != 1) return 0;
    unsigned hsh = ap_fnv(name, nl) & (g_ap_hsize - 1);
    while (g_ap_hash[hsh]) {
        int i = g_ap_hash[hsh] - 1;
        ap_ent *e = &g_ap_ents[i];
        if ((int) e->name_len == nl && memcmp(g_ap_names + e->name_off, name, nl) == 0)
            return i + 1;
        hsh = (hsh + 1) & (g_ap_hsize - 1);
    }
    /* basename fallback: shortest full path wins (same idea as idx_find).
       sc_assets is sorted, and so is the pack, so equal-length ties agree. */
    const char *base = strrchr(name, '/'); base = base ? base + 1 : name;
    int bl = (int) strlen(base);
    int best = 0;
    for (unsigned i = 0; i < g_ap_count; ++i) {
        ap_ent *e = &g_ap_ents[i];
        const char *nm = g_ap_names + e->name_off;
        const char *b2 = strrchr(nm, '/'); b2 = b2 ? b2 + 1 : nm;
        if ((int) strlen(b2) == bl && memcmp(b2, base, bl) == 0) {
            if (!best || e->name_len < g_ap_ents[best - 1].name_len) best = (int) i + 1;
        }
    }
    return best;
}

/* ---- TTF data cache: FontFreeType::createFontObject reads the same 1MB ttf
   again for every new font size (13 reads = 1.3s in the 16:04 log).  Keep the
   file bytes in RAM after the first read. */
#define TT_N 16
static struct { char name[128]; unsigned char *data; unsigned size; } g_tt[TT_N];
static int g_tt_n;
static pthread_mutex_t g_tt_lock = PTHREAD_MUTEX_INITIALIZER;

static int tt_lookup(const char *name) {
    for (int i = 0; i < g_tt_n; ++i)
        if (g_tt[i].data && strcmp(g_tt[i].name, name) == 0) return i;
    return -1;
}

static int tt_load(const char *name, unsigned long long off, unsigned size) {
    if (g_tt_n >= TT_N || size == 0 || size > (2u << 20)) return -1;
    unsigned char *b = (unsigned char *) malloc(size);
    if (!b) return -1;
    if (sceIoPread(g_ap_fd, b, (SceSize) size, (SceOff) off) != (int) size) { free(b); return -1; }
    int i = g_tt_n++;
    strncpy(g_tt[i].name, name, sizeof(g_tt[i].name) - 1);
    g_tt[i].name[sizeof(g_tt[i].name) - 1] = 0;
    g_tt[i].data = b; g_tt[i].size = size;
    l_warn("AP: ttf cached %s %uKB", name, size / 1024);
    return i;
}

extern "C" int sc_save_latest_bn(const char *bn, const unsigned char **out, unsigned *len);

AAsset* AAssetManager_open(AAssetManager* mgr, const char* filename, int mode) {
    /* fast reject: nothing with this file name exists in the assets */
    if (filename && filename[0] && filename[strlen(filename) - 1] != '/'
        && !bn_has(filename) && !(strstr(filename, ".o") != NULL)) {
        /* data-root objects (.o) are not in the asset list; let them through */
        return NULL;
    }
    unsigned long long _at0 = (unsigned long long) sceKernelGetProcessTimeWide();
    unsigned long long _tf = 0, _tk = 0;   /* ms spent in fopen / in fseek probe */
    std::string raw = filename ? std::string(filename) : std::string();
    const std::string root = DATA_PATH;            /* ux0:data/supercat/ */
    bool absolute = (raw.compare(0, root.size(), root) == 0);

    std::string name = raw;
    normalize_asset_name(name);
    std::string assets_path = root + "assets/" + name;

    /* .o data objects live in the writable root and may be created at runtime */
    bool cacheable = !(name.size() > 2 && name.compare(name.size() - 2, 2, ".o") == 0);

    /* Try, in order:
       1. the path the engine asked for
       2. the same name inside assets/
       3. the writable data root (the game's own .o save/data objects)
       4. the compiled-in asset index (last resort)                        */
    std::string realp = absolute ? raw : assets_path;

    /* Requests of the form ux0:data/supercat//<bare-name> (what the engine's
       own root search path produces for most images/ccbi/scripts): opening the
       doubled-slash path never works, and assets/<bare-name> only exists for
       the 3 top-level entries (config.json/main.js/project.json) -- for main.js
       idx_find would pick script/debugger/main.js instead, so that one must
       still try assets/main.js first.  Everything else goes straight to the
       index/.o/.js fallbacks below. */
    bool dslash = absolute && raw.size() > root.size() && raw[root.size()] == '/';
    bool skip_direct = false;
    if (dslash) {
        realp = assets_path;
        skip_direct = (strchr(name.c_str(), '/') == nullptr) && !idx_has_root(name.c_str());
    }

    auto * a = new aAsset;
    a->bytesRead = 0;
    a->filename = nullptr;
    a->f = nullptr;
    a->pack_fd = -1;
    a->pack_off = 0;
    a->pack_pos = 0;
    a->mem = nullptr;
    a->mem_len = 0;
    a->mem_pos = 0;

    /* read-your-writes: a .o save may still be in the deferred queue */
    if (name.size() > 2 && name.compare(name.size() - 2, 2, ".o") == 0) {
        const unsigned char *sd = nullptr;
        unsigned sl = 0;
        const char *bn = strrchr(name.c_str(), '/');
        bn = bn ? bn + 1 : name.c_str();
        if (sc_save_latest_bn(bn, &sd, &sl) && sd && sl) {
            std::string fn = root + name;
            a->filename = (char *) malloc(fn.length() + 1);
            if (a->filename) {
                strcpy(a->filename, fn.c_str());
                a->fileSize = sl;
                a->mem = sd;
                a->mem_len = sl;
                a->mem_pos = 0;
                a->opened = true;
                l_warn("AP: .o from deferred save [%s] %uKB", bn, sl / 1024);
                return (AAsset *) a;
            }
        }
    }

    /* asset pack shortcut (non-PNG assets): serve straight from the pack */
    if (ap_init() == 0) {
        int _pe = ap_lookup(name.c_str());
        if (_pe) {
            ap_ent *e = &g_ap_ents[_pe - 1];
            std::string fn = root + "assets/" + std::string(g_ap_names + e->name_off, e->name_len);
            a->filename = (char *) malloc(fn.length() + 1);
            if (a->filename) {
                strcpy(a->filename, fn.c_str());
                a->fileSize = e->size;
                a->opened = true;
                a->pack_pos = 0;
                if (cacheable) rc_store(raw, fn);
                /* ttf bytes stay in RAM across font sizes */
                if (e->name_len > 4 && memcmp(g_ap_names + e->name_off + e->name_len - 4, ".ttf", 4) == 0) {
                    pthread_mutex_lock(&g_tt_lock);
                    int ti = tt_lookup(g_ap_names + e->name_off);
                    if (ti < 0) ti = tt_load(g_ap_names + e->name_off, e->data_off, e->size);
                    if (ti >= 0) {
                        a->mem = g_tt[ti].data;
                        a->mem_len = g_tt[ti].size;
                        a->mem_pos = 0;
                        a->pack_fd = -1;
                        a->pack_off = 0;
                        pthread_mutex_unlock(&g_tt_lock);
                        return (AAsset *) a;
                    }
                    pthread_mutex_unlock(&g_tt_lock);
                }
                a->pack_fd = g_ap_fd;
                a->pack_off = e->data_off;
                return (AAsset *) a;
            }
        }
    }

    /* resolved-path cache hit: one fopen and no search at all */
    std::string cached;
    if (cacheable && rc_lookup(raw, cached)) {
        a->filename = (char *) malloc(cached.length() + 1);
        strcpy(a->filename, cached.c_str());
#ifdef USE_SCELIBC_IO
        a->f = aa_fopen_t(a->filename, &_tf);
#else
        a->f = aa_fopen_t(a->filename, &_tf);
#endif
        if (!a->f) {
            free(a->filename);
            a->filename = nullptr;
        }
    }

    if (!a->f && !skip_direct) {
        a->filename = (char *) malloc(realp.length() + 1);
        strcpy(a->filename, realp.c_str());
#ifdef USE_SCELIBC_IO
        a->f = aa_fopen_t(a->filename, &_tf);
#else
        a->f = aa_fopen_t(a->filename, &_tf);
#endif
    }

    /* absolute request that missed: the file is usually under assets/ */
    if (!a->f && absolute && assets_path != realp) {
        free(a->filename);
        a->filename = (char *) malloc(assets_path.length() + 1);
        strcpy(a->filename, assets_path.c_str());
#ifdef USE_SCELIBC_IO
        a->f = aa_fopen_t(a->filename, &_tf);
#else
        a->f = aa_fopen_t(a->filename, &_tf);
#endif
    }

    /* the game's own data objects live in the writable root */
    if (!a->f && name.size() > 2 && name.compare(name.size() - 2, 2, ".o") == 0) {
        std::string alt = root + name;
        free(a->filename);
        a->filename = (char *) malloc(alt.length() + 1);
        strcpy(a->filename, alt.c_str());
#ifdef USE_SCELIBC_IO
        a->f = aa_fopen_t(a->filename, &_tf);
#else
        a->f = aa_fopen_t(a->filename, &_tf);
#endif
    }

    /* The APK ships most scripts as bytecode: a request for src/x.js must fall
       back to src/x.jsc (and vice versa).  Without this the engine silently
       skipped resource.jsc, leaving g_resources undefined and the scene empty. */
    if (!a->f && name.size() > 3) {
        std::string tryp = raw;
        std::string lower = tryp;
        for (auto &c : lower) c = (char) tolower(c);
        std::string alt2;
        if (lower.size() > 3 && lower.compare(lower.size() - 3, 3, ".js") == 0) {
            alt2 = tryp + "c";
        } else if (lower.size() > 4 && lower.compare(lower.size() - 4, 4, ".jsc") == 0) {
            alt2 = tryp.substr(0, tryp.size() - 1);
        }

        if (!alt2.empty()) {
            std::string full = absolute ? alt2 : (root + alt2);
            free(a->filename);
            a->filename = (char *) malloc(full.length() + 1);
            strcpy(a->filename, full.c_str());
#ifdef USE_SCELIBC_IO
            a->f = aa_fopen_t(a->filename, &_tf);
#else
            a->f = aa_fopen_t(a->filename, &_tf);
#endif
            if (!a->f && absolute) {
                /* absolute requests may also live under assets/ */
                std::string under = assets_path;
                if (!under.empty() && under.back() != '/')
                    under += '/';
                std::string base = raw.substr(raw.find_last_of('/') + 1);
                std::string under_full = under + "src/" + base;
                (void) under_full;
            }
            if (a->f)
                l_warn("ASSET JS/JSC: [%s] -> [%s]", raw.c_str(), alt2.c_str());
        }
    }

    /* last resort: the compiled-in asset index */
    if (!a->f) {
        const char *hit = idx_find(raw.c_str());
        if (hit) {
            std::string alt = root + "assets/" + hit;
            free(a->filename);
            a->filename = (char *) malloc(alt.length() + 1);
            strcpy(a->filename, alt.c_str());
#ifdef USE_SCELIBC_IO
            a->f = aa_fopen_t(a->filename, &_tf);
#else
            a->f = aa_fopen_t(a->filename, &_tf);
#endif
            if (a->f) {
                static int idx_logged = 0;
                if (++idx_logged <= 40)
                    l_warn("ASSET FIXUP: [%s] -> [%s]", raw.c_str(), alt.c_str());
            }
        }
    }

    if (a->f) {
        unsigned long long _tk0 = (unsigned long long) sceKernelGetProcessTimeWide();
        sceLibcBridge_fseek(a->f, 0, SEEK_END);
        a->fileSize = sceLibcBridge_ftell(a->f);
        sceLibcBridge_fseek(a->f, 0, SEEK_SET);
        _tk = (unsigned long long) sceKernelGetProcessTimeWide() - _tk0;
        a->opened = true;
    }

    if (!a->f) {
        /* The engine probes "<name>.js" before "<name>.jsc" for every module,
           so script probes are expected noise.  Everything else is a real
           missing asset and must be visible. */
        static int fail_logged = 0;
        bool is_probe = (name.size() > 3 && name.compare(name.size() - 3, 3, ".js") == 0)
                     || (name.size() > 4 && name.compare(name.size() - 4, 4, ".jsc") == 0);
        if (!is_probe && ++fail_logged <= 120)
            l_warn("MISSING ASSET: [%s] (also tried data root)", realp.c_str());
        free(a->filename);
        delete a;
        a = nullptr;
    } else {
        /* Log data/image assets (not scripts) so resource loading is visible. */
        bool is_data = (name.size() > 4 &&
                        (name.compare(name.size() - 4, 4, ".png") == 0 ||
                         name.compare(name.size() - 4, 4, ".jpg") == 0 ||
                         (name.size() > 5 && name.compare(name.size() - 5, 5, ".plist") == 0) ||
                         name.compare(name.size() - 4, 4, ".fnt") == 0));
        if (is_data) {
            static int ok_logged = 0;
            if (++ok_logged <= 120)
                l_warn("ASSET: [%s] %u bytes", realp.c_str(), (unsigned) a->fileSize);
        }
        if (cacheable) rc_store(raw, std::string(a->filename));
        a->opened = true;
    }

    if (a) {
        unsigned long long _at1 = (unsigned long long) sceKernelGetProcessTimeWide();
        unsigned _ms = (unsigned) ((_at1 - _at0) / 1000ull);
        if (_ms >= 20) l_warn("ASSETSLOW: [%s] %ums (f=%llums k=%llums rest=%llums)",
                              name.c_str(), _ms, _tf / 1000ull, _tk / 1000ull,
                              (unsigned long long) (_ms > (unsigned) (_tf / 1000ull + _tk / 1000ull)
                                  ? _ms - (unsigned) (_tf / 1000ull + _tk / 1000ull) : 0));
    }
    return (AAsset *) a;
}

void AAsset_close(AAsset* asset) {

    if (asset) {
        auto * a = (aAsset *) asset;
        if (a->rd_us / 1000ull >= 20)
            l_warn("ASSETRD: [%s] %llums %uKB", a->filename ? a->filename : "?",
                   a->rd_us / 1000ull, (unsigned) (a->rd_bytes / 1024));
        free(a->filename);
        if (a->opened && a->f) {
            sceLibcBridge_fclose(a->f);
        }
        delete a;
    }
}

int AAsset_read(AAsset* asset, void* buf, size_t count) {

    if (!asset) {
        return -1;
    }

    auto * a = (aAsset *) asset;

    if (!a->opened) {
        return -1;
    }

    if (a->mem) {
        size_t n = a->mem_len - a->mem_pos;
        if (n > count) n = count;
        if (n) memcpy(buf, a->mem + a->mem_pos, n);
        a->mem_pos += n;
        a->bytesRead += n;
        a->rd_bytes += n;
        return (int) n;
    }

    if (a->pack_fd >= 0) {
        unsigned long long _rt0 = (unsigned long long) sceKernelGetProcessTimeWide();
        int ret = (int) sceIoPread(a->pack_fd, buf, (SceSize) count,
                                   (SceOff) (a->pack_off + a->pack_pos));
        a->rd_us += (unsigned long long) sceKernelGetProcessTimeWide() - _rt0;
        if (ret > 0) {
            a->pack_pos += (unsigned int) ret;
            a->bytesRead += (size_t) ret;
            a->rd_bytes += (size_t) ret;
            return ret;
        }
        return ret < 0 ? -1 : 0;
    }

    unsigned long long _rt0 = (unsigned long long) sceKernelGetProcessTimeWide();
#ifdef USE_SCELIBC_IO
    size_t ret = sceLibcBridge_fread(buf, 1, count, a->f);
#else
    size_t ret = fread(buf, 1, count, a->f);
#endif
    a->rd_us += (unsigned long long) sceKernelGetProcessTimeWide() - _rt0;
    if (ret > 0) a->rd_bytes += ret;

    if (ret > 0) {
        a->bytesRead += ret;
        return (int) ret;
    } else {
#ifdef USE_SCELIBC_IO
        if (sceLibcBridge_feof(a->f)) {
#else
        if (feof(a->f)) {
#endif
            return 0;
        } else {
            return -1;
        }
    }
}

off_t AAsset_seek(AAsset* asset, off_t offset, int whence) {

    if (!asset) {
        return (off_t) -1;
    }

    auto * a = (aAsset *) asset;

    if (!a->opened) {
        return -1;
    }

    if (a->mem) {
        long long np;
        if (whence == SEEK_SET) np = (long long) offset;
        else if (whence == SEEK_CUR) np = (long long) a->mem_pos + (long long) offset;
        else if (whence == SEEK_END) np = (long long) a->fileSize + (long long) offset;
        else return (off_t) -1;
        if (np < 0) return (off_t) -1;
        if ((unsigned long long) np > (unsigned long long) a->mem_len) np = (long long) a->mem_len;
        a->mem_pos = (size_t) np;
        return (off_t) 0;
    }

    if (a->pack_fd >= 0) {
        long long np;
        if (whence == SEEK_SET) np = (long long) offset;
        else if (whence == SEEK_CUR) np = (long long) a->pack_pos + (long long) offset;
        else if (whence == SEEK_END) np = (long long) a->fileSize + (long long) offset;
        else return (off_t) -1;
        if (np < 0) return (off_t) -1;
        a->pack_pos = (unsigned long long) np;
        return (off_t) 0;
    }

#ifdef USE_SCELIBC_IO
    auto ret = (off_t) sceLibcBridge_fseek(a->f, offset, whence);
#else
    auto ret = (off_t) fseek(a->f, offset, whence);
#endif

    return ret;
}

off_t AAsset_getRemainingLength(AAsset* asset) {
    if (!asset) {
        return (off_t) -1;
    }

    auto * a = (aAsset *) asset;

    if (!a->opened) {
        return -1;
    }

    return (off_t)(a->fileSize - a->bytesRead);
}

off_t AAsset_getLength(AAsset* asset) {
    if (!asset) {
        return (off_t) -1;
    }

    auto * a = (aAsset *) asset;

    return (off_t)a->fileSize;
}

AAssetDir* AAssetManager_openDir(AAssetManager* mgr, const char* dirName) {
    l_warn("AAssetManager_openDir(%s): directory listing not supported", dirName ? dirName : "");
    return (AAssetDir *)strdup("dummy");
}

const char* AAssetDir_getNextFileName(AAssetDir* assetDir) {
    /* Must return NULL when the listing is exhausted: returning "" forever
       would spin cocos'FileUtils listFiles() in an infinite loop. */
    (void) assetDir;
    return NULL;
}

void AAssetDir_close(AAssetDir* assetDir) {
    l_error("UNIMPLEMENTED: AAssetDir_close");
    free(assetDir);
}

int AAsset_openFileDescriptor(AAsset* asset, off_t* outStart, off_t* outLength) {
    if (!asset) {
        l_warn("AAsset_openFileDescriptor(%p, %p, %p): asset is null", asset, outStart, outLength);
        return -1;
    }
    auto * a = (aAsset *) asset;
    if (outStart) *outStart = 0;
    if (outLength) *outLength = a->fileSize;
    if (a->opened) {
        if (a->opened && a->f) {
#ifdef USE_SCELIBC_IO
            sceLibcBridge_fclose(a->f);
#else
            fclose(a->f);
#endif
            a->f = nullptr;
        }
        a->opened = false;
    }
    int ret = open(a->filename, O_RDONLY);
    return ret;
}
