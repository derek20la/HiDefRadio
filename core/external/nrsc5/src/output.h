#pragma once

#include "config.h"
#include "here_images.h"

#include <nrsc5.h>

#ifdef HAVE_FAAD2
#include <neaacdec.h>
#endif

#define AUDIO_FRAME_BYTES 8192
#define MAX_SIG_SERVICES 16
#define MAX_SIG_COMPONENTS 8
#define MAX_LOT_FILES 12
#define LOT_FRAGMENT_SIZE 256
#define MAX_FILE_BYTES 65536
#define MAX_LOT_FRAGMENTS (MAX_FILE_BYTES / LOT_FRAGMENT_SIZE)

enum
{
    PACKET_FLAG_NONE = 0,
    PACKET_FLAG_CRC_ERROR = 1 << 0,
};

enum
{
    PACKET_NONE = 0,
    PACKET_FULL,
    PACKET_HALF_FRONT,
    PACKET_HALF_BACK,
};

enum
{
    SIG_COMPONENT_NONE,
    SIG_COMPONENT_DATA,
    SIG_COMPONENT_AUDIO
};

enum
{
    SIG_SERVICE_NONE,
    SIG_SERVICE_DATA,
    SIG_SERVICE_AUDIO
};

typedef struct
{
    unsigned int timestamp;
    char *name;
    uint32_t mime;
    struct tm expiry_utc;
    uint16_t lot;
    uint32_t size;
    uint32_t bytes_so_far;
    uint8_t **fragments;
} aas_file_t;

typedef struct
{
    uint8_t type;
    uint8_t id;

    nrsc5_sig_service_t *service_ext;
    nrsc5_sig_component_t *component_ext;

    union
    {
        struct {
            uint16_t port;
            uint16_t service_data_type;
            uint8_t type;
            uint32_t mime;
            aas_file_t lot_files[MAX_LOT_FILES];
        } data;
        struct {
            uint8_t port;
            uint8_t type;
            uint32_t mime;
        } audio;
    };
} sig_component_t;

typedef struct
{
    uint8_t type;
    uint16_t number;
    char *name;

    sig_component_t component[MAX_SIG_COMPONENTS];
} sig_service_t;

typedef struct
{
    uint8_t *data;
    unsigned int size;
    unsigned int program;
    unsigned int stream_id;
    unsigned int seq;
    unsigned int flags;
    unsigned int shape;
} packet_ref_t;

typedef struct
{
    unsigned int size;
    uint8_t data[MAX_PDU_LEN];
    unsigned int flags;
    unsigned int shape;
} packet_t;

typedef struct
{
    packet_t packets[ELASTIC_BUFFER_LEN];
    int audio_offset;
} elastic_buffer_t;

// HiDef Radio patch (2026-12-13): AM HD enhanced layer (P3, stream 1).
// Enhanced packets arrive about one AM frame (16..79 core packets) before the core
// packet they belong to, in bursts. The 64-slot elastic buffer is too short to hold
// them until then, so finished enhanced packets are kept in this ring, each with its
// sequence number and an arrival stamp (how many core packets had arrived by then).
// 256 entries also hold a two-frame lead (about 112 packets) plus the core's wait.
#define ENH_RING_LEN 256
#define ENH_MAX_PKT 1024

typedef struct
{
    unsigned int used;
    unsigned int seq;
    unsigned int arrival;
    unsigned int size;
    uint8_t data[ENH_MAX_PKT];
} enh_packet_t;

typedef struct
{
    nrsc5_t *radio;
    elastic_buffer_t elastic[MAX_PROGRAMS][MAX_STREAMS];
    // HiDef Radio patch (2026-12-13): AM HD enhanced layer, program 0 only (AM has one program)
    unsigned int core_arrivals;
    unsigned int core_arrival_at[ELASTIC_BUFFER_LEN];
    unsigned int enh_front_arrival[ELASTIC_BUFFER_LEN];
    enh_packet_t enh_ring[ENH_RING_LEN];
    unsigned int enh_ring_next;
    unsigned int enh_history;
    unsigned int enh_window;          // 0: lead 16..79 (one AM frame), 1: lead 80..143 (two)
    unsigned int enh_eval_frames;
    unsigned int enh_eval_fails;
    int enh_window_fails[2];          // failures per 64 frames last seen in each window, -1 = not tried
#ifdef HAVE_FAAD2
    NeAACDecHandle aacdec[MAX_PROGRAMS];
    int aacdec_enh[MAX_PROGRAMS];
    int16_t silence[NRSC5_AUDIO_FRAME_SAMPLES * 2];
#endif
    sig_service_t services[MAX_SIG_SERVICES];
    unsigned int lot_lru_counter;
    here_images_t here_images;
} output_t;

void output_align(output_t *st, unsigned int program, unsigned int stream_id, unsigned int offset);
void output_push(output_t *st, const packet_ref_t* ref);
void output_advance(output_t *st);
void output_reset(output_t *st);
void output_init(output_t *st, nrsc5_t *);
void output_free(output_t *st);
void output_aas_push(output_t *st, uint8_t *psd, unsigned int len);
