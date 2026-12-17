#pragma once

#include <stdbool.h>

#include <Limelight.h>

extern struct AUDIO_INFO audio_stream_info;

/**
 * Tell the decode side whether video stats are being shown. Turning them on starts a new epoch, so snapshots
 * taken before that are recognisable as stale. Safe to call from any thread.
 */
void vdec_stats_set_enabled(bool enabled);

/** Current stats epoch; changes whenever stats are switched on and whenever a new stream starts. */
int vdec_stats_epoch(void);

/** Whether the active or configured video submit path uses the bounded async handoff queue. */
bool vdec_submit_queue_is_enabled(void);

/**
 * Flush any queued frames in the async handoff queue (no-op in direct submit mode).
 * Call around exclusive decoder operations (e.g. SetHDRInfo / SizeChanged) so stale
 * pre-reload frames are not submitted after the decoder reloads.
 */
void vdec_video_flush(void);

extern DECODER_RENDERER_CALLBACKS ss4s_dec_callbacks;

