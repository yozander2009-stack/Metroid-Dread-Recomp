/* plugin.c - loads code mods (swr_plugin.h): <data>/mods/<mod>/plugin/*.dll (Windows) or *.so (Linux) of every
   enabled mod, in load order, and
   gives each its own SwrPluginApi. Menu tabs, the HUD and notices are drawn by dread_ui/ov.cpp (plugin_ui_* below);
   guest hooks are woven into the game code by setup (dread/plugin_hooks.py) and filled here. */
#include "../rt.h"
#include "swr_plugin.h"
#include "../lang_packs.h"
#include <stdarg.h>

#define MAXP 16
#define MAXCB 32
#define MAXSET 128

typedef struct {
    SwrPluginApi api;
    char name[128], dir[1200], ini[1500];
    void* lib;
    int nset; char* skey[MAXSET]; char* sval[MAXSET];
    char sown[MAXSET];   /* the key belongs in this plugin's file (0: a starting value from the mod's shared settings.ini) */
    char sret[4][512]; int sret_i;   /* setting_get results (a few calls in flight) */
} Plugin;

static Plugin g_pl[MAXP];
static int g_npl;
static PMutex g_plk;

typedef struct { void* fn; void* user; char title[64]; } Cb;
static Cb g_frame_cb[MAXCB], g_input_cb[MAXCB], g_exit_cb[MAXCB], g_tab_cb[MAXCB], g_hud_cb[MAXCB], g_key_cb[MAXCB];
static int g_nframe, g_ninput, g_nexit, g_ntab, g_nhud, g_nkey;
static volatile int g_hud_kb;

extern void* g_code_mod;
extern u8* g_mem;
extern char g_datadir[1024];
static char g_savedir[1100];

/* ---------------------------------------------------------------- per-plugin entries (the api has no context argument) */
static void pl_log(int k, const char* fmt, va_list a) {
    char b[2048]; vsnprintf(b, sizeof b, fmt, a);
    size_t n = strlen(b); while (n && (b[n - 1] == '\n' || b[n - 1] == '\r')) b[--n] = 0;
    LOG("%s: %s\n", g_pl[k].name, b);
}
static void set_load(Plugin* p, const char* path, int own) {
    FILE* f = fopen(path, "r"); if (!f) return;
    char l[1100];
    while (fgets(l, sizeof l, f) && p->nset < MAXSET) {
        size_t n = strlen(l); while (n && (l[n - 1] == '\n' || l[n - 1] == '\r')) l[--n] = 0;
        char* eq = strchr(l, '='); if (!eq || l[0] == '#' || l[0] == ';') continue;
        *eq = 0; int i = 0; while (i < p->nset && strcmp(p->skey[i], l)) i++;
        if (i < p->nset) continue;   /* the first one counts: the plugin's own file is read before the shared one */
        p->skey[i] = strdup(l); p->sval[i] = strdup(eq + 1); p->sown[i] = (char)own; p->nset++;
    }
    fclose(f);
}
static const char* pl_get(int k, const char* key, const char* def) {
    Plugin* p = &g_pl[k]; const char* r = def;
    pm_lock(&g_plk);
    for (int i = 0; i < p->nset; i++) if (!strcmp(p->skey[i], key)) { r = p->sval[i]; break; }
    if (r) { char* o = p->sret[p->sret_i++ & 3]; snprintf(o, 512, "%s", r); r = o; }
    pm_unlock(&g_plk);
    return r;
}
static void pl_set(int k, const char* key, const char* val) {
    Plugin* p = &g_pl[k];
    pm_lock(&g_plk);
    int i; for (i = 0; i < p->nset; i++) if (!strcmp(p->skey[i], key)) break;
    if (i == p->nset) { if (p->nset == MAXSET) { pm_unlock(&g_plk); return; } p->skey[p->nset++] = strdup(key); p->sval[i] = NULL; }
    free(p->sval[i]); p->sval[i] = strdup(val ? val : ""); p->sown[i] = 1;
    FILE* f = fopen(p->ini, "w");
    if (f) { for (int j = 0; j < p->nset; j++) if (p->sown[j]) fprintf(f, "%s=%s\n", p->skey[j], p->sval[j]); fclose(f); }
    pm_unlock(&g_plk);
}
static int pl_hook(int k, const char* name, SwrHookFn fn) {
    if (!g_code_mod) return -1;
    int (**tab)(CPU*) = (int (**)(CPU*))plat_dl_sym(g_code_mod, "swr_hook_fn");
    const char* const* names = (const char* const*)plat_dl_sym(g_code_mod, "swr_hook_names");
    if (!tab || !names) { WARN("%s: hook %s: the game code has no plugin hooks (run setup again)\n", g_pl[k].name, name); return -1; }
    char full[256]; snprintf(full, sizeof full, "%s/%s", g_pl[k].name, name);
    for (int i = 0; names[i]; i++) if (!strcmp(names[i], full)) { tab[i] = (int (*)(CPU*))fn; return 0; }
    WARN("%s: hook %s is not in the game code: the Play screen rebuilds it when the mod's hooks change\n", g_pl[k].name, name);
    return -1;
}
/* API 3: the front end's mod pages (dread_ui/fe_mods.cpp) do the work; a build without the front end has neither */
#ifdef SWR_HAVE_FRONTEND
extern void fe_open_url(const char* url);
extern int fe_mod_bug_report(const char* folder, const char* title, char* out, int n);
extern const char* fe_installed_version(void);
extern int fe_mod_code_ok(const char* folder);
#else
static int fe_mod_code_ok(const char* folder) { (void)folder; return 1; }   /* a developer build: there is no Play screen to ask on */
static const char* fe_installed_version(void) { return ""; }
static void fe_open_url(const char* url) { (void)url; }
static int fe_mod_bug_report(const char* folder, const char* title, char* out, int n) { (void)folder; (void)title; (void)out; (void)n; return 0; }
#endif
static char g_bug_zip[MAXP][1200];
static const char* pl_bug(int k, const char* title) {
    if (!fe_mod_bug_report(g_pl[k].name, title, g_bug_zip[k], sizeof g_bug_zip[k])) { WARN("%s: bug report could not be written\n", g_pl[k].name); return NULL; }
    LOG("%s: bug report %s\n", g_pl[k].name, g_bug_zip[k]);
    return g_bug_zip[k];
}
#define SLOT(k) \
    static void log_##k(const char* f, ...) { va_list a; va_start(a, f); pl_log(k, f, a); va_end(a); } \
    static const char* get_##k(const char* key, const char* def) { return pl_get(k, key, def); } \
    static void set_##k(const char* key, const char* v) { pl_set(k, key, v); } \
    static int hook_##k(const char* n, SwrHookFn fn) { return pl_hook(k, n, fn); } \
    static const char* bug_##k(const char* t) { return pl_bug(k, t); }
SLOT(0) SLOT(1) SLOT(2) SLOT(3) SLOT(4) SLOT(5) SLOT(6) SLOT(7) SLOT(8) SLOT(9) SLOT(10) SLOT(11) SLOT(12) SLOT(13) SLOT(14) SLOT(15)
#undef SLOT
#define E(k) { log_##k, get_##k, set_##k, hook_##k, bug_##k }
static const struct { void (*log)(const char*, ...); const char* (*get)(const char*, const char*); void (*set)(const char*, const char*);
                      int (*hook)(const char*, SwrHookFn); const char* (*bug)(const char*); } SLOTS[MAXP] = {
    E(0), E(1), E(2), E(3), E(4), E(5), E(6), E(7), E(8), E(9), E(10), E(11), E(12), E(13), E(14), E(15) };
#undef E

/* ---------------------------------------------------------------- shared entries */
static void add_cb(Cb* list, int* n, void* fn, void* user, const char* title) {
    if (!fn) return;
    pm_lock(&g_plk);
    if (*n < MAXCB) { list[*n].fn = fn; list[*n].user = user; snprintf(list[*n].title, sizeof list[*n].title, "%s", title ? title : ""); (*n)++; }
    pm_unlock(&g_plk);
}
static void api_on_frame(SwrFn fn, void* u) { add_cb(g_frame_cb, &g_nframe, (void*)fn, u, 0); }
static void api_on_input(SwrPadFn fn, void* u) { add_cb(g_input_cb, &g_ninput, (void*)fn, u, 0); }
static void api_on_exit(SwrFn fn, void* u) { add_cb(g_exit_cb, &g_nexit, (void*)fn, u, 0); }
static void api_menu_tab(const char* title, SwrUiFn fn, void* u) { add_cb(g_tab_cb, &g_ntab, (void*)fn, u, title); }
static void api_hud(SwrUiFn fn, void* u) { add_cb(g_hud_cb, &g_nhud, (void*)fn, u, 0); }
static void api_hud_keyboard(int on) { g_hud_kb = on != 0; }
static void api_on_key(SwrKeyFn fn, void* u) { add_cb(g_key_cb, &g_nkey, (void*)fn, u, 0); }
extern void ov_notice(const char* text, float seconds);   /* dread_ui/ov.cpp (stub.c without the front end) */
extern int ov_is_open(void);
static int api_menu_is_open(void) { return ov_is_open(); }
extern int backend_window_focused(void);   /* each backend_*.c: 1 while the game's window has the focus */
extern int ov_image_create(const unsigned char* rgba, int w, int h);   /* dread_ui/ov.cpp (stub.c: none) */
extern void ov_image_free(int id);
extern void ov_menu_open(const char* tab, const char* page);
static int api_image_create(const uint8_t* rgba, int w, int h) { return ov_image_create(rgba, w, h); }

/* ---------------------------------------------------------------- loading */
/* a fan translation's mod folder (lang_packs.h), whose files apply only with its language (svc_fs.c lang_pack_apply): its
   plugin too, so it is not among the enabled mods below but comes last, when its language is chosen */
extern int g_opt_lang;
static int lang_mod(const char* name) { return lang_pack_named(name) != NULL; }
static int enabled_mods(const char* root, char names[][128], int max) {
    int n = 0; char lo[1300]; snprintf(lo, sizeof lo, "%s/load_order.txt", root);
    FILE* f = fopen(lo, "r");
    if (f) {   /* the same rules as the RomFS mods (svc_fs.c romfs_apply_mods): listed, not '#' or '-' */
        char line[600];
        while (fgets(line, sizeof line, f) && n < max) {
            char* s = line; while (*s == ' ' || *s == '\t') s++;
            size_t k = strlen(s); while (k && (s[k - 1] == '\n' || s[k - 1] == '\r' || s[k - 1] == ' ')) s[--k] = 0;
            if (!*s || *s == '#' || *s == '-' || lang_mod(s)) continue;
            snprintf(names[n++], 128, "%s", s);
        }
        fclose(f); return n;
    }
    PDir d; if (plat_dir_open(&d, root)) return 0;
    while (plat_dir_next(&d) && n < max) if (d.is_dir && strcmp(d.name, ".") && strcmp(d.name, "..") && !lang_mod(d.name)) snprintf(names[n++], 128, "%s", d.name);
    plat_dir_close(&d);
    for (int i = 1; i < n; i++) for (int j = i; j > 0 && strcmp(names[j - 1], names[j]) > 0; j--) { char t[128]; memcpy(t, names[j], 128); memcpy(names[j], names[j - 1], 128); memcpy(names[j - 1], t, 128); }
    return n;
}

/* what a plugin registers: taken before its init and put back when it declines, so none of it stays behind */
typedef struct { int n[6], hud_kb, nhook; int (*hook[256])(CPU*); } Regs;   /* 256: MAX_HOOKS in dread/plugin_hooks.py */
static void regs(Regs* r, int back) {
    int* const c[6] = { &g_nframe, &g_ninput, &g_nexit, &g_ntab, &g_nhud, &g_nkey };
    int (**tab)(CPU*) = g_code_mod ? (int (**)(CPU*))plat_dl_sym(g_code_mod, "swr_hook_fn") : NULL;
    const char* const* names = g_code_mod ? (const char* const*)plat_dl_sym(g_code_mod, "swr_hook_names") : NULL;
    pm_lock(&g_plk);
    for (int i = 0; i < 6; i++) { if (back) *c[i] = r->n[i]; else r->n[i] = *c[i]; }
    if (back) g_hud_kb = r->hud_kb; else r->hud_kb = g_hud_kb;
    if (!back) { r->nhook = 0; if (tab && names) while (r->nhook < 256 && names[r->nhook]) r->nhook++; }
    for (int i = 0; i < r->nhook; i++) { if (back) tab[i] = r->hook[i]; else r->hook[i] = tab[i]; }
    pm_unlock(&g_plk);
}

/* h, init: the library, opened by plugins_load. several: the mod has more than one plugin, each with its own settings
   file (they used to share settings.ini, and each save dropped what the other had written) */
static void load_one(const char* root, const char* mod, const char* file, void* h, SwrPluginInit init, int several) {
    if (g_npl >= MAXP) { WARN("plugins: more than %d, %s/%s not loaded\n", MAXP, mod, file); return; }
    int k = g_npl;
    Plugin* p = &g_pl[k]; memset(p, 0, sizeof *p);
    snprintf(p->name, sizeof p->name, "%s", mod);
    snprintf(p->dir, sizeof p->dir, "%s/%s/", root, mod);
    char shared[1300]; snprintf(shared, sizeof shared, "%ssettings.ini", p->dir);
    const char* dot = strrchr(file, '.'); int stem = dot ? (int)(dot - file) : (int)strlen(file);
    snprintf(p->ini, sizeof p->ini, "%ssettings-%.*s.ini", p->dir, stem, file);
    FILE* f = several ? NULL : fopen(p->ini, "r");   /* one plugin now, but it has its own file from when there were more */
    if (f) fclose(f);
    if (several || f) { set_load(p, p->ini, 1); set_load(p, shared, 0); }   /* the shared file only gives starting values */
    else { snprintf(p->ini, sizeof p->ini, "%s", shared); set_load(p, p->ini, 1); }
    SwrPluginApi* a = &p->api;
    a->size = sizeof *a; a->version = SWR_PLUGIN_API_VERSION;
#ifdef SWR_VERSION
    a->runtime_version = SWR_VERSION;
#else
    { const char* v = fe_installed_version(); a->runtime_version = v && *v ? v : "dev"; }   /* release builds: the installed version */
#endif
    a->game_version = "2.1.0"; a->mod_name = p->name; a->mod_dir = p->dir; a->data_dir = g_datadir; a->save_dir = g_savedir;
    a->log = SLOTS[k].log; a->setting_get = SLOTS[k].get; a->setting_set = SLOTS[k].set;
    a->guest_mem = g_mem; a->hook = SLOTS[k].hook;
    a->on_frame = api_on_frame; a->on_input = api_on_input; a->on_exit = api_on_exit;
    a->menu_tab = api_menu_tab; a->hud = api_hud; a->notice = ov_notice; a->hud_keyboard = api_hud_keyboard; a->menu_is_open = api_menu_is_open;
    a->on_key = api_on_key;
    a->open_url = fe_open_url; a->bug_report = SLOTS[k].bug;
    a->window_focused = backend_window_focused;
    a->image_create = api_image_create; a->image_free = ov_image_free; a->menu_open = ov_menu_open;
    p->lib = h; g_npl++;
    static Regs before; regs(&before, 0);
    const char* msg = NULL;
    int r = init(a, SWR_PLUGIN_API_VERSION, &msg);
    if (r) {
        WARN("plugins: %s declined to load (%d): %s\n", mod, r, msg ? msg : "no reason given");
        ov_notice(msg ? msg : "A mod's plugin could not start", 8.f);
        regs(&before, 1);
        for (int i = 0; i < p->nset; i++) { free(p->skey[i]); free(p->sval[i]); }
        p->nset = 0; g_npl--;   /* the next plugin takes the slot. The library stays in memory: a thread it started would crash without it */
        return;
    }
    LOG("plugins: %s/%s loaded\n", mod, file);
}

void plugins_load(void) {
    pm_init(&g_plk);
    snprintf(g_savedir, sizeof g_savedir, "%s", path_dir(SP_SAVES));   /* <data>/save/ unless --saves-dir / SWR_USER_DIR moved it (paths.inc) */
    char root[1200]; snprintf(root, sizeof root, "%smods", g_datadir);
    if (!plat_is_dir(root)) return;
    static char names[64][128]; int n = enabled_mods(root, names, 64);
    for (int i = 0; i < LANG_PACK_N; i++) {
        const LangPack* k = &LANG_PACKS[i]; char pd[1400]; snprintf(pd, sizeof pd, "%s/%s/plugin", root, k->folder);
        if (!plat_is_dir(pd)) continue;
        if (lang_pack_of(g_opt_lang) != k) LOG("plugins: %s not loaded: its language is not the chosen one\n", k->folder);
        else if (n < 64) snprintf(names[n++], 128, "%s", k->folder);
    }
    for (int i = 0; i < n; i++) {
        char pd[1400]; snprintf(pd, sizeof pd, "%s/%s/plugin", root, names[i]);
        if (!plat_is_dir(pd)) continue;
        PDir d; if (plat_dir_open(&d, pd)) continue;
        char files[16][256]; int nf = 0;
        while (plat_dir_next(&d) && nf < 16) {
            size_t l = strlen(d.name);
#ifdef _WIN32
            if (!d.is_dir && l > 4 && !_stricmp(d.name + l - 4, ".dll")) snprintf(files[nf++], 256, "%s", d.name);
#else
            if (!d.is_dir && l > 3 && !strcmp(d.name + l - 3, ".so")) snprintf(files[nf++], 256, "%s", d.name);
#endif
        }
        plat_dir_close(&d);
        if (nf && !fe_mod_code_ok(names[i])) {   /* asked about before the game starts (dread_ui/fe.cpp); this is for a start that never showed the question */
            WARN("plugins: %s not loaded: its program code has not been allowed on the Play screen (or a file of it can't be read)\n", names[i]);
            if (!lang_mod(names[i])) ov_notice("A mod's program code was not loaded: the Play screen asks about it when you press PLAY there", 10.f);
            continue;
        }
        void* h[16]; SwrPluginInit init[16]; int np = 0;
        for (int j = 0; j < nf; j++) {
            char path[1700]; snprintf(path, sizeof path, "%s/%s", pd, files[j]); init[j] = NULL;
            if (!(h[j] = plat_dl_open(path))) { WARN("plugins: %s/%s could not be loaded\n", names[i], files[j]); continue; }
            if (!(init[j] = (SwrPluginInit)plat_dl_sym(h[j], "swr_plugin_init"))) { WARN("plugins: %s/%s has no swr_plugin_init\n", names[i], files[j]); continue; }
            np++;
        }
        for (int j = 0; j < nf; j++) if (init[j]) load_one(root, names[i], files[j], h[j], init[j], np > 1);
    }
    if (g_npl) LOG("plugins: %d loaded\n", g_npl);
}

/* ---------------------------------------------------------------- called by the runtime */
void plugins_frame(void) { for (int i = 0; i < g_nframe; i++) ((SwrFn)g_frame_cb[i].fn)(g_frame_cb[i].user); }
void plugins_exit(void) { static int done; if (done) return; done = 1; for (int i = 0; i < g_nexit; i++) ((SwrFn)g_exit_cb[i].fn)(g_exit_cb[i].user); }
/* 1: the game gets no input this poll (a plugin took it, or the HUD has the keyboard) */
int plugins_input(PadState* s) {
    int block = g_hud_kb;
    if (g_ninput) {
        SwrPad p = { sizeof(SwrPad), s->buttons, s->lx, s->ly, s->rx, s->ry };
        for (int i = 0; i < g_ninput; i++) if (((SwrPadFn)g_input_cb[i].fn)(&p, g_input_cb[i].user)) block = 1;
        if (!block) { s->buttons = p.buttons; s->lx = p.lx; s->ly = p.ly; s->rx = p.rx; s->ry = p.ry; }
    }
    return block;
}

/* for dread_ui/ov.cpp (render thread) */
int plugin_tab_count(void) { return g_ntab; }
const char* plugin_tab_title(int i) { return i >= 0 && i < g_ntab ? g_tab_cb[i].title : ""; }
void plugin_tab_draw(int i, const SwrUi* ui) { if (i >= 0 && i < g_ntab) ((SwrUiFn)g_tab_cb[i].fn)(ui, g_tab_cb[i].user); }
int plugin_hud_count(void) { return g_nhud; }
void plugin_hud_draw(const SwrUi* ui) { for (int i = 0; i < g_nhud; i++) ((SwrUiFn)g_hud_cb[i].fn)(ui, g_hud_cb[i].user); }
int plugin_hud_keyboard(void) { return g_hud_kb; }
/* for dread_ui/ov.cpp (window thread): a key pressed while the menu is closed; 1 = a plugin took it */
int plugin_key(int key) { for (int i = 0; i < g_nkey; i++) if (((SwrKeyFn)g_key_cb[i].fn)(key, g_key_cb[i].user)) return 1; return 0; }
