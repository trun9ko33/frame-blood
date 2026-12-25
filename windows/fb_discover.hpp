// Keyless external wallpaper sources for the Manager Discover tab, ported from
// frame-rust crates/ui/src/sources.rs (Wallhaven, NASA, Wikimedia, MotionBGs, Wallsflow).
// All network I/O goes through the native WinHTTP C23 shim (pkg/ui/c/winhttp_win.c).
#pragma once

#include <stdint.h>
#include <stddef.h>

#include <string>
#include <vector>

namespace fb {
namespace disc {

enum Provider : int {
    Wallhaven = 0,
    Nasa = 1,
    Wikimedia = 2,
    MotionBgs = 3,
    Wallsflow = 4,
    ProviderCount = 5
};

struct Item {
    std::string id;
    std::string source;
    std::string title;
    std::string description;
    std::string preview_url;
    std::string download_url;   // direct media URL, NASA manifest URL or MotionBGs page URL
    std::string source_url;
    std::string author;
    std::string license;
    std::string wallpaper_type; // "Image" or "Video"
    std::string resolution;     // e.g. "3840 x 2160" (empty if unknown)
    std::vector<std::string> tags;
    uint64_t file_size_bytes = 0;
    bool installed = false;
};

struct Query {
    int provider = 0;
    std::string search;
    std::string sort;       // Wallhaven: toplist | views | favorites | date_added | random
    std::string resolution; // Wallhaven min resolution: "1920x1080" etc.
    bool hide_anime = false;
    int page = 1;
    uint64_t request = 0;
};

struct PageResult {
    std::string source;
    int page = 1;
    int total_pages = 1;
    uint64_t total_count = 0;
    std::vector<Item> items;
    std::string error;
    uint64_t request = 0;
};

struct Progress {
    std::string stage; // "connecting" | "downloading" | "saving"
    int percent = 0;
    uint64_t downloaded = 0;
    uint64_t total = 0;
    std::string message;
};

struct DownloadResult {
    bool ok = false;
    bool browse_only = false; // Wallsflow: open source_url in the browser instead
    std::string error;
    std::wstring folder;
    std::wstring media_path;
    std::wstring preview_path;
};

typedef void (*ProgressFn)(const Progress &p, void *user);

const char *source_key(int provider);
const wchar_t *provider_label(int provider);
const wchar_t *provider_note(int provider);

// Fetches and parses one page of results from the requested provider.
PageResult fetch_page(const Query &q, const std::vector<std::string> &installed_ids);

// Resolves provider-specific download URLs, downloads the media + preview, writes
// project.json into `<downloads_root>\\<id>\\` and returns the local media path.
bool download_item(const Item &item, const std::wstring &downloads_root, DownloadResult &out,
                   ProgressFn on_progress, void *user);

std::wstring item_folder(const std::wstring &downloads_root, const std::string &id);
std::vector<std::string> list_installed(const std::wstring &downloads_root);
bool validate_download_url(const std::string &url);
std::string item_media_extension(const Item &item);

bool is_media_file(const std::wstring &path);
bool is_video_file(const std::wstring &path);

// UTF-8 <-> UTF-16 helpers shared with the UI.
std::wstring widen(const std::string &s);
std::string narrow(const std::wstring &s);

} // namespace disc
} // namespace fb
