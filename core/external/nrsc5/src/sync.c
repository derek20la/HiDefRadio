/*
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#include "config.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

// HiDef Radio patch (2026-12-17): the AM soft decisions rely on IEEE NaN / Inf (isnan, isfinite, INFINITY)
#if defined(__FAST_MATH__) || (defined(__FINITE_MATH_ONLY__) && __FINITE_MATH_ONLY__)
#error "nrsc5 must not be built with -ffast-math / -ffinite-math-only (the AM soft decisions test NaN and Inf)"
#endif

#include "defines.h"
#include "input.h"
#include "private.h"
#include "sync.h"

#define MAX_PARTITIONS 14
#define MIDDLE_REF_SC 30 // midpoint of Table 11-3 in 1011s.pdf

// Table 6-4 in 1011s.pdf
static const int compatibility_mode[64] = {
    0, 1, 2, 3, 1, 5, 6, 5, 6, 1, 2, 11, 1, 5, 6, 5,
    6, 1, 2, 3, 1, 5, 6, 5, 6, 1, 2, 11, 1, 5, 6, 5,
    6, 1, 2, 3, 1, 5, 6, 5, 6, 1, 2, 11, 1, 5, 6, 5,
    6, 1, 2, 3, 1, 5, 6, 5, 6, 1, 2, 11, 1, 5, 6, 5
};

static uint8_t gray4(float f)
{
    if (f < -1)
        return 0;
    else if (f < 0)
        return 2;
    else if (f < 1)
        return 3;
    else
        return 1;
}

static uint8_t gray8(float f)
{
    if (f < -3)
        return 0;
    else if (f < -2)
        return 4;
    else if (f < -1)
        return 6;
    else if (f < 0)
        return 2;
    else if (f < 1)
        return 3;
    else if (f < 2)
        return 7;
    else if (f < 3)
        return 5;
    else
        return 1;
}

static inline int8_t demod(float x, float mult)
{
    float clamped = fmaxf(fminf(x, 1), -1);
    return lroundf(clamped * mult);
}

static uint8_t qpsk(complex float cf)
{
    return (crealf(cf) < 0 ? 0 : 1) | (cimagf(cf) < 0 ? 0 : 2);
}

static uint8_t qam16(complex float cf)
{
    return gray4(crealf(cf)) | (gray4(cimagf(cf)) << 2);
}

static uint8_t qam64(complex float cf)
{
    return gray8(crealf(cf)) | (gray8(cimagf(cf)) << 3);
}

// ---- HiDef Radio patch (2026-12-17): soft decisions for AM (P1, P3 and the PIDS) ---------------
// The AM symbols used to be sliced to hard bits (qpsk / qam16 / qam64 above), which the K=9 Viterbi
// got as +-1. Now each bit is a max-log LLR weighted by its own carrier's noise variance in this
// block (channel state information), as int8: q = clamp(round(K * d / var), -64, +64), + = bit 1.
//   d     = the max-log distance difference of the bit, in nrsc5's unit spacing (levels +-0.5,
//           +-1.5, ...) and nrsc5's bit order (gray4 / gray8 / qpsk, bit p = (value >> p) & 1).
//   var   = the complex noise variance of the carrier: the mean |y - nearest point|^2 over the
//           block's 30 data symbols (the 2 training symbols skipped), smoothed from block to block
//           (old weight AM_EMA, 0 for T), never below a floor. No debias table (measured worse).
//   K     = 3 for P3 (MA1) and the PIDS, 2 for P1 and MA3's 64-QAM S and T.
//   +-64  = the int16 path metrics of nrsc5's generic K=9 Viterbi stay far from wrapping.
// A data bit is never 0: if q rounds to 0 it is +-1 by the old hard slicer's bit, so the sign of
// every soft bit equals the old hard bit and bit_errors (the AM BER the gain keeper reads) keeps
// its meaning. A NaN (corrupt input) gives the hard bit too; a non-finite variance is not kept.
// Impulses (a burst hits every carrier in the same symbols): per symbol n, the median error over
// the 50 primary carriers, e[n], against a reference: a symbol with r[n] = e[n] / reference above
// AM_HIT_RATIO is "hit" - every carrier's variance is multiplied by r[n] in that symbol, and hit
// symbols are left out of the variance estimate (with fewer than AM_MIN_USED symbols left the
// stored estimate is kept). The reference is the block's median of e[n], but never more than
// AM_REF_C times the clean median of the past blocks, so a burst over half the block or more is
// still seen (reset to the block's median after AM_REF_BAD_BLKS blocks in a row with too few
// unhit symbols, so a real drop in signal is followed). A carrier whose training symbol is hit has
// a spoilt equalizer for the whole block: AM_VAR_BAD for that block, its estimate left as it is.
// And y is clamped at the outer level + 1 before d, so a symbol far off the grid cannot outweigh
// the good ones.
#define AM_SOFT_MAX 64.0f
#define AM_EMA 0.5f                 // weight of the previous variance (S, PL, PU, PIDS; T in MA3)
#define AM_VAR_BAD 1e4f             // variance used for a block whose estimate is not finite
#define AM_FLOOR_QPSK 0.005f        // T (MA1)
#define AM_FLOOR_QAM16 0.025f       // S (MA1), PIDS
#define AM_FLOOR_QAM64 0.042f       // PL, PU; S and T in MA3
#define AM_K_P3 3.0f                // S and T in MA1 (one Viterbi: the same K for both)
#define AM_K_PIDS 3.0f
#define AM_K_QAM64 2.0f             // PL, PU; S and T in MA3
#define AM_HIT_RATIO 3.0f           // a symbol whose error is this many times the block's median: hit
#define AM_MIN_USED 16              // fewer unhit data symbols than this: keep the stored estimate
#define AM_REF_C 2.0f               // the burst reference: at most this many times the past clean median
#define AM_REF_EMA 0.5f             // ... which follows the clean medians with this old weight
#define AM_REF_BAD_BLKS 3           // ... and is reset after this many blocks in a row with few unhit symbols

// y limited to +-lim (the outer level + 1). NaN and +-Inf give NaN, so the bit falls back to the hard
// bit (+-1) - an infinite sample must not get the outer level's full confidence. (fminf / fmaxf would
// turn a NaN into a number.)
static inline float am_clamp(float y, float lim)
{
    if (!isfinite(y))
        return NAN;
    if (y > lim)
        y = lim;
    else if (y < -lim)
        y = -lim;
    return y;
}

static inline int8_t am_soft_bit(float d, float var, float k, int hard_bit)
{
    float x = k * (d / var);
    long q = 0;
    if (!isnan(x))
        q = lroundf(fmaxf(fminf(x, AM_SOFT_MAX), -AM_SOFT_MAX));
    if (q == 0)
        q = hard_bit ? 1 : -1;
    return (int8_t)q;
}

// one axis, d per bit (+ = bit 1)
static inline void am_axis_qam16(float y, float d[2])
{
    d[0] = (y < -1) ? 4*y + 2 : (y > 1) ? 4*y - 2 : 2*y;
    d[1] = 2 * (1 - fabsf(y));
}

static inline void am_axis_qam64(float y, float d[3])
{
    const float a = fabsf(y), s = (y >= 0) ? 1 : -1;
    d[0] = s * ((a <= 1) ? 2*a : (a <= 2) ? 4*a - 2 : (a <= 3) ? 6*a - 6 : 8*a - 12);
    d[1] = (a <= 1) ? 6 - 4*a : (a <= 3) ? 4 - 2*a : 10 - 4*a;
    d[2] = 2 * (1 - fabsf(a - 2));
}

// the soft bits of one symbol; writes 2 (QPSK), 4 (16-QAM) or 6 (64-QAM) values
static void am_soft_qpsk(complex float y, float var, float k, int8_t *out)
{
    const uint8_t h = qpsk(y);
    out[0] = am_soft_bit(2 * am_clamp(crealf(y), 1.5f), var, k, h & 1);
    out[1] = am_soft_bit(2 * am_clamp(cimagf(y), 1.5f), var, k, (h >> 1) & 1);
}

static void am_soft_qam16(complex float y, float var, float k, int8_t *out)
{
    const uint8_t h = qam16(y);
    float d[4];
    am_axis_qam16(am_clamp(crealf(y), 2.5f), d);
    am_axis_qam16(am_clamp(cimagf(y), 2.5f), d + 2);
    for (int p = 0; p < 4; p++)
        out[p] = am_soft_bit(d[p], var, k, (h >> p) & 1);
}

static void am_soft_qam64(complex float y, float var, float k, int8_t *out)
{
    const uint8_t h = qam64(y);
    float d[6];
    am_axis_qam64(am_clamp(crealf(y), 4.5f), d);
    am_axis_qam64(am_clamp(cimagf(y), 4.5f), d + 3);
    for (int p = 0; p < 6; p++)
        out[p] = am_soft_bit(d[p], var, k, (h >> p) & 1);
}

// nearest constellation level on one axis (levels +-0.5 ... +-maxv)
static inline float am_nearest(float v, float maxv)
{
    float r = floorf(v) + 0.5f;
    if (r > maxv)           // if / else: NaN stays NaN; +-Inf goes to +-maxv, so its error stays +Inf
        r = maxv;
    else if (r < -maxv)
        r = -maxv;
    return r;
}

// |y - nearest point|^2 of one symbol
static inline float am_dd_err(float complex y, float maxv)
{
    const float dr = crealf(y) - am_nearest(crealf(y), maxv);
    const float di = cimagf(y) - am_nearest(cimagf(y), maxv);
    return dr*dr + di*di;
}

// decision-directed noise variance of one carrier over the block, skipping two symbols and, with
// a weight table, the symbols hit by an impulse (weight > 1); *n_used = the symbols it is made of
static float am_dd_var(const float complex *y, float maxv, int skip1, int skip2, const float *weight, int *n_used)
{
    float e = 0;
    int used = 0;
    for (int n = 0; n < BLKSZ; n++)
    {
        if (n == skip1 || n == skip2 || (weight && weight[n] > 1))
            continue;
        e += am_dd_err(y[n], maxv);
        used++;
    }
    if (n_used)
        *n_used = used;
    return used ? e / used : NAN;
}

// smooths the new estimate into *state (negative = none yet) and returns the variance to use
static float am_var_update(float *state, float v_now, float w, float floor)
{
    float v;
    if (isinf(v_now))
        v = AM_VAR_BAD;                             // a blown-up carrier (err overflowed): ~+-1 this block, nothing stored
    else if (isnan(v_now))
        v = (*state >= 0) ? *state : AM_VAR_BAD;    // NaN samples (already +-1): keep the old estimate, store nothing
    else
    {
        v = (*state >= 0) ? w * *state + (1 - w) * v_now : v_now;
        *state = v;
    }
    return (v < floor) ? floor : v;
}

// the variance of one carrier in this block: the unhit symbols' estimate, smoothed into *state;
// after an impulse over most of the block (fewer than AM_MIN_USED unhit symbols) the stored
// estimate is used and kept as it is (none yet: all the block's data symbols, not stored)
static float am_block_var(float *state, const float complex *y, float maxv, int skip1, int skip2,
                          const float *weight, float w, float floor)
{
    int used;
    const float v_now = am_dd_var(y, maxv, skip1, skip2, weight, &used);
    if (used >= AM_MIN_USED)
        return am_var_update(state, v_now, w, floor);
    float v = (*state >= 0) ? *state : am_dd_var(y, maxv, skip1, skip2, NULL, NULL);
    if (!isfinite(v))
        v = AM_VAR_BAD;
    return (v < floor) ? floor : v;
}

// median of n values (sorts them); a NaN counts as larger than any number
static float am_median(float *v, int n)
{
    for (int i = 0; i < n; i++)
        if (isnan(v[i]))
            v[i] = INFINITY;
    for (int i = 1; i < n; i++)
    {
        const float x = v[i];
        int j = i - 1;
        while (j >= 0 && v[j] > x)
        {
            v[j + 1] = v[j];
            j--;
        }
        v[j + 1] = x;
    }
    return (n % 2) ? v[n / 2] : 0.5f * (v[n / 2 - 1] + v[n / 2]);
}

// impulse weights of the block's symbols: weight[n] = r[n] for a hit symbol, else 1. e[n] = the
// median error of symbol n over the 50 primary carriers (bins pl0 - col and pu0 + col), each
// carrier's two training symbols left out; r[n] = e[n] / the reference (see the top: the block's
// median of e[n], at most AM_REF_C times st->am_e_med, the clean median of the past blocks).
// The primary carriers only: S and T carry the analog audio (and nothing on some stations).
static void am_impulse_weights(sync_t *st, int pl0, int pu0, float *weight)
{
    float e[BLKSZ];
    for (int n = 0; n < BLKSZ; n++)
    {
        float v[2 * PARTITION_WIDTH_AM];
        int cnt = 0;
        for (int col = 0; col < PARTITION_WIDTH_AM; col++)
        {
            if (n == (5 + 11*col) % 32 || n == (21 + 11*col) % 32)
                continue;
            v[cnt++] = am_dd_err(st->buffer[pl0 - col][n], 3.5f);
            v[cnt++] = am_dd_err(st->buffer[pu0 + col][n], 3.5f);
        }
        e[n] = am_median(v, cnt);
    }
    float sorted[BLKSZ];
    memcpy(sorted, e, sizeof(sorted));
    const float e_blk = am_median(sorted, BLKSZ);       // NaN counted as +inf: e_blk is a number or +inf
    float e_ref = e_blk;
    if (st->am_e_med >= 0)
        e_ref = fminf(e_blk, AM_REF_C * st->am_e_med);
    const float e_med = fmaxf(e_ref, 0.5f * AM_FLOOR_QAM64);
    int unhit = 0;
    for (int n = 0; n < BLKSZ; n++)
    {
        const float r = e[n] / e_med;
        // e[n] = +inf (every carrier NaN): r = +inf, a hit, and its soft bits fall back to the hard bit;
        // e[n] = e_med = +inf: r = NaN, not a hit (the test is false for NaN), weight 1
        weight[n] = (r > AM_HIT_RATIO) ? r : 1;
        unhit += (weight[n] == 1);
    }

    // the clean median of the past blocks; only ever a finite number (or -1: none yet)
    if (st->am_e_med < 0)
    {
        if (isfinite(e_blk))
            st->am_e_med = e_blk;
    }
    else if (unhit >= AM_MIN_USED)
    {
        float v[BLKSZ];
        int k = 0;
        for (int n = 0; n < BLKSZ; n++)
            if (weight[n] == 1)
                v[k++] = e[n];
        const float e_clean = am_median(v, k);
        if (isfinite(e_clean))
        {
            st->am_e_med = AM_REF_EMA * st->am_e_med + (1 - AM_REF_EMA) * e_clean;
            st->am_e_bad_blks = 0;
        }
    }
    else if (++st->am_e_bad_blks >= AM_REF_BAD_BLKS)
    {
        if (isfinite(e_blk))
            st->am_e_med = e_blk;
        st->am_e_bad_blks = 0;
    }
}

static void am_tc_reset(sync_t *st);    // HiDef Radio patch (2026-12-19), below

static void am_var_reset(sync_t *st)
{
    for (int col = 0; col < PARTITION_WIDTH_AM; col++)
    {
        st->am_var_pl[col] = -1;
        st->am_var_pu[col] = -1;
        st->am_var_s[col] = -1;
        st->am_var_t[col] = -1;
    }
    st->am_var_pids[0] = -1;
    st->am_var_pids[1] = -1;
    st->am_e_med = -1;
    st->am_e_bad_blks = 0;
    am_tc_reset(st);                // HiDef Radio patch (2026-12-19): (a2) restarts with the noise estimate
}

// one group of 25 carriers (bins bin0, bin0 + dir, ...): variance per carrier, then soft bits
// at out[(n * PARTITION_WIDTH_AM + col) * AM_SOFT_BITS + p]; the unused p are 0
static void am_soft_group(sync_t *st, int8_t *out, float *var_state, int bin0, int dir, int qam,
                          float w, float floor, float k, const float *weight)
{
    const float maxv = (qam == 64) ? 3.5f : (qam == 16) ? 1.5f : 0.5f;
    for (int col = 0; col < PARTITION_WIDTH_AM; col++)
    {
        const float complex *y = st->buffer[bin0 + dir * col];
        const int train1 = (5 + 11*col) % 32;
        const int train2 = (21 + 11*col) % 32;
        // a hit training symbol spoils this carrier's equalizer for the whole block: about +-1, estimate kept
        const float var = (weight[train1] > 1 || weight[train2] > 1) ? AM_VAR_BAD
                        : am_block_var(&var_state[col], y, maxv, train1, train2, weight, w, floor);

        for (int n = 0; n < BLKSZ; n++)
        {
            int8_t *o = out + (n * PARTITION_WIDTH_AM + col) * AM_SOFT_BITS;
            memset(o, 0, AM_SOFT_BITS);
            const float var_n = var * weight[n];
            if (qam == 64)
                am_soft_qam64(y[n], var_n, k, o);
            else if (qam == 16)
                am_soft_qam16(y[n], var_n, k, o);
            else
                am_soft_qpsk(y[n], var_n, k, o);
        }
    }
}
// ---- end of the HiDef Radio patch helpers (2026-12-17) --------------------------------------

// ---- HiDef Radio patch (2026-12-19): AM HD, steps (a2) and (b) ------------------------------
// Offline prototypes and measurements: the app's private notes (P3 soft decisions, Addenda 5 and 6).
// Two switches, read once from the environment (for A/B checks with the command-line decoder);
// both on unless set to 0: HIDEF_AM_A2, HIDEF_AM_B.
//
// (a2) MA1 with P3 on the air (RDBI 0) only: the analog audio's leak into the digital carriers.
//   Option B: the analog carrier's own window leak, Y[C+-k] -= Y[C] * c[k] on every AM FFT, c[k] =
//     the window's transform at bin k over bin 0 (the 14-sample overlap-added taper at 121..134).
//   The T canceller (T = bins 2..26): C = Y(+k) - (-conj Y(-k)) (the digital part cancels, the
//     audio stays) is saved before the fold, D = the fold. Per frame, from the raw D and C before
//     the equalizer, symbols hit by an impulse left out: when P_C >= AM_TC_GATE * P_D, the sums are
//     normalized by the frame's P_D and added with decay AM_TC_DECAY; alpha = num / (den +
//     AM_TC_RIDGE), |alpha| <= AM_TC_MAX, smoothed [0.25 0.5 0.25] across the carriers. The next
//     frame's blocks get D -= alpha * C on every symbol (causal). Reset with the noise variance.
// (b) MA1: one channel estimate per frame from the 16 training symbols of each carrier, instead of
//   each block's own 2. Each block's raw folded symbols are kept; at the frame's last block:
//   - H_b of every block, turned to block 7's timing by the timing steps recorded in sync_adjust
//     (rotate by exp(-j * d_b * k * 2pi/256), d_b = the steps before blocks b+1 .. 7);
//   - PL and PU: the common phase of each block taken out;
//   - per carrier, the mean of the blocks, a block left out if |H_b| > 2.5x or < 0.4x the median
//     (and a block whose training symbol an impulse hit; T: weights 1 / (noise / |H|^2 + 0.005));
//   - 5-tap smoothing across the carriers (phase slope taken out first; a tap more than 2x the
//     local median magnitude skipped); T only when (a2) is on (else the carrier leak, alternating
//     from bin to bin, would be smeared into the estimate);
//   - a blend toward each block's own H_b when the channel moves: w = 1 - 1/r, r = the median over
//     the carriers of the blocks' spread over the pilots' noise, 0 below AM_FH_DZ; a left-out block
//     never leans toward its own H_b;
//   - a group fade (more than half the carriers of a block below 0.4x) keeps the block's own H_b;
//   - a carrier with fewer than 2 blocks kept, or a frame not stored whole: the block's own H_b.
//   Then the 8 blocks are equalized again and their soft bits made in block order (the noise state
//   steps through the blocks exactly as before), all at the last block; decode_process_p1_p3_am
//   still runs once per block (the interleaver reads the frame at its last block).
#define AM_TC_GATE 16.0
#define AM_TC_DECAY 0.875
#define AM_TC_RIDGE 480.0
#define AM_TC_MAX 0.25
#define AM_FH_REJ_HI 2.5f
#define AM_FH_REJ_LO 0.4f
#define AM_FH_DZ 1.5f
#define AM_FH_TW_FLOOR 0.005f

static int hidef_am_a2 = -1, hidef_am_b = -1;
static float complex hidef_optb_c[MAX_INDEX_AM + 1];

static void hidef_am_init(void)
{
    if (hidef_am_a2 < 0)
    {
        const char *e = getenv("HIDEF_AM_A2");
        hidef_am_a2 = e ? (atoi(e) != 0) : 1;
        e = getenv("HIDEF_AM_B");
        hidef_am_b = e ? (atoi(e) != 0) : 1;
    }
    // option B's table, from the exact window
    double w[FFT_AM];
    for (int n = 0; n < FFT_AM; n++)
        w[n] = 1;
    for (int j = 0; j < CP_AM; j++)
        w[(j + (FFT_AM - CP_AM) / 2) % FFT_AM] = sin(M_PI / 2 * j / CP_AM) + cos(M_PI / 2 * j / CP_AM);
    double b0 = 0;
    for (int n = 0; n < FFT_AM; n++)
        b0 += w[n];
    for (int k = 1; k <= MAX_INDEX_AM; k++)
    {
        double re = 0, im = 0;
        for (int n = 0; n < FFT_AM; n++)
        {
            re += w[n] * cos(-2 * M_PI * k * n / FFT_AM);
            im += w[n] * sin(-2 * M_PI * k * n / FFT_AM);
        }
        hidef_optb_c[k] = CMPLXF((float)(re / b0), (float)(im / b0));
    }
    hidef_optb_c[0] = 0;
}

// (a2) is on for this station: switch on, MA1, and the station says P3 is on the air
static int am_a2_active(const sync_t *st)
{
    return hidef_am_a2 > 0 && st->psmi != SERVICE_MODE_MA3 && st->rdbi == 0;
}

void sync_am_option_b(sync_t *st, float complex *fftout)
{
    if (!am_a2_active(st))
        return;
    const float complex y0 = fftout[CENTER_AM];
    for (int k = 1; k <= MAX_INDEX_AM; k++)
    {
        fftout[CENTER_AM + k] -= y0 * hidef_optb_c[k];
        fftout[CENTER_AM - k] -= y0 * conjf(hidef_optb_c[k]);
    }
}

static void am_tc_reset(sync_t *st)
{
    memset(st->am_tc_dc, 0, sizeof(st->am_tc_dc));
    memset(st->am_tc_c2, 0, sizeof(st->am_tc_c2));
    memset(st->am_tc_d2, 0, sizeof(st->am_tc_d2));
    memset(st->am_tc_num, 0, sizeof(st->am_tc_num));
    memset(st->am_tc_den, 0, sizeof(st->am_tc_den));
    memset(st->am_tc_alpha, 0, sizeof(st->am_tc_alpha));
    st->am_tc_used = 0;
    st->am_tc_saved = 0;
}

// before the fold (the lower half already -conj): C of the T carriers
static void am_tc_save(sync_t *st)
{
    st->am_tc_saved = am_a2_active(st);
    if (!st->am_tc_saved)
        return;
    for (int col = 0; col < PARTITION_WIDTH_AM; col++)
    {
        const int k = INNER_PARTITION_START_AM + col;
        for (int n = 0; n < BLKSZ; n++)
            st->am_tc_c[col][n] = st->buffer[CENTER_AM + k][n] - st->buffer[CENTER_AM - k][n];
    }
}

// the frame's update of alpha (at its last block)
static void am_tc_update(sync_t *st)
{
    double complex raw[PARTITION_WIDTH_AM];
    const int used = st->am_tc_used;
    for (int col = 0; col < PARTITION_WIDTH_AM; col++)
    {
        const double complex dc = st->am_tc_dc[col];
        const double c2 = st->am_tc_c2[col], d2 = st->am_tc_d2[col];
        if (used > 0 && isfinite(creal(dc)) && isfinite(cimag(dc)) && isfinite(c2) && isfinite(d2))
        {
            const double pc = c2 / used, pd = d2 / used;
            if (pd > 0 && pc >= AM_TC_GATE * pd)
            {
                st->am_tc_num[col] = AM_TC_DECAY * st->am_tc_num[col] + dc / pd;
                st->am_tc_den[col] = AM_TC_DECAY * st->am_tc_den[col] + c2 / pd;
            }
        }
        raw[col] = st->am_tc_num[col] / (st->am_tc_den[col] + AM_TC_RIDGE);
        const double m = cabs(raw[col]);
        if (m > AM_TC_MAX)
            raw[col] *= AM_TC_MAX / m;
        st->am_tc_dc[col] = 0;
        st->am_tc_c2[col] = 0;
        st->am_tc_d2[col] = 0;
    }
    st->am_tc_used = 0;
    for (int col = 0; col < PARTITION_WIDTH_AM; col++)
    {
        double complex s = 0.5 * raw[col];
        double w = 0.5;
        if (col > 0) { s += 0.25 * raw[col - 1]; w += 0.25; }
        if (col < PARTITION_WIDTH_AM - 1) { s += 0.25 * raw[col + 1]; w += 0.25; }
        st->am_tc_alpha[col] = (float complex)(s / w);
    }
}

// fine sync, MA1, after the fold, before the T carriers are equalized: sums, then D -= alpha * C
static void am_tc_apply(sync_t *st, const float *weight)
{
    int used = 0;
    for (int n = 0; n < BLKSZ; n++)
        used += !(weight[n] > 1);
    for (int col = 0; col < PARTITION_WIDTH_AM; col++)
    {
        float complex *D = st->buffer[CENTER_AM + INNER_PARTITION_START_AM + col];
        const float complex *C = st->am_tc_c[col];
        double complex dc = 0;
        double c2 = 0, d2 = 0;
        for (int n = 0; n < BLKSZ; n++)
        {
            if (weight[n] > 1)
                continue;
            dc += D[n] * conjf(C[n]);
            c2 += crealf(C[n] * conjf(C[n]));
            d2 += crealf(D[n] * conjf(D[n]));
        }
        st->am_tc_dc[col] += dc;
        st->am_tc_c2[col] += c2;
        st->am_tc_d2[col] += d2;
        const float complex al = st->am_tc_alpha[col];
        if (al != 0)
            for (int n = 0; n < BLKSZ; n++)
                D[n] -= al * C[n];
    }
    st->am_tc_used += used;
    if (st->bc == 7)
        am_tc_update(st);
}

static inline int am_cfinite(float complex z) { return isfinite(crealf(z)) && isfinite(cimagf(z)); }
static inline float am_norm(float complex z) { return crealf(z) * crealf(z) + cimagf(z) * cimagf(z); }

// (b) 5-tap smoothing of one group's 25-carrier estimate, in place, on the valid carriers only
static void am_fh_smooth(float complex *H, const unsigned char *valid)
{
    static const float TAP[5] = {0.15f, 0.20f, 0.30f, 0.20f, 0.15f};
    const int W = PARTITION_WIDTH_AM;
    float complex acc = 0;
    for (int c = 1; c < W; c++)
        if (valid[c] && valid[c - 1])
            acc += H[c] * conjf(H[c - 1]);
    const float th = cargf(acc);
    float complex D[PARTITION_WIDTH_AM], O[PARTITION_WIDTH_AM];
    float mag[PARTITION_WIDTH_AM], med3[PARTITION_WIDTH_AM];
    for (int c = 0; c < W; c++)
    {
        D[c] = valid[c] ? H[c] * cexpf(-I * th * c) : 0;
        mag[c] = cabsf(D[c]);
    }
    for (int c = 0; c < W; c++)
    {
        float v[3];
        int n = 0;
        for (int i = c - 1; i <= c + 1; i++)
            if (i >= 0 && i < W && valid[i])
                v[n++] = mag[i];
        med3[c] = n ? am_median(v, n) : 0;
    }
    for (int c = 0; c < W; c++)
    {
        if (!valid[c])
            continue;
        float complex s = 0;
        float ws = 0;
        for (int i = -2; i <= 2; i++)
        {
            const int j = c + i;
            if (j < 0 || j >= W || !valid[j])
                continue;
            if (i != 0 && mag[j] > 2 * med3[j])          // jammer gate
                continue;
            s += TAP[i + 2] * D[j];
            ws += TAP[i + 2];
        }
        O[c] = s / ws;
    }
    for (int c = 0; c < W; c++)
        if (valid[c])
            H[c] = O[c] * cexpf(I * th * c);
}

// (b) one group's multipliers for the frame's 8 blocks, into st->am_fh_meff[b][g][...] (only carriers
// that get a frame estimate are written: the caller fills in the blocks' own multipliers first)
static void am_fh_group(sync_t *st, int g, int k0, float complex xtr, int cp_on, int fs_on, int tw_on, const int *d)
{
    const int W = PARTITION_WIDTH_AM;
    float complex Hb[8][PARTITION_WIDTH_AM], Dt[8][PARTITION_WIDTH_AM], rot[8][PARTITION_WIDTH_AM], cp[8];
    unsigned char ok[8][PARTITION_WIDTH_AM], keep[8][PARTITION_WIDTH_AM];

    for (int b = 0; b < 8; b++)
        for (int c = 0; c < W; c++)
        {
            const int t1 = (5 + 11*c) % 32, t2 = (21 + 11*c) % 32;
            const float complex y1 = st->am_fh_raw[b][g][c][t1], y2 = st->am_fh_raw[b][g][c][t2];
            const float ang = -(float)d[b] * (k0 + c) * 2 * (float)M_PI / FFT_AM;
            rot[b][c] = CMPLXF(cosf(ang), sinf(ang));
            Hb[b][c] = (y1 + y2) / (2 * xtr) * rot[b][c];       // in block 7's timing
            Dt[b][c] = (y1 - y2) / (2 * xtr);
            ok[b][c] = am_cfinite(Hb[b][c]) && am_cfinite(Dt[b][c])
                    && !(st->am_fh_weight[b][t1] > 1 || st->am_fh_weight[b][t2] > 1);   // a hit training symbol
        }

    // the common phase of each block
    float complex Hm[PARTITION_WIDTH_AM];
    for (int pass = 0; pass < 2; pass++)
    {
        for (int c = 0; c < W; c++)
        {
            float complex s = 0;
            int n = 0;
            for (int b = 0; b < 8; b++)
                if (ok[b][c]) { s += Hb[b][c]; n++; }
            Hm[c] = n ? s / n : 0;
        }
        if (pass == 1)
            break;
        for (int b = 0; b < 8; b++)
        {
            cp[b] = 1;
            if (!cp_on)
                continue;
            float complex a = 0;
            for (int c = 0; c < W; c++)
                if (ok[b][c])
                    a += Hb[b][c] * conjf(Hm[c]);
            const float m = cabsf(a);
            if (m > 0 && isfinite(m))
            {
                cp[b] = a / m;
                for (int c = 0; c < W; c++)
                    Hb[b][c] *= conjf(cp[b]);
            }
        }
    }

    // T: block weights from the pilots' noise
    float wblk[8];
    for (int b = 0; b < 8; b++)
    {
        wblk[b] = 1;
        if (!tw_on)
            continue;
        float s = 0;
        int n = 0;
        for (int c = 0; c < W; c++)
            if (ok[b][c]) { s += am_norm(Dt[b][c]) / (am_norm(Hm[c]) + 1e-30f); n++; }
        if (n)
            wblk[b] = 1 / (s / n + AM_FH_TW_FLOOR);
        if (!isfinite(wblk[b]))
            wblk[b] = 0;
    }

    // per carrier: the mean of the kept blocks; the blocks far below the median counted (group fade)
    float complex Hf[PARTITION_WIDTH_AM];
    int nok[PARTITION_WIDTH_AM], nlo[8] = {0};
    unsigned char valid[PARTITION_WIDTH_AM];
    for (int c = 0; c < W; c++)
    {
        float mg[8], mt[8];
        int n = 0;
        for (int b = 0; b < 8; b++)
        {
            mg[b] = cabsf(Hb[b][c]);
            if (ok[b][c])
                mt[n++] = mg[b];
        }
        const float med = n ? am_median(mt, n) : 0;
        float complex s = 0;
        float ws = 0;
        nok[c] = 0;
        for (int b = 0; b < 8; b++)
        {
            keep[b][c] = 0;
            if (!ok[b][c])
                continue;
            if (mg[b] < AM_FH_REJ_LO * med)
                nlo[b]++;
            if (mg[b] > AM_FH_REJ_HI * med || mg[b] < AM_FH_REJ_LO * med)
                continue;
            keep[b][c] = 1;
            s += wblk[b] * Hb[b][c];
            ws += wblk[b];
            nok[c]++;
        }
        Hf[c] = ws > 0 ? s / ws : 0;
        valid[c] = nok[c] >= 2 && am_cfinite(Hf[c]) && am_norm(Hf[c]) > 0;
    }

    // the blend: the blocks' spread over the pilots' noise, kept blocks only
    float ratio[PARTITION_WIDTH_AM];
    int nr = 0;
    for (int c = 0; c < W; c++)
    {
        if (!valid[c])
            continue;
        float complex mk = 0;
        for (int b = 0; b < 8; b++)
            if (keep[b][c])
                mk += Hb[b][c];
        mk /= nok[c];
        float vm = 0, vp = 0;
        for (int b = 0; b < 8; b++)
            if (keep[b][c]) { vm += am_norm(Hb[b][c] - mk); vp += am_norm(Dt[b][c]); }
        vm /= nok[c] - 1;
        vp /= nok[c];
        ratio[nr++] = vm / (vp + 1e-30f);
    }
    const float r = nr ? am_median(ratio, nr) : 0;
    const float w = (r < AM_FH_DZ || !isfinite(r)) ? 0 : 1 - 1 / r;

    if (fs_on)
        am_fh_smooth(Hf, valid);

    for (int b = 0; b < 8; b++)
    {
        if (nlo[b] > W / 2)             // a group fade: the block keeps its own H_b
            continue;
        for (int c = 0; c < W; c++)
        {
            if (!valid[c])
                continue;
            float complex He = keep[b][c] ? w * Hb[b][c] + (1 - w) * Hf[c] : Hf[c];
            He *= cp[b] * conjf(rot[b][c]);                     // back to block b's phase and timing
            const float complex m = conjf(He) / (am_norm(He) * (1 + 1e-6f) + 1e-30f);
            if (am_cfinite(m))
                st->am_fh_meff[b][g][c] = m;
        }
    }
}

static int am_fh_bin(int g, int col, int pidx, int sidx, int tidx)
{
    return g == 0 ? CENTER_AM - pidx - col : g == 1 ? CENTER_AM + pidx + col
         : g == 2 ? CENTER_AM + sidx + col : CENTER_AM + tidx + col;
}

// (b) before the S and T carriers are equalized: keep a group's raw symbols and multipliers
static void am_fh_store(sync_t *st, int g, int bin0, int dir, const float complex *mult)
{
    const int b = (int)st->bc;
    for (int col = 0; col < PARTITION_WIDTH_AM; col++)
    {
        memcpy(st->am_fh_raw[b][g][col], st->buffer[bin0 + dir * col], sizeof(st->am_fh_raw[b][g][col]));
        st->am_fh_mult[b][g][col] = mult[col];
    }
}

// the soft bits of the block in st->buffer (already equalized), as step (a) makes them
static void am_soft_block(sync_t *st, int is_ma3, int primary_index, int secondary_index, int tertiary_index,
                          const float *weight)
{
    am_soft_group(st, st->am_soft_pl, st->am_var_pl, CENTER_AM - primary_index, -1, 64, AM_EMA, AM_FLOOR_QAM64, AM_K_QAM64, weight);
    am_soft_group(st, st->am_soft_pu, st->am_var_pu, CENTER_AM + primary_index, +1, 64, AM_EMA, AM_FLOOR_QAM64, AM_K_QAM64, weight);
    if (!is_ma3)
    {
        am_soft_group(st, st->am_soft_s, st->am_var_s, CENTER_AM + secondary_index, +1, 16, AM_EMA, AM_FLOOR_QAM16, AM_K_P3, weight);
        am_soft_group(st, st->am_soft_t, st->am_var_t, CENTER_AM + tertiary_index, +1, 4, 0, AM_FLOOR_QPSK, AM_K_P3, weight);
    }
    else    // MA3 is all digital (no analog audio under T): T smoothed like the others
    {
        am_soft_group(st, st->am_soft_s, st->am_var_s, CENTER_AM + secondary_index, +1, 64, AM_EMA, AM_FLOOR_QAM64, AM_K_QAM64, weight);
        am_soft_group(st, st->am_soft_t, st->am_var_t, CENTER_AM - tertiary_index, -1, 64, AM_EMA, AM_FLOOR_QAM64, AM_K_QAM64, weight);
    }
}

// (b) at the frame's last block (MA1): the frame estimate, then every stored block equalized again
// and its soft bits stored for the decoder, in block order
static void am_fh_frame(sync_t *st, int pidx, int sidx, int tidx)
{
    static const float complex XTR[4] = {CMPLXF(2.5f, -2.5f), CMPLXF(2.5f, -2.5f), CMPLXF(1.5f, -0.5f), CMPLXF(-0.5f, 0.5f)};
    const int k0[4] = {pidx, pidx, sidx, tidx};
    const int W = PARTITION_WIDTH_AM;
    int d[8];
    for (int b = 0; b < 8; b++)
    {
        d[b] = 0;
        for (int m = b + 1; m <= 7; m++)
            d[b] += st->am_fh_adj[m];
    }
    memcpy(st->am_fh_meff, st->am_fh_mult, sizeof(st->am_fh_meff));
    if (st->am_fh_mask == 0xff)
    {
        const int t_smooth = am_a2_active(st);
        for (int g = 0; g < 4; g++)
            am_fh_group(st, g, k0[g], XTR[g], g < 2, g < 3 || t_smooth, g == 3, d);
    }

    const unsigned int bc_save = st->bc;
    for (int b = 0; b < 8; b++)
    {
        if (!((st->am_fh_mask >> b) & 1))
            continue;
        for (int g = 0; g < 4; g++)
            for (int c = 0; c < W; c++)
            {
                float complex *y = st->buffer[am_fh_bin(g, c, pidx, sidx, tidx)];
                const float complex m = st->am_fh_meff[b][g][c];
                for (int n = 0; n < BLKSZ; n++)
                    y[n] = st->am_fh_raw[b][g][c][n] * m;
            }
        st->bc = (unsigned int)b;
        am_soft_block(st, 0, pidx, sidx, tidx, st->am_fh_weight[b]);
        decode_store_pl_pu_s_t(&st->input->decode, st->am_soft_pl, st->am_soft_pu, st->am_soft_s, st->am_soft_t, (unsigned int)b);
    }
    st->bc = bc_save;
    st->am_fh_mask = 0;
}

// (b) stored blocks of a frame that will not be finished in MA1 (a mode change): erased (0 = no
// information) rather than left with the last frame's bits
static void am_fh_discard(sync_t *st)
{
    memset(st->am_soft_pl, 0, sizeof(st->am_soft_pl));
    memset(st->am_soft_pu, 0, sizeof(st->am_soft_pu));
    memset(st->am_soft_s, 0, sizeof(st->am_soft_s));
    memset(st->am_soft_t, 0, sizeof(st->am_soft_t));
    for (int b = 0; b < 8; b++)
        if ((st->am_fh_mask >> b) & 1)
            decode_store_pl_pu_s_t(&st->input->decode, st->am_soft_pl, st->am_soft_pu, st->am_soft_s, st->am_soft_t, (unsigned int)b);
    st->am_fh_mask = 0;
}

// (b) the mode changed with MA1 blocks of this frame stored: decode them with their own 2-pilot H (the
// partial-frame fallback), as step (a) did, instead of erasing them. Called before the noise estimate
// restarts, so they keep their MA1 estimate. Any change counts, not only to MA3: MA3 never stores
// blocks, so stored blocks are always MA1. The current block's bins are kept aside meanwhile.
static void am_fh_flush(sync_t *st)
{
    const int pidx = OUTER_PARTITION_START_AM, sidx = MIDDLE_PARTITION_START_AM, tidx = INNER_PARTITION_START_AM;
    for (int g = 0; g < 4; g++)
        for (int c = 0; c < PARTITION_WIDTH_AM; c++)
            memcpy(st->am_fh_save[g][c], st->buffer[am_fh_bin(g, c, pidx, sidx, tidx)], sizeof(st->am_fh_save[g][c]));
    am_fh_frame(st, pidx, sidx, tidx);
    for (int g = 0; g < 4; g++)
        for (int c = 0; c < PARTITION_WIDTH_AM; c++)
            memcpy(st->buffer[am_fh_bin(g, c, pidx, sidx, tidx)], st->am_fh_save[g][c], sizeof(st->am_fh_save[g][c]));
}
// ---- end of the HiDef Radio patch (2026-12-19) ------------------------------------------------

static void adjust_ref(sync_t *st, unsigned int ref, int cfo)
{
    unsigned int n;
    float cfo_freq = 2 * M_PI * cfo * CP_FM / FFT_FM;

    // differentially-encoded sync & parity bits
    static const signed char sync[] = {
        -1, 1, -1, -1, -1, 1, 1, 0, 1, -1, 0, 0, 0, -1, -1, 0,
        0, 0, 0, 0, -1, 1, -1, 0, 0, 0, 0, 0, 0, 0, 0, -1
    };

    for (n = 0; n < BLKSZ; n++)
    {
        float error = cargf(st->buffer[ref][n] * st->buffer[ref][n] * cexpf(-I * 2 * st->costas_phase[ref])) * 0.5;

        st->phases[ref][n] = st->costas_phase[ref];
        st->buffer[ref][n] *= cexpf(-I * st->costas_phase[ref]);

        st->costas_freq[ref] += st->beta * error;
        if (st->costas_freq[ref] > 0.5) st->costas_freq[ref] = 0.5;
        if (st->costas_freq[ref] < -0.5) st->costas_freq[ref] = -0.5;
        st->costas_phase[ref] += st->costas_freq[ref] + cfo_freq + (st->alpha * error);
        if (st->costas_phase[ref] > M_PI) st->costas_phase[ref] -= 2 * M_PI;
        if (st->costas_phase[ref] < -M_PI) st->costas_phase[ref] += 2 * M_PI;
    }

    // compare to sync & parity bits
    float x = 0;
    for (n = 0; n < BLKSZ; n++)
        x += crealf(st->buffer[ref][n]) * sync[n];
    if (x < 0)
    {
        // adjust phase by pi to compensate
        for (n = 0; n < BLKSZ; n++)
        {
            st->phases[ref][n] += M_PI;
            st->buffer[ref][n] *= -1;
        }
        st->costas_phase[ref] += M_PI;
    }
}

// ---- HiDef Radio patch (2026-10-24): a faster HD search ---------------------------------------
// While nrsc5 has no sync, detect_cfo() below runs the Costas loop of adjust_ref() for 76
// candidate frequency offsets x 22 reference carriers x 32 symbols per block - 53,504 loop
// steps per 93 ms block, each with two cexpf() and one cargf(), plus one cexpf() per step in
// reset_ref(): about 1.7 million C-library sin/cos/atan calls a second. On a phone that made
// the SEARCH cost 3.5x the DECODING (129.6 against 36.1 ms of processor time per second of
// radio, Moto G Stylus 2024, build 14). Once in sync, adjust_ref() runs 22 times per block and
// costs nothing worth saving.
//
// So the search gets its own copy of the loop, adjust_ref_search(): the same arithmetic in the
// same order, but the sine / cosine come from an 8,192-entry table with linear interpolation
// (largest error 7e-8, the size of one float rounding step) and the arc tangent from a
// degree-15 polynomial (largest error 1.2e-7 rad, the same polynomial the app's FM
// demodulator uses). The rotated symbols go into a scratch array instead of st->buffer, so
// reset_ref() is not needed at all (the old code rotated the buffer and rotated it back,
// leaving a little rounding noise behind each time). The complex products are written out in
// real arithmetic, so the compiler does not call its NaN-safe __mulsc3 helper for each one.
// The Costas state (costas_freq / costas_phase) is updated exactly as before, so what the
// search leaves behind for the fine-sync loop is the same kind of state as before.
//
// What this changes: the search's decisions (which offset, which carrier spacing) come from
// thresholded bits, and the approximations are at float-rounding level, so they come out the
// same on every recording tried; the fine-sync path (adjust_ref itself) is untouched. The
// exact float values differ by ~1e-7, so the decoder is not bit-for-bit the same as v3.2.0
// during the first block after a sync - the test is "same SYNC / LOST SYNC times, same HD
// audio" on real recordings, in HiDef Radio's tools/harness.
#define HIDEF_SIN_N 8192                                  // table entries over one turn (32 KB)
static float hidef_sin_tab[HIDEF_SIN_N + 1];
static int hidef_sin_ready = 0;

static void hidef_sin_init(void)
{
    for (int i = 0; i <= HIDEF_SIN_N; i++)
        hidef_sin_tab[i] = (float)sin(2.0 * M_PI * i / HIDEF_SIN_N);
    hidef_sin_ready = 1;
}

// cos(ph) and sin(ph) by table + linear interpolation; ph may be any size (the search's
// Costas phase can grow to thousands of radians for the far-off candidates, as in v3.2.0).
static inline void hidef_cossin(float ph, float *c, float *s)
{
    double t = (double)ph * (HIDEF_SIN_N / (2.0 * M_PI));
    double f = floor(t);
    int i = (int)((long long)f & (HIDEF_SIN_N - 1));
    float r = (float)(t - f);
    int j = (i + HIDEF_SIN_N / 4) & (HIDEF_SIN_N - 1);
    *s = hidef_sin_tab[i] + (hidef_sin_tab[i + 1] - hidef_sin_tab[i]) * r;
    *c = hidef_sin_tab[j] + (hidef_sin_tab[j + 1] - hidef_sin_tab[j]) * r;
}

// atan2 by a polynomial (same coefficients as vec::atan2 in the app's vec4.hpp).
static inline float hidef_atan2(float y, float x)
{
    float ax = fabsf(x), ay = fabsf(y);
    float mn = ax < ay ? ax : ay, mx = ax < ay ? ay : ax;
    float t = mn / (mx > 1e-30f ? mx : 1e-30f);                 // 0..1
    float r = t * t;
    float p = -4.054363351e-03f;
    p = p * r + 2.186219394e-02f;
    p = p * r - 5.591116846e-02f;
    p = p * r + 9.642106295e-02f;
    p = p * r - 1.390859038e-01f;
    p = p * r + 1.994655728e-01f;
    p = p * r - 3.332985938e-01f;
    p = p * r + 9.999993443e-01f;
    float a = p * t;                                             // 0 .. pi/4
    if (ay > ax) a = 1.57079637f - a;
    if (x < 0) a = 3.14159274f - a;
    return y < 0 ? -a : a;
}

// The search's copy of adjust_ref(): same loop, table-driven, rotated symbols into out[].
static void adjust_ref_search(sync_t *st, unsigned int ref, int cfo, float complex *out)
{
    unsigned int n;
    float cfo_freq = 2 * M_PI * cfo * CP_FM / FFT_FM;

    // differentially-encoded sync & parity bits (same as in adjust_ref)
    static const signed char sync[] = {
        -1, 1, -1, -1, -1, 1, 1, 0, 1, -1, 0, 0, 0, -1, -1, 0,
        0, 0, 0, 0, -1, 1, -1, 0, 0, 0, 0, 0, 0, 0, 0, -1
    };

    float freq = st->costas_freq[ref], phase = st->costas_phase[ref];
    for (n = 0; n < BLKSZ; n++)
    {
        float c, s, re = crealf(st->buffer[ref][n]), im = cimagf(st->buffer[ref][n]);
        hidef_cossin(phase, &c, &s);
        float rre = re * c + im * s, rim = im * c - re * s;      // buffer * e^(-i phase)
        // error = carg(buffer^2 e^(-2i phase)) / 2 = carg((buffer e^(-i phase))^2) / 2
        float error = hidef_atan2(2.f * rre * rim, rre * rre - rim * rim) * 0.5f;

        out[n] = CMPLXF(rre, rim);

        freq += st->beta * error;
        if (freq > 0.5) freq = 0.5;
        if (freq < -0.5) freq = -0.5;
        phase += freq + cfo_freq + (st->alpha * error);
        if (phase > M_PI) phase -= 2 * M_PI;
        if (phase < -M_PI) phase += 2 * M_PI;
    }
    st->costas_freq[ref] = freq;

    // compare to sync & parity bits
    float x = 0;
    for (n = 0; n < BLKSZ; n++)
        x += crealf(out[n]) * sync[n];
    if (x < 0)
    {
        for (n = 0; n < BLKSZ; n++)
            out[n] = -out[n];
        phase += M_PI;
    }
    st->costas_phase[ref] = phase;
}
// ---- end of the HiDef Radio patch helpers ---------------------------------------------------

static void reset_ref(sync_t *st, unsigned int ref) __attribute__((unused));
static void reset_ref(sync_t *st, unsigned int ref)
{
    for (unsigned int n = 0; n < BLKSZ; n++)
        st->buffer[ref][n] *= cexpf(I * st->phases[ref][n]);
}

static void decode_dbpsk(const float complex *buf, unsigned char *data, int size)
{
    unsigned char prev = 0;

    for (int n = 0; n < size; n++)
    {
        unsigned char bit = crealf(buf[n]) <= 0 ? 0 : 1;
        data[n] = bit ^ prev;
        prev = bit;
    }
}

static int fuzzy_match(const signed char *needle, unsigned int needle_size, const unsigned char *data, int size)
{
    for (int n = 0; n < size; n++)
    {
        unsigned int i;
        for (i = 0; i < needle_size; i++)
        {
            // ignore don't care bits
            if (needle[i] < 0) continue;
            // test if bit is correct
            if (needle[i] != data[(n + i) % size])
                break;
        }
        if (i == needle_size)
            return n;
    }
    return -1;
}

static int decode_ref_fm(sync_t *st, unsigned int ref, unsigned int rsid, unsigned int *bc, unsigned int *psmi)
{
    signed char needle[] = {
        0, 1, 0, 0, 0, 1, 1, -1, 1, 0, rsid >> 1, (rsid >> 1) ^ (rsid & 1), -1, 0, 0, -1,
        -1, -1, -1, -1, 0, 1, 0, -1, -1, -1, -1, -1, -1, -1, -1, 0
    };
    unsigned char data[BLKSZ];

    for (int n = 0; n < BLKSZ; n++)
        if (needle[n] >= 0)
            if (needle[n] != (crealf(st->buffer[ref][n]) > 0))
                return -1;

    decode_dbpsk(st->buffer[ref], data, BLKSZ);
    *bc = (data[16] << 3) | (data[17] << 2) | (data[18] << 1) | data[19];
    *psmi = (data[25] << 5) | (data[26] << 4) | (data[27] << 3) | (data[28] << 2) | (data[29] << 1) | data[30];
    return 0;
}

// HiDef Radio patch (2026-10-24): takes the symbols as an array (the search hands it a
// scratch copy instead of st->buffer[ref]); the logic is unchanged.
static int find_ref_fm(const float complex *buf, unsigned int rsid)
{
    signed char needle[] = {
        0, 1, 0, 0, 0, 1, 1, -1, 1, 0, rsid >> 1, (rsid >> 1) ^ (rsid & 1), -1, 0, 0, -1,
        -1, -1, -1, -1, 0, 1, 0, -1, -1, -1, -1, -1, -1, -1, -1, 0
    };
    unsigned char data[BLKSZ];

    for (int n = 0; n < BLKSZ; n++)
        data[n] = crealf(buf[n]) <= 0 ? 0 : 1;

    int match = fuzzy_match(needle, sizeof(needle), data, BLKSZ);
    if (match >= 0)
        return match;

    for (int n = 0; n < BLKSZ; n++)
        data[n] ^= 1;

    return fuzzy_match(needle, sizeof(needle), data, BLKSZ);
}

static int find_block_am(sync_t *st, unsigned int ref)
{
    signed char needle[] = {
        0, 1, 1, 0, 0, 1, 0, -1, -1, 1, -1, -1, -1, -1, 0, -1, -1, -1, -1, -1, -1, 1, 1, -1, -1, -1, -1, -1, -1, -1, -1, -1
    };
    unsigned char data[BLKSZ];
    int bc;

    for (int n = 0; n < BLKSZ; n++)
    {
        data[n] = cimagf(st->buffer[ref][n]) <= 0 ? 0 : 1;
        if ((needle[n] >= 0) && (data[n] != needle[n])) return -1;
    }

    // parity checks
    if (data[7] ^ data[8]) return -1;
    if (data[10] ^ data[11] ^ data[12] ^ data[13]) return -1;
    if (data[15] ^ data[16] ^ data[17] ^ data[18] ^ data[19] ^ data[20]) return -1;
    if (data[23] ^ data[24] ^ data[25] ^ data[26] ^ data[27] ^ data[28] ^ data[29] ^ data[30] ^ data[31]) return -1;

    bc = (data[17] << 2) | (data[18] << 1) | data[19];
    if (bc == 0)
    {
        st->psmi = (data[26] << 4) | (data[27] << 3) | (data[28] << 2) | (data[29] << 1) | data[30];
        st->pli = data[7];
        st->hppi = data[11];
        st->aabi = data[12];
        st->rdbi = data[15];
    }
    return bc;
}

static int find_ref_am(sync_t *st, unsigned int ref)
{
    signed char needle[] = {
        0, 1, 1, 0, 0, 1, 0, -1, -1, 1, -1, -1, -1, -1, 0, -1, -1, -1, -1, -1, -1, 1, 1
    };
    unsigned char data[BLKSZ];

    for (int n = 0; n < BLKSZ; n++)
        data[n] = cimagf(st->buffer[ref][n]) <= 0 ? 0 : 1;

    return fuzzy_match(needle, sizeof(needle), data, BLKSZ);
}

static float calc_smag(sync_t *st, unsigned int ref)
{
    float sum = 0;
    // phase was already corrected, so imaginary component is zero
    for (int n = 0; n < BLKSZ; n++)
        sum += fabsf(crealf(st->buffer[ref][n]));
    return sum / BLKSZ;
}

static void adjust_data(sync_t *st, unsigned int lower, unsigned int upper)
{
    float smag0, smag19;
    smag0 = calc_smag(st, lower);
    smag19 = calc_smag(st, upper);

    for (int n = 0; n < BLKSZ; n++)
    {
        float complex upper_phase = cexpf(st->phases[upper][n] * I);
        float complex lower_phase = cexpf(st->phases[lower][n] * I);

        for (int k = 1; k < PARTITION_WIDTH_FM; k++)
        {
            // average phase difference
            float complex C = CMPLXF(PARTITION_WIDTH_FM, PARTITION_WIDTH_FM) / (k * smag19 * upper_phase + (PARTITION_WIDTH_FM - k) * smag0 * lower_phase);
            // adjust sample
            st->buffer[lower + k][n] *= C;
        }
    }
}

float phase_diff(float a, float b)
{
    float diff = a - b;
    while (diff > M_PI / 2) diff -= M_PI;
    while (diff < -M_PI / 2) diff += M_PI;
    return diff;
}

void detect_cfo(sync_t *st)
{
    for (int cfo = -2 * PARTITION_WIDTH_FM; cfo < 2 * PARTITION_WIDTH_FM; cfo++)
    {
        int offset;
        int best_offset = -1;
        unsigned int best_count = 0;
        unsigned int offset_count[BLKSZ];

        memset(offset_count, 0, BLKSZ * sizeof(unsigned int));

        // HiDef Radio patch (2026-10-24): the table-driven loop writes the rotated symbols
        // into `ref_syms` and leaves st->buffer alone, so no reset_ref() is needed. This loop
        // is nearly the whole cost of the HD search (see the note above adjust_ref_search).
        float complex ref_syms[BLKSZ];
        for (int i = 0; i <= PM_PARTITIONS; i++)
        {
            adjust_ref_search(st, cfo + LB_START + i * PARTITION_WIDTH_FM, cfo, ref_syms);
            offset = find_ref_fm(ref_syms, (MIDDLE_REF_SC-i) & 0x3);
            if (offset >= 0)
                offset_count[offset]++;

            adjust_ref_search(st, cfo + UB_END - i * PARTITION_WIDTH_FM, cfo, ref_syms);
            offset = find_ref_fm(ref_syms, (MIDDLE_REF_SC-i) & 0x3);
            if (offset >= 0)
                offset_count[offset]++;
        }

        for (offset = 0; offset < BLKSZ; offset++)
        {
            if (offset_count[offset] > best_count) {
                best_offset = offset;
                best_count = offset_count[offset];
            }
        }

        if (best_offset >= 0 && best_count >= 3)
        {
            // At least three offsets matched, so this is likely the correct CFO.
            acquire_keep_extra(&st->input->acq, ((BLKSZ - best_offset) % BLKSZ) * FFTCP_FM);
            acquire_cfo_adjust(&st->input->acq, cfo);

            // Wait until the buffers have cleared before measuring again.
            st->cfo_wait = 8;
            break;
        }
    }
}

void sync_process_fm(sync_t *st)
{
    int i, partitions_per_band;

    switch (compatibility_mode[st->psmi]) {
        case 2:
            partitions_per_band = 11;
            break;
        case 3:
            partitions_per_band = 12;
            break;
        case 5:
        case 6:
        case 11:
            partitions_per_band = 14;
            break;
        default:
            partitions_per_band = 10;
    }

    for (i = 0; i < partitions_per_band * PARTITION_WIDTH_FM + 1; i += PARTITION_WIDTH_FM)
    {
        adjust_ref(st, LB_START + i, 0);
        adjust_ref(st, UB_END - i, 0);
    }

    // check if we now have synchronization
    if (st->input->sync_state == SYNC_STATE_COARSE)
    {
        unsigned int good_refs = 0;
        unsigned int seen_bc[16] = {0};
        unsigned int seen_psmi[64] = {0};
        for (i = 0; i <= partitions_per_band; i++)
        {
            unsigned int bc, psmi;
            if (decode_ref_fm(st, LB_START + i * PARTITION_WIDTH_FM, (MIDDLE_REF_SC-i) & 0x3, &bc, &psmi) == 0)
            {
                good_refs++;
                seen_bc[bc]++;
                seen_psmi[psmi]++;
            }
            if (decode_ref_fm(st, UB_END - i * PARTITION_WIDTH_FM, (MIDDLE_REF_SC-i) & 0x3, &bc, &psmi) == 0)
            {
                good_refs++;
                seen_bc[bc]++;
                seen_psmi[psmi]++;
            }
        }

        if (good_refs >= 4)
        {
            int majority_bc = -1;
            for (unsigned int bc = 0; bc < 16; bc++)
                if (seen_bc[bc] > good_refs / 2)
                    majority_bc = bc;

            int majority_psmi = -1;
            for (unsigned int psmi = 0; psmi < 16; psmi++)
                if (seen_psmi[psmi] > good_refs / 2)
                    majority_psmi = psmi;

            if ((majority_bc >= 0) && (majority_psmi >= 0))
            {
                st->bc = majority_bc;
                st->psmi = majority_psmi;

                input_set_sync_state(st->input, SYNC_STATE_FINE);

                decode_reset(&st->input->decode);

                frame_reset(&st->input->frame);
            }
        }
        else if (st->cfo_wait == 0)
        {
            detect_cfo(st);
        }
        else
        {
            // Decrease wait counter.
            st->cfo_wait--;
        }
    }

    // if we are still synchronized
    if (st->input->sync_state == SYNC_STATE_FINE)
    {
        float samperr = 0, angle = 0;
        float sum_xy = 0, sum_x2 = 0;
        for (i = 0; i < partitions_per_band * PARTITION_WIDTH_FM; i += PARTITION_WIDTH_FM)
        {
            adjust_data(st, LB_START + i, LB_START + i + PARTITION_WIDTH_FM);
            adjust_data(st, UB_END - i - PARTITION_WIDTH_FM, UB_END - i);

            samperr += phase_diff(st->phases[LB_START + i][0], st->phases[LB_START + i + PARTITION_WIDTH_FM][0]);
            samperr += phase_diff(st->phases[UB_END - i - PARTITION_WIDTH_FM][0], st->phases[UB_END - i][0]);
        }
        samperr = samperr / (partitions_per_band * 2) * FFT_FM / PARTITION_WIDTH_FM / (2 * M_PI);

        for (i = 0; i < partitions_per_band * PARTITION_WIDTH_FM + 1; i += PARTITION_WIDTH_FM)
        {
            float x, y;

            x = LB_START + i - (FFT_FM / 2);
            y = st->costas_freq[LB_START + i];
            angle += y;
            sum_xy += x * y;
            sum_x2 += x * x;

            x = UB_END - i - (FFT_FM / 2);
            y = st->costas_freq[UB_END - i];
            angle += y;
            sum_xy += x * y;
            sum_x2 += x * x;
        }
        samperr -= (sum_xy / sum_x2) * FFT_FM / (2 * M_PI) * ACQUIRE_SYMBOLS;
        st->samperr = roundf(samperr);

        angle /= (partitions_per_band + 1) * 2;
        st->angle = angle;
        for (i = 0; i < partitions_per_band * PARTITION_WIDTH_FM + 1; i += PARTITION_WIDTH_FM)
        {
            st->costas_freq[LB_START + i] -= angle;
            st->costas_freq[UB_END - i] -= angle;
        }

        // Calculate modulation error
        float error_lb = 0, error_ub = 0;
        for (int n = 0; n < BLKSZ; n++)
        {
            float complex c, ideal;
            for (i = 0; i < partitions_per_band * PARTITION_WIDTH_FM; i += PARTITION_WIDTH_FM)
            {
                unsigned int j;
                for (j = 1; j < PARTITION_WIDTH_FM; j++)
                {
                    c = st->buffer[LB_START + i + j][n];
                    ideal = CMPLXF(crealf(c) >= 0 ? 1 : -1, cimagf(c) >= 0 ? 1 : -1);
                    error_lb += normf(ideal - c);

                    c = st->buffer[UB_END - i - PARTITION_WIDTH_FM + j][n];
                    ideal = CMPLXF(crealf(c) >= 0 ? 1 : -1, cimagf(c) >= 0 ? 1 : -1);
                    error_ub += normf(ideal - c);
                }
            }
        }

        st->error_lb += error_lb;
        st->error_ub += error_ub;

        // Display average MER for each sideband
        if (++st->mer_cnt == 16)
        {
            float signal = 2 * BLKSZ * (partitions_per_band * PARTITION_DATA_CARRIERS) * st->mer_cnt;
            float mer_db_lb = 10 * log10f(signal / st->error_lb);
            float mer_db_ub = 10 * log10f(signal / st->error_ub);

            // HiDef Radio patch (2026-10-24): report the sidebands by their true side of the
            // carrier. In FM, acquire.c conjugates the input (cq15_to_cf_conj), which mirrors
            // the spectrum: the bins this file calls "lb" (from LB_START) carry the sideband
            // ABOVE the carrier on air, and "ub" (up to UB_END) the one below. The names
            // inside the decoder stay as they are (they follow the mirrored spectrum the rest
            // of nrsc5 works in); only the reported values are swapped, so the MER event's
            // "lower" is the sideband below the carrier and "upper" the one above, as a
            // spectrum display shows them. Checked on a recording with the band +129..+199 kHz
            // deleted: before, "lower" collapsed; with this, "upper" does.
            // AM sends no MER event, so only FM is affected. The numbers themselves are the
            // same as before, bit for bit - only which field holds which.
            nrsc5_report_mer(st->input->radio, mer_db_ub, mer_db_lb);

            st->mer_cnt = 0;
            st->error_lb = 0;
            st->error_ub = 0;
        }

        // Soft demod based on MER for each sideband
        const float mer_lb = 2.0f * BLKSZ * (float)(partitions_per_band * PARTITION_DATA_CARRIERS) / error_lb;
        const float mer_ub = 2.0f * BLKSZ * (float)(partitions_per_band * PARTITION_DATA_CARRIERS) / error_ub;
        const float mult_lb = fmaxf(fminf(mer_lb * 10, 127), 1);
        const float mult_ub = fmaxf(fminf(mer_ub * 10, 127), 1);

        int8_t buffer_pm[PM_BLOCK_SIZE];
        int8_t buffer_px1[P3_FRAME_LEN_MP3_MP11];
        int8_t buffer_px2[P3_FRAME_LEN_MP3_MP11];
        int out_pm = 0, out_px1 = 0, out_px2 = 0;

        for (int n = 0; n < BLKSZ; n++)
        {
            float complex c;
            for (i = LB_START; i < LB_START + (PM_PARTITIONS * PARTITION_WIDTH_FM); i += PARTITION_WIDTH_FM)
            {
                unsigned int j;
                for (j = 1; j < PARTITION_WIDTH_FM; j++)
                {
                    c = st->buffer[i + j][n];
                    buffer_pm[out_pm++] = demod(crealf(c), mult_lb);
                    buffer_pm[out_pm++] = demod(cimagf(c), mult_lb);
                }
            }
            for (i = UB_END - (PM_PARTITIONS * PARTITION_WIDTH_FM); i < UB_END; i += PARTITION_WIDTH_FM)
            {
                unsigned int j;
                for (j = 1; j < PARTITION_WIDTH_FM; j++)
                {
                    c = st->buffer[i + j][n];
                    buffer_pm[out_pm++] = demod(crealf(c), mult_ub);
                    buffer_pm[out_pm++] = demod(cimagf(c), mult_ub);
                }
            }
            if (compatibility_mode[st->psmi] == 2) {
                unsigned int j;
                for (j = 1; j < PARTITION_WIDTH_FM; j++)
                {
                    c = st->buffer[LB_START + (PM_PARTITIONS * PARTITION_WIDTH_FM) + j][n];
                    buffer_px1[out_px1++] = demod(crealf(c), mult_lb);
                    buffer_px1[out_px1++] = demod(cimagf(c), mult_lb);
                }
                for (j = 1; j < PARTITION_WIDTH_FM; j++)
                {
                    c = st->buffer[UB_END - (PM_PARTITIONS + 1) * PARTITION_WIDTH_FM + j][n];
                    buffer_px1[out_px1++] = demod(crealf(c), mult_ub);
                    buffer_px1[out_px1++] = demod(cimagf(c), mult_ub);
                }
            }
            if ((compatibility_mode[st->psmi] == 3) || (compatibility_mode[st->psmi] == 11)) {
                for (i = LB_START + (PM_PARTITIONS * PARTITION_WIDTH_FM); i < LB_START + (PM_PARTITIONS + 2) * PARTITION_WIDTH_FM; i += PARTITION_WIDTH_FM)
                {
                    unsigned int j;
                    for (j = 1; j < PARTITION_WIDTH_FM; j++)
                    {
                        c = st->buffer[i + j][n];
                        buffer_px1[out_px1++] = demod(crealf(c), mult_lb);
                        buffer_px1[out_px1++] = demod(cimagf(c), mult_lb);
                    }
                }
                for (i = UB_END - (PM_PARTITIONS + 2) * PARTITION_WIDTH_FM; i < UB_END - (PM_PARTITIONS * PARTITION_WIDTH_FM); i += PARTITION_WIDTH_FM)
                {
                    unsigned int j;
                    for (j = 1; j < PARTITION_WIDTH_FM; j++)
                    {
                        c = st->buffer[i + j][n];
                        buffer_px1[out_px1++] = demod(crealf(c), mult_ub);
                        buffer_px1[out_px1++] = demod(cimagf(c), mult_ub);
                    }
                }
            }
            if (compatibility_mode[st->psmi] == 11) {
                for (i = LB_START + (PM_PARTITIONS + 2) * PARTITION_WIDTH_FM; i < LB_START + (PM_PARTITIONS + 4) * PARTITION_WIDTH_FM; i += PARTITION_WIDTH_FM)
                {
                    unsigned int j;
                    for (j = 1; j < PARTITION_WIDTH_FM; j++)
                    {
                        c = st->buffer[i + j][n];
                        buffer_px2[out_px2++] = demod(crealf(c), mult_lb);
                        buffer_px2[out_px2++] = demod(cimagf(c), mult_lb);
                    }
                }
                for (i = UB_END - (PM_PARTITIONS + 4) * PARTITION_WIDTH_FM; i < UB_END - (PM_PARTITIONS + 2) * PARTITION_WIDTH_FM; i += PARTITION_WIDTH_FM)
                {
                    unsigned int j;
                    for (j = 1; j < PARTITION_WIDTH_FM; j++)
                    {
                        c = st->buffer[i + j][n];
                        buffer_px2[out_px2++] = demod(crealf(c), mult_lb);
                        buffer_px2[out_px2++] = demod(cimagf(c), mult_lb);
                    }
                }
            }
        }

        decode_push_pm(&st->input->decode, buffer_pm, st->bc);
        if (out_px1 > 0)
        {
            decode_push_px1(&st->input->decode, buffer_px1, out_px1, st->bc);
        }
        if (out_px2 > 0)
        {
            decode_push_px2(&st->input->decode, buffer_px2, out_px2, st->bc);
        }

        st->bc = (st->bc + 1) % 16;
    }
}

// HiDef Radio patch (2026-12-11, the dev builds' P3 line): AM MER per carrier group. The
// equalized symbols sit on a grid of half-integers (training symbols at +-2.5 / +-1.5 / +-0.5, see
// the *_mult below): the error is the distance to the nearest point of the group's constellation,
// its power divided by the constellation's average power (64-QAM 10.5, 16-QAM 2.5, QPSK 0.5).
// Training symbols are left out. Only reads the buffer: the decoding is the same, bit for bit.
static float am_mer_nearest(float v, float maxv)
{
    float r = floorf(v) + 0.5f;
    if (r > maxv) r = maxv;
    if (r < -maxv) r = -maxv;
    return r;
}

static void am_mer_add(sync_t *st, int g, float complex c, float maxv, float pavg)
{
    float dr = crealf(c) - am_mer_nearest(crealf(c), maxv);
    float di = cimagf(c) - am_mer_nearest(cimagf(c), maxv);
    st->am_mer_err[g] += (dr * dr + di * di) / pavg;
    st->am_mer_cnt[g]++;
}

static void am_mer_block(sync_t *st, int primary_index, int secondary_index, int tertiary_index)
{
    const int ma1 = st->psmi != SERVICE_MODE_MA3;
    for (int col = 0; col < PARTITION_WIDTH_AM; col++)
    {
        const int train1 = (5 + 11*col) % 32;
        const int train2 = (21 + 11*col) % 32;
        for (int n = 0; n < BLKSZ; n++)
        {
            if (n == train1 || n == train2)
                continue;
            am_mer_add(st, 0, st->buffer[CENTER_AM - primary_index - col][n], 3.5f, 10.5f);
            am_mer_add(st, 1, st->buffer[CENTER_AM + primary_index + col][n], 3.5f, 10.5f);
            if (ma1)
            {
                am_mer_add(st, 2, st->buffer[CENTER_AM + secondary_index + col][n], 1.5f, 2.5f);
                am_mer_add(st, 3, st->buffer[CENTER_AM + tertiary_index + col][n], 0.5f, 0.5f);
            }
            else
            {
                am_mer_add(st, 2, st->buffer[CENTER_AM + secondary_index + col][n], 3.5f, 10.5f);
                am_mer_add(st, 3, st->buffer[CENTER_AM - tertiary_index - col][n], 3.5f, 10.5f);
            }
        }
    }
}

void sync_am_mer_clear(sync_t *st)
{
    for (int g = 0; g < 4; g++)
    {
        st->am_mer_err[g] = 0;
        st->am_mer_cnt[g] = 0;
    }
}

void sync_process_am(sync_t *st)
{
    int offset;

    for (int i = REF_INDEX_AM; i <= MAX_INDEX_AM; i++)
    {
        for (int n = 0; n < BLKSZ; n++)
        {
            st->buffer[CENTER_AM - i][n] = -conjf(st->buffer[CENTER_AM - i][n]);
        }
    }

    am_tc_save(st);                 // HiDef Radio patch (2026-12-19): (a2), C before the fold

    if (st->psmi != SERVICE_MODE_MA3)
    {
        for (int i = REF_INDEX_AM; i <= PIDS_OUTER_INDEX_AM; i++)
        {
            for (int n = 0; n < BLKSZ; n++)
            {
                st->buffer[CENTER_AM + i][n] += st->buffer[CENTER_AM - i][n];
            }
        }
    }

    if (st->input->sync_state == SYNC_STATE_COARSE && st->cfo_wait == 0)
    {
        offset = find_ref_am(st, CENTER_AM + REF_INDEX_AM);
        if (offset > 0)
        {
            acquire_keep_extra(&st->input->acq, ((BLKSZ - offset) % BLKSZ) * FFTCP_AM);
            st->cfo_wait = 8;
        }
    }
    // HiDef Radio patch (2026-12-17): count down only while waiting (as FM does). It used to count
    // down in every block, also in fine sync, so after a lost sync cfo_wait was far below 0, the
    // test above never held again and the block offset was never searched for: AM could stay in
    // coarse sync for good (until a retune) after a few seconds of noise.
    else if (st->cfo_wait > 0)
    {
        st->cfo_wait--;
    }

    if (st->input->sync_state == SYNC_STATE_COARSE)
    {
        int bc = find_block_am(st, CENTER_AM + REF_INDEX_AM);

        if (bc == -1)
            st->offset_history = 0;
        else
            st->offset_history = (st->offset_history << 4) | bc;

        if ((st->offset_history & 0xffff) == 0x5670)
        {
            st->bc = 0;
            input_set_sync_state(st->input, SYNC_STATE_FINE);
            decode_reset(&st->input->decode);
            frame_reset(&st->input->frame);
            sync_am_mer_clear(st);          // HiDef Radio patch (2026-12-11): a new frame count starts
            st->offset_history = 0;
            am_var_reset(st);    // HiDef Radio patch (2026-12-17): a new fine sync starts a new noise estimate
            st->am_fh_mask = 0;  // HiDef Radio patch (2026-12-19): (b) and its timing steps start again
            st->am_fh_pend = 0;
        }
    }

    if (st->input->sync_state == SYNC_STATE_FINE)
    {
        // HiDef Radio patch (2026-12-17): MA1 <-> MA3 changes the constellations; start a new estimate
        if (st->psmi != st->am_var_psmi)
        {
            if (st->am_fh_mask)
                am_fh_flush(st);    // HiDef Radio patch (2026-12-19): (b) the stored MA1 blocks first
            am_var_reset(st);
            st->am_var_psmi = st->psmi;
        }
        // HiDef Radio patch (2026-12-17): the mode read once, so equalizing and slicing always agree
        const int is_ma3 = (st->psmi == SERVICE_MODE_MA3);

        const int pids1_index = (!is_ma3) ? PIDS_INNER_INDEX_AM : -PIDS_INNER_INDEX_AM;
        const int pids2_index = (!is_ma3) ? PIDS_OUTER_INDEX_AM : PIDS_INNER_INDEX_AM;

        const float complex pids1_mult = 2 * CMPLXF(1.5, -0.5) / (st->buffer[CENTER_AM + pids1_index][8] + st->buffer[CENTER_AM + pids1_index][24]);
        const float complex pids2_mult = 2 * CMPLXF(1.5, -0.5) / (st->buffer[CENTER_AM + pids2_index][8] + st->buffer[CENTER_AM + pids2_index][24]);

        for (int n = 0; n < BLKSZ; n++)
        {
            st->buffer[CENTER_AM + pids1_index][n] *= pids1_mult;
            st->buffer[CENTER_AM + pids2_index][n] *= pids2_mult;
        }


        float complex pl_mult[PARTITION_WIDTH_AM];
        float complex pu_mult[PARTITION_WIDTH_AM];
        float complex s_mult[PARTITION_WIDTH_AM];
        float complex t_mult[PARTITION_WIDTH_AM];

        const int primary_index = (!is_ma3) ? OUTER_PARTITION_START_AM : INNER_PARTITION_START_AM;
        const int secondary_index = MIDDLE_PARTITION_START_AM;
        const int tertiary_index = (!is_ma3) ? INNER_PARTITION_START_AM : MIDDLE_PARTITION_START_AM;

        // HiDef Radio patch (2026-12-19): (b) on in MA1; blocks still stored here (not expected: a mode change
        // flushes them above) are erased
        const int fh_on = hidef_am_b > 0 && !is_ma3;
        if (!fh_on && st->am_fh_mask)
            am_fh_discard(st);
        if (fh_on && st->bc == 0)
            st->am_fh_mask = 0;

        // HiDef Radio patch (2026-12-19): the primary carriers first (their multipliers, the timing
        // error, equalized, then the impulse weights), then the (a2) T canceller, then S and T.
        // Without (a2) and (b) the values are the same as before: each carrier only uses its own bins.
        float samperr = 0;
        for (int col = 0; col < PARTITION_WIDTH_AM; col++)
        {
            int train1 = (5 + 11*col) % 32;
            int train2 = (21 + 11*col) % 32;

            pl_mult[col] = 2 * CMPLXF(2.5, -2.5) / (st->buffer[CENTER_AM - primary_index - col][train1] + st->buffer[CENTER_AM - primary_index - col][train2]);
            pu_mult[col] = 2 * CMPLXF(2.5, -2.5) / (st->buffer[CENTER_AM + primary_index + col][train1] + st->buffer[CENTER_AM + primary_index + col][train2]);

            if (col > 0)
            {
                samperr += phase_diff(cargf(pl_mult[col]), cargf(pl_mult[col-1]));
                samperr += phase_diff(cargf(pu_mult[col]), cargf(pu_mult[col-1]));
            }
        }
        samperr = samperr / (2 * (PARTITION_WIDTH_AM-1)) * FFT_AM / (2 * M_PI);
        st->samperr = roundf(samperr);

        if (fh_on)
        {
            am_fh_store(st, 0, CENTER_AM - primary_index, -1, pl_mult);
            am_fh_store(st, 1, CENTER_AM + primary_index, +1, pu_mult);
        }

        for (int n = 0; n < BLKSZ; n++)
        {
            for (int col = 0; col < PARTITION_WIDTH_AM; col++)
            {
                st->buffer[CENTER_AM - primary_index - col][n] *= pl_mult[col];
                st->buffer[CENTER_AM + primary_index + col][n] *= pu_mult[col];
            }
        }

        // HiDef Radio patch (2026-12-17): the impulse weight of each symbol, from the primary carriers
        // (2026-12-19: made once per block, shared by the PIDS, (a2) and (b))
        float weight[BLKSZ];
        am_impulse_weights(st, CENTER_AM - primary_index, CENTER_AM + primary_index, weight);

        if (!is_ma3 && st->am_tc_saved)
            am_tc_apply(st, weight);        // HiDef Radio patch (2026-12-19): (a2) the T canceller

        for (int col = 0; col < PARTITION_WIDTH_AM; col++)
        {
            int train1 = (5 + 11*col) % 32;
            int train2 = (21 + 11*col) % 32;

            if (!is_ma3)
            {
                s_mult[col] = 2 * CMPLXF(1.5, -0.5) / (st->buffer[CENTER_AM + secondary_index + col][train1] + st->buffer[CENTER_AM + secondary_index + col][train2]);
                t_mult[col] = 2 * CMPLXF(-0.5, 0.5) / (st->buffer[CENTER_AM + tertiary_index + col][train1] + st->buffer[CENTER_AM + tertiary_index + col][train2]);
            }
            else
            {
                s_mult[col] = 2 * CMPLXF(2.5, -2.5) / (st->buffer[CENTER_AM + secondary_index + col][train1] + st->buffer[CENTER_AM + secondary_index + col][train2]);
                t_mult[col] = 2 * CMPLXF(2.5, -2.5) / (st->buffer[CENTER_AM - tertiary_index - col][train1] + st->buffer[CENTER_AM - tertiary_index - col][train2]);
            }
        }

        if (fh_on)
        {
            am_fh_store(st, 2, CENTER_AM + secondary_index, +1, s_mult);
            am_fh_store(st, 3, CENTER_AM + tertiary_index, +1, t_mult);
            memcpy(st->am_fh_weight[st->bc], weight, sizeof(weight));
            st->am_fh_adj[st->bc] = st->am_fh_pend;
            st->am_fh_pend = 0;
            st->am_fh_mask |= 1u << st->bc;
        }

        for (int n = 0; n < BLKSZ; n++)
        {
            for (int col = 0; col < PARTITION_WIDTH_AM; col++)
            {
                st->buffer[CENTER_AM + secondary_index + col][n] *= s_mult[col];
                if (!is_ma3)
                    st->buffer[CENTER_AM + tertiary_index + col][n] *= t_mult[col];
                else
                    st->buffer[CENTER_AM - tertiary_index - col][n] *= t_mult[col];
            }
        }

        am_mer_block(st, primary_index, secondary_index, tertiary_index);   // HiDef Radio patch (2026-12-11)

        // HiDef Radio patch (2026-12-17): soft PIDS bits, [(n*2 + c)*4 + p] (c = 0 PIDS-1, 1 PIDS-2);
        // the variance skips the training symbols 8 and 24 (decode_process_pids_am reads the other 30).
        // Made here, after the primary carriers, for the impulse weights; decoded before P1 as before.
        for (int c = 0; c < 2; c++)
        {
            const float complex *y = st->buffer[CENTER_AM + (c == 0 ? pids1_index : pids2_index)];
            const float var = (weight[8] > 1 || weight[24] > 1) ? AM_VAR_BAD     // a hit training symbol
                            : am_block_var(&st->am_var_pids[c], y, 1.5f, 8, 24, weight, AM_EMA, AM_FLOOR_QAM16);
            for (int n = 0; n < BLKSZ; n++)
                am_soft_qam16(y[n], var * weight[n], AM_K_PIDS, &st->am_soft_pids[(n*2 + c) * 4]);
        }

        decode_process_pids_am(&st->input->decode, st->am_soft_pids);

        if (!fh_on)
        {
            // HiDef Radio patch (2026-12-17): soft bits with per-carrier, per-block noise variance
            // instead of the hard slicers (MA1: S 16-QAM, T QPSK; MA3: S and T 64-QAM)
            am_soft_block(st, is_ma3, primary_index, secondary_index, tertiary_index, weight);
            decode_push_pl_pu_s_t(
                &st->input->decode,
                st->am_soft_pl, st->am_soft_pu, st->am_soft_s, st->am_soft_t, st->bc
            );
        }
        else
        {
            // HiDef Radio patch (2026-12-19): (b) the frame's soft bits are all made at its last block
            if (st->bc == 7)
                am_fh_frame(st, primary_index, secondary_index, tertiary_index);
            decode_process_p1_p3_am(&st->input->decode, st->bc);
        }

        st->bc = (st->bc + 1) % 8;
    }
}

void sync_adjust(sync_t *st, int sample_adj)
{
    if (st->input->radio->mode == NRSC5_MODE_AM)
        st->am_fh_pend += sample_adj;      // HiDef Radio patch (2026-12-19): (b) the timing steps
    int i;
    for (i = 0; i < MAX_PARTITIONS * PARTITION_WIDTH_FM + 1; i++)
    {
        st->costas_phase[LB_START + i] -= sample_adj * (LB_START + i - (FFT_FM / 2)) * 2 * M_PI / FFT_FM;
        st->costas_phase[UB_END - i] -= sample_adj * (UB_END - i - (FFT_FM / 2)) * 2 * M_PI / FFT_FM;
    }
}

void sync_push(sync_t *st, float complex *fftout)
{
    unsigned int i;

    if (st->input->radio->mode == NRSC5_MODE_FM)
    {
        for (i = 0; i < MAX_PARTITIONS * PARTITION_WIDTH_FM + 1; i++)
        {
            st->buffer[LB_START + i][st->idx] = fftout[LB_START + i];
            st->buffer[UB_END - i][st->idx] = fftout[UB_END - i];
        }
    }
    else
    {
        for (i = CENTER_AM - MAX_INDEX_AM; i <= CENTER_AM + MAX_INDEX_AM; i++)
        {
            st->buffer[i][st->idx] = fftout[i];
        }
    }

    if (++st->idx == BLKSZ)
    {
        st->idx = 0;

        if (st->input->radio->mode == NRSC5_MODE_FM)
            sync_process_fm(st);
        else
            sync_process_am(st);
    }
}

void sync_reset(sync_t *st)
{
    unsigned int i;
    for (i = 0; i < FFT_FM; i++)
    {
        st->costas_freq[i] = 0;
        st->costas_phase[i] = 0;
    }

    st->idx = 0;
    st->psmi = 1;
    st->pli = -1;
    st->hppi = -1;
    st->aabi = -1;
    st->rdbi = -1;
    st->cfo_wait = 0;
    st->offset_history = 0;
    st->mer_cnt = 0;
    st->error_lb = 0;
    st->error_ub = 0;
    sync_am_mer_clear(st);          // HiDef Radio patch (2026-12-11)

    // HiDef Radio patch (2026-12-17): no stale values after a retune (acquire.c reads both on its
    // first fine pass), and the AM noise estimate starts again
    st->samperr = 0;
    st->angle = 0;
    am_var_reset(st);
    st->am_var_psmi = st->psmi;
    st->am_fh_mask = 0;             // HiDef Radio patch (2026-12-19): (b)
    st->am_fh_pend = 0;
}

void sync_init(sync_t *st, input_t *input)
{
    float loop_bw = 0.05, damping = 0.70710678;
    float denom = 1 + (2 * damping * loop_bw) + (loop_bw * loop_bw);
    st->alpha = (4 * damping * loop_bw) / denom;
    st->beta = (4 * loop_bw * loop_bw) / denom;

    st->input = input;
    if (!hidef_sin_ready)          // HiDef Radio patch (2026-10-24): the search's sine table
        hidef_sin_init();
    hidef_am_init();               // HiDef Radio patch (2026-12-19): (a2) and (b)
    sync_reset(st);
}
