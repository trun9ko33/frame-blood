// Keyless external wallpaper sources ported from frame-rust crates/ui/src/sources.rs.
#include "fb_discover.hpp"

#include "fb_json.hpp"
#include "fb_ui_shared.hpp"
#include "winhttp_win.h"

#include <windows.h>

#include <algorithm>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

namespace fb {
namespace disc {

namespace {

constexpr size_t kMaxJsonBytes = 8u * 1024u * 1024u;
constexpr size_t kMaxWallpaperBytes = 150u * 1024u * 1024u;
constexpr size_t kMaxPreviewBytes = 16u * 1024u * 1024u;

const char *const kWikimediaCategories[] = {
    "Category:Time-lapse_videos",
    "Category:Looped_videos",
    "Category:Videos_of_clouds",
    "Category:Videos_of_water",
    "Category:Videos_of_nature",
    "Category:Videos_of_night_skies",
};
constexpr int kWikimediaCategoryCount = (int)(sizeof(kWikimediaCategories) / sizeof(kWikimediaCategories[0]));

std::string trim_ws(const std::string &s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) a++;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) b--;
    return s.substr(a, b - a);
}

std::string to_lower(std::string s) {
    for (char &c : s) {
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    }
    return s;
}

bool ends_with(const std::string &s, const std::string &suffix) {
    return s.size() >= suffix.size() &&
           s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}
bool ends_with_ci(const std::string &s, const std::string &suffix) {
    if (s.size() < suffix.size()) return false;
    size_t off = s.size() - suffix.size();
    for (size_t i = 0; i < suffix.size(); ++i) {
        char a = s[off + i], b = suffix[i];
        if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
        if (a != b) return false;
    }
    return true;
}
bool starts_with(const std::string &s, const char *prefix) {
    size_t n = strlen(prefix);
    return s.size() >= n && s.compare(0, n, prefix) == 0;
}

std::string replace_all(std::string s, const char *from, const char *to) {
    size_t flen = strlen(from), tlen = strlen(to);
    if (flen == 0) return s;
    size_t pos = 0;
    while ((pos = s.find(from, pos)) != std::string::npos) {
        s.replace(pos, flen, to);
        pos += tlen;
    }
    return s;
}

std::string url_encode_component(const std::string &s) {
    static const char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(s.size() * 2);
    for (unsigned char b : s) {
        if ((b >= 'A' && b <= 'Z') || (b >= 'a' && b <= 'z') || (b >= '0' && b <= '9') ||
            b == '-' || b == '_' || b == '.' || b == '~') {
            out.push_back((char)b);
        } else if (b == ' ') {
            out += "%20";
        } else {
            out.push_back('%');
            out.push_back(kHex[b >> 4]);
            out.push_back(kHex[b & 0x0F]);
        }
    }
    return out;
}

std::string sanitize_folder_slug(const std::string &raw) {
    std::string out;
    out.reserve(64);
    for (unsigned char c : raw) {
        if (out.size() >= 64u) break;
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '_') {
            out.push_back((char)((c >= 'A' && c <= 'Z') ? (c - 'A' + 'a') : c));
        } else {
            out.push_back('-');
        }
    }
    size_t a = 0, b = out.size();
    while (a < b && out[a] == '-') a++;
    while (b > a && out[b - 1] == '-') b--;
    return out.substr(a, b - a);
}

std::string capitalize(const std::string &s) {
    if (s.empty()) return s;
    std::string out = s;
    if (out[0] >= 'a' && out[0] <= 'z') out[0] = (char)(out[0] - 'a' + 'A');
    return out;
}

size_t utf8_count(const std::string &s) {
    size_t n = 0;
    for (unsigned char c : s) {
        if ((c & 0xC0u) != 0x80u) ++n;
    }
    return n;
}

std::string utf8_truncate(const std::string &s, size_t max_chars) {
    if (utf8_count(s) <= max_chars || max_chars == 0) return s;
    size_t count = 0, i = 0;
    while (i < s.size() && count < max_chars - 1) {
        unsigned char c = (unsigned char)s[i];
        size_t step = (c < 0x80u) ? 1 : ((c & 0xE0u) == 0xC0u ? 2 : ((c & 0xF0u) == 0xE0u ? 3 : 4));
        i += step;
        ++count;
    }
    if (i > s.size()) i = s.size();
    return s.substr(0, i) + "\xE2\x80\xA6"; // ellipsis
}

std::string strip_html_basic(const std::string &input) {
    std::string out;
    out.reserve(input.size());
    bool in_tag = false;
    for (char c : input) {
        if (c == '<') { in_tag = true; continue; }
        if (c == '>') { in_tag = false; continue; }
        if (!in_tag) out.push_back(c);
    }
    out = replace_all(out, "&amp;", "&");
    out = replace_all(out, "&quot;", "\"");
    out = replace_all(out, "&#39;", "'");
    out = replace_all(out, "&nbsp;", " ");
    out = replace_all(out, "&lt;", "<");
    out = replace_all(out, "&gt;", ">");
    // Collapse whitespace runs into single spaces.
    std::string norm;
    norm.reserve(out.size());
    bool in_ws = true;
    for (char c : out) {
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            if (!in_ws) norm.push_back(' ');
            in_ws = true;
        } else {
            norm.push_back(c);
            in_ws = false;
        }
    }
    while (!norm.empty() && norm.back() == ' ') norm.pop_back();
    return norm;
}

uint64_t fnv1a_64(const std::string &s) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (unsigned char b : s) {
        h ^= (uint64_t)b;
        h *= 0x100000001b3ull;
    }
    return h;
}

std::string hex12(uint64_t v) {
    char buf[32];
    snprintf(buf, sizeof(buf), "%012llx", (unsigned long long)v);
    return std::string(buf);
}

// --- HTML helpers (ported from frame-rust sources.rs) ------------------------

bool html_attr(const std::string &tag, const char *name, std::string &out) {
    std::string needle = std::string(name) + "=";
    size_t offset = 0;
    while (true) {
        size_t pos = tag.find(needle, offset);
        if (pos == std::string::npos) return false;
        bool boundary = (pos == 0) ||
                        (tag[pos - 1] == ' ' || tag[pos - 1] == '\t' || tag[pos - 1] == '\n' ||
                         tag[pos - 1] == '\r' || tag[pos - 1] == '<' || tag[pos - 1] == '"' ||
                         tag[pos - 1] == '\'');
        if (boundary) {
            size_t v = pos + needle.size();
            while (v < tag.size() && (tag[v] == ' ' || tag[v] == '\t')) ++v;
            if (v >= tag.size()) return false;
            char q = tag[v];
            if (q == '"' || q == '\'') {
                size_t e = tag.find(q, v + 1);
                if (e == std::string::npos) return false;
                out = tag.substr(v + 1, e - v - 1);
                return true;
            }
            size_t e = v;
            while (e < tag.size() && tag[e] != ' ' && tag[e] != '\t' && tag[e] != '\r' &&
                   tag[e] != '\n' && tag[e] != '>') ++e;
            out = tag.substr(v, e - v);
            return true;
        }
        offset = pos + needle.size();
    }
}

bool html_class_text(const std::string &block, const char *cls, std::string &out) {
    size_t cursor = 0;
    while (cursor < block.size()) {
        size_t start = block.find('<', cursor);
        if (start == std::string::npos) return false;
        size_t end = block.find('>', start);
        if (end == std::string::npos) return false;
        std::string tag = block.substr(start, end - start + 1);
        std::string cls_attr;
        if (html_attr(tag, "class", cls_attr)) {
            // Split whitespace and look for an exact token.
            size_t i = 0;
            bool match = false;
            std::string want(cls);
            while (i < cls_attr.size()) {
                while (i < cls_attr.size() && (cls_attr[i] == ' ' || cls_attr[i] == '\t' || cls_attr[i] == '\n' || cls_attr[i] == '\r')) ++i;
                size_t j = i;
                while (j < cls_attr.size() && cls_attr[j] != ' ' && cls_attr[j] != '\t' && cls_attr[j] != '\n' && cls_attr[j] != '\r') ++j;
                if (j > i && cls_attr.compare(i, j - i, want) == 0 && j - i == want.size()) { match = true; break; }
                i = j;
            }
            if (match) {
                size_t after = end + 1;
                size_t te = block.find('<', after);
                if (te == std::string::npos) te = block.size();
                out = block.substr(after, te - after);
                return true;
            }
        }
        cursor = end + 1;
    }
    return false;
}

bool html_first_tag(const std::string &html, const char *tag_name, std::string &out) {
    std::string needle = std::string("<") + tag_name;
    size_t start = html.find(needle);
    if (start == std::string::npos) return false;
    size_t end = html.find('>', start);
    if (end == std::string::npos) return false;
    out = html.substr(start, end - start + 1);
    return true;
}

std::string absolute_https_url(const std::string &base, const std::string &url) {
    if (starts_with(url, "https://") || starts_with(url, "http://")) return url;
    if (starts_with(url, "//")) return "https:" + url;
    if (starts_with(url, "/")) return base + url;
    return base + "/" + url;
}

std::string numeric_id_after(const std::string &url, const char *marker) {
    size_t p = url.find(marker);
    if (p == std::string::npos) return std::string();
    size_t i = p + strlen(marker);
    size_t j = i;
    while (j < url.size() && url[j] >= '0' && url[j] <= '9') ++j;
    return j > i ? url.substr(i, j - i) : std::string();
}

std::string wallsflow_item_id(const std::string &page_url) {
    std::string segment;
    size_t start = 0;
    bool found = false;
    while (start <= page_url.size()) {
        size_t slash = page_url.find('/', start);
        std::string part = page_url.substr(start, slash == std::string::npos ? std::string::npos : slash - start);
        if (ends_with(part, ".html")) { segment = part; found = true; break; }
        if (slash == std::string::npos) break;
        start = slash + 1;
    }
    if (!found) segment = page_url;
    size_t n = 0;
    while (n < segment.size() && segment[n] >= '0' && segment[n] <= '9') ++n;
    if (n == 0) return sanitize_folder_slug(segment);
    return segment.substr(0, n);
}

std::vector<std::string> anchor_href_paths(const std::string &html) {
    std::vector<std::string> out;
    size_t cursor = 0;
    while (true) {
        size_t start = html.find("<a ", cursor);
        if (start == std::string::npos) break;
        size_t end = html.find('>', start);
        if (end == std::string::npos) break;
        std::string href;
        if (html_attr(html.substr(start, end - start + 1), "href", href)) {
            static const char *kPrefixes[] = {
                "https://motionbgs.com", "https://wallsflow.com", "https://www.wallsflow.com",
                "http://motionbgs.com", "http://wallsflow.com"
            };
            std::string path = href;
            for (const char *pfx : kPrefixes) {
                if (starts_with(href, pfx)) { path = href.substr(strlen(pfx)); break; }
            }
            out.push_back(path);
        }
        cursor = end + 1;
    }
    return out;
}

bool pagination_base(const std::string &html, std::string &out) {
    std::vector<std::string> paths = anchor_href_paths(html);
    for (const std::string &href : paths) {
        if (ends_with(href, "/2/")) {
            out = href.substr(0, href.size() - 3) + "/";
            return true;
        }
        if (ends_with(href, "page=2")) {
            out = href.substr(0, href.size() - 6) + "page=";
            return true;
        }
    }
    return false;
}

std::string page_path(const std::string &base, int page) {
    if (!base.empty() && base.back() == '=') return base + std::to_string(page);
    return base + std::to_string(page) + "/";
}

int pagination_max_page(const std::string &html, const std::string &base) {
    int best = 1;
    std::vector<std::string> paths = anchor_href_paths(html);
    bool eq = !base.empty() && base.back() == '=';
    for (const std::string &href : paths) {
        if (!starts_with(href, base.c_str())) continue;
        std::string rest = href.substr(base.size());
        std::string digits;
        if (eq) {
            digits = rest;
        } else {
            if (rest.empty() || rest.back() != '/') continue;
            digits = rest.substr(0, rest.size() - 1);
        }
        if (digits.empty()) continue;
        bool all_digits = true;
        for (char c : digits) if (c < '0' || c > '9') { all_digits = false; break; }
        if (!all_digits) continue;
        long v = strtol(digits.c_str(), nullptr, 10);
        if (v > best) best = (int)v;
    }
    return best;
}

// --- WinHTTP wrappers --------------------------------------------------------

bool http_get_text(const std::string &url, const wchar_t *accept, size_t max_bytes,
                   uint32_t timeout_ms, std::string &body, std::string &error) {
    FbHttpResponse resp = {};
    if (!fb_http_get_https(url.c_str(), accept, max_bytes, timeout_ms, &resp)) {
        fb_http_response_free(&resp);
        error = "Network request failed";
        return false;
    }
    if (resp.status_code != 200u || !resp.body || resp.body_len == 0) {
        char buf[96];
        snprintf(buf, sizeof(buf), "HTTP status %u", (unsigned)resp.status_code);
        error = buf;
        fb_http_response_free(&resp);
        return false;
    }
    body.assign((const char *)resp.body, resp.body_len);
    fb_http_response_free(&resp);
    return true;
}

struct DownloadCbCtx {
    ProgressFn cb = nullptr;
    void *user = nullptr;
    uint64_t total_hint = 0;
    uint64_t last_emit_ms = 0;
    int last_pct = -1;
};

void download_progress_cb(uint64_t downloaded, uint64_t total, void *user) {
    DownloadCbCtx *ctx = (DownloadCbCtx *)user;
    if (!ctx || !ctx->cb) return;
    uint64_t eff_total = total > 0 ? total : ctx->total_hint;
    int pct = 0;
    if (eff_total > 0) {
        uint64_t p = downloaded * 100u / eff_total;
        pct = (int)(p > 99u ? 99u : p);
    }
    uint64_t now = GetTickCount64();
    if (ctx->last_pct >= 0 && pct < ctx->last_pct + 2 && now - ctx->last_emit_ms < 100u) return;
    ctx->last_pct = pct;
    ctx->last_emit_ms = now;
    Progress prog;
    prog.stage = "downloading";
    prog.percent = pct;
    prog.downloaded = downloaded;
    prog.total = eff_total;
    prog.message = "Downloading wallpaper...";
    ctx->cb(prog, ctx->user);
}

bool download_to_file(const std::string &url, const std::wstring &path, size_t max_bytes,
                      uint32_t timeout_ms, ProgressFn cb, void *user, uint64_t total_hint) {
    DownloadCbCtx ctx;
    ctx.cb = cb;
    ctx.user = user;
    ctx.total_hint = total_hint;
    char content_type[128] = {};
    return fb_http_download_to_file_https(url.c_str(), path.c_str(), max_bytes, timeout_ms,
                                          content_type, sizeof(content_type),
                                          cb ? download_progress_cb : nullptr, &ctx);
}

// --- Media sniffing ----------------------------------------------------------

bool read_head(const std::wstring &path, uint8_t *buf, size_t cap, size_t &got) {
    got = 0;
    HANDLE hf = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hf == INVALID_HANDLE_VALUE) return false;
    DWORD rd = 0;
    BOOL ok = ReadFile(hf, buf, (DWORD)cap, &rd, nullptr);
    CloseHandle(hf);
    if (!ok) return false;
    got = rd;
    return true;
}

} // namespace

std::wstring widen(const std::string &s) {
    if (s.empty()) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0u, s.data(), (int)s.size(), nullptr, 0);
    if (n <= 0) return std::wstring();
    std::wstring out((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0u, s.data(), (int)s.size(), &out[0], n);
    return out;
}

std::string narrow(const std::wstring &s) {
    if (s.empty()) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0u, s.data(), (int)s.size(), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return std::string();
    std::string out((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0u, s.data(), (int)s.size(), &out[0], n, nullptr, nullptr);
    return out;
}

const char *source_key(int provider) {
    switch (provider) {
        case Wallhaven: return "wallhaven";
        case Nasa: return "nasa";
        case Wikimedia: return "wikimedia";
        case MotionBgs: return "motionbgs";
        case Wallsflow: return "wallsflow";
        default: return "";
    }
}

const wchar_t *provider_label(int provider) {
    switch (provider) {
        case Wallhaven: return L"Wallhaven";
        case Nasa: return L"NASA Live";
        case Wikimedia: return L"Wikimedia";
        case MotionBgs: return L"MotionBGs";
        case Wallsflow: return L"Wallsflow";
        default: return L"Discover";
    }
}

const wchar_t *provider_note(int provider) {
    switch (provider) {
        case Wallhaven: return L"Free static SFW wallpapers (4K/8K/ultrawide) from wallhaven.cc";
        case Nasa: return L"Public Domain space & Earth video loops from NASA";
        case Wikimedia: return L"Open-licensed video loops from Wikimedia Commons";
        case MotionBgs: return L"Free animated live wallpapers (MP4) from MotionBGs";
        case Wallsflow: return L"Browse live wallpapers on Wallsflow (opens in browser)";
        default: return L"";
    }
}

bool validate_download_url(const std::string &url) {
    char host[256] = {};
    char path[1792] = {};
    return fb_http_validate_https_url(url.c_str(), host, sizeof(host), path, sizeof(path));
}

bool is_media_file(const std::wstring &path) {
    uint8_t head[16] = {};
    size_t got = 0;
    if (!read_head(path, head, sizeof(head), got) || got < 4) return false;
    if (head[0] == 0xFF && head[1] == 0xD8 && head[2] == 0xFF) return true;              // JPEG
    if (got >= 8 && head[0] == 0x89 && head[1] == 'P' && head[2] == 'N' && head[3] == 'G') return true;
    if (head[0] == 'G' && head[1] == 'I' && head[2] == 'F' && head[3] == '8') return true;
    if (head[0] == 'B' && head[1] == 'M') return true;
    if (got >= 12 && memcmp(head, "RIFF", 4) == 0 && memcmp(head + 8, "WEBP", 4) == 0) return true;
    if (got >= 12 && memcmp(head, "RIFF", 4) == 0 && memcmp(head + 8, "AVI ", 4) == 0) return true;
    if (got >= 8 && memcmp(head + 4, "ftyp", 4) == 0) return true;                        // MP4/MOV
    if (head[0] == 0x1A && head[1] == 0x45 && head[2] == 0xDF && head[3] == 0xA3) return true; // WebM/MKV
    if (memcmp(head, "OggS", 4) == 0) return true;
    return false;
}

bool is_video_file(const std::wstring &path) {
    uint8_t head[16] = {};
    size_t got = 0;
    if (!read_head(path, head, sizeof(head), got) || got < 8) return false;
    if (memcmp(head + 4, "ftyp", 4) == 0) return true;
    if (head[0] == 0x1A && head[1] == 0x45 && head[2] == 0xDF && head[3] == 0xA3) return true;
    if (got >= 12 && memcmp(head, "RIFF", 4) == 0 && memcmp(head + 8, "AVI ", 4) == 0) return true;
    if (memcmp(head, "OggS", 4) == 0) return true;
    return false;
}

std::string item_media_extension(const Item &item) {
    std::string url = item.download_url;
    size_t q = url.find('?');
    if (q != std::string::npos) url = url.substr(0, q);
    url = to_lower(url);
    static const char *kExts[] = {"mp4", "webm", "ogv", "jpg", "jpeg", "png", "webp", "gif"};
    for (const char *ext : kExts) {
        if (ends_with(url, std::string(".") + ext)) {
            if (strcmp(ext, "jpeg") == 0) return "jpg";
            return ext;
        }
    }
    if (to_lower(item.wallpaper_type) == "video") return "mp4";
    return "jpg";
}

std::wstring item_folder(const std::wstring &downloads_root, const std::string &id) {
    std::string slug = sanitize_folder_slug(id);
    if (slug.empty()) slug = "item";
    return downloads_root + L"\\" + widen(slug);
}

std::vector<std::string> list_installed(const std::wstring &downloads_root) {
    std::vector<std::string> out;
    std::wstring pattern = downloads_root + L"\\*";
    WIN32_FIND_DATAW fd = {};
    HANDLE hf = FindFirstFileW(pattern.c_str(), &fd);
    if (hf == INVALID_HANDLE_VALUE) return out;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        if (fd.cFileName[0] == L'.') continue;
        out.push_back(narrow(fd.cFileName));
    } while (FindNextFileW(hf, &fd));
    FindClose(hf);
    return out;
}

// --- Provider fetchers -------------------------------------------------------

namespace {

PageResult fetch_wallhaven(const Query &q, const std::vector<std::string> &installed) {
    PageResult res;
    res.source = "wallhaven";
    res.page = q.page < 1 ? 1 : q.page;
    res.request = q.request;

    const char *cats = q.hide_anime ? "101" : "111";
    std::string sorting = q.sort;
    if (!(sorting == "views" || sorting == "favorites" || sorting == "date_added" ||
          sorting == "random" || sorting == "relevance")) {
        sorting = "toplist";
    }
    std::string url = std::string("https://wallhaven.cc/api/v1/search?categories=") + cats +
                      "&purity=100&sorting=" + sorting + "&page=" + std::to_string(res.page);
    if (sorting == "toplist") url += "&topRange=1M";
    std::string search = trim_ws(q.search);
    if (!search.empty()) url += "&q=" + url_encode_component(search);
    std::string resolution = q.resolution;
    resolution.erase(std::remove(resolution.begin(), resolution.end(), ' '), resolution.end());
    if (!resolution.empty()) url += "&atleast=" + url_encode_component(resolution);

    std::string body;
    if (!http_get_text(url, L"Accept: application/json", kMaxJsonBytes, 20000u, body, res.error)) {
        return res;
    }
    fbjson::Value root;
    if (!fbjson::parse(body.data(), body.size(), root) || !root.is_object()) {
        res.error = "Invalid Wallhaven JSON response";
        return res;
    }
    const fbjson::Value *data = root.get("data");
    if (!data || !data->is_array()) {
        res.error = "Wallhaven response missing `data` array";
        return res;
    }
    if (const fbjson::Value *meta = root.get("meta")) {
        if (const fbjson::Value *cp = meta->get("current_page")) {
            int64_t v = cp->as_i64(0);
            if (v > 0) res.page = (int)v;
        }
        if (const fbjson::Value *lp = meta->get("last_page")) {
            int64_t v = lp->as_i64(1);
            res.total_pages = (int)(v < 1 ? 1 : v);
        }
        if (const fbjson::Value *tt = meta->get("total")) res.total_count = (uint64_t)tt->as_i64(0);
    }

    for (size_t i = 0; i < data->size(); ++i) {
        const fbjson::Value *entry = data->at(i);
        if (!entry || !entry->is_object()) continue;
        const fbjson::Value *vid = entry->get("id");
        const fbjson::Value *vpath = entry->get("path");
        if (!vid || !vid->is_string() || !vpath || !vpath->is_string()) continue;
        std::string raw_id = vid->as_str();
        std::string download_url = vpath->as_str();

        Item it;
        it.source = "wallhaven";
        it.id = "wh-" + raw_id;
        it.download_url = download_url;
        it.preview_url = download_url;
        if (const fbjson::Value *th = entry->get("thumbs")) {
            const fbjson::Value *large = th->get("large");
            const fbjson::Value *orig = th->get("original");
            if (large && large->is_string()) it.preview_url = large->as_str();
            else if (orig && orig->is_string()) it.preview_url = orig->as_str();
        }
        std::string resolution;
        if (const fbjson::Value *vr = entry->get("resolution")) {
            resolution = vr->as_str();
            resolution = replace_all(resolution, "x", " x ");
        }
        std::string category = "general";
        if (const fbjson::Value *vc = entry->get("category")) {
            if (vc->is_string() && !vc->as_str().empty()) category = vc->as_str();
        }
        std::string cat_label = capitalize(category);
        int64_t views = 0, favorites = 0;
        if (const fbjson::Value *vv = entry->get("views")) views = vv->as_i64(0);
        if (const fbjson::Value *vf = entry->get("favorites")) favorites = vf->as_i64(0);
        if (const fbjson::Value *vfz = entry->get("file_size")) it.file_size_bytes = (uint64_t)vfz->as_i64(0);
        if (const fbjson::Value *vu = entry->get("url")) {
            if (vu->is_string() && !vu->as_str().empty()) it.source_url = vu->as_str();
        }
        if (it.source_url.empty()) it.source_url = "https://wallhaven.cc/w/" + raw_id;

        it.resolution = resolution;
        std::string res_tag = resolution.empty() ? "HD" : resolution;
        it.title = "Wallhaven " + raw_id + " (" + res_tag + ")";
        it.description = cat_label + " wallpaper on Wallhaven \xC2\xB7 " + std::to_string(views) +
                         " views \xC2\xB7 " + std::to_string(favorites) + " favorites.";
        it.author = "Wallhaven Community";
        it.license = "Personal Use (Wallhaven)";
        it.wallpaper_type = "Image";
        it.tags = {"Wallhaven", cat_label};
        it.installed = std::find(installed.begin(), installed.end(), it.id) != installed.end();
        res.items.push_back(std::move(it));
    }
    if (res.items.empty()) res.total_count = 0;
    return res;
}

std::string resolve_nasa_mp4_url(const std::string &manifest_url, std::string &error) {
    if (!validate_download_url(manifest_url)) {
        error = "Untrusted NASA asset URL";
        return std::string();
    }
    std::string body;
    if (!http_get_text(manifest_url, L"Accept: application/json", kMaxJsonBytes, 20000u, body, error)) {
        return std::string();
    }
    fbjson::Value root;
    if (!fbjson::parse(body.data(), body.size(), root) || !root.is_object()) {
        error = "Failed to parse NASA asset manifest";
        return std::string();
    }
    std::vector<std::string> hrefs;
    const fbjson::Value *collection = root.get("collection");
    const fbjson::Value *items = collection ? collection->get("items") : nullptr;
    if (items && items->is_array()) {
        for (size_t i = 0; i < items->size(); ++i) {
            const fbjson::Value *entry = items->at(i);
            if (!entry) continue;
            const fbjson::Value *href = entry->get("href");
            if (!href || !href->is_string()) continue;
            std::string h = href->as_str();
            h = replace_all(h, "http://", "https://");
            h = replace_all(h, " ", "%20");
            if (ends_with_ci(h, ".mp4")) hrefs.push_back(h);
        }
    }
    if (hrefs.empty()) {
        error = "No MP4 video stream found in this NASA asset";
        return std::string();
    }
    static const char *kPreferred[] = {"~medium.mp4", "~large.mp4", "~orig.mp4", "~small.mp4"};
    for (const char *pref : kPreferred) {
        for (const std::string &h : hrefs) {
            if (ends_with_ci(h, pref)) return h;
        }
    }
    return hrefs.front();
}

std::string resolve_motionbgs_mp4_url(const std::string &page_url, std::string &error) {
    char host[256] = {};
    char path[1792] = {};
    if (!fb_http_validate_https_url(page_url.c_str(), host, sizeof(host), path, sizeof(path))) {
        error = "Untrusted MotionBGs URL";
        return std::string();
    }
    std::string host_l = to_lower(host);
    if (host_l != "motionbgs.com" && host_l != "www.motionbgs.com") {
        error = "Untrusted MotionBGs page host";
        return std::string();
    }
    std::string body;
    if (!http_get_text(page_url, L"Accept: text/html", kMaxJsonBytes, 20000u, body, error)) {
        return std::string();
    }
    size_t cursor = 0;
    while (true) {
        size_t start = body.find("<a ", cursor);
        if (start == std::string::npos) break;
        size_t end = body.find('>', start);
        if (end == std::string::npos) break;
        std::string tag = body.substr(start, end - start + 1);
        std::string href;
        if (html_attr(tag, "href", href) && starts_with(href, "/dl/")) {
            return std::string("https://motionbgs.com") + href;
        }
        cursor = end + 1;
    }
    error = "MotionBGs download link was not found on the wallpaper page";
    return std::string();
}

PageResult fetch_nasa(const Query &q, const std::vector<std::string> &installed) {
    PageResult res;
    res.source = "nasa";
    res.page = q.page < 1 ? 1 : q.page;
    res.request = q.request;

    std::string search = trim_ws(q.search);
    if (search.empty()) search = "timelapse";
    std::string url = "https://images-api.nasa.gov/search?q=" + url_encode_component(search) +
                      "&media_type=video&page=" + std::to_string(res.page) + "&page_size=24";
    std::string body;
    if (!http_get_text(url, L"Accept: application/json", kMaxJsonBytes, 20000u, body, res.error)) {
        return res;
    }
    fbjson::Value root;
    if (!fbjson::parse(body.data(), body.size(), root) || !root.is_object()) {
        res.error = "Invalid NASA API JSON response";
        return res;
    }
    const fbjson::Value *collection = root.get("collection");
    if (!collection) {
        res.error = "NASA API response missing `collection`";
        return res;
    }
    uint64_t total_count = 0;
    if (const fbjson::Value *metadata = collection->get("metadata")) {
        if (const fbjson::Value *th = metadata->get("total_hits")) total_count = (uint64_t)th->as_i64(0);
    }
    res.total_count = total_count;
    uint64_t capped = total_count > 2400u ? 2400u : total_count;
    res.total_pages = (int)((capped + 23u) / 24u);
    if (res.total_pages < 1) res.total_pages = 1;

    const fbjson::Value *entries = collection->get("items");
    if (entries && entries->is_array()) {
        for (size_t i = 0; i < entries->size(); ++i) {
            const fbjson::Value *entry = entries->at(i);
            if (!entry) continue;
            const fbjson::Value *data = entry->get("data");
            const fbjson::Value *meta = data ? data->at(0) : nullptr;
            if (!meta) continue;
            const fbjson::Value *vid = meta->get("nasa_id");
            if (!vid || !vid->is_string()) continue;
            std::string nasa_id = vid->as_str();
            if (nasa_id.empty()) continue;

            Item it;
            it.source = "nasa";
            it.id = "nasa-" + sanitize_folder_slug(nasa_id);
            it.title = trim_ws(meta->get("title") ? meta->get("title")->as_str(nasa_id.c_str()) : nasa_id);
            if (it.title.empty()) it.title = nasa_id;
            std::string raw_desc = trim_ws(meta->get("description") ? meta->get("description")->as_str() : "");
            it.description = utf8_truncate(strip_html_basic(raw_desc), 260);
            std::string center = "NASA";
            if (const fbjson::Value *vc = meta->get("center")) {
                if (vc->is_string() && !vc->as_str().empty()) center = vc->as_str();
            }
            if (const fbjson::Value *links = entry->get("links")) {
                const fbjson::Value *chosen = nullptr;
                if (links->is_array()) {
                    for (size_t k = 0; k < links->size(); ++k) {
                        const fbjson::Value *l = links->at(k);
                        if (!l) continue;
                        const fbjson::Value *rel = l->get("rel");
                        if (rel && rel->as_str() == "preview") { chosen = l; break; }
                        if (!chosen && k == 0) chosen = l;
                    }
                }
                if (chosen) {
                    if (const fbjson::Value *href = chosen->get("href")) it.preview_url = href->as_str();
                }
            }
            it.preview_url = replace_all(it.preview_url, "http://", "https://");
            it.preview_url = replace_all(it.preview_url, " ", "%20");
            it.download_url = "https://images-api.nasa.gov/asset/" + url_encode_component(nasa_id);
            it.source_url = "https://images.nasa.gov/details/" + nasa_id;
            it.author = "NASA (" + center + ")";
            it.license = "Public Domain (NASA)";
            it.wallpaper_type = "Video";
            it.resolution = "HD MP4";
            it.tags.push_back("Space");
            if (const fbjson::Value *kw = meta->get("keywords")) {
                if (kw->is_array()) {
                    int taken = 0;
                    for (size_t k = 0; k < kw->size() && taken < 4; ++k) {
                        const fbjson::Value *v = kw->at(k);
                        if (!v || !v->is_string()) continue;
                        std::string s = trim_ws(v->as_str());
                        if (s.empty()) continue;
                        bool dup = false;
                        for (const std::string &t : it.tags) {
                            if (to_lower(t) == to_lower(s)) { dup = true; break; }
                        }
                        if (!dup) { it.tags.push_back(s); ++taken; }
                    }
                }
            }
            it.installed = std::find(installed.begin(), installed.end(), it.id) != installed.end();
            res.items.push_back(std::move(it));
        }
    }
    return res;
}

bool is_open_wikimedia_license(const std::string &lic) {
    std::string low = to_lower(lic);
    return low.find("cc0") != std::string::npos ||
           low.find("public domain") != std::string::npos ||
           low.find("pd-") != std::string::npos ||
           starts_with(low, "pd") ||
           low.find("cc by") != std::string::npos ||
           low.find("cc-by") != std::string::npos;
}

PageResult fetch_wikimedia(const Query &q, const std::vector<std::string> &installed) {
    PageResult res;
    res.source = "wikimedia";
    res.page = q.page < 1 ? 1 : q.page;
    res.request = q.request;

    std::string search = trim_ws(q.search);
    std::string path;
    int cat_total_pages = -1;
    if (search.empty()) {
        int idx = res.page - 1;
        if (idx < 0) idx = 0;
        if (idx >= kWikimediaCategoryCount) idx = kWikimediaCategoryCount - 1;
        std::string cat = kWikimediaCategories[idx];
        path = "/w/api.php?action=query&generator=categorymembers&gcmtitle=" +
               url_encode_component(cat) +
               "&gcmtype=file&gcmlimit=16&prop=imageinfo&iiprop=url%7Csize%7Cmime%7Cextmetadata"
               "&iiextmetadatafilter=LicenseShortName%7CArtist%7CImageDescription"
               "&iiurlwidth=360&format=json";
        cat_total_pages = kWikimediaCategoryCount;
    } else {
        int offset = (res.page - 1) * 16;
        std::string full_q = "filetype:video " + search;
        path = "/w/api.php?action=query&generator=search&gsrnamespace=6&gsrsearch=" +
               url_encode_component(full_q) + "&gsrlimit=16&gsroffset=" + std::to_string(offset) +
               "&prop=imageinfo&iiprop=url%7Csize%7Cmime%7Cextmetadata"
               "&iiextmetadatafilter=LicenseShortName%7CArtist%7CImageDescription"
               "&iiurlwidth=360&format=json";
    }
    std::string url = "https://commons.wikimedia.org" + path;
    std::string body;
    if (!http_get_text(url, L"Accept: application/json", kMaxJsonBytes, 25000u, body, res.error)) {
        return res;
    }
    fbjson::Value root;
    if (!fbjson::parse(body.data(), body.size(), root) || !root.is_object()) {
        res.error = "Invalid Wikimedia Commons JSON response";
        return res;
    }
    if (const fbjson::Value *err = root.get("error")) {
        const fbjson::Value *info = err->get("info");
        res.error = std::string("Wikimedia Commons: ") + (info ? info->as_str("error") : "error");
        return res;
    }
    const fbjson::Value *query = root.get("query");
    const fbjson::Value *pages = query ? query->get("pages") : nullptr;
    if (!pages || !pages->is_object()) {
        res.total_pages = res.page;
        return res;
    }

    for (const auto &member : pages->members) {
        const fbjson::Value *entry = &member.second;
        if (!entry || !entry->is_object()) continue;
        const fbjson::Value *vt = entry->get("title");
        if (!vt || !vt->is_string()) continue;
        std::string raw_title = vt->as_str();
        const fbjson::Value *imageinfo = entry->get("imageinfo");
        const fbjson::Value *ii = imageinfo ? imageinfo->at(0) : nullptr;
        if (!ii) continue;
        std::string mime = ii->get("mime") ? ii->get("mime")->as_str() : "";
        if (!(mime == "video/webm" || mime == "video/mp4" || mime == "video/ogg")) continue;
        std::string download_url = ii->get("url") ? ii->get("url")->as_str() : "";
        if (download_url.empty()) continue;

        const fbjson::Value *extmeta = ii->get("extmetadata");
        std::string license;
        std::string author = "Wikimedia Commons Contributor";
        std::string desc;
        if (extmeta) {
            const fbjson::Value *vlic = extmeta->get("LicenseShortName");
            const fbjson::Value *vval = vlic ? vlic->get("value") : nullptr;
            if (vval && vval->is_string()) license = strip_html_basic(vval->as_str());
            if (!is_open_wikimedia_license(license)) continue;
            const fbjson::Value *vart = extmeta->get("Artist");
            const fbjson::Value *vaval = vart ? vart->get("value") : nullptr;
            if (vaval && vaval->is_string()) {
                std::string a = strip_html_basic(vaval->as_str());
                if (!a.empty()) author = a;
            }
            const fbjson::Value *vdesc = extmeta->get("ImageDescription");
            const fbjson::Value *vdval = vdesc ? vdesc->get("value") : nullptr;
            if (vdval && vdval->is_string()) desc = utf8_truncate(strip_html_basic(vdval->as_str()), 240);
        } else {
            continue;
        }
        std::string preview_url = ii->get("thumburl") ? ii->get("thumburl")->as_str() : "";
        uint64_t width = (uint64_t)ii->get("width") ? (uint64_t)ii->get("width")->as_i64(0) : 0;
        uint64_t height = (uint64_t)ii->get("height") ? (uint64_t)ii->get("height")->as_i64(0) : 0;
        uint64_t fsize = (uint64_t)ii->get("size") ? (uint64_t)ii->get("size")->as_i64(0) : 0;
        if (fsize > kMaxWallpaperBytes) continue;

        Item it;
        it.source = "wikimedia";
        it.title = raw_title;
        if (starts_with(it.title, "File:")) it.title = it.title.substr(5);
        size_t dot = it.title.rfind('.');
        if (dot != std::string::npos) it.title = it.title.substr(0, dot);
        it.title = replace_all(it.title, "_", " ");
        it.description = desc;
        it.preview_url = preview_url;
        it.download_url = download_url;
        it.source_url = ii->get("descriptionurl") ? ii->get("descriptionurl")->as_str() : "";
        if (it.source_url.empty()) {
            it.source_url = "https://commons.wikimedia.org/wiki/" + url_encode_component(raw_title);
        }
        it.author = utf8_truncate(author, 80);
        it.license = license;
        it.wallpaper_type = "Video";
        if (width > 0 && height > 0) {
            it.resolution = std::to_string(width) + " x " + std::to_string(height);
        }
        it.file_size_bytes = fsize;
        it.tags = {"Wikimedia", "Loop"};
        it.id = "wm-" + hex12(fnv1a_64(raw_title));
        it.installed = std::find(installed.begin(), installed.end(), it.id) != installed.end();
        res.items.push_back(std::move(it));
    }

    std::sort(res.items.begin(), res.items.end(),
              [](const Item &a, const Item &b) { return a.title < b.title; });
    bool has_continue = root.get("continue") != nullptr;
    res.total_pages = has_continue ? res.page + 1 : res.page;
    if (cat_total_pages > 0) res.total_pages = cat_total_pages;
    res.total_count = res.items.size();
    return res;
}

PageResult parse_motionbgs_html(const std::string &html, const std::vector<std::string> &installed,
                                int page, int total_pages) {
    PageResult res;
    res.source = "motionbgs";
    res.page = page;
    res.total_pages = total_pages < 1 ? 1 : total_pages;

    std::vector<std::string> seen;
    size_t cursor = 0;
    while (true) {
        size_t start = html.find("<a ", cursor);
        if (start == std::string::npos) break;
        size_t end_rel = html.find("</a>", start);
        if (end_rel == std::string::npos) break;
        size_t end = end_rel + 4;
        std::string block = html.substr(start, end - start);
        cursor = end;

        std::string href;
        if (!html_attr(block, "href", href)) continue;
        if (href.empty() || href[0] != '/') continue;
        if (std::find(seen.begin(), seen.end(), href) != seen.end()) continue;
        seen.push_back(href);

        std::string raw_title;
        if (!html_class_text(block, "ttl", raw_title)) continue;
        std::string title = strip_html_basic(raw_title);
        if (title.empty()) continue;

        std::string src;
        std::string preview_url;
        if (html_attr(block, "src", src)) {
            std::string abs = absolute_https_url("https://motionbgs.com", src);
            if (validate_download_url(abs)) preview_url = abs;
        }
        std::string raw_res;
        std::string resolution;
        if (html_class_text(block, "frm", raw_res)) resolution = strip_html_basic(raw_res);

        Item it;
        it.source = "motionbgs";
        it.title = title;
        it.preview_url = preview_url;
        it.source_url = std::string("https://motionbgs.com") + href;
        it.download_url = it.source_url;
        std::string num = numeric_id_after(preview_url, "/media/");
        it.id = "mb-" + (num.empty() ? sanitize_folder_slug(href.substr(1)) : num);
        it.description = "Animated live wallpaper from MotionBGs. It belongs to its creator and may not be free to reuse.";
        it.author = "MotionBGs Community";
        it.license = "Personal Use (MotionBGs)";
        it.wallpaper_type = "Video";
        it.resolution = resolution;
        it.tags = {"MotionBGs", "Live Wallpaper"};
        if (!resolution.empty()) it.tags.push_back(resolution);
        it.installed = std::find(installed.begin(), installed.end(), it.id) != installed.end();
        res.items.push_back(std::move(it));
    }
    if (res.total_pages <= 1) res.total_count = res.items.size();
    return res;
}

PageResult fetch_motionbgs(const Query &q, const std::vector<std::string> &installed) {
    PageResult res;
    res.source = "motionbgs";
    res.page = q.page < 1 ? 1 : q.page;
    res.request = q.request;
    std::string search = trim_ws(q.search);
    std::string first_path = search.empty() ? "/" : ("/search?q=" + url_encode_component(search));
    std::string html;
    if (!http_get_text("https://motionbgs.com" + first_path, L"Accept: text/html",
                       kMaxJsonBytes, 20000u, html, res.error)) {
        return res;
    }
    std::string base;
    bool have_base = pagination_base(html, base);
    int total_pages = have_base ? pagination_max_page(html, base) : 1;
    if (res.page > 1) {
        if (!have_base) {
            res.page = res.page - 1 < 1 ? 1 : res.page - 1;
            res.total_pages = 1;
            return res;
        }
        std::string path = page_path(base, res.page);
        if (!http_get_text("https://motionbgs.com" + path, L"Accept: text/html",
                           kMaxJsonBytes, 20000u, html, res.error)) {
            return res;
        }
        int mx = pagination_max_page(html, base);
        if (mx > total_pages) total_pages = mx;
    }
    PageResult parsed = parse_motionbgs_html(html, installed, res.page, total_pages);
    parsed.request = q.request;
    return parsed;
}

PageResult fetch_wallsflow(const Query &q, const std::vector<std::string> &installed) {
    PageResult res;
    res.source = "wallsflow";
    res.page = q.page < 1 ? 1 : q.page;
    res.request = q.request;
    std::string path = res.page <= 1 ? "/live-wallpapers/"
                                      : ("/live-wallpapers/page/" + std::to_string(res.page) + "/");
    std::string html;
    if (!http_get_text("https://wallsflow.com" + path, L"Accept: text/html",
                       kMaxJsonBytes, 20000u, html, res.error)) {
        return res;
    }
    int total_pages = pagination_max_page(html, "/live-wallpapers/page/");
    if (total_pages < res.page) total_pages = res.page;
    res.total_pages = total_pages;

    std::vector<std::string> seen;
    size_t cursor = 0;
    while (true) {
        size_t start = html.find("<article class=\"story", cursor);
        if (start == std::string::npos) break;
        size_t end_rel = html.find("</article>", start);
        if (end_rel == std::string::npos) break;
        size_t end = end_rel + 10;
        std::string block = html.substr(start, end - start);
        cursor = end;

        std::string video_src;
        if (!html_attr(block, "data-video-src", video_src)) continue;
        std::string source_url;
        if (!html_attr(block, "href", source_url)) continue;
        if (!(starts_with(source_url, "https://wallsflow.com/") ||
              starts_with(source_url, "https://www.wallsflow.com/"))) continue;
        if (std::find(seen.begin(), seen.end(), source_url) != seen.end()) continue;
        seen.push_back(source_url);

        std::string title;
        size_t h2 = block.find("<h2");
        if (h2 != std::string::npos) {
            size_t h2end = block.find("</h2>", h2);
            if (h2end != std::string::npos) title = strip_html_basic(block.substr(h2, h2end - h2));
        }
        if (title.empty()) continue;

        std::string preview_url;
        std::string img_tag;
        if (html_first_tag(block, "img", img_tag)) {
            std::string src;
            if (html_attr(img_tag, "src", src)) {
                std::string abs = absolute_https_url("https://wallsflow.com", src);
                if (validate_download_url(abs)) preview_url = abs;
            }
        }

        Item it;
        it.source = "wallsflow";
        it.title = title;
        it.description = "Live wallpaper from Wallsflow. It belongs to its creator and may not be free to reuse.";
        it.preview_url = preview_url;
        it.download_url.clear();
        it.source_url = source_url;
        it.author = "Wallsflow Community";
        it.license = "Personal Use (Wallsflow)";
        it.wallpaper_type = "Video";
        it.id = "wf-" + wallsflow_item_id(source_url);
        it.tags = {"Wallsflow", "Live Wallpaper"};
        it.installed = std::find(installed.begin(), installed.end(), it.id) != installed.end();
        res.items.push_back(std::move(it));
    }
    res.total_count = res.total_pages > 1 ? 0 : res.items.size();
    return res;
}

std::string json_escape(const std::string &s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    snprintf(buf, sizeof(buf), "\\u%04x", (unsigned)c);
                    out += buf;
                } else {
                    out.push_back((char)c);
                }
        }
    }
    return out;
}

} // namespace

PageResult fetch_page(const Query &q, const std::vector<std::string> &installed_ids) {
    PageResult res;
    switch (q.provider) {
        case Wallhaven: res = fetch_wallhaven(q, installed_ids); break;
        case Nasa: res = fetch_nasa(q, installed_ids); break;
        case Wikimedia: res = fetch_wikimedia(q, installed_ids); break;
        case MotionBgs: res = fetch_motionbgs(q, installed_ids); break;
        case Wallsflow: res = fetch_wallsflow(q, installed_ids); break;
        default: {
            res.source = "";
            res.error = "Unsupported source";
            res.request = q.request;
            break;
        }
    }
    res.request = q.request;
    if (res.source.empty()) res.source = source_key(q.provider);
    return res;
}

bool download_item(const Item &item, const std::wstring &downloads_root, DownloadResult &out,
                   ProgressFn on_progress, void *user) {
    out = DownloadResult{};
    auto emit = [&](const char *stage, int percent, uint64_t dl, uint64_t total, const char *msg) {
        if (!on_progress) return;
        Progress p;
        p.stage = stage;
        p.percent = percent;
        p.downloaded = dl;
        p.total = total;
        p.message = msg;
        on_progress(p, user);
    };

    if (item.source == "wallsflow") {
        out.browse_only = true;
        out.error = "Wallsflow wallpapers are downloaded on wallsflow.com";
        return false;
    }
    std::string slug = sanitize_folder_slug(item.id);
    if (slug.empty()) {
        out.error = "Invalid wallpaper identifier";
        return false;
    }
    std::wstring folder = downloads_root + L"\\" + widen(slug);
    fb::ensure_dir_recursive(folder.c_str());

    emit("connecting", 0, 0, item.file_size_bytes,
         item.source == "nasa" ? "Resolving NASA HD video stream..." :
         (item.source == "motionbgs" ? "Resolving MotionBGs 4K video stream..." :
          "Connecting to media server..."));

    std::string media_url = item.download_url;
    std::string error;
    if (item.source == "nasa") {
        media_url = resolve_nasa_mp4_url(item.download_url, error);
        if (media_url.empty()) { out.error = error; return false; }
    } else if (item.source == "motionbgs") {
        media_url = resolve_motionbgs_mp4_url(item.download_url, error);
        if (media_url.empty()) { out.error = error; return false; }
    }
    if (!validate_download_url(media_url)) {
        out.error = "Untrusted download URL";
        return false;
    }
    std::string ext = item_media_extension(item);
    // Use the resolved URL extension when available (e.g. NASA manifest -> .mp4).
    {
        std::string probe = media_url;
        size_t qm = probe.find('?');
        if (qm != std::string::npos) probe = probe.substr(0, qm);
        probe = to_lower(probe);
        if (ends_with(probe, ".webm")) ext = "webm";
        else if (ends_with(probe, ".mp4")) ext = "mp4";
        else if (ends_with(probe, ".ogv")) ext = "ogv";
        else if (ends_with(probe, ".jpg") || ends_with(probe, ".jpeg")) ext = "jpg";
        else if (ends_with(probe, ".png")) ext = "png";
        else if (ends_with(probe, ".webp")) ext = "webp";
        else if (ends_with(probe, ".gif")) ext = "gif";
    }
    std::string media_name = "wallpaper." + ext;
    std::wstring media_path = folder + L"\\" + widen(media_name);

    if (!fb::file_exists(media_path.c_str())) {
        std::wstring tmp = media_path + L".tmp";
        if (!download_to_file(media_url, tmp, kMaxWallpaperBytes, 120000u, on_progress, user,
                              item.file_size_bytes)) {
            DeleteFileW(tmp.c_str());
            out.error = "Download failed";
            return false;
        }
        if (item.source == "motionbgs" && !is_video_file(tmp)) {
            DeleteFileW(tmp.c_str());
            out.error = "The server did not send a video file";
            return false;
        }
        if (!is_media_file(tmp)) {
            DeleteFileW(tmp.c_str());
            out.error = "The server did not send a picture or video";
            return false;
        }
        DeleteFileW(media_path.c_str());
        if (!MoveFileExW(tmp.c_str(), media_path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            DeleteFileW(tmp.c_str());
            out.error = "Failed to save download";
            return false;
        }
    }

    emit("saving", 100, item.file_size_bytes, item.file_size_bytes,
         "Finalizing & launching wallpaper...");

    std::string preview_name;
    std::wstring preview_path;
    if (!item.preview_url.empty() && validate_download_url(item.preview_url)) {
        std::string purl = item.preview_url;
        std::string base = purl;
        size_t qm = base.find('?');
        if (qm != std::string::npos) base = base.substr(0, qm);
        base = to_lower(base);
        std::string pext = "jpg";
        if (ends_with(base, ".png")) pext = "png";
        else if (ends_with(base, ".webp")) pext = "webp";
        else if (ends_with(base, ".gif")) pext = "gif";
        std::string pname = "preview." + pext;
        std::wstring ppath = folder + L"\\" + widen(pname);
        if (!fb::file_exists(ppath.c_str())) {
            std::wstring ptmp = ppath + L".tmp";
            if (download_to_file(purl, ptmp, kMaxPreviewBytes, 20000u, nullptr, nullptr, 0u) &&
                is_media_file(ptmp)) {
                DeleteFileW(ppath.c_str());
                if (!MoveFileExW(ptmp.c_str(), ppath.c_str(), MOVEFILE_REPLACE_EXISTING)) {
                    DeleteFileW(ptmp.c_str());
                }
            } else {
                DeleteFileW(ptmp.c_str());
            }
        }
        if (fb::file_exists(ppath.c_str())) {
            preview_name = pname;
            preview_path = ppath;
        }
    }
    if (preview_name.empty() && to_lower(item.wallpaper_type) == "image") {
        preview_name = media_name;
        preview_path = media_path;
    }

    std::vector<std::string> desc_parts;
    if (!trim_ws(item.description).empty()) desc_parts.push_back(trim_ws(item.description));
    if (!trim_ws(item.author).empty()) desc_parts.push_back("Credit: " + trim_ws(item.author));
    if (!trim_ws(item.license).empty()) desc_parts.push_back("License: " + trim_ws(item.license));
    if (!trim_ws(item.source_url).empty()) desc_parts.push_back("Source: " + trim_ws(item.source_url));
    std::string joined;
    for (size_t i = 0; i < desc_parts.size(); ++i) {
        if (i) joined += " \xC2\xB7 ";
        joined += desc_parts[i];
    }

    std::string project;
    project += "{\n";
    project += "  \"title\": \"" + json_escape(item.title) + "\",\n";
    project += "  \"type\": \"" + std::string(to_lower(item.wallpaper_type) == "image" ? "image" : "video") + "\",\n";
    project += "  \"file\": \"" + json_escape(media_name) + "\",\n";
    project += "  \"preview\": \"" + json_escape(preview_name) + "\",\n";
    project += "  \"description\": \"" + json_escape(joined) + "\",\n";
    project += "  \"contentrating\": \"Everyone\",\n";
    project += "  \"tags\": [";
    for (size_t i = 0; i < item.tags.size(); ++i) {
        if (i) project += ", ";
        project += "\"" + json_escape(item.tags[i]) + "\"";
    }
    project += "],\n";
    project += "  \"workshopid\": \"" + json_escape(item.id) + "\",\n";
    project += "  \"source\": \"" + json_escape(item.source) + "\",\n";
    project += "  \"source_url\": \"" + json_escape(item.source_url) + "\",\n";
    project += "  \"resolution\": \"" + json_escape(item.resolution) + "\"\n";
    project += "}\n";
    std::wstring project_path = folder + L"\\project.json";
    fb::write_file_atomic(project_path.c_str(), project.data(), project.size());

    out.ok = true;
    out.folder = folder;
    out.media_path = media_path;
    out.preview_path = preview_path;
    return true;
}

} // namespace disc
} // namespace fb
