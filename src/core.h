#ifndef KA_CORE_H
#define KA_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define KA_MAX_PROCESSES 32
#define KA_PROCESS_BYTES 256
#define KA_CONFIG_LIMIT (128u * 1024u)

typedef enum {
    KA_DEFAULT_INDEFINITE,
    KA_DEFAULT_SCHEDULE,
    KA_DEFAULT_PAUSED
} KaDefaultMode;

typedef struct {
    bool enabled;
    unsigned days; /* Monday is bit 0. */
    unsigned start_minute;
    unsigned end_minute;
} KaSchedule;

typedef struct {
    bool enabled;
    unsigned idle_threshold_sec;
    unsigned interval_sec;
    bool skip_fullscreen;
    size_t process_count;
    char processes[KA_MAX_PROCESSES][KA_PROCESS_BYTES];
} KaPresence;

typedef enum {
    KA_REMOTE_AUTO,
    KA_REMOTE_MOUSE,
    KA_REMOTE_LCTRL,
    KA_REMOTE_BOTH
} KaRemoteMethod;

typedef struct {
    bool enabled;
    unsigned idle_threshold_sec;
    unsigned interval_sec;
    KaRemoteMethod method;
} KaRemoteKeepalive;

typedef struct {
    KaSchedule schedule;
    KaPresence presence;
    KaRemoteKeepalive remote;
    KaDefaultMode default_mode;
} KaConfig;

KaConfig ka_config_defaults(void);
bool ka_config_parse(const char *json, size_t size, KaConfig *config);
size_t ka_config_write(const KaConfig *config, char *json, size_t capacity);

typedef struct {
    int64_t local_day;
    unsigned weekday; /* Monday is 0. */
    unsigned second_of_day;
    uint64_t tick_ms;
} KaTime;

typedef enum {
    KA_ACTIVE_INDEFINITE,
    KA_ACTIVE_TIMED,
    KA_ACTIVE_SCHEDULE,
    KA_ACTIVE_MANUAL,
    KA_PAUSED_MANUAL,
    KA_PAUSED_OUTSIDE,
    KA_PAUSED_EXPIRED
} KaMode;

typedef struct {
    KaMode mode;
    KaMode paused_from;
    KaSchedule schedule;
    KaTime previous;
    bool manual_override;
    uint64_t deadline_ms;
    int64_t work_end;
    uint64_t paused_remaining_ms;
    int64_t paused_work_end;
} KaState;

bool ka_in_work_hours(const KaSchedule *schedule, KaTime now);
bool ka_work_end(const KaSchedule *schedule, KaTime now, int64_t *end);
int64_t ka_local_seconds(KaTime now);
int64_t ka_next_boundary(const KaSchedule *schedule, KaTime now);

void ka_state_init(KaState *state, const KaConfig *config, KaTime now);
bool ka_state_tick(KaState *state, KaTime now); /* True when a timer expires. */
void ka_state_set_schedule(KaState *state, KaSchedule schedule, KaTime now);
void ka_state_toggle(KaState *state, KaTime now);
void ka_state_indefinite(KaState *state);
void ka_state_timed(KaState *state, KaTime now, uint64_t duration_ms);
bool ka_state_until_work_end(KaState *state, KaTime now);
bool ka_state_active(const KaState *state);
uint64_t ka_timer_remaining(const KaState *state, KaTime now);
void ka_format_countdown(uint64_t millis, char *text, size_t capacity);

typedef struct {
    bool awake;
    uint32_t now_tick;
    uint32_t input_tick;
    uint64_t since_last_nudge_ms;
    bool mouse_button_down;
    bool fullscreen;
    bool blocked_process;
} KaPresenceSample;

bool ka_should_nudge(const KaPresence *config, KaPresenceSample sample);

typedef struct {
    bool awake;
    uint32_t now_tick;
    uint32_t input_tick;
    uint64_t since_last_pulse_ms;
    bool input_held;
    bool pulse_in_flight;
} KaRemoteSample;

typedef enum {
    KA_REMOTE_PULSE_NONE,
    KA_REMOTE_PULSE_MOUSE,
    KA_REMOTE_PULSE_LCTRL,
    KA_REMOTE_PULSE_BOTH
} KaRemotePulse;

KaRemotePulse ka_remote_pulse_plan(const KaRemoteKeepalive *config, KaRemoteSample sample);

/* One-pixel step (+1, -1, or 0) that keeps pos inside both half-open ranges [low, high). */
int ka_remote_step(int32_t pos, int32_t low_a, int32_t high_a, int32_t low_b, int32_t high_b);
/* SendInput MOUSEEVENTF_ABSOLUTE coordinate (0..65535) for the centre of pixel pos on an axis
   starting at origin and span pixels wide (SM_[XY]VIRTUALSCREEN and SM_C[XY]VIRTUALSCREEN). */
int32_t ka_absolute_coordinate(int32_t pos, int32_t origin, int32_t span);

#define KA_ES_CONTINUOUS UINT32_C(0x80000000)
#define KA_ES_SYSTEM_REQUIRED UINT32_C(0x00000001)
#define KA_ES_DISPLAY_REQUIRED UINT32_C(0x00000002)

typedef bool (*KaSetExecutionState)(void *context, uint32_t flags);

typedef struct {
    KaSetExecutionState set;
    void *context;
    bool known;
    bool active;
} KaExecution;

void ka_execution_sync(KaExecution *execution, bool active, bool reassert);
void ka_execution_update(KaExecution *execution, bool active, bool timer_expired, bool resumed);
void ka_execution_release(KaExecution *execution);

#endif
