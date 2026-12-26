#include "jbn/voice.h"
#include "jbn/platform.h"

#include <stdlib.h>
#include <string.h>

#ifdef JBN_HAS_OPUS
#include <opus/opus.h>
#endif

/* ------------------------------------------------------------------ */
/*  Internal types                                                     */
/* ------------------------------------------------------------------ */

/*
 * Per-peer jitter buffer: a small ring of decoded PCM frames.
 * Frames are inserted by sequence number and read out in order.
 */
typedef struct voice_jitter_slot {
    int16_t  pcm[JBN_VOICE_FRAME_SAMPLES];
    uint16_t seq;
    int      filled;
} voice_jitter_slot_t;

typedef struct voice_peer {
    uint32_t             peer_id;
    int                  active;       /* Slot in use */
    int                  talking;      /* Received VOICE_STATE start */
    int                  muted;
    float                volume;       /* 0.0 .. 1.0 */
    uint16_t             next_seq;     /* Next expected sequence number */
    int                  seq_init;     /* Have we locked onto a sequence yet? */
    voice_jitter_slot_t  jitter[JBN_VOICE_JITTER_FRAMES];
    int                  jitter_rd;    /* Read cursor */
#ifdef JBN_HAS_OPUS
    OpusDecoder         *opus_dec;
#endif
} voice_peer_t;

struct jbn_voice {
    jbn_transport_t  *transport;
    jbn_voice_codec_t codec;
    int               capturing;      /* PTT active */
    uint16_t          tx_seq;         /* Outgoing sequence counter */

    /* Mixing scratch buffer (32-bit to avoid overflow during summation) */
    int32_t           mix_buf[JBN_VOICE_FRAME_SAMPLES];

    /* Peer table (indexed by linear scan; room sizes are small) */
    voice_peer_t      peers[JBN_VOICE_MAX_PEERS];

#ifdef JBN_HAS_OPUS
    OpusEncoder      *opus_enc;
#endif
};

/* ------------------------------------------------------------------ */
/*  Peer lookup helpers                                                */
/* ------------------------------------------------------------------ */

static voice_peer_t *peer_find(jbn_voice_t *v, uint32_t peer_id)
{
    for (int i = 0; i < JBN_VOICE_MAX_PEERS; i++) {
        if (v->peers[i].active && v->peers[i].peer_id == peer_id)
            return &v->peers[i];
    }
    return NULL;
}

static voice_peer_t *peer_get_or_create(jbn_voice_t *v, uint32_t peer_id)
{
    voice_peer_t *p = peer_find(v, peer_id);
    if (p)
        return p;

    /* Allocate a free slot */
    for (int i = 0; i < JBN_VOICE_MAX_PEERS; i++) {
        if (!v->peers[i].active) {
            p = &v->peers[i];
            memset(p, 0, sizeof(*p));
            p->peer_id  = peer_id;
            p->active   = 1;
            p->volume   = 1.0f;
            p->seq_init = 0;
#ifdef JBN_HAS_OPUS
            int err = 0;
            p->opus_dec = opus_decoder_create(JBN_VOICE_SAMPLE_RATE, 1, &err);
            if (err != OPUS_OK) {
                JBN_LOG_ERROR("opus_decoder_create failed: %d", err);
                p->opus_dec = NULL;
            }
#endif
            return p;
        }
    }
    return NULL;  /* Table full */
}

/* ------------------------------------------------------------------ */
/*  Codec helpers                                                      */
/* ------------------------------------------------------------------ */

/* Encode one frame.  Returns encoded byte count, or -1 on error. */
static int encode_frame(jbn_voice_t *v, const int16_t *pcm, int samples,
                        uint8_t *out, int out_cap)
{
    if (samples != JBN_VOICE_FRAME_SAMPLES)
        return -1;

    switch (v->codec) {
    case JBN_VOICE_CODEC_PCM16: {
        int need = samples * (int)sizeof(int16_t);
        if (out_cap < need)
            return -1;
        memcpy(out, pcm, (size_t)need);
        return need;
    }
#ifdef JBN_HAS_OPUS
    case JBN_VOICE_CODEC_OPUS: {
        if (!v->opus_enc)
            return -1;
        int ret = opus_encode(v->opus_enc, pcm, samples, out, out_cap);
        if (ret < 0) {
            JBN_LOG_ERROR("opus_encode: %s", opus_strerror(ret));
            return -1;
        }
        return ret;
    }
#endif
    default:
        return -1;
    }
}

/* Decode one frame into |out| (JBN_VOICE_FRAME_SAMPLES samples).
 * |codec| comes from the wire packet, not the local setting.
 * Returns 0 on success, -1 on error. */
static int decode_frame(voice_peer_t *p, jbn_voice_codec_t codec,
                        const uint8_t *data, int data_len,
                        int16_t *out)
{
    switch (codec) {
    case JBN_VOICE_CODEC_PCM16: {
        int expect = JBN_VOICE_FRAME_SAMPLES * (int)sizeof(int16_t);
        if (data_len < expect)
            return -1;
        memcpy(out, data, (size_t)expect);
        return 0;
    }
#ifdef JBN_HAS_OPUS
    case JBN_VOICE_CODEC_OPUS: {
        if (!p->opus_dec)
            return -1;
        int ret = opus_decode(p->opus_dec, data, data_len, out,
                              JBN_VOICE_FRAME_SAMPLES, 0);
        if (ret < 0) {
            JBN_LOG_ERROR("opus_decode: %s", opus_strerror(ret));
            return -1;
        }
        return 0;
    }
#endif
    default:
        return -1;
    }
}

/* ------------------------------------------------------------------ */
/*  Jitter buffer helpers                                              */
/* ------------------------------------------------------------------ */

static void jitter_insert(voice_peer_t *p, uint16_t seq, const int16_t *pcm)
{
    /* Simple modular ring: map sequence to slot */
    int slot = seq % JBN_VOICE_JITTER_FRAMES;
    voice_jitter_slot_t *s = &p->jitter[slot];
    memcpy(s->pcm, pcm, JBN_VOICE_FRAME_BYTES);
    s->seq    = seq;
    s->filled = 1;
}

/* Read the next expected frame.  If the slot doesn't contain the right
 * sequence, output silence and advance anyway (concealment). */
static int jitter_read(voice_peer_t *p, int16_t *out)
{
    int slot = p->jitter_rd % JBN_VOICE_JITTER_FRAMES;
    voice_jitter_slot_t *s = &p->jitter[slot];

    if (s->filled && s->seq == (uint16_t)p->jitter_rd) {
        memcpy(out, s->pcm, JBN_VOICE_FRAME_BYTES);
        s->filled = 0;
        p->jitter_rd++;
        return 1;  /* Got a real frame */
    }

    /* Missing frame: output silence */
    memset(out, 0, JBN_VOICE_FRAME_BYTES);
    p->jitter_rd++;
    return 0;
}

/* ------------------------------------------------------------------ */
/*  Wire-level send helpers                                            */
/* ------------------------------------------------------------------ */

static int send_voice_data(jbn_voice_t *v, const uint8_t *encoded,
                           int encoded_len)
{
    /* Build: msg_header + voice_data header + encoded payload */
    size_t payload_len = sizeof(jbn_msg_voice_data_t) + (size_t)encoded_len;
    size_t total = JBN_MSG_HEADER_SIZE + payload_len;

    if (total > JBN_VOICE_MAX_PACKET + JBN_MSG_HEADER_SIZE + 16)
        return -1;

    uint8_t buf[JBN_MSG_HEADER_SIZE + sizeof(jbn_msg_voice_data_t)
                + JBN_VOICE_MAX_PACKET];
    if (total > sizeof(buf))
        return -1;

    jbn_msg_header_t *hdr = (jbn_msg_header_t *)buf;
    jbn_msg_init(hdr, JBN_MSG_VOICE_DATA, (uint16_t)payload_len, 0);

    jbn_msg_voice_data_t *vd = (jbn_msg_voice_data_t *)(buf + JBN_MSG_HEADER_SIZE);
    vd->codec    = (uint8_t)v->codec;
    vd->sequence = v->tx_seq;

    memcpy(buf + JBN_MSG_HEADER_SIZE + sizeof(jbn_msg_voice_data_t),
           encoded, (size_t)encoded_len);

    v->tx_seq++;

    /* Broadcast unreliable on voice channel */
    return jbn_transport_broadcast(v->transport,
                                   JBN_ENET_CHANNEL_VOICE,
                                   buf, total,
                                   0 /* unreliable */);
}

static int send_voice_state(jbn_voice_t *v, int talking)
{
    uint8_t buf[JBN_MSG_HEADER_SIZE + sizeof(jbn_msg_voice_state_t)];

    jbn_msg_header_t *hdr = (jbn_msg_header_t *)buf;
    jbn_msg_init(hdr, JBN_MSG_VOICE_STATE,
                 (uint16_t)sizeof(jbn_msg_voice_state_t), 0);

    jbn_msg_voice_state_t *vs = (jbn_msg_voice_state_t *)(buf + JBN_MSG_HEADER_SIZE);
    vs->talking = (uint8_t)(talking ? 1 : 0);

    /* State changes are still sent unreliable on the voice channel —
     * they are small and idempotent; a lost one will be corrected by
     * the next start/stop transition. */
    return jbn_transport_broadcast(v->transport,
                                   JBN_ENET_CHANNEL_VOICE,
                                   buf, sizeof(buf),
                                   0 /* unreliable */);
}

/* ------------------------------------------------------------------ */
/*  Public API                                                         */
/* ------------------------------------------------------------------ */

jbn_voice_t *jbn_voice_create(jbn_transport_t *transport)
{
    if (!transport)
        return NULL;

    jbn_voice_t *v = calloc(1, sizeof(*v));
    if (!v)
        return NULL;

    v->transport = transport;
    v->codec     = JBN_VOICE_CODEC_PCM16;
    v->capturing = 0;
    v->tx_seq    = 0;

    /* Initialize peer slots */
    for (int i = 0; i < JBN_VOICE_MAX_PEERS; i++) {
        v->peers[i].active = 0;
        v->peers[i].volume = 1.0f;
    }

#ifdef JBN_HAS_OPUS
    v->opus_enc = NULL;
#endif

    JBN_LOG_INFO("voice: created (codec=PCM16)");
    return v;
}

void jbn_voice_destroy(jbn_voice_t *v)
{
    if (!v)
        return;

    /* Stop capture if active */
    if (v->capturing)
        jbn_voice_stop_capture(v);

#ifdef JBN_HAS_OPUS
    if (v->opus_enc) {
        opus_encoder_destroy(v->opus_enc);
        v->opus_enc = NULL;
    }
    for (int i = 0; i < JBN_VOICE_MAX_PEERS; i++) {
        if (v->peers[i].active && v->peers[i].opus_dec) {
            opus_decoder_destroy(v->peers[i].opus_dec);
            v->peers[i].opus_dec = NULL;
        }
    }
#endif

    JBN_LOG_INFO("voice: destroyed");
    free(v);
}

int jbn_voice_set_codec(jbn_voice_t *v, jbn_voice_codec_t codec)
{
    if (!v)
        return -1;

    switch (codec) {
    case JBN_VOICE_CODEC_PCM16:
        v->codec = codec;
        JBN_LOG_INFO("voice: codec set to PCM16");
        return 0;

    case JBN_VOICE_CODEC_OPUS:
#ifdef JBN_HAS_OPUS
        /* Create encoder on first use or codec switch */
        if (!v->opus_enc) {
            int err = 0;
            v->opus_enc = opus_encoder_create(JBN_VOICE_SAMPLE_RATE, 1,
                                              OPUS_APPLICATION_VOIP, &err);
            if (err != OPUS_OK || !v->opus_enc) {
                JBN_LOG_ERROR("opus_encoder_create failed: %d", err);
                v->opus_enc = NULL;
                return -1;
            }
            /* Tune for low-latency voice */
            opus_encoder_ctl(v->opus_enc, OPUS_SET_BITRATE(24000));
            opus_encoder_ctl(v->opus_enc, OPUS_SET_SIGNAL(OPUS_SIGNAL_VOICE));
            opus_encoder_ctl(v->opus_enc, OPUS_SET_COMPLEXITY(5));
        }
        v->codec = codec;
        JBN_LOG_INFO("voice: codec set to Opus");
        return 0;
#else
        JBN_LOG_WARN("voice: Opus requested but not compiled in");
        return -1;
#endif

    default:
        return -1;
    }
}

int jbn_voice_start_capture(jbn_voice_t *v)
{
    if (!v)
        return -1;
    if (v->capturing)
        return 0;  /* Already active, idempotent */

    v->capturing = 1;
    send_voice_state(v, 1);
    JBN_LOG_DEBUG("voice: capture started (PTT on)");
    return 0;
}

int jbn_voice_stop_capture(jbn_voice_t *v)
{
    if (!v)
        return -1;
    if (!v->capturing)
        return 0;

    v->capturing = 0;
    send_voice_state(v, 0);
    JBN_LOG_DEBUG("voice: capture stopped (PTT off)");
    return 0;
}

int jbn_voice_submit_frame(jbn_voice_t *v, const int16_t *pcm_data,
                           int samples)
{
    if (!v || !pcm_data)
        return -1;
    if (!v->capturing)
        return -1;
    if (samples != JBN_VOICE_FRAME_SAMPLES)
        return -1;

    uint8_t encoded[JBN_VOICE_MAX_PACKET];
    int encoded_len = encode_frame(v, pcm_data, samples,
                                   encoded, (int)sizeof(encoded));
    if (encoded_len < 0)
        return -1;

    return send_voice_data(v, encoded, encoded_len);
}

void jbn_voice_tick(jbn_voice_t *v, const jbn_transport_event_t *events,
                    int count)
{
    if (!v || !events)
        return;

    for (int i = 0; i < count; i++) {
        const jbn_transport_event_t *ev = &events[i];

        /* Only process voice channel receive events */
        if (ev->type != JBN_TRANSPORT_RECEIVE)
            continue;
        if (ev->channel != JBN_ENET_CHANNEL_VOICE)
            continue;
        if (!ev->data || ev->data_len < JBN_MSG_HEADER_SIZE)
            continue;

        const jbn_msg_header_t *hdr = (const jbn_msg_header_t *)ev->data;
        if (jbn_msg_validate(hdr, ev->data_len) != 0)
            continue;

        uint32_t sender_id = ev->peer ? ev->peer->id : 0;

        switch (hdr->type) {
        case JBN_MSG_VOICE_DATA: {
            if (hdr->payload_len < sizeof(jbn_msg_voice_data_t))
                break;

            const jbn_msg_voice_data_t *vd =
                (const jbn_msg_voice_data_t *)(ev->data + JBN_MSG_HEADER_SIZE);

            jbn_voice_codec_t pkt_codec = (jbn_voice_codec_t)vd->codec;
            uint16_t seq = vd->sequence;
            const uint8_t *audio_data = ev->data + JBN_MSG_HEADER_SIZE
                                        + sizeof(jbn_msg_voice_data_t);
            int audio_len = (int)hdr->payload_len
                            - (int)sizeof(jbn_msg_voice_data_t);
            if (audio_len <= 0)
                break;

            voice_peer_t *p = peer_get_or_create(v, sender_id);
            if (!p)
                break;

            /* Lock onto sender's sequence on first packet */
            if (!p->seq_init) {
                p->next_seq  = seq;
                p->jitter_rd = seq;
                p->seq_init  = 1;
            }

            /* Decode into scratch, then insert into jitter buffer */
            int16_t decoded[JBN_VOICE_FRAME_SAMPLES];
            if (decode_frame(p, pkt_codec, audio_data, audio_len, decoded) == 0) {
                jitter_insert(p, seq, decoded);
                /* Advance expected seq to at least past this packet */
                uint16_t next_min = (uint16_t)(seq + 1);
                /* Wraparound-safe comparison */
                int16_t diff = (int16_t)(next_min - p->next_seq);
                if (diff > 0)
                    p->next_seq = next_min;
            }
            break;
        }

        case JBN_MSG_VOICE_STATE: {
            if (hdr->payload_len < sizeof(jbn_msg_voice_state_t))
                break;

            const jbn_msg_voice_state_t *vs =
                (const jbn_msg_voice_state_t *)(ev->data + JBN_MSG_HEADER_SIZE);

            voice_peer_t *p = peer_get_or_create(v, sender_id);
            if (!p)
                break;

            p->talking = vs->talking ? 1 : 0;
            JBN_LOG_DEBUG("voice: peer %u %s",
                          sender_id, p->talking ? "started talking" : "stopped talking");
            break;
        }

        default:
            break;
        }
    }
}

int jbn_voice_get_output(jbn_voice_t *v, int16_t *pcm_buffer,
                         int max_samples)
{
    if (!v || !pcm_buffer || max_samples < JBN_VOICE_FRAME_SAMPLES)
        return 0;

    /* Clear mix buffer */
    memset(v->mix_buf, 0, sizeof(v->mix_buf));

    int any_mixed = 0;
    int16_t frame[JBN_VOICE_FRAME_SAMPLES];

    for (int i = 0; i < JBN_VOICE_MAX_PEERS; i++) {
        voice_peer_t *p = &v->peers[i];
        if (!p->active || !p->seq_init)
            continue;

        int got = jitter_read(p, frame);
        if (!got && !p->talking) {
            /* No data and not talking: skip (pure silence) */
            continue;
        }

        /* If muted, still read (keeps jitter in sync) but skip mixing */
        if (p->muted)
            continue;

        /* Mix with per-peer volume */
        float vol = p->volume;
        for (int s = 0; s < JBN_VOICE_FRAME_SAMPLES; s++) {
            v->mix_buf[s] += (int32_t)(frame[s] * vol);
        }
        any_mixed = 1;
    }

    if (!any_mixed)
        return 0;

    /* Clamp to int16 range and write output */
    for (int s = 0; s < JBN_VOICE_FRAME_SAMPLES; s++) {
        int32_t sample = v->mix_buf[s];
        if (sample > 32767)
            sample = 32767;
        else if (sample < -32768)
            sample = -32768;
        pcm_buffer[s] = (int16_t)sample;
    }

    return JBN_VOICE_FRAME_SAMPLES;
}

void jbn_voice_set_mute(jbn_voice_t *v, uint32_t peer_id, int muted)
{
    if (!v)
        return;
    voice_peer_t *p = peer_find(v, peer_id);
    if (p) {
        p->muted = muted ? 1 : 0;
        JBN_LOG_DEBUG("voice: peer %u %s", peer_id,
                      p->muted ? "muted" : "unmuted");
    }
}

void jbn_voice_set_volume(jbn_voice_t *v, uint32_t peer_id, float volume)
{
    if (!v)
        return;
    voice_peer_t *p = peer_find(v, peer_id);
    if (p) {
        if (volume < 0.0f) volume = 0.0f;
        if (volume > 1.0f) volume = 1.0f;
        p->volume = volume;
    }
}

int jbn_voice_is_capturing(const jbn_voice_t *v)
{
    return v ? v->capturing : 0;
}

int jbn_voice_peer_is_talking(const jbn_voice_t *v, uint32_t peer_id)
{
    if (!v)
        return 0;
    /* const-correct cast: peer_find doesn't mutate but takes non-const */
    for (int i = 0; i < JBN_VOICE_MAX_PEERS; i++) {
        if (v->peers[i].active && v->peers[i].peer_id == peer_id)
            return v->peers[i].talking;
    }
    return 0;
}
