#ifndef JBN_VOICE_H
#define JBN_VOICE_H

#include <stdint.h>
#include <stddef.h>

#include "jbn/config.h"
#include "jbn/transport.h"
#include "jbn/protocol.h"

/*
 * Voice chat subsystem for JBN.
 *
 * Uses ENet channel 3 (JBN_ENET_CHANNEL_VOICE) with unreliable delivery
 * for minimum latency. Supports push-to-talk with two codec backends:
 *
 *   PCM16 — raw 16-bit mono 16 kHz (~64 kbps). Always available.
 *   Opus  — compressed, ~16-24 kbps. Gated by JBN_HAS_OPUS at build time.
 *
 * Audio is captured in 20 ms frames (320 samples at 16 kHz).
 * Incoming frames from all unmuted peers are mixed into a single output buffer.
 */

/* Audio parameters */
#define JBN_VOICE_SAMPLE_RATE    16000  /* 16 kHz mono */
#define JBN_VOICE_FRAME_MS       20     /* 20 ms per frame */
#define JBN_VOICE_FRAME_SAMPLES  (JBN_VOICE_SAMPLE_RATE * JBN_VOICE_FRAME_MS / 1000)  /* 320 */
#define JBN_VOICE_FRAME_BYTES    (JBN_VOICE_FRAME_SAMPLES * sizeof(int16_t))           /* 640 */
#define JBN_VOICE_MAX_PACKET     1200   /* Max encoded packet size (Opus max is 1275) */
#define JBN_VOICE_JITTER_FRAMES  3      /* Jitter buffer depth in frames */
#define JBN_VOICE_MAX_PEERS      JBN_MAX_ROOM_MEMBERS

typedef enum jbn_voice_codec {
    JBN_VOICE_CODEC_PCM16 = 0,  /* Raw 16-bit LE mono 16 kHz */
    JBN_VOICE_CODEC_OPUS  = 1,  /* Opus-compressed (requires JBN_HAS_OPUS) */
} jbn_voice_codec_t;

typedef struct jbn_voice jbn_voice_t;

/*
 * Create a voice context bound to the given transport.
 * The transport must remain valid for the lifetime of the voice context.
 * Returns NULL on allocation failure.
 */
jbn_voice_t *jbn_voice_create(jbn_transport_t *transport);

/*
 * Destroy the voice context, releasing all codec state and buffers.
 */
void jbn_voice_destroy(jbn_voice_t *v);

/*
 * Select the codec to use for outgoing voice data.
 * JBN_VOICE_CODEC_OPUS returns -1 if the library was built without Opus.
 * Incoming data is decoded according to its per-packet codec byte regardless
 * of this setting, so mixed codec rooms work transparently.
 */
int jbn_voice_set_codec(jbn_voice_t *v, jbn_voice_codec_t codec);

/*
 * Push-to-talk controls. start_capture sends a VOICE_STATE "talking" notice
 * to peers; stop_capture sends a "silent" notice.
 */
int  jbn_voice_start_capture(jbn_voice_t *v);
int  jbn_voice_stop_capture(jbn_voice_t *v);

/*
 * Submit one frame of captured PCM audio (16-bit signed LE, mono, 16 kHz).
 * |samples| must be JBN_VOICE_FRAME_SAMPLES (320).
 * The frame is encoded with the active codec and broadcast to all peers
 * on ENet channel 3 (unreliable).
 * Returns 0 on success, -1 on error.
 */
int jbn_voice_submit_frame(jbn_voice_t *v, const int16_t *pcm_data,
                           int samples);

/*
 * Process incoming voice packets that arrived since the last tick.
 * Call once per audio callback or at ~50 Hz.  Decodes received frames
 * and places them into per-peer jitter buffers.
 *
 * |events|/|count| is the batch of transport events from jbn_transport_service.
 * Only events on channel JBN_ENET_CHANNEL_VOICE are consumed; others are ignored.
 */
void jbn_voice_tick(jbn_voice_t *v, const jbn_transport_event_t *events,
                    int count);

/*
 * Mix all jitter-buffered peer audio into a single interleaved output buffer.
 * |max_samples| is the capacity of |pcm_buffer| in samples (not bytes).
 * Returns the number of samples written (0 if silence / no peers talking).
 */
int jbn_voice_get_output(jbn_voice_t *v, int16_t *pcm_buffer,
                         int max_samples);

/*
 * Mute or unmute a specific peer. Muted peers' audio is decoded (to keep
 * codec state current) but discarded during mixing.
 */
void jbn_voice_set_mute(jbn_voice_t *v, uint32_t peer_id, int muted);

/*
 * Per-peer volume multiplier. 0.0 = silence, 1.0 = unity gain.
 * Clamped to [0.0, 1.0].
 */
void jbn_voice_set_volume(jbn_voice_t *v, uint32_t peer_id, float volume);

/*
 * Query whether local capture (PTT) is currently active.
 */
int jbn_voice_is_capturing(const jbn_voice_t *v);

/*
 * Query whether a given peer is currently talking (has sent a VOICE_STATE
 * start notice and we have not received a stop).
 */
int jbn_voice_peer_is_talking(const jbn_voice_t *v, uint32_t peer_id);

#endif
