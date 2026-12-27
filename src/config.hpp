#pragma once

#include <windows.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

namespace lgp {

struct GlassConfig {
    bool enabled = true;
    int maxFps = 240;
    float blurRadiusDip = 0.0f;
    float bezelWidthDip = 30.0f;
    float refractionStrengthDip = 27.0f;
    float dispersion = 0.032f;
    float saturation = 1.00f;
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

    static std::string StripJsonComments(const std::string& raw) {
        std::string out;
        out.reserve(raw.size());
        size_t i = 0;
        if (raw.size() >= 3 &&
            static_cast<unsigned char>(raw[0]) == 0xEF &&
            static_cast<unsigned char>(raw[1]) == 0xBB &&
            static_cast<unsigned char>(raw[2]) == 0xBF) {
            i = 3;
        }
        bool inString = false;
        while (i < raw.size()) {
            char c = raw[i];
            if (inString) {
                out.push_back(c);
                if (c == '\\' && i + 1 < raw.size()) {
                    out.push_back(raw[i + 1]);
                    i += 2;
                    continue;
                }
                if (c == '"') {
                    inString = false;
                }
                ++i;
                continue;
            }
            if (c == '"') {
                inString = true;
                out.push_back(c);
                ++i;
                continue;
            }
            if (c == '/' && i + 1 < raw.size() && raw[i + 1] == '/') {
                i += 2;
                while (i < raw.size() && raw[i] != '\n') ++i;
                continue;
            }
            if (c == '/' && i + 1 < raw.size() && raw[i + 1] == '*') {
                i += 2;
                while (i + 1 < raw.size() && !(raw[i] == '*' && raw[i + 1] == '/')) ++i;
                i = (i + 1 < raw.size()) ? (i + 2) : raw.size();
                continue;
            }
            out.push_back(c);
            ++i;
        }
        return out;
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
        auto fmt = [](const char* spec, auto v) -> std::string {
            char buf[64]{};
            std::snprintf(buf, sizeof(buf), spec, v);
            return std::string(buf);
        };
        auto writeLine = [&](const char* key, const std::string& val, bool comma, const char* comment) {
            std::string prefix = std::string("  \"") + key + "\": " + val + (comma ? "," : "");
            f << prefix;
            size_t pad = (prefix.size() < 38) ? (38 - prefix.size()) : 2;
            f << std::string(pad, ' ') << "// " << comment << "\n";
        };
        f << "{\n";
        writeLine("enabled", enabled ? "true" : "false", true,
                  "全局开关 (true/false) | Master switch (true/false)");
        writeLine("maxFps", std::to_string(maxFps), true,
                  "弹窗刷新率上限 (15-240) | Max popup refresh rate in FPS (15-240)");
        writeLine("blurRadiusDip", fmt("%.1f", blurRadiusDip), true,
                  "玻璃内部模糊半径，0=完全清透 (0-32 DIP) | Interior blur radius, 0=crystal clear (0-32 DIP)");
        writeLine("bezelWidthDip", fmt("%.1f", bezelWidthDip), true,
                  "边缘折射倒角宽度 (4-120 DIP) | Edge refraction bezel width (4-120 DIP)");
        writeLine("refractionStrengthDip", fmt("%.1f", refractionStrengthDip), true,
                  "边缘光学折射强度 (-80-80 DIP) | Optical refraction strength (-80-80 DIP)");
        writeLine("dispersion", fmt("%.3f", dispersion), true,
                  "边缘 RGB 色散强度 (0-0.6) | Edge RGB chromatic dispersion (0-0.6)");
        writeLine("saturation", fmt("%.2f", saturation), true,
                  "玻璃内背景饱和度，1.0=原色 (0-2.5) | Interior background saturation, 1.0=neutral (0-2.5)");
        writeLine("baseTintAlpha", fmt("%.2f", baseTintAlpha), true,
                  "亮背景玻璃底色透明度下限 (0-0.9) | Min glass tint opacity on bright backdrops (0-0.9)");
        writeLine("maxTintAlpha", fmt("%.2f", maxTintAlpha), true,
                  "暗背景玻璃底色透明度上限 (0-0.95, >=baseTintAlpha) | Max glass tint opacity on dark backdrops (0-0.95)");
        writeLine("specularStrength", fmt("%.2f", specularStrength), true,
                  "边缘镜面高光强度 (0-2.0) | Edge Fresnel specular highlight intensity (0-2.0)");
        writeLine("shadowAlpha", fmt("%.2f", shadowAlpha), true,
                  "外投影浓度 (0-0.8) | Drop shadow opacity (0-0.8)");
        writeLine("shadowRadiusDip", fmt("%.1f", shadowRadiusDip), true,
                  "外投影扩散半径 (0-60 DIP) | Drop shadow blur radius (0-60 DIP)");
        writeLine("excludePanelFromCapture", excludePanelFromCapture ? "true" : "false", true,
                  "捕获时排除面板自身，防文字重影 (true/false) | Exclude shell panels from WGC capture (true/false)");
        writeLine("logDiagnostics", logDiagnostics ? "true" : "false", false,
                  "是否写入 logs/renderer.log 诊断日志 (true/false) | Write diagnostics to logs/renderer.log (true/false)");
        f << "}\n";
        return f.good();
    }

    bool LoadFromString(const std::string& raw) {
        *this = GlassConfig{};
        std::string json = StripJsonComments(raw);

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

    bool LoadOrCreate(const std::wstring& path = DefaultConfigPath()) {
        std::ifstream f(std::filesystem::path(path), std::ios::binary);
        if (!f.is_open()) {
            Save(path);
            return true;
        }
        std::ostringstream ss;
        ss << f.rdbuf();
        return LoadFromString(ss.str());
    }

    static bool SelfTestCommentParser() {
        GlassConfig defs;
        if (defs.blurRadiusDip != 0.0f || defs.saturation != 1.00f) return false;
        const std::string sample =
            "\xEF\xBB\xBF"
            "/* block comment /* inner */\n"
            "{\n"
            "  \"enabled\": false, // 开关 | toggle\n"
            "  \"maxFps\": 120, // 帧率 | fps\n"
            "  \"blurRadiusDip\": 3.5, // 模糊 | blur\n"
            "  \"bezelWidthDip\": 22.0, // 倒角 | bezel\n"
            "  \"refractionStrengthDip\": -12.5, // 折射 | refraction\n"
            "  \"dispersion\": 0.125, // 色散 | dispersion\n"
            "  \"saturation\": 1.45, // 饱和度 | saturation\n"
            "  \"baseTintAlpha\": 0.25, // 底色下限 | base tint\n"
            "  \"maxTintAlpha\": 0.55, // 底色上限 | max tint\n"
            "  \"specularStrength\": 1.15, // 高光 | specular\n"
            "  \"shadowAlpha\": 0.42, // 阴影 | shadow\n"
            "  \"shadowRadiusDip\": 24.0, // 阴影半径 | shadow radius\n"
            "  \"excludePanelFromCapture\": false, // 排除捕获 | exclude\n"
            "  \"logDiagnostics\": false // 最后一行无逗号 | last key without comma\n"
            "}\n";
        GlassConfig parsed;
        parsed.LoadFromString(sample);
        auto nearEq = [](float a, float b) { return std::fabs(a - b) < 1e-3f; };
        return !parsed.enabled &&
               parsed.maxFps == 120 &&
               nearEq(parsed.blurRadiusDip, 3.5f) &&
               nearEq(parsed.bezelWidthDip, 22.0f) &&
               nearEq(parsed.refractionStrengthDip, -12.5f) &&
               nearEq(parsed.dispersion, 0.125f) &&
               nearEq(parsed.saturation, 1.45f) &&
               nearEq(parsed.baseTintAlpha, 0.25f) &&
               nearEq(parsed.maxTintAlpha, 0.55f) &&
               nearEq(parsed.specularStrength, 1.15f) &&
               nearEq(parsed.shadowAlpha, 0.42f) &&
               nearEq(parsed.shadowRadiusDip, 24.0f) &&
               !parsed.excludePanelFromCapture &&
               !parsed.logDiagnostics;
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
