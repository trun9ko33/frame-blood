// Pure C23 strict HTTPS allow-list WinHTTP client & FIPS 180-4 SHA-256 helper (pkg/ui/c/winhttp_win.c).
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

#include "winhttp_win.h"

#include <windows.h>
#include <winhttp.h>
#include <stdlib.h>
#include <string.h>

static int fb_ascii_tolower(int c) {
    return (c >= 'A' && c <= 'Z') ? (c + 32) : c;
}

static bool fb_str_eq_ci(const char *a, const char *b) {
    if (!a || !b) return false;
    while (*a != '\0' && *b != '\0') {
        if (fb_ascii_tolower((unsigned char)*a) != fb_ascii_tolower((unsigned char)*b)) {
            return false;
        }
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

static void fb_ccopy(char *dst, size_t cap, const char *src, size_t len) {
    if (!dst || cap == 0u) return;
    size_t n = (len + 1u < cap) ? len : (cap - 1u);
    if (n > 0u && src) memcpy(dst, src, n);
    dst[n] = '\0';
}

bool fb_http_is_allowed_host(const char *host) {
    static const char *const kAllowedHosts[] = {
        "wallhaven.cc",
        "w.wallhaven.cc",
        "th.wallhaven.cc",
        "images-api.nasa.gov",
        "images-assets.nasa.gov",
        "commons.wikimedia.org",
        "upload.wikimedia.org",
        "thumb.wikimedia.org",
        "motionbgs.com",
        "www.motionbgs.com",
        "wallsflow.com",
        "www.wallsflow.com",
        "cloud.wallsflow.com",
        "steamcommunity.com",
        "api.steampowered.com",
        "steamuserimages-a.akamaihd.net",
        "images.steamusercontent.com",
        "api.github.com",
        "github.com",
        "objects.githubusercontent.com",
    };
    if (!host || host[0] == '\0') return false;
    for (size_t i = 0u; i < sizeof(kAllowedHosts) / sizeof(kAllowedHosts[0]); i++) {
        if (fb_str_eq_ci(host, kAllowedHosts[i])) return true;
    }
    return false;
}

bool fb_http_validate_https_url(const char *url, char *out_host, size_t host_cap,
                                char *out_path, size_t path_cap) {
    if (!url || strncmp(url, "https://", 8u) != 0) return false;
    const char *rest = url + 8;
    if (*rest == '\0') return false;

    const char *p = rest;
    while (*p != '\0' && *p != '/' && *p != '?' && *p != '#') {
        unsigned char ch = (unsigned char)*p;
        if (ch < 32u || ch == 127u || ch == '@') return false;
        p++;
    }
    size_t auth_len = (size_t)(p - rest);
    if (auth_len == 0u || auth_len >= 256u) return false;

    char host_buf[256];
    fb_ccopy(host_buf, sizeof(host_buf), rest, auth_len);
    char *colon = strchr(host_buf, ':');
    if (colon != NULL) {
        if (strcmp(colon + 1, "443") != 0) return false;
        *colon = '\0';
    }
    if (!fb_http_is_allowed_host(host_buf)) return false;

    if (out_host && host_cap > 0u) {
        fb_ccopy(out_host, host_cap, host_buf, strlen(host_buf));
    }
    if (out_path && path_cap > 0u) {
        if (*p == '\0') {
            fb_ccopy(out_path, path_cap, "/", 1u);
        } else {
            const char *frag = strchr(p, '#');
            size_t plen = frag ? (size_t)(frag - p) : strlen(p);
            for (size_t i = 0u; i < plen; i++) {
                unsigned char ch = (unsigned char)p[i];
                if (ch < 32u || ch == 127u) return false;
            }
            fb_ccopy(out_path, path_cap, p, plen);
        }
    }
    return true;
}

// Strips embedded/trailing NULs and ASCII whitespace from WinHTTP header strings.
// Guarantees NUL termination within `header[0..len_chars)` even if input fills `len_chars`.
size_t fb_http_trim_header_w(wchar_t *header, size_t len_chars) {
    if (!header || len_chars == 0u) return 0u;
    size_t max_chars = len_chars - 1u;
    size_t start = 0u;
    while (start < max_chars && (header[start] == L' ' || header[start] == L'\t' ||
           header[start] == L'\r' || header[start] == L'\n')) {
        start++;
    }
    size_t end = start;
    while (end < max_chars && header[end] != L'\0') {
        end++;
    }
    while (end > start && (header[end - 1u] == L' ' || header[end - 1u] == L'\t' ||
           header[end - 1u] == L'\r' || header[end - 1u] == L'\n' || header[end - 1u] == L'\0')) {
        end--;
    }
    size_t out_len = end - start;
    if (out_len > max_chars) out_len = max_chars;
    if (start > 0u && out_len > 0u) {
        memmove(header, header + start, out_len * sizeof(wchar_t));
    }
    header[out_len] = L'\0';
    return out_len;
}

// -----------------------------------------------------------------------------
// FIPS 180-4 SHA-256 (pure C23, zero external crypto deps)
// -----------------------------------------------------------------------------
static inline uint32_t fb_rotr32(uint32_t x, uint32_t n) {
    return (x >> n) | (x << (32u - n));
}

static void fb_sha256_compress(uint32_t st[8], const uint8_t blk[64]) {
    static const uint32_t k[64] = {
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
        0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
        0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
        0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
        0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
        0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
        0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
        0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
    };
    uint32_t w[64];
    for (uint32_t i = 0u; i < 16u; i++) {
        w[i] = ((uint32_t)blk[i * 4u] << 24) | ((uint32_t)blk[i * 4u + 1u] << 16) |
               ((uint32_t)blk[i * 4u + 2u] << 8) | (uint32_t)blk[i * 4u + 3u];
    }
    for (uint32_t i = 16u; i < 64u; i++) {
        uint32_t s0 = fb_rotr32(w[i - 15u], 7u) ^ fb_rotr32(w[i - 15u], 18u) ^ (w[i - 15u] >> 3);
        uint32_t s1 = fb_rotr32(w[i - 2u], 17u) ^ fb_rotr32(w[i - 2u], 19u) ^ (w[i - 2u] >> 10);
        w[i] = w[i - 16u] + s0 + w[i - 7u] + s1;
    }
    uint32_t a = st[0], b = st[1], c = st[2], d = st[3];
    uint32_t e = st[4], f = st[5], g = st[6], h = st[7];
    for (uint32_t i = 0u; i < 64u; i++) {
        uint32_t S1 = fb_rotr32(e, 6u) ^ fb_rotr32(e, 11u) ^ fb_rotr32(e, 25u);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = h + S1 + ch + k[i] + w[i];
        uint32_t S0 = fb_rotr32(a, 2u) ^ fb_rotr32(a, 13u) ^ fb_rotr32(a, 22u);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = S0 + maj;
        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    st[0] += a; st[1] += b; st[2] += c; st[3] += d;
    st[4] += e; st[5] += f; st[6] += g; st[7] += h;
}

void fb_sha256_bytes(const uint8_t *data, size_t len, uint8_t out_digest[32]) {
    uint32_t st[8] = {
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u
    };
    size_t off = 0u;
    while (len - off >= 64u) {
        fb_sha256_compress(st, data + off);
        off += 64u;
    }
    uint8_t tail[128];
    memset(tail, 0, sizeof(tail));
    size_t rem = len - off;
    if (rem > 0u && data) memcpy(tail, data + off, rem);
    tail[rem] = 0x80u;
    size_t pad_len = (rem < 56u) ? 64u : 128u;
    uint64_t bit_len = (uint64_t)len * 8uLL;
    for (size_t i = 0u; i < 8u; i++) {
        tail[pad_len - 1u - i] = (uint8_t)(bit_len >> (i * 8u));
    }
    fb_sha256_compress(st, tail);
    if (pad_len == 128u) fb_sha256_compress(st, tail + 64);

    for (uint32_t i = 0u; i < 8u; i++) {
        out_digest[i * 4u]      = (uint8_t)(st[i] >> 24);
        out_digest[i * 4u + 1u] = (uint8_t)(st[i] >> 16);
        out_digest[i * 4u + 2u] = (uint8_t)(st[i] >> 8);
        out_digest[i * 4u + 3u] = (uint8_t)(st[i]);
    }
}

void fb_sha256_hex(const uint8_t *data, size_t len, char out_hex[65]) {
    static const char kHex[] = "0123456789abcdef";
    uint8_t d[32];
    fb_sha256_bytes(data, len, d);
    for (size_t i = 0u; i < 32u; i++) {
        out_hex[i * 2u]      = kHex[(d[i] >> 4) & 0xFu];
        out_hex[i * 2u + 1u] = kHex[d[i] & 0xFu];
    }
    out_hex[64] = '\0';
}

bool fb_sha256_hex_eq_ct(const char *a, const char *b) {
    if (!a || !b) return false;
    uint8_t diff = 0u;
    for (size_t i = 0u; i < 64u; i++) {
        unsigned char ca = (unsigned char)a[i];
        unsigned char cb = (unsigned char)b[i];
        if (ca == '\0' || cb == '\0') return false;
        diff |= (uint8_t)(fb_ascii_tolower(ca) ^ fb_ascii_tolower(cb));
    }
    return a[64] == '\0' && b[64] == '\0' && diff == 0u;
}

static size_t fb_skip_bom(const uint8_t *buf, size_t pos, size_t end) {
    if (end - pos >= 3u && buf[pos] == 0xEFu && buf[pos + 1u] == 0xBBu && buf[pos + 2u] == 0xBFu) {
        return pos + 3u;
    }
    return pos;
}

bool fb_sha256sums_find(const uint8_t *manifest, size_t manifest_len,
                        const char *filename, char out_hex[65]) {
    if (!manifest || !filename || !out_hex) return false;
    size_t pos = fb_skip_bom(manifest, 0u, manifest_len);
    while (pos < manifest_len) {
        size_t line_end = pos;
        while (line_end < manifest_len && manifest[line_end] != '\n' && manifest[line_end] != '\r') {
            line_end++;
        }
        size_t p = fb_skip_bom(manifest, pos, line_end);
        while (p < line_end && (manifest[p] == ' ' || manifest[p] == '\t')) p++;
        if (line_end - p > 65u) {
            size_t hash_start = p;
            size_t hash_len = 0u;
            while (p < line_end && manifest[p] != ' ' && manifest[p] != '\t') { p++; hash_len++; }
            while (p < line_end && (manifest[p] == ' ' || manifest[p] == '\t')) p++;
            if (p < line_end && manifest[p] == '*') p++;
            size_t name_len = line_end - p;
            if (hash_len == 64u && name_len == strlen(filename)) {
                bool match = true;
                for (size_t i = 0u; i < name_len; i++) {
                    if (fb_ascii_tolower(manifest[p + i]) != fb_ascii_tolower((unsigned char)filename[i])) {
                        match = false;
                        break;
                    }
                }
                if (match) {
                    for (size_t i = 0u; i < 64u; i++) {
                        out_hex[i] = (char)fb_ascii_tolower(manifest[hash_start + i]);
                    }
                    out_hex[64] = '\0';
                    return true;
                }
            }
        }
        pos = line_end;
        while (pos < manifest_len && (manifest[pos] == '\n' || manifest[pos] == '\r')) pos++;
    }
    return false;
}

// -----------------------------------------------------------------------------
// WinHTTP strict HTTPS client with manual redirect validation & NUL-trimming
// -----------------------------------------------------------------------------
static bool fb_utf8_to_wide(const char *src, wchar_t *dst, size_t cap) {
    if (!src || !dst || cap == 0u) return false;
    int n = MultiByteToWideChar(CP_UTF8, 0u, src, -1, dst, (int)cap);
    return n > 0;
}

static bool fb_wide_to_utf8(const wchar_t *src, char *dst, size_t cap) {
    if (!src || !dst || cap == 0u) return false;
    int n = WideCharToMultiByte(CP_UTF8, 0u, src, -1, dst, (int)cap, NULL, NULL);
    return n > 0;
}

// Resolves a Location header (absolute, scheme-relative, root-relative or path-relative)
// against the current URL. Non-HTTPS absolute redirects are upgraded to HTTPS so the
// allow-list + certificate checks still apply.
static bool fb_http_resolve_redirect(const char *base_url, const char *location,
                                     char *out, size_t cap) {
    if (!base_url || !location || !out || cap == 0u) return false;
    while (*location == ' ' || *location == '\t' || *location == '\r' || *location == '\n') location++;
    size_t loc_len = strlen(location);
    while (loc_len > 0u && (location[loc_len - 1u] == ' ' || location[loc_len - 1u] == '\r' ||
                            location[loc_len - 1u] == '\n' || location[loc_len - 1u] == '\t')) {
        loc_len--;
    }
    if (loc_len == 0u) return false;
    const char *scheme_end = strstr(base_url, "://");
    if (!scheme_end) return false;
    size_t origin_len = (size_t)(scheme_end - base_url) + 3u;
    const char *host_start = scheme_end + 3u;
    const char *host_end = strchr(host_start, '/');
    if (!host_end) host_end = host_start + strlen(host_start);
    size_t host_len = (size_t)(host_end - host_start);

    char joined[2048];
    if (loc_len >= 8u && (strncmp(location, "https://", 8u) == 0 ||
                          strncmp(location, "HTTPS://", 8u) == 0)) {
        if (loc_len >= sizeof(joined)) return false;
        memcpy(joined, location, loc_len);
        joined[loc_len] = '\0';
    } else if (loc_len >= 7u && (strncmp(location, "http://", 7u) == 0 ||
                                 strncmp(location, "HTTP://", 7u) == 0)) {
        if (loc_len - 7u + 8u >= sizeof(joined)) return false;
        memcpy(joined, "https://", 8u);
        memcpy(joined + 8u, location + 7u, loc_len - 7u);
        joined[loc_len + 1u] = '\0';
    } else if (loc_len >= 2u && location[0] == '/' && location[1] == '/') {
        if (5u + loc_len >= sizeof(joined)) return false;
        memcpy(joined, "https:", 6u);
        memcpy(joined + 6u, location, loc_len);
        joined[6u + loc_len] = '\0';
    } else if (location[0] == '/') {
        if (origin_len + host_len + loc_len >= sizeof(joined)) return false;
        memcpy(joined, base_url, origin_len + host_len);
        memcpy(joined + origin_len + host_len, location, loc_len);
        joined[origin_len + host_len + loc_len] = '\0';
    } else {
        // Path-relative: base up to the last '/' before any query.
        const char *query = strchr(base_url, '?');
        size_t base_len = query ? (size_t)(query - base_url) : strlen(base_url);
        const char *slash = NULL;
        for (size_t i = base_len; i > origin_len + host_len; i--) {
            if (base_url[i - 1u] == '/') { slash = base_url + i - 1u; break; }
        }
        size_t dir_len = slash ? (size_t)(slash - base_url + 1u) : (origin_len + host_len + 1u);
        if (dir_len + loc_len >= sizeof(joined)) return false;
        memcpy(joined, base_url, dir_len);
        if (!slash && joined[dir_len - 1u] != '/') joined[dir_len++] = '/';
        memcpy(joined + dir_len, location, loc_len);
        joined[dir_len + loc_len] = '\0';
    }
    if (strlen(joined) >= cap) return false;
    fb_ccopy(out, cap, joined, strlen(joined));
    return true;
}

void fb_http_response_free(FbHttpResponse *resp) {
    if (!resp) return;
    free(resp->body);
    memset(resp, 0, sizeof(*resp));
}

bool fb_http_get_https(const char *url, const wchar_t *accept_hdr,
                       size_t max_bytes, uint32_t timeout_ms,
                       FbHttpResponse *out_resp) {
    if (!url || !out_resp) return false;
    memset(out_resp, 0, sizeof(*out_resp));

    char cur_url[2048];
    fb_ccopy(cur_url, sizeof(cur_url), url, strlen(url));
    if (max_bytes == 0u) max_bytes = FB_HTTP_MAX_JSON_BYTES;
    if (timeout_ms == 0u) timeout_ms = 15000u;

    HINTERNET session = WinHttpOpen(L"frame-blood/1.0",
                                    WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                    WINHTTP_NO_PROXY_NAME,
                                    WINHTTP_NO_PROXY_BYPASS, 0u);
    if (!session) return false;
    WinHttpSetTimeouts(session, (int)timeout_ms, (int)timeout_ms, (int)timeout_ms, (int)timeout_ms);
    /* WinHTTP's default protocol mask omits TLS 1.3; Cloudflare-fronted hosts (e.g.
       cloud.wallsflow.com) only negotiate TLS 1.3, so enable TLS 1.2 + TLS 1.3 explicitly. */
    {
        DWORD secure_protos = (DWORD)WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 | 0x00002000u; /* TLS1.3 */
        WinHttpSetOption(session, WINHTTP_OPTION_SECURE_PROTOCOLS, &secure_protos, (DWORD)sizeof(secure_protos));
    }

    bool ok = false;
    for (uint32_t hop = 0u; hop <= FB_HTTP_MAX_REDIRECTS; hop++) {
        char host[256];
        char path[1792];
        if (!fb_http_validate_https_url(cur_url, host, sizeof(host), path, sizeof(path))) {
            break;
        }
        wchar_t whost[256];
        wchar_t wpath[1792];
        if (!fb_utf8_to_wide(host, whost, 256u) || !fb_utf8_to_wide(path, wpath, 1792u)) {
            break;
        }

        HINTERNET conn = WinHttpConnect(session, whost, INTERNET_DEFAULT_HTTPS_PORT, 0u);
        if (!conn) break;

        HINTERNET req = WinHttpOpenRequest(conn, L"GET", wpath, NULL,
                                           WINHTTP_NO_REFERER,
                                           WINHTTP_DEFAULT_ACCEPT_TYPES,
                                           WINHTTP_FLAG_SECURE);
        if (!req) {
            WinHttpCloseHandle(conn);
            break;
        }

        DWORD redir_policy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
        WinHttpSetOption(req, WINHTTP_OPTION_REDIRECT_POLICY, &redir_policy, (DWORD)sizeof(redir_policy));

        if (accept_hdr && accept_hdr[0] != L'\0') {
            WinHttpAddRequestHeaders(req, accept_hdr, (DWORD)-1, WINHTTP_ADDREQ_FLAG_ADD);
        }

        if (!WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0u,
                                WINHTTP_NO_REQUEST_DATA, 0u, 0u, 0u) ||
            !WinHttpReceiveResponse(req, NULL)) {
            WinHttpCloseHandle(req);
            WinHttpCloseHandle(conn);
            break;
        }

        DWORD status = 0u;
        DWORD status_sz = (DWORD)sizeof(status);
        WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_sz, WINHTTP_NO_HEADER_INDEX);
        out_resp->status_code = (uint32_t)status;

        if (status == 301u || status == 302u || status == 303u || status == 307u || status == 308u) {
            wchar_t loc_w[2048];
            DWORD loc_bytes = (DWORD)sizeof(loc_w);
            memset(loc_w, 0, sizeof(loc_w));
            BOOL got = WinHttpQueryHeaders(req, WINHTTP_QUERY_LOCATION,
                                           WINHTTP_HEADER_NAME_BY_INDEX, loc_w, &loc_bytes,
                                           WINHTTP_NO_HEADER_INDEX);
            WinHttpCloseHandle(req);
            WinHttpCloseHandle(conn);
            if (!got || hop == FB_HTTP_MAX_REDIRECTS) break;
            size_t trimmed = fb_http_trim_header_w(loc_w, sizeof(loc_w) / sizeof(loc_w[0]));
            char loc_u8[1024] = {};
            if (trimmed == 0u || !fb_wide_to_utf8(loc_w, loc_u8, sizeof(loc_u8))) break;
            char next_url[2048] = {};
            if (!fb_http_resolve_redirect(cur_url, loc_u8, next_url, sizeof(next_url))) break;
            fb_ccopy(cur_url, sizeof(cur_url), next_url, strlen(next_url));
            continue;
        }

        size_t cap = 4096u;
        if (cap > max_bytes) cap = max_bytes;
        uint8_t *buf = (uint8_t *)malloc(cap);
        if (!buf) {
            WinHttpCloseHandle(req);
            WinHttpCloseHandle(conn);
            break;
        }
        size_t len = 0u;
        bool read_ok = true;
        for (;;) {
            DWORD avail = 0u;
            if (!WinHttpQueryDataAvailable(req, &avail)) { read_ok = false; break; }
            if (avail == 0u) break;
            if (len + avail > max_bytes) {
                out_resp->truncated = true;
                read_ok = false;
                break;
            }
            if (len + avail > cap) {
                size_t new_cap = cap * 2u;
                if (new_cap < len + avail) new_cap = len + avail;
                if (new_cap > max_bytes) new_cap = max_bytes;
                uint8_t *nb = (uint8_t *)realloc(buf, new_cap);
                if (!nb) { read_ok = false; break; }
                buf = nb;
                cap = new_cap;
            }
            DWORD got = 0u;
            if (!WinHttpReadData(req, buf + len, avail, &got)) { read_ok = false; break; }
            if (got == 0u) break;
            len += got;
        }

        WinHttpCloseHandle(req);
        WinHttpCloseHandle(conn);
        if (read_ok) {
            out_resp->body = buf;
            out_resp->body_len = len;
            ok = true;
        } else {
            free(buf);
        }
        break;
    }

    WinHttpCloseHandle(session);
    return ok;
}

// -----------------------------------------------------------------------------
// Streaming HTTPS download with validated redirects + byte progress
// -----------------------------------------------------------------------------
bool fb_http_download_to_file_https(const char *url, const wchar_t *out_path,
                                    size_t max_bytes, uint32_t timeout_ms,
                                    char *out_content_type, size_t ct_cap,
                                    FbHttpProgressFn on_progress, void *user) {
    if (!url || !out_path || out_path[0] == L'\0') return false;
    if (out_content_type && ct_cap > 0u) out_content_type[0] = '\0';
    if (max_bytes == 0u) max_bytes = FB_HTTP_MAX_DOWNLOAD_BYTES;
    if (timeout_ms == 0u) timeout_ms = 30000u;

    char cur_url[2048];
    fb_ccopy(cur_url, sizeof(cur_url), url, strlen(url));

    HINTERNET session = WinHttpOpen(L"frame-blood/1.0",
                                    WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                    WINHTTP_NO_PROXY_NAME,
                                    WINHTTP_NO_PROXY_BYPASS, 0u);
    if (!session) return false;
    WinHttpSetTimeouts(session, (int)timeout_ms, (int)timeout_ms, (int)timeout_ms, (int)timeout_ms);
    {
        DWORD secure_protos = (DWORD)WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 | 0x00002000u; /* TLS1.3 */
        WinHttpSetOption(session, WINHTTP_OPTION_SECURE_PROTOCOLS, &secure_protos, (DWORD)sizeof(secure_protos));
    }

    bool ok = false;
    HANDLE hf = INVALID_HANDLE_VALUE;
    for (uint32_t hop = 0u; hop <= FB_HTTP_MAX_REDIRECTS; hop++) {
        char host[256];
        char path[1792];
        if (!fb_http_validate_https_url(cur_url, host, sizeof(host), path, sizeof(path))) break;
        wchar_t whost[256];
        wchar_t wpath[1792];
        if (!fb_utf8_to_wide(host, whost, 256u) || !fb_utf8_to_wide(path, wpath, 1792u)) break;

        HINTERNET conn = WinHttpConnect(session, whost, INTERNET_DEFAULT_HTTPS_PORT, 0u);
        if (!conn) break;
        HINTERNET req = WinHttpOpenRequest(conn, L"GET", wpath, NULL,
                                           WINHTTP_NO_REFERER,
                                           WINHTTP_DEFAULT_ACCEPT_TYPES,
                                           WINHTTP_FLAG_SECURE);
        if (!req) { WinHttpCloseHandle(conn); break; }
        DWORD redir_policy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
        WinHttpSetOption(req, WINHTTP_OPTION_REDIRECT_POLICY, &redir_policy, (DWORD)sizeof(redir_policy));
        WinHttpAddRequestHeaders(req, L"Accept: */*", (DWORD)-1, WINHTTP_ADDREQ_FLAG_ADD);

        if (!WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0u,
                                WINHTTP_NO_REQUEST_DATA, 0u, 0u, 0u) ||
            !WinHttpReceiveResponse(req, NULL)) {
            WinHttpCloseHandle(req);
            WinHttpCloseHandle(conn);
            break;
        }

        DWORD status = 0u;
        DWORD status_sz = (DWORD)sizeof(status);
        WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_sz, WINHTTP_NO_HEADER_INDEX);
        if (status == 301u || status == 302u || status == 303u || status == 307u || status == 308u) {
            wchar_t loc_w[2048];
            DWORD loc_bytes = (DWORD)sizeof(loc_w);
            memset(loc_w, 0, sizeof(loc_w));
            BOOL got = WinHttpQueryHeaders(req, WINHTTP_QUERY_LOCATION,
                                           WINHTTP_HEADER_NAME_BY_INDEX, loc_w, &loc_bytes,
                                           WINHTTP_NO_HEADER_INDEX);
            WinHttpCloseHandle(req);
            WinHttpCloseHandle(conn);
            if (!got || hop == FB_HTTP_MAX_REDIRECTS) break;
            size_t trimmed = fb_http_trim_header_w(loc_w, sizeof(loc_w) / sizeof(loc_w[0]));
            char loc_u8[1024] = {};
            char next_url[2048] = {};
            if (trimmed == 0u || !fb_wide_to_utf8(loc_w, loc_u8, sizeof(loc_u8))) break;
            if (!fb_http_resolve_redirect(cur_url, loc_u8, next_url, sizeof(next_url))) break;
            fb_ccopy(cur_url, sizeof(cur_url), next_url, strlen(next_url));
            continue;
        }
        if (status != 200u) {
            WinHttpCloseHandle(req);
            WinHttpCloseHandle(conn);
            break;
        }

        if (out_content_type && ct_cap > 0u) {
            wchar_t ct_w[128];
            DWORD ct_bytes = (DWORD)sizeof(ct_w);
            memset(ct_w, 0, sizeof(ct_w));
            if (WinHttpQueryHeaders(req, WINHTTP_QUERY_CONTENT_TYPE, WINHTTP_HEADER_NAME_BY_INDEX,
                                    ct_w, &ct_bytes, WINHTTP_NO_HEADER_INDEX)) {
                fb_http_trim_header_w(ct_w, sizeof(ct_w) / sizeof(ct_w[0]));
                fb_wide_to_utf8(ct_w, out_content_type, ct_cap);
            }
        }
        uint64_t total = 0u;
        {
            wchar_t len_w[64];
            DWORD len_bytes = (DWORD)sizeof(len_w);
            memset(len_w, 0, sizeof(len_w));
            if (WinHttpQueryHeaders(req, WINHTTP_QUERY_CONTENT_LENGTH, WINHTTP_HEADER_NAME_BY_INDEX,
                                    len_w, &len_bytes, WINHTTP_NO_HEADER_INDEX)) {
                fb_http_trim_header_w(len_w, sizeof(len_w) / sizeof(len_w[0]));
                for (size_t i = 0u; len_w[i] != L'\0'; i++) {
                    if (len_w[i] < L'0' || len_w[i] > L'9') { total = 0u; break; }
                    total = total * 10u + (uint64_t)(len_w[i] - L'0');
                }
            }
        }

        hf = CreateFileW(out_path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (hf == INVALID_HANDLE_VALUE) {
            WinHttpCloseHandle(req);
            WinHttpCloseHandle(conn);
            break;
        }
        uint64_t downloaded = 0u;
        bool write_ok = true;
        if (on_progress) on_progress(0u, total, user);
        uint8_t chunk[65536];
        for (;;) {
            DWORD avail = 0u;
            if (!WinHttpQueryDataAvailable(req, &avail)) { write_ok = false; break; }
            if (avail == 0u) break;
            DWORD want = avail > (DWORD)sizeof(chunk) ? (DWORD)sizeof(chunk) : avail;
            DWORD got = 0u;
            if (!WinHttpReadData(req, chunk, want, &got)) { write_ok = false; break; }
            if (got == 0u) break;
            if (downloaded + got > (uint64_t)max_bytes) { write_ok = false; break; }
            DWORD wrote = 0u;
            if (!WriteFile(hf, chunk, got, &wrote, NULL) || wrote != got) { write_ok = false; break; }
            downloaded += got;
            if (on_progress) on_progress(downloaded, total, user);
        }
        CloseHandle(hf);
        hf = INVALID_HANDLE_VALUE;
        WinHttpCloseHandle(req);
        WinHttpCloseHandle(conn);
        if (write_ok) {
            ok = true;
        } else {
            DeleteFileW(out_path);
        }
        break;
    }
    if (hf != INVALID_HANDLE_VALUE) CloseHandle(hf);
    WinHttpCloseHandle(session);
    return ok;
}
