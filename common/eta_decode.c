/* Lossless audio files for the players (eta_decode.h). SPDX-License-Identifier: MIT
 * The DSD readers came from mac/Daemon/decode.c, which now uses them. */
#include "eta_decode.h"
#include "eta_flac.h"
#include <math.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

enum { HALF = 84 };   /* the second low-pass: 2 * HALF + 1 taps */

struct eta_dec {
    eta_dec_kind kind;
    uint8_t *ram;
    size_t size;
    const uint8_t *data;     /* WAV, AIFF, DSD: the first sample */
    uint64_t frames, pos;
    uint32_t bpf;            /* bytes per output frame */
    uint32_t in_bytes;       /* WAV, AIFF: bytes per sample in the file */
    bool big_endian;         /* AIFF (not 'sowt') */
    bool unsigned8;          /* 8-bit WAV */
    /* DSD: frame f of DSF is at data + (4f / block) * 2 block + ch * block + 4f % block; DFF interleaves bytes */
    uint32_t block;
    bool lsb_first;          /* DSF with 1 bit per sample: each byte's oldest bit is its LSB */
    bool dop;                /* DoP: 24-bit PCM frames at twice the word rate; pos and frames count them */
    /* PCM from DSD: a low-pass by the byte (low[k * 256 + byte]: what the k-th of its nb bytes adds) gives twice 44.1 or 48 kHz; pos and frames count what comes out */
    float *low;
    uint32_t word_rate, nb, step;   /* step: bytes of a channel from one frame of that to the next */
    uint64_t bytes;          /* of a channel */
    bool half, dither;       /* half: down to 44.1 or 48 kHz with a second low-pass, over the last frames of the first */
    double low2[HALF + 1], mid[256][2];
    int64_t mid_to;          /* mid has the frames before this one */
    uint64_t dice;
    eta_flac flac;
    uint32_t shift;          /* FLAC: left-justify into the container */
};

static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t le32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t le64(const uint8_t *p) { return le32(p) | (uint64_t)le32(p + 4) << 32; }
static uint16_t be16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static uint64_t be64(const uint8_t *p) { return (uint64_t)be32(p) << 32 | be32(p + 4); }

eta_dec_kind eta_dec_sniff(const uint8_t *b, size_t n)
{
    if (n >= 4 && !memcmp(b, "fLaC", 4)) return ETA_DEC_FLAC;
    if (n >= 10 && !memcmp(b, "ID3", 3)) return ETA_DEC_FLAC;   /* a tag in front: eta_flac_open checks what follows */
    if (n >= 12 && !memcmp(b, "RIFF", 4) && !memcmp(b + 8, "WAVE", 4)) return ETA_DEC_WAV;
    if (n >= 12 && !memcmp(b, "FORM", 4) && (!memcmp(b + 8, "AIFF", 4) || !memcmp(b + 8, "AIFC", 4))) return ETA_DEC_AIFF;
    if (n >= 4 && !memcmp(b, "DSD ", 4)) return ETA_DEC_DSF;
    if (n >= 16 && !memcmp(b, "FRM8", 4)) return ETA_DEC_DFF;
    return ETA_DEC_NONE;
}

/* ---- PCM files ---- */

static eta_phys container(uint32_t bytes) { return bytes <= 2 ? ETA_PHYS_S16 : bytes == 3 ? ETA_PHYS_S24_3 : ETA_PHYS_S32; }

static const char *wav_open(eta_dec *d, uint32_t *rate)
{
    const uint8_t *b = d->ram, *end = d->ram + d->size;
    uint32_t bits = 0, ch = 0, align = 0;
    for (const uint8_t *p = b + 12; p + 8 <= end;) {
        uint32_t len = le32(p + 4);
        const uint8_t *body = p + 8;
        if (!memcmp(p, "fmt ", 4)) {
            if (len < 16 || len > (size_t)(end - body)) return "damaged WAV";
            uint16_t tag = le16(body);
            if (tag == 0xFFFE && len >= 26) tag = le16(body + 24);   /* WAVE_FORMAT_EXTENSIBLE: the subformat */
            if (tag == 3) return "float WAV: it can't play bit-perfect";
            if (tag != 1) return "compressed WAV: not supported";
            ch = le16(body + 2);
            *rate = le32(body + 4);
            align = le16(body + 12);
            bits = le16(body + 14);
        } else if (!memcmp(p, "data", 4)) {
            if (!bits) return "damaged WAV";
            if (ch != 2) return "not stereo";
            if ((bits != 8 && bits != 16 && bits != 24 && bits != 32) || align != ch * bits / 8 || !*rate) return "unusual WAV";
            size_t avail = (size_t)(end - body);
            d->data = body;
            d->frames = (len > avail ? avail : len) / align;   /* a header left at 0 or too long: what is there */
            d->in_bytes = bits / 8;
            d->unsigned8 = bits == 8;
            return NULL;
        }
        if (len > (size_t)(end - body)) break;
        p = body + len + (len & 1);
    }
    return "WAV without sound data";
}

static const char *aiff_open(eta_dec *d, uint32_t *rate)
{
    const uint8_t *b = d->ram, *end = d->ram + d->size;
    bool aifc = !memcmp(b + 8, "AIFC", 4);
    uint32_t bits = 0, ch = 0;
    uint64_t frames = 0;
    d->big_endian = true;
    for (const uint8_t *p = b + 12; p + 8 <= end;) {
        uint32_t len = be32(p + 4);
        const uint8_t *body = p + 8;
        if (len > (size_t)(end - body)) return "damaged AIFF";
        if (!memcmp(p, "COMM", 4)) {
            if (len < 18 || (aifc && len < 22)) return "damaged AIFF";
            ch = be16(body);
            frames = be32(body + 2);
            bits = be16(body + 6);
            int e = ((body[8] & 0x7F) << 8 | body[9]) - 16383;   /* the rate: an 80-bit extended float */
            if (body[8] & 0x80 || e < 0 || e > 31) return "unusual AIFF rate";
            *rate = (uint32_t)(be64(body + 10) >> (63 - e));
            if (aifc) {
                const uint8_t *c = body + 18;
                if (!memcmp(c, "sowt", 4)) d->big_endian = false;
                else if (memcmp(c, "NONE", 4) && memcmp(c, "twos", 4))
                    return !memcmp(c, "fl32", 4) || !memcmp(c, "fl64", 4) ? "float AIFF: it can't play bit-perfect" : "compressed AIFF: not supported";
            }
        } else if (!memcmp(p, "SSND", 4)) {
            if (!bits || len < 8) return "damaged AIFF";
            if (ch != 2) return "not stereo";
            if (bits < 1 || bits > 32 || !*rate) return "unusual AIFF";
            uint32_t off = be32(body);
            if (off > len - 8) return "damaged AIFF";
            d->in_bytes = (bits + 7) / 8;   /* AIFF samples are left-justified in whole bytes */
            d->data = body + 8 + off;
            d->frames = (len - 8 - off) / (2 * d->in_bytes);
            if (frames < d->frames) d->frames = frames;
            return NULL;
        }
        p = body + len + (len & 1);
    }
    return "AIFF without sound data";
}

static void pcm_read(eta_dec *d, uint8_t *out, uint32_t n)
{
    const uint8_t *in = d->data + d->pos * 2 * d->in_bytes;
    uint32_t ib = d->in_bytes, ob = d->bpf / 2;
    for (uint32_t i = 0; i < 2 * n; i++, in += ib, out += ob) {
        if (ib == 1) {   /* 8-bit into 16: signed, left-justified */
            int v = d->unsigned8 ? in[0] - 128 : (int8_t)in[0];
            out[0] = 0;
            out[1] = (uint8_t)v;
        } else if (d->big_endian) {
            for (uint32_t k = 0; k < ib; k++) out[k] = in[ib - 1 - k];
        } else {
            memcpy(out, in, ib);
        }
    }
}

/* ---- DSD ---- */

/* DSF (Sony): "DSD " chunk, "fmt " chunk, "data" chunk of 4096-byte blocks per channel, in turn. */
static const char *dsf_open(eta_dec *d, uint32_t *rate)
{
    const uint8_t *b = d->ram;
    size_t n = d->size;
    if (n < 28 + 52 + 12 || le64(b + 4) != 28 || memcmp(b + 28, "fmt ", 4)) return "not a DSF file ETA can read";
    const uint8_t *f = b + 28;
    uint64_t flen = le64(f + 4);
    if (flen < 52 || flen > n || 28 + flen + 12 > n) return "damaged DSF header";   /* flen first: a huge one would wrap */
    if (le32(f + 16) != 0) return "DSF that isn't plain DSD";
    if (le32(f + 24) != 2) return "not stereo";
    uint32_t fs = le32(f + 28), bits = le32(f + 32), block = le32(f + 44);
    uint64_t samples = le64(f + 36);
    const uint8_t *c = f + flen;
    if (memcmp(c, "data", 4) || !block || block % 4 || fs % 32 || fs < 2822400 || (bits != 1 && bits != 8)) return "unusual DSF";
    uint64_t per_ch = samples / 8 + (samples % 8 != 0), blocks = per_ch / block + (per_ch % block != 0);   /* no +7 wrap */
    if (blocks > n / 2 / block || (size_t)(c + 12 - b) + blocks * block * 2 > n) return "DSF shorter than its header says";
    d->data = c + 12;
    d->block = block;
    d->lsb_first = bits == 1;
    d->frames = samples / 32;   /* ponytail: a last partial word (under 32 bits, ~11 us) is dropped */
    *rate = fs / 32;
    return NULL;
}

/* DSDIFF (Philips): big-endian "FRM8" form; PROP/SND holds FS and CMPR, the "DSD " chunk the bytes, L R L R. */
static const char *dff_open(eta_dec *d, uint32_t *rate)
{
    const uint8_t *b = d->ram, *end = d->ram + d->size;
    if (d->size < 16 || memcmp(b + 12, "DSD ", 4)) return "not a DSDIFF file";
    uint32_t fs = 0, ch = 0;
    bool plain = false;
    for (const uint8_t *p = b + 16; p + 12 <= end;) {
        uint64_t len = be64(p + 4);
        const uint8_t *body = p + 12;
        if (len > (uint64_t)(end - body)) return "damaged DFF";
        if (!memcmp(p, "PROP", 4) && len >= 4 && !memcmp(body, "SND ", 4)) {
            for (const uint8_t *q = body + 4; q + 12 <= body + len;) {
                uint64_t l2 = be64(q + 4);
                if (l2 > (uint64_t)(body + len - q - 12)) return "damaged DFF";
                if (!memcmp(q, "FS  ", 4) && l2 >= 4) fs = be32(q + 12);
                if (!memcmp(q, "CHNL", 4) && l2 >= 2) ch = (uint32_t)q[12] << 8 | q[13];
                if (!memcmp(q, "CMPR", 4) && l2 >= 4) plain = !memcmp(q + 12, "DSD ", 4);
                q += 12 + l2 + (l2 & 1);
            }
        } else if (!memcmp(p, "DSD ", 4)) {
            if (!plain) return "DST-compressed DFF: not supported";
            if (ch != 2) return "not stereo";
            if (fs % 32 || fs < 2822400) return "unusual DFF rate";
            d->data = body;
            d->frames = len / 8;
            *rate = fs / 32;
            return NULL;
        }
        p = body + len + (len & 1);
    }
    return "DFF without sound data";
}

static void dsd_frame(const eta_dec *d, uint64_t f, uint8_t *out)
{
    static uint8_t rev[256];
    if (!rev[1]) for (int i = 0; i < 256; i++) { int r = 0; for (int k = 0; k < 8; k++) if (i >> k & 1) r |= 0x80 >> k; rev[i] = (uint8_t)r; }
    for (int ch = 0; ch < 2; ch++)
        for (int k = 0; k < 4; k++) {
            uint8_t v;
            if (d->kind == ETA_DEC_DFF) v = d->data[f * 8 + (uint64_t)k * 2 + (uint64_t)ch];
            else {
                uint64_t i = f * 4 + (uint64_t)k;
                v = d->data[i / d->block * d->block * 2 + (uint64_t)ch * d->block + i % d->block];
                if (d->lsb_first) v = rev[v];
            }
            out[ch * 4 + k] = v;   /* oldest byte first: the word is big-endian with the oldest bit at the top */
        }
}

/* A windowed sinc (Kaiser, 120 dB), t samples from its middle: cut: its middle in parts of the rate, half: where it ends */
static double bessel(double x) { double s = 1, t = 1; for (int k = 1; t > s * 1e-17; k++) { t *= x / (2 * k) * (x / (2 * k)); s += t; } return s; }
static double sinc(double t, double cut, double half)
{
    const double PI = 3.14159265358979323846, u = t / half, x = 2 * PI * cut * t;
    return u * u >= 1 ? 0 : (fabs(x) < 1e-12 ? 1 : sin(x) / x) * bessel(0.1102 * (120 - 8.7) * sqrt(1 - u * u));
}

bool eta_dec_set_pcm(eta_dec *d, eta_phys p, uint32_t rate, bool dither)
{
    if ((d->kind != ETA_DEC_DSF && d->kind != ETA_DEC_DFF) || d->dop || d->low || (p != ETA_PHYS_S24_3 && p != ETA_PHYS_S16)) return false;
    uint32_t base = d->word_rate % 48000 ? 44100 : 48000, step = d->word_rate / (2 * base) * 4;
    if (!step || d->word_rate % (2 * base) || (rate != base && rate != 2 * base)) return false;
    /* flat to 20 kHz, nothing above 44.1 (48): DSD's own noise is up there */
    double fs = d->word_rate * 32.0, wide = (base - 20000) / fs, cut = (base + 20000) / 2.0 / fs, sum = 0;
    uint32_t nb = (uint32_t)(112 / (2.285 * 6.283185307 * wide) / 8 / 2 + 1) * 2, n = nb * 8;
    double *h = malloc(n * sizeof *h);
    if (!h || !(d->low = malloc((size_t)nb * 256 * sizeof *d->low))) { free(h); return false; }
    for (uint32_t i = 0; i < n; i++) sum += h[i] = sinc(i - (n - 1) / 2.0, cut, n / 2.0);
    for (uint32_t k = 0; k < nb; k++)
        for (uint32_t b = 0; b < 256; b++) {   /* a byte as the file has it */
            double v = 0;
            for (uint32_t j = 0; j < 8; j++) v += (b >> (d->lsb_first ? j : 7 - j) & 1 ? 1 : -1) * h[8 * k + j];
            d->low[(size_t)k * 256 + b] = (float)(v / sum);
        }
    free(h);
    d->nb = nb;
    d->step = step;
    d->bytes = d->frames * 4;
    d->half = rate == base;
    d->mid_to = INT64_MIN;   /* nothing in mid yet */
    d->dither = dither;
    if (d->half) {   /* flat to 20 kHz; what is above 24.1 (28) is gone, so nothing comes back below 20 */
        sum = 0;
        for (int k = 0; k <= HALF; k++) sum += (k ? 2 : 1) * (d->low2[k] = sinc(k, 0.25, HALF + 1));
        for (int k = 0; k <= HALF; k++) d->low2[k] /= sum;
        step *= 2;
    }
    d->frames = d->bytes / step;
    d->pos = d->pos * 4 / step;
    d->bpf = p == ETA_PHYS_S16 ? 4 : 6;
    return true;
}

/* Frame n of the first low-pass. Beyond the file's beginning and end it is mirrored: there the level stays, and nothing clicks. */
static void low_frame(const eta_dec *d, int64_t n, double s[2])
{
    int64_t from = n * d->step - d->nb / 2, all = (int64_t)d->bytes;
    bool inside = from >= 0 && from + d->nb <= all;
    for (uint32_t ch = 0; ch < 2; ch++) {
        double v = 0;
        for (int64_t k = 0; k < d->nb;) {
            int64_t at = from + k, to = inside ? d->nb : k + 1;
            if (at < 0) at = -1 - at;
            if (at >= all) at = 2 * all - 1 - at;
            if (at < 0 || at >= all) { k++; continue; }   /* a file shorter than the low-pass */
            uint64_t i = (uint64_t)at;
            const uint8_t *b = d->data + 2 * i + ch;
            uint32_t apart = 2;
            if (d->kind == ETA_DEC_DSF) {   /* as far as this block goes */
                uint32_t in = (uint32_t)(i % d->block);
                b = d->data + (i - in) * 2 + (uint64_t)ch * d->block + in;
                apart = 1;
                if (to - k > d->block - in) to = k + d->block - in;
            }
            for (; k < to; k++, b += apart) v += d->low[k * 256 + *b];
        }
        s[ch] = v;
    }
}

static void pcm_frame(eta_dec *d, int64_t n, double s[2])
{
    if (!d->half) { low_frame(d, n, s); return; }
    int64_t lo = 2 * n - HALF, hi = 2 * n + HALF;
    if (d->mid_to < lo || d->mid_to > hi + 1) d->mid_to = lo;   /* the first, or after a jump */
    for (; d->mid_to <= hi; d->mid_to++) low_frame(d, d->mid_to, d->mid[d->mid_to & 255]);
    for (int c = 0; c < 2; c++) {
        s[c] = d->low2[0] * d->mid[2 * n & 255][c];
        for (int k = 1; k <= HALF; k++) s[c] += d->low2[k] * (d->mid[(2 * n - k) & 255][c] + d->mid[(2 * n + k) & 255][c]);
    }
}

/* ---- all of them ---- */

eta_dec *eta_dec_open(uint8_t *ram, size_t size, eta_phys *phys, uint32_t *rate, uint64_t *frames, const char **err)
{
    if (!ram) { *err = "can't read the file into memory"; return NULL; }
    eta_dec *d = calloc(1, sizeof *d);
    if (!d) { free(ram); *err = "out of memory"; return NULL; }
    d->ram = ram;
    d->size = size;
    d->kind = eta_dec_sniff(ram, size);
    *rate = 0;
    switch (d->kind) {
    case ETA_DEC_FLAC:
        if ((*err = eta_flac_open(&d->flac, ram, size))) break;
        if (d->flac.bits > 32) { *err = "unusual bit depth"; break; }
        {
            uint32_t bytes = (d->flac.bits + 7) / 8;
            *phys = container(bytes);
            d->bpf = *phys == ETA_PHYS_S16 ? 4 : *phys == ETA_PHYS_S24_3 ? 6 : 8;
            d->shift = d->bpf * 4 - d->flac.bits;
            *rate = d->flac.rate;
            d->frames = d->flac.total;
        }
        break;
    case ETA_DEC_WAV:
    case ETA_DEC_AIFF:
        if ((*err = d->kind == ETA_DEC_WAV ? wav_open(d, rate) : aiff_open(d, rate))) break;
        *phys = container(d->in_bytes);
        d->bpf = *phys == ETA_PHYS_S16 ? 4 : *phys == ETA_PHYS_S24_3 ? 6 : 8;
        break;
    case ETA_DEC_DSF:
    case ETA_DEC_DFF:
        if ((*err = d->kind == ETA_DEC_DSF ? dsf_open(d, rate) : dff_open(d, rate))) break;
        *phys = ETA_PHYS_DSD32;
        d->bpf = 8;
        d->word_rate = *rate;
        break;
    default:
        *err = "not FLAC, WAV, AIFF, DSF or DFF";
    }
    if (*err) { eta_dec_close(d); return NULL; }
    *frames = d->frames;
    return d;
}

/* DoP 1.1: each 24-bit sample is a marker byte (0x05 and 0xFA in turn, frame by frame) over 16 DSD bits,
 * the older byte in the middle. Stored as ETA_PHYS_S24_3, so it travels the bit-perfect PCM path. */
void eta_dec_set_dop(eta_dec *d)
{
    if ((d->kind != ETA_DEC_DSF && d->kind != ETA_DEC_DFF) || d->dop || d->low) return;
    d->dop = true;
    d->frames *= 2;
    d->pos *= 2;
    d->bpf = 6;
}

uint32_t eta_dec_read(eta_dec *d, uint8_t *out, uint32_t frames)
{
    uint32_t done = 0;
    if (d->kind == ETA_DEC_FLAC) {
        int32_t tmp[2 * 1024];
        uint32_t ob = d->bpf / 2;
        while (done < frames) {
            uint32_t want = frames - done < 1024 ? frames - done : 1024, k = eta_flac_read(&d->flac, tmp, want);
            uint8_t *o = out + (size_t)done * d->bpf;
            for (uint32_t i = 0; i < 2 * k; i++, o += ob) {
                uint32_t v = (uint32_t)tmp[i] << d->shift;
                for (uint32_t b = 0; b < ob; b++) o[b] = (uint8_t)(v >> (8 * b));
            }
            done += k;
            d->pos += k;
            if (k < want) break;
        }
        return done;
    }
    if (d->low) {
        uint32_t w = d->bpf / 2;
        double top = w == 2 ? 32768 : 8388608, s[2];
        for (; done < frames && d->pos < d->frames; done++, d->pos++) {
            pcm_frame(d, (int64_t)d->pos, s);
            for (int c = 0; c < 2; c++) {
                uint32_t v = (uint32_t)eta_round(d->dither ? &d->dice : NULL, s[c] * top, top);
                for (uint32_t b = 0; b < w; b++) *out++ = (uint8_t)(v >> 8 * b);
            }
        }
        return done;
    }
    if (d->dop) {
        uint8_t w[8];
        for (; done < frames && d->pos < d->frames; done++, d->pos++) {
            dsd_frame(d, d->pos / 2, w);
            const uint8_t *half = w + (d->pos & 1) * 2;   /* the word's older 16 bits, then its newer 16 */
            uint8_t *o = out + (size_t)done * 6, mark = d->pos & 1 ? 0xFA : 0x05;
            for (int ch = 0; ch < 2; ch++) { o[ch * 3] = half[ch * 4 + 1]; o[ch * 3 + 1] = half[ch * 4]; o[ch * 3 + 2] = mark; }
        }
        return done;
    }
    if (d->kind == ETA_DEC_DSF || d->kind == ETA_DEC_DFF) {
        for (; done < frames && d->pos < d->frames; done++, d->pos++) dsd_frame(d, d->pos, out + (size_t)done * 8);
        return done;
    }
    done = d->frames - d->pos < frames ? (uint32_t)(d->frames - d->pos) : frames;
    pcm_read(d, out, done);
    d->pos += done;
    return done;
}

int eta_dec_seek(eta_dec *d, uint64_t frame)
{
    if (d->kind == ETA_DEC_FLAC) {
        if (eta_flac_seek(&d->flac, frame)) return -1;
        d->pos = frame;
        return 0;
    }
    if (frame > d->frames) return -1;
    d->pos = frame;
    return 0;
}

uint32_t eta_dec_damaged(const eta_dec *d) { return d->kind == ETA_DEC_FLAC ? d->flac.damaged : 0; }

void eta_dec_close(eta_dec *d)
{
    if (!d) return;
    if (d->kind == ETA_DEC_FLAC) eta_flac_close(&d->flac);
    free(d->low);
    free(d->ram);
    free(d);
}
