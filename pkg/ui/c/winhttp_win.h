// Pure C23 strict HTTPS allow-list WinHTTP client & SHA-256 updater helper (pkg/ui/c/winhttp_win.h).
// Zero rustls/OpenSSL bloat; enforces TLS cert verification, manual redirect validation,
// NUL-trimmed headers, and UTF-8 BOM-stripped SHA256SUMS.txt parsing.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FB_HTTP_MAX_JSON_BYTES     (8u * 1024u * 1024u)
#define FB_HTTP_MAX_DOWNLOAD_BYTES (150u * 1024u * 1024u)
#define FB_HTTP_MAX_REDIRECTS      5u

typedef struct FbHttpResponse {
    uint32_t status_code;
    uint8_t *body;
    size_t   body_len;
    bool     truncated;
} FbHttpResponse;

// Strict HTTPS allow-list validators (usable on all platforms).
bool   fb_http_is_allowed_host(const char *host);
bool   fb_http_validate_https_url(const char *url, char *out_host, size_t host_cap,
                                  char *out_path, size_t path_cap);
size_t fb_http_trim_header_w(wchar_t *header, size_t len_chars);

// Pure C23 FIPS 180-4 SHA-256 & BOM-stripped SHA256SUMS.txt verification.
void fb_sha256_bytes(const uint8_t *data, size_t len, uint8_t out_digest[32]);
void fb_sha256_hex(const uint8_t *data, size_t len, char out_hex[65]);
bool fb_sha256_hex_eq_ct(const char *a, const char *b);
bool fb_sha256sums_find(const uint8_t *manifest, size_t manifest_len,
                        const char *filename, char out_hex[65]);

// Strict HTTPS GET via native WinHTTP (caller frees response body via fb_http_response_free).
bool fb_http_get_https(const char *url, const wchar_t *accept_hdr,
                       size_t max_bytes, uint32_t timeout_ms,
                       FbHttpResponse *out_resp);
void fb_http_response_free(FbHttpResponse *resp);

#ifdef __cplusplus
}
#endif
