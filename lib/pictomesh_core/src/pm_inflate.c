/**
 * Clean, self-contained RFC 1951 Raw DEFLATE Inflater (zero malloc, hard output cap).
 *
 * Implements all three RFC 1951 block types:
 *  - BTYPE=00: stored (uncompressed) blocks
 *  - BTYPE=01: fixed Huffman codes
 *  - BTYPE=10: dynamic Huffman codes
 *
 * Uses the caller's output buffer (<= 2,048 B) directly as the LZ77 lookback window.
 */
#include "pm_inflate.h"
#include <string.h>

#define PM_MAXBITS   15
#define PM_MAXLCODES 286
#define PM_MAXDCODES 30
#define PM_MAXCODES  (PM_MAXLCODES + PM_MAXDCODES)
#define PM_FIXLCODES 288

typedef struct {
    int16_t count[PM_MAXBITS + 1];
    int16_t *symbol;
} pm_huff_t;

typedef struct {
    const uint8_t *in;
    size_t in_len;
    size_t in_pos;
    uint32_t bitbuf;
    int bitcnt;

    uint8_t *out;
    size_t out_cap;
    size_t out_pos;
} pm_inf_state_t;

static int pm_bits(pm_inf_state_t *s, int need, uint32_t *val_out) {
    uint32_t val = s->bitbuf;
    while (s->bitcnt < need) {
        if (s->in_pos >= s->in_len) {
            return -1;
        }
        val |= ((uint32_t)s->in[s->in_pos++]) << s->bitcnt;
        s->bitcnt += 8;
    }
    s->bitbuf = val >> need;
    s->bitcnt -= need;
    *val_out = val & ((1u << need) - 1u);
    return 0;
}

static int pm_huff_construct(pm_huff_t *h, const int16_t *length, int n) {
    int16_t offs[PM_MAXBITS + 1];
    int len, left, sym;

    for (len = 0; len <= PM_MAXBITS; len++) {
        h->count[len] = 0;
    }
    for (sym = 0; sym < n; sym++) {
        if (length[sym] < 0 || length[sym] > PM_MAXBITS) {
            return -1;
        }
        h->count[length[sym]]++;
    }
    if (h->count[0] == n) {
        return 0; /* All zero-length codes */
    }

    /* Check for over-subscribed or incomplete set of lengths */
    left = 1;
    for (len = 1; len <= PM_MAXBITS; len++) {
        left <<= 1;
        left -= h->count[len];
        if (left < 0) {
            return -1; /* Over-subscribed */
        }
    }

    offs[1] = 0;
    for (len = 1; len < PM_MAXBITS; len++) {
        offs[len + 1] = (int16_t)(offs[len] + h->count[len]);
    }
    for (sym = 0; sym < n; sym++) {
        if (length[sym] != 0) {
            h->symbol[offs[length[sym]]++] = (int16_t)sym;
        }
    }
    return left; /* 0 = complete, >0 = incomplete (allowed for single-code dist tree) */
}

static int pm_huff_decode(pm_inf_state_t *s, const pm_huff_t *h) {
    int code = 0;
    int first = 0;
    int index = 0;
    int len;

    for (len = 1; len <= PM_MAXBITS; len++) {
        uint32_t bit = 0;
        if (pm_bits(s, 1, &bit) != 0) {
            return -1;
        }
        code |= (int)bit;
        int count = h->count[len];
        if (code - count < first) {
            return h->symbol[index + (code - first)];
        }
        index += count;
        first += count;
        first <<= 1;
        code <<= 1;
    }
    return -1;
}

static pm_status_t pm_decode_codes(
    pm_inf_state_t *s,
    const pm_huff_t *lencode,
    const pm_huff_t *distcode
) {
    static const uint16_t lens[29] = {
        3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
        35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258
    };
    static const uint8_t lext[29] = {
        0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
        3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0
    };
    static const uint16_t dists[30] = {
        1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
        257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145,
        8193, 12289, 16385, 24577
    };
    static const uint8_t dext[30] = {
        0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
        7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13
    };

    for (;;) {
        int sym = pm_huff_decode(s, lencode);
        if (sym < 0) {
            return PM_ERR_DEFLATE;
        }
        if (sym < 256) {
            if (s->out_pos >= s->out_cap) {
                return PM_ERR_DEFLATE_CAP;
            }
            s->out[s->out_pos++] = (uint8_t)sym;
        } else if (sym == 256) {
            return PM_OK; /* End of block */
        } else {
            uint32_t extra = 0;
            sym -= 257;
            if (sym >= 29) {
                return PM_ERR_DEFLATE;
            }
            if (lext[sym] > 0 && pm_bits(s, lext[sym], &extra) != 0) {
                return PM_ERR_DEFLATE;
            }
            size_t len = (size_t)lens[sym] + (size_t)extra;

            int dsym = pm_huff_decode(s, distcode);
            if (dsym < 0 || dsym >= 30) {
                return PM_ERR_DEFLATE;
            }
            extra = 0;
            if (dext[dsym] > 0 && pm_bits(s, dext[dsym], &extra) != 0) {
                return PM_ERR_DEFLATE;
            }
            size_t dist = (size_t)dists[dsym] + (size_t)extra;
            if (dist == 0 || dist > s->out_pos) {
                return PM_ERR_DEFLATE; /* Lookback before start of stream */
            }
            if (s->out_pos + len > s->out_cap) {
                return PM_ERR_DEFLATE_CAP;
            }
            while (len--) {
                s->out[s->out_pos] = s->out[s->out_pos - dist];
                s->out_pos++;
            }
        }
    }
}

static pm_status_t pm_block_stored(pm_inf_state_t *s) {
    /* Discard partial byte */
    s->bitbuf = 0;
    s->bitcnt = 0;
    if (s->in_pos + 4 > s->in_len) {
        return PM_ERR_DEFLATE;
    }
    uint16_t len = (uint16_t)(s->in[s->in_pos] | ((uint16_t)s->in[s->in_pos + 1] << 8));
    uint16_t nlen = (uint16_t)(s->in[s->in_pos + 2] | ((uint16_t)s->in[s->in_pos + 3] << 8));
    s->in_pos += 4;
    if ((uint16_t)(len ^ 0xFFFFu) != nlen) {
        return PM_ERR_DEFLATE;
    }
    if (s->in_pos + len > s->in_len) {
        return PM_ERR_DEFLATE;
    }
    if (s->out_pos + len > s->out_cap) {
        return PM_ERR_DEFLATE_CAP;
    }
    if (len > 0) {
        memcpy(s->out + s->out_pos, s->in + s->in_pos, len);
        s->in_pos += len;
        s->out_pos += len;
    }
    return PM_OK;
}

static pm_status_t pm_block_fixed(pm_inf_state_t *s) {
    int16_t lengths[PM_FIXLCODES];
    int16_t lensym[PM_FIXLCODES];
    int16_t distsym[PM_MAXDCODES];
    pm_huff_t lencode, distcode;
    int i;

    for (i = 0; i < 144; i++) lengths[i] = 8;
    for (; i < 256; i++)      lengths[i] = 9;
    for (; i < 280; i++)      lengths[i] = 7;
    for (; i < PM_FIXLCODES; i++) lengths[i] = 8;
    lencode.symbol = lensym;
    if (pm_huff_construct(&lencode, lengths, PM_FIXLCODES) < 0) {
        return PM_ERR_DEFLATE;
    }

    for (i = 0; i < PM_MAXDCODES; i++) lengths[i] = 5;
    distcode.symbol = distsym;
    if (pm_huff_construct(&distcode, lengths, PM_MAXDCODES) < 0) {
        return PM_ERR_DEFLATE;
    }

    return pm_decode_codes(s, &lencode, &distcode);
}

static pm_status_t pm_block_dynamic(pm_inf_state_t *s) {
    static const uint8_t order[19] = {
        16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15
    };
    uint32_t nlen_u = 0, ndist_u = 0, ncode_u = 0;
    if (pm_bits(s, 5, &nlen_u) != 0 ||
        pm_bits(s, 5, &ndist_u) != 0 ||
        pm_bits(s, 4, &ncode_u) != 0) {
        return PM_ERR_DEFLATE;
    }
    int nlen = (int)nlen_u + 257;
    int ndist = (int)ndist_u + 1;
    int ncode = (int)ncode_u + 4;
    if (nlen > PM_MAXLCODES || ndist > PM_MAXDCODES) {
        return PM_ERR_DEFLATE;
    }

    int16_t lengths[PM_MAXCODES];
    int16_t lensym[PM_MAXLCODES];
    int16_t distsym[PM_MAXDCODES];
    pm_huff_t lencode, distcode;
    int idx;

    for (idx = 0; idx < ncode; idx++) {
        uint32_t v = 0;
        if (pm_bits(s, 3, &v) != 0) {
            return PM_ERR_DEFLATE;
        }
        lengths[order[idx]] = (int16_t)v;
    }
    for (; idx < 19; idx++) {
        lengths[order[idx]] = 0;
    }

    lencode.symbol = lensym;
    if (pm_huff_construct(&lencode, lengths, 19) != 0) {
        return PM_ERR_DEFLATE;
    }

    idx = 0;
    while (idx < nlen + ndist) {
        int sym = pm_huff_decode(s, &lencode);
        if (sym < 0) {
            return PM_ERR_DEFLATE;
        }
        if (sym < 16) {
            lengths[idx++] = (int16_t)sym;
        } else {
            int16_t repeat_val = 0;
            uint32_t rep = 0;
            if (sym == 16) {
                if (idx == 0 || pm_bits(s, 2, &rep) != 0) {
                    return PM_ERR_DEFLATE;
                }
                repeat_val = lengths[idx - 1];
                rep += 3;
            } else if (sym == 17) {
                if (pm_bits(s, 3, &rep) != 0) {
                    return PM_ERR_DEFLATE;
                }
                rep += 3;
            } else if (sym == 18) {
                if (pm_bits(s, 7, &rep) != 0) {
                    return PM_ERR_DEFLATE;
                }
                rep += 11;
            } else {
                return PM_ERR_DEFLATE;
            }
            if (idx + (int)rep > nlen + ndist) {
                return PM_ERR_DEFLATE;
            }
            while (rep--) {
                lengths[idx++] = repeat_val;
            }
        }
    }

    if (lengths[256] == 0) {
        return PM_ERR_DEFLATE; /* Must have end-of-block symbol */
    }

    lencode.symbol = lensym;
    int err = pm_huff_construct(&lencode, lengths, nlen);
    if (err < 0 || (err > 0 && nlen - lencode.count[0] != 1)) {
        return PM_ERR_DEFLATE;
    }

    distcode.symbol = distsym;
    err = pm_huff_construct(&distcode, lengths + nlen, ndist);
    if (err < 0 || (err > 0 && ndist - distcode.count[0] != 1)) {
        return PM_ERR_DEFLATE;
    }

    return pm_decode_codes(s, &lencode, &distcode);
}

pm_status_t pm_inflate_raw(
    const uint8_t *src,
    size_t src_len,
    uint8_t *dst,
    size_t dst_cap,
    size_t *out_len
) {
    if (!src || !dst || !out_len) {
        return PM_ERR_INVALID;
    }
    pm_inf_state_t s;
    s.in = src;
    s.in_len = src_len;
    s.in_pos = 0;
    s.bitbuf = 0;
    s.bitcnt = 0;
    s.out = dst;
    s.out_cap = dst_cap;
    s.out_pos = 0;

    uint32_t last = 0;
    do {
        uint32_t type = 0;
        if (pm_bits(&s, 1, &last) != 0 || pm_bits(&s, 2, &type) != 0) {
            return PM_ERR_DEFLATE;
        }
        pm_status_t st;
        if (type == 0) {
            st = pm_block_stored(&s);
        } else if (type == 1) {
            st = pm_block_fixed(&s);
        } else if (type == 2) {
            st = pm_block_dynamic(&s);
        } else {
            return PM_ERR_DEFLATE;
        }
        if (st != PM_OK) {
            return st;
        }
    } while (!last);

    *out_len = s.out_pos;
    return PM_OK;
}
