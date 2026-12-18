#include "core.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define COUNT_OF(array) (sizeof(array) / sizeof((array)[0]))
#define MAX_IDLE_SECONDS (UINT32_MAX / 1000u)

static const char *const day_names[] = {"mon", "tue", "wed", "thu", "fri", "sat", "sun"};
static const char *const mode_names[] = {"indefinite", "schedule", "paused"};
static const char *const remote_methods[] = {
    [KA_REMOTE_AUTO] = "auto",
    [KA_REMOTE_MOUSE] = "mouse",
    [KA_REMOTE_LCTRL] = "lctrl",
    [KA_REMOTE_BOTH] = "both",
};

KaConfig ka_config_defaults(void)
{
    return (KaConfig){
        .schedule = {.days = 0x1f, .start_minute = 8 * 60, .end_minute = 17 * 60 + 30},
        .presence = {
            .idle_threshold_sec = 240,
            .interval_sec = 60,
            .skip_fullscreen = true,
            .process_count = 7,
            .processes = {
                "mstsc.exe", "mremoteng.exe", "putty.exe", "windowsterminal.exe",
                "wt.exe", "securecrt.exe", "mobaxterm.exe",
            },
        },
        .remote = {.idle_threshold_sec = 50, .interval_sec = 50, .method = KA_REMOTE_AUTO},
        .default_mode = KA_DEFAULT_INDEFINITE,
    };
}

typedef struct {
    const unsigned char *next;
    const unsigned char *end;
} Json;

static void whitespace(Json *json)
{
    while (json->next < json->end &&
           (*json->next == ' ' || *json->next == '\t' ||
            *json->next == '\r' || *json->next == '\n')) {
        ++json->next;
    }
}

static bool take(Json *json, unsigned char value)
{
    whitespace(json);
    if (json->next == json->end || *json->next != value) {
        return false;
    }
    ++json->next;
    return true;
}

static bool literal(Json *json, const char *value)
{
    whitespace(json);
    size_t length = strlen(value);
    if ((size_t)(json->end - json->next) < length || memcmp(json->next, value, length) != 0) {
        return false;
    }
    json->next += length;
    return true;
}

static bool boolean(Json *json, bool *out)
{
    if (literal(json, "true")) {
        *out = true;
        return true;
    }
    if (literal(json, "false")) {
        *out = false;
        return true;
    }
    return false;
}

static bool is_digit(int value)
{
    return value >= '0' && value <= '9';
}

static bool seconds(Json *json, unsigned *out)
{
    whitespace(json);
    if (json->next == json->end || *json->next < '1' || *json->next > '9') {
        return false;
    }
    unsigned result = 0;
    while (json->next < json->end && is_digit(*json->next)) {
        unsigned digit = *json->next++ - '0';
        if (result > (MAX_IDLE_SECONDS - digit) / 10u) {
            return false;
        }
        result = result * 10u + digit;
    }
    *out = result;
    return true;
}

static bool hex4(Json *json, unsigned *out)
{
    if (json->end - json->next < 4) {
        return false;
    }
    *out = 0;
    for (unsigned index = 0; index < 4; ++index) {
        unsigned digit = *json->next++;
        if (is_digit(digit)) {
            digit -= '0';
        } else if (digit >= 'a' && digit <= 'f') {
            digit = digit - 'a' + 10u;
        } else if (digit >= 'A' && digit <= 'F') {
            digit = digit - 'A' + 10u;
        } else {
            return false;
        }
        *out = *out * 16u + digit;
    }
    return true;
}

static bool unicode_escape(Json *json, unsigned *value)
{
    if (!hex4(json, value)) {
        return false;
    }
    if (*value >= 0xd800 && *value <= 0xdbff) {
        unsigned low;
        if (json->end - json->next < 2 || json->next[0] != '\\' || json->next[1] != 'u') {
            return false;
        }
        json->next += 2;
        if (!hex4(json, &low) || low < 0xdc00 || low > 0xdfff) {
            return false;
        }
        *value = 0x10000 + ((*value - 0xd800) << 10) + (low - 0xdc00);
    }
    return *value != 0 && (*value < 0xd800 || *value > 0xdfff);
}

static bool utf8_decode(Json *json, unsigned *value)
{
    unsigned lead = *value;
    unsigned count;
    unsigned minimum;
    if (lead >= 0xc2 && lead <= 0xdf) {
        count = 1;
        minimum = 0x80;
        *value = lead & 0x1f;
    } else if (lead >= 0xe0 && lead <= 0xef) {
        count = 2;
        minimum = 0x800;
        *value = lead & 0x0f;
    } else if (lead >= 0xf0 && lead <= 0xf4) {
        count = 3;
        minimum = 0x10000;
        *value = lead & 7;
    } else {
        return false;
    }
    if ((size_t)(json->end - json->next) < count) {
        return false;
    }
    for (unsigned index = 0; index < count; ++index) {
        unsigned continuation = *json->next++;
        if ((continuation & 0xc0) != 0x80) {
            return false;
        }
        *value = (*value << 6) | (continuation & 0x3f);
    }
    return *value >= minimum && *value <= 0x10ffff && (*value < 0xd800 || *value > 0xdfff);
}

static bool utf8_append(char **out, size_t *remaining, unsigned value)
{
    unsigned count = value < 0x80 ? 1 : value < 0x800 ? 2 : value < 0x10000 ? 3 : 4;
    if (*remaining <= count) {
        return false;
    }
    static const unsigned prefix[] = {0, 0, 0xc0, 0xe0, 0xf0};
    for (unsigned index = count - 1; index > 0; --index) {
        (*out)[index] = (char)(0x80 | (value & 0x3f));
        value >>= 6;
    }
    **out = (char)(prefix[count] | value);
    *out += count;
    *remaining -= count;
    return true;
}

static bool string(Json *json, char *out, size_t capacity)
{
    if (!take(json, '"')) {
        return false;
    }
    while (json->next < json->end) {
        unsigned value = *json->next++;
        if (value == '"') {
            *out = '\0';
            return true;
        }
        if (value == '\\') {
            if (json->next == json->end) {
                return false;
            }
            value = *json->next++;
            if (value == 'u') {
                if (!unicode_escape(json, &value)) {
                    return false;
                }
            } else {
                const char *escapes = "\"\\/bfnrt";
                const char *match = value ? strchr(escapes, (int)value) : NULL;
                if (!match) {
                    return false;
                }
                value = (unsigned char)"\"\\/\b\f\n\r\t"[match - escapes];
            }
        } else if (value < 0x20 || (value >= 0x80 && !utf8_decode(json, &value))) {
            return false;
        }
        if (!utf8_append(&out, &capacity, value)) {
            return false;
        }
    }
    return false;
}

static int lookup(const char *key, const char *const *names, size_t count)
{
    for (size_t index = 0; index < count; ++index) {
        if (strcmp(key, names[index]) == 0) {
            return (int)index;
        }
    }
    return -1;
}

typedef bool (*ReadField)(Json *json, int field, void *out);

static bool object(Json *json, const char *const *names, size_t count, ReadField read, void *out)
{
    if (!take(json, '{')) {
        return false;
    }
    if (take(json, '}')) {
        return true;
    }
    unsigned seen = 0;
    do {
        char key[32];
        if (!string(json, key, sizeof(key)) || !take(json, ':')) {
            return false;
        }
        int field = lookup(key, names, count);
        if (field < 0 || (seen & (1u << field)) || !read(json, field, out)) {
            return false;
        }
        seen |= 1u << field;
    } while (take(json, ','));
    return take(json, '}');
}

static bool clock_minutes(Json *json, unsigned *out)
{
    char clock[6];
    if (!string(json, clock, sizeof(clock)) || strlen(clock) != 5 || clock[2] != ':' ||
        !is_digit(clock[0]) || !is_digit(clock[1]) || !is_digit(clock[3]) || !is_digit(clock[4])) {
        return false;
    }
    unsigned hours = (clock[0] - '0') * 10 + (clock[1] - '0');
    unsigned minutes = (clock[3] - '0') * 10 + (clock[4] - '0');
    if (hours > 23 || minutes > 59) {
        return false;
    }
    *out = hours * 60 + minutes;
    return true;
}

static bool days(Json *json, unsigned *out)
{
    unsigned mask = 0;
    if (!take(json, '[')) {
        return false;
    }
    do {
        char name[4];
        if (!string(json, name, sizeof(name))) {
            return false;
        }
        int weekday = lookup(name, day_names, COUNT_OF(day_names));
        if (weekday < 0 || (mask & (1u << weekday))) {
            return false;
        }
        mask |= 1u << weekday;
    } while (take(json, ','));
    *out = mask;
    return take(json, ']');
}

static bool read_schedule(Json *json, int field, void *out)
{
    KaSchedule *schedule = out;
    switch (field) {
    case 0: return boolean(json, &schedule->enabled);
    case 1: return days(json, &schedule->days);
    case 2: return clock_minutes(json, &schedule->start_minute);
    case 3: return clock_minutes(json, &schedule->end_minute);
    }
    return false;
}

static bool processes(Json *json, KaPresence *presence)
{
    if (!take(json, '[')) {
        return false;
    }
    presence->process_count = 0;
    if (take(json, ']')) {
        return true;
    }
    do {
        if (presence->process_count == KA_MAX_PROCESSES) {
            return false;
        }
        char *name = presence->processes[presence->process_count];
        if (!string(json, name, KA_PROCESS_BYTES) || !*name || strpbrk(name, "\\/:*?\"<>|")) {
            return false;
        }
        for (const unsigned char *byte = (const unsigned char *)name; *byte; ++byte) {
            if (*byte < 0x20) {
                return false;
            }
        }
        ++presence->process_count;
    } while (take(json, ','));
    return take(json, ']');
}

static bool read_presence(Json *json, int field, void *out)
{
    KaPresence *presence = out;
    switch (field) {
    case 0: return boolean(json, &presence->enabled);
    case 1: return seconds(json, &presence->idle_threshold_sec);
    case 2: return seconds(json, &presence->interval_sec);
    case 3: return boolean(json, &presence->skip_fullscreen);
    case 4: return processes(json, presence);
    }
    return false;
}

static bool read_remote(Json *json, int field, void *out)
{
    KaRemoteKeepalive *remote = out;
    char method[16];
    switch (field) {
    case 0: return boolean(json, &remote->enabled);
    case 1: return seconds(json, &remote->idle_threshold_sec);
    case 2: return seconds(json, &remote->interval_sec);
    case 3:
        if (string(json, method, sizeof(method))) {
            int index = lookup(method, remote_methods, COUNT_OF(remote_methods));
            if (index >= 0) {
                remote->method = (KaRemoteMethod)index;
                return true;
            }
        }
    }
    return false;
}

static bool read_config(Json *json, int field, void *out)
{
    KaConfig *config = out;
    static const char *const schedule_names[] = {"enabled", "days", "start", "end"};
    static const char *const presence_names[] = {
        "enabled", "idle_threshold_sec", "interval_sec", "skip_fullscreen", "skip_processes",
    };
    static const char *const remote_names[] = {"enabled", "idle_threshold_sec", "interval_sec", "method"};
    char mode[16];
    switch (field) {
    case 0:
        return object(json, schedule_names, COUNT_OF(schedule_names), read_schedule, &config->schedule);
    case 1:
        return object(json, presence_names, COUNT_OF(presence_names), read_presence, &config->presence);
    case 2:
        return object(json, remote_names, COUNT_OF(remote_names), read_remote, &config->remote);
    case 3:
        if (string(json, mode, sizeof(mode))) {
            int index = lookup(mode, mode_names, COUNT_OF(mode_names));
            if (index >= 0) {
                config->default_mode = (KaDefaultMode)index;
                return true;
            }
        }
    }
    return false;
}

bool ka_config_parse(const char *text, size_t size, KaConfig *config)
{
    *config = ka_config_defaults();
    if (!text || size > KA_CONFIG_LIMIT) {
        return false;
    }
    const unsigned char *bytes = (const unsigned char *)text;
    Json json = {.next = bytes, .end = bytes + size};
    if (size >= 3 && memcmp(bytes, "\xef\xbb\xbf", 3) == 0) {
        json.next += 3;
    }
    KaConfig parsed = *config;
    static const char *const names[] = {"schedule", "presence_keepalive", "remote_keepalive", "default_mode"};
    if (!object(&json, names, COUNT_OF(names), read_config, &parsed) ||
        parsed.schedule.start_minute >= parsed.schedule.end_minute) {
        return false;
    }
    whitespace(&json);
    if (json.next != json.end) {
        return false;
    }
    *config = parsed;
    return true;
}

typedef struct {
    char *next;
    size_t space;
} Writer;

static void append(Writer *writer, const char *format, ...)
{
    if (!writer->space) {
        return;
    }
    va_list args;
    va_start(args, format);
    int length = vsnprintf(writer->next, writer->space, format, args);
    va_end(args);
    if (length < 0 || (size_t)length >= writer->space) {
        writer->space = 0;
        return;
    }
    writer->next += length;
    writer->space -= (size_t)length;
}

static const char *json_bool(bool value)
{
    return value ? "true" : "false";
}

size_t ka_config_write(const KaConfig *config, char *text, size_t capacity)
{
    Writer writer = {.next = text, .space = capacity};
    const KaSchedule *schedule = &config->schedule;
    const KaPresence *presence = &config->presence;
    const KaRemoteKeepalive *remote = &config->remote;
    append(&writer, "{\n  \"schedule\": {\n    \"enabled\": %s,\n    \"days\": [",
           json_bool(schedule->enabled));
    const char *separator = "";
    for (size_t index = 0; index < COUNT_OF(day_names); ++index) {
        if (schedule->days & (1u << index)) {
            append(&writer, "%s\"%s\"", separator, day_names[index]);
            separator = ", ";
        }
    }
    append(&writer, "],\n    \"start\": \"%02u:%02u\",\n    \"end\": \"%02u:%02u\"\n  },\n",
           schedule->start_minute / 60, schedule->start_minute % 60,
           schedule->end_minute / 60, schedule->end_minute % 60);
    append(&writer, "  \"presence_keepalive\": {\n    \"enabled\": %s,\n"
           "    \"idle_threshold_sec\": %u,\n    \"interval_sec\": %u,\n"
           "    \"skip_fullscreen\": %s,\n    \"skip_processes\": [",
           json_bool(presence->enabled), presence->idle_threshold_sec, presence->interval_sec,
           json_bool(presence->skip_fullscreen));
    for (size_t index = 0; index < presence->process_count; ++index) {
        append(&writer, "%s\n      \"%s\"", index ? "," : "", presence->processes[index]);
    }
    append(&writer, "%s]\n  },\n", presence->process_count ? "\n    " : "");
    append(&writer, "  \"remote_keepalive\": {\n    \"enabled\": %s,\n"
           "    \"idle_threshold_sec\": %u,\n    \"interval_sec\": %u,\n    \"method\": \"%s\"\n  },\n",
           json_bool(remote->enabled), remote->idle_threshold_sec, remote->interval_sec,
           remote_methods[remote->method]);
    append(&writer, "  \"default_mode\": \"%s\"\n}\n", mode_names[config->default_mode]);
    return writer.space ? (size_t)(writer.next - text) : 0;
}
