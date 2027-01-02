/* jdoschess - chess for J-DOS (installed as C:\APPS\CHESS)
 *
 *   chess      play against the computer or against a friend on the same keyboard
 *
 * Needs jdosedit.c in the same folder (it shares the screen, menu and dialog code).
 * Build:  gcc -O2 -Wall -static -o chess jdoschess.c
 */
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-variable"
#pragma GCC diagnostic ignored "-Wunused-but-set-variable"
#define main edit_main
#include "jdosedit.c"
#undef main

#include <fcntl.h>
#include <stdint.h>
#include <time.h>

/* ------------------------------------------------------------ the board
 * 0x88 board: square = row * 16 + column, row 0 is rank 1. Off the board when (sq & 0x88). */

enum { PAWN = 1, KNIGHT, BISHOP, ROOK, QUEEN, KING };
#define BLACK 8
#define TYPE(p) ((p) & 7)
#define COLOR(p) ((p) & 8)
#define ON(s) (!((s) & 0x88))
#define SQ(r, c) ((r) * 16 + (c))
#define ROW(s) ((s) >> 4)
#define COL(s) ((s) & 7)

/* a move: from, to, promotion piece, flags */
#define FROM(m) ((m) & 127)
#define TO(m) (((m) >> 7) & 127)
#define PROMO(m) (((m) >> 14) & 7)
#define F_EP (1 << 17)
#define F_CASTLE (1 << 18)
#define F_DOUBLE (1 << 19)
#define F_CAPT (1 << 20)
#define MV(f, t, p, x) ((f) | ((t) << 7) | ((p) << 14) | (x))

enum { WK = 1, WQ = 2, BK = 4, BQ = 8 };

static unsigned char bd[128];
static int side, castle, ep, half, ksq[2]; /* side: 0 white, 8 black; ep: the square behind a double step, or -1 */
static uint64_t hash;

typedef struct {
    int m, captured, castle, ep, half;
    uint64_t hash;
} Undo;
#define MAXGAME 6200
static Undo hist[MAXGAME + 200];
static int nh = 0;

static uint64_t zp[16][128], zc[16], ze[8], zs;

static uint64_t r64(void)
{
    static uint64_t s = 0x4A2D444F53ull;
    uint64_t z = (s += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

static const int dknight[8] = {33, 31, 18, 14, -33, -31, -18, -14};
static const int dking[8] = {16, -16, 1, -1, 17, 15, -17, -15}; /* rook directions, then bishop directions */

static int attacked(int sq, int by)
{
    int d = by ? 16 : -16; /* a pawn of that side attacks from here */
    for (int c = -1; c <= 1; c += 2) {
        int s = sq + d + c;
        if (ON(s) && bd[s] == (PAWN | by))
            return 1;
    }
    for (int i = 0; i < 8; i++) {
        int s = sq + dknight[i];
        if (ON(s) && bd[s] == (KNIGHT | by))
            return 1;
    }
    for (int i = 0; i < 8; i++) {
        int s = sq + dking[i];
        if (ON(s) && bd[s] == (KING | by))
            return 1;
        while (ON(s)) {
            int p = bd[s];
            if (p) {
                if (COLOR(p) == by && (TYPE(p) == QUEEN || TYPE(p) == (i < 4 ? ROOK : BISHOP)))
                    return 1;
                break;
            }
            s += dking[i];
        }
    }
    return 0;
}

static int in_check(void) { return attacked(ksq[side >> 3], side ^ 8); }

/* the en passant square only counts when a pawn could really use it */
static int ep_live(void)
{
    int d;
    if (ep < 0)
        return 0;
    d = side ? 16 : -16;
    return (ON(ep + d - 1) && bd[ep + d - 1] == (PAWN | side)) || (ON(ep + d + 1) && bd[ep + d + 1] == (PAWN | side));
}

static uint64_t full_hash(void)
{
    uint64_t h = zc[castle];
    for (int s = 0; s < 128; s++)
        if (ON(s) && bd[s])
            h ^= zp[bd[s]][s];
    if (ep_live())
        h ^= ze[COL(ep)];
    return side ? h ^ zs : h;
}

static int gen(int *l, int capt_only)
{
    int n = 0, us = side, up = us ? -16 : 16;
    for (int f = 0; f < 128; f++) {
        int p, t;
        if (!ON(f) || !(p = bd[f]) || COLOR(p) != us)
            continue;
        switch (TYPE(p)) {
        case PAWN: {
            int last = us ? 0 : 7;
            t = f + up;
            if (ON(t) && !bd[t]) {
                if (ROW(t) == last) {
                    for (int q = QUEEN; q >= KNIGHT; q--)
                        l[n++] = MV(f, t, q, 0);
                } else if (!capt_only) {
                    l[n++] = MV(f, t, 0, 0);
                    if (ROW(f) == (us ? 6 : 1) && !bd[t + up])
                        l[n++] = MV(f, t + up, 0, F_DOUBLE);
                }
            }
            for (int c = -1; c <= 1; c += 2) {
                t = f + up + c;
                if (!ON(t))
                    continue;
                if (bd[t] && COLOR(bd[t]) != us) {
                    if (ROW(t) == last)
                        for (int q = QUEEN; q >= KNIGHT; q--)
                            l[n++] = MV(f, t, q, F_CAPT);
                    else
                        l[n++] = MV(f, t, 0, F_CAPT);
                } else if (t == ep) {
                    l[n++] = MV(f, t, 0, F_EP | F_CAPT);
                }
            }
            break;
        }
        case KNIGHT:
        case KING:
            for (int i = 0; i < 8; i++) {
                t = f + (TYPE(p) == KNIGHT ? dknight[i] : dking[i]);
                if (!ON(t))
                    continue;
                if (!bd[t]) {
                    if (!capt_only)
                        l[n++] = MV(f, t, 0, 0);
                } else if (COLOR(bd[t]) != us) {
                    l[n++] = MV(f, t, 0, F_CAPT);
                }
            }
            if (TYPE(p) == KING && !capt_only) {
                int k = us ? BK : WK, q = us ? BQ : WQ;
                if ((castle & k) && !bd[f + 1] && !bd[f + 2] && !attacked(f, us ^ 8) && !attacked(f + 1, us ^ 8))
                    l[n++] = MV(f, f + 2, 0, F_CASTLE);
                if ((castle & q) && !bd[f - 1] && !bd[f - 2] && !bd[f - 3] && !attacked(f, us ^ 8) &&
                    !attacked(f - 1, us ^ 8))
                    l[n++] = MV(f, f - 2, 0, F_CASTLE);
            }
            break;
        default: {
            int a = TYPE(p) == BISHOP ? 4 : 0, b = TYPE(p) == ROOK ? 4 : 8;
            for (int i = a; i < b; i++)
                for (t = f + dking[i]; ON(t); t += dking[i]) {
                    if (!bd[t]) {
                        if (!capt_only)
                            l[n++] = MV(f, t, 0, 0);
                        continue;
                    }
                    if (COLOR(bd[t]) != us)
                        l[n++] = MV(f, t, 0, F_CAPT);
                    break;
                }
        }
        }
    }
    return n;
}

static int castle_mask(int s)
{
    switch (s) {
    case SQ(0, 4): return WK | WQ;
    case SQ(0, 7): return WK;
    case SQ(0, 0): return WQ;
    case SQ(7, 4): return BK | BQ;
    case SQ(7, 7): return BK;
    case SQ(7, 0): return BQ;
    }
    return 0;
}

static void unmake(void);

/* plays m; returns 0 (and takes it back) if it leaves the king in check */
static int make(int m)
{
    int f = FROM(m), t = TO(m), p = bd[f], cs = (m & F_EP) ? t + (side ? 16 : -16) : t, np;
    Undo *u = &hist[nh++];
    u->m = m;
    u->captured = bd[cs];
    u->castle = castle;
    u->ep = ep;
    u->half = half;
    u->hash = hash;
    hash ^= zc[castle];
    if (ep_live())
        hash ^= ze[COL(ep)];
    if (bd[cs] && cs != f) {
        hash ^= zp[bd[cs]][cs];
        bd[cs] = 0;
    }
    np = PROMO(m) ? PROMO(m) | side : p;
    hash ^= zp[p][f] ^ zp[np][t];
    bd[f] = 0;
    bd[t] = (unsigned char)np;
    if (TYPE(p) == KING)
        ksq[side >> 3] = t;
    if (m & F_CASTLE) {
        int rf = t > f ? f + 3 : f - 4, rt = t > f ? f + 1 : f - 1;
        hash ^= zp[bd[rf]][rf] ^ zp[bd[rf]][rt];
        bd[rt] = bd[rf];
        bd[rf] = 0;
    }
    castle &= ~(castle_mask(f) | castle_mask(t));
    half = (TYPE(p) == PAWN || u->captured) ? 0 : half + 1;
    ep = (m & F_DOUBLE) ? (f + t) / 2 : -1;
    side ^= 8;
    hash ^= zs ^ zc[castle];
    if (ep_live())
        hash ^= ze[COL(ep)];
    if (attacked(ksq[(side ^ 8) >> 3], side)) {
        unmake();
        return 0;
    }
    return 1;
}

static void unmake(void)
{
    Undo *u = &hist[--nh];
    int m = u->m, f = FROM(m), t = TO(m), p;
    side ^= 8;
    p = PROMO(m) ? (PAWN | side) : bd[t];
    bd[f] = (unsigned char)p;
    bd[t] = 0;
    if (u->captured)
        bd[(m & F_EP) ? t + (side ? 16 : -16) : t] = (unsigned char)u->captured;
    if (TYPE(p) == KING)
        ksq[side >> 3] = f;
    if (m & F_CASTLE) {
        int rf = t > f ? f + 3 : f - 4, rt = t > f ? f + 1 : f - 1;
        bd[rf] = bd[rt];
        bd[rt] = 0;
    }
    castle = u->castle;
    ep = u->ep;
    half = u->half;
    hash = u->hash;
}

static int legal_moves(int *l)
{
    int a[256], n = gen(a, 0), k = 0;
    for (int i = 0; i < n; i++)
        if (make(a[i])) {
            unmake();
            l[k++] = a[i];
        }
    return k;
}

static void set_fen(const char *s)
{
    int r = 7, c = 0;
    memset(bd, 0, sizeof bd);
    for (; *s && *s != ' '; s++) {
        if (*s == '/') {
            r--;
            c = 0;
        } else if (isdigit((unsigned char)*s)) {
            c += *s - '0';
        } else {
            int t = (int)(strchr("pnbrqk", tolower((unsigned char)*s)) - "pnbrqk") + 1;
            int col = isupper((unsigned char)*s) ? 0 : 8;
            bd[SQ(r, c)] = (unsigned char)(t | col);
            if (t == KING)
                ksq[col >> 3] = SQ(r, c);
            c++;
        }
    }
    side = (*s && s[1] == 'b') ? 8 : 0;
    castle = 0;
    ep = -1;
    half = 0;
    if (*s && *(s += 2) == ' ') {
        for (s++; *s && *s != ' '; s++)
            castle |= *s == 'K' ? WK : *s == 'Q' ? WQ : *s == 'k' ? BK : *s == 'q' ? BQ : 0;
        if (*s && s[1] >= 'a' && s[1] <= 'h')
            ep = SQ(s[2] - '1', s[1] - 'a');
    }
    nh = 0;
    hash = full_hash();
}

static int repeats(void) /* how often this position came up before */
{
    int k = 0;
    for (int i = nh - 2; i >= 0 && i >= nh - half; i -= 2)
        if (hist[i].hash == hash)
            k++;
    return k;
}

static int dead_draw(void) /* not enough pieces left to win */
{
    int minor = 0, kn = 0, col[2] = {0, 0};
    for (int s = 0; s < 128; s++) {
        int t = ON(s) ? TYPE(bd[s]) : 0;
        if (t == PAWN || t == ROOK || t == QUEEN)
            return 0;
        if (t == KNIGHT)
            kn++, minor++;
        if (t == BISHOP)
            col[(ROW(s) + COL(s)) & 1]++, minor++;
    }
    return minor <= 1 || (!kn && (!col[0] || !col[1]));
}

/* ------------------------------------------------------------ judging a position */

static const int value[7] = {0, 100, 320, 335, 500, 950, 0};
static int pst[2][7][128]; /* middle game, end game; seen from white */

static void init_tables(void)
{
    for (int p = 0; p < 16; p++)
        for (int s = 0; s < 128; s++)
            zp[p][s] = r64();
    for (int i = 0; i < 16; i++)
        zc[i] = r64();
    for (int i = 0; i < 8; i++)
        ze[i] = r64();
    zs = r64();
    for (int s = 0; s < 128; s++) {
        int r, c, cd, rd, mid;
        if (!ON(s))
            continue;
        r = ROW(s);
        c = COL(s);
        cd = c < 4 ? 3 - c : c - 4; /* 0 on the centre files, 3 on the edge */
        rd = r < 4 ? 3 - r : r - 4;
        mid = 3 - (cd > rd ? cd : rd);
        pst[0][PAWN][s] = (r - 1) * 4 + (r >= 2 && r <= 4 && cd == 0 ? r * 9 - 6 : 0) + (r == 1 && cd == 0 ? -14 : 0) +
                          (r == 1 && cd >= 2 ? 6 : 0);
        pst[1][PAWN][s] = (r - 1) * (r - 1) * 4;
        pst[0][KNIGHT][s] = 24 - 13 * cd - 9 * rd - (r == 0 ? 8 : 0);
        pst[1][KNIGHT][s] = 14 - 8 * cd - 8 * rd;
        pst[0][BISHOP][s] = 6 + mid * 5 - (r == 0 ? 14 : 0) + (r == 1 && cd == 2 ? 10 : 0);
        pst[1][BISHOP][s] = mid * 4;
        pst[0][ROOK][s] = (r == 6 ? 20 : 0) + (r == 0 ? 6 - 3 * cd : 0);
        pst[1][ROOK][s] = r == 6 ? 14 : 0;
        pst[0][QUEEN][s] = mid * 2 - (r == 0 ? 2 : 0);
        pst[1][QUEEN][s] = mid * 7;
        pst[0][KING][s] = r == 0 ? (c == 6 ? 34 : c == 2 ? 26 : c == 1 || c == 7 ? 20 : c == 0 ? 14 : -8) : -18 * r - 12;
        pst[1][KING][s] = mid * 14 - 20;
    }
}

static int evaluate(void)
{
    int mg[2] = {0, 0}, eg[2] = {0, 0}, phase = 0, bish[2] = {0, 0}, s, sc;
    int pf[2][10] = {{0}};                    /* pawns on each file */
    int far_[2][10];                          /* the pawn nearest to its own side, as seen by that side */
    static const int ph[7] = {0, 0, 1, 1, 2, 4, 0};
    for (int i = 0; i < 10; i++)
        far_[0][i] = far_[1][i] = 9;
    for (s = 0; s < 120; s++) {
        int p = bd[s];
        if (s & 0x88) {
            s += 7;
            continue;
        }
        if (TYPE(p) == PAWN) {
            int k = p >> 3, r = k ? 7 - ROW(s) : ROW(s), c = COL(s) + 1;
            pf[k][c]++;
            if (r < far_[k][c])
                far_[k][c] = r;
        }
    }
    for (s = 0; s < 120; s++) {
        int p = bd[s], k, t, w, c, r;
        if (s & 0x88) {
            s += 7;
            continue;
        }
        if (!p)
            continue;
        k = p >> 3;
        t = TYPE(p);
        w = k ? s ^ 0x70 : s;
        c = COL(s) + 1;
        r = ROW(w);
        mg[k] += value[t] + pst[0][t][w];
        eg[k] += value[t] + pst[1][t][w];
        phase += ph[t];
        switch (t) {
        case PAWN: {
            int e = !k, pass = 1;
            if (pf[k][c] > 1) {
                mg[k] -= 6;
                eg[k] -= 12;
            }
            if (!pf[k][c - 1] && !pf[k][c + 1]) {
                mg[k] -= 12;
                eg[k] -= 10;
            }
            /* passed: no enemy pawn ahead on this file or the ones beside it */
            for (int i = c - 1; i <= c + 1; i++)
                if (pf[e][i] && 7 - far_[e][i] > r)
                    pass = 0;
            if (pass) {
                mg[k] += r * r * 2;
                eg[k] += r * r * 5;
            }
            break;
        }
        case BISHOP:
        case ROOK:
        case QUEEN: {
            int mob = 0, a = t == BISHOP ? 4 : 0, b = t == ROOK ? 4 : 8;
            for (int i = a; i < b; i++)
                for (int q = s + dking[i]; ON(q); q += dking[i]) {
                    mob++;
                    if (bd[q])
                        break;
                }
            mg[k] += t == QUEEN ? mob : mob * 3;
            eg[k] += t == QUEEN ? mob * 2 : mob * 3;
            if (t == BISHOP)
                bish[k]++;
            if (t == ROOK && !pf[k][c]) {
                mg[k] += pf[!k][c] ? 10 : 20;
                eg[k] += 8;
            }
            break;
        }
        case KING:
            if (r <= 1)
                for (int q = -1; q <= 1; q++) {
                    int f1 = s + (k ? -16 : 16) + q;
                    if (ON(f1))
                        mg[k] += bd[f1] == (PAWN | (k << 3)) ? 10 : -6;
                }
            break;
        }
    }
    for (int k = 0; k < 2; k++)
        if (bish[k] > 1) {
            mg[k] += 25;
            eg[k] += 40;
        }
    if (phase > 24)
        phase = 24;
    sc = ((mg[0] - mg[1]) * phase + (eg[0] - eg[1]) * (24 - phase)) / 24;
    /* help drive a bare king to the edge */
    if (phase < 10 && abs(sc) > 350) {
        int win = sc < 0, l = ksq[!win], q = ksq[win];
        int cd = COL(l) < 4 ? 3 - COL(l) : COL(l) - 4, rd = ROW(l) < 4 ? 3 - ROW(l) : ROW(l) - 4;
        int bonus = (cd + rd) * 9 + (14 - abs(COL(l) - COL(q)) - abs(ROW(l) - ROW(q))) * 4;
        sc += win ? -bonus : bonus;
    }
    return (side ? -sc : sc) + 8;
}

/* ------------------------------------------------------------ thinking */

#define INF 32000
#define MATE 31000
#define MAXPLY 96
typedef struct {
    uint64_t key;
    int32_t move;
    int16_t score;
    int8_t depth;
    uint8_t flag; /* 1 exact, 2 at least, 3 at most */
} TT;
#define TTN (1u << 18)
static TT *tt;
static int killer[MAXPLY][2], histo[16][128];
static long nodes;
static int stop_now, root_best;
static double deadline;
static int (*poll_key)(void) = NULL; /* returns 1 to move at once */

static double clock_s(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static void tick(void)
{
    if ((++nodes & 2047) == 0 && (clock_s() > deadline || (poll_key && poll_key())))
        stop_now = 1;
}

static void score_moves(const int *l, int *v, int n, int first, int ply)
{
    for (int i = 0; i < n; i++) {
        int m = l[i];
        if (m == first)
            v[i] = 1 << 30;
        else if (m & F_CAPT)
            v[i] = (1 << 24) + ((m & F_EP) ? 100 : value[TYPE(bd[TO(m)])]) * 16 - TYPE(bd[FROM(m)]) + PROMO(m) * 100;
        else if (PROMO(m))
            v[i] = (1 << 23) + PROMO(m);
        else if (m == killer[ply][0] || m == killer[ply][1])
            v[i] = 1 << 22;
        else
            v[i] = histo[bd[FROM(m)]][TO(m)];
    }
}

static int next_move(int *l, int *v, int n, int i)
{
    int b = i, t;
    for (int j = i + 1; j < n; j++)
        if (v[j] > v[b])
            b = j;
    t = l[i]; l[i] = l[b]; l[b] = t;
    t = v[i]; v[i] = v[b]; v[b] = t;
    return l[i];
}

static int quiesce(int alpha, int beta, int ply)
{
    int l[256], v[256], n, best, chk;
    tick();
    if (stop_now)
        return 0;
    best = evaluate();
    if (ply >= MAXPLY - 1)
        return best;
    chk = in_check();
    if (chk)
        best = -MATE + ply;
    if (best >= beta)
        return best;
    if (best > alpha)
        alpha = best;
    n = gen(l, !chk);
    score_moves(l, v, n, 0, ply);
    for (int i = 0; i < n; i++) {
        int m = next_move(l, v, n, i), s;
        if (!chk && !PROMO(m) && best + value[TYPE(bd[TO(m)])] + 250 < alpha && !(m & F_EP))
            continue;
        if (!make(m))
            continue;
        s = -quiesce(-beta, -alpha, ply + 1);
        unmake();
        if (stop_now)
            return 0;
        if (s > best) {
            best = s;
            if (s > alpha)
                alpha = s;
            if (s >= beta)
                break;
        }
    }
    return best;
}

static int search(int depth, int alpha, int beta, int ply, int null_ok)
{
    int l[256], v[256], n, best = -INF, bm = 0, chk, legal = 0, a0 = alpha, ttm = 0;
    TT *e = &tt[hash & (TTN - 1)];

    if (ply && (half >= 100 || repeats() || dead_draw()))
        return 0;
    chk = in_check();
    if (chk)
        depth++;
    if (depth <= 0 || ply >= MAXPLY - 1)
        return quiesce(alpha, beta, ply);
    tick();
    if (stop_now)
        return 0;
    if (e->key == hash) {
        ttm = e->move;
        if (ply && e->depth >= depth) {
            int s = e->score;
            if (s > MATE - 200)
                s -= ply;
            else if (s < -MATE + 200)
                s += ply;
            if (e->flag == 1 || (e->flag == 2 && s >= beta) || (e->flag == 3 && s <= alpha))
                return s;
        }
    }
    /* if passing still wins, a real move will too (not in pawn endings) */
    if (null_ok && ply && !chk && depth >= 3 && beta < MATE - 200) {
        int big = 0;
        for (int s = 0; s < 128 && !big; s++)
            big = ON(s) && bd[s] && COLOR(bd[s]) == side && TYPE(bd[s]) >= KNIGHT && TYPE(bd[s]) <= QUEEN;
        if (big && evaluate() >= beta) {
            uint64_t oh = hash;
            int oe = ep, ohalf = half, s;
            if (ep_live())
                hash ^= ze[COL(ep)];
            ep = -1;
            half = 0; /* no repetition across the pass */
            side ^= 8;
            hash ^= zs;
            s = -search(depth - 3, -beta, -beta + 1, ply + 1, 0);
            side ^= 8;
            hash = oh;
            ep = oe;
            half = ohalf;
            if (stop_now)
                return 0;
            if (s >= beta)
                return s > MATE - 200 ? beta : s;
        }
    }
    n = gen(l, 0);
    score_moves(l, v, n, ttm, ply);
    for (int i = 0; i < n; i++) {
        int m = next_move(l, v, n, i), quiet = !(m & F_CAPT) && !PROMO(m), pc = bd[FROM(m)], s;
        if (!make(m))
            continue;
        legal++;
        if (legal == 1) {
            s = -search(depth - 1, -beta, -alpha, ply + 1, 1);
        } else {
            int red = (quiet && !chk && depth >= 3 && legal > 4 && !in_check()) ? (legal > 14 ? 2 : 1) : 0;
            s = -search(depth - 1 - red, -alpha - 1, -alpha, ply + 1, 1);
            if (s > alpha && red && !stop_now)
                s = -search(depth - 1, -alpha - 1, -alpha, ply + 1, 1);
            if (s > alpha && s < beta && !stop_now)
                s = -search(depth - 1, -beta, -alpha, ply + 1, 1);
        }
        unmake();
        if (stop_now)
            return 0;
        if (s > best) {
            best = s;
            bm = m;
            if (!ply)
                root_best = m;
            if (s > alpha)
                alpha = s;
            if (s >= beta) {
                if (quiet) {
                    if (killer[ply][0] != m) {
                        killer[ply][1] = killer[ply][0];
                        killer[ply][0] = m;
                    }
                    if ((histo[pc][TO(m)] += depth * depth) > 1 << 20)
                        for (int a = 0; a < 16; a++)
                            for (int b = 0; b < 128; b++)
                                histo[a][b] /= 2;
                }
                break;
            }
        }
    }
    if (!legal)
        return chk ? -MATE + ply : 0;
    e->key = hash;
    e->move = bm;
    e->score = (int16_t)(best > MATE - 200 ? best + ply : best < -MATE + 200 ? best - ply : best);
    e->depth = (int8_t)(depth > 100 ? 100 : depth);
    e->flag = best >= beta ? 2 : best > a0 ? 1 : 3;
    return best;
}

static unsigned rnd_state = 1;
static int rnd(int n)
{
    rnd_state ^= rnd_state << 13;
    rnd_state ^= rnd_state >> 17;
    rnd_state ^= rnd_state << 5;
    return (int)(rnd_state % (unsigned)n);
}

/* level 0 easy, 1 medium, 2 hard. Returns a legal move, or 0 if there is none. */
static int think(int level, double secs)
{
    int l[256], n = legal_moves(l), best = 0;
    double start = clock_s();
    if (!n)
        return 0;
    if (!tt) {
        tt = calloc(TTN, sizeof(TT));
        if (!tt)
            return l[rnd(n)];
    }
    memset(killer, 0, sizeof killer);
    memset(histo, 0, sizeof histo);
    nodes = 0;
    stop_now = 0;
    deadline = start + secs;
    if (level < 2) {
        /* look a little way ahead, with some human untidiness mixed in */
        int bs = -2 * INF, wobble = level ? 18 : rnd(5) ? 120 : 350; /* easy slips up now and then */
        for (int i = n - 1; i > 0; i--) {
            int j = rnd(i + 1), t = l[i];
            l[i] = l[j];
            l[j] = t;
        }
        best = l[0];
        for (int i = 0; i < n; i++) {
            int s;
            make(l[i]);
            s = (half >= 100 || repeats() || dead_draw()) ? 0 : -search(level ? 2 : 0, -INF, INF, 1, 1);
            unmake();
            if (stop_now)
                break;
            if (s < MATE - 200)
                s += rnd(wobble);
            if (s > bs) {
                bs = s;
                best = l[i];
            }
        }
        return best;
    }
    best = l[0];
    if (n == 1)
        return best;
    for (int d = 1; d < 60; d++) {
        int s;
        root_best = 0;
        s = search(d, -INF, INF, 0, 0);
        if (root_best)
            best = root_best; /* even when time ran out: the first move tried is the old best */
        if (stop_now || abs(s) > MATE - 200 || clock_s() - start > secs * 0.55)
            break;
    }
    return best;
}

/* ------------------------------------------------------------ the game */

static int vs_comp = 1, comp_side = 8, level = 0; /* the settings of this game */
static int flip = 0;                              /* the board is seen from black's side */
static int cur = SQ(1, 4), pick = -1, over = 0, counted = 0, resigned = -1;
static int lm[256], nlm = 0; /* the legal moves now */
static char overtext[100] = "";
static int score[3][3]; /* against each level: won, drawn, lost */
static const char *const lname[3] = {"easy", "medium", "hard"};

static const char *file_path(const char *env, const char *def)
{
    const char *p = getenv(env);
    return p && *p ? p : def;
}
#define SAVEFILE file_path("CHESS_SAVE", "/c/chess.sav")
#define SCOREFILE file_path("CHESS_SCORES", "/c/chess.dat")

static int write_file(const char *path, const char *text)
{
    char tmp[300];
    FILE *f;
    int ok;
    snprintf(tmp, sizeof tmp, "%s.new", path);
    f = fopen(tmp, "w");
    if (!f)
        return 0;
    ok = fputs(text, f) >= 0 && fflush(f) == 0 && fsync(fileno(f)) == 0;
    if (fclose(f) != 0)
        ok = 0;
    if (!ok || rename(tmp, path) != 0) {
        unlink(tmp);
        return 0;
    }
    return 1;
}

static void load_scores(void)
{
    FILE *f = fopen(SCOREFILE, "r");
    char line[100], nm[20];
    int a, b, c;
    if (!f)
        return;
    while (fgets(line, sizeof line, f))
        if (sscanf(line, "%19s %d %d %d", nm, &a, &b, &c) == 4 && a >= 0 && b >= 0 && c >= 0)
            for (int i = 0; i < 3; i++)
                if (strcmp(nm, lname[i]) == 0) {
                    score[i][0] = a;
                    score[i][1] = b;
                    score[i][2] = c;
                }
    fclose(f);
}

static void save_scores(void)
{
    char b[300];
    int n = snprintf(b, sizeof b, "J-DOS Chess: your wins, draws and losses at each level\n");
    for (int i = 0; i < 3; i++)
        n += snprintf(b + n, sizeof b - (size_t)n, "%s %d %d %d\n", lname[i], score[i][0], score[i][1], score[i][2]);
    write_file(SCOREFILE, b);
}

static void move_text(int m, char *o) /* e2e4, e7e8q */
{
    sprintf(o, "%c%d%c%d", 'a' + COL(FROM(m)), ROW(FROM(m)) + 1, 'a' + COL(TO(m)), ROW(TO(m)) + 1);
    if (PROMO(m))
        sprintf(o + 4, "%c", " pnbrqk"[PROMO(m)]);
}

static void save_game(void)
{
    size_t cap = (size_t)nh * 6 + 100;
    char *b;
    int n;
    if (over || nh == 0) {
        unlink(SAVEFILE);
        return;
    }
    b = xrealloc(NULL, cap);
    n = sprintf(b, "jdos-chess 1 %d %d %d %d\n", vs_comp, comp_side, level, flip);
    for (int i = 0; i < nh; i++) {
        char t[8];
        move_text(hist[i].m, t);
        n += sprintf(b + n, "%s%c", t, i % 16 == 15 || i == nh - 1 ? '\n' : ' ');
    }
    write_file(SAVEFILE, b);
    free(b);
}

static void check_over(void)
{
    int rep = repeats();
    nlm = legal_moves(lm);
    over = 0;
    overtext[0] = 0;
    if (resigned >= 0)
        snprintf(overtext, sizeof overtext, "%s gives up - %s wins", resigned ? "Black" : "White", resigned ? "White" : "Black");
    else if (!nlm && in_check())
        snprintf(overtext, sizeof overtext, "Checkmate - %s wins!", side ? "White" : "Black");
    else if (!nlm)
        snprintf(overtext, sizeof overtext, "Stalemate - a draw (%s cannot move)", side ? "Black" : "White");
    else if (dead_draw())
        snprintf(overtext, sizeof overtext, "A draw - not enough pieces left to win");
    else if (rep >= 2)
        snprintf(overtext, sizeof overtext, "A draw - the same position three times");
    else if (half >= 100 || nh >= MAXGAME)
        snprintf(overtext, sizeof overtext, "A draw - fifty moves without a capture or a pawn move");
    over = overtext[0] != 0;
}

static void start_board(void)
{
    set_fen("rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq -");
    pick = -1;
    counted = 0;
    resigned = -1;
    check_over();
}

/* 1 if there is a saved game and it is sound */
static int load_game(void)
{
    FILE *f = fopen(SAVEFILE, "r");
    char w[16];
    int a, b, c, d, bad = 0;
    if (!f)
        return 0;
    start_board();
    if (fscanf(f, "jdos-chess 1 %d %d %d %d", &a, &b, &c, &d) != 4 || c < 0 || c > 2) {
        fclose(f);
        return 0;
    }
    while (!bad && fscanf(f, "%15s", w) == 1) {
        int hit = 0;
        for (int i = 0; i < nlm && !hit; i++) {
            char t[8];
            move_text(lm[i], t);
            if (strcmp(t, w) == 0) {
                make(lm[i]);
                hit = 1;
            }
        }
        if (!hit || over)
            bad = 1;
        else
            check_over();
    }
    fclose(f);
    if (bad || over || !nh) {
        start_board();
        return 0;
    }
    vs_comp = a != 0;
    comp_side = b ? 8 : 0;
    level = c;
    flip = d != 0;
    return 1;
}

/* the usual way to write a move (Nf3, exd5, O-O, e8=Q+); call it before the move is made */
static void san(int m, char *o)
{
    int f = FROM(m), t = TO(m), ty = TYPE(bd[f]), l[256], n = legal_moves(l), same = 0, sf = 0, sr = 0;
    if (m & F_CASTLE) {
        o += sprintf(o, "%s", t > f ? "O-O" : "O-O-O");
    } else {
        if (ty != PAWN) {
            *o++ = " PNBRQK"[ty];
            for (int i = 0; i < n; i++)
                if (TO(l[i]) == t && FROM(l[i]) != f && TYPE(bd[FROM(l[i])]) == ty) {
                    same = 1;
                    sf |= COL(FROM(l[i])) == COL(f);
                    sr |= ROW(FROM(l[i])) == ROW(f);
                }
            if (same && (!sf || sr))
                *o++ = (char)('a' + COL(f));
            if (same && sf)
                *o++ = (char)('1' + ROW(f));
        } else if (m & F_CAPT) {
            *o++ = (char)('a' + COL(f));
        }
        if (m & F_CAPT)
            *o++ = 'x';
        o += sprintf(o, "%c%d", 'a' + COL(t), ROW(t) + 1);
        if (PROMO(m))
            o += sprintf(o, "=%c", " PNBRQK"[PROMO(m)]);
    }
    make(m);
    if (in_check())
        *o++ = legal_moves(l) ? '+' : '#';
    unmake();
    *o = 0;
}

/* the text of the last moves; walks back and replays, so it is always right */
static int last_moves(char out[][10], int want)
{
    int n = nh < want ? nh : want, ms[200];
    if (n > 200)
        n = 200;
    for (int i = n - 1; i >= 0; i--) {
        ms[i] = hist[nh - 1].m;
        unmake();
    }
    for (int i = 0; i < n; i++) {
        san(ms[i], out[i]);
        make(ms[i]);
    }
    return n;
}

/* ------------------------------------------------------------ drawing */

static int sqw = 5, sqh = 2, org_r, org_c;

static int target_of(int sq) /* can the picked-up piece go there? */
{
    if (pick >= 0)
        for (int i = 0; i < nlm; i++)
            if (FROM(lm[i]) == pick && TO(lm[i]) == sq)
                return 1;
    return 0;
}

static void draw_square(int sq)
{
    int vr = flip ? ROW(sq) : 7 - ROW(sq), vc = flip ? 7 - COL(sq) : COL(sq);
    int r = org_r + vr * sqh, c = org_c + vc * sqw, p = bd[sq], light = (ROW(sq) + COL(sq)) & 1, a;
    char ch = p ? (COLOR(p) ? " pnbrqk" : " PNBRQK")[TYPE(p)] : ' ', t[4] = {' ', ch, ' ', 0};
    int last = nh && (FROM(hist[nh - 1].m) == sq || TO(hist[nh - 1].m) == sq);
    a = (light ? A_G0 : A_G2) + (p && COLOR(p) ? 1 : 0);
    if (last) {
        t[0] = '[';
        t[2] = ']';
    }
    if (target_of(sq)) {
        a = A_G4 + (p && COLOR(p) ? 1 : 0);
        if (!p)
            t[1] = '.';
    }
    if (sq == pick)
        a = A_G6;
    if (sq == cur) {
        a = A_G7;
        t[0] = '>';
        t[2] = '<';
    }
    for (int i = 0; i < sqh; i++)
        fill(r + i, c, c + sqw, a);
    puts_at(r + (sqh - 1) / 2, c + (sqw - 3) / 2, t, a);
}

static void who(int s, char *o, size_t sz)
{
    if (vs_comp)
        snprintf(o, sz, "%s: %s%s", s ? "Black" : "White", s == comp_side ? "Computer, " : "You",
                 s == comp_side ? lname[level] : "");
    else
        snprintf(o, sz, "%s: Player %d", s ? "Black" : "White", s ? 2 : 1);
}

static void draw_player(int r, int c, int s)
{
    char b[60];
    int n = 0, cnt[7] = {0};
    static const int full[7] = {0, 8, 2, 2, 2, 1, 0};
    who(s, b, sizeof b);
    puts_at(r, c, side == s && !over ? ">" : " ", A_EDIT);
    puts_at(r, c + 2, b, side == s && !over ? A_HILITE : A_EDIT);
    /* what this side has taken */
    for (int q = 0; q < 128; q++)
        if (ON(q) && bd[q] && COLOR(bd[q]) != s)
            cnt[TYPE(bd[q])]++;
    b[0] = 0;
    for (int t = QUEEN; t >= PAWN; t--)
        for (int i = cnt[t]; i < full[t] && n < 20; i++)
            b[n++] = (s ? " PNBRQK" : " pnbrqk")[t];
    b[n] = 0;
    if (n) {
        puts_at(r + 1, c + 2, "took", A_EDIT);
        puts_at(r + 1, c + 7, b, A_EDIT);
    }
}

static void draw_chess(int hi)
{
    char b[400], mv[200][10];
    int h, pr, pc, lines, n, first;

    sqh = rows >= 30 ? 3 : 2;
    sqw = rows >= 30 && cols >= 94 ? 7 : 5;
    h = 8 * sqh + 1;
    org_r = 1 + (rows - 2 - h) / 2;
    org_c = (cols - (3 + 8 * sqw + 4 + 28)) / 2 + 3;
    if (org_c < 3)
        org_c = 3;

    for (int r = 1; r < rows - 1; r++)
        fill(r, 0, cols, A_EDIT);
    fill(0, 0, cols, A_BAR);
    for (int m = 0; m < 4; m++) {
        snprintf(b, sizeof b, " %s ", mtitle[m]);
        puts_at(0, mx[m] - 1, b, m == hi ? A_BARSEL : A_BAR);
    }
    puts_at(0, cols - 12, "J-DOS Chess", A_BAR);

    for (int s = 0; s < 128; s++)
        if (ON(s))
            draw_square(s);
    for (int i = 0; i < 8; i++) {
        put(org_r + i * sqh + (sqh - 1) / 2, org_c - 2, flip ? '1' + i : '8' - i, A_EDIT);
        put(org_r + 8 * sqh, org_c + i * sqw + sqw / 2, flip ? 'h' - i : 'a' + i, A_EDIT);
    }

    pr = org_r;
    pc = org_c + 8 * sqw + 3;
    draw_player(pr, pc, flip ? 0 : 8);
    draw_player(pr + h - 3, pc, flip ? 8 : 0);
    lines = h - 3 - 3 - 1;
    if (lines > 99)
        lines = 99;
    n = (nh + 1) / 2 < lines ? nh : (lines - 1) * 2 + (nh & 1 ? 1 : 2);
    n = last_moves(mv, n);
    first = nh - n;
    for (int i = 0; i < n; i++) {
        int row = pr + 3 + i / 2;
        if (i % 2 == 0) {
            snprintf(b, sizeof b, "%3d.", (first + i) / 2 + 1);
            puts_at(row, pc + 1, b, A_EDIT);
        }
        puts_at(row, pc + 6 + (i % 2) * 10, mv[i], i == n - 1 ? A_HILITE : A_EDIT);
    }

    fill(rows - 1, 0, cols, A_BAR);
    if (msg[0])
        snprintf(b, sizeof b, "%s", msg);
    else if (over)
        snprintf(b, sizeof b, "%s   N=New game  U=Undo  Q=Quit", overtext);
    else
        snprintf(b, sizeof b, "%s%s  %s", side ? "Black to move" : "White to move", in_check() ? ", CHECK!" : ".",
                 pick >= 0 ? "Enter=Drop  Esc=Put back" : "Enter=Pick up  U=Undo  H=Hint  F1=Help  F10=Menu");
    puts_at(rows - 1, 1, b, A_BAR);
}

/* a list to choose from: 0.. or -1 for Esc */
static int choose(const char *title, const char *const *it, int sel)
{
    int n = 0, w = (int)strlen(title) + 6, r0, c0;
    for (; it[n]; n++)
        if ((int)strlen(it[n]) + 10 > w)
            w = (int)strlen(it[n]) + 10;
    if (w < 34)
        w = 34;
    r0 = (rows - n - 4) / 2;
    c0 = (cols - w) / 2;
    for (;;) {
        int k;
        bg_paint(-1);
        draw_box(r0, c0, n + 4, w, title);
        for (int i = 0; i < n; i++) {
            char b[80];
            snprintf(b, sizeof b, " %d  %-*s", i + 1, w - 9, it[i]);
            puts_at(r0 + 1 + i, c0 + 2, b, i == sel ? A_DLGSEL : A_DLG);
        }
        puts_at(r0 + n + 2, c0 + 2, "Arrows and Enter, or a number", A_DLG);
        flush_frame(0, 0, 0);
        k = readkey();
        if (k == K_UP)
            sel = (sel + n - 1) % n;
        else if (k == K_DOWN)
            sel = (sel + 1) % n;
        else if (k == K_ENTER)
            return sel;
        else if (k == K_ESC || k < 0)
            return -1;
        else if (k >= '1' && k < '1' + n)
            return k - '1';
    }
}

/* ------------------------------------------------------------ playing */

static void after_move(void)
{
    pick = -1;
    check_over();
    if (over && vs_comp && !counted) {
        int res = 1; /* draw */
        if (resigned >= 0)
            res = resigned == comp_side ? 0 : 2;
        else if (!nlm && in_check())
            res = side == comp_side ? 0 : 2;
        score[level][res]++;
        counted = 1;
        save_scores();
    }
    save_game();
    if (over) {
        const char *l[3] = {overtext, "", NULL};
        if (vs_comp && !nlm && in_check())
            l[1] = side == comp_side ? "Well played!" : "Better luck next time.";
        show_text("The end", l);
    }
}

static int think_key(void)
{
    fd_set fds;
    struct timeval tv = {0, 0};
    FD_ZERO(&fds);
    FD_SET(0, &fds);
    if (select(1, &fds, NULL, NULL, &tv) <= 0)
        return 0;
    return readkey() == K_ESC;
}

static int run_think(int lv, double secs, const char *text)
{
    int m;
    snprintf(msg, sizeof msg, "%s", text);
    draw_chess(-1);
    flush_frame(0, 0, 0);
    poll_key = think_key;
    m = think(lv, secs);
    poll_key = NULL;
    msg[0] = 0;
    return m;
}

static void computer_turn(void)
{
    double t = clock_s();
    int m = run_think(level, 4.0, level == 2 ? "The computer is thinking...   Esc=Move now" : "The computer is thinking...");
    if (!m)
        return;
    t = 0.5 - (clock_s() - t);
    if (t > 0)
        usleep((useconds_t)(t * 1e6)); /* not so fast that you miss it */
    make(m);
    after_move();
}

static void drop_on(int sq)
{
    int c[8], n = 0;
    for (int i = 0; i < nlm; i++)
        if (FROM(lm[i]) == pick && TO(lm[i]) == sq && n < 8)
            c[n++] = lm[i];
    if (!n) {
        if (sq == pick) {
            pick = -1;
        } else if (bd[sq] && COLOR(bd[sq]) == side) {
            pick = sq; /* changed your mind: another piece */
        } else {
            snprintf(msg, sizeof msg, "%s   (Esc puts it back)",
                     in_check() ? "You are in check - that does not help" : "That piece cannot go there");
        }
        return;
    }
    if (n > 1) {
        static const char *const pn[] = {"Queen", "Rook", "Bishop", "Knight", NULL};
        int k = choose("Turn the pawn into", pn, 0);
        if (k < 0)
            return;
        for (int i = 0; i < n; i++)
            if (PROMO(c[i]) == QUEEN - k)
                c[0] = c[i];
    }
    make(c[0]);
    after_move();
}

static void press_enter(void)
{
    if (over)
        return;
    if (pick >= 0) {
        drop_on(cur);
        return;
    }
    if (!bd[cur] || COLOR(bd[cur]) != side) {
        if (bd[cur])
            snprintf(msg, sizeof msg, "That is not your piece - %s is to move", side ? "Black" : "White");
        return;
    }
    pick = cur;
    for (int i = 0; i < nlm; i++)
        if (FROM(lm[i]) == cur)
            return;
    pick = -1;
    snprintf(msg, sizeof msg, "%s", in_check() ? "You are in check - that piece cannot help" : "That piece has nowhere to go");
}

static void do_undo(void)
{
    int k = 0;
    if (resigned >= 0) {
        resigned = -1;
    } else {
        /* against the computer, go back to your own turn */
        do {
            if (!nh)
                break;
            unmake();
            k++;
        } while (vs_comp && side == comp_side);
        if (!k)
            snprintf(msg, sizeof msg, "Nothing to undo");
    }
    pick = -1;
    check_over();
    save_game();
}

static void do_hint(void)
{
    char s[12];
    int m;
    if (over)
        return;
    m = run_think(2, 1.0, "Looking for a good move...");
    if (!m)
        return;
    san(m, s);
    pick = -1;
    cur = FROM(m);
    snprintf(msg, sizeof msg, "Hint: %s   (from %c%d to %c%d)", s, 'a' + COL(FROM(m)), ROW(FROM(m)) + 1, 'a' + COL(TO(m)),
             ROW(TO(m)) + 1);
}

static int may_leave(const char *q)
{
    if (over || !nh)
        return 1;
    return ask_ync(q) == 'y';
}

/* the questions at the start of a game; 0 if you backed out */
static int new_game(void)
{
    static const char *const a[] = {"The computer", "A friend, on this keyboard", NULL};
    static const char *const b[] = {"White (you start)", "Black", "Surprise me", NULL};
    static const char *const c[] = {"Easy    - makes mistakes", "Medium  - looks ahead a little", "Hard    - thinks for a few seconds", NULL};
    int who_, s = 0, lv = level;
    who_ = choose("Who do you want to play?", a, vs_comp ? 0 : 1);
    if (who_ < 0)
        return 0;
    if (who_ == 0) {
        s = choose("Which side do you want?", b, 0);
        if (s < 0)
            return 0;
        if (s == 2)
            s = rnd(2);
        lv = choose("How well should it play?", c, level);
        if (lv < 0)
            return 0;
    }
    vs_comp = who_ == 0;
    comp_side = s ? 0 : 8;
    level = lv;
    flip = vs_comp && s;
    cur = flip ? SQ(6, 4) : SQ(1, 4);
    start_board();
    save_game();
    return 1;
}

/* ------------------------------------------------------------ menus */

enum { H_NEW = 1, H_RESIGN, H_EXIT, H_UNDO, H_HINT, H_FLIP, H_L0, H_L1, H_L2, H_KEYS, H_RULES, H_SCORES, H_ABOUT };
static const struct mitem h0[] = {{"New game...", "N", H_NEW}, {"Give up", "", H_RESIGN}, {"", "", 0},
                                  {"Save and exit", "Q", H_EXIT}, {NULL, NULL, 0}};
static const struct mitem h1[] = {{"Undo", "U", H_UNDO}, {"Hint", "H", H_HINT}, {"Turn the board", "T", H_FLIP},
                                  {NULL, NULL, 0}};
static struct mitem h2[] = {{"", "", H_L0}, {"", "", H_L1}, {"", "", H_L2}, {NULL, NULL, 0}};
static const struct mitem h3[] = {{"Keys", "F1", H_KEYS}, {"How the pieces move", "", H_RULES}, {"Scores", "", H_SCORES},
                                  {"About", "", H_ABOUT}, {NULL, NULL, 0}};

static const char *const ch_keys[] = {
    "Arrows      move around the board",
    "Enter       pick up a piece, and Enter again to drop it",
    "Esc         put it back",
    "U  undo     H  hint     T  turn the board around",
    "N  new game             Q  save the game and quit",
    "F10 or Alt+G / Alt+M / Alt+L / Alt+H open the menus", "",
    "CAPITAL letters are White, small letters are Black:",
    "K king   Q queen   R rook   B bishop   N knight   P pawn",
    "The places a piece can go are marked when you pick it up.",
    "[ ] shows the last move.", NULL};
static const char *const ch_rules[] = {
    "K king     one step any way. Lose it and the game is over.",
    "Q queen    any distance, any direction",
    "R rook     any distance, straight",
    "B bishop   any distance, diagonally",
    "N knight   an L shape (two and one), and it can jump",
    "P pawn     one step forward (or two at first), takes diagonally,",
    "           and becomes a queen at the far end", "",
    "Castling: move the king two squares towards a rook.",
    "Check means the king is attacked, and you must stop it.",
    "Checkmate means you cannot. Pick a piece up to see where it can go.", NULL};
static const char *const ch_about[] = {"Chess for J-DOS", "", "Your game is saved after every move, so you can",
                                       "quit any time and carry on later.", NULL};

/* returns 1 to quit */
static int ch_cmd(int cmd)
{
    switch (cmd) {
    case H_NEW:
        if (may_leave("Give up this game and start a new one?"))
            new_game();
        break;
    case H_RESIGN:
        if (!over && nh && ask_ync("Really give up?") == 'y') {
            resigned = side;
            after_move();
        }
        break;
    case H_EXIT: return 1;
    case H_UNDO: do_undo(); break;
    case H_HINT: do_hint(); break;
    case H_FLIP: flip = !flip; save_game(); break;
    case H_L0: case H_L1: case H_L2:
        if (!vs_comp) {
            snprintf(msg, sizeof msg, "You are playing a friend. Start a new game (N) to play the computer");
        } else {
            level = cmd - H_L0;
            snprintf(msg, sizeof msg, "The computer now plays at the %s level", lname[level]);
            save_game();
        }
        break;
    case H_KEYS: show_text("Keys", ch_keys); break;
    case H_RULES: show_text("How the pieces move", ch_rules); break;
    case H_ABOUT: show_text("About", ch_about); break;
    case H_SCORES: {
        char l[5][60];
        const char *v[7];
        snprintf(l[0], sizeof l[0], "Against       You won    Draws    You lost");
        for (int i = 0; i < 3; i++)
            snprintf(l[i + 1], sizeof l[0], "%-12s %8d %8d %11d", lname[i], score[i][0], score[i][1], score[i][2]);
        snprintf(l[4], sizeof l[4], "%s", access("/tmp/jdos-persist", F_OK) == 0 ? "Saved in C:\\CHESS.DAT"
                                          : "C: is in memory, so these are lost at shutdown");
        for (int i = 0; i < 4; i++)
            v[i] = l[i];
        v[4] = "";
        v[5] = l[4];
        v[6] = NULL;
        show_text("Scores", v);
        break;
    }
    }
    return 0;
}

static int open_menu(int m)
{
    static const char *const on[3] = {"[x] Easy", "[x] Medium", "[x] Hard"};
    static const char *const off[3] = {"    Easy", "    Medium", "    Hard"};
    int c;
    for (int i = 0; i < 3; i++)
        h2[i].label = vs_comp && level == i ? on[i] : off[i];
    msg[0] = 0;
    c = run_menu(m);
    return c ? ch_cmd(c) : 0;
}

static void move_cursor(int k)
{
    int r = ROW(cur), c = COL(cur), d = flip ? -1 : 1;
    if (k == K_UP)
        r += d;
    else if (k == K_DOWN)
        r -= d;
    else
        c += k == K_RIGHT ? d : -d;
    if (r >= 0 && r < 8 && c >= 0 && c < 8)
        cur = SQ(r, c);
}

int main(void)
{
    int quit = 0;

    if (!isatty(0) || !isatty(1) || tcgetattr(0, &orig_tio) != 0) {
        fputs("CHESS needs a terminal.\n", stderr);
        return 1;
    }
    mtitle[0] = "Game"; mtitle[1] = "Move"; mtitle[2] = "Level"; mtitle[3] = "Help";
    mx[0] = 1; mx[1] = 8; mx[2] = 15; mx[3] = 23;
    mitems[0] = h0; mitems[1] = h1; mitems[2] = h2; mitems[3] = h3;
    bg_paint = draw_chess;
    dlg_title = "Chess";
    sgr[A_G0] = "\033[0;1;37;43m"; /* light squares: white's piece, black's piece */
    sgr[A_G1] = "\033[0;30;43m";
    sgr[A_G2] = "\033[0;1;37;42m"; /* dark squares */
    sgr[A_G3] = "\033[0;30;42m";
    sgr[A_G4] = "\033[0;1;37;46m"; /* where the piece can go */
    sgr[A_G5] = "\033[0;30;46m";
    sgr[A_G6] = "\033[0;1;33;45m"; /* picked up */
    sgr[A_G7] = "\033[0;1;37;40m"; /* the cursor */

    {
        struct termios t = orig_tio;
        unsigned r = 0;
        int fd = open("/dev/urandom", O_RDONLY);
        if (fd < 0 || read(fd, &r, sizeof r) != (ssize_t)sizeof r)
            r = (unsigned)time(NULL) * 2654435761u ^ (unsigned)getpid();
        if (fd >= 0)
            close(fd);
        rnd_state = r | 1;
        t.c_lflag &= ~(tcflag_t)(ICANON | ECHO | ISIG | IEXTEN);
        t.c_iflag &= ~(tcflag_t)(IXON | ICRNL | INLCR);
        t.c_cc[VMIN] = 1;
        t.c_cc[VTIME] = 0;
        tcsetattr(0, TCSANOW, &t);
    }
    raw_on = 1;
    atexit(restore_term);
    get_size();
    if (rows < 22 || cols < 78) {
        restore_term();
        fputs("CHESS needs a screen of at least 78 by 22.\n", stderr);
        return 1;
    }
    alloc_frame();
    init_tables();
    load_scores();
    if (load_game()) {
        static const char *const s[] = {"Carry on with your saved game", "Start a new game", NULL};
        int k = choose("Welcome back", s, 0);
        cur = flip ? SQ(6, 4) : SQ(1, 4);
        if (k == 1)
            new_game(); /* backing out keeps the saved game */
        else if (k < 0)
            quit = 1;
    } else {
        start_board();
        if (!new_game())
            quit = 1;
    }

    while (!quit) {
        int k;
        get_size();
        if (rows != frows || cols != fcols)
            alloc_frame();
        draw_chess(-1);
        flush_frame(0, 0, 0);
        if (!over && vs_comp && side == comp_side) {
            computer_turn();
            continue;
        }
        k = readkey();
        if (k < 0)
            break;
        msg[0] = 0;
        switch (k) {
        case K_UP: case K_DOWN: case K_LEFT: case K_RIGHT: move_cursor(k); break;
        case K_ENTER: case ' ': press_enter(); break;
        case K_ESC: pick = -1; break;
        case 'u': case 'U': case 26: do_undo(); break;
        case 'h': case 'H': do_hint(); break;
        case 't': case 'T': ch_cmd(H_FLIP); break;
        case 'n': case 'N': ch_cmd(H_NEW); break;
        case 'q': case 'Q': case 17: case K_ALT + 'x': case K_ALT + 'X': quit = 1; break;
        case K_F1: ch_cmd(H_KEYS); break;
        case 12: alloc_frame(); break;
        case K_F10: quit = open_menu(0); break;
        case K_ALT + 'g': case K_ALT + 'G': quit = open_menu(0); break;
        case K_ALT + 'm': case K_ALT + 'M': quit = open_menu(1); break;
        case K_ALT + 'l': case K_ALT + 'L': quit = open_menu(2); break;
        case K_ALT + 'h': case K_ALT + 'H': quit = open_menu(3); break;
        }
    }
    restore_term();
    free(tt);
    free_all();
    return 0;
}
