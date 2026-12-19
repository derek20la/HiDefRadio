// Step (a) of the AM soft decisions (2026-12-17): checks the soft-bit helpers in nrsc5's sync.c
// on their own, against the hard slicers they replace (safety test 1 of the plan):
//   - the max-log d of every bit equals a brute-force max-log over the constellation levels
//   - sign(d) equals the old hard slicer's bit wherever d != 0 (QPSK, 16-QAM, 64-QAM)
//   - the int8 soft bit is never 0, never beyond +-64, has the hard bit's sign, and equals
//     clamp(round(K * d / var)) wherever that is not 0 - also exactly on the decision boundaries,
//     where the old slicers take the region above y (the asymmetric values in the plan)
//   - NaN / Inf / huge inputs give a finite soft bit with the hard bit's sign
//   - the variance update: smoothing, floors, a non-finite estimate kept out of the state
//   - the impulse rule: the |y| clamp at the outer level + 1 (NaN stays NaN), the median, the
//     per-symbol weights (a hit symbol found, none on clean blocks), the block variance fallback
// sync.c is included whole (its helpers are static); the few functions it calls elsewhere are stubs.
//
//   cd tools/harness && sh build.sh && build/softllrtest        (prints PASS / FAIL, exit code 0 / 1)
#include "sync.c"

#include <stdio.h>

void acquire_keep_extra(acquire_t *st, int extra) { (void)st; (void)extra; }
void acquire_cfo_adjust(acquire_t *st, int cfo) { (void)st; (void)cfo; }
void decode_push_pm(decode_t *st, const int8_t *sbit, unsigned int bc) { (void)st; (void)sbit; (void)bc; }
void decode_push_px1(decode_t *st, const int8_t *sbit, unsigned int len, unsigned int bc) { (void)st; (void)sbit; (void)len; (void)bc; }
void decode_push_px2(decode_t *st, const int8_t *sbit, unsigned int len, unsigned int bc) { (void)st; (void)sbit; (void)len; (void)bc; }
void decode_process_pids_am(decode_t *st, const int8_t *sbit) { (void)st; (void)sbit; }
void decode_push_pl_pu_s_t(decode_t *st, const int8_t *a, const int8_t *b, const int8_t *c, const int8_t *d, unsigned int bc)
{ (void)st; (void)a; (void)b; (void)c; (void)d; (void)bc; }
void decode_store_pl_pu_s_t(decode_t *st, const int8_t *a, const int8_t *b, const int8_t *c, const int8_t *d, unsigned int bc)
{ (void)st; (void)a; (void)b; (void)c; (void)d; (void)bc; }
void decode_process_p1_p3_am(decode_t *st, unsigned int bc) { (void)st; (void)bc; }
void decode_reset(decode_t *st) { (void)st; }
void frame_reset(frame_t *st) { (void)st; }
void input_set_sync_state(input_t *st, unsigned int new_state) { (void)st; (void)new_state; }
void nrsc5_report_mer(nrsc5_t *st, float lower, float upper) { (void)st; (void)lower; (void)upper; }

static long checks, fails;
#define CHECK(cond, ...) do { checks++; if (!(cond)) { if (++fails <= 20) { printf("FAIL: "); printf(__VA_ARGS__); printf("\n"); } } } while (0)

// levels per axis and the hard label of a level (bit b of the label = bit b of the old slicer)
static int levels(int m, float *x)
{
    for (int i = 0; i < m; i++) x[i] = i - m / 2.0f + 0.5f;
    return m;
}
static int label(int m, float x) { return m == 2 ? (x < 0 ? 0 : 1) : m == 4 ? gray4(x) : gray8(x); }
static int nbits(int m) { return m == 2 ? 1 : m == 4 ? 2 : 3; }

static void ref_d(int m, float y, double *d)
{
    float x[8];
    levels(m, x);
    for (int b = 0; b < nbits(m); b++)
    {
        double m0 = 1e300, m1 = 1e300;
        for (int i = 0; i < m; i++)
        {
            double e = ((double)y - x[i]) * ((double)y - x[i]);
            if ((label(m, x[i]) >> b) & 1) { if (e < m1) m1 = e; } else { if (e < m0) m0 = e; }
        }
        d[b] = m0 - m1;
    }
}

static void axis_d(int m, float y, float *d)
{
    if (m == 2) d[0] = 2 * y;
    else if (m == 4) am_axis_qam16(y, d);
    else am_axis_qam64(y, d);
}

// the soft bits of one symbol y + 0j through the real per-symbol functions; returns the I-axis bits
static void soft_symbol(int m, float complex y, float var, float k, int8_t *out)
{
    if (m == 2) am_soft_qpsk(y, var, k, out);
    else if (m == 4) am_soft_qam16(y, var, k, out);
    else am_soft_qam64(y, var, k, out);
}
static int hard_symbol(int m, float complex y) { return m == 2 ? qpsk(y) : m == 4 ? qam16(y) : qam64(y); }

static const float VARS[] = { AM_FLOOR_QPSK, AM_FLOOR_QAM16, AM_FLOOR_QAM64, 0.1f, 0.5f, 1.0f, 3.0f, 30.0f, AM_VAR_BAD };
static const float KS[] = { AM_K_QAM64, AM_K_P3 };

static void check_point(int m, float y, int exact_d)
{
    float d[3];
    double r[3];
    axis_d(m, y, d);
    ref_d(m, y, r);
    const int h = label(m, y);
    for (int b = 0; b < nbits(m); b++)
    {
        if (exact_d)
            CHECK(fabs(d[b] - r[b]) <= 1e-4 * (1 + fabs(r[b])), "m %d y %.9g bit %d d %.9g ref %.9g", m, y, b, d[b], r[b]);
        if (d[b] != 0)
            CHECK((d[b] > 0) == ((h >> b) & 1), "sign m %d y %.9g bit %d d %.9g hard %d", m, y, b, d[b], (h >> b) & 1);
    }
    // the real symbol functions, on both axes (y on I, -y on Q), every variance and K
    const float complex sym = CMPLXF(y, -y);
    const int hs = hard_symbol(m, sym);
    const int nb = 2 * nbits(m);
    // the soft bits use y clamped at the outer level + 1
    const float lim = (m == 2) ? 1.5f : (m == 4) ? 2.5f : 4.5f;
    float dq[6];
    axis_d(m, am_clamp(y, lim), dq);
    axis_d(m, am_clamp(-y, lim), dq + nbits(m));
    for (unsigned v = 0; v < sizeof(VARS) / sizeof(VARS[0]); v++)
        for (unsigned kk = 0; kk < sizeof(KS) / sizeof(KS[0]); kk++)
        {
            int8_t o[6] = { 0 };
            soft_symbol(m, sym, VARS[v], KS[kk], o);
            for (int p = 0; p < nb; p++)
            {
                const int hb = (hs >> p) & 1;
                CHECK(o[p] != 0, "zero m %d y %.9g p %d", m, y, p);
                CHECK(o[p] >= -AM_SOFT_MAX && o[p] <= AM_SOFT_MAX, "range m %d y %.9g p %d q %d", m, y, p, o[p]);
                CHECK((o[p] > 0) == hb, "q sign m %d y %.9g p %d q %d hard %d var %g", m, y, p, o[p], hb, VARS[v]);
                long want = lroundf(fmaxf(fminf(KS[kk] * (dq[p] / VARS[v]), AM_SOFT_MAX), -AM_SOFT_MAX));
                if (want != 0)
                    CHECK(o[p] == want, "q value m %d y %.9g p %d q %d want %ld", m, y, p, o[p], want);
            }
        }
}

// the 50 primary carriers of st: ideal 64-QAM points + uniform noise (+-noise/2 per axis), plus off on
// the symbols lo .. hi-1
static uint64_t rng = 987654321;
static float urand(void)
{
    rng = rng * 6364136223846793005ULL + 1442695040888963407ULL;
    return ((rng >> 40) & 0xffff) / 65536.0f - 0.5f;
}
static void fill_primary(sync_t *st, int pl0, int pu0, float noise, int lo, int hi, float complex off)
{
    for (int col = 0; col < PARTITION_WIDTH_AM; col++)
        for (int n = 0; n < BLKSZ; n++)
            for (int side = 0; side < 2; side++)
            {
                float complex y = CMPLXF(-3.5f + ((col + n + side) % 8) + noise * urand(), 0.5f + noise * urand());
                if (n >= lo && n < hi)
                    y += off;
                st->buffer[side ? pu0 + col : pl0 - col][n] = y;
            }
}
static int hits(const float *w)
{
    int h = 0;
    for (int n = 0; n < BLKSZ; n++) h += w[n] > 1;
    return h;
}

int main(void)
{
    const int ms[3] = { 2, 4, 8 };
    // 1. a fine grid of exact binary fractions over -6 ... +6 (includes every boundary exactly)
    for (int mi = 0; mi < 3; mi++)
        for (int i = -6 * 1024; i <= 6 * 1024; i++)
            check_point(ms[mi], i / 1024.0f, 1);
    // 2. every boundary and its float neighbours, and signed zero
    const float bnd[] = { 0, 1, 2, 3 };
    for (int mi = 0; mi < 3; mi++)
        for (unsigned j = 0; j < sizeof(bnd) / sizeof(bnd[0]); j++)
            for (int s = -1; s <= 1; s += 2)
            {
                float b = s * bnd[j];
                check_point(ms[mi], b, 1);
                check_point(ms[mi], nextafterf(b, 100), 1);
                check_point(ms[mi], nextafterf(b, -100), 1);
            }
    check_point(2, -0.0f, 1); check_point(4, -0.0f, 1); check_point(8, -0.0f, 1);

    // 3. the plan's asymmetric boundary values: the soft bits must give exactly these hard values
    struct { int m; float y; int v; } exact[] = {
        { 4, -1, 2 }, { 4, 1, 1 },                                             // 16-QAM: b1 = 1 at -1, 0 at +1
        { 8, -1, 2 }, { 8, 1, 7 }, { 8, -2, 6 }, { 8, 2, 5 }, { 8, -3, 4 }, { 8, 3, 1 },
        { 2, 0, 1 }, { 4, 0, 3 }, { 8, 0, 3 },                                 // y = 0 -> b0 = 1
    };
    for (unsigned i = 0; i < sizeof(exact) / sizeof(exact[0]); i++)
    {
        const int m = exact[i].m;
        CHECK(label(m, exact[i].y) == exact[i].v, "hard slicer m %d y %g = %d, plan says %d", m, exact[i].y, label(m, exact[i].y), exact[i].v);
        int8_t o[6];
        soft_symbol(m, CMPLXF(exact[i].y, exact[i].y), 0.5f, 3, o);
        int v = 0;
        for (int p = 0; p < nbits(m); p++) v |= (o[p] > 0) << p;
        CHECK(v == exact[i].v, "soft at boundary m %d y %g gives %d, want %d", m, exact[i].y, v, exact[i].v);
    }

    // 4. NaN, Inf, huge: finite, nonzero, the hard bit's sign
    const float odd[] = { NAN, -NAN, INFINITY, -INFINITY, 1e30f, -1e30f, 1e-30f, -1e-30f };
    for (int mi = 0; mi < 3; mi++)
        for (unsigned i = 0; i < sizeof(odd) / sizeof(odd[0]); i++)
            for (unsigned j = 0; j < sizeof(odd) / sizeof(odd[0]); j++)
                for (unsigned v = 0; v < sizeof(VARS) / sizeof(VARS[0]); v++)
                {
                    const int m = ms[mi];
                    const float complex y = CMPLXF(odd[i], odd[j]);
                    int8_t o[6];
                    soft_symbol(m, y, VARS[v], 3, o);
                    const int h = hard_symbol(m, y);
                    for (int p = 0; p < 2 * nbits(m); p++)
                    {
                        CHECK(o[p] != 0 && o[p] >= -AM_SOFT_MAX && o[p] <= AM_SOFT_MAX, "odd input m %d (%g,%g) p %d q %d", m, odd[i], odd[j], p, o[p]);
                        CHECK((o[p] > 0) == ((h >> p) & 1), "odd input sign m %d (%g,%g) p %d q %d hard %d", m, odd[i], odd[j], p, o[p], (h >> p) & 1);
                        const float axis = (p < nbits(m)) ? odd[i] : odd[j];       // NaN / +-Inf: exactly +-1
                        if (!isfinite(axis))
                            CHECK(o[p] == 1 || o[p] == -1, "non-finite input gives +-1: m %d (%g,%g) p %d q %d", m, odd[i], odd[j], p, o[p]);
                    }
                }
    // a NaN variance (cannot happen: am_var_update never returns one) still gives the hard bit
    {
        int8_t o[6];
        am_soft_qam64(CMPLXF(0.7f, -2.2f), NAN, 2, o);
        const int h = qam64(CMPLXF(0.7f, -2.2f));
        for (int p = 0; p < 6; p++) CHECK(o[p] == (((h >> p) & 1) ? 1 : -1), "NaN variance p %d q %d", p, o[p]);
    }

    // 5. the variance update and the decision-directed estimate
    {
        float s = -1;
        const float vn = am_var_update(&s, NAN, AM_EMA, AM_FLOOR_QAM64);
        CHECK(vn == AM_VAR_BAD && s == -1, "NaN, no state: %g / %g", vn, s);
        CHECK(am_var_update(&s, INFINITY, AM_EMA, AM_FLOOR_QAM64) == AM_VAR_BAD && s == -1, "Inf, no state");
        s = 0.2f;
        const float vi = am_var_update(&s, INFINITY, AM_EMA, AM_FLOOR_QAM64);
        CHECK(vi == AM_VAR_BAD && s == 0.2f, "Inf with a state: AM_VAR_BAD, state kept (%g / %g)", vi, s);
        s = -1;
        CHECK(am_var_update(&s, 0.01f, AM_EMA, AM_FLOOR_QAM64) == AM_FLOOR_QAM64 && s == 0.01f, "first block: floor, raw state %g", s);
        s = 0.1f;
        CHECK(fabsf(am_var_update(&s, 0.3f, AM_EMA, AM_FLOOR_QAM64) - 0.2f) < 1e-6f && fabsf(s - 0.2f) < 1e-6f, "EMA 0.5: %g", s);
        const float vk = am_var_update(&s, NAN, AM_EMA, AM_FLOOR_QAM64);
        CHECK(vk == s && fabsf(s - 0.2f) < 1e-6f, "NaN keeps the state %g / %g", vk, s);
        s = 0.1f;
        CHECK(am_var_update(&s, 0.3f, 0, AM_FLOOR_QPSK) == 0.3f && s == 0.3f, "T: no smoothing");
        CHECK(am_var_update(&s, 1e6f, 0, AM_FLOOR_QPSK) == 1e6f, "no upper cap");

        float complex y[BLKSZ];
        for (int n = 0; n < BLKSZ; n++) y[n] = CMPLXF(-3.5f + (n % 8), 1.5f - (n % 4));   // ideal 64-QAM points
        CHECK(am_dd_var(y, 3.5f, 5, 21, NULL, NULL) == 0, "perfect points: %g", am_dd_var(y, 3.5f, 5, 21, NULL, NULL));
        for (int n = 0; n < BLKSZ; n++) y[n] += CMPLXF(0.1f, -0.2f);
        CHECK(fabsf(am_dd_var(y, 3.5f, 5, 21, NULL, NULL) - 0.05f) < 1e-5f, "offset (0.1,-0.2): %g", am_dd_var(y, 3.5f, 5, 21, NULL, NULL));
        y[5] = CMPLXF(NAN, 0); y[21] = CMPLXF(100, 100);                                          // skipped
        CHECK(fabsf(am_dd_var(y, 3.5f, 5, 21, NULL, NULL) - 0.05f) < 1e-5f, "training symbols skipped: %g", am_dd_var(y, 3.5f, 5, 21, NULL, NULL));
        y[0] = CMPLXF(5.0f, 0.3f);                                                                 // beyond the outer level
        CHECK(fabsf(am_dd_var(y, 3.5f, 5, 21, NULL, NULL) - (0.05f * 29 + 1.5f * 1.5f + 0.2f * 0.2f) / 30) < 1e-5f, "outer clamp: %g", am_dd_var(y, 3.5f, 5, 21, NULL, NULL));
    }

    // 6. the impulse rule
    {
        CHECK(am_clamp(10, 4.5f) == 4.5f && am_clamp(-10, 4.5f) == -4.5f && am_clamp(1, 4.5f) == 1, "clamp");
        CHECK(isnan(am_clamp(NAN, 4.5f)), "clamp keeps NaN");
        CHECK(isnan(am_clamp(INFINITY, 4.5f)) && isnan(am_clamp(-INFINITY, 4.5f)), "clamp: +-Inf -> NaN");
        CHECK(isnan(am_nearest(NAN, 3.5f)), "nearest keeps NaN");
        CHECK(am_nearest(INFINITY, 3.5f) == 3.5f && am_nearest(-INFINITY, 3.5f) == -3.5f, "nearest: +-Inf -> +-maxv");
        CHECK(isinf(am_dd_err(CMPLXF(INFINITY, 0), 3.5f)) && am_dd_err(CMPLXF(INFINITY, 0), 3.5f) > 0, "err of an Inf sample is +Inf");
        CHECK(isinf(am_dd_err(CMPLXF(1e30f, 0), 3.5f)), "err of a huge sample overflows to +Inf");
        {   // a blown-up carrier after a clean block: +-1, not +-64, and the clean estimate is kept
            float complex yb[BLKSZ];
            float w1[BLKSZ], st0 = 0.05f;
            for (int n = 0; n < BLKSZ; n++) { yb[n] = CMPLXF(1e30f * ((n & 1) ? 1 : -1), 3e29f); w1[n] = 1; }
            const float vb = am_block_var(&st0, yb, 3.5f, 5, 21, w1, AM_EMA, AM_FLOOR_QAM64);
            CHECK(vb == AM_VAR_BAD && st0 == 0.05f, "blown-up carrier: var %g, state %g", vb, st0);
            int8_t ob[6];
            am_soft_qam64(yb[0], vb, AM_K_P3, ob);
            int ok = 1;
            for (int p = 0; p < 6; p++) ok &= (ob[p] == 1 || ob[p] == -1);
            CHECK(ok, "blown-up carrier: soft bits +-1");
        }
        int8_t a[6], b[6];
        am_soft_qam64(CMPLXF(100, -100), 0.1f, 2, a);
        am_soft_qam64(CMPLXF(4.5f, -4.5f), 0.1f, 2, b);
        CHECK(memcmp(a, b, 6) == 0, "far off the grid = the outer level + 1");
        float v[5] = { 3, NAN, 1, 2, 5 };
        CHECK(am_median(v, 5) == 3, "median with NaN as +inf: %g", v[2]);
        float v2[4] = { 4, 1, 3, 2 };
        CHECK(am_median(v2, 4) == 2.5f, "median of 4");

        static sync_t st;
        memset(&st, 0, sizeof(st));
        const int pl0 = CENTER_AM - OUTER_PARTITION_START_AM, pu0 = CENTER_AM + OUTER_PARTITION_START_AM;
        uint64_t s = 12345;
        for (int col = 0; col < PARTITION_WIDTH_AM; col++)
            for (int n = 0; n < BLKSZ; n++)
                for (int side = 0; side < 2; side++)
                {
                    s = s * 6364136223846793005ULL + 1442695040888963407ULL;
                    const float nr = ((s >> 40) & 0xffff) / 65536.0f - 0.5f, ni = ((s >> 24) & 0xffff) / 65536.0f - 0.5f;
                    st.buffer[side ? pu0 + col : pl0 - col][n] = CMPLXF(-3.5f + (s >> 61) + 0.2f * nr, 0.5f + 0.2f * ni);
                }
        float w[BLKSZ];
        am_impulse_weights(&st, pl0, pu0, w);
        int hits = 0;
        for (int n = 0; n < BLKSZ; n++) hits += w[n] > 1;
        CHECK(hits == 0, "clean block: %d hits", hits);
        for (int col = 0; col < PARTITION_WIDTH_AM; col++)       // an impulse in symbol 7
        {
            st.buffer[pl0 - col][7] += CMPLXF(0.45f, -0.4f);
            st.buffer[pu0 + col][7] += CMPLXF(-0.4f, 0.45f);
        }
        am_impulse_weights(&st, pl0, pu0, w);
        hits = 0;
        for (int n = 0; n < BLKSZ; n++) hits += w[n] > 1;
        CHECK(hits == 1 && w[7] > AM_HIT_RATIO, "impulse in symbol 7: %d hits, w[7] %g", hits, w[7]);
        st.buffer[pl0][3] = CMPLXF(NAN, 0);                     // one NaN carrier: not a hit by itself
        am_impulse_weights(&st, pl0, pu0, w);
        CHECK(w[3] == 1 && w[7] > AM_HIT_RATIO, "one NaN carrier: w[3] %g", w[3]);

        // the block variance: hit symbols left out; most of the block hit -> the stored estimate kept
        float complex y[BLKSZ];
        float wt[BLKSZ];
        for (int n = 0; n < BLKSZ; n++) { y[n] = CMPLXF(0.5f + 0.1f, -0.5f); wt[n] = 1; }
        y[9] = CMPLXF(3, 3); wt[9] = 50;
        float state = -1;
        CHECK(fabsf(am_block_var(&state, y, 3.5f, 5, 21, wt, AM_EMA, 0.001f) - 0.01f) < 1e-6f && fabsf(state - 0.01f) < 1e-6f, "hit symbol left out: state %g", state);
        for (int n = 0; n < 20; n++) wt[n] = 10;
        state = 0.3f;
        CHECK(am_block_var(&state, y, 3.5f, 5, 21, wt, AM_EMA, 0.001f) == 0.3f && state == 0.3f, "most hit: stored estimate kept");
        state = -1;
        const float vall = am_block_var(&state, y, 3.5f, 5, 21, wt, AM_EMA, 0.001f);
        CHECK(state == -1 && vall > 0.01f, "most hit, no estimate yet: all symbols, not stored (%g)", vall);
    }

    // 6b. a hit training symbol (E1) and the cross-block burst reference (E2)
    {
        static sync_t st;
        memset(&st, 0, sizeof(st));
        const int pl0 = CENTER_AM - OUTER_PARTITION_START_AM, pu0 = CENTER_AM + OUTER_PARTITION_START_AM;
        const float complex off = CMPLXF(0.3f, 0.3f);      // a burst: |err|^2 ~ 0.18 against ~0.005 clean
        float w[BLKSZ];

        // (a) E1: an impulse in symbol 5 = train1 of carrier 0 and train2 of carrier 16
        am_var_reset(&st);
        fill_primary(&st, pl0, pu0, 0.2f, 5, 6, off);
        am_impulse_weights(&st, pl0, pu0, w);
        CHECK(hits(w) == 1 && w[5] > AM_HIT_RATIO, "E1 setup: %d hits", hits(w));
        for (int col = 0; col < PARTITION_WIDTH_AM; col++) st.am_var_pl[col] = 0.05f;
        am_soft_group(&st, st.am_soft_pl, st.am_var_pl, pl0, -1, 64, AM_EMA, AM_FLOOR_QAM64, AM_K_QAM64, w);
        CHECK(st.am_var_pl[0] == 0.05f && st.am_var_pl[16] == 0.05f, "E1: estimate of the hit-training carriers kept (%g, %g)", st.am_var_pl[0], st.am_var_pl[16]);
        CHECK(st.am_var_pl[1] != 0.05f, "E1: the other carriers update (%g)", st.am_var_pl[1]);
        int pm1 = 1, big = 0;
        for (int n = 0; n < BLKSZ; n++)
            for (int p = 0; p < 6; p++)
            {
                const int8_t q0 = st.am_soft_pl[(n * PARTITION_WIDTH_AM + 0) * AM_SOFT_BITS + p];
                const int8_t q16 = st.am_soft_pl[(n * PARTITION_WIDTH_AM + 16) * AM_SOFT_BITS + p];
                pm1 &= (q0 == 1 || q0 == -1) && (q16 == 1 || q16 == -1);
                big += abs(st.am_soft_pl[(n * PARTITION_WIDTH_AM + 1) * AM_SOFT_BITS + p]) > 1;
            }
        CHECK(pm1, "E1: carriers 0 and 16 give +-1 for the whole block");
        CHECK(big > 0, "E1: carrier 1 keeps its confidence");

        // (b) E2: a 24-symbol burst - missed by the block median alone, caught with the past reference
        am_var_reset(&st);
        fill_primary(&st, pl0, pu0, 0.2f, 0, 24, off);
        am_impulse_weights(&st, pl0, pu0, w);
        CHECK(hits(w) == 0, "no reference yet: the 24-symbol burst is not seen (%d hits)", hits(w));
        am_var_reset(&st);
        fill_primary(&st, pl0, pu0, 0.2f, 0, 0, off);
        am_impulse_weights(&st, pl0, pu0, w);
        CHECK(hits(w) == 0 && st.am_e_med > 0 && st.am_e_med < 0.02f, "clean block: reference %g", st.am_e_med);
        const float ref = st.am_e_med;
        fill_primary(&st, pl0, pu0, 0.2f, 0, 24, off);
        am_impulse_weights(&st, pl0, pu0, w);
        CHECK(hits(w) == 24 && w[0] > AM_HIT_RATIO && w[24] == 1, "E2: 24-symbol burst caught (%d hits)", hits(w));
        CHECK(st.am_e_med == ref && st.am_e_bad_blks == 1, "E2: reference kept through the burst (%g, %d)", st.am_e_med, st.am_e_bad_blks);

        // (c) anti-latch-up: a permanent step in the noise - hits for 3 blocks, then the reference follows
        am_var_reset(&st);
        fill_primary(&st, pl0, pu0, 0.2f, 0, 0, off);
        am_impulse_weights(&st, pl0, pu0, w);
        int h[4];
        for (int b = 0; b < 4; b++)
        {
            fill_primary(&st, pl0, pu0, 0.2f, 0, BLKSZ, off);
            am_impulse_weights(&st, pl0, pu0, w);
            h[b] = hits(w);
        }
        CHECK(h[0] == 32 && h[1] == 32 && h[2] == 32 && h[3] == 0, "anti-latch-up: hits %d %d %d %d", h[0], h[1], h[2], h[3]);
        CHECK(st.am_e_med > 0.1f && st.am_e_bad_blks == 0, "anti-latch-up: reference %g, bad blocks %d", st.am_e_med, st.am_e_bad_blks);

        // (d) a non-finite block never poisons the reference
        am_var_reset(&st);
        for (int col = 0; col < PARTITION_WIDTH_AM; col++)
            for (int n = 0; n < BLKSZ; n++)
                st.buffer[pl0 - col][n] = st.buffer[pu0 + col][n] = CMPLXF(NAN, NAN);
        am_impulse_weights(&st, pl0, pu0, w);
        CHECK(st.am_e_med == -1, "all-NaN first block: no reference (%g)", st.am_e_med);
        fill_primary(&st, pl0, pu0, 0.2f, 0, 0, off);
        am_impulse_weights(&st, pl0, pu0, w);
        const float ref2 = st.am_e_med;
        for (int b = 0; b < 4; b++)
        {
            for (int col = 0; col < PARTITION_WIDTH_AM; col++)
                for (int n = 0; n < BLKSZ; n++)
                    st.buffer[pl0 - col][n] = st.buffer[pu0 + col][n] = CMPLXF(NAN, NAN);
            am_impulse_weights(&st, pl0, pu0, w);
        }
        CHECK(isfinite(st.am_e_med) && st.am_e_med == ref2, "all-NaN blocks: reference kept finite (%g)", st.am_e_med);
    }

    // 7. sync_reset clears the new state
    {
        static sync_t st;
        memset(&st, 0x55, sizeof(st));
        sync_reset(&st);
        int ok = st.samperr == 0 && st.angle == 0 && st.am_var_psmi == st.psmi;
        for (int c = 0; c < PARTITION_WIDTH_AM; c++)
            ok &= st.am_var_pl[c] < 0 && st.am_var_pu[c] < 0 && st.am_var_s[c] < 0 && st.am_var_t[c] < 0;
        ok &= st.am_var_pids[0] < 0 && st.am_var_pids[1] < 0;
        ok &= st.am_e_med < 0 && st.am_e_bad_blks == 0;
        CHECK(ok, "sync_reset leaves state");
    }

    printf("%s: %ld checks, %ld failed\n", fails ? "FAIL" : "PASS", checks, fails);
    return fails ? 1 : 0;
}
