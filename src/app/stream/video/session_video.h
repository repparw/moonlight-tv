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
 * Flush and quiesce the async video submit worker across an exclusive decoder
 * operation (e.g. SetHDRInfo / SizeChanged) so no stale pre-reload frame can
 * reach the reloaded decoder. No-op (returns NULL) in direct submit mode.
 * Always pair with vdec_video_end_exclusive() using the returned token.
 */
void *vdec_video_begin_exclusive(void);

void vdec_video_end_exclusive(void *token);

extern DECODER_RENDERER_CALLBACKS ss4s_dec_callbacks;

