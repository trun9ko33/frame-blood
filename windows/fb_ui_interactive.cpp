// frame-blood v0.3.2 native Windows interactive Manager UI.
// Zero WebView2 / zero Chromium — pure Direct2D + DirectWrite + WIC + Win32 + WinHTTP.
// Matches frame-rust's 3-pane modern dark workflow (Sidebar, Search/Filter Grid, Right Inspector,
// Discover, Now Playing, Displays, Settings, Try 60s, Tray + Close-to-Tray, Ctrl+Alt+P/M/N).

#include "fb_ui_shared.hpp"
#include "fb_discover.hpp"
#include "desktop_win.h"
#include "winhttp_win.h"

#include <algorithm>
#include <string>
#include <vector>

#include <d2d1.h>
#include <dwrite.h>
#include <wincodec.h>
#include <dwmapi.h>
#include <commdlg.h>
#include <shellapi.h>
#include <shlobj.h>

namespace {

constexpr UINT WM_FB_DISC_THUMB = WM_APP + 6;

static LONG g_ready_seq = 0;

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
    HIT_DISC_PROV_BASE = 260,  // +0..4 providers
    HIT_DISC_SEARCH_BOX = 270,
    HIT_DISC_SEARCH_BTN,
    HIT_DISC_SORT,
    HIT_DISC_RES,
    HIT_DISC_HIDE_ANIME,
    HIT_DISC_PREV,
    HIT_DISC_NEXT,
    HIT_DISC_RETRY,
    HIT_DISC_INSP_ACTION,
    HIT_DISC_INSP_SOURCE,
    HIT_DISC_DL_BASE = 2000,   // +discover item index (card quick download)
    HIT_DISC_CARD_BASE = 2200, // +discover item index (card select)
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

struct DiscUiItem {
    wchar_t       id[80] = {};
    wchar_t       source[24] = {};
    wchar_t       title[200] = {};
    wchar_t       description[420] = {};
    wchar_t       preview_url[1024] = {};
    wchar_t       download_url[1024] = {};
    wchar_t       source_url[1024] = {};
    wchar_t       author[96] = {};
    wchar_t       license[96] = {};
    wchar_t       wtype[16] = {};
    wchar_t       resolution[32] = {};
    wchar_t       tags[256] = {};
    uint64_t      file_size_bytes = 0;
    bool          installed = false;
    bool          video = false;
    ID2D1Bitmap  *bmp = nullptr;
    int           thumb_state = 0; // 0 none, 1 fetching, 2 ready, 3 failed
    uint32_t      thumb_gen = 0;
};

struct DiscProvState {
    wchar_t       query[128] = {};
    int           sort_idx = 0;
    int           res_idx = 0;
    bool          hide_anime = false;
    int           page = 1;
    int           total_pages = 1;
    uint64_t      total_count = 0;
    bool          loading = false;
    bool          loaded = false;
    wchar_t       error[256] = {};
    DiscUiItem   *items = nullptr;
    int           count = 0;
    uint32_t      gen = 0;
    float         scroll_y = 0.0f;
    float         max_scroll_y = 0.0f;
};

struct DiscDlShared {
    LONG          refs = 1;
    LONG          active = 0;
    LONG          stage = 0;    // 0 connecting, 1 downloading, 2 saving
    LONG          percent = 0;
    LONG64        downloaded = 0;
    LONG64        total = 0;
    wchar_t       id[80] = {};
    wchar_t       title[200] = {};
};

void disc_dl_addref(DiscDlShared *s) { if (s) InterlockedIncrement(&s->refs); }
void disc_dl_release(DiscDlShared *s) {
    if (!s) return;
    if (InterlockedDecrement(&s->refs) == 0) delete s;
}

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
    ActiveWorker            workers[8] = {};
    int                     worker_count = 0;
    wchar_t                 active_path[MAX_PATH * 2] = {};

    // App state
    Theme                   theme;
    fb::AppSettings         settings;
    fb::ActiveState         active_state;
    Screen                  screen = Screen::Library;
    fb::MediaType           filter = fb::MediaType::All;
    wchar_t                 search[128] = {};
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

    // Discover: 5 external providers (Wallhaven/NASA/Wikimedia/MotionBGs/Wallsflow)
    DiscProvState           disc[5] = {};
    int                     disc_sel = -1;
    int                     disc_pending_select = -1;
    int                     disc_pending_download = -1;
    DiscDlShared           *disc_dl = nullptr;
    IDWriteTextFormat      *fmt_wrap = nullptr;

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
                size_t plen = 0;
                uint8_t *praw = fb::read_file_all(proj, &plen, 262144);
                char title8[260] = {}, type8[32] = {}, file8[260] = {}, prev8[260] = {};
                if (praw) {
                    fb::json_get_string((const char *)praw, "title", title8, sizeof(title8));
                    fb::json_get_string((const char *)praw, "type", type8, sizeof(type8));
                    fb::json_get_string((const char *)praw, "file", file8, sizeof(file8));
                    fb::json_get_string((const char *)praw, "preview", prev8, sizeof(prev8));
                    free(praw);
                }
                wchar_t titlew[200] = {}, prevw[MAX_PATH * 2] = {};
                if (title8[0]) fb::utf8_to_w(title8, titlew, 200);
                if (prev8[0]) {
                    wchar_t pw[MAX_PATH] = {};
                    fb::utf8_to_w(prev8, pw, MAX_PATH);
                    swprintf(prevw, MAX_PATH * 2, L"%s\\%s", full, pw);
                    if (!fb::file_exists(prevw)) prevw[0] = L'\0';
                }
                if (!prevw[0]) {
                    swprintf(prevw, MAX_PATH * 2, L"%s\\preview.jpg", full);
                    if (!fb::file_exists(prevw)) {
                        swprintf(prevw, MAX_PATH * 2, L"%s\\preview.png", full);
                        if (!fb::file_exists(prevw)) prevw[0] = L'\0';
                    }
                }
                bool added_media = false;
                if (file8[0]) {
                    wchar_t fw[260] = {}, media[MAX_PATH * 2] = {};
                    fb::utf8_to_w(file8, fw, 260);
                    swprintf(media, MAX_PATH * 2, L"%s\\%s", full, fw);
                    if (fb::file_exists(media)) {
                        fb::MediaType mt = (strcmp(type8, "image") == 0)
                                               ? fb::MediaType::Image
                                               : fb::detect_media_type(media);
                        add_library_item(app, media, titlew[0] ? titlew : fd.cFileName, prevw, source, mt);
                        added_media = true;
                    }
                }
                if (!added_media) {
                    add_library_item(app, full, titlew[0] ? titlew : fd.cFileName, prevw, source, fb::MediaType::Scene);
                }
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
    for (int i = 0; i < app.worker_count; ++i) {
        ActiveWorker &w = app.workers[i];
        if (w.proc) {
            if (w.hwnd) PostMessageW(w.hwnd, fb::WM_FB_STOP, 0, 0);
            if (WaitForSingleObject(w.proc, 400) == WAIT_TIMEOUT) {
                TerminateProcess(w.proc, 0);
            }
            CloseHandle(w.proc);
            w.proc = nullptr;
        }
        w.pid = 0;
        w.hwnd = nullptr;
        w.path[0] = L'\0';
    }
    app.worker_count = 0;
    app.active_path[0] = L'\0';
    app.active_idx = -1;
}

void sync_state_file(const UiApp &app) {
    fb::write_active_state(app.state_path, app.active_state);
}

static bool spawn_worker_process(UiApp &app, const wchar_t *worker_exe, const wchar_t *path,
                                 const wchar_t *mon_arg, ActiveWorker &out) {
    wchar_t ev_name[128];
    swprintf(ev_name, 128, L"Local\\fb-ready-%lu-%lu-%ld",
             (unsigned long)GetCurrentProcessId(), (unsigned long)GetTickCount(),
             (long)InterlockedIncrement(&g_ready_seq));
    void *ev = fb_ready_event_create(ev_name);

    wchar_t cmd[MAX_PATH * 6];
    swprintf(cmd, MAX_PATH * 6,
             L"\"%s\" \"%s\" --fps %d %s --state-file \"%s\" --ready-event \"%s\"",
             worker_exe, path, app.settings.fps, mon_arg, app.state_path, ev_name);

    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi = {};
    if (!CreateProcessW(worker_exe, cmd, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
        if (ev) fb_ready_event_close(ev);
        return false;
    }
    if (app.job) fb_job_assign_process(app.job, pi.hProcess);
    CloseHandle(pi.hThread);

    // Zero-gap overlap handoff: keep the previous worker(s) visible until frame 1 is presented.
    if (ev) {
        fb_ready_event_wait(ev, 5000u);
        fb_ready_event_close(ev);
    }
    out.pid = pi.dwProcessId;
    out.proc = pi.hProcess;
    out.hwnd = nullptr;
    fb::wcopy(out.path, MAX_PATH * 2, path);
    return true;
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

    // Display modes: 0 = Per-Display (selected monitor), 1 = Both Screens (one worker per
    // monitor, each fitted to its own resolution), 2 = Span (one window over the desktop).
    const bool span = (app.settings.span_mode == 2) || app.mon_count == 0;
    RECT targets[8] = {};
    int target_count = 0;
    if (!span) {
        if (app.settings.span_mode == 1) {
            for (int i = 0; i < app.mon_count && target_count < 8; ++i) {
                targets[target_count++] = app.monitors[i].rc;
            }
        } else {
            int sel = app.selected_mon;
            if (sel < 0 || sel >= app.mon_count) sel = 0;
            targets[target_count++] = app.monitors[sel].rc;
        }
    }

    ActiveWorker fresh[8] = {};
    int fresh_count = 0;
    if (span) {
        if (spawn_worker_process(app, worker_exe, path, L"--span", fresh[0])) fresh_count = 1;
    } else {
        for (int i = 0; i < target_count; ++i) {
            wchar_t mon_arg[128];
            const RECT &r = targets[i];
            swprintf(mon_arg, 128, L"--monitor %ld,%ld,%ld,%ld",
                     r.left, r.top, r.right - r.left, r.bottom - r.top);
            if (spawn_worker_process(app, worker_exe, path, mon_arg, fresh[fresh_count])) ++fresh_count;
        }
    }
    if (fresh_count == 0) {
        set_status(app, L"Failed to launch frame-blood-worker.exe");
        return false;
    }

    // All new workers already rendered frame 1: retire the previous set (zero-gap handoff).
    for (int i = 0; i < app.worker_count; ++i) {
        if (app.workers[i].proc) {
            TerminateProcess(app.workers[i].proc, 0);
            CloseHandle(app.workers[i].proc);
        }
    }
    app.worker_count = fresh_count;
    for (int i = 0; i < fresh_count; ++i) app.workers[i] = fresh[i];
    fb::wcopy(app.active_path, MAX_PATH * 2, path);

    if (app.settings.sync_static_wp && fb::detect_media_type(path) == fb::MediaType::Image) {
        if (span || app.settings.span_mode == 1) {
            for (int i = 0; i < app.mon_count; ++i) {
                const RECT &r = app.monitors[i].rc;
                fb_desktop_set_monitor_wallpaper(r.left, r.top, r.right, r.bottom, path, span);
            }
        } else {
            int sel = app.selected_mon;
            if (sel < 0 || sel >= app.mon_count) sel = 0;
            const RECT &r = app.monitors[sel].rc;
            fb_desktop_set_monitor_wallpaper(r.left, r.top, r.right, r.bottom, path, false);
        }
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
    for (int p = 0; p < 5; ++p) {
        for (int i = 0; i < app.disc[p].count; ++i) {
            safe_release(app.disc[p].items[i].bmp);
            app.disc[p].items[i].thumb_state = 0;
        }
    }
}

void release_render_resources(UiApp &app) {
    release_all_bitmaps(app);
    safe_release(app.brush);
    safe_release(app.rt);
}

UINT ui_px_to_dip(const UiApp &app, int px) {
    float d = (float)px / (app.dpi_scale > 0.0f ? app.dpi_scale : 1.0f);
    UINT v = (UINT)(d + 0.4999f);
    return v > 0 ? v : 1u;
}

bool ensure_render_resources(UiApp &app) {
    if (app.rt && app.brush) return true;
    if (!app.d2d_factory || !app.hwnd) return false;
    RECT rc = {};
    GetClientRect(app.hwnd, &rc);
    UINT w = ui_px_to_dip(app, rc.right - rc.left);
    UINT h = ui_px_to_dip(app, rc.bottom - rc.top);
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

// ---- Discover: 5 keyless external sources (ported from frame-rust sources.rs) ----

const wchar_t *const kDiscSortKeys[5]   = { L"toplist", L"views", L"favorites", L"date_added", L"random" };
const wchar_t *const kDiscSortLabels[5] = { L"Top List", L"Most Views", L"Most Favorited", L"Latest", L"Random" };
const wchar_t *const kDiscResValues[4]  = { L"", L"1920x1080", L"2560x1440", L"3840x2160" };
const wchar_t *const kDiscResLabels[4]  = { L"Any", L"1080p+", L"1440p+", L"4K+" };

void disc_free_items(DiscProvState &st) {
    for (int i = 0; i < st.count; ++i) safe_release(st.items[i].bmp);
    free(st.items);
    st.items = nullptr;
    st.count = 0;
    st.scroll_y = 0.0f;
    st.max_scroll_y = 0.0f;
}

std::wstring disc_safe_name(const wchar_t *s) {
    std::wstring out;
    for (size_t i = 0; s && s[i] && out.size() < 64; ++i) {
        wchar_t c = s[i];
        if ((c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9') ||
            c == L'-' || c == L'_') {
            out.push_back(c);
        } else {
            out.push_back(L'-');
        }
    }
    return out;
}

// Decodes an image file (JPEG/PNG/WebP/GIF/BMP) into a D2D bitmap scaled to fit max_w x max_h.
ID2D1Bitmap *load_bitmap_from_file(UiApp &app, const wchar_t *path, uint32_t max_w, uint32_t max_h) {
    if (!app.wic || !app.rt || !path || !path[0]) return nullptr;
    IWICBitmapDecoder *dec = nullptr;
    if (FAILED(app.wic->CreateDecoderFromFilename(path, nullptr, GENERIC_READ,
                                                  WICDecodeMetadataCacheOnDemand, &dec)) || !dec) {
        return nullptr;
    }
    ID2D1Bitmap *out = nullptr;
    IWICBitmapFrameDecode *frame = nullptr;
    if (SUCCEEDED(dec->GetFrame(0, &frame)) && frame) {
        UINT fw = 0, fh = 0;
        frame->GetSize(&fw, &fh);
        if (fw > 0 && fh > 0) {
            UINT tw = max_w, th = max_h;
            if ((uint64_t)fw * th > (uint64_t)fh * tw) th = (UINT)((uint64_t)fh * tw / fw);
            else tw = (UINT)((uint64_t)fw * th / fh);
            if (tw < 1) tw = 1;
            if (th < 1) th = 1;
            IWICBitmapScaler *scaler = nullptr;
            IWICFormatConverter *conv = nullptr;
            if (SUCCEEDED(app.wic->CreateBitmapScaler(&scaler)) &&
                SUCCEEDED(scaler->Initialize(frame, tw, th, WICBitmapInterpolationModeFant)) &&
                SUCCEEDED(app.wic->CreateFormatConverter(&conv)) &&
                SUCCEEDED(conv->Initialize(scaler, GUID_WICPixelFormat32bppPBGRA,
                                           WICBitmapDitherTypeNone, nullptr, 0.0,
                                           WICBitmapPaletteTypeMedianCut))) {
                size_t bytes = (size_t)tw * (size_t)th * 4u;
                uint8_t *buf = (uint8_t *)malloc(bytes);
                if (buf && SUCCEEDED(conv->CopyPixels(nullptr, tw * 4u, (UINT)bytes, buf))) {
                    D2D1_BITMAP_PROPERTIES props = D2D1::BitmapProperties(
                        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
                    app.rt->CreateBitmap(D2D1::SizeU(tw, th), buf, tw * 4u, &props, &out);
                }
                free(buf);
            }
            safe_release(conv);
            safe_release(scaler);
        }
        safe_release(frame);
    }
    safe_release(dec);
    return out;
}

struct DiscFetchReq {
    HWND hwnd = nullptr;
    int provider = 0;
    uint32_t gen = 0;
    fb::disc::Query query;
    std::wstring downloads_root;
};

struct DiscFetchReply {
    int provider = 0;
    uint32_t gen = 0;
    fb::disc::PageResult page;
};

DWORD WINAPI disc_fetch_worker(LPVOID param) {
    DiscFetchReq *req = (DiscFetchReq *)param;
    DiscFetchReply *rep = new DiscFetchReply();
    rep->provider = req->provider;
    rep->gen = req->gen;
    std::vector<std::string> installed = fb::disc::list_installed(req->downloads_root);
    rep->page = fb::disc::fetch_page(req->query, installed);
    if (!PostMessageW(req->hwnd, fb::WM_FB_DISCOVER, (WPARAM)req->provider, (LPARAM)rep)) delete rep;
    delete req;
    return 0;
}

struct DiscThumbReq {
    HWND hwnd = nullptr;
    int provider = 0;
    uint32_t gen = 0;
    int index = 0;
    std::string url;
    std::wstring cache_path;
};

struct DiscThumbReply {
    int provider = 0;
    uint32_t gen = 0;
    int index = 0;
    bool ok = false;
    std::wstring cache_path;
};

DWORD WINAPI disc_thumb_worker(LPVOID param) {
    DiscThumbReq *req = (DiscThumbReq *)param;
    bool ok = false;
    if (fb::file_exists(req->cache_path.c_str())) {
        ok = true;
    } else if (!req->url.empty()) {
        FbHttpResponse resp = {};
        if (fb_http_get_https(req->url.c_str(), L"Accept: image/*", 2u * 1024u * 1024u,
                              15000u, &resp) &&
            resp.status_code == 200u && resp.body && resp.body_len > 0) {
            ok = fb::write_file_atomic(req->cache_path.c_str(), resp.body, resp.body_len);
        }
        fb_http_response_free(&resp);
    }
    DiscThumbReply *rep = new DiscThumbReply();
    rep->provider = req->provider;
    rep->gen = req->gen;
    rep->index = req->index;
    rep->ok = ok;
    rep->cache_path = req->cache_path;
    if (!PostMessageW(req->hwnd, WM_FB_DISC_THUMB, 0, (LPARAM)rep)) delete rep;
    delete req;
    return 0;
}

void disc_request_thumb(UiApp &app, int provider, int index) {
    if (provider < 0 || provider >= 5) return;
    DiscProvState &st = app.disc[provider];
    if (index < 0 || index >= st.count) return;
    DiscUiItem &it = st.items[index];
    if (it.thumb_state != 0 || !it.preview_url[0]) return;
    it.thumb_state = 1;

    wchar_t dir[MAX_PATH * 2];
    swprintf(dir, MAX_PATH * 2, L"%s\\cache\\thumbs", app.local_dir);
    fb::ensure_dir_recursive(dir);
    std::wstring safe = disc_safe_name(it.id);
    wchar_t cache[MAX_PATH * 2];
    swprintf(cache, MAX_PATH * 2, L"%s\\%s.img", dir, safe.c_str());

    DiscThumbReq *req = new DiscThumbReq();
    req->hwnd = app.hwnd;
    req->provider = provider;
    req->gen = st.gen;
    req->index = index;
    req->url = fb::disc::narrow(it.preview_url);
    req->cache_path = cache;
    HANDLE th = CreateThread(nullptr, 0, disc_thumb_worker, req, 0, nullptr);
    if (th) CloseHandle(th);
    else { delete req; it.thumb_state = 3; }
}

void disc_trigger_fetch(UiApp &app) {
    if (app.disc_provider < 0 || app.disc_provider >= 5) return;
    DiscProvState &st = app.disc[app.disc_provider];
    if (st.loading) return;
    st.loading = true;
    st.error[0] = L'\0';
    st.gen++;

    fb::disc::Query q;
    q.provider = app.disc_provider;
    std::string sq = fb::disc::narrow(st.query);
    q.search = sq;
    if (q.provider == fb::disc::Wallhaven) {
        q.sort = fb::disc::narrow(kDiscSortKeys[st.sort_idx % 5]);
        q.resolution = fb::disc::narrow(kDiscResValues[st.res_idx % 4]);
        q.hide_anime = st.hide_anime;
    }
    q.page = st.page < 1 ? 1 : st.page;
    q.request = st.gen;

    DiscFetchReq *req = new DiscFetchReq();
    req->hwnd = app.hwnd;
    req->provider = app.disc_provider;
    req->gen = st.gen;
    req->query = q;
    req->downloads_root = app.downloads_dir;
    HANDLE th = CreateThread(nullptr, 0, disc_fetch_worker, req, 0, nullptr);
    if (th) CloseHandle(th);
    else { delete req; st.loading = false; }

    wchar_t msg[128];
    swprintf(msg, 128, L"Fetching %s...", fb::disc::provider_label(app.disc_provider));
    set_status(app, msg);
    app.dirty = true;
}

void disc_primary_action(UiApp &app, int prov, int idx);

void disc_apply_page(UiApp &app, DiscFetchReply *rep) {
    if (!rep) return;
    if (rep->provider < 0 || rep->provider >= 5) { delete rep; return; }
    DiscProvState &st = app.disc[rep->provider];
    if (rep->gen != st.gen) { delete rep; return; } // answer to an older request

    disc_free_items(st);
    st.loading = false;
    st.loaded = true;
    st.page = rep->page.page < 1 ? 1 : rep->page.page;
    st.total_pages = rep->page.total_pages < 1 ? 1 : rep->page.total_pages;
    st.total_count = rep->page.total_count;
    std::wstring errw = fb::disc::widen(rep->page.error);
    fb::wcopy(st.error, 256, errw.c_str());

    int n = (int)rep->page.items.size();
    if (n > 60) n = 60;
    if (n > 0) {
        st.items = (DiscUiItem *)calloc((size_t)n, sizeof(DiscUiItem));
        if (st.items) {
            auto setw = [](wchar_t *dst, size_t cap, const std::string &src) {
                std::wstring w = fb::disc::widen(src);
                fb::wcopy(dst, cap, w.c_str());
            };
            for (int i = 0; i < n; ++i) {
                const fb::disc::Item &src = rep->page.items[(size_t)i];
                DiscUiItem &dst = st.items[st.count++];
                setw(dst.id, 80, src.id);
                setw(dst.source, 24, src.source);
                setw(dst.title, 200, src.title);
                setw(dst.description, 420, src.description);
                setw(dst.preview_url, 1024, src.preview_url);
                setw(dst.download_url, 1024, src.download_url);
                setw(dst.source_url, 1024, src.source_url);
                setw(dst.author, 96, src.author);
                setw(dst.license, 96, src.license);
                setw(dst.wtype, 16, src.wallpaper_type);
                setw(dst.resolution, 32, src.resolution);
                dst.file_size_bytes = src.file_size_bytes;
                dst.installed = src.installed;
                dst.video = _wcsicmp(dst.wtype, L"Video") == 0;
                dst.thumb_state = 0;
                std::wstring joined;
                for (size_t t = 0; t < src.tags.size() && joined.size() < 110; ++t) {
                    if (t) joined += L"|";
                    joined += fb::disc::widen(src.tags[t]);
                }
                fb::wcopy(dst.tags, 256, joined.c_str());
            }
        }
    }
    if (rep->provider == app.disc_provider) {
        app.disc_sel = -1;
        wchar_t msg[160];
        if (st.error[0]) swprintf(msg, 160, L"Discover: %s", st.error);
        else swprintf(msg, 160, L"Discover: %d item(s), page %d/%d", st.count, st.page, st.total_pages);
        set_status(app, msg);
        if (app.disc_pending_select >= 0 && app.disc_pending_select < st.count) {
            app.disc_sel = app.disc_pending_select;
        }
        int want_dl = app.disc_pending_download;
        app.disc_pending_select = -1;
        app.disc_pending_download = -1;
        if (want_dl >= 0 && want_dl < st.count) {
            app.disc_sel = want_dl;
            disc_primary_action(app, app.disc_provider, want_dl);
        }
    }
    delete rep;
    app.dirty = true;
}

bool disc_find_installed_media(const UiApp &app, const wchar_t *id, wchar_t *out_media, wchar_t *out_title) {
    if (!id || !id[0]) return false;
    std::wstring folder = fb::disc::item_folder(app.downloads_dir, fb::disc::narrow(id));
    wchar_t proj[MAX_PATH * 2];
    swprintf(proj, MAX_PATH * 2, L"%s\\project.json", folder.c_str());
    size_t len = 0;
    uint8_t *raw = fb::read_file_all(proj, &len, 65536);
    if (!raw) return false;
    char file8[260] = {}, title8[260] = {};
    fb::json_get_string((const char *)raw, "file", file8, sizeof(file8));
    fb::json_get_string((const char *)raw, "title", title8, sizeof(title8));
    free(raw);
    if (!file8[0]) return false;
    wchar_t fw[260] = {}, tw[200] = {};
    fb::utf8_to_w(file8, fw, 260);
    fb::utf8_to_w(title8, tw, 200);
    swprintf(out_media, MAX_PATH * 2, L"%s\\%s", folder.c_str(), fw);
    if (out_title) fb::wcopy(out_title, 200, tw[0] ? tw : id);
    return fb::file_exists(out_media);
}

void disc_progress_bridge(const fb::disc::Progress &p, void *user) {
    DiscDlShared *s = (DiscDlShared *)user;
    if (!s) return;
    LONG stage = 0;
    if (p.stage == "downloading") stage = 1;
    else if (p.stage == "saving") stage = 2;
    InterlockedExchange(&s->stage, stage);
    InterlockedExchange(&s->percent, p.percent);
    InterlockedExchange64(&s->downloaded, (LONG64)p.downloaded);
    InterlockedExchange64(&s->total, (LONG64)p.total);
}

struct DiscDownloadReq {
    HWND hwnd = nullptr;
    fb::disc::Item item;
    std::wstring downloads_root;
    DiscDlShared *shared = nullptr;
};

struct DiscDownloadReply {
    fb::disc::DownloadResult result;
    fb::disc::Item item;
};

DWORD WINAPI disc_download_worker(LPVOID param) {
    DiscDownloadReq *req = (DiscDownloadReq *)param;
    DiscDownloadReply *rep = new DiscDownloadReply();
    rep->item = req->item;
    fb::disc::download_item(req->item, req->downloads_root, rep->result,
                            disc_progress_bridge, req->shared);
    InterlockedExchange(&req->shared->active, 0);
    if (!PostMessageW(req->hwnd, fb::WM_FB_DOWNLOAD, 0, (LPARAM)rep)) delete rep;
    disc_dl_release(req->shared);
    delete req;
    return 0;
}

void disc_start_download(UiApp &app, int prov, int idx) {
    if (prov < 0 || prov >= 5) return;
    DiscProvState &st = app.disc[prov];
    if (idx < 0 || idx >= st.count) return;
    DiscUiItem &ui = st.items[idx];
    if (ui.installed) return;

    if (!app.disc_dl) app.disc_dl = new DiscDlShared();
    DiscDlShared *sh = app.disc_dl;
    if (InterlockedCompareExchange(&sh->active, 1, 0) != 0) {
        set_status(app, L"A download is already running, please wait...");
        return;
    }
    InterlockedExchange(&sh->stage, 0);
    InterlockedExchange(&sh->percent, 0);
    InterlockedExchange64(&sh->downloaded, 0);
    InterlockedExchange64(&sh->total, (LONG64)ui.file_size_bytes);
    fb::wcopy(sh->id, 80, ui.id);
    fb::wcopy(sh->title, 200, ui.title);

    fb::disc::Item item;
    item.id = fb::disc::narrow(ui.id);
    item.source = fb::disc::narrow(ui.source);
    item.title = fb::disc::narrow(ui.title);
    item.description = fb::disc::narrow(ui.description);
    item.preview_url = fb::disc::narrow(ui.preview_url);
    item.download_url = fb::disc::narrow(ui.download_url);
    item.source_url = fb::disc::narrow(ui.source_url);
    item.author = fb::disc::narrow(ui.author);
    item.license = fb::disc::narrow(ui.license);
    item.wallpaper_type = fb::disc::narrow(ui.wtype);
    item.resolution = fb::disc::narrow(ui.resolution);
    item.file_size_bytes = ui.file_size_bytes;
    {
        std::wstring tags = ui.tags;
        size_t start = 0;
        while (start <= tags.size()) {
            size_t bar = tags.find(L'|', start);
            std::wstring one = tags.substr(start, bar == std::wstring::npos ? std::wstring::npos : bar - start);
            if (!one.empty()) item.tags.push_back(fb::disc::narrow(one));
            if (bar == std::wstring::npos) break;
            start = bar + 1;
        }
    }

    DiscDownloadReq *req = new DiscDownloadReq();
    req->hwnd = app.hwnd;
    req->item = item;
    req->downloads_root = app.downloads_dir;
    req->shared = sh;
    disc_dl_addref(sh);
    HANDLE th = CreateThread(nullptr, 0, disc_download_worker, req, 0, nullptr);
    if (th) {
        CloseHandle(th);
    } else {
        disc_dl_release(sh);
        InterlockedExchange(&sh->active, 0);
        delete req;
        set_status(app, L"Failed to start download");
        return;
    }
    wchar_t msg[128];
    swprintf(msg, 128, L"Downloading: %s", ui.title);
    set_status(app, msg);
    app.dirty = true;
}

void disc_primary_action(UiApp &app, int prov, int idx) {
    if (prov < 0 || prov >= 5) return;
    DiscProvState &st = app.disc[prov];
    if (idx < 0 || idx >= st.count) return;
    DiscUiItem &ui = st.items[idx];
    if (_wcsicmp(ui.source, L"wallsflow") == 0) {
        if (ui.source_url[0]) ShellExecuteW(app.hwnd, L"open", ui.source_url, nullptr, nullptr, SW_SHOWNORMAL);
        return;
    }
    wchar_t media[MAX_PATH * 2] = {}, title[200] = {};
    if (disc_find_installed_media(app, ui.id, media, title)) {
        ui.installed = true;
        launch_worker(app, media, false);
        set_status(app, L"Applied installed wallpaper!");
        return;
    }
    disc_start_download(app, prov, idx);
}

void disc_on_enter(UiApp &app) {
    if (app.disc_provider < 0 || app.disc_provider >= 5) app.disc_provider = 0;
    DiscProvState &st = app.disc[app.disc_provider];
    if (!st.loaded && !st.loading) disc_trigger_fetch(app);
}

bool disc_is_same_downloading(const UiApp &app, const DiscUiItem &it) {
    return app.disc_dl && app.disc_dl->active && _wcsicmp(app.disc_dl->id, it.id) == 0;
}

void paint_discover(UiApp &app, float main_x, float main_w, float top_h, float H) {
    if (app.disc_provider < 0 || app.disc_provider >= 5) app.disc_provider = 0;
    DiscProvState &st = app.disc[app.disc_provider];
    const float px = main_x + 18.0f;
    const float py = top_h + 12.0f;
    const float content_w = main_w - 36.0f;

    // Provider tabs
    const float gap = 6.0f;
    float pw = (content_w - gap * 4.0f) / 5.0f;
    if (pw > 150.0f) pw = 150.0f;
    if (pw < 80.0f) pw = 80.0f;
    for (int i = 0; i < 5; ++i) {
        bool on = (app.disc_provider == i);
        draw_button(app, D2D1::RectF(px + i * (pw + gap), py, px + i * (pw + gap) + pw, py + 30.0f),
                    fb::disc::provider_label(i), HIT_DISC_PROV_BASE + i,
                    on ? app.theme.accent : app.theme.card,
                    on ? D2D1::ColorF(0xffffff) : app.theme.muted, !on, 7.0f);
    }

    // Search / filter row
    const float ry = py + 40.0f;
    const bool wallsflow = (app.disc_provider == fb::disc::Wallsflow);
    if (!wallsflow) {
        D2D1_RECT_F dq = D2D1::RectF(px, ry, px + 280.0f, ry + 32.0f);
        draw_round_rect(app, dq, 8.0f, app.theme.card, true,
                        (app.focus_box == 2) ? app.theme.accent : app.theme.border);
        static const wchar_t *kHints[5] = {
            L"Search Wallhaven (empty = top list)...", L"Search NASA videos (timelapse)...",
            L"Search Wikimedia videos (empty = curated loops)...", L"Search MotionBGs...", L""
        };
        const wchar_t *hint = kHints[app.disc_provider];
        draw_text(app, st.query[0] ? st.query : hint, app.fmt_small,
                  D2D1::RectF(px + 12.0f, ry, px + 270.0f, ry + 32.0f),
                  st.query[0] ? app.theme.text : app.theme.muted);
        push_hit(app, dq, HIT_DISC_SEARCH_BOX);
        draw_button(app, D2D1::RectF(px + 288.0f, ry, px + 384.0f, ry + 32.0f),
                    st.loading ? L"..." : L"Search", HIT_DISC_SEARCH_BTN,
                    app.theme.accent, D2D1::ColorF(0xffffff), false, 7.0f);
        if (app.disc_provider == fb::disc::Wallhaven) {
            float ox = px + 394.0f;
            wchar_t sort_lbl[64];
            swprintf(sort_lbl, 64, L"Sort: %s", kDiscSortLabels[st.sort_idx % 5]);
            draw_button(app, D2D1::RectF(ox, ry, ox + 178.0f, ry + 32.0f), sort_lbl, HIT_DISC_SORT,
                        app.theme.card, app.theme.text, true, 7.0f);
            ox += 186.0f;
            wchar_t res_lbl[64];
            swprintf(res_lbl, 64, L"Min: %s", kDiscResLabels[st.res_idx % 4]);
            draw_button(app, D2D1::RectF(ox, ry, ox + 112.0f, ry + 32.0f), res_lbl, HIT_DISC_RES,
                        app.theme.card, app.theme.text, true, 7.0f);
            ox += 120.0f;
            if (ox + 110.0f < px + content_w) {
                draw_button(app, D2D1::RectF(ox, ry, ox + 106.0f, ry + 32.0f), L"Hide Anime", HIT_DISC_HIDE_ANIME,
                            st.hide_anime ? app.theme.accent : app.theme.card,
                            st.hide_anime ? D2D1::ColorF(0xffffff) : app.theme.muted, !st.hide_anime, 7.0f);
            }
        }
    } else {
        draw_text(app, L"Wallsflow is browse-only: pick a wallpaper card and open its page to download it there.",
                  app.fmt_small, D2D1::RectF(px, ry, px + content_w, ry + 32.0f), app.theme.muted);
    }

    // Info line + pager
    const float ny = ry + 40.0f;
    draw_text(app, st.loading ? L"Loading..." : (st.error[0] ? st.error : fb::disc::provider_note(app.disc_provider)),
              app.fmt_small, D2D1::RectF(px, ny, px + content_w - 340.0f, ny + 22.0f),
              st.error[0] ? app.theme.danger : app.theme.muted);
    if (st.loaded) {
        float nx = px + content_w - 332.0f;
        draw_button(app, D2D1::RectF(nx, ny, nx + 56.0f, ny + 22.0f), L"< Prev", HIT_DISC_PREV,
                    app.theme.card, st.page > 1 ? app.theme.text : app.theme.muted, true, 6.0f);
        wchar_t page_lbl[80];
        swprintf(page_lbl, 80, L"Page %d / %d", st.page, st.total_pages < 1 ? 1 : st.total_pages);
        draw_text(app, page_lbl, app.fmt_small, D2D1::RectF(nx + 62.0f, ny, nx + 174.0f, ny + 22.0f), app.theme.text);
        draw_button(app, D2D1::RectF(nx + 180.0f, ny, nx + 248.0f, ny + 22.0f), L"Next >", HIT_DISC_NEXT,
                    app.theme.card, st.page < st.total_pages ? app.theme.text : app.theme.muted, true, 6.0f);
        wchar_t cnt_lbl[80];
        if (st.total_count > 0) swprintf(cnt_lbl, 80, L"%llu found", (unsigned long long)st.total_count);
        else swprintf(cnt_lbl, 80, L"%d on page", st.count);
        draw_text(app, cnt_lbl, app.fmt_small, D2D1::RectF(nx + 254.0f, ny, px + content_w, ny + 22.0f), app.theme.muted);
    }

    const float gy = ny + 30.0f;
    app.rt->PushAxisAlignedClip(D2D1::RectF(main_x, gy, main_x + main_w, H), D2D1_ANTIALIAS_MODE_ALIASED);

    if (st.loaded && st.count == 0) {
        draw_text(app, st.error[0] ? L"Could not load this source" : L"No wallpapers found", app.fmt_head,
                  D2D1::RectF(px, gy + 20.0f, px + content_w, gy + 48.0f), app.theme.text);
        draw_button(app, D2D1::RectF(px, gy + 58.0f, px + 100.0f, gy + 90.0f), L"Retry", HIT_DISC_RETRY,
                    app.theme.accent, D2D1::ColorF(0xffffff), false, 7.0f);
    } else if (st.count > 0) {
        const float ggap = 12.0f;
        const float avail = content_w - 6.0f;
        int cols = (int)((avail + ggap) / 214.0f);
        if (cols < 2) cols = 2;
        if (cols > 5) cols = 5;
        const float cw = (avail - ggap * (float)(cols - 1)) / (float)cols;
        const float thumb_h = cw * 0.5625f;
        const float ch = thumb_h + 86.0f;
        const int rows = (st.count + cols - 1) / cols;
        const float total_h = rows * (ch + ggap) + 8.0f;
        const float view_h = H - gy - 8.0f;
        st.max_scroll_y = total_h > view_h ? total_h - view_h : 0.0f;
        if (st.scroll_y > st.max_scroll_y) st.scroll_y = st.max_scroll_y;
        if (st.scroll_y < 0.0f) st.scroll_y = 0.0f;

        for (int i = 0; i < st.count; ++i) {
            DiscUiItem &it = st.items[i];
            int col = i % cols, row = i / cols;
            float x = px + col * (cw + ggap);
            float y = gy + 4.0f + row * (ch + ggap) - st.scroll_y;
            if (y + ch < gy + 4.0f || y > H) continue;

            if (!it.bmp && it.thumb_state == 0 && it.preview_url[0]) {
                int inflight = 0;
                for (int k = 0; k < st.count; ++k) if (st.items[k].thumb_state == 1) ++inflight;
                if (inflight < 4) disc_request_thumb(app, app.disc_provider, i);
            }

            bool sel = (app.disc_sel == i);
            bool hov = (app.hovered_hit == HIT_DISC_CARD_BASE + i);
            D2D1_RECT_F cr = D2D1::RectF(x, y, x + cw, y + ch);
            draw_round_rect(app, cr, 10.0f, hov ? app.theme.card_hov : app.theme.card, true,
                            sel ? app.theme.accent : app.theme.border, sel ? 2.0f : 1.0f);
            push_hit(app, cr, HIT_DISC_CARD_BASE + i);

            D2D1_RECT_F trc = D2D1::RectF(x + 6.0f, y + 6.0f, x + cw - 6.0f, y + 6.0f + thumb_h);
            if (it.bmp) {
                app.rt->DrawBitmap(it.bmp, trc, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
            } else {
                draw_round_rect(app, trc, 7.0f, D2D1::ColorF(0.09f, 0.13f, 0.22f, 1.0f));
                const wchar_t *ph = it.thumb_state == 1 ? L"..." : (it.video ? L"VIDEO" : L"IMAGE");
                draw_text(app, ph, app.fmt_center, trc, app.theme.accent);
            }
            draw_round_rect(app, D2D1::RectF(trc.left + 6.0f, trc.top + 6.0f, trc.left + 52.0f, trc.top + 22.0f),
                            8.0f, D2D1::ColorF(0, 0, 0, 0.62f));
            draw_text(app, it.video ? L"Video" : L"Image", app.fmt_small,
                      D2D1::RectF(trc.left + 11.0f, trc.top + 6.0f, trc.left + 52.0f, trc.top + 22.0f),
                      D2D1::ColorF(0xffffff));
            if (it.installed) {
                draw_round_rect(app, D2D1::RectF(trc.right - 68.0f, trc.top + 6.0f, trc.right - 6.0f, trc.top + 22.0f),
                                8.0f, D2D1::ColorF(0.05f, 0.28f, 0.15f, 0.92f));
                draw_text(app, L"Installed", app.fmt_small,
                          D2D1::RectF(trc.right - 64.0f, trc.top + 6.0f, trc.right - 8.0f, trc.top + 22.0f),
                          D2D1::ColorF(0xa7f3d0));
            }

            draw_text(app, it.title, app.fmt_body,
                      D2D1::RectF(x + 10.0f, y + thumb_h + 10.0f, x + cw - 10.0f, y + thumb_h + 28.0f),
                      app.theme.text);
            wchar_t meta[160];
            if (it.resolution[0]) swprintf(meta, 160, L"%s  \u00B7  %s", it.author, it.resolution);
            else swprintf(meta, 160, L"%s", it.author);
            draw_text(app, meta, app.fmt_small,
                      D2D1::RectF(x + 10.0f, y + thumb_h + 28.0f, x + cw - 10.0f, y + thumb_h + 44.0f),
                      app.theme.muted);

            const bool downloading = disc_is_same_downloading(app, it);
            const wchar_t *act = downloading ? L"..." :
                                 (it.installed ? L"Apply" : (_wcsicmp(it.source, L"wallsflow") == 0 ? L"Open Page" : L"Download"));
            draw_button(app, D2D1::RectF(x + 10.0f, y + ch - 32.0f, x + 104.0f, y + ch - 8.0f), act,
                        HIT_DISC_DL_BASE + i,
                        it.installed ? app.theme.ok : app.theme.accent,
                        it.installed ? D2D1::ColorF(0x0b0e14) : D2D1::ColorF(0xffffff), false, 6.0f);
            wchar_t size_lbl[48] = {};
            if (it.file_size_bytes > 0) {
                swprintf(size_lbl, 48, L"%.1f MB", (double)it.file_size_bytes / (1024.0 * 1024.0));
            } else if (wcslen(it.license) <= (size_t)((cw - 124.0f) / 6.6f)) {
                fb::wcopy(size_lbl, 48, it.license);
            }
            if (size_lbl[0]) {
                draw_text(app, size_lbl, app.fmt_small,
                          D2D1::RectF(x + 110.0f, y + ch - 30.0f, x + cw - 8.0f, y + ch - 10.0f),
                          app.theme.muted);
            }
        }
    }
    app.rt->PopAxisAlignedClip();
}

void paint_disc_inspector(UiApp &app, float W, float H, float insp_w) {
    DiscProvState &st = app.disc[app.disc_provider];
    if (app.disc_sel < 0 || app.disc_sel >= st.count) return;
    DiscUiItem &it = st.items[app.disc_sel];

    const float ix = W - insp_w;
    app.brush->SetColor(app.theme.panel);
    app.rt->FillRectangle(D2D1::RectF(ix, 0, W, H), app.brush);
    app.brush->SetColor(app.theme.border);
    app.rt->FillRectangle(D2D1::RectF(ix, 0, ix + 1, H), app.brush);

    const float pad = 16.0f, bw = insp_w - pad * 2.0f;
    D2D1_RECT_F prev = D2D1::RectF(ix + pad, 16, ix + pad + bw, 16 + bw * 0.5625f);
    draw_round_rect(app, prev, 10.0f, app.theme.bg, true, app.theme.border);
    if (!it.bmp && it.preview_url[0] && it.thumb_state == 0) {
        // Selected while its card was scrolled off-screen: request the thumbnail now.
        int inflight = 0;
        for (int k = 0; k < st.count; ++k) if (st.items[k].thumb_state == 1) ++inflight;
        if (inflight < 4) disc_request_thumb(app, app.disc_provider, app.disc_sel);
    }
    if (it.bmp) {
        app.rt->DrawBitmap(it.bmp, prev, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
    } else {
        draw_text(app, it.video ? L"VIDEO" : L"IMAGE", app.fmt_center, prev, app.theme.accent);
    }

    float y = prev.bottom + 10.0f;
    draw_text(app, it.title, app.fmt_head, D2D1::RectF(ix + pad, y, W - pad, y + 24), app.theme.text);
    y += 24.0f;

    // Chips: type, resolution, size
    {
        wchar_t chips[200] = {};
        swprintf(chips, 200, L"%s%s%s%s%s", it.video ? L"Video" : L"Image",
                 it.resolution[0] ? L"  \u00B7  " : L"", it.resolution,
                 it.file_size_bytes > 0 ? L"  \u00B7  " : L"", L"");
        if (it.file_size_bytes > 0) {
            wchar_t sz[48];
            swprintf(sz, 48, L"%.1f MB", (double)it.file_size_bytes / (1024.0 * 1024.0));
            wcscat_s(chips, 200, sz);
        }
        draw_text(app, chips, app.fmt_small, D2D1::RectF(ix + pad, y, W - pad, y + 18), app.theme.muted);
        y += 20.0f;
    }
    {
        wchar_t sub[300];
        swprintf(sub, 300, L"%s  \u00B7  %s", it.author, it.license);
        draw_text(app, sub, app.fmt_small, D2D1::RectF(ix + pad, y, W - pad, y + 18), app.theme.muted);
        y += 20.0f;
    }
    if (it.description[0]) {
        D2D1_RECT_F dr = D2D1::RectF(ix + pad, y, W - pad, y + 86.0f);
        app.brush->SetColor(app.theme.text);
        app.rt->DrawTextW(it.description, (UINT32)wcslen(it.description), app.fmt_wrap, &dr, app.brush,
                          D2D1_DRAW_TEXT_OPTIONS_CLIP);
        y += 92.0f;
    }

    // Primary action + source buttons
    const bool downloading = disc_is_same_downloading(app, it);
    const wchar_t *primary = downloading ? L"Downloading..." :
        (it.installed ? L"Apply Installed Wallpaper" :
         (_wcsicmp(it.source, L"wallsflow") == 0 ? L"Open on Wallsflow" : L"Download & Apply"));
    draw_button(app, D2D1::RectF(ix + pad, y, W - pad, y + 36.0f), primary, HIT_DISC_INSP_ACTION,
                it.installed ? app.theme.ok : app.theme.accent,
                it.installed ? D2D1::ColorF(0x0b0e14) : D2D1::ColorF(0xffffff), false, 8.0f);
    y += 44.0f;
    if (it.source_url[0]) {
        draw_button(app, D2D1::RectF(ix + pad, y, ix + pad + bw * 0.5f - 4.0f, y + 30.0f), L"Open Source Page",
                    HIT_DISC_INSP_SOURCE, app.theme.card, app.theme.text, true, 7.0f);
    }
    {
        wchar_t idlbl[140];
        swprintf(idlbl, 140, L"ID: %s", it.id);
        draw_text(app, idlbl, app.fmt_small, D2D1::RectF(ix + pad + bw * 0.5f + 4.0f, y, W - pad, y + 30.0f),
                  app.theme.muted);
    }
    y += 40.0f;

    // Download progress
    if (downloading && app.disc_dl) {
        LONG stage = app.disc_dl->stage;
        LONG pct = app.disc_dl->percent;
        LONG64 got = InterlockedCompareExchange64(&app.disc_dl->downloaded, 0, 0);
        LONG64 total = InterlockedCompareExchange64(&app.disc_dl->total, 0, 0);
        const wchar_t *stext = stage == 0 ? L"Connecting..." :
                               stage == 1 ? L"Downloading wallpaper..." : L"Finalizing & launching...";
        draw_text(app, stext, app.fmt_small, D2D1::RectF(ix + pad, y, W - pad, y + 18), app.theme.text);
        y += 20.0f;
        draw_round_rect(app, D2D1::RectF(ix + pad, y, W - pad, y + 8.0f), 4.0f, app.theme.border);
        float frac = (total > 0) ? (float)((double)got / (double)total) : 0.0f;
        if (frac > 1.0f) frac = 1.0f;
        if (frac > 0.01f) {
            draw_round_rect(app, D2D1::RectF(ix + pad, y, ix + pad + bw * frac, y + 8.0f), 4.0f, app.theme.accent);
        }
        y += 14.0f;
        wchar_t bytes[96];
        if (total > 0) swprintf(bytes, 96, L"%d%%  \u00B7  %.1f / %.1f MB", (int)pct,
                                (double)got / (1024.0 * 1024.0), (double)total / (1024.0 * 1024.0));
        else swprintf(bytes, 96, L"%.1f MB downloaded", (double)got / (1024.0 * 1024.0));
        draw_text(app, bytes, app.fmt_small, D2D1::RectF(ix + pad, y, W - pad, y + 18), app.theme.muted);
        y += 24.0f;
    }

    // Tags
    wchar_t tags[256];
    fb::wcopy(tags, 256, it.tags);
    size_t s0 = 0;
    float tx = ix + pad;
    for (int k = 0; k < 8 && s0 < wcslen(tags); ++k) {
        wchar_t *bar = wcschr(tags + s0, L'|');
        if (bar) *bar = L'\0';
        const wchar_t *tag = tags + s0;
        if (tag[0]) {
            float tw = 26.0f + 7.0f * (float)wcslen(tag);
            if (tw > 150.0f) tw = 150.0f;
            if (tx + tw > W - pad) break;
            draw_round_rect(app, D2D1::RectF(tx, y, tx + tw, y + 22.0f), 11.0f, app.theme.card, true, app.theme.border);
            draw_text(app, tag, app.fmt_small, D2D1::RectF(tx + 8.0f, y, tx + tw - 4.0f, y + 22.0f), app.theme.muted);
            tx += tw + 6.0f;
        }
        if (!bar) break;
        s0 = (size_t)(bar - tags) + 1;
    }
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
    const bool disc_has_sel = (app.screen == Screen::Discover && app.disc_sel >= 0 &&
                               app.disc_sel < app.disc[app.disc_provider].count);
    float insp_w = ((app.selected_idx >= 0 && app.screen == Screen::Library) || disc_has_sel) ? 296.0f : 0.0f;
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
    draw_text(app, L"v0.3.2 · Native GPU", app.fmt_small, D2D1::RectF(56, 33, side_w - 10, 49), app.theme.muted);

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
    const wchar_t *mstat = app.worker_count > 0 ? (app.active_state.paused ? L"Paused" : L"Playing") : L"No wallpaper";
    draw_text(app, mstat, app.fmt_small, D2D1::RectF(22, H - 88, side_w - 22, H - 70),
              app.worker_count > 0 ? (app.active_state.paused ? app.theme.muted : app.theme.ok) : app.theme.muted);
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
        paint_discover(app, main_x, main_w, top_h, H);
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
        const wchar_t *modes[3] = { L"Per-Display", L"Both Screens", L"Span" };
        for (int i = 0; i < 3; ++i) {
            bool on = (app.settings.span_mode == i);
            draw_button(app, D2D1::RectF(px + i * 148, py + 44, px + i * 148 + 140, py + 76), modes[i],
                        HIT_DISP_MODE_BASE + i, on ? app.theme.accent : app.theme.card,
                        on ? D2D1::ColorF(0xffffff) : app.theme.muted, !on);
        }
        const wchar_t *mode_desc =
            (app.settings.span_mode == 1) ? L"Both Screens: every connected display plays this wallpaper at its own resolution." :
            (app.settings.span_mode == 2) ? L"Span: one wallpaper window stretched across all displays." :
                                            L"Per-Display: apply the wallpaper to the selected display only.";
        draw_text(app, mode_desc, app.fmt_small, D2D1::RectF(px, py + 82, main_x + main_w - 24, py + 100), app.theme.muted);
        float my = py + 108;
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

    // 4. Right Inspector Panel (Library item or Discover source item selected)
    if (insp_w > 0.0f && app.screen == Screen::Discover) {
        paint_disc_inspector(app, W, H, insp_w);
    } else if (insp_w > 0.0f && app.selected_idx >= 0) {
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
        if (app.screen == Screen::Discover) { app.disc_sel = -1; disc_on_enter(app); }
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
        fb::wcopy(app.trial_prev_path, MAX_PATH * 2, app.active_path);
        if (launch_worker(app, app.items[app.selected_idx].path, true)) {
            app.trial_active = true;
            app.trial_end_ms = GetTickCount() + 60000u;
        }
        return;
    }
    if (id == HIT_KEEP_TRIAL) {
        app.trial_active = false;
        fb::wcopy(app.settings.last_wallpaper, MAX_PATH * 2, app.active_path);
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
    if (id >= HIT_DISC_PROV_BASE && id < HIT_DISC_PROV_BASE + 5) {
        app.disc_provider = id - HIT_DISC_PROV_BASE;
        app.disc_sel = -1;
        disc_on_enter(app);
        app.dirty = true;
        return;
    }
    if (id == HIT_DISC_SEARCH_BTN) {
        if (app.disc_provider >= 0 && app.disc_provider < 5) app.disc[app.disc_provider].page = 1;
        disc_trigger_fetch(app);
        return;
    }
    if (id == HIT_DISC_RETRY) {
        disc_trigger_fetch(app);
        return;
    }
    if (id == HIT_DISC_SORT) {
        DiscProvState &st = app.disc[app.disc_provider];
        st.sort_idx = (st.sort_idx + 1) % 5;
        st.page = 1;
        disc_trigger_fetch(app);
        return;
    }
    if (id == HIT_DISC_RES) {
        DiscProvState &st = app.disc[app.disc_provider];
        st.res_idx = (st.res_idx + 1) % 4;
        st.page = 1;
        disc_trigger_fetch(app);
        return;
    }
    if (id == HIT_DISC_HIDE_ANIME) {
        DiscProvState &st = app.disc[app.disc_provider];
        st.hide_anime = !st.hide_anime;
        st.page = 1;
        disc_trigger_fetch(app);
        return;
    }
    if (id == HIT_DISC_PREV || id == HIT_DISC_NEXT) {
        DiscProvState &st = app.disc[app.disc_provider];
        if (id == HIT_DISC_PREV && st.page > 1) { st.page--; st.scroll_y = 0.0f; app.disc_sel = -1; disc_trigger_fetch(app); }
        else if (id == HIT_DISC_NEXT && st.page < st.total_pages) { st.page++; st.scroll_y = 0.0f; app.disc_sel = -1; disc_trigger_fetch(app); }
        return;
    }
    if (id == HIT_DISC_INSP_ACTION) {
        disc_primary_action(app, app.disc_provider, app.disc_sel);
        return;
    }
    if (id == HIT_DISC_INSP_SOURCE) {
        DiscProvState &st = app.disc[app.disc_provider];
        if (app.disc_sel >= 0 && app.disc_sel < st.count && st.items[app.disc_sel].source_url[0]) {
            ShellExecuteW(app.hwnd, L"open", st.items[app.disc_sel].source_url, nullptr, nullptr, SW_SHOWNORMAL);
        }
        return;
    }
    if (id >= HIT_DISC_CARD_BASE && id < HIT_DISC_CARD_BASE + app.disc[app.disc_provider].count) {
        int idx = id - HIT_DISC_CARD_BASE;
        app.disc_sel = (app.disc_sel == idx) ? -1 : idx;
        app.dirty = true;
        return;
    }
    if (id >= HIT_DISC_DL_BASE && id < HIT_DISC_DL_BASE + app.disc[app.disc_provider].count) {
        disc_primary_action(app, app.disc_provider, id - HIT_DISC_DL_BASE);
        return;
    }
    if (id >= HIT_DISP_MODE_BASE && id < HIT_DISP_MODE_BASE + 3) {
        int mode = id - HIT_DISP_MODE_BASE;
        if (app.settings.span_mode != mode) {
            app.settings.span_mode = mode;
            fb::save_settings(app.settings_path, app.settings);
            // Re-launch the active wallpaper with the new display mode right away.
            if (app.active_path[0] && fb::file_exists(app.active_path)) {
                launch_worker(app, app.active_path, false);
            }
        }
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
            disc_apply_page(*app, (DiscFetchReply *)lp);
            return 0;
        case WM_FB_DISC_THUMB: {
            DiscThumbReply *rep = (DiscThumbReply *)lp;
            if (rep) {
                if (rep->provider >= 0 && rep->provider < 5) {
                    DiscProvState &st = app->disc[rep->provider];
                    if (rep->gen == st.gen && rep->index >= 0 && rep->index < st.count) {
                        DiscUiItem &it = st.items[rep->index];
                        if (it.thumb_state == 1) {
                            if (rep->ok) {
                                it.bmp = load_bitmap_from_file(*app, rep->cache_path.c_str(), 360, 240);
                                it.thumb_state = it.bmp ? 2 : 3;
                            } else {
                                it.thumb_state = 3;
                            }
                        }
                    }
                }
                delete rep;
                app->dirty = true;
            }
            return 0;
        }
        case fb::WM_FB_DOWNLOAD: {
            DiscDownloadReply *rep = (DiscDownloadReply *)lp;
            if (!rep) return 0;
            if (rep->result.ok) {
                wchar_t title[200] = {};
                fb::utf8_to_w(rep->item.title.c_str(), title, 200);
                wchar_t preview[MAX_PATH * 2] = {};
                if (!rep->result.preview_path.empty()) {
                    fb::wcopy(preview, MAX_PATH * 2, rep->result.preview_path.c_str());
                }
                add_library_item(*app, rep->result.media_path.c_str(), title[0] ? title : nullptr,
                                 preview[0] ? preview : nullptr, L"Discover",
                                 rep->item.wallpaper_type == "Image" ? fb::MediaType::Image
                                                                     : fb::MediaType::Video);
                save_library_json(*app);
                rebuild_filter(*app);
                std::wstring idw = fb::disc::widen(rep->item.id);
                for (int p = 0; p < 5; ++p) {
                    for (int i = 0; i < app->disc[p].count; ++i) {
                        if (_wcsicmp(app->disc[p].items[i].id, idw.c_str()) == 0) {
                            app->disc[p].items[i].installed = true;
                        }
                    }
                }
                launch_worker(*app, rep->result.media_path.c_str(), false);
                set_status(*app, L"Downloaded & applied to desktop!");
            } else if (rep->result.browse_only) {
                std::wstring url = fb::disc::widen(rep->item.source_url);
                if (!url.empty()) ShellExecuteW(app->hwnd, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            } else {
                std::wstring ew = fb::disc::widen(rep->result.error);
                wchar_t msg[256];
                swprintf(msg, 256, L"Download failed: %s", ew.c_str());
                set_status(*app, msg, 6000);
            }
            delete rep;
            app->dirty = true;
            return 0;
        }
        case WM_DPICHANGED: {
            UINT dpi = HIWORD(wp);
            app->dpi_scale = (float)dpi / 96.0f;
            RECT *nr = (RECT *)lp;
            SetWindowPos(hwnd, nullptr, nr->left, nr->top, nr->right - nr->left, nr->bottom - nr->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            if (app->rt) {
                app->rt->SetDpi((float)dpi, (float)dpi);
                RECT crc = {};
                GetClientRect(hwnd, &crc);
                app->rt->Resize(D2D1::SizeU(ui_px_to_dip(*app, crc.right - crc.left),
                                            ui_px_to_dip(*app, crc.bottom - crc.top)));
            }
            app->dirty = true;
            return 0;
        }
        case WM_SIZE:
            if (app->rt && wp != SIZE_MINIMIZED) {
                UINT nw = LOWORD(lp), nh = HIWORD(lp);
                if (nw > 0 && nh > 0) {
                    // HwndRenderTarget dimensions are DIPs; client rect is physical pixels.
                    app->rt->Resize(D2D1::SizeU(ui_px_to_dip(*app, (int)nw), ui_px_to_dip(*app, (int)nh)));
                }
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
            if (app->screen == Screen::Discover) {
                DiscProvState &st = app->disc[app->disc_provider];
                st.scroll_y -= (float)delta * 0.45f;
                if (st.scroll_y < 0.0f) st.scroll_y = 0.0f;
                if (st.scroll_y > st.max_scroll_y) st.scroll_y = st.max_scroll_y;
            } else {
                app->scroll_y -= (float)delta * 0.45f;
                if (app->scroll_y < 0.0f) app->scroll_y = 0.0f;
                if (app->scroll_y > app->max_scroll_y) app->scroll_y = app->max_scroll_y;
            }
            app->dirty = true;
            return 0;
        }
        case WM_CHAR: {
            if (app->focus_box == 0) return 0;
            DiscProvState &cst = app->disc[app->disc_provider];
            wchar_t *buf = (app->focus_box == 1) ? app->search : cst.query;
            size_t len = wcslen(buf);
            if (wp == 8) { // Backspace
                if (len > 0) buf[len - 1] = L'\0';
            } else if (wp == 27) { // Escape
                if (app->focus_box == 1) buf[0] = L'\0';
                app->focus_box = 0;
            } else if (wp == 13) { // Enter
                if (app->focus_box == 2) { cst.page = 1; disc_trigger_fetch(*app); }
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
            if (app->focus_box == 2) { cst.scroll_y = 0.0f; }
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
    app.dwrite->CreateTextFormat(font, nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
                                 DWRITE_FONT_STRETCH_NORMAL, 12.5f, L"", &app.fmt_wrap);
    if (app.fmt_wrap) {
        app.fmt_wrap->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
        app.fmt_wrap->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    }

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
    safe_release(app.fmt_wrap);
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
    for (int p = 0; p < 5; ++p) disc_free_items(app.disc[p]);
    disc_dl_release(app.disc_dl);
    app.disc_dl = nullptr;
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
    wchar_t apply_test_path[MAX_PATH * 2] = {};
    wchar_t apply_test_out[MAX_PATH * 2] = {};
    int apply_test_sec = 4;
    int cli_mode_override = -1;
    int cli_screen = -1;
    int cli_provider = -1;
    int cli_disc_select = -1;
    int cli_disc_autodl = -1;
    int gui_hold_sec = 0;
    wchar_t gui_hold_out[MAX_PATH * 2] = {};
    int win_pos_x = -99999, win_pos_y = -99999;
    int probe_provider = -1;
    wchar_t probe_out[MAX_PATH * 2] = {};
    std::string probe_search, probe_sort, probe_res;
    bool probe_hide_anime = false;
    int probe_page = 1;
    for (int i = 1; i < argc; ++i) {
        if (wcscmp(argv[i], L"--gui-smoke") == 0) app.gui_smoke = true;
        else if (wcscmp(argv[i], L"--tray") == 0 || wcscmp(argv[i], L"--minimized") == 0) start_tray = true;
        else if (wcscmp(argv[i], L"--library") == 0 && i + 1 < argc) fb::wcopy(cli_lib, MAX_PATH * 2, argv[++i]);
        else if (wcscmp(argv[i], L"--apply-test") == 0 && i + 1 < argc) fb::wcopy(apply_test_path, MAX_PATH * 2, argv[++i]);
        else if (wcscmp(argv[i], L"--apply-test-out") == 0 && i + 1 < argc) fb::wcopy(apply_test_out, MAX_PATH * 2, argv[++i]);
        else if (wcscmp(argv[i], L"--apply-test-sec") == 0 && i + 1 < argc) apply_test_sec = _wtoi(argv[++i]);
        else if (wcscmp(argv[i], L"--display-mode") == 0 && i + 1 < argc) cli_mode_override = _wtoi(argv[++i]);
        else if (wcscmp(argv[i], L"--start-screen") == 0 && i + 1 < argc) cli_screen = _wtoi(argv[++i]);
        else if (wcscmp(argv[i], L"--start-provider") == 0 && i + 1 < argc) cli_provider = _wtoi(argv[++i]);
        else if (wcscmp(argv[i], L"--discover-select") == 0 && i + 1 < argc) cli_disc_select = _wtoi(argv[++i]);
        else if (wcscmp(argv[i], L"--discover-autodl") == 0 && i + 1 < argc) cli_disc_autodl = _wtoi(argv[++i]);
        else if (wcscmp(argv[i], L"--gui-hold") == 0 && i + 1 < argc) gui_hold_sec = _wtoi(argv[++i]);
        else if (wcscmp(argv[i], L"--gui-hold-out") == 0 && i + 1 < argc) fb::wcopy(gui_hold_out, MAX_PATH * 2, argv[++i]);
        else if (wcscmp(argv[i], L"--window-pos") == 0 && i + 1 < argc) {
            long px2 = 0, py2 = 0;
            if (swscanf_s(argv[++i], L"%ld,%ld", &px2, &py2) == 2) { win_pos_x = (int)px2; win_pos_y = (int)py2; }
        }
        else if (wcscmp(argv[i], L"--probe-discover") == 0 && i + 1 < argc) probe_provider = _wtoi(argv[++i]);
        else if (wcscmp(argv[i], L"--probe-out") == 0 && i + 1 < argc) fb::wcopy(probe_out, MAX_PATH * 2, argv[++i]);
        else if (wcscmp(argv[i], L"--search") == 0 && i + 1 < argc) probe_search = fb::disc::narrow(argv[++i]);
        else if (wcscmp(argv[i], L"--sort") == 0 && i + 1 < argc) probe_sort = fb::disc::narrow(argv[++i]);
        else if (wcscmp(argv[i], L"--res") == 0 && i + 1 < argc) probe_res = fb::disc::narrow(argv[++i]);
        else if (wcscmp(argv[i], L"--hide-anime") == 0) probe_hide_anime = true;
        else if (wcscmp(argv[i], L"--page") == 0 && i + 1 < argc) probe_page = _wtoi(argv[++i]);
    }
    const bool test_mode = apply_test_path[0] != 0 || probe_provider >= 0;

    // Single-instance check (skipped during --gui-smoke / headless test modes).
    HANDLE single_mtx = nullptr;
    if (!app.gui_smoke && !test_mode) {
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
    if (cli_mode_override >= 0 && cli_mode_override <= 2) app.settings.span_mode = cli_mode_override;

    // Headless: probe one Discover provider and write a text report (parser smoke test).
    if (probe_provider >= 0) {
        fb::disc::Query q;
        q.provider = probe_provider;
        q.search = probe_search;
        q.sort = probe_sort;
        q.resolution = probe_res;
        q.hide_anime = probe_hide_anime;
        q.page = probe_page < 1 ? 1 : probe_page;
        std::vector<std::string> installed = fb::disc::list_installed(app.downloads_dir);
        fb::disc::PageResult page = fb::disc::fetch_page(q, installed);
        FILE *fp = nullptr;
        bool have_file = probe_out[0] && _wfopen_s(&fp, probe_out, L"wb") == 0 && fp;
        if (have_file) {
            fprintf(fp, "source=%s page=%d total_pages=%d total_count=%llu items=%zu error=%s\n",
                    page.source.c_str(), page.page, page.total_pages,
                    (unsigned long long)page.total_count, page.items.size(), page.error.c_str());
            for (size_t i = 0; i < page.items.size() && i < 6; ++i) {
                const fb::disc::Item &it = page.items[i];
                fprintf(fp, "  [%zu] id=%s | %s | %s | %s | %s | %s\n", i, it.id.c_str(),
                        it.title.c_str(), it.wallpaper_type.c_str(), it.resolution.c_str(),
                        it.license.c_str(), it.download_url.c_str());
            }
            fclose(fp);
        }
        if (single_mtx) CloseHandle(single_mtx);
        CoUninitialize();
        return page.error.empty() ? 0 : 1;
    }

    // Headless: apply a wallpaper through the real launch_worker path for N seconds and
    // report how many workers / which monitor rects were spawned (display mode smoke test).
    if (apply_test_path[0]) {
        app.job = fb_job_create_kill_on_close();
        bool ok = launch_worker(app, apply_test_path, true); // trial launch: never overwrites settings
        Sleep((DWORD)(apply_test_sec < 1 ? 1 : apply_test_sec) * 1000u);
        FILE *fp = nullptr;
        if (apply_test_out[0] && _wfopen_s(&fp, apply_test_out, L"wb") == 0 && fp) {
            fprintf(fp, "{\"ok\":%s,\"display_mode\":%d,\"monitors\":%d,\"workers\":%d,\"pids\":[",
                    ok ? "true" : "false", app.settings.span_mode, app.mon_count, app.worker_count);
            for (int i = 0; i < app.worker_count; ++i) {
                fprintf(fp, "%s%lu", i ? "," : "", (unsigned long)app.workers[i].pid);
            }
            fprintf(fp, "],\"monitor_rects\":[");
            for (int i = 0; i < app.mon_count; ++i) {
                const RECT &r = app.monitors[i].rc;
                fprintf(fp, "%s\"%ld,%ld,%ld,%ld\"", i ? "," : "", r.left, r.top,
                        r.right - r.left, r.bottom - r.top);
            }
            fprintf(fp, "]}\n");
            fclose(fp);
        }
        stop_worker(app);
        if (app.job) { fb_job_destroy(app.job); app.job = nullptr; }
        if (single_mtx) CloseHandle(single_mtx);
        CoUninitialize();
        return ok ? 0 : 1;
    }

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
    if (win_pos_x != -99999) { sx = win_pos_x; sy = win_pos_y; }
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

    if (cli_screen >= 0 && cli_screen <= 4) app.screen = (Screen)cli_screen;
    if (cli_provider >= 0 && cli_provider < 5) app.disc_provider = cli_provider;
    app.disc_pending_select = cli_disc_select;
    app.disc_pending_download = cli_disc_autodl;
    if (app.screen == Screen::Discover) disc_on_enter(app);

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
    DWORD hold_start = GetTickCount();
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
            if (gui_hold_sec > 0) {
                if (GetTickCount() - hold_start >= (DWORD)gui_hold_sec * 1000u) {
                    if (gui_hold_out[0]) {
                        FILE *fp = nullptr;
                        if (_wfopen_s(&fp, gui_hold_out, L"wb") == 0 && fp) {
                            D2D1_SIZE_F sz = app.rt ? app.rt->GetSize() : D2D1::SizeF(0, 0);
                            RECT cr = {}, wr = {};
                            GetClientRect(app.hwnd, &cr);
                            GetWindowRect(app.hwnd, &wr);
                            fprintf(fp, "dpi_scale=%.3f dpi=%u rt=%.1fx%.1f client_px=%ldx%ld win_px=%ldx%ld\n",
                                    app.dpi_scale, GetDpiForWindow(app.hwnd), sz.width, sz.height,
                                    cr.right - cr.left, cr.bottom - cr.top,
                                    wr.right - wr.left, wr.bottom - wr.top);
                            fclose(fp);
                        }
                    }
                    break;
                }
            } else if (smoke_frames >= 3) {
                break;
            }
        }
        Sleep(app.window_hidden ? 50u : 16u);
    }

    cleanup_app(app);
    g_app = nullptr;
    if (single_mtx) CloseHandle(single_mtx);
    return 0;
}
