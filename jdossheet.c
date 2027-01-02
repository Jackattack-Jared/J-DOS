/* jdossheet - a small spreadsheet for J-DOS (installed as C:\APPS\SHEET)
 *
 *   sheet [file.csv]
 *
 * Files are plain CSV. Formulas are saved as they are typed (=SUM(A1:A9)), and Excel, LibreOffice
 * and Google Sheets turn them back into formulas when they open the file.
 *
 * Needs jdosedit.c in the same folder (it shares the screen, menu and dialog code).
 * Build:  gcc -O2 -Wall -static -o sheet jdossheet.c -lm
 */
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-variable"
#pragma GCC diagnostic ignored "-Wunused-but-set-variable"
#define main edit_main
#include "jdosedit.c"
#undef main

#include <math.h>
#include <sys/resource.h>

#define ROWS 9999
#define COLS 256
#define MAXTEXT 2000

/* ------------------------------------------------------------ cells */

enum { T_EMPTY, T_NUM, T_STR, T_BOOL, T_ERR };
enum { E_PARSE = 1, E_DIV, E_REF, E_NAME, E_VALUE, E_NUM, E_CIRC };
static const char *const etext[] = {"", "#ERROR!", "#DIV/0!", "#REF!", "#NAME?", "#VALUE!", "#NUM!", "#CIRC!"};

typedef struct {
    int t, e;
    double n;
    const char *s;
} V;

typedef struct {
    char *src;
    V v;
    int state; /* 0 not worked out yet, 1 busy, 2 done */
} Cell;

static Cell *grid[ROWS][COLS];
static int maxr = -1, maxc = -1; /* the used part of the sheet */

static V vnum(double n)
{
    V v = {T_NUM, 0, n, NULL};
    if (!isfinite(n)) {
        v.t = T_ERR;
        v.e = E_NUM;
    }
    return v;
}
static V verr(int e) { V v = {T_ERR, e, 0, NULL}; return v; }
static V vbool(int b) { V v = {T_BOOL, 0, b ? 1 : 0, NULL}; return v; }
static V vstr(const char *s) { V v = {T_STR, 0, 0, s}; return v; }

/* strings made by formulas live until the next recalculation */
struct chunk { struct chunk *next; };
static struct chunk *arena = NULL;
static char *keep(size_t n)
{
    struct chunk *c = xrealloc(NULL, sizeof *c + n);
    c->next = arena;
    arena = c;
    return (char *)(c + 1);
}
static void arena_free(void)
{
    while (arena) {
        struct chunk *n = arena->next;
        free(arena);
        arena = n;
    }
}

/* 12  -3.5  1,234.50  $20  15%  1e6  -> a number */
static int parse_number(const char *s, double *out)
{
    char b[64];
    int n = 0, digits = 0, dot = 0, exp = 0, neg = 0, dollar = 0;
    double v;
    char *end;
    while (*s == ' ')
        s++;
    if (*s == '-' || *s == '+')
        neg = *s++ == '-';
    if (*s == '$') {
        s++;
        dollar = 1;
        if (*s == '-' && !neg) {
            neg = 1;
            s++;
        }
    }
    for (; *s && n < 60; s++) {
        if (isdigit((unsigned char)*s)) {
            digits++;
            b[n++] = *s;
        } else if (*s == '.' && !dot && !exp) {
            dot = 1;
            b[n++] = *s;
        } else if (*s == ',' && digits && !dot && !exp && isdigit((unsigned char)s[1]) && isdigit((unsigned char)s[2]) &&
                   isdigit((unsigned char)s[3]) && !isdigit((unsigned char)s[4])) {
            continue; /* thousands */
        } else if ((*s == 'e' || *s == 'E') && digits && !exp && !dollar) {
            const char *q = s + 1;
            if (*q == '+' || *q == '-')
                q++;
            if (!isdigit((unsigned char)*q))
                return 0;
            exp = 1;
            b[n++] = 'e';
            if (s[1] == '+' || s[1] == '-')
                b[n++] = *++s;
        } else {
            break;
        }
    }
    if (!digits)
        return 0;
    b[n] = 0;
    v = strtod(b, &end);
    if (*end)
        return 0;
    while (*s == ' ')
        s++;
    if (*s == '%') {
        v /= 100;
        s++;
    }
    while (*s == ' ')
        s++;
    if (*s || !isfinite(v))
        return 0;
    *out = neg ? -v : v;
    return 1;
}

/* a value as text, at full precision */
static void num_text(double n, char *b, size_t sz)
{
    if (n == 0)
        n = 0; /* no minus zero */
    snprintf(b, sz, "%.15g", n);
}

static const char *as_text(V v)
{
    char b[40];
    char *s;
    switch (v.t) {
    case T_STR: return v.s;
    case T_BOOL: return v.n != 0 ? "TRUE" : "FALSE";
    case T_NUM:
        num_text(v.n, b, sizeof b);
        s = keep(strlen(b) + 1);
        return strcpy(s, b);
    }
    return "";
}

/* turn a value into a number; 0 if it cannot be (then *v is the error) */
static int to_num(V *v)
{
    double d;
    switch (v->t) {
    case T_NUM: case T_BOOL: return 1;
    case T_EMPTY: v->n = 0; return 1;
    case T_STR:
        if (parse_number(v->s, &d)) {
            v->n = d;
            return 1;
        }
        *v = verr(E_VALUE);
    }
    return 0;
}

/* ------------------------------------------------------------ cell names */

typedef struct { int r, c, ar, ac; } Ref; /* ar, ac: written with a $ */

/* reads A1 or $A$1 at s; returns its length, or 0. Column or row out of range gives r = -1. */
static int read_ref(const char *s, Ref *f)
{
    const char *p = s;
    int c = 0, n = 0;
    long r = 0;
    f->ac = *p == '$';
    p += f->ac;
    while (isalpha((unsigned char)*p) && n < 4) {
        c = c * 26 + toupper((unsigned char)*p) - 'A' + 1;
        p++;
        n++;
    }
    if (n < 1 || n > 3)
        return 0;
    f->ar = *p == '$';
    p += f->ar;
    if (*p < '1' || *p > '9')
        return 0;
    for (n = 0; isdigit((unsigned char)*p); p++, n++)
        if (r < 1000000)
            r = r * 10 + *p - '0';
    if (isalnum((unsigned char)*p) || *p == '_' || *p == '(' || *p == '.')
        return 0;
    f->c = c - 1;
    f->r = (int)r - 1;
    if (f->c >= COLS || f->r >= ROWS)
        f->r = -1;
    return (int)(p - s);
}

static void col_name(int c, char *o)
{
    if (c >= 26)
        *o++ = (char)('A' + c / 26 - 1);
    *o++ = (char)('A' + c % 26);
    *o = 0;
}

static int ref_text(const Ref *f, char *o)
{
    char cn[4];
    col_name(f->c, cn);
    return sprintf(o, "%s%s%s%d", f->ac ? "$" : "", cn, f->ar ? "$" : "", f->r + 1);
}

/* ------------------------------------------------------------ formulas */

static const char *P;    /* where the formula is being read */
static int skip = 0;     /* reading a part whose value does not matter (the other side of an IF) */
static int nest = 0, perr = 0, depth = 0;
#define MAXDEPTH 30000

static V expr(void);
static V cell_value(int r, int c);

static void sp(void) { while (*P == ' ' || *P == '\t' || *P == '\n' || *P == '\r') P++; }

typedef struct {
    int range, r1, c1, r2, c2;
    V v;
} Arg;

static int arg_end(void)
{
    const char *q = P;
    while (*q == ' ')
        q++;
    return *q == ',' || *q == ';' || *q == ')' || !*q;
}

static void one_arg(Arg *a)
{
    Ref f, g;
    const char *start;
    int n;
    memset(a, 0, sizeof *a);
    sp();
    start = P;
    if ((n = read_ref(P, &f)) > 0) {
        P += n;
        sp();
        g = f;
        if (*P == ':') {
            P++;
            sp();
            n = read_ref(P, &g);
            if (!n) {
                perr = 1;
                a->v = verr(E_PARSE);
                return;
            }
            P += n;
        }
        if (arg_end()) {
            if (f.r < 0 || g.r < 0) {
                a->v = verr(E_REF);
                return;
            }
            a->range = 1;
            a->r1 = f.r < g.r ? f.r : g.r;
            a->r2 = f.r < g.r ? g.r : f.r;
            a->c1 = f.c < g.c ? f.c : g.c;
            a->c2 = f.c < g.c ? g.c : f.c;
            return;
        }
        P = start;
    }
    a->v = expr();
}

/* a range used where one value is needed */
static V arg_val(const Arg *a)
{
    if (!a->range)
        return a->v;
    if (a->r1 == a->r2 && a->c1 == a->c2)
        return cell_value(a->r1, a->c1);
    return verr(E_VALUE);
}

static int cmp_vals(const V *a, const V *b)
{
    int ta = a->t == T_EMPTY ? (b->t == T_STR ? T_STR : T_NUM) : a->t, tb = b->t == T_EMPTY ? (ta == T_STR ? T_STR : T_NUM) : b->t;
    if (ta != tb) /* like Excel: numbers, then text, then TRUE and FALSE */
        return ta < tb ? -1 : 1;
    if (ta == T_STR) {
        int k = strcasecmp(a->t == T_EMPTY ? "" : a->s, b->t == T_EMPTY ? "" : b->s);
        return k < 0 ? -1 : k > 0;
    }
    return a->n < b->n ? -1 : a->n > b->n;
}

/* ">5"  "<>done"  "apples"  12 */
static int matches(V cell, V crit)
{
    int op = 0, k;
    V want = crit;
    if (cell.t == T_ERR)
        return 0;
    if (crit.t == T_STR) {
        const char *s = crit.s;
        double d;
        if (s[0] == '<' && s[1] == '>') op = 1, s += 2;
        else if (s[0] == '<' && s[1] == '=') op = 2, s += 2;
        else if (s[0] == '>' && s[1] == '=') op = 3, s += 2;
        else if (s[0] == '<') op = 4, s++;
        else if (s[0] == '>') op = 5, s++;
        else if (s[0] == '=') s++;
        want = parse_number(s, &d) ? vnum(d) : vstr(s);
    }
    if (cell.t == T_EMPTY)
        return op == 1 ? !(want.t == T_STR && !*want.s) : op == 0 && want.t == T_STR && !*want.s;
    if (cell.t != want.t)
        return op == 1;
    k = cmp_vals(&cell, &want);
    switch (op) {
    case 1: return k != 0;
    case 2: return k <= 0;
    case 3: return k >= 0;
    case 4: return k < 0;
    case 5: return k > 0;
    }
    return k == 0;
}

static int cmp_dbl(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return x < y ? -1 : x > y;
}

static double round_to(double x, int d)
{
    double p = pow(10, d), y = fabs(x) * p, r;
    if (!isfinite(y))
        return x;
    r = floor(y + 0.5 + y * 4e-16); /* 1.005 rounds up, as people expect */
    return (x < 0 ? -r : r) / p;
}

static const char *const fnames[] = {"SUM", "AVERAGE", "AVG", "MIN", "MAX", "COUNT", "COUNTA", "PRODUCT", "MEDIAN",
                                     "ROUND", "INT", "ABS", "SQRT", "POWER", "MOD", "PI", "AND", "OR", "NOT",
                                     "SUMIF", "COUNTIF", "LEN", "UPPER", "LOWER", "IF", NULL};
enum { FN_SUM, FN_AVERAGE, FN_AVG, FN_MIN, FN_MAX, FN_COUNT, FN_COUNTA, FN_PRODUCT, FN_MEDIAN, FN_ROUND, FN_INT, FN_ABS,
       FN_SQRT, FN_POWER, FN_MOD, FN_PI, FN_AND, FN_OR, FN_NOT, FN_SUMIF, FN_COUNTIF, FN_LEN, FN_UPPER, FN_LOWER,
       FN_IF };

/* the functions that go through every number they are given */
static V aggregate(int fn, const Arg *a, int na)
{
    double sum = 0, mn = 0, mx = 0, prod = 1, *all = NULL;
    long cnt = 0, any = 0, cap = 0;
    int truth = fn == FN_AND;
    for (int i = 0; i < na; i++) {
        int r2 = a[i].range ? (a[i].r2 < maxr ? a[i].r2 : maxr) : 0, c2 = a[i].range ? (a[i].c2 < maxc ? a[i].c2 : maxc) : 0;
        for (int r = a[i].range ? a[i].r1 : 0; r <= r2; r++)
            for (int c = a[i].range ? a[i].c1 : 0; c <= c2; c++) {
                V v = a[i].range ? (grid[r][c] ? cell_value(r, c) : (V){T_EMPTY, 0, 0, NULL}) : a[i].v;
                if (v.t == T_EMPTY)
                    continue;
                any++;
                if (fn == FN_COUNTA)
                    continue;
                if (v.t == T_ERR) {
                    if (fn == FN_COUNT)
                        continue;
                    free(all);
                    return v;
                }
                if (a[i].range ? (v.t != T_NUM && !(v.t == T_BOOL && (fn == FN_AND || fn == FN_OR))) : !to_num(&v)) {
                    if (a[i].range || fn == FN_COUNT)
                        continue; /* text in a range is skipped */
                    free(all);
                    return v;
                }
                if (!cnt || v.n < mn)
                    mn = v.n;
                if (!cnt || v.n > mx)
                    mx = v.n;
                sum += v.n;
                prod *= v.n;
                if (fn == FN_AND)
                    truth = truth && v.n != 0;
                if (fn == FN_OR)
                    truth = truth || v.n != 0;
                if (fn == FN_MEDIAN) {
                    if (cnt == cap) {
                        cap = cap ? cap * 2 : 64;
                        all = xrealloc(all, (size_t)cap * sizeof *all);
                    }
                    all[cnt] = v.n;
                }
                cnt++;
            }
    }
    switch (fn) {
    case FN_SUM: return vnum(sum);
    case FN_AVERAGE: case FN_AVG: return cnt ? vnum(sum / (double)cnt) : verr(E_DIV);
    case FN_MIN: return vnum(mn);
    case FN_MAX: return vnum(mx);
    case FN_COUNT: return vnum((double)cnt);
    case FN_COUNTA: return vnum((double)any);
    case FN_PRODUCT: return vnum(cnt ? prod : 0);
    case FN_AND: case FN_OR: return cnt ? vbool(truth) : verr(E_VALUE);
    case FN_MEDIAN: {
        double m;
        if (!cnt)
            return verr(E_NUM);
        qsort(all, (size_t)cnt, sizeof *all, cmp_dbl);
        m = cnt % 2 ? all[cnt / 2] : (all[cnt / 2 - 1] + all[cnt / 2]) / 2;
        free(all);
        return vnum(m);
    }
    }
    return verr(E_NAME);
}

static V if_range(int fn, const Arg *a, int na)
{
    double sum = 0;
    long cnt = 0;
    V crit;
    if (na < 2 || na > (fn == FN_SUMIF ? 3 : 2) || !a[0].range || (na == 3 && !a[2].range))
        return verr(E_VALUE);
    crit = arg_val(&a[1]);
    if (crit.t == T_ERR)
        return crit;
    for (int r = a[0].r1; r <= a[0].r2 && r <= maxr; r++)
        for (int c = a[0].c1; c <= a[0].c2 && c <= maxc; c++) {
            if (!matches(cell_value(r, c), crit))
                continue;
            cnt++;
            if (fn == FN_SUMIF) {
                int rr = na == 3 ? a[2].r1 + r - a[0].r1 : r, cc = na == 3 ? a[2].c1 + c - a[0].c1 : c;
                V v = {T_EMPTY, 0, 0, NULL};
                if (rr < ROWS && cc < COLS)
                    v = cell_value(rr, cc);
                if (v.t == T_ERR)
                    return v;
                if (v.t == T_NUM)
                    sum += v.n;
            }
        }
    return vnum(fn == FN_SUMIF ? sum : (double)cnt);
}

static V simple(int fn, Arg *a, int na)
{
    static const signed char lo[] = {[FN_ROUND] = 1, [FN_INT] = 1, [FN_ABS] = 1, [FN_SQRT] = 1, [FN_POWER] = 2,
                                     [FN_MOD] = 2, [FN_NOT] = 1, [FN_LEN] = 1, [FN_UPPER] = 1, [FN_LOWER] = 1};
    V x, y = vnum(0);
    if (fn == FN_PI)
        return na ? verr(E_VALUE) : vnum(3.14159265358979323846);
    if (na < lo[fn] || na > (fn == FN_ROUND ? 2 : lo[fn]))
        return verr(E_VALUE);
    x = arg_val(&a[0]);
    if (x.t == T_ERR)
        return x;
    if (fn == FN_LEN)
        return vnum((double)strlen(as_text(x)));
    if (fn == FN_UPPER || fn == FN_LOWER) {
        const char *s = as_text(x);
        char *o = keep(strlen(s) + 1);
        int i;
        for (i = 0; s[i]; i++)
            o[i] = (char)(fn == FN_UPPER ? toupper((unsigned char)s[i]) : tolower((unsigned char)s[i]));
        o[i] = 0;
        return vstr(o);
    }
    if (!to_num(&x))
        return x;
    if (na > 1) {
        y = arg_val(&a[1]);
        if (y.t == T_ERR || !to_num(&y))
            return y;
    }
    switch (fn) {
    case FN_ROUND: return y.n < -15 || y.n > 15 ? x : vnum(round_to(x.n, (int)y.n));
    case FN_INT: return vnum(floor(x.n));
    case FN_ABS: return vnum(fabs(x.n));
    case FN_SQRT: return x.n < 0 ? verr(E_NUM) : vnum(sqrt(x.n));
    case FN_POWER: return x.n == 0 && y.n < 0 ? verr(E_DIV) : vnum(pow(x.n, y.n));
    case FN_MOD: return y.n == 0 ? verr(E_DIV) : vnum(x.n - y.n * floor(x.n / y.n));
    case FN_NOT: return vbool(x.n == 0);
    }
    return verr(E_NAME);
}

static void close_paren(void)
{
    sp();
    if (*P == ')')
        P++;
    else if (*P) /* a missing ) at the very end is forgiven */
        perr = 1;
}

static int next_arg(void)
{
    sp();
    if (*P == ',' || *P == ';') {
        P++;
        return 1;
    }
    return 0;
}

static V call(const char *name, int len)
{
    int fn, na = 0;
    Arg *a;
    V v;
    for (fn = 0; fnames[fn]; fn++)
        if ((int)strlen(fnames[fn]) == len && strncasecmp(name, fnames[fn], (size_t)len) == 0)
            break;
    if (fn == FN_IF) {
        V c = expr(), res = vbool(0);
        int yes, bad = 0;
        if (c.t == T_ERR || !to_num(&c))
            bad = 1;
        yes = !bad && c.n != 0;
        if (!next_arg()) {
            perr = 1;
            return verr(E_PARSE);
        }
        skip += !yes;
        v = expr();
        skip -= !yes;
        if (yes)
            res = v;
        if (next_arg()) {
            skip += yes || bad;
            v = expr();
            skip -= yes || bad;
            if (!yes && !bad)
                res = v;
        }
        close_paren();
        return bad ? c : res;
    }
    a = xrealloc(NULL, 32 * sizeof *a);
    sp();
    if (*P && *P != ')')
        do {
            if (na == 32) {
                perr = 1;
                break;
            }
            one_arg(&a[na++]);
        } while (!perr && next_arg());
    close_paren();
    if (perr)
        v = verr(E_PARSE);
    else if (skip)
        v = vnum(0);
    else if (!fnames[fn])
        v = verr(E_NAME);
    else if (fn == FN_SUMIF || fn == FN_COUNTIF)
        v = if_range(fn, a, na);
    else if (fn <= FN_MEDIAN || fn == FN_AND || fn == FN_OR)
        v = na ? aggregate(fn, a, na) : verr(E_VALUE);
    else
        v = simple(fn, a, na);
    free(a);
    return v;
}

static V primary(void)
{
    V v = verr(E_PARSE);
    Ref f;
    int n;
    sp();
    if (*P == '(') {
        P++;
        v = expr();
        close_paren();
        return v;
    }
    if (*P == '"') {
        char *o = keep(strlen(P) + 1), *q = o;
        for (P++; *P; P++) {
            if (*P == '"') {
                if (P[1] != '"')
                    break;
                P++;
            }
            *q++ = *P;
        }
        *q = 0;
        if (*P == '"')
            P++;
        return vstr(o);
    }
    if (isdigit((unsigned char)*P) || (*P == '.' && isdigit((unsigned char)P[1]))) {
        char *end;
        double d;
        if (*P == '0' && (P[1] == 'x' || P[1] == 'X')) {
            perr = 1;
            return v;
        }
        d = strtod(P, &end);
        P = end;
        return vnum(d);
    }
    if (*P == '#') { /* a reference that was deleted */
        for (n = 1; etext[n < E_CIRC ? n : E_CIRC]; n++) {
            size_t l = strlen(etext[n]);
            if (strncmp(P, etext[n], l) == 0) {
                P += l;
                return verr(n);
            }
            if (n == E_CIRC)
                break;
        }
        perr = 1;
        return v;
    }
    if ((n = read_ref(P, &f)) > 0) {
        P += n;
        sp();
        if (*P == ':') { /* a range on its own has no single value */
            P++;
            sp();
            n = read_ref(P, &f);
            P += n;
            if (!n)
                perr = 1;
            return verr(E_VALUE);
        }
        if (skip)
            return vnum(0);
        return f.r < 0 ? verr(E_REF) : cell_value(f.r, f.c);
    }
    if (isalpha((unsigned char)*P)) {
        const char *s = P;
        while (isalnum((unsigned char)*P) || *P == '_' || *P == '.')
            P++;
        n = (int)(P - s);
        sp();
        if (*P == '(') {
            P++;
            return call(s, n);
        }
        if (n == 4 && strncasecmp(s, "TRUE", 4) == 0)
            return vbool(1);
        if (n == 5 && strncasecmp(s, "FALSE", 5) == 0)
            return vbool(0);
        return verr(E_NAME);
    }
    perr = 1;
    return v;
}

static V unary(void)
{
    V v;
    int neg = 0, sign = 0;
    for (sp(); *P == '-' || *P == '+'; sp()) {
        sign = 1;
        neg ^= *P++ == '-';
    }
    v = primary();
    for (sp(); *P == '%'; sp()) {
        P++;
        if (v.t != T_ERR && to_num(&v))
            v = vnum(v.n / 100);
    }
    if (sign && v.t != T_ERR && to_num(&v))
        v = vnum(neg ? -v.n : v.n);
    return v;
}

static V arith(V a, V b, char op)
{
    double r;
    if (a.t == T_ERR || !to_num(&a))
        return a;
    if (b.t == T_ERR || !to_num(&b))
        return b;
    switch (op) {
    case '+': case '-':
        r = op == '+' ? a.n + b.n : a.n - b.n;
        /* 0.3-0.1-0.2 is nothing, not 0.00000000000000003 */
        if (fabs(r) < 2e-15 * (fabs(a.n) + fabs(b.n)))
            r = 0;
        return vnum(r);
    case '*': return vnum(a.n * b.n);
    case '/': return b.n == 0 ? verr(E_DIV) : vnum(a.n / b.n);
    }
    return a.n == 0 && b.n < 0 ? verr(E_DIV) : vnum(pow(a.n, b.n));
}

static V power(void)
{
    V a = unary();
    for (sp(); *P == '^' && !perr; sp()) {
        P++;
        a = arith(a, unary(), '^');
    }
    return a;
}

static V term(void)
{
    V a = power();
    for (sp(); (*P == '*' || *P == '/') && !perr; sp()) {
        char op = *P++;
        a = arith(a, power(), op);
    }
    return a;
}

static V sum_expr(void)
{
    V a = term();
    for (sp(); (*P == '+' || *P == '-') && !perr; sp()) {
        char op = *P++;
        a = arith(a, term(), op);
    }
    return a;
}

static V concat(void)
{
    V a = sum_expr();
    for (sp(); *P == '&' && !perr; sp()) {
        V b;
        const char *x, *y;
        char *o;
        P++;
        b = sum_expr();
        if (a.t == T_ERR)
            continue;
        if (b.t == T_ERR) {
            a = b;
            continue;
        }
        x = as_text(a);
        y = as_text(b);
        if (strlen(x) + strlen(y) > 32000) {
            a = verr(E_VALUE);
            continue;
        }
        o = keep(strlen(x) + strlen(y) + 1);
        strcpy(o, x);
        strcat(o, y);
        a = vstr(o);
    }
    return a;
}

static V expr(void)
{
    V a;
    if (++nest > 60) {
        perr = 1;
        nest--;
        return verr(E_PARSE);
    }
    a = concat();
    for (sp(); (*P == '=' || *P == '<' || *P == '>') && !perr; sp()) {
        char o1 = *P++, o2 = 0;
        V b;
        int k;
        if ((o1 == '<' && (*P == '>' || *P == '=')) || (o1 == '>' && *P == '='))
            o2 = *P++;
        b = concat();
        if (a.t == T_ERR)
            continue;
        if (b.t == T_ERR) {
            a = b;
            continue;
        }
        k = cmp_vals(&a, &b);
        a = vbool(o1 == '=' ? k == 0 : o1 == '<' ? (o2 == '>' ? k != 0 : o2 ? k <= 0 : k < 0) : o2 ? k >= 0 : k > 0);
    }
    nest--;
    return a;
}

static V run_formula(const char *s)
{
    const char *op = P;
    int os = skip, on = nest, oe = perr;
    V v;
    P = s;
    skip = nest = perr = 0;
    v = expr();
    sp();
    if (*P || perr)
        v = verr(E_PARSE);
    P = op;
    skip = os;
    nest = on;
    perr = oe;
    return v.t == T_EMPTY ? vnum(0) : v;
}

static V cell_value(int r, int c)
{
    Cell *p = grid[r][c];
    V v = {T_EMPTY, 0, 0, NULL};
    if (!p || skip)
        return v;
    if (p->state == 2)
        return p->v;
    if (p->state == 1 || depth > MAXDEPTH)
        return verr(E_CIRC);
    p->state = 1;
    if (p->src[0] == '=' && p->src[1]) {
        depth++;
        v = run_formula(p->src + 1);
        depth--;
    } else {
        double d;
        if (p->src[0] == '\'')
            v = vstr(p->src + 1);
        else if (parse_number(p->src, &d))
            v = vnum(d);
        else if (strcasecmp(p->src, "TRUE") == 0 || strcasecmp(p->src, "FALSE") == 0)
            v = vbool(toupper((unsigned char)p->src[0]) == 'T');
        else
            v = vstr(p->src);
    }
    p->v = v;
    p->state = 2;
    return v;
}

static void recalc(void)
{
    int mr = -1, mc = -1;
    for (int r = 0; r <= maxr; r++)
        for (int c = 0; c <= maxc; c++)
            if (grid[r][c]) {
                grid[r][c]->state = 0;
                mr = r;
                if (c > mc)
                    mc = c;
            }
    maxr = mr;
    maxc = mc;
    arena_free();
    for (int r = 0; r <= maxr; r++)
        for (int c = 0; c <= maxc; c++)
            if (grid[r][c])
                cell_value(r, c);
}

/* ------------------------------------------------------------ changing cells, with undo */

typedef struct { int r, c, group; char *was, *now; } Change;
static Change *J = NULL;
static int nj = 0, capj = 0, posj = 0, group = 0, logging = 1;

static char *sdup(const char *s)
{
    char *o;
    if (!s)
        return NULL;
    o = xrealloc(NULL, strlen(s) + 1);
    return strcpy(o, s);
}

static const char *src_at(int r, int c) { return grid[r][c] ? grid[r][c]->src : NULL; }

static void put_src(int r, int c, const char *s)
{
    Cell *p = grid[r][c];
    char *n = s && *s ? sdup(s) : NULL;
    if (p) {
        free(p->src);
        if (!n) {
            free(p);
            grid[r][c] = NULL;
            return;
        }
    } else {
        if (!n)
            return;
        p = xrealloc(NULL, sizeof *p);
        memset(p, 0, sizeof *p);
        grid[r][c] = p;
        if (r > maxr)
            maxr = r;
        if (c > maxc)
            maxc = c;
    }
    p->src = n;
}

static void drop_log(int from)
{
    for (int i = from; i < nj; i++) {
        free(J[i].was);
        free(J[i].now);
    }
    nj = from;
    if (posj > nj)
        posj = nj;
}

static void set_src(int r, int c, const char *s)
{
    const char *old = src_at(r, c);
    if (s && !*s)
        s = NULL;
    if (r < 0 || c < 0 || r >= ROWS || c >= COLS || (!old && !s) || (old && s && strcmp(old, s) == 0))
        return;
    if (logging) {
        drop_log(posj);
        if (nj == capj) {
            capj = capj ? capj * 2 : 256;
            J = xrealloc(J, (size_t)capj * sizeof *J);
        }
        J[nj].r = r;
        J[nj].c = c;
        J[nj].group = group;
        J[nj].was = sdup(old);
        J[nj].now = sdup(s);
        posj = ++nj;
    }
    put_src(r, c, s);
    modified = 1;
}

/* undo (dir -1) or redo (+1) one step; gives back the last cell touched */
static int step_log(int dir, int *r, int *c)
{
    int g;
    if (dir < 0 ? posj == 0 : posj == nj)
        return 0;
    g = J[dir < 0 ? posj - 1 : posj].group;
    while (dir < 0 ? (posj > 0 && J[posj - 1].group == g) : (posj < nj && J[posj].group == g)) {
        Change *k = &J[dir < 0 ? --posj : posj++];
        put_src(k->r, k->c, dir < 0 ? k->was : k->now);
        *r = k->r;
        *c = k->c;
    }
    modified = 1;
    recalc();
    return 1;
}

/* ------------------------------------------------------------ rewriting formulas */

enum { ADJ_COPY, ADJ_ROW, ADJ_COL };

/* where row (or column) x ends up after n lines are put in at pos (n < 0: taken out). -1: it is gone */
static int moved(int x, int pos, int n, int limit)
{
    if (n >= 0)
        return x >= pos ? (x + n < limit ? x + n : -1) : x;
    if (x < pos)
        return x;
    return x < pos - n ? -1 : x + n;
}

static int adj_one(Ref *f, int mode, int a, int b)
{
    if (f->r < 0)
        return 0;
    if (mode == ADJ_COPY) {
        if (!f->ar)
            f->r += a;
        if (!f->ac)
            f->c += b;
        return f->r >= 0 && f->r < ROWS && f->c >= 0 && f->c < COLS;
    }
    if (mode == ADJ_ROW)
        f->r = moved(f->r, a, b, ROWS);
    else
        f->c = moved(f->c, a, b, COLS);
    return f->r >= 0 && f->c >= 0;
}

/* gives a new text; also puts names in capitals */
static char *adjust(const char *s, int mode, int a, int b)
{
    size_t cap = strlen(s) * 3 + 64, n = 0;
    char *o = xrealloc(NULL, cap);
    int q = 0;
    if (s[0] != '=') {
        strcpy(o, s);
        return o;
    }
    for (int i = 0; s[i];) {
        Ref f, g;
        int l;
        if (n + 64 > cap)
            o = xrealloc(o, cap *= 2);
        if (s[i] == '"')
            q = !q;
        if (q || (i && (isalnum((unsigned char)s[i - 1]) || s[i - 1] == '_' || s[i - 1] == '.')) ||
            !(l = read_ref(s + i, &f))) {
            o[n++] = q ? s[i] : (char)toupper((unsigned char)s[i]);
            i++;
            continue;
        }
        {
            int j = i + l, l2 = 0;
            if (s[j] == ':' && (l2 = read_ref(s + j + 1, &g)) > 0) {
                int ok = f.r >= 0 && g.r >= 0;
                if (ok && mode != ADJ_COPY && b < 0) { /* a range shrinks when one of its ends is taken out */
                    int *lo = mode == ADJ_ROW ? &f.r : &f.c, *hi = mode == ADJ_ROW ? &g.r : &g.c;
                    if (*lo > *hi) {
                        int *t = lo;
                        lo = hi;
                        hi = t;
                    }
                    if (*lo >= a && *hi < a - b)
                        ok = 0;
                    else {
                        if (*lo >= a && *lo < a - b)
                            *lo = a - b;
                        if (*hi >= a && *hi < a - b)
                            *hi = a - 1;
                    }
                }
                ok = ok && adj_one(&f, mode, a, b) && adj_one(&g, mode, a, b);
                if (ok) {
                    n += (size_t)ref_text(&f, o + n);
                    o[n++] = ':';
                    n += (size_t)ref_text(&g, o + n);
                } else {
                    n += (size_t)sprintf(o + n, "#REF!");
                }
                i = j + 1 + l2;
                continue;
            }
            n += (size_t)(adj_one(&f, mode, a, b) ? ref_text(&f, o + n) : sprintf(o + n, "#REF!"));
            i = j;
        }
    }
    o[n] = 0;
    return o;
}

/* put in (n > 0) or take out (n < 0) rows or columns at pos; 0 if it does not fit */
static int shift_lines(int mode, int pos, int n)
{
    int mr = maxr, mc = maxc, h, w;
    char **nw;
    if (mr < 0)
        return 1;
    if (n > 0 && (mode == ADJ_ROW ? mr >= pos && mr + n >= ROWS : mc >= pos && mc + n >= COLS))
        return 0;
    h = mr + 1 + (mode == ADJ_ROW && n > 0 ? n : 0);
    w = mc + 1 + (mode == ADJ_COL && n > 0 ? n : 0);
    nw = xrealloc(NULL, (size_t)h * (size_t)w * sizeof *nw);
    memset(nw, 0, (size_t)h * (size_t)w * sizeof *nw);
    for (int r = 0; r <= mr; r++)
        for (int c = 0; c <= mc; c++) {
            int r2 = mode == ADJ_ROW ? moved(r, pos, n, ROWS) : r, c2 = mode == ADJ_COL ? moved(c, pos, n, COLS) : c;
            if (grid[r][c] && r2 >= 0 && c2 >= 0)
                nw[(size_t)r2 * (size_t)w + (size_t)c2] = adjust(grid[r][c]->src, mode, pos, n);
        }
    for (int r = 0; r < h; r++)
        for (int c = 0; c < w; c++) {
            char *t = nw[(size_t)r * (size_t)w + (size_t)c];
            set_src(r, c, t);
            free(t);
        }
    free(nw);
    return 1;
}

/* ------------------------------------------------------------ CSV files */

static char sep = ',';

static void clear_sheet(void)
{
    for (int r = 0; r <= maxr; r++)
        for (int c = 0; c <= maxc; c++)
            put_src(r, c, NULL);
    maxr = maxc = -1;
    drop_log(0);
    posj = 0;
    modified = 0;
}

/* 0 read, 1 there is no such file, -1 error in errno, -2 not a text file, -3 too big */
static int load_csv(const char *path)
{
    FILE *f;
    struct stat sb;
    char *b, *o;
    size_t n, i = 0;
    int r = 0, c = 0, best = 0, q = 0, cnt[3] = {0, 0, 0}, res = 0;

    if (stat(path, &sb) == 0 && S_ISDIR(sb.st_mode)) {
        errno = EISDIR;
        return -1;
    }
    f = fopen(path, "rb");
    if (!f)
        return errno == ENOENT ? 1 : -1;
    b = xrealloc(NULL, MAXFILE + 2);
    n = fread(b, 1, MAXFILE + 1, f);
    if (ferror(f)) {
        int e = errno;
        fclose(f);
        free(b);
        errno = e;
        return -1;
    }
    fclose(f);
    if (n > MAXFILE || memchr(b, 0, n)) {
        free(b);
        return n > MAXFILE ? -3 : -2;
    }
    b[n] = 0;
    if (n >= 3 && memcmp(b, "\xEF\xBB\xBF", 3) == 0)
        i = 3;
    /* comma, semicolon or tab? whichever the first line uses most */
    for (size_t k = i; k < n && (q || b[k] != '\n'); k++) {
        if (b[k] == '"')
            q = !q;
        else if (!q && b[k] == ',')
            cnt[0]++;
        else if (!q && b[k] == ';')
            cnt[1]++;
        else if (!q && b[k] == '\t')
            cnt[2]++;
    }
    for (int k = 1; k < 3; k++)
        if (cnt[k] > cnt[best])
            best = k;

    clear_sheet();
    logging = 0;
    sep = ",;\t"[best];
    crlf = memchr(b, '\n', n) ? strstr(b, "\r\n") != NULL : 1;
    o = xrealloc(NULL, n + 1);
    while (i < n) {
        size_t m = 0;
        if (b[i] == '"') {
            for (i++; i < n; i++) {
                if (b[i] == '"') {
                    if (b[i + 1] != '"')
                        break;
                    i++;
                }
                o[m++] = b[i];
            }
            if (i < n)
                i++;
        }
        while (i < n && b[i] != sep && b[i] != '\n' && !(b[i] == '\r' && b[i + 1] == '\n'))
            o[m++] = b[i++];
        o[m] = 0;
        if (m) {
            if (r >= ROWS || c >= COLS || m >= MAXTEXT) {
                res = -3; /* never open just a part: saving would throw the rest away */
                break;
            }
            set_src(r, c, o);
        }
        if (i < n && b[i] == sep) {
            c++;
            i++;
        } else {
            if (i < n && b[i] == '\r')
                i++;
            if (i < n)
                i++;
            r++;
            c = 0;
        }
    }
    free(o);
    free(b);
    logging = 1;
    if (res)
        clear_sheet();
    modified = 0;
    return res;
}

static int save_csv(const char *path)
{
    char tmp[1100];
    FILE *f;
    int e, ok;
    struct stat sb;
    if (stat(path, &sb) == 0 && access(path, W_OK) != 0)
        return -1;
    snprintf(tmp, sizeof tmp, "%s.new", path);
    f = fopen(tmp, "wb");
    if (!f)
        return -1;
    for (int r = 0; r <= maxr; r++) {
        for (int c = 0; c <= maxc; c++) {
            const char *s = src_at(r, c);
            if (c)
                fputc(sep, f);
            if (!s)
                continue;
            if (strchr(s, sep) || strpbrk(s, "\"\r\n") || s[0] == ' ' || s[strlen(s) - 1] == ' ') {
                fputc('"', f);
                for (; *s; s++) {
                    if (*s == '"')
                        fputc('"', f);
                    fputc(*s, f);
                }
                fputc('"', f);
            } else {
                fputs(s, f);
            }
        }
        fputs(crlf ? "\r\n" : "\n", f);
    }
    ok = fflush(f) == 0 && !ferror(f) && fsync(fileno(f)) == 0;
    e = errno;
    if (fclose(f) != 0 && ok) {
        ok = 0;
        e = errno;
    }
    if (ok && rename(tmp, path) != 0) {
        ok = 0;
        e = errno;
    }
    if (!ok) {
        unlink(tmp);
        errno = e;
        return -1;
    }
    return 0;
}

/* ------------------------------------------------------------ the screen */

static int cr = 0, cc = 0, tr = 0, lc = 0;  /* the cursor, and the top left cell on the screen */
static int marking = 0, ar = 0, ac = 0;     /* marking a block from (ar, ac) to the cursor */
static int width[COLS];
static int two_dec = 0;                     /* show worked-out numbers with two decimals */
static const char *entry = NULL;            /* the text being typed, while typing */

#define A_CUR A_G0
#define A_MARK A_G1
#define A_ERRC A_G2
#define GUT 5

static void block(int *r1, int *c1, int *r2, int *c2)
{
    int r0 = marking ? ar : cr, c0 = marking ? ac : cc;
    *r1 = r0 < cr ? r0 : cr;
    *r2 = r0 < cr ? cr : r0;
    *c1 = c0 < cc ? c0 : cc;
    *c2 = c0 < cc ? cc : c0;
}

/* a worked-out number, made to fit in w characters */
static void show_num(double n, char *b, size_t sz, int w)
{
    char t[64];
    if (two_dec) {
        snprintf(b, sz, "%.2f", fabs(n) < 0.005 ? 0.0 : n);
        if (strlen(b) > 40)
            num_text(n, b, sz);
    } else {
        num_text(n, b, sz);
        if (strlen(b) > (size_t)w && !strchr(b, 'e') && strchr(b, '.'))
            for (int p = 14; p > 0; p--) { /* fewer decimals, but never fewer whole digits */
                snprintf(t, sizeof t, "%.*g", p, n);
                if (strchr(t, 'e'))
                    break;
                if (strlen(t) <= (size_t)w) {
                    strcpy(b, t);
                    break;
                }
            }
        if (strlen(b) > (size_t)w && strchr(b, 'e'))
            for (int p = 14; p > 0 && strlen(b) > (size_t)w; p--)
                snprintf(b, sz, "%.*g", p, n);
    }
    if (strlen(b) > (size_t)w) {
        memset(b, '#', (size_t)w);
        b[w] = 0;
    }
}

/* what a cell shows; gives 1 if it goes on the right side */
static int shown_text(int r, int c, char *b, size_t sz, int w)
{
    Cell *p = grid[r][c];
    b[0] = 0;
    if (!p)
        return 0;
    if (p->v.t == T_ERR) {
        snprintf(b, sz, "%s", etext[p->v.e]);
        return 1;
    }
    if (p->v.t == T_NUM || p->v.t == T_BOOL) {
        if (p->src[0] == '=' && p->v.t == T_NUM)
            show_num(p->v.n, b, sz, w);
        else
            snprintf(b, sz, "%s", p->src[0] == '=' ? as_text(p->v) : p->src);
        if (strlen(b) > (size_t)w) {
            memset(b, '#', (size_t)w);
            b[w] = 0;
        }
        return 1;
    }
    snprintf(b, sz, "%s", p->v.s ? p->v.s : "");
    return 0;
}

static int col_from(int c) /* screen column where sheet column c starts */
{
    int x = GUT;
    for (int k = lc; k < c; k++)
        x += width[k];
    return x;
}

static void draw_sheet(int hi)
{
    char b[MAXTEXT + 8], nm[8], shown[PATH_MAX + 16];
    int lines = rows - 4, r1, c1, r2, c2;

    if (cr < tr)
        tr = cr;
    if (cr >= tr + lines)
        tr = cr - lines + 1;
    if (cc < lc)
        lc = cc;
    while (lc < cc && col_from(cc) + width[cc] > cols)
        lc++;
    block(&r1, &c1, &r2, &c2);

    fill(0, 0, cols, A_BAR);
    for (int m = 0; m < 4; m++) {
        snprintf(b, sizeof b, " %s ", mtitle[m]);
        puts_at(0, mx[m] - 1, b, m == hi ? A_BARSEL : A_BAR);
    }
    dos_display(have_name ? filename : "", shown, sizeof shown);
    if (!have_name)
        strcpy(shown, "(no name yet)");
    if (modified)
        strcat(shown, " *");
    if (cols - (int)strlen(shown) - 1 > 32)
        puts_at(0, cols - (int)strlen(shown) - 1, shown, A_BAR);

    /* the line that shows what is really in the cell */
    col_name(cc, nm);
    fill(1, 0, cols, A_EDIT);
    snprintf(b, sizeof b, "%s%d: ", nm, cr + 1);
    puts_at(1, 1, b, A_HILITE);
    if (!entry && src_at(cr, cc))
        puts_at(1, 1 + (int)strlen(b), src_at(cr, cc), A_EDIT);

    /* column letters */
    fill(2, 0, cols, A_BAR);
    for (int c = lc, x = GUT; c < COLS && x < cols; x += width[c++]) {
        int a = c >= c1 && c <= c2 ? A_BARSEL : A_BAR;
        col_name(c, nm);
        fill(2, x, x + width[c], a);
        puts_at(2, x + (width[c] - (int)strlen(nm)) / 2, nm, a);
    }

    for (int i = 0; i < lines; i++) {
        int r = tr + i, y = 3 + i;
        fill(y, 0, cols, A_EDIT);
        if (r >= ROWS)
            continue;
        snprintf(b, sizeof b, "%4d ", r + 1);
        puts_at(y, 0, b, r >= r1 && r <= r2 ? A_BARSEL : A_BAR);
        for (int c = lc, x = GUT; c < COLS && x < cols; x += width[c++]) {
            int in = r >= r1 && r <= r2 && c >= c1 && c <= c2;
            int a = r == cr && c == cc ? A_CUR : in && marking ? A_MARK : A_EDIT;
            int w = width[c], right = shown_text(r, c, b, sizeof b, w - 1), len = (int)strlen(b);
            if (a != A_EDIT)
                fill(y, x, x + w, a);
            if (!len)
                continue;
            if (grid[r][c]->v.t == T_ERR && a == A_EDIT)
                a = A_ERRC;
            if (right) {
                puts_at(y, x + w - 1 - (len < w ? len : w - 1), b, a);
            } else {
                /* long text runs on over empty cells beside it */
                int room = w, k = c + 1;
                while (room - 1 < len && k < COLS && !grid[r][k] && x + room < cols)
                    room += width[k++];
                for (int j = 0; j < len && j < room - (k < COLS && grid[r][k] ? 1 : 0); j++) {
                    int at = x + j, a2 = a;
                    if (at >= x + w) { /* keep the cursor and the marking visible under it */
                        int kk = c + 1, xx = x + w;
                        while (kk < COLS - 1 && at >= xx + width[kk])
                            xx += width[kk++];
                        a2 = r == cr && kk == cc ? A_CUR
                             : marking && r >= r1 && r <= r2 && kk >= c1 && kk <= c2 ? A_MARK : A_EDIT;
                    }
                    put(y, at, (unsigned char)b[j], a2);
                }
            }
        }
        /* blocks and cursor on empty cells that text ran over were painted before the text, so paint those edges again */
        if (r >= r1 && r <= r2)
            for (int c = lc, x = GUT; c < COLS && x < cols; x += width[c++])
                if ((r == cr && c == cc) || (marking && c >= c1 && c <= c2))
                    for (int j = x; j < x + width[c] && j < cols; j++)
                        fat[y * cols + j] = (unsigned char)(r == cr && c == cc ? A_CUR : A_MARK);
    }

    fill(rows - 1, 0, cols, A_BAR);
    if (msg[0]) {
        puts_at(rows - 1, 1, msg, A_BAR);
    } else if (entry) {
        puts_at(rows - 1, 1, "Enter=Done (down)   Tab=Done (right)   Esc=Cancel", A_BAR);
    } else if (marking) {
        double sum = 0;
        long n = 0;
        char s[40], a[40];
        for (int r = r1; r <= r2 && r <= maxr; r++)
            for (int c = c1; c <= c2 && c <= maxc; c++)
                if (grid[r][c] && grid[r][c]->v.t == T_NUM) {
                    sum += grid[r][c]->v.n;
                    n++;
                }
        show_num(sum, s, sizeof s, 11);
        show_num(n ? sum / (double)n : 0, a, sizeof a, 9);
        snprintf(b, sizeof b, "Sum %s  Avg %s  Count %ld   Ctrl+C=Copy  Ctrl+X=Cut  Esc=Stop", s, a, n);
        puts_at(rows - 1, 1, b, A_BAR);
    } else {
        puts_at(rows - 1, 1, "Type to fill in  F2=Edit  F8=Mark  Ctrl+S=Save  Ctrl+Z=Undo  F1=Help  F10=Menu", A_BAR);
    }
}

/* ------------------------------------------------------------ typing into a cell */

/* full: arrows move inside the text. Otherwise an arrow finishes the cell and moves on.
 * Gives the key that ended it (K_ESC when cancelled); the text is in buf. */
static int edit_line(char *buf, int full)
{
    int len = (int)strlen(buf), pos = len, x0, k;
    char nm[16];
    col_name(cc, nm);
    x0 = 1 + snprintf(nm + strlen(nm), 10, "%d: ", cr + 1);
    x0 = 1 + (int)strlen(nm);
    entry = buf;
    for (;;) {
        int w = cols - x0 - 1, start = pos > w - 1 ? pos - (w - 1) : 0;
        draw_sheet(-1);
        fill(1, x0, cols, A_INPUT);
        for (int i = 0; i < w && start + i < len; i++)
            put(1, x0 + i, (unsigned char)buf[start + i], A_INPUT);
        flush_frame(1, x0 + pos - start, 1);
        k = readkey();
        msg[0] = 0;
        if (buf[0] == '=')
            full = 1;
        switch (k) {
        case K_LEFT:
            if (!full)
                goto out;
            if (pos)
                pos--;
            break;
        case K_RIGHT:
            if (!full)
                goto out;
            if (pos < len)
                pos++;
            break;
        case K_HOME: pos = 0; break;
        case K_END: pos = len; break;
        case K_BS:
            if (pos) {
                memmove(buf + pos - 1, buf + pos, (size_t)(len - pos + 1));
                pos--;
                len--;
            }
            break;
        case K_DEL:
            if (pos < len) {
                memmove(buf + pos, buf + pos + 1, (size_t)(len - pos));
                len--;
            }
            break;
        case K_ENTER: case K_TAB: case K_ESC: case K_UP: case K_DOWN: case K_PGUP: case K_PGDN: goto out;
        default:
            if (k < 0) {
                k = K_ESC;
                goto out;
            }
            if (k >= 32 && k < 127 && len < MAXTEXT - 1) {
                memmove(buf + pos + 1, buf + pos, (size_t)(len - pos + 1));
                buf[pos++] = (char)k;
                len++;
            }
        }
    }
out:
    entry = NULL;
    return k;
}

static void move_to(int r, int c)
{
    cr = r < 0 ? 0 : r >= ROWS ? ROWS - 1 : r;
    cc = c < 0 ? 0 : c >= COLS ? COLS - 1 : c;
}

/* widen the column when text is cut off by its neighbour, or a number does not fit */
static void widen(int r, int c)
{
    int need;
    if (c < 0 || !grid[r][c])
        return;
    if (grid[r][c]->v.t == T_STR && (c + 1 >= COLS || !grid[r][c + 1]))
        return;
    need = (int)strlen(grid[r][c]->v.t == T_STR ? grid[r][c]->v.s : grid[r][c]->src[0] == '=' ? "" : grid[r][c]->src) + 2;
    if (need > 30)
        need = 30;
    if (width[c] < need)
        width[c] = need;
}

static void type_cell(const char *first, int full)
{
    char *buf = xrealloc(NULL, MAXTEXT + 8), *t;
    int k;
    snprintf(buf, MAXTEXT, "%s", first);
    marking = 0;
    k = edit_line(buf, full);
    if (k != K_ESC) {
        group++;
        t = adjust(buf, ADJ_COPY, 0, 0); /* capitals */
        set_src(cr, cc, t);
        free(t);
        recalc();
        widen(cr, cc);
        widen(cr, cc - 1);
        if (k == K_ENTER || k == K_DOWN)
            move_to(cr + 1, cc);
        else if (k == K_UP)
            move_to(cr - 1, cc);
        else if (k == K_TAB || k == K_RIGHT)
            move_to(cr, cc + 1);
        else if (k == K_LEFT)
            move_to(cr, cc - 1);
        else
            move_to(cr + (k == K_PGDN ? rows - 4 : 4 - rows), cc);
    }
    free(buf);
}

/* ------------------------------------------------------------ copy and paste */

static char **clip_t = NULL;
static int clip_h = 0, clip_w = 0, clip_r = 0, clip_c = 0, clip_cut = 0;

static void block_clear(void)
{
    int r1, c1, r2, c2;
    block(&r1, &c1, &r2, &c2);
    for (int r = r1; r <= r2 && r <= maxr; r++)
        for (int c = c1; c <= c2 && c <= maxc; c++)
            set_src(r, c, NULL);
}

static void block_copy(int cut)
{
    int r1, c1, r2, c2;
    block(&r1, &c1, &r2, &c2);
    for (int i = 0; i < clip_h * clip_w; i++)
        free(clip_t[i]);
    clip_h = r2 - r1 + 1;
    clip_w = c2 - c1 + 1;
    clip_r = r1;
    clip_c = c1;
    clip_cut = cut;
    clip_t = xrealloc(clip_t, (size_t)clip_h * (size_t)clip_w * sizeof *clip_t);
    for (int r = 0; r < clip_h; r++)
        for (int c = 0; c < clip_w; c++)
            clip_t[r * clip_w + c] = sdup(src_at(r1 + r, c1 + c));
    if (cut) {
        group++;
        block_clear();
        recalc();
    }
    marking = 0;
    snprintf(msg, sizeof msg, "%s %d cell%s. Go somewhere and press Ctrl+V", cut ? "Cut" : "Copied", clip_h * clip_w,
             clip_h * clip_w == 1 ? "" : "s");
}

static void paste(void)
{
    int r1, c1, r2, c2, th = 1, tw = 1;
    if (!clip_h) {
        snprintf(msg, sizeof msg, "Nothing to paste yet - copy something first (Ctrl+C)");
        return;
    }
    block(&r1, &c1, &r2, &c2);
    /* a marked block bigger than what was copied is filled with it */
    if (marking) {
        th = (r2 - r1 + 1) / clip_h > 1 ? (r2 - r1 + 1) / clip_h : 1;
        tw = (c2 - c1 + 1) / clip_w > 1 ? (c2 - c1 + 1) / clip_w : 1;
    }
    if (r1 + th * clip_h > ROWS || c1 + tw * clip_w > COLS) {
        snprintf(msg, sizeof msg, "That does not fit there");
        return;
    }
    group++;
    for (int r = 0; r < th * clip_h; r++)
        for (int c = 0; c < tw * clip_w; c++) {
            const char *s = clip_t[(r % clip_h) * clip_w + c % clip_w];
            char *t = NULL;
            if (s)
                t = clip_cut ? sdup(s) : adjust(s, ADJ_COPY, r1 + r - clip_r - r % clip_h, c1 + c - clip_c - c % clip_w);
            set_src(r1 + r, c1 + c, t);
            free(t);
        }
    recalc();
    marking = 0;
}

static void fill_down(void)
{
    int r1, c1, r2, c2;
    block(&r1, &c1, &r2, &c2);
    if (r1 == r2) { /* no block: copy the cell above */
        if (r1 == 0) {
            snprintf(msg, sizeof msg, "Mark a block with F8 first; its top row is copied down");
            return;
        }
        r1--;
    }
    group++;
    for (int c = c1; c <= c2; c++)
        for (int r = r1 + 1; r <= r2; r++) {
            char *t = src_at(r1, c) ? adjust(src_at(r1, c), ADJ_COPY, r - r1, 0) : NULL;
            set_src(r, c, t);
            free(t);
        }
    recalc();
    marking = 0;
}

/* =SUM( of the numbers right above, or else to the left */
static void auto_sum(void)
{
    char t[64], a[8];
    int r = cr, c = cc;
    if (src_at(cr, cc)) {
        snprintf(msg, sizeof msg, "Go to an empty cell under (or beside) some numbers first");
        return;
    }
    while (r > 0 && grid[r - 1][cc] && grid[r - 1][cc]->v.t == T_NUM)
        r--;
    if (r < cr) {
        col_name(cc, a);
        snprintf(t, sizeof t, "=SUM(%s%d:%s%d)", a, r + 1, a, cr);
    } else {
        char z[8];
        while (c > 0 && grid[cr][c - 1] && grid[cr][c - 1]->v.t == T_NUM)
            c--;
        if (c == cc) {
            snprintf(msg, sizeof msg, "There are no numbers right above or to the left");
            return;
        }
        col_name(c, a);
        col_name(cc - 1, z);
        snprintf(t, sizeof t, "=SUM(%s%d:%s%d)", a, cr + 1, z, cr + 1);
    }
    group++;
    set_src(cr, cc, t);
    recalc();
}

static void fit_cols(int c1, int c2)
{
    static char b[MAXTEXT + 8];
    for (int c = c1; c <= c2; c++) {
        int w = 0;
        for (int r = 0; r <= maxr; r++)
            if (grid[r][c]) {
                int l;
                shown_text(r, c, b, sizeof b, 24);
                l = (int)strlen(b);
                if (grid[r][c]->v.t == T_NUM && grid[r][c]->src[0] != '=')
                    l = (int)strlen(grid[r][c]->src);
                if (l > w)
                    w = l;
            }
        width[c] = !w ? 10 : w + 2 < 6 ? 6 : w + 2 > 30 ? 30 : w + 2;
    }
}

static void find_next(void)
{
    static char b[MAXTEXT + 8];
    long total, at;
    if (!lastfind[0] || maxr < 0) {
        snprintf(msg, sizeof msg, "Nothing to look for");
        return;
    }
    total = (long)(maxr + 1) * (maxc + 1);
    at = cr > maxr ? total - 1 : (long)cr * (maxc + 1) + (cc > maxc ? maxc : cc);
    for (long i = 1; i <= total; i++) {
        long k = (at + i) % total;
        int r = (int)(k / (maxc + 1)), c = (int)(k % (maxc + 1));
        if (!grid[r][c])
            continue;
        shown_text(r, c, b, sizeof b, 40);
        if (ci_find(b, lastfind) || ci_find(grid[r][c]->src, lastfind)) {
            move_to(r, c);
            return;
        }
    }
    snprintf(msg, sizeof msg, "Not found: %.60s", lastfind);
}

/* ------------------------------------------------------------ commands */

enum { X_NEW = 1, X_OPEN, X_SAVE, X_SAVEAS, X_EXIT, X_UNDO, X_REDO, X_CUT, X_COPY, X_PASTE, X_CLEAR, X_FILL, X_INSR, X_DELR,
       X_INSC, X_DELC, X_SUM, X_GOTO, X_FIND, X_FINDN, X_WIDTH, X_FIT, X_DEC, X_KEYS, X_FORM, X_FUNC, X_ABOUT };

static const struct mitem x0[] = {{"New", "Ctrl+N", X_NEW}, {"Open...", "Ctrl+O", X_OPEN}, {"Save", "Ctrl+S", X_SAVE},
                                  {"Save As...", "", X_SAVEAS}, {"", "", 0}, {"Exit", "Ctrl+Q", X_EXIT}, {NULL, NULL, 0}};
static const struct mitem x1[] = {{"Undo", "Ctrl+Z", X_UNDO}, {"Redo", "Ctrl+Y", X_REDO}, {"", "", 0},
                                  {"Cut", "Ctrl+X", X_CUT}, {"Copy", "Ctrl+C", X_COPY}, {"Paste", "Ctrl+V", X_PASTE},
                                  {"Clear", "Del", X_CLEAR}, {"Fill down", "Ctrl+D", X_FILL}, {"", "", 0},
                                  {"Insert row", "", X_INSR}, {"Delete row", "", X_DELR}, {"Insert column", "", X_INSC},
                                  {"Delete column", "", X_DELC}, {NULL, NULL, 0}};
static struct mitem x2[] = {{"Add up the numbers above", "Ctrl+T", X_SUM}, {"", "", 0}, {"Go to cell...", "Ctrl+G", X_GOTO},
                            {"Find...", "Ctrl+F", X_FIND}, {"Find next", "F3", X_FINDN}, {"", "", 0},
                            {"Column width...", "", X_WIDTH}, {"Fit columns to text", "", X_FIT}, {"", "", X_DEC},
                            {NULL, NULL, 0}};
static const struct mitem x3[] = {{"Keys", "F1", X_KEYS}, {"Formulas", "", X_FORM}, {"Functions", "", X_FUNC},
                                  {"About", "", X_ABOUT}, {NULL, NULL, 0}};

static const char *const sh_keys[] = {
    "Just type to fill in a cell. Enter goes down, Tab goes right.",
    "F2           change what is in a cell",
    "F8           start marking a block, then use the arrows",
    "Ctrl+C / X / V   copy, cut, paste (formulas adjust themselves)",
    "Ctrl+D       fill a marked block with its top row",
    "Ctrl+T       add up the numbers above the cell",
    "Ctrl+Z / Y   undo, redo            Del      clear",
    "Ctrl+F, F3   find, find next       Ctrl+G   go to a cell",
    "Ctrl+S       save                  Ctrl+O   open",
    "Ctrl+N       new                   Ctrl+Q   quit",
    "Home, End, PgUp, PgDn, Ctrl+Home, Ctrl+End   get around",
    "F10 or Alt+F / Alt+E / Alt+S / Alt+H open the menus", NULL};
static const char *const sh_form[] = {
    "A formula starts with = and can use other cells:",
    "  =B2*C2          =A1+A2-A3          =(B1+B2)/2",
    "  =SUM(A1:A9)     everything from A1 down to A9", "",
    "+ - * /  as usual     ^  power     %  percent     &  joins text",
    "=  <>  <  >  <=  >=   compare, as in  =IF(A1>10,\"big\",\"small\")", "",
    "When you copy a formula, its cells move along with it. Put a $ in",
    "front to stop that: $B$1 always means B1.", "",
    "#DIV/0!  divided by zero        #VALUE!  text where a number goes",
    "#NAME?   no such function       #REF!    that cell is gone",
    "#CIRC!   it depends on itself   #ERROR!  cannot be read",
    "####     the column is too narrow", NULL};
static const char *const sh_func[] = {
    "SUM(A1:A9)            add up          PRODUCT   multiply",
    "AVERAGE  the average  MEDIAN  the middle one   MIN  MAX",
    "COUNT                 how many numbers",
    "COUNTA                how many cells are not empty",
    "IF(A1>5,\"yes\",\"no\")   choose         AND  OR  NOT",
    "SUMIF(A1:A9,\"food\",B1:B9)   add up B where A is food",
    "COUNTIF(A1:A9,\">5\")   how many are more than 5",
    "ROUND(A1,2)           round to 2 decimals",
    "INT  ABS  SQRT  POWER(2,8)  MOD(7,3)  PI()",
    "LEN  UPPER  LOWER     for text", NULL};
static const char *const sh_about[] = {
    "SHEET - a small spreadsheet for J-DOS", "",
    "Files are .CSV, so Excel, LibreOffice and Google Sheets open them.",
    "Formulas come along. Column widths and colours do not.", NULL};

static int sh_save(void)
{
    char shown[PATH_MAX + 16];
    int e;
    if (save_csv(filename) == 0) {
        modified = 0;
        dos_display(filename, shown, sizeof shown);
        snprintf(msg, sizeof msg, "Saved to %.200s", shown);
        return 1;
    }
    e = errno;
    snprintf(msg, sizeof msg, "Cannot save: %s%s", strerror(e), e == EROFS ? " (locked - see HELP UNLOCK)" : "");
    return 0;
}

static void name_to_path(const char *in, char *out, size_t sz)
{
    char m[1000];
    const char *base;
    map_path(in, m, sizeof m);
    base = strrchr(m, '/');
    base = base ? base + 1 : m;
    snprintf(out, sz, "%s%s", m, strchr(base, '.') ? "" : ".csv");
}

static int sh_save_as(void)
{
    char in[1024] = "", path[1024], shown[PATH_MAX + 16];
    if (have_name)
        dos_display(filename, in, 1000);
    if (!prompt_input("Save As", "File name (.CSV is added for you):", in, 900) || !in[0])
        return 0;
    name_to_path(in, path, sizeof path);
    if (access(path, F_OK) == 0 && (!have_name || strcmp(path, filename) != 0)) {
        if (ask_ync("There is a file with that name. Replace it?") != 'y')
            return 0;
    }
    snprintf(filename, sizeof filename, "%s", path);
    have_name = 1;
    return sh_save();
}

static int sh_may_leave(void)
{
    int a;
    if (!modified)
        return 1;
    a = ask_ync("Save your changes first?");
    if (a == 'c')
        return 0;
    if (a == 'y')
        return have_name ? sh_save() : sh_save_as();
    return 1;
}

static void sh_new(void)
{
    clear_sheet();
    sep = ',';
    crlf = 1;
    have_name = 0;
    filename[0] = 0;
    cr = cc = tr = lc = marking = 0;
    for (int c = 0; c < COLS; c++)
        width[c] = 10;
}

static void sh_open(const char *path)
{
    int k = load_csv(path);
    if (k == -1)
        snprintf(msg, sizeof msg, "Cannot open the file: %s", strerror(errno));
    else if (k == -2)
        snprintf(msg, sizeof msg, "That is not a CSV file. In Excel, use Save As and pick CSV");
    else if (k == -3)
        snprintf(msg, sizeof msg, "That file is too big for SHEET (%d rows, %d columns), so it was not opened", ROWS, COLS);
    if (k < 0) {
        if (k == -3)
            sh_new();
        return;
    }
    if (k == 1)
        sh_new();
    snprintf(filename, sizeof filename, "%s", path);
    have_name = 1;
    cr = cc = tr = lc = marking = 0;
    recalc();
    fit_cols(0, COLS - 1);
    if (k == 1)
        snprintf(msg, sizeof msg, "New file");
}

static void line_cmd(int mode, int del)
{
    int r1, c1, r2, c2, pos, n;
    block(&r1, &c1, &r2, &c2);
    pos = mode == ADJ_ROW ? r1 : c1;
    n = mode == ADJ_ROW ? r2 - r1 + 1 : c2 - c1 + 1;
    group++;
    if (!shift_lines(mode, pos, del ? -n : n)) {
        snprintf(msg, sizeof msg, "There is no room for that");
        return;
    }
    if (mode == ADJ_COL) { /* the widths move along */
        if (del) {
            for (int c = pos; c < COLS; c++)
                width[c] = c + n < COLS ? width[c + n] : 10;
        } else {
            for (int c = COLS - 1; c >= pos; c--)
                width[c] = c - n >= pos ? width[c - n] : 10;
        }
    }
    move_to(r1, c1);
    marking = 0;
    recalc();
    snprintf(msg, sizeof msg, "%s %d %s%s", del ? "Deleted" : "Inserted", n, mode == ADJ_ROW ? "row" : "column", n == 1 ? "" : "s");
}

/* returns 1 to quit */
static int sh_cmd(int cmd)
{
    char in[200] = "";
    int r, c;
    switch (cmd) {
    case X_NEW:
        if (sh_may_leave())
            sh_new();
        break;
    case X_OPEN:
        if (sh_may_leave()) {
            char path[1024];
            in[0] = 0;
            if (prompt_input("Open", "File name:", in, sizeof in) && in[0]) {
                name_to_path(in, path, sizeof path);
                sh_open(path);
            }
        }
        break;
    case X_SAVE:
        if (have_name)
            sh_save();
        else
            sh_save_as();
        break;
    case X_SAVEAS: sh_save_as(); break;
    case X_EXIT: return sh_may_leave();
    case X_UNDO: case X_REDO:
        marking = 0;
        if (step_log(cmd == X_UNDO ? -1 : 1, &r, &c))
            move_to(r, c);
        else
            snprintf(msg, sizeof msg, "Nothing to %s", cmd == X_UNDO ? "undo" : "redo");
        break;
    case X_CUT: block_copy(1); break;
    case X_COPY: block_copy(0); break;
    case X_PASTE: paste(); break;
    case X_CLEAR:
        group++;
        block_clear();
        recalc();
        marking = 0;
        break;
    case X_FILL: fill_down(); break;
    case X_INSR: line_cmd(ADJ_ROW, 0); break;
    case X_DELR: line_cmd(ADJ_ROW, 1); break;
    case X_INSC: line_cmd(ADJ_COL, 0); break;
    case X_DELC: line_cmd(ADJ_COL, 1); break;
    case X_SUM: auto_sum(); break;
    case X_GOTO:
        if (prompt_input("Go to", "Cell, for example B12:", in, 12) && in[0]) {
            Ref f;
            int n = read_ref(in, &f);
            if (n && !in[n] && f.r >= 0)
                move_to(f.r, f.c);
            else
                snprintf(msg, sizeof msg, "There is no cell called %s", in);
        }
        break;
    case X_FIND:
        snprintf(in, sizeof in, "%s", lastfind);
        if (prompt_input("Find", "Look for:", in, 100) && in[0]) {
            snprintf(lastfind, sizeof lastfind, "%.100s", in);
            find_next();
        }
        break;
    case X_FINDN: find_next(); break;
    case X_WIDTH: {
        int r1, c1, r2, c2, w;
        block(&r1, &c1, &r2, &c2);
        snprintf(in, sizeof in, "%d", width[cc]);
        if (prompt_input("Column width", "How many characters (3 to 60):", in, 4)) {
            w = atoi(in);
            if (w < 3 || w > 60)
                snprintf(msg, sizeof msg, "Pick a width from 3 to 60");
            else
                for (c = c1; c <= c2; c++)
                    width[c] = w;
        }
        break;
    }
    case X_FIT: fit_cols(0, COLS - 1); break;
    case X_DEC: two_dec = !two_dec; break;
    case X_KEYS: show_text("Keys", sh_keys); break;
    case X_FORM: show_text("Formulas", sh_form); break;
    case X_FUNC: show_text("Functions", sh_func); break;
    case X_ABOUT: show_text("About", sh_about); break;
    }
    return 0;
}

static int open_menu(int m)
{
    int c;
    x2[8].label = two_dec ? "[x] Results with 2 decimals" : "    Results with 2 decimals";
    msg[0] = 0;
    c = run_menu(m);
    return c ? sh_cmd(c) : 0;
}

int main(int argc, char **argv)
{
    int quit = 0;
    struct rlimit rl;

    if (!isatty(0) || !isatty(1) || tcgetattr(0, &orig_tio) != 0) {
        fputs("SHEET needs a terminal.\n", stderr);
        return 1;
    }
    /* room for very long chains of formulas */
    if (getrlimit(RLIMIT_STACK, &rl) == 0 && (rl.rlim_cur != RLIM_INFINITY && rl.rlim_cur < (100u << 20))) {
        rl.rlim_cur = rl.rlim_max == RLIM_INFINITY || rl.rlim_max > (100u << 20) ? (100u << 20) : rl.rlim_max;
        setrlimit(RLIMIT_STACK, &rl);
    }
    mtitle[0] = "File"; mtitle[1] = "Edit"; mtitle[2] = "Sheet"; mtitle[3] = "Help";
    mx[0] = 1; mx[1] = 8; mx[2] = 15; mx[3] = 23;
    mitems[0] = x0; mitems[1] = x1; mitems[2] = x2; mitems[3] = x3;
    bg_paint = draw_sheet;
    dlg_title = "SHEET";
    sgr[A_G0] = "\033[0;30;47m";   /* the cursor */
    sgr[A_G1] = "\033[0;1;37;46m"; /* a marked block */
    sgr[A_G2] = "\033[0;1;33;44m"; /* an error */
    {
        struct termios t = orig_tio;
        t.c_lflag &= ~(tcflag_t)(ICANON | ECHO | ISIG | IEXTEN);
        t.c_iflag &= ~(tcflag_t)(IXON | ICRNL | INLCR);
        t.c_cc[VMIN] = 1;
        t.c_cc[VTIME] = 0;
        tcsetattr(0, TCSANOW, &t);
    }
    raw_on = 1;
    atexit(restore_term);
    get_size();
    if (rows < 16 || cols < 60) {
        restore_term();
        fputs("SHEET needs a screen of at least 60 by 16.\n", stderr);
        return 1;
    }
    alloc_frame();
    sh_new();
    if (argc > 1) {
        char path[1024];
        if (access(argv[1], F_OK) == 0) /* DOSSHELL gives the exact name */
            snprintf(path, sizeof path, "%s", argv[1]);
        else
            name_to_path(argv[1], path, sizeof path);
        sh_open(path);
    }

    while (!quit) {
        int k;
        get_size();
        if (rows != frows || cols != fcols)
            alloc_frame();
        draw_sheet(-1);
        flush_frame(0, 0, 0);
        k = readkey();
        if (k < 0)
            break;
        msg[0] = 0;
        switch (k) {
        case K_UP: move_to(cr - 1, cc); break;
        case K_DOWN: move_to(cr + 1, cc); break;
        case K_LEFT: move_to(cr, cc - 1); break;
        case K_RIGHT: case K_TAB: move_to(cr, cc + 1); break;
        case K_ENTER: move_to(cr + 1, cc); break;
        case K_PGUP: move_to(cr - (rows - 4), cc); break;
        case K_PGDN: move_to(cr + (rows - 4), cc); break;
        case K_HOME: move_to(cr, 0); break;
        case K_END: {
            int c = maxc;
            while (c > 0 && (cr > maxr || !grid[cr][c]))
                c--;
            move_to(cr, c);
            break;
        }
        case K_CHOME: move_to(0, 0); break;
        case K_CEND: move_to(maxr, maxc); break;
        case K_ESC: marking = 0; break;
        case K_F8:
            marking = !marking;
            ar = cr;
            ac = cc;
            break;
        case K_F2: type_cell(src_at(cr, cc) ? src_at(cr, cc) : "", 1); break;
        case K_BS: case K_DEL: sh_cmd(X_CLEAR); break;
        case 14: sh_cmd(X_NEW); break;
        case 15: sh_cmd(X_OPEN); break;
        case 19: sh_cmd(X_SAVE); break;
        case 17: quit = sh_cmd(X_EXIT); break;
        case 26: sh_cmd(X_UNDO); break;
        case 25: sh_cmd(X_REDO); break;
        case 24: sh_cmd(X_CUT); break;
        case 3: sh_cmd(X_COPY); break;
        case 22: sh_cmd(X_PASTE); break;
        case 4: sh_cmd(X_FILL); break;
        case 20: sh_cmd(X_SUM); break;
        case 7: sh_cmd(X_GOTO); break;
        case 6: sh_cmd(X_FIND); break;
        case K_F3: sh_cmd(X_FINDN); break;
        case K_F1: sh_cmd(X_KEYS); break;
        case 12: alloc_frame(); break;
        case K_F10: quit = open_menu(0); break;
        default:
            if (k >= K_ALT + 'a' && k <= K_ALT + 'z')
                k -= 32;
            if (k == K_ALT + 'F' || k == K_ALT + 'E' || k == K_ALT + 'S' || k == K_ALT + 'H') {
                quit = open_menu(k == K_ALT + 'F' ? 0 : k == K_ALT + 'E' ? 1 : k == K_ALT + 'S' ? 2 : 3);
            } else if (k == K_ALT + 'X') {
                quit = sh_cmd(X_EXIT);
            } else if (k > 32 && k < 127) {
                char s[2] = {(char)k, 0};
                type_cell(s, 0);
            }
        }
    }
    restore_term();
    return 0;
}
