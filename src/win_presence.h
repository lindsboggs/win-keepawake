#ifndef KA_WIN_PRESENCE_H
#define KA_WIN_PRESENCE_H

#include "core.h"

#include <windows.h>

#define REMOTE_PULSE_TIMER 2
/* dwExtraInfo on every injected event ("KAWK"), so idle watchers such as screensavers can skip it. */
#define KA_INPUT_TAG ((ULONG_PTR)0x4B41574Bu)

typedef struct {
    uint64_t last_remote_ms;
    bool has_mouse_restore; /* True while the cursor sits one pixel off restore at nudged. */
    POINT restore;
    POINT nudged;
    WORD lctrl_scan; /* Nonzero while Left Ctrl is down. */
} KaWinRemotePulse;

void ka_win_nudge(const KaPresence *config, bool awake, uint64_t *last_nudge_ms);
bool ka_win_remote_tick(HWND window, const KaRemoteKeepalive *config, bool awake,
                        KaWinRemotePulse *pulse);
void ka_win_remote_finish(HWND window, KaWinRemotePulse *pulse);

#endif
