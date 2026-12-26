/*
 * smack.c: SMACKW32.DLL on ffmpeg's Smacker decoder.
 *
 * The game's small animations (440 .sss files: objects that move in a scene)
 * are Smacker movies. DX_Module.dll calls eleven functions of RAD's library;
 * the library is not lifted, so they are answered here, the way the toolkit's
 * bink.c answers binkw32.dll.
 *
 * What the original does, read in its code (smackw32.dll, addresses in it):
 *
 *   - The handle is a struct that starts with the file's own header. The game
 *     reads Width +4, Height +8, Frames +0xC, NewPalette +0x68, Palette +0x6C
 *     (256 x r, g, b; it copies 0x400 bytes from there) and FrameNum +0x374.
 *   - NewPalette and Palette belong to the frame FrameNum names from the
 *     moment it is the current one (0x100050F0), so before SmackDoFrame. The
 *     next frame's packet is therefore read ahead, in open and in next.
 *   - After the last frame FrameNum goes back to 0 (0x10006450).
 *   - SmackWait (0x10007850) starts its clock at the first call, says "due"
 *     once a frame's time is over, and keeps saying it until SmackNextFrame.
 *   - A surface type is 0 (8 bits), 0x80000000 (555), 0xC0000000 (565) or -1.
 *     Colours lose their low bits (0x10012A75).
 *   - Volume is linear, 0x8000 is full.
 *
 * All 440 files are the plain kind: no ring frame, no doubled lines; two have
 * a sound track, of one channel.
 */
#include <fcntl.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libswresample/swresample.h>

#include "posix.h"

#define TYPE_555 0x80000000u
#define TYPE_565 0xC0000000u
#define F_FRAMERATE 0x80u                            /* SmackOpen: use SmackFrameRate's rate */

typedef struct player {
    int fd;
    AVFormatContext *fmt;
    AVIOContext *io;
    AVCodecContext *vdec, *adec;
    AVFrame *frame, *aframe;
    AVPacket *video, *audio[8];                      /* the current frame's, not decoded yet */
    int have_video, naudio, vs, as;
    SwrContext *swr;
    int stream, off;                                 /* the mixer's stream; off: SmackSoundOnOff(0) */
    float volume;
    uint32_t ms100;                                  /* a frame's time, in 1/100 ms */
    uint64_t next;                                   /* when the next is due, in 1/100 ms; 0: not started */
    int due;
    uint32_t opened, open_ms, shown;
    uint8_t *buf;                                    /* SmackToBuffer */
    int left, top, pitch, height;
    uint32_t type;
    uint16_t lut[256];
} player;

typedef struct {                                     /* guest memory */
    uint32_t Version, Width, Height, Frames;
    int32_t  MSPerFrame;                             /* below 0: in 1/100 ms */
    uint32_t SmackerType, LargestInTrack[7], sizes[5], TrackType[7], extra;     /* the file's header ends here */
    uint32_t NewPalette;                             /* +0x68 */
    uint8_t  Palette[772];                           /* +0x6C */
    uint32_t PalType, FrameNum, FrameSize, SndSize;  /* +0x370 */
    uint32_t LastRect[4], OpenFlags, LeftOfs, TopOfs;
    uint32_t rest[64];
    player  *p;
} smack;

_Static_assert(offsetof(smack, NewPalette) == 0x68 && offsetof(smack, Palette) == 0x6C && offsetof(smack, FrameNum) == 0x374
               && offsetof(smack, OpenFlags) == 0x390 && sizeof(smack) > 0x46C, "SmackTag's layout");

static int g_rate;                                   /* SmackFrameRate */

static int io_read(void *o, uint8_t *buf, int n) {
    ssize_t r = read(((player *)o)->fd, buf, (size_t)n);
    return r > 0 ? (int)r : AVERROR_EOF;
}
static int64_t io_seek(void *o, int64_t off, int whence) {
    if (whence == AVSEEK_SIZE) return -1;
    return lseek(((player *)o)->fd, (off_t)off, whence & ~AVSEEK_FORCE);
}

static void drop_packets(player *p) {
    av_packet_unref(p->video);
    while (p->naudio) av_packet_unref(p->audio[--p->naudio]);
    p->have_video = 0;
}
static void close_player(player *p) {
    if (p->stream >= 0) hle_audio_stream_close(p->stream);
    if (p->video) drop_packets(p);
    av_packet_free(&p->video);
    for (int i = 0; i < 8; i++) av_packet_free(&p->audio[i]);
    av_frame_free(&p->frame);
    av_frame_free(&p->aframe);
    swr_free(&p->swr);
    avcodec_free_context(&p->vdec);
    avcodec_free_context(&p->adec);
    if (p->fmt) avformat_close_input(&p->fmt);
    if (p->io) { av_freep(&p->io->buffer); avio_context_free(&p->io); }
    if (p->fd >= 0) close(p->fd);
    free(p);
}

static AVCodecContext *decoder(AVStream *st) {
    const AVCodec *c = avcodec_find_decoder(st->codecpar->codec_id);
    AVCodecContext *x = c ? avcodec_alloc_context3(c) : NULL;
    if (x && (avcodec_parameters_to_context(x, st->codecpar) < 0 || avcodec_open2(x, c, NULL) < 0)) avcodec_free_context(&x);
    return x;
}

/* Read the current frame's packets: its sound first, then its picture, whose
 * packet starts with a flag byte (1: new palette) and the palette. */
static void read_ahead(smack *s) {
    player *p = s->p;
    drop_packets(p);
    s->NewPalette = 0;
    while (av_read_frame(p->fmt, p->video) >= 0) {
        if (p->video->stream_index == p->vs) {
            p->have_video = 1;
            if (p->video->size >= 769) {
                s->NewPalette = p->video->data[0] & 1;
                memcpy(s->Palette, p->video->data + 1, 768);
            }
            return;
        }
        if (p->adec && p->video->stream_index == p->as && p->naudio < 8) av_packet_move_ref(p->audio[p->naudio++], p->video);
        else av_packet_unref(p->video);
    }
}

static void s_Open(void) {                           /* (name, flags, extra buffer) */
    uint32_t flags = A32(1), t0 = hle_ticks_ms();
    char path[1024];
    if (!A32(0)) RET(0, 3);
    hle_host_path(ASTR(0), path, sizeof path);
    player *p = (player *)calloc(1, sizeof *p);
    p->stream = p->vs = p->as = -1, p->volume = 1.0f;
    p->fd = open(path, O_RDONLY | O_CLOEXEC);
    smack *s = (smack *)hle_alloc(sizeof *s);
    s->p = p;
    if (p->fd < 0 || pread(p->fd, s, 0x68, 0) != 0x68) goto fail;
    p->io = avio_alloc_context((uint8_t *)av_malloc(32768), 32768, 0, p, io_read, NULL, io_seek);
    p->fmt = avformat_alloc_context();
    p->fmt->pb = p->io;
    if (avformat_open_input(&p->fmt, NULL, av_find_input_format("smk"), NULL) < 0) goto fail;    /* it freed fmt */
    for (unsigned i = 0; i < p->fmt->nb_streams; i++) {
        int t = p->fmt->streams[i]->codecpar->codec_type;
        if (t == AVMEDIA_TYPE_VIDEO && p->vs < 0) p->vs = (int)i;
        if (t == AVMEDIA_TYPE_AUDIO && p->as < 0) p->as = (int)i;
    }
    if (p->vs < 0 || !(p->vdec = decoder(p->fmt->streams[p->vs]))) goto fail;
    p->frame = av_frame_alloc(), p->aframe = av_frame_alloc(), p->video = av_packet_alloc();
    for (int i = 0; i < 8; i++) p->audio[i] = av_packet_alloc();
    if (p->as >= 0 && (p->adec = decoder(p->fmt->streams[p->as]))) {
        AVChannelLayout two = AV_CHANNEL_LAYOUT_STEREO;
        int rate = p->adec->sample_rate;
        if (swr_alloc_set_opts2(&p->swr, &two, AV_SAMPLE_FMT_S16, rate, &p->adec->ch_layout, p->adec->sample_fmt, rate, 0, NULL) == 0
            && swr_init(p->swr) == 0) p->stream = hle_audio_stream_open(rate, 2);
    }
    p->ms100 = s->MSPerFrame > 0 ? (uint32_t)s->MSPerFrame * 100u : s->MSPerFrame < 0 ? (uint32_t)-s->MSPerFrame : 10000u;
    if ((flags & F_FRAMERATE) && g_rate > 0) p->ms100 = 100000u / (uint32_t)g_rate;
    s->OpenFlags = flags;
    read_ahead(s);
    p->opened = hle_ticks_ms(), p->open_ms = p->opened - t0;
    RETP(s, 3);
fail:
    fprintf(stderr, "[smack] cannot play %s\n", path);
    close_player(p);
    hle_free(s);
    RET(0, 3);
}

static void s_Close(void) {
    smack *s = (smack *)APTR(0);
    if (s) { close_player(s->p); hle_free(s); }
    RETV(1);
}

static void play_sound(player *p) {
    for (int i = 0; i < p->naudio; i++) {
        if (avcodec_send_packet(p->adec, p->audio[i]) < 0) continue;
        while (avcodec_receive_frame(p->adec, p->aframe) == 0) {
            int n = p->aframe->nb_samples;
            int16_t *pcm = (int16_t *)malloc((size_t)n * 4 + 4);
            uint8_t *out = (uint8_t *)pcm;
            n = swr_convert(p->swr, &out, n, (const uint8_t **)p->aframe->extended_data, n);
            if (n > 0 && p->stream >= 0) hle_audio_stream_push(p->stream, pcm, n);
            free(pcm);
        }
    }
}

/* The whole frame into the game's buffer (the original writes only the blocks
 * that changed, or all of them in a new buffer: the same picture). */
static void blit(smack *s) {
    player *p = s->p;
    const AVFrame *f = p->frame;
    if (!p->buf || !f->data[0]) return;
    if (p->type)
        for (int i = 0; i < 256; i++) {
            const uint8_t *c = s->Palette + 3 * i;
            p->lut[i] = (uint16_t)(p->type == TYPE_565 ? (c[0] >> 3) << 11 | (c[1] >> 2) << 5 | c[2] >> 3
                                                       : (c[0] >> 3) << 10 | (c[1] >> 3) << 5 | c[2] >> 3);
        }
    for (int y = 0; y < f->height && p->top + y < p->height; y++) {
        const uint8_t *src = f->data[0] + (ptrdiff_t)y * f->linesize[0];
        uint8_t *dst = p->buf + (ptrdiff_t)(p->top + y) * p->pitch;
        if (!p->type) memcpy(dst + p->left, src, (size_t)f->width);
        else for (int x = 0; x < f->width; x++) ((uint16_t *)dst)[p->left + x] = p->lut[src[x]];
    }
}

static void s_DoFrame(void) {                        /* -> nonzero if the picture was skipped: never */
    smack *s = (smack *)APTR(0);
    if (!s) RET(0, 1);
    player *p = s->p;
    if (p->adec) play_sound(p);
    while (p->naudio) av_packet_unref(p->audio[--p->naudio]);
    if (p->have_video && avcodec_send_packet(p->vdec, p->video) == 0 && avcodec_receive_frame(p->vdec, p->frame) == 0) p->shown++;
    p->have_video = 0;                               /* decoded: a second call shows it again */
    blit(s);
    RET(0, 1);
}

static void s_NextFrame(void) {
    smack *s = (smack *)APTR(0);
    if (!s) RETV(1);
    player *p = s->p;
    p->due = 0;
    if (p->have_video) avcodec_send_packet(p->vdec, p->video), avcodec_receive_frame(p->vdec, p->frame);   /* frames build on each other */
    if (++s->FrameNum >= s->Frames) {
        s->FrameNum = 0;
        av_seek_frame(p->fmt, p->vs, 0, AVSEEK_FLAG_BACKWARD);
        avcodec_flush_buffers(p->vdec);
    }
    read_ahead(s);
    RETV(1);
}

static void s_Wait(void) {                           /* nonzero while the frame is not due */
    smack *s = (smack *)APTR(0);
    if (!s || s->p->due) RET(0, 1);
    player *p = s->p;
    uint64_t now = (uint64_t)hle_ticks_ms() * 100u;
    if (!p->next) { p->next = now + p->ms100; RET(1, 1); }
    if (now < p->next) RET(1, 1);
    p->next += p->ms100;
    if (now < p->next || now - p->next > p->ms100) p->next = now + p->ms100;
    p->due = 1;
    RET(0, 1);
}

static void s_ToBuffer(void) {                       /* (smk, left, top, pitch, height, buffer, type) */
    smack *s = (smack *)APTR(0);
    if (!s) RETV(7);
    player *p = s->p;
    s->LeftOfs = A32(1), s->TopOfs = A32(2);
    p->left = (int)A32(1), p->top = (int)A32(2), p->pitch = (int)A32(3), p->height = (int)A32(4);
    p->buf = (uint8_t *)APTR(5);
    p->type = A32(6) & 0xC0000000u;
    RETV(7);
}

static void s_DDSurfaceType(void) {                  /* by the surface's pixel format */
    uint8_t *px;
    int w, h, pitch, bpp;
    if (!hle_dd_surface_pixels(A32(0), &px, &w, &h, &pitch, &bpp)) RET(0xFFFFFFFFu, 1);
    RET(bpp == 8 ? 0 : bpp == 16 ? TYPE_565 : 0xFFFFFFFFu, 1);
}

static void s_FrameRate(void) { g_rate = (int)A32(0); RETV(1); }

static void s_VolumePan(void) {                      /* (smk, tracks, volume, pan) */
    smack *s = (smack *)APTR(0);
    if (s) {
        uint32_t v = A32(2) > 0x8000u ? 0x8000u : A32(2);
        s->p->volume = (float)v / 32768.0f;
        if (s->p->stream >= 0 && !s->p->off) hle_audio_stream_gain(s->p->stream, s->p->volume);
    }
    RETV(4);
}
static void s_SoundOnOff(void) {                     /* (smk, on) */
    smack *s = (smack *)APTR(0);
    if (!s) RET(0, 2);
    s->p->off = !A32(1);
    if (s->p->stream >= 0) hle_audio_stream_gain(s->p->stream, s->p->off ? 0.0f : s->p->volume);
    RET(1, 2);
}

/* SmackSum, 19 fields: TotalTime, MS100PerFrame, TotalOpenTime, TotalFrames,
 * SkippedFrames, SoundSkips, times and speeds. The game logs them. */
static void s_Summary(void) {
    smack *s = (smack *)APTR(0);
    uint32_t *sum = (uint32_t *)APTR(1);
    if (s && sum) {
        memset(sum, 0, 19 * 4);
        sum[0] = hle_ticks_ms() - s->p->opened;
        sum[1] = s->p->ms100;
        sum[2] = s->p->open_ms;
        sum[3] = s->p->shown;
    }
    RETV(2);
}

/* Which sound system, and whether to use the CPU's MMX: ffmpeg and the toolkit's
 * mixer do neither's work the old way. */
static void s_SoundUseDirectSound(void) { RET(1, 1); }
static void s_UseMMX(void) { RET(A32(0), 1); }

const win32hle_shim smack_shims[] = {
    { "_SmackOpen@12", s_Open }, { "_SmackClose@4", s_Close }, { "_SmackDoFrame@4", s_DoFrame },
    { "_SmackNextFrame@4", s_NextFrame }, { "_SmackWait@4", s_Wait }, { "_SmackToBuffer@28", s_ToBuffer },
    { "_SmackDDSurfaceType@4", s_DDSurfaceType }, { "_SmackFrameRate@4", s_FrameRate },
    { "_SmackVolumePan@16", s_VolumePan }, { "_SmackSoundOnOff@8", s_SoundOnOff }, { "_SmackSummary@8", s_Summary },
    { "_SmackSoundUseDirectSound@4", s_SoundUseDirectSound }, { "_SmackUseMMX@4", s_UseMMX },
    { 0, 0 }
};
