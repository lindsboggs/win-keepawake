#include "win_config.h"

#include <shellapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

#define COUNT_OF(array) (sizeof(array) / sizeof((array)[0]))

static const WCHAR run_key[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
static const WCHAR run_value[] = L"WinKeepAwake";
static const WCHAR portable_name[] = L"win-keepawake.json";
static const WCHAR appdata_folder[] = L"\\WinKeepAwake";
static const WCHAR appdata_name[] = L"\\config.json";

static bool missing_file(DWORD error)
{
    return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
}

bool ka_paths_init(KaPaths *paths)
{
    DWORD length = GetModuleFileNameW(NULL, paths->executable, COUNT_OF(paths->executable));
    if (!length || length >= COUNT_OF(paths->executable)) {
        return false;
    }
    const WCHAR *filename = wcsrchr(paths->executable, L'\\');
    if (!filename) {
        return false;
    }
    size_t directory_length = (size_t)(filename - paths->executable) + 1;
    if (directory_length + COUNT_OF(portable_name) > COUNT_OF(paths->config)) {
        return false;
    }
    wmemcpy(paths->config, paths->executable, directory_length);
    wcscpy(paths->config + directory_length, portable_name);
    DWORD attributes = GetFileAttributesW(paths->config);
    if (attributes == INVALID_FILE_ATTRIBUTES ? !missing_file(GetLastError()) :
                                                !(attributes & FILE_ATTRIBUTE_DIRECTORY)) {
        paths->portable = true;
        return true;
    }

    paths->portable = false;
    length = GetEnvironmentVariableW(L"APPDATA", paths->config, COUNT_OF(paths->config));
    if (!length || length >= COUNT_OF(paths->config)) {
        paths->config[0] = L'\0';
        return true;
    }
    if (paths->config[length - 1] == L'\\') {
        --length;
    }
    if (length + COUNT_OF(appdata_folder) + COUNT_OF(appdata_name) - 1 > COUNT_OF(paths->config)) {
        paths->config[0] = L'\0';
        return true;
    }
    wcscpy(paths->config + length, appdata_folder);
    wcscat(paths->config, appdata_name);
    return true;
}

KaLoadResult ka_load_config(const KaPaths *paths, KaConfig *config)
{
    *config = ka_config_defaults();
    if (!*paths->config) {
        return KA_LOAD_ERROR;
    }
    HANDLE file = CreateFileW(paths->config, GENERIC_READ,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        return missing_file(GetLastError()) ? KA_LOAD_MISSING : KA_LOAD_ERROR;
    }
    char *data = malloc(KA_CONFIG_LIMIT + 1u);
    DWORD size = 0;
    BOOL read = data && ReadFile(file, data, KA_CONFIG_LIMIT + 1u, &size, NULL);
    CloseHandle(file);
    KaLoadResult result = KA_LOAD_ERROR;
    if (read) {
        result = ka_config_parse(data, size, config) ? KA_LOAD_OK : KA_LOAD_INVALID;
    }
    free(data);
    return result;
}

static bool ensure_config_directory(const KaPaths *paths, WCHAR *scratch)
{
    if (paths->portable) {
        return true;
    }
    const WCHAR *separator = wcsrchr(paths->config, L'\\');
    size_t length = (size_t)(separator - paths->config);
    wmemcpy(scratch, paths->config, length);
    scratch[length] = L'\0';
    if (CreateDirectoryW(scratch, NULL)) {
        return true;
    }
    if (GetLastError() != ERROR_ALREADY_EXISTS) {
        return false;
    }
    DWORD attributes = GetFileAttributesW(scratch);
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY);
}

bool ka_save_config(const KaPaths *paths, const KaConfig *config, bool replace)
{
    if (!*paths->config) {
        return false;
    }
    char json[KA_MAX_PROCESSES * (KA_PROCESS_BYTES + 12) + 1024];
    size_t size = ka_config_write(config, json, sizeof(json));
    WCHAR temporary[KA_PATH_CAPACITY];
    if (!size || !ensure_config_directory(paths, temporary)) {
        return false;
    }
    int length = swprintf(temporary, COUNT_OF(temporary), L"%ls.%lu.%llu.tmp",
                          paths->config, (unsigned long)GetCurrentProcessId(),
                          (unsigned long long)GetTickCount64());
    if (length < 0 || (size_t)length >= COUNT_OF(temporary)) {
        return false;
    }
    HANDLE file = CreateFileW(temporary, GENERIC_WRITE, 0, NULL, CREATE_NEW,
                              FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }
    DWORD written = 0;
    bool saved = WriteFile(file, json, (DWORD)size, &written, NULL) &&
                 written == (DWORD)size && FlushFileBuffers(file);
    saved = CloseHandle(file) && saved;
    DWORD move_flags = MOVEFILE_WRITE_THROUGH | (replace ? MOVEFILE_REPLACE_EXISTING : 0);
    if (saved && MoveFileExW(temporary, paths->config, move_flags)) {
        return true;
    }
    DeleteFileW(temporary);
    return false;
}

static bool quote_path(WCHAR *quoted, size_t capacity, const WCHAR *path)
{
    int length = swprintf(quoted, capacity, L"\"%ls\"", path);
    return length >= 0 && (size_t)length < capacity;
}

bool ka_open_config(const KaPaths *paths, HWND owner)
{
    if (!*paths->config) {
        return false;
    }
    DWORD attributes = GetFileAttributesW(paths->config);
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        if (!missing_file(GetLastError())) {
            return false;
        }
        KaConfig defaults = ka_config_defaults();
        attributes = ka_save_config(paths, &defaults, false) ?
                     FILE_ATTRIBUTE_NORMAL : GetFileAttributesW(paths->config);
    }
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY)) {
        return false;
    }
    WCHAR quoted[KA_PATH_CAPACITY + 2];
    WCHAR notepad[KA_PATH_CAPACITY];
    static const WCHAR editor[] = L"\\notepad.exe";
    UINT length = GetSystemDirectoryW(notepad, COUNT_OF(notepad));
    if (!length || length + COUNT_OF(editor) > COUNT_OF(notepad) ||
        !quote_path(quoted, COUNT_OF(quoted), paths->config)) {
        return false;
    }
    wcscpy(notepad + length, editor);
    return (INT_PTR)ShellExecuteW(owner, L"open", notepad, quoted, NULL, SW_SHOWNORMAL) > 32;
}

bool ka_starts_with_windows(const KaPaths *paths)
{
    WCHAR expected[KA_PATH_CAPACITY + 2];
    WCHAR current[COUNT_OF(expected)];
    DWORD size = sizeof(current);
    return quote_path(expected, COUNT_OF(expected), paths->executable) &&
           RegGetValueW(HKEY_CURRENT_USER, run_key, run_value, RRF_RT_REG_SZ,
                        NULL, current, &size) == ERROR_SUCCESS &&
           CompareStringOrdinal(expected, -1, current, -1, TRUE) == CSTR_EQUAL;
}

bool ka_set_start_with_windows(const KaPaths *paths, bool enabled)
{
    HKEY key;
    LSTATUS status;
    if (!enabled) {
        status = RegOpenKeyExW(HKEY_CURRENT_USER, run_key, 0, KEY_SET_VALUE, &key);
        if (missing_file(status)) {
            return true;
        }
        if (status != ERROR_SUCCESS) {
            return false;
        }
        status = RegDeleteValueW(key, run_value);
        RegCloseKey(key);
        return status == ERROR_SUCCESS || status == ERROR_FILE_NOT_FOUND;
    }

    WCHAR quoted[KA_PATH_CAPACITY + 2];
    if (!quote_path(quoted, COUNT_OF(quoted), paths->executable)) {
        return false;
    }
    status = RegCreateKeyExW(HKEY_CURRENT_USER, run_key, 0, NULL, 0, KEY_SET_VALUE, NULL, &key, NULL);
    if (status != ERROR_SUCCESS) {
        return false;
    }
    DWORD size = (DWORD)((wcslen(quoted) + 1) * sizeof(*quoted));
    status = RegSetValueExW(key, run_value, 0, REG_SZ, (const BYTE *)quoted, size);
    RegCloseKey(key);
    return status == ERROR_SUCCESS;
}
