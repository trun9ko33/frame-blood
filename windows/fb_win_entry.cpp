// Native Windows GUI entrypoint dispatcher for frame-blood-ui.exe and frame-blood-worker.exe.
// Linked with /SUBSYSTEM:WINDOWS /ENTRY:wWinMainCRTStartup:
//   - Headless / CI flags route directly into Blood's emitted `main(argc, argv, envp)`.
//   - Normal launch (e.g., double-click in Explorer) launches the native interactive Direct2D UI
//     or the live desktop wallpaper worker embedded behind Progman/WorkerW icons.

#include "fb_ui_shared.hpp"
#include <shellapi.h>

extern "C" int fb_win_call_blood_main(int argc, char **argv, char **envp);

static int call_blood_main(int argc, wchar_t **argv_w) {
    char **argv_u8 = (char **)calloc((size_t)(argc + 1), sizeof(char *));
    if (!argv_u8) return 1;
    for (int i = 0; i < argc; ++i) {
        int need = WideCharToMultiByte(CP_UTF8, 0, argv_w[i], -1, nullptr, 0, nullptr, nullptr);
        if (need <= 0) need = 1;
        argv_u8[i] = (char *)calloc((size_t)need, 1);
        if (argv_u8[i]) {
            WideCharToMultiByte(CP_UTF8, 0, argv_w[i], -1, argv_u8[i], need, nullptr, nullptr);
        }
    }
    char *envp_empty[1] = { nullptr };
    int rc = fb_win_call_blood_main(argc, argv_u8, envp_empty);
    for (int i = 0; i < argc; ++i) free(argv_u8[i]);
    free(argv_u8);
    return rc;
}

static bool has_flag(int argc, wchar_t **argv, const wchar_t *flag) {
    for (int i = 1; i < argc; ++i) {
        if (wcscmp(argv[i], flag) == 0) return true;
    }
    return false;
}

extern "C" int WINAPI wWinMain(HINSTANCE hinst, HINSTANCE, PWSTR, int) {
    int argc = 0;
    wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) {
        wchar_t fallback_arg0[2] = L"";
        wchar_t *fallback[1] = { fallback_arg0 };
#if defined(FB_ROLE_WORKER)
        return fb::fb_worker_run_live(hinst, 1, fallback);
#else
        return fb::fb_ui_run_interactive(hinst, 1, fallback);
#endif
    }

    int rc = 0;
#if defined(FB_ROLE_WORKER)
    if (has_flag(argc, argv, L"--help") ||
        has_flag(argc, argv, L"-h") ||
        has_flag(argc, argv, L"--version") ||
        has_flag(argc, argv, L"-V") ||
        has_flag(argc, argv, L"--headless-out")) {
        rc = call_blood_main(argc, argv);
    } else {
        rc = fb::fb_worker_run_live(hinst, argc, argv);
    }
#elif defined(FB_ROLE_UI)
    if (has_flag(argc, argv, L"--help") ||
        has_flag(argc, argv, L"-h") ||
        has_flag(argc, argv, L"--version") ||
        has_flag(argc, argv, L"-V") ||
        has_flag(argc, argv, L"--dump-layout") ||
        has_flag(argc, argv, L"--headless-ticks") ||
        has_flag(argc, argv, L"--close-to-tray")) {
        rc = call_blood_main(argc, argv);
    } else {
        rc = fb::fb_ui_run_interactive(hinst, argc, argv);
    }
#else
    rc = call_blood_main(argc, argv);
#endif

    LocalFree(argv);
    return rc;
}
