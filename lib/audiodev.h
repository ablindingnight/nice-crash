// Sound output devices, shared by the launcher (Audio > Output device) and the game (sdk/ax.cpp). Header only.
//
// waveOut names a device in WAVEOUTCAPS.szPname, a 32-character field: longer names are cut to 31 characters
// ("Speakers (Built-in Audio Digita" for "Speakers (Built-in Audio Digital Stereo (HDMI))", GitHub issue 2).
// The full name comes from the device's Core Audio endpoint (waveOutMessage DRV_QUERYFUNCTIONINSTANCEID, then the
// endpoint's PKEY_Device_FriendlyName); where that is not available (old Windows, some Wine versions) the cut name
// is used. settings.ini audio.device holds the full name; AudioDev_Find also accepts the cut name (settings saved
// by v0.4.1 and older) and the endpoint id, and a unique prefix either way round.
#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>
#include <mmddk.h>
#include <objbase.h>
#include <mmdeviceapi.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <string>
#include <vector>

#ifndef DRV_QUERYFUNCTIONINSTANCEID
#define DRV_QUERYFUNCTIONINSTANCEID (DRV_RESERVED + 17)
#define DRV_QUERYFUNCTIONINSTANCEIDSIZE (DRV_RESERVED + 18)
#endif
#ifndef DRVM_MAPPER_PREFERRED_GET
#define DRVM_MAPPER_PREFERRED_GET (0x2000 + 21)
#endif

struct AudioDev {
    UINT id;               // waveOut device number
    std::string name;      // full name (UTF-8): the endpoint's friendly name, or the waveOut name
    std::string waveName;  // waveOut's name, cut to 31 characters when longer
    std::string endpoint;  // Core Audio endpoint id, "" when not known
};

inline std::string AudioDev_Utf8(const wchar_t* w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return std::string();
    std::string s(n - 1, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, &s[0], n, nullptr, nullptr);
    return s;
}

// The endpoint's friendly name, "" when it cannot be read. COM: initialised here when the thread has not done it.
inline std::string AudioDev_EndpointName(const std::wstring& endpoint) {
    static const CLSID kClsidEnum = {0xBCDE0395, 0xE52F, 0x467C, {0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E}};
    static const IID kIidEnum = {0xA95664D2, 0x9614, 0x4F35, {0xA7, 0x46, 0xDE, 0x8D, 0xB6, 0x36, 0x17, 0xE6}};
    static const PROPERTYKEY kFriendly = {{0xA45C254E, 0xDF1C, 0x4EFD, {0x80, 0x20, 0x67, 0xD1, 0x46, 0xA8, 0x50, 0xE0}}, 14};
    std::string out;
    HRESULT ci = CoInitializeEx(nullptr, COINIT_MULTITHREADED);  // RPC_E_CHANGED_MODE: an STA thread, also fine
    IMMDeviceEnumerator* en = nullptr;
    if (SUCCEEDED(CoCreateInstance(kClsidEnum, nullptr, CLSCTX_ALL, kIidEnum, (void**)&en)) && en) {
        IMMDevice* d = nullptr;
        if (SUCCEEDED(en->GetDevice(endpoint.c_str(), &d)) && d) {
            IPropertyStore* ps = nullptr;
            if (SUCCEEDED(d->OpenPropertyStore(STGM_READ, &ps)) && ps) {
                PROPVARIANT v;
                PropVariantInit(&v);
                if (SUCCEEDED(ps->GetValue(kFriendly, &v)) && v.vt == VT_LPWSTR && v.pwszVal) out = AudioDev_Utf8(v.pwszVal);
                PropVariantClear(&v);
                ps->Release();
            }
            d->Release();
        }
        en->Release();
    }
    if (SUCCEEDED(ci)) CoUninitialize();
    return out;
}

inline std::vector<AudioDev> AudioDev_List() {
    std::vector<AudioDev> list;
    UINT n = waveOutGetNumDevs();
    for (UINT i = 0; i < n; i++) {
        WAVEOUTCAPSW caps;
        if (waveOutGetDevCapsW(i, &caps, sizeof caps) != MMSYSERR_NOERROR) continue;
        AudioDev d;
        d.id = i;
        d.waveName = AudioDev_Utf8(caps.szPname);
        ULONG bytes = 0;
        HWAVEOUT h = (HWAVEOUT)(UINT_PTR)i;
        if (waveOutMessage(h, DRV_QUERYFUNCTIONINSTANCEIDSIZE, (DWORD_PTR)&bytes, 0) == MMSYSERR_NOERROR && bytes > 2 &&
            bytes < 4096) {
            std::wstring id(bytes / sizeof(wchar_t), L'\0');
            if (waveOutMessage(h, DRV_QUERYFUNCTIONINSTANCEID, (DWORD_PTR)&id[0], bytes) == MMSYSERR_NOERROR) {
                id.resize(wcslen(id.c_str()));
                d.endpoint = AudioDev_Utf8(id.c_str());
                d.name = AudioDev_EndpointName(id);
            }
        }
        // Use the endpoint's name only when it agrees with waveOut's (the same device, just not cut short).
        if (d.name.empty() || d.name.compare(0, d.waveName.size(), d.waveName) != 0) d.name = d.waveName;
        list.push_back(d);
    }
    // NICECRASH_AXNODEFAULT=1 (testing): hide Wine's sound-server entries, as when the 32-bit side can't reach it.
    if (getenv("NICECRASH_AXNODEFAULT"))
        for (size_t k = list.size(); k-- > 0;)
            if (list[k].name.find("(Out: default") != std::string::npos || list[k].name.find("(Out: pipewire") != std::string::npos ||
                list[k].name.find("(Out: pulse") != std::string::npos)
                list.erase(list.begin() + k);
    return list;
}

// Whether a saved value is a cut waveOut name that more than one device shares (and no full name equals it).
// Also true when full names couldn't be read (each name equals its cut waveOut name) and several are the same.
inline bool AudioDev_Ambiguous(const std::vector<AudioDev>& list, const std::string& want) {
    int full = 0, cut = 0;
    for (auto& d : list) {
        if (d.name == want) full++;
        if (d.waveName == want) cut++;
    }
    if (full == 1) return false;  // one device has exactly this full name
    return full > 1 || cut > 1;
}

// The list entry for a saved audio.device value, or -1 (then: the system default). Exact full name, endpoint id or
// waveOut name first; then a unique prefix match of at least 16 bytes either way round (a cut name saved by an
// older version against a full name, or a full name typed by hand against a cut waveOut name).
inline int AudioDev_Find(const std::vector<AudioDev>& list, const std::string& want) {
    if (want.empty() || want == "default") return -1;
    for (size_t i = 0; i < list.size(); i++)
        if (!list[i].endpoint.empty() && list[i].endpoint == want) return (int)i;
    // waveOut's cut name: only when it names one device. Under Batocera's Wine, "Speakers (Out: HDA Intel PCH - ALC256
    // Analog)" and three "... - HDMI n" outputs all cut to "Speakers (Out: HDA Intel PCH - ": v0.4.1 saved that and
    // then always played on the first (the analog speakers). Several matches (also when full names couldn't be read):
    // the system default, and the caller says "choose again" (AudioDev_Ambiguous).
    if (AudioDev_Ambiguous(list, want)) return -1;
    for (size_t i = 0; i < list.size(); i++)
        if (list[i].name == want) return (int)i;
    for (size_t i = 0; i < list.size(); i++)
        if (list[i].waveName == want) return (int)i;
    auto prefix = [](const std::string& a, const std::string& b) {  // one starts with the other, 16+ bytes shared
        size_t n = a.size() < b.size() ? a.size() : b.size();
        return n >= 16 && a.compare(0, n, b, 0, n) == 0;
    };
    int hit = -1;
    for (size_t i = 0; i < list.size(); i++) {
        if (prefix(list[i].name, want) || prefix(list[i].waveName, want)) {
            if (hit >= 0) return -1;  // two devices fit: don't guess
            hit = (int)i;
        }
    }
    return hit;
}

// Where "system default" (WAVE_MAPPER) plays: waveOut's preferred device number, or -1 when it can't be asked.
inline int AudioDev_PreferredId() {
    DWORD dev = (DWORD)-1, flags = 0;
    if (waveOutMessage((HWAVEOUT)(UINT_PTR)WAVE_MAPPER, DRVM_MAPPER_PREFERRED_GET, (DWORD_PTR)&dev, (DWORD_PTR)&flags) !=
        MMSYSERR_NOERROR)
        return -1;
    return dev == (DWORD)-1 ? -1 : (int)dev;
}

// The system's default output endpoint's friendly name (Core Audio), "" when it can't be read.
inline std::string AudioDev_DefaultEndpointName() {
    static const CLSID kClsidEnum = {0xBCDE0395, 0xE52F, 0x467C, {0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E}};
    static const IID kIidEnum = {0xA95664D2, 0x9614, 0x4F35, {0xA7, 0x46, 0xDE, 0x8D, 0xB6, 0x36, 0x17, 0xE6}};
    std::string out;
    HRESULT ci = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    IMMDeviceEnumerator* en = nullptr;
    if (SUCCEEDED(CoCreateInstance(kClsidEnum, nullptr, CLSCTX_ALL, kIidEnum, (void**)&en)) && en) {
        IMMDevice* d = nullptr;
        if (SUCCEEDED(en->GetDefaultAudioEndpoint(eRender, eConsole, &d)) && d) {
            LPWSTR id = nullptr;
            if (SUCCEEDED(d->GetId(&id)) && id) {
                out = AudioDev_EndpointName(id);
                CoTaskMemFree(id);
            }
            d->Release();
        }
        en->Release();
    }
    if (SUCCEEDED(ci)) CoUninitialize();
    return out;
}

// Wine's ALSA driver names outputs "Speakers (Out: <card> - <device>)". Its "Speakers (Out: default)" entry is the Linux
// sound server's default (the output the system's settings chose); when the server can't be reached from Wine, that
// entry is missing, "system default" falls to device 0 (any card, any port) and plays where nobody listens (issue 2:
// a second HDMI port; reproduced on Batocera 44 by stopping PipeWire).
inline bool AudioDev_WineAlsaNames(const std::vector<AudioDev>& list) {
    for (auto& d : list)
        if (d.name.compare(0, 15, "Speakers (Out: ") == 0) return true;
    return false;
}
inline bool AudioDev_HasServerDefault(const std::vector<AudioDev>& list) {
    for (auto& d : list)
        if (d.name == "Speakers (Out: default)" || d.name.find("(Out: default") != std::string::npos ||
            d.name.find("(Out: pipewire") != std::string::npos || d.name.find("(Out: pulse") != std::string::npos)
            return true;
    return false;
}
// The one output named after a connected screen: an HDMI/DisplayPort output of an HD-Audio card reports the screen's
// own name ("Speakers (Out: HDA Intel PCH - SAMSUNG)") where an unused port says "HDMI 1". -1 when none or several.
inline int AudioDev_ScreenOutput(const std::vector<AudioDev>& list) {
    int hit = -1;
    for (size_t i = 0; i < list.size(); i++) {
        const std::string& n = list[i].name;
        if (n.compare(0, 15, "Speakers (Out: ") != 0 || n.back() != ')') continue;
        size_t dash = n.find(" - ", 15);
        if (dash == std::string::npos) continue;
        std::string card = n.substr(15, dash - 15), port = n.substr(dash + 3, n.size() - 1 - (dash + 3));
        if (card.find("HDA") == std::string::npos && card.find("HD-Audio") == std::string::npos) continue;
        bool generic = port.empty();
        for (const char* g : {"HDMI", "DP", "Analog", "Digital", "USB", "IEC958", "SPDIF", "S/PDIF", "Headphone", "Speaker",
                              "Line", "Generic"})
            if (port.compare(0, strlen(g), g) == 0 || port.find(std::string(" ") + g) != std::string::npos) generic = true;
        if (generic) continue;
        if (hit >= 0) return -1;
        hit = (int)i;
    }
    return hit;
}

// Under Wine without a sound-server entry: the raw output that the Linux sound server's default output is on, found by
// asking the server (pactl, through Wine's Z: drive and a shell) for the default sink's ALSA card and device names
// and matching Wine's "Speakers (Out: <card> - <device>)". -1 when not under Wine, pactl isn't there, the default
// isn't an ALSA output, or no entry matches. Asked once a process (pactl takes ~50 ms). Issue 2 (2026-12-14): a
// Quiver Launcher install, where the 32-bit game saw only raw outputs and "system default" fell on a USB device.
inline bool AudioDev_LinuxDefaultNames(std::string& card, std::string& dev) {
    static int state = -1;  // -1 not asked, 0 failed, 1 found
    static std::string sCard, sDev;
    if (state < 0) {
        state = 0;
        char tmp[96];
        snprintf(tmp, sizeof tmp, "/tmp/nicecrash_pactl_%lu.txt", (unsigned long)GetCurrentProcessId());
        std::string cmd = std::string("Z:\\bin\\sh -c \"{ pactl get-default-sink 2>/dev/null || pactl info 2>/dev/null | "
                                      "sed -n 's/^Default Sink: //p'; pactl list sinks 2>/dev/null; echo __NC_DONE__; } > ") +
                          tmp + "\"";
        std::string wtmp = std::string("Z:") + tmp;
        for (auto& c : wtmp)
            if (c == '/') c = '\\';
        DeleteFileA(wtmp.c_str());
        STARTUPINFOA si = {sizeof si};
        PROCESS_INFORMATION pi;
        std::vector<char> line(cmd.begin(), cmd.end());
        line.push_back(0);
        if (GetFileAttributesA("Z:\\bin\\sh") != INVALID_FILE_ATTRIBUTES &&
            CreateProcessA(nullptr, line.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
            WaitForSingleObject(pi.hProcess, 3000);
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
            std::string text;
            for (int tries = 0; tries < 30; tries++) {  // the shell may outlive the handle Wine gives back
                if (FILE* f = fopen(wtmp.c_str(), "rb")) {
                    char b[4096];
                    size_t n;
                    text.clear();
                    while ((n = fread(b, 1, sizeof b, f)) > 0) text.append(b, n);
                    fclose(f);
                }
                // The last line is written last: before it the list may be cut off before the default sink's entry.
                if (text.find("__NC_DONE__") != std::string::npos) break;
                Sleep(50);
            }
            DeleteFileA(wtmp.c_str());
            size_t eol = text.find('\n');
            std::string def = text.substr(0, eol);
            while (!def.empty() && (def.back() == '\r' || def.back() == ' ')) def.pop_back();
            size_t at = def.empty() ? std::string::npos : text.find("Name: " + def + "\n");
            if (at != std::string::npos) {
                size_t end = text.find("Sink #", at);
                std::string block = text.substr(at, end == std::string::npos ? std::string::npos : end - at);
                auto prop = [&](const char* key) {
                    std::string k = std::string(key) + " = \"";
                    size_t p = block.find(k);
                    if (p == std::string::npos) return std::string();
                    p += k.size();
                    size_t q = block.find('"', p);
                    return q == std::string::npos ? std::string() : block.substr(p, q - p);
                };
                sCard = prop("alsa.card_name");
                sDev = prop("alsa.name");
                if (!sCard.empty() && !sDev.empty()) state = 1;
            }
        }
    }
    card = sCard;
    dev = sDev;
    return state == 1;
}
inline int AudioDev_LinuxDefault(const std::vector<AudioDev>& list) {
    std::string card, dev;
    if (!AudioDev_WineAlsaNames(list) || !AudioDev_LinuxDefaultNames(card, dev)) return -1;
    const std::string want = "Speakers (Out: " + card + " - " + dev + ")";
    for (size_t i = 0; i < list.size(); i++)
        if (list[i].name == want) return (int)i;
    return -1;
}

inline bool AudioDev_UnderWine() {
    return GetProcAddress(GetModuleHandleA("ntdll.dll"), "wine_get_version") != nullptr;
}
// Wine without a reachable sound server: "system default" would be device 0, wherever that is.
inline bool AudioDev_ServerMissing(const std::vector<AudioDev>& list, bool wine) {
    return wine && AudioDev_WineAlsaNames(list) && !AudioDev_HasServerDefault(list);
}
// Under Wine without a sound-server entry: where "system default" should play instead of device 0. The Linux default
// output when pactl can say, else the one output named after a connected screen; -1 when neither is known.
inline int AudioDev_WineSystemOutput(const std::vector<AudioDev>& list) {
    int i = AudioDev_LinuxDefault(list);
    return i >= 0 ? i : AudioDev_ScreenOutput(list);
}
// Where the game will play for a saved audio.device: an index into list, or -1 for the system default (WAVE_MAPPER).
// The same choice sdk/ax.cpp makes (a found device, else the screen's own output when the server is missing).
inline int AudioDev_GameChoice(const std::vector<AudioDev>& list, const std::string& want, bool wine) {
    int f = AudioDev_Find(list, want);
    if (f < 0 && (want.empty() || want == "default") && AudioDev_ServerMissing(list, wine)) f = AudioDev_WineSystemOutput(list);
    return f;
}

// A short two-note chime on one output (the launcher's Test sound). Opens the device here, so the caller learns at
// once whether it opened; plays and closes on its own thread. volume 0..1.
struct AudioDevTone {
    HWAVEOUT h;
    WAVEHDR hdr;
    std::vector<short> pcm;
};
inline DWORD WINAPI AudioDev_ToneThread(LPVOID p) {
    AudioDevTone* t = (AudioDevTone*)p;
    // A driver that stalls (a Bluetooth headset going away) may never finish it: stopped after 5 s.
    for (DWORD t0 = GetTickCount(); !(t->hdr.dwFlags & WHDR_DONE) && GetTickCount() - t0 < 5000;) Sleep(20);
    if (!(t->hdr.dwFlags & WHDR_DONE)) waveOutReset(t->h);
    waveOutUnprepareHeader(t->h, &t->hdr, sizeof t->hdr);
    waveOutClose(t->h);
    delete t;
    return 0;
}
inline bool AudioDev_PlayTone(UINT dev, float volume) {
    const int rate = 48000, n = rate * 7 / 10;
    AudioDevTone* t = new AudioDevTone();
    t->pcm.resize((size_t)n * 2);
    for (int i = 0; i < n; i++) {
        double tm = (double)i / rate, f = i < n / 2 ? 659.25 : 880.0;  // E5 then A5
        int k = i < n / 2 ? i : i - n / 2, len = n / 2;
        double env = std::min(1.0, std::min(k, len - k) / (rate * 0.015));
        short v = (short)(10000.0 * volume * env * std::sin(2 * 3.14159265358979 * f * tm));
        t->pcm[2 * i] = t->pcm[2 * i + 1] = v;
    }
    WAVEFORMATEX wf = {WAVE_FORMAT_PCM, 2, (DWORD)rate, (DWORD)rate * 4, 4, 16, 0};
    if (waveOutOpen(&t->h, dev, &wf, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR) {
        delete t;
        return false;
    }
    t->hdr.lpData = (LPSTR)t->pcm.data();
    t->hdr.dwBufferLength = (DWORD)(t->pcm.size() * sizeof(short));
    if (waveOutPrepareHeader(t->h, &t->hdr, sizeof t->hdr) != MMSYSERR_NOERROR) {
        waveOutClose(t->h);
        delete t;
        return false;
    }
    HANDLE th = nullptr;
    if (waveOutWrite(t->h, &t->hdr, sizeof t->hdr) != MMSYSERR_NOERROR ||
        !(th = CreateThread(nullptr, 0, AudioDev_ToneThread, t, 0, nullptr))) {
        waveOutReset(t->h);
        waveOutUnprepareHeader(t->h, &t->hdr, sizeof t->hdr);
        waveOutClose(t->h);
        delete t;
        return false;
    }
    CloseHandle(th);
    return true;
}
