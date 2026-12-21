#include "unity.h"
#include "stream/video/video_submit_queue.h"

#include <SDL.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

typedef struct mock_decoder_t {
    SDL_mutex *mutex;
    SDL_cond *cond;
    bool block_before_dequeue;
    bool block_before_feed;
    bool block_feed;
    int in_before_dequeue_count;
    int in_before_feed_count;
    int in_feed_count;
    int fed_count;
    int decoder_generation;
    int fed_generations[16];
    unsigned char last_fed_bytes[16][64];
    size_t last_fed_lengths[16];
    SS4S_VideoFeedFlags last_fed_flags[16];
    SS4S_VideoFeedResult next_result;
    int error_cb_count;
    SS4S_VideoFeedResult last_error_result;
} mock_decoder_t;

static SDL_atomic_t fake_clock_us;

static uint64_t test_clock_us(void) {
    return (uint64_t) SDL_AtomicAdd(&fake_clock_us, 100);
}

static void mock_decoder_init(mock_decoder_t *dec) {
    memset(dec, 0, sizeof(*dec));
    dec->mutex = SDL_CreateMutex();
    dec->cond = SDL_CreateCond();
    dec->next_result = SS4S_VIDEO_FEED_OK;
}

static void mock_decoder_deinit(mock_decoder_t *dec) {
    SDL_DestroyCond(dec->cond);
    SDL_DestroyMutex(dec->mutex);
}

static void mock_before_dequeue_fn(void *userdata) {
    mock_decoder_t *dec = userdata;
    SDL_LockMutex(dec->mutex);
    dec->in_before_dequeue_count++;
    SDL_CondBroadcast(dec->cond);
    while (dec->block_before_dequeue) {
        SDL_CondWait(dec->cond, dec->mutex);
    }
    SDL_UnlockMutex(dec->mutex);
}

static void mock_before_feed_fn(void *userdata) {
    mock_decoder_t *dec = userdata;
    SDL_LockMutex(dec->mutex);
    dec->in_before_feed_count++;
    SDL_CondBroadcast(dec->cond);
    while (dec->block_before_feed) {
        SDL_CondWait(dec->cond, dec->mutex);
    }
    SDL_UnlockMutex(dec->mutex);
}

static SS4S_VideoFeedResult mock_feed_fn(void *userdata, const unsigned char *data, size_t length,
                                         SS4S_VideoFeedFlags flags) {
    mock_decoder_t *dec = userdata;
    SDL_LockMutex(dec->mutex);
    dec->in_feed_count++;
    SDL_CondBroadcast(dec->cond);
    while (dec->block_feed) {
        SDL_CondWait(dec->cond, dec->mutex);
    }
    if (dec->fed_count < 16) {
        size_t copy_len = length < 64 ? length : 64;
        memcpy(dec->last_fed_bytes[dec->fed_count], data, copy_len);
        dec->last_fed_lengths[dec->fed_count] = length;
        dec->last_fed_flags[dec->fed_count] = flags;
        dec->fed_generations[dec->fed_count] = dec->decoder_generation;
    }
    dec->fed_count++;
    SS4S_VideoFeedResult res = dec->next_result;
    SDL_CondBroadcast(dec->cond);
    SDL_UnlockMutex(dec->mutex);
    return res;
}

static void mock_error_fn(void *userdata, SS4S_VideoFeedResult result) {
    mock_decoder_t *dec = userdata;
    SDL_LockMutex(dec->mutex);
    dec->error_cb_count++;
    dec->last_error_result = result;
    SDL_CondBroadcast(dec->cond);
    SDL_UnlockMutex(dec->mutex);
}

static void wait_for_before_dequeue(mock_decoder_t *dec, int target) {
    SDL_LockMutex(dec->mutex);
    while (dec->in_before_dequeue_count < target) {
        SDL_CondWaitTimeout(dec->cond, dec->mutex, 1000);
    }
    SDL_UnlockMutex(dec->mutex);
}

static void wait_for_before_feed(mock_decoder_t *dec, int target) {
    SDL_LockMutex(dec->mutex);
    while (dec->in_before_feed_count < target) {
        SDL_CondWaitTimeout(dec->cond, dec->mutex, 1000);
    }
    SDL_UnlockMutex(dec->mutex);
}

static void wait_for_in_feed(mock_decoder_t *dec, int target) {
    SDL_LockMutex(dec->mutex);
    while (dec->in_feed_count < target) {
        SDL_CondWaitTimeout(dec->cond, dec->mutex, 1000);
    }
    SDL_UnlockMutex(dec->mutex);
}

static void wait_for_fed_count(mock_decoder_t *dec, int target) {
    SDL_LockMutex(dec->mutex);
    while (dec->fed_count < target) {
        SDL_CondWaitTimeout(dec->cond, dec->mutex, 1000);
    }
    SDL_UnlockMutex(dec->mutex);
}

static int submit_simple_frame(video_submit_queue_t *queue, int frame_num, int frame_type, const char *payload) {
    LENTRY entry = {
        .next = NULL,
        .data = (char *) payload,
        .length = (int) strlen(payload),
        .bufferType = BUFFER_TYPE_PICDATA,
    };
    DECODE_UNIT du = {
        .frameNumber = frame_num,
        .frameType = frame_type,
        .fullLength = entry.length,
        .bufferList = &entry,
        .enqueueTimeUs = test_clock_us(),
    };
    SS4S_VideoFeedFlags flags = SS4S_VIDEO_FEED_DATA_FRAME_START | SS4S_VIDEO_FEED_DATA_FRAME_END;
    if (frame_type == FRAME_TYPE_IDR) {
        flags |= SS4S_VIDEO_FEED_DATA_KEYFRAME;
    }
    return video_submit_queue_submit(queue, &du, flags);
}

void setUp(void) {
    SDL_AtomicSet(&fake_clock_us, 1000);
}

void tearDown(void) {}

void test_resolve_enabled_toggle(void) {
    TEST_ASSERT_FALSE(video_submit_queue_resolve_enabled(NULL, false));
    TEST_ASSERT_TRUE(video_submit_queue_resolve_enabled(NULL, true));
    TEST_ASSERT_FALSE(video_submit_queue_resolve_enabled("", false));
    TEST_ASSERT_TRUE(video_submit_queue_resolve_enabled("1", false));
    TEST_ASSERT_TRUE(video_submit_queue_resolve_enabled("true", false));
    TEST_ASSERT_TRUE(video_submit_queue_resolve_enabled("ON", false));
    TEST_ASSERT_FALSE(video_submit_queue_resolve_enabled("0", true));
    TEST_ASSERT_FALSE(video_submit_queue_resolve_enabled("false", true));
    TEST_ASSERT_FALSE(video_submit_queue_resolve_enabled("off", true));
    TEST_ASSERT_FALSE(video_submit_queue_resolve_enabled("bogus", false));
    TEST_ASSERT_TRUE(video_submit_queue_resolve_enabled("bogus", true));
}

void test_fragment_reassembly_and_buffer_grow(void) {
    mock_decoder_t dec;
    mock_decoder_init(&dec);

    video_submit_queue_config_t cfg = {
        .initial_buffer_size = 8,
        .max_buffer_size = 32,
        .feed_fn = mock_feed_fn,
        .error_fn = mock_error_fn,
        .clock_us_fn = test_clock_us,
        .userdata = &dec,
    };
    video_submit_queue_t *q = video_submit_queue_create(&cfg);
    TEST_ASSERT_NOT_NULL(q);

    // 3 linked fragments totaling 15 bytes (> initial 8 bytes, <= max 32 bytes)
    LENTRY e3 = {.next = NULL, .data = "WORLD", .length = 5, .bufferType = BUFFER_TYPE_PICDATA};
    LENTRY e2 = {.next = &e3, .data = "_1234_", .length = 6, .bufferType = BUFFER_TYPE_PICDATA};
    LENTRY e1 = {.next = &e2, .data = "HELO", .length = 4, .bufferType = BUFFER_TYPE_PICDATA};
    DECODE_UNIT du = {
        .frameNumber = 1,
        .frameType = FRAME_TYPE_IDR,
        .fullLength = 15,
        .bufferList = &e1,
        .enqueueTimeUs = test_clock_us(),
    };
    TEST_ASSERT_EQUAL_INT(DR_OK, video_submit_queue_submit(q, &du,
                                                           SS4S_VIDEO_FEED_DATA_FRAME_START |
                                                           SS4S_VIDEO_FEED_DATA_FRAME_END |
                                                           SS4S_VIDEO_FEED_DATA_KEYFRAME));
    wait_for_fed_count(&dec, 1);

    TEST_ASSERT_EQUAL_UINT(15, dec.last_fed_lengths[0]);
    TEST_ASSERT_EQUAL_MEMORY("HELO_1234_WORLD", dec.last_fed_bytes[0], 15);
    TEST_ASSERT_TRUE((dec.last_fed_flags[0] & SS4S_VIDEO_FEED_DATA_KEYFRAME) != 0);

    // Oversized frame (> max 32 bytes) must be rejected with DR_NEED_IDR
    char big[40];
    memset(big, 'X', sizeof(big));
    LENTRY big_entry = {.next = NULL, .data = big, .length = 40, .bufferType = BUFFER_TYPE_PICDATA};
    DECODE_UNIT big_du = {.frameNumber = 2, .frameType = FRAME_TYPE_PFRAME, .fullLength = 40, .bufferList = &big_entry};
    TEST_ASSERT_EQUAL_INT(DR_NEED_IDR, video_submit_queue_submit(q, &big_du, SS4S_VIDEO_FEED_DATA_FRAME_START));

    video_submit_queue_destroy(q);
    mock_decoder_deinit(&dec);
}

void test_bounded_drop_and_idr_overwrite_under_stall(void) {
    mock_decoder_t dec;
    mock_decoder_init(&dec);
    dec.block_feed = true;

    video_submit_queue_config_t cfg = {
        .initial_buffer_size = 64,
        .max_buffer_size = 256,
        .feed_fn = mock_feed_fn,
        .error_fn = mock_error_fn,
        .clock_us_fn = test_clock_us,
        .userdata = &dec,
    };
    video_submit_queue_t *q = video_submit_queue_create(&cfg);
    TEST_ASSERT_NOT_NULL(q);

    // Frame 1 enters mock_feed_fn and stalls (slot 0 in-flight)
    TEST_ASSERT_EQUAL_INT(DR_OK, submit_simple_frame(q, 1, FRAME_TYPE_PFRAME, "FRAME_1"));
    wait_for_in_feed(&dec, 1);

    // Frame 2 goes into pending slot (slot 1 pending) without blocking producer
    TEST_ASSERT_EQUAL_INT(DR_OK, submit_simple_frame(q, 2, FRAME_TYPE_PFRAME, "FRAME_2_STALE"));

    // Frame 3 (non-IDR) arrives while queue is full -> dropped with explicit DR_NEED_IDR
    TEST_ASSERT_EQUAL_INT(DR_NEED_IDR, submit_simple_frame(q, 3, FRAME_TYPE_PFRAME, "FRAME_3_DROP"));

    // Frame 4 (IDR) arrives while queue is full -> overwrites stale pending Frame 2
    TEST_ASSERT_EQUAL_INT(DR_OK, submit_simple_frame(q, 4, FRAME_TYPE_IDR, "FRAME_4_IDR"));

    // Unblock stalled decoder
    SDL_LockMutex(dec.mutex);
    dec.block_feed = false;
    SDL_CondBroadcast(dec.cond);
    SDL_UnlockMutex(dec.mutex);

    wait_for_fed_count(&dec, 2);

    TEST_ASSERT_EQUAL_INT(2, dec.fed_count);
    TEST_ASSERT_EQUAL_MEMORY("FRAME_1", dec.last_fed_bytes[0], 7);
    TEST_ASSERT_EQUAL_MEMORY("FRAME_4_IDR", dec.last_fed_bytes[1], 11);

    video_submit_queue_stats_t stats;
    video_submit_queue_get_stats(q, &stats);
    TEST_ASSERT_EQUAL_UINT64(2, stats.submitted_frames);
    TEST_ASSERT_EQUAL_UINT64(1, stats.dropped_frames);
    TEST_ASSERT_EQUAL_UINT64(1, stats.overwritten_frames);
    TEST_ASSERT_EQUAL_UINT64(2, stats.wakeup_samples);

    uint32_t win_frames = 0, win_time = 0;
    video_submit_queue_take_window_stats(q, &win_frames, &win_time);
    TEST_ASSERT_EQUAL_UINT32(2, win_frames);

    video_submit_queue_destroy(q);
    mock_decoder_deinit(&dec);
}

void test_not_ready_discards_stale_and_requests_single_idr_on_resume(void) {
    mock_decoder_t dec;
    mock_decoder_init(&dec);
    dec.block_feed = true;
    dec.next_result = SS4S_VIDEO_FEED_NOT_READY;

    video_submit_queue_config_t cfg = {
        .initial_buffer_size = 64,
        .max_buffer_size = 256,
        .feed_fn = mock_feed_fn,
        .error_fn = mock_error_fn,
        .clock_us_fn = test_clock_us,
        .userdata = &dec,
    };
    video_submit_queue_t *q = video_submit_queue_create(&cfg);
    TEST_ASSERT_NOT_NULL(q);

    // Frame 1 stalls in feed, Frame 2 is queued behind it
    TEST_ASSERT_EQUAL_INT(DR_OK, submit_simple_frame(q, 1, FRAME_TYPE_PFRAME, "PRE_HDR_1"));
    wait_for_in_feed(&dec, 1);
    TEST_ASSERT_EQUAL_INT(DR_OK, submit_simple_frame(q, 2, FRAME_TYPE_PFRAME, "PRE_HDR_2_STALE"));

    // Release Frame 1 with NOT_READY -> Frame 2 must be discarded
    SDL_LockMutex(dec.mutex);
    dec.block_feed = false;
    SDL_CondBroadcast(dec.cond);
    SDL_UnlockMutex(dec.mutex);
    wait_for_fed_count(&dec, 1);

    // Give submit thread a moment to settle back to idle
    SDL_Delay(20);
    TEST_ASSERT_EQUAL_INT(1, dec.fed_count); // Frame 2 was NOT fed

    // Decoder reload completes -> dependent P-frames must be suppressed until an IDR arrives,
    // requesting recovery (DR_NEED_IDR) on the first post-gap P-frame only.
    SDL_LockMutex(dec.mutex);
    dec.next_result = SS4S_VIDEO_FEED_OK;
    SDL_UnlockMutex(dec.mutex);

    // First post-gap P-frame (P3): suppressed (not fed), requests recovery with DR_NEED_IDR.
    TEST_ASSERT_EQUAL_INT(DR_NEED_IDR, submit_simple_frame(q, 3, FRAME_TYPE_PFRAME, "POST_HDR_P3"));
    // Second post-gap P-frame (P4): suppressed (not fed), returns DR_OK (no duplicate request).
    TEST_ASSERT_EQUAL_INT(DR_OK, submit_simple_frame(q, 4, FRAME_TYPE_PFRAME, "POST_HDR_P4"));
    SDL_Delay(20);
    TEST_ASSERT_EQUAL_INT(1, dec.fed_count); // Neither P3 nor P4 reached the decoder

    // Arriving IDR (IDR5): satisfies recovery, returns DR_OK, and reaches the decoder.
    TEST_ASSERT_EQUAL_INT(DR_OK, submit_simple_frame(q, 5, FRAME_TYPE_IDR, "POST_HDR_IDR5"));
    wait_for_fed_count(&dec, 2);

    // Subsequent dependent P-frame (P6) after IDR5: returns DR_OK and reaches the decoder.
    TEST_ASSERT_EQUAL_INT(DR_OK, submit_simple_frame(q, 6, FRAME_TYPE_PFRAME, "POST_HDR_P6"));
    wait_for_fed_count(&dec, 3);

    // Assert exact frame sequence that reached the decoder: [PRE_HDR_1, POST_HDR_IDR5, POST_HDR_P6]
    TEST_ASSERT_EQUAL_INT(3, dec.fed_count);
    TEST_ASSERT_EQUAL_UINT(9, dec.last_fed_lengths[0]);
    TEST_ASSERT_EQUAL_MEMORY("PRE_HDR_1", dec.last_fed_bytes[0], 9);
    TEST_ASSERT_EQUAL_UINT(13, dec.last_fed_lengths[1]);
    TEST_ASSERT_EQUAL_MEMORY("POST_HDR_IDR5", dec.last_fed_bytes[1], 13);
    TEST_ASSERT_TRUE((dec.last_fed_flags[1] & SS4S_VIDEO_FEED_DATA_KEYFRAME) != 0);
    TEST_ASSERT_EQUAL_UINT(11, dec.last_fed_lengths[2]);
    TEST_ASSERT_EQUAL_MEMORY("POST_HDR_P6", dec.last_fed_bytes[2], 11);

    video_submit_queue_stats_t stats;
    video_submit_queue_get_stats(q, &stats);
    TEST_ASSERT_EQUAL_UINT64(2, stats.submitted_frames); // IDR5 + P6 (PRE_HDR_1 returned NOT_READY)
    TEST_ASSERT_EQUAL_UINT64(3, stats.dropped_frames);   // PRE_HDR_2_STALE + P3 + P4

    video_submit_queue_destroy(q);
    mock_decoder_deinit(&dec);
}

void test_not_ready_satisfied_by_immediate_idr(void) {
    mock_decoder_t dec;
    mock_decoder_init(&dec);
    dec.block_feed = true;
    dec.next_result = SS4S_VIDEO_FEED_NOT_READY;

    video_submit_queue_config_t cfg = {
        .initial_buffer_size = 64,
        .max_buffer_size = 256,
        .feed_fn = mock_feed_fn,
        .error_fn = mock_error_fn,
        .clock_us_fn = test_clock_us,
        .userdata = &dec,
    };
    video_submit_queue_t *q = video_submit_queue_create(&cfg);
    TEST_ASSERT_NOT_NULL(q);

    TEST_ASSERT_EQUAL_INT(DR_OK, submit_simple_frame(q, 1, FRAME_TYPE_PFRAME, "PRE_HDR_1"));
    wait_for_in_feed(&dec, 1);
    TEST_ASSERT_EQUAL_INT(DR_OK, submit_simple_frame(q, 2, FRAME_TYPE_PFRAME, "PRE_HDR_2_STALE"));

    SDL_LockMutex(dec.mutex);
    dec.block_feed = false;
    SDL_CondBroadcast(dec.cond);
    SDL_UnlockMutex(dec.mutex);
    wait_for_fed_count(&dec, 1);
    SDL_Delay(20);
    TEST_ASSERT_EQUAL_INT(1, dec.fed_count);

    SDL_LockMutex(dec.mutex);
    dec.next_result = SS4S_VIDEO_FEED_OK;
    SDL_UnlockMutex(dec.mutex);

    // An arriving IDR immediately after the gap satisfies recovery directly (returns DR_OK, not DR_NEED_IDR).
    TEST_ASSERT_EQUAL_INT(DR_OK, submit_simple_frame(q, 3, FRAME_TYPE_IDR, "POST_HDR_IDR3"));
    wait_for_fed_count(&dec, 2);

    // Subsequent P-frame flows normally without suppression or spurious DR_NEED_IDR.
    TEST_ASSERT_EQUAL_INT(DR_OK, submit_simple_frame(q, 4, FRAME_TYPE_PFRAME, "POST_HDR_P4"));
    wait_for_fed_count(&dec, 3);

    TEST_ASSERT_EQUAL_INT(3, dec.fed_count);
    TEST_ASSERT_EQUAL_MEMORY("PRE_HDR_1", dec.last_fed_bytes[0], 9);
    TEST_ASSERT_EQUAL_MEMORY("POST_HDR_IDR3", dec.last_fed_bytes[1], 13);
    TEST_ASSERT_EQUAL_MEMORY("POST_HDR_P4", dec.last_fed_bytes[2], 11);

    video_submit_queue_destroy(q);
    mock_decoder_deinit(&dec);
}

void test_flush_discards_pending_and_requests_idr_on_resume(void) {
    mock_decoder_t dec;
    mock_decoder_init(&dec);
    dec.block_feed = true;

    video_submit_queue_config_t cfg = {
        .initial_buffer_size = 64,
        .max_buffer_size = 256,
        .feed_fn = mock_feed_fn,
        .error_fn = mock_error_fn,
        .clock_us_fn = test_clock_us,
        .userdata = &dec,
    };
    video_submit_queue_t *q = video_submit_queue_create(&cfg);
    TEST_ASSERT_NOT_NULL(q);

    TEST_ASSERT_EQUAL_INT(DR_OK, submit_simple_frame(q, 1, FRAME_TYPE_PFRAME, "IN_FLIGHT"));
    wait_for_in_feed(&dec, 1);
    TEST_ASSERT_EQUAL_INT(DR_OK, submit_simple_frame(q, 2, FRAME_TYPE_PFRAME, "PENDING_STALE"));

    // Explicit flush (as called by streaming_set_hdr)
    video_submit_queue_flush(q);

    SDL_LockMutex(dec.mutex);
    dec.block_feed = false;
    SDL_CondBroadcast(dec.cond);
    SDL_UnlockMutex(dec.mutex);
    wait_for_fed_count(&dec, 1);
    SDL_Delay(20);

    TEST_ASSERT_EQUAL_INT(1, dec.fed_count); // PENDING_STALE was never fed
    // First post-flush P-frame requests DR_NEED_IDR and is suppressed; next P-frame is suppressed with DR_OK.
    TEST_ASSERT_EQUAL_INT(DR_NEED_IDR, submit_simple_frame(q, 3, FRAME_TYPE_PFRAME, "AFTER_FLUSH_P3"));
    TEST_ASSERT_EQUAL_INT(DR_OK, submit_simple_frame(q, 4, FRAME_TYPE_PFRAME, "AFTER_FLUSH_P4"));
    SDL_Delay(20);
    TEST_ASSERT_EQUAL_INT(1, dec.fed_count); // Neither post-flush P-frame reached the decoder

    // Arriving IDR satisfies recovery and reaches the decoder.
    TEST_ASSERT_EQUAL_INT(DR_OK, submit_simple_frame(q, 5, FRAME_TYPE_IDR, "AFTER_FLUSH_IDR5"));
    wait_for_fed_count(&dec, 2);

    TEST_ASSERT_EQUAL_INT(2, dec.fed_count);
    TEST_ASSERT_EQUAL_MEMORY("IN_FLIGHT", dec.last_fed_bytes[0], 9);
    TEST_ASSERT_EQUAL_MEMORY("AFTER_FLUSH_IDR5", dec.last_fed_bytes[1], 16);

    video_submit_queue_destroy(q);
    mock_decoder_deinit(&dec);
}

void test_request_keyframe_and_fatal_error(void) {
    mock_decoder_t dec;
    mock_decoder_init(&dec);
    dec.next_result = SS4S_VIDEO_FEED_REQUEST_KEYFRAME;

    video_submit_queue_config_t cfg = {
        .initial_buffer_size = 64,
        .max_buffer_size = 256,
        .feed_fn = mock_feed_fn,
        .error_fn = mock_error_fn,
        .clock_us_fn = test_clock_us,
        .userdata = &dec,
    };
    video_submit_queue_t *q = video_submit_queue_create(&cfg);
    TEST_ASSERT_NOT_NULL(q);

    TEST_ASSERT_EQUAL_INT(DR_OK, submit_simple_frame(q, 1, FRAME_TYPE_PFRAME, "F1"));
    wait_for_fed_count(&dec, 1);
    SDL_Delay(10);

    // REQUEST_KEYFRAME suppresses dependent P-frames and propagates DR_NEED_IDR on the first post-gap P-frame.
    SDL_LockMutex(dec.mutex);
    dec.next_result = SS4S_VIDEO_FEED_ERROR;
    SDL_UnlockMutex(dec.mutex);
    TEST_ASSERT_EQUAL_INT(DR_NEED_IDR, submit_simple_frame(q, 2, FRAME_TYPE_PFRAME, "F2_SUPPRESSED"));
    SDL_Delay(20);
    TEST_ASSERT_EQUAL_INT(1, dec.fed_count);

    // Arriving IDR satisfies recovery, returns DR_OK, reaches decoder, and triggers fatal error callback.
    TEST_ASSERT_EQUAL_INT(DR_OK, submit_simple_frame(q, 3, FRAME_TYPE_IDR, "F3_IDR"));
    wait_for_fed_count(&dec, 2);
    TEST_ASSERT_EQUAL_MEMORY("F1", dec.last_fed_bytes[0], 2);
    TEST_ASSERT_EQUAL_MEMORY("F3_IDR", dec.last_fed_bytes[1], 6);

    SDL_LockMutex(dec.mutex);
    while (dec.error_cb_count < 1) {
        SDL_CondWaitTimeout(dec.cond, dec.mutex, 1000);
    }
    int err_count = dec.error_cb_count;
    SS4S_VideoFeedResult err_res = dec.last_error_result;
    SDL_UnlockMutex(dec.mutex);

    TEST_ASSERT_EQUAL_INT(1, err_count);
    TEST_ASSERT_EQUAL_INT(SS4S_VIDEO_FEED_ERROR, err_res);

    // Subsequent submits after fatal error are ignored cleanly
    TEST_ASSERT_EQUAL_INT(DR_OK, submit_simple_frame(q, 3, FRAME_TYPE_PFRAME, "F3"));

    video_submit_queue_destroy(q);
    mock_decoder_deinit(&dec);
}

void test_clean_teardown_while_busy(void) {
    mock_decoder_t dec;
    mock_decoder_init(&dec);
    dec.block_feed = true;

    video_submit_queue_config_t cfg = {
        .initial_buffer_size = 64,
        .max_buffer_size = 256,
        .feed_fn = mock_feed_fn,
        .error_fn = mock_error_fn,
        .clock_us_fn = test_clock_us,
        .userdata = &dec,
    };
    video_submit_queue_t *q = video_submit_queue_create(&cfg);
    TEST_ASSERT_NOT_NULL(q);

    TEST_ASSERT_EQUAL_INT(DR_OK, submit_simple_frame(q, 1, FRAME_TYPE_PFRAME, "BUSY_1"));
    wait_for_in_feed(&dec, 1);
    TEST_ASSERT_EQUAL_INT(DR_OK, submit_simple_frame(q, 2, FRAME_TYPE_PFRAME, "BUSY_2"));

    // Unblock feed and immediately destroy -> must join thread and free all slots cleanly
    SDL_LockMutex(dec.mutex);
    dec.block_feed = false;
    SDL_CondBroadcast(dec.cond);
    SDL_UnlockMutex(dec.mutex);

    video_submit_queue_destroy(q);
    mock_decoder_deinit(&dec);
}

void test_back_to_back_submits_with_worker_paused(void) {
    mock_decoder_t dec;
    mock_decoder_init(&dec);
    dec.block_before_dequeue = true;

    video_submit_queue_config_t cfg = {
        .initial_buffer_size = 64,
        .max_buffer_size = 256,
        .feed_fn = mock_feed_fn,
        .error_fn = mock_error_fn,
        .clock_us_fn = test_clock_us,
        .before_dequeue_fn = mock_before_dequeue_fn,
        .userdata = &dec,
    };
    video_submit_queue_t *q = video_submit_queue_create(&cfg);
    TEST_ASSERT_NOT_NULL(q);
    wait_for_before_dequeue(&dec, 1);

    // Worker has not dequeued anything yet: both slots start SLOT_FREE.
    // Frame 1 occupies pending_slot while the second slot is still SLOT_FREE.
    TEST_ASSERT_EQUAL_INT(DR_OK, submit_simple_frame(q, 1, FRAME_TYPE_PFRAME, "PENDING_1"));

    // Frame 2 (non-IDR) arrives before worker dequeues Frame 1 -> must drop with DR_NEED_IDR
    // instead of reserving the second free slot and asserting/stranding Frame 1.
    TEST_ASSERT_EQUAL_INT(DR_NEED_IDR, submit_simple_frame(q, 2, FRAME_TYPE_PFRAME, "DROP_2"));

    // Frame 3 (IDR) arrives before worker dequeues Frame 1 -> must overwrite pending_slot.
    TEST_ASSERT_EQUAL_INT(DR_OK, submit_simple_frame(q, 3, FRAME_TYPE_IDR, "OVERWRITE_3_IDR"));

    // Another non-IDR while still paused -> dropped cleanly.
    TEST_ASSERT_EQUAL_INT(DR_NEED_IDR, submit_simple_frame(q, 4, FRAME_TYPE_PFRAME, "DROP_4"));

    // Release the worker and confirm only the overwriting IDR is fed.
    SDL_LockMutex(dec.mutex);
    dec.block_before_dequeue = false;
    SDL_CondBroadcast(dec.cond);
    SDL_UnlockMutex(dec.mutex);
    wait_for_fed_count(&dec, 1);

    TEST_ASSERT_EQUAL_INT(1, dec.fed_count);
    TEST_ASSERT_EQUAL_MEMORY("OVERWRITE_3_IDR", dec.last_fed_bytes[0], 15);

    video_submit_queue_stats_t stats;
    video_submit_queue_get_stats(q, &stats);
    TEST_ASSERT_EQUAL_UINT64(1, stats.submitted_frames);
    TEST_ASSERT_EQUAL_UINT64(2, stats.dropped_frames);
    TEST_ASSERT_EQUAL_UINT64(1, stats.overwritten_frames);

    // Verify neither slot was stranded: recover with an IDR into slot A, stall it in feed,
    // and queue a dependent P-frame into slot B behind it.
    SDL_LockMutex(dec.mutex);
    dec.block_feed = true;
    SDL_UnlockMutex(dec.mutex);

    TEST_ASSERT_EQUAL_INT(DR_OK, submit_simple_frame(q, 5, FRAME_TYPE_IDR, "VERIFY_SLOT_A"));
    wait_for_in_feed(&dec, 2);
    TEST_ASSERT_EQUAL_INT(DR_OK, submit_simple_frame(q, 6, FRAME_TYPE_PFRAME, "VERIFY_SLOT_B"));

    SDL_LockMutex(dec.mutex);
    dec.block_feed = false;
    SDL_CondBroadcast(dec.cond);
    SDL_UnlockMutex(dec.mutex);
    wait_for_fed_count(&dec, 3);

    TEST_ASSERT_EQUAL_MEMORY("VERIFY_SLOT_A", dec.last_fed_bytes[1], 13);
    TEST_ASSERT_EQUAL_MEMORY("VERIFY_SLOT_B", dec.last_fed_bytes[2], 13);

    video_submit_queue_destroy(q);
    mock_decoder_deinit(&dec);
}

typedef struct hdr_reload_ctx_t {
    video_submit_queue_t *queue;
    mock_decoder_t *dec;
    bool pause_entering;
    bool reload_completed;
} hdr_reload_ctx_t;

static int hdr_reload_thread_proc(void *arg) {
    hdr_reload_ctx_t *ctx = arg;
    SDL_LockMutex(ctx->dec->mutex);
    ctx->pause_entering = true;
    SDL_CondBroadcast(ctx->dec->cond);
    SDL_UnlockMutex(ctx->dec->mutex);

    video_submit_queue_pause(ctx->queue);

    SDL_LockMutex(ctx->dec->mutex);
    ctx->dec->decoder_generation++;
    ctx->reload_completed = true;
    SDL_CondBroadcast(ctx->dec->cond);
    SDL_UnlockMutex(ctx->dec->mutex);

    video_submit_queue_resume(ctx->queue);
    return 0;
}

void test_pause_quiesces_worker_at_barrier_before_feed(void) {
    mock_decoder_t dec;
    mock_decoder_init(&dec);
    dec.block_before_feed = true;

    video_submit_queue_config_t cfg = {
        .initial_buffer_size = 64,
        .max_buffer_size = 256,
        .feed_fn = mock_feed_fn,
        .error_fn = mock_error_fn,
        .clock_us_fn = test_clock_us,
        .before_feed_fn = mock_before_feed_fn,
        .userdata = &dec,
    };
    video_submit_queue_t *q = video_submit_queue_create(&cfg);
    TEST_ASSERT_NOT_NULL(q);

    // Submit an old pre-HDR frame and hold the worker at the barrier immediately after
    // pending_slot is cleared and queue->mutex is unlocked, right before feed_fn runs.
    TEST_ASSERT_EQUAL_INT(DR_OK, submit_simple_frame(q, 1, FRAME_TYPE_PFRAME, "PRE_HDR_OLD"));
    wait_for_before_feed(&dec, 1);

    // Start an HDR reload sequence (pause -> reload decoder -> resume) on another thread.
    hdr_reload_ctx_t reload_ctx = {
        .queue = q,
        .dec = &dec,
        .pause_entering = false,
        .reload_completed = false,
    };
    SDL_Thread *reload_thread = SDL_CreateThread(hdr_reload_thread_proc, "hdr_reload", &reload_ctx);
    TEST_ASSERT_NOT_NULL(reload_thread);

    SDL_LockMutex(dec.mutex);
    while (!reload_ctx.pause_entering) {
        SDL_CondWaitTimeout(dec.cond, dec.mutex, 1000);
    }
    SDL_UnlockMutex(dec.mutex);

    // Pause must wait for the worker at the pre-feed barrier; decoder reload must NOT run yet.
    SDL_Delay(25);
    SDL_LockMutex(dec.mutex);
    bool completed_early = reload_ctx.reload_completed;
    int gen_before_release = dec.decoder_generation;
    SDL_UnlockMutex(dec.mutex);
    TEST_ASSERT_FALSE(completed_early);
    TEST_ASSERT_EQUAL_INT(0, gen_before_release);

    // A frame arriving while paused is dropped cleanly without reaching the decoder.
    TEST_ASSERT_EQUAL_INT(DR_OK, submit_simple_frame(q, 2, FRAME_TYPE_PFRAME, "MID_RELOAD_DROP"));

    // Release the pre-feed barrier: PRE_HDR_OLD must feed into generation 0 (pre-reload),
    // after which pause unblocks, decoder reloads to generation 1, and resume completes.
    SDL_LockMutex(dec.mutex);
    dec.block_before_feed = false;
    SDL_CondBroadcast(dec.cond);
    SDL_UnlockMutex(dec.mutex);

    SDL_WaitThread(reload_thread, NULL);

    SDL_LockMutex(dec.mutex);
    TEST_ASSERT_TRUE(reload_ctx.reload_completed);
    TEST_ASSERT_EQUAL_INT(1, dec.decoder_generation);
    TEST_ASSERT_EQUAL_INT(1, dec.fed_count);
    TEST_ASSERT_EQUAL_INT(0, dec.fed_generations[0]);
    TEST_ASSERT_EQUAL_MEMORY("PRE_HDR_OLD", dec.last_fed_bytes[0], 11);
    SDL_UnlockMutex(dec.mutex);

    // Post-reload dependent P-frames are suppressed until a keyframe arrives:
    // first post-reload P-frame requests DR_NEED_IDR, second returns DR_OK, neither reaches generation 1.
    TEST_ASSERT_EQUAL_INT(DR_NEED_IDR, submit_simple_frame(q, 3, FRAME_TYPE_PFRAME, "POST_HDR_P3"));
    TEST_ASSERT_EQUAL_INT(DR_OK, submit_simple_frame(q, 4, FRAME_TYPE_PFRAME, "POST_HDR_P4"));
    SDL_Delay(20);
    TEST_ASSERT_EQUAL_INT(1, dec.fed_count);

    // Arriving IDR satisfies recovery, returns DR_OK, and is the first frame fed into generation 1.
    TEST_ASSERT_EQUAL_INT(DR_OK, submit_simple_frame(q, 5, FRAME_TYPE_IDR, "POST_HDR_IDR5"));
    wait_for_fed_count(&dec, 2);
    TEST_ASSERT_EQUAL_INT(1, dec.fed_generations[1]);
    TEST_ASSERT_EQUAL_MEMORY("POST_HDR_IDR5", dec.last_fed_bytes[1], 13);

    // Subsequent P-frame returns DR_OK and feeds into generation 1.
    TEST_ASSERT_EQUAL_INT(DR_OK, submit_simple_frame(q, 6, FRAME_TYPE_PFRAME, "POST_HDR_P6"));
    wait_for_fed_count(&dec, 3);
    TEST_ASSERT_EQUAL_INT(1, dec.fed_generations[2]);
    TEST_ASSERT_EQUAL_MEMORY("POST_HDR_P6", dec.last_fed_bytes[2], 11);

    video_submit_queue_destroy(q);
    mock_decoder_deinit(&dec);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_resolve_enabled_toggle);
    RUN_TEST(test_fragment_reassembly_and_buffer_grow);
    RUN_TEST(test_bounded_drop_and_idr_overwrite_under_stall);
    RUN_TEST(test_not_ready_discards_stale_and_requests_single_idr_on_resume);
    RUN_TEST(test_not_ready_satisfied_by_immediate_idr);
    RUN_TEST(test_flush_discards_pending_and_requests_idr_on_resume);
    RUN_TEST(test_request_keyframe_and_fatal_error);
    RUN_TEST(test_clean_teardown_while_busy);
    RUN_TEST(test_back_to_back_submits_with_worker_paused);
    RUN_TEST(test_pause_quiesces_worker_at_barrier_before_feed);
    return UNITY_END();
}
