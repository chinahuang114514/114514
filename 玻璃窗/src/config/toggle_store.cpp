#include "smartp/config.h"
#include "smartp/platform.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstring>
#include <string>
#include <vector>

namespace smartp {

namespace {

constexpr size_t kMaxIniBytes = 1u * 1024u * 1024u;

void SetError(std::string* outError, const std::string& msg) {
    if (outError != nullptr) {
        *outError = msg;
    }
}

std::string Win32ErrorSuffix(DWORD err) {
    return " (Win32 error " + std::to_string(err) + ")";
}

std::string Trim(const std::string& s) {
    size_t b = 0;
    size_t e = s.size();
    while (b < e && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) {
        ++b;
    }
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n')) {
        --e;
    }
    return s.substr(b, e - b);
}

std::string ToLowerAscii(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return s;
}

bool ParseBool(const std::string& raw, bool& out) {
    const std::string v = ToLowerAscii(Trim(raw));
    if (v == "1" || v == "true" || v == "on" || v == "yes") {
        out = true;
        return true;
    }
    if (v == "0" || v == "false" || v == "off" || v == "no") {
        out = false;
        return true;
    }
    return false;
}

void EnsureParentDir(const std::wstring& path) {
    const size_t sep = path.find_last_of(L"\\/");
    if (sep == std::wstring::npos || sep == 0) {
        return;
    }
    const std::wstring dir = path.substr(0, sep);
    for (size_t i = 1; i < dir.size(); ++i) {
        if (dir[i] == L'\\' || dir[i] == L'/') {
            if (i == 2 && dir[1] == L':') {
                continue;
            }
            CreateDirectoryW(dir.substr(0, i).c_str(), nullptr);
        }
    }
    CreateDirectoryW(dir.c_str(), nullptr);
}

bool WriteAllBytes(HANDLE h, const std::string& data) {
    size_t offset = 0;
    while (offset < data.size()) {
        const size_t remaining = data.size() - offset;
        const DWORD chunk = static_cast<DWORD>(remaining > 0x10000000u ? 0x10000000u : remaining);
        DWORD written = 0;
        if (!WriteFile(h, data.data() + offset, chunk, &written, nullptr) || written == 0) {
            return false;
        }
        offset += written;
    }
    return true;
}

struct PriorityKey {
    const char* key;
    bool ToggleState::* field;
};

constexpr PriorityKey kPriorityKeys[] = {
    {"protect_counts_first", &ToggleState::protectCountsFirst},
    {"index_yi_guard_first", &ToggleState::indexYiGuardFirst},
    {"index_don_guard_first", &ToggleState::indexDonGuardFirst},
    {"ding_ego_finisher", &ToggleState::dingEgoFinisher},
    {"ding_ego_refill", &ToggleState::dingEgoRefill},
    {"auto_press_p", &ToggleState::autoPressP},
};

}  // namespace

std::wstring ToggleStore::DefaultPath() {
    return GetLocalAppDataSmartPDir() + L"\\toggles.ini";
}

bool ToggleStore::Save(const ToggleState& state,
                       const RuleMeta* metas,
                       size_t metaCount,
                       const std::wstring& path,
                       std::string* outError) {
    if (path.empty()) {
        SetError(outError, "Empty INI path");
        return false;
    }
    if (metaCount > 0 && metas == nullptr) {
        SetError(outError, "Null RuleMeta table with non-zero count");
        return false;
    }

    size_t n = metaCount;
    if (n > kMaxRules) {
        n = kMaxRules;
    }
    if (state.ruleCount < n) {
        n = state.ruleCount;
    }

    std::string text;
    text.reserve(256 + n * 48);
    text += "; SmartP v2 toggle state (auto-generated, UTF-8)\r\n";
    text += "[general]\r\n";
    text += "master=";
    text += state.masterEnabled ? "1" : "0";
    text += "\r\n\r\n[priorities]\r\n";
    for (const auto& priority : kPriorityKeys) {
        text += priority.key;
        text += state.*priority.field ? "=1\r\n" : "=0\r\n";
    }
    text += "\r\n[rules]\r\n";
    for (size_t i = 0; i < n; ++i) {
        const char* id = metas[i].id;
        if (id == nullptr || id[0] == '\0') {
            continue;
        }
        text += id;
        text += '=';
        text += state.enabled[i] ? "1" : "0";
        text += "\r\n";
    }

    EnsureParentDir(path);
    const std::wstring tmpPath = path + L".tmp";

    HANDLE h = CreateFileW(tmpPath.c_str(),
                           GENERIC_WRITE,
                           0,
                           nullptr,
                           CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL,
                           nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        { const DWORD err = GetLastError(); SetError(outError, "Failed to create temp INI file '" + WideToUtf8(tmpPath) + "'" + Win32ErrorSuffix(err)); }
        return false;
    }

    const bool wrote = WriteAllBytes(h, text);
    const bool flushed = wrote && FlushFileBuffers(h) != FALSE;
    const DWORD writeErr = GetLastError();
    CloseHandle(h);

    if (!wrote || !flushed) {
        DeleteFileW(tmpPath.c_str());
        SetError(outError, "Failed to write temp INI file" + Win32ErrorSuffix(writeErr));
        return false;
    }

    if (!MoveFileExW(tmpPath.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        const DWORD err = GetLastError();
        DeleteFileW(tmpPath.c_str());
        SetError(outError, "MoveFileExW failed to replace INI" + Win32ErrorSuffix(err));
        return false;
    }

    return true;
}

bool ToggleStore::Load(ToggleState& inOutState,
                       const RuleMeta* metas,
                       size_t metaCount,
                       const std::wstring& path,
                       bool* outFileFound,
                       std::string* outError) {
    if (outFileFound != nullptr) {
        *outFileFound = false;
    }
    if (path.empty()) {
        SetError(outError, "Empty INI path");
        return false;
    }
    if (metaCount > 0 && metas == nullptr) {
        SetError(outError, "Null RuleMeta table with non-zero count");
        return false;
    }

    HANDLE h = CreateFileW(path.c_str(),
                           GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr,
                           OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL,
                           nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        const DWORD err = GetLastError();
        if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) {
            return true;  // Keep caller defaults.
        }
        SetError(outError, "Failed to open INI file" + Win32ErrorSuffix(err));
        return false;
    }

    LARGE_INTEGER size{};
    if (!GetFileSizeEx(h, &size) || size.QuadPart < 0 || static_cast<uint64_t>(size.QuadPart) > kMaxIniBytes) {
        CloseHandle(h);
        SetError(outError, "INI file is unreadable or too large");
        return false;
    }

    std::string data(static_cast<size_t>(size.QuadPart), '\0');
    size_t offset = 0;
    while (offset < data.size()) {
        DWORD got = 0;
        if (!ReadFile(h, data.data() + offset, static_cast<DWORD>(data.size() - offset), &got, nullptr)) {
            const DWORD err = GetLastError();
            CloseHandle(h);
            SetError(outError, "Failed to read INI file" + Win32ErrorSuffix(err));
            return false;
        }
        if (got == 0) {
            break;
        }
        offset += got;
    }
    CloseHandle(h);
    data.resize(offset);

    if (outFileFound != nullptr) {
        *outFileFound = true;
    }

    // Strip UTF-8 BOM.
    if (data.size() >= 3 && static_cast<unsigned char>(data[0]) == 0xEF &&
        static_cast<unsigned char>(data[1]) == 0xBB && static_cast<unsigned char>(data[2]) == 0xBF) {
        data.erase(0, 3);
    }

    size_t n = metaCount;
    if (n > kMaxRules) {
        n = kMaxRules;
    }

    // Parse into a working copy so a malformed file never leaves partial state.
    ToggleState work = inOutState;
    std::string section;
    size_t pos = 0;
    while (pos <= data.size()) {
        size_t eol = data.find('\n', pos);
        if (eol == std::string::npos) {
            eol = data.size();
        }
        const std::string line = Trim(data.substr(pos, eol - pos));
        pos = eol + 1;

        if (line.empty() || line[0] == ';' || line[0] == '#') {
            if (eol >= data.size()) {
                break;
            }
            continue;
        }
        if (line.front() == '[' && line.back() == ']') {
            section = ToLowerAscii(Trim(line.substr(1, line.size() - 2)));
        } else {
            const size_t eq = line.find('=');
            if (eq != std::string::npos) {
                const std::string key = Trim(line.substr(0, eq));
                bool value = false;
                if (ParseBool(line.substr(eq + 1), value)) {
                    if (section == "general") {
                        if (ToLowerAscii(key) == "master") {
                            work.masterEnabled = value;
                        }
                    } else if (section == "priorities") {
                        const std::string normalized = ToLowerAscii(key);
                        for (const auto& priority : kPriorityKeys) {
                            if (normalized == priority.key) {
                                work.*priority.field = value;
                                break;
                            }
                        }
                    } else if (section == "rules") {
                        for (size_t i = 0; i < n; ++i) {
                            if (metas[i].id != nullptr && key == metas[i].id) {
                                work.enabled[i] = value;
                                break;
                            }
                        }
                        // Unknown keys ignored for forward compatibility.
                    }
                }
            }
        }
        if (eol >= data.size()) {
            break;
        }
    }

    inOutState = work;
    return true;
}

}  // namespace smartp
