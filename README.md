# Win KeepAwake

Win KeepAwake is a lightweight, portable system-tray utility for 64-bit Windows 10 (1703 or later) and Windows 11. While active, it asks Windows to keep the system and display awake. A Windows lock, an explicit sleep request, or workplace device policy can still apply.

## Technical highlights

- **Pure C11 + Win32 with zero external DLL dependencies:** Compiles to a single ~64 KB x86-64 Windows GUI executable linked only against built-in Windows system libraries (`kernel32`, `user32`, `shell32`, `advapi32`, `gdi32`, `ucrtbase`), with an embedded `asInvoker` and `PerMonitorV2` DPI manifest.
- **Native power API:** Uses `SetThreadExecutionState` directly to hold system and display wake state, cleanly releasing execution state on pause, timer expiry, or exit.
- **Zero-character-injection remote keep-alive:** Optional RDP/VNC keep-alive uses `SendInput` absolute virtual-desktop 1-pixel moves and bare Left Ctrl taps tagged via `dwExtraInfo` (`0x4B41574B`), keeping remote sessions active without sending stray characters into SSH or CLI terminals.
- **Reproducible Linux-to-Windows cross-compilation:** Cross-compiles the stripped Windows PE executable and SHA-256 checksum from Linux via Zig (`zig cc`) and `llvm-rc`.
- **Automated verification:** Runs native unit tests under AddressSanitizer, UndefinedBehaviorSanitizer, and `-Werror`, enforces a build-time source check allowing only a single `VK_LCONTROL` `INPUT_KEYBOARD` site, and verifies PE headers, imports, and embedded manifest/version resources with `llvm-readobj`.

## Copy and run

1. Build the executable (see [Build on Linux](#build-on-linux)), then copy `dist/win-keepawake.exe` to a folder on Windows where you plan to keep it.
2. Double-click the executable. Look for the amber dot near the clock or in the tray overflow. A slate icon with pause bars means the utility is paused.
3. Left-click the icon to pause or resume. Right-click for the full menu. Choose **Exit** from the menu to quit.

The executable is unsigned, so Windows SmartScreen may show an unrecognized-app warning. Verify the copy against `win-keepawake.exe.sha256` from the same build and follow your organization's software policy.

## Tray menu

- **Pause / Resume** toggles the current state. A paused 30-minute, 1-hour, 2-hour, or 4-hour timer resumes with its remaining duration.
- **30 minutes**, **1 hour**, **2 hours**, **4 hours**, and **Indefinite** start a new period immediately.
- **Until end of work hours** uses today's configured local end time. It is available during the configured window, including when automatic scheduling is off.
- **Work-hours schedule** follows the configured days and hours. A manual pause or activation takes precedence until the next schedule boundary or the timer's expiry, whichever comes first.
- **Keep Chat Active (Teams/Webex) [Mouse Nudge]** is off by default. When enabled, it sends two opposite small mouse moves after the idle threshold while KeepAwake is active. The presence behavior in Teams and Webex depends on their policies.
- **Keep RDP / VNC Sessions Awake** is off by default and saves your choice immediately. While KeepAwake is active, this option sends idle-time input that remote viewers can forward, including fullscreen and nested RDP sessions.
- **Start with Windows** registers the current executable location for your Windows account. If you move the executable, open it at the new location and re-enable the option there.
- **Open Config File** creates a default file if needed and opens it in Notepad. Save your edits and choose **Reload Config** to apply them. The startup mode takes effect at the next launch.

## Configuration

At launch, Win KeepAwake uses an existing `win-keepawake.json` beside the executable. Create that file before launch to keep your settings with the executable. Otherwise it uses `%APPDATA%\WinKeepAwake\config.json`.

```json
{
  "schedule": {
    "enabled": false,
    "days": ["mon", "tue", "wed", "thu", "fri"],
    "start": "08:00",
    "end": "17:30"
  },
  "presence_keepalive": {
    "enabled": false,
    "idle_threshold_sec": 240,
    "interval_sec": 60,
    "skip_fullscreen": true,
    "skip_processes": [
      "mstsc.exe",
      "mremoteng.exe",
      "putty.exe",
      "windowsterminal.exe",
      "wt.exe",
      "securecrt.exe",
      "mobaxterm.exe"
    ]
  },
  "remote_keepalive": {
    "enabled": false,
    "idle_threshold_sec": 50,
    "interval_sec": 50,
    "method": "auto"
  },
  "default_mode": "indefinite"
}
```

- Use local 24-hour times and a same-day window with `start` earlier than `end`. Weekday abbreviations are lowercase, from `mon` through `sun`.
- Both keep-alive options accept idle thresholds and minimum intervals from 1 to 4,294,967 whole seconds. The chat presence process list accepts up to 32 case-insensitive executable basenames, each at most 255 UTF-8 bytes. An empty list allows all processes.
- `default_mode` accepts `"indefinite"`, `"schedule"`, and `"paused"`. With scheduling enabled, the app follows it on launch unless the startup mode is `"paused"`, which holds until the next boundary. With scheduling off, `"schedule"` starts paused.
- Omitted fields take their defaults. Unknown fields, duplicate keys, and invalid values cause the app to use defaults. Fix the file and reload it to restore custom settings.

## Remote keep-alive methods

The only key this feature can send is a bare Left Ctrl tap, which produces zero characters in SSH, PuTTY, SecureCRT, and Cisco CLI, including terminals inside nested RDP. F15 and similar function keys can send stray characters or escape sequences. Shift can trigger Sticky Keys, and Alt can move focus to the menu bar.

- **`auto`** (the default) sends both inputs on every pulse, wherever the cursor rests: it moves the cursor exactly one pixel and back about 40 ms later, and taps Left Ctrl during those same 40 ms. The focused viewer receives keyboard activity, and the viewer under the pointer receives a real mouse move.
- **`mouse`** sends only the one-pixel move and return.
- **`lctrl`** sends only a Left Ctrl tap, releasing it after about 40 ms.
- **`both`** behaves the same as `auto`.

The move uses absolute virtual-desktop coordinates, so Windows pointer speed and acceleration cannot shrink it to nothing. It stays inside the cursor's monitor and any cursor clip, and if you move the mouse during the 40 ms the cursor is left where you put it. Every injected event carries `dwExtraInfo` `0x4B41574B` ("KAWK") so idle watchers such as screensavers can ignore it.

The default pulse requires 50 seconds of idle time and at least 50 seconds since the previous pulse completed. A held mouse button or modifier defers a pulse. Windows can restrict input injection into a viewer running at a higher integrity level.

## Build on Linux

Install a host C compiler with AddressSanitizer and UndefinedBehaviorSanitizer, Bash, `mise`, `llvm-rc`, `llvm-readobj`, Python 3, `file`, and `sha256sum`. The script uses Zig 0.15.2 through `mise`.

```sh
./scripts/build.sh
```

The build runs the single-key-injection source check and native unit tests, cross-compiles the x86-64 Windows GUI executable, checks its PE headers, imports, and resources, and writes the executable and its SHA-256 file to `dist/`. Run `./scripts/build.sh --test-only` for just the source check and Linux tests.

## License

Released under the [MIT License](LICENSE).
