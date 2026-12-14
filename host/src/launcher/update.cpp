// See update.h.
#include "update.h"

#include <windows.h>
#include <winhttp.h>

#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

#include "project.h"
#include "settings.h"

namespace update {
namespace {

const wchar_t kHost[] = L"api.github.com";
const char kReleasePrefix[] = "https://github.com/ablindingnight/nice-crash/releases/";
const wchar_t kReleasesPage[] = L"https://github.com/ablindingnight/nice-crash/releases/latest";

std::mutex g_mu;
Result g_res;
bool g_started = false;  // a check (or the fake) has begun; a check that found the setting off has not
bool g_allowed = false;  // only the real launcher window checks, never the offscreen screenshot tests

std::wstring Wide(const std::string& s) {
    std::wstring w;
    for (unsigned char c : s) w += (wchar_t)c;  // tags and URLs are checked to be plain ASCII first
    return w;
}

// The first "key": "value" string in a JSON text. The release's own tag_name and html_url come before any nested
// object's (the author's html_url follows them), and GitHub's JSON escapes nothing in these two.
std::string JsonString(const std::string& j, const char* key) {
    std::string k = std::string("\"") + key + "\"";
    size_t p = j.find(k);
    if (p == std::string::npos) return "";
    p = j.find(':', p + k.size());
    if (p == std::string::npos) return "";
    p = j.find('"', p);
    if (p == std::string::npos) return "";
    size_t e = j.find('"', p + 1);
    if (e == std::string::npos || e - p > 300) return "";
    return j.substr(p + 1, e - p - 1);
}

bool PlainTag(const std::string& t) {
    if (t.empty() || t.size() > 64) return false;
    for (char c : t)
        if (!isalnum((unsigned char)c) && c != '.' && c != '-' && c != '_') return false;
    return true;
}

// GET https://api.github.com<path>, 6 s at most. Empty on any failure.
std::string Fetch(const wchar_t* path) {
    std::string body;
    HINTERNET s = WinHttpOpen(L"NiceCrash-launcher/" LAUNCHER_VERSION, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                              WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!s) return body;
    WinHttpSetTimeouts(s, 6000, 6000, 6000, 6000);
    HINTERNET c = WinHttpConnect(s, kHost, INTERNET_DEFAULT_HTTPS_PORT, 0);
    HINTERNET r = c ? WinHttpOpenRequest(c, L"GET", path, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                         WINHTTP_FLAG_SECURE)
                    : nullptr;
    const wchar_t* hdr = L"Accept: application/vnd.github+json\r\n";
    if (r && WinHttpSendRequest(r, hdr, (DWORD)-1L, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
        WinHttpReceiveResponse(r, nullptr)) {
        DWORD status = 0, sz = sizeof(status);
        WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                            &status, &sz, WINHTTP_NO_HEADER_INDEX);
        if (status == 200) {
            for (;;) {
                DWORD avail = 0, got = 0;
                if (!WinHttpQueryDataAvailable(r, &avail) || avail == 0) break;
                if (body.size() + avail > (1u << 20)) { body.clear(); break; }  // a release is a few KB
                std::vector<char> buf(avail);
                if (!WinHttpReadData(r, buf.data(), avail, &got) || got == 0) break;
                body.append(buf.data(), got);
            }
        }
    }
    if (r) WinHttpCloseHandle(r);
    if (c) WinHttpCloseHandle(c);
    WinHttpCloseHandle(s);
    return body;
}

void Finish(const std::string& tag, const std::string& html) {
    Result res;
    if (!PlainTag(tag)) {
        res.state = FAILED;
    } else {
        res.tag = Wide(tag);
        res.state = NewerThanUs(tag) ? AVAILABLE : UP_TO_DATE;
        // Only ever link to this project's own release pages.
        bool ok = html.compare(0, sizeof(kReleasePrefix) - 1, kReleasePrefix) == 0 && html.size() < 200;
        for (char ch : html)
            if ((unsigned char)ch <= ' ' || (unsigned char)ch >= 127) ok = false;
        res.url = ok ? Wide(html) : kReleasesPage;
    }
    std::lock_guard<std::mutex> l(g_mu);
    g_res = res;
}

void Check(bool nightly) {
    // Stable: the newest full release. Nightly: the newest release of any kind, previews included.
    std::string j = Fetch(nightly ? L"/repos/ablindingnight/nice-crash/releases?per_page=1"
                                  : L"/repos/ablindingnight/nice-crash/releases/latest");
    Finish(JsonString(j, "tag_name"), JsonString(j, "html_url"));
}

std::vector<int> Numbers(const std::string& v) {
    std::vector<int> n;
    size_t i = 0;
    while (i < v.size() && !isdigit((unsigned char)v[i])) i++;  // "v0.4" -> "0.4"
    while (i < v.size() && isdigit((unsigned char)v[i])) {
        int x = 0;
        while (i < v.size() && isdigit((unsigned char)v[i]) && x < 100000) x = x * 10 + (v[i++] - '0');
        n.push_back(x);
        if (i < v.size() && v[i] == '.') i++;
        else break;  // "-preview" and anything after it is a label, not a number
    }
    return n;
}

}  // namespace

bool NewerThanUs(const std::string& tag) {
    std::vector<int> a = Numbers(tag), b = Numbers(NICECRASH_VERSION);
    if (a.empty()) return false;
    size_t n = a.size() > b.size() ? a.size() : b.size();
    for (size_t i = 0; i < n; i++) {
        int x = i < a.size() ? a[i] : 0, y = i < b.size() ? b[i] : 0;
        if (x != y) return x > y;
    }
    // Same numbers: the final release (no label after them) is newer than its preview.
    bool tagLabelled = tag.find('-') != std::string::npos;
    return !tagLabelled && NICECRASH_VERSION_LABEL[0] != 0;
}

void Allow() {
    std::lock_guard<std::mutex> l(g_mu);
    g_allowed = true;
}

void Start() {
    std::lock_guard<std::mutex> l(g_mu);
    if (g_started) return;
    const char* fake = getenv("NICECRASH_UPDATE_FAKE");
    if (fake && *fake) {
        g_started = true;
        g_res.state = CHECKING;
        std::string t = fake;
        std::thread([t] { Finish(t, std::string(kReleasePrefix) + "tag/" + t); }).detach();
        return;
    }
    // Started by a game launcher that keeps Nice Crash up to date (Quiver Launcher, RecompLauncher: RECOMPLAUNCHER=1):
    // updates come from there, so the launcher doesn't offer its own.
    const char* managed = getenv("RECOMPLAUNCHER");
    if (managed && !strcmp(managed, "1")) {
        g_res.state = OFF;
        return;
    }
    if (!g_allowed || Settings_GetInt("launcher.check_updates") == 0) {
        g_res.state = OFF;  // turning the setting on later starts the check then
        return;
    }
    g_started = true;
    g_res.state = CHECKING;
    bool nightly = settings::Get("launcher.channel") == "nightly";
    std::thread([nightly] { Check(nightly); }).detach();
}

Result Get() {
    std::lock_guard<std::mutex> l(g_mu);
    Result r = g_res;
    // Turned off after the check started: show it off, whatever came back.
    if (r.state != OFF && Settings_GetInt("launcher.check_updates") == 0 && !getenv("NICECRASH_UPDATE_FAKE"))
        r.state = OFF;
    return r;
}

}  // namespace update
