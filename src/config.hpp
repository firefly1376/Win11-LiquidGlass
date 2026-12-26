#pragma once

#include <windows.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

namespace lgp {

struct GlassConfig {
    bool enabled = true;
    int maxFps = 240;
    float blurRadiusDip = 2.0f;
    float bezelWidthDip = 30.0f;
    float refractionStrengthDip = 27.0f;
    float dispersion = 0.032f;
    float saturation = 1.32f;
    float baseTintAlpha = 0.18f;
    float maxTintAlpha = 0.38f;
    float specularStrength = 0.78f;
    float shadowAlpha = 0.30f;
    float shadowRadiusDip = 16.0f;
    bool excludePanelFromCapture = true;
    bool logDiagnostics = true;

    static std::wstring BaseDir() {
        wchar_t buf[MAX_PATH]{};
        DWORD len = GetModuleFileNameW(nullptr, buf, ARRAYSIZE(buf));
        if (len == 0 || len >= ARRAYSIZE(buf)) {
            return L".";
        }
        std::filesystem::path exePath(buf);
        std::filesystem::path exeDir = exePath.parent_path();
        std::error_code ec;
        if (std::filesystem::exists(exeDir / L"config.json", ec)) {
            return exeDir.wstring();
        }
        std::filesystem::path parentDir = exeDir.parent_path();
        if (!parentDir.empty()) {
            std::wstring leaf = exeDir.filename().wstring();
            bool isBin = (_wcsicmp(leaf.c_str(), L"bin") == 0);
            if (isBin || std::filesystem::exists(parentDir / L"config.json", ec)) {
                return parentDir.wstring();
            }
        }
        return exeDir.wstring();
    }

    static std::wstring DefaultConfigPath() {
        return BaseDir() + L"\\config.json";
    }

    static std::wstring DefaultLogPath() {
        std::wstring logDir = BaseDir() + L"\\logs";
        CreateDirectoryW(logDir.c_str(), nullptr);
        return logDir + L"\\renderer.log";
    }

    static void Trim(std::string& s) {
        size_t a = 0;
        while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
        size_t b = s.size();
        while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
        s = s.substr(a, b - a);
    }

    static bool ParseJsonValue(const std::string& json, const char* key, std::string& outVal) {
        std::string needle = std::string("\"") + key + "\"";
        size_t pos = json.find(needle);
        if (pos == std::string::npos) return false;
        pos = json.find(':', pos + needle.size());
        if (pos == std::string::npos) return false;
        ++pos;
        while (pos < json.size() && std::isspace(static_cast<unsigned char>(json[pos]))) ++pos;
        size_t end = pos;
        while (end < json.size() && json[end] != ',' && json[end] != '}' && json[end] != '\r' && json[end] != '\n') {
            ++end;
        }
        outVal = json.substr(pos, end - pos);
        Trim(outVal);
        return !outVal.empty();
    }

    static bool ParseBool(const std::string& json, const char* key, bool& target) {
        std::string v;
        if (!ParseJsonValue(json, key, v)) return false;
        if (v == "true" || v == "1") { target = true; return true; }
        if (v == "false" || v == "0") { target = false; return true; }
        return false;
    }

    static bool ParseFloat(const std::string& json, const char* key, float& target, float lo, float hi) {
        std::string v;
        if (!ParseJsonValue(json, key, v)) return false;
        try {
            target = (std::clamp)(std::stof(v), lo, hi);
            return true;
        } catch (...) {
            return false;
        }
    }

    static bool ParseInt(const std::string& json, const char* key, int& target, int lo, int hi) {
        std::string v;
        if (!ParseJsonValue(json, key, v)) return false;
        try {
            target = (std::clamp)(std::stoi(v), lo, hi);
            return true;
        } catch (...) {
            return false;
        }
    }

    bool Save(const std::wstring& path = DefaultConfigPath()) const {
        std::ofstream f(std::filesystem::path(path), std::ios::binary | std::ios::trunc);
        if (!f.is_open()) return false;
        f << "{\n"
          << "  \"enabled\": " << (enabled ? "true" : "false") << ",\n"
          << "  \"maxFps\": " << maxFps << ",\n"
          << "  \"blurRadiusDip\": " << blurRadiusDip << ",\n"
          << "  \"bezelWidthDip\": " << bezelWidthDip << ",\n"
          << "  \"refractionStrengthDip\": " << refractionStrengthDip << ",\n"
          << "  \"dispersion\": " << dispersion << ",\n"
          << "  \"saturation\": " << saturation << ",\n"
          << "  \"baseTintAlpha\": " << baseTintAlpha << ",\n"
          << "  \"maxTintAlpha\": " << maxTintAlpha << ",\n"
          << "  \"specularStrength\": " << specularStrength << ",\n"
          << "  \"shadowAlpha\": " << shadowAlpha << ",\n"
          << "  \"shadowRadiusDip\": " << shadowRadiusDip << ",\n"
          << "  \"excludePanelFromCapture\": " << (excludePanelFromCapture ? "true" : "false") << ",\n"
          << "  \"logDiagnostics\": " << (logDiagnostics ? "true" : "false") << "\n"
          << "}\n";
        return f.good();
    }

    bool LoadOrCreate(const std::wstring& path = DefaultConfigPath()) {
        std::ifstream f(std::filesystem::path(path), std::ios::binary);
        if (!f.is_open()) {
            Save(path);
            return true;
        }
        std::ostringstream ss;
        ss << f.rdbuf();
        std::string json = ss.str();

        ParseBool(json, "enabled", enabled);
        ParseInt(json, "maxFps", maxFps, 15, 240);
        ParseFloat(json, "blurRadiusDip", blurRadiusDip, 0.0f, 32.0f);
        ParseFloat(json, "bezelWidthDip", bezelWidthDip, 4.0f, 120.0f);
        ParseFloat(json, "refractionStrengthDip", refractionStrengthDip, -80.0f, 80.0f);
        ParseFloat(json, "dispersion", dispersion, 0.0f, 0.6f);
        ParseFloat(json, "saturation", saturation, 0.0f, 2.5f);
        ParseFloat(json, "baseTintAlpha", baseTintAlpha, 0.0f, 0.9f);
        ParseFloat(json, "maxTintAlpha", maxTintAlpha, 0.0f, 0.95f);
        ParseFloat(json, "specularStrength", specularStrength, 0.0f, 2.0f);
        ParseFloat(json, "shadowAlpha", shadowAlpha, 0.0f, 0.8f);
        ParseFloat(json, "shadowRadiusDip", shadowRadiusDip, 0.0f, 60.0f);
        ParseBool(json, "excludePanelFromCapture", excludePanelFromCapture);
        ParseBool(json, "logDiagnostics", logDiagnostics);
        if (maxTintAlpha < baseTintAlpha) maxTintAlpha = baseTintAlpha;
        return true;
    }

    static FILETIME GetFileMtime(const std::wstring& path) {
        FILETIME ft{};
        WIN32_FILE_ATTRIBUTE_DATA data{};
        if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data)) {
            ft = data.ftLastWriteTime;
        }
        return ft;
    }

    bool ReloadIfChanged(const std::wstring& path, FILETIME& lastMtime) {
        FILETIME cur = GetFileMtime(path);
        if (cur.dwLowDateTime == lastMtime.dwLowDateTime &&
            cur.dwHighDateTime == lastMtime.dwHighDateTime) {
            return false;
        }
        lastMtime = cur;
        LoadOrCreate(path);
        return true;
    }
};

} // namespace lgp
