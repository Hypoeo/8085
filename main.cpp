#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <map>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <direct.h>
#include <windows.h>
#ifdef __MINGW32__
#pragma comment(lib, "gdi32")
#endif
#define MKDIR(p) _mkdir(p)
#define PATH_SEP '\\'
#elif defined(__APPLE__)
#include <ApplicationServices/ApplicationServices.h>
#include <CoreText/CoreText.h>
#define MKDIR(p) mkdir(p, 0755)
#define PATH_SEP '/'
#else
#define MKDIR(p) mkdir(p, 0755)
#define PATH_SEP '/'
#endif

// ============================================================================
// CROSS-PLATFORM HIGH-DPI SMOOTH FONT RENDERER (Windows GDI / macOS CoreText)
// ============================================================================
struct TextCacheEntry {
    SDL_Texture* tex = nullptr;
    int w = 0;
    int h = 0;
    uint64_t last_used = 0;
};

class SmoothFontRenderer {
public:
    SDL_Renderer* ren = nullptr;
    float dpi_scale = 2.0f;
    float zoom = 1.0f;
    std::map<std::string, TextCacheEntry> cache;
    uint64_t frame_counter = 0;

#ifdef _WIN32
    HDC mem_dc = nullptr;
    HFONT hfont_ui = nullptr;
    HFONT hfont_mono = nullptr;
#elif defined(__APPLE__)
    CTFontRef ct_font_ui = nullptr;
    CTFontRef ct_font_mono = nullptr;
#endif

    void rebuildFonts(float effective_scale) {
#ifdef _WIN32
        if (hfont_ui) { DeleteObject(hfont_ui); hfont_ui = nullptr; }
        if (hfont_mono) { DeleteObject(hfont_mono); hfont_mono = nullptr; }
        int h_ui = -(int)std::max(9.0f, std::round(14.0f * effective_scale));
        int h_mono = -(int)std::max(9.0f, std::round(13.5f * effective_scale));
        hfont_ui = CreateFontA(h_ui, 0, 0, 0, FW_MEDIUM, FALSE, FALSE, FALSE,
                               DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                               CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, "Segoe UI");
        hfont_mono = CreateFontA(h_mono, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                 DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                                 CLEARTYPE_QUALITY, FIXED_PITCH | FF_MODERN, "Consolas");
#elif defined(__APPLE__)
        if (ct_font_ui) { CFRelease(ct_font_ui); ct_font_ui = nullptr; }
        if (ct_font_mono) { CFRelease(ct_font_mono); ct_font_mono = nullptr; }
        CGFloat pt_ui = std::max(9.0f, 14.0f * effective_scale);
        CGFloat pt_mono = std::max(9.0f, 13.5f * effective_scale);
        ct_font_ui = CTFontCreateWithName(CFSTR(".AppleSystemUIFont"), pt_ui, nullptr);
        if (!ct_font_ui) {
            ct_font_ui = CTFontCreateWithName(CFSTR("Helvetica Neue"), pt_ui, nullptr);
        }
        if (!ct_font_ui) {
            ct_font_ui = CTFontCreateUIFontForLanguage(kCTFontUIFontSystem, pt_ui, nullptr);
        }
        ct_font_mono = CTFontCreateWithName(CFSTR("Menlo"), pt_mono, nullptr);
        if (!ct_font_mono) {
            ct_font_mono = CTFontCreateUIFontForLanguage(kCTFontUIFontUserFixedPitch, pt_mono, nullptr);
        }
#endif
    }

    void init(SDL_Renderer* r, SDL_Window* win) {
        ren = r;
        float ds = SDL_GetWindowDisplayScale(win);
        dpi_scale = (ds >= 1.25f) ? ds : 2.0f;
#ifdef _WIN32
        HDC screen_dc = GetDC(nullptr);
        mem_dc = CreateCompatibleDC(screen_dc);
        ReleaseDC(nullptr, screen_dc);
#endif
        rebuildFonts(dpi_scale * zoom);
    }

    void setZoom(float new_zoom) {
        new_zoom = std::clamp(new_zoom, 0.6f, 2.2f);
        if (std::fabs(new_zoom - zoom) < 0.001f) return;
        zoom = new_zoom;
        for (auto& kv : cache) {
            if (kv.second.tex) SDL_DestroyTexture(kv.second.tex);
        }
        cache.clear();
        rebuildFonts(dpi_scale * zoom);
    }

    void shutdown() {
        for (auto& kv : cache) {
            if (kv.second.tex) SDL_DestroyTexture(kv.second.tex);
        }
        cache.clear();
#ifdef _WIN32
        if (hfont_ui) DeleteObject(hfont_ui);
        if (hfont_mono) DeleteObject(hfont_mono);
        if (mem_dc) DeleteDC(mem_dc);
#elif defined(__APPLE__)
        if (ct_font_ui) { CFRelease(ct_font_ui); ct_font_ui = nullptr; }
        if (ct_font_mono) { CFRelease(ct_font_mono); ct_font_mono = nullptr; }
#endif
    }

    void beginFrame() {
        frame_counter++;
        if (cache.size() > 1200) {
            for (auto it = cache.begin(); it != cache.end();) {
                if (frame_counter - it->second.last_used > 90) {
                    if (it->second.tex) SDL_DestroyTexture(it->second.tex);
                    it = cache.erase(it);
                } else {
                    ++it;
                }
            }
        }
    }

    TextCacheEntry* getOrCreate(const std::string& txt, bool mono) {
        if (txt.empty()) return nullptr;
        std::string key = (mono ? "M:" : "U:") + txt;
        auto it = cache.find(key);
        if (it != cache.end()) {
            it->second.last_used = frame_counter;
            return &it->second;
        }

#ifdef _WIN32
        SelectObject(mem_dc, mono ? hfont_mono : hfont_ui);
        SIZE sz{};
        GetTextExtentPoint32A(mem_dc, txt.c_str(), (int)txt.size(), &sz);
        int w = std::max(1, (int)sz.cx + 4);
        int h = std::max(1, (int)sz.cy + 4);

        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = w;
        bmi.bmiHeader.biHeight = -h;
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;

        void* bits = nullptr;
        HBITMAP dib = CreateDIBSection(mem_dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!dib || !bits) return nullptr;

        HGDIOBJ old_bmp = SelectObject(mem_dc, dib);
        std::memset(bits, 0, (size_t)w * (size_t)h * 4);
        SetBkMode(mem_dc, TRANSPARENT);
        SetTextColor(mem_dc, RGB(255, 255, 255));
        TextOutA(mem_dc, 2, 2, txt.c_str(), (int)txt.size());
        GdiFlush();

        uint32_t* px = (uint32_t*)bits;
        for (int i = 0; i < w * h; i++) {
            uint32_t p = px[i];
            uint8_t r = (p >> 16) & 0xFF;
            uint8_t g = (p >> 8) & 0xFF;
            uint8_t b = p & 0xFF;
            uint8_t a = (uint8_t)((r * 77 + g * 150 + b * 29) >> 8);
            px[i] = (uint32_t(a) << 24) | 0x00FFFFFFu;
        }

        SDL_Texture* tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, w, h);
        if (tex) {
            SDL_UpdateTexture(tex, nullptr, bits, w * 4);
            SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
            SDL_SetTextureScaleMode(tex, SDL_SCALEMODE_LINEAR);
        }

        SelectObject(mem_dc, old_bmp);
        DeleteObject(dib);

        TextCacheEntry entry{tex, w, h, frame_counter};
        auto ins = cache.emplace(key, entry);
        return &ins.first->second;
#elif defined(__APPLE__)
        CTFontRef font = mono ? ct_font_mono : ct_font_ui;
        if (!font) return nullptr;

        CFStringRef cf_str = CFStringCreateWithBytes(kCFAllocatorDefault,
                                                    reinterpret_cast<const UInt8*>(txt.data()),
                                                    (CFIndex)txt.size(),
                                                    kCFStringEncodingUTF8,
                                                    false);
        if (!cf_str) return nullptr;

        CFStringRef keys[2] = { kCTFontAttributeName, kCTForegroundColorFromContextAttributeName };
        CFTypeRef vals[2] = { font, kCFBooleanTrue };
        CFDictionaryRef attrs = CFDictionaryCreate(kCFAllocatorDefault,
                                                   (const void**)keys,
                                                   (const void**)vals,
                                                   2,
                                                   &kCFTypeDictionaryKeyCallBacks,
                                                   &kCFTypeDictionaryValueCallBacks);
        CFAttributedStringRef attr_str = CFAttributedStringCreate(kCFAllocatorDefault, cf_str, attrs);
        CFRelease(attrs);
        CFRelease(cf_str);
        if (!attr_str) return nullptr;

        CTLineRef line = CTLineCreateWithAttributedString(attr_str);
        CFRelease(attr_str);
        if (!line) return nullptr;

        CGFloat ascent = 0.0, descent = 0.0, leading = 0.0;
        double typographic_w = CTLineGetTypographicBounds(line, &ascent, &descent, &leading);

        int w = std::max(1, (int)std::ceil(typographic_w) + 4);
        int h = std::max(1, (int)std::ceil(ascent + descent + leading) + 4);

        std::vector<uint8_t> rgba((size_t)w * (size_t)h * 4, 0);
        CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
        CGContextRef ctx = CGBitmapContextCreate(rgba.data(),
                                                  (size_t)w,
                                                  (size_t)h,
                                                  8,
                                                  (size_t)w * 4,
                                                  cs,
                                                  kCGImageAlphaPremultipliedLast);
        CGColorSpaceRelease(cs);
        if (!ctx) {
            CFRelease(line);
            return nullptr;
        }

        CGContextSetRGBFillColor(ctx, 1.0, 1.0, 1.0, 1.0);
        CGContextSetTextPosition(ctx, 2.0, std::ceil(descent) + 2.0);
        CTLineDraw(line, ctx);
        CGContextFlush(ctx);

        std::vector<uint32_t> argb((size_t)w * (size_t)h, 0);
        for (int y = 0; y < h; y++) {
            int src_y = h - 1 - y;
            for (int x = 0; x < w; x++) {
                size_t idx = ((size_t)src_y * (size_t)w + (size_t)x) * 4;
                uint8_t a = rgba[idx + 3];
                argb[(size_t)y * (size_t)w + (size_t)x] = (uint32_t(a) << 24) | 0x00FFFFFFu;
            }
        }

        CGContextRelease(ctx);
        CFRelease(line);

        SDL_Texture* tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, w, h);
        if (tex) {
            SDL_UpdateTexture(tex, nullptr, argb.data(), w * 4);
            SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
            SDL_SetTextureScaleMode(tex, SDL_SCALEMODE_LINEAR);
        }

        TextCacheEntry entry{tex, w, h, frame_counter};
        auto ins = cache.emplace(key, entry);
        return &ins.first->second;
#else
        return nullptr;
#endif
    }

    float rasterScale() const { return std::max(1.0f, dpi_scale * zoom); }

    float measureWidth(const std::string& txt, bool mono = false) {
        if (txt.empty()) return 0.0f;
#if defined(_WIN32) || defined(__APPLE__)
        TextCacheEntry* e = getOrCreate(txt, mono);
        if (e) return (float)e->w / rasterScale();
#endif
        return (float)txt.size() * 7.5f * zoom;
    }

    void draw(float x, float y, const std::string& txt, SDL_Color c, bool mono = false) {
        if (txt.empty()) return;
#if defined(_WIN32) || defined(__APPLE__)
        TextCacheEntry* e = getOrCreate(txt, mono);
        if (e && e->tex) {
            SDL_SetTextureColorMod(e->tex, c.r, c.g, c.b);
            SDL_SetTextureAlphaMod(e->tex, c.a);
            float lw = (float)e->w / rasterScale();
            float lh = (float)e->h / rasterScale();
            SDL_FRect dst{x, y, lw, lh};
            SDL_RenderTexture(ren, e->tex, nullptr, &dst);
            return;
        }
#endif
        SDL_SetRenderDrawColor(ren, c.r, c.g, c.b, c.a);
        SDL_RenderDebugText(ren, x, y + 2.0f * zoom, txt.c_str());
    }

    void drawCentered(float x, float y, float w, float h, const std::string& txt, SDL_Color c, bool mono = false) {
        if (txt.empty()) return;
#if defined(_WIN32) || defined(__APPLE__)
        TextCacheEntry* e = getOrCreate(txt, mono);
        if (e && e->tex) {
            float lw = (float)e->w / rasterScale();
            float lh = (float)e->h / rasterScale();
            float tx = x + (w - lw) * 0.5f;
            float ty = y + (h - lh) * 0.5f;
            SDL_SetTextureColorMod(e->tex, c.r, c.g, c.b);
            SDL_SetTextureAlphaMod(e->tex, c.a);
            SDL_FRect dst{tx, ty, lw, lh};
            SDL_RenderTexture(ren, e->tex, nullptr, &dst);
            return;
        }
#endif
        float tw = (float)txt.size() * 8.0f * zoom;
        SDL_SetRenderDrawColor(ren, c.r, c.g, c.b, c.a);
        SDL_RenderDebugText(ren, x + (w - tw) * 0.5f, y + (h - 8.0f * zoom) * 0.5f, txt.c_str());
    }
};

static SmoothFontRenderer g_font;

// ============================================================================
// PERSISTENT SETTINGS & FILE HELPERS
// ============================================================================
struct AppSettings {
    std::string saves_folder = "saves";
    uint16_t mem_start = 0x8000;
    uint16_t mem_end   = 0xFFFF;
    uint8_t  io_start  = 0x40;
    uint8_t  io_end    = 0xFF;
    int      range_mode = 0; // 0 = Memory, 1 = I/O
    float    zoom       = 1.0f;
};

static void ensureDirExists(const std::string& path) {
    if (path.empty()) return;
    std::string tmp = path;
    for (size_t i = 1; i < tmp.size(); i++) {
        if (tmp[i] == '/' || tmp[i] == '\\') {
            char ch = tmp[i];
            tmp[i] = '\0';
            MKDIR(tmp.c_str());
            tmp[i] = ch;
        }
    }
    MKDIR(tmp.c_str());
}

static std::string getSettingsFilePath() {
    char* pref = SDL_GetPrefPath("8085_Sim_SDL3", "Sim8085");
    if (pref) {
        std::string p = std::string(pref) + "settings.cfg";
        SDL_free(pref);
        return p;
    }
    return "settings.cfg";
}

static void saveAppSettings(const AppSettings& s) {
    std::string path = getSettingsFilePath();
    FILE* f = std::fopen(path.c_str(), "w");
    if (!f) return;
    std::fprintf(f, "saves_folder=%s\n", s.saves_folder.c_str());
    std::fprintf(f, "mem_start=%04X\n", (unsigned)s.mem_start);
    std::fprintf(f, "mem_end=%04X\n", (unsigned)s.mem_end);
    std::fprintf(f, "io_start=%02X\n", (unsigned)s.io_start);
    std::fprintf(f, "io_end=%02X\n", (unsigned)s.io_end);
    std::fprintf(f, "range_mode=%d\n", s.range_mode);
    std::fprintf(f, "zoom=%.2f\n", s.zoom);
    std::fclose(f);
}

static void loadAppSettings(AppSettings& s) {
    s.saves_folder = "saves";
    s.mem_start = 0x8000;
    s.mem_end   = 0xFFFF;
    s.io_start  = 0x40;
    s.io_end    = 0xFF;
    s.range_mode = 0;
    s.zoom = 1.0f;

    std::string path = getSettingsFilePath();
    FILE* f = std::fopen(path.c_str(), "r");
    if (!f) {
        ensureDirExists(s.saves_folder);
        saveAppSettings(s);
        return;
    }

    char line[512];
    while (std::fgets(line, sizeof(line), f)) {
        size_t len = std::strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) {
            line[--len] = '\0';
        }
        char* eq = std::strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        std::string k = line;
        std::string v = eq + 1;

        if (k == "saves_folder" && !v.empty()) {
            s.saves_folder = v;
        } else if (k == "mem_start") {
            s.mem_start = (uint16_t)std::strtoul(v.c_str(), nullptr, 16);
        } else if (k == "mem_end") {
            s.mem_end = (uint16_t)std::strtoul(v.c_str(), nullptr, 16);
        } else if (k == "io_start") {
            s.io_start = (uint8_t)std::strtoul(v.c_str(), nullptr, 16);
        } else if (k == "io_end") {
            s.io_end = (uint8_t)std::strtoul(v.c_str(), nullptr, 16);
        } else if (k == "range_mode") {
            s.range_mode = std::atoi(v.c_str()) ? 1 : 0;
        } else if (k == "zoom") {
            float z = (float)std::atof(v.c_str());
            if (z >= 0.6f && z <= 2.2f) s.zoom = z;
        }
    }
    std::fclose(f);
    ensureDirExists(s.saves_folder);
}

static std::vector<std::string> listAsmFiles(const std::string& folder) {
    std::vector<std::string> files;
    ensureDirExists(folder);
    DIR* dir = opendir(folder.c_str());
    if (!dir) return files;
    struct dirent* ent;
    while ((ent = readdir(dir)) != nullptr) {
        std::string name = ent->d_name;
        if (name == "." || name == "..") continue;
        if (name.size() > 4 && name.substr(name.size() - 4) == ".asm") {
            files.push_back(name);
        }
    }
    closedir(dir);
    std::sort(files.begin(), files.end());
    return files;
}

static bool saveAsmToFolder(const std::string& folder, const std::string& raw_name, const std::vector<std::string>& lines) {
    if (raw_name.empty()) return false;
    ensureDirExists(folder);
    std::string fname = raw_name;
    if (fname.size() < 4 || fname.substr(fname.size() - 4) != ".asm") {
        fname += ".asm";
    }
    std::string full = folder + PATH_SEP + fname;
    FILE* f = std::fopen(full.c_str(), "wb");
    if (!f) return false;
    for (size_t i = 0; i < lines.size(); i++) {
        std::fwrite(lines[i].data(), 1, lines[i].size(), f);
        if (i + 1 < lines.size()) std::fwrite("\n", 1, 1, f);
    }
    std::fclose(f);
    return true;
}

static bool loadAsmFromFolder(const std::string& folder, const std::string& filename, std::vector<std::string>& out_lines) {
    if (filename.empty()) return false;
    std::string full = folder + PATH_SEP + filename;
    FILE* f = std::fopen(full.c_str(), "rb");
    if (!f) return false;
    std::string content;
    char buf[1024];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) {
        content.append(buf, n);
    }
    std::fclose(f);

    out_lines.clear();
    std::istringstream iss(content);
    std::string ln;
    while (std::getline(iss, ln)) {
        if (!ln.empty() && ln.back() == '\r') ln.pop_back();
        out_lines.push_back(ln);
    }
    if (out_lines.empty()) out_lines.push_back("");
    return true;
}

// ============================================================================
// 8085 CPU & ASSEMBLER / MANUAL MACHINE CODE ENGINE
// ============================================================================
struct AsmRow {
    uint16_t addr = 0;
    std::string label;
    std::string mnemonic;
    uint8_t hexcode = 0;
    int bytes = 0;
    int mcycles = 0;
    int tstates = 0;
    bool is_head = false;
    bool edited = false;
};

struct CpuSnapshot {
    uint8_t A, B, C, D, E, H, L, F;
    uint16_t SP, PC;
    uint64_t cycles, inst_count;
    bool halted, inte;
    uint8_t sod, sid, intr, trap, r75, r65, r55;
    uint8_t sim_reg, rim_reg;
    std::vector<uint8_t> mem;
    std::vector<uint8_t> io;
};

struct ParsedLine {
    std::string label, op, arg1, arg2, raw;
};

struct Cpu8085 {
    uint8_t A = 0, B = 0, C = 0, D = 0, E = 0, H = 0, L = 0, F = 0;
    uint16_t SP = 0x0000, PC = 0x0000;
    uint64_t cycles = 0, inst_count = 0;
    bool halted = false, inte = false;
    uint8_t sod = 0, sid = 0, intr = 0, trap = 0, r75 = 0, r65 = 0, r55 = 0;
    uint8_t sim_reg = 0, rim_reg = 0;

    std::vector<uint8_t> mem;
    std::vector<uint8_t> io;
    std::vector<AsmRow> asm_rows;
    std::vector<CpuSnapshot> history;

    Cpu8085() : mem(65536, 0), io(256, 0) {}

    uint16_t HL() const { return (uint16_t(H) << 8) | L; }
    uint16_t BC() const { return (uint16_t(B) << 8) | C; }
    uint16_t DE() const { return (uint16_t(D) << 8) | E; }
    uint16_t PSW() const { return (uint16_t(A) << 8) | F; }
    uint8_t M() const { return mem[HL()]; }
    void setM(uint8_t v) { mem[HL()] = v; }

    void updateFlags(uint16_t res, bool updateCY = true, bool updateAC = true, uint8_t ac_val = 0) {
        uint8_t r8 = res & 0xFF;
        if (r8 & 0x80) F |= 0x80; else F &= ~0x80;
        if (r8 == 0)   F |= 0x40; else F &= ~0x40;
        if (updateAC) {
            if (ac_val) F |= 0x10; else F &= ~0x10;
        }
        int bits = 0;
        for (int i = 0; i < 8; i++) if (r8 & (1 << i)) bits++;
        if (bits % 2 == 0) F |= 0x04; else F &= ~0x04;
        if (updateCY) {
            if (res > 0xFF) F |= 0x01; else F &= ~0x01;
        }
    }

    void pushHistory() {
        CpuSnapshot s{A, B, C, D, E, H, L, F, SP, PC, cycles, inst_count,
                      halted, inte, sod, sid, intr, trap, r75, r65, r55,
                      sim_reg, rim_reg, mem, io};
        history.push_back(std::move(s));
    }

    bool stepBackward() {
        if (history.empty()) return false;
        CpuSnapshot s = std::move(history.back());
        history.pop_back();
        A = s.A; B = s.B; C = s.C; D = s.D; E = s.E; H = s.H; L = s.L; F = s.F;
        SP = s.SP; PC = s.PC; cycles = s.cycles; inst_count = s.inst_count;
        halted = s.halted; inte = s.inte;
        sod = s.sod; sid = s.sid; intr = s.intr; trap = s.trap;
        r75 = s.r75; r65 = s.r65; r55 = s.r55;
        sim_reg = s.sim_reg; rim_reg = s.rim_reg;
        mem = std::move(s.mem);
        io = std::move(s.io);
        return true;
    }

    static std::string trim(const std::string& s) {
        size_t a = s.find_first_not_of(" \t\r\n");
        if (a == std::string::npos) return "";
        size_t b = s.find_last_not_of(" \t\r\n");
        return s.substr(a, b - a + 1);
    }

    static std::string upper(std::string s) {
        for (char& c : s) c = (char)std::toupper((unsigned char)c);
        return s;
    }

    static uint16_t parseHex(std::string s) {
        s = trim(upper(s));
        if (!s.empty() && s.back() == 'H') s.pop_back();
        if (s.rfind("0X", 0) == 0) s = s.substr(2);
        return (uint16_t)std::strtoul(s.c_str(), nullptr, 16);
    }

    static ParsedLine parseInstructionLine(std::string line, const std::string& preset_label = "") {
        size_t cmt = line.find(';');
        if (cmt != std::string::npos) line = line.substr(0, cmt);
        line = trim(line);

        ParsedLine pl;
        pl.label = preset_label;
        size_t colon = line.find(':');
        if (colon != std::string::npos) {
            std::string lbl = trim(upper(line.substr(0, colon)));
            if (!lbl.empty()) pl.label = lbl;
            line = trim(line.substr(colon + 1));
        }
        if (line.empty()) return pl;
        pl.raw = upper(line);

        size_t sp = line.find_first_of(" \t");
        if (sp == std::string::npos) {
            pl.op = upper(line);
        } else {
            pl.op = upper(line.substr(0, sp));
            std::string args = trim(line.substr(sp + 1));
            size_t comma = args.find(',');
            if (comma == std::string::npos) {
                pl.arg1 = trim(upper(args));
            } else {
                pl.arg1 = trim(upper(args.substr(0, comma)));
                pl.arg2 = trim(upper(args.substr(comma + 1)));
            }
        }
        return pl;
    }

    uint8_t getReg(const std::string& r) const {
        if (r == "A") return A;
        if (r == "B") return B;
        if (r == "C") return C;
        if (r == "D") return D;
        if (r == "E") return E;
        if (r == "H") return H;
        if (r == "L") return L;
        if (r == "M") return M();
        return 0;
    }

    void setReg(const std::string& r, uint8_t v) {
        if (r == "A") A = v;
        else if (r == "B") B = v;
        else if (r == "C") C = v;
        else if (r == "D") D = v;
        else if (r == "E") E = v;
        else if (r == "H") H = v;
        else if (r == "L") L = v;
        else if (r == "M") setM(v);
    }

    static std::string decodeOpcodeMnemonic(uint8_t op, uint8_t b1, uint8_t b2, int& out_bytes, int& out_mc, int& out_ts) {
        char buf[64];
        const char* rnames[8] = {"B", "C", "D", "E", "H", "L", "M", "A"};
        const char* rpnames[4] = {"B", "D", "H", "SP"};
        const char* pswpnames[4] = {"B", "D", "H", "PSW"};
        out_bytes = 1; out_mc = 1; out_ts = 4;

        if (op == 0x00) return "NOP";
        if (op == 0x76) { out_ts = 5; return "HLT"; }
        if ((op & 0xC0) == 0x40) {
            int dst = (op >> 3) & 7, src = op & 7;
            bool hasM = (dst == 6 || src == 6);
            out_mc = hasM ? 2 : 1; out_ts = hasM ? 7 : 4;
            std::snprintf(buf, sizeof(buf), "MOV %s,%s", rnames[dst], rnames[src]);
            return buf;
        }
        if ((op & 0xC7) == 0x06) {
            int dst = (op >> 3) & 7;
            out_bytes = 2; out_mc = (dst == 6) ? 3 : 2; out_ts = (dst == 6) ? 10 : 7;
            std::snprintf(buf, sizeof(buf), "MVI %s,%02X", rnames[dst], b1);
            return buf;
        }
        if ((op & 0xCF) == 0x01) {
            int rp = (op >> 4) & 3;
            uint16_t v = (uint16_t(b2) << 8) | b1;
            out_bytes = 3; out_mc = 3; out_ts = 10;
            std::snprintf(buf, sizeof(buf), "LXI %s,%04X", rpnames[rp], v);
            return buf;
        }
        if (op == 0x3A) { out_bytes = 3; out_mc = 4; out_ts = 13; std::snprintf(buf, sizeof(buf), "LDA %04X", (uint16_t(b2)<<8)|b1); return buf; }
        if (op == 0x32) { out_bytes = 3; out_mc = 4; out_ts = 13; std::snprintf(buf, sizeof(buf), "STA %04X", (uint16_t(b2)<<8)|b1); return buf; }
        if (op == 0x2A) { out_bytes = 3; out_mc = 5; out_ts = 16; std::snprintf(buf, sizeof(buf), "LHLD %04X", (uint16_t(b2)<<8)|b1); return buf; }
        if (op == 0x22) { out_bytes = 3; out_mc = 5; out_ts = 16; std::snprintf(buf, sizeof(buf), "SHLD %04X", (uint16_t(b2)<<8)|b1); return buf; }
        if (op == 0x0A) { out_mc = 2; out_ts = 7; return "LDAX B"; }
        if (op == 0x1A) { out_mc = 2; out_ts = 7; return "LDAX D"; }
        if (op == 0x02) { out_mc = 2; out_ts = 7; return "STAX B"; }
        if (op == 0x12) { out_mc = 2; out_ts = 7; return "STAX D"; }
        if (op == 0xEB) return "XCHG";
        if ((op & 0xF8) == 0x80) {
            int r = op & 7; out_mc = (r==6)?2:1; out_ts = (r==6)?7:4;
            std::snprintf(buf, sizeof(buf), "ADD %s", rnames[r]); return buf;
        }
        if (op == 0xC6) { out_bytes = 2; out_mc = 2; out_ts = 7; std::snprintf(buf, sizeof(buf), "ADI %02X", b1); return buf; }
        if ((op & 0xF8) == 0x90) {
            int r = op & 7; out_mc = (r==6)?2:1; out_ts = (r==6)?7:4;
            std::snprintf(buf, sizeof(buf), "SUB %s", rnames[r]); return buf;
        }
        if (op == 0xD6) { out_bytes = 2; out_mc = 2; out_ts = 7; std::snprintf(buf, sizeof(buf), "SUI %02X", b1); return buf; }
        if ((op & 0xC7) == 0x04) {
            int r = (op >> 3) & 7; out_mc = (r==6)?3:1; out_ts = (r==6)?10:4;
            std::snprintf(buf, sizeof(buf), "INR %s", rnames[r]); return buf;
        }
        if ((op & 0xC7) == 0x05) {
            int r = (op >> 3) & 7; out_mc = (r==6)?3:1; out_ts = (r==6)?10:4;
            std::snprintf(buf, sizeof(buf), "DCR %s", rnames[r]); return buf;
        }
        if ((op & 0xCF) == 0x03) { out_mc = 1; out_ts = 6; std::snprintf(buf, sizeof(buf), "INX %s", rpnames[(op>>4)&3]); return buf; }
        if ((op & 0xCF) == 0x0B) { out_mc = 1; out_ts = 6; std::snprintf(buf, sizeof(buf), "DCX %s", rpnames[(op>>4)&3]); return buf; }
        if ((op & 0xCF) == 0x09) { out_mc = 3; out_ts = 10; std::snprintf(buf, sizeof(buf), "DAD %s", rpnames[(op>>4)&3]); return buf; }
        if ((op & 0xF8) == 0xA0) { std::snprintf(buf, sizeof(buf), "ANA %s", rnames[op&7]); return buf; }
        if (op == 0xE6) { out_bytes = 2; out_mc = 2; out_ts = 7; std::snprintf(buf, sizeof(buf), "ANI %02X", b1); return buf; }
        if ((op & 0xF8) == 0xA8) { std::snprintf(buf, sizeof(buf), "XRA %s", rnames[op&7]); return buf; }
        if (op == 0xEE) { out_bytes = 2; out_mc = 2; out_ts = 7; std::snprintf(buf, sizeof(buf), "XRI %02X", b1); return buf; }
        if ((op & 0xF8) == 0xB0) { std::snprintf(buf, sizeof(buf), "ORA %s", rnames[op&7]); return buf; }
        if (op == 0xF6) { out_bytes = 2; out_mc = 2; out_ts = 7; std::snprintf(buf, sizeof(buf), "ORI %02X", b1); return buf; }
        if ((op & 0xF8) == 0xB8) {
            int r = op & 7; out_mc = (r==6)?2:1; out_ts = (r==6)?7:4;
            std::snprintf(buf, sizeof(buf), "CMP %s", rnames[r]); return buf;
        }
        if (op == 0xFE) { out_bytes = 2; out_mc = 2; out_ts = 7; std::snprintf(buf, sizeof(buf), "CPI %02X", b1); return buf; }
        if (op == 0x07) return "RLC";
        if (op == 0x0F) return "RRC";
        if (op == 0x2F) return "CMA";
        if (op == 0x37) return "STC";
        if (op == 0x3F) return "CMC";
        if (op == 0xC3 || op == 0xC2 || op == 0xCA || op == 0xD2 || op == 0xDA || op == 0xF2 || op == 0xFA) {
            const char* jname = (op==0xC3)?"JMP":(op==0xC2)?"JNZ":(op==0xCA)?"JZ":
                              (op==0xD2)?"JNC":(op==0xDA)?"JC":(op==0xF2)?"JP":"JM";
            out_bytes = 3; out_mc = 3; out_ts = 10;
            std::snprintf(buf, sizeof(buf), "%s %04X", jname, (uint16_t(b2)<<8)|b1); return buf;
        }
        if (op == 0xCD) { out_bytes = 3; out_mc = 5; out_ts = 18; std::snprintf(buf, sizeof(buf), "CALL %04X", (uint16_t(b2)<<8)|b1); return buf; }
        if (op == 0xC9) { out_mc = 3; out_ts = 10; return "RET"; }
        if ((op & 0xCF) == 0xC5) { out_mc = 3; out_ts = 12; std::snprintf(buf, sizeof(buf), "PUSH %s", pswpnames[(op>>4)&3]); return buf; }
        if ((op & 0xCF) == 0xC1) { out_mc = 3; out_ts = 10; std::snprintf(buf, sizeof(buf), "POP %s", pswpnames[(op>>4)&3]); return buf; }
        if (op == 0xDB) { out_bytes = 2; out_mc = 3; out_ts = 10; std::snprintf(buf, sizeof(buf), "IN %02X", b1); return buf; }
        if (op == 0xD3) { out_bytes = 2; out_mc = 3; out_ts = 10; std::snprintf(buf, sizeof(buf), "OUT %02X", b1); return buf; }
        if (op == 0x30) return "SIM";
        if (op == 0x20) return "RIM";
        if (op == 0xFB) return "EI";
        if (op == 0xF3) return "DI";
        std::snprintf(buf, sizeof(buf), "DB %02X", op);
        return buf;
    }

    void assemble(const std::string& source, uint16_t start_addr, const std::map<uint16_t, std::string>& table_overrides = {}) {
        std::fill(mem.begin(), mem.end(), 0);
        asm_rows.clear();
        history.clear();
        A = B = C = D = E = H = L = F = 0;
        SP = 0x0000;
        PC = start_addr;
        cycles = 0;
        inst_count = 0;
        halted = false;

        std::istringstream iss(source);
        std::string raw_line;
        std::vector<ParsedLine> lines;
        std::map<std::string, uint16_t> labels;

        while (std::getline(iss, raw_line)) {
            ParsedLine pl = parseInstructionLine(raw_line);
            if (!pl.label.empty() && pl.op.empty()) {
                if (!lines.empty()) lines.back().label = pl.label;
                continue;
            }
            if (!pl.op.empty()) {
                lines.push_back(pl);
            }
        }

        uint16_t addr = start_addr;
        std::vector<ParsedLine> effective_lines;
        for (size_t i = 0; i < lines.size(); i++) {
            ParsedLine pl = lines[i];
            auto ov = table_overrides.find(addr);
            if (ov != table_overrides.end()) {
                std::string trimmed_ov = trim(ov->second);
                if (trimmed_ov.empty()) continue;
                ParsedLine rep = parseInstructionLine(trimmed_ov, pl.label);
                if (!rep.op.empty()) pl = rep;
            }
            if (!pl.label.empty()) labels[pl.label] = addr;
            effective_lines.push_back(pl);

            if (pl.op == "ORG") { addr = parseHex(pl.arg1); continue; }
            int sz = 1;
            if (pl.op == "MVI" || pl.op == "ADI" || pl.op == "ACI" || pl.op == "SUI" ||
                pl.op == "SBI" || pl.op == "ANI" || pl.op == "XRI" || pl.op == "ORI" ||
                pl.op == "CPI" || pl.op == "IN"  || pl.op == "OUT") sz = 2;
            else if (pl.op == "LXI" || pl.op == "LDA" || pl.op == "STA" || pl.op == "LHLD" ||
                     pl.op == "SHLD" || pl.op == "JMP" || pl.op == "JZ" || pl.op == "JNZ" ||
                     pl.op == "JC" || pl.op == "JNC" || pl.op == "JP" || pl.op == "JM" ||
                     pl.op == "JPE" || pl.op == "JPO" || pl.op == "CALL" || pl.op == "CZ" ||
                     pl.op == "CNZ" || pl.op == "CC" || pl.op == "CNC") sz = 3;
            addr += sz;
        }

        auto regIdx = [](const std::string& r) -> int {
            if (r == "B") return 0; if (r == "C") return 1; if (r == "D") return 2;
            if (r == "E") return 3; if (r == "H") return 4; if (r == "L") return 5;
            if (r == "M") return 6; if (r == "A") return 7; return 0;
        };
        auto rpIdx = [](const std::string& r) -> int {
            if (r == "B") return 0; if (r == "D") return 1;
            if (r == "H") return 2; if (r == "SP" || r == "PSW") return 3; return 0;
        };
        auto resolveAddr = [&](const std::string& tok) -> uint16_t {
            if (labels.count(tok)) return labels[tok];
            return parseHex(tok);
        };

        addr = start_addr;
        for (const auto& pl : effective_lines) {
            if (pl.op == "ORG") { addr = parseHex(pl.arg1); continue; }
            std::vector<uint8_t> bytes;
            int mc = 1, ts = 4;

            if (pl.op == "NOP") { bytes = {0x00}; mc = 1; ts = 4; }
            else if (pl.op == "HLT") { bytes = {0x76}; mc = 1; ts = 5; }
            else if (pl.op == "MOV") {
                bytes = {uint8_t(0x40 | (regIdx(pl.arg1) << 3) | regIdx(pl.arg2))};
                bool hasM = (pl.arg1 == "M" || pl.arg2 == "M");
                mc = hasM ? 2 : 1; ts = hasM ? 7 : 4;
            } else if (pl.op == "MVI") {
                bytes = {uint8_t(0x06 | (regIdx(pl.arg1) << 3)), uint8_t(parseHex(pl.arg2))};
                mc = (pl.arg1 == "M") ? 3 : 2; ts = (pl.arg1 == "M") ? 10 : 7;
            } else if (pl.op == "LXI") {
                uint16_t val = resolveAddr(pl.arg2);
                bytes = {uint8_t(0x01 | (rpIdx(pl.arg1) << 4)), uint8_t(val & 0xFF), uint8_t(val >> 8)};
                mc = 3; ts = 10;
            } else if (pl.op == "LDA") {
                uint16_t a = resolveAddr(pl.arg1);
                bytes = {0x3A, uint8_t(a & 0xFF), uint8_t(a >> 8)}; mc = 4; ts = 13;
            } else if (pl.op == "STA") {
                uint16_t a = resolveAddr(pl.arg1);
                bytes = {0x32, uint8_t(a & 0xFF), uint8_t(a >> 8)}; mc = 4; ts = 13;
            } else if (pl.op == "LHLD") {
                uint16_t a = resolveAddr(pl.arg1);
                bytes = {0x2A, uint8_t(a & 0xFF), uint8_t(a >> 8)}; mc = 5; ts = 16;
            } else if (pl.op == "SHLD") {
                uint16_t a = resolveAddr(pl.arg1);
                bytes = {0x22, uint8_t(a & 0xFF), uint8_t(a >> 8)}; mc = 5; ts = 16;
            } else if (pl.op == "LDAX") {
                bytes = {uint8_t(0x0A | (rpIdx(pl.arg1) << 4))}; mc = 2; ts = 7;
            } else if (pl.op == "STAX") {
                bytes = {uint8_t(0x02 | (rpIdx(pl.arg1) << 4))}; mc = 2; ts = 7;
            } else if (pl.op == "XCHG") { bytes = {0xEB}; mc = 1; ts = 4; }
            else if (pl.op == "ADD") {
                bytes = {uint8_t(0x80 | regIdx(pl.arg1))};
                mc = (pl.arg1 == "M") ? 2 : 1; ts = (pl.arg1 == "M") ? 7 : 4;
            } else if (pl.op == "ADI") {
                bytes = {0xC6, uint8_t(parseHex(pl.arg1))}; mc = 2; ts = 7;
            } else if (pl.op == "SUB") {
                bytes = {uint8_t(0x90 | regIdx(pl.arg1))};
                mc = (pl.arg1 == "M") ? 2 : 1; ts = (pl.arg1 == "M") ? 7 : 4;
            } else if (pl.op == "SUI") {
                bytes = {0xD6, uint8_t(parseHex(pl.arg1))}; mc = 2; ts = 7;
            } else if (pl.op == "INR") {
                bytes = {uint8_t(0x04 | (regIdx(pl.arg1) << 3))};
                mc = (pl.arg1 == "M") ? 3 : 1; ts = (pl.arg1 == "M") ? 10 : 4;
            } else if (pl.op == "DCR") {
                bytes = {uint8_t(0x05 | (regIdx(pl.arg1) << 3))};
                mc = (pl.arg1 == "M") ? 3 : 1; ts = (pl.arg1 == "M") ? 10 : 4;
            } else if (pl.op == "INX") {
                bytes = {uint8_t(0x03 | (rpIdx(pl.arg1) << 4))}; mc = 1; ts = 6;
            } else if (pl.op == "DCX") {
                bytes = {uint8_t(0x0B | (rpIdx(pl.arg1) << 4))}; mc = 1; ts = 6;
            } else if (pl.op == "DAD") {
                bytes = {uint8_t(0x09 | (rpIdx(pl.arg1) << 4))}; mc = 3; ts = 10;
            } else if (pl.op == "ANA") {
                bytes = {uint8_t(0xA0 | regIdx(pl.arg1))}; mc = 1; ts = 4;
            } else if (pl.op == "ANI") {
                bytes = {0xE6, uint8_t(parseHex(pl.arg1))}; mc = 2; ts = 7;
            } else if (pl.op == "XRA") {
                bytes = {uint8_t(0xA8 | regIdx(pl.arg1))}; mc = 1; ts = 4;
            } else if (pl.op == "XRI") {
                bytes = {0xEE, uint8_t(parseHex(pl.arg1))}; mc = 2; ts = 7;
            } else if (pl.op == "ORA") {
                bytes = {uint8_t(0xB0 | regIdx(pl.arg1))}; mc = 1; ts = 4;
            } else if (pl.op == "ORI") {
                bytes = {0xF6, uint8_t(parseHex(pl.arg1))}; mc = 2; ts = 7;
            } else if (pl.op == "CMP") {
                bytes = {uint8_t(0xB8 | regIdx(pl.arg1))};
                mc = (pl.arg1 == "M") ? 2 : 1; ts = (pl.arg1 == "M") ? 7 : 4;
            } else if (pl.op == "CPI") {
                bytes = {0xFE, uint8_t(parseHex(pl.arg1))}; mc = 2; ts = 7;
            } else if (pl.op == "RLC") { bytes = {0x07}; mc = 1; ts = 4; }
            else if (pl.op == "RRC") { bytes = {0x0F}; mc = 1; ts = 4; }
            else if (pl.op == "CMA") { bytes = {0x2F}; mc = 1; ts = 4; }
            else if (pl.op == "STC") { bytes = {0x37}; mc = 1; ts = 4; }
            else if (pl.op == "CMC") { bytes = {0x3F}; mc = 1; ts = 4; }
            else if (pl.op == "JMP" || pl.op == "JZ" || pl.op == "JNZ" ||
                     pl.op == "JC"  || pl.op == "JNC"|| pl.op == "JP"  || pl.op == "JM") {
                uint8_t opb = 0xC3;
                if (pl.op == "JNZ") opb = 0xC2; else if (pl.op == "JZ") opb = 0xCA;
                else if (pl.op == "JNC") opb = 0xD2; else if (pl.op == "JC") opb = 0xDA;
                else if (pl.op == "JP")  opb = 0xF2; else if (pl.op == "JM") opb = 0xFA;
                uint16_t a = resolveAddr(pl.arg1);
                bytes = {opb, uint8_t(a & 0xFF), uint8_t(a >> 8)}; mc = 3; ts = 10;
            } else if (pl.op == "CALL") {
                uint16_t a = resolveAddr(pl.arg1);
                bytes = {0xCD, uint8_t(a & 0xFF), uint8_t(a >> 8)}; mc = 5; ts = 18;
            } else if (pl.op == "RET") { bytes = {0xC9}; mc = 3; ts = 10; }
            else if (pl.op == "PUSH") {
                bytes = {uint8_t(0xC5 | (rpIdx(pl.arg1) << 4))}; mc = 3; ts = 12;
            } else if (pl.op == "POP") {
                bytes = {uint8_t(0xC1 | (rpIdx(pl.arg1) << 4))}; mc = 3; ts = 10;
            } else if (pl.op == "IN") {
                bytes = {0xDB, uint8_t(parseHex(pl.arg1))}; mc = 3; ts = 10;
            } else if (pl.op == "OUT") {
                bytes = {0xD3, uint8_t(parseHex(pl.arg1))}; mc = 3; ts = 10;
            } else if (pl.op == "SIM") { bytes = {0x30}; mc = 1; ts = 4; }
            else if (pl.op == "RIM") { bytes = {0x20}; mc = 1; ts = 4; }
            else if (pl.op == "EI")  { bytes = {0xFB}; mc = 1; ts = 4; }
            else if (pl.op == "DI")  { bytes = {0xF3}; mc = 1; ts = 4; }
            else { bytes = {0x00}; mc = 1; ts = 4; }

            bool was_overridden = (table_overrides.find(addr) != table_overrides.end());
            for (size_t i = 0; i < bytes.size(); i++) {
                mem[addr + i] = bytes[i];
                AsmRow r;
                r.addr = addr + (uint16_t)i;
                r.hexcode = bytes[i];
                if (i == 0) {
                    r.is_head = true;
                    r.label = pl.label;
                    r.mnemonic = pl.raw;
                    r.bytes = (int)bytes.size();
                    r.mcycles = mc;
                    r.tstates = ts;
                    r.edited = was_overridden;
                }
                asm_rows.push_back(r);
            }
            addr += (uint16_t)bytes.size();
        }
    }

    void loadMachineCode(const std::string& raw_text, uint16_t start_addr) {
        std::fill(mem.begin(), mem.end(), 0);
        asm_rows.clear();
        history.clear();
        A = B = C = D = E = H = L = F = 0;
        SP = 0x0000;
        PC = start_addr;
        cycles = 0;
        inst_count = 0;
        halted = false;

        std::vector<uint8_t> code_bytes;
        std::string tok;
        std::istringstream iss(raw_text);
        while (iss >> tok) {
            std::string u = trim(upper(tok));
            if (u.empty()) continue;
            if (!u.empty() && u.back() == 'H') u.pop_back();
            if (u.rfind("0X", 0) == 0) u = u.substr(2);
            if (u.rfind("0B", 0) == 0) u = u.substr(2);

            bool is_bin = !u.empty() && u.size() <= 8 &&
                          std::all_of(u.begin(), u.end(), [](char ch){ return ch == '0' || ch == '1'; });
            if (is_bin) {
                uint8_t val = (uint8_t)std::strtoul(u.c_str(), nullptr, 2);
                code_bytes.push_back(val);
            } else {
                bool is_hex = !u.empty() && u.size() <= 2 &&
                              std::all_of(u.begin(), u.end(), [](char ch){ return std::isxdigit((unsigned char)ch); });
                if (is_hex) {
                    uint8_t val = (uint8_t)std::strtoul(u.c_str(), nullptr, 16);
                    code_bytes.push_back(val);
                }
            }
        }

        uint16_t addr = start_addr;
        for (size_t i = 0; i < code_bytes.size(); i++) {
            mem[addr + (uint16_t)i] = code_bytes[i];
        }

        size_t idx = 0;
        while (idx < code_bytes.size()) {
            uint8_t op = code_bytes[idx];
            uint8_t b1 = (idx + 1 < code_bytes.size()) ? code_bytes[idx + 1] : 0;
            uint8_t b2 = (idx + 2 < code_bytes.size()) ? code_bytes[idx + 2] : 0;
            int sz = 1, mc = 1, ts = 4;
            std::string mnem = decodeOpcodeMnemonic(op, b1, b2, sz, mc, ts);
            if (idx + (size_t)sz > code_bytes.size()) {
                sz = 1;
                char dbuf[32];
                std::snprintf(dbuf, sizeof(dbuf), "DB %02X", op);
                mnem = dbuf;
                mc = 1; ts = 4;
            }
            for (int k = 0; k < sz; k++) {
                AsmRow r;
                r.addr = addr + (uint16_t)(idx + k);
                r.hexcode = code_bytes[idx + k];
                if (k == 0) {
                    r.is_head = true;
                    r.mnemonic = mnem;
                    r.bytes = sz;
                    r.mcycles = mc;
                    r.tstates = ts;
                }
                asm_rows.push_back(r);
            }
            idx += (size_t)sz;
        }
    }

    bool stepForward() {
        if (halted) return false;
        pushHistory();

        uint8_t op = mem[PC++];
        inst_count++;
        auto fetch16 = [&]() -> uint16_t {
            uint16_t lo = mem[PC++];
            uint16_t hi = mem[PC++];
            return (hi << 8) | lo;
        };
        const char* rnames[8] = {"B","C","D","E","H","L","M","A"};

        if (op == 0x00) { cycles += 4; }
        else if (op == 0x76) { halted = true; cycles += 5; return false; }
        else if ((op & 0xC0) == 0x40) {
            int dst = (op >> 3) & 7, src = op & 7;
            setReg(rnames[dst], getReg(rnames[src]));
            cycles += (dst == 6 || src == 6) ? 7 : 4;
        } else if ((op & 0xC7) == 0x06) {
            int dst = (op >> 3) & 7;
            setReg(rnames[dst], mem[PC++]);
            cycles += (dst == 6) ? 10 : 7;
        } else if ((op & 0xCF) == 0x01) {
            int rp = (op >> 4) & 3;
            uint16_t v = fetch16();
            if (rp == 0) { B = v >> 8; C = v & 0xFF; }
            else if (rp == 1) { D = v >> 8; E = v & 0xFF; }
            else if (rp == 2) { H = v >> 8; L = v & 0xFF; }
            else if (rp == 3) { SP = v; }
            cycles += 10;
        } else if (op == 0x3A) { A = mem[fetch16()]; cycles += 13; }
        else if (op == 0x32) { mem[fetch16()] = A; cycles += 13; }
        else if (op == 0x2A) { uint16_t a = fetch16(); L = mem[a]; H = mem[a+1]; cycles += 16; }
        else if (op == 0x22) { uint16_t a = fetch16(); mem[a] = L; mem[a+1] = H; cycles += 16; }
        else if (op == 0x0A) { A = mem[BC()]; cycles += 7; }
        else if (op == 0x1A) { A = mem[DE()]; cycles += 7; }
        else if (op == 0x02) { mem[BC()] = A; cycles += 7; }
        else if (op == 0x12) { mem[DE()] = A; cycles += 7; }
        else if (op == 0xEB) { std::swap(H, D); std::swap(L, E); cycles += 4; }
        else if ((op & 0xF8) == 0x80) {
            uint8_t v = getReg(rnames[op & 7]);
            uint8_t ac = ((A & 0x0F) + (v & 0x0F)) > 0x0F;
            uint16_t r = uint16_t(A) + v;
            A = r & 0xFF; updateFlags(r, true, true, ac);
            cycles += ((op & 7) == 6) ? 7 : 4;
        } else if (op == 0xC6) {
            uint8_t v = mem[PC++];
            uint8_t ac = ((A & 0x0F) + (v & 0x0F)) > 0x0F;
            uint16_t r = uint16_t(A) + v;
            A = r & 0xFF; updateFlags(r, true, true, ac); cycles += 7;
        } else if ((op & 0xF8) == 0x90) {
            uint8_t v = getReg(rnames[op & 7]);
            uint16_t r = uint16_t(A) - v;
            A = r & 0xFF; updateFlags(r, true, true, 0);
            cycles += ((op & 7) == 6) ? 7 : 4;
        } else if (op == 0xD6) {
            uint8_t v = mem[PC++];
            uint16_t r = uint16_t(A) - v;
            A = r & 0xFF; updateFlags(r, true, true, 0); cycles += 7;
        } else if ((op & 0xC7) == 0x04) {
            int r = (op >> 3) & 7;
            uint8_t v = getReg(rnames[r]) + 1;
            setReg(rnames[r], v);
            updateFlags(v, false, true, (v & 0x0F) == 0);
            cycles += (r == 6) ? 10 : 4;
        } else if ((op & 0xC7) == 0x05) {
            int r = (op >> 3) & 7;
            uint8_t v = getReg(rnames[r]) - 1;
            setReg(rnames[r], v);
            updateFlags(v, false, true, (v & 0x0F) != 0x0F);
            cycles += (r == 6) ? 10 : 4;
        } else if ((op & 0xCF) == 0x03) {
            int rp = (op >> 4) & 3;
            if (rp == 0) { uint16_t v = BC() + 1; B = v >> 8; C = v & 0xFF; }
            else if (rp == 1) { uint16_t v = DE() + 1; D = v >> 8; E = v & 0xFF; }
            else if (rp == 2) { uint16_t v = HL() + 1; H = v >> 8; L = v & 0xFF; }
            else SP++;
            cycles += 6;
        } else if ((op & 0xCF) == 0x0B) {
            int rp = (op >> 4) & 3;
            if (rp == 0) { uint16_t v = BC() - 1; B = v >> 8; C = v & 0xFF; }
            else if (rp == 1) { uint16_t v = DE() - 1; D = v >> 8; E = v & 0xFF; }
            else if (rp == 2) { uint16_t v = HL() - 1; H = v >> 8; L = v & 0xFF; }
            else SP--;
            cycles += 6;
        } else if ((op & 0xCF) == 0x09) {
            int rp = (op >> 4) & 3;
            uint32_t addv = (rp == 0) ? BC() : (rp == 1) ? DE() : (rp == 2) ? HL() : SP;
            uint32_t r = uint32_t(HL()) + addv;
            H = (r >> 8) & 0xFF; L = r & 0xFF;
            if (r > 0xFFFF) F |= 0x01; else F &= ~0x01;
            cycles += 10;
        } else if ((op & 0xF8) == 0xA0) { A &= getReg(rnames[op & 7]); updateFlags(A, true, true, 1); cycles += 4; }
        else if (op == 0xE6) { A &= mem[PC++]; updateFlags(A, true, true, 1); cycles += 7; }
        else if ((op & 0xF8) == 0xA8) { A ^= getReg(rnames[op & 7]); updateFlags(A, true, true, 0); cycles += 4; }
        else if (op == 0xEE) { A ^= mem[PC++]; updateFlags(A, true, true, 0); cycles += 7; }
        else if ((op & 0xF8) == 0xB0) { A |= getReg(rnames[op & 7]); updateFlags(A, true, true, 0); cycles += 4; }
        else if (op == 0xF6) { A |= mem[PC++]; updateFlags(A, true, true, 0); cycles += 7; }
        else if ((op & 0xF8) == 0xB8) {
            uint8_t v = getReg(rnames[op & 7]);
            updateFlags(uint16_t(A) - v, true, true, 0);
            cycles += ((op & 7) == 6) ? 7 : 4;
        } else if (op == 0xFE) {
            uint8_t v = mem[PC++];
            updateFlags(uint16_t(A) - v, true, true, 0); cycles += 7;
        } else if (op == 0x07) { uint8_t c = (A >> 7) & 1; A = (A << 1) | c; F = (F & ~1) | c; cycles += 4; }
        else if (op == 0x0F) { uint8_t c = A & 1; A = (A >> 1) | (c << 7); F = (F & ~1) | c; cycles += 4; }
        else if (op == 0x2F) { A = ~A; cycles += 4; }
        else if (op == 0x37) { F |= 0x01; cycles += 4; }
        else if (op == 0x3F) { F ^= 0x01; cycles += 4; }
        else if (op == 0xC3) { PC = fetch16(); cycles += 10; }
        else if (op == 0xC2) { uint16_t a = fetch16(); if (!(F & 0x40)) { PC = a; cycles += 10; } else cycles += 7; }
        else if (op == 0xCA) { uint16_t a = fetch16(); if (  F & 0x40 ) { PC = a; cycles += 10; } else cycles += 7; }
        else if (op == 0xD2) { uint16_t a = fetch16(); if (!(F & 0x01)) { PC = a; cycles += 10; } else cycles += 7; }
        else if (op == 0xDA) { uint16_t a = fetch16(); if (  F & 0x01 ) { PC = a; cycles += 10; } else cycles += 7; }
        else if (op == 0xF2) { uint16_t a = fetch16(); if (!(F & 0x80)) { PC = a; cycles += 10; } else cycles += 7; }
        else if (op == 0xFA) { uint16_t a = fetch16(); if (  F & 0x80 ) { PC = a; cycles += 10; } else cycles += 7; }
        else if (op == 0xCD) {
            uint16_t a = fetch16();
            mem[--SP] = (PC >> 8) & 0xFF; mem[--SP] = PC & 0xFF;
            PC = a; cycles += 18;
        } else if (op == 0xC9) {
            uint16_t lo = mem[SP++], hi = mem[SP++];
            PC = (hi << 8) | lo; cycles += 10;
        } else if ((op & 0xCF) == 0xC5) {
            int rp = (op >> 4) & 3;
            uint8_t hi = (rp==0)?B:(rp==1)?D:(rp==2)?H:A;
            uint8_t lo = (rp==0)?C:(rp==1)?E:(rp==2)?L:F;
            mem[--SP] = hi; mem[--SP] = lo; cycles += 12;
        } else if ((op & 0xCF) == 0xC1) {
            int rp = (op >> 4) & 3;
            uint8_t lo = mem[SP++], hi = mem[SP++];
            if (rp==0){B=hi;C=lo;} else if (rp==1){D=hi;E=lo;} else if (rp==2){H=hi;L=lo;} else {A=hi;F=lo;}
            cycles += 10;
        } else if (op == 0xDB) { A = io[mem[PC++]]; cycles += 10; }
        else if (op == 0xD3) { io[mem[PC++]] = A; cycles += 10; }
        else if (op == 0x30) {
            sim_reg = A;
            if (A & 0x40) sod = (A >> 7) & 1;
            if (A & 0x10) r75 = 0;
            cycles += 4;
        } else if (op == 0x20) {
            rim_reg = (sid << 7) | (r75 << 6) | (r65 << 5) | (r55 << 4) | ((inte?1:0) << 3) | (sim_reg & 0x07);
            A = rim_reg; cycles += 4;
        } else if (op == 0xFB) { inte = true; cycles += 4; }
        else if (op == 0xF3) { inte = false; cycles += 4; }
        else { cycles += 4; }
        return true;
    }
};

// ============================================================================
// CLASSIC WIN32 / 8085 SIMULATOR UI HELPERS
// ============================================================================
using Color = SDL_Color;
constexpr Color COL_BG        {236, 233, 216, 255};
constexpr Color COL_WHITE     {255, 255, 255, 255};
constexpr Color COL_BLACK     {0, 0, 0, 255};
constexpr Color COL_GRAY_DARK {135, 135, 135, 255};
constexpr Color COL_GRAY_LITE {212, 208, 200, 255};
constexpr Color COL_REG_HDR   {224, 224, 224, 255};
constexpr Color COL_REG_ROW   {204, 204, 255, 255};
constexpr Color COL_FLAG_ROW  {255, 153, 255, 255};
constexpr Color COL_PTR_ROW   {255, 255, 204, 255};
constexpr Color COL_INT_ON    {0, 176, 176, 255};
constexpr Color COL_ASM_GREEN {163, 184, 153, 255};
constexpr Color COL_MEM_PINK  {255, 218, 218, 255};
constexpr Color COL_IO_GREEN  {194, 245, 194, 255};
constexpr Color COL_BLUE_TXT  {0, 64, 220, 255};
constexpr Color COL_RED_TXT   {220, 0, 0, 255};
constexpr Color COL_SEL_BG    {49, 106, 197, 255};

enum ModalKind {
    MODAL_NONE = 0,
    MODAL_SAVE_AS,
    MODAL_OPEN_FILE,
    MODAL_CHANGE_FOLDER
};

void setColor(SDL_Renderer* r, Color c) { SDL_SetRenderDrawColor(r, c.r, c.g, c.b, c.a); }

void fillRect(SDL_Renderer* r, float x, float y, float w, float h, Color c) {
    setColor(r, c);
    SDL_FRect rc{x, y, w, h};
    SDL_RenderFillRect(r, &rc);
}

void drawRect(SDL_Renderer* r, float x, float y, float w, float h, Color c) {
    setColor(r, c);
    SDL_FRect rc{x, y, w, h};
    SDL_RenderRect(r, &rc);
}

void drawBevelBox(SDL_Renderer* r, float x, float y, float w, float h, Color bg, bool sunken = true) {
    fillRect(r, x, y, w, h, bg);
    Color tl = sunken ? COL_GRAY_DARK : COL_WHITE;
    Color br = sunken ? COL_WHITE : COL_GRAY_DARK;
    setColor(r, tl);
    SDL_RenderLine(r, x, y, x + w - 1, y);
    SDL_RenderLine(r, x, y, x, y + h - 1);
    setColor(r, br);
    SDL_RenderLine(r, x, y + h - 1, x + w - 1, y + h - 1);
    SDL_RenderLine(r, x + w - 1, y, x + w - 1, y + h - 1);
}

void drawText(float x, float y, const std::string& txt, Color c = COL_BLACK, bool mono = false) {
    g_font.draw(x, y, txt, c, mono);
}

void drawTextCentered(float x, float y, float w, float h, const std::string& txt, Color c = COL_BLACK, bool mono = false) {
    g_font.drawCentered(x, y, w, h, txt, c, mono);
}

bool pointIn(float px, float py, float x, float y, float w, float h) {
    return px >= x && px <= x + w && py >= y && py <= y + h;
}

std::string hex8(uint8_t v)  { char b[8]; std::snprintf(b, sizeof(b), "%02X", v); return b; }
std::string hex16(uint16_t v){ char b[8]; std::snprintf(b, sizeof(b), "%04X", v); return b; }

// ============================================================================
// MAIN APPLICATION
// ============================================================================
int main(int argc, char* argv[]) {
    (void)argc;
    (void)argv;

    if (!SDL_Init(SDL_INIT_VIDEO)) {
        SDL_Log("SDL_Init failed: %s", SDL_GetError());
        return 1;
    }

    AppSettings cfg;
    loadAppSettings(cfg);

    const int INIT_W = 1600;
    const int INIT_H = 880;

    SDL_Window* win = nullptr;
    SDL_Renderer* ren = nullptr;
    if (!SDL_CreateWindowAndRenderer("8085 Microprocessor Simulator - SDL3", INIT_W, INIT_H,
                                     SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY, &win, &ren)) {
        SDL_Log("CreateWindowAndRenderer failed: %s", SDL_GetError());
        return 1;
    }

    g_font.init(ren, win);
    g_font.setZoom(cfg.zoom);

    Cpu8085 cpu;

    // Empty startup program
    std::vector<std::string> asm_lines = {""};
    int asm_cur_line = 0, asm_cur_col = 0;
    bool asm_has_sel = false;
    int asm_sel_start_line = 0, asm_sel_start_col = 0;

    std::vector<std::string> dis_lines = {""};
    int dis_cur_line = 0, dis_cur_col = 0;
    bool dis_has_sel = false;
    int dis_sel_start_line = 0, dis_sel_start_col = 0;

    int active_tab = 0; // 0 = Assembler, 1 = Disassembler
    bool editor_focused = true;

    std::string start_from_str = hex16(cfg.mem_start);
    bool start_from_focused = false;

    // Bidirectional Hex <-> Decimal converter state
    std::string conv_hex = "0";
    std::string conv_dec = "0";
    int conv_focus = 0; // 1 = Hex, 2 = Decimal

    // Range selection state (left toggle: 0 = Memory [default 8000..FFFF], 1 = I/O [default 40..FF])
    std::string range_start_str = (cfg.range_mode == 0) ? hex16(cfg.mem_start) : hex8(cfg.io_start);
    std::string range_end_str   = (cfg.range_mode == 0) ? hex16(cfg.mem_end)   : hex8(cfg.io_end);
    int range_focus = 0; // 0 = none, 1 = start, 2 = end

    int mem_scroll_row = cfg.mem_start / 16;
    int mem_view_mode = 0;
    int selected_mem_addr = -1;
    std::string mem_edit_buf;

    int io_scroll_row = cfg.io_start / 16;
    int selected_io_addr = -1;
    std::string io_edit_buf;

    int asm_tbl_scroll_row = 0;

    bool step_mode_active = false;
    bool auto_run_active = false;

    float ws_scroll_x = 0.0f;
    float ws_scroll_y = 0.0f;

    int editing_asm_row = -1;
    std::string asm_edit_buf;
    std::map<uint16_t, std::string> asm_table_overrides;

    // Modal state for Ctrl+S, Ctrl+O, Ctrl+F
    ModalKind modal = MODAL_NONE;
    std::string modal_input;
    std::vector<std::string> open_file_list;
    int open_file_selected = 0;
    std::string status_banner;

    auto syncRangeStringsFromCfg = [&]() {
        if (cfg.range_mode == 0) {
            range_start_str = hex16(cfg.mem_start);
            range_end_str   = hex16(cfg.mem_end);
        } else {
            range_start_str = hex8(cfg.io_start);
            range_end_str   = hex8(cfg.io_end);
        }
    };

    auto applyRangeInputsToCfg = [&]() {
        if (cfg.range_mode == 0) {
            uint16_t s = range_start_str.empty() ? 0 : (uint16_t)std::strtoul(range_start_str.c_str(), nullptr, 16);
            uint16_t e = range_end_str.empty()   ? 0xFFFF : (uint16_t)std::strtoul(range_end_str.c_str(), nullptr, 16);
            cfg.mem_start = s;
            cfg.mem_end   = e;
            mem_scroll_row = std::clamp((int)(cfg.mem_start / 16), 0, 4095);
        } else {
            uint8_t s = range_start_str.empty() ? 0 : (uint8_t)(std::strtoul(range_start_str.c_str(), nullptr, 16) & 0xFF);
            uint8_t e = range_end_str.empty()   ? 0xFF : (uint8_t)(std::strtoul(range_end_str.c_str(), nullptr, 16) & 0xFF);
            cfg.io_start = s;
            cfg.io_end   = e;
            io_scroll_row = std::clamp((int)(cfg.io_start / 16), 0, 15);
        }
        saveAppSettings(cfg);
    };

    auto syncConverterFromHex = [&]() {
        if (conv_hex.empty()) {
            conv_dec.clear();
            return;
        }
        unsigned long long v = std::strtoull(conv_hex.c_str(), nullptr, 16);
        conv_dec = std::to_string(v);
    };

    auto syncConverterFromDec = [&]() {
        if (conv_dec.empty()) {
            conv_hex.clear();
            return;
        }
        unsigned long long v = std::strtoull(conv_dec.c_str(), nullptr, 10);
        char hb[32];
        std::snprintf(hb, sizeof(hb), "%llX", v);
        conv_hex = hb;
    };

    auto activeLines = [&]() -> std::vector<std::string>& {
        return (active_tab == 0) ? asm_lines : dis_lines;
    };
    auto activeLinePtr = [&]() -> int& {
        return (active_tab == 0) ? asm_cur_line : dis_cur_line;
    };
    auto activeColPtr = [&]() -> int& {
        return (active_tab == 0) ? asm_cur_col : dis_cur_col;
    };
    auto activeSelFlag = [&]() -> bool& {
        return (active_tab == 0) ? asm_has_sel : dis_has_sel;
    };
    auto activeSelStartLine = [&]() -> int& {
        return (active_tab == 0) ? asm_sel_start_line : dis_sel_start_line;
    };
    auto activeSelStartCol = [&]() -> int& {
        return (active_tab == 0) ? asm_sel_start_col : dis_sel_start_col;
    };

    auto clearSelection = [&]() { activeSelFlag() = false; };

    auto selectAllEditor = [&]() {
        auto& lines = activeLines();
        if (lines.empty()) return;
        activeSelFlag() = true;
        activeSelStartLine() = 0;
        activeSelStartCol() = 0;
        activeLinePtr() = (int)lines.size() - 1;
        activeColPtr() = (int)lines.back().size();
    };

    auto getNormalizedSelection = [&](int& l1, int& c1, int& l2, int& c2) -> bool {
        if (!activeSelFlag()) return false;
        int sl = activeSelStartLine(), sc = activeSelStartCol();
        int el = activeLinePtr(), ec = activeColPtr();
        if (sl < el || (sl == el && sc <= ec)) {
            l1 = sl; c1 = sc; l2 = el; c2 = ec;
        } else {
            l1 = el; c1 = ec; l2 = sl; c2 = sc;
        }
        return !(l1 == l2 && c1 == c2);
    };

    auto deleteSelection = [&]() -> bool {
        int l1, c1, l2, c2;
        if (!getNormalizedSelection(l1, c1, l2, c2)) return false;
        auto& lines = activeLines();
        l1 = std::clamp(l1, 0, (int)lines.size() - 1);
        l2 = std::clamp(l2, 0, (int)lines.size() - 1);
        c1 = std::clamp(c1, 0, (int)lines[l1].size());
        c2 = std::clamp(c2, 0, (int)lines[l2].size());

        if (l1 == l2) {
            lines[l1].erase(c1, c2 - c1);
        } else {
            std::string prefix = lines[l1].substr(0, c1);
            std::string suffix = lines[l2].substr(c2);
            lines[l1] = prefix + suffix;
            lines.erase(lines.begin() + l1 + 1, lines.begin() + l2 + 1);
        }
        activeLinePtr() = l1;
        activeColPtr() = c1;
        activeSelFlag() = false;
        return true;
    };

    auto getSelectedText = [&]() -> std::string {
        int l1, c1, l2, c2;
        if (!getNormalizedSelection(l1, c1, l2, c2)) return "";
        auto& lines = activeLines();
        if (l1 == l2) return lines[l1].substr(c1, c2 - c1);
        std::string out = lines[l1].substr(c1) + "\n";
        for (int i = l1 + 1; i < l2; i++) out += lines[i] + "\n";
        out += lines[l2].substr(0, c2);
        return out;
    };

    auto insertTextAtCursor = [&](const std::string& txt) {
        deleteSelection();
        auto& lines = activeLines();
        int& cl = activeLinePtr();
        int& cc = activeColPtr();
        cl = std::clamp(cl, 0, (int)lines.size() - 1);
        cc = std::clamp(cc, 0, (int)lines[cl].size());

        std::istringstream iss(txt);
        std::string part;
        bool first = true;
        while (std::getline(iss, part)) {
            if (!part.empty() && part.back() == '\r') part.pop_back();
            if (first) {
                lines[cl].insert(cc, part);
                cc += (int)part.size();
                first = false;
            } else {
                std::string tail = lines[cl].substr(cc);
                lines[cl].erase(cc);
                lines.insert(lines.begin() + cl + 1, part + tail);
                cl++;
                cc = (int)part.size();
            }
        }
        if (!txt.empty() && txt.back() == '\n') {
            std::string tail = lines[cl].substr(cc);
            lines[cl].erase(cc);
            lines.insert(lines.begin() + cl + 1, tail);
            cl++;
            cc = 0;
        }
    };

    auto runActiveBuild = [&]() {
        auto_run_active = false;
        step_mode_active = false;
        asm_tbl_scroll_row = 0;
        uint16_t start_a = Cpu8085::parseHex(start_from_str);
        if (active_tab == 0) {
            std::string full;
            for (const auto& ln : asm_lines) full += ln + "\n";
            cpu.assemble(full, start_a, asm_table_overrides);
        } else {
            std::string full;
            for (const auto& ln : dis_lines) full += ln + "\n";
            cpu.loadMachineCode(full, start_a);
        }
    };

    auto commitAsmTableEdit = [&](bool reassemble_now) {
        if (editing_asm_row < 0 || editing_asm_row >= (int)cpu.asm_rows.size()) {
            editing_asm_row = -1;
            asm_edit_buf.clear();
            return;
        }
        uint16_t target_addr = cpu.asm_rows[editing_asm_row].addr;
        std::string cleaned = Cpu8085::trim(Cpu8085::upper(asm_edit_buf));
        asm_table_overrides[target_addr] = cleaned;
        editing_asm_row = -1;
        asm_edit_buf.clear();
        if (reassemble_now) runActiveBuild();
    };

    auto confirmModal = [&]() {
        if (modal == MODAL_SAVE_AS) {
            if (!modal_input.empty() && saveAsmToFolder(cfg.saves_folder, modal_input, activeLines())) {
                status_banner = "Saved to " + cfg.saves_folder;
            }
            modal = MODAL_NONE;
            editor_focused = true;
        } else if (modal == MODAL_CHANGE_FOLDER) {
            if (!modal_input.empty()) {
                cfg.saves_folder = Cpu8085::trim(modal_input);
                ensureDirExists(cfg.saves_folder);
                saveAppSettings(cfg);
                status_banner = "Save folder: " + cfg.saves_folder;
            }
            modal = MODAL_NONE;
            editor_focused = true;
        } else if (modal == MODAL_OPEN_FILE) {
            if (!open_file_list.empty() && open_file_selected >= 0 && open_file_selected < (int)open_file_list.size()) {
                std::vector<std::string> loaded;
                if (loadAsmFromFolder(cfg.saves_folder, open_file_list[open_file_selected], loaded)) {
                    activeLines() = loaded;
                    activeLinePtr() = 0;
                    activeColPtr() = 0;
                    clearSelection();
                    status_banner = "Opened " + open_file_list[open_file_selected];
                }
            }
            modal = MODAL_NONE;
            editor_focused = true;
        }
    };

    runActiveBuild();

    SDL_StartTextInput(win);

    bool running = true;
    while (running) {
        g_font.beginFrame();

        int win_w = INIT_W, win_h = INIT_H;
        SDL_GetWindowSize(win, &win_w, &win_h);
        SDL_SetRenderLogicalPresentation(ren, win_w, win_h, SDL_LOGICAL_PRESENTATION_DISABLED);

        float z = g_font.zoom;
        float pad = 10.0f * z;
        float gap = 12.0f * z;

        float avail_w = std::max(600.0f, (float)win_w - pad * 2.0f - gap * 2.0f);
        float L_W = avail_w * 0.375f;
        float C_W = avail_w * 0.355f;
        float R_W = std::max(260.0f, avail_w - L_W - C_W);

        float content_h = std::max((float)win_h, 860.0f * z);
        float max_sx = std::max(0.0f, (L_W + C_W + R_W + pad * 2.0f + gap * 2.0f) - (float)win_w);
        float max_sy = std::max(0.0f, content_h - (float)win_h);
        ws_scroll_x = std::clamp(ws_scroll_x, 0.0f, max_sx);
        ws_scroll_y = std::clamp(ws_scroll_y, 0.0f, max_sy);

        float ox = -ws_scroll_x;
        float oy = -ws_scroll_y;

        float L_X = pad + ox;
        float C_X = L_X + L_W + gap;
        float R_X = C_X + C_W + gap;

        float row_h = 18.0f * z;
        float hdr_h = 18.0f * z;

        float ed_top = 50.0f * z + oy;
        float ed_h   = 185.0f * z;
        float asm_btn_y = ed_top + ed_h + 6.0f * z;
        float asm_btn_h = 24.0f * z;
        float tbl_y = asm_btn_y + asm_btn_h + 8.0f * z;
        float bottom_limit = (content_h - 28.0f * z) + oy;
        float tbl_h = std::max(120.0f * z, bottom_limit - tbl_y);
        int asm_vis_rows = std::max(4, (int)((tbl_h - hdr_h - 2.0f * z) / row_h));
        asm_tbl_scroll_row = std::clamp(asm_tbl_scroll_row, 0, std::max(0, (int)cpu.asm_rows.size() - asm_vis_rows));

        float col_scale = L_W / 590.0f;
        float col_w[8] = {
            20.0f * col_scale, 58.0f * col_scale, 64.0f * col_scale, 184.0f * col_scale,
            68.0f * col_scale, 52.0f * col_scale, 62.0f * col_scale, 68.0f * col_scale
        };

        float reg_y = 28.0f * z + oy;
        float r_name_w = C_W * 0.365f;
        float r_val_w  = C_W * 0.200f;
        float r_bit_w  = std::max(10.0f, (C_W - r_name_w - r_val_w) / 8.0f);
        float flg_y    = reg_y + row_h * 9.0f + 8.0f * z;
        float ptr_y    = flg_y + row_h * 2.0f + 8.0f * z;
        float int_y    = ptr_y + row_h * 7.0f + 10.0f * z;
        float sim_y    = int_y + 38.0f * z;
        float rim_y    = sim_y + 36.0f * z;
        float start_y  = rim_y + 38.0f * z;
        float btns_y   = start_y + 26.0f * z;
        float conv_lbl_y = btns_y + 34.0f * z;
        float cv_y     = conv_lbl_y + 18.0f * z;
        float sim_lbl_y = cv_y + 42.0f * z;

        float int_w = C_W / 7.0f;
        float btn2_w = (C_W - 8.0f * z) / 2.0f;
        float btn3_w = (C_W - 16.0f * z) / 3.0f;

        // Right column range row: [Toggle MEM/I/O] [Start] ---- [End] inside R_W
        float rng_row_y = 6.0f * z + oy;
        float rng_h     = 20.0f * z;
        float rng_tog_w = std::min(56.0f * z, R_W * 0.22f);
        float rng_dash_w = 24.0f * z;
        float rng_box_w = std::max(38.0f * z, (R_W - rng_tog_w - rng_dash_w - 18.0f * z) * 0.5f);
        float rng_tog_x   = R_X;
        float rng_start_x = rng_tog_x + rng_tog_w + 6.0f * z;
        float rng_dash_x  = rng_start_x + rng_box_w + 3.0f * z;
        float rng_end_x   = rng_dash_x + rng_dash_w + 3.0f * z;

        float mem_y = 52.0f * z + oy;
        float m_adr_w = 48.0f * z;
        float m_cell_w = std::max(12.0f, (R_W - m_adr_w - 14.0f * z) / 16.0f);

        float right_total_h = std::max(360.0f * z, bottom_limit - mem_y);
        float radio_block_h = 64.0f * z;
        float io_header_space = 22.0f * z;
        float flex_tables_h = std::max(180.0f * z, right_total_h - radio_block_h - io_header_space);

        float mem_h = std::max(120.0f * z, flex_tables_h * 0.62f);
        float mem_row_h = std::max(16.0f * z, 18.0f * z);
        int mem_vis_rows = std::max(4, (int)((mem_h - hdr_h - 2.0f * z) / mem_row_h));
        mem_h = hdr_h + mem_vis_rows * mem_row_h + 2.0f * z;
        mem_scroll_row = std::clamp(mem_scroll_row, 0, std::max(0, 4096 - mem_vis_rows));

        float radio_y0 = mem_y + mem_h + 8.0f * z;
        float io_lbl_y = radio_y0 + 54.0f * z;
        float io_y = io_lbl_y + 18.0f * z;
        float io_h = std::max(70.0f * z, bottom_limit - io_y);
        float io_row_h = std::max(16.0f * z, 18.0f * z);
        int io_vis_rows = std::clamp((int)((io_h - hdr_h - 2.0f * z) / io_row_h), 3, 16);
        io_h = hdr_h + io_vis_rows * io_row_h + 2.0f * z;
        io_scroll_row = std::clamp(io_scroll_row, 0, std::max(0, 16 - io_vis_rows));

        float io_adr_w = 36.0f * z;
        float io_cell_w = std::max(12.0f, (R_W - io_adr_w - 14.0f * z) / 16.0f);

        // Modal geometry
        float mod_w = std::min(440.0f * z, (float)win_w - 40.0f * z);
        float mod_h = (modal == MODAL_OPEN_FILE) ? (270.0f * z) : (165.0f * z);
        float mod_x = ((float)win_w - mod_w) * 0.5f;
        float mod_y = ((float)win_h - mod_h) * 0.5f;
        float mod_inp_x = mod_x + 18.0f * z;
        float mod_inp_y = mod_y + 62.0f * z;
        float mod_inp_w = mod_w - 36.0f * z;
        float mod_inp_h = 26.0f * z;
        float mod_btn_w = 88.0f * z;
        float mod_btn_h = 26.0f * z;
        float mod_btn_y = mod_y + mod_h - 40.0f * z;
        float mod_ok_x  = mod_x + mod_w - mod_btn_w * 2.0f - 26.0f * z;
        float mod_can_x = mod_x + mod_w - mod_btn_w - 18.0f * z;

        if (auto_run_active) {
            int burst = 64;
            for (int step_i = 0; step_i < burst; step_i++) {
                if (cpu.halted || cpu.inst_count > 65535) {
                    auto_run_active = false;
                    break;
                }
                bool more = cpu.stepForward();
                if (!more || cpu.halted) {
                    auto_run_active = false;
                    break;
                }
            }
        }

        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_EVENT_QUIT) {
                running = false;
            } else if (ev.type == SDL_EVENT_MOUSE_WHEEL) {
                float mx, my;
                SDL_GetMouseState(&mx, &my);
                SDL_Keymod mods = SDL_GetModState();
                bool zoom_mod = (mods & (SDL_KMOD_CTRL | SDL_KMOD_GUI)) != 0;
                if (zoom_mod) {
                    g_font.setZoom(g_font.zoom + ev.wheel.y * 0.1f);
                    cfg.zoom = g_font.zoom;
                    saveAppSettings(cfg);
                } else if (modal == MODAL_OPEN_FILE && !open_file_list.empty()) {
                    open_file_selected = std::clamp(open_file_selected - (int)ev.wheel.y, 0, (int)open_file_list.size() - 1);
                } else if (pointIn(mx, my, R_X, mem_y, R_W, mem_h)) {
                    mem_scroll_row -= (int)ev.wheel.y * 4;
                    mem_scroll_row = std::clamp(mem_scroll_row, 0, std::max(0, 4096 - mem_vis_rows));
                } else if (pointIn(mx, my, R_X, io_y, R_W, io_h)) {
                    io_scroll_row -= (int)ev.wheel.y * 2;
                    io_scroll_row = std::clamp(io_scroll_row, 0, std::max(0, 16 - io_vis_rows));
                } else if (pointIn(mx, my, L_X, tbl_y, L_W, tbl_h)) {
                    asm_tbl_scroll_row -= (int)ev.wheel.y * 3;
                    asm_tbl_scroll_row = std::clamp(asm_tbl_scroll_row, 0, std::max(0, (int)cpu.asm_rows.size() - asm_vis_rows));
                } else if (max_sy > 0.0f || max_sx > 0.0f) {
                    ws_scroll_y = std::clamp(ws_scroll_y - ev.wheel.y * 48.0f, 0.0f, max_sy);
                    ws_scroll_x = std::clamp(ws_scroll_x - ev.wheel.x * 48.0f, 0.0f, max_sx);
                }
            } else if (ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN && ev.button.button == SDL_BUTTON_LEFT) {
                float mx = ev.button.x, my = ev.button.y;

                if (modal != MODAL_NONE) {
                    if (pointIn(mx, my, mod_ok_x, mod_btn_y, mod_btn_w, mod_btn_h)) {
                        confirmModal();
                    } else if (pointIn(mx, my, mod_can_x, mod_btn_y, mod_btn_w, mod_btn_h)) {
                        modal = MODAL_NONE;
                        editor_focused = true;
                    } else if (modal == MODAL_OPEN_FILE) {
                        float list_y0 = mod_y + 52.0f * z;
                        float item_h  = 22.0f * z;
                        for (size_t i = 0; i < open_file_list.size() && (int)i < 6; i++) {
                            float iy = list_y0 + (float)i * item_h;
                            if (pointIn(mx, my, mod_inp_x, iy, mod_inp_w, item_h)) {
                                open_file_selected = (int)i;
                                if (ev.button.clicks >= 2) confirmModal();
                                break;
                            }
                        }
                    }
                    continue;
                }

                if (editing_asm_row >= 0) commitAsmTableEdit(false);

                editor_focused = false;
                start_from_focused = false;
                conv_focus = 0;
                range_focus = 0;
                selected_mem_addr = -1;
                selected_io_addr = -1;

                // Range toggle & start/end boxes (top-right)
                if (pointIn(mx, my, rng_tog_x, rng_row_y, rng_tog_w, rng_h)) {
                    cfg.range_mode = (cfg.range_mode == 0) ? 1 : 0;
                    syncRangeStringsFromCfg();
                    saveAppSettings(cfg);
                    continue;
                }
                if (pointIn(mx, my, rng_start_x, rng_row_y, rng_box_w, rng_h)) {
                    range_focus = 1;
                    continue;
                }
                if (pointIn(mx, my, rng_end_x, rng_row_y, rng_box_w, rng_h)) {
                    range_focus = 2;
                    continue;
                }

                if (pointIn(mx, my, L_X, 28.0f * z + oy, 82.0f * z, 22.0f * z)) active_tab = 0;
                if (pointIn(mx, my, L_X + 86.0f * z, 28.0f * z + oy, 98.0f * z, 22.0f * z)) active_tab = 1;

                if (pointIn(mx, my, L_X, ed_top, L_W, ed_h)) {
                    editor_focused = true;
                    auto& lines = activeLines();
                    int clicked_line = (int)((my - (ed_top + 6.0f * z)) / (17.0f * z));
                    int& cl = activeLinePtr();
                    int& cc = activeColPtr();
                    cl = std::clamp(clicked_line, 0, std::max(0, (int)lines.size() - 1));
                    int best_col = 0;
                    float best_dist = 1e9f;
                    for (int c = 0; c <= (int)lines[cl].size(); c++) {
                        float cx_pos = L_X + 10.0f * z + g_font.measureWidth(lines[cl].substr(0, c), true);
                        float d = std::fabs(mx - cx_pos);
                        if (d < best_dist) { best_dist = d; best_col = c; }
                    }
                    cc = best_col;
                    clearSelection();
                }

                if (pointIn(mx, my, L_X + L_W - 110.0f * z, asm_btn_y, 110.0f * z, asm_btn_h)) {
                    runActiveBuild();
                }

                float mnem_x = L_X + 1.0f + col_w[0] + col_w[1] + col_w[2];
                float mnem_w = col_w[3];
                if (pointIn(mx, my, mnem_x, tbl_y + hdr_h, mnem_w, tbl_h - hdr_h)) {
                    int r_rel = (int)((my - (tbl_y + hdr_h)) / row_h);
                    int r_idx = asm_tbl_scroll_row + r_rel;
                    if (r_idx >= 0 && r_idx < (int)cpu.asm_rows.size() && ev.button.clicks >= 2) {
                        editing_asm_row = r_idx;
                        asm_edit_buf.clear();
                    }
                }

                if (pointIn(mx, my, C_X, int_y + 16.0f * z, C_W, 16.0f * z)) {
                    int idx = std::clamp((int)((mx - C_X) / int_w), 0, 6);
                    if (idx == 0) cpu.sod ^= 1;
                    else if (idx == 1) cpu.sid ^= 1;
                    else if (idx == 2) cpu.intr ^= 1;
                    else if (idx == 3) cpu.trap ^= 1;
                    else if (idx == 4) cpu.r75 ^= 1;
                    else if (idx == 5) cpu.r65 ^= 1;
                    else if (idx == 6) cpu.r55 ^= 1;
                }

                if (pointIn(mx, my, C_X + C_W - 54.0f * z, start_y, 54.0f * z, 20.0f * z)) {
                    start_from_focused = true;
                }

                if (!step_mode_active) {
                    if (pointIn(mx, my, C_X, btns_y, btn2_w, 24.0f * z)) {
                        if (cpu.halted) runActiveBuild();
                        auto_run_active = true;
                    }
                    if (pointIn(mx, my, C_X + btn2_w + 8.0f * z, btns_y, btn2_w, 24.0f * z)) {
                        auto_run_active = false;
                        step_mode_active = true;
                        if (cpu.halted) runActiveBuild();
                    }
                } else {
                    if (pointIn(mx, my, C_X, btns_y, btn3_w, 24.0f * z)) {
                        cpu.stepBackward();
                    }
                    if (pointIn(mx, my, C_X + btn3_w + 8.0f * z, btns_y, btn3_w, 24.0f * z)) {
                        cpu.halted = true;
                        step_mode_active = false;
                    }
                    if (pointIn(mx, my, C_X + (btn3_w + 8.0f * z) * 2.0f, btns_y, btn3_w, 24.0f * z)) {
                        bool more = cpu.stepForward();
                        if (!more || cpu.halted) step_mode_active = false;
                    }
                }

                if (pointIn(mx, my, C_X, cv_y + 16.0f * z, r_name_w, 16.0f * z)) conv_focus = 1;
                if (pointIn(mx, my, C_X + r_name_w, cv_y + 16.0f * z, r_val_w, 16.0f * z)) conv_focus = 2;
                if (pointIn(mx, my, C_X + r_name_w + r_val_w, cv_y + 16.0f * z, r_bit_w * 8.0f, 16.0f * z)) {
                    int bit = 7 - std::clamp((int)((mx - (C_X + r_name_w + r_val_w)) / r_bit_w), 0, 7);
                    uint8_t val = (uint8_t)std::strtoul(conv_hex.c_str(), nullptr, 16);
                    val ^= (1 << bit);
                    conv_hex = hex8(val);
                    conv_dec = std::to_string(val);
                }

                if (pointIn(mx, my, R_X + 6.0f * z, radio_y0, R_W - 10.0f * z, 16.0f * z)) mem_view_mode = 0;
                if (pointIn(mx, my, R_X + 6.0f * z, radio_y0 + 17.0f * z, R_W - 10.0f * z, 16.0f * z)) mem_view_mode = 1;
                if (pointIn(mx, my, R_X + 6.0f * z, radio_y0 + 34.0f * z, R_W - 10.0f * z, 16.0f * z)) mem_view_mode = 2;

                if (pointIn(mx, my, R_X + 1.0f, mem_y + hdr_h, m_adr_w + m_cell_w * 16.0f, mem_vis_rows * mem_row_h)) {
                    int col = std::clamp((int)((mx - (R_X + 1.0f + m_adr_w)) / m_cell_w), 0, 15);
                    int row = std::clamp((int)((my - (mem_y + hdr_h)) / mem_row_h), 0, mem_vis_rows - 1);
                    selected_mem_addr = ((mem_scroll_row + row) * 16 + col) & 0xFFFF;
                    mem_edit_buf.clear();
                }

                if (pointIn(mx, my, R_X + 1.0f + io_adr_w, io_y + hdr_h, io_cell_w * 16.0f, io_vis_rows * io_row_h)) {
                    int col = std::clamp((int)((mx - (R_X + 1.0f + io_adr_w)) / io_cell_w), 0, 15);
                    int row = std::clamp((int)((my - (io_y + hdr_h)) / io_row_h), 0, io_vis_rows - 1);
                    selected_io_addr = ((io_scroll_row + row) * 16 + col) & 0xFF;
                    io_edit_buf.clear();
                } else if (pointIn(mx, my, R_X + R_W - 13.0f * z, io_y + hdr_h, 12.0f * z, io_vis_rows * io_row_h)) {
                    float rel = (my - (io_y + hdr_h)) / (io_vis_rows * io_row_h);
                    io_scroll_row = std::clamp((int)(rel * (16 - io_vis_rows + 1)), 0, std::max(0, 16 - io_vis_rows));
                }
            } else if (ev.type == SDL_EVENT_TEXT_INPUT) {
                std::string t = ev.text.text;
                if (modal == MODAL_SAVE_AS || modal == MODAL_CHANGE_FOLDER) {
                    for (char c : t) {
                        if (c >= 32 && c < 127 && modal_input.size() < 120) {
                            modal_input.push_back(c);
                        }
                    }
                    continue;
                }

                if (editing_asm_row >= 0) {
                    asm_edit_buf += t;
                } else if (range_focus == 1) {
                    int max_chars = (cfg.range_mode == 0) ? 4 : 2;
                    for (char c : t) {
                        if (std::isxdigit((unsigned char)c) && (int)range_start_str.size() < max_chars) {
                            range_start_str.push_back((char)std::toupper((unsigned char)c));
                        }
                    }
                    applyRangeInputsToCfg();
                } else if (range_focus == 2) {
                    int max_chars = (cfg.range_mode == 0) ? 4 : 2;
                    for (char c : t) {
                        if (std::isxdigit((unsigned char)c) && (int)range_end_str.size() < max_chars) {
                            range_end_str.push_back((char)std::toupper((unsigned char)c));
                        }
                    }
                    applyRangeInputsToCfg();
                } else if (editor_focused) {
                    insertTextAtCursor(t);
                } else if (start_from_focused) {
                    for (char c : t) {
                        if (std::isxdigit((unsigned char)c) && start_from_str.size() < 4)
                            start_from_str.push_back((char)std::toupper((unsigned char)c));
                    }
                } else if (conv_focus == 1) {
                    for (char c : t) {
                        if (std::isxdigit((unsigned char)c) && conv_hex.size() < 8) {
                            conv_hex.push_back((char)std::toupper((unsigned char)c));
                        }
                    }
                    syncConverterFromHex();
                } else if (conv_focus == 2) {
                    for (char c : t) {
                        if (std::isdigit((unsigned char)c) && conv_dec.size() < 10) {
                            conv_dec.push_back(c);
                        }
                    }
                    syncConverterFromDec();
                } else if (selected_mem_addr >= 0 && selected_mem_addr < 65536) {
                    for (char c : t) {
                        if (std::isxdigit((unsigned char)c)) {
                            mem_edit_buf.push_back((char)std::toupper((unsigned char)c));
                            if (mem_edit_buf.size() == 2) {
                                cpu.mem[selected_mem_addr] = (uint8_t)std::strtoul(mem_edit_buf.c_str(), nullptr, 16);
                                mem_edit_buf.clear();
                                selected_mem_addr = (selected_mem_addr + 1) & 0xFFFF;
                            }
                        }
                    }
                } else if (selected_io_addr >= 0 && selected_io_addr < 256) {
                    for (char c : t) {
                        if (std::isxdigit((unsigned char)c)) {
                            io_edit_buf.push_back((char)std::toupper((unsigned char)c));
                            if (io_edit_buf.size() == 2) {
                                cpu.io[selected_io_addr] = (uint8_t)std::strtoul(io_edit_buf.c_str(), nullptr, 16);
                                io_edit_buf.clear();
                                selected_io_addr = (selected_io_addr + 1) & 0xFF;
                            }
                        }
                    }
                }
            } else if (ev.type == SDL_EVENT_KEY_DOWN) {
                SDL_Keycode k = ev.key.key;
                bool ctrl_or_cmd = (ev.key.mod & (SDL_KMOD_CTRL | SDL_KMOD_GUI)) != 0;

                // Zoom controls: Ctrl/Cmd + (+) / (-) / 0
                if (ctrl_or_cmd && (k == SDLK_EQUALS || k == SDLK_KP_PLUS || k == SDLK_PLUS)) {
                    g_font.setZoom(g_font.zoom + 0.1f);
                    cfg.zoom = g_font.zoom;
                    saveAppSettings(cfg);
                    continue;
                }
                if (ctrl_or_cmd && (k == SDLK_MINUS || k == SDLK_KP_MINUS)) {
                    g_font.setZoom(g_font.zoom - 0.1f);
                    cfg.zoom = g_font.zoom;
                    saveAppSettings(cfg);
                    continue;
                }
                if (ctrl_or_cmd && k == SDLK_0) {
                    g_font.setZoom(1.0f);
                    cfg.zoom = g_font.zoom;
                    saveAppSettings(cfg);
                    continue;
                }

                // File & Folder shortcuts: Ctrl/Cmd + S, O, F
                if (ctrl_or_cmd && k == SDLK_S) {
                    modal = MODAL_SAVE_AS;
                    modal_input.clear();
                    continue;
                }
                if (ctrl_or_cmd && k == SDLK_O) {
                    open_file_list = listAsmFiles(cfg.saves_folder);
                    open_file_selected = 0;
                    modal = MODAL_OPEN_FILE;
                    continue;
                }
                if (ctrl_or_cmd && k == SDLK_F) {
                    modal = MODAL_CHANGE_FOLDER;
                    modal_input = cfg.saves_folder;
                    continue;
                }

                if (modal != MODAL_NONE) {
                    if (k == SDLK_ESCAPE) {
                        modal = MODAL_NONE;
                        editor_focused = true;
                    } else if (k == SDLK_RETURN || k == SDLK_KP_ENTER) {
                        confirmModal();
                    } else if (k == SDLK_BACKSPACE && modal != MODAL_OPEN_FILE && !modal_input.empty()) {
                        modal_input.pop_back();
                    } else if (modal == MODAL_OPEN_FILE && !open_file_list.empty()) {
                        if (k == SDLK_DOWN) {
                            open_file_selected = (open_file_selected + 1) % (int)open_file_list.size();
                        } else if (k == SDLK_UP) {
                            open_file_selected = (open_file_selected - 1 + (int)open_file_list.size()) % (int)open_file_list.size();
                        }
                    }
                    continue;
                }

                if (editing_asm_row >= 0) {
                    if (k == SDLK_RETURN || k == SDLK_KP_ENTER) commitAsmTableEdit(true);
                    else if (k == SDLK_ESCAPE) { editing_asm_row = -1; asm_edit_buf.clear(); }
                    else if (k == SDLK_BACKSPACE && !asm_edit_buf.empty()) asm_edit_buf.pop_back();
                } else if (range_focus == 1 && k == SDLK_BACKSPACE) {
                    if (!range_start_str.empty()) range_start_str.pop_back();
                    applyRangeInputsToCfg();
                } else if (range_focus == 2 && k == SDLK_BACKSPACE) {
                    if (!range_end_str.empty()) range_end_str.pop_back();
                    applyRangeInputsToCfg();
                } else if (editor_focused) {
                    auto& lines = activeLines();
                    int& cl = activeLinePtr();
                    int& cc = activeColPtr();
                    cl = std::clamp(cl, 0, std::max(0, (int)lines.size() - 1));
                    cc = std::clamp(cc, 0, (int)lines[cl].size());

                    if (ctrl_or_cmd && k == SDLK_A) selectAllEditor();
                    else if (ctrl_or_cmd && k == SDLK_C) {
                        std::string sel = getSelectedText();
                        if (!sel.empty()) SDL_SetClipboardText(sel.c_str());
                    } else if (ctrl_or_cmd && k == SDLK_X) {
                        std::string sel = getSelectedText();
                        if (!sel.empty()) { SDL_SetClipboardText(sel.c_str()); deleteSelection(); }
                    } else if (ctrl_or_cmd && k == SDLK_V) {
                        if (SDL_HasClipboardText()) {
                            char* clip = SDL_GetClipboardText();
                            if (clip) { insertTextAtCursor(clip); SDL_free(clip); }
                        }
                    } else if (k == SDLK_DELETE) {
                        if (!deleteSelection()) {
                            if (cc < (int)lines[cl].size()) lines[cl].erase(cc, 1);
                            else if (cl + 1 < (int)lines.size()) {
                                lines[cl] += lines[cl + 1];
                                lines.erase(lines.begin() + cl + 1);
                            }
                        }
                    } else if (k == SDLK_BACKSPACE) {
                        if (!deleteSelection()) {
                            if (cc > 0) { lines[cl].erase(cc - 1, 1); cc--; }
                            else if (cl > 0) {
                                cc = (int)lines[cl - 1].size();
                                lines[cl - 1] += lines[cl];
                                lines.erase(lines.begin() + cl);
                                cl--;
                            }
                        }
                    } else if (k == SDLK_RETURN || k == SDLK_KP_ENTER) {
                        deleteSelection();
                        std::string tail = lines[cl].substr(cc);
                        lines[cl].erase(cc);
                        lines.insert(lines.begin() + cl + 1, tail);
                        cl++; cc = 0;
                    } else if (k == SDLK_HOME) { clearSelection(); cc = 0; }
                    else if (k == SDLK_END)  { clearSelection(); cc = (int)lines[cl].size(); }
                    else if (k == SDLK_UP && cl > 0) { clearSelection(); cl--; cc = std::min(cc, (int)lines[cl].size()); }
                    else if (k == SDLK_DOWN && cl + 1 < (int)lines.size()) { clearSelection(); cl++; cc = std::min(cc, (int)lines[cl].size()); }
                    else if (k == SDLK_LEFT && cc > 0) { clearSelection(); cc--; }
                    else if (k == SDLK_RIGHT && cc < (int)lines[cl].size()) { clearSelection(); cc++; }
                } else if (start_from_focused && k == SDLK_BACKSPACE && !start_from_str.empty()) {
                    start_from_str.pop_back();
                } else if (conv_focus == 1 && k == SDLK_BACKSPACE) {
                    if (!conv_hex.empty()) conv_hex.pop_back();
                    syncConverterFromHex();
                } else if (conv_focus == 2 && k == SDLK_BACKSPACE) {
                    if (!conv_dec.empty()) conv_dec.pop_back();
                    syncConverterFromDec();
                } else if (selected_mem_addr >= 0 && selected_mem_addr < 65536) {
                    if (k == SDLK_DELETE || k == SDLK_BACKSPACE) {
                        if (!mem_edit_buf.empty()) mem_edit_buf.pop_back();
                        else cpu.mem[selected_mem_addr] = 0;
                    } else if (k == SDLK_RETURN || k == SDLK_KP_ENTER) {
                        if (!mem_edit_buf.empty()) {
                            cpu.mem[selected_mem_addr] = (uint8_t)std::strtoul(mem_edit_buf.c_str(), nullptr, 16);
                            mem_edit_buf.clear();
                        }
                        selected_mem_addr = -1;
                    }
                } else if (selected_io_addr >= 0 && selected_io_addr < 256) {
                    if (k == SDLK_DELETE || k == SDLK_BACKSPACE) {
                        if (!io_edit_buf.empty()) io_edit_buf.pop_back();
                        else cpu.io[selected_io_addr] = 0;
                    } else if (k == SDLK_RETURN || k == SDLK_KP_ENTER) {
                        if (!io_edit_buf.empty()) {
                            cpu.io[selected_io_addr] = (uint8_t)std::strtoul(io_edit_buf.c_str(), nullptr, 16);
                            io_edit_buf.clear();
                        }
                        selected_io_addr = -1;
                    }
                } else if (k == SDLK_F5) {
                    runActiveBuild();
                }
            }
        }

        // ====================================================================
        // RENDER FRAME
        // ====================================================================
        fillRect(ren, 0, 0, (float)win_w, (float)win_h, COL_BG);

        // ---------------- LEFT COLUMN ----------------
        drawText(L_X, 8.0f * z + oy, "8085 Assembly Language Editor");

        drawBevelBox(ren, L_X, (active_tab == 0 ? 26.0f : 28.0f) * z + oy, 82.0f * z, (active_tab == 0 ? 24.0f : 22.0f) * z, COL_BG, false);
        drawTextCentered(L_X, 27.0f * z + oy, 82.0f * z, 22.0f * z, "Assembler");
        drawBevelBox(ren, L_X + 86.0f * z, (active_tab == 1 ? 26.0f : 28.0f) * z + oy, 98.0f * z, (active_tab == 1 ? 24.0f : 22.0f) * z, COL_BG, false);
        drawTextCentered(L_X + 86.0f * z, 27.0f * z + oy, 98.0f * z, 22.0f * z, "Disassembler");

        drawBevelBox(ren, L_X, ed_top, L_W, ed_h, COL_WHITE, true);
        {
            auto& lines = activeLines();
            int& cl = activeLinePtr();
            int& cc = activeColPtr();
            int l1 = 0, c1 = 0, l2 = 0, c2 = 0;
            bool has_s = getNormalizedSelection(l1, c1, l2, c2);
            float ed_line_h = 17.0f * z;
            int max_ed_lines = std::max(3, (int)((ed_h - 10.0f * z) / ed_line_h));

            for (size_t i = 0; i < lines.size() && (int)i < max_ed_lines; i++) {
                float ly = ed_top + 6.0f * z + i * ed_line_h;
                int row_i = (int)i;
                if (has_s && row_i >= l1 && row_i <= l2) {
                    int s_col = (row_i == l1) ? c1 : 0;
                    int e_col = (row_i == l2) ? c2 : (int)lines[i].size();
                    if (e_col > s_col) {
                        float sx = L_X + 10.0f * z + g_font.measureWidth(lines[i].substr(0, s_col), true);
                        float sw = g_font.measureWidth(lines[i].substr(s_col, e_col - s_col), true);
                        fillRect(ren, sx, ly - 1.0f * z, std::max(2.0f, sw), 16.0f * z, COL_SEL_BG);
                    }
                }
                drawText(L_X + 10.0f * z, ly, lines[i], COL_BLACK, true);
            }

            if (active_tab == 1) {
                drawText(L_X + 10.0f * z, ed_top + ed_h - 20.0f * z, "Hex or space-separated 8-bit binary -> Disassemble", COL_GRAY_DARK, false);
            }

            if (editor_focused && (SDL_GetTicks() / 500) % 2 == 0) {
                int vis_cl = std::min(cl, max_ed_lines - 1);
                float cx = L_X + 10.0f * z + g_font.measureWidth(lines[cl].substr(0, cc), true);
                float cy = ed_top + 5.0f * z + vis_cl * ed_line_h;
                setColor(ren, COL_BLACK);
                SDL_RenderLine(ren, cx, cy, cx, cy + 14.0f * z);
            }
        }

        drawBevelBox(ren, L_X + L_W - 110.0f * z, asm_btn_y, 110.0f * z, asm_btn_h, COL_GRAY_LITE, false);
        drawTextCentered(L_X + L_W - 110.0f * z, asm_btn_y, 110.0f * z, asm_btn_h, active_tab == 0 ? "Assemble" : "Disassemble");

        drawBevelBox(ren, L_X, tbl_y, L_W, tbl_h, COL_ASM_GREEN, true);
        const char* col_h[8] = {"*", "Address", "Label", "Mnemonics", "Hexcode", "Bytes", "M-Cycles", "T-States"};

        float cx = L_X + 1.0f;
        for (int c = 0; c < 8; c++) {
            drawBevelBox(ren, cx, tbl_y + 1.0f, col_w[c], hdr_h, COL_GRAY_LITE, false);
            drawTextCentered(cx, tbl_y + 1.0f, col_w[c], hdr_h, col_h[c]);
            cx += col_w[c];
        }

        for (int r = 0; r < asm_vis_rows; r++) {
            int data_idx = asm_tbl_scroll_row + r;
            float ry = tbl_y + hdr_h + r * row_h;
            cx = L_X + 1.0f;
            bool has_row = (data_idx < (int)cpu.asm_rows.size());
            const AsmRow* ar = has_row ? &cpu.asm_rows[data_idx] : nullptr;
            bool is_pc = (ar && ar->addr == cpu.PC);
            bool is_editing_this = (data_idx == editing_asm_row);

            for (int c = 0; c < 8; c++) {
                if (c == 3 && is_editing_this) {
                    fillRect(ren, cx, ry, col_w[c], row_h, COL_WHITE);
                } else if (c == 3 && ar && ar->edited) {
                    fillRect(ren, cx, ry, col_w[c], row_h, Color{215, 235, 195, 255});
                }
                drawRect(ren, cx, ry, col_w[c], row_h, COL_GRAY_DARK);

                if (c == 3 && is_editing_this) {
                    drawText(cx + 6.0f * z, ry + 2.0f * z, asm_edit_buf, COL_BLACK, true);
                } else if (ar) {
                    if (c == 0 && is_pc) drawTextCentered(cx, ry, col_w[c], row_h, ">", COL_RED_TXT, true);
                    else if (c == 1) drawTextCentered(cx, ry, col_w[c], row_h, hex16(ar->addr), COL_BLACK, true);
                    else if (c == 2) drawTextCentered(cx, ry, col_w[c], row_h, ar->label, COL_BLACK, true);
                    else if (c == 3 && ar->is_head) drawTextCentered(cx, ry, col_w[c], row_h, ar->mnemonic, COL_BLACK, true);
                    else if (c == 4) drawTextCentered(cx, ry, col_w[c], row_h, hex8(ar->hexcode), COL_BLACK, true);
                    else if (c == 5 && ar->is_head) drawTextCentered(cx, ry, col_w[c], row_h, std::to_string(ar->bytes), COL_BLACK, true);
                    else if (c == 6 && ar->is_head) drawTextCentered(cx, ry, col_w[c], row_h, std::to_string(ar->mcycles), COL_BLACK, true);
                    else if (c == 7 && ar->is_head) drawTextCentered(cx, ry, col_w[c], row_h, std::to_string(ar->tstates), COL_BLACK, true);
                }
                cx += col_w[c];
            }
        }
        drawBevelBox(ren, L_X + L_W - 13.0f * z, tbl_y + hdr_h, 12.0f * z, asm_vis_rows * row_h, COL_GRAY_LITE, false);

        std::string footer_txt = status_banner.empty()
            ? ("Folder: " + cfg.saves_folder + "  |  Ctrl/Cmd+S Save  Ctrl/Cmd+O Open  Ctrl/Cmd+F Folder")
            : status_banner;
        drawText(L_X, bottom_limit + 4.0f * z, footer_txt);

        // ---------------- CENTER COLUMN ----------------
        drawText(C_X, 8.0f * z + oy, "Registers :");

        drawBevelBox(ren, C_X, reg_y, r_name_w, row_h, COL_REG_HDR, false);
        drawTextCentered(C_X, reg_y, r_name_w, row_h, "Register");
        drawBevelBox(ren, C_X + r_name_w, reg_y, r_val_w, row_h, COL_REG_HDR, false);
        drawTextCentered(C_X + r_name_w, reg_y, r_val_w, row_h, "Value");
        for (int b = 0; b < 8; b++) {
            float bx = C_X + r_name_w + r_val_w + b * r_bit_w;
            drawBevelBox(ren, bx, reg_y, r_bit_w, row_h, COL_REG_HDR, false);
            drawTextCentered(bx, reg_y, r_bit_w, row_h, std::to_string(7 - b), COL_BLACK, true);
        }

        struct RegEntry { const char* name; uint8_t val; };
        RegEntry regs[8] = {
            {"Accumulator", cpu.A}, {"Register B", cpu.B}, {"Register C", cpu.C}, {"Register D", cpu.D},
            {"Register E", cpu.E},  {"Register H", cpu.H}, {"Register L", cpu.L}, {"Memory(M)", cpu.M()}
        };
        for (int i = 0; i < 8; i++) {
            float ry = reg_y + row_h + i * row_h;
            fillRect(ren, C_X, ry, C_W, row_h, COL_REG_ROW);
            drawRect(ren, C_X, ry, r_name_w, row_h, COL_GRAY_DARK);
            drawTextCentered(C_X, ry, r_name_w, row_h, regs[i].name);
            drawRect(ren, C_X + r_name_w, ry, r_val_w, row_h, COL_GRAY_DARK);
            drawTextCentered(C_X + r_name_w, ry, r_val_w, row_h, hex8(regs[i].val), COL_BLACK, true);
            for (int b = 0; b < 8; b++) {
                float bx = C_X + r_name_w + r_val_w + b * r_bit_w;
                drawRect(ren, bx, ry, r_bit_w, row_h, COL_GRAY_DARK);
                int bit = (regs[i].val >> (7 - b)) & 1;
                drawTextCentered(bx, ry, r_bit_w, row_h, std::to_string(bit), COL_BLACK, true);
            }
        }

        const char* flg_hdr[8] = {"S", "Z", "*", "AC", "*", "P", "*", "CY"};
        drawBevelBox(ren, C_X, flg_y, r_name_w, row_h, COL_REG_HDR, false);
        drawTextCentered(C_X, flg_y, r_name_w, row_h, "Register");
        drawBevelBox(ren, C_X + r_name_w, flg_y, r_val_w, row_h, COL_REG_HDR, false);
        drawTextCentered(C_X + r_name_w, flg_y, r_val_w, row_h, "Value");
        for (int b = 0; b < 8; b++) {
            float bx = C_X + r_name_w + r_val_w + b * r_bit_w;
            drawBevelBox(ren, bx, flg_y, r_bit_w, row_h, COL_REG_HDR, false);
            drawTextCentered(bx, flg_y, r_bit_w, row_h, flg_hdr[b]);
        }
        fillRect(ren, C_X, flg_y + row_h, C_W, row_h, COL_FLAG_ROW);
        drawRect(ren, C_X, flg_y + row_h, r_name_w, row_h, COL_GRAY_DARK);
        drawTextCentered(C_X, flg_y + row_h, r_name_w, row_h, "Flag Register");
        drawRect(ren, C_X + r_name_w, flg_y + row_h, r_val_w, row_h, COL_GRAY_DARK);
        drawTextCentered(C_X + r_name_w, flg_y + row_h, r_val_w, row_h, hex8(cpu.F), COL_BLACK, true);
        for (int b = 0; b < 8; b++) {
            float bx = C_X + r_name_w + r_val_w + b * r_bit_w;
            drawRect(ren, bx, flg_y + row_h, r_bit_w, row_h, COL_GRAY_DARK);
            int bit = (cpu.F >> (7 - b)) & 1;
            drawTextCentered(bx, flg_y + row_h, r_bit_w, row_h, std::to_string(bit), COL_BLACK, true);
        }

        float p_col1 = C_W * 0.53f, p_col2 = C_W - p_col1;
        drawBevelBox(ren, C_X, ptr_y, p_col1, row_h, COL_REG_HDR, false);
        drawTextCentered(C_X, ptr_y, p_col1, row_h, "Type");
        drawBevelBox(ren, C_X + p_col1, ptr_y, p_col2, row_h, COL_REG_HDR, false);
        drawTextCentered(C_X + p_col1, ptr_y, p_col2, row_h, "Value");

        struct PtrEntry { const char* label; std::string val; };
        PtrEntry ptrs[6] = {
            {"Stack Pointer(SP)", hex16(cpu.SP)},
            {"Memory Pointer (HL)", hex16(cpu.HL())},
            {"Program Status Word(PSW)", hex16(cpu.PSW())},
            {"Program Counter(PC)", hex16(cpu.PC)},
            {"Clock Cycle Counter", std::to_string(cpu.cycles)},
            {"Instruction Counter", std::to_string(cpu.inst_count)}
        };
        for (int i = 0; i < 6; i++) {
            float py = ptr_y + row_h + i * row_h;
            fillRect(ren, C_X, py, C_W, row_h, COL_PTR_ROW);
            drawRect(ren, C_X, py, p_col1, row_h, COL_GRAY_DARK);
            drawTextCentered(C_X, py, p_col1, row_h, ptrs[i].label);
            drawRect(ren, C_X + p_col1, py, p_col2, row_h, COL_GRAY_DARK);
            drawTextCentered(C_X + p_col1, py, p_col2, row_h, ptrs[i].val, COL_BLACK, true);
        }

        const char* int_names[7] = {"SOD", "SID", "INTR", "TRAP", "R7.5", "R6.5", "R5.5"};
        uint8_t int_vals[7] = {cpu.sod, cpu.sid, cpu.intr, cpu.trap, cpu.r75, cpu.r65, cpu.r55};
        for (int i = 0; i < 7; i++) {
            float ix = C_X + i * int_w;
            drawBevelBox(ren, ix, int_y, int_w, 16.0f * z, COL_REG_HDR, false);
            drawTextCentered(ix, int_y, int_w, 16.0f * z, int_names[i]);
            fillRect(ren, ix, int_y + 16.0f * z, int_w, 16.0f * z, COL_INT_ON);
            drawRect(ren, ix, int_y + 16.0f * z, int_w, 16.0f * z, COL_GRAY_DARK);
            drawTextCentered(ix, int_y + 16.0f * z, int_w, 16.0f * z, std::to_string(int_vals[i]), COL_BLACK, true);
        }

        drawText(C_X, sim_y + 7.0f * z, "For SIM instruction");
        const char* sim_hdr[8] = {"SOD", "SDE", "*", "R7.5", "MSE", "M7.5", "M6.5", "M5.5"};
        float sr_x = C_X + C_W * 0.31f, sr_w = (C_W - C_W * 0.31f) / 8.0f;
        for (int b = 0; b < 8; b++) {
            float bx = sr_x + b * sr_w;
            drawBevelBox(ren, bx, sim_y, sr_w, 15.0f * z, COL_REG_HDR, false);
            drawTextCentered(bx, sim_y, sr_w, 15.0f * z, sim_hdr[b]);
            fillRect(ren, bx, sim_y + 15.0f * z, sr_w, 15.0f * z, COL_GRAY_LITE);
            drawRect(ren, bx, sim_y + 15.0f * z, sr_w, 15.0f * z, COL_GRAY_DARK);
            drawTextCentered(bx, sim_y + 15.0f * z, sr_w, 15.0f * z, std::to_string((cpu.sim_reg >> (7 - b)) & 1), COL_BLACK, true);
        }

        drawText(C_X, rim_y + 7.0f * z, "For RIM instruction");
        const char* rim_hdr[8] = {"SID", "I7.5", "I6.5", "I5.5", "IE", "M7.5", "M6.5", "M5.5"};
        for (int b = 0; b < 8; b++) {
            float bx = sr_x + b * sr_w;
            drawBevelBox(ren, bx, rim_y, sr_w, 15.0f * z, COL_REG_HDR, false);
            drawTextCentered(bx, rim_y, sr_w, 15.0f * z, rim_hdr[b]);
            fillRect(ren, bx, rim_y + 15.0f * z, sr_w, 15.0f * z, COL_GRAY_LITE);
            drawRect(ren, bx, rim_y + 15.0f * z, sr_w, 15.0f * z, COL_GRAY_DARK);
            drawTextCentered(bx, rim_y + 15.0f * z, sr_w, 15.0f * z, std::to_string((cpu.rim_reg >> (7 - b)) & 1), COL_BLACK, true);
        }

        drawText(C_X + C_W - 146.0f * z, start_y + 3.0f * z, "Start From ->");
        drawBevelBox(ren, C_X + C_W - 54.0f * z, start_y, 54.0f * z, 20.0f * z, COL_WHITE, true);
        drawTextCentered(C_X + C_W - 54.0f * z, start_y, 54.0f * z, 20.0f * z, start_from_str, COL_BLACK, true);

        if (!step_mode_active) {
            drawBevelBox(ren, C_X, btns_y, btn2_w, 24.0f * z, auto_run_active ? COL_INT_ON : COL_GRAY_LITE, false);
            drawTextCentered(C_X, btns_y, btn2_w, 24.0f * z, "Run all at once");
            drawBevelBox(ren, C_X + btn2_w + 8.0f * z, btns_y, btn2_w, 24.0f * z, COL_GRAY_LITE, false);
            drawTextCentered(C_X + btn2_w + 8.0f * z, btns_y, btn2_w, 24.0f * z, "Run step by step");
        } else {
            drawBevelBox(ren, C_X, btns_y, btn3_w, 24.0f * z, COL_GRAY_LITE, false);
            drawTextCentered(C_X, btns_y, btn3_w, 24.0f * z, "Backward");
            drawBevelBox(ren, C_X + btn3_w + 8.0f * z, btns_y, btn3_w, 24.0f * z, COL_GRAY_LITE, false);
            drawTextCentered(C_X + btn3_w + 8.0f * z, btns_y, btn3_w, 24.0f * z, "Stop");
            drawBevelBox(ren, C_X + (btn3_w + 8.0f * z) * 2.0f, btns_y, btn3_w, 24.0f * z, COL_GRAY_LITE, false);
            drawTextCentered(C_X + (btn3_w + 8.0f * z) * 2.0f, btns_y, btn3_w, 24.0f * z, "Forward");
        }

        drawText(C_X, conv_lbl_y, "No. Converter Tool :", COL_BLUE_TXT);
        drawBevelBox(ren, C_X, cv_y, r_name_w, 16.0f * z, COL_REG_HDR, false);
        drawTextCentered(C_X, cv_y, r_name_w, 16.0f * z, "Hexadecimal");
        drawBevelBox(ren, C_X + r_name_w, cv_y, r_val_w, 16.0f * z, COL_REG_HDR, false);
        drawTextCentered(C_X + r_name_w, cv_y, r_val_w, 16.0f * z, "Decimal");
        for (int b = 0; b < 8; b++) {
            float bx = C_X + r_name_w + r_val_w + b * r_bit_w;
            drawBevelBox(ren, bx, cv_y, r_bit_w, 16.0f * z, COL_REG_HDR, false);
            drawTextCentered(bx, cv_y, r_bit_w, 16.0f * z, std::to_string(7 - b), COL_BLACK, true);
        }
        fillRect(ren, C_X, cv_y + 16.0f * z, C_W, 16.0f * z, (conv_focus > 0) ? COL_WHITE : COL_REG_ROW);
        drawRect(ren, C_X, cv_y + 16.0f * z, r_name_w, 16.0f * z, (conv_focus == 1) ? COL_BLUE_TXT : COL_GRAY_DARK);
        drawTextCentered(C_X, cv_y + 16.0f * z, r_name_w, 16.0f * z, conv_hex, COL_BLACK, true);
        drawRect(ren, C_X + r_name_w, cv_y + 16.0f * z, r_val_w, 16.0f * z, (conv_focus == 2) ? COL_BLUE_TXT : COL_GRAY_DARK);
        drawTextCentered(C_X + r_name_w, cv_y + 16.0f * z, r_val_w, 16.0f * z, conv_dec, COL_BLACK, true);
        uint8_t cbyte = (uint8_t)std::strtoull(conv_hex.c_str(), nullptr, 16);
        for (int b = 0; b < 8; b++) {
            float bx = C_X + r_name_w + r_val_w + b * r_bit_w;
            drawRect(ren, bx, cv_y + 16.0f * z, r_bit_w, 16.0f * z, COL_GRAY_DARK);
            drawTextCentered(bx, cv_y + 16.0f * z, r_bit_w, 16.0f * z, std::to_string((cbyte >> (7 - b)) & 1), COL_BLACK, true);
        }

        const char* sim_status = auto_run_active ? "Simulate : RUNNING" : (cpu.halted ? "Simulate : HALTED" : "Simulate : READY");
        drawText(C_X, sim_lbl_y, sim_status, COL_RED_TXT);

        // ---------------- RIGHT COLUMN ----------------
        // Toggle left of range selection boxes (MEM vs I/O)
        Color tog_bg = (cfg.range_mode == 0) ? COL_GRAY_LITE : COL_INT_ON;
        drawBevelBox(ren, rng_tog_x, rng_row_y, rng_tog_w, rng_h, tog_bg, false);
        drawTextCentered(rng_tog_x, rng_row_y, rng_tog_w, rng_h, (cfg.range_mode == 0) ? "MEM" : "I/O", COL_BLACK, true);

        drawBevelBox(ren, rng_start_x, rng_row_y, rng_box_w, rng_h, COL_WHITE, true);
        if (range_focus == 1) drawRect(ren, rng_start_x, rng_row_y, rng_box_w, rng_h, COL_BLUE_TXT);
        drawTextCentered(rng_start_x, rng_row_y, rng_box_w, rng_h, range_start_str, COL_BLACK, true);

        drawTextCentered(rng_dash_x, rng_row_y, rng_dash_w, rng_h, "---", COL_BLACK, true);

        drawBevelBox(ren, rng_end_x, rng_row_y, rng_box_w, rng_h, COL_WHITE, true);
        if (range_focus == 2) drawRect(ren, rng_end_x, rng_row_y, rng_box_w, rng_h, COL_BLUE_TXT);
        drawTextCentered(rng_end_x, rng_row_y, rng_box_w, rng_h, range_end_str, COL_BLACK, true);

        std::string mem_hdr_str = "Memory Editor (" + hex16(cfg.mem_start) + "-" + hex16(cfg.mem_end) + ")";
        drawText(R_X, 30.0f * z + oy, mem_hdr_str);
        drawBevelBox(ren, R_X, mem_y, R_W, mem_h, COL_WHITE, true);

        drawBevelBox(ren, R_X + 1.0f, mem_y + 1.0f, m_adr_w, hdr_h, COL_GRAY_LITE, false);
        for (int c = 0; c < 16; c++) {
            float mx = R_X + 1.0f + m_adr_w + c * m_cell_w;
            drawBevelBox(ren, mx, mem_y + 1.0f, m_cell_w, hdr_h, COL_GRAY_LITE, false);
            char hc[2] = {"0123456789ABCDEF"[c], 0};
            drawTextCentered(mx, mem_y + 1.0f, m_cell_w, hdr_h, hc, COL_BLACK, true);
        }

        for (int r = 0; r < mem_vis_rows; r++) {
            int row_idx = mem_scroll_row + r;
            float ry = mem_y + hdr_h + r * mem_row_h;
            drawBevelBox(ren, R_X + 1.0f, ry, m_adr_w, mem_row_h, COL_GRAY_LITE, false);
            drawTextCentered(R_X + 1.0f, ry, m_adr_w, mem_row_h, hex16((uint16_t)((row_idx * 16) & 0xFFFF)), COL_BLACK, true);
            for (int c = 0; c < 16; c++) {
                int addr = (row_idx * 16 + c) & 0xFFFF;
                float mx = R_X + 1.0f + m_adr_w + c * m_cell_w;
                bool is_sel = (addr == selected_mem_addr);
                bool in_rng = (addr >= (int)cfg.mem_start && addr <= (int)cfg.mem_end);
                Color bg = is_sel ? COL_WHITE : (in_rng ? COL_MEM_PINK : COL_GRAY_LITE);
                fillRect(ren, mx, ry, m_cell_w, mem_row_h, bg);
                drawRect(ren, mx, ry, m_cell_w, mem_row_h, is_sel ? COL_BLUE_TXT : COL_GRAY_DARK);

                if (is_sel && !mem_edit_buf.empty()) {
                    drawTextCentered(mx, ry, m_cell_w, mem_row_h, mem_edit_buf, COL_BLUE_TXT, true);
                } else if (mem_view_mode == 0 || cpu.mem[addr] != 0 || is_sel) {
                    drawTextCentered(mx, ry, m_cell_w, mem_row_h, hex8(cpu.mem[addr]), COL_BLACK, true);
                }
            }
        }
        drawBevelBox(ren, R_X + R_W - 13.0f * z, mem_y + hdr_h, 12.0f * z, mem_vis_rows * mem_row_h, COL_GRAY_LITE, false);

        const char* radio_lbl[3] = {
            "Show entire memory content",
            "Show only loaded memory location",
            "Store directly to specified memory location"
        };
        for (int i = 0; i < 3; i++) {
            float ry = radio_y0 + i * 17.0f * z;
            drawRect(ren, R_X + 8.0f * z, ry + 3.0f * z, 10.0f * z, 10.0f * z, COL_GRAY_DARK);
            if (mem_view_mode == i) fillRect(ren, R_X + 11.0f * z, ry + 6.0f * z, 4.0f * z, 4.0f * z, COL_BLACK);
            drawText(R_X + 24.0f * z, ry + 1.0f * z, radio_lbl[i]);
        }

        std::string io_hdr_str = "I/O Port Editor (" + hex8(cfg.io_start) + "-" + hex8(cfg.io_end) + ")";
        drawText(R_X, io_lbl_y, io_hdr_str);
        drawBevelBox(ren, R_X, io_y, R_W, io_h, COL_WHITE, true);
        drawBevelBox(ren, R_X + 1.0f, io_y + 1.0f, io_adr_w, hdr_h, COL_GRAY_LITE, false);
        for (int c = 0; c < 16; c++) {
            float ix = R_X + 1.0f + io_adr_w + c * io_cell_w;
            drawBevelBox(ren, ix, io_y + 1.0f, io_cell_w, hdr_h, COL_GRAY_LITE, false);
            char hc[2] = {"0123456789ABCDEF"[c], 0};
            drawTextCentered(ix, io_y + 1.0f, io_cell_w, hdr_h, hc, COL_BLACK, true);
        }
        for (int r = 0; r < io_vis_rows; r++) {
            int row_idx = io_scroll_row + r;
            float ry = io_y + hdr_h + r * io_row_h;
            drawBevelBox(ren, R_X + 1.0f, ry, io_adr_w, io_row_h, COL_GRAY_LITE, false);
            drawTextCentered(R_X + 1.0f, ry, io_adr_w, io_row_h, hex8((uint8_t)(row_idx * 16)), COL_BLACK, true);
            for (int c = 0; c < 16; c++) {
                int port_addr = (row_idx * 16 + c) & 0xFF;
                float ix = R_X + 1.0f + io_adr_w + c * io_cell_w;
                bool is_sel = (port_addr == selected_io_addr);
                bool in_rng = (port_addr >= (int)cfg.io_start && port_addr <= (int)cfg.io_end);
                Color bg = is_sel ? COL_WHITE : (in_rng ? COL_IO_GREEN : COL_GRAY_LITE);
                fillRect(ren, ix, ry, io_cell_w, io_row_h, bg);
                drawRect(ren, ix, ry, io_cell_w, io_row_h, is_sel ? COL_BLUE_TXT : COL_GRAY_DARK);
                if (is_sel && !io_edit_buf.empty()) {
                    drawTextCentered(ix, ry, io_cell_w, io_row_h, io_edit_buf, COL_BLUE_TXT, true);
                } else {
                    drawTextCentered(ix, ry, io_cell_w, io_row_h, hex8(cpu.io[port_addr]), COL_BLACK, true);
                }
            }
        }
        drawBevelBox(ren, R_X + R_W - 13.0f * z, io_y + hdr_h, 12.0f * z, io_vis_rows * io_row_h, COL_GRAY_LITE, false);
        {
            float sb_track_h = io_vis_rows * io_row_h - 4.0f * z;
            float thumb_h = std::max(20.0f * z, sb_track_h * ((float)io_vis_rows / 16.0f));
            float max_thumb_y = std::max(0.0f, sb_track_h - thumb_h);
            float frac = (16 - io_vis_rows > 0) ? ((float)io_scroll_row / (float)(16 - io_vis_rows)) : 0.0f;
            float thumb_y = io_y + hdr_h + 2.0f * z + frac * max_thumb_y;
            drawBevelBox(ren, R_X + R_W - 12.0f * z, thumb_y, 10.0f * z, thumb_h, COL_GRAY_LITE, false);
        }

        if (max_sy > 0.0f) {
            float v_h = (float)win_h - (max_sx > 0.0f ? 14.0f : 0.0f);
            drawBevelBox(ren, (float)win_w - 14.0f, 0.0f, 14.0f, v_h, COL_GRAY_LITE, true);
            float th = std::max(28.0f, v_h * ((float)win_h / content_h));
            float ty = (ws_scroll_y / max_sy) * (v_h - th);
            drawBevelBox(ren, (float)win_w - 13.0f, ty, 12.0f, th, COL_GRAY_LITE, false);
        }
        if (max_sx > 0.0f) {
            float h_w = (float)win_w - (max_sy > 0.0f ? 14.0f : 0.0f);
            drawBevelBox(ren, 0.0f, (float)win_h - 14.0f, h_w, 14.0f, COL_GRAY_LITE, true);
            float tw = std::max(28.0f, h_w * ((float)win_w / (content_h * 1.8f)));
            float tx = (ws_scroll_x / max_sx) * (h_w - tw);
            drawBevelBox(ren, tx, (float)win_h - 13.0f, tw, 12.0f, COL_GRAY_LITE, false);
        }

        // ---------------- MODAL DIALOGS (Ctrl/Cmd + S, O, F) ----------------
        if (modal != MODAL_NONE) {
            fillRect(ren, 0.0f, 0.0f, (float)win_w, (float)win_h, Color{0, 0, 0, 110});
            drawBevelBox(ren, mod_x, mod_y, mod_w, mod_h, COL_BG, false);

            if (modal == MODAL_SAVE_AS) {
                drawText(mod_inp_x, mod_y + 14.0f * z, "Save Program (.asm)", COL_BLUE_TXT);
                drawText(mod_inp_x, mod_y + 38.0f * z, "Program name (saved in '" + cfg.saves_folder + "'):", COL_BLACK);
                drawBevelBox(ren, mod_inp_x, mod_inp_y, mod_inp_w, mod_inp_h, COL_WHITE, true);
                drawText(mod_inp_x + 8.0f * z, mod_inp_y + 5.0f * z, modal_input, COL_BLACK, true);
                drawBevelBox(ren, mod_ok_x, mod_btn_y, mod_btn_w, mod_btn_h, COL_GRAY_LITE, false);
                drawTextCentered(mod_ok_x, mod_btn_y, mod_btn_w, mod_btn_h, "Save");
            } else if (modal == MODAL_CHANGE_FOLDER) {
                drawText(mod_inp_x, mod_y + 14.0f * z, "Change Save Folder", COL_BLUE_TXT);
                drawText(mod_inp_x, mod_y + 38.0f * z, "Folder name:", COL_BLACK);
                drawBevelBox(ren, mod_inp_x, mod_inp_y, mod_inp_w, mod_inp_h, COL_WHITE, true);
                drawText(mod_inp_x + 8.0f * z, mod_inp_y + 5.0f * z, modal_input, COL_BLACK, true);
                drawBevelBox(ren, mod_ok_x, mod_btn_y, mod_btn_w, mod_btn_h, COL_GRAY_LITE, false);
                drawTextCentered(mod_ok_x, mod_btn_y, mod_btn_w, mod_btn_h, "Change");
            } else if (modal == MODAL_OPEN_FILE) {
                drawText(mod_inp_x, mod_y + 14.0f * z, "Open .asm File (" + cfg.saves_folder + ")", COL_BLUE_TXT);
                float list_y0 = mod_y + 44.0f * z;
                float list_h  = mod_btn_y - list_y0 - 12.0f * z;
                float item_h  = 22.0f * z;
                drawBevelBox(ren, mod_inp_x, list_y0, mod_inp_w, list_h, COL_WHITE, true);

                if (open_file_list.empty()) {
                    drawText(mod_inp_x + 10.0f * z, list_y0 + 8.0f * z, "No .asm files found in '" + cfg.saves_folder + "'", COL_GRAY_DARK, true);
                } else {
                    for (size_t i = 0; i < open_file_list.size() && (int)i < 6; i++) {
                        float iy = list_y0 + 2.0f * z + (float)i * item_h;
                        if ((int)i == open_file_selected) {
                            fillRect(ren, mod_inp_x + 2.0f * z, iy, mod_inp_w - 4.0f * z, item_h, COL_SEL_BG);
                            drawText(mod_inp_x + 10.0f * z, iy + 4.0f * z, open_file_list[i], COL_WHITE, true);
                        } else {
                            drawText(mod_inp_x + 10.0f * z, iy + 4.0f * z, open_file_list[i], COL_BLACK, true);
                        }
                    }
                }
                drawBevelBox(ren, mod_ok_x, mod_btn_y, mod_btn_w, mod_btn_h, COL_GRAY_LITE, false);
                drawTextCentered(mod_ok_x, mod_btn_y, mod_btn_w, mod_btn_h, "Open");
            }

            drawBevelBox(ren, mod_can_x, mod_btn_y, mod_btn_w, mod_btn_h, COL_GRAY_LITE, false);
            drawTextCentered(mod_can_x, mod_btn_y, mod_btn_w, mod_btn_h, "Cancel");
        }

        SDL_RenderPresent(ren);
    }

    g_font.shutdown();
    SDL_DestroyRenderer(ren);
    SDL_DestroyWindow(win);
    SDL_Quit();
    return 0;
}