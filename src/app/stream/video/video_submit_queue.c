#include "video_submit_queue.h"

#include "logging.h"

#include <SDL.h>
#include <assert.h>
#include <stdlib.h>
#include <string.h>

typedef enum video_submit_slot_state_t {
    SLOT_FREE = 0,
    SLOT_PRODUCER = 1,
    SLOT_PENDING = 2,
    SLOT_IN_FLIGHT = 3,
} video_submit_slot_state_t;

typedef struct video_submit_slot_t {
    unsigned char *data;
    size_t capacity;
    size_t length;
    SS4S_VideoFeedFlags flags;
    int frame_type;
    uint64_t enqueue_time_us;
    uint64_t queue_push_time_us;
    video_submit_slot_state_t state;
} video_submit_slot_t;

struct video_submit_queue_t {
    video_submit_slot_t slots[VIDEO_SUBMIT_QUEUE_SLOTS];
    size_t initial_buffer_size;
    size_t max_buffer_size;
    video_submit_feed_fn feed_fn;
    video_submit_error_fn error_fn;
    video_submit_clock_us_fn clock_us_fn;
    video_submit_hook_fn before_dequeue_fn;
    video_submit_hook_fn before_feed_fn;
    void *userdata;

    int pending_slot;
    int pause_count;
    uint64_t flush_epoch;
    bool worker_in_feed;
    bool stopping;
    bool fatal_error;
    bool awaiting_idr;
    bool need_idr_request;

    uint32_t window_submitted_frames;
    uint32_t window_submit_time_us;
    video_submit_queue_stats_t stats;

    SDL_mutex *mutex;
    SDL_cond *cond;
    SDL_cond *quiesce_cond;
    SDL_Thread *thread;
};

static uint64_t default_clock_us(void) {
    return LiGetMicroseconds();
}

bool video_submit_queue_resolve_enabled(const char *env_value, bool build_default) {
    if (env_value == NULL || env_value[0] == '\0') {
        return build_default;
    }
    if (strcmp(env_value, "1") == 0 || SDL_strcasecmp(env_value, "true") == 0 ||
        SDL_strcasecmp(env_value, "on") == 0 || SDL_strcasecmp(env_value, "yes") == 0) {
        return true;
    }
    if (strcmp(env_value, "0") == 0 || SDL_strcasecmp(env_value, "false") == 0 ||
        SDL_strcasecmp(env_value, "off") == 0 || SDL_strcasecmp(env_value, "no") == 0) {
        return false;
    }
    return build_default;
}

static int find_free_slot_locked(const video_submit_queue_t *queue) {
    for (int i = 0; i < VIDEO_SUBMIT_QUEUE_SLOTS; i++) {
        if (queue->slots[i].state == SLOT_FREE) {
            return i;
        }
    }
    return -1;
}

static void discard_pending_locked(video_submit_queue_t *queue, bool count_drop) {
    if (queue->pending_slot >= 0) {
        queue->slots[queue->pending_slot].state = SLOT_FREE;
        queue->pending_slot = -1;
        if (count_drop) {
            queue->stats.dropped_frames++;
        }
    }
}

static int submit_thread_proc(void *arg) {
    video_submit_queue_t *queue = arg;
    if (queue->before_dequeue_fn != NULL) {
        queue->before_dequeue_fn(queue->userdata);
    }
    SDL_LockMutex(queue->mutex);
    while (!queue->stopping) {
        while (!queue->stopping && (queue->pause_count > 0 || queue->pending_slot < 0)) {
            SDL_CondWait(queue->cond, queue->mutex);
        }
        if (queue->stopping) {
            break;
        }
        int slot_idx = queue->pending_slot;
        queue->pending_slot = -1;
        video_submit_slot_t *slot = &queue->slots[slot_idx];
        slot->state = SLOT_IN_FLIGHT;
        queue->worker_in_feed = true;

        const unsigned char *data = slot->data;
        size_t length = slot->length;
        SS4S_VideoFeedFlags flags = slot->flags;
        uint64_t enqueue_time_us = slot->enqueue_time_us;
        uint64_t queue_push_time_us = slot->queue_push_time_us;
        SDL_UnlockMutex(queue->mutex);

        if (queue->before_feed_fn != NULL) {
            queue->before_feed_fn(queue->userdata);
        }

        uint64_t wakeup_now = queue->clock_us_fn();
        uint64_t wakeup_us = wakeup_now > queue_push_time_us ? (wakeup_now - queue_push_time_us) : 0;

        SS4S_VideoFeedResult result = queue->feed_fn(queue->userdata, data, length, flags);
        uint64_t after_feed_us = queue->clock_us_fn();

        SDL_LockMutex(queue->mutex);
        slot->state = SLOT_FREE;
        queue->worker_in_feed = false;
        queue->stats.wakeup_samples++;
        queue->stats.total_wakeup_us += wakeup_us;
        if (wakeup_us > queue->stats.max_wakeup_us) {
            queue->stats.max_wakeup_us = wakeup_us;
        }

        if (result == SS4S_VIDEO_FEED_OK) {
            queue->stats.submitted_frames++;
            queue->window_submitted_frames++;
            if (after_feed_us >= enqueue_time_us) {
                queue->window_submit_time_us += (uint32_t) (after_feed_us - enqueue_time_us);
            }
        } else if (result == SS4S_VIDEO_FEED_REQUEST_KEYFRAME) {
            if (queue->pending_slot < 0 || queue->slots[queue->pending_slot].frame_type != FRAME_TYPE_IDR) {
                queue->awaiting_idr = true;
                queue->need_idr_request = true;
                queue->flush_epoch++;
                discard_pending_locked(queue, true);
            }
        } else if (result == SS4S_VIDEO_FEED_NOT_READY) {
            // Decoder is in an exclusive op (SetHDRInfo / SizeChanged). Drop any queued
            // stale frames and suppress dependent pictures until a keyframe arrives.
            queue->awaiting_idr = true;
            queue->need_idr_request = true;
            queue->flush_epoch++;
            discard_pending_locked(queue, true);
        } else {
            bool should_notify = !queue->fatal_error && !queue->stopping;
            queue->fatal_error = true;
            discard_pending_locked(queue, false);
            SDL_CondBroadcast(queue->quiesce_cond);
            if (should_notify && queue->error_fn != NULL) {
                SDL_UnlockMutex(queue->mutex);
                queue->error_fn(queue->userdata, result);
                SDL_LockMutex(queue->mutex);
            }
            continue;
        }
        SDL_CondBroadcast(queue->quiesce_cond);
    }
    SDL_UnlockMutex(queue->mutex);
    return 0;
}

video_submit_queue_t *video_submit_queue_create(const video_submit_queue_config_t *config) {
    assert(config != NULL);
    assert(config->feed_fn != NULL);
    assert(config->initial_buffer_size > 0);
    assert(config->max_buffer_size >= config->initial_buffer_size);

    video_submit_queue_t *queue = calloc(1, sizeof(*queue));
    if (queue == NULL) {
        return NULL;
    }
    queue->initial_buffer_size = config->initial_buffer_size;
    queue->max_buffer_size = config->max_buffer_size;
    queue->feed_fn = config->feed_fn;
    queue->error_fn = config->error_fn;
    queue->clock_us_fn = config->clock_us_fn != NULL ? config->clock_us_fn : default_clock_us;
    queue->before_dequeue_fn = config->before_dequeue_fn;
    queue->before_feed_fn = config->before_feed_fn;
    queue->userdata = config->userdata;
    queue->pending_slot = -1;

    for (int i = 0; i < VIDEO_SUBMIT_QUEUE_SLOTS; i++) {
        queue->slots[i].data = malloc(config->initial_buffer_size);
        if (queue->slots[i].data == NULL) {
            goto fail;
        }
        queue->slots[i].capacity = config->initial_buffer_size;
        queue->slots[i].state = SLOT_FREE;
    }

    queue->mutex = SDL_CreateMutex();
    queue->cond = SDL_CreateCond();
    queue->quiesce_cond = SDL_CreateCond();
    if (queue->mutex == NULL || queue->cond == NULL || queue->quiesce_cond == NULL) {
        goto fail;
    }

    queue->thread = SDL_CreateThread(submit_thread_proc, "vdec_submit", queue);
    if (queue->thread == NULL) {
        goto fail;
    }
    return queue;

fail:
    if (queue->quiesce_cond != NULL) {
        SDL_DestroyCond(queue->quiesce_cond);
    }
    if (queue->cond != NULL) {
        SDL_DestroyCond(queue->cond);
    }
    if (queue->mutex != NULL) {
        SDL_DestroyMutex(queue->mutex);
    }
    for (int i = 0; i < VIDEO_SUBMIT_QUEUE_SLOTS; i++) {
        free(queue->slots[i].data);
    }
    free(queue);
    return NULL;
}

void video_submit_queue_destroy(video_submit_queue_t *queue) {
    if (queue == NULL) {
        return;
    }
    SDL_LockMutex(queue->mutex);
    queue->stopping = true;
    discard_pending_locked(queue, false);
    SDL_CondBroadcast(queue->cond);
    SDL_UnlockMutex(queue->mutex);

    SDL_WaitThread(queue->thread, NULL);

    for (int i = 0; i < VIDEO_SUBMIT_QUEUE_SLOTS; i++) {
        free(queue->slots[i].data);
        queue->slots[i].data = NULL;
        queue->slots[i].capacity = 0;
    }
    SDL_DestroyCond(queue->quiesce_cond);
    SDL_DestroyCond(queue->cond);
    SDL_DestroyMutex(queue->mutex);
    free(queue);
}

int video_submit_queue_submit(video_submit_queue_t *queue, PDECODE_UNIT decode_unit, SS4S_VideoFeedFlags flags) {
    assert(queue != NULL);
    assert(decode_unit != NULL);

    if (decode_unit->fullLength < 0 || (size_t) decode_unit->fullLength > queue->max_buffer_size) {
        commons_log_error("Session", "Decode unit %d bytes exceeds %zu byte cap, dropping",
                          decode_unit->fullLength, queue->max_buffer_size);
        SDL_LockMutex(queue->mutex);
        if (!queue->stopping && !queue->fatal_error) {
            queue->awaiting_idr = true;
            queue->need_idr_request = false;
            queue->stats.dropped_frames++;
        }
        SDL_UnlockMutex(queue->mutex);
        return DR_NEED_IDR;
    }

    SDL_LockMutex(queue->mutex);
    if (queue->stopping || queue->fatal_error) {
        SDL_UnlockMutex(queue->mutex);
        return DR_OK;
    }
    if (queue->pause_count > 0) {
        queue->awaiting_idr = true;
        queue->need_idr_request = true;
        queue->stats.dropped_frames++;
        SDL_UnlockMutex(queue->mutex);
        return DR_OK;
    }
    if (queue->awaiting_idr && decode_unit->frameType != FRAME_TYPE_IDR) {
        bool request_idr = queue->need_idr_request;
        queue->need_idr_request = false;
        queue->stats.dropped_frames++;
        SDL_UnlockMutex(queue->mutex);
        return request_idr ? DR_NEED_IDR : DR_OK;
    }

    int slot_idx = -1;
    if (queue->pending_slot >= 0) {
        if (decode_unit->frameType == FRAME_TYPE_IDR) {
            // Pending slot is already occupied (worker paused or stalled). Replace the stale pending frame with the fresh IDR.
            slot_idx = queue->pending_slot;
            queue->pending_slot = -1;
            queue->slots[slot_idx].state = SLOT_PRODUCER;
            queue->stats.overwritten_frames++;
        } else {
            // Strictly bounded (at most 1 pending frame): drop non-IDR with explicit DR_NEED_IDR.
            queue->awaiting_idr = true;
            queue->need_idr_request = false;
            queue->stats.dropped_frames++;
            SDL_UnlockMutex(queue->mutex);
            return DR_NEED_IDR;
        }
    } else {
        slot_idx = find_free_slot_locked(queue);
        if (slot_idx >= 0) {
            queue->slots[slot_idx].state = SLOT_PRODUCER;
        } else {
            queue->awaiting_idr = true;
            queue->need_idr_request = false;
            queue->stats.dropped_frames++;
            SDL_UnlockMutex(queue->mutex);
            return DR_NEED_IDR;
        }
    }

    uint64_t epoch = queue->flush_epoch;
    SDL_UnlockMutex(queue->mutex);

    video_submit_slot_t *slot = &queue->slots[slot_idx];
    if ((size_t) decode_unit->fullLength > slot->capacity) {
        size_t new_size = slot->capacity > 0 ? slot->capacity : queue->initial_buffer_size;
        while (new_size < (size_t) decode_unit->fullLength) {
            new_size *= 2;
        }
        if (new_size > queue->max_buffer_size) {
            new_size = queue->max_buffer_size;
        }
        unsigned char *new_buffer = realloc(slot->data, new_size);
        if (new_buffer == NULL) {
            commons_log_error("Session", "Failed to grow submit slot buffer to %zu bytes", new_size);
            SDL_LockMutex(queue->mutex);
            slot->state = SLOT_FREE;
            if (!queue->stopping && !queue->fatal_error) {
                queue->awaiting_idr = true;
                queue->need_idr_request = false;
                queue->stats.dropped_frames++;
            }
            SDL_UnlockMutex(queue->mutex);
            return DR_NEED_IDR;
        }
        commons_log_info("Session", "Grew submit slot %d buffer %zu -> %zu bytes (frame needed %d)",
                         slot_idx, slot->capacity, new_size, decode_unit->fullLength);
        slot->data = new_buffer;
        slot->capacity = new_size;
    }

    size_t length = 0;
    for (PLENTRY entry = decode_unit->bufferList; entry != NULL; entry = entry->next) {
        memcpy(slot->data + length, entry->data, entry->length);
        length += entry->length;
    }
    slot->length = length;
    slot->flags = flags;
    slot->frame_type = decode_unit->frameType;
    slot->enqueue_time_us = decode_unit->enqueueTimeUs;
    slot->queue_push_time_us = queue->clock_us_fn();

    SDL_LockMutex(queue->mutex);
    if (queue->stopping || queue->fatal_error || queue->pause_count > 0 || epoch != queue->flush_epoch) {
        slot->state = SLOT_FREE;
        if ((queue->pause_count > 0 || epoch != queue->flush_epoch) && !queue->stopping && !queue->fatal_error) {
            queue->awaiting_idr = true;
            queue->need_idr_request = true;
            queue->stats.dropped_frames++;
        }
        SDL_UnlockMutex(queue->mutex);
        return DR_OK;
    }

    assert(queue->pending_slot == -1);
    slot->state = SLOT_PENDING;
    queue->pending_slot = slot_idx;
    if (decode_unit->frameType == FRAME_TYPE_IDR) {
        queue->awaiting_idr = false;
        queue->need_idr_request = false;
    }
    SDL_CondSignal(queue->cond);
    SDL_UnlockMutex(queue->mutex);

    return DR_OK;
}

void video_submit_queue_flush(video_submit_queue_t *queue) {
    if (queue == NULL) {
        return;
    }
    SDL_LockMutex(queue->mutex);
    queue->flush_epoch++;
    if (queue->pending_slot >= 0) {
        discard_pending_locked(queue, true);
        queue->awaiting_idr = true;
        queue->need_idr_request = true;
    }
    SDL_UnlockMutex(queue->mutex);
}

void video_submit_queue_pause(video_submit_queue_t *queue) {
    if (queue == NULL) {
        return;
    }
    SDL_LockMutex(queue->mutex);
    queue->pause_count++;
    queue->flush_epoch++;
    queue->awaiting_idr = true;
    queue->need_idr_request = true;
    if (queue->pending_slot >= 0) {
        discard_pending_locked(queue, true);
    }
    while (queue->worker_in_feed) {
        SDL_CondWait(queue->quiesce_cond, queue->mutex);
    }
    SDL_UnlockMutex(queue->mutex);
}

void video_submit_queue_resume(video_submit_queue_t *queue) {
    if (queue == NULL) {
        return;
    }
    SDL_LockMutex(queue->mutex);
    assert(queue->pause_count > 0);
    queue->flush_epoch++;
    if (queue->pending_slot >= 0) {
        discard_pending_locked(queue, true);
        queue->awaiting_idr = true;
        queue->need_idr_request = true;
    }
    queue->pause_count--;
    if (queue->pause_count == 0) {
        SDL_CondBroadcast(queue->cond);
    }
    SDL_UnlockMutex(queue->mutex);
}

void video_submit_queue_take_window_stats(video_submit_queue_t *queue, uint32_t *submitted_frames,
                                          uint32_t *total_submit_time_us) {
    assert(queue != NULL);
    SDL_LockMutex(queue->mutex);
    if (submitted_frames != NULL) {
        *submitted_frames = queue->window_submitted_frames;
    }
    if (total_submit_time_us != NULL) {
        *total_submit_time_us = queue->window_submit_time_us;
    }
    queue->window_submitted_frames = 0;
    queue->window_submit_time_us = 0;
    SDL_UnlockMutex(queue->mutex);
}

void video_submit_queue_get_stats(video_submit_queue_t *queue, video_submit_queue_stats_t *out) {
    assert(queue != NULL);
    assert(out != NULL);
    SDL_LockMutex(queue->mutex);
    *out = queue->stats;
    SDL_UnlockMutex(queue->mutex);
}
