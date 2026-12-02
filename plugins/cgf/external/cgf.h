/* CGF - Computer Graphics Format

Single-header C99 library for compressed, palette indexed, optionally animated images.
Lossless, apart from the lossy palette formats.

Usage:
    #define CGF_IMPLEMENTATION // in exactly ONE source file
    #include "cgf.h"

    cgf_image *img = cgf_create(64, 64, 10, 1); // 10 frame animation

    // fill img->pixels (0xRRGGBBAA) and img->durations (ms)

    cgf_save("out.cgf", img, NULL); // NULL for default options
    cgf_image *back = cgf_load("out.cgf");

Configuration macros (define before including the implementation):
    CGF_MALLOC / CGF_REALLOC / CGF_FREE
        custom allocator
    CGF_MAX_PIXELS
        per frame pixel limit (default 1 << 28)
        lower this when loading untrusted files

File structure: (little endian)
    header data (48 bytes):
        0  "CGF\x1a"
        4   u16     version
        6   u16     flags (bit 0: sequenced, bit 1: all durations equal)
        8   u32     width
        12  u32     height
        16  u32     frame count
        20  u32     color count
        24  u8      palette format
        25  u8      skip block edge as log2 (0 for none)
        26  u16     reserved
        28  u32     keyframe interval (0 for only frame 0 to be a keyframe)
        32  u32     palette block size in bytes
        36  u32     directory block size in bytes
        40  u32     frame data size in bytes
        44  u32     CRC-32 of the whole file except this field

    palette block:
        range coded palette entries in the stored palette format

    directory block:
        varints, one for the duration (or one per frame if they differ)
        followed by one coded size per frame

    frame data:
        range coded frame data
*/

#ifndef CGF_H
#define CGF_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CGF_VERSION 3
#define CGF_MAX_COLORS 65536u

typedef enum cgf_palette_format {
    CGF_PALETTE_RGBA8888 = 0,
    CGF_PALETTE_ARGB8888 = 1,
    CGF_PALETTE_RGB888 = 2,
    CGF_PALETTE_RGB565 = 3,
    CGF_PALETTE_RGBA4444 = 4
} cgf_palette_format;

typedef struct cgf_image {
    uint32_t width;
    uint32_t height;
    uint32_t count;
    uint8_t sequenced;
    uint32_t *pixels;
    uint32_t *durations;
} cgf_image;

typedef struct cgf_options {
    uint32_t block_size;
    uint8_t enable_frame_delta;
    uint8_t palette_format;
    uint32_t keyframe_interval;
} cgf_options;

typedef struct cgf_frame_info {
    uint32_t duration;
    uint32_t compressed_size;
    uint32_t decoded_size;
    uint8_t compression;
    uint8_t delta;
    uint8_t keyframe;
} cgf_frame_info;

cgf_options cgf_default_options(void);

cgf_image *cgf_create(uint32_t width, uint32_t height, uint32_t count, int sequenced);
void cgf_free(cgf_image *image);

cgf_image *cgf_load(const char *filename);
cgf_image *cgf_load_memory(const void *data, size_t size);

int cgf_load_frame_memory(const void *data, size_t size, uint32_t frame, uint32_t *pixels, size_t pixel_capacity, cgf_frame_info *info);

int cgf_verify_memory(const void *data, size_t size);

int cgf_save(const char *filename, const cgf_image *image, const cgf_options *options);
int cgf_save_memory(const cgf_image *image, const cgf_options *options, void **data, size_t *size);
void cgf_free_memory(void *data);

#ifdef __cplusplus
}
#endif

#endif /* CGF_H */

#ifdef CGF_IMPLEMENTATION

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef CGF_MALLOC
#define CGF_MALLOC(size) malloc(size)
#define CGF_REALLOC(ptr, size) realloc(ptr, size)
#define CGF_FREE(ptr) free(ptr)
#endif

#ifndef CGF_MAX_PIXELS
#define CGF_MAX_PIXELS ((size_t)1 << 28)
#endif

#ifndef CGF_COUNT_LIMIT
#define CGF_COUNT_LIMIT 24
#endif

#ifndef CGF_MIX_LR
#define CGF_MIX_LR 24
#endif

////////////////////////////////////////////////////////////
//   Constants   ///////////////////////////////////
////////////////////////////////////////////

#define CGF_MAGIC "CGF\x1a"
#define CGF_HEADER_SIZE 48u
#define CGF_CODEC_CM 3u
#define CGF_DEFAULT_DURATION 100u
#define CGF_DEFAULT_BLOCK_LOG2 4u
#define CGF_MAX_BLOCK_LOG2 8u

#define CGF_FLAG_SEQUENCED 1u
#define CGF_FLAG_UNIFORM_DURATION 2u

enum {
    CGF_OFFSET_VERSION = 4,
    CGF_OFFSET_FLAGS = 6,
    CGF_OFFSET_WIDTH = 8,
    CGF_OFFSET_HEIGHT = 12,
    CGF_OFFSET_COUNT = 16,
    CGF_OFFSET_COLORS = 20,
    CGF_OFFSET_PALETTE_FORMAT = 24,
    CGF_OFFSET_BLOCK_LOG2 = 25,
    CGF_OFFSET_INTERVAL = 28,
    CGF_OFFSET_PALETTE_BYTES = 32,
    CGF_OFFSET_DIRECTORY_BYTES = 36,
    CGF_OFFSET_DATA_BYTES = 40,
    CGF_OFFSET_CRC = 44
};

#define CGF_MAX_CANDIDATES 5
#define CGF_CANDIDATE_BIT_PREVIOUS 1u
#define CGF_CANDIDATE_BIT_W 2u
#define CGF_CANDIDATE_BIT_N 4u
#define CGF_CANDIDATE_BIT_NE 8u
#define CGF_CANDIDATE_BIT_NW 16u
#define CGF_SAME_AS_COMBINATIONS 32

#define CGF_MODE_ESCAPE 5
#define CGF_MODE_COMBINATIONS 8

#define CGF_MAX_INPUTS 5
#define CGF_MIX_SETS 64
#define CGF_SET_FLAG 0
#define CGF_SET_ESCAPE 16
#define CGF_SET_PALETTE 48
#define CGF_SET_SKIP 56

#define CGF_WEIGHT_INIT 20000
#define CGF_WEIGHT_INIT_SKIP 32768

#define CGF_FLAG_TABLE_A_SIZE (2 * CGF_MAX_CANDIDATES * CGF_SAME_AS_COMBINATIONS)
#define CGF_FLAG_TABLE_B_SIZE (CGF_FLAG_TABLE_A_SIZE * CGF_MODE_COMBINATIONS * CGF_MODE_COMBINATIONS)
#define CGF_SKIP_TABLE_A_SIZE 8
#define CGF_SKIP_TABLE_B_SIZE 32
#define CGF_PALETTE_TABLE_SIZE (4 * 256)
#define CGF_HASH_TABLES 6
#define CGF_MIN_HASH_BITS 12
#define CGF_MAX_HASH_BITS 18

#define CGF_SALT_W 0x101u
#define CGF_SALT_N 0x202u
#define CGF_SALT_WN 0x303u
#define CGF_SALT_EXTRA 0x404u
#define CGF_SALT_PALETTE_LEFT 0x1000u
#define CGF_SALT_PALETTE_ABOVE 0x2000u

////////////////////////////////////////////////////////////
//   Utilities   ///////////////////////////////////
////////////////////////////////////////////

typedef struct cgf__buffer {
    uint8_t *data;
    size_t size;
    size_t capacity;
} cgf__buffer;

static uint16_t cgf__read16(const uint8_t *p) {
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t cgf__read32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void cgf__write16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void cgf__write32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void *cgf__zalloc(size_t size) {
    void *p = CGF_MALLOC(size ? size : 1);
    if (p) memset(p, 0, size ? size : 1);
    return p;
}

static void cgf__free_if(void *p) {
    if (p) CGF_FREE(p);
}

static int cgf__reserve(cgf__buffer *b, size_t extra) {
    size_t needed, capacity;
    uint8_t *data;

    if (extra > SIZE_MAX - b->size)
        return 0;
    needed = b->size + extra;
    if (needed <= b->capacity)
        return 1;

    capacity = b->capacity ? b->capacity : 256;
    while (capacity < needed) {
        if (capacity > SIZE_MAX / 2) {
            capacity = needed;
            break;
        }

        capacity *= 2;
    }

    data = (uint8_t *)CGF_REALLOC(b->data, capacity);
    if (!data) return 0;
    b->data = data;
    b->capacity = capacity;

    return 1;
}

static int cgf__append(cgf__buffer *b, const void *data, size_t size) {
    if (!cgf__reserve(b, size)) return 0;
    if (size) memcpy(b->data + b->size, data, size);
    b->size += size;

    return 1;
}

static int cgf__append_byte(cgf__buffer *b, uint8_t value) {
    return cgf__append(b, &value, 1);
}

static int cgf__put_varint(cgf__buffer *b, uint32_t v) {
    while (v >= 0x80) {
        if (!cgf__append_byte(b, (uint8_t)(v | 0x80)))
            return 0;
        
        v >>= 7;
    }

    return cgf__append_byte(b, (uint8_t)v);
}

static int cgf__get_varint(const uint8_t *p, size_t size, size_t *pos, uint32_t *value) {
    uint32_t result = 0;
    unsigned shift = 0;

    for (;;) {
        uint8_t byte;
        if (*pos >= size || shift > 28)
            return 0;
        
        byte = p[(*pos)++];
        result |= (uint32_t)(byte & 0x7f) << shift;
        
        if (!(byte & 0x80))
            break;
        
        shift += 7;
    }

    *value = result;
    return 1;
}

static uint32_t cgf__hash(uint32_t value) {
    value ^= value >> 16;
    value *= 0x7feb352du;
    value ^= value >> 15;
    value *= 0x846ca68bu;
    value ^= value >> 16;
    return value;
}

static uint32_t cgf__hash2(uint32_t a, uint32_t b) {
    return cgf__hash(a * 0x9E3779B1u + b + 0x7F4A7C15u);
}

static uint32_t cgf__crc32_update(uint32_t crc, const uint8_t *p, size_t n) {
    static const uint32_t table[16] = {
        0x00000000u, 0x1DB71064u, 0x3B6E20C8u, 0x26D930ACu,
        0x76DC4190u, 0x6B6B51F4u, 0x4DB26158u, 0x5005713Cu,
        0xEDB88320u, 0xF00F9344u, 0xD6D6A3E8u, 0xCB61B38Cu,
        0x9B64C2B0u, 0x86D3D2D4u, 0xA00AE278u, 0xBDBDF21Cu
    };

    while (n--) {
        crc ^= *p++;
        crc = (crc >> 4) ^ table[crc & 15];
        crc = (crc >> 4) ^ table[crc & 15];
    }

    return crc;
}

static uint32_t cgf__file_crc(const uint8_t *file, size_t total) {
    uint32_t crc = cgf__crc32_update(0xFFFFFFFFu, file, CGF_OFFSET_CRC);
    crc = cgf__crc32_update(crc, file + CGF_HEADER_SIZE, total - CGF_HEADER_SIZE);

    return ~crc;
}

static unsigned cgf__bits_for(uint32_t colors) {
    unsigned bits = 0;
    while (((uint32_t)1 << bits) < colors) ++bits;
    return bits;
}

static int cgf__is_key(uint32_t frame, uint32_t interval) {
    return frame == 0 || (interval && frame % interval == 0);
}

////////////////////////////////////////////////////////////
//   Palette   /////////////////////////////////////
////////////////////////////////////////////

static size_t cgf__palette_entry_size(uint8_t format) {
    switch (format) {
        case CGF_PALETTE_RGBA8888:
        case CGF_PALETTE_ARGB8888:
            return 4;
        case CGF_PALETTE_RGB888:
            return 3;
        case CGF_PALETTE_RGB565:
        case CGF_PALETTE_RGBA4444:
            return 2;
        default:
            return 0;
    }
}

static void cgf__write_palette_color(uint8_t *dst, uint32_t color, uint8_t format) {
    uint8_t
        r = (uint8_t)(color >> 24),
        g = (uint8_t)(color >> 16),
        b = (uint8_t)(color >> 8),
        a = (uint8_t)color;
    uint16_t packed;

    switch (format) {
        case CGF_PALETTE_ARGB8888:
            cgf__write32(dst, ((uint32_t)a << 24) | ((uint32_t)r << 16) | ((uint32_t)g << 8) | b);
            break;
        case CGF_PALETTE_RGB888:
            dst[0] = r; dst[1] = g; dst[2] = b;
            break;
        case CGF_PALETTE_RGB565:
            packed = (uint16_t)(((uint16_t)(r >> 3) << 11) | ((uint16_t)(g >> 2) << 5) | (b >> 3));
            cgf__write16(dst, packed);
            break;
        case CGF_PALETTE_RGBA4444:
            packed = (uint16_t)(((uint16_t)(r >> 4) << 12) | ((uint16_t)(g >> 4) << 8) | ((uint16_t)(b >> 4) << 4) | (a >> 4));
            cgf__write16(dst, packed);
            break;
        default:
            dst[0] = r; dst[1] = g; dst[2] = b; dst[3] = a;
            break;
    }
}

static uint32_t cgf__read_palette_color(const uint8_t *src, uint8_t format) {
    uint8_t r, g, b, a;
    uint16_t packed;

    switch (format) {
        case CGF_PALETTE_ARGB8888: {
            uint32_t argb = cgf__read32(src);
            a = (uint8_t)(argb >> 24); r = (uint8_t)(argb >> 16); g = (uint8_t)(argb >> 8); b = (uint8_t)argb;
            break;
        }
        case CGF_PALETTE_RGB888:
            r = src[0]; g = src[1]; b = src[2]; a = 255;
            break;
        case CGF_PALETTE_RGB565:
            packed = cgf__read16(src);
            r = (uint8_t)((((packed >> 11) & 31) * 255 + 15) / 31);
            g = (uint8_t)((((packed >> 5) & 63) * 255 + 31) / 63);
            b = (uint8_t)(((packed & 31) * 255 + 15) / 31);
            a = 255;
            break;
        case CGF_PALETTE_RGBA4444:
            packed = cgf__read16(src);
            r = (uint8_t)(((packed >> 12) & 15) * 17);
            g = (uint8_t)(((packed >> 8) & 15) * 17);
            b = (uint8_t)(((packed >> 4) & 15) * 17);
            a = (uint8_t)((packed & 15) * 17);
            break;
        default:
            r = src[0]; g = src[1]; b = src[2]; a = src[3];
            break;
    }
    return ((uint32_t)r << 24) | ((uint32_t)g << 16) | ((uint32_t)b << 8) | a;
}

////////////////////////////////////////////////////////////
//   Range coding   ////////////////////////////////
////////////////////////////////////////////

typedef struct cgf__range_coder {
    uint64_t low;
    uint64_t cache_size;
    uint32_t range;
    uint32_t code;
    uint8_t cache;
    uint8_t first;
    uint8_t encoding;
    uint8_t error;
    cgf__buffer *out;
    size_t out_start;
    const uint8_t *in;
    size_t in_size;
    size_t in_pos;
} cgf__range_coder;

static void cgf__rc_shift_low(cgf__range_coder *rc) {
    if ((uint32_t)rc->low < 0xFF000000u || (rc->low >> 32) != 0) {
        uint8_t carry = (uint8_t)(rc->low >> 32);
        uint8_t byte = rc->cache;

        do {
            if (rc->first) 
                rc->first = 0;
            else if (!cgf__append_byte(rc->out, (uint8_t)(byte + carry)))
                rc->error = 1;
            
            byte = 0xFF;
        } while (--rc->cache_size != 0);
        
        rc->cache = (uint8_t)(rc->low >> 24);
    }
    
    ++rc->cache_size;
    rc->low = (rc->low & 0x00FFFFFFu) << 8;
}

static void cgf__rc_begin_encode(cgf__range_coder *rc, cgf__buffer *out) {
    rc->encoding = 1;
    rc->low = 0;
    rc->range = 0xFFFFFFFFu;
    rc->cache = 0;
    rc->cache_size = 1;
    rc->first = 1;
    rc->out = out;
    rc->out_start = out->size;
}

static void cgf__rc_end_encode(cgf__range_coder *rc) {
    uint64_t high = rc->low + rc->range - 1;
    unsigned shift;
    int i;

    for (shift = 32; shift > 0; --shift) {
        uint64_t mask = ((uint64_t)1 << shift) - 1;
        if ((high & ~mask) >= rc->low) {
            rc->low = high & ~mask;
            break;
        }
    }

    for (i = 0; i < 5; ++i) {
        cgf__rc_shift_low(rc);
    }

    while (rc->out->size > rc->out_start 
        && rc->out->data[rc->out->size - 1] == 0
    ) {
        --rc->out->size;
    }
}

static uint8_t cgf__rc_next_byte(cgf__range_coder *rc) {
    return rc->in_pos < rc->in_size ? rc->in[rc->in_pos++] : 0;
}

static void cgf__rc_begin_decode(cgf__range_coder *rc, const uint8_t *in, size_t size) {
    int i;
    rc->encoding = 0;
    rc->in = in;
    rc->in_size = size;
    rc->in_pos = 0;
    rc->range = 0xFFFFFFFFu;
    rc->code = 0;
    
    for (i = 0; i < 4; ++i) {
        rc->code = (rc->code << 8) | cgf__rc_next_byte(rc);
    }
}

static void cgf__rc_encode(cgf__range_coder *rc, uint32_t p0, int bit) {
    uint32_t bound = (rc->range >> 16) * p0;
    if (!bit) {
        rc->range = bound;
    } else {
        rc->low += bound;
        rc->range -= bound;
    }

    while (rc->range < 0x01000000u) {
        rc->range <<= 8;
        cgf__rc_shift_low(rc);
    }
}

static int cgf__rc_decode(cgf__range_coder *rc, uint32_t p0) {
    uint32_t bound = (rc->range >> 16) * p0;
    int bit;
    if (rc->code < bound) {
        rc->range = bound;
        bit = 0;
    } else {
        rc->code -= bound;
        rc->range -= bound;
        bit = 1;
    }

    while (rc->range < 0x01000000u) {
        rc->range <<= 8;
        rc->code = (rc->code << 8) | cgf__rc_next_byte(rc);
    }

    return bit;
}

/* ========================================================================= */
/* Context mixing                                                            */
/*                                                                           */
/* Every binary decision is predicted by up to CGF_MAX_INPUTS counters, each */
/* selected by a different context. Their predictions are blended in the     */
/* logistic domain by a weight vector that is trained after every bit.       */
/* ========================================================================= */

typedef struct cgf__counter {
    int16_t offset;
    uint16_t count;
} cgf__counter;

typedef struct cgf__codec {
    cgf__range_coder
        rc;

    uint32_t
        width,
        height,
        colors;
    unsigned
        bits;
    unsigned
        hash_bits;
    int
        inter;

    cgf__counter
        *pool;
    size_t
        pool_size;
    cgf__counter
        *flag_a,
        *flag_b,
        *flag_c,
        *flag_d;
    cgf__counter
        *skip_a,
        *skip_b;
    cgf__counter
        *palette_order0;
    cgf__counter
        *index_order0;
    cgf__counter
        *index_w,
        *index_n,
        *index_wn,
        *index_extra;

    int16_t
        stretch[4096];
    uint16_t
        rate[CGF_COUNT_LIMIT + 1];
    int32_t
        weights[CGF_MIX_SETS][CGF_MAX_INPUTS];

} cgf__codec;

static int cgf__squash(int x) {
    static const int table[33] = {
        1, 2, 3, 6, 10, 16, 27, 45, 73, 120, 194, 310, 488, 747, 1101, 1546, 2047,
        2549, 2994, 3348, 3607, 3785, 3901, 3975, 4022, 4050, 4068, 4079, 4085, 4089, 4092, 4093, 4094
    };

    int weight;
    if (x > 2047)
        return 4095;
    if (x < -2047)
        return 1;
    
    x += 2048;
    weight = x & 127;
    x >>= 7;

    return (table[x] * (128 - weight) + table[x + 1] * weight + 64) >> 7;
}

static void cgf__codec_reset(cgf__codec *c) {
    int set, input;
    memset(c->pool, 0, c->pool_size * sizeof(cgf__counter));

    for (set = 0; set < CGF_MIX_SETS; ++set) {
        for (input = 0; input < CGF_MAX_INPUTS; ++input) {
            c->weights[set][input] = set == CGF_SET_SKIP ? CGF_WEIGHT_INIT_SKIP : CGF_WEIGHT_INIT;
        }
    }

    c->rc.error = 0;
}

static void cgf__codec_free(cgf__codec *c) {
    if (!c) return;
    cgf__free_if(c->pool);
    CGF_FREE(c);
}

static cgf__counter *cgf__take_counters(cgf__codec *c, size_t *used, size_t count) {
    cgf__counter *start = c->pool + *used;
    *used += count;
    return start;
}

static cgf__codec *cgf__codec_new(uint32_t width, uint32_t height, uint32_t colors) {
    cgf__codec *c = (cgf__codec *)CGF_MALLOC(sizeof(*c));
    size_t frame_pixels = (size_t)width * height;
    size_t
        hashed,
        used = 0;
    int i, x, filled;

    if (!c) return NULL;
    memset(c, 0, sizeof(*c));

    c->width    = width;
    c->height   = height;
    c->colors   = colors;
    c->bits     = cgf__bits_for(colors);

    c->hash_bits = CGF_MIN_HASH_BITS;
    while (c->hash_bits < CGF_MAX_HASH_BITS
        && ((size_t)1 << c->hash_bits) < frame_pixels * 2
    ) {
        ++c->hash_bits;
    }

    hashed = (size_t)1 << c->hash_bits;
    c->pool_size
    =   CGF_FLAG_TABLE_A_SIZE
    +   CGF_FLAG_TABLE_B_SIZE
    +   CGF_SKIP_TABLE_A_SIZE
    +   CGF_SKIP_TABLE_B_SIZE
    +   CGF_PALETTE_TABLE_SIZE
    +   CGF_HASH_TABLES
    *   hashed
    +   ((size_t)1 << c->bits);

    c->pool = (cgf__counter *)CGF_MALLOC(c->pool_size * sizeof(cgf__counter));
    if (!c->pool) {
        CGF_FREE(c);
        return NULL;
    }
    c->flag_a           = cgf__take_counters(c, &used, CGF_FLAG_TABLE_A_SIZE);
    c->flag_b           = cgf__take_counters(c, &used, CGF_FLAG_TABLE_B_SIZE);
    c->skip_a           = cgf__take_counters(c, &used, CGF_SKIP_TABLE_A_SIZE);
    c->skip_b           = cgf__take_counters(c, &used, CGF_SKIP_TABLE_B_SIZE);
    c->palette_order0   = cgf__take_counters(c, &used, CGF_PALETTE_TABLE_SIZE);
    c->flag_c           = cgf__take_counters(c, &used, hashed);
    c->flag_d           = cgf__take_counters(c, &used, hashed);
    c->index_w          = cgf__take_counters(c, &used, hashed);
    c->index_n          = cgf__take_counters(c, &used, hashed);
    c->index_wn         = cgf__take_counters(c, &used, hashed);
    c->index_extra      = cgf__take_counters(c, &used, hashed);
    c->index_order0     = cgf__take_counters(c, &used, (size_t)1 << c->bits);

    for (i = 0; i <= CGF_COUNT_LIMIT; ++i) {
        c->rate[i] = (uint16_t)(131072 / (2 * i + 3));
    }

    filled = 0;
    for (x = -2047; x <= 2047; ++x) {
        int p = cgf__squash(x);
        for (i = filled; i <= p; ++i) c->stretch[i] = (int16_t)x;
        filled = p + 1;
    }

    for (i = filled; i < 4096; ++i) {
        c->stretch[i] = 2047;
    }

    cgf__codec_reset(c);
    return c;
}

static int cgf__code_bit(cgf__codec *c, cgf__counter **inputs, int n, int set, int bit) {
    int32_t stretched[CGF_MAX_INPUTS];
    int32_t *weights = c->weights[set];
    int64_t dot = 0;
    int i, p1, mixed, error;
    uint32_t p0;

    for (i = 0; i < n; ++i) {
        stretched[i] = c->stretch[(inputs[i]->offset + 32768) >> 4];
        dot += (int64_t)stretched[i] * weights[i];
    }

    mixed = (int)(dot / 65536);
    if (mixed > 2047)
        mixed = 2047;
    else if (mixed < -2047)
        mixed = -2047;

    p1 = cgf__squash(mixed);
    if (p1 < 1)
        p1 = 1;
    if (p1 > 4095)
        p1 = 4095;
    
    p0 = (uint32_t)(4096 - p1) << 4;

    if (c->rc.encoding)
        cgf__rc_encode(&c->rc, p0, bit);
    else
        bit = cgf__rc_decode(&c->rc, p0);

    error = ((bit << 12) - p1) * CGF_MIX_LR;
    for (i = 0; i < n; ++i) {
        cgf__counter *counter = inputs[i];
        int p = counter->offset + 32768;
        int target = bit ? 65535 : 0;

        weights[i] += (int32_t)(((int64_t)stretched[i] * error) / 65536);

        p += (int)(((int64_t)(target - p)
        *   c->rate[counter->count]) / 65536);

        counter->offset = (int16_t)(p - 32768);

        if (counter->count < CGF_COUNT_LIMIT)
            ++counter->count;
    }

    return bit;
}

static cgf__counter *cgf__hashed(const cgf__codec *c, cgf__counter *table, uint32_t context, uint32_t node) {
    return table + (((context + node) * 0x9E3779B1u) >> (32 - c->hash_bits));
}

////////////////////////////////////////////////////////////
//   Image model   /////////////////////////////////
////////////////////////////////////////////

typedef struct cgf__grid {
    unsigned log2;
    uint32_t cols, rows;
    size_t count;
} cgf__grid;

typedef struct cgf__rect {
    uint32_t x0, y0, x1, y1;
} cgf__rect;

static cgf__grid cgf__make_grid(uint32_t width, uint32_t height, unsigned log2) {
    cgf__grid grid;
    uint32_t size = (uint32_t)1 << log2;
    grid.log2 = log2;
    grid.cols = (width + size - 1) >> log2;
    grid.rows = (height + size - 1) >> log2;
    grid.count = log2 ? (size_t)grid.cols * grid.rows : 0;

    return grid;
}

static cgf__rect cgf__block_rect(const cgf__grid *grid, uint32_t bx, uint32_t by, uint32_t width, uint32_t height) {
    cgf__rect r;
    uint32_t size = (uint32_t)1 << grid->log2;
    r.x0 = bx * size;
    r.y0 = by * size;
    r.x1 = r.x0 + size < width ? r.x0 + size : width;
    r.y1 = r.y0 + size < height ? r.y0 + size : height;
    return r;
}

static void cgf__find_unchanged_blocks(
    const cgf__grid *grid, uint32_t width, uint32_t height,
    const uint16_t *cur, const uint16_t *prev, uint8_t *skip
) {
    uint32_t bx, by, y;
    for (by = 0; by < grid->rows; ++by) {
        for (bx = 0; bx < grid->cols; ++bx) {
            cgf__rect r = cgf__block_rect(grid, bx, by, width, height);
            uint8_t same = 1;

            for (y = r.y0; y < r.y1; ++y) {
                size_t offset = (size_t)y * width + r.x0;

                if (memcmp(cur + offset, prev + offset, (size_t)(r.x1 - r.x0) * sizeof(uint16_t)) != 0) {
                    same = 0;
                    break;
                }
            }

            skip[(size_t)by * grid->cols + bx] = same;
        }
    }
}

static void cgf__copy_skipped_blocks(
    const cgf__grid *grid, uint32_t width, uint32_t height,
    const uint16_t *prev, uint16_t *cur, const uint8_t *skip
) {
    uint32_t bx, by, y;
    for (by = 0; by < grid->rows; ++by) {
        for (bx = 0; bx < grid->cols; ++bx) {
            cgf__rect r;
            if (!skip[(size_t)by * grid->cols + bx])
                continue;
            
            r = cgf__block_rect(grid, bx, by, width, height);
            for (y = r.y0; y < r.y1; ++y) {
                size_t offset = (size_t)y * width + r.x0;
                memcpy(cur + offset, prev + offset, (size_t)(r.x1 - r.x0) * sizeof(uint16_t));
            }
        }
    }
}

typedef struct cgf__frame_state {
    uint8_t *mode;
    uint8_t *skip;
    uint8_t *prev_skip;
    cgf__grid grid;
} cgf__frame_state;

static void cgf__frame_state_free(cgf__frame_state *fs) {
    cgf__free_if(fs->mode);
    cgf__free_if(fs->skip);
    cgf__free_if(fs->prev_skip);
    memset(fs, 0, sizeof(*fs));
}

static int cgf__frame_state_init(cgf__frame_state *fs, uint32_t width, uint32_t height, unsigned block_log2) {
    memset(fs, 0, sizeof(*fs));
    fs->grid        = cgf__make_grid(width, height, block_log2);
    fs->mode        = (uint8_t *)cgf__zalloc((size_t)width * height);
    fs->skip        = (uint8_t *)cgf__zalloc(fs->grid.count);
    fs->prev_skip   = (uint8_t *)cgf__zalloc(fs->grid.count);

    if (!fs->mode || !fs->skip || !fs->prev_skip) {
        cgf__frame_state_free(fs);
        return 0;
    }

    return 1;
}

static void cgf__frame_begin(cgf__codec *c, cgf__frame_state *fs, int key) {
    if (key) {
        cgf__codec_reset(c);
        memset(fs->prev_skip, 0, fs->grid.count);
    }
}

static void cgf__frame_end(cgf__frame_state *fs, int key) {
    if (!key && fs->grid.log2 > 0)
        memcpy(fs->prev_skip, fs->skip, fs->grid.count);
    else
        memset(fs->prev_skip, 0, fs->grid.count);
}

typedef struct cgf__neighbors {
    uint32_t previous;
    uint32_t w, n, ne, nw;
    unsigned mode_w, mode_n;
} cgf__neighbors;

static cgf__neighbors cgf__gather_neighbors(
    const uint16_t *cur, const uint16_t *prev, const uint8_t *mode,
    uint32_t width, uint32_t x, uint32_t y
) {
    cgf__neighbors nb;
    size_t i = (size_t)y * width + x;

    if (y) {
        nb.n        = cur[i - width];
        nb.w        = x ? cur[i - 1] : nb.n;
        nb.nw       = x ? cur[i - width - 1] : nb.n;
        nb.ne       = x + 1 < width ? cur[i - width + 1] : nb.n;
        nb.mode_n   = mode[i - width];
        nb.mode_w   = x ? mode[i - 1] : nb.mode_n;
    } else {
        nb.w        = x ? cur[i - 1] : 0;
        nb.n        = nb.nw = nb.ne = nb.w;
        nb.mode_w   = x ? mode[i - 1] : 0;
        nb.mode_n   = nb.mode_w;
    }

    nb.previous = prev ? prev[i] : 0;
    return nb;
}

static int cgf__code_candidate_flag(
    cgf__codec *c, const cgf__neighbors *nb, int rank,
    unsigned same_as, uint32_t candidate, int bit
) {
    cgf__counter *inputs[4];
    int kind = c->inter * CGF_MAX_CANDIDATES + rank;
    size_t shape = (size_t)kind * CGF_SAME_AS_COMBINATIONS + same_as;
    size_t mask = ((size_t)1 << c->hash_bits) - 1;
    uint32_t by_value = cgf__hash2(candidate, ((uint32_t)rank << 5) | same_as);
    uint32_t by_context = cgf__hash2(
        cgf__hash2(candidate, nb->w),
        cgf__hash2(nb->n, c->inter ? nb->previous : 0x00FFFFFFu)
    );

    inputs[0]
    =   c->flag_a
    +   shape;
    inputs[1]
    =   c->flag_b
    +   (shape * CGF_MODE_COMBINATIONS + nb->mode_w)
    *   CGF_MODE_COMBINATIONS
    +   nb->mode_n;
    inputs[2]
    =   c->flag_c
    +   (by_value & mask);
    inputs[3]
    =   c->flag_d
    +   (cgf__hash2(by_context, (uint32_t)rank) & mask);

    return cgf__code_bit(c, inputs, 4, CGF_SET_FLAG + kind, bit);
}

static uint32_t cgf__code_index(cgf__codec *c, const cgf__neighbors *nb, uint32_t value) {
    uint32_t node = 1;
    unsigned depth;
    uint32_t extra = c->inter ? nb->previous : nb->ne;
    uint32_t hash_w     = cgf__hash2(nb->w, CGF_SALT_W);
    uint32_t hash_n     = cgf__hash2(nb->n, CGF_SALT_N);
    uint32_t hash_wn    = cgf__hash2(cgf__hash2(nb->w, nb->n), CGF_SALT_WN);
    uint32_t hash_extra = cgf__hash2(extra, CGF_SALT_EXTRA + (uint32_t)c->inter);

    for (depth = 0; depth < c->bits; ++depth) {
        cgf__counter *inputs[5];
        int bit = c->rc.encoding ? (int)((value >> (c->bits - 1 - depth)) & 1) : 0;
        int set = CGF_SET_ESCAPE + c->inter * 16 + (int)(depth < 15 ? depth : 15);

        inputs[0] = c->index_order0 + node;
        inputs[1] = cgf__hashed(c, c->index_w, hash_w, node);
        inputs[2] = cgf__hashed(c, c->index_n, hash_n, node);
        inputs[3] = cgf__hashed(c, c->index_wn, hash_wn, node);
        inputs[4] = cgf__hashed(c, c->index_extra, hash_extra, node);

        bit = cgf__code_bit(c, inputs, 5, set, bit);
        node = (node << 1) | (uint32_t)bit;
    }

    value = node - ((uint32_t)1 << c->bits);
    if (value >= c->colors) {
        c->rc.error = 1;
        value = 0;
    }

    return value;
}

static int cgf__build_candidates(const cgf__codec *c, const cgf__neighbors *nb, uint32_t *values, unsigned *same_as) {
    uint32_t source_value[CGF_MAX_CANDIDATES];
    unsigned source_bit[CGF_MAX_CANDIDATES];
    int sources = 0, count = 0, s, k;

    if (c->inter) {
        source_value[sources] = nb->previous;
        source_bit[sources++] = CGF_CANDIDATE_BIT_PREVIOUS;
    }
    source_value[sources] = nb->w;
    source_bit[sources++] = CGF_CANDIDATE_BIT_W;
    source_value[sources] = nb->n;
    source_bit[sources++] = CGF_CANDIDATE_BIT_N;
    source_value[sources] = nb->ne;
    source_bit[sources++] = CGF_CANDIDATE_BIT_NE;
    source_value[sources] = nb->nw;
    source_bit[sources++] = CGF_CANDIDATE_BIT_NW;

    for (s = 0; s < sources; ++s) {
        for (k = 0; k < count; ++k) {
            if (values[k] == source_value[s]) {
                same_as[k] |= source_bit[s];
                break;
            }
        }

        if (k == count) {
            values[count] = source_value[s];
            same_as[count] = source_bit[s];
            ++count;
        }
    }

    return count;
}

static uint32_t cgf__code_pixel(cgf__codec *c, const cgf__neighbors *nb, uint32_t value, uint8_t *mode) {
    uint32_t candidates[CGF_MAX_CANDIDATES];
    unsigned same_as[CGF_MAX_CANDIDATES];
    int count = cgf__build_candidates(c, nb, candidates, same_as);
    int rank;

    for (rank = 0; rank < count; ++rank) {
        int hit = cgf__code_candidate_flag(
            c, nb, rank, same_as[rank], candidates[rank],
            c->rc.encoding ? value == candidates[rank] : 0
        );

        if (hit) {
            *mode = (uint8_t)rank;
            return candidates[rank];
        }
    }

    *mode = CGF_MODE_ESCAPE;
    return cgf__code_index(c, nb, value);
}

static void cgf__code_skip_map(cgf__codec *c, cgf__frame_state *fs) {
    const cgf__grid *grid = &fs->grid;
    uint32_t bx, by;

    for (by = 0; by < grid->rows; ++by) {
        for (bx = 0; bx < grid->cols; ++bx) {
            size_t i = (size_t)by * grid->cols + bx;
            unsigned left       = bx ? fs->skip[i - 1] : 0;
            unsigned up         = by ? fs->skip[i - grid->cols] : 0;
            unsigned up_left    = (bx && by) ? fs->skip[i - grid->cols - 1] : 0;
            unsigned up_right   = (by && bx + 1 < grid->cols) ? fs->skip[i - grid->cols + 1] : 0;
            unsigned before     = fs->prev_skip[i];
            
            cgf__counter *inputs[2];

            inputs[0] = c->skip_a + (left | (up << 1) | (before << 2));
            inputs[1] = c->skip_b + (left | (up << 1) | (up_left << 2) | (up_right << 3) | (before << 4));

            fs->skip[i] = (uint8_t)cgf__code_bit(c, inputs, 2, CGF_SET_SKIP, c->rc.encoding ? fs->skip[i] : 0);
        }
    }
}

static void cgf__code_frame(cgf__codec *c, cgf__frame_state *fs, uint16_t *cur, const uint16_t *prev) {
    const cgf__grid *grid = &fs->grid;
    uint32_t
        width   = c->width,
        height  = c->height;
    int use_skip_map = prev != NULL && grid->log2 > 0;
    uint32_t x, y;

    c->inter = prev != NULL;

    if (use_skip_map) {
        if (c->rc.encoding)
            cgf__find_unchanged_blocks(grid, width, height, cur, prev, fs->skip);
        
        cgf__code_skip_map(c, fs);

        if (!c->rc.encoding)
            cgf__copy_skipped_blocks(grid, width, height, prev, cur, fs->skip);
    }

    for (y = 0; y < height; ++y) {
        for (x = 0; x < width; ++x) {
            size_t i = (size_t)y * width + x;
            cgf__neighbors nb;

            if (use_skip_map && fs->skip[(size_t)(y >> grid->log2) * grid->cols + (x >> grid->log2)]) {
                fs->mode[i] = 0;
                continue;
            }

            nb = cgf__gather_neighbors(cur, prev, fs->mode, width, x, y);
            cur[i] = (uint16_t)cgf__code_pixel(c, &nb, cur[i], &fs->mode[i]);
        }

        if (c->rc.error) return;
    }
}

static void cgf__code_palette(cgf__codec *c, uint8_t *bytes, size_t colors, size_t entry_size) {
    size_t entry, pos;

    for (entry = 0; entry < colors; ++entry) {
        for (pos = 0; pos < entry_size; ++pos) {
            uint32_t above = entry ? bytes[(entry - 1) * entry_size + pos] : 0;
            uint32_t left = pos ? bytes[entry * entry_size + pos - 1] : 0;
            uint32_t hash_left = cgf__hash2(left, CGF_SALT_PALETTE_LEFT + (uint32_t)pos);
            uint32_t hash_above = cgf__hash2(above, CGF_SALT_PALETTE_ABOVE + (uint32_t)pos);
            uint32_t value = bytes[entry * entry_size + pos];
            uint32_t node = 1;
            
            int shift;
            for (shift = 7; shift >= 0; --shift) {
                cgf__counter *inputs[3];
                int bit = c->rc.encoding ? (int)((value >> shift) & 1) : 0;

                inputs[0] = c->palette_order0 + pos * 256 + node;
                inputs[1] = cgf__hashed(c, c->index_w, hash_left, node);
                inputs[2] = cgf__hashed(c, c->index_n, hash_above, node);
                bit = cgf__code_bit(c, inputs, 3, CGF_SET_PALETTE + (int)pos, bit);
                node = (node << 1) | (uint32_t)bit;
            }

            bytes[entry * entry_size + pos] = (uint8_t)node;
        }
    }
}

////////////////////////////////////////////////////////////
//   Container   ///////////////////////////////////
////////////////////////////////////////////

typedef struct cgf__info {
    uint16_t
        flags;
    uint32_t
        width,
        height,
        count,
        colors;
    uint8_t
        palette_format;
    uint8_t
        block_log2;
    uint32_t
        interval;
    uint32_t
        palette_bytes,
        directory_bytes,
        data_bytes;
    uint32_t
        crc;
    size_t
        palette_offset,
        directory_offset,
        data_offset;
} cgf__info;

static void cgf__write_header(const cgf__info *info, uint8_t *out) {
    memset(out, 0, CGF_HEADER_SIZE);
    memcpy(out, CGF_MAGIC, 4);

    cgf__write16(out + CGF_OFFSET_VERSION, CGF_VERSION);
    cgf__write16(out + CGF_OFFSET_FLAGS, info->flags);
    cgf__write32(out + CGF_OFFSET_WIDTH, info->width);
    cgf__write32(out + CGF_OFFSET_HEIGHT, info->height);
    cgf__write32(out + CGF_OFFSET_COUNT, info->count);
    cgf__write32(out + CGF_OFFSET_COLORS, info->colors);
    out[CGF_OFFSET_PALETTE_FORMAT] = info->palette_format;
    out[CGF_OFFSET_BLOCK_LOG2] = info->block_log2;
    cgf__write32(out + CGF_OFFSET_INTERVAL, info->interval);
    cgf__write32(out + CGF_OFFSET_PALETTE_BYTES, info->palette_bytes);
    cgf__write32(out + CGF_OFFSET_DIRECTORY_BYTES, info->directory_bytes);
    cgf__write32(out + CGF_OFFSET_DATA_BYTES, info->data_bytes);
    cgf__write32(out + CGF_OFFSET_CRC, info->crc);
}

static int cgf__parse_header(const void *data, size_t size, cgf__info *info) {
    const uint8_t *p = (const uint8_t *)data;
    uint64_t total;

    if (!p || size < CGF_HEADER_SIZE)
        return 0;
    if (memcmp(p, CGF_MAGIC, 4) != 0)
        return 0;
    if (cgf__read16(p + CGF_OFFSET_VERSION) != CGF_VERSION)
        return 0;

    info->flags             = cgf__read16(p + CGF_OFFSET_FLAGS);
    info->width             = cgf__read32(p + CGF_OFFSET_WIDTH);
    info->height            = cgf__read32(p + CGF_OFFSET_HEIGHT);
    info->count             = cgf__read32(p + CGF_OFFSET_COUNT);
    info->colors            = cgf__read32(p + CGF_OFFSET_COLORS);
    info->palette_format    = p[CGF_OFFSET_PALETTE_FORMAT];
    info->block_log2        = p[CGF_OFFSET_BLOCK_LOG2];
    info->interval          = cgf__read32(p + CGF_OFFSET_INTERVAL);
    info->palette_bytes     = cgf__read32(p + CGF_OFFSET_PALETTE_BYTES);
    info->directory_bytes   = cgf__read32(p + CGF_OFFSET_DIRECTORY_BYTES);
    info->data_bytes        = cgf__read32(p + CGF_OFFSET_DATA_BYTES);
    info->crc               = cgf__read32(p + CGF_OFFSET_CRC);

    if (!info->width || !info->height || !info->count)
        return 0;
    if (!info->colors || info->colors > CGF_MAX_COLORS)
        return 0;
    if (!cgf__palette_entry_size(info->palette_format))
        return 0;
    if (info->block_log2 > CGF_MAX_BLOCK_LOG2)
        return 0;
    if ((size_t)info->width > CGF_MAX_PIXELS / info->height)
        return 0;

    total
    =   (uint64_t)CGF_HEADER_SIZE
    +   info->palette_bytes
    +   info->directory_bytes
    +   info->data_bytes;
    if (total > size) return 0;

    info->palette_offset = CGF_HEADER_SIZE;
    info->directory_offset
    =   info->palette_offset
    +   info->palette_bytes;
    info->data_offset
    =   info->directory_offset
    +   info->directory_bytes;

    return 1;
}

static int cgf__crc_matches(const void *data, const cgf__info *info) {
    return cgf__file_crc((const uint8_t *)data, info->data_offset + info->data_bytes)
        == info->crc;
}


static int cgf__read_directory(const uint8_t *file, const cgf__info *info, size_t **offsets_out, uint32_t **durations_out) {
    const uint8_t *dir = file + info->directory_offset;
    size_t
        pos     = 0,
        total   = 0,
        i;
    size_t *offsets;
    uint32_t *durations;
    uint32_t value;

    if (info->count > info->directory_bytes)
        return 0;
    
    offsets     = (size_t *)CGF_MALLOC(((size_t)info->count + 1) * sizeof(size_t));
    durations   = (uint32_t *)CGF_MALLOC((size_t)info->count * sizeof(uint32_t));
    if (!offsets || !durations)
        goto fail;

    if (info->flags & CGF_FLAG_UNIFORM_DURATION) {
        if (!cgf__get_varint(dir, info->directory_bytes, &pos, &value))
            goto fail;

        for (i = 0; i < info->count; ++i) {
            durations[i] = value;
        }
    } else {
        for (i = 0; i < info->count; ++i) {
            if (!cgf__get_varint(dir, info->directory_bytes, &pos, &durations[i]))
                goto fail;
        }
    }

    for (i = 0; i < info->count; ++i) {
        if (!cgf__get_varint(dir, info->directory_bytes, &pos, &value))
            goto fail;
        if (value > info->data_bytes - total)
            goto fail;
        
        offsets[i] = total;
        total += value;
    }

    offsets[info->count] = total;
    if (pos != info->directory_bytes || total != info->data_bytes)
        goto fail;

    *offsets_out = offsets;
    *durations_out = durations;
    return 1;

fail:
    cgf__free_if(offsets);
    cgf__free_if(durations);
    return 0;
}

////////////////////////////////////////////////////////////
//   Decoder   /////////////////////////////////////
////////////////////////////////////////////

typedef struct cgf__decoder {
    cgf__info info;
    cgf__codec *codec;
    cgf__frame_state state;
    uint32_t *palette;
    uint16_t *cur, *prev;
    size_t *offsets;
    uint32_t *durations;
    size_t pixels;
} cgf__decoder;

static void cgf__decoder_close(cgf__decoder *d) {
    cgf__codec_free(d->codec);
    cgf__frame_state_free(&d->state);
    cgf__free_if(d->palette);
    cgf__free_if(d->cur);
    cgf__free_if(d->prev);
    cgf__free_if(d->offsets);
    cgf__free_if(d->durations);

    memset(d, 0, sizeof(*d));
}

static int cgf__decode_palette(cgf__decoder *d, const uint8_t *file) {
    const cgf__info *info = &d->info;
    size_t entry_size = cgf__palette_entry_size(info->palette_format);
    uint8_t *bytes = (uint8_t *)cgf__zalloc((size_t)info->colors * entry_size);
    uint32_t i;

    if (!bytes) return 0;
    
    cgf__rc_begin_decode(&d->codec->rc, file + info->palette_offset, info->palette_bytes);
    cgf__code_palette(d->codec, bytes, info->colors, entry_size);

    for (i = 0; i < info->colors; ++i) {
        d->palette[i] = cgf__read_palette_color(bytes + (size_t)i * entry_size, info->palette_format);
    }

    CGF_FREE(bytes);
    cgf__codec_reset(d->codec);

    return 1;
}

static int cgf__decoder_open(cgf__decoder *d, const void *data, size_t size, int check_crc) {
    const uint8_t *file = (const uint8_t *)data;
    const cgf__info *info;

    memset(d, 0, sizeof(*d));
    if (!cgf__parse_header(data, size, &d->info))
        return 0;
    
    info = &d->info;
    if (check_crc && !cgf__crc_matches(data, info))
        return 0;

    d->pixels   = (size_t)info->width * info->height;
    d->cur      = (uint16_t *)cgf__zalloc(d->pixels * sizeof(uint16_t));
    d->prev     = (uint16_t *)cgf__zalloc(d->pixels * sizeof(uint16_t));
    d->palette  = (uint32_t *)CGF_MALLOC((size_t)info->colors * sizeof(uint32_t));
    d->codec    = cgf__codec_new(info->width, info->height, info->colors);

    if (!d->cur || !d->prev || !d->palette || !d->codec)
        goto fail;
    if (!cgf__frame_state_init(&d->state, info->width, info->height, info->block_log2))
        goto fail;
    if (!cgf__read_directory(file, info, &d->offsets, &d->durations))
        goto fail;
    if (!cgf__decode_palette(d, file))
        goto fail;
    
    return 1;

fail:
    cgf__decoder_close(d);
    return 0;
}

static int cgf__decoder_frame(cgf__decoder *d, const uint8_t *file, uint32_t frame) {
    const cgf__info *info = &d->info;
    int key = cgf__is_key(frame, info->interval);

    cgf__frame_begin(d->codec, &d->state, key);
    
    if (info->colors > 1) {
        const uint8_t *coded = file + info->data_offset + d->offsets[frame];
        size_t coded_size = d->offsets[frame + 1] - d->offsets[frame];

        cgf__rc_begin_decode(&d->codec->rc, coded, coded_size);
        cgf__code_frame(d->codec, &d->state, d->cur, key ? NULL : d->prev);

        if (d->codec->rc.error)
            return 0;
    }

    cgf__frame_end(&d->state, key);

    return 1;
}

static void cgf__decoder_advance(cgf__decoder *d) {
    uint16_t *swap = d->cur;
    d->cur = d->prev;
    d->prev = swap;
}

static int cgf__expand_frame(const cgf__decoder *d, uint32_t *out) {
    size_t i;

    for (i = 0; i < d->pixels; ++i) {
        uint32_t index = d->cur[i];
        if (index >= d->info.colors)
            return 0;
        
        out[i] = d->palette[index];
    }

    return 1;
}

////////////////////////////////////////////////////////////
//   Encoder   /////////////////////////////////////
////////////////////////////////////////////

typedef struct cgf__color_count {
    size_t count;
    uint32_t index;
} cgf__color_count;

static int cgf__compare_color_counts(const void *a, const void *b) {
    const cgf__color_count *x = (const cgf__color_count *)a;
    const cgf__color_count *y = (const cgf__color_count *)b;

    if (x->count != y->count)
        return x->count > y->count ? -1 : 1;
    
    return x->index < y->index ? -1 : (x->index > y->index);
}

static void cgf__sort_by_frequency(
    uint16_t *indices, size_t pixel_count,
    const uint32_t *first_seen, cgf__color_count *counts,
    uint32_t colors, uint32_t *sorted, uint16_t *rank
) {
    uint32_t k;
    size_t i;
    qsort(counts, colors, sizeof(cgf__color_count), cgf__compare_color_counts);
    
    for (k = 0; k < colors; ++k) {
        sorted[k] = first_seen[counts[k].index];
        rank[counts[k].index] = (uint16_t)k;
    }

    for (i = 0; i < pixel_count; ++i) {
        indices[i] = rank[indices[i]];
    }
}

static int cgf__make_indices(const cgf_image *image, uint32_t **palette_out, uint32_t *colors_out, uint16_t **indices_out) {
    const size_t table_size = (size_t)1 << 18;
    size_t
        pixel_count,
        i;
    uint32_t
        *table      = NULL,
        *first_seen = NULL,
        *sorted     = NULL;
    uint16_t
        *indices    = NULL,
        *rank       = NULL;
    cgf__color_count
        *counts     = NULL;
    uint32_t
        colors      = 0,
        current     = 0;

    pixel_count = (size_t)image->width * image->height;
    if (pixel_count > SIZE_MAX / image->count)
        return 0;
    
    pixel_count *= image->count;
    if (pixel_count > SIZE_MAX / sizeof(uint32_t))
        return 0;

    table       = (uint32_t *)CGF_MALLOC(table_size * sizeof(uint32_t));
    first_seen  = (uint32_t *)CGF_MALLOC(CGF_MAX_COLORS * sizeof(uint32_t));
    counts      = (cgf__color_count *)CGF_MALLOC(CGF_MAX_COLORS * sizeof(cgf__color_count));
    sorted      = (uint32_t *)CGF_MALLOC(CGF_MAX_COLORS * sizeof(uint32_t));
    rank        = (uint16_t *)CGF_MALLOC(CGF_MAX_COLORS * sizeof(uint16_t));
    indices     = (uint16_t *)CGF_MALLOC(pixel_count * sizeof(uint16_t));

    if (!table
    ||  !first_seen
    ||  !counts
    ||  !sorted
    ||  !rank
    ||  !indices
    ) goto fail;

    memset(table, 0, table_size * sizeof(uint32_t));

    for (i = 0; i < pixel_count; ++i) {
        uint32_t color = image->pixels[i];

        if (i == 0 || color != image->pixels[i - 1]) {
            size_t slot = cgf__hash(color) & (table_size - 1);

            while (table[slot] && first_seen[table[slot] - 1] != color) {
                slot = (slot + 1) & (table_size - 1);
            }

            if (!table[slot]) {
                if (colors >= CGF_MAX_COLORS) goto fail;
                first_seen[colors] = color;
                counts[colors].count = 0;
                counts[colors].index = colors;
                table[slot] = colors + 1;
                ++colors;
            }

            current = table[slot] - 1;
        }
        counts[current].count++;
        indices[i] = (uint16_t)current;
    }

    cgf__sort_by_frequency(indices, pixel_count, first_seen, counts, colors, sorted, rank);
    CGF_FREE(table);
    CGF_FREE(first_seen);
    CGF_FREE(counts);
    CGF_FREE(rank);
    *palette_out = sorted;
    *colors_out = colors;
    *indices_out = indices;
    return 1;

fail:
    cgf__free_if(table);
    cgf__free_if(first_seen);
    cgf__free_if(counts);
    cgf__free_if(sorted);
    cgf__free_if(rank);
    cgf__free_if(indices);
    return 0;
}

static unsigned cgf__block_log2(uint32_t block_size) {
    unsigned log2 = 0;
    if (!block_size) block_size = (uint32_t)1 << CGF_DEFAULT_BLOCK_LOG2;
    while (log2 < CGF_MAX_BLOCK_LOG2 && ((uint32_t)2 << log2) <= block_size) ++log2;
    return log2;
}

static int cgf__durations_uniform(const cgf_image *image) {
    uint32_t frame;
    if (!image->durations) return 1;
    for (frame = 1; frame < image->count; ++frame)
        if (image->durations[frame] != image->durations[0]) return 0;
    return 1;
}

typedef struct cgf__encoder {
    const cgf_image *image;
    uint8_t palette_format;
    unsigned block_log2;
    uint32_t interval;
    int uniform_durations;
    size_t pixels;

    uint32_t *palette;
    uint32_t colors;
    uint16_t *indices;

    cgf__codec *codec;
    cgf__frame_state state;
    size_t *frame_sizes;

    cgf__buffer palette_block;
    cgf__buffer directory_block;
    cgf__buffer frame_data;
} cgf__encoder;

static void cgf__encoder_free(cgf__encoder *e) {
    cgf__codec_free(e->codec);
    cgf__frame_state_free(&e->state);
    cgf__free_if(e->palette);
    cgf__free_if(e->indices);
    cgf__free_if(e->frame_sizes);
    cgf__free_if(e->palette_block.data);
    cgf__free_if(e->directory_block.data);
    cgf__free_if(e->frame_data.data);

    memset(e, 0, sizeof(*e));
}

static int cgf__encoder_init(cgf__encoder *e, const cgf_image *image, const cgf_options *options) {
    memset(e, 0, sizeof(*e));
    if (!image
    ||  !image->pixels
    ||  !image->width
    ||  !image->height
    ||  !image->count
    ) return 0;

    if (!cgf__palette_entry_size(options->palette_format))
        return 0;
    if (image->width > CGF_MAX_PIXELS / image->height)
        return 0;

    e->image = image;
    e->palette_format = options->palette_format;
    e->pixels = (size_t)image->width * image->height;
    e->block_log2 = cgf__block_log2(options->block_size);
    e->uniform_durations = cgf__durations_uniform(image);
    e->interval = (!image->sequenced || !options->enable_frame_delta) ? 1 : options->keyframe_interval;

    if (!cgf__make_indices(image, &e->palette, &e->colors, &e->indices))
        return 0;
    e->codec = cgf__codec_new(image->width, image->height, e->colors);
    if (!e->codec)
        return 0;
    if (!cgf__frame_state_init(&e->state, image->width, image->height, e->block_log2))
        return 0;
    
    e->frame_sizes = (size_t *)CGF_MALLOC((size_t)image->count * sizeof(size_t));
    return e->frame_sizes != NULL;
}

static int cgf__encode_palette(cgf__encoder *e) {
    size_t entry_size = cgf__palette_entry_size(e->palette_format);
    uint8_t *bytes = (uint8_t *)CGF_MALLOC((size_t)e->colors * entry_size);
    uint32_t i;
    int ok;

    if (!bytes) return 0;

    for (i = 0; i < e->colors; ++i) {
        cgf__write_palette_color(bytes + (size_t)i * entry_size, e->palette[i], e->palette_format);
    }

    cgf__rc_begin_encode(&e->codec->rc, &e->palette_block);
    cgf__code_palette(e->codec, bytes, e->colors, entry_size);
    cgf__rc_end_encode(&e->codec->rc);
    ok = !e->codec->rc.error;
    CGF_FREE(bytes);
    cgf__codec_reset(e->codec);

    return ok;
}

static int cgf__encode_frames(cgf__encoder *e) {
    uint32_t frame;

    for (frame = 0; frame < e->image->count; ++frame) {
        uint16_t *cur = e->indices + (size_t)frame * e->pixels;
        int key = cgf__is_key(frame, e->interval);
        size_t start = e->frame_data.size;

        cgf__frame_begin(e->codec, &e->state, key);
        if (e->colors > 1) {
            cgf__rc_begin_encode(&e->codec->rc, &e->frame_data);
            cgf__code_frame(e->codec, &e->state, cur, key ? NULL : cur - e->pixels);
            cgf__rc_end_encode(&e->codec->rc);
            if (e->codec->rc.error)
                return 0;
        }

        cgf__frame_end(&e->state, key);
        e->frame_sizes[frame] = e->frame_data.size - start;
    }
    return 1;
}

static int cgf__encode_directory(cgf__encoder *e) {
    const cgf_image *image = e->image;
    uint32_t frame;

    if (e->uniform_durations) {
        if (!cgf__put_varint(&e->directory_block, image->durations ? image->durations[0] : CGF_DEFAULT_DURATION))
            return 0;
    } else {
        for (frame = 0; frame < image->count; ++frame) {
            if (!cgf__put_varint(&e->directory_block, image->durations[frame]))
                return 0;
        }
    }

    for (frame = 0; frame < image->count; ++frame) {
        if (!cgf__put_varint(&e->directory_block, (uint32_t)e->frame_sizes[frame]))
            return 0;
    }

    return 1;
}

static int cgf__assemble(const cgf__encoder *e, cgf__buffer *out) {
    cgf__info info;

    if (e->palette_block.size > UINT32_MAX
    ||  e->directory_block.size > UINT32_MAX
    ||  e->frame_data.size > UINT32_MAX
    ) return 0;

    memset(&info, 0, sizeof(info));
    info.flags = (uint16_t)((e->image->sequenced ? CGF_FLAG_SEQUENCED : 0) | (e->uniform_durations ? CGF_FLAG_UNIFORM_DURATION : 0));
    info.width = e->image->width;
    info.height = e->image->height;
    info.count = e->image->count;
    info.colors = e->colors;
    info.palette_format = e->palette_format;
    info.block_log2 = (uint8_t)e->block_log2;
    info.interval = e->interval;
    info.palette_bytes = (uint32_t)e->palette_block.size;
    info.directory_bytes = (uint32_t)e->directory_block.size;
    info.data_bytes = (uint32_t)e->frame_data.size;

    if (!cgf__reserve(out, CGF_HEADER_SIZE + e->palette_block.size + e->directory_block.size + e->frame_data.size))
        return 0;
    out->size = CGF_HEADER_SIZE;
    if (!cgf__append(out, e->palette_block.data, e->palette_block.size)
    ||  !cgf__append(out, e->directory_block.data, e->directory_block.size)
    ||  !cgf__append(out, e->frame_data.data, e->frame_data.size)
    ) return 0;

    cgf__write_header(&info, out->data);
    info.crc = cgf__file_crc(out->data, out->size);
    cgf__write32(out->data + CGF_OFFSET_CRC, info.crc);
    
    return 1;
}

////////////////////////////////////////////////////////////
//   API   /////////////////////////////////////////
////////////////////////////////////////////

cgf_options cgf_default_options(void) {
    cgf_options options;
    memset(&options, 0, sizeof(options));
    options.block_size = 0;
    options.enable_frame_delta = 1;
    options.palette_format = CGF_PALETTE_RGBA8888;
    options.keyframe_interval = 0;
    return options;
}

cgf_image *cgf_create(uint32_t width, uint32_t height, uint32_t count, int sequenced) {
    cgf_image *image;
    size_t frame_pixels, total_pixels;
    uint32_t i;

    if (!width || !height || !count)
        return NULL;
    if ((size_t)width > SIZE_MAX / height)
        return NULL;
    frame_pixels = (size_t)width * height;
    if (frame_pixels > SIZE_MAX / count)
        return NULL;
    total_pixels = frame_pixels * count;
    if (total_pixels > SIZE_MAX / sizeof(uint32_t))
        return NULL;

    image = (cgf_image *)cgf__zalloc(sizeof(cgf_image));
    if (!image) return NULL;
    image->pixels = (uint32_t *)cgf__zalloc(total_pixels * sizeof(uint32_t));
    image->durations = (uint32_t *)CGF_MALLOC((size_t)count * sizeof(uint32_t));
    if (!image->pixels || !image->durations) {
        cgf_free(image);
        return NULL;
    }
    for (i = 0; i < count; ++i) {
        image->durations[i] = CGF_DEFAULT_DURATION;
    }
    image->width = width;
    image->height = height;
    image->count = count;
    image->sequenced = sequenced ? 1 : 0;

    return image;
}

void cgf_free(cgf_image *image) {
    if (!image) return;
    cgf__free_if(image->pixels);
    cgf__free_if(image->durations);
    CGF_FREE(image);
}

void cgf_free_memory(void *data) {
    cgf__free_if(data);
}

int cgf_save_memory(const cgf_image *image, const cgf_options *options, void **data, size_t *size) {
    cgf_options defaults;
    cgf__encoder encoder;
    cgf__buffer out = {NULL, 0, 0};
    int ok;

    if (!data || !size) return 0;
    *data = NULL;
    *size = 0;
    if (!options) {
        defaults = cgf_default_options();
        options = &defaults;
    }

    ok
    =   cgf__encoder_init(&encoder, image, options)
    &&  cgf__encode_palette(&encoder)
    &&  cgf__encode_frames(&encoder)
    &&  cgf__encode_directory(&encoder)
    &&  cgf__assemble(&encoder, &out);

    cgf__encoder_free(&encoder);

    if (!ok) {
        cgf__free_if(out.data);
        return 0;
    }
    *data = out.data;
    *size = out.size;
    return 1;
}

int cgf_verify_memory(const void *data, size_t size) {
    cgf__info info;
    return cgf__parse_header(data, size, &info) && cgf__crc_matches(data, &info);
}

int cgf_load_frame_memory(const void *data, size_t size, uint32_t frame, uint32_t *pixels, size_t pixel_capacity, cgf_frame_info *info) {
    cgf__decoder d;
    uint32_t first, f;
    int key, ok = 0;

    if (!cgf__decoder_open(&d, data, size, 0))
        return 0;
    if (frame >= d.info.count
    ||  !pixels
    ||  pixel_capacity < d.pixels
    ) goto done;

    first = d.info.interval ? frame - frame % d.info.interval : 0;
    for (f = first; f <= frame; ++f) {
        if (!cgf__decoder_frame(&d, (const uint8_t *)data, f))
            goto done;
        if (f != frame)
            cgf__decoder_advance(&d);
    }

    if (!cgf__expand_frame(&d, pixels))
        goto done;

    if (info) {
        key = cgf__is_key(frame, d.info.interval);
        info->duration = d.durations[frame];
        info->compressed_size = (uint32_t)(d.offsets[frame + 1] - d.offsets[frame]);
        info->decoded_size = (uint32_t)(d.pixels * sizeof(uint32_t));
        info->compression = CGF_CODEC_CM;
        info->delta = key ? 0 : 1;
        info->keyframe = key ? 1 : 0;
    }

    ok = 1;

done:
    cgf__decoder_close(&d);
    return ok;
}

cgf_image *cgf_load_memory(const void *data, size_t size) {
    cgf__decoder d;
    cgf_image *image = NULL;
    uint32_t frame;

    if (!cgf__decoder_open(&d, data, size, 1))
        return NULL;
    image = cgf_create(d.info.width, d.info.height, d.info.count, (d.info.flags & CGF_FLAG_SEQUENCED) ? 1 : 0);
    if (!image) goto fail;

    for (frame = 0; frame < d.info.count; ++frame) {
        if (!cgf__decoder_frame(&d, (const uint8_t *)data, frame))
            goto fail;
        if (!cgf__expand_frame(&d, image->pixels + (size_t)frame * d.pixels))
            goto fail;
        
        image->durations[frame] = d.durations[frame];
        cgf__decoder_advance(&d);
    }
    cgf__decoder_close(&d);

    return image;

fail:
    cgf_free(image);
    cgf__decoder_close(&d);
    return NULL;
}

int cgf_save(const char *filename, const cgf_image *image, const cgf_options *options) {
    void *data = NULL;
    size_t size = 0;
    FILE *file;
    int ok = 0;

    if (!filename
    ||  !cgf_save_memory(image, options, &data, &size)
    ) return 0;

    file = fopen(filename, "wb");
    if (file) {
        ok = fwrite(data, 1, size, file) == size;

        if (fclose(file) != 0)
            ok = 0;
    }

    cgf_free_memory(data);

    return ok;
}

cgf_image *cgf_load(const char *filename) {
    FILE *file;
    long file_size;
    void *data;
    cgf_image *image;

    if (!filename) return NULL;
    file = fopen(filename, "rb");
    if (!file) return NULL;
    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        return NULL;
    }

    file_size = ftell(file);
    if (file_size < 0 || fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return NULL;
    }

    data = CGF_MALLOC(file_size ? (size_t)file_size : 1);
    if (!data) {
        fclose(file);
        return NULL;
    }

    if (fread(data, 1, (size_t)file_size, file) != (size_t)file_size) {
        CGF_FREE(data);
        fclose(file);
        return NULL;
    }

    fclose(file);
    image = cgf_load_memory(data, (size_t)file_size);
    CGF_FREE(data);
    return image;
}

#endif /* CGF_IMPLEMENTATION */