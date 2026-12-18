#include "win_config.h"
#include "win_icon.h"
#include "win_presence.h"

#include <shellapi.h>
#include <stdio.h>
#include <wchar.h>

#define COUNT_OF(array) (sizeof(array) / sizeof((array)[0]))
#define TRAY_CALLBACK (WM_APP + 1)
#define TRAY_ID 1
#define HEARTBEAT 1
#define MS_PER_MINUTE UINT64_C(60000)

_Static_assert(KA_ES_CONTINUOUS == ES_CONTINUOUS, "execution state constant");
_Static_assert(KA_ES_SYSTEM_REQUIRED == ES_SYSTEM_REQUIRED, "execution state constant");
_Static_assert(KA_ES_DISPLAY_REQUIRED == ES_DISPLAY_REQUIRED, "execution state constant");

enum {
    MENU_TOGGLE = 1,
    MENU_30_MINUTES,
    MENU_1_HOUR,
    MENU_2_HOURS,
    MENU_4_HOURS,
    MENU_WORK_END,
    MENU_INDEFINITE,
    MENU_SCHEDULE,
    MENU_PRESENCE,
    MENU_REMOTE,
    MENU_STARTUP,
    MENU_OPEN,
    MENU_RELOAD,
    MENU_EXIT,
};

static const WCHAR app_name[] = L"Win KeepAwake";
static const WCHAR window_class[] = L"WinKeepAwake_TrayWindow";
static const WCHAR mutex_name[] = L"Local\\WinKeepAwake_SingleInstance_Mutex";

static struct {
    KaPaths paths;
    KaConfig config;
    KaState state;
    KaExecution execution;
    HWND window;
    UINT taskbar_created;
    UINT second_launch;
    bool primary;
    bool quiesced;
    bool menu_open;
    bool icon_present;
    bool icon_v4;
    int icon_width;
    int icon_height;
    HICON active_icon;
    HICON paused_icon;
    HICON shown_icon;
    WCHAR shown_status[128];
    uint64_t last_nudge_ms;
    KaWinRemotePulse remote_pulse;
} app;

static KaTime sample_time(void)
{
    SYSTEMTIME local;
    GetLocalTime(&local);
    /* Convert the civil date without applying a UTC offset. */
    FILETIME day = {0};
    SystemTimeToFileTime(&local, &day);
    uint64_t civil_ticks = ((uint64_t)day.dwHighDateTime << 32) | day.dwLowDateTime;
    return (KaTime){
        .local_day = (int64_t)(civil_ticks / UINT64_C(864000000000)),
        .weekday = (local.wDayOfWeek + 6u) % 7u,
        .second_of_day = local.wHour * 3600u + local.wMinute * 60u + local.wSecond,
        .tick_ms = GetTickCount64(),
    };
}

static bool set_execution_state(void *context, uint32_t flags)
{
    (void)context;
    return SetThreadExecutionState((EXECUTION_STATE)flags) != 0;
}

static void countdown(uint64_t millis, WCHAR *text, size_t capacity)
{
    char ascii[32];
    ka_format_countdown(millis, ascii, COUNT_OF(ascii));
    MultiByteToWideChar(CP_UTF8, 0, ascii, -1, text, (int)capacity);
}

static void status_text(KaTime now, WCHAR *text, size_t capacity)
{
    WCHAR boundary[32] = L"";
    if (app.state.schedule.enabled) {
        int64_t seconds = ka_next_boundary(&app.state.schedule, now) - ka_local_seconds(now);
        countdown((uint64_t)seconds * 1000u, boundary, COUNT_OF(boundary));
    }
    switch (app.state.mode) {
    case KA_ACTIVE_INDEFINITE:
        swprintf(text, capacity, L"Active - Indefinite");
        break;
    case KA_ACTIVE_TIMED: {
        WCHAR remaining[32];
        countdown(ka_timer_remaining(&app.state, now), remaining, COUNT_OF(remaining));
        const WCHAR *mode = app.state.work_end ? L"Until work ends" : L"Timer";
        if (app.state.manual_override && !app.state.work_end) {
            swprintf(text, capacity, L"Active - %ls (%ls left, schedule in %ls)",
                     mode, remaining, boundary);
        } else {
            swprintf(text, capacity, L"Active - %ls (%ls left)", mode, remaining);
        }
        break;
    }
    case KA_ACTIVE_SCHEDULE:
        swprintf(text, capacity, L"Active - Work hours (ends in %ls)", boundary);
        break;
    case KA_ACTIVE_MANUAL:
        swprintf(text, capacity, L"Active - Manual override (schedule in %ls)", boundary);
        break;
    case KA_PAUSED_MANUAL:
        if (app.state.manual_override) {
            swprintf(text, capacity, L"Paused - Manual (schedule in %ls)", boundary);
        } else {
            swprintf(text, capacity, L"Paused - Manual");
        }
        break;
    case KA_PAUSED_OUTSIDE:
        swprintf(text, capacity, L"Paused - Outside work hours (starts in %ls)", boundary);
        break;
    case KA_PAUSED_EXPIRED:
        swprintf(text, capacity, L"Paused - Timer expired");
        break;
    }
}

static HICON tray_icon(void)
{
    HWND taskbar = FindWindowW(L"Shell_TrayWnd", NULL);
    UINT dpi = GetDpiForWindow(taskbar ? taskbar : app.window);
    int width = dpi ? GetSystemMetricsForDpi(SM_CXSMICON, dpi) : GetSystemMetrics(SM_CXSMICON);
    int height = dpi ? GetSystemMetricsForDpi(SM_CYSMICON, dpi) : GetSystemMetrics(SM_CYSMICON);
    if (width > 0 && height > 0 && (width != app.icon_width || height != app.icon_height)) {
        HICON active = ka_make_icon(width, height, TRUE);
        HICON paused = ka_make_icon(width, height, FALSE);
        if (active && paused) {
            if (app.active_icon) {
                DestroyIcon(app.active_icon);
                DestroyIcon(app.paused_icon);
            }
            app.active_icon = active;
            app.paused_icon = paused;
            app.icon_width = width;
            app.icon_height = height;
        } else {
            if (active) {
                DestroyIcon(active);
            }
            if (paused) {
                DestroyIcon(paused);
            }
        }
    }
    return ka_state_active(&app.state) ? app.active_icon : app.paused_icon;
}

static NOTIFYICONDATAW icon_data(void)
{
    return (NOTIFYICONDATAW){.cbSize = sizeof(NOTIFYICONDATAW), .hWnd = app.window, .uID = TRAY_ID};
}

static void update_tray(KaTime now)
{
    NOTIFYICONDATAW data = icon_data();
    data.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    data.uCallbackMessage = TRAY_CALLBACK;
    data.hIcon = tray_icon();
    if (!data.hIcon) {
        return;
    }
    status_text(now, data.szTip, COUNT_OF(data.szTip));
    if (app.icon_present &&
        app.shown_icon == data.hIcon && wcscmp(app.shown_status, data.szTip) == 0) {
        return;
    }

    if (!app.icon_present) {
        app.icon_present = Shell_NotifyIconW(NIM_ADD, &data) || Shell_NotifyIconW(NIM_MODIFY, &data);
        if (app.icon_present) {
            data.uVersion = NOTIFYICON_VERSION_4;
            app.icon_v4 = Shell_NotifyIconW(NIM_SETVERSION, &data) != FALSE;
        }
    } else {
        app.icon_present = Shell_NotifyIconW(NIM_MODIFY, &data) != FALSE;
    }
    if (app.icon_present) {
        app.shown_icon = data.hIcon;
        wcscpy(app.shown_status, data.szTip);
    }
}

static void notify(const WCHAR *text)
{
    if (app.icon_present) {
        NOTIFYICONDATAW data = icon_data();
        data.uFlags = NIF_INFO;
        data.dwInfoFlags = NIIF_INFO;
        wcscpy(data.szInfoTitle, app_name);
        swprintf(data.szInfo, COUNT_OF(data.szInfo), L"%ls", text);
        Shell_NotifyIconW(NIM_MODIFY, &data);
    }
}

static void refresh(KaTime now, bool resumed)
{
    bool timer_expired = ka_state_tick(&app.state, now);
    bool active = ka_state_active(&app.state);
    if (!active) {
        ka_win_remote_finish(app.window, &app.remote_pulse);
    }
    ka_execution_update(&app.execution, active, timer_expired, resumed);
    update_tray(now);
}

static void quiesce(void)
{
    if (app.quiesced) {
        return;
    }
    app.quiesced = true;
    ka_win_remote_finish(app.window, &app.remote_pulse);
    ka_execution_release(&app.execution);
    NOTIFYICONDATAW data = icon_data();
    Shell_NotifyIconW(NIM_DELETE, &data);
    app.icon_present = false;
    if (app.menu_open) {
        EndMenu();
    }
}

static void apply_config(KaConfig config)
{
    ka_win_remote_finish(app.window, &app.remote_pulse);
    KaTime now = sample_time();
    refresh(now, false);
    app.config = config;
    ka_state_set_schedule(&app.state, app.config.schedule, now);
    refresh(now, false);
}

static void save_toggle(UINT item)
{
    KaConfig config;
    KaLoadResult result = ka_load_config(&app.paths, &config);
    if (result == KA_LOAD_INVALID || result == KA_LOAD_ERROR) {
        notify(L"Couldn't read the config. Open it to check the file and try again.");
        return;
    }
    switch (item) {
    case MENU_SCHEDULE:
        config.schedule.enabled = !app.config.schedule.enabled;
        break;
    case MENU_PRESENCE:
        config.presence.enabled = !app.config.presence.enabled;
        break;
    case MENU_REMOTE:
        config.remote.enabled = !app.config.remote.enabled;
        break;
    default:
        return;
    }
    if (!ka_save_config(&app.paths, &config, true)) {
        notify(L"Couldn't save the config. Check that the file location is writable.");
        return;
    }
    apply_config(config);
}

static void reload_config(void)
{
    KaConfig config;
    KaLoadResult result = ka_load_config(&app.paths, &config);
    apply_config(config);
    if (result == KA_LOAD_INVALID) {
        notify(L"The config is invalid. Default settings are in use.");
    } else if (result == KA_LOAD_ERROR) {
        notify(L"Couldn't read the config. Default settings are in use.");
    }
}

static void command(UINT item)
{
    if (!item || app.quiesced) {
        return;
    }
    KaTime now = sample_time();
    refresh(now, false);
    switch (item) {
    case MENU_TOGGLE:
        ka_state_toggle(&app.state, now);
        break;
    case MENU_30_MINUTES:
        ka_state_timed(&app.state, now, 30u * MS_PER_MINUTE);
        break;
    case MENU_1_HOUR:
        ka_state_timed(&app.state, now, 60u * MS_PER_MINUTE);
        break;
    case MENU_2_HOURS:
        ka_state_timed(&app.state, now, 120u * MS_PER_MINUTE);
        break;
    case MENU_4_HOURS:
        ka_state_timed(&app.state, now, 240u * MS_PER_MINUTE);
        break;
    case MENU_WORK_END:
        ka_state_until_work_end(&app.state, now);
        break;
    case MENU_INDEFINITE:
        ka_state_indefinite(&app.state);
        break;
    case MENU_SCHEDULE:
    case MENU_PRESENCE:
    case MENU_REMOTE:
        save_toggle(item);
        return;
    case MENU_STARTUP:
        if (!ka_set_start_with_windows(&app.paths, !ka_starts_with_windows(&app.paths))) {
            notify(L"Couldn't change the Windows startup setting.");
        }
        return;
    case MENU_OPEN:
        if (!ka_open_config(&app.paths, app.window)) {
            notify(L"Couldn't open the config file.");
        }
        return;
    case MENU_RELOAD:
        reload_config();
        return;
    case MENU_EXIT:
        DestroyWindow(app.window);
        return;
    }
    refresh(now, false);
}

static void schedule_label(WCHAR *text, size_t capacity)
{
    static const WCHAR *const weekdays[] = {L"Mon", L"Tue", L"Wed", L"Thu", L"Fri", L"Sat", L"Sun"};
    WCHAR days[40] = L"";
    const KaSchedule *schedule = &app.config.schedule;
    for (size_t day = 0; day < COUNT_OF(weekdays); ++day) {
        if (!(schedule->days & (1u << day))) {
            continue;
        }
        if (*days) {
            wcscat(days, L", ");
        }
        wcscat(days, weekdays[day]);
        size_t end = day;
        while (end + 1 < COUNT_OF(weekdays) && (schedule->days & (1u << (end + 1)))) {
            ++end;
        }
        if (end > day) {
            wcscat(days, L"-");
            wcscat(days, weekdays[end]);
            day = end;
        }
    }
    swprintf(text, capacity, L"Work-hours schedule (%ls %02u:%02u-%02u:%02u)", days,
             schedule->start_minute / 60u, schedule->start_minute % 60u,
             schedule->end_minute / 60u, schedule->end_minute % 60u);
}

static UINT checked(bool value)
{
    return value ? MF_CHECKED : MF_UNCHECKED;
}

static void show_menu(void)
{
    if (app.menu_open || app.quiesced) {
        return;
    }
    HMENU menu = CreatePopupMenu();
    if (!menu) {
        return;
    }
    KaTime now = sample_time();
    refresh(now, false);
    WCHAR status[128], label[128];
    status_text(now, status, COUNT_OF(status));
    schedule_label(label, COUNT_OF(label));
    int64_t work_end;
    bool available = ka_work_end(&app.state.schedule, now, &work_end);

    AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, status);
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(menu, MF_STRING, MENU_TOGGLE, ka_state_active(&app.state) ? L"Pause" : L"Resume");
    AppendMenuW(menu, MF_STRING, MENU_30_MINUTES, L"30 minutes");
    AppendMenuW(menu, MF_STRING, MENU_1_HOUR, L"1 hour");
    AppendMenuW(menu, MF_STRING, MENU_2_HOURS, L"2 hours");
    AppendMenuW(menu, MF_STRING, MENU_4_HOURS, L"4 hours");
    AppendMenuW(menu, MF_STRING | (available ? 0 : MF_GRAYED), MENU_WORK_END,
                available ? L"Until end of work hours" : L"Until end of work hours (outside work hours)");
    AppendMenuW(menu, MF_STRING, MENU_INDEFINITE, L"Indefinite");
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(menu, MF_STRING | checked(app.config.schedule.enabled), MENU_SCHEDULE, label);
    AppendMenuW(menu, MF_STRING | checked(app.config.presence.enabled), MENU_PRESENCE,
                L"Keep Chat Active (Teams/Webex) [Mouse Nudge]");
    AppendMenuW(menu, MF_STRING | checked(app.config.remote.enabled), MENU_REMOTE,
                L"Keep RDP / VNC Sessions Awake");
    AppendMenuW(menu, MF_STRING | checked(ka_starts_with_windows(&app.paths)), MENU_STARTUP,
                L"Start with Windows");
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(menu, MF_STRING, MENU_OPEN, L"Open Config File");
    AppendMenuW(menu, MF_STRING, MENU_RELOAD, L"Reload Config");
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(menu, MF_STRING, MENU_EXIT, L"Exit");

    POINT position = {0};
    NOTIFYICONIDENTIFIER icon = {.cbSize = sizeof(icon), .hWnd = app.window, .uID = TRAY_ID};
    RECT bounds;
    if (SUCCEEDED(Shell_NotifyIconGetRect(&icon, &bounds))) {
        position.x = bounds.left;
        position.y = bounds.top;
    } else {
        GetCursorPos(&position);
    }
    app.menu_open = true;
    ka_win_remote_finish(app.window, &app.remote_pulse);
    SetForegroundWindow(app.window);
    UINT item = (UINT)TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON,
                                      position.x, position.y, app.window, NULL);
    PostMessageW(app.window, WM_NULL, 0, 0);
    app.menu_open = false;
    DestroyMenu(menu);
    if (app.icon_present) {
        NOTIFYICONDATAW data = icon_data();
        Shell_NotifyIconW(NIM_SETFOCUS, &data);
    }
    command(item);
}

static LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
    if (!app.primary) {
        return DefWindowProcW(window, message, wparam, lparam);
    }
    if (message == app.taskbar_created && app.taskbar_created) {
        app.icon_present = false;
        if (!app.quiesced) {
            refresh(sample_time(), false);
        }
        return 0;
    }
    if (message == app.second_launch && app.second_launch) {
        if (!app.quiesced) {
            KaTime now = sample_time();
            refresh(now, false);
            WCHAR status[128];
            status_text(now, status, COUNT_OF(status));
            notify(status);
        }
        return 0;
    }

    switch (message) {
    case TRAY_CALLBACK:
        if (!app.quiesced) {
            UINT event = app.icon_v4 ? LOWORD(lparam) : (UINT)lparam;
            if (event == WM_LBUTTONUP || event == NIN_KEYSELECT) {
                command(MENU_TOGGLE);
            } else if ((app.icon_v4 && event == WM_CONTEXTMENU) ||
                       (!app.icon_v4 && event == WM_RBUTTONUP)) {
                show_menu();
            }
        }
        return 0;
    case WM_TIMER:
        if (wparam == REMOTE_PULSE_TIMER) {
            ka_win_remote_finish(window, &app.remote_pulse);
        } else if (wparam == HEARTBEAT && !app.quiesced) {
            refresh(sample_time(), false);
            if (!app.menu_open &&
                !ka_win_remote_tick(window, &app.config.remote, ka_state_active(&app.state),
                                    &app.remote_pulse)) {
                ka_win_nudge(&app.config.presence, app.execution.known && app.execution.active,
                             &app.last_nudge_ms);
            }
        }
        return 0;
    case WM_TIMECHANGE:
    case WM_DPICHANGED:
    case WM_DISPLAYCHANGE:
        if (!app.quiesced) {
            refresh(sample_time(), false);
        }
        return 0;
    case WM_POWERBROADCAST:
        if (!app.quiesced &&
            (wparam == PBT_APMRESUMEAUTOMATIC || wparam == PBT_APMRESUMESUSPEND)) {
            refresh(sample_time(), true);
        }
        return TRUE;
    case WM_QUERYENDSESSION:
        quiesce();
        return TRUE;
    case WM_ENDSESSION:
        if (wparam) {
            quiesce();
        } else if (app.quiesced) {
            app.quiesced = false;
            refresh(sample_time(), false);
        }
        return 0;
    case WM_CLOSE:
        DestroyWindow(window);
        return 0;
    case WM_DESTROY:
        quiesce();
        KillTimer(window, HEARTBEAT);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE previous, PWSTR command_line, int show)
{
    (void)previous;
    (void)command_line;
    (void)show;
    app.taskbar_created = RegisterWindowMessageW(L"TaskbarCreated");
    app.second_launch = RegisterWindowMessageW(L"WinKeepAwake_SecondLaunch");
    WNDCLASSW window = {.lpfnWndProc = window_proc, .hInstance = instance, .lpszClassName = window_class};
    if (!RegisterClassW(&window)) {
        return 1;
    }

    /* Each contender has a top-level window before advertising the mutex. */
    app.window = CreateWindowExW(WS_EX_TOOLWINDOW, window_class, app_name, WS_POPUP,
                                 0, 0, 0, 0, NULL, NULL, instance, NULL);
    if (!app.window) {
        return 1;
    }
    HANDLE mutex = CreateMutexW(NULL, FALSE, mutex_name);
    DWORD mutex_status = GetLastError();
    if (!mutex) {
        DestroyWindow(app.window);
        return 1;
    }
    if (mutex_status == ERROR_ALREADY_EXISTS) {
        if (app.second_launch) {
            SendNotifyMessageW(HWND_BROADCAST, app.second_launch, 0, 0);
        }
        DestroyWindow(app.window);
        CloseHandle(mutex);
        return 0;
    }

    if (!ka_paths_init(&app.paths)) {
        DestroyWindow(app.window);
        CloseHandle(mutex);
        return 1;
    }
    ka_load_config(&app.paths, &app.config);
    KaTime now = sample_time();
    ka_state_init(&app.state, &app.config, now);
    app.execution.set = set_execution_state;
    app.primary = true;
    refresh(now, false);

    int result = 1;
    if (SetTimer(app.window, HEARTBEAT, 1000, NULL)) {
        MSG message;
        int status;
        while ((status = GetMessageW(&message, NULL, 0, 0)) > 0) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        if (status == 0) {
            result = (int)message.wParam;
        }
    }
    if (IsWindow(app.window)) {
        DestroyWindow(app.window);
    }
    if (app.active_icon) {
        DestroyIcon(app.active_icon);
        DestroyIcon(app.paused_icon);
    }
    CloseHandle(mutex);
    return result;
}
