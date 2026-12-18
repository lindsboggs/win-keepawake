#include "core.h"

#include <inttypes.h>
#include <stdio.h>

#define SECONDS_PER_DAY INT64_C(86400)
#define MS_PER_SECOND UINT64_C(1000)

int64_t ka_local_seconds(KaTime now)
{
    return now.local_day * SECONDS_PER_DAY + now.second_of_day;
}

static bool is_workday(const KaSchedule *schedule, unsigned weekday)
{
    return (schedule->days & (1u << weekday)) != 0;
}

bool ka_in_work_hours(const KaSchedule *schedule, KaTime now)
{
    return is_workday(schedule, now.weekday) &&
           now.second_of_day >= schedule->start_minute * 60u &&
           now.second_of_day < schedule->end_minute * 60u;
}

bool ka_work_end(const KaSchedule *schedule, KaTime now, int64_t *end)
{
    if (!ka_in_work_hours(schedule, now)) {
        return false;
    }
    *end = now.local_day * SECONDS_PER_DAY + schedule->end_minute * 60u;
    return true;
}

int64_t ka_next_boundary(const KaSchedule *schedule, KaTime now)
{
    unsigned start = schedule->start_minute * 60u;
    unsigned end = schedule->end_minute * 60u;
    int64_t midnight = now.local_day * SECONDS_PER_DAY;
    if (is_workday(schedule, now.weekday)) {
        if (now.second_of_day < start) {
            return midnight + start;
        }
        if (now.second_of_day < end) {
            return midnight + end;
        }
    }
    for (unsigned days = 1; days <= 7; ++days) {
        if (is_workday(schedule, (now.weekday + days) % 7u)) {
            return midnight + days * SECONDS_PER_DAY + start;
        }
    }
    return INT64_MAX;
}

static bool crossed_boundary(const KaSchedule *schedule, KaTime before, KaTime after)
{
    int64_t before_second = ka_local_seconds(before);
    int64_t after_second = ka_local_seconds(after);
    if (before_second <= after_second) {
        return ka_next_boundary(schedule, before) <= after_second;
    }
    return ka_next_boundary(schedule, after) <= before_second;
}

bool ka_state_active(const KaState *state)
{
    return state->mode == KA_ACTIVE_INDEFINITE || state->mode == KA_ACTIVE_TIMED ||
           state->mode == KA_ACTIVE_SCHEDULE || state->mode == KA_ACTIVE_MANUAL;
}

static void follow_schedule(KaState *state, KaTime now)
{
    state->mode = ka_in_work_hours(&state->schedule, now) ? KA_ACTIVE_SCHEDULE : KA_PAUSED_OUTSIDE;
    state->manual_override = false;
}

void ka_state_init(KaState *state, const KaConfig *config, KaTime now)
{
    *state = (KaState){
        .mode = KA_PAUSED_MANUAL,
        .paused_from = KA_ACTIVE_INDEFINITE,
        .schedule = config->schedule,
        .previous = now,
    };
    if (config->schedule.enabled && config->default_mode == KA_DEFAULT_PAUSED) {
        state->paused_from = KA_ACTIVE_SCHEDULE;
        state->manual_override = true;
    } else if (config->schedule.enabled) {
        follow_schedule(state, now);
    } else if (config->default_mode == KA_DEFAULT_INDEFINITE) {
        state->mode = KA_ACTIVE_INDEFINITE;
    }
}

uint64_t ka_timer_remaining(const KaState *state, KaTime now)
{
    if (state->mode != KA_ACTIVE_TIMED) {
        return 0;
    }
    if (state->work_end != 0) {
        int64_t seconds = state->work_end - ka_local_seconds(now);
        return seconds > 0 ? (uint64_t)seconds * MS_PER_SECOND : 0;
    }
    return state->deadline_ms > now.tick_ms ? state->deadline_ms - now.tick_ms : 0;
}

bool ka_state_tick(KaState *state, KaTime now)
{
    bool expired = state->mode == KA_ACTIVE_TIMED && ka_timer_remaining(state, now) == 0;
    bool boundary = state->schedule.enabled && state->manual_override &&
                    crossed_boundary(&state->schedule, state->previous, now);

    if (state->schedule.enabled && (boundary || expired || !state->manual_override)) {
        follow_schedule(state, now);
    } else if (expired) {
        state->mode = KA_PAUSED_EXPIRED;
    }
    state->previous = now;
    return expired;
}

void ka_state_set_schedule(KaState *state, KaSchedule schedule, KaTime now)
{
    KaSchedule previous = state->schedule;
    state->schedule = schedule;
    if (previous.enabled == schedule.enabled && previous.days == schedule.days &&
        previous.start_minute == schedule.start_minute && previous.end_minute == schedule.end_minute) {
        return;
    }
    if (schedule.enabled) {
        follow_schedule(state, now);
    } else {
        state->manual_override = false;
        if (state->mode == KA_ACTIVE_MANUAL || state->mode == KA_ACTIVE_SCHEDULE) {
            state->mode = KA_ACTIVE_INDEFINITE;
        } else if (state->mode == KA_PAUSED_OUTSIDE) {
            state->mode = KA_PAUSED_MANUAL;
            state->paused_from = KA_ACTIVE_INDEFINITE;
            state->paused_remaining_ms = 0;
            state->paused_work_end = 0;
        }
    }
    state->previous = now;
}

void ka_state_indefinite(KaState *state)
{
    state->manual_override = state->schedule.enabled;
    state->mode = state->manual_override ? KA_ACTIVE_MANUAL : KA_ACTIVE_INDEFINITE;
}

void ka_state_timed(KaState *state, KaTime now, uint64_t duration_ms)
{
    state->manual_override = state->schedule.enabled;
    state->mode = KA_ACTIVE_TIMED;
    state->deadline_ms = now.tick_ms + duration_ms;
    state->work_end = 0;
}

bool ka_state_until_work_end(KaState *state, KaTime now)
{
    int64_t end;
    if (!ka_work_end(&state->schedule, now, &end)) {
        return false;
    }
    state->manual_override = state->schedule.enabled;
    state->mode = KA_ACTIVE_TIMED;
    state->work_end = end;
    return true;
}

void ka_state_toggle(KaState *state, KaTime now)
{
    if (ka_state_active(state)) {
        state->paused_from = state->mode;
        state->paused_remaining_ms = ka_timer_remaining(state, now);
        state->paused_work_end = state->mode == KA_ACTIVE_TIMED ? state->work_end : 0;
        state->mode = KA_PAUSED_MANUAL;
        state->manual_override = state->schedule.enabled;
    } else if (state->mode == KA_PAUSED_MANUAL && state->paused_from == KA_ACTIVE_TIMED &&
               state->paused_remaining_ms > 0) {
        if (state->paused_work_end == 0) {
            ka_state_timed(state, now, state->paused_remaining_ms);
        } else {
            int64_t end;
            if (ka_work_end(&state->schedule, now, &end) && end == state->paused_work_end) {
                ka_state_until_work_end(state, now);
            } else {
                ka_state_indefinite(state);
            }
        }
    } else if (state->mode == KA_PAUSED_MANUAL && state->paused_from == KA_ACTIVE_SCHEDULE &&
               state->schedule.enabled && ka_in_work_hours(&state->schedule, now)) {
        follow_schedule(state, now);
    } else {
        ka_state_indefinite(state);
    }
}

void ka_format_countdown(uint64_t millis, char *text, size_t capacity)
{
    uint64_t minutes = millis / UINT64_C(60000);
    uint64_t hours = minutes / 60;
    if (minutes == 0) {
        snprintf(text, capacity, "<1m");
    } else if (hours == 0) {
        snprintf(text, capacity, "%" PRIu64 "m", minutes);
    } else if (minutes % 60 == 0) {
        snprintf(text, capacity, "%" PRIu64 "h", hours);
    } else {
        snprintf(text, capacity, "%" PRIu64 "h %" PRIu64 "m", hours, minutes % 60);
    }
}

bool ka_should_nudge(const KaPresence *config, KaPresenceSample sample)
{
    uint32_t idle_ms = sample.now_tick - sample.input_tick;
    return config->enabled && sample.awake &&
           idle_ms >= config->idle_threshold_sec * MS_PER_SECOND &&
           sample.since_last_nudge_ms >= config->interval_sec * MS_PER_SECOND &&
           !sample.mouse_button_down && (!config->skip_fullscreen || !sample.fullscreen) &&
           !sample.blocked_process;
}

KaRemotePulse ka_remote_pulse_plan(const KaRemoteKeepalive *config, KaRemoteSample sample)
{
    uint32_t idle_ms = sample.now_tick - sample.input_tick;
    if (!config->enabled || !sample.awake || sample.input_held || sample.pulse_in_flight ||
        idle_ms < config->idle_threshold_sec * MS_PER_SECOND ||
        sample.since_last_pulse_ms < config->interval_sec * MS_PER_SECOND) {
        return KA_REMOTE_PULSE_NONE;
    }
    switch (config->method) {
    /* Auto always pairs the pointer move with Left Ctrl: the focused viewer may not be the one
       under the pointer, and a viewer can ignore a move while it holds keyboard focus. */
    case KA_REMOTE_AUTO: return KA_REMOTE_PULSE_BOTH;
    case KA_REMOTE_MOUSE: return KA_REMOTE_PULSE_MOUSE;
    case KA_REMOTE_LCTRL: return KA_REMOTE_PULSE_LCTRL;
    case KA_REMOTE_BOTH: return KA_REMOTE_PULSE_BOTH;
    }
    return KA_REMOTE_PULSE_NONE;
}

int ka_remote_step(int32_t pos, int32_t low_a, int32_t high_a, int32_t low_b, int32_t high_b)
{
    int64_t next = (int64_t)pos + 1;
    int64_t previous = (int64_t)pos - 1;
    if (next < high_a && next < high_b && next >= low_a && next >= low_b) {
        return 1;
    }
    if (previous >= low_a && previous >= low_b && previous < high_a && previous < high_b) {
        return -1;
    }
    return 0;
}

int32_t ka_absolute_coordinate(int32_t pos, int32_t origin, int32_t span)
{
    if (span <= 0) {
        return 0;
    }
    /* Pixel centre: lands on pos under both floor(n * span / 65536) and
       round(n * (span - 1) / 65535). */
    int64_t value = ((2 * ((int64_t)pos - origin) + 1) * 32768) / span;
    return value < 0 ? 0 : value > 65535 ? 65535 : (int32_t)value;
}

void ka_execution_sync(KaExecution *execution, bool active, bool reassert)
{
    if (execution->known && execution->active == active && !(active && reassert)) {
        return;
    }
    uint32_t flags = KA_ES_CONTINUOUS;
    if (active) {
        flags |= KA_ES_SYSTEM_REQUIRED | KA_ES_DISPLAY_REQUIRED;
    }
    execution->known = execution->set(execution->context, flags);
    execution->active = active;
}

void ka_execution_update(KaExecution *execution, bool active, bool timer_expired, bool resumed)
{
    if (timer_expired && active) {
        ka_execution_release(execution);
    }
    ka_execution_sync(execution, active, resumed);
}

void ka_execution_release(KaExecution *execution)
{
    execution->known = execution->set(execution->context, KA_ES_CONTINUOUS);
    execution->active = false;
}
