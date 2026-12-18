#include "core.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

#define MINUTE UINT64_C(60000)
#define HOUR (60 * MINUTE)
#define COUNT_OF(array) (sizeof(array) / sizeof((array)[0]))

static KaTime time_at(unsigned day, unsigned hour, unsigned minute, unsigned second, uint64_t tick)
{
    return (KaTime){
        .local_day = day,
        .weekday = day % 7,
        .second_of_day = hour * 3600 + minute * 60 + second,
        .tick_ms = tick,
    };
}

static void default_startup_modes(void)
{
    KaConfig config = ka_config_defaults();
    KaState state;
    KaTime morning = time_at(0, 9, 0, 0, 0);
    KaTime evening = time_at(0, 18, 0, 0, 0);
    ka_state_init(&state, &config, morning);
    assert(state.mode == KA_ACTIVE_INDEFINITE && ka_state_active(&state));

    config.default_mode = KA_DEFAULT_PAUSED;
    ka_state_init(&state, &config, morning);
    assert(state.mode == KA_PAUSED_MANUAL && !ka_state_active(&state));

    config.default_mode = KA_DEFAULT_SCHEDULE;
    ka_state_init(&state, &config, morning);
    assert(state.mode == KA_PAUSED_MANUAL);
    config.schedule.enabled = true;
    ka_state_init(&state, &config, morning);
    assert(state.mode == KA_ACTIVE_SCHEDULE);
    ka_state_init(&state, &config, evening);
    assert(state.mode == KA_PAUSED_OUTSIDE);

    config.default_mode = KA_DEFAULT_PAUSED;
    ka_state_init(&state, &config, evening);
    assert(state.mode == KA_PAUSED_MANUAL && state.manual_override);
    ka_state_tick(&state, time_at(1, 8, 0, 0, HOUR));
    assert(state.mode == KA_ACTIVE_SCHEDULE && !state.manual_override);
}

static void indefinite_pause_resume(void)
{
    KaConfig config = ka_config_defaults();
    KaState state;
    KaTime now = time_at(0, 10, 0, 0, 25);
    ka_state_init(&state, &config, now);
    ka_state_toggle(&state, now);
    assert(state.mode == KA_PAUSED_MANUAL);
    now = time_at(1, 12, 0, 0, HOUR);
    ka_state_tick(&state, now);
    assert(state.mode == KA_PAUSED_MANUAL);
    ka_state_toggle(&state, now);
    assert(state.mode == KA_ACTIVE_INDEFINITE);
}

static void timed_expiry_uses_monotonic_clock(void)
{
    KaConfig config = ka_config_defaults();
    KaState state;
    KaTime start = time_at(0, 9, 0, 0, 5);
    ka_state_init(&state, &config, start);
    ka_state_timed(&state, start, 30 * MINUTE);

    KaTime nearly = time_at(1, 4, 12, 36, 30 * MINUTE + 4);
    assert(!ka_state_tick(&state, nearly));
    assert(state.mode == KA_ACTIVE_TIMED && ka_timer_remaining(&state, nearly) == 1);
    KaTime done = time_at(1, 4, 12, 36, 30 * MINUTE + 5);
    assert(ka_state_tick(&state, done));
    assert(state.mode == KA_PAUSED_EXPIRED && !ka_state_active(&state));
    assert(!ka_state_tick(&state, done));
    ka_state_toggle(&state, done);
    assert(state.mode == KA_ACTIVE_INDEFINITE);
}

static void paused_timer_retains_remaining_duration(void)
{
    KaConfig config = ka_config_defaults();
    KaState state;
    KaTime start = time_at(0, 9, 0, 0, 0);
    ka_state_init(&state, &config, start);
    ka_state_timed(&state, start, HOUR);
    KaTime paused = time_at(0, 9, 15, 0, 15 * MINUTE);
    ka_state_toggle(&state, paused);
    assert(state.mode == KA_PAUSED_MANUAL);
    KaTime resumed = time_at(0, 13, 0, 0, 4 * HOUR);
    assert(!ka_state_tick(&state, resumed));
    ka_state_toggle(&state, resumed);
    assert(state.mode == KA_ACTIVE_TIMED && ka_timer_remaining(&state, resumed) == 45 * MINUTE);
}

static void countdowns(void)
{
    char text[32];
    ka_format_countdown(83 * MINUTE + 12, text, sizeof(text));
    assert(strcmp(text, "1h 23m") == 0);
    ka_format_countdown(45 * MINUTE, text, sizeof(text));
    assert(strcmp(text, "45m") == 0);
    ka_format_countdown(MINUTE - 1, text, sizeof(text));
    assert(strcmp(text, "<1m") == 0);
    ka_format_countdown(HOUR, text, sizeof(text));
    assert(strcmp(text, "1h") == 0);
    ka_format_countdown(0, text, sizeof(text));
    assert(strcmp(text, "<1m") == 0);
}

static void schedule_starts_and_ends_on_local_boundaries(void)
{
    KaConfig config = ka_config_defaults();
    config.schedule.enabled = true;
    KaTime before = time_at(4, 7, 59, 59, 0);
    KaTime start = time_at(4, 8, 0, 0, 1000);
    KaTime near_end = time_at(4, 17, 29, 59, HOUR);
    KaTime end = time_at(4, 17, 30, 0, HOUR + 1000);
    KaTime next_start = time_at(7, 8, 0, 0, 0);
    KaState state;
    ka_state_init(&state, &config, before);
    assert(state.mode == KA_PAUSED_OUTSIDE);
    assert(ka_next_boundary(&state.schedule, before) == ka_local_seconds(start));
    ka_state_tick(&state, start);
    assert(state.mode == KA_ACTIVE_SCHEDULE);
    assert(ka_next_boundary(&state.schedule, start) == ka_local_seconds(end));
    ka_state_tick(&state, near_end);
    assert(state.mode == KA_ACTIVE_SCHEDULE);
    ka_state_tick(&state, end);
    assert(state.mode == KA_PAUSED_OUTSIDE);
    assert(ka_next_boundary(&state.schedule, end) == ka_local_seconds(next_start));
    ka_state_tick(&state, time_at(5, 8, 0, 0, 24 * HOUR));
    assert(state.mode == KA_PAUSED_OUTSIDE);
    ka_state_tick(&state, next_start);
    assert(state.mode == KA_ACTIVE_SCHEDULE);
}

static void manual_pause_and_resume_follow_schedule(void)
{
    KaConfig config = ka_config_defaults();
    config.schedule.enabled = true;
    KaTime now = time_at(0, 10, 0, 0, 0);
    KaState state;
    ka_state_init(&state, &config, now);
    ka_state_toggle(&state, now);
    assert(state.mode == KA_PAUSED_MANUAL && state.manual_override);

    now = time_at(0, 10, 1, 0, MINUTE);
    ka_state_tick(&state, now);
    assert(state.mode == KA_PAUSED_MANUAL);
    ka_state_toggle(&state, now);
    assert(state.mode == KA_ACTIVE_SCHEDULE && !state.manual_override);
    ka_state_toggle(&state, now);
    ka_state_tick(&state, time_at(0, 17, 30, 0, 8 * HOUR));
    assert(state.mode == KA_PAUSED_OUTSIDE && !state.manual_override);
}

static void outside_override_survives_midnight_until_next_start(void)
{
    KaConfig config = ka_config_defaults();
    config.schedule.enabled = true;
    KaTime friday = time_at(4, 23, 59, 59, 0);
    KaState state;
    ka_state_init(&state, &config, friday);
    ka_state_toggle(&state, friday);
    assert(state.mode == KA_ACTIVE_MANUAL && state.manual_override);
    ka_state_tick(&state, time_at(5, 0, 0, 0, 1000));
    ka_state_tick(&state, time_at(6, 16, 0, 0, 40 * HOUR));
    assert(state.mode == KA_ACTIVE_MANUAL);
    ka_state_tick(&state, time_at(7, 8, 0, 0, 56 * HOUR));
    assert(state.mode == KA_ACTIVE_SCHEDULE && !state.manual_override);
}

static void missed_boundaries_and_clock_rollback(void)
{
    KaConfig config = ka_config_defaults();
    config.schedule.enabled = true;
    KaTime friday = time_at(4, 11, 0, 0, 0);
    KaState state;
    ka_state_init(&state, &config, friday);
    ka_state_indefinite(&state);
    KaTime monday = time_at(7, 11, 0, 0, 72 * HOUR);
    ka_state_tick(&state, monday);
    assert(state.mode == KA_ACTIVE_SCHEDULE && !state.manual_override);

    ka_state_indefinite(&state);
    ka_state_tick(&state, time_at(7, 7, 59, 59, 72 * HOUR + 1000));
    assert(state.mode == KA_PAUSED_OUTSIDE && !state.manual_override);
}

static void custom_midnight_and_weekly_schedule(void)
{
    KaConfig config = ka_config_defaults();
    config.schedule = (KaSchedule){.enabled = true, .days = 1u << 6, .end_minute = 30};
    KaTime saturday = time_at(5, 23, 59, 59, 0);
    KaTime sunday = time_at(6, 0, 0, 0, 1000);
    KaState state;
    ka_state_init(&state, &config, saturday);
    assert(ka_next_boundary(&state.schedule, saturday) == ka_local_seconds(sunday));
    ka_state_tick(&state, sunday);
    assert(state.mode == KA_ACTIVE_SCHEDULE);
    ka_state_tick(&state, time_at(6, 0, 30, 0, 30 * MINUTE));
    assert(state.mode == KA_PAUSED_OUTSIDE);
    assert(ka_next_boundary(&state.schedule, time_at(6, 1, 0, 0, HOUR)) ==
           ka_local_seconds(time_at(13, 0, 0, 0, 0)));
}

static void timed_override_yields_at_expiry_or_boundary(void)
{
    KaConfig config = ka_config_defaults();
    config.schedule.enabled = true;
    KaTime before_start = time_at(0, 7, 0, 0, 0);
    KaState state;
    ka_state_init(&state, &config, before_start);
    ka_state_timed(&state, before_start, 30 * MINUTE);
    assert(ka_state_tick(&state, time_at(0, 7, 30, 0, 30 * MINUTE)));
    assert(state.mode == KA_PAUSED_OUTSIDE && !state.manual_override);

    KaTime morning = time_at(0, 8, 0, 0, HOUR);
    ka_state_tick(&state, morning);
    ka_state_timed(&state, morning, 30 * MINUTE);
    assert(ka_state_tick(&state, time_at(0, 8, 30, 0, 90 * MINUTE)));
    assert(state.mode == KA_ACTIVE_SCHEDULE && !state.manual_override);

    KaTime afternoon = time_at(0, 17, 0, 0, 10 * HOUR);
    ka_state_tick(&state, afternoon);
    ka_state_timed(&state, afternoon, 2 * HOUR);
    assert(!ka_state_tick(&state, time_at(0, 17, 30, 0, 10 * HOUR + 30 * MINUTE)));
    assert(state.mode == KA_PAUSED_OUTSIDE && !state.manual_override);
}

static void schedule_changes_apply_immediately(void)
{
    KaConfig config = ka_config_defaults();
    KaTime now = time_at(1, 9, 0, 0, 0);
    KaState state;
    ka_state_init(&state, &config, now);
    config.schedule.enabled = true;
    ka_state_set_schedule(&state, config.schedule, now);
    assert(state.mode == KA_ACTIVE_SCHEDULE);
    ka_state_toggle(&state, now);
    ka_state_set_schedule(&state, config.schedule, now);
    assert(state.mode == KA_PAUSED_MANUAL && state.manual_override);
    config.schedule.start_minute = 10 * 60;
    ka_state_set_schedule(&state, config.schedule, now);
    assert(state.mode == KA_PAUSED_OUTSIDE && !state.manual_override);
    config.schedule.enabled = false;
    ka_state_set_schedule(&state, config.schedule, now);
    assert(state.mode == KA_PAUSED_MANUAL);
    ka_state_toggle(&state, now);
    assert(state.mode == KA_ACTIVE_INDEFINITE);
    config.schedule.enabled = true;
    config.schedule.start_minute = 8 * 60;
    ka_state_set_schedule(&state, config.schedule, now);
    assert(state.mode == KA_ACTIVE_SCHEDULE);
    config.schedule.enabled = false;
    ka_state_set_schedule(&state, config.schedule, now);
    assert(state.mode == KA_ACTIVE_INDEFINITE);
}

static void until_work_end_uses_todays_local_deadline(void)
{
    KaConfig config = ka_config_defaults();
    KaTime start = time_at(0, 16, 0, 0, 0);
    KaTime end = time_at(0, 17, 30, 0, MINUTE);
    KaState state;
    ka_state_init(&state, &config, start);
    assert(!ka_state_until_work_end(&state, time_at(0, 7, 59, 59, 0)));
    assert(!ka_state_until_work_end(&state, end));
    assert(!ka_state_until_work_end(&state, time_at(5, 16, 0, 0, 0)));
    assert(state.mode == KA_ACTIVE_INDEFINITE);
    assert(ka_state_until_work_end(&state, start));
    assert(ka_timer_remaining(&state, start) == 90 * MINUTE);

    KaTime before_end = time_at(0, 17, 29, 59, 20 * 1000);
    ka_state_toggle(&state, before_end);
    ka_state_toggle(&state, before_end);
    assert(state.mode == KA_ACTIVE_TIMED && ka_timer_remaining(&state, before_end) == 1000);
    assert(ka_state_tick(&state, end));
    assert(state.mode == KA_PAUSED_EXPIRED);

    ka_state_init(&state, &config, start);
    assert(ka_state_until_work_end(&state, start));
    ka_state_toggle(&state, start);
    ka_state_toggle(&state, time_at(1, 9, 0, 0, 15 * HOUR));
    assert(state.mode == KA_ACTIVE_INDEFINITE);
}

static void config_defaults_and_partial_documents(void)
{
    KaConfig config;
    static const char text[] = "\xef\xbb\xbf{ \"schedule\": {\"end\":\"19:45\"} }\r\n";
    assert(ka_config_parse(text, sizeof(text) - 1, &config));
    assert(!config.schedule.enabled && config.schedule.days == 0x1f);
    assert(config.schedule.start_minute == 480 && config.schedule.end_minute == 1185);
    assert(!config.presence.enabled && config.presence.skip_fullscreen);
    assert(config.presence.idle_threshold_sec == 240 && config.presence.interval_sec == 60);
    static const char *const names[] = {
        "mstsc.exe", "mremoteng.exe", "putty.exe", "windowsterminal.exe",
        "wt.exe", "securecrt.exe", "mobaxterm.exe",
    };
    assert(config.presence.process_count == COUNT_OF(names));
    for (size_t index = 0; index < COUNT_OF(names); ++index) {
        assert(strcmp(config.presence.processes[index], names[index]) == 0);
    }
    assert(config.default_mode == KA_DEFAULT_INDEFINITE);
}

static void config_round_trip_and_utf8(void)
{
    static const char text[] =
        "{\"default_mode\":\"schedule\", \"presence_keepalive\": {\"enabled\":true,"
        "\"idle_threshold_sec\":125,\"interval_sec\":15,\"skip_fullscreen\":false,"
        "\"skip_processes\":[\"MSTSC.EXE\",\"caf\\u00e9.exe\",\"\\uD83D\\uDE03.exe\"]},"
        "\"schedule\":{\"enabled\":true,\"days\":[\"sun\",\"wed\"],\"start\":\"00:00\",\"end\":\"23:59\"}}";
    KaConfig config;
    assert(ka_config_parse(text, sizeof(text) - 1, &config));
    assert(config.default_mode == KA_DEFAULT_SCHEDULE);
    assert(config.schedule.enabled && config.schedule.days == ((1u << 2) | (1u << 6)));
    assert(config.schedule.start_minute == 0 && config.schedule.end_minute == 1439);
    assert(config.presence.enabled && !config.presence.skip_fullscreen);
    assert(config.presence.idle_threshold_sec == 125 && config.presence.interval_sec == 15);
    assert(config.presence.process_count == 3);
    assert(strcmp(config.presence.processes[1], "caf\xc3\xa9.exe") == 0);
    assert(strcmp(config.presence.processes[2], "\xf0\x9f\x98\x83.exe") == 0);

    char serialized[4096], again[4096], tiny[8];
    size_t size = ka_config_write(&config, serialized, sizeof(serialized));
    assert(size > 0 && ka_config_parse(serialized, size, &config));
    assert(ka_config_write(&config, again, sizeof(again)) == size);
    assert(strcmp(serialized, again) == 0);
    assert(ka_config_write(&config, tiny, sizeof(tiny)) == 0);

    static const char empty_list[] = "{\"presence_keepalive\":{\"skip_processes\":[]}}";
    assert(ka_config_parse(empty_list, sizeof(empty_list) - 1, &config));
    assert(config.presence.process_count == 0);
}

static void remote_config_defaults_and_partial_documents(void)
{
    KaConfig config = ka_config_defaults();
    assert(!config.remote.enabled && config.remote.method == KA_REMOTE_AUTO);
    assert(config.remote.idle_threshold_sec == 50 && config.remote.interval_sec == 50);

    static const char legacy[] = "{\"presence_keepalive\":{\"enabled\":true},\"default_mode\":\"paused\"}";
    assert(ka_config_parse(legacy, sizeof(legacy) - 1, &config));
    assert(config.presence.enabled && config.default_mode == KA_DEFAULT_PAUSED);
    assert(!config.remote.enabled && config.remote.method == KA_REMOTE_AUTO);
    assert(config.remote.idle_threshold_sec == 50 && config.remote.interval_sec == 50);

    static const char partial[] = "{\"remote_keepalive\":{\"enabled\":true}}";
    assert(ka_config_parse(partial, sizeof(partial) - 1, &config));
    assert(config.remote.enabled && config.remote.method == KA_REMOTE_AUTO);
    assert(config.remote.idle_threshold_sec == 50 && config.remote.interval_sec == 50);
    assert(!config.presence.enabled);
}

static void remote_config_round_trip(void)
{
    static const struct {
        const char *name;
        KaRemoteMethod method;
    } methods[] = {
        {"auto", KA_REMOTE_AUTO},
        {"mouse", KA_REMOTE_MOUSE},
        {"lctrl", KA_REMOTE_LCTRL},
        {"both", KA_REMOTE_BOTH},
    };
    for (size_t index = 0; index < COUNT_OF(methods); ++index) {
        char text[256], serialized[2048], again[2048];
        int length = snprintf(text, sizeof(text),
                              "{\"remote_keepalive\":{\"enabled\":true,\"idle_threshold_sec\":1,"
                              "\"interval_sec\":4294967,\"method\":\"%s\"}}", methods[index].name);
        assert(length > 0 && (size_t)length < sizeof(text));
        KaConfig config;
        assert(ka_config_parse(text, (size_t)length, &config));
        assert(config.remote.enabled && config.remote.method == methods[index].method);
        assert(config.remote.idle_threshold_sec == 1 && config.remote.interval_sec == 4294967);

        size_t size = ka_config_write(&config, serialized, sizeof(serialized));
        assert(size > 0 && ka_config_parse(serialized, size, &config));
        assert(config.remote.enabled && config.remote.method == methods[index].method);
        assert(config.remote.idle_threshold_sec == 1 && config.remote.interval_sec == 4294967);
        assert(ka_config_write(&config, again, sizeof(again)) == size);
        assert(strcmp(serialized, again) == 0);
    }
}

static void bad_config_falls_back_atomically(void)
{
    static const char *const bad[] = {
        "", "[]", "{", "{}{}", "{\"schedule\":{ \"enabled\":true, }}",
        "{\"schedule\":{\"enabled\":true,\"start\":\"18:00\",\"end\":\"06:00\"}}",
        "{\"schedule\":{\"start\":\"24:00\"}}", "{\"schedule\":{\"start\":\"8:00\"}}",
        "{\"schedule\":{\"days\":[]}}", "{\"schedule\":{\"days\":[\"mon\",\"mon\"]}}",
        "{\"schedule\":{\"days\":[\"noday\"]}}", "{\"schedule\":{\"enabled\":\"true\"}}",
        "{\"default_mode\":\"unknown\"}", "{\"default_mode\":\"paused\",\"default_mode\":\"schedule\"}",
        "{\"default_mode\":\"paused\",\"unknown\":true}",
        "{\"presence_keepalive\":{\"enabled\":true,\"interval_sec\":0}}",
        "{\"presence_keepalive\":{\"idle_threshold_sec\":4294968}}",
        "{\"presence_keepalive\":{\"interval_sec\":01}}",
        "{\"presence_keepalive\":{\"skip_processes\":[\"\"]}}",
        "{\"presence_keepalive\":{\"skip_processes\":[\"c:\\\\putty.exe\"]}}",
        "{\"presence_keepalive\":{\"skip_processes\":[\"\\u0000.exe\"]}}",
        "{\"presence_keepalive\":{\"skip_processes\":[\"\\uD83D.exe\"]}}",
        "{\"presence_keepalive\":{\"skip_processes\":[\"\xc0\xaf.exe\"]}}",
        "{\"schedule\":{\"enabled\":true},\"remote_keepalive\":{\"enabled\":true,\"method\":\"shift\"}}",
        "{\"remote_keepalive\":{\"method\":\"AUTO\"}}",
        "{\"remote_keepalive\":{\"method\":0}}",
        "{\"remote_keepalive\":{\"enabled\":1}}",
        "{\"remote_keepalive\":{\"idle_threshold_sec\":0}}",
        "{\"remote_keepalive\":{\"idle_threshold_sec\":4294968}}",
        "{\"remote_keepalive\":{\"interval_sec\":-1}}",
        "{\"remote_keepalive\":{\"interval_sec\":4294968}}",
        "{\"remote_keepalive\":{\"interval_sec\":1.5}}",
        "{\"remote_keepalive\":{\"enabled\":true,\"skip_fullscreen\":true}}",
        "{\"remote_keepalive\":{\"method\":\"mouse\",\"method\":\"both\"}}",
        "{\"remote_keepalive\":null}",
    };
    char expected[2048], actual[2048];
    KaConfig config = ka_config_defaults();
    assert(ka_config_write(&config, expected, sizeof(expected)) > 0);
    for (size_t index = 0; index < COUNT_OF(bad); ++index) {
        config.schedule.enabled = true;
        config.presence.enabled = true;
        config.remote.enabled = true;
        assert(!ka_config_parse(bad[index], strlen(bad[index]), &config));
        assert(ka_config_write(&config, actual, sizeof(actual)) > 0);
        assert(strcmp(actual, expected) == 0);
    }
}

static void presence_gates_and_cooldown(void)
{
    KaPresence presence = ka_config_defaults().presence;
    KaPresenceSample sample = {
        .awake = true,
        .now_tick = 300000,
        .input_tick = 60000,
        .since_last_nudge_ms = 60000,
    };
    assert(!ka_should_nudge(&presence, sample));
    presence.enabled = true;
    assert(ka_should_nudge(&presence, sample));
    --sample.now_tick;
    assert(!ka_should_nudge(&presence, sample));
    ++sample.now_tick;
    --sample.since_last_nudge_ms;
    assert(!ka_should_nudge(&presence, sample));
    ++sample.since_last_nudge_ms;
    sample.awake = false;
    assert(!ka_should_nudge(&presence, sample));
    sample.awake = true;
    sample.mouse_button_down = true;
    assert(!ka_should_nudge(&presence, sample));
    sample.mouse_button_down = false;
    sample.fullscreen = true;
    assert(!ka_should_nudge(&presence, sample));
    presence.skip_fullscreen = false;
    assert(ka_should_nudge(&presence, sample));
    sample.blocked_process = true;
    assert(!ka_should_nudge(&presence, sample));
}

static void remote_pulse_gates_and_cooldown(void)
{
    KaRemoteKeepalive remote = ka_config_defaults().remote;
    KaRemoteSample sample = {
        .awake = true, .now_tick = 60000, .input_tick = 10000,
        .since_last_pulse_ms = 50000,
    };
    assert(ka_remote_pulse_plan(&remote, sample) == KA_REMOTE_PULSE_NONE);
    remote.enabled = true;
    assert(ka_remote_pulse_plan(&remote, sample) == KA_REMOTE_PULSE_BOTH);
    --sample.now_tick;
    assert(ka_remote_pulse_plan(&remote, sample) == KA_REMOTE_PULSE_NONE);
    ++sample.now_tick;
    --sample.since_last_pulse_ms;
    assert(ka_remote_pulse_plan(&remote, sample) == KA_REMOTE_PULSE_NONE);
    ++sample.since_last_pulse_ms;
    sample.awake = false;
    assert(ka_remote_pulse_plan(&remote, sample) == KA_REMOTE_PULSE_NONE);
    sample.awake = true;
    sample.input_held = true;
    assert(ka_remote_pulse_plan(&remote, sample) == KA_REMOTE_PULSE_NONE);
    sample.input_held = false;
    sample.pulse_in_flight = true;
    assert(ka_remote_pulse_plan(&remote, sample) == KA_REMOTE_PULSE_NONE);
    sample.pulse_in_flight = false;
    assert(ka_remote_pulse_plan(&remote, sample) == KA_REMOTE_PULSE_BOTH);
}

static void remote_pulse_methods(void)
{
    KaRemoteKeepalive remote = ka_config_defaults().remote;
    remote.enabled = true;
    KaRemoteSample sample = {
        .awake = true, .now_tick = 50000, .since_last_pulse_ms = UINT64_MAX,
    };
    /* The plan takes no cursor or focus input, so auto pairs Left Ctrl with the move whether the
       pointer rests inside the focused viewer or elsewhere. */
    static const struct {
        KaRemoteMethod method;
        KaRemotePulse pulse;
    } cases[] = {
        {KA_REMOTE_AUTO, KA_REMOTE_PULSE_BOTH},
        {KA_REMOTE_MOUSE, KA_REMOTE_PULSE_MOUSE},
        {KA_REMOTE_LCTRL, KA_REMOTE_PULSE_LCTRL},
        {KA_REMOTE_BOTH, KA_REMOTE_PULSE_BOTH},
    };
    for (size_t index = 0; index < COUNT_OF(cases); ++index) {
        remote.method = cases[index].method;
        assert(ka_remote_pulse_plan(&remote, sample) == cases[index].pulse);
        sample.input_held = true;
        assert(ka_remote_pulse_plan(&remote, sample) == KA_REMOTE_PULSE_NONE);
        sample.input_held = false;
    }
}

static void remote_step_stays_inside_clip_and_monitor(void)
{
    assert(ka_remote_step(100, 0, 1920, 0, 1920) == 1);
    assert(ka_remote_step(1918, 0, 1920, 0, 1920) == 1);
    assert(ka_remote_step(1919, 0, 1920, 0, 1920) == -1);
    assert(ka_remote_step(0, 0, 1920, 0, 1920) == 1);
    /* Secondary monitor left of the primary, cursor on its right edge. */
    assert(ka_remote_step(-1, -1920, 1920, -1920, 0) == -1);
    assert(ka_remote_step(-1920, -1920, 1920, -1920, 0) == 1);
    /* A clip narrower than the monitor wins, and a one-pixel clip allows no step. */
    assert(ka_remote_step(500, 0, 501, 0, 1920) == -1);
    assert(ka_remote_step(500, 500, 501, 0, 1920) == 0);
    assert(ka_remote_step(0, 0, 1, 0, 1) == 0);
    assert(ka_remote_step(INT32_MAX - 1, INT32_MIN, INT32_MAX, INT32_MIN, INT32_MAX) == -1);
    assert(ka_remote_step(INT32_MIN, INT32_MIN, INT32_MAX, INT32_MIN, INT32_MAX) == 1);
}

/* The two ways Windows is documented or observed to map an absolute coordinate to a pixel. */
static int64_t pixel_floor(int32_t normalized, int32_t origin, int32_t span)
{
    return origin + ((int64_t)normalized * span) / 65536;
}

static int64_t pixel_round(int32_t normalized, int32_t origin, int32_t span)
{
    return origin + ((int64_t)normalized * (span - 1) * 2 + 65535) / (2 * 65535);
}

static void absolute_coordinates_hit_exact_pixels(void)
{
    static const struct {
        int32_t origin;
        int32_t span;
    } axes[] = {
        {0, 1}, {0, 2}, {0, 768}, {0, 1080}, {0, 1366}, {0, 1920}, {-1920, 3840},
        {-1080, 2160}, {0, 3840}, {-3840, 5760}, {-2560, 5760}, {0, 7680}, {-7680, 15360},
    };
    for (size_t index = 0; index < COUNT_OF(axes); ++index) {
        int32_t origin = axes[index].origin;
        int32_t span = axes[index].span;
        int32_t previous = -1;
        for (int32_t pos = origin; pos < origin + span; ++pos) {
            int32_t normalized = ka_absolute_coordinate(pos, origin, span);
            assert(normalized >= 0 && normalized <= 65535 && normalized > previous);
            assert(pixel_floor(normalized, origin, span) == pos);
            assert(pixel_round(normalized, origin, span) == pos);
            previous = normalized;
        }
    }
    /* Edges of a 5760-pixel desktop whose primary monitor sits right of a 1920-pixel one. */
    assert(ka_absolute_coordinate(-1920, -1920, 5760) == 5);
    assert(ka_absolute_coordinate(3839, -1920, 5760) == 65530);
    assert(ka_absolute_coordinate(0, 0, 1) == 32768);
    /* Out-of-range input clamps, and an empty axis yields 0. */
    assert(ka_absolute_coordinate(-1921, -1920, 5760) == 0);
    assert(ka_absolute_coordinate(5000, -1920, 5760) == 65535);
    assert(ka_absolute_coordinate(5, 0, 0) == 0);
    assert(ka_absolute_coordinate(5, 0, -10) == 0);
    assert(ka_absolute_coordinate(INT32_MIN, INT32_MAX, 1) == 0);
    assert(ka_absolute_coordinate(INT32_MAX, INT32_MIN, INT32_MAX) == 65535);
}

static void absolute_nudge_round_trips_one_pixel(void)
{
    static const struct {
        int32_t pos;
        int32_t low;
        int32_t high;
    } cases[] = {
        {1119, 0, 1920}, {0, 0, 1920}, {1919, 0, 1920}, {-1, -1920, 1920},
        {-1920, -1920, 1920}, {3839, 0, 3840}, {3839, -1920, 3840},
    };
    for (size_t index = 0; index < COUNT_OF(cases); ++index) {
        int32_t origin = cases[index].low;
        int32_t span = cases[index].high - cases[index].low;
        int32_t pos = cases[index].pos;
        int step = ka_remote_step(pos, origin, origin + span, origin, origin + span);
        int32_t moved = pos + step;
        int32_t out = ka_absolute_coordinate(moved, origin, span);
        int32_t back = ka_absolute_coordinate(pos, origin, span);
        assert(step == 1 || step == -1);
        assert(pixel_floor(out, origin, span) == moved && pixel_round(out, origin, span) == moved);
        assert(pixel_floor(back, origin, span) == pos && pixel_round(back, origin, span) == pos);
        assert(moved != pos && (moved - pos == 1 || pos - moved == 1));
    }
}

static void remote_pulse_handles_tick_wrap(void)
{
    KaRemoteKeepalive remote = ka_config_defaults().remote;
    remote.enabled = true;
    KaRemoteSample sample = {
        .awake = true, .input_tick = UINT32_MAX - 39999, .now_tick = 9999,
        .since_last_pulse_ms = UINT64_MAX,
    };
    assert(ka_remote_pulse_plan(&remote, sample) == KA_REMOTE_PULSE_NONE);
    ++sample.now_tick;
    assert(ka_remote_pulse_plan(&remote, sample) == KA_REMOTE_PULSE_BOTH);
}

static void presence_handles_tick_wrap(void)
{
    KaPresence presence = ka_config_defaults().presence;
    presence.enabled = true;
    presence.idle_threshold_sec = 1;
    KaPresenceSample sample = {
        .awake = true, .input_tick = UINT32_MAX - 699, .now_tick = 299,
        .since_last_nudge_ms = UINT64_MAX,
    };
    assert(!ka_should_nudge(&presence, sample));
    ++sample.now_tick;
    assert(ka_should_nudge(&presence, sample));
}

typedef struct {
    uint32_t calls[16];
    size_t count;
    bool fail;
} PowerLog;

static bool record_power_call(void *context, uint32_t flags)
{
    PowerLog *log = context;
    assert(log->count < COUNT_OF(log->calls));
    log->calls[log->count++] = flags;
    return !log->fail;
}

static void execution_state_transitions(void)
{
    KaConfig config = ka_config_defaults();
    KaState state;
    PowerLog log = {0};
    KaExecution power = {.set = record_power_call, .context = &log};
    KaTime now = time_at(0, 8, 0, 0, 0);
    ka_state_init(&state, &config, now);
    ka_execution_update(&power, ka_state_active(&state), false, false);
    ka_execution_update(&power, ka_state_active(&state), false, false);

    ka_state_toggle(&state, now);
    ka_execution_update(&power, ka_state_active(&state), false, false);
    ka_execution_update(&power, ka_state_active(&state), false, true);

    ka_state_timed(&state, now, MINUTE);
    ka_execution_update(&power, ka_state_active(&state), false, false);
    now.tick_ms += MINUTE;
    bool expired = ka_state_tick(&state, now);
    ka_execution_update(&power, ka_state_active(&state), expired, false);

    config.schedule.enabled = true;
    ka_state_set_schedule(&state, config.schedule, now);
    ka_execution_update(&power, ka_state_active(&state), false, false);
    ka_execution_update(&power, ka_state_active(&state), false, true);

    ka_state_timed(&state, now, MINUTE);
    now.tick_ms += MINUTE;
    expired = ka_state_tick(&state, now);
    ka_execution_update(&power, ka_state_active(&state), expired, false);
    now = time_at(0, 17, 30, 0, 10 * HOUR);
    expired = ka_state_tick(&state, now);
    ka_execution_update(&power, ka_state_active(&state), expired, false);
    ka_execution_release(&power);

    static const uint32_t expected[] = {
        UINT32_C(0x80000003), UINT32_C(0x80000000),
        UINT32_C(0x80000003), UINT32_C(0x80000000),
        UINT32_C(0x80000003), UINT32_C(0x80000003),
        UINT32_C(0x80000000), UINT32_C(0x80000003),
        UINT32_C(0x80000000), UINT32_C(0x80000000),
    };
    assert(log.count == COUNT_OF(expected));
    assert(memcmp(log.calls, expected, sizeof(expected)) == 0);
}

static void execution_state_retries_failed_call(void)
{
    PowerLog log = {.fail = true};
    KaExecution power = {.set = record_power_call, .context = &log};
    ka_execution_sync(&power, true, false);
    assert(!power.known);
    log.fail = false;
    ka_execution_sync(&power, true, false);
    ka_execution_sync(&power, true, false);
    assert(log.count == 2 && power.known && power.active);
    ka_execution_release(&power);
    assert(log.count == 3 && log.calls[2] == UINT32_C(0x80000000));
}

int main(void)
{
    static const struct {
        const char *name;
        void (*run)(void);
    } cases[] = {
#define TEST(test) {#test, test}
        TEST(default_startup_modes),
        TEST(indefinite_pause_resume),
        TEST(timed_expiry_uses_monotonic_clock),
        TEST(paused_timer_retains_remaining_duration),
        TEST(countdowns),
        TEST(schedule_starts_and_ends_on_local_boundaries),
        TEST(manual_pause_and_resume_follow_schedule),
        TEST(outside_override_survives_midnight_until_next_start),
        TEST(missed_boundaries_and_clock_rollback),
        TEST(custom_midnight_and_weekly_schedule),
        TEST(timed_override_yields_at_expiry_or_boundary),
        TEST(schedule_changes_apply_immediately),
        TEST(until_work_end_uses_todays_local_deadline),
        TEST(config_defaults_and_partial_documents),
        TEST(config_round_trip_and_utf8),
        TEST(bad_config_falls_back_atomically),
        TEST(remote_config_defaults_and_partial_documents),
        TEST(remote_config_round_trip),
        TEST(presence_gates_and_cooldown),
        TEST(presence_handles_tick_wrap),
        TEST(remote_pulse_gates_and_cooldown),
        TEST(remote_pulse_methods),
        TEST(remote_step_stays_inside_clip_and_monitor),
        TEST(absolute_coordinates_hit_exact_pixels),
        TEST(absolute_nudge_round_trips_one_pixel),
        TEST(remote_pulse_handles_tick_wrap),
        TEST(execution_state_transitions),
        TEST(execution_state_retries_failed_call),
#undef TEST
    };
    for (size_t index = 0; index < COUNT_OF(cases); ++index) {
        cases[index].run();
        printf("ok %zu - %s\n", index + 1, cases[index].name);
    }
    printf("%zu tests passed\n", COUNT_OF(cases));
    return 0;
}
