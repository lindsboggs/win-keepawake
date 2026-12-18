#include "win_presence.h"

#include <shellapi.h>
#include <wchar.h>

#define COUNT_OF(array) (sizeof(array) / sizeof((array)[0]))
#define REMOTE_PULSE_MS 40

static bool mouse_button_down(void)
{
    const int buttons[] = {VK_LBUTTON, VK_RBUTTON, VK_MBUTTON, VK_XBUTTON1, VK_XBUTTON2};
    for (size_t index = 0; index < COUNT_OF(buttons); ++index) {
        if (GetAsyncKeyState(buttons[index]) & 0x8000) {
            return true;
        }
    }
    return false;
}

static bool remote_input_held(void)
{
    if (mouse_button_down()) {
        return true;
    }
    const int modifiers[] = {
        VK_SHIFT, VK_LSHIFT, VK_RSHIFT, VK_CONTROL, VK_LCONTROL, VK_RCONTROL,
        VK_MENU, VK_LMENU, VK_RMENU, VK_LWIN, VK_RWIN,
    };
    for (size_t index = 0; index < COUNT_OF(modifiers); ++index) {
        if (GetAsyncKeyState(modifiers[index]) & 0x8000) {
            return true;
        }
    }
    return false;
}

static bool is_shell_desktop_window(HWND window)
{
    if (window == GetDesktopWindow() || window == GetShellWindow()) {
        return true;
    }
    WCHAR class_name[64];
    int len = GetClassNameW(window, class_name, COUNT_OF(class_name));
    if (len <= 0) {
        return false;
    }
    return CompareStringOrdinal(class_name, len, L"WorkerW", -1, TRUE) == CSTR_EQUAL ||
           CompareStringOrdinal(class_name, len, L"Progman", -1, TRUE) == CSTR_EQUAL;
}

static bool fullscreen(HWND window)
{
    QUERY_USER_NOTIFICATION_STATE state = QUNS_ACCEPTS_NOTIFICATIONS;
    if (SUCCEEDED(SHQueryUserNotificationState(&state)) &&
        (state == QUNS_BUSY || state == QUNS_RUNNING_D3D_FULL_SCREEN ||
         state == QUNS_PRESENTATION_MODE)) {
        return true;
    }
    if (is_shell_desktop_window(window) || IsZoomed(window)) {
        return false;
    }
    LONG style = GetWindowLongW(window, GWL_STYLE);
    if ((style & (WS_CAPTION | WS_THICKFRAME)) != 0) {
        return false;
    }
    RECT bounds;
    MONITORINFO monitor = {.cbSize = sizeof(monitor)};
    return GetWindowRect(window, &bounds) &&
           GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONULL), &monitor) &&
           bounds.left <= monitor.rcMonitor.left && bounds.top <= monitor.rcMonitor.top &&
           bounds.right >= monitor.rcMonitor.right && bounds.bottom >= monitor.rcMonitor.bottom;
}

static bool blocked_process(const KaPresence *config, HWND window)
{
    if (config->process_count == 0) {
        return false;
    }
    DWORD pid = 0;
    GetWindowThreadProcessId(window, &pid);
    if (!pid) {
        return true;
    }
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) {
        return true;
    }
    WCHAR path[32768];
    DWORD size = COUNT_OF(path);
    BOOL found = QueryFullProcessImageNameW(process, 0, path, &size);
    CloseHandle(process);
    if (!found) {
        return true;
    }
    const WCHAR *separator = wcsrchr(path, L'\\');
    const WCHAR *basename = separator ? separator + 1 : path;
    for (size_t index = 0; index < config->process_count; ++index) {
        WCHAR name[KA_PROCESS_BYTES];
        if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, config->processes[index],
                                -1, name, COUNT_OF(name)) &&
            CompareStringOrdinal(name, -1, basename, -1, TRUE) == CSTR_EQUAL) {
            return true;
        }
    }
    return false;
}

/* Absolute virtual-desktop moves land on an exact pixel; relative moves pass through pointer
   speed and acceleration, which can swallow a one-unit move entirely. Relative motion can also
   be amplified fourfold by Windows mouse settings, so a relative nudge needs a 4-pixel margin
   from the edge; an absolute move does not. */
static bool remote_move(POINT target, INPUT *event)
{
    int32_t left = GetSystemMetrics(SM_XVIRTUALSCREEN);
    int32_t top = GetSystemMetrics(SM_YVIRTUALSCREEN);
    int32_t width = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    int32_t height = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (width <= 0 || height <= 0) {
        return false;
    }
    *event = (INPUT){
        .type = INPUT_MOUSE,
        .mi = {.dx = ka_absolute_coordinate(target.x, left, width),
               .dy = ka_absolute_coordinate(target.y, top, height),
               .dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK |
                          MOUSEEVENTF_MOVE_NOCOALESCE,
               .dwExtraInfo = KA_INPUT_TAG},
    };
    return true;
}

/* A neighbouring pixel inside both the cursor clip and the cursor's monitor. */
static bool remote_nudge_target(POINT cursor, POINT *target)
{
    RECT clip;
    MONITORINFO monitor = {.cbSize = sizeof(monitor)};
    if (!GetClipCursor(&clip) ||
        !GetMonitorInfoW(MonitorFromPoint(cursor, MONITOR_DEFAULTTONULL), &monitor)) {
        return false;
    }
    const RECT *screen = &monitor.rcMonitor;
    *target = cursor;
    int dx = ka_remote_step(cursor.x, clip.left, clip.right, screen->left, screen->right);
    if (dx) {
        target->x += dx;
        return true;
    }
    int dy = ka_remote_step(cursor.y, clip.top, clip.bottom, screen->top, screen->bottom);
    target->y += dy;
    return dy != 0;
}

void ka_win_nudge(const KaPresence *config, bool awake, uint64_t *last_nudge_ms)
{
    if (!config->enabled || !awake) {
        return;
    }
    LASTINPUTINFO input = {.cbSize = sizeof(input)};
    if (!GetLastInputInfo(&input)) {
        return;
    }
    uint64_t now = GetTickCount64();
    KaPresenceSample sample = {
        .awake = awake,
        .now_tick = (uint32_t)now,
        .input_tick = input.dwTime,
        .since_last_nudge_ms = *last_nudge_ms ? now - *last_nudge_ms : UINT64_MAX,
        .mouse_button_down = mouse_button_down(),
    };
    if (!ka_should_nudge(config, sample)) {
        return;
    }
    HWND window = GetForegroundWindow();
    if (!window) {
        return;
    }
    sample.fullscreen = config->skip_fullscreen && fullscreen(window);
    sample.blocked_process = blocked_process(config, window);
    POINT cursor;
    POINT nudged;
    INPUT moves[2];
    if (!ka_should_nudge(config, sample) || !GetCursorPos(&cursor) ||
        !remote_nudge_target(cursor, &nudged) || !remote_move(nudged, &moves[0]) ||
        !remote_move(cursor, &moves[1]) || GetForegroundWindow() != window ||
        !GetLastInputInfo(&input) || input.dwTime != sample.input_tick || mouse_button_down()) {
        return;
    }

    if (SendInput(COUNT_OF(moves), moves, sizeof(*moves)) != 0) {
        *last_nudge_ms = now;
    }
}

static bool remote_pulse_in_flight(const KaWinRemotePulse *pulse)
{
    return pulse->has_mouse_restore || pulse->lctrl_scan != 0;
}

static INPUT remote_lctrl(WORD scan, DWORD flags)
{
    return (INPUT){.type = INPUT_KEYBOARD, .ki = {.wVk = VK_LCONTROL, .wScan = scan, .dwFlags = flags,
                                                     .dwExtraInfo = KA_INPUT_TAG}};
}

void ka_win_remote_finish(HWND window, KaWinRemotePulse *pulse)
{
    if (!remote_pulse_in_flight(pulse)) {
        return;
    }
    KillTimer(window, REMOTE_PULSE_TIMER);
    if (pulse->lctrl_scan) {
        INPUT release = remote_lctrl(pulse->lctrl_scan, KEYEVENTF_KEYUP);
        SendInput(1, &release, sizeof(release));
        pulse->lctrl_scan = 0;
    }
    if (pulse->has_mouse_restore) {
        /* Leave the cursor alone if the user moved it during the pulse. */
        POINT cursor;
        INPUT restore;
        if ((!GetCursorPos(&cursor) ||
             (cursor.x == pulse->nudged.x && cursor.y == pulse->nudged.y)) &&
            remote_move(pulse->restore, &restore)) {
            SendInput(1, &restore, sizeof(restore));
        }
        pulse->has_mouse_restore = false;
    }
    pulse->last_remote_ms = GetTickCount64();
}

bool ka_win_remote_tick(HWND window, const KaRemoteKeepalive *config, bool awake,
                        KaWinRemotePulse *pulse)
{
    if (remote_pulse_in_flight(pulse)) {
        return true;
    }
    LASTINPUTINFO input = {.cbSize = sizeof(input)};
    if (!config->enabled || !awake || !GetLastInputInfo(&input)) {
        return false;
    }
    uint64_t now = GetTickCount64();
    KaRemoteSample sample = {
        .awake = awake,
        .now_tick = (uint32_t)now,
        .input_tick = input.dwTime,
        .since_last_pulse_ms = pulse->last_remote_ms ? now - pulse->last_remote_ms : UINT64_MAX,
        .input_held = remote_input_held(),
    };
    KaRemotePulse plan = ka_remote_pulse_plan(config, sample);
    HWND foreground = GetForegroundWindow();
    INPUT events[2];
    UINT count = 0;
    bool mouse = false;
    POINT cursor;
    POINT nudged;
    WORD scan = 0;
    if ((plan == KA_REMOTE_PULSE_MOUSE || plan == KA_REMOTE_PULSE_BOTH) && GetCursorPos(&cursor) &&
        remote_nudge_target(cursor, &nudged) && remote_move(nudged, &events[count])) {
        mouse = true;
        ++count;
    }
    if (plan == KA_REMOTE_PULSE_LCTRL || plan == KA_REMOTE_PULSE_BOTH) {
        scan = (WORD)MapVirtualKeyW(VK_LCONTROL, MAPVK_VK_TO_VSC);
        if (!scan) {
            scan = 0x1d;
        }
        events[count++] = remote_lctrl(scan, 0);
    }
    /* Left Ctrl goes to whichever window has focus, so drop it if focus just changed. */
    if (!count || (scan && GetForegroundWindow() != foreground) || remote_input_held() ||
        !GetLastInputInfo(&input) || input.dwTime != sample.input_tick) {
        return false;
    }

    UINT sent = SendInput(count, events, sizeof(*events));
    if (!sent) {
        return false;
    }
    /* SendInput stops at the first blocked event; the mouse move, when present, comes first. */
    pulse->has_mouse_restore = mouse;
    if (mouse) {
        pulse->restore = cursor;
        pulse->nudged = nudged;
    }
    pulse->lctrl_scan = sent == count ? scan : 0;
    if (!SetTimer(window, REMOTE_PULSE_TIMER, REMOTE_PULSE_MS, NULL)) {
        ka_win_remote_finish(window, pulse);
    }
    return true;
}
