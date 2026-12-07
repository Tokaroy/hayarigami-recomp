// Android buffer-mode MediaCodec adapter. Call only while the movie worker owns the codec.
#pragma once
#if defined(__ANDROID__)
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaFormat.h>
#include <android/log.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>

typedef struct {
    AMediaCodec *codec;
    AMediaFormat *format, *config;
    int width, height, rate, ch, audio;
    int input_eos, output_eos, pending_eos, bad;
    int64_t eos_pts;
} MovieAndroid;

static inline int mc_fail(MovieAndroid *m, const char *reason) {
    __android_log_print(ANDROID_LOG_ERROR, "DSHMovie", "%s", reason);
    m->bad = 1;
    return -1;
}

static inline void mc_close(MovieAndroid *m) {
    if (m->codec) { AMediaCodec_stop(m->codec); AMediaCodec_delete(m->codec); }
    if (m->format && m->format != m->config) AMediaFormat_delete(m->format);
    if (m->config) AMediaFormat_delete(m->config);
    memset(m, 0, sizeof *m);
}

static inline int mc_open(MovieAndroid *m, const char *mime, int w, int h, int rate, int ch,
                          const void *csd, size_t csd_len) {
    mc_close(m);
    if (!mime || (csd_len && !csd)) goto fail;
    m->audio = !strncmp(mime, "audio/", 6);
    m->width = w; m->height = h; m->rate = rate; m->ch = ch;
    m->format = m->config = AMediaFormat_new();
    if (!m->format) goto fail;
    AMediaFormat_setString(m->format, AMEDIAFORMAT_KEY_MIME, mime);
    if (m->audio) {
        if (rate <= 0 || ch <= 0 || ch > 8) goto fail;
        AMediaFormat_setInt32(m->format, AMEDIAFORMAT_KEY_SAMPLE_RATE, rate);
        AMediaFormat_setInt32(m->format, AMEDIAFORMAT_KEY_CHANNEL_COUNT, ch);
        AMediaFormat_setInt32(m->format, AMEDIAFORMAT_KEY_PCM_ENCODING, 2); // signed 16-bit PCM
    } else {
        if (w <= 0 || h <= 0 || w > 8192 || h > 8192 || ((w | h) & 1)) goto fail;
        AMediaFormat_setInt32(m->format, AMEDIAFORMAT_KEY_WIDTH, w);
        AMediaFormat_setInt32(m->format, AMEDIAFORMAT_KEY_HEIGHT, h);
        AMediaFormat_setInt32(m->format, AMEDIAFORMAT_KEY_COLOR_FORMAT, 19);
    }
    if (csd_len) {
        size_t split = csd_len;
        if (!strcmp(mime, "video/avc")) {
            const uint8_t *p = csd;
            for (size_t i = 0; i + 4 < csd_len; i++) {
                if (!p[i] && !p[i+1] && p[i+2] == 1 && (p[i+3] & 31) == 8) { split = i; break; }
                if (!p[i] && !p[i+1] && !p[i+2] && p[i+3] == 1 && (p[i+4] & 31) == 8) { split = i; break; }
            }
        }
        AMediaFormat_setBuffer(m->format, "csd-0", csd, split);
        if (split < csd_len) AMediaFormat_setBuffer(m->format, "csd-1", (const uint8_t *)csd + split, csd_len - split);
    }
    m->codec = AMediaCodec_createDecoderByType(mime);
    if (!m->codec || AMediaCodec_configure(m->codec, m->format, NULL, NULL, 0) != AMEDIA_OK ||
        AMediaCodec_start(m->codec) != AMEDIA_OK) goto fail;
    return 1;
fail:
    mc_close(m);
    mc_fail(m, "MediaCodec setup failed");
    return 0;
}

// Nonblocking: 1 accepted, 0 backpressure, -1 fatal. Guest EOS is bit 2.
static inline int mc_submit(MovieAndroid *m, const void *data, size_t n, int64_t pts, unsigned flags) {
    if (!m->codec || m->bad || m->input_eos) return -1;
    ssize_t i = AMediaCodec_dequeueInputBuffer(m->codec, 0);
    if (i == AMEDIACODEC_INFO_TRY_AGAIN_LATER) return 0;
    if (i < 0) return mc_fail(m, "MediaCodec input dequeue failed");
    size_t cap = 0;
    uint8_t *p = AMediaCodec_getInputBuffer(m->codec, (size_t)i, &cap);
    if (!p || n > cap || (n && !data)) return mc_fail(m, "MediaCodec input exceeds buffer");
    if (n) memcpy(p, data, n);
    uint32_t f = (flags & 4) ? AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM : 0;
    if (AMediaCodec_queueInputBuffer(m->codec, (size_t)i, 0, n, (uint64_t)pts, f) != AMEDIA_OK)
        return mc_fail(m, "MediaCodec input queue failed");
    if (f) m->input_eos = 1;
    return 1;
}

static inline int mc_value(AMediaFormat *f, const char *key, int fallback) {
    int32_t v;
    return AMediaFormat_getInt32(f, key, &v) ? v : fallback;
}

// Only documented linear I420/NV12 layouts; reject flexible or vendor layouts.
static inline int mc_video_copy(MovieAndroid *m, const uint8_t *p, size_t n,
                                uint8_t *out, size_t cap, int *bytes) {
    AMediaFormat *f = m->format;
    int w = mc_value(f, "width", 0), h = mc_value(f, "height", 0);
    int stride = mc_value(f, "stride", w), slice = mc_value(f, "slice-height", h);
    int color = mc_value(f, "color-format", 0);
    int left = mc_value(f, "crop-left", 0), top = mc_value(f, "crop-top", 0);
    int right = mc_value(f, "crop-right", w - 1), bottom = mc_value(f, "crop-bottom", h - 1);
    if (!slice) slice = h;
    if (left < 0 || top < 0 || right < left || bottom < top || right >= w || bottom >= h) return 0;
    int cw = right - left + 1, ch = bottom - top + 1;
    if (w <= 0 || h <= 0 || w > 8192 || h > 8192 || left < 0 || top < 0 || right >= w || bottom >= h ||
        cw != m->width || ch != m->height || stride < w || stride > 32768 || slice < h || slice > 32768 ||
        ((left | top | cw | ch | stride | slice) & 1) || (color != 19 && color != 21)) return 0;
    size_t plane = (size_t)stride * slice, packed = (size_t)cw * ch * 3 / 2;
    if (plane + plane / 2 > n || packed > cap || !out) return 0;
    for (int y = 0; y < ch; y++)
        memcpy(out + (size_t)y * cw, p + (size_t)(top + y) * stride + left, (size_t)cw);
    const uint8_t *u = p + plane, *v = u + plane / 4;
    for (int y = 0; y < ch / 2; y++) {
        uint8_t *row = out + (size_t)cw * ch + (size_t)y * cw;
        if (color == 21) memcpy(row, u + (size_t)(top / 2 + y) * stride + left, (size_t)cw);
        else for (int x = 0; x < cw / 2; x++) {
            size_t off = (size_t)(top / 2 + y) * (stride / 2) + left / 2 + x;
            row[2 * x] = u[off]; row[2 * x + 1] = v[off];
        }
    }
    *bytes = (int)packed;
    return 1;
}

// Nonblocking: payload first, then a separate EOS marker. Invalid output is fatal.
static inline int mc_read(MovieAndroid *m, void *dst, size_t cap, int *bytes, int64_t *pts, unsigned *flags) {
    *bytes = 0; *pts = 0; *flags = 0;
    if (!m->codec || m->bad) return -1;
    if (m->pending_eos) { m->pending_eos = 0; m->output_eos = 1; *pts = m->eos_pts; *flags = 4; return 1; }
    if (m->output_eos) return 0;
    AMediaCodecBufferInfo info = {0};
    ssize_t i = AMediaCodec_dequeueOutputBuffer(m->codec, &info, 0);
    if (i == AMEDIACODEC_INFO_TRY_AGAIN_LATER || i == AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED) return 0;
    if (i == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
        AMediaFormat *f = AMediaCodec_getOutputFormat(m->codec);
        if (!f) return mc_fail(m, "MediaCodec has no output format");
        if (m->format != m->config) AMediaFormat_delete(m->format);
        m->format = f;
        if (m->audio) {
            m->rate = mc_value(f, "sample-rate", m->rate); m->ch = mc_value(f, "channel-count", m->ch);
            if (m->rate <= 0 || m->ch <= 0 || m->ch > 8 || mc_value(f, "pcm-encoding", 2) != 2)
                return mc_fail(m, "MediaCodec unsupported PCM format");
        }
        return 0;
    }
    if (i < 0) return mc_fail(m, "MediaCodec output dequeue failed");
    int ok = info.size >= 0 && info.offset >= 0;
    int eos = !!(info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM);
    *pts = info.presentationTimeUs;
    if (ok && info.size > 0 && !(info.flags & AMEDIACODEC_BUFFER_FLAG_CODEC_CONFIG)) {
        size_t sz = 0;
        const uint8_t *p = AMediaCodec_getOutputBuffer(m->codec, (size_t)i, &sz);
        if (!p || (size_t)info.offset > sz || (size_t)info.size > sz - (size_t)info.offset) ok = 0;
        else if (m->audio) {
            if (!dst || (size_t)info.size > cap || info.size % (2 * m->ch)) ok = 0;
            else { memcpy(dst, p + info.offset, (size_t)info.size); *bytes = info.size; }
        } else ok = mc_video_copy(m, p + info.offset, (size_t)info.size, dst, cap, bytes);
        if (ok) *pts = info.presentationTimeUs;
    }
    if (AMediaCodec_releaseOutputBuffer(m->codec, (size_t)i, 0) != AMEDIA_OK) ok = 0;
    if (!ok) return mc_fail(m, "MediaCodec unsupported output layout or capacity");
    if (eos && *bytes) { m->pending_eos = 1; m->eos_pts = info.presentationTimeUs; }
    else if (eos) { m->output_eos = 1; *flags = 4; }
    return (*bytes || *flags) ? 1 : 0;
}

static inline int mc_flush(MovieAndroid *m) {
    // ponytail: restart on seek so an early flush cannot lose CSD; use explicit CSD resubmission if seek latency matters.
    if (!m->codec || AMediaCodec_stop(m->codec) != AMEDIA_OK ||
        AMediaCodec_configure(m->codec, m->config, NULL, NULL, 0) != AMEDIA_OK ||
        AMediaCodec_start(m->codec) != AMEDIA_OK) {
        mc_fail(m, "MediaCodec seek restart failed"); return 0;
    }
    if (m->format != m->config) AMediaFormat_delete(m->format);
    m->format = m->config;
    m->input_eos = m->output_eos = m->pending_eos = m->bad = 0;
    return 1;
}
#endif
