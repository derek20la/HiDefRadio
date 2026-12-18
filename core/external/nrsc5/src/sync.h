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
} sync_t;

void sync_adjust(sync_t *st, int sample_adj);
void sync_push(sync_t *st, float complex *fft);
void sync_reset(sync_t *st);
void sync_init(sync_t *st, struct input_t *input);
