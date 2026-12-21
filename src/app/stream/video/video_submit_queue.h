#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <Limelight.h>
#include "ss4s/video.h"

#define VIDEO_SUBMIT_QUEUE_SLOTS 2

typedef struct video_submit_queue_t video_submit_queue_t;

typedef SS4S_VideoFeedResult (*video_submit_feed_fn)(void *userdata, const unsigned char *data, size_t length,
                                                     SS4S_VideoFeedFlags flags);
typedef void (*video_submit_error_fn)(void *userdata, SS4S_VideoFeedResult result);
typedef uint64_t (*video_submit_clock_us_fn)(void);
typedef void (*video_submit_hook_fn)(void *userdata);

typedef struct video_submit_queue_config_t {
    size_t initial_buffer_size;
    size_t max_buffer_size;
    video_submit_feed_fn feed_fn;
    video_submit_error_fn error_fn;
    video_submit_clock_us_fn clock_us_fn;
    video_submit_hook_fn before_dequeue_fn;
    video_submit_hook_fn before_feed_fn;
    void *userdata;
} video_submit_queue_config_t;

typedef struct video_submit_queue_stats_t {
    uint64_t submitted_frames;
    uint64_t dropped_frames;
    uint64_t overwritten_frames;
    uint64_t wakeup_samples;
    uint64_t total_wakeup_us;
    uint64_t max_wakeup_us;
} video_submit_queue_stats_t;

/**
 * Resolve whether decoupled video submission is enabled from an optional runtime
 * environment variable ("1"/"true" enables, "0"/"false" disables) and a build default.
 */
bool video_submit_queue_resolve_enabled(const char *env_value, bool build_default);

video_submit_queue_t *video_submit_queue_create(const video_submit_queue_config_t *config);

void video_submit_queue_destroy(video_submit_queue_t *queue);

/**
 * Assemble decode_unit fragments into a bounded pre-allocated slot and hand it off to
 * the dedicated submit thread. Returns DR_OK or DR_NEED_IDR.
 */
int video_submit_queue_submit(video_submit_queue_t *queue, PDECODE_UNIT decode_unit, SS4S_VideoFeedFlags flags);

/**
 * Discard any queued (not yet submitted) frame and advance the flush epoch so frames
 * mid-assembly during an exclusive decoder op (HDR toggle, resolution change) are not
 * submitted after reload. If a queued frame is discarded, dependent non-IDR frames
 * are suppressed until a keyframe arrives.
 */
void video_submit_queue_flush(video_submit_queue_t *queue);

/**
 * Flush any queued frame, advance the flush epoch, and block until any in-flight
 * worker feed completes. While paused, the submit thread will not dequeue or feed
 * frames and incoming submits are dropped; after resume, dependent non-IDR frames
 * are suppressed (requesting DR_NEED_IDR on the first post-gap P-frame) until an
 * arriving IDR satisfies recovery.
 * Pair with video_submit_queue_resume().
 */
void video_submit_queue_pause(video_submit_queue_t *queue);

/**
 * Resume the submit thread after an exclusive decoder operation completes.
 */
void video_submit_queue_resume(video_submit_queue_t *queue);

/**
 * Atomically read and reset the per-window submitted frame count and submit time sum.
 */
void video_submit_queue_take_window_stats(video_submit_queue_t *queue, uint32_t *submitted_frames,
                                          uint32_t *total_submit_time_us);

/**
 * Snapshot cumulative queue telemetry (wakeup latency, drops, overwrites, submitted frames).
 */
void video_submit_queue_get_stats(video_submit_queue_t *queue, video_submit_queue_stats_t *out);
