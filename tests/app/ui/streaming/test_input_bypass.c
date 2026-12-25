#include "e2e_base.h"
#include "stream/session.h"
#include "stream/session_priv.h"
#include "ui/root.h"
#include "ui/streaming/streaming.controller.h"
#include "ui/ui_input.h"
#include "util/bus.h"
#include "util/user_event.h"

#include <SDL.h>
#include <string.h>

static streaming_controller_t *controller;
static session_t fake_session;
static bool fake_session_active = false;

void initSettings(app_settings_t *settings) {
    settings->fullscreen = false;
    settings->window_state = (window_state_t) {
        .w = 800,
        .h = 720,
    };
}

static void attach_fake_session(bool started) {
    memset(&fake_session, 0, sizeof(fake_session));
    fake_session.app = &app;
    fake_session.mutex = SDL_CreateMutex();
    fake_session.display_width = app.ui.width;
    fake_session.display_height = app.ui.height;
    fake_session.video_cap.transform = SS4S_VIDEO_CAP_TRANSFORM_UI_COMPOSITING;
    fake_session.input.session = &fake_session;
    fake_session.input.input = &app.input;
    fake_session.input.started = started;
    app.session = &fake_session;
    fake_session_active = true;
}

static void detach_fake_session(void) {
    if (!fake_session_active) {
        return;
    }
    app.session = NULL;
    if (fake_session.mutex != NULL) {
        SDL_DestroyMutex(fake_session.mutex);
        fake_session.mutex = NULL;
    }
    fake_session_active = false;
}

static void open_stream(bool started) {
    streaming_scene_arg_t arg = {.global = &app};
    lv_fragment_t *fragment = lv_fragment_create(&streaming_controller_class, &arg);
    lv_fragment_manager_push(app.ui.fm, fragment, &app.ui.container);
    controller = (streaming_controller_t *) fragment;
    lv_obj_add_flag(controller->base.obj, LV_OBJ_FLAG_HIDDEN);
    waitFor(30);
    attach_fake_session(started);
}

static void close_stream(void) {
    app_ui_input_set_cursor_hide_cb(NULL, NULL);
    detach_fake_session();
    if (controller != NULL && controller->progress != NULL) {
        lv_msgbox_close(controller->progress);
        controller->progress = NULL;
    }
    if (controller != NULL) {
        lv_fragment_manager_pop(app.ui.fm);
        controller = NULL;
    }
    waitFor(30);
}

static void push_key_event(Uint32 type, SDL_Keycode sym, Uint16 mod) {
    SDL_Event ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.key.timestamp = SDL_GetTicks();
    ev.key.state = (type == SDL_KEYDOWN) ? SDL_PRESSED : SDL_RELEASED;
    ev.key.keysym.sym = sym;
    ev.key.keysym.scancode = SDL_GetScancodeFromKey(sym);
    ev.key.keysym.mod = mod;
    SDL_PushEvent(&ev);
}

static int count_queued_events(Uint32 min_type, Uint32 max_type) {
    SDL_Event events[32];
    return SDL_PeepEvents(events, 32, SDL_PEEKEVENT, min_type, max_type);
}

static void drain_queued_events(Uint32 min_type, Uint32 max_type) {
    SDL_Event events[32];
    while (SDL_PeepEvents(events, 32, SDL_GETEVENT, min_type, max_type) > 0) {
    }
}

void test_idle_composited_stream_consumes_input_without_lv_task_handler(void) {
    open_stream(true);

    TEST_ASSERT_TRUE(app_ui_is_opened(&app.ui));
    TEST_ASSERT_FALSE(app_ui_is_interactive(&app.ui));
    TEST_ASSERT_TRUE(session_accepting_input(app.session));

    ui_set_input_mode(&app.ui.input, UI_INPUT_MODE_KEY);

    /* Keyboard */
    push_key_event(SDL_KEYDOWN, SDLK_a, 0);
    push_key_event(SDL_KEYUP, SDLK_a, 0);

    /* Mouse motion + button */
    SDL_Event ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = SDL_MOUSEMOTION;
    ev.motion.x = 120;
    ev.motion.y = 240;
    ev.motion.xrel = 5;
    ev.motion.yrel = -3;
    SDL_PushEvent(&ev);

    memset(&ev, 0, sizeof(ev));
    ev.type = SDL_MOUSEBUTTONDOWN;
    ev.button.button = SDL_BUTTON_LEFT;
    ev.button.state = SDL_PRESSED;
    ev.button.x = 120;
    ev.button.y = 240;
    SDL_PushEvent(&ev);

    memset(&ev, 0, sizeof(ev));
    ev.type = SDL_MOUSEBUTTONUP;
    ev.button.button = SDL_BUTTON_LEFT;
    ev.button.state = SDL_RELEASED;
    ev.button.x = 120;
    ev.button.y = 240;
    SDL_PushEvent(&ev);

    /* Wheel burst (5 events) */
    for (int i = 0; i < 5; i++) {
        memset(&ev, 0, sizeof(ev));
        ev.type = SDL_MOUSEWHEEL;
        ev.wheel.y = 1;
        SDL_PushEvent(&ev);
    }

    /* Gamepad axis & buttons */
    memset(&ev, 0, sizeof(ev));
    ev.type = SDL_CONTROLLERAXISMOTION;
    ev.caxis.axis = SDL_CONTROLLER_AXIS_LEFTX;
    ev.caxis.value = 12000;
    SDL_PushEvent(&ev);

    memset(&ev, 0, sizeof(ev));
    ev.type = SDL_CONTROLLERBUTTONDOWN;
    ev.cbutton.button = SDL_CONTROLLER_BUTTON_A;
    ev.cbutton.state = SDL_PRESSED;
    SDL_PushEvent(&ev);

    memset(&ev, 0, sizeof(ev));
    ev.type = SDL_CONTROLLERBUTTONUP;
    ev.cbutton.button = SDL_CONTROLLER_BUTTON_A;
    ev.cbutton.state = SDL_RELEASED;
    SDL_PushEvent(&ev);

    /* Process events directly without calling lv_task_handler() */
    app_process_events(&app);

    TEST_ASSERT_EQUAL_INT(0, count_queued_events(SDL_KEYDOWN, SDL_KEYUP));
    TEST_ASSERT_EQUAL_INT(0, count_queued_events(SDL_MOUSEMOTION, SDL_MOUSEWHEEL));
    TEST_ASSERT_EQUAL_INT(0, count_queued_events(SDL_CONTROLLERAXISMOTION, SDL_CONTROLLERBUTTONUP));
    TEST_ASSERT_EQUAL_INT(UI_INPUT_MODE_MOUSE, app_ui_get_input_mode(&app.ui.input));

    close_stream();
}

void test_wheel_burst_drains_in_single_lvgl_tick(void) {
    open_stream(false);
    drain_queued_events(SDL_MOUSEWHEEL, SDL_MOUSEWHEEL);

    for (int i = 0; i < 6; i++) {
        SDL_Event ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = SDL_MOUSEWHEEL;
        ev.wheel.y = 1;
        SDL_PushEvent(&ev);
    }
    TEST_ASSERT_EQUAL_INT(6, count_queued_events(SDL_MOUSEWHEEL, SDL_MOUSEWHEEL));

    /* A single LVGL wheel indev read pass must drain all 6 queued wheel events */
    lv_indev_read_timer_cb(app.ui.input.wheel.indev->driver->read_timer);
    TEST_ASSERT_EQUAL_INT(0, count_queued_events(SDL_MOUSEWHEEL, SDL_MOUSEWHEEL));

    close_stream();
}

static int cancel_event_count = 0;

static void on_cancel_cb(lv_event_t *e) {
    LV_UNUSED(e);
    cancel_event_count++;
}

void test_declined_events_when_not_started_deliver_cancel_to_lvgl(void) {
    open_stream(false);

    TEST_ASSERT_TRUE(app_ui_is_opened(&app.ui));
    TEST_ASSERT_FALSE(app_ui_is_interactive(&app.ui));
    TEST_ASSERT_FALSE(session_accepting_input(app.session));

    cancel_event_count = 0;
    lv_obj_t *focused = lv_group_get_focused(controller->group);
    TEST_ASSERT_NOT_NULL(focused);
    lv_obj_add_event_cb(focused, on_cancel_cb, LV_EVENT_CANCEL, NULL);

    app.ui_needs_update = false;
    push_key_event(SDL_KEYDOWN, SDLK_ESCAPE, 0);
    push_key_event(SDL_KEYUP, SDLK_ESCAPE, 0);

    app_process_events(&app);

    /* Declined events must stay queued for LVGL and mark ui_needs_update */
    TEST_ASSERT_TRUE(app.ui_needs_update);
    TEST_ASSERT_EQUAL_INT(2, count_queued_events(SDL_KEYDOWN, SDL_KEYUP));

    waitFor(40);
    TEST_ASSERT_GREATER_OR_EQUAL_INT(1, cancel_event_count);

    lv_obj_remove_event_cb(focused, on_cancel_cb);
    close_stream();
}

void test_declined_events_after_user_stream_close_deliver_cancel(void) {
    open_stream(true);
    TEST_ASSERT_TRUE(session_accepting_input(app.session));

    /* Dispatch USER_STREAM_CLOSE as happens during teardown */
    bus_pushevent(USER_STREAM_CLOSE, NULL, NULL);
    waitFor(40);

    TEST_ASSERT_FALSE(fake_session.input.started);
    TEST_ASSERT_FALSE(session_accepting_input(app.session));

    /* Close progress modal so we specifically test started==false with !app_ui_is_interactive */
    if (controller->progress != NULL) {
        lv_msgbox_close(controller->progress);
        controller->progress = NULL;
        waitFor(20);
    }
    TEST_ASSERT_FALSE(app_ui_is_interactive(&app.ui));

    cancel_event_count = 0;
    lv_obj_t *focused = lv_group_get_focused(controller->group);
    TEST_ASSERT_NOT_NULL(focused);
    lv_obj_add_event_cb(focused, on_cancel_cb, LV_EVENT_CANCEL, NULL);

    app.ui_needs_update = false;
    push_key_event(SDL_KEYDOWN, SDLK_ESCAPE, 0);
    push_key_event(SDL_KEYUP, SDLK_ESCAPE, 0);

    app_process_events(&app);
    TEST_ASSERT_TRUE(app.ui_needs_update);
    TEST_ASSERT_EQUAL_INT(2, count_queued_events(SDL_KEYDOWN, SDL_KEYUP));

    waitFor(40);
    TEST_ASSERT_GREATER_OR_EQUAL_INT(1, cancel_event_count);

    lv_obj_remove_event_cb(focused, on_cancel_cb);
    close_stream();
}

void test_overlay_shortcut_open_navigate_and_close(void) {
    open_stream(true);

    TEST_ASSERT_FALSE(streaming_overlay_shown());
    TEST_ASSERT_FALSE(app_ui_is_interactive(&app.ui));

    /* Trigger Ctrl+Alt+Shift+S shortcut via the direct bypass path */
    Uint16 combo_mod = KMOD_LCTRL | KMOD_LALT | KMOD_LSHIFT;
    push_key_event(SDL_KEYDOWN, SDLK_s, combo_mod);
    push_key_event(SDL_KEYUP, SDLK_s, combo_mod);
    waitFor(50);

    TEST_ASSERT_TRUE(streaming_overlay_shown());
    TEST_ASSERT_TRUE(app_ui_is_interactive(&app.ui));
    TEST_ASSERT_TRUE(ui_should_block_input());
    TEST_ASSERT_FALSE(session_accepting_input(app.session));

    /* Navigate inside overlay using LVGL */
    lv_group_focus_obj(controller->quit_btn);
    waitFor(20);
    fakeKeyPress(SDLK_UP);
    TEST_ASSERT_EQUAL_PTR(controller->stats_pin, lv_group_get_focused(controller->group));
    fakeKeyPress(SDLK_DOWN);
    TEST_ASSERT_EQUAL_PTR(controller->quit_btn, lv_group_get_focused(controller->group));

    /* Close overlay with Escape */
    fakeKeyPress(SDLK_ESCAPE);
    waitFor(30);
    TEST_ASSERT_FALSE(streaming_overlay_shown());
    TEST_ASSERT_FALSE(app_ui_is_interactive(&app.ui));
    TEST_ASSERT_TRUE(session_accepting_input(app.session));
    /* Consumed KEYUP must release LVGL keypad state so reopening does not see a stuck ESC press */
    TEST_ASSERT_EQUAL_INT(LV_INDEV_STATE_RELEASED, app.ui.input.key.drv.state);

    /* Reopen overlay and verify it stays open and responsive */
    push_key_event(SDL_KEYDOWN, SDLK_s, combo_mod);
    push_key_event(SDL_KEYUP, SDLK_s, combo_mod);
    waitFor(50);
    TEST_ASSERT_TRUE(streaming_overlay_shown());
    TEST_ASSERT_TRUE(app_ui_is_interactive(&app.ui));
    TEST_ASSERT_EQUAL_INT(LV_INDEV_STATE_RELEASED, app.ui.input.key.drv.state);

    fakeKeyPress(SDLK_ESCAPE);
    waitFor(30);
    TEST_ASSERT_FALSE(streaming_overlay_shown());
    TEST_ASSERT_EQUAL_INT(LV_INDEV_STATE_RELEASED, app.ui.input.key.drv.state);

    close_stream();
}

void test_modal_quit_confirm_blocks_stream_and_closes(void) {
    open_stream(true);

    TEST_ASSERT_FALSE(app_ui_is_interactive(&app.ui));
    TEST_ASSERT_TRUE(session_accepting_input(app.session));

    app_quit_confirm();
    waitFor(30);

    TEST_ASSERT_FALSE(_lv_ll_is_empty(&app.ui.input.modal_groups));
    TEST_ASSERT_TRUE(app_ui_is_interactive(&app.ui));
    TEST_ASSERT_TRUE(ui_should_block_input());
    TEST_ASSERT_FALSE(session_accepting_input(app.session));

    /* Navigate and cancel the modal dialog */
    fakeKeyPress(SDLK_RIGHT);
    fakeKeyPress(SDLK_LEFT);
    fakeKeyPress(SDLK_ESCAPE);
    waitFor(50);

    TEST_ASSERT_TRUE(app.running);
    TEST_ASSERT_TRUE(_lv_ll_is_empty(&app.ui.input.modal_groups));
    TEST_ASSERT_FALSE(app_ui_is_interactive(&app.ui));
    TEST_ASSERT_TRUE(session_accepting_input(app.session));
    TEST_ASSERT_EQUAL_INT(LV_INDEV_STATE_RELEASED, app.ui.input.key.drv.state);

    /* Reopen modal and verify it stays open without a stuck cancel */
    app_quit_confirm();
    waitFor(30);
    TEST_ASSERT_FALSE(_lv_ll_is_empty(&app.ui.input.modal_groups));
    TEST_ASSERT_TRUE(app_ui_is_interactive(&app.ui));
    fakeKeyPress(SDLK_ESCAPE);
    waitFor(50);
    TEST_ASSERT_TRUE(_lv_ll_is_empty(&app.ui.input.modal_groups));
    TEST_ASSERT_EQUAL_INT(LV_INDEV_STATE_RELEASED, app.ui.input.key.drv.state);

    close_stream();
}

void test_modal_pointer_release_after_escape_syncs_lvgl_pointer(void) {
    open_stream(true);

    app_quit_confirm();
    waitFor(30);

    TEST_ASSERT_FALSE(_lv_ll_is_empty(&app.ui.input.modal_groups));
    TEST_ASSERT_TRUE(app_ui_is_interactive(&app.ui));
    TEST_ASSERT_FALSE(session_accepting_input(app.session));

    /* Press left mouse button at (5, 5) while modal is open so LVGL latches PRESSED */
    SDL_Event ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = SDL_MOUSEBUTTONDOWN;
    ev.button.timestamp = SDL_GetTicks();
    ev.button.button = SDL_BUTTON_LEFT;
    ev.button.state = SDL_PRESSED;
    ev.button.x = 5;
    ev.button.y = 5;
    SDL_PushEvent(&ev);
    waitFor(20);

    lv_indev_data_t data;
    memset(&data, 0, sizeof(data));
    app.ui.input.pointer.drv.read_cb(&app.ui.input.pointer.drv, &data);
    TEST_ASSERT_FALSE(data.continue_reading);
    TEST_ASSERT_EQUAL_INT(LV_INDEV_STATE_PRESSED, data.state);

    /* Close the modal with Escape while left mouse button is still held */
    fakeKeyPress(SDLK_ESCAPE);
    waitFor(50);

    TEST_ASSERT_TRUE(_lv_ll_is_empty(&app.ui.input.modal_groups));
    TEST_ASSERT_FALSE(app_ui_is_interactive(&app.ui));
    TEST_ASSERT_TRUE(session_accepting_input(app.session));

    /* Release the mouse after streaming input resumes; bypass must consume it without queuing */
    memset(&ev, 0, sizeof(ev));
    ev.type = SDL_MOUSEBUTTONUP;
    ev.button.timestamp = SDL_GetTicks();
    ev.button.button = SDL_BUTTON_LEFT;
    ev.button.state = SDL_RELEASED;
    ev.button.x = 5;
    ev.button.y = 5;
    SDL_PushEvent(&ev);
    app_process_events(&app);
    TEST_ASSERT_EQUAL_INT(0, count_queued_events(SDL_MOUSEMOTION, SDL_MOUSEBUTTONUP));

    /* After 50 ms, the next empty pointer read and LVGL indev state must report RELEASED */
    waitFor(50);
    memset(&data, 0, sizeof(data));
    app.ui.input.pointer.drv.read_cb(&app.ui.input.pointer.drv, &data);
    TEST_ASSERT_FALSE(data.continue_reading);
    TEST_ASSERT_EQUAL_INT(LV_INDEV_STATE_RELEASED, data.state);
    TEST_ASSERT_EQUAL_INT(LV_INDEV_STATE_RELEASED, app.ui.input.pointer.indev->proc.state);

    close_stream();
}

void test_text_input_state_update_on_mouse_motion(void) {
    open_stream(true);

    /* Simulate OS closing the screen keyboard while text_input_active is still true */
    SDL_StopTextInput();
    app.ui.input.text_input_active = true;
    TEST_ASSERT_TRUE(app_ui_is_interactive(&app.ui));

    SDL_Event ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = SDL_MOUSEMOTION;
    ev.motion.x = 50;
    ev.motion.y = 60;
    ev.motion.xrel = 2;
    ev.motion.yrel = 2;
    SDL_PushEvent(&ev);

    app_process_events(&app);

    TEST_ASSERT_FALSE(app.ui.input.text_input_active);
    TEST_ASSERT_FALSE(app_ui_is_interactive(&app.ui));
    TEST_ASSERT_EQUAL_INT(0, count_queued_events(SDL_MOUSEMOTION, SDL_MOUSEMOTION));

    close_stream();
}

static void count_cursor_hide_cb(app_ui_input_t *input, void *userdata) {
    LV_UNUSED(input);
    int *count = userdata;
    (*count)++;
}

void test_webos_arrow_key_cursor_hiding_both_paths(void) {
    open_stream(true);

    int hide_count = 0;
    app_ui_input_set_cursor_hide_cb(count_cursor_hide_cb, &hide_count);

    /* 1. Direct bypass path (idle composited streaming) */
    TEST_ASSERT_FALSE(app_ui_is_interactive(&app.ui));
    push_key_event(SDL_KEYDOWN, SDLK_UP, 0);
    push_key_event(SDL_KEYDOWN, SDLK_DOWN, 0);
    push_key_event(SDL_KEYDOWN, SDLK_LEFT, 0);
    push_key_event(SDL_KEYDOWN, SDLK_RIGHT, 0);
    push_key_event(SDL_KEYDOWN, SDLK_a, 0);
    app_process_events(&app);

    TEST_ASSERT_EQUAL_INT(4, hide_count);
    TEST_ASSERT_EQUAL_INT(0, count_queued_events(SDL_KEYDOWN, SDL_KEYUP));

    /* 2. LVGL fallback path (interactive overlay open) */
    hide_count = 0;
    bus_pushevent(USER_OPEN_OVERLAY, NULL, NULL);
    waitFor(40);
    TEST_ASSERT_TRUE(app_ui_is_interactive(&app.ui));

    push_key_event(SDL_KEYDOWN, SDLK_UP, 0);
    push_key_event(SDL_KEYUP, SDLK_UP, 0);
    push_key_event(SDL_KEYDOWN, SDLK_DOWN, 0);
    push_key_event(SDL_KEYUP, SDLK_DOWN, 0);
    push_key_event(SDL_KEYDOWN, SDLK_LEFT, 0);
    push_key_event(SDL_KEYUP, SDLK_LEFT, 0);
    push_key_event(SDL_KEYDOWN, SDLK_RIGHT, 0);
    push_key_event(SDL_KEYUP, SDLK_RIGHT, 0);
    push_key_event(SDL_KEYDOWN, SDLK_a, 0);
    push_key_event(SDL_KEYUP, SDLK_a, 0);
    waitFor(60);

    TEST_ASSERT_EQUAL_INT(8, hide_count);

    app_ui_input_set_cursor_hide_cb(NULL, NULL);
    close_stream();
}

void test_idle_loop_throttles_to_refresh_period(void) {
    open_stream(true);
    TEST_ASSERT_FALSE(app_ui_is_interactive(&app.ui));
    TEST_ASSERT_TRUE(session_accepting_input(app.session));

    /* Run idle loop for ~120ms; iterations should be throttled near LV_DISP_DEF_REFR_PERIOD (17ms),
     * not spinning at 1ms LV_INDEV_DEF_READ_PERIOD. */
    uint32_t start = SDL_GetTicks();
    int loops = 0;
    while (app.running && (SDL_GetTicks() - start) < 120) {
        app_run_loop(&app);
        loops++;
    }
    TEST_ASSERT_LESS_THAN_INT(25, loops);

    close_stream();
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_idle_composited_stream_consumes_input_without_lv_task_handler);
    RUN_TEST(test_wheel_burst_drains_in_single_lvgl_tick);
    RUN_TEST(test_declined_events_when_not_started_deliver_cancel_to_lvgl);
    RUN_TEST(test_declined_events_after_user_stream_close_deliver_cancel);
    RUN_TEST(test_overlay_shortcut_open_navigate_and_close);
    RUN_TEST(test_modal_quit_confirm_blocks_stream_and_closes);
    RUN_TEST(test_modal_pointer_release_after_escape_syncs_lvgl_pointer);
    RUN_TEST(test_text_input_state_update_on_mouse_motion);
    RUN_TEST(test_webos_arrow_key_cursor_hiding_both_paths);
    RUN_TEST(test_idle_loop_throttles_to_refresh_period);
    return UNITY_END();
}
