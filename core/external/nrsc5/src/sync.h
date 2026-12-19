#pragma once

#include "config.h"

#include <complex.h>
#include <stdint.h>

typedef struct
{
    struct input_t *input;
    float complex buffer[FFT_FM][BLKSZ];
    float phases[FFT_FM][BLKSZ];
    unsigned int idx;
    int psmi;
    int pli;
    int hppi;
    int aabi;
    int rdbi;
    int cfo_wait;
    unsigned int bc;
    unsigned int offset_history;
    int samperr;
    float angle;

    float alpha;
    float beta;
    float costas_freq[FFT_FM];
    float costas_phase[FFT_FM];

    int mer_cnt;
    float error_lb;
    float error_ub;

    // HiDef Radio patch (2026-12-11, the dev builds' P3 line): AM MER per carrier group (0 primary
    // lower, 1 primary upper, 2 secondary, 3 tertiary) over the current AM frame (8 blocks): the
    // error power of the equalized symbols, divided by the constellation's average power, summed,
    // and how many symbols. MER = 10 log10(count / sum). decode.c reports and clears them.
    double am_mer_err[4];
    unsigned int am_mer_cnt[4];

    // HiDef Radio patch (2026-12-17): soft decisions for AM (P1, P3 and the PIDS).
    // The noise variance of each carrier (decision-directed, smoothed from block to block);
    // a negative value = no estimate yet (after a reset, a new fine sync or a mode change).
    float am_var_pl[PARTITION_WIDTH_AM];
    float am_var_pu[PARTITION_WIDTH_AM];
    float am_var_s[PARTITION_WIDTH_AM];
    float am_var_t[PARTITION_WIDTH_AM];
    float am_var_pids[2];
    int am_var_psmi;
    // the clean median error of the past blocks, the impulse rule's reference (-1 = none yet), and
    // the blocks in a row with too few unhit symbols
    float am_e_med;
    int am_e_bad_blks;
    // the soft bits of one block, AM_SOFT_BITS per symbol (in sync_t, not on the stack)
    int8_t am_soft_pl[BLKSZ * PARTITION_WIDTH_AM * AM_SOFT_BITS];
    int8_t am_soft_pu[BLKSZ * PARTITION_WIDTH_AM * AM_SOFT_BITS];
    int8_t am_soft_s[BLKSZ * PARTITION_WIDTH_AM * AM_SOFT_BITS];
    int8_t am_soft_t[BLKSZ * PARTITION_WIDTH_AM * AM_SOFT_BITS];
    int8_t am_soft_pids[2 * BLKSZ * 4];

    // HiDef Radio patch (2026-12-19): (a2) the T canceller (MA1, see sync.c). C of this block (saved
    // before the fold), the sums of the frame so far, the smoothed state and the alpha in use, per T carrier
    float complex am_tc_c[PARTITION_WIDTH_AM][BLKSZ];
    int am_tc_saved;
    int am_tc_used;
    double complex am_tc_dc[PARTITION_WIDTH_AM];
    double am_tc_c2[PARTITION_WIDTH_AM];
    double am_tc_d2[PARTITION_WIDTH_AM];
    double complex am_tc_num[PARTITION_WIDTH_AM];
    double am_tc_den[PARTITION_WIDTH_AM];
    float complex am_tc_alpha[PARTITION_WIDTH_AM];

    // HiDef Radio patch (2026-12-19): (b) one channel estimate per AM frame (MA1, see sync.c). The raw
    // folded symbols of the frame's blocks before the equalizer (~200 KB, so here and not on the stack),
    // nrsc5's 2-pilot multipliers, step (a)'s impulse weights, the timing steps, which blocks are stored,
    // and the multipliers the frame estimate gives
    float complex am_fh_raw[8][4][PARTITION_WIDTH_AM][BLKSZ];
    float complex am_fh_mult[8][4][PARTITION_WIDTH_AM];
    float complex am_fh_meff[8][4][PARTITION_WIDTH_AM];
    float am_fh_weight[8][BLKSZ];
    int am_fh_adj[8];
    int am_fh_pend;
    unsigned int am_fh_mask;
    float complex am_fh_save[4][PARTITION_WIDTH_AM][BLKSZ];   // (b) the current block's bins during a flush
} sync_t;

// HiDef Radio patch (2026-12-19): (a2) option B, the analog carrier's window leak taken off an AM FFT
void sync_am_option_b(sync_t *st, float complex *fftout);

void sync_adjust(sync_t *st, int sample_adj);
void sync_am_mer_clear(sync_t *st);   // HiDef Radio patch (2026-12-11): see sync.c
void sync_push(sync_t *st, float complex *fft);
void sync_reset(sync_t *st);
void sync_init(sync_t *st, struct input_t *input);
