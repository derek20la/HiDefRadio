#pragma once

#include "defines.h"

#define MAX_AAS_LEN 8212
#define RS_BLOCK_LEN 255
#define RS_CODEWORD_LEN 96

typedef struct
{
    int access;
    int type;
    int codec_mode;
    int blend_control;
    int digital_audio_gain;
    int common_delay;
    int latency;
} audio_service_t;

typedef struct
{
    uint16_t mode;
    uint16_t length;
    unsigned int block_idx;
    uint8_t blocks[255 + 4];
    int idx;
    uint8_t data[MAX_AAS_LEN];
} fixed_subchannel_t;

typedef struct
{
    unsigned int sync_width;
    unsigned int sync_count;
    uint8_t ccc_buf[32];
    int ccc_idx;
    fixed_subchannel_t subchannel[4];
    int fixed_ready;
} ccc_data_t;

typedef struct
{
    struct input_t *input;
    uint8_t buffer[MAX_PDU_LEN];
    audio_service_t services[MAX_PROGRAMS];
    unsigned int pci;
    unsigned int program;
    uint8_t psd_buf[MAX_PROGRAMS][MAX_AAS_LEN];
    int psd_idx[MAX_PROGRAMS];
    ccc_data_t ccc_data[NUM_LOGICAL_CHANNELS];
    void *rs_dec;
    unsigned int bad_p1_am;   // HiDef Radio patch (2026-11-16): AM P1 frames in a row without a readable header (frame.c)
    // HiDef Radio patch (2026-12-11, the dev builds' P3 line): what frame_process() made of the
    // frames, per logical channel ([0] P1, [1] P3): PDU headers that RS could fix / could not,
    // audio packets, packets whose CRC is right; and P3 headers of stream 1 (the enhanced layer).
    // Only counted; decode.c hands them on with each AM frame (NRSC5_EVENT_AM_FRAME) and clears them.
    unsigned int am_hdr_ok[2], am_hdr_bad[2], am_pkt[2], am_pkt_ok[2], am_p3_enhanced;
} frame_t;

void frame_push(frame_t *st, uint8_t *bits, size_t length, logical_channel_t lc);
void frame_reset(frame_t *st);
void frame_am_counts_clear(frame_t *st);   // HiDef Radio patch (2026-12-11): see frame.c
void frame_set_program(frame_t *st, unsigned int program);
void frame_init(frame_t *st, struct input_t *input);
void frame_free(frame_t *st);
