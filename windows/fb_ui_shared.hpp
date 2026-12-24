#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif

#include <windows.h>
#include <shlobj.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <wctype.h>
#include <math.h>

namespace fb {

static constexpr UINT WM_FB_STOP       = WM_APP + 2;
static constexpr UINT WM_FB_SHOW_UI    = WM_APP + 3;
static constexpr UINT WM_FB_DISCOVER   = WM_APP + 4;
static constexpr UINT WM_FB_DOWNLOAD   = WM_APP + 5;

enum class AlignMode : int { Fill = 0, Fit = 1, Stretch = 2, Center = 3 };
enum class MediaType : int { All = 0, Scene = 1, Video = 2, Image = 3, Live2D = 4, Web = 5 };
enum class LangId    : int { En = 0, Vi = 1, Tr = 2, Es = 3, Ar = 4, Zh = 5 };

struct WallpaperAdjust {
    float brightness = 1.0f;
    float contrast   = 1.0f;
    float saturation = 1.0f;
    float hue_deg    = 0.0f;
    float gamma      = 1.0f;
    float speed      = 1.0f;
    float volume     = 0.8f;
    int   muted      = 0;
    int   flip_h     = 0;
    int   flip_v     = 0;
    int   align      = 0; // AlignMode
};

struct ActiveState {
    int             paused = 0;
    int             fps    = 30;
    int             pause_fullscreen = 1;
    int             pause_maximized  = 1;
    int             pause_battery    = 1;
    WallpaperAdjust adj;
};

struct AppSettings {
    int   lang             = 1; // Default VI or EN? Will auto-detect Windows UI locale!
    int   fps              = 30;
    int   pause_fullscreen = 1;
    int   pause_maximized  = 1;
    int   pause_battery    = 1;
    int   sync_static_wp   = 0;
    int   autostart        = 0;
    int   span_mode        = 0; // 0=per-display, 1=clone, 2=span
    int   hide_icons       = 0;
    int   sort_mode        = 0; // 0=title, 1=newest, 2=type
    wchar_t last_wallpaper[MAX_PATH * 2] = {};
};

inline void wcopy(wchar_t *dst, size_t cap, const wchar_t *src) {
    if (!dst || cap == 0) return;
    if (!src) { dst[0] = L'\0'; return; }
    size_t i = 0;
    for (; i + 1 < cap && src[i] != L'\0'; ++i) dst[i] = src[i];
    dst[i] = L'\0';
}

inline void scopy(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t i = 0;
    for (; i + 1 < cap && src[i] != '\0'; ++i) dst[i] = src[i];
    dst[i] = '\0';
}

inline bool w_to_utf8(const wchar_t *src, char *dst, size_t dst_cap) {
    if (!dst || dst_cap == 0) return false;
    dst[0] = '\0';
    if (!src || src[0] == L'\0') return true;
    int n = WideCharToMultiByte(CP_UTF8, 0, src, -1, dst, (int)dst_cap, nullptr, nullptr);
    if (n <= 0) { dst[0] = '\0'; return false; }
    return true;
}

inline bool utf8_to_w(const char *src, wchar_t *dst, size_t dst_cap) {
    if (!dst || dst_cap == 0) return false;
    dst[0] = L'\0';
    if (!src || src[0] == '\0') return true;
    int n = MultiByteToWideChar(CP_UTF8, 0, src, -1, dst, (int)dst_cap);
    if (n <= 0) { dst[0] = L'\0'; return false; }
    return true;
}

inline bool w_ends_with_ci(const wchar_t *s, const wchar_t *suffix) {
    if (!s || !suffix) return false;
    size_t ls = wcslen(s), lf = wcslen(suffix);
    if (lf > ls) return false;
    return _wcsicmp(s + ls - lf, suffix) == 0;
}

inline bool w_contains_ci(const wchar_t *haystack, const wchar_t *needle) {
    if (!needle || needle[0] == L'\0') return true;
    if (!haystack) return false;
    size_t ln = wcslen(needle);
    for (size_t i = 0; haystack[i] != L'\0'; ++i) {
        size_t j = 0;
        while (j < ln && haystack[i + j] != L'\0' &&
               towlower(haystack[i + j]) == towlower(needle[j])) {
            ++j;
        }
        if (j == ln) return true;
    }
    return false;
}

inline bool file_exists(const wchar_t *path) {
    if (!path || path[0] == L'\0') return false;
    DWORD attr = GetFileAttributesW(path);
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

inline bool dir_exists(const wchar_t *path) {
    if (!path || path[0] == L'\0') return false;
    DWORD attr = GetFileAttributesW(path);
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

inline void ensure_dir_recursive(const wchar_t *dir) {
    if (!dir || dir[0] == L'\0') return;
    wchar_t buf[MAX_PATH * 2];
    wcopy(buf, MAX_PATH * 2, dir);
    for (wchar_t *p = buf; *p; ++p) {
        if ((*p == L'\\' || *p == L'/') && p != buf && p[-1] != L':') {
            wchar_t save = *p;
            *p = L'\0';
            CreateDirectoryW(buf, nullptr);
            *p = save;
        }
    }
    CreateDirectoryW(buf, nullptr);
}

inline bool get_appdata_dir(wchar_t *out, size_t cap) {
    wchar_t base[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(L"APPDATA", base, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return false;
    swprintf(out, cap, L"%s\\frame-blood", base);
    ensure_dir_recursive(out);
    return true;
}

inline bool get_local_dir(wchar_t *out, size_t cap) {
    wchar_t base[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return false;
    swprintf(out, cap, L"%s\\frame-blood", base);
    ensure_dir_recursive(out);
    return true;
}

inline bool get_exe_dir(wchar_t *out, size_t cap) {
    DWORD n = GetModuleFileNameW(nullptr, out, (DWORD)cap);
    if (n == 0 || n >= cap) return false;
    wchar_t *slash = wcsrchr(out, L'\\');
    if (slash) *slash = L'\0';
    return true;
}

inline uint8_t *read_file_all(const wchar_t *path, size_t *out_len, size_t max_bytes = 16u * 1024u * 1024u) {
    if (out_len) *out_len = 0;
    HANDLE hf = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hf == INVALID_HANDLE_VALUE) return nullptr;
    LARGE_INTEGER sz = {};
    if (!GetFileSizeEx(hf, &sz) || sz.QuadPart <= 0 || (uint64_t)sz.QuadPart > max_bytes) {
        CloseHandle(hf);
        return nullptr;
    }
    size_t len = (size_t)sz.QuadPart;
    uint8_t *buf = (uint8_t *)malloc(len + 1);
    if (!buf) { CloseHandle(hf); return nullptr; }
    DWORD got = 0;
    BOOL ok = ReadFile(hf, buf, (DWORD)len, &got, nullptr);
    CloseHandle(hf);
    if (!ok || got != len) { free(buf); return nullptr; }
    buf[len] = 0;
    if (out_len) *out_len = len;
    return buf;
}

inline bool write_file_atomic(const wchar_t *path, const void *data, size_t len) {
    wchar_t tmp[MAX_PATH * 2];
    swprintf(tmp, MAX_PATH * 2, L"%s.tmp.%lu", path, (unsigned long)GetCurrentProcessId());
    HANDLE hf = CreateFileW(tmp, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hf == INVALID_HANDLE_VALUE) return false;
    DWORD wrote = 0;
    BOOL ok = (len == 0) ? TRUE : WriteFile(hf, data, (DWORD)len, &wrote, nullptr);
    CloseHandle(hf);
    if (!ok || wrote != len) { DeleteFileW(tmp); return false; }
    if (!MoveFileExW(tmp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmp);
        return false;
    }
    return true;
}

inline float clampf(float v, float lo, float hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

inline MediaType detect_media_type(const wchar_t *path) {
    if (!path || path[0] == L'\0') return MediaType::Image;
    if (w_ends_with_ci(path, L".mp4") || w_ends_with_ci(path, L".mkv") ||
        w_ends_with_ci(path, L".webm") || w_ends_with_ci(path, L".mov") ||
        w_ends_with_ci(path, L".avi") || w_ends_with_ci(path, L".wmv") ||
        w_ends_with_ci(path, L".m4v")) return MediaType::Video;
    if (w_ends_with_ci(path, L".png") || w_ends_with_ci(path, L".jpg") ||
        w_ends_with_ci(path, L".jpeg") || w_ends_with_ci(path, L".bmp") ||
        w_ends_with_ci(path, L".webp") || w_ends_with_ci(path, L".gif") ||
        w_ends_with_ci(path, L".tif") || w_ends_with_ci(path, L".tiff")) return MediaType::Image;
    if (w_ends_with_ci(path, L".moc3") || w_ends_with_ci(path, L".model3.json")) return MediaType::Live2D;
    if (w_ends_with_ci(path, L".html") || w_ends_with_ci(path, L".htm")) return MediaType::Web;
    if (w_ends_with_ci(path, L".pkg") || w_ends_with_ci(path, L"scene.json")) return MediaType::Scene;
    return MediaType::Scene;
}

inline const char *media_type_key(MediaType t) {
    switch (t) {
        case MediaType::Scene:  return "scene";
        case MediaType::Video:  return "video";
        case MediaType::Image:  return "image";
        case MediaType::Live2D: return "live2d";
        case MediaType::Web:    return "web";
        default:                return "all";
    }
}

inline MediaType media_type_from_str(const char *s) {
    if (!s) return MediaType::Scene;
    if (_stricmp(s, "video") == 0) return MediaType::Video;
    if (_stricmp(s, "image") == 0 || _stricmp(s, "picture") == 0) return MediaType::Image;
    if (_stricmp(s, "live2d") == 0) return MediaType::Live2D;
    if (_stricmp(s, "web") == 0) return MediaType::Web;
    return MediaType::Scene;
}

// Minimal safe JSON string/number/bool extractors (zero dependencies).
inline const char *json_find_key(const char *json, const char *key) {
    if (!json || !key) return nullptr;
    size_t klen = strlen(key);
    const char *p = json;
    bool in_str = false;
    while (*p) {
        if (*p == '"' && (p == json || p[-1] != '\\')) {
            if (!in_str) {
                const char *start = p + 1;
                const char *end = start;
                while (*end && !(*end == '"' && end[-1] != '\\')) ++end;
                if ((size_t)(end - start) == klen && _strnicmp(start, key, klen) == 0) {
                    const char *q = end + 1;
                    while (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n') ++q;
                    if (*q == ':') {
                        ++q;
                        while (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n') ++q;
                        return q;
                    }
                }
                p = (*end) ? end + 1 : end;
                continue;
            }
        }
        ++p;
    }
    return nullptr;
}

inline bool json_get_string(const char *json, const char *key, char *out, size_t cap) {
    if (out && cap) out[0] = '\0';
    const char *v = json_find_key(json, key);
    if (!v || *v != '"') return false;
    ++v;
    size_t i = 0;
    while (*v && *v != '"' && i + 1 < cap) {
        if (*v == '\\' && v[1]) {
            ++v;
            switch (*v) {
                case 'n': out[i++] = '\n'; break;
                case 'r': out[i++] = '\r'; break;
                case 't': out[i++] = '\t'; break;
                case '"': out[i++] = '"'; break;
                case '\\': out[i++] = '\\'; break;
                case '/': out[i++] = '/'; break;
                default: out[i++] = *v; break;
            }
            ++v;
        } else {
            out[i++] = *v++;
        }
    }
    if (out && cap) out[i] = '\0';
    return true;
}

inline int json_get_int(const char *json, const char *key, int fallback) {
    const char *v = json_find_key(json, key);
    if (!v) return fallback;
    if (*v == 't') return 1;
    if (*v == 'f') return 0;
    return (int)strtol(v, nullptr, 10);
}

inline float json_get_float(const char *json, const char *key, float fallback) {
    const char *v = json_find_key(json, key);
    if (!v) return fallback;
    char *end = nullptr;
    float r = strtof(v, &end);
    return (end != v) ? r : fallback;
}

inline void json_escape_append(char *dst, size_t cap, size_t *pos, const char *src) {
    if (!dst || !pos || !src) return;
    while (*src && *pos + 2 < cap) {
        char c = *src++;
        if (c == '"' || c == '\\') {
            dst[(*pos)++] = '\\';
            dst[(*pos)++] = c;
        } else if (c == '\n') {
            dst[(*pos)++] = '\\'; dst[(*pos)++] = 'n';
        } else if (c == '\r') {
            dst[(*pos)++] = '\\'; dst[(*pos)++] = 'r';
        } else if (c == '\t') {
            dst[(*pos)++] = '\\'; dst[(*pos)++] = 't';
        } else {
            dst[(*pos)++] = c;
        }
    }
    if (*pos < cap) dst[*pos] = '\0';
}

inline bool write_active_state(const wchar_t *path, const ActiveState &s) {
    char buf[1024];
    int n = snprintf(buf, sizeof(buf),
        "{\n"
        "  \"paused\": %d,\n"
        "  \"fps\": %d,\n"
        "  \"pause_fullscreen\": %d,\n"
        "  \"pause_maximized\": %d,\n"
        "  \"pause_battery\": %d,\n"
        "  \"brightness\": %.4f,\n"
        "  \"contrast\": %.4f,\n"
        "  \"saturation\": %.4f,\n"
        "  \"hue_deg\": %.2f,\n"
        "  \"gamma\": %.4f,\n"
        "  \"speed\": %.4f,\n"
        "  \"volume\": %.4f,\n"
        "  \"muted\": %d,\n"
        "  \"flip_h\": %d,\n"
        "  \"flip_v\": %d,\n"
        "  \"align\": %d\n"
        "}\n",
        s.paused, s.fps, s.pause_fullscreen, s.pause_maximized, s.pause_battery,
        s.adj.brightness, s.adj.contrast, s.adj.saturation, s.adj.hue_deg,
        s.adj.gamma, s.adj.speed, s.adj.volume, s.adj.muted, s.adj.flip_h, s.adj.flip_v, s.adj.align);
    if (n <= 0) return false;
    return write_file_atomic(path, buf, (size_t)n);
}

inline bool read_active_state(const wchar_t *path, ActiveState *s) {
    if (!s) return false;
    size_t len = 0;
    uint8_t *raw = read_file_all(path, &len, 65536);
    if (!raw) return false;
    const char *j = (const char *)raw;
    s->paused           = json_get_int(j, "paused", s->paused);
    s->fps              = json_get_int(j, "fps", s->fps);
    s->pause_fullscreen = json_get_int(j, "pause_fullscreen", s->pause_fullscreen);
    s->pause_maximized  = json_get_int(j, "pause_maximized", s->pause_maximized);
    s->pause_battery    = json_get_int(j, "pause_battery", s->pause_battery);
    s->adj.brightness   = clampf(json_get_float(j, "brightness", s->adj.brightness), 0.1f, 2.5f);
    s->adj.contrast     = clampf(json_get_float(j, "contrast", s->adj.contrast), 0.1f, 2.5f);
    s->adj.saturation   = clampf(json_get_float(j, "saturation", s->adj.saturation), 0.0f, 2.5f);
    s->adj.hue_deg      = clampf(json_get_float(j, "hue_deg", s->adj.hue_deg), -180.0f, 180.0f);
    s->adj.gamma        = clampf(json_get_float(j, "gamma", s->adj.gamma), 0.3f, 3.0f);
    s->adj.speed        = clampf(json_get_float(j, "speed", s->adj.speed), 0.1f, 4.0f);
    s->adj.volume       = clampf(json_get_float(j, "volume", s->adj.volume), 0.0f, 1.0f);
    s->adj.muted        = json_get_int(j, "muted", s->adj.muted);
    s->adj.flip_h       = json_get_int(j, "flip_h", s->adj.flip_h);
    s->adj.flip_v       = json_get_int(j, "flip_v", s->adj.flip_v);
    s->adj.align        = json_get_int(j, "align", s->adj.align);
    if (s->fps < 5) s->fps = 5;
    if (s->fps > 240) s->fps = 240;
    free(raw);
    return true;
}

inline bool save_settings(const wchar_t *path, const AppSettings &st) {
    char wp_u8[MAX_PATH * 4];
    w_to_utf8(st.last_wallpaper, wp_u8, sizeof(wp_u8));
    char buf[4096];
    size_t p = 0;
    int h = snprintf(buf, sizeof(buf),
        "{\n"
        "  \"lang\": %d,\n"
        "  \"fps\": %d,\n"
        "  \"pause_fullscreen\": %d,\n"
        "  \"pause_maximized\": %d,\n"
        "  \"pause_battery\": %d,\n"
        "  \"sync_static_wp\": %d,\n"
        "  \"autostart\": %d,\n"
        "  \"span_mode\": %d,\n"
        "  \"hide_icons\": %d,\n"
        "  \"sort_mode\": %d,\n"
        "  \"last_wallpaper\": \"",
        st.lang, st.fps, st.pause_fullscreen, st.pause_maximized, st.pause_battery,
        st.sync_static_wp, st.autostart, st.span_mode, st.hide_icons, st.sort_mode);
    if (h < 0) return false;
    p = (size_t)h;
    json_escape_append(buf, sizeof(buf), &p, wp_u8);
    int tail = snprintf(buf + p, sizeof(buf) - p, "\"\n}\n");
    if (tail < 0) return false;
    p += (size_t)tail;
    return write_file_atomic(path, buf, p);
}

inline void load_settings(const wchar_t *path, AppSettings *st) {
    if (!st) return;
    // Detect Vietnamese Windows UI locale as friendly default.
    LANGID lid = GetUserDefaultUILanguage();
    st->lang = (PRIMARYLANGID(lid) == LANG_VIETNAMESE) ? (int)LangId::Vi :
               (PRIMARYLANGID(lid) == LANG_TURKISH)    ? (int)LangId::Tr :
               (PRIMARYLANGID(lid) == LANG_SPANISH)    ? (int)LangId::Es :
               (PRIMARYLANGID(lid) == LANG_ARABIC)     ? (int)LangId::Ar :
               (PRIMARYLANGID(lid) == LANG_CHINESE)    ? (int)LangId::Zh : (int)LangId::En;
    size_t len = 0;
    uint8_t *raw = read_file_all(path, &len, 65536);
    if (!raw) return;
    const char *j = (const char *)raw;
    st->lang             = json_get_int(j, "lang", st->lang);
    st->fps              = json_get_int(j, "fps", st->fps);
    st->pause_fullscreen = json_get_int(j, "pause_fullscreen", st->pause_fullscreen);
    st->pause_maximized  = json_get_int(j, "pause_maximized", st->pause_maximized);
    st->pause_battery    = json_get_int(j, "pause_battery", st->pause_battery);
    st->sync_static_wp   = json_get_int(j, "sync_static_wp", st->sync_static_wp);
    st->autostart        = json_get_int(j, "autostart", st->autostart);
    st->span_mode        = json_get_int(j, "span_mode", st->span_mode);
    st->hide_icons       = json_get_int(j, "hide_icons", st->hide_icons);
    st->sort_mode        = json_get_int(j, "sort_mode", st->sort_mode);
    char wp_u8[MAX_PATH * 4];
    if (json_get_string(j, "last_wallpaper", wp_u8, sizeof(wp_u8))) {
        utf8_to_w(wp_u8, st->last_wallpaper, MAX_PATH * 2);
    }
    if (st->fps < 15) st->fps = 30;
    if (st->fps > 240) st->fps = 120;
    if (st->lang < 0 || st->lang > 5) st->lang = 0;
    free(raw);
}

inline void compute_aligned_rect(float src_w, float src_h, float dst_w, float dst_h,
                                 AlignMode mode, float *ox, float *oy, float *ow, float *oh) {
    if (src_w <= 0.0f) src_w = dst_w;
    if (src_h <= 0.0f) src_h = dst_h;
    if (mode == AlignMode::Stretch) {
        *ox = 0.0f; *oy = 0.0f; *ow = dst_w; *oh = dst_h; return;
    }
    if (mode == AlignMode::Center) {
        *ow = src_w; *oh = src_h;
        *ox = (dst_w - src_w) * 0.5f;
        *oy = (dst_h - src_h) * 0.5f;
        return;
    }
    float sx = dst_w / src_w;
    float sy = dst_h / src_h;
    float sc = (mode == AlignMode::Fill) ? (sx > sy ? sx : sy) : (sx < sy ? sx : sy);
    *ow = src_w * sc;
    *oh = src_h * sc;
    *ox = (dst_w - *ow) * 0.5f;
    *oy = (dst_h - *oh) * 0.5f;
}

// Fast per-pixel color adjustment on BGRA32 (skipped completely at identity for 0% CPU cost!).
inline bool is_adjust_identity(const WallpaperAdjust &a) {
    return fabsf(a.brightness - 1.0f) < 0.01f &&
           fabsf(a.contrast - 1.0f) < 0.01f &&
           fabsf(a.saturation - 1.0f) < 0.01f &&
           fabsf(a.hue_deg) < 1.0f &&
           fabsf(a.gamma - 1.0f) < 0.01f;
}

inline void apply_color_adjust_bgra(uint8_t *px, uint32_t w, uint32_t h, const WallpaperAdjust &a) {
    if (!px || w == 0 || h == 0 || is_adjust_identity(a)) return;
    float br = a.brightness;
    float ct = a.contrast;
    float sat = a.saturation;
    float inv_gamma = 1.0f / clampf(a.gamma, 0.3f, 3.0f);
    bool do_gamma = fabsf(a.gamma - 1.0f) >= 0.01f;
    bool do_hue = fabsf(a.hue_deg) >= 1.0f;
    float hc = cosf(a.hue_deg * 3.14159265f / 180.0f);
    float hs = sinf(a.hue_deg * 3.14159265f / 180.0f);

    uint8_t lut[256];
    for (int i = 0; i < 256; ++i) {
        float v = ((float)i / 255.0f) * br;
        v = (v - 0.5f) * ct + 0.5f;
        v = clampf(v, 0.0f, 1.0f);
        if (do_gamma) v = powf(v, inv_gamma);
        lut[i] = (uint8_t)(v * 255.0f + 0.5f);
    }

    size_t count = (size_t)w * (size_t)h;
    bool do_sat = fabsf(sat - 1.0f) >= 0.01f;
    for (size_t i = 0; i < count; ++i) {
        uint8_t *p = px + i * 4;
        float b = (float)lut[p[0]];
        float g = (float)lut[p[1]];
        float r = (float)lut[p[2]];
        if (do_sat || do_hue) {
            float l = 0.2126f * r + 0.7152f * g + 0.0722f * b;
            r = l + (r - l) * sat;
            g = l + (g - l) * sat;
            b = l + (b - l) * sat;
            if (do_hue) {
                float nr = r * (0.213f + hc * 0.787f - hs * 0.213f) +
                           g * (0.715f - hc * 0.715f - hs * 0.715f) +
                           b * (0.072f - hc * 0.072f + hs * 0.928f);
                float ng = r * (0.213f - hc * 0.213f + hs * 0.143f) +
                           g * (0.715f + hc * 0.285f + hs * 0.140f) +
                           b * (0.072f - hc * 0.072f - hs * 0.283f);
                float nb = r * (0.213f - hc * 0.213f - hs * 0.787f) +
                           g * (0.715f - hc * 0.715f + hs * 0.715f) +
                           b * (0.072f + hc * 0.928f + hs * 0.072f);
                r = nr; g = ng; b = nb;
            }
            p[0] = (uint8_t)clampf(b, 0.0f, 255.0f);
            p[1] = (uint8_t)clampf(g, 0.0f, 255.0f);
            p[2] = (uint8_t)clampf(r, 0.0f, 255.0f);
        } else {
            p[0] = (uint8_t)b;
            p[1] = (uint8_t)g;
            p[2] = (uint8_t)r;
        }
    }
}

// Entry points implemented in fb_worker_live.cpp and fb_ui_interactive.cpp.
extern "C" int fb_worker_run_live(HINSTANCE hinst, int argc, wchar_t **argv);
extern "C" int fb_ui_run_interactive(HINSTANCE hinst, int argc, wchar_t **argv);

} // namespace fb
