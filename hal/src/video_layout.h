// SPDX-License-Identifier: MIT
#pragma once
/* Validate device framing independently of its summary flags. This is not
 * a decoder: slice and entropy data remain the codec's responsibility. */
static bool annex_b(packet_t *p)
{
    const uint8_t *d = p->data;
    bool slices = false, aud = false;
    size_t i = 0;
    while (i < p->size) {
        size_t start = i;
        while (i < p->size && !d[i])
            ++i;
        if (i - start < 2 || i == p->size || d[i++] != 1 || i == p->size) return false;
        const uint8_t header = d[i++];
        if (header & 0x80) return false;
        const size_t payload = i;
        while (i + 2 < p->size && (d[i] || d[i + 1] || d[i + 2] != 1))
            ++i;
        if (i + 2 >= p->size) i = p->size;
        size_t end = i;
        while (end > payload && !d[end - 1])
            --end;
        if (end == payload) return false;
        /* first_mb_in_slice is Exp-Golomb 1 for macroblock zero.
         * These devices emit raster order, with no slice groups. */
        const bool first_mb = (d[payload] & 0x80) != 0;
        switch (header & 31) {
        case 7:
            if (slices || p->idr || end - payload < 4 || !(header & 0x60)) return false;
            p->sps = true;
            break;
        case 8:
            if (slices || p->idr || end - payload < 2 || !(header & 0x60)) return false;
            p->pps = true;
            break;
        case 5:
            if (slices || !p->sps || !p->pps || !(header & 0x60) || p->idr == first_mb) return false;
            p->idr = true;
            break;
        case 1:
            if (p->idr || slices == first_mb) return false;
            slices = true;
            break;
        case 9:
            if (aud || slices || p->idr) return false;
            aud = true;
            break;
        case 6:
        case 10:
        case 11:
        case 12:
            break;
        default:
            return false;
        }
    }
    p->key = p->idr;
    return slices || p->idr;
}

static unsigned be16(const uint8_t *p) { return (unsigned)p[0] * 256 + p[1]; }

/* The software device emits a single interleaved baseline scan. Skip
 * length-prefixed tables/metadata, never search inside them for markers. */
static bool baseline420(const uint8_t *d, size_t n, unsigned width, unsigned height)
{
    if (n < 4 || be16(d) != 0xffd8 || be16(d + n - 2) != 0xffd9) return false;
    const uint8_t *sof = NULL;
    unsigned quant = 0, dc = 0, ac = 0;
    size_t i = 2;
    while (n - i >= 4) {
        if (d[i++] != 0xff) return false;
        const unsigned marker = d[i++];
        const uint8_t *seg = d + i;
        const unsigned len = be16(seg);
        if (len < 2 || len > n - i) return false;
        i += len;
        if (marker == 0xdb) {
            for (unsigned j = 2; j < len; j += 65) {
                if (len - j < 65 || seg[j] > 3) return false;
                quant |= 1U << seg[j];
            }
        } else if (marker == 0xc4) {
            for (unsigned j = 2; j < len;) {
                if (len - j < 17) return false;
                const unsigned id = seg[j++];
                if (id & ~0x13U) return false;
                unsigned symbols = 0;
                for (unsigned k = 0; k < 16; ++k)
                    symbols += seg[j++];
                if (!symbols || symbols > 256 || symbols > len - j) return false;
                j += symbols;
                if (id & 16)
                    ac |= 1U << (id & 3);
                else
                    dc |= 1U << id;
            }
        } else if (marker == 0xc0) {
            if (sof || len != 17 || seg[2] != 8 || be16(seg + 3) != height || be16(seg + 5) != width || seg[7] != 3 ||
                seg[9] != 0x22 || seg[12] != 0x11 || seg[15] != 0x11)
                return false;
            if (seg[8] == seg[11] || seg[8] == seg[14] || seg[11] == seg[14]) return false;
            sof = seg;
        } else if (marker == 0xda) {
            if (!sof || len != 12 || seg[2] != 3 || seg[3] != sof[8] || seg[5] != sof[11] || seg[7] != sof[14] ||
                seg[9] || seg[10] != 63 || seg[11] || i >= n - 2)
                return false;
            for (unsigned k = 0; k < 3; ++k) {
                const unsigned q = sof[10 + 3 * k], tables = seg[4 + 2 * k];
                if (q > 3 || !(quant & (1U << q)) || !(dc & (1U << (tables >> 4))) || !(ac & (1U << (tables & 15))))
                    return false;
            }
            while (i < n - 2) {
                if (d[i++] != 0xff) continue;
                if (i == n - 2 || (d[i] && (d[i] < 0xd0 || d[i] > 0xd7))) return false;
                ++i;
            }
            return true;
        } else if (marker != 0xdd && marker != 0xfe && (marker < 0xe0 || marker > 0xef)) {
            return false;
        }
    }
    return false;
}
