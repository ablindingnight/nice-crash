// See update.h.
#include "update.h"

#include <windows.h>
#include <winhttp.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

#include "json.h"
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
int g_check = 0;         // its number: the answer of an older one is dropped
std::string g_channel;   // the channel it asked for
bool g_allowed = false;  // only the real launcher window checks, never the offscreen screenshot tests

const char kAssetPrefix[] = "https://github.com/ablindingnight/nice-crash/releases/download/";

std::wstring Wide(const std::string& s) {
    std::wstring w;
    for (unsigned char c : s) w += (wchar_t)c;  // tags and URLs are checked to be plain ASCII first
    return w;
}

bool PlainTag(const std::string& t) {
    if (t.empty() || t.size() > 64) return false;
    for (char c : t)
        if (!isalnum((unsigned char)c) && c != '.' && c != '-' && c != '_') return false;
    return true;
}

// Only ever this project's own release pages and files.
bool OurUrl(const std::string& u, const char* prefix) {
    if (u.compare(0, strlen(prefix), prefix) != 0 || u.size() > 250 || u.find("..") != std::string::npos) return false;
    for (char ch : u)
        if ((unsigned char)ch <= ' ' || (unsigned char)ch >= 127) return false;
    return true;
}

struct Answer {
    int status = 0;  // HTTP status; 0: no connection
    bool secureFailed = false;
    std::string body;
};

Answer FromTestFolder(const char* dir) {
    Answer a;
    if (FILE* f = fopen((std::string(dir) + "\\answer.txt").c_str(), "rb")) {
        char line[32] = "";
        if (fgets(line, sizeof line, f)) a.status = atoi(line);
        char b[4096];
        for (size_t n; (n = fread(b, 1, sizeof b, f)) > 0;) a.body.append(b, n);
        fclose(f);
    }
    return a;
}

// GET https://api.github.com<path>, 6 s at most.
Answer Fetch(const wchar_t* path) {
    Answer a;
    if (const char* t = getenv("NICECRASH_UPDATE_TEST")) return FromTestFolder(t);
    HINTERNET s = WinHttpOpen(L"NiceCrash-launcher/" LAUNCHER_VERSION, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                              WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!s) return a;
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
        a.status = (int)status;
        while (status == 200) {
            DWORD avail = 0, got = 0;
            if (!WinHttpQueryDataAvailable(r, &avail)) { a.status = 0; break; }  // cut off
            if (avail == 0) break;
            if (a.body.size() + avail > (2u << 20)) { a.body.clear(); break; }  // 20 releases are ~150 KB
            std::vector<char> buf(avail);
            if (!WinHttpReadData(r, buf.data(), avail, &got)) { a.status = 0; break; }
            if (got == 0) break;
            a.body.append(buf.data(), got);
        }
    } else {
        a.secureFailed = GetLastError() == ERROR_WINHTTP_SECURE_FAILURE;
    }
    if (r) WinHttpCloseHandle(r);
    if (c) WinHttpCloseHandle(c);
    WinHttpCloseHandle(s);
    return a;
}

void Finish(int check, const Result& res) {
    std::lock_guard<std::mutex> l(g_mu);
    if (check == g_check) g_res = res;
}

Result Failed(Why why) {
    Result r;
    r.state = FAILED;
    r.why = why;
    return r;
}

// "v0.4.5-preview4": the numbers, and the preview's own (a plain "-preview" is its first). 0: a final release.
struct Version {
    std::vector<int> n;
    int preview = 0;
};

int Number(const std::string& v, size_t& i) {
    int x = 0;
    for (; i < v.size() && isdigit((unsigned char)v[i]); i++)
        if (x < 100000) x = x * 10 + (v[i] - '0');
    return x;
}

Version Parse(const std::string& v) {
    Version r;
    size_t i = 0;
    while (i < v.size() && !isdigit((unsigned char)v[i]) && v[i] != '-') i++;  // "v0.4" -> "0.4"
    while (i < v.size() && isdigit((unsigned char)v[i])) {
        r.n.push_back(Number(v, i));
        if (i < v.size() && v[i] == '.') i++;
        else break;
    }
    if (i < v.size() && v[i] == '-') {  // a label
        while (i < v.size() && !isdigit((unsigned char)v[i])) i++;
        r.preview = i < v.size() ? Number(v, i) : 1;
        if (!r.preview) r.preview = 1;
    }
    return r;
}

// > 0: a is newer than b.
int Compare(const Version& a, const Version& b) {
    const size_t n = a.n.size() > b.n.size() ? a.n.size() : b.n.size();
    for (size_t i = 0; i < n; i++) {
        const int x = i < a.n.size() ? a.n[i] : 0, y = i < b.n.size() ? b.n[i] : 0;
        if (x != y) return x > y ? 1 : -1;
    }
    if (a.preview == b.preview) return 0;
    if (!a.preview || !b.preview) return a.preview ? -1 : 1;  // the final release is newer than its previews
    return a.preview > b.preview ? 1 : -1;
}

std::string Ours() { return NICECRASH_VERSION_LABEL[0] ? NICECRASH_VERSION "-" NICECRASH_VERSION_LABEL : NICECRASH_VERSION; }

Result FromRelease(const json::Value& rel) {
    const std::string tag = rel["tag_name"].str, html = rel["html_url"].str;
    if (!PlainTag(tag) || Parse(tag).n.empty()) return Failed(ODD_ANSWER);
    Result res;
    res.tag = Wide(tag);
    res.state = NewerThanUs(tag) ? AVAILABLE : UP_TO_DATE;
    res.url = OurUrl(html, kReleasePrefix) ? Wide(html) : kReleasesPage;
    for (const json::Value& a : rel["assets"].arr) {
        const std::string &name = a["name"].str, &url = a["browser_download_url"].str, &digest = a["digest"].str;
        const std::string end = "-windows-x64.zip";
        if (name.compare(0, 10, "NiceCrash-") != 0 || name.size() <= end.size() ||
            name.compare(name.size() - end.size(), end.size(), end) != 0)
            continue;
        bool hex = digest.size() == 71 && digest.compare(0, 7, "sha256:") == 0;
        for (size_t i = 7; hex && i < digest.size(); i++) hex = isxdigit((unsigned char)digest[i]) != 0;
        const double size = a["size"].num;
        if (!hex || !OurUrl(url, kAssetPrefix) || size < 1e6 || size > 500e6) continue;
        res.assetUrl = url;
        res.assetSha256 = digest.substr(7);
        for (char& c : res.assetSha256) c = (char)tolower((unsigned char)c);
        res.assetSize = (long long)size;
        break;
    }
    return res;
}

Result Judge(const Answer& a, bool nightly) {
    if (a.secureFailed) return Failed(SECURE_FAILED);
    if (a.status == 0) return Failed(NO_INTERNET);
    if (a.status == 403 || a.status == 429) return Failed(RATE_LIMITED);
    if (a.status >= 500) return Failed(GITHUB_TROUBLE);
    json::Value v;
    if (a.status != 200 || !json::Parse(a.body, v)) return Failed(ODD_ANSWER);
    if (!nightly) return FromRelease(v);
    // The highest version, not the one made last: a fix for an older version can come out after a newer one.
    const json::Value* best = nullptr;
    Version bestV;
    for (const json::Value& r : v.arr) {
        const std::string& tag = r["tag_name"].str;
        const Version x = Parse(tag);
        if (r["draft"].b || !PlainTag(tag) || x.n.empty()) continue;
        if (!best || Compare(x, bestV) > 0) best = &r, bestV = x;
    }
    return best ? FromRelease(*best) : Failed(ODD_ANSWER);
}

// Stable: the newest full release. Nightly: the newest release of any kind, previews included.
void Check(int check, bool nightly) {
    Finish(check, Judge(Fetch(nightly ? L"/repos/ablindingnight/nice-crash/releases?per_page=20"
                                      : L"/repos/ablindingnight/nice-crash/releases/latest"),
                        nightly));
}

}  // namespace

bool NewerThanUs(const std::string& tag) {
    const Version v = Parse(tag);
    return !v.n.empty() && Compare(v, Parse(Ours())) > 0;
}

std::wstring OurVersion() { return Wide(Ours()); }

bool Managed() {
    // Started by a game launcher that keeps Nice Crash up to date (Quiver Launcher, RecompLauncher: RECOMPLAUNCHER=1):
    // updates come from there, so the launcher doesn't offer its own.
    static const bool m = [] {
        const char* e = getenv("RECOMPLAUNCHER");
        return e && !strcmp(e, "1");
    }();
    return m;
}

std::wstring Describe(Why why) {
    switch (why) {
    case NO_INTERNET: return L"Couldn't reach GitHub. Is this PC online?";
    case RATE_LIMITED: return L"GitHub got too many requests from here. Try again in an hour.";
    case GITHUB_TROUBLE: return L"GitHub has trouble at the moment. Try again later.";
    case SECURE_FAILED: return L"No secure connection to GitHub. Check this PC's date and time.";
    case ODD_ANSWER: return L"GitHub's answer wasn't what we expected.";
    default: return L"";
    }
}

void Allow() {
    std::lock_guard<std::mutex> l(g_mu);
    g_allowed = true;
}

void Start() {
    std::lock_guard<std::mutex> l(g_mu);
    const std::string channel = settings::Get("launcher.channel");
    if (g_started && channel == g_channel) return;
    const char* fake = getenv("NICECRASH_UPDATE_FAKE");
    if (fake && *fake) {
        json::Value v, t;
        v.kind = json::Value::OBJ;
        t.kind = json::Value::STR;
        t.str = fake;
        v.obj.emplace_back("tag_name", t);
        t.str = std::string(kReleasePrefix) + "tag/" + fake;
        v.obj.emplace_back("html_url", t);
        g_started = true;
        g_channel = channel;
        g_res = FromRelease(v);
        return;
    }
    if (Managed() || !g_allowed || Settings_GetInt("launcher.check_updates") == 0) {
        g_res = Result();  // turning the setting on later starts the check then
        g_started = false;
        return;
    }
    g_started = true;
    g_channel = channel;
    g_res = Result();
    g_res.state = CHECKING;
    const int check = ++g_check;
    const bool nightly = channel == "nightly";
    std::thread([check, nightly] { Check(check, nightly); }).detach();
}

void CheckNow() {
    {
        std::lock_guard<std::mutex> l(g_mu);
        if (g_res.state == CHECKING) return;
        g_started = false;
    }
    Start();
}

Result Get() {
    std::lock_guard<std::mutex> l(g_mu);
    Result r = g_res;
    // Turned off after the check started: show it off, whatever came back.
    if (r.state != OFF && Settings_GetInt("launcher.check_updates") == 0 && !getenv("NICECRASH_UPDATE_FAKE"))
        r = Result();
    return r;
}

}  // namespace update
