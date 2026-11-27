/* curlsim: the step simulator for the curl machine.
 *
 * Runs the machine the way the real driver does - "curl -K next.cfg" in a
 * loop - except that "curl" is this program's interpreter for the
 * documented subset of curl's config language, and every file lives in RAM.
 * It executes the *same* tpl/ and lut/ files (from the generator's bundle,
 * hash-checked) and fails loudly on anything outside the subset.
 *
 * Optional lockstep: the reference RV32I core runs alongside, and registers,
 * pc and every written word are compared after every step.
 *
 *   curlsim --bundle B --elf E [--wad W] [--lockstep] [--test]
 *           [--max-steps N] [--frames N] [--frames-out DIR] [--stats FILE]
 *           [--dump-state DIR] [--handoff-frame N] [--load-state DIR]
 *           [--save FILE] [--resume FILE] [--trace-every N] [--quiet]
 *
 * --save FILE writes the machine state at the end of the run to one file,
 * and --resume FILE continues from it (no --elf needed), so a long run can
 * be extended later instead of rerun from boot. After --resume, frame
 * numbers are absolute: --frames N still means "stop once the machine has
 * produced N frames", and the stats file's step_at_frame_end counts from
 * boot. --max-steps counts the steps of this run only.
 *
 * The subset (see docs/design.md) - one config = one curl process:
 *   silent | show-error | globoff                      (no parameter)
 *   variable / expand-variable "NAME[RANGE](@PATH|=TEXT)"
 *   url / expand-url "file:///proc/self/cwd/PATH"     (exactly one)
 *   output / expand-output "PATH"                      (exactly one)
 *   write-out / expand-write-out "(%output{PATH}TEXT)*" (at most one)
 * Expansions are {{NAME}} of a variable defined earlier in the same config.
 */
#define _GNU_SOURCE
#include "../emu/machine.h"
#include "sha256.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <sys/stat.h>
#include <time.h>
#include <sys/wait.h>
#include <unistd.h>

/* ------------------------------------------------------------------------ */
/* diagnostics                                                              */

static uint64_t g_step;
static const char *g_tpl = "-";

__attribute__((noreturn, format(printf, 1, 2))) static void die(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "curlsim: step %llu (%s): ", (unsigned long long)g_step, g_tpl);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
    exit(4);
}

static void *xmalloc(size_t n)
{
    void *p = malloc(n ? n : 1);
    if (!p) {
        perror("malloc");
        exit(1);
    }
    return p;
}

/* ------------------------------------------------------------------------ */
/* in-memory file system                                                    */

struct ent {
    char *key;
    uint32_t klen;
    uint32_t len, cap;
    uint64_t hash;
    char *data;      /* file contents (not NUL-terminated); NULL for dirs */
    uint8_t isdir, owned;
    struct ent *src; /* next.cfg: the template entry it was copied from */
    void *compiled;  /* templates: compiled program */
    /* directory trie: two-hex-digit names are indexed directly, other
     * names through a small table keyed by the packed basename */
    struct ent **hex;
    struct ent **named;
    uint32_t nnamed, ncap;
    uint64_t bkey;   /* first 8 bytes of the basename, zero padded */
    uint32_t blen;
    uint8_t hasnul;
    uint8_t dirty;   /* spot checks: written since the last sync */
    char ibuf[16];   /* small files (every word) live inside the entry */
};

static inline uint64_t pack8(const char *b, size_t n)
{
    uint64_t k = 0;
    memcpy(&k, b, n < 8 ? n : 8);
    return k;
}
static inline uint64_t nhash(uint64_t k, size_t n) { return (k ^ n) * 0x9e3779b97f4a7c15ull >> 17; }

static inline void ent_set(struct ent *e, const char *d, size_t len)
{
    if (len <= sizeof e->ibuf) {
        if (e->owned)
            free(e->data);
        e->owned = 0;
        e->data = e->ibuf;
    } else if (!e->owned || e->cap < len) {
        if (e->owned)
            free(e->data);
        e->cap = (uint32_t)len;
        e->data = malloc(len);
        e->owned = 1;
    }
    memmove(e->data, d, len);
    e->len = (uint32_t)len;
    e->src = NULL;
    e->hasnul = memchr(d, 0, len) != NULL;
}

static inline void ent_share(struct ent *e, struct ent *src)
{
    if (e->owned)
        free(e->data);
    e->owned = 0;
    e->data = src->data;
    e->len = src->len;
    e->cap = 0;
    e->src = src;
    e->hasnul = src->hasnul;
}

static struct ent g_root = {.key = "", .isdir = 1};

static struct ent **g_tab;
static uint64_t g_cap, g_count;

static inline uint64_t hash_bytes(const char *s, size_t n)
{
    uint64_t h = 0x9e3779b97f4a7c15ull ^ n;
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        uint64_t w;
        memcpy(&w, s + i, 8);
        h = (h ^ w) * 0xff51afd7ed558ccdull;
        h ^= h >> 32;
    }
    uint64_t w = 0;
    memcpy(&w, s + i, n - i);
    h = (h ^ w) * 0xc4ceb9fe1a85ec53ull;
    h ^= h >> 29;
    return h;
}

static void fs_grow(void)
{
    uint64_t ncap = g_cap ? g_cap * 2 : (1u << 22);
    struct ent **nt = calloc(ncap, sizeof *nt);
    if (!nt) {
        perror("calloc");
        exit(1);
    }
    for (uint64_t i = 0; i < g_cap; i++) {
        struct ent *e = g_tab[i];
        if (!e)
            continue;
        uint64_t j = e->hash & (ncap - 1);
        while (nt[j])
            j = (j + 1) & (ncap - 1);
        nt[j] = e;
    }
    free(g_tab);
    g_tab = nt;
    g_cap = ncap;
}

static inline struct ent *fs_hget(const char *k, size_t n)
{
    uint64_t h = hash_bytes(k, n), j = h & (g_cap - 1);
    for (;;) {
        struct ent *e = g_tab[j];
        if (!e)
            return NULL;
        if (e->hash == h && e->klen == n && !memcmp(e->key, k, n))
            return e;
        j = (j + 1) & (g_cap - 1);
    }
}

static const int8_t HEXV[256] = {
    ['0'] = 1, ['1'] = 2, ['2'] = 3, ['3'] = 4, ['4'] = 5, ['5'] = 6, ['6'] = 7, ['7'] = 8, ['8'] = 9,
    ['9'] = 10, ['a'] = 11, ['b'] = 12, ['c'] = 13, ['d'] = 14, ['e'] = 15, ['f'] = 16,
};

static inline int hexname(const char *b, size_t n)
{
    return n == 2 && HEXV[(unsigned char)b[0]] && HEXV[(unsigned char)b[1]]
               ? (HEXV[(unsigned char)b[0]] - 1) * 16 + HEXV[(unsigned char)b[1]] - 1
               : -1;
}

static inline const char *basename_of(const struct ent *e, size_t *n)
{
    const char *b = e->key + e->klen;
    while (b > e->key && b[-1] != '/')
        b--;
    *n = e->key + e->klen - b;
    return b;
}

static inline struct ent *named_find(struct ent *d, const char *b, size_t n)
{
    if (!d->ncap)
        return NULL;
    uint64_t k = pack8(b, n), j = nhash(k, n) & (d->ncap - 1);
    for (;;) {
        struct ent *e = d->named[j];
        if (!e)
            return NULL;
        if (e->bkey == k && e->blen == n && (n <= 8 || !memcmp(e->key + e->klen - n, b, n)))
            return e;
        j = (j + 1) & (d->ncap - 1);
    }
}

static void named_add(struct ent *d, struct ent *e)
{
    if ((d->nnamed + 1) * 2 > d->ncap) {
        uint32_t nc = d->ncap ? d->ncap * 2 : 8;
        struct ent **nt = calloc(nc, sizeof *nt);
        for (uint32_t i = 0; i < d->ncap; i++)
            if (d->named[i]) {
                uint64_t j = nhash(d->named[i]->bkey, d->named[i]->blen) & (nc - 1);
                while (nt[j])
                    j = (j + 1) & (nc - 1);
                nt[j] = d->named[i];
            }
        free(d->named);
        d->named = nt;
        d->ncap = nc;
    }
    uint64_t j = nhash(e->bkey, e->blen) & (d->ncap - 1);
    while (d->named[j])
        j = (j + 1) & (d->ncap - 1);
    d->named[j] = e;
    d->nnamed++;
}

/* Path lookup through the directory trie (the hot path). */
static inline struct ent *fs_get(const char *k, size_t n)
{
    struct ent *cur = &g_root;
    size_t i = 0;
    for (;;) {
        size_t j = i;
        while (j < n && k[j] != '/')
            j++;
        int x = hexname(k + i, j - i);
        struct ent *c = x >= 0 ? (cur->hex ? cur->hex[x] : NULL) : named_find(cur, k + i, j - i);
        if (!c)
            return NULL;
        if (j == n)
            return c;
        cur = c;
        i = j + 1;
    }
}

static struct ent *fs_insert(const char *k, size_t n)
{
    if ((g_count + 1) * 2 > g_cap)
        fs_grow();
    uint64_t h = hash_bytes(k, n), j = h & (g_cap - 1);
    while (g_tab[j]) {
        struct ent *e = g_tab[j];
        if (e->hash == h && e->klen == n && !memcmp(e->key, k, n))
            return e;
        j = (j + 1) & (g_cap - 1);
    }
    struct ent *e = calloc(1, sizeof *e);
    e->key = xmalloc(n + 1);
    memcpy(e->key, k, n);
    e->key[n] = 0;
    e->klen = (uint32_t)n;
    e->hash = h;
    g_tab[j] = e;
    g_count++;
    /* link into the parent directory */
    size_t pl = n;
    while (pl > 0 && k[pl - 1] != '/')
        pl--;
    struct ent *parent = pl ? fs_hget(k, pl - 1) : &g_root;
    e->bkey = pack8(k + pl, n - pl);
    e->blen = (uint32_t)(n - pl);
    if (!parent || !parent->isdir)
        die("no directory for %s", e->key);
    int x = hexname(k + pl, n - pl);
    if (x >= 0) {
        if (!parent->hex)
            parent->hex = calloc(256, sizeof *parent->hex);
        parent->hex[x] = e;
    } else
        named_add(parent, e);
    return e;
}

static void fs_mkdirs(const char *k, size_t n)
{
    /* every proper prefix ending before a '/' is a directory */
    for (size_t i = 0; i < n; i++)
        if (k[i] == '/') {
            struct ent *d = fs_hget(k, i);
            if (d && d->isdir)
                continue;
            d = fs_insert(k, i);
            if (!d->isdir && d->data)
                die("%.*s is a file, not a directory", (int)i, k);
            d->isdir = 1;
        }
}

/* Load-time put (creates directories). */
static struct ent *fs_put(const char *k, size_t n, const char *data, size_t len)
{
    fs_mkdirs(k, n);
    struct ent *e = fs_insert(k, n);
    if (e->isdir)
        die("cannot write directory %s", e->key);
    ent_set(e, data, len);
    return e;
}

static int parent_is_dir(const char *k, size_t n)
{
    size_t i = n;
    while (i > 0 && k[i - 1] != '/')
        i--;
    if (i == 0)
        return 1; /* the working directory itself */
    struct ent *d = fs_get(k, i - 1);
    return d && d->isdir;
}

/* ------------------------------------------------------------------------ */
/* compiled templates                                                       */

enum { SEG_LIT, SEG_VAR };
struct seg {
    uint8_t kind;
    uint32_t n;     /* literal length */
    const char *s;  /* literal text */
    int slot;
};
struct tstr {
    struct seg *v;
    int n;
};
enum { OP_VAR, OP_URL, OP_OUT, OP_WO };
struct op {
    uint8_t kind, expand;
    int slot;          /* OP_VAR: variable defined */
    uint32_t nlen;     /* OP_VAR: name length (literal prefix of the arg) */
    struct tstr arg;   /* the whole argument (general path) */
    /* OP_VAR fast path: NAME [RANGE] SEP BODY split at compile time. The
     * runtime falls back to the general path whenever the expanded range is
     * not plainly "digits-digits", so behaviour is identical. */
    uint8_t fast, sep, has_rng, rng_lit;
    uint64_t rs, re;
    struct tstr rng, body;
};
struct prog {
    const char *name;  /* template kind, from tpl/k/<kind>.cfg */
    struct op *ops;
    int nops, nslots;
    int url, out, wo;  /* op indices, -1 if absent */
    uint64_t runs;
};

static int isname(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'; }

static int parse_num(const char **pp, uint64_t *out)
{
    const char *p = *pp;
    if (*p < '0' || *p > '9')
        return 1;
    uint64_t v = 0;
    while (*p >= '0' && *p <= '9') {
        v = v * 10 + (uint64_t)(*p - '0');
        if (v > (uint64_t)INT64_MAX)
            return 1;
        p++;
    }
    *pp = p;
    *out = v;
    return 0;
}

/* Compile-time variable table (names -> slots) for one template. */
struct names {
    char **v;
    int n, cap;
    int *tab;  /* open-addressing index into v, -1 = empty */
    int tcap;
};

static int names_find(struct names *t, const char *s, size_t n)
{
    if (!t->tcap)
        return -1;
    uint64_t j = hash_bytes(s, n) & (t->tcap - 1);
    for (;;) {
        int k = t->tab[j];
        if (k < 0)
            return -1;
        if (strlen(t->v[k]) == n && !memcmp(t->v[k], s, n))
            return k;
        j = (j + 1) & (t->tcap - 1);
    }
}

static int names_add(struct names *t, const char *s, size_t n)
{
    if ((t->n + 1) * 2 > t->tcap) {
        int ncap = t->tcap ? t->tcap * 2 : 256;
        free(t->tab);
        t->tab = xmalloc(sizeof(int) * ncap);
        for (int i = 0; i < ncap; i++)
            t->tab[i] = -1;
        t->tcap = ncap;
        for (int k = 0; k < t->n; k++) {
            uint64_t j = hash_bytes(t->v[k], strlen(t->v[k])) & (ncap - 1);
            while (t->tab[j] >= 0)
                j = (j + 1) & (ncap - 1);
            t->tab[j] = k;
        }
    }
    if (t->n == t->cap) {
        t->cap = t->cap ? t->cap * 2 : 64;
        t->v = realloc(t->v, sizeof(char *) * t->cap);
    }
    t->v[t->n] = strndup(s, n);
    uint64_t j = hash_bytes(s, n) & (t->tcap - 1);
    while (t->tab[j] >= 0)
        j = (j + 1) & (t->tcap - 1);
    t->tab[j] = t->n;
    return t->n++;
}

/* Split a parameter into literal and {{var}} segments, the way varexpand
 * reads it, rejecting everything outside the subset. */
static struct tstr compile_tstr(const char *p, size_t len, int expand, struct names *nm, const char *what)
{
    struct tstr t = {xmalloc(sizeof(struct seg) * (len + 2)), 0};
    size_t i = 0;
    while (i < len) {
        const char *b = expand ? memmem(p + i, len - i, "{{", 2) : NULL;
        size_t lit = b ? (size_t)(b - (p + i)) : len - i;
        if (lit) {
            if (b && b > p && b[-1] == '\\')
                die("%s: escaped \\{{ is outside the subset", what);
            t.v[t.n++] = (struct seg){SEG_LIT, (uint32_t)lit, p + i, -1};
            i += lit;
        }
        if (!b)
            break;
        const char *e = memmem(b + 2, len - (b + 2 - p), "}}", 2);
        if (!e)
            die("%s: missing '}}'", what);
        const char *name = b + 2;
        size_t nlen = e - name;
        for (size_t k = 0; k < nlen; k++)
            if (!isname((unsigned char)name[k]))
                die("%s: '{{%.*s}}' is not a plain variable reference (functions are outside the subset)",
                    what, (int)nlen, name);
        if (!nlen || nlen >= 128)
            die("%s: bad variable name length", what);
        int slot = names_find(nm, name, nlen);
        if (slot < 0)
            die("%s: {{%.*s}} is not defined earlier in this config (curl would expand it to nothing)",
                what, (int)nlen, name);
        t.v[t.n++] = (struct seg){SEG_VAR, 0, NULL, slot};
        i = (e + 2) - p;
    }
    return t;
}

/* curl's unslashquote(): copy until an unescaped '"'. */
static size_t unslashquote(const char *s, char *out, int *closed)
{
    size_t n = 0;
    *closed = 0;
    while (*s && *s != '"') {
        if (*s == '\\') {
            s++;
            char c = *s;
            if (!c)
                break;
            switch (c) {
            case 't': c = '\t'; break;
            case 'n': c = '\n'; break;
            case 'r': c = '\r'; break;
            case 'v': c = '\v'; break;
            }
            out[n++] = c;
            s++;
        } else
            out[n++] = *s++;
    }
    if (*s == '"')
        *closed = 1;
    out[n] = 0;
    return n;
}

static struct prog *compile(const char *data, size_t len, const char *name)
{
    struct prog *pg = calloc(1, sizeof *pg);
    struct names nm = {0};
    int cap = 64;
    pg->ops = xmalloc(sizeof(struct op) * cap);
    pg->url = pg->out = pg->wo = -1;
    pg->name = name;
    const char *save_tpl = g_tpl;
    g_tpl = name;

    size_t i = 0;
    int lineno = 0;
    while (i < len) {
        size_t e = i;
        while (e < len && data[e] != '\n')
            e++;
        lineno++;
        /* a private, NUL-terminated copy of the line (curl works on a copy too) */
        char *line = xmalloc(e - i + 1);
        memcpy(line, data + i, e - i);
        line[e - i] = 0;
        i = e + 1;

        char *l = line;
        while (*l == ' ' || *l == '\t')
            l++;
        if (!*l || *l == '#') {
            free(line);
            continue;
        }
        if (*l == '-')
            die("line %d: dashed options are outside the subset", lineno);
        char *opt = l;
        while (*l && *l != ' ' && *l != '\t' && *l != '=' && *l != ':')
            l++;
        if (*l)
            *l++ = 0;
        while (*l == ' ' || *l == '\t' || *l == '=' || *l == ':')
            l++;
        char *param = NULL;
        size_t plen = 0;
        if (*l == '"') {
            int closed;
            param = xmalloc(strlen(l) + 1);
            plen = unslashquote(l + 1, param, &closed);
            if (!closed)
                die("line %d: unterminated quote", lineno);
            /* anything after the closing quote is ignored by curl; refuse it */
            const char *after = l + 1;
            while (*after && *after != '"')
                after += (*after == '\\' && after[1]) ? 2 : 1;
            after++;
            while (*after == ' ' || *after == '\t')
                after++;
            if (*after)
                die("line %d: text after the closing quote", lineno);
        } else if (*l) {
            die("line %d: unquoted parameter (the subset quotes every parameter)", lineno);
        }

        int expand = 0;
        const char *word = opt;
        if (!strncmp(word, "expand-", 7)) {
            expand = 1;
            word += 7;
        }
        struct op op = {0};
        op.expand = (uint8_t)expand;
        op.slot = -1;
        if (!strcmp(word, "silent") || !strcmp(word, "show-error") || !strcmp(word, "globoff")) {
            if (expand || param)
                die("line %d: '%s' takes no parameter", lineno, opt);
            free(line);
            continue;
        } else if (!strcmp(word, "variable")) {
            if (!param)
                die("line %d: variable needs a parameter", lineno);
            if (param[0] == '%')
                die("line %d: environment import is outside the subset", lineno);
            size_t nl = 0;
            while (isname((unsigned char)param[nl]))
                nl++;
            if (!nl || nl >= 128)
                die("line %d: bad variable name", lineno);
            char nx = param[nl];
            if (nx != '[' && nx != '@' && nx != '=')
                die("line %d: variable name must be followed by [, @ or = literally", lineno);
            if (names_find(&nm, param, nl) >= 0)
                die("line %d: variable '%.*s' defined twice (outside the subset)", lineno, (int)nl, param);
            op.kind = OP_VAR;
            op.nlen = (uint32_t)nl;
            op.arg = compile_tstr(param, plen, expand, &nm, opt);
            {
                size_t q = nl, rb = 0, re = 0;
                int ok = 1;
                if (param[q] == '[') {
                    const char *z = memchr(param + q + 1, ']', plen - q - 1);
                    if (!z)
                        ok = 0;
                    else {
                        rb = q + 1;
                        re = z - param;
                        q = re + 1;
                        op.has_rng = 1;
                    }
                }
                if (ok && q < plen && (param[q] == '@' || param[q] == '=')) {
                    op.fast = 1;
                    op.sep = (uint8_t)param[q];
                    if (op.has_rng) {
                        op.rng = compile_tstr(param + rb, re - rb, expand, &nm, opt);
                        if (op.rng.n == 1 && op.rng.v[0].kind == SEG_LIT) {
                            const char *r = op.rng.v[0].s;
                            if (parse_num(&r, &op.rs) || *r != '-')
                                die("line %d: bad range", lineno);
                            r++;
                            op.re = UINT64_MAX;
                            if (r != op.rng.v[0].s + op.rng.v[0].n &&
                                (parse_num(&r, &op.re) || r != op.rng.v[0].s + op.rng.v[0].n))
                                die("line %d: bad range", lineno);
                            if (op.rs > op.re)
                                die("line %d: range start after end", lineno);
                            op.rng_lit = 1;
                        }
                    }
                    op.body = compile_tstr(param + q + 1, plen - q - 1, expand, &nm, opt);
                }
            }
            op.slot = names_add(&nm, param, nl);
        } else if (!strcmp(word, "url") || !strcmp(word, "output") || !strcmp(word, "write-out")) {
            if (!param)
                die("line %d: %s needs a parameter", lineno, opt);
            op.kind = !strcmp(word, "url") ? OP_URL : !strcmp(word, "output") ? OP_OUT : OP_WO;
            int *slotp = op.kind == OP_URL ? &pg->url : op.kind == OP_OUT ? &pg->out : &pg->wo;
            if (*slotp >= 0)
                die("line %d: more than one %s (outside the subset)", lineno, word);
            *slotp = pg->nops;
            op.arg = compile_tstr(param, plen, expand, &nm, opt);
        } else {
            die("line %d: option '%s' is outside the subset", lineno, opt);
        }
        /* the strings in op.arg point into 'param', which we keep */
        if (pg->nops == cap) {
            cap *= 2;
            pg->ops = realloc(pg->ops, sizeof(struct op) * cap);
        }
        pg->ops[pg->nops++] = op;
        free(line);
    }
    if (pg->url < 0 || pg->out < 0)
        die("a config needs exactly one url and one output");
    pg->nslots = nm.n;
    for (int k = 0; k < nm.n; k++)
        free(nm.v[k]);
    free(nm.v);
    free(nm.tab);
    g_tpl = save_tpl;
    return pg;
}

/* compiled programs keyed by content pointer (next.cfg shares its source's) */
#define PCACHE 4096
static struct {
    const char *data;
    uint32_t len;
    struct prog *p;
} g_pcache[PCACHE];

static struct prog *program_for(struct ent *cfg)
{
    if (cfg->src && cfg->src->compiled && cfg->src->data == cfg->data)
        return cfg->src->compiled;
    uint64_t h = ((uintptr_t)cfg->data >> 4) & (PCACHE - 1);
    for (int k = 0; k < PCACHE; k++) {
        uint64_t j = (h + k) & (PCACHE - 1);
        if (g_pcache[j].data == cfg->data && g_pcache[j].len == cfg->len)
            return g_pcache[j].p;
        if (!g_pcache[j].data) {
            /* name: from the header comment "...template: KIND (..." if present */
            char *nm = "next.cfg";
            const char *m = memmem(cfg->data, cfg->len < 200 ? cfg->len : 200, "template: ", 10);
            if (m) {
                const char *q = m + 10, *z = q;
                while (z < cfg->data + cfg->len && *z != ' ' && *z != '\n')
                    z++;
                nm = strndup(q, z - q);
            } else if (cfg->len > 20 && !memcmp(cfg->data, "# curl machine: ", 16)) {
                const char *q = cfg->data + 16, *z = q;
                while (*z != '.' && *z != ' ' && *z != '\n')
                    z++;
                nm = strndup(q, z - q);
            }
            /* compile from a stable copy of the text */
            char *copy = xmalloc(cfg->len);
            memcpy(copy, cfg->data, cfg->len);
            g_pcache[j].data = cfg->data;
            g_pcache[j].len = cfg->len;
            g_pcache[j].p = compile(copy, cfg->len, nm);
            return g_pcache[j].p;
        }
    }
    die("program cache full");
}

/* ------------------------------------------------------------------------ */
/* execution of one step                                                    */

struct val {
    const char *p;
    uint32_t n;
};

static struct val *g_vals;
static int g_nvals;
static char *g_arena;
static size_t g_arena_cap, g_arena_used;

static char *arena(size_t n)
{
    if (g_arena_used + n > g_arena_cap)
        die("arena exhausted (%zu bytes)", g_arena_cap);
    char *p = g_arena + g_arena_used;
    g_arena_used += n;
    return p;
}

static size_t expand_into(struct tstr *t, char *out)
{
    size_t n = 0;
    for (int k = 0; k < t->n; k++) {
        struct seg *s = &t->v[k];
        if (s->kind == SEG_LIT) {
            memcpy(out + n, s->s, s->n);
            n += s->n;
        } else {
            struct val *v = &g_vals[s->slot];
            memcpy(out + n, v->p, v->n);
            n += v->n;
        }
    }
    return n;
}

static size_t tstr_len(struct tstr *t)
{
    size_t n = 0;
    for (int k = 0; k < t->n; k++)
        n += t->v[k].kind == SEG_LIT ? t->v[k].n : g_vals[t->v[k].slot].n;
    return n;
}

/* expanded text of an argument, NUL-terminated, in the arena */
static char *expand(struct tstr *t, size_t *len)
{
    size_t n = tstr_len(t);
    char *b = arena(n + 1);
    n = expand_into(t, b);
    b[n] = 0;
    *len = n;
    return b;
}

static uint8_t PATHCH[256];
static void init_pathch(void)
{
    for (int c = 0; c < 256; c++)
        PATHCH[c] = isname(c) || c == '/' || c == '.' || c == '-';
}

static inline int path_ok(const char *p, size_t n)
{
    if (!n || p[0] == '/' || p[n - 1] == '/')
        return 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)p[i];
        if (!PATHCH[c])
            return 0;
        if ((c == '/' || c == '.') && i + 1 < n && p[i + 1] == c)
            return 0;
    }
    return 1;
}

/* pending writes of one step (committed after everything is computed) */
struct wr {
    const char *path;
    size_t plen;
    const char *data;
    size_t len;
    struct ent *share; /* transfer: share this entry's content */
};
static struct wr g_wr[64];
static int g_nwr;
static struct ent *g_written[64];
static int g_nwritten;

static uint64_t g_lookups;

/* dirty tracking for --spot */
static int g_track_dirty;
static struct ent **g_dirty;
static size_t g_ndirty, g_dirty_cap;
static void dirty_push(struct ent *e)
{
    if (g_ndirty == g_dirty_cap) {
        g_dirty_cap = g_dirty_cap ? g_dirty_cap * 2 : 4096;
        g_dirty = realloc(g_dirty, sizeof *g_dirty * g_dirty_cap);
    }
    g_dirty[g_ndirty++] = e;
}

/* NAME[RANGE]@PATH or NAME[RANGE]=TEXT without re-parsing; returns 0 to
 * make the caller take the general path (identical semantics, slower). */
static inline int fast_var(struct op *op)
{
    uint64_t start = 0, end = UINT64_MAX;
    if (op->has_rng) {
        if (op->rng_lit) {
            start = op->rs;
            end = op->re;
        } else {
            char rb[64];
            if (tstr_len(&op->rng) >= sizeof rb)
                return 0;
            size_t rn = expand_into(&op->rng, rb);
            rb[rn] = 0;
            const char *r = rb;
            if (parse_num(&r, &start) || *r != '-')
                return 0;
            r++;
            if (*r && (parse_num(&r, &end) || *r))
                return 0;
            if (start > end)
                return 0;
        }
    }
    const char *content;
    size_t clen;
    if (op->sep == '@') {
        char pb[512];
        if (tstr_len(&op->body) >= sizeof pb)
            return 0;
        size_t pn = expand_into(&op->body, pb);
        if (!path_ok(pb, pn))
            return 0;
        struct ent *e = fs_get(pb, pn);
        g_lookups++;
        if (!e || e->isdir)
            return 0; /* the general path reports it */
        if (e->hasnul)
            return 0;
        content = e->data;
        clen = e->len;
    } else if (op->body.n == 1 && op->body.v[0].kind == SEG_VAR) {
        content = g_vals[op->body.v[0].slot].p;
        clen = g_vals[op->body.v[0].slot].n;
    } else {
        size_t bn;
        content = expand(&op->body, &bn);
        clen = bn;
    }
    if (op->has_rng) {
        if (start >= clen)
            clen = 0;
        else {
            if (end >= clen)
                end = clen - 1;
            content += start;
            clen = (size_t)(end - start) + 1;
        }
    }
    if (op->sep == '=' && op->body.n != 1 && memchr(content, 0, clen))
        return 0;
    g_vals[op->slot].p = content;
    g_vals[op->slot].n = (uint32_t)clen;
    return 1;
}

static void run_step(struct prog *pg)
{
    g_arena_used = 0;
    g_nwr = 0;
    g_nwritten = 0;
    if (pg->nslots > g_nvals) {
        g_nvals = pg->nslots * 2;
        g_vals = realloc(g_vals, sizeof *g_vals * g_nvals);
    }
    const char *url = NULL, *out = NULL, *wo = NULL;
    size_t url_n = 0, out_n = 0, wo_n = 0;

    /* 1. parse phase: every option in order (variables read files now) */
    for (int k = 0; k < pg->nops; k++) {
        struct op *op = &pg->ops[k];
        if (op->kind == OP_VAR && op->fast && fast_var(op))
            continue;
        size_t n;
        char *a = expand(&op->arg, &n);
        if (op->kind == OP_URL) {
            url = a;
            url_n = n;
            continue;
        }
        if (op->kind == OP_OUT) {
            out = a;
            out_n = n;
            continue;
        }
        if (op->kind == OP_WO) {
            wo = a;
            wo_n = n;
            continue;
        }
        /* OP_VAR: setvariable() on the expanded text */
        const char *l = a + op->nlen;
        uint64_t start = 0, end = UINT64_MAX;
        int ranged = 0;
        if (*l == '[' && l[1] >= '0' && l[1] <= '9') {
            l++;
            ranged = 1;
            if (parse_num(&l, &start) || *l != '-')
                die("variable %.*s: bad range syntax in '%s'", (int)op->nlen, a, a);
            l++;
            if (*l == ']')
                l++;
            else if (parse_num(&l, &end) || *l++ != ']')
                die("variable %.*s: bad range syntax in '%s'", (int)op->nlen, a, a);
            if (start > end)
                die("variable %.*s: range start after end in '%s'", (int)op->nlen, a, a);
        } else if (*l == '[') {
            die("variable %.*s: '[' not followed by a number in '%s' (curl would skip this variable)",
                (int)op->nlen, a, a);
        }
        const char *content;
        size_t clen;
        if (*l == '@') {
            l++;
            size_t pl = n - (size_t)(l - a);
            if (!path_ok(l, pl))
                die("variable %.*s: path '%s' outside the subset", (int)op->nlen, a, l);
            struct ent *e = fs_get(l, pl);
            g_lookups++;
            if (!e || e->isdir)
                die("variable %.*s: cannot open '%s' (curl exits 26)", (int)op->nlen, a, l);
            content = e->data;
            clen = e->len;
        } else if (*l == '=') {
            l++;
            content = l;
            clen = n - (size_t)(l - a);
        } else {
            die("variable %.*s: bad syntax '%s' (curl would skip it)", (int)op->nlen, a, a);
        }
        if (ranged) {
            if (start >= clen)
                clen = 0;
            else {
                if (end >= clen)
                    end = clen - 1;
                content += start;
                clen = (size_t)(end - start) + 1;
            }
        }
        if (memchr(content, 0, clen))
            die("variable %.*s holds a NUL byte", (int)op->nlen, a);
        g_vals[op->slot].p = content;
        g_vals[op->slot].n = (uint32_t)clen;
    }

    /* 2. transfer: one file:// download into the output file */
    static const char pfx[] = "file:///proc/self/cwd/";
    if (url_n <= sizeof pfx - 1 || memcmp(url, pfx, sizeof pfx - 1))
        die("url '%s' outside the subset (must be %s...)", url, pfx);
    const char *src = url + sizeof pfx - 1;
    size_t src_n = url_n - (sizeof pfx - 1);
    if (!path_ok(src, src_n))
        die("url path '%s' outside the subset", src);
    struct ent *se = fs_get(src, src_n);
    if (!se || se->isdir)
        die("url '%s': no such file (curl exits 37)", url);
    if (!se->len)
        die("url '%s': empty source (curl would not create the output)", url);
    if (!path_ok(out, out_n) || !parent_is_dir(out, out_n))
        die("output '%s' cannot be created", out);
    g_wr[g_nwr++] = (struct wr){out, out_n, se->data, se->len, se};

    /* 3. write-out: %output{PATH}TEXT ... (built now, committed below) */
    if (wo) {
        const char *p = wo, *e = wo + wo_n;
        struct wr *cur = NULL;
        char *buf = arena(wo_n + 1);
        size_t bn = 0;
        while (p < e) {
            if (*p == '%') {
                if (e - p < 9 || memcmp(p, "%output{", 8))
                    die("write-out: '%.12s' outside the subset (only %%output{...})", p);
                if (p[8] == '>')
                    die("write-out: append (>>) is outside the subset");
                const char *z = memchr(p + 8, '}', e - (p + 8));
                if (!z)
                    die("write-out: unterminated %%output{");
                size_t fl = z - (p + 8);
                if (fl >= 512 || !path_ok(p + 8, fl) || !parent_is_dir(p + 8, fl))
                    die("write-out: %%output{%.*s} cannot be opened (curl would silently keep the previous target)",
                        (int)fl, p + 8);
                if (g_nwr == 64)
                    die("too many writes in one step");
                cur = &g_wr[g_nwr++];
                *cur = (struct wr){p + 8, fl, buf + bn, 0, NULL};
                p = z + 1;
            } else if (*p == '\\') {
                die("write-out: backslash escapes are outside the subset");
            } else {
                if (!cur)
                    die("write-out: text before the first %%output{} would go to stdout");
                buf[bn++] = *p++;
                cur->len++;
            }
        }
    }

    /* 4. commit, in the order curl performs them */
    for (int k = 0; k < g_nwr; k++) {
        struct wr *w = &g_wr[k];
        struct ent *t = fs_get(w->path, w->plen);
        if (!t)
            t = fs_insert(w->path, w->plen);
        if (t->isdir)
            die("cannot write directory %s", t->key);
        if (w->share)
            ent_share(t, w->share);
        else
            ent_set(t, w->data, w->len);
        if (g_track_dirty && !t->dirty) {
            t->dirty = 1;
            dirty_push(t);
        }
        if (g_nwritten < 64)
            g_written[g_nwritten++] = t;
    }
}

/* ------------------------------------------------------------------------ */
/* machine state <-> files                                                  */

static void put_word(uint32_t a, uint32_t v)
{
    char k[32], d[9];
    int kn = snprintf(k, sizeof k, "mem/%02x/%02x/%02x/%02x", a >> 24, (a >> 16) & 255, (a >> 8) & 255, a & 255);
    snprintf(d, sizeof d, "%08x", v);
    fs_put(k, kn, d, 8);
}

static int hex8(const char *p, uint32_t len, uint32_t *v)
{
    if (len != 8)
        return 1;
    uint32_t x = 0;
    for (int i = 0; i < 8; i++) {
        char c = p[i];
        x <<= 4;
        if (c >= '0' && c <= '9') x |= (uint32_t)(c - '0');
        else if (c >= 'a' && c <= 'f') x |= (uint32_t)(c - 'a' + 10);
        else return 1;
    }
    *v = x;
    return 0;
}

static void load_bundle(const char *path, const char *want_hash)
{
    size_t n;
    uint8_t *d = slurp(path, &n);
    struct sha256 s;
    char hex[65];
    sha256_init(&s);
    sha256_update(&s, d, n);
    sha256_hex(&s, hex);
    if (want_hash && strcmp(hex, want_hash))
        die("bundle %s has sha256 %s, expected %s", path, hex, want_hash);
    size_t i = 0;
    uint64_t files = 0;
    while (i < n) {
        uint8_t *z = memchr(d + i, 0, n - i);
        uint8_t *z2 = memchr(z + 1, 0, n - (z + 1 - d));
        size_t len = strtoull((char *)z + 1, NULL, 10);
        struct ent *e = fs_put((char *)d + i, z - (d + i), (char *)z2 + 1, len);
        if (!strncmp(e->key, "tpl/", 4)) {
            const char *base = strrchr(e->key, '/') + 1;
            e->compiled = compile(e->data, e->len, strndup(base, strlen(base) - 4));
        }
        i = (z2 + 1 - d) + len;
        files++;
    }
    free(d);
    fprintf(stderr, "curlsim: bundle %s: %llu files, sha256 %s\n", path, (unsigned long long)files, hex);
}

static void init_state(struct rv32 *c)
{
    char d[9];
    for (int r = 0; r < c->nreg; r++)
        for (uint32_t off = 0; off < c->reg[r].size; off += 4)
            put_word(c->reg[r].base + off, rv_load32(c, c->reg[r].base + off));
    snprintf(d, sizeof d, "%08x", c->pc);
    fs_put("cpu/pc", 6, d, 8);
    for (int r = 0; r < 32; r++) {
        char k[16];
        snprintf(k, sizeof k, "cpu/r/%02x", r);
        snprintf(d, sizeof d, "%08x", c->x[r]);
        fs_put(k, 8, d, 8);
    }
    fs_put("cpu/sink", 8, "", 0);
    struct ent *boot = fs_get("tpl/k/boot.cfg", 14);
    if (!boot)
        die("bundle has no tpl/k/boot.cfg");
    ent_share(fs_put("next.cfg", 8, "x", 1), boot);
    fs_mkdirs("frames/x", 8);
    fs_mkdirs("ctl/x", 5);
}

static void write_file(const char *root, const char *rel, const char *data, size_t len)
{
    char path[4096];
    snprintf(path, sizeof path, "%s/%s", root, rel);
    for (char *p = path + strlen(root) + 1; *p; p++)
        if (*p == '/') {
            *p = 0;
            if (mkdir(path, 0755) && errno != EEXIST) {
                perror(path);
                exit(1);
            }
            *p = '/';
        }
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0 || (len && write(fd, data, len) != (ssize_t)len) || close(fd)) {
        perror(path);
        exit(1);
    }
}

/* the machine state: everything except lut/ and tpl/ */
static int is_state(const struct ent *e)
{
    return !e->isdir && strncmp(e->key, "lut/", 4) && strncmp(e->key, "tpl/", 4);
}

static void dump_state(const char *root)
{
    if (mkdir(root, 0755) && errno != EEXIST) {
        perror(root);
        exit(1);
    }
    uint64_t n = 0;
    /* directories first: curl cannot create a missing one, and a write-out
     * %output{} into a missing directory silently goes to the previous file */
    for (uint64_t i = 0; i < g_cap; i++) {
        struct ent *e = g_tab[i];
        if (e && e->isdir && strncmp(e->key, "lut", 3) && strncmp(e->key, "tpl", 3)) {
            char path[4096];
            snprintf(path, sizeof path, "%s/%s", root, e->key);
            for (char *p = path + strlen(root) + 1;; p++)
                if (*p == '/' || !*p) {
                    char c = *p;
                    *p = 0;
                    if (mkdir(path, 0755) && errno != EEXIST) {
                        perror(path);
                        exit(1);
                    }
                    *p = c;
                    if (!c)
                        break;
                }
        }
    }
    for (uint64_t i = 0; i < g_cap; i++) {
        struct ent *e = g_tab[i];
        if (e && is_state(e)) {
            write_file(root, e->key, e->data, e->len);
            n++;
        }
    }
    fprintf(stderr, "curlsim: wrote %llu state files under %s\n", (unsigned long long)n, root);
}

/* sha256 of the machine state in the bundle serialisation (sorted paths) */
static int cmp_ent(const void *a, const void *b)
{
    return strcmp((*(struct ent **)a)->key, (*(struct ent **)b)->key);
}
static void state_hash(char out[65], int include_frames)
{
    struct ent **v = xmalloc(sizeof *v * g_count);
    uint64_t n = 0;
    for (uint64_t i = 0; i < g_cap; i++)
        if (g_tab[i] && is_state(g_tab[i]) && (include_frames || strncmp(g_tab[i]->key, "frames/", 7)))
            v[n++] = g_tab[i];
    qsort(v, n, sizeof *v, cmp_ent);
    struct sha256 s;
    sha256_init(&s);
    for (uint64_t i = 0; i < n; i++) {
        char num[24];
        int k = snprintf(num, sizeof num, "%u", v[i]->len);
        sha256_update(&s, v[i]->key, v[i]->klen + 1);
        sha256_update(&s, num, k + 1);
        sha256_update(&s, v[i]->data, v[i]->len);
    }
    sha256_hex(&s, out);
    free(v);
}

static void load_state(const char *root, const char *rel)
{
    char path[4096];
    snprintf(path, sizeof path, "%s%s%s", root, *rel ? "/" : "", rel);
    DIR *d = opendir(path);
    if (!d) {
        perror(path);
        exit(1);
    }
    struct dirent *de;
    while ((de = readdir(d))) {
        if (de->d_name[0] == '.')
            continue;
        char sub[4096];
        snprintf(sub, sizeof sub, "%s%s%s", rel, *rel ? "/" : "", de->d_name);
        if (!*rel && (!strcmp(de->d_name, "lut") || !strcmp(de->d_name, "tpl") || !strcmp(de->d_name, "run")))
            continue;
        char full[8192];
        snprintf(full, sizeof full, "%s/%s", root, sub);
        struct stat st;
        if (stat(full, &st)) {
            perror(full);
            exit(1);
        }
        if (S_ISDIR(st.st_mode)) {
            fs_mkdirs(sub, strlen(sub));
            fs_insert(sub, strlen(sub))->isdir = 1;
            load_state(root, sub);
        } else {
            size_t n;
            uint8_t *data = slurp(full, &n);
            fs_put(sub, strlen(sub), (char *)data, n);
            free(data);
        }
    }
    closedir(d);
}

/* --save / --resume: the machine state as a single file. The 1.6 million
 * files of a running machine make --dump-state slow and heavy on a disk;
 * this is one sequential file of the same records as the bundle
 * (PATH NUL LEN NUL DATA, repeated). A directory is PATH/ with length 0.
 * frames/ files are left out: nothing reads them back, and the state hash
 * leaves them out too. The first record is the header
 *   "#curlsim-state" = "1 MICROCODE_SHA256 STEPS FRAMES STATE_SHA256"
 * and --resume refuses a file whose microcode or state hash differ. */
static int saved_dir(const struct ent *e)
{
    return e->isdir && e->klen && strncmp(e->key, "lut", 3) && strncmp(e->key, "tpl", 3);
}
static int saved_file(const struct ent *e)
{
    return is_state(e) && strncmp(e->key, "frames/", 7);
}

static void save_state(const char *path, const char *microcode, uint64_t steps, uint64_t frames)
{
    char tmp[4200], sh[65], hdr[256];
    snprintf(tmp, sizeof tmp, "%.4000s.tmp", path);
    FILE *f = fopen(tmp, "wb");
    if (!f) {
        perror(tmp);
        exit(1);
    }
    state_hash(sh, 0);
    int hn = snprintf(hdr, sizeof hdr, "1 %s %llu %llu %s", microcode, (unsigned long long)steps,
                      (unsigned long long)frames, sh);
    fprintf(f, "#curlsim-state%c%d%c%s", 0, hn, 0, hdr);
    uint64_t nf = 0, nd = 0;
    for (uint64_t i = 0; i < g_cap; i++) {
        struct ent *e = g_tab[i];
        if (e && saved_dir(e)) {
            fprintf(f, "%s/%c0%c", e->key, 0, 0);
            nd++;
        } else if (e && saved_file(e)) {
            fprintf(f, "%s%c%u%c", e->key, 0, e->len, 0);
            fwrite(e->data, 1, e->len, f);
            nf++;
        }
    }
    if (ferror(f) | fclose(f) || rename(tmp, path)) {
        perror(path);
        exit(1);
    }
    fprintf(stderr, "curlsim: saved %llu files and %llu directories to %s (%llu steps, %llu frames, state sha256 %s)\n",
            (unsigned long long)nf, (unsigned long long)nd, path, (unsigned long long)steps,
            (unsigned long long)frames, sh);
}

static void resume_state(const char *path, const char *microcode, uint64_t *steps, uint64_t *frames)
{
    size_t n, i = 0, rec = 0;
    uint8_t *d = slurp(path, &n);
    char want_sh[65] = "";
    while (i < n) {
        uint8_t *z = memchr(d + i, 0, n - i);
        uint8_t *z2 = z ? memchr(z + 1, 0, n - (z + 1 - d)) : NULL;
        if (!z2)
            die("%s: truncated at byte %zu", path, i);
        char *key = (char *)d + i, *end;
        size_t klen = z - (d + i), len = strtoull((char *)z + 1, &end, 10);
        if (end != (char *)z2 || len > n - (z2 + 1 - d))
            die("%s: bad record at byte %zu", path, i);
        char *data = (char *)z2 + 1;
        if (rec++ == 0) {
            char ver[4], mc[65], buf[256];
            unsigned long long st, fr;
            snprintf(buf, sizeof buf, "%.*s", (int)(len < 255 ? len : 255), data);
            if (strcmp(key, "#curlsim-state") ||
                sscanf(buf, "%3s %64s %llu %llu %64s", ver, mc, &st, &fr, want_sh) != 5 || strcmp(ver, "1"))
                die("%s is not a curlsim state file", path);
            if (strcmp(mc, microcode))
                die("%s was made with microcode %.12s..., this bundle is %.12s...", path, mc, microcode);
            *steps = st;
            *frames = fr;
        } else if (klen && key[klen - 1] == '/') {
            fs_mkdirs(key, klen);
        } else {
            fs_put(key, klen, data, len);
        }
        i = (z2 + 1 - d) + len;
    }
    free(d);
    if (!rec)
        die("%s is empty", path);
    char sh[65];
    state_hash(sh, 0);
    if (strcmp(sh, want_sh))
        die("%s: state sha256 %s, but its header says %s", path, sh, want_sh);
    fprintf(stderr, "curlsim: resumed from %s at step %llu after %llu frames, state sha256 %s\n", path,
            (unsigned long long)*steps, (unsigned long long)*frames, sh);
}

/* ------------------------------------------------------------------------ */
/* lockstep comparison                                                      */

static struct ent *g_reg[32], *g_pc;

static uint32_t ent_word(struct ent *e)
{
    uint32_t v;
    if (!e || hex8(e->data, e->len, &v))
        die("%s does not hold a word", e ? e->key : "(missing)");
    return v;
}

static int mem_addr(const char *k, uint32_t n, uint32_t *a)
{
    /* mem/AA/BB/CC/DD */
    if (n != 15 || memcmp(k, "mem/", 4))
        return 0;
    char h[9] = {k[4], k[5], k[7], k[8], k[10], k[11], k[13], k[14], 0};
    return !hex8(h, 8, a);
}

static void compare_all(struct rv32 *c, const char *when)
{
    for (int r = 0; r < 32; r++)
        if (ent_word(g_reg[r]) != c->x[r])
            die("lockstep %s: x%d is %08x in files, %08x in reference", when, r, ent_word(g_reg[r]), c->x[r]);
    if (ent_word(g_pc) != c->pc)
        die("lockstep %s: pc is %08x in files, %08x in reference", when, ent_word(g_pc), c->pc);
}

static void compare_memory(struct rv32 *c)
{
    for (int r = 0; r < c->nreg; r++)
        for (uint32_t off = 0; off < c->reg[r].size; off += 4) {
            uint32_t a = c->reg[r].base + off;
            char k[32];
            snprintf(k, sizeof k, "mem/%02x/%02x/%02x/%02x", a >> 24, (a >> 16) & 255, (a >> 8) & 255, a & 255);
            struct ent *e = fs_get(k, 15);
            if (ent_word(e) != rv_load32(c, a))
                die("lockstep full check: %s is %08x in files, %08x in reference", k, ent_word(e), rv_load32(c, a));
        }
}

/* ------------------------------------------------------------------------ */

static void frame_string(struct rv32 *c, char *out)
{
    size_t n = 0;
    for (uint32_t a = CURLM_FB_BASE; a < CURLM_FB_BASE + CURLM_FB_BYTES; a += 4)
        n += sprintf(out + n, "%08x", rv_load32(c, a));
    for (uint32_t a = CURLM_PAL_BASE; a < CURLM_PAL_BASE + CURLM_PAL_BYTES; a += 4)
        n += sprintf(out + n, "%08x", rv_load32(c, a));
}

int main(int argc, char **argv)
{
    /* The file tree is a few hundred MB of small objects visited at random;
     * transparent huge pages for malloc cut TLB misses (~25% faster). */
    if (!getenv("GLIBC_TUNABLES")) {
        setenv("GLIBC_TUNABLES", "glibc.malloc.hugetlb=1", 1);
        execv("/proc/self/exe", argv);
    }
    const char *bundle = NULL, *elf = NULL, *wad = NULL, *frames_out = NULL, *stats = NULL;
    const char *dump = NULL, *loadst = NULL, *want = NULL, *batch = NULL, *save = NULL, *resume = NULL;
    int lockstep = 0, test = 0, quiet = 0;
    long long max_steps = -1, max_frames = -1, handoff = -1, trace_every = 0;
    const char *spot = NULL, *spot_driver = NULL;
    long long spot_count = 200, spot_len = 50, spot_seed = 1;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        const char *v = i + 1 < argc ? argv[i + 1] : NULL;
#define ARG(s) (!strcmp(a, s) && v && (i++, 1))
        if (ARG("--bundle")) bundle = v;
        else if (ARG("--hash")) want = v;
        else if (ARG("--elf")) elf = v;
        else if (ARG("--wad")) wad = v;
        else if (ARG("--frames-out")) frames_out = v;
        else if (ARG("--stats")) stats = v;
        else if (ARG("--dump-state")) dump = v;
        else if (ARG("--load-state")) loadst = v;
        else if (ARG("--save")) save = v;
        else if (ARG("--resume")) resume = v;
        else if (ARG("--batch")) batch = v;
        else if (ARG("--spot")) spot = v;
        else if (ARG("--spot-driver")) spot_driver = v;
        else if (ARG("--spot-count")) spot_count = atoll(v);
        else if (ARG("--spot-len")) spot_len = atoll(v);
        else if (ARG("--spot-seed")) spot_seed = atoll(v);
        else if (ARG("--max-steps")) max_steps = atoll(v);
        else if (ARG("--frames")) max_frames = atoll(v);
        else if (ARG("--handoff-frame")) handoff = atoll(v);
        else if (ARG("--trace-every")) trace_every = atoll(v);
        else if (!strcmp(a, "--lockstep")) lockstep = 1;
        else if (!strcmp(a, "--test")) test = 1;
        else if (!strcmp(a, "--quiet")) quiet = 1;
        else {
            fprintf(stderr, "curlsim: bad argument %s (see the header of sim/curlsim.c)\n", a);
            return 2;
        }
    }
    if (!bundle || (!elf && !loadst && !batch && !resume)) {
        fprintf(stderr, "curlsim: need --bundle and --elf (or --load-state or --resume)\n");
        return 2;
    }
    char wantbuf[80];
    if (!want) {
        char p[4096];
        snprintf(p, sizeof p, "%s.sha256", bundle);
        FILE *f = fopen(p, "r");
        if (f && fscanf(f, "%64s", wantbuf) == 1)
            want = wantbuf;
        if (f)
            fclose(f);
        if (!want)
            die("no expected hash: pass --hash or provide %s", p);
    }
    init_pathch();
    fs_grow();
    load_bundle(bundle, want);

    /* --batch LIST: for each state directory in LIST, run it (default one
     * step) in a forked child and write the resulting state to DIR.sim.
     * The bundle is loaded once and shared copy-on-write. */
    char batch_dump[4096];
    if (batch) {
        /* read the whole list first: children share the file offset */
        size_t blen;
        char *list = (char *)slurp(batch, &blen);
        list = realloc(list, blen + 1);
        list[blen] = 0;
        int bad = 0, cases = 0;
        if (max_steps < 0)
            max_steps = 1;
        quiet = 1;
        for (char *line = strtok(list, "\n"); line; line = strtok(NULL, "\n")) {
            if (!*line)
                continue;
            fflush(stderr);
            pid_t pid = fork();
            if (pid == 0) {
                loadst = line;
                snprintf(batch_dump, sizeof batch_dump, "%.4000s.sim", line);
                dump = batch_dump;
                elf = NULL;
                goto run_one;
            }
            int st;
            waitpid(pid, &st, 0);
            cases++;
            if (!WIFEXITED(st) || WEXITSTATUS(st)) {
                bad++;
                fprintf(stderr, "curlsim: batch case %s failed (status %d)\n", line, st);
            }
        }
        fprintf(stderr, "curlsim: batch: %d cases, %d failed in the simulator\n", cases, bad);
        return bad ? 1 : 0;
    }
run_one:;

    static struct rv32 ref;
    struct image im = {0};
    uint64_t step_base = 0, frame_base = 0;
    if (resume && (loadst || lockstep || spot))
        die("--resume does not combine with --load-state, --lockstep or --spot");
    if (resume)
        elf = NULL;
    if (elf) {
        image_load_elf(&im, elf);
        machine_init(&ref, &im, wad);
    }
    if (loadst) {
        if (lockstep)
            die("--lockstep needs --elf (it starts the reference from the same image)");
        load_state(loadst, "");
        if (!fs_get("next.cfg", 8))
            die("state %s has no next.cfg", loadst);
    } else if (resume) {
        resume_state(resume, want, &step_base, &frame_base);
        if (!fs_get("next.cfg", 8))
            die("state %s has no next.cfg", resume);
        if (max_frames >= 0 && (uint64_t)max_frames <= frame_base)
            die("--frames %lld: %s already has %llu frames", max_frames, resume, (unsigned long long)frame_base);
    } else {
        init_state(&ref);
    }
    for (int r = 0; r < 32; r++) {
        char k[16];
        snprintf(k, sizeof k, "cpu/r/%02x", r);
        g_reg[r] = fs_get(k, 8);
    }
    g_pc = fs_get("cpu/pc", 6);
    if (lockstep)
        compare_all(&ref, "at start");

    g_arena_cap = 8 << 20;
    g_arena = xmalloc(g_arena_cap);
    FILE *sf = stats ? fopen(stats, "w") : NULL;
    if (sf)
        fprintf(sf, "# frame steps_in_frame step_at_frame_end sha256\n");
    if (frames_out && mkdir(frames_out, 0755) && errno != EEXIST) {
        perror(frames_out);
        return 1;
    }
    char *ref_frame = lockstep ? xmalloc(16192 * 8 + 1) : NULL;
    struct ent *nextcfg = fs_get("next.cfg", 8), *stop;
    uint64_t frames = frame_base, frame_start = 0;
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    int rc = 0;
    if (handoff == 0 && dump) {
        char hh[65];
        dump_state(dump);
        state_hash(hh, 0);
        fprintf(stderr, "curlsim: handoff before frame 0 at step 0, state sha256 %s\n", hh);
        if (sf)
            fprintf(sf, "# handoff_frame 0\n# handoff_step 0\n# handoff_state_sha256 %s\n", hh);
        dump = NULL;
    }

    /* --spot ROOT: keep a real machine root in step with the simulator; at
     * spot_count random steps, let the real driver run spot_len steps in
     * it, run the same steps here, and require identical files. */
    uint64_t *moments = NULL, spot_i = 0, spot_ok = 0, spot_check_at = UINT64_MAX;
    char marker[4200];
    if (spot) {
        if (max_steps <= 0)
            die("--spot needs --max-steps (the range moments are drawn from)");
        if (!spot_driver)
            die("--spot needs --spot-driver (scripts/driver.sh)");
        moments = xmalloc(sizeof *moments * spot_count);
        uint64_t x = (uint64_t)spot_seed * 0x9e3779b97f4a7c15ull + 1;
        uint64_t span = (uint64_t)max_steps - (uint64_t)spot_len - 1;
        for (long long k = 0; k < spot_count; k++) {
            x ^= x << 13; x ^= x >> 7; x ^= x << 17;
            moments[k] = x % span;
        }
        for (long long a2 = 0; a2 < spot_count; a2++)   /* sort, then space them out */
            for (long long b2 = a2 + 1; b2 < spot_count; b2++)
                if (moments[b2] < moments[a2]) { uint64_t t = moments[a2]; moments[a2] = moments[b2]; moments[b2] = t; }
        for (long long k = 1; k < spot_count; k++)
            if (moments[k] < moments[k - 1] + (uint64_t)spot_len + 1)
                moments[k] = moments[k - 1] + (uint64_t)spot_len + 1;
        snprintf(marker, sizeof marker, "%s/status/spot-marker", spot);
        dump_state(spot);
        g_track_dirty = 1;
    }

    for (g_step = 0;; g_step++) {
        if (max_steps >= 0 && (long long)g_step >= max_steps)
            break;
        if (spot && spot_i < (uint64_t)spot_count && g_step == moments[spot_i]) {
            /* sync the root to this moment, then let real curl run */
            for (size_t k = 0; k < g_ndirty; k++) {
                write_file(spot, g_dirty[k]->key, g_dirty[k]->data, g_dirty[k]->len);
                g_dirty[k]->dirty = 0;
            }
            g_ndirty = 0;
            write_file(spot, "status/spot-marker", "", 0);
            struct timespec mt = {0, 20000000};
            nanosleep(&mt, NULL); /* so mtimes after the marker are strictly newer */
            char cmd[8800];
            snprintf(cmd, sizeof cmd, "%s %s %lld", spot_driver, spot, spot_len);
            if (system(cmd))
                die("spot %llu: driver failed at step %llu", (unsigned long long)spot_i, (unsigned long long)g_step);
            spot_check_at = g_step + (uint64_t)spot_len;
        }
        if (g_step == spot_check_at) {
            /* every file the simulator wrote must match the real root ... */
            for (size_t k = 0; k < g_ndirty; k++) {
                char path[4200];
                snprintf(path, sizeof path, "%s/%s", spot, g_dirty[k]->key);
                size_t n;
                uint8_t *d = slurp(path, &n);
                if (n != g_dirty[k]->len || memcmp(d, g_dirty[k]->data, n))
                    die("spot %llu (steps %llu..%llu): %s differs: real '%.*s', simulator '%.*s'",
                        (unsigned long long)spot_i, (unsigned long long)(g_step - spot_len),
                        (unsigned long long)g_step, g_dirty[k]->key, (int)(n < 64 ? n : 64), d,
                        (int)(g_dirty[k]->len < 64 ? g_dirty[k]->len : 64), g_dirty[k]->data);
                free(d);
                g_dirty[k]->dirty = 0;
            }
            /* ... and real curl must not have written anything else */
            char cmd[8800];
            snprintf(cmd, sizeof cmd, "cd %s && find . -type f -newer status/spot-marker ! -path './status/*' -printf '%%P\\n'", spot);
            FILE *pf = popen(cmd, "r");
            char line[4200];
            while (pf && fgets(line, sizeof line, pf)) {
                line[strcspn(line, "\n")] = 0;
                struct ent *e = fs_get(line, strlen(line));
                int found = 0;
                for (size_t k = 0; e && k < g_ndirty; k++)
                    found |= g_dirty[k] == e;
                if (!found)
                    die("spot %llu: real curl wrote %s, the simulator did not", (unsigned long long)spot_i, line);
            }
            if (pf)
                pclose(pf);
            g_ndirty = 0;
            spot_ok++;
            spot_i++;
            spot_check_at = UINT64_MAX;
            fprintf(stderr, "curlsim: spot %llu/%lld ok (steps %llu..%llu)\n", (unsigned long long)spot_ok,
                    spot_count, (unsigned long long)(g_step - spot_len), (unsigned long long)g_step);
        }
        struct prog *pg = program_for(nextcfg);
        g_tpl = pg->name;
        pg->runs++;
        run_step(pg);

        int is_ecall = !strcmp(pg->name, "ecall");
        if (lockstep && strcmp(pg->name, "boot") && strcmp(pg->name, "halted")) {
            uint32_t pc0 = ref.pc;
            int r = rv_step(&ref);
            if (r == RV_FAULT)
                die("lockstep: reference faulted: %s", ref.fault);
            if ((r == RV_ECALL) != is_ecall || (r == RV_EBREAK) != !strcmp(pg->name, "ebreak"))
                die("lockstep: reference stopped with %d at pc %08x but template is %s", r, pc0, pg->name);
            compare_all(&ref, "after step");
            if (ref.st_n) {
                char k[32];
                uint32_t a = ref.st_addr;
                snprintf(k, sizeof k, "mem/%02x/%02x/%02x/%02x", a >> 24, (a >> 16) & 255, (a >> 8) & 255, a & 255);
                struct ent *e = fs_get(k, 15);
                if (ent_word(e) != rv_load32(&ref, a))
                    die("lockstep: store to %s: %08x in files, %08x in reference", k, ent_word(e), rv_load32(&ref, a));
            }
            for (int k = 0; k < g_nwritten; k++) {
                struct ent *e = g_written[k];
                uint32_t a;
                if (mem_addr(e->key, e->klen, &a) && ent_word(e) != rv_load32(&ref, a))
                    die("lockstep: %s is %08x in files, %08x in reference", e->key, ent_word(e), rv_load32(&ref, a));
                if (!mem_addr(e->key, e->klen, &a) && strncmp(e->key, "cpu/", 4) && strcmp(e->key, "next.cfg") &&
                    strncmp(e->key, "frames/", 7) && strncmp(e->key, "ctl/", 4))
                    die("lockstep: step wrote unexpected file %s", e->key);
            }
        }
        if (is_ecall) {
            struct ent *fe = NULL;
            for (int k = 0; k < g_nwritten; k++)
                if (!strncmp(g_written[k]->key, "frames/", 7))
                    fe = g_written[k];
            if (!fe)
                die("ecall step wrote no frame");
            if (lockstep) {
                frame_string(&ref, ref_frame);
                if (fe->len != 16192 * 8 || memcmp(fe->data, ref_frame, fe->len))
                    die("lockstep: %s differs from the reference frame", fe->key);
            }
            if (frames_out)
                write_file(frames_out, fe->key + 7, fe->data, fe->len);
            struct sha256 s;
            char hx[65];
            sha256_init(&s);
            sha256_update(&s, fe->data, fe->len);
            sha256_hex(&s, hx);
            if (sf) {
                fprintf(sf, "%.8s %llu %llu %s\n", fe->key + 7, (unsigned long long)(g_step + 1 - frame_start),
                        (unsigned long long)(step_base + g_step + 1), hx);
                fflush(sf);
            }
            frame_start = g_step + 1;
            frames++;
            if (!quiet)
                fprintf(stderr, "curlsim: frame %.8s at step %llu\n", fe->key + 7,
                        (unsigned long long)(step_base + g_step + 1));
            if (handoff >= 0 && (long long)frames == handoff && dump) {
                char hh[65];
                g_step++;
                dump_state(dump);
                state_hash(hh, 0);
                fprintf(stderr, "curlsim: handoff after frame %lld at step %llu, state sha256 %s\n", handoff - 1,
                        (unsigned long long)(step_base + g_step), hh);
                if (sf)
                    fprintf(sf, "# handoff_frame %lld\n# handoff_step %llu\n# handoff_state_sha256 %s\n", handoff,
                            (unsigned long long)(step_base + g_step), hh);
                g_step--;
                dump = NULL;
            }
            if (max_frames >= 0 && (long long)frames >= max_frames) {
                g_step++;
                break;
            }
        }
        if (trace_every && g_step % trace_every == 0) {
            clock_gettime(CLOCK_MONOTONIC, &t1);
            double secs = (t1.tv_sec - t0.tv_sec) + (t1.tv_nsec - t0.tv_nsec) / 1e9;
            fprintf(stderr, "curlsim: step %llu, %.0f steps/s\n", (unsigned long long)g_step, g_step / secs);
        }
        nextcfg = fs_get("next.cfg", 8);
        if ((stop = fs_get("ctl/stop", 8)) && !stop->isdir) {
            g_step++;
            if (!quiet)
                fprintf(stderr, "curlsim: ctl/stop: %.*s\n", (int)stop->len, stop->data);
            break;
        }
    }
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double secs = (t1.tv_sec - t0.tv_sec) + (t1.tv_nsec - t0.tv_nsec) / 1e9;
    g_tpl = "-";

    if (lockstep)
        compare_memory(&ref);
    if (spot) {
        fprintf(stderr, "curlsim: spot checks: %llu of %lld passed\n", (unsigned long long)spot_ok, spot_count);
        if ((long long)spot_ok != spot_count)
            rc = 5;
    }
    if (test) {
        uint32_t gp = ent_word(g_reg[3]);
        rc = gp == 1 ? 0 : 1;
        if (rc)
            fprintf(stderr, "curlsim: test FAILED (gp=%u)\n", gp);
    }
    char sh[65];
    state_hash(sh, 0);
    fprintf(stderr, "curlsim: %llu steps, %llu frames, %llu lookups, %.2f s, %.0f steps/s%s, state sha256 %s\n",
            (unsigned long long)(step_base + g_step), (unsigned long long)frames, (unsigned long long)g_lookups, secs,
            g_step / secs, lockstep ? " (lockstep OK)" : "", sh);
    if (sf) {
        fprintf(sf, "# steps %llu\n# lookups %llu\n# state_sha256 %s\n# per-template steps\n",
                (unsigned long long)(step_base + g_step), (unsigned long long)g_lookups, sh);
        for (int j = 0; j < PCACHE; j++)
            (void)j;
        for (uint64_t i = 0; i < g_cap; i++)
            if (g_tab[i] && g_tab[i]->compiled && ((struct prog *)g_tab[i]->compiled)->runs)
                fprintf(sf, "# %-10s %llu\n", ((struct prog *)g_tab[i]->compiled)->name,
                        (unsigned long long)((struct prog *)g_tab[i]->compiled)->runs);
        fclose(sf);
    }
    if (dump)
        dump_state(dump);
    if (save)
        save_state(save, want, step_base + g_step, frames);
    return rc;
}
