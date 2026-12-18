#ifndef KA_WIN_CONFIG_H
#define KA_WIN_CONFIG_H

#include "core.h"

#include <windows.h>

#define KA_PATH_CAPACITY 32768

typedef struct {
    WCHAR executable[KA_PATH_CAPACITY];
    WCHAR config[KA_PATH_CAPACITY];
    bool portable;
} KaPaths;

typedef enum {
    KA_LOAD_OK,
    KA_LOAD_MISSING,
    KA_LOAD_INVALID,
    KA_LOAD_ERROR
} KaLoadResult;

bool ka_paths_init(KaPaths *paths);
KaLoadResult ka_load_config(const KaPaths *paths, KaConfig *config);
bool ka_save_config(const KaPaths *paths, const KaConfig *config, bool replace);
bool ka_open_config(const KaPaths *paths, HWND owner);
bool ka_starts_with_windows(const KaPaths *paths);
bool ka_set_start_with_windows(const KaPaths *paths, bool enabled);

#endif
