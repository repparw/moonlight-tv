#include "unity.h"
#include "stream/video/video_submit_queue.h"

#include <SDL.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

typedef struct mock_decoder_t {
    SDL_mutex *mutex;
    SDL_cond *cond;
    bool block_feed;
    int in_feed_count;
    int fed_count;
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

    // Decoder reload completes -> next feed succeeds and arms a single DR_NEED_IDR
    SDL_LockMutex(dec.mutex);
    dec.next_result = SS4S_VIDEO_FEED_OK;
    SDL_UnlockMutex(dec.mutex);

    TEST_ASSERT_EQUAL_INT(DR_OK, submit_simple_frame(q, 3, FRAME_TYPE_PFRAME, "POST_HDR_1"));
    wait_for_fed_count(&dec, 2);
    SDL_Delay(10);

    // Next submit consumes the single DR_NEED_IDR; the one after returns DR_OK
    TEST_ASSERT_EQUAL_INT(DR_NEED_IDR, submit_simple_frame(q, 4, FRAME_TYPE_PFRAME, "POST_HDR_2"));
    wait_for_fed_count(&dec, 3);
    SDL_Delay(10);
    TEST_ASSERT_EQUAL_INT(DR_OK, submit_simple_frame(q, 5, FRAME_TYPE_IDR, "POST_HDR_3"));
    wait_for_fed_count(&dec, 4);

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
    // Because Frame 1 finished with OK while need_idr_on_resume was set by flush, next submit gets DR_NEED_IDR
    TEST_ASSERT_EQUAL_INT(DR_NEED_IDR, submit_simple_frame(q, 3, FRAME_TYPE_PFRAME, "AFTER_FLUSH"));
    wait_for_fed_count(&dec, 2);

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

    // REQUEST_KEYFRAME propagates DR_NEED_IDR on next submit
    SDL_LockMutex(dec.mutex);
    dec.next_result = SS4S_VIDEO_FEED_ERROR;
    SDL_UnlockMutex(dec.mutex);
    TEST_ASSERT_EQUAL_INT(DR_NEED_IDR, submit_simple_frame(q, 2, FRAME_TYPE_IDR, "F2"));
    wait_for_fed_count(&dec, 2);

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

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_resolve_enabled_toggle);
    RUN_TEST(test_fragment_reassembly_and_buffer_grow);
    RUN_TEST(test_bounded_drop_and_idr_overwrite_under_stall);
    RUN_TEST(test_not_ready_discards_stale_and_requests_single_idr_on_resume);
    RUN_TEST(test_flush_discards_pending_and_requests_idr_on_resume);
    RUN_TEST(test_request_keyframe_and_fatal_error);
    RUN_TEST(test_clean_teardown_while_busy);
    return UNITY_END();
}
