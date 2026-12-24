// frame-blood v0.2.0 native Windows interactive Manager UI.
// Zero WebView2 / zero Chromium — pure Direct2D + DirectWrite + WIC + Win32 + WinHTTP.
// Matches frame-rust's 3-pane modern dark workflow (Sidebar, Search/Filter Grid, Right Inspector,
// Discover, Now Playing, Displays, Settings, Try 60s, Tray + Close-to-Tray, Ctrl+Alt+P/M/N).

#include "fb_ui_shared.hpp"
#include "desktop_win.h"
#include "winhttp_win.h"

#include <d2d1.h>
#include <dwrite.h>
#include <wincodec.h>
#include <dwmapi.h>
#include <commdlg.h>
#include <shellapi.h>
#include <shlobj.h>

namespace {

template <typename T>
inline void safe_release(T *&p) {
    if (p) { p->Release(); p = nullptr; }
}

// Dynamic dark theme colors (updated from selected wallpaper accent).
struct Theme {
    D2D1_COLOR_F bg        = D2D1::ColorF(0x0b0e14);
    D2D1_COLOR_F sidebar   = D2D1::ColorF(0x111621);
    D2D1_COLOR_F panel     = D2D1::ColorF(0x121826);
    D2D1_COLOR_F card      = D2D1::ColorF(0x182032);
    D2D1_COLOR_F card_hov  = D2D1::ColorF(0x202a42);
    D2D1_COLOR_F border    = D2D1::ColorF(0x27324b);
    D2D1_COLOR_F text      = D2D1::ColorF(0xf1f5f9);
    D2D1_COLOR_F muted     = D2D1::ColorF(0x94a3b8);
    D2D1_COLOR_F accent    = D2D1::ColorF(0x5b8cff);
    D2D1_COLOR_F accent_dk = D2D1::ColorF(0x3a64cc);
    D2D1_COLOR_F danger    = D2D1::ColorF(0xef4444);
    D2D1_COLOR_F ok        = D2D1::ColorF(0x22c55e);
};

enum class Screen : int {
    Library = 0,
    Discover = 1,
    NowPlaying = 2,
    Displays = 3,
    Settings = 4
};

enum HitKind : int {
    HIT_NONE = 0,
    HIT_NAV_BASE = 100,       // +0..4
    HIT_ADD_FILE = 120,
    HIT_ADD_FOLDER,
    HIT_RESCAN_STEAM,
    HIT_MINI_PAUSE,
    HIT_MINI_STOP,
    HIT_SEARCH_BOX,
    HIT_FILTER_BASE = 140,    // +0..5
    HIT_SORT_BTN = 160,
    HIT_LANG_BTN,
    HIT_CARD_BASE = 1000,     // +visible index
    HIT_INSP_APPLY = 200,
    HIT_INSP_TRY60,
    HIT_INSP_STOP,
    HIT_INSP_MUTE,
    HIT_INSP_FLIP_H,
    HIT_INSP_FLIP_V,
    HIT_INSP_RESET,
    HIT_INSP_OPEN_FOLDER,
    HIT_INSP_REMOVE,
    HIT_INSP_ALIGN_BASE = 220, // +0..3
    HIT_SLIDER_BASE = 240,     // +0..6
    HIT_DISC_PROV_BASE = 260,  // +0..2
    HIT_DISC_SEARCH_BOX = 270,
    HIT_DISC_SEARCH_BTN,
    HIT_DISC_DL_BASE = 2000,   // +discover item index
    HIT_NP_PAUSE = 300,
    HIT_NP_MUTE,
    HIT_NP_NEXT,
    HIT_NP_STOP,
    HIT_DISP_MODE_BASE = 320,  // +0..2
    HIT_DISP_MON_BASE = 330,   // +monitor index
    HIT_DISP_APPLY = 350,
    HIT_SET_PAUSE_FS = 400,
    HIT_SET_PAUSE_MAX,
    HIT_SET_PAUSE_BAT,
    HIT_SET_AUTOSTART,
    HIT_SET_STATIC_SYNC,
    HIT_SET_HIDE_ICONS,
    HIT_SET_FPS,
    HIT_SET_LANG,
    HIT_SET_OPEN_DATA,
    HIT_KEEP_TRIAL,
    HIT_CANCEL_TRIAL,
    HIT_SCROLLBAR = 490
};

struct HitRect {
    D2D1_RECT_F rc;
    int id;
};

struct LibItem {
    wchar_t       title[160] = {};
    wchar_t       path[MAX_PATH * 2] = {};
    wchar_t       thumb_path[MAX_PATH * 2] = {};
    wchar_t       source[32] = {}; // L"Local", L"Workshop", L"Discover"
    fb::MediaType type = fb::MediaType::Image;
    uint64_t      size_bytes = 0;
    uint64_t      mtime = 0;
    ID2D1Bitmap  *bmp = nullptr;
    D2D1_COLOR_F  accent = D2D1::ColorF(0x5b8cff);
    bool          thumb_tried = false;
    bool          has_accent = false;
};

struct DiscItem {
    wchar_t       id[64] = {};
    wchar_t       title[160] = {};
    wchar_t       url[512] = {};
    wchar_t       meta[96] = {};
    int           provider = 0; // 0=Wallhaven, 1=NASA, 2=Wikimedia
};

struct MonInfo {
    RECT    rc = {};
    wchar_t name[64] = {};
    bool    primary = false;
};

struct ActiveWorker {
    DWORD pid = 0;
    HWND  hwnd = nullptr;
    HANDLE proc = nullptr;
    wchar_t path[MAX_PATH * 2] = {};
};

struct StrSet {
    const wchar_t *nav_lib, *nav_disc, *nav_np, *nav_disp, *nav_set;
    const wchar_t *add_file, *add_folder, *rescan;
    const wchar_t *search_hint, *apply, *try60, *stop, *pause, *resume;
    const wchar_t *mute, *reset, *open_dir, *remove_btn, *keep;
    const wchar_t *all, *scene, *video, *image, *live2d, *web;
    const wchar_t *empty_title, *empty_sub;
    const wchar_t *br, *ct, *sat, *hue, *gam, *spd, *vol;
};

const StrSet &strings(int lang) {
    static const StrSet kS[6] = {
        // EN
        { L"Library", L"Discover", L"Now Playing", L"Displays", L"Settings",
          L"+ Add File", L"+ Add Folder", L"Rescan Steam",
          L"Search wallpapers or Workshop ID...", L"Apply", L"Try 60s", L"Stop", L"Pause", L"Resume",
          L"Mute", L"Reset", L"Open Folder", L"Remove", L"Keep",
          L"All", L"Scene", L"Video", L"Image", L"Live2D", L"Web",
          L"No wallpapers in library yet", L"Click + Add File / + Add Folder, drag & drop files here, or use Discover.",
          L"Brightness", L"Contrast", L"Saturation", L"Hue", L"Gamma", L"Speed", L"Volume" },
        // VI
        { L"Thư viện", L"Khám phá", L"Đang phát", L"Màn hình", L"Cài đặt",
          L"+ Thêm tệp", L"+ Thư mục", L"Quét Steam",
          L"Tìm hình nền hoặc Workshop ID...", L"Áp dụng", L"Thử 60s", L"Dừng", L"Tạm dừng", L"Tiếp tục",
          L"Tắt tiếng", L"Đặt lại", L"Mở thư mục", L"Xóa", L"Giữ lại",
          L"Tất cả", L"Scene", L"Video", L"Ảnh", L"Live2D", L"Web",
          L"Chưa có hình nền nào trong thư viện", L"Nhấn + Thêm tệp / + Thư mục, kéo thả tệp vào đây, hoặc mở tab Khám phá.",
          L"Độ sáng", L"Tương phản", L"Bão hòa", L"Sắc độ", L"Gamma", L"Tốc độ", L"Âm lượng" },
        // TR
        { L"Kitaplık", L"Keşfet", L"Çalıyor", L"Ekranlar", L"Ayarlar",
          L"+ Dosya", L"+ Klasör", L"Steam Tara",
          L"Duvar kağıdı veya Workshop ID ara...", L"Uygula", L"60sn Dene", L"Durdur", L"Duraklat", L"Sürdür",
          L"Sessiz", L"Sıfırla", L"Klasörü Aç", L"Kaldır", L"Kalsın",
          L"Tümü", L"Sahne", L"Video", L"Resim", L"Live2D", L"Web",
          L"Kitaplık boş", L"Dosya/klasör ekleyin, sürükleyip bırakın veya Keşfet'e gidin.",
          L"Parlaklık", L"Kontrast", L"Doygunluk", L"Ton", L"Gama", L"Hız", L"Ses" },
        // ES
        { L"Biblioteca", L"Descubrir", L"Reproduciendo", L"Pantallas", L"Ajustes",
          L"+ Archivo", L"+ Carpeta", L"Escanear Steam",
          L"Buscar fondos o ID de Workshop...", L"Aplicar", L"Probar 60s", L"Detener", L"Pausar", L"Reanudar",
          L"Silenciar", L"Restablecer", L"Abrir carpeta", L"Quitar", L"Mantener",
          L"Todos", L"Escena", L"Vídeo", L"Imagen", L"Live2D", L"Web",
          L"No hay fondos todavía", L"Añade archivos o carpetas, arrastra y suelta, o explora en Descubrir.",
          L"Brillo", L"Contraste", L"Saturación", L"Matiz", L"Gamma", L"Velocidad", L"Volumen" },
        // AR
        { L"المكتبة", L"استكشاف", L"قيد التشغيل", L"الشاشات", L"الإعدادات",
          L"+ ملف", L"+ مجلد", L"فحص Steam",
          L"ابحث عن خلفية أو معرف...", L"تطبيق", L"تجربة 60ث", L"إيقاف", L"إيقاف مؤقت", L"استئناف",
          L"كتم", L"إعادة", L"فتح المجلد", L"إزالة", L"احتفاظ",
          L"الكل", L"مشهد", L"فيديو", L"صورة", L"Live2D", L"ويب",
          L"لا توجد خلفيات بعد", L"أضف ملفات أو مجلدات أو اسحب وأفلت هنا.",
          L"السطوع", L"التباين", L"التشبع", L"الصبغة", L"جاما", L"السرعة", L"الصوت" },
        // ZH
        { L"壁纸库", L"发现", L"正在播放", L"显示器", L"设置",
          L"+ 添加文件", L"+ 添加文件夹", L"扫描 Steam",
          L"搜索壁纸或工坊 ID...", L"应用", L"试用 60 秒", L"停止", L"暂停", L"继续",
          L"静音", L"重置", L"打开目录", L"移除", L"保留",
          L"全部", L"场景", L"视频", L"图片", L"Live2D", L"网页",
          L"壁纸库为空", L"点击添加文件/文件夹、拖放文件至此，或前往发现页面。",
          L"亮度", L"对比度", L"饱和度", L"色相", L"伽马", L"速度", L"音量" },
    };
    return kS[(lang >= 0 && lang < 6) ? lang : 0];
}

const wchar_t *lang_badge(int lang) {
    static const wchar_t *kB[6] = { L"EN", L"VI", L"TR", L"ES", L"AR", L"ZH" };
    return kB[(lang >= 0 && lang < 6) ? lang : 0];
}

struct UiApp {
    HINSTANCE               hinst = nullptr;
    HWND                    hwnd = nullptr;
    bool                    quit_requested = false;
    bool                    window_hidden = false;
    bool                    gui_smoke = false;
    float                   dpi_scale = 1.0f;

    // Paths
    wchar_t                 appdata_dir[MAX_PATH * 2] = {};
    wchar_t                 local_dir[MAX_PATH * 2] = {};
    wchar_t                 downloads_dir[MAX_PATH * 2] = {};
    wchar_t                 settings_path[MAX_PATH * 2] = {};
    wchar_t                 library_path[MAX_PATH * 2] = {};
    wchar_t                 state_path[MAX_PATH * 2] = {};
    wchar_t                 exe_dir[MAX_PATH * 2] = {};

    // D2D / DWrite / WIC
    ID2D1Factory           *d2d_factory = nullptr;
    ID2D1HwndRenderTarget  *rt = nullptr;
    ID2D1SolidColorBrush   *brush = nullptr;
    IDWriteFactory         *dwrite = nullptr;
    IDWriteTextFormat      *fmt_title = nullptr;
    IDWriteTextFormat      *fmt_head = nullptr;
    IDWriteTextFormat      *fmt_body = nullptr;
    IDWriteTextFormat      *fmt_small = nullptr;
    IDWriteTextFormat      *fmt_center = nullptr;
    IWICImagingFactory     *wic = nullptr;

    // Desktop integration shims (existing C23 modules!)
    FbTrayHost             *tray = nullptr;
    FbHotkeyHost           *hotkeys = nullptr;
    FbJobObject            *job = nullptr;
    ActiveWorker            worker = {};

    // App state
    Theme                   theme;
    fb::AppSettings         settings;
    fb::ActiveState         active_state;
    Screen                  screen = Screen::Library;
    fb::MediaType           filter = fb::MediaType::All;
    wchar_t                 search[128] = {};
    wchar_t                 disc_query[128] = L"nature";
    int                     focus_box = 0; // 0=none, 1=search, 2=discover query
    int                     disc_provider = 0;
    wchar_t                 status_msg[192] = {};
    DWORD                   status_until_ms = 0;
    bool                    dirty = true;

    // Library
    LibItem                *items = nullptr;
    int                     item_count = 0;
    int                     item_cap = 0;
    int                    *visible = nullptr;
    int                     visible_count = 0;
    int                     selected_idx = -1; // index into items[]
    int                     active_idx = -1;
    int                     hovered_hit = 0;
    float                   scroll_y = 0.0f;
    float                   max_scroll_y = 0.0f;

    // Slider dragging
    int                     drag_slider = -1;
    D2D1_RECT_F             drag_slider_rc = {};

    // Trial 60s state
    bool                    trial_active = false;
    DWORD                   trial_end_ms = 0;
    wchar_t                 trial_prev_path[MAX_PATH * 2] = {};

    // Discover items & async state
    DiscItem               *disc_items = nullptr;
    int                     disc_count = 0;
    bool                    disc_loading = false;

    // Monitors
    MonInfo                 monitors[16] = {};
    int                     mon_count = 0;
    int                     selected_mon = 0;

    // Interactive hit-test list rebuilt every frame
    HitRect                *hits = nullptr;
    int                     hit_count = 0;
    int                     hit_cap = 0;

    // Double click tracking
    DWORD                   last_card_click_ms = 0;
    int                     last_card_click_idx = -1;
    float                   anim_t = 0.0f;
};

static UiApp *g_app = nullptr;

void set_status(UiApp &app, const wchar_t *msg, DWORD dur_ms = 3500) {
    fb::wcopy(app.status_msg, 192, msg);
    app.status_until_ms = GetTickCount() + dur_ms;
    app.dirty = true;
}

void push_hit(UiApp &app, const D2D1_RECT_F &rc, int id) {
    if (app.hit_count >= app.hit_cap) {
        int nc = app.hit_cap == 0 ? 128 : app.hit_cap * 2;
        HitRect *nh = (HitRect *)realloc(app.hits, (size_t)nc * sizeof(HitRect));
        if (!nh) return;
        app.hits = nh;
        app.hit_cap = nc;
    }
    app.hits[app.hit_count++] = { rc, id };
}

void add_library_item(UiApp &app, const wchar_t *path, const wchar_t *title,
                      const wchar_t *thumb, const wchar_t *source, fb::MediaType type) {
    if (!path || path[0] == L'\0') return;
    // Deduplicate by case-insensitive path.
    for (int i = 0; i < app.item_count; ++i) {
        if (_wcsicmp(app.items[i].path, path) == 0) return;
    }
    if (app.item_count >= app.item_cap) {
        int nc = app.item_cap == 0 ? 64 : app.item_cap * 2;
        LibItem *ni = (LibItem *)realloc(app.items, (size_t)nc * sizeof(LibItem));
        if (!ni) return;
        app.items = ni;
        app.item_cap = nc;
    }
    LibItem &it = app.items[app.item_count++];
    memset(&it, 0, sizeof(it));
    fb::wcopy(it.path, MAX_PATH * 2, path);
    if (title && title[0]) {
        fb::wcopy(it.title, 160, title);
    } else {
        const wchar_t *base = wcsrchr(path, L'\\');
        if (!base) base = wcsrchr(path, L'/');
        fb::wcopy(it.title, 160, base ? base + 1 : path);
    }
    if (thumb && thumb[0]) fb::wcopy(it.thumb_path, MAX_PATH * 2, thumb);
    else if (type == fb::MediaType::Image) fb::wcopy(it.thumb_path, MAX_PATH * 2, path);
    fb::wcopy(it.source, 32, source ? source : L"Local");
    it.type = type;
    it.accent = app.theme.accent;

    WIN32_FILE_ATTRIBUTE_DATA fad = {};
    if (GetFileAttributesExW(path, GetFileExInfoStandard, &fad)) {
        it.size_bytes = ((uint64_t)fad.nFileSizeHigh << 32) | fad.nFileSizeLow;
        it.mtime = ((uint64_t)fad.ftLastWriteTime.dwHighDateTime << 32) | fad.ftLastWriteTime.dwLowDateTime;
    }
}

void rebuild_filter(UiApp &app) {
    if (app.item_count == 0) { app.visible_count = 0; return; }
    int *nv = (int *)realloc(app.visible, (size_t)app.item_count * sizeof(int));
    if (!nv) return;
    app.visible = nv;
    app.visible_count = 0;

    for (int i = 0; i < app.item_count; ++i) {
        const LibItem &it = app.items[i];
        if (app.filter != fb::MediaType::All && it.type != app.filter) continue;
        if (app.search[0] != L'\0') {
            if (!fb::w_contains_ci(it.title, app.search) &&
                !fb::w_contains_ci(it.path, app.search) &&
                !fb::w_contains_ci(it.source, app.search)) continue;
        }
        app.visible[app.visible_count++] = i;
    }

    // Insertion sort (fast, tiny code, stable for 100s–1000s of items).
    for (int i = 1; i < app.visible_count; ++i) {
        int key = app.visible[i];
        int j = i - 1;
        while (j >= 0) {
            const LibItem &a = app.items[app.visible[j]];
            const LibItem &b = app.items[key];
            bool swap = false;
            if (app.settings.sort_mode == 0) swap = _wcsicmp(a.title, b.title) > 0;
            else if (app.settings.sort_mode == 1) swap = a.mtime < b.mtime;
            else swap = (int)a.type > (int)b.type;
            if (!swap) break;
            app.visible[j + 1] = app.visible[j];
            --j;
        }
        app.visible[j + 1] = key;
    }
    if (app.selected_idx < 0 && app.visible_count > 0) {
        app.selected_idx = app.visible[0];
    }
    app.dirty = true;
}

void save_library_json(const UiApp &app) {
    size_t cap = (size_t)app.item_count * 1024u + 128u;
    char *buf = (char *)malloc(cap);
    if (!buf) return;
    size_t p = 0;
    p += (size_t)snprintf(buf + p, cap - p, "{\"items\":[\n");
    bool first = true;
    for (int i = 0; i < app.item_count; ++i) {
        const LibItem &it = app.items[i];
        if (wcscmp(it.source, L"Workshop") == 0) continue; // Re-scanned live from Steam.
        char t8[320], p8[MAX_PATH * 4], th8[MAX_PATH * 4], s8[64];
        fb::w_to_utf8(it.title, t8, sizeof(t8));
        fb::w_to_utf8(it.path, p8, sizeof(p8));
        fb::w_to_utf8(it.thumb_path, th8, sizeof(th8));
        fb::w_to_utf8(it.source, s8, sizeof(s8));
        if (!first) p += (size_t)snprintf(buf + p, cap - p, ",\n");
        first = false;
        p += (size_t)snprintf(buf + p, cap - p, "  {\"title\":\"");
        fb::json_escape_append(buf, cap, &p, t8);
        p += (size_t)snprintf(buf + p, cap - p, "\",\"path\":\"");
        fb::json_escape_append(buf, cap, &p, p8);
        p += (size_t)snprintf(buf + p, cap - p, "\",\"thumb\":\"");
        fb::json_escape_append(buf, cap, &p, th8);
        p += (size_t)snprintf(buf + p, cap - p, "\",\"source\":\"%s\",\"type\":\"%s\"}",
                              s8, fb::media_type_key(it.type));
        if (p + 256 > cap) break;
    }
    p += (size_t)snprintf(buf + p, cap - p, "\n]}\n");
    fb::write_file_atomic(app.library_path, buf, p);
    free(buf);
}

void scan_workshop_dir(UiApp &app, const wchar_t *ws_dir) {
    if (!fb::dir_exists(ws_dir)) return;
    wchar_t pat[MAX_PATH * 2];
    swprintf(pat, MAX_PATH * 2, L"%s\\*", ws_dir);
    WIN32_FIND_DATAW fd = {};
    HANDLE hf = FindFirstFileW(pat, &fd);
    if (hf == INVALID_HANDLE_VALUE) return;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        if (fd.cFileName[0] == L'.') continue;
        wchar_t item_dir[MAX_PATH * 2];
        swprintf(item_dir, MAX_PATH * 2, L"%s\\%s", ws_dir, fd.cFileName);
        wchar_t proj[MAX_PATH * 2];
        swprintf(proj, MAX_PATH * 2, L"%s\\project.json", item_dir);
        if (!fb::file_exists(proj)) continue;

        size_t len = 0;
        uint8_t *raw = fb::read_file_all(proj, &len, 262144);
        if (!raw) continue;
        char t8[160] = {}, ty8[32] = {}, pr8[MAX_PATH] = {};
        fb::json_get_string((const char *)raw, "title", t8, sizeof(t8));
        fb::json_get_string((const char *)raw, "type", ty8, sizeof(ty8));
        fb::json_get_string((const char *)raw, "preview", pr8, sizeof(pr8));
        free(raw);

        wchar_t tw[160] = {}, thw[MAX_PATH * 2] = {};
        fb::utf8_to_w(t8[0] ? t8 : "Workshop Item", tw, 160);
        if (pr8[0]) {
            wchar_t prw[MAX_PATH];
            fb::utf8_to_w(pr8, prw, MAX_PATH);
            swprintf(thw, MAX_PATH * 2, L"%s\\%s", item_dir, prw);
        }
        add_library_item(app, item_dir, tw, thw, L"Workshop", fb::media_type_from_str(ty8));
    } while (FindNextFileW(hf, &fd));
    FindClose(hf);
}

void scan_steam_workshop(UiApp &app) {
    HKEY hk = nullptr;
    wchar_t steam_root[MAX_PATH] = {};
    DWORD sz = sizeof(steam_root);
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", 0, KEY_READ, &hk) == ERROR_SUCCESS) {
        if (RegQueryValueExW(hk, L"SteamPath", nullptr, nullptr, (LPBYTE)steam_root, &sz) != ERROR_SUCCESS) {
            sz = sizeof(steam_root);
            RegQueryValueExW(hk, L"InstallPath", nullptr, nullptr, (LPBYTE)steam_root, &sz);
        }
        RegCloseKey(hk);
    }
    if (steam_root[0] == L'\0') return;
    for (wchar_t *p = steam_root; *p; ++p) if (*p == L'/') *p = L'\\';

    wchar_t ws[MAX_PATH * 2];
    swprintf(ws, MAX_PATH * 2, L"%s\\steamapps\\workshop\\content\\431960", steam_root);
    scan_workshop_dir(app, ws);

    // Parse steamapps\libraryfolders.vdf for secondary Steam libraries.
    wchar_t vdf_path[MAX_PATH * 2];
    swprintf(vdf_path, MAX_PATH * 2, L"%s\\steamapps\\libraryfolders.vdf", steam_root);
    size_t len = 0;
    uint8_t *raw = fb::read_file_all(vdf_path, &len, 262144);
    if (!raw) return;
    const char *p = (const char *)raw;
    while ((p = strstr(p, "\"path\"")) != nullptr) {
        p += 6;
        while (*p == ' ' || *p == '\t') ++p;
        if (*p != '"') continue;
        ++p;
        char lib8[MAX_PATH] = {};
        size_t k = 0;
        while (*p && *p != '"' && k + 1 < sizeof(lib8)) {
            if (*p == '\\' && p[1] == '\\') { lib8[k++] = '\\'; p += 2; }
            else lib8[k++] = *p++;
        }
        lib8[k] = '\0';
        wchar_t libw[MAX_PATH];
        fb::utf8_to_w(lib8, libw, MAX_PATH);
        swprintf(ws, MAX_PATH * 2, L"%s\\steamapps\\workshop\\content\\431960", libw);
        scan_workshop_dir(app, ws);
    }
    free(raw);
}

void scan_folder_recursive(UiApp &app, const wchar_t *dir, const wchar_t *source, int depth) {
    if (!fb::dir_exists(dir) || depth > 3) return;
    wchar_t pat[MAX_PATH * 2];
    swprintf(pat, MAX_PATH * 2, L"%s\\*", dir);
    WIN32_FIND_DATAW fd = {};
    HANDLE hf = FindFirstFileW(pat, &fd);
    if (hf == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.cFileName[0] == L'.') continue;
        wchar_t full[MAX_PATH * 2];
        swprintf(full, MAX_PATH * 2, L"%s\\%s", dir, fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            wchar_t proj[MAX_PATH * 2];
            swprintf(proj, MAX_PATH * 2, L"%s\\project.json", full);
            if (fb::file_exists(proj)) {
                wchar_t prev[MAX_PATH * 2] = {};
                swprintf(prev, MAX_PATH * 2, L"%s\\preview.jpg", full);
                if (!fb::file_exists(prev)) swprintf(prev, MAX_PATH * 2, L"%s\\preview.png", full);
                if (!fb::file_exists(prev)) prev[0] = L'\0';
                add_library_item(app, full, fd.cFileName, prev, source, fb::MediaType::Scene);
            } else {
                scan_folder_recursive(app, full, source, depth + 1);
            }
        } else {
            if (fb::w_ends_with_ci(full, L".png") || fb::w_ends_with_ci(full, L".jpg") ||
                fb::w_ends_with_ci(full, L".jpeg") || fb::w_ends_with_ci(full, L".bmp") ||
                fb::w_ends_with_ci(full, L".webp") || fb::w_ends_with_ci(full, L".gif") ||
                fb::w_ends_with_ci(full, L".mp4") || fb::w_ends_with_ci(full, L".mkv") ||
                fb::w_ends_with_ci(full, L".webm") || fb::w_ends_with_ci(full, L".mov") ||
                fb::w_ends_with_ci(full, L".avi") || fb::w_ends_with_ci(full, L".moc3") ||
                fb::w_ends_with_ci(full, L".pkg")) {
                add_library_item(app, full, nullptr, nullptr, source, fb::detect_media_type(full));
            }
        }
    } while (FindNextFileW(hf, &fd));
    FindClose(hf);
}

void load_library(UiApp &app) {
    size_t len = 0;
    uint8_t *raw = fb::read_file_all(app.library_path, &len, 4u * 1024u * 1024u);
    if (raw) {
        const char *p = (const char *)raw;
        while ((p = strchr(p, '{')) != nullptr) {
            const char *end = strchr(p, '}');
            if (!end) break;
            size_t obj_len = (size_t)(end - p + 1);
            char *obj = (char *)malloc(obj_len + 1);
            if (obj) {
                memcpy(obj, p, obj_len);
                obj[obj_len] = '\0';
                char t8[256] = {}, p8[MAX_PATH * 4] = {}, th8[MAX_PATH * 4] = {}, s8[32] = {}, ty8[32] = {};
                if (fb::json_get_string(obj, "path", p8, sizeof(p8)) && p8[0]) {
                    fb::json_get_string(obj, "title", t8, sizeof(t8));
                    fb::json_get_string(obj, "thumb", th8, sizeof(th8));
                    fb::json_get_string(obj, "source", s8, sizeof(s8));
                    fb::json_get_string(obj, "type", ty8, sizeof(ty8));
                    wchar_t pw[MAX_PATH * 2], tw[160], thw[MAX_PATH * 2], sw[32];
                    fb::utf8_to_w(p8, pw, MAX_PATH * 2);
                    fb::utf8_to_w(t8, tw, 160);
                    fb::utf8_to_w(th8, thw, MAX_PATH * 2);
                    fb::utf8_to_w(s8[0] ? s8 : "Local", sw, 32);
                    add_library_item(app, pw, tw, thw, sw, fb::media_type_from_str(ty8));
                }
                free(obj);
            }
            p = end + 1;
        }
        free(raw);
    }
    scan_folder_recursive(app, app.downloads_dir, L"Discover", 0);
    scan_steam_workshop(app);
    rebuild_filter(app);
}

BOOL CALLBACK enum_mon_proc(HMONITOR hm, HDC, LPRECT rc, LPARAM lp) {
    UiApp *app = (UiApp *)lp;
    if (app->mon_count >= 16) return FALSE;
    MONITORINFOEXW mi = {};
    mi.cbSize = sizeof(mi);
    if (GetMonitorInfoW(hm, &mi)) {
        MonInfo &m = app->monitors[app->mon_count++];
        m.rc = *rc;
        m.primary = (mi.dwFlags & MONITORINFOF_PRIMARY) != 0;
        fb::wcopy(m.name, 64, mi.szDevice);
    }
    return TRUE;
}

void refresh_monitors(UiApp &app) {
    app.mon_count = 0;
    EnumDisplayMonitors(nullptr, nullptr, enum_mon_proc, (LPARAM)&app);
    if (app.mon_count == 0) {
        app.monitors[0].rc = { 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN) };
        fb::wcopy(app.monitors[0].name, 64, L"DISPLAY1");
        app.monitors[0].primary = true;
        app.mon_count = 1;
    }
    if (app.selected_mon >= app.mon_count) app.selected_mon = 0;
}

void stop_worker(UiApp &app) {
    if (app.worker.proc) {
        if (app.worker.hwnd) PostMessageW(app.worker.hwnd, fb::WM_FB_STOP, 0, 0);
        if (WaitForSingleObject(app.worker.proc, 400) == WAIT_TIMEOUT) {
            TerminateProcess(app.worker.proc, 0);
        }
        CloseHandle(app.worker.proc);
        app.worker.proc = nullptr;
    }
    app.worker.pid = 0;
    app.worker.hwnd = nullptr;
    app.worker.path[0] = L'\0';
    app.active_idx = -1;
}

void sync_state_file(const UiApp &app) {
    fb::write_active_state(app.state_path, app.active_state);
}

bool launch_worker(UiApp &app, const wchar_t *path, bool is_trial) {
    if (!path || path[0] == L'\0') return false;
    wchar_t worker_exe[MAX_PATH * 2];
    swprintf(worker_exe, MAX_PATH * 2, L"%s\\frame-blood-worker.exe", app.exe_dir);
    if (!fb::file_exists(worker_exe)) {
        set_status(app, L"Missing frame-blood-worker.exe next to frame-blood-ui.exe");
        return false;
    }

    sync_state_file(app);

    wchar_t ev_name[128];
    swprintf(ev_name, 128, L"Local\\fb-ready-%lu-%lu",
             (unsigned long)GetCurrentProcessId(), (unsigned long)GetTickCount());
    void *ev = fb_ready_event_create(ev_name);

    wchar_t mon_arg[128] = {};
    if (app.settings.span_mode == 2) {
        fb::wcopy(mon_arg, 128, L"--span");
    } else if (app.mon_count > 0) {
        const RECT &r = app.monitors[app.selected_mon].rc;
        swprintf(mon_arg, 128, L"--monitor %ld,%ld,%ld,%ld",
                 r.left, r.top, r.right - r.left, r.bottom - r.top);
    }

    wchar_t cmd[MAX_PATH * 6];
    swprintf(cmd, MAX_PATH * 6,
             L"\"%s\" \"%s\" --fps %d %s --state-file \"%s\" --ready-event \"%s\"",
             worker_exe, path, app.settings.fps, mon_arg, app.state_path, ev_name);

    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi = {};
    if (!CreateProcessW(worker_exe, cmd, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
        if (ev) fb_ready_event_close(ev);
        set_status(app, L"Failed to launch frame-blood-worker.exe");
        return false;
    }
    if (app.job) fb_job_assign_process(app.job, pi.hProcess);
    CloseHandle(pi.hThread);

    // Zero-gap overlap handoff: keep previous worker visible until frame 1 signals!
    if (ev) {
        fb_ready_event_wait(ev, 5000u);
        fb_ready_event_close(ev);
    }

    ActiveWorker old_w = app.worker;
    app.worker.pid = pi.dwProcessId;
    app.worker.proc = pi.hProcess;
    app.worker.hwnd = nullptr;
    fb::wcopy(app.worker.path, MAX_PATH * 2, path);

    if (old_w.proc) {
        TerminateProcess(old_w.proc, 0);
        CloseHandle(old_w.proc);
    }

    if (app.settings.sync_static_wp && fb::detect_media_type(path) == fb::MediaType::Image) {
        const RECT &r = app.monitors[app.selected_mon].rc;
        fb_desktop_set_monitor_wallpaper(r.left, r.top, r.right, r.bottom, path, app.settings.span_mode == 2);
    }

    if (!is_trial) {
        fb::wcopy(app.settings.last_wallpaper, MAX_PATH * 2, path);
        fb::save_settings(app.settings_path, app.settings);
    }
    for (int i = 0; i < app.item_count; ++i) {
        if (_wcsicmp(app.items[i].path, path) == 0) {
            app.active_idx = i;
            if (app.items[i].has_accent) app.theme.accent = app.items[i].accent;
            break;
        }
    }
    app.dirty = true;
    return true;
}

void ensure_thumbnail(UiApp &app, LibItem &it) {
    if (it.thumb_tried || !app.wic || !app.rt) return;
    it.thumb_tried = true;
    if (it.thumb_path[0] == L'\0' || !fb::file_exists(it.thumb_path)) return;

    IWICBitmapDecoder *dec = nullptr;
    if (FAILED(app.wic->CreateDecoderFromFilename(it.thumb_path, nullptr, GENERIC_READ,
                                                  WICDecodeMetadataCacheOnDemand, &dec))) return;
    IWICBitmapFrameDecode *frame = nullptr;
    if (SUCCEEDED(dec->GetFrame(0, &frame))) {
        UINT fw = 0, fh = 0;
        frame->GetSize(&fw, &fh);
        if (fw > 0 && fh > 0) {
            UINT tw = 320, th = 200;
            if (fw * th > fh * tw) th = (UINT)((uint64_t)fh * tw / fw);
            else tw = (UINT)((uint64_t)fw * th / fh);
            if (tw == 0) tw = 1;
            if (th == 0) th = 1;

            IWICBitmapScaler *scaler = nullptr;
            IWICFormatConverter *conv = nullptr;
            if (SUCCEEDED(app.wic->CreateBitmapScaler(&scaler)) &&
                SUCCEEDED(scaler->Initialize(frame, tw, th, WICBitmapInterpolationModeFant)) &&
                SUCCEEDED(app.wic->CreateFormatConverter(&conv)) &&
                SUCCEEDED(conv->Initialize(scaler, GUID_WICPixelFormat32bppPBGRA,
                                           WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeMedianCut))) {
                size_t bytes = (size_t)tw * (size_t)th * 4u;
                uint8_t *buf = (uint8_t *)malloc(bytes);
                if (buf && SUCCEEDED(conv->CopyPixels(nullptr, tw * 4u, (UINT)bytes, buf))) {
                    D2D1_BITMAP_PROPERTIES props = D2D1::BitmapProperties(
                        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
                    app.rt->CreateBitmap(D2D1::SizeU(tw, th), buf, tw * 4u, &props, &it.bmp);

                    // Extract vibrant accent color from thumbnail pixels.
                    double sr = 0, sg = 0, sb = 0, wt = 0;
                    for (uint32_t i = 0; i < tw * th; i += 5) {
                        uint8_t b = buf[i * 4 + 0], g = buf[i * 4 + 1], r = buf[i * 4 + 2];
                        float mx = (float)(r > g ? (r > b ? r : b) : (g > b ? g : b));
                        float mn = (float)(r < g ? (r < b ? r : b) : (g < b ? g : b));
                        float sat = (mx > 1.0f) ? (mx - mn) / mx : 0.0f;
                        if (sat > 0.25f && mx > 60.0f) {
                            double w = (double)sat;
                            sr += r * w; sg += g * w; sb += b * w; wt += w;
                        }
                    }
                    if (wt > 1.0) {
                        it.accent = D2D1::ColorF(
                            fb::clampf((float)(sr / wt / 255.0), 0.25f, 0.96f),
                            fb::clampf((float)(sg / wt / 255.0), 0.25f, 0.96f),
                            fb::clampf((float)(sb / wt / 255.0), 0.30f, 1.0f), 1.0f);
                        it.has_accent = true;
                    }
                }
                free(buf);
            }
            safe_release(conv);
            safe_release(scaler);
        }
        safe_release(frame);
    }
    safe_release(dec);
}

void release_all_bitmaps(UiApp &app) {
    for (int i = 0; i < app.item_count; ++i) {
        safe_release(app.items[i].bmp);
        app.items[i].thumb_tried = false;
    }
}

void release_render_resources(UiApp &app) {
    release_all_bitmaps(app);
    safe_release(app.brush);
    safe_release(app.rt);
}

bool ensure_render_resources(UiApp &app) {
    if (app.rt && app.brush) return true;
    if (!app.d2d_factory || !app.hwnd) return false;
    RECT rc = {};
    GetClientRect(app.hwnd, &rc);
    UINT w = (UINT)(rc.right - rc.left);
    UINT h = (UINT)(rc.bottom - rc.top);
    if (w == 0) w = 1;
    if (h == 0) h = 1;
    D2D1_RENDER_TARGET_PROPERTIES rtp = D2D1::RenderTargetProperties();
    rtp.dpiX = 96.0f * app.dpi_scale;
    rtp.dpiY = 96.0f * app.dpi_scale;
    D2D1_HWND_RENDER_TARGET_PROPERTIES hp = D2D1::HwndRenderTargetProperties(
        app.hwnd, D2D1::SizeU(w, h), D2D1_PRESENT_OPTIONS_NONE);
    if (FAILED(app.d2d_factory->CreateHwndRenderTarget(rtp, hp, &app.rt))) return false;
    app.rt->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &app.brush);
    return true;
}

void draw_round_rect(UiApp &app, const D2D1_RECT_F &r, float rad, D2D1_COLOR_F fill,
                     bool has_border = false, D2D1_COLOR_F border = D2D1::ColorF(0, 0), float sw = 1.0f) {
    D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(r, rad, rad);
    app.brush->SetColor(fill);
    app.rt->FillRoundedRectangle(&rr, app.brush);
    if (has_border) {
        app.brush->SetColor(border);
        app.rt->DrawRoundedRectangle(&rr, app.brush, sw);
    }
}

void draw_text(UiApp &app, const wchar_t *txt, IDWriteTextFormat *fmt,
               const D2D1_RECT_F &r, D2D1_COLOR_F col) {
    if (!txt || !fmt) return;
    app.brush->SetColor(col);
    app.rt->DrawTextW(txt, (UINT32)wcslen(txt), fmt, &r, app.brush,
                      D2D1_DRAW_TEXT_OPTIONS_CLIP | D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
}

void draw_button(UiApp &app, const D2D1_RECT_F &r, const wchar_t *label, int id,
                 D2D1_COLOR_F bg, D2D1_COLOR_F fg, bool has_border = false, float rad = 7.0f) {
    bool hov = (app.hovered_hit == id);
    D2D1_COLOR_F c = hov ? D2D1::ColorF(
        fb::clampf(bg.r + 0.08f, 0.0f, 1.0f),
        fb::clampf(bg.g + 0.08f, 0.0f, 1.0f),
        fb::clampf(bg.b + 0.08f, 0.0f, 1.0f), bg.a) : bg;
    draw_round_rect(app, r, rad, c, has_border || hov, hov ? app.theme.accent : app.theme.border, 1.0f);
    draw_text(app, label, app.fmt_center, r, fg);
    push_hit(app, r, id);
}

void draw_toggle(UiApp &app, float x, float y, bool on, int id) {
    D2D1_RECT_F r = D2D1::RectF(x, y, x + 42.0f, y + 22.0f);
    draw_round_rect(app, r, 11.0f, on ? app.theme.accent : D2D1::ColorF(0x2d3748));
    float cx = on ? (x + 31.0f) : (x + 11.0f);
    app.brush->SetColor(D2D1::ColorF(0xffffff));
    app.rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, y + 11.0f), 8.0f, 8.0f), app.brush);
    push_hit(app, r, id);
}

void draw_slider(UiApp &app, float x, float y, float w, const wchar_t *label,
                 const wchar_t *val_txt, float norm, int slider_idx) {
    draw_text(app, label, app.fmt_small, D2D1::RectF(x, y, x + w * 0.65f, y + 16.0f), app.theme.muted);
    D2D1_RECT_F vr = D2D1::RectF(x + w * 0.65f, y, x + w, y + 16.0f);
    app.fmt_small->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
    draw_text(app, val_txt, app.fmt_small, vr, app.theme.text);
    app.fmt_small->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);

    float ty = y + 21.0f;
    D2D1_RECT_F track = D2D1::RectF(x, ty, x + w, ty + 5.0f);
    draw_round_rect(app, track, 2.5f, D2D1::ColorF(0x263148));
    float fill_w = w * fb::clampf(norm, 0.0f, 1.0f);
    if (fill_w > 1.0f) {
        draw_round_rect(app, D2D1::RectF(x, ty, x + fill_w, ty + 5.0f), 2.5f, app.theme.accent);
    }
    app.brush->SetColor(D2D1::ColorF(0xf8fafc));
    app.rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x + fill_w, ty + 2.5f), 6.5f, 6.5f), app.brush);
    D2D1_RECT_F hit = D2D1::RectF(x - 4.0f, y + 14.0f, x + w + 4.0f, ty + 13.0f);
    push_hit(app, hit, HIT_SLIDER_BASE + slider_idx);
}

void draw_discover_thread_result(UiApp &app, const char *json, int prov) {
    free(app.disc_items);
    app.disc_items = nullptr;
    app.disc_count = 0;
    if (!json) { app.disc_loading = false; set_status(app, L"Network request failed"); return; }

    DiscItem *buf = (DiscItem *)calloc(24, sizeof(DiscItem));
    if (!buf) { app.disc_loading = false; return; }
    int n = 0;
    const char *p = json;
    if (prov == 0) {
        // Wallhaven JSON objects containing "id" and "path"
        while (n < 24 && (p = strstr(p, "\"path\"")) != nullptr) {
            const char *colon = strchr(p, ':');
            if (!colon) break;
            const char *q1 = strchr(colon, '"');
            if (!q1) break;
            const char *q2 = strchr(q1 + 1, '"');
            if (!q2) break;
            char url8[512] = {};
            size_t ul = (size_t)(q2 - q1 - 1);
            if (ul >= sizeof(url8)) ul = sizeof(url8) - 1;
            memcpy(url8, q1 + 1, ul);
            for (size_t k = 0; url8[k]; ++k) {
                if (url8[k] == '\\' && url8[k + 1] == '/') memmove(url8 + k, url8 + k + 1, strlen(url8 + k));
            }
            if (strncmp(url8, "https://w.wallhaven.cc/", 23) == 0) {
                const char *slash = strrchr(url8, '/');
                swprintf(buf[n].title, 160, L"Wallhaven #%d", n + 1);
                fb::utf8_to_w(url8, buf[n].url, 512);
                fb::utf8_to_w(slash ? slash + 1 : "wallhaven.jpg", buf[n].id, 64);
                fb::wcopy(buf[n].meta, 96, L"Wallhaven · SFW");
                buf[n].provider = 0;
                ++n;
            }
            p = q2 + 1;
        }
    } else if (prov == 1) {
        // NASA images API
        while (n < 24 && (p = strstr(p, "\"nasa_id\"")) != nullptr) {
            char id8[64] = {}, t8[160] = {};
            fb::json_get_string(p - 2, "nasa_id", id8, sizeof(id8));
            fb::json_get_string(p - 2, "title", t8, sizeof(t8));
            if (id8[0]) {
                fb::utf8_to_w(id8, buf[n].id, 64);
                fb::utf8_to_w(t8[0] ? t8 : id8, buf[n].title, 160);
                swprintf(buf[n].url, 512, L"https://images-assets.nasa.gov/image/%s/%s~medium.jpg", buf[n].id, buf[n].id);
                fb::wcopy(buf[n].meta, 96, L"NASA · Public Domain");
                buf[n].provider = 1;
                ++n;
            }
            p += 9;
        }
    } else {
        // Wikimedia Commons
        while (n < 24 && (p = strstr(p, "\"title\"")) != nullptr) {
            char t8[160] = {};
            if (fb::json_get_string(p - 1, "title", t8, sizeof(t8)) && strncmp(t8, "File:", 5) == 0) {
                fb::utf8_to_w(t8 + 5, buf[n].title, 160);
                swprintf(buf[n].id, 64, L"wm-%d", n + 1);
                fb::wcopy(buf[n].meta, 96, L"Wikimedia Commons");
                buf[n].provider = 2;
                ++n;
            }
            p += 7;
        }
    }
    app.disc_items = buf;
    app.disc_count = n;
    app.disc_loading = false;
    wchar_t msg[128];
    swprintf(msg, 128, L"Discover: %d items found", n);
    set_status(app, msg);
}

struct DiscoverReq {
    HWND hwnd;
    int prov;
    wchar_t query[128];
};

DWORD WINAPI discover_worker_proc(LPVOID param) {
    DiscoverReq *req = (DiscoverReq *)param;
    wchar_t url_w[512] = {};
    if (req->prov == 0) {
        swprintf(url_w, 512, L"https://wallhaven.cc/api/v1/search?q=%s&purity=100&sorting=toplist",
                 req->query[0] ? req->query : L"nature");
    } else if (req->prov == 1) {
        swprintf(url_w, 512, L"https://images-api.nasa.gov/search?q=%s&media_type=image&page_size=18",
                 req->query[0] ? req->query : L"nebula");
    } else {
        swprintf(url_w, 512, L"https://commons.wikimedia.org/w/api.php?action=query&generator=search&gsrsearch=%s&gsrnamespace=6&gsrlimit=18&format=json",
                 req->query[0] ? req->query : L"landscape");
    }
    char url_u8[1024] = {};
    fb::w_to_utf8(url_w, url_u8, sizeof(url_u8));
    FbHttpResponse resp = {};
    char *copy = nullptr;
    if (fb_http_get_https(url_u8, L"application/json", 4u * 1024u * 1024u, 12000u, &resp) &&
        resp.status_code == 200u && resp.body && resp.body_len > 0) {
        copy = (char *)malloc(resp.body_len + 1);
        if (copy) { memcpy(copy, resp.body, resp.body_len); copy[resp.body_len] = '\0'; }
    }
    fb_http_response_free(&resp);
    PostMessageW(req->hwnd, fb::WM_FB_DISCOVER, (WPARAM)req->prov, (LPARAM)copy);
    free(req);
    return 0;
}

struct DownloadReq {
    HWND hwnd;
    wchar_t url[512];
    wchar_t out_path[MAX_PATH * 2];
    wchar_t title[160];
};

DWORD WINAPI download_worker_proc(LPVOID param) {
    DownloadReq *req = (DownloadReq *)param;
    char url_u8[1024] = {};
    fb::w_to_utf8(req->url, url_u8, sizeof(url_u8));
    FbHttpResponse resp = {};
    bool ok = false;
    if (fb_http_get_https(url_u8, L"*/*", 40u * 1024u * 1024u, 25000u, &resp) &&
        resp.status_code == 200u && resp.body && resp.body_len > 0) {
        ok = fb::write_file_atomic(req->out_path, resp.body, resp.body_len);
    }
    fb_http_response_free(&resp);
    wchar_t *msg_path = nullptr;
    if (ok) {
        msg_path = (wchar_t *)calloc(MAX_PATH * 2, sizeof(wchar_t));
        if (msg_path) fb::wcopy(msg_path, MAX_PATH * 2, req->out_path);
    }
    PostMessageW(req->hwnd, fb::WM_FB_DOWNLOAD, ok ? 1 : 0, (LPARAM)msg_path);
    free(req);
    return 0;
}

void trigger_discover(UiApp &app) {
    if (app.disc_loading) return;
    DiscoverReq *req = (DiscoverReq *)calloc(1, sizeof(DiscoverReq));
    if (!req) return;
    req->hwnd = app.hwnd;
    req->prov = app.disc_provider;
    fb::wcopy(req->query, 128, app.disc_query);
    app.disc_loading = true;
    set_status(app, L"Fetching Discover catalog...");
    HANDLE th = CreateThread(nullptr, 0, discover_worker_proc, req, 0, nullptr);
    if (th) CloseHandle(th);
    else { free(req); app.disc_loading = false; }
}

void apply_slider_value(UiApp &app, int idx, float norm) {
    norm = fb::clampf(norm, 0.0f, 1.0f);
    fb::WallpaperAdjust &a = app.active_state.adj;
    switch (idx) {
        case 0: a.brightness = 0.2f + norm * 1.8f; break;
        case 1: a.contrast   = 0.2f + norm * 1.8f; break;
        case 2: a.saturation = 0.0f + norm * 2.0f; break;
        case 3: a.hue_deg    = -180.0f + norm * 360.0f; break;
        case 4: a.gamma      = 0.4f + norm * 1.8f; break;
        case 5: a.speed      = 0.25f + norm * 2.75f; break;
        case 6: a.volume     = norm; break;
        default: break;
    }
    sync_state_file(app);
    app.dirty = true;
}

void paint_app(UiApp &app) {
    if (!ensure_render_resources(app)) return;
    app.hit_count = 0;

    D2D1_SIZE_F sz = app.rt->GetSize();
    float W = sz.width, H = sz.height;
    const StrSet &tr = strings(app.settings.lang);

    app.rt->BeginDraw();
    app.rt->Clear(app.theme.bg);

    float side_w = 210.0f;
    float insp_w = (app.selected_idx >= 0 && app.screen == Screen::Library) ? 296.0f : 0.0f;
    float top_h  = 60.0f;
    float main_x = side_w;
    float main_w = W - side_w - insp_w;
    if (main_w < 320.0f) main_w = 320.0f;

    // 1. Left Sidebar
    app.brush->SetColor(app.theme.sidebar);
    app.rt->FillRectangle(D2D1::RectF(0, 0, side_w, H), app.brush);
    app.brush->SetColor(app.theme.border);
    app.rt->FillRectangle(D2D1::RectF(side_w - 1, 0, side_w, H), app.brush);

    // Brand badge
    draw_round_rect(app, D2D1::RectF(16, 16, 46, 46), 8.0f, app.theme.accent);
    draw_text(app, L"FB", app.fmt_center, D2D1::RectF(16, 16, 46, 46), D2D1::ColorF(0xffffff));
    draw_text(app, L"frame-blood", app.fmt_head, D2D1::RectF(56, 14, side_w - 10, 34), app.theme.text);
    draw_text(app, L"v0.2.0 · Native GPU", app.fmt_small, D2D1::RectF(56, 33, side_w - 10, 49), app.theme.muted);

    const wchar_t *nav_labels[5] = { tr.nav_lib, tr.nav_disc, tr.nav_np, tr.nav_disp, tr.nav_set };
    for (int i = 0; i < 5; ++i) {
        float ny = 68.0f + i * 40.0f;
        bool act = ((int)app.screen == i);
        D2D1_RECT_F nr = D2D1::RectF(12, ny, side_w - 12, ny + 34.0f);
        if (act) {
            draw_round_rect(app, nr, 7.0f, D2D1::ColorF(app.theme.accent.r, app.theme.accent.g, app.theme.accent.b, 0.20f));
            draw_round_rect(app, D2D1::RectF(12, ny + 7, 15.5f, ny + 27), 2.0f, app.theme.accent);
        } else if (app.hovered_hit == HIT_NAV_BASE + i) {
            draw_round_rect(app, nr, 7.0f, app.theme.card);
        }
        draw_text(app, nav_labels[i], app.fmt_body, D2D1::RectF(26, ny, side_w - 18, ny + 34.0f),
                  act ? app.theme.text : app.theme.muted);
        push_hit(app, nr, HIT_NAV_BASE + i);
    }

    // Quick add actions
    float act_y = 290.0f;
    draw_button(app, D2D1::RectF(14, act_y, side_w - 14, act_y + 32), tr.add_file, HIT_ADD_FILE, app.theme.card, app.theme.text, true);
    draw_button(app, D2D1::RectF(14, act_y + 39, side_w - 14, act_y + 71), tr.add_folder, HIT_ADD_FOLDER, app.theme.card, app.theme.text, true);
    draw_button(app, D2D1::RectF(14, act_y + 78, side_w - 14, act_y + 110), tr.rescan, HIT_RESCAN_STEAM, app.theme.card, app.theme.muted, true);

    // Mini active status card at bottom of sidebar
    D2D1_RECT_F mini = D2D1::RectF(12, H - 96, side_w - 12, H - 12);
    draw_round_rect(app, mini, 9.0f, app.theme.card, true, app.theme.border);
    const wchar_t *mtitle = (app.active_idx >= 0) ? app.items[app.active_idx].title : L"Idle";
    const wchar_t *mstat = app.worker.proc ? (app.active_state.paused ? L"Paused" : L"Playing") : L"No wallpaper";
    draw_text(app, mstat, app.fmt_small, D2D1::RectF(22, H - 88, side_w - 22, H - 70),
              app.worker.proc ? (app.active_state.paused ? app.theme.muted : app.theme.ok) : app.theme.muted);
    draw_text(app, mtitle, app.fmt_body, D2D1::RectF(22, H - 71, side_w - 22, H - 51), app.theme.text);
    draw_button(app, D2D1::RectF(20, H - 46, 100, H - 20),
                app.active_state.paused ? tr.resume : tr.pause, HIT_MINI_PAUSE,
                app.theme.card_hov, app.theme.text, false, 6.0f);
    draw_button(app, D2D1::RectF(108, H - 46, side_w - 20, H - 20),
                tr.stop, HIT_MINI_STOP, D2D1::ColorF(0x3b1b22), app.theme.danger, false, 6.0f);

    // 2. Top Toolbar
    app.brush->SetColor(app.theme.bg);
    app.rt->FillRectangle(D2D1::RectF(main_x, 0, main_x + main_w, top_h), app.brush);
    app.brush->SetColor(app.theme.border);
    app.rt->FillRectangle(D2D1::RectF(main_x, top_h - 1, main_x + main_w, top_h), app.brush);

    float sx = main_x + 16;
    float sw = (main_w > 640) ? 260.0f : 180.0f;
    D2D1_RECT_F sbox = D2D1::RectF(sx, 14, sx + sw, 46);
    draw_round_rect(app, sbox, 8.0f, app.theme.card, true,
                    (app.focus_box == 1) ? app.theme.accent : app.theme.border,
                    (app.focus_box == 1) ? 1.5f : 1.0f);
    draw_text(app, app.search[0] ? app.search : tr.search_hint, app.fmt_small,
              D2D1::RectF(sx + 12, 14, sx + sw - 10, 46),
              app.search[0] ? app.theme.text : app.theme.muted);
    push_hit(app, sbox, HIT_SEARCH_BOX);

    // Filter pills
    const wchar_t *flabels[6] = { tr.all, tr.scene, tr.video, tr.image, tr.live2d, tr.web };
    float fx = sx + sw + 12;
    for (int i = 0; i < 6 && fx + 54 < main_x + main_w - 110; ++i) {
        bool on = ((int)app.filter == i);
        float pw = 54.0f;
        draw_button(app, D2D1::RectF(fx, 16, fx + pw, 44), flabels[i], HIT_FILTER_BASE + i,
                    on ? app.theme.accent : app.theme.card,
                    on ? D2D1::ColorF(0xffffff) : app.theme.muted, !on, 14.0f);
        fx += pw + 6;
    }

    // Lang & Sort buttons at right of top bar
    draw_button(app, D2D1::RectF(main_x + main_w - 58, 16, main_x + main_w - 14, 44),
                lang_badge(app.settings.lang), HIT_LANG_BTN, app.theme.card, app.theme.text, true, 7.0f);
    const wchar_t *sort_lbl = (app.settings.sort_mode == 0) ? L"A-Z" : (app.settings.sort_mode == 1 ? L"New" : L"Type");
    draw_button(app, D2D1::RectF(main_x + main_w - 112, 16, main_x + main_w - 64, 44),
                sort_lbl, HIT_SORT_BTN, app.theme.card, app.theme.muted, true, 7.0f);

    // 3. Center Content Area
    D2D1_RECT_F content_rc = D2D1::RectF(main_x, top_h, main_x + main_w, H);
    app.rt->PushAxisAlignedClip(content_rc, D2D1_ANTIALIAS_MODE_ALIASED);

    if (app.screen == Screen::Library) {
        if (app.visible_count == 0) {
            float cx = main_x + main_w * 0.5f;
            float cy = top_h + (H - top_h) * 0.42f;
            draw_round_rect(app, D2D1::RectF(cx - 210, cy - 80, cx + 210, cy + 90), 14.0f,
                            app.theme.card, true, app.theme.border);
            draw_text(app, tr.empty_title, app.fmt_head, D2D1::RectF(cx - 190, cy - 50, cx + 190, cy - 20), app.theme.text);
            draw_text(app, tr.empty_sub, app.fmt_small, D2D1::RectF(cx - 190, cy - 12, cx + 190, cy + 32), app.theme.muted);
            draw_button(app, D2D1::RectF(cx - 130, cy + 36, cx - 8, cy + 70), tr.add_file, HIT_ADD_FILE, app.theme.accent, D2D1::ColorF(0xffffff));
            draw_button(app, D2D1::RectF(cx + 8, cy + 36, cx + 130, cy + 70), tr.add_folder, HIT_ADD_FOLDER, app.theme.card_hov, app.theme.text, true);
        } else {
            float pad = 16.0f, gap = 14.0f;
            float avail = main_w - pad * 2.0f - 10.0f;
            int cols = (int)((avail + gap) / 210.0f);
            if (cols < 2) cols = 2;
            if (cols > 5) cols = 5;
            float cw = (avail - gap * (cols - 1)) / (float)cols;
            float thumb_h = cw * 0.625f;
            float ch = thumb_h + 48.0f;

            int rows = (app.visible_count + cols - 1) / cols;
            float total_h = pad * 2.0f + rows * ch + (rows > 0 ? (rows - 1) * gap : 0.0f);
            app.max_scroll_y = total_h > (H - top_h) ? (total_h - (H - top_h)) : 0.0f;
            if (app.scroll_y > app.max_scroll_y) app.scroll_y = app.max_scroll_y;
            if (app.scroll_y < 0.0f) app.scroll_y = 0.0f;

            for (int v = 0; v < app.visible_count; ++v) {
                int idx = app.visible[v];
                LibItem &it = app.items[idx];
                int col = v % cols;
                int row = v / cols;
                float x = main_x + pad + col * (cw + gap);
                float y = top_h + pad + row * (ch + gap) - app.scroll_y;
                if (y + ch < top_h || y > H) continue;

                ensure_thumbnail(app, it);

                bool sel = (idx == app.selected_idx);
                bool hov = (app.hovered_hit == HIT_CARD_BASE + v);
                bool act = (idx == app.active_idx);

                D2D1_RECT_F cr = D2D1::RectF(x, y, x + cw, y + ch);
                draw_round_rect(app, cr, 10.0f, hov ? app.theme.card_hov : app.theme.card,
                                true, sel ? app.theme.accent : (act ? app.theme.ok : app.theme.border),
                                sel ? 2.0f : 1.0f);

                D2D1_RECT_F trc = D2D1::RectF(x + 6, y + 6, x + cw - 6, y + 6 + thumb_h);
                if (it.bmp) {
                    app.rt->DrawBitmap(it.bmp, trc, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
                } else {
                    draw_round_rect(app, trc, 7.0f, D2D1::ColorF(0.10f, 0.14f, 0.24f, 1.0f));
                    wchar_t badge[16];
                    fb::utf8_to_w(fb::media_type_key(it.type), badge, 16);
                    draw_text(app, badge, app.fmt_center, trc, app.theme.accent);
                }

                // Type pill
                wchar_t tbadge[16];
                fb::utf8_to_w(fb::media_type_key(it.type), tbadge, 16);
                draw_round_rect(app, D2D1::RectF(x + 12, y + 12, x + 64, y + 30), 9.0f, D2D1::ColorF(0, 0, 0, 0.65f));
                draw_text(app, tbadge, app.fmt_small, D2D1::RectF(x + 18, y + 12, x + 62, y + 30), D2D1::ColorF(0xffffff));

                draw_text(app, it.title, app.fmt_body, D2D1::RectF(x + 10, y + thumb_h + 10, x + cw - 10, y + thumb_h + 29), app.theme.text);
                draw_text(app, it.source, app.fmt_small, D2D1::RectF(x + 10, y + thumb_h + 28, x + cw - 10, y + ch - 4),
                          act ? app.theme.ok : app.theme.muted);
                push_hit(app, cr, HIT_CARD_BASE + v);
            }

            if (app.max_scroll_y > 0.0f) {
                float view_h = H - top_h;
                float bar_h = view_h * (view_h / (view_h + app.max_scroll_y));
                if (bar_h < 32.0f) bar_h = 32.0f;
                float bar_y = top_h + (app.scroll_y / app.max_scroll_y) * (view_h - bar_h);
                D2D1_RECT_F sb = D2D1::RectF(main_x + main_w - 8, bar_y + 2, main_x + main_w - 3, bar_y + bar_h - 2);
                draw_round_rect(app, sb, 2.5f, app.theme.border);
                push_hit(app, sb, HIT_SCROLLBAR);
            }
        }
    } else if (app.screen == Screen::Discover) {
        float px = main_x + 20, py = top_h + 18;
        const wchar_t *pnames[3] = { L"Wallhaven 4K", L"NASA Live", L"Wikimedia" };
        for (int i = 0; i < 3; ++i) {
            bool on = (app.disc_provider == i);
            draw_button(app, D2D1::RectF(px + i * 124, py, px + i * 124 + 116, py + 32), pnames[i],
                        HIT_DISC_PROV_BASE + i, on ? app.theme.accent : app.theme.card,
                        on ? D2D1::ColorF(0xffffff) : app.theme.muted, !on);
        }
        D2D1_RECT_F dq = D2D1::RectF(px, py + 44, px + 300, py + 76);
        draw_round_rect(app, dq, 8.0f, app.theme.card, true,
                        (app.focus_box == 2) ? app.theme.accent : app.theme.border);
        draw_text(app, app.disc_query, app.fmt_body, D2D1::RectF(px + 12, py + 44, px + 292, py + 76), app.theme.text);
        push_hit(app, dq, HIT_DISC_SEARCH_BOX);
        draw_button(app, D2D1::RectF(px + 312, py + 44, px + 420, py + 76),
                    app.disc_loading ? L"..." : L"Search", HIT_DISC_SEARCH_BTN,
                    app.theme.accent, D2D1::ColorF(0xffffff));

        float gy = py + 94;
        for (int i = 0; i < app.disc_count && i < 12; ++i) {
            int col = i % 3, row = i / 3;
            float cw = (main_w - 68) / 3.0f;
            float x = px + col * (cw + 14);
            float y = gy + row * 92.0f;
            if (y + 82 > H) break;
            draw_round_rect(app, D2D1::RectF(x, y, x + cw, y + 80), 9.0f, app.theme.card, true, app.theme.border);
            draw_text(app, app.disc_items[i].title, app.fmt_body, D2D1::RectF(x + 12, y + 10, x + cw - 12, y + 32), app.theme.text);
            draw_text(app, app.disc_items[i].meta, app.fmt_small, D2D1::RectF(x + 12, y + 30, x + cw - 12, y + 46), app.theme.muted);
            if (app.disc_items[i].url[0]) {
                draw_button(app, D2D1::RectF(x + 12, y + 48, x + 112, y + 72), L"Download",
                            HIT_DISC_DL_BASE + i, app.theme.accent, D2D1::ColorF(0xffffff), false, 6.0f);
            }
        }
    } else if (app.screen == Screen::NowPlaying) {
        float cx = main_x + main_w * 0.5f;
        float cy = top_h + 150;
        draw_round_rect(app, D2D1::RectF(cx - 240, top_h + 36, cx + 240, top_h + 370), 16.0f,
                        app.theme.card, true, app.theme.border);
        if (app.active_idx >= 0 && app.items[app.active_idx].bmp) {
            app.rt->DrawBitmap(app.items[app.active_idx].bmp, D2D1::RectF(cx - 200, top_h + 62, cx + 200, top_h + 230));
        } else {
            draw_round_rect(app, D2D1::RectF(cx - 200, top_h + 62, cx + 200, top_h + 230), 10.0f, app.theme.bg);
            // Animated ambient equalizer bars
            for (int b = 0; b < 24; ++b) {
                float hh = 18.0f + 95.0f * (0.5f + 0.5f * sinf(app.anim_t * 3.1f + b * 0.55f));
                float bx = cx - 180.0f + b * 15.2f;
                draw_round_rect(app, D2D1::RectF(bx, top_h + 216 - hh, bx + 9.0f, top_h + 216), 3.0f, app.theme.accent);
            }
        }
        const wchar_t *t = (app.active_idx >= 0) ? app.items[app.active_idx].title : L"No active wallpaper";
        draw_text(app, t, app.fmt_head, D2D1::RectF(cx - 210, top_h + 244, cx + 210, top_h + 272), app.theme.text);
        draw_button(app, D2D1::RectF(cx - 190, top_h + 292, cx - 98, top_h + 328),
                    app.active_state.paused ? tr.resume : tr.pause, HIT_NP_PAUSE, app.theme.accent, D2D1::ColorF(0xffffff));
        draw_button(app, D2D1::RectF(cx - 88, top_h + 292, cx + 4, top_h + 328),
                    tr.mute, HIT_NP_MUTE, app.active_state.adj.muted ? app.theme.accent_dk : app.theme.card_hov, app.theme.text, true);
        draw_button(app, D2D1::RectF(cx + 14, top_h + 292, cx + 106, top_h + 328),
                    L"Next", HIT_NP_NEXT, app.theme.card_hov, app.theme.text, true);
        draw_button(app, D2D1::RectF(cx + 116, top_h + 292, cx + 190, top_h + 328),
                    tr.stop, HIT_NP_STOP, D2D1::ColorF(0x3b1b22), app.theme.danger);
        (void)cy;
    } else if (app.screen == Screen::Displays) {
        float px = main_x + 24, py = top_h + 22;
        draw_text(app, tr.nav_disp, app.fmt_title, D2D1::RectF(px, py, px + 300, py + 34), app.theme.text);
        const wchar_t *modes[3] = { L"Per-Display", L"Clone", L"Span" };
        for (int i = 0; i < 3; ++i) {
            bool on = (app.settings.span_mode == i);
            draw_button(app, D2D1::RectF(px + i * 124, py + 44, px + i * 124 + 114, py + 76), modes[i],
                        HIT_DISP_MODE_BASE + i, on ? app.theme.accent : app.theme.card,
                        on ? D2D1::ColorF(0xffffff) : app.theme.muted, !on);
        }
        float my = py + 96;
        for (int i = 0; i < app.mon_count; ++i) {
            const MonInfo &m = app.monitors[i];
            bool sel = (i == app.selected_mon);
            D2D1_RECT_F mr = D2D1::RectF(px, my + i * 74, main_x + main_w - 24, my + i * 74 + 62);
            draw_round_rect(app, mr, 10.0f, app.theme.card, true, sel ? app.theme.accent : app.theme.border, sel ? 2.0f : 1.0f);
            wchar_t info[160];
            swprintf(info, 160, L"%s  (%ld×%ld)%s", m.name,
                     m.rc.right - m.rc.left, m.rc.bottom - m.rc.top,
                     m.primary ? L"  · Primary" : L"");
            draw_text(app, info, app.fmt_head, D2D1::RectF(px + 18, my + i * 74 + 10, mr.right - 20, my + i * 74 + 34), app.theme.text);
            wchar_t pos[96];
            swprintf(pos, 96, L"Origin (%ld, %ld)", m.rc.left, m.rc.top);
            draw_text(app, pos, app.fmt_small, D2D1::RectF(px + 18, my + i * 74 + 34, mr.right - 20, my + i * 74 + 54), app.theme.muted);
            push_hit(app, mr, HIT_DISP_MON_BASE + i);
        }
        float ay = my + app.mon_count * 74 + 14;
        draw_button(app, D2D1::RectF(px, ay, px + 220, ay + 36), L"Apply Selected Wallpaper", HIT_DISP_APPLY,
                    app.theme.accent, D2D1::ColorF(0xffffff));
    } else if (app.screen == Screen::Settings) {
        float px = main_x + 28, py = top_h + 22;
        float rw = main_w - 56;
        if (rw > 640) rw = 640;
        draw_text(app, tr.nav_set, app.fmt_title, D2D1::RectF(px, py, px + 320, py + 34), app.theme.text);

        struct Row { const wchar_t *label; int id; bool is_toggle; bool val; const wchar_t *btn; };
        wchar_t fps_buf[32];
        swprintf(fps_buf, 32, L"%d FPS", app.settings.fps);
        Row rows[] = {
            { L"Pause when fullscreen app is active", HIT_SET_PAUSE_FS, true, app.settings.pause_fullscreen != 0, nullptr },
            { L"Pause when window is maximized", HIT_SET_PAUSE_MAX, true, app.settings.pause_maximized != 0, nullptr },
            { L"Pause on battery saver", HIT_SET_PAUSE_BAT, true, app.settings.pause_battery != 0, nullptr },
            { L"Start with Windows (HKCU\\Run)", HIT_SET_AUTOSTART, true, app.settings.autostart != 0, nullptr },
            { L"Sync static Windows wallpaper", HIT_SET_STATIC_SYNC, true, app.settings.sync_static_wp != 0, nullptr },
            { L"Hide desktop icons", HIT_SET_HIDE_ICONS, true, app.settings.hide_icons != 0, nullptr },
            { L"Target frame rate", HIT_SET_FPS, false, false, fps_buf },
            { L"Language / Ngôn ngữ", HIT_SET_LANG, false, false, lang_badge(app.settings.lang) },
            { L"App data & settings folder", HIT_SET_OPEN_DATA, false, false, L"Open" },
        };
        for (int i = 0; i < (int)(sizeof(rows) / sizeof(rows[0])); ++i) {
            float ry = py + 48 + i * 50;
            draw_round_rect(app, D2D1::RectF(px, ry, px + rw, ry + 42), 9.0f, app.theme.card, true, app.theme.border);
            draw_text(app, rows[i].label, app.fmt_body, D2D1::RectF(px + 16, ry, px + rw - 110, ry + 42), app.theme.text);
            if (rows[i].is_toggle) {
                draw_toggle(app, px + rw - 58, ry + 10, rows[i].val, rows[i].id);
            } else {
                draw_button(app, D2D1::RectF(px + rw - 98, ry + 7, px + rw - 14, ry + 35), rows[i].btn,
                            rows[i].id, app.theme.card_hov, app.theme.text, true, 6.0f);
            }
        }
    }

    app.rt->PopAxisAlignedClip();

    // 4. Right Inspector Panel (when Library item selected)
    if (insp_w > 0.0f && app.selected_idx >= 0) {
        LibItem &it = app.items[app.selected_idx];
        float ix = W - insp_w;
        app.brush->SetColor(app.theme.panel);
        app.rt->FillRectangle(D2D1::RectF(ix, 0, W, H), app.brush);
        app.brush->SetColor(app.theme.border);
        app.rt->FillRectangle(D2D1::RectF(ix, 0, ix + 1, H), app.brush);

        float pad = 16.0f, bw = insp_w - pad * 2.0f;
        D2D1_RECT_F prev = D2D1::RectF(ix + pad, 16, ix + pad + bw, 16 + bw * 0.5625f);
        draw_round_rect(app, prev, 10.0f, app.theme.bg, true, app.theme.border);
        if (it.bmp) {
            if (app.active_state.adj.flip_h || app.active_state.adj.flip_v) {
                float sx2 = app.active_state.adj.flip_h ? -1.0f : 1.0f;
                float sy2 = app.active_state.adj.flip_v ? -1.0f : 1.0f;
                app.rt->SetTransform(D2D1::Matrix3x2F::Scale(
                    sx2, sy2, D2D1::Point2F((prev.left + prev.right) * 0.5f, (prev.top + prev.bottom) * 0.5f)));
            }
            app.rt->DrawBitmap(it.bmp, prev, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
            app.rt->SetTransform(D2D1::Matrix3x2F::Identity());
        } else {
            wchar_t tb[16];
            fb::utf8_to_w(fb::media_type_key(it.type), tb, 16);
            draw_text(app, tb, app.fmt_center, prev, app.theme.accent);
        }

        float y = prev.bottom + 12.0f;
        draw_text(app, it.title, app.fmt_head, D2D1::RectF(ix + pad, y, W - pad, y + 24), app.theme.text);
        y += 22.0f;
        wchar_t meta[128];
        swprintf(meta, 128, L"%s  ·  %.1f MB", it.source, (double)it.size_bytes / (1024.0 * 1024.0));
        draw_text(app, meta, app.fmt_small, D2D1::RectF(ix + pad, y, W - pad, y + 18), app.theme.muted);
        y += 24.0f;

        // Primary action buttons
        float btn_w3 = (bw - 12.0f) / 3.0f;
        draw_button(app, D2D1::RectF(ix + pad, y, ix + pad + btn_w3, y + 34), tr.apply, HIT_INSP_APPLY,
                    app.theme.accent, D2D1::ColorF(0xffffff));
        draw_button(app, D2D1::RectF(ix + pad + btn_w3 + 6.0f, y, ix + pad + btn_w3 * 2.0f + 6.0f, y + 34),
                    app.trial_active ? tr.keep : tr.try60,
                    app.trial_active ? HIT_KEEP_TRIAL : HIT_INSP_TRY60,
                    app.trial_active ? app.theme.ok : app.theme.card_hov,
                    app.trial_active ? D2D1::ColorF(0x0b0e14) : app.theme.text, !app.trial_active);
        draw_button(app, D2D1::RectF(ix + pad + btn_w3 * 2.0f + 12.0f, y, W - pad, y + 34), tr.stop, HIT_INSP_STOP,
                    D2D1::ColorF(0x3b1b22), app.theme.danger);
        y += 46.0f;

        // Interactive sliders
        const fb::WallpaperAdjust &a = app.active_state.adj;
        wchar_t vb[32];
        swprintf(vb, 32, L"%.2f", a.brightness);
        draw_slider(app, ix + pad, y, bw, tr.br, vb, (a.brightness - 0.2f) / 1.8f, 0); y += 36;
        swprintf(vb, 32, L"%.2f", a.contrast);
        draw_slider(app, ix + pad, y, bw, tr.ct, vb, (a.contrast - 0.2f) / 1.8f, 1); y += 36;
        swprintf(vb, 32, L"%.2f", a.saturation);
        draw_slider(app, ix + pad, y, bw, tr.sat, vb, a.saturation / 2.0f, 2); y += 36;
        swprintf(vb, 32, L"%.0f°", a.hue_deg);
        draw_slider(app, ix + pad, y, bw, tr.hue, vb, (a.hue_deg + 180.0f) / 360.0f, 3); y += 36;
        swprintf(vb, 32, L"%.2f", a.gamma);
        draw_slider(app, ix + pad, y, bw, tr.gam, vb, (a.gamma - 0.4f) / 1.8f, 4); y += 36;
        swprintf(vb, 32, L"%.2f×", a.speed);
        draw_slider(app, ix + pad, y, bw, tr.spd, vb, (a.speed - 0.25f) / 2.75f, 5); y += 36;
        swprintf(vb, 32, L"%.0f%%", a.volume * 100.0f);
        draw_slider(app, ix + pad, y, bw, tr.vol, vb, a.volume, 6); y += 38;

        // Toggles row: Mute / Flip H / Flip V / Reset
        float tw4 = (bw - 18.0f) / 4.0f;
        draw_button(app, D2D1::RectF(ix + pad, y, ix + pad + tw4, y + 28), tr.mute, HIT_INSP_MUTE,
                    a.muted ? app.theme.accent : app.theme.card, a.muted ? D2D1::ColorF(0xffffff) : app.theme.muted, !a.muted, 6.0f);
        draw_button(app, D2D1::RectF(ix + pad + tw4 + 6, y, ix + pad + tw4 * 2 + 6, y + 28), L"Flip H", HIT_INSP_FLIP_H,
                    a.flip_h ? app.theme.accent : app.theme.card, a.flip_h ? D2D1::ColorF(0xffffff) : app.theme.muted, !a.flip_h, 6.0f);
        draw_button(app, D2D1::RectF(ix + pad + tw4 * 2 + 12, y, ix + pad + tw4 * 3 + 12, y + 28), L"Flip V", HIT_INSP_FLIP_V,
                    a.flip_v ? app.theme.accent : app.theme.card, a.flip_v ? D2D1::ColorF(0xffffff) : app.theme.muted, !a.flip_v, 6.0f);
        draw_button(app, D2D1::RectF(ix + pad + tw4 * 3 + 18, y, W - pad, y + 28), tr.reset, HIT_INSP_RESET,
                    app.theme.card, app.theme.muted, true, 6.0f);
        y += 36.0f;

        // Alignment pills
        const wchar_t *al[4] = { L"Fill", L"Fit", L"Stretch", L"Center" };
        for (int i = 0; i < 4; ++i) {
            bool on = (a.align == i);
            draw_button(app, D2D1::RectF(ix + pad + i * (tw4 + 6), y, ix + pad + i * (tw4 + 6) + tw4, y + 28), al[i],
                        HIT_INSP_ALIGN_BASE + i, on ? app.theme.accent : app.theme.card,
                        on ? D2D1::ColorF(0xffffff) : app.theme.muted, !on, 6.0f);
        }
        y += 38.0f;

        // Footer quick actions
        if (y + 32 < H - 10) {
            float half = (bw - 8.0f) * 0.5f;
            draw_button(app, D2D1::RectF(ix + pad, y, ix + pad + half, y + 30), tr.open_dir, HIT_INSP_OPEN_FOLDER,
                        app.theme.card, app.theme.text, true, 6.0f);
            draw_button(app, D2D1::RectF(ix + pad + half + 8, y, W - pad, y + 30), tr.remove_btn, HIT_INSP_REMOVE,
                        D2D1::ColorF(0x3b1b22), app.theme.danger, false, 6.0f);
        }
    }

    // 5. Status Toast / Trial Countdown
    if (app.trial_active) {
        DWORD rem_s = (app.trial_end_ms > GetTickCount()) ? (app.trial_end_ms - GetTickCount()) / 1000u : 0u;
        wchar_t tb[96];
        swprintf(tb, 96, L"Try on Desktop: %lus left", (unsigned long)rem_s);
        D2D1_RECT_F trc = D2D1::RectF(main_x + 16, H - 48, main_x + 340, H - 12);
        draw_round_rect(app, trc, 8.0f, D2D1::ColorF(0x1f2937), true, app.theme.accent);
        draw_text(app, tb, app.fmt_small, D2D1::RectF(trc.left + 12, trc.top, trc.right - 130, trc.bottom), app.theme.text);
        draw_button(app, D2D1::RectF(trc.right - 126, trc.top + 5, trc.right - 68, trc.bottom - 5), tr.keep, HIT_KEEP_TRIAL, app.theme.ok, D2D1::ColorF(0x0b0e14), false, 5.0f);
        draw_button(app, D2D1::RectF(trc.right - 62, trc.top + 5, trc.right - 6, trc.bottom - 5), L"Undo", HIT_CANCEL_TRIAL, app.theme.card_hov, app.theme.text, false, 5.0f);
    } else if (app.status_msg[0] && GetTickCount() < app.status_until_ms) {
        D2D1_RECT_F st = D2D1::RectF(main_x + 16, H - 44, main_x + 420, H - 14);
        draw_round_rect(app, st, 7.0f, D2D1::ColorF(0.08f, 0.11f, 0.18f, 0.94f), true, app.theme.accent);
        draw_text(app, app.status_msg, app.fmt_small, D2D1::RectF(st.left + 12, st.top, st.right - 12, st.bottom), app.theme.text);
    }

    HRESULT hr = app.rt->EndDraw();
    if (hr == D2DERR_RECREATE_TARGET) {
        release_render_resources(app);
    }
    app.dirty = false;
}

int hit_test(const UiApp &app, float x, float y, D2D1_RECT_F *out_rc = nullptr) {
    for (int i = app.hit_count - 1; i >= 0; --i) {
        const D2D1_RECT_F &r = app.hits[i].rc;
        if (x >= r.left && x <= r.right && y >= r.top && y <= r.bottom) {
            if (out_rc) *out_rc = r;
            return app.hits[i].id;
        }
    }
    return HIT_NONE;
}

void add_file_dialog(UiApp &app) {
    wchar_t file_buf[MAX_PATH * 4] = {};
    OPENFILENAMEW ofn = {};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = app.hwnd;
    ofn.lpstrFilter = L"Wallpapers\0*.png;*.jpg;*.jpeg;*.bmp;*.webp;*.gif;*.mp4;*.mkv;*.webm;*.mov;*.avi;*.moc3;*.pkg;*.html\0All Files\0*.*\0";
    ofn.lpstrFile = file_buf;
    ofn.nMaxFile = MAX_PATH * 4;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
    if (GetOpenFileNameW(&ofn)) {
        add_library_item(app, file_buf, nullptr, nullptr, L"Local", fb::detect_media_type(file_buf));
        save_library_json(app);
        rebuild_filter(app);
        set_status(app, L"Wallpaper added");
    }
}

void add_folder_dialog(UiApp &app) {
    wchar_t dir[MAX_PATH] = {};
    BROWSEINFOW bi = {};
    bi.hwndOwner = app.hwnd;
    bi.lpszTitle = L"Select Wallpaper Folder";
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW(&bi);
    if (pidl) {
        if (SHGetPathFromIDListW(pidl, dir)) {
            int before = app.item_count;
            scan_folder_recursive(app, dir, L"Local", 0);
            save_library_json(app);
            rebuild_filter(app);
            wchar_t msg[128];
            swprintf(msg, 128, L"Added %d wallpaper(s)", app.item_count - before);
            set_status(app, msg);
        }
        CoTaskMemFree(pidl);
    }
}

void next_wallpaper(UiApp &app) {
    if (app.visible_count == 0) return;
    int pos = 0;
    for (int i = 0; i < app.visible_count; ++i) {
        if (app.visible[i] == app.active_idx) { pos = (i + 1) % app.visible_count; break; }
    }
    int next_idx = app.visible[pos];
    app.selected_idx = next_idx;
    launch_worker(app, app.items[next_idx].path, false);
}

void handle_click(UiApp &app, int id, float x, const D2D1_RECT_F &rc) {
    if (id != HIT_SEARCH_BOX && id != HIT_DISC_SEARCH_BOX) app.focus_box = 0;

    if (id >= HIT_NAV_BASE && id < HIT_NAV_BASE + 5) {
        app.screen = (Screen)(id - HIT_NAV_BASE);
        app.scroll_y = 0.0f;
        if (app.screen == Screen::Displays) refresh_monitors(app);
        if (app.screen == Screen::Discover && app.disc_count == 0 && !app.disc_loading) trigger_discover(app);
        app.dirty = true;
        return;
    }
    if (id == HIT_ADD_FILE) { add_file_dialog(app); return; }
    if (id == HIT_ADD_FOLDER) { add_folder_dialog(app); return; }
    if (id == HIT_RESCAN_STEAM) {
        int b = app.item_count;
        scan_steam_workshop(app);
        rebuild_filter(app);
        wchar_t msg[128];
        swprintf(msg, 128, L"Steam scan: +%d item(s)", app.item_count - b);
        set_status(app, msg);
        return;
    }
    if (id == HIT_SEARCH_BOX) { app.focus_box = 1; app.dirty = true; return; }
    if (id == HIT_DISC_SEARCH_BOX) { app.focus_box = 2; app.dirty = true; return; }
    if (id >= HIT_FILTER_BASE && id < HIT_FILTER_BASE + 6) {
        app.filter = (fb::MediaType)(id - HIT_FILTER_BASE);
        app.scroll_y = 0.0f;
        rebuild_filter(app);
        return;
    }
    if (id == HIT_SORT_BTN) {
        app.settings.sort_mode = (app.settings.sort_mode + 1) % 3;
        fb::save_settings(app.settings_path, app.settings);
        rebuild_filter(app);
        return;
    }
    if (id == HIT_LANG_BTN || id == HIT_SET_LANG) {
        app.settings.lang = (app.settings.lang + 1) % 6;
        fb::save_settings(app.settings_path, app.settings);
        app.dirty = true;
        return;
    }
    if (id == HIT_MINI_PAUSE || id == HIT_NP_PAUSE) {
        app.active_state.paused = !app.active_state.paused;
        sync_state_file(app);
        if (app.tray) fb_tray_set_state(app.tray, app.active_state.paused != 0, app.active_state.adj.muted != 0, false);
        app.dirty = true;
        return;
    }
    if (id == HIT_MINI_STOP || id == HIT_INSP_STOP || id == HIT_NP_STOP) {
        stop_worker(app);
        app.trial_active = false;
        set_status(app, L"Wallpaper stopped");
        return;
    }
    if (id == HIT_NP_NEXT) { next_wallpaper(app); return; }
    if (id == HIT_INSP_MUTE || id == HIT_NP_MUTE) {
        app.active_state.adj.muted = !app.active_state.adj.muted;
        sync_state_file(app);
        if (app.tray) fb_tray_set_state(app.tray, app.active_state.paused != 0, app.active_state.adj.muted != 0, false);
        app.dirty = true;
        return;
    }
    if (id == HIT_INSP_FLIP_H) { app.active_state.adj.flip_h = !app.active_state.adj.flip_h; sync_state_file(app); app.dirty = true; return; }
    if (id == HIT_INSP_FLIP_V) { app.active_state.adj.flip_v = !app.active_state.adj.flip_v; sync_state_file(app); app.dirty = true; return; }
    if (id == HIT_INSP_RESET)  { app.active_state.adj = fb::WallpaperAdjust{}; sync_state_file(app); app.dirty = true; return; }
    if (id >= HIT_INSP_ALIGN_BASE && id < HIT_INSP_ALIGN_BASE + 4) {
        app.active_state.adj.align = id - HIT_INSP_ALIGN_BASE;
        sync_state_file(app);
        app.dirty = true;
        return;
    }
    if (id >= HIT_SLIDER_BASE && id < HIT_SLIDER_BASE + 7) {
        app.drag_slider = id - HIT_SLIDER_BASE;
        app.drag_slider_rc = rc;
        SetCapture(app.hwnd);
        apply_slider_value(app, app.drag_slider, (x - rc.left) / (rc.right - rc.left));
        return;
    }
    if (id == HIT_INSP_APPLY && app.selected_idx >= 0) {
        app.trial_active = false;
        if (launch_worker(app, app.items[app.selected_idx].path, false)) {
            set_status(app, L"Applied to desktop!");
        }
        return;
    }
    if (id == HIT_INSP_TRY60 && app.selected_idx >= 0) {
        fb::wcopy(app.trial_prev_path, MAX_PATH * 2, app.worker.path);
        if (launch_worker(app, app.items[app.selected_idx].path, true)) {
            app.trial_active = true;
            app.trial_end_ms = GetTickCount() + 60000u;
        }
        return;
    }
    if (id == HIT_KEEP_TRIAL) {
        app.trial_active = false;
        fb::wcopy(app.settings.last_wallpaper, MAX_PATH * 2, app.worker.path);
        fb::save_settings(app.settings_path, app.settings);
        set_status(app, L"Wallpaper kept!");
        return;
    }
    if (id == HIT_CANCEL_TRIAL) {
        app.trial_active = false;
        if (app.trial_prev_path[0]) launch_worker(app, app.trial_prev_path, false);
        else stop_worker(app);
        set_status(app, L"Reverted previous wallpaper");
        return;
    }
    if (id == HIT_INSP_OPEN_FOLDER && app.selected_idx >= 0) {
        wchar_t arg[MAX_PATH * 2 + 16];
        swprintf(arg, MAX_PATH * 2 + 16, L"/select,\"%s\"", app.items[app.selected_idx].path);
        ShellExecuteW(app.hwnd, L"open", L"explorer.exe", arg, nullptr, SW_SHOWNORMAL);
        return;
    }
    if (id == HIT_INSP_REMOVE && app.selected_idx >= 0) {
        safe_release(app.items[app.selected_idx].bmp);
        for (int i = app.selected_idx; i + 1 < app.item_count; ++i) app.items[i] = app.items[i + 1];
        app.item_count--;
        if (app.selected_idx >= app.item_count) app.selected_idx = app.item_count - 1;
        save_library_json(app);
        rebuild_filter(app);
        set_status(app, L"Removed from library");
        return;
    }
    if (id >= HIT_DISC_PROV_BASE && id < HIT_DISC_PROV_BASE + 3) {
        app.disc_provider = id - HIT_DISC_PROV_BASE;
        trigger_discover(app);
        return;
    }
    if (id == HIT_DISC_SEARCH_BTN) { trigger_discover(app); return; }
    if (id >= HIT_DISC_DL_BASE && id < HIT_DISC_DL_BASE + app.disc_count) {
        const DiscItem &di = app.disc_items[id - HIT_DISC_DL_BASE];
        if (!di.url[0]) return;
        DownloadReq *dr = (DownloadReq *)calloc(1, sizeof(DownloadReq));
        if (!dr) return;
        dr->hwnd = app.hwnd;
        fb::wcopy(dr->url, 512, di.url);
        fb::wcopy(dr->title, 160, di.title);
        fb::ensure_dir_recursive(app.downloads_dir);
        swprintf(dr->out_path, MAX_PATH * 2, L"%s\\%s", app.downloads_dir, di.id);
        if (!fb::w_ends_with_ci(dr->out_path, L".jpg") && !fb::w_ends_with_ci(dr->out_path, L".png")) {
            wcscat_s(dr->out_path, MAX_PATH * 2, L".jpg");
        }
        set_status(app, L"Downloading wallpaper...");
        HANDLE th = CreateThread(nullptr, 0, download_worker_proc, dr, 0, nullptr);
        if (th) CloseHandle(th);
        else free(dr);
        return;
    }
    if (id >= HIT_DISP_MODE_BASE && id < HIT_DISP_MODE_BASE + 3) {
        app.settings.span_mode = id - HIT_DISP_MODE_BASE;
        fb::save_settings(app.settings_path, app.settings);
        app.dirty = true;
        return;
    }
    if (id >= HIT_DISP_MON_BASE && id < HIT_DISP_MON_BASE + app.mon_count) {
        app.selected_mon = id - HIT_DISP_MON_BASE;
        app.dirty = true;
        return;
    }
    if (id == HIT_DISP_APPLY && app.selected_idx >= 0) {
        launch_worker(app, app.items[app.selected_idx].path, false);
        set_status(app, L"Applied to selected display");
        return;
    }
    if (id == HIT_SET_PAUSE_FS)    { app.settings.pause_fullscreen = !app.settings.pause_fullscreen; app.active_state.pause_fullscreen = app.settings.pause_fullscreen; sync_state_file(app); fb::save_settings(app.settings_path, app.settings); app.dirty = true; return; }
    if (id == HIT_SET_PAUSE_MAX)   { app.settings.pause_maximized = !app.settings.pause_maximized; app.active_state.pause_maximized = app.settings.pause_maximized; sync_state_file(app); fb::save_settings(app.settings_path, app.settings); app.dirty = true; return; }
    if (id == HIT_SET_PAUSE_BAT)   { app.settings.pause_battery = !app.settings.pause_battery; app.active_state.pause_battery = app.settings.pause_battery; sync_state_file(app); fb::save_settings(app.settings_path, app.settings); app.dirty = true; return; }
    if (id == HIT_SET_STATIC_SYNC) { app.settings.sync_static_wp = !app.settings.sync_static_wp; fb::save_settings(app.settings_path, app.settings); app.dirty = true; return; }
    if (id == HIT_SET_HIDE_ICONS)  { app.settings.hide_icons = !app.settings.hide_icons; fb_desktop_icons_set_visible(app.settings.hide_icons == 0); fb::save_settings(app.settings_path, app.settings); app.dirty = true; return; }
    if (id == HIT_SET_AUTOSTART) {
        app.settings.autostart = !app.settings.autostart;
        wchar_t self_exe[MAX_PATH * 2];
        GetModuleFileNameW(nullptr, self_exe, MAX_PATH * 2);
        fb_autostart_set_enabled(L"frame-blood", app.settings.autostart != 0, self_exe);
        fb::save_settings(app.settings_path, app.settings);
        app.dirty = true;
        return;
    }
    if (id == HIT_SET_FPS) {
        app.settings.fps = (app.settings.fps == 30) ? 60 : (app.settings.fps == 60 ? 120 : 30);
        app.active_state.fps = app.settings.fps;
        sync_state_file(app);
        fb::save_settings(app.settings_path, app.settings);
        app.dirty = true;
        return;
    }
    if (id == HIT_SET_OPEN_DATA) {
        ShellExecuteW(app.hwnd, L"open", app.appdata_dir, nullptr, nullptr, SW_SHOWNORMAL);
        return;
    }
    if (id >= HIT_CARD_BASE && id < HIT_CARD_BASE + app.visible_count) {
        int idx = app.visible[id - HIT_CARD_BASE];
        app.selected_idx = idx;
        if (app.items[idx].has_accent) app.theme.accent = app.items[idx].accent;
        DWORD now = GetTickCount();
        if (app.last_card_click_idx == idx && (now - app.last_card_click_ms) <= GetDoubleClickTime()) {
            app.trial_active = false;
            if (launch_worker(app, app.items[idx].path, false)) {
                set_status(app, L"Applied to desktop!");
            }
            app.last_card_click_idx = -1;
        } else {
            app.last_card_click_idx = idx;
            app.last_card_click_ms = now;
        }
        app.dirty = true;
    }
}

void hide_to_tray(UiApp &app) {
    ShowWindow(app.hwnd, SW_HIDE);
    app.window_hidden = true;
    release_render_resources(app);
    fb_process_trim_working_set();
}

void restore_from_tray(UiApp &app) {
    ShowWindow(app.hwnd, SW_SHOW);
    SetForegroundWindow(app.hwnd);
    app.window_hidden = false;
    app.dirty = true;
}

LRESULT CALLBACK ui_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    UiApp *app = g_app;
    if (!app) return DefWindowProcW(hwnd, msg, wp, lp);

    switch (msg) {
        case WM_CLOSE:
            if (app->gui_smoke) { app->quit_requested = true; return 0; }
            hide_to_tray(*app);
            return 0;
        case WM_DESTROY:
            app->quit_requested = true;
            return 0;
        case fb::WM_FB_SHOW_UI:
            restore_from_tray(*app);
            return 0;
        case fb::WM_FB_DISCOVER:
            draw_discover_thread_result(*app, (const char *)lp, (int)wp);
            free((char *)lp);
            return 0;
        case fb::WM_FB_DOWNLOAD:
            if (wp == 1 && lp) {
                wchar_t *p = (wchar_t *)lp;
                add_library_item(*app, p, nullptr, p, L"Discover", fb::detect_media_type(p));
                save_library_json(*app);
                rebuild_filter(*app);
                set_status(*app, L"Downloaded & added to Library!");
            } else {
                set_status(*app, L"Download failed");
            }
            free((void *)lp);
            return 0;
        case WM_DPICHANGED: {
            UINT dpi = HIWORD(wp);
            app->dpi_scale = (float)dpi / 96.0f;
            RECT *nr = (RECT *)lp;
            SetWindowPos(hwnd, nullptr, nr->left, nr->top, nr->right - nr->left, nr->bottom - nr->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            if (app->rt) app->rt->SetDpi((float)dpi, (float)dpi);
            app->dirty = true;
            return 0;
        }
        case WM_SIZE:
            if (app->rt && wp != SIZE_MINIMIZED) {
                UINT nw = LOWORD(lp), nh = HIWORD(lp);
                if (nw > 0 && nh > 0) app->rt->Resize(D2D1::SizeU(nw, nh));
                app->dirty = true;
            }
            return 0;
        case WM_GETMINMAXINFO: {
            MINMAXINFO *mm = (MINMAXINFO *)lp;
            mm->ptMinTrackSize.x = (LONG)(960.0f * app->dpi_scale);
            mm->ptMinTrackSize.y = (LONG)(620.0f * app->dpi_scale);
            return 0;
        }
        case WM_DROPFILES: {
            HDROP drop = (HDROP)wp;
            UINT cnt = DragQueryFileW(drop, 0xFFFFFFFFu, nullptr, 0);
            int added = 0;
            for (UINT i = 0; i < cnt; ++i) {
                wchar_t fp[MAX_PATH * 2] = {};
                DragQueryFileW(drop, i, fp, MAX_PATH * 2);
                if (fb::dir_exists(fp)) scan_folder_recursive(*app, fp, L"Local", 0);
                else add_library_item(*app, fp, nullptr, nullptr, L"Local", fb::detect_media_type(fp));
                ++added;
            }
            DragFinish(drop);
            if (added > 0) {
                save_library_json(*app);
                rebuild_filter(*app);
                wchar_t m[96];
                swprintf(m, 96, L"Imported %d dropped item(s)", added);
                set_status(*app, m);
            }
            return 0;
        }
        case WM_MOUSEMOVE: {
            float mx = (float)(short)LOWORD(lp) / app->dpi_scale;
            float my = (float)(short)HIWORD(lp) / app->dpi_scale;
            if (app->drag_slider >= 0) {
                float norm = (mx - app->drag_slider_rc.left) /
                             (app->drag_slider_rc.right - app->drag_slider_rc.left);
                apply_slider_value(*app, app->drag_slider, norm);
                return 0;
            }
            int h = hit_test(*app, mx, my);
            if (h != app->hovered_hit) {
                app->hovered_hit = h;
                app->dirty = true;
            }
            return 0;
        }
        case WM_LBUTTONDOWN: {
            float mx = (float)(short)LOWORD(lp) / app->dpi_scale;
            float my = (float)(short)HIWORD(lp) / app->dpi_scale;
            D2D1_RECT_F rc = {};
            int h = hit_test(*app, mx, my, &rc);
            if (h != HIT_NONE) handle_click(*app, h, mx, rc);
            else { app->focus_box = 0; app->dirty = true; }
            return 0;
        }
        case WM_LBUTTONUP:
            if (app->drag_slider >= 0) {
                app->drag_slider = -1;
                ReleaseCapture();
            }
            return 0;
        case WM_MOUSEWHEEL: {
            short delta = (short)HIWORD(wp);
            app->scroll_y -= (float)delta * 0.45f;
            if (app->scroll_y < 0.0f) app->scroll_y = 0.0f;
            if (app->scroll_y > app->max_scroll_y) app->scroll_y = app->max_scroll_y;
            app->dirty = true;
            return 0;
        }
        case WM_CHAR: {
            if (app->focus_box == 0) return 0;
            wchar_t *buf = (app->focus_box == 1) ? app->search : app->disc_query;
            size_t len = wcslen(buf);
            if (wp == 8) { // Backspace
                if (len > 0) buf[len - 1] = L'\0';
            } else if (wp == 27) { // Escape
                if (app->focus_box == 1) buf[0] = L'\0';
                app->focus_box = 0;
            } else if (wp == 13) { // Enter
                if (app->focus_box == 2) trigger_discover(*app);
                app->focus_box = 0;
            } else if (wp == 22) { // Ctrl+V
                if (OpenClipboard(hwnd)) {
                    HANDLE hd = GetClipboardData(CF_UNICODETEXT);
                    if (hd) {
                        const wchar_t *txt = (const wchar_t *)GlobalLock(hd);
                        if (txt) { fb::wcopy(buf, 128, txt); GlobalUnlock(hd); }
                    }
                    CloseClipboard();
                }
            } else if (wp >= 32 && len + 1 < 128) {
                buf[len] = (wchar_t)wp;
                buf[len + 1] = L'\0';
            }
            if (app->focus_box == 1) { app->scroll_y = 0.0f; rebuild_filter(*app); }
            app->dirty = true;
            return 0;
        }
        case WM_PAINT: {
            PAINTSTRUCT ps;
            BeginPaint(hwnd, &ps);
            paint_app(*app);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;
        default:
            return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

bool init_dwrite_formats(UiApp &app) {
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                   reinterpret_cast<IUnknown **>(&app.dwrite)))) {
        return false;
    }
    const wchar_t *font = L"Segoe UI";
    app.dwrite->CreateTextFormat(font, nullptr, DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STYLE_NORMAL,
                                 DWRITE_FONT_STRETCH_NORMAL, 22.0f, L"", &app.fmt_title);
    app.dwrite->CreateTextFormat(font, nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL,
                                 DWRITE_FONT_STRETCH_NORMAL, 15.0f, L"", &app.fmt_head);
    app.dwrite->CreateTextFormat(font, nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
                                 DWRITE_FONT_STRETCH_NORMAL, 13.0f, L"", &app.fmt_body);
    app.dwrite->CreateTextFormat(font, nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
                                 DWRITE_FONT_STRETCH_NORMAL, 11.5f, L"", &app.fmt_small);
    app.dwrite->CreateTextFormat(font, nullptr, DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_FONT_STYLE_NORMAL,
                                 DWRITE_FONT_STRETCH_NORMAL, 12.5f, L"", &app.fmt_center);

    IDWriteTextFormat *all[5] = { app.fmt_title, app.fmt_head, app.fmt_body, app.fmt_small, app.fmt_center };
    for (int i = 0; i < 5; ++i) {
        if (all[i]) {
            all[i]->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            all[i]->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        }
    }
    if (app.fmt_center) app.fmt_center->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    return app.fmt_body != nullptr;
}

void cleanup_app(UiApp &app) {
    stop_worker(app);
    if (app.hotkeys) { fb_hotkeys_destroy(app.hotkeys); app.hotkeys = nullptr; }
    if (app.tray) { fb_tray_destroy(app.tray); app.tray = nullptr; }
    if (app.job) { fb_job_destroy(app.job); app.job = nullptr; }
    release_render_resources(app);
    safe_release(app.fmt_center);
    safe_release(app.fmt_small);
    safe_release(app.fmt_body);
    safe_release(app.fmt_head);
    safe_release(app.fmt_title);
    safe_release(app.dwrite);
    safe_release(app.wic);
    safe_release(app.d2d_factory);
    free(app.items);
    free(app.visible);
    free(app.disc_items);
    free(app.hits);
    if (app.hwnd) { DestroyWindow(app.hwnd); app.hwnd = nullptr; }
    CoUninitialize();
}

} // namespace

extern "C" int fb_ui_run_interactive(HINSTANCE hinst, int argc, wchar_t **argv) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    UiApp app;
    app.hinst = hinst;
    g_app = &app;

    bool start_tray = false;
    wchar_t cli_lib[MAX_PATH * 2] = {};
    for (int i = 1; i < argc; ++i) {
        if (wcscmp(argv[i], L"--gui-smoke") == 0) app.gui_smoke = true;
        else if (wcscmp(argv[i], L"--tray") == 0 || wcscmp(argv[i], L"--minimized") == 0) start_tray = true;
        else if (wcscmp(argv[i], L"--library") == 0 && i + 1 < argc) fb::wcopy(cli_lib, MAX_PATH * 2, argv[++i]);
    }

    // Single-instance check (skipped during --gui-smoke).
    HANDLE single_mtx = nullptr;
    if (!app.gui_smoke) {
        single_mtx = CreateMutexW(nullptr, FALSE, L"Local\\frame-blood-ui-singleton");
        if (single_mtx && GetLastError() == ERROR_ALREADY_EXISTS) {
            HWND existing = FindWindowW(L"FrameBloodManagerWnd", nullptr);
            if (existing) PostMessageW(existing, fb::WM_FB_SHOW_UI, 0, 0);
            CloseHandle(single_mtx);
            CoUninitialize();
            return 0;
        }
    }

    fb::get_exe_dir(app.exe_dir, MAX_PATH * 2);
    fb::get_appdata_dir(app.appdata_dir, MAX_PATH * 2);
    fb::get_local_dir(app.local_dir, MAX_PATH * 2);
    swprintf(app.downloads_dir, MAX_PATH * 2, L"%s\\downloads", app.local_dir);
    swprintf(app.settings_path, MAX_PATH * 2, L"%s\\settings.json", app.appdata_dir);
    swprintf(app.library_path, MAX_PATH * 2, L"%s\\library.json", app.appdata_dir);
    swprintf(app.state_path, MAX_PATH * 2, L"%s\\active_state.json", app.appdata_dir);

    fb::load_settings(app.settings_path, &app.settings);
    app.active_state.fps = app.settings.fps;
    app.active_state.pause_fullscreen = app.settings.pause_fullscreen;
    app.active_state.pause_maximized = app.settings.pause_maximized;
    app.active_state.pause_battery = app.settings.pause_battery;
    refresh_monitors(app);

    // Initialize Direct2D + DirectWrite + WIC
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &app.d2d_factory)) ||
        !init_dwrite_formats(app)) {
        cleanup_app(app);
        if (single_mtx) CloseHandle(single_mtx);
        return 1;
    }
    CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&app.wic));

    WNDCLASSW wc = {};
    wc.lpfnWndProc = ui_wnd_proc;
    wc.hInstance = hinst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"FrameBloodManagerWnd";
    RegisterClassW(&wc);

    int win_w = 1280, win_h = 760;
    int sx = (GetSystemMetrics(SM_CXSCREEN) - win_w) / 2;
    int sy = (GetSystemMetrics(SM_CYSCREEN) - win_h) / 2;
    if (sx < 0) sx = 40;
    if (sy < 0) sy = 40;

    app.hwnd = CreateWindowExW(WS_EX_ACCEPTFILES, L"FrameBloodManagerWnd",
                               L"frame-blood — Live Wallpaper Engine",
                               WS_OVERLAPPEDWINDOW, sx, sy, win_w, win_h,
                               nullptr, nullptr, hinst, nullptr);
    if (!app.hwnd) {
        cleanup_app(app);
        if (single_mtx) CloseHandle(single_mtx);
        return 1;
    }

    // Windows 11 dark titlebar & rounded corners.
    BOOL dark = TRUE;
    DwmSetWindowAttribute(app.hwnd, 20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/, &dark, sizeof(dark));
    DWORD corner = 2 /*DWMWCP_ROUND*/;
    DwmSetWindowAttribute(app.hwnd, 33 /*DWMWA_WINDOW_CORNER_PREFERENCE*/, &corner, sizeof(corner));

    HDC hdc = GetDC(app.hwnd);
    if (hdc) {
        int dpi = GetDeviceCaps(hdc, LOGPIXELSX);
        if (dpi > 0) app.dpi_scale = (float)dpi / 96.0f;
        ReleaseDC(app.hwnd, hdc);
    }

    // Job object, system tray, global hotkeys (Ctrl+Alt+P/M/N)
    if (!app.gui_smoke) {
        app.job = fb_job_create_kill_on_close();
        app.tray = fb_tray_create(L"frame-blood", true);
        app.hotkeys = fb_hotkeys_create();
    }

    if (cli_lib[0] && fb::dir_exists(cli_lib)) {
        scan_folder_recursive(app, cli_lib, L"Local", 0);
        rebuild_filter(app);
    } else {
        load_library(app);
    }

    if (!start_tray) {
        ShowWindow(app.hwnd, SW_SHOW);
        UpdateWindow(app.hwnd);
    } else {
        app.window_hidden = true;
    }

    // Resume last wallpaper on startup (skipped in --gui-smoke).
    if (!app.gui_smoke && app.settings.last_wallpaper[0] &&
        (fb::file_exists(app.settings.last_wallpaper) || fb::dir_exists(app.settings.last_wallpaper))) {
        launch_worker(app, app.settings.last_wallpaper, false);
    }

    int smoke_frames = 0;
    while (!app.quit_requested) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) { app.quit_requested = true; break; }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (app.quit_requested) break;

        if (app.tray) {
            FbTrayCmd tc = fb_tray_poll(app.tray);
            if (tc == FB_TRAY_CMD_OPEN_UI) restore_from_tray(app);
            else if (tc == FB_TRAY_CMD_TOGGLE_PAUSE) {
                app.active_state.paused = !app.active_state.paused;
                sync_state_file(app);
                fb_tray_set_state(app.tray, app.active_state.paused != 0, app.active_state.adj.muted != 0, false);
                app.dirty = true;
            } else if (tc == FB_TRAY_CMD_TOGGLE_MUTE) {
                app.active_state.adj.muted = !app.active_state.adj.muted;
                sync_state_file(app);
                fb_tray_set_state(app.tray, app.active_state.paused != 0, app.active_state.adj.muted != 0, false);
                app.dirty = true;
            } else if (tc == FB_TRAY_CMD_NEXT_WALLPAPER) {
                next_wallpaper(app);
            } else if (tc == FB_TRAY_CMD_EXIT) {
                app.quit_requested = true;
                break;
            }
        }
        if (app.hotkeys) {
            int32_t hk = fb_hotkeys_poll(app.hotkeys);
            if (hk == 1) { app.active_state.paused = !app.active_state.paused; sync_state_file(app); app.dirty = true; }
            else if (hk == 2) { app.active_state.adj.muted = !app.active_state.adj.muted; sync_state_file(app); app.dirty = true; }
            else if (hk == 3) { next_wallpaper(app); }
        }
        if (app.trial_active && GetTickCount() >= app.trial_end_ms) {
            app.trial_active = false;
            if (app.trial_prev_path[0]) launch_worker(app, app.trial_prev_path, false);
            else stop_worker(app);
            set_status(app, L"Trial ended — reverted");
        }
        if (!app.window_hidden && (app.dirty || app.trial_active || app.screen == Screen::NowPlaying)) {
            app.anim_t += 0.016f;
            paint_app(app);
        }
        if (app.gui_smoke) {
            ++smoke_frames;
            if (smoke_frames >= 3) break;
        }
        Sleep(app.window_hidden ? 50u : 16u);
    }

    cleanup_app(app);
    g_app = nullptr;
    if (single_mtx) CloseHandle(single_mtx);
    return 0;
}
