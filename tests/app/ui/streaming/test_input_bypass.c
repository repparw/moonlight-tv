#include "e2e_base.h"
#include "stream/session_priv.h"
#include "ui/root.h"
#include "ui/streaming/streaming.controller.h"
#include "util/user_event.h"

#include <string.h>

static streaming_controller_t *controller;
static session_t fake_session;

void initSettings(app_settings_t *settings) {
    settings->fullscreen = false;
    settings->window_state = (window_state_t) {
        .w = 800,
        .h = 720,
    };
}

static void start_composited_stream(void) {
    streaming_scene_arg_t arg = {.global = &app};
    lv_fragment_t *fragment = lv_fragment_create(&streaming_controller_class, &arg);
    lv_fragment_manager_push(app.ui.fm, fragment, &app.ui.container);
    controller = (streaming_controller_t *) fragment;

    memset(&fake_session, 0, sizeof(fake_session));
    fake_session.app = &app;
    fake_session.mutex = SDL_CreateMutex();
    fake_session.display_width = app.ui.width;
    fake_session.display_height = app.ui.height;
    fake_session.video_cap.transform = SS4S_VIDEO_CAP_TRANSFORM_UI_COMPOSITING;
    fake_session.input.session = &fake_session;
    fake_session.input.input = &app.input;
    fake_session.input.started = true;

    app.input.max_num_gamepads = 1;
    memset(&app.input.gamepads[0], 0, sizeof(app.input.gamepads[0]));
    app.input.gamepads[0].instance_id = 42;

    app.session = &fake_session;
    waitFor(20);
}

static void stop_composited_stream(void) {
    app.session = NULL;
    lv_fragment_manager_pop(app.ui.fm);
    waitFor(20);
    if (fake_session.mutex != NULL) {
        SDL_DestroyMutex(fake_session.mutex);
        fake_session.mutex = NULL;
    }
    controller = NULL;
}

static int count_queued_events(Uint32 min_type, Uint32 max_type) {
    SDL_Event buf[32];
    return SDL_PeepEvents(buf, 32, SDL_PEEKEVENT, min_type, max_type);
}

void test_idle_composited_stream_dispatches_input_directly(void) {
    start_composited_stream();

    TEST_ASSERT_TRUE(app_ui_is_opened(&app.ui));
    TEST_ASSERT_FALSE(app_ui_is_interactive(&app.ui));
    TEST_ASSERT_FALSE(ui_should_block_input());

    SDL_Event key_down = {
        .key = {
            .type = SDL_KEYDOWN,
            .state = SDL_PRESSED,
            .keysym = {.sym = SDLK_a, .scancode = SDL_SCANCODE_A},
        },
    };
    SDL_Event key_up = {
        .key = {
            .type = SDL_KEYUP,
            .state = SDL_RELEASED,
            .keysym = {.sym = SDLK_a, .scancode = SDL_SCANCODE_A},
        },
    };
    SDL_Event motion = {
        .motion = {.type = SDL_MOUSEMOTION, .x = 120, .y = 140, .xrel = 5, .yrel = -3},
    };
    SDL_Event btn_down = {
        .button = {.type = SDL_MOUSEBUTTONDOWN, .button = SDL_BUTTON_LEFT, .state = SDL_PRESSED, .x = 120, .y = 140},
    };
    SDL_Event btn_up = {
        .button = {.type = SDL_MOUSEBUTTONUP, .button = SDL_BUTTON_LEFT, .state = SDL_RELEASED, .x = 120, .y = 140},
    };
    SDL_Event cbutton_down = {
        .cbutton = {.type = SDL_CONTROLLERBUTTONDOWN, .which = 42, .button = SDL_CONTROLLER_BUTTON_A, .state = SDL_PRESSED},
    };
    SDL_Event cbutton_up = {
        .cbutton = {.type = SDL_CONTROLLERBUTTONUP, .which = 42, .button = SDL_CONTROLLER_BUTTON_A, .state = SDL_RELEASED},
    };

    SDL_PushEvent(&key_down);
    SDL_PushEvent(&key_up);
    SDL_PushEvent(&motion);
    SDL_PushEvent(&btn_down);
    SDL_PushEvent(&btn_up);
    SDL_PushEvent(&cbutton_down);
    SDL_PushEvent(&cbutton_up);

    /* Single app_process_events pass without lv_task_handler consumes all direct streaming events */
    app_process_events(&app);

    TEST_ASSERT_EQUAL_INT(0, count_queued_events(SDL_KEYDOWN, SDL_KEYUP));
    TEST_ASSERT_EQUAL_INT(0, count_queued_events(SDL_MOUSEMOTION, SDL_MOUSEWHEEL));
    TEST_ASSERT_EQUAL_INT(0, count_queued_events(SDL_CONTROLLERAXISMOTION, SDL_CONTROLLERBUTTONUP));
    TEST_ASSERT_EQUAL_INT(UI_INPUT_MODE_MOUSE, app_ui_get_input_mode(&app.ui.input));

    stop_composited_stream();
}

void test_mouse_wheel_burst_forwards_without_lvgl_tick_cap(void) {
    start_composited_stream();

    TEST_ASSERT_TRUE(app_ui_is_opened(&app.ui));
    TEST_ASSERT_FALSE(app_ui_is_interactive(&app.ui));

    for (int i = 0; i < 6; i++) {
        SDL_Event wheel = {
            .wheel = {
                .type = SDL_MOUSEWHEEL,
                .timestamp = SDL_GetTicks(),
                .x = 0,
                .y = 1,
            },
        };
        SDL_PushEvent(&wheel);
    }

    TEST_ASSERT_EQUAL_INT(6, count_queued_events(SDL_MOUSEWHEEL, SDL_MOUSEWHEEL));

    /* All 6 wheel events within 1 ms are dispatched in one app_process_events call without lv_task_handler */
    app_process_events(&app);
    TEST_ASSERT_EQUAL_INT(0, count_queued_events(SDL_MOUSEWHEEL, SDL_MOUSEWHEEL));

    stop_composited_stream();
}

void test_overlay_shortcut_routes_to_lvgl_and_resumes_bypass_on_close(void) {
    start_composited_stream();

    /* Trigger overlay via gamepad combo (START + BACK + LB + RB) through direct dispatch */
    const Uint8 combo[] = {
        SDL_CONTROLLER_BUTTON_START,
        SDL_CONTROLLER_BUTTON_BACK,
        SDL_CONTROLLER_BUTTON_LEFTSHOULDER,
        SDL_CONTROLLER_BUTTON_RIGHTSHOULDER,
    };
    for (size_t i = 0; i < sizeof(combo) / sizeof(combo[0]); i++) {
        SDL_Event e = {.cbutton = {.type = SDL_CONTROLLERBUTTONDOWN, .which = 42, .button = combo[i], .state = SDL_PRESSED}};
        SDL_PushEvent(&e);
    }
    for (size_t i = 0; i < sizeof(combo) / sizeof(combo[0]); i++) {
        SDL_Event e = {.cbutton = {.type = SDL_CONTROLLERBUTTONUP, .which = 42, .button = combo[i], .state = SDL_RELEASED}};
        SDL_PushEvent(&e);
    }

    /* First pass handles gamepad combo and pushes USER_OPEN_OVERLAY; second handles USER_OPEN_OVERLAY */
    app_process_events(&app);
    app_process_events(&app);

    TEST_ASSERT_TRUE(streaming_overlay_shown());
    TEST_ASSERT_TRUE(app_ui_is_interactive(&app.ui));
    TEST_ASSERT_TRUE(ui_should_block_input());

    /* While overlay is open, LVGL receives navigation events normally */
    lv_group_focus_obj(controller->quit_btn);
    fakeKeyPress(SDLK_UP);
    TEST_ASSERT_EQUAL_PTR(controller->stats_pin, lv_group_get_focused(controller->group));
    fakeKeyPress(SDLK_DOWN);
    TEST_ASSERT_EQUAL_PTR(controller->quit_btn, lv_group_get_focused(controller->group));

    /* Closing overlay via Escape resumes direct streaming dispatch */
    fakeKeyPress(SDLK_ESCAPE);
    TEST_ASSERT_FALSE(streaming_overlay_shown());
    TEST_ASSERT_FALSE(app_ui_is_interactive(&app.ui));
    TEST_ASSERT_FALSE(ui_should_block_input());

    SDL_Event key_down = {
        .key = {.type = SDL_KEYDOWN, .state = SDL_PRESSED, .keysym = {.sym = SDLK_b, .scancode = SDL_SCANCODE_B}},
    };
    SDL_PushEvent(&key_down);
    app_process_events(&app);
    TEST_ASSERT_EQUAL_INT(0, count_queued_events(SDL_KEYDOWN, SDL_KEYUP));

    stop_composited_stream();
}

void test_modal_dialog_routes_to_lvgl_and_resumes_bypass_on_close(void) {
    start_composited_stream();

    TEST_ASSERT_FALSE(app_ui_is_interactive(&app.ui));
    TEST_ASSERT_FALSE(ui_should_block_input());

    app_quit_confirm();
    TEST_ASSERT_TRUE(app_ui_is_interactive(&app.ui));
    TEST_ASSERT_TRUE(ui_should_block_input());

    /* Input events remain in SDL queue for LVGL while modal dialog is open */
    SDL_Event key_down = {
        .key = {.type = SDL_KEYDOWN, .state = SDL_PRESSED, .keysym = {.sym = SDLK_ESCAPE, .scancode = SDL_SCANCODE_ESCAPE}},
    };
    SDL_Event key_up = {
        .key = {.type = SDL_KEYUP, .state = SDL_RELEASED, .keysym = {.sym = SDLK_ESCAPE, .scancode = SDL_SCANCODE_ESCAPE}},
    };
    SDL_PushEvent(&key_down);
    SDL_PushEvent(&key_up);
    app_process_events(&app);
    TEST_ASSERT_EQUAL_INT(2, count_queued_events(SDL_KEYDOWN, SDL_KEYUP));

    /* LVGL processes Escape and closes the modal dialog */
    waitFor(40);
    TEST_ASSERT_FALSE(app_ui_is_interactive(&app.ui));
    TEST_ASSERT_FALSE(ui_should_block_input());

    stop_composited_stream();
}

void test_text_input_state_update_on_mouse_motion(void) {
    start_composited_stream();

    app_start_text_input(&app.ui.input, 0, 0, 200, 40);
    TEST_ASSERT_TRUE(app.ui.input.text_input_active);
    TEST_ASSERT_TRUE(app_ui_is_interactive(&app.ui));

    /* Simulate OS closing on-screen keyboard before mouse motion */
    SDL_StopTextInput();
    SDL_Event motion = {
        .motion = {.type = SDL_MOUSEMOTION, .x = 50, .y = 50, .xrel = 1, .yrel = 1},
    };
    SDL_PushEvent(&motion);
    app_process_events(&app);

    TEST_ASSERT_FALSE(app.ui.input.text_input_active);
    TEST_ASSERT_FALSE(app_ui_is_interactive(&app.ui));
    /* Motion event was also dispatched directly once text input cleared */
    TEST_ASSERT_EQUAL_INT(0, count_queued_events(SDL_MOUSEMOTION, SDL_MOUSEMOTION));

    stop_composited_stream();
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_idle_composited_stream_dispatches_input_directly);
    RUN_TEST(test_mouse_wheel_burst_forwards_without_lvgl_tick_cap);
    RUN_TEST(test_overlay_shortcut_routes_to_lvgl_and_resumes_bypass_on_close);
    RUN_TEST(test_modal_dialog_routes_to_lvgl_and_resumes_bypass_on_close);
    RUN_TEST(test_text_input_state_update_on_mouse_motion);
    return UNITY_END();
}
