#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include <asndlib.h>
#include <fat.h>
#include <gccore.h>
#include <malloc.h>
#include <ogc/lwp_watchdog.h>
#include <ogc/lwp.h>
#include <ogc/mutex.h>
#include <ogc/pad.h>
#include <ogc/system.h>
#include <png.h>
#include <unistd.h>
#include <wiiuse/wpad.h>

namespace {

constexpr int kLogicalWidth = 800;
constexpr int kLogicalHeight = 600;
constexpr int kVideoFrames = 901;
constexpr float kVideoFps = 30000.0f / 1001.0f;
constexpr int kVideoWidth = 480;
constexpr int kVideoHeight = 360;
constexpr size_t kRawVideoFrameBytes = 345600;
constexpr int kVideoPngPartFrames = 100;
constexpr int kVideoPngPartCount = (kVideoFrames + kVideoPngPartFrames - 1) / kVideoPngPartFrames;
constexpr int kAudioRate = 44100;
constexpr int kAudioChannels = 2;
constexpr int kAudioBytesPerSample = 2;
constexpr int kClickMilliseconds = 12;
constexpr int kFifoSize = 256 * 1024;
constexpr float kPi = 3.14159265358979323846f;

GXRModeObj *g_videoMode = nullptr;
void *g_framebuffers[2] = {nullptr, nullptr};
void *g_fifo = nullptr;
int g_framebufferIndex = 0;
Mtx44 g_projection;
Mtx g_modelView;

char g_appRoot[256] = "sd:/apps/AmericanDadIntro";
bool g_rootFromArgv = false;

void makeAssetPath(char *out, size_t outSize, const char *relativePath) {
    std::snprintf(out, outSize, "%s/%s", g_appRoot, relativePath);
}

void setAppRootFromArgv(int argc, char **argv) {
    if (argc <= 0 || argv == nullptr || argv[0] == nullptr) {
        return;
    }
    const char *lastSlash = std::strrchr(argv[0], '/');
    const char *lastBackslash = std::strrchr(argv[0], '\\');
    if (lastBackslash != nullptr && (lastSlash == nullptr || lastBackslash > lastSlash)) {
        lastSlash = lastBackslash;
    }
    if (lastSlash == nullptr || lastSlash == argv[0]) {
        return;
    }
    size_t length = static_cast<size_t>(lastSlash - argv[0]);
    if (length >= sizeof(g_appRoot)) {
        return;
    }
    std::memcpy(g_appRoot, argv[0], length);
    g_appRoot[length] = '\0';
    g_rootFromArgv = true;
}

bool assetRootExists(const char *root) {
    char path[384];
    std::snprintf(path, sizeof(path), "%s/assets/floor_clip_82.png", root);
    FILE *file = std::fopen(path, "rb");
    if (file == nullptr) return false;
    std::fclose(file);
    return true;
}

void findAssetRoot() {
    const char *candidates[] = {
        g_appRoot,
        ".",
        "./american_dad_Wii_GCN",
        "sd:/apps/AmericanDadIntro",
        "usb:/apps/AmericanDadIntro"
    };
    for (const char *candidate : candidates) {
        if (assetRootExists(candidate)) {
            std::snprintf(g_appRoot, sizeof(g_appRoot), "%s", candidate);
            return;
        }
    }
    (void)g_rootFromArgv;
}

struct Texture {
    GXTexObj object;
    void *data = nullptr;
    size_t dataSize = 0;
    u16 width = 0;
    u16 height = 0;
    bool loaded = false;

    ~Texture() { clear(); }

    void clear() {
        if (data != nullptr) {
            std::free(data);
            data = nullptr;
        }
        dataSize = 0;
        width = 0;
        height = 0;
        loaded = false;
    }

    bool loadPng(const char *path) {
        clear();
        FILE *file = std::fopen(path, "rb");
        if (file == nullptr) {
            return false;
        }

        png_structp png = png_create_read_struct(PNG_LIBPNG_VER_STRING, nullptr, nullptr, nullptr);
        if (png == nullptr) {
            std::fclose(file);
            return false;
        }
        png_infop info = png_create_info_struct(png);
        if (info == nullptr) {
            png_destroy_read_struct(&png, nullptr, nullptr);
            std::fclose(file);
            return false;
        }
        if (setjmp(png_jmpbuf(png)) != 0) {
            png_destroy_read_struct(&png, &info, nullptr);
            std::fclose(file);
            clear();
            return false;
        }

        png_init_io(png, file);
        png_read_info(png, info);
        png_uint_32 pngWidth = png_get_image_width(png, info);
        png_uint_32 pngHeight = png_get_image_height(png, info);
        int colorType = png_get_color_type(png, info);
        int bitDepth = png_get_bit_depth(png, info);

        if (bitDepth == 16) png_set_strip_16(png);
        if (colorType == PNG_COLOR_TYPE_PALETTE) png_set_palette_to_rgb(png);
        if (colorType == PNG_COLOR_TYPE_GRAY && bitDepth < 8) png_set_expand_gray_1_2_4_to_8(png);
        if (colorType == PNG_COLOR_TYPE_GRAY || colorType == PNG_COLOR_TYPE_GRAY_ALPHA) png_set_gray_to_rgb(png);
        bool hasTransparency = png_get_valid(png, info, PNG_INFO_tRNS) != 0;
        if (hasTransparency) png_set_tRNS_to_alpha(png);
        if (colorType == PNG_COLOR_TYPE_RGBA || colorType == PNG_COLOR_TYPE_GRAY_ALPHA || hasTransparency) {
            png_set_strip_alpha(png);
        }
        png_read_update_info(png, info);

        int channels = png_get_channels(png, info);
        png_size_t rowBytes = png_get_rowbytes(png, info);
        if (pngWidth == 0 || pngHeight == 0 || channels != 3 || pngWidth > 2048 || pngHeight > 2048) {
            png_destroy_read_struct(&png, &info, nullptr);
            std::fclose(file);
            return false;
        }

        std::vector<unsigned char> rowsData(static_cast<size_t>(rowBytes) * pngHeight);
        std::vector<png_bytep> rows(pngHeight);
        for (png_uint_32 y = 0; y < pngHeight; ++y) {
            rows[y] = rowsData.data() + static_cast<size_t>(y) * rowBytes;
        }
        png_read_image(png, rows.data());
        png_read_end(png, nullptr);
        png_destroy_read_struct(&png, &info, nullptr);
        std::fclose(file);

        width = static_cast<u16>(pngWidth);
        height = static_cast<u16>(pngHeight);
        int tiledWidth = (width + 3) & ~3;
        int tiledHeight = (height + 3) & ~3;
        dataSize = static_cast<size_t>(tiledWidth / 4) * static_cast<size_t>(tiledHeight / 4) * 32;
        data = memalign(32, (dataSize + 31) & ~static_cast<size_t>(31));
        if (data == nullptr) {
            clear();
            return false;
        }

        unsigned char *destination = static_cast<unsigned char *>(data);
        for (int tileY = 0; tileY < tiledHeight; tileY += 4) {
            for (int tileX = 0; tileX < tiledWidth; tileX += 4) {
                for (int y = 0; y < 4; ++y) {
                    for (int x = 0; x < 4; ++x) {
                        int sourceX = tileX + x;
                        int sourceY = tileY + y;
                        unsigned char red = 0;
                        unsigned char green = 0;
                        unsigned char blue = 0;
                        if (sourceX < width && sourceY < height) {
                            const unsigned char *pixel = rowsData.data() +
                                static_cast<size_t>(sourceY) * rowBytes + static_cast<size_t>(sourceX) * 3;
                            red = pixel[0];
                            green = pixel[1];
                            blue = pixel[2];
                        }
                        u16 rgb565 = static_cast<u16>(((red >> 3) << 11) |
                                                       ((green >> 2) << 5) |
                                                       (blue >> 3));
                        *destination++ = static_cast<unsigned char>(rgb565 >> 8);
                        *destination++ = static_cast<unsigned char>(rgb565 & 0xff);
                    }
                }
            }
        }

        DCFlushRange(data, dataSize);
        GX_InitTexObj(&object, data, width, height, GX_TF_RGB565, GX_CLAMP, GX_CLAMP, GX_FALSE);
        GX_InitTexObjFilterMode(&object, GX_LINEAR, GX_LINEAR);
        loaded = true;
        return true;
    }

    bool ensureRawRgb565Storage() {
        const size_t expectedSize = kRawVideoFrameBytes;
        if (data != nullptr && dataSize == expectedSize) return true;
        clear();
        dataSize = expectedSize;
        data = memalign(32, dataSize);
        if (data == nullptr) {
            clear();
            return false;
        }
        return true;
    }

    void markRawRgb565Loaded(u16 rawWidth, u16 rawHeight) {
        width = rawWidth;
        height = rawHeight;
        DCFlushRange(data, dataSize);
        GX_InitTexObj(&object, data, width, height, GX_TF_RGB565, GX_CLAMP, GX_CLAMP, GX_FALSE);
        GX_InitTexObjFilterMode(&object, GX_LINEAR, GX_LINEAR);
        loaded = true;
    }

    bool prepareRawRgb565(u16 rawWidth, u16 rawHeight) {
        if (!ensureRawRgb565Storage()) return false;
        markRawRgb565Loaded(rawWidth, rawHeight);
        return true;
    }

    bool loadRawRgb565Data(FILE *file, long offset, u16 rawWidth, u16 rawHeight) {
        if (!ensureRawRgb565Storage()) return false;
        loaded = false;
        if (file == nullptr || std::fseek(file, offset, SEEK_SET) != 0 ||
            std::fread(data, 1, dataSize, file) != dataSize) {
            return false;
        }
        markRawRgb565Loaded(rawWidth, rawHeight);
        return true;
    }

    bool loadRawRgb565(FILE *file, long offset, u16 rawWidth, u16 rawHeight) {
        if (!loadRawRgb565Data(file, offset, rawWidth, rawHeight)) return false;
        return prepareRawRgb565(rawWidth, rawHeight);
    }
};

class RawVideoStream {
public:
    static constexpr int kPartFrameCount = 64;
    static constexpr int kPartCount = (kVideoFrames + kPartFrameCount - 1) / kPartFrameCount;

    ~RawVideoStream() { close(); }

    bool open() {
        close();
        bool allPartsFound = true;
        for (int i = 0; i < kPartCount; ++i) {
            char relativePath[64];
            char path[384];
            std::snprintf(relativePath, sizeof(relativePath), "video_frames.rgb565.part%03d", i);
            makeAssetPath(path, sizeof(path), relativePath);
            parts_[i] = std::fopen(path, "rb");
            if (parts_[i] == nullptr) {
                allPartsFound = false;
                break;
            }
        }
        if (allPartsFound) {
            partsOpen_ = true;
            return true;
        }

        closeParts();
        char path[384];
        makeAssetPath(path, sizeof(path), "video_frames.rgb565");
        singleFile_ = std::fopen(path, "rb");
        return singleFile_ != nullptr;
    }

    bool available() const { return partsOpen_ || singleFile_ != nullptr; }

    bool readFrame(int frameIndex, void *destination, size_t bytes) {
        if (!available() || frameIndex < 0 || frameIndex >= kVideoFrames || destination == nullptr ||
            bytes != kRawVideoFrameBytes) {
            return false;
        }

        FILE *file = singleFile_;
        long offset = static_cast<long>(frameIndex) * static_cast<long>(kRawVideoFrameBytes);
        if (partsOpen_) {
            int partIndex = frameIndex / kPartFrameCount;
            int frameInPart = frameIndex % kPartFrameCount;
            if (partIndex < 0 || partIndex >= kPartCount || parts_[partIndex] == nullptr) return false;
            file = parts_[partIndex];
            offset = static_cast<long>(frameInPart) * static_cast<long>(kRawVideoFrameBytes);
        }

        return std::fseek(file, offset, SEEK_SET) == 0 &&
               std::fread(destination, 1, bytes, file) == bytes;
    }

private:
    void closeParts() {
        for (FILE *&part : parts_) {
            if (part != nullptr) {
                std::fclose(part);
                part = nullptr;
            }
        }
        partsOpen_ = false;
    }

    void close() {
        closeParts();
        if (singleFile_ != nullptr) {
            std::fclose(singleFile_);
            singleFile_ = nullptr;
        }
    }

    FILE *parts_[kPartCount] = {nullptr};
    FILE *singleFile_ = nullptr;
    bool partsOpen_ = false;
};

struct BitmapGlyph {
    char character;
    const char *rows[7];
};

const BitmapGlyph *findGlyph(char character) {
    static const BitmapGlyph glyphs[] = {
        {'A', {"01110", "10001", "10001", "11111", "10001", "10001", "10001"}},
        {'B', {"11110", "10001", "10001", "11110", "10001", "10001", "11110"}},
        {'C', {"01111", "10000", "10000", "10000", "10000", "10000", "01111"}},
        {'D', {"11110", "10001", "10001", "10001", "10001", "10001", "11110"}},
        {'E', {"11111", "10000", "10000", "11110", "10000", "10000", "11111"}},
        {'F', {"11111", "10000", "10000", "11110", "10000", "10000", "10000"}},
        {'G', {"01111", "10000", "10000", "10111", "10001", "10001", "01111"}},
        {'H', {"10001", "10001", "10001", "11111", "10001", "10001", "10001"}},
        {'I', {"11111", "00100", "00100", "00100", "00100", "00100", "11111"}},
        {'J', {"00111", "00010", "00010", "00010", "10010", "10010", "01100"}},
        {'K', {"10001", "10010", "10100", "11000", "10100", "10010", "10001"}},
        {'L', {"10000", "10000", "10000", "10000", "10000", "10000", "11111"}},
        {'M', {"10001", "11011", "10101", "10101", "10001", "10001", "10001"}},
        {'N', {"10001", "11001", "10101", "10011", "10001", "10001", "10001"}},
        {'O', {"01110", "10001", "10001", "10001", "10001", "10001", "01110"}},
        {'P', {"11110", "10001", "10001", "11110", "10000", "10000", "10000"}},
        {'Q', {"01110", "10001", "10001", "10001", "10101", "10010", "01101"}},
        {'R', {"11110", "10001", "10001", "11110", "10100", "10010", "10001"}},
        {'S', {"01111", "10000", "10000", "01110", "00001", "00001", "11110"}},
        {'T', {"11111", "00100", "00100", "00100", "00100", "00100", "00100"}},
        {'U', {"10001", "10001", "10001", "10001", "10001", "10001", "01110"}},
        {'V', {"10001", "10001", "10001", "10001", "10001", "01010", "00100"}},
        {'W', {"10001", "10001", "10001", "10101", "10101", "11011", "10001"}},
        {'X', {"10001", "10001", "01010", "00100", "01010", "10001", "10001"}},
        {'Y', {"10001", "10001", "01010", "00100", "00100", "00100", "00100"}},
        {'Z', {"11111", "00001", "00010", "00100", "01000", "10000", "11111"}},
        {'0', {"01110", "10001", "10011", "10101", "11001", "10001", "01110"}},
        {'1', {"00100", "01100", "00100", "00100", "00100", "00100", "01110"}},
        {'2', {"01110", "10001", "00001", "00010", "00100", "01000", "11111"}},
        {'3', {"11110", "00001", "00001", "01110", "00001", "00001", "11110"}},
        {'4', {"00010", "00110", "01010", "10010", "11111", "00010", "00010"}},
        {'5', {"11111", "10000", "10000", "11110", "00001", "00001", "11110"}},
        {'6', {"01110", "10000", "10000", "11110", "10001", "10001", "01110"}},
        {'7', {"11111", "00001", "00010", "00100", "01000", "01000", "01000"}},
        {'8', {"01110", "10001", "10001", "01110", "10001", "10001", "01110"}},
        {'9', {"01110", "10001", "10001", "01111", "00001", "00001", "01110"}},
        {' ', {"00000", "00000", "00000", "00000", "00000", "00000", "00000"}},
        {'.', {"00000", "00000", "00000", "00000", "00000", "00110", "00110"}},
        {':', {"00000", "00110", "00110", "00000", "00110", "00110", "00000"}},
        {'/', {"00001", "00010", "00010", "00100", "01000", "01000", "10000"}},
        {'_', {"00000", "00000", "00000", "00000", "00000", "00000", "11111"}},
        {'-', {"00000", "00000", "00000", "11111", "00000", "00000", "00000"}}
    };
    static const BitmapGlyph blank = {'?', {"00000", "00000", "00000", "00000", "00000", "00000", "00000"}};
    if (character >= 'a' && character <= 'z') character = static_cast<char>(character - 'a' + 'A');
    for (const BitmapGlyph &glyph : glyphs) {
        if (glyph.character == character) return &glyph;
    }
    return &blank;
}

int bitmapStringWidth(const char *text, int scale) {
    return text == nullptr ? 0 : static_cast<int>(std::strlen(text)) * 6 * scale;
}

void drawString(const char *text, int x, int baseline, int scale, u32 color) {
    if (text == nullptr) return;
    GX_ClearVtxDesc();
    GX_SetVtxDesc(GX_VA_POS, GX_DIRECT);
    GX_SetVtxDesc(GX_VA_CLR0, GX_DIRECT);
    GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_POS, GX_POS_XY, GX_S16, 0);
    GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_CLR0, GX_CLR_RGBA, GX_RGBA8, 0);
    GX_SetNumChans(1);
    GX_SetChanCtrl(GX_COLOR0A0, GX_DISABLE, GX_SRC_VTX, GX_SRC_VTX, 0, GX_DF_NONE, GX_AF_NONE);
    GX_SetNumTexGens(0);
    GX_SetTevOp(GX_TEVSTAGE0, GX_PASSCLR);

    int pixelCount = 0;
    for (const char *cursor = text; *cursor != '\0'; ++cursor) {
        const BitmapGlyph *glyph = findGlyph(*cursor);
        for (int row = 0; row < 7; ++row) {
            for (int column = 0; column < 5; ++column) pixelCount += glyph->rows[row][column] == '1';
        }
    }

    unsigned char red = static_cast<unsigned char>((color >> 24) & 0xff);
    unsigned char green = static_cast<unsigned char>((color >> 16) & 0xff);
    unsigned char blue = static_cast<unsigned char>((color >> 8) & 0xff);
    unsigned char alpha = static_cast<unsigned char>(color & 0xff);
    int top = baseline - 7 * scale;
    GX_Begin(GX_QUADS, GX_VTXFMT0, static_cast<u16>(pixelCount * 4));
    int cursorX = x;
    for (const char *cursor = text; *cursor != '\0'; ++cursor) {
        const BitmapGlyph *glyph = findGlyph(*cursor);
        for (int row = 0; row < 7; ++row) {
            for (int column = 0; column < 5; ++column) {
                if (glyph->rows[row][column] != '1') continue;
                int left = cursorX + column * scale;
                int topPixel = top + row * scale;
                GX_Position2s16(static_cast<s16>(left), static_cast<s16>(topPixel));
                GX_Color4u8(red, green, blue, alpha);
                GX_Position2s16(static_cast<s16>(left + scale), static_cast<s16>(topPixel));
                GX_Color4u8(red, green, blue, alpha);
                GX_Position2s16(static_cast<s16>(left + scale), static_cast<s16>(topPixel + scale));
                GX_Color4u8(red, green, blue, alpha);
                GX_Position2s16(static_cast<s16>(left), static_cast<s16>(topPixel + scale));
                GX_Color4u8(red, green, blue, alpha);
            }
        }
        cursorX += 6 * scale;
    }
    GX_End();
}

void drawCenteredString(const char *text, int baseline, int scale, u32 color) {
    drawString(text, (kLogicalWidth - bitmapStringWidth(text, scale)) / 2, baseline, scale, color);
}

void drawSolidRect(int x, int y, int width, int height, GXColor color) {
    GX_ClearVtxDesc();
    GX_SetVtxDesc(GX_VA_POS, GX_DIRECT);
    GX_SetVtxDesc(GX_VA_CLR0, GX_DIRECT);
    GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_POS, GX_POS_XY, GX_S16, 0);
    GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_CLR0, GX_CLR_RGBA, GX_RGBA8, 0);
    GX_SetNumChans(1);
    GX_SetChanCtrl(GX_COLOR0A0, GX_DISABLE, GX_SRC_VTX, GX_SRC_VTX, 0, GX_DF_NONE, GX_AF_NONE);
    GX_SetNumTexGens(0);
    GX_SetTevOp(GX_TEVSTAGE0, GX_PASSCLR);

    GX_Begin(GX_QUADS, GX_VTXFMT0, 4);
    GX_Position2s16(static_cast<s16>(x), static_cast<s16>(y));
    GX_Color4u8(color.r, color.g, color.b, color.a);
    GX_Position2s16(static_cast<s16>(x + width), static_cast<s16>(y));
    GX_Color4u8(color.r, color.g, color.b, color.a);
    GX_Position2s16(static_cast<s16>(x + width), static_cast<s16>(y + height));
    GX_Color4u8(color.r, color.g, color.b, color.a);
    GX_Position2s16(static_cast<s16>(x), static_cast<s16>(y + height));
    GX_Color4u8(color.r, color.g, color.b, color.a);
    GX_End();
}

void drawTexture(const Texture &texture, int x, int y, int width, int height) {
    if (!texture.loaded) return;
    GX_ClearVtxDesc();
    GX_SetVtxDesc(GX_VA_POS, GX_DIRECT);
    GX_SetVtxDesc(GX_VA_TEX0, GX_DIRECT);
    GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_POS, GX_POS_XY, GX_S16, 0);
    GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_TEX0, GX_TEX_ST, GX_F32, 0);
    GX_SetNumChans(1);
    GX_SetChanCtrl(GX_COLOR0A0, GX_DISABLE, GX_SRC_REG, GX_SRC_REG, 0, GX_DF_NONE, GX_AF_NONE);
    GX_SetNumTexGens(1);
    GX_SetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP0, GX_COLOR0A0);
    GX_SetTevOp(GX_TEVSTAGE0, GX_REPLACE);
    GX_SetTexCoordGen(GX_TEXCOORD0, GX_TG_MTX2x4, GX_TG_TEX0, GX_IDENTITY);
    GX_LoadTexObj(const_cast<GXTexObj *>(&texture.object), GX_TEXMAP0);

    GX_Begin(GX_QUADS, GX_VTXFMT0, 4);
    GX_Position2s16(static_cast<s16>(x), static_cast<s16>(y));
    GX_TexCoord2f32(0.0f, 0.0f);
    GX_Position2s16(static_cast<s16>(x + width), static_cast<s16>(y));
    GX_TexCoord2f32(1.0f, 0.0f);
    GX_Position2s16(static_cast<s16>(x + width), static_cast<s16>(y + height));
    GX_TexCoord2f32(1.0f, 1.0f);
    GX_Position2s16(static_cast<s16>(x), static_cast<s16>(y + height));
    GX_TexCoord2f32(0.0f, 1.0f);
    GX_End();
}

void drawFittedTexture(const Texture &texture) {
    if (!texture.loaded) return;
    float scale = std::min(static_cast<float>(kLogicalWidth) / texture.width,
                           static_cast<float>(kLogicalHeight) / texture.height);
    int width = static_cast<int>(texture.width * scale);
    int height = static_cast<int>(texture.height * scale);
    drawTexture(texture, (kLogicalWidth - width) / 2, (kLogicalHeight - height) / 2, width, height);
}

void beginGraphicsFrame() {
    GX_InvVtxCache();
    GX_InvalidateTexAll();
    guMtxIdentity(g_modelView);
    GX_LoadPosMtxImm(g_modelView, GX_PNMTX0);
    GX_LoadProjectionMtx(g_projection, GX_ORTHOGRAPHIC);
    GX_SetViewport(0, 0, g_videoMode->fbWidth, g_videoMode->efbHeight, 0, 1);
    GX_SetBlendMode(GX_BM_BLEND, GX_BL_SRCALPHA, GX_BL_INVSRCALPHA, GX_LO_CLEAR);
    GX_SetZMode(GX_FALSE, GX_LEQUAL, GX_FALSE);
}

void endGraphicsFrame() {
    GX_DrawDone();
    GX_SetZMode(GX_FALSE, GX_LEQUAL, GX_FALSE);
    GX_SetColorUpdate(GX_TRUE);
    GX_CopyDisp(g_framebuffers[g_framebufferIndex], GX_TRUE);
    VIDEO_SetNextFramebuffer(g_framebuffers[g_framebufferIndex]);
    VIDEO_Flush();
    VIDEO_WaitVSync();
    g_framebufferIndex ^= 1;
}

void initGraphics() {
    VIDEO_Init();
    WPAD_Init();
    PAD_Init();
    g_videoMode = VIDEO_GetPreferredMode(nullptr);
    g_framebuffers[0] = MEM_K0_TO_K1(SYS_AllocateFramebuffer(g_videoMode));
    g_framebuffers[1] = MEM_K0_TO_K1(SYS_AllocateFramebuffer(g_videoMode));
    VIDEO_Configure(g_videoMode);
    VIDEO_SetNextFramebuffer(g_framebuffers[0]);
    VIDEO_SetBlack(false);
    VIDEO_Flush();
    VIDEO_WaitVSync();
    if ((g_videoMode->viTVMode & VI_NON_INTERLACE) != 0) VIDEO_WaitVSync();

    g_fifo = MEM_K0_TO_K1(memalign(32, kFifoSize));
    std::memset(g_fifo, 0, kFifoSize);
    GX_Init(g_fifo, kFifoSize);
    GXColor background = {0, 0, 0, 255};
    GX_SetCopyClear(background, GX_MAX_Z24);
    GX_SetViewport(0, 0, g_videoMode->fbWidth, g_videoMode->efbHeight, 0, 1);
    f32 yScale = GX_GetYScaleFactor(g_videoMode->efbHeight, g_videoMode->xfbHeight);
    u32 xfbHeight = GX_SetDispCopyYScale(yScale);
    GX_SetScissor(0, 0, g_videoMode->fbWidth, g_videoMode->efbHeight);
    GX_SetDispCopySrc(0, 0, g_videoMode->fbWidth, g_videoMode->efbHeight);
    GX_SetDispCopyDst(g_videoMode->fbWidth, xfbHeight);
    GX_SetCopyFilter(g_videoMode->aa, g_videoMode->sample_pattern, GX_TRUE, g_videoMode->vfilter);
    GX_SetFieldMode(g_videoMode->field_rendering,
                    (g_videoMode->viHeight == 2 * g_videoMode->xfbHeight) ? GX_ENABLE : GX_DISABLE);
    GX_SetPixelFmt(g_videoMode->aa ? GX_PF_RGB565_Z16 : GX_PF_RGB8_Z24, GX_ZC_LINEAR);
    GX_SetCullMode(GX_CULL_NONE);

    guOrtho(g_projection, 0, kLogicalHeight, 0, kLogicalWidth, 0, 300);
    GX_LoadProjectionMtx(g_projection, GX_ORTHOGRAPHIC);
    guMtxIdentity(g_modelView);
    GX_LoadPosMtxImm(g_modelView, GX_PNMTX0);
}

struct InputState {
    bool startPressed = false;
    bool restartPressed = false;
    bool actionHeld = false;
    bool quitPressed = false;
};

InputState readInput() {
    WPAD_ScanPads();
    PAD_ScanPads();
    u32 wiiDown = WPAD_ButtonsDown(0);
    u32 wiiHeld = WPAD_ButtonsHeld(0);
    u16 gcDown = PAD_ButtonsDown(0);
    u16 gcHeld = PAD_ButtonsHeld(0);
    InputState input;
    input.startPressed = (wiiDown & WPAD_BUTTON_A) != 0 || (gcDown & PAD_BUTTON_A) != 0;
    input.restartPressed = (wiiDown & WPAD_BUTTON_PLUS) != 0 || (gcDown & PAD_BUTTON_START) != 0;
    input.actionHeld = (wiiHeld & WPAD_BUTTON_A) != 0 || (gcHeld & PAD_BUTTON_A) != 0;
    input.quitPressed = (wiiDown & WPAD_BUTTON_HOME) != 0 || (gcDown & PAD_BUTTON_B) != 0;
    return input;
}

u16 readLittleEndian16(const unsigned char *bytes) {
    return static_cast<u16>(bytes[0] | (bytes[1] << 8));
}

u32 readLittleEndian32(const unsigned char *bytes) {
    return static_cast<u32>(bytes[0] | (bytes[1] << 8) | (bytes[2] << 16) | (bytes[3] << 24));
}

class WavAudio {
public:
    ~WavAudio() {
        stop();
        if (pcm_ != nullptr) std::free(pcm_);
    }

    bool load(const char *path) {
        FILE *file = std::fopen(path, "rb");
        if (file == nullptr) return false;
        std::fseek(file, 0, SEEK_END);
        long fileSize = std::ftell(file);
        std::fseek(file, 0, SEEK_SET);
        if (fileSize < 44) {
            std::fclose(file);
            return false;
        }
        std::vector<unsigned char> bytes(static_cast<size_t>(fileSize));
        size_t read = std::fread(bytes.data(), 1, bytes.size(), file);
        std::fclose(file);
        if (read != bytes.size() || std::memcmp(bytes.data(), "RIFF", 4) != 0 ||
            std::memcmp(bytes.data() + 8, "WAVE", 4) != 0) return false;

        const unsigned char *dataStart = nullptr;
        u32 dataSize = 0;
        u16 channels = 0;
        u16 bitsPerSample = 0;
        u32 sampleRate = 0;
        size_t cursor = 12;
        while (cursor + 8 <= bytes.size()) {
            const unsigned char *chunk = bytes.data() + cursor;
            u32 chunkSize = readLittleEndian32(chunk + 4);
            size_t chunkData = cursor + 8;
            if (chunkData + chunkSize > bytes.size()) break;
            if (std::memcmp(chunk, "fmt ", 4) == 0 && chunkSize >= 16) {
                u16 format = readLittleEndian16(bytes.data() + chunkData);
                channels = readLittleEndian16(bytes.data() + chunkData + 2);
                sampleRate = readLittleEndian32(bytes.data() + chunkData + 4);
                bitsPerSample = readLittleEndian16(bytes.data() + chunkData + 14);
                if (format != 1) return false;
            } else if (std::memcmp(chunk, "data", 4) == 0) {
                dataStart = bytes.data() + chunkData;
                dataSize = chunkSize;
            }
            cursor = chunkData + chunkSize + (chunkSize & 1);
        }

        if (dataStart == nullptr || channels != kAudioChannels || bitsPerSample != 16 || sampleRate == 0) return false;
        stop();
        if (pcm_ != nullptr) std::free(pcm_);
        pcmSize_ = (dataSize / 32) * 32;
        if (pcmSize_ == 0) return false;
        pcm_ = static_cast<unsigned char *>(memalign(32, pcmSize_));
        if (pcm_ == nullptr) {
            pcmSize_ = 0;
            return false;
        }
        std::memcpy(pcm_, dataStart, pcmSize_);
        sampleRate_ = static_cast<s32>(sampleRate);
        return true;
    }

    void playFrom(float seconds) {
        stop();
        if (pcm_ == nullptr) return;
        size_t offset = static_cast<size_t>(std::max(0.0f, seconds) * sampleRate_) *
                        kAudioChannels * kAudioBytesPerSample;
        offset = std::min(offset, pcmSize_ - 32);
        size_t available = (pcmSize_ - offset) & ~static_cast<size_t>(31);
        unsigned char *start = pcm_ + offset;
        if ((reinterpret_cast<uintptr_t>(start) & 31) != 0) {
            segment_ = static_cast<unsigned char *>(memalign(32, available));
            if (segment_ == nullptr) return;
            std::memcpy(segment_, start, available);
            start = segment_;
        }
        DCFlushRange(start, available);
        ASND_SetInfiniteVoice(0, VOICE_STEREO_16BIT_LE, sampleRate_, 0, start,
                              static_cast<s32>(available), 255, 255);
        ASND_Pause(0);
    }

    void stop() {
        ASND_StopVoice(0);
        if (segment_ != nullptr) {
            std::free(segment_);
            segment_ = nullptr;
        }
    }

private:
    unsigned char *pcm_ = nullptr;
    size_t pcmSize_ = 0;
    unsigned char *segment_ = nullptr;
    s32 sampleRate_ = kAudioRate;
};

class ClickSound {
public:
    ~ClickSound() {
        if (samples_ != nullptr) std::free(samples_);
    }

    void create() {
        constexpr int sampleCount = kAudioRate * kClickMilliseconds / 1000;
        constexpr int bytesPerSample = 4;
        size_ = sampleCount * bytesPerSample;
        samples_ = static_cast<unsigned char *>(memalign(32, (size_ + 31) & ~static_cast<size_t>(31)));
        if (samples_ == nullptr) {
            size_ = 0;
            return;
        }
        u32 randomState = 7;
        for (int i = 0; i < sampleCount; ++i) {
            float time = static_cast<float>(i) / kAudioRate;
            float tone = std::sin(2.0f * kPi * 1450.0f * time) * std::exp(-time * 300.0f);
            randomState = randomState * 1664525u + 1013904223u;
            float random = (static_cast<float>((randomState >> 8) & 0xffff) / 32767.5f) - 1.0f;
            float noise = random * 0.18f * std::exp(-time * 420.0f);
            int sample = static_cast<int>(std::max(-1.0f, std::min(1.0f, tone * 0.38f + noise)) * 32767.0f);
            unsigned char low = static_cast<unsigned char>(sample & 0xff);
            unsigned char high = static_cast<unsigned char>((sample >> 8) & 0xff);
            samples_[i * 4 + 0] = low;
            samples_[i * 4 + 1] = high;
            samples_[i * 4 + 2] = low;
            samples_[i * 4 + 3] = high;
        }
        DCFlushRange(samples_, size_);
    }

    void play() {
        if (samples_ != nullptr && size_ > 0) {
            ASND_SetVoice(1, VOICE_STEREO_16BIT_LE, kAudioRate, 0, samples_, size_, 180, 180, nullptr);
        }
    }

private:
    unsigned char *samples_ = nullptr;
    s32 size_ = 0;
};

class VideoFrames {
public:
    static constexpr int kRingSlotCount = 4;

    struct FrameSlot {
        Texture texture;
        int index = -1;
        bool ready = false;
        bool loading = false;
    };

    ~VideoFrames() {
        stopLoader();
        if (loaderMutex_ != LWP_MUTEX_NULL) {
            LWP_MutexDestroy(loaderMutex_);
            loaderMutex_ = LWP_MUTEX_NULL;
        }
    }

    void openAssets() {
        rawVideo_.open();
        if (rawVideo_.available() && LWP_MutexInit(&loaderMutex_, false) == LWP_SUCCESSFUL) {
            if (LWP_CreateThread(&loaderThread_, &VideoFrames::loaderEntry, this,
                                 nullptr, 8192, 80) < 0) {
                loaderThread_ = LWP_THREAD_NULL;
                LWP_MutexDestroy(loaderMutex_);
                loaderMutex_ = LWP_MUTEX_NULL;
            }
        }
    }

    bool loadCurrent() {
        if (threadedRaw()) {
            promoteRequestedFrame();
            return loaded_;
        }
        if (rawVideo_.available() && frame_.ensureRawRgb565Storage() &&
            rawVideo_.readFrame(currentFrame_, frame_.data, kRawVideoFrameBytes)) {
            frame_.markRawRgb565Loaded(kVideoWidth, kVideoHeight);
                loaded_ = true;
                return true;
        }
        char relativePath[96];
        char path[384];
        int pngPart = currentFrame_ / kVideoPngPartFrames;
        std::snprintf(relativePath, sizeof(relativePath),
                      "video_frames/part%03d/frame_%04d.png", pngPart, currentFrame_);
        makeAssetPath(path, sizeof(path), relativePath);
        loaded_ = frame_.loadPng(path);
        if (!loaded_) {
            std::snprintf(relativePath, sizeof(relativePath), "video_frames/frame_%04d.png", currentFrame_);
            makeAssetPath(path, sizeof(path), relativePath);
            loaded_ = frame_.loadPng(path);
        }
        return loaded_;
    }

    void seek(float seconds) {
        currentFrame_ = std::max(0, std::min(kVideoFrames - 1,
            static_cast<int>(seconds * kVideoFps + 0.5f)));
        playbackTime_ = static_cast<float>(currentFrame_) / kVideoFps;
        if (threadedRaw()) {
            requestSeek(currentFrame_);
            promoteRequestedFrame();
        } else {
            loadCurrent();
        }
    }

    bool advance(float elapsedSeconds) {
        playbackTime_ += std::max(0.0f, std::min(elapsedSeconds, 0.25f));
        if (playbackTime_ >= static_cast<float>(kVideoFrames) / kVideoFps) {
            currentFrame_ = kVideoFrames - 1;
            return false;
        }

        int targetFrame = std::max(0, std::min(kVideoFrames - 1,
            static_cast<int>(playbackTime_ * kVideoFps)));
        if (threadedRaw()) {
            if (targetFrame != currentFrame_) {
                currentFrame_ = targetFrame;
                requestFrame(currentFrame_);
            }
            promoteRequestedFrame();
        } else if (targetFrame != currentFrame_) {
            currentFrame_ = targetFrame;
            loadCurrent();
        }
        return loaded_;
    }

    float time() const { return playbackTime_; }
    const Texture &texture() const {
        if (threadedRaw() && currentSlot_ >= 0) return slots_[currentSlot_].texture;
        return frame_;
    }
    bool loaded() const { return loaded_; }

private:
    static void *loaderEntry(void *argument) {
        static_cast<VideoFrames *>(argument)->loaderLoop();
        return nullptr;
    }

    bool threadedRaw() const {
        return rawVideo_.available() && loaderThread_ != LWP_THREAD_NULL &&
               loaderMutex_ != LWP_MUTEX_NULL;
    }

    void stopLoader() {
        if (loaderThread_ == LWP_THREAD_NULL) return;
        LWP_MutexLock(loaderMutex_);
        stopLoader_ = true;
        LWP_MutexUnlock(loaderMutex_);
        LWP_JoinThread(loaderThread_, nullptr);
        loaderThread_ = LWP_THREAD_NULL;
    }

    void requestSeek(int frameIndex) {
        LWP_MutexLock(loaderMutex_);
        ++generation_;
        requestedFrame_ = frameIndex;
        int displayedSlot = currentSlot_;
        for (int i = 0; i < kRingSlotCount; ++i) {
            if (i != displayedSlot && !slots_[i].loading) {
                FrameSlot &slot = slots_[i];
                slot.ready = false;
                slot.index = -1;
                slot.texture.loaded = false;
            }
        }
        if (displayedSlot < 0) loaded_ = false;
        LWP_MutexUnlock(loaderMutex_);
    }

    void requestFrame(int frameIndex) {
        LWP_MutexLock(loaderMutex_);
        requestedFrame_ = frameIndex;
        for (FrameSlot &slot : slots_) {
            if (slot.ready && !slot.loading && &slot != currentSlotAddress() &&
                (slot.index < frameIndex || slot.index >= frameIndex + kRingSlotCount)) {
                slot.ready = false;
                slot.index = -1;
                slot.texture.loaded = false;
            }
        }
        LWP_MutexUnlock(loaderMutex_);
    }

    FrameSlot *currentSlotAddress() {
        return currentSlot_ >= 0 ? &slots_[currentSlot_] : nullptr;
    }

    void promoteRequestedFrame() {
        if (!threadedRaw()) return;
        LWP_MutexLock(loaderMutex_);
        int selectedSlot = -1;
        for (int i = 0; i < kRingSlotCount; ++i) {
            if (slots_[i].ready && slots_[i].index == currentFrame_) {
                selectedSlot = i;
                break;
            }
        }
        if (selectedSlot >= 0) {
            int oldSlot = currentSlot_;
            if (oldSlot >= 0 && oldSlot != selectedSlot && !slots_[oldSlot].loading) {
                slots_[oldSlot].ready = false;
                slots_[oldSlot].index = -1;
                slots_[oldSlot].texture.loaded = false;
            }
            currentSlot_ = selectedSlot;
            slots_[selectedSlot].texture.prepareRawRgb565(kVideoWidth, kVideoHeight);
            loaded_ = slots_[selectedSlot].texture.loaded;
        } else if (currentSlot_ < 0) {
            loaded_ = false;
        }
        LWP_MutexUnlock(loaderMutex_);
    }

    void loaderLoop() {
        for (;;) {
            int selectedSlot = -1;
            int selectedFrame = -1;
            unsigned int selectedGeneration = 0;

            LWP_MutexLock(loaderMutex_);
            if (stopLoader_) {
                LWP_MutexUnlock(loaderMutex_);
                return;
            }

            for (int offset = 0; offset < kRingSlotCount && selectedSlot < 0; ++offset) {
                int frameIndex = requestedFrame_ + offset;
                if (frameIndex < 0 || frameIndex >= kVideoFrames) continue;
                bool alreadyQueued = false;
                for (const FrameSlot &slot : slots_) {
                    if ((slot.ready || slot.loading) && slot.index == frameIndex) {
                        alreadyQueued = true;
                        break;
                    }
                }
                if (alreadyQueued) continue;
                for (int i = 0; i < kRingSlotCount; ++i) {
                    if (!slots_[i].ready && !slots_[i].loading) {
                        selectedSlot = i;
                        selectedFrame = frameIndex;
                        selectedGeneration = generation_;
                        slots_[i].index = frameIndex;
                        slots_[i].loading = true;
                        break;
                    }
                }
            }
            LWP_MutexUnlock(loaderMutex_);

            if (selectedSlot < 0) {
                usleep(1000);
                continue;
            }

            Texture &slotTexture = slots_[selectedSlot].texture;
            bool loaded = slotTexture.ensureRawRgb565Storage() &&
                rawVideo_.readFrame(selectedFrame, slotTexture.data, kRawVideoFrameBytes);
            if (loaded) slotTexture.markRawRgb565Loaded(kVideoWidth, kVideoHeight);

            LWP_MutexLock(loaderMutex_);
            if (stopLoader_ || selectedGeneration != generation_) {
                slots_[selectedSlot].ready = false;
                slots_[selectedSlot].loading = false;
                slots_[selectedSlot].index = -1;
                slots_[selectedSlot].texture.loaded = false;
            } else {
                slots_[selectedSlot].ready = loaded;
                slots_[selectedSlot].loading = false;
                if (!loaded) slots_[selectedSlot].index = -1;
            }
            LWP_MutexUnlock(loaderMutex_);
        }
    }

    Texture frame_;
    FrameSlot slots_[kRingSlotCount];
    RawVideoStream rawVideo_;
    lwp_t loaderThread_ = LWP_THREAD_NULL;
    mutex_t loaderMutex_ = LWP_MUTEX_NULL;
    bool stopLoader_ = false;
    unsigned int generation_ = 0;
    int requestedFrame_ = 0;
    int currentSlot_ = -1;
    int currentFrame_ = 0;
    float playbackTime_ = 0.0f;
    bool loaded_ = false;
};

struct Glitch {
    const char *name;
    float inputStart;
    float inputEnd;
    int threshold;
    float jumpTo;
    Texture *frames;
    int frameCount;
    bool active = false;
    int frame = 0;
    float speed = 0.0f;
    float lastInput = -1.0f;
    bool used = false;

    bool accepts(float videoTime) const { return active || (videoTime >= inputStart && videoTime <= inputEnd); }
    void reset() {
        active = false;
        frame = 0;
        speed = 0.0f;
        lastInput = -1.0f;
        used = false;
    }
};

struct RunState {
    bool playing = false;
    bool finished = false;
    float runStart = 0.0f;
    float finalTime = 0.0f;
    Glitch *glitches[4] = {nullptr, nullptr, nullptr, nullptr};

    void resetGlitches() {
        for (Glitch *glitch : glitches) if (glitch != nullptr) glitch->reset();
    }
};

float clockSeconds() {
    return static_cast<float>(diff_usec(0, gettime())) / 1000000.0f;
}

void renderMenu(const RunState &run) {
    drawSolidRect(0, 0, kLogicalWidth, kLogicalHeight, {19, 38, 69, 255});
    drawSolidRect(0, 0, kLogicalWidth, 245, {44, 91, 145, 255});
    drawSolidRect(220, 165, 360, 8, {248, 198, 69, 255});
    drawCenteredString("INTRO PLAYER", 155, 3, 0xf8c645ff);

    if (run.finished) {
        char result[64];
        std::snprintf(result, sizeof(result), "FINISHED TIME  %06.2f", run.finalTime);
        drawCenteredString(result, 245, 3, 0xffffffff);
    }

    drawCenteredString(run.finished ? "RUN COMPLETE" : "AMERICAN DAD", 112, 4, 0xffffffff);
    GXColor button = {238, 176, 52, 255};
    drawSolidRect(250, 315, 300, 58, button);
    drawSolidRect(250, 465, 300, 58, button);
    drawCenteredString(run.finished ? "RESTART RUN" : "START RUN", 353, 3, 0x132645ff);
    drawCenteredString("A = SELECT", 503, 2, 0x132645ff);
}

void renderGame(const VideoFrames &video, const Glitch *activeGlitch, float elapsed) {
    drawSolidRect(0, 0, kLogicalWidth, kLogicalHeight, {0, 0, 0, 255});
    if (activeGlitch != nullptr && activeGlitch->active && !activeGlitch->used) {
        drawFittedTexture(activeGlitch->frames[activeGlitch->frame]);
    } else if (video.loaded()) {
        drawFittedTexture(video.texture());
    } else {
        drawCenteredString("VIDEO FRAMES MISSING", 270, 4, 0xffffffff);
        drawCenteredString("Run tools/extract_video_frames.py", 315, 3, 0xffd05aff);
    }
    char timer[64];
    std::snprintf(timer, sizeof(timer), "TIME  %06.2f", elapsed);
    drawString(timer, 17, 42, 3, 0x000000ff);
    drawString(timer, 15, 40, 3, 0xffffffff);
}

bool loadOverlayFrames(Glitch &glitch, const char *prefix, const int *sourceFrames, int frameCount) {
    glitch.frameCount = frameCount;
    for (int i = 0; i < frameCount; ++i) {
        char rawRelativePath[96];
        char rawPath[384];
        char relativePath[96];
        char path[384];
        int sourceFrame = sourceFrames != nullptr ? sourceFrames[i] : i;
        std::snprintf(rawRelativePath, sizeof(rawRelativePath), "assets/%s_%d.rgb565", prefix, sourceFrame);
        makeAssetPath(rawPath, sizeof(rawPath), rawRelativePath);
        FILE *rawFile = std::fopen(rawPath, "rb");
        bool loaded = rawFile != nullptr &&
            glitch.frames[i].loadRawRgb565(rawFile, 0, kVideoWidth, kVideoHeight);
        if (rawFile != nullptr) std::fclose(rawFile);

        if (!loaded) {
            std::snprintf(relativePath, sizeof(relativePath), "assets/%s_%d.png", prefix, sourceFrame);
            makeAssetPath(path, sizeof(path), relativePath);
            loaded = glitch.frames[i].loadPng(path);
        }
        if (!loaded) return false;
    }
    return true;
}

bool tryGlitch(Glitch &glitch, bool actionHeld, float videoTime, float now, VideoFrames &video,
               WavAudio &audio, ClickSound &click) {
    if (!actionHeld || glitch.used || !glitch.accepts(videoTime) || now - glitch.lastInput < 0.01f) return false;
    glitch.active = true;
    glitch.frame = (glitch.frame + 1) % glitch.frameCount;
    glitch.speed += 1.0f;
    glitch.lastInput = now;
    click.play();
    if (glitch.speed >= glitch.threshold) {
        glitch.used = true;
        glitch.active = false;
        video.seek(glitch.jumpTo);
        audio.playFrom(glitch.jumpTo);
        return true;
    }
    return false;
}

void resetRun(RunState &run, VideoFrames &video, WavAudio &audio, float now) {
    run.playing = true;
    run.finished = false;
    run.finalTime = 0.0f;
    run.runStart = now;
    run.resetGlitches();
    video.seek(0.0f);
    audio.playFrom(0.0f);
}

void finishRun(RunState &run, VideoFrames &video, WavAudio &audio, float now) {
    run.playing = false;
    run.finished = true;
    run.finalTime = now - run.runStart;
    run.resetGlitches();
    video.seek(0.0f);
    audio.stop();
}

} // namespace

int main(int argc, char **argv) {
    setAppRootFromArgv(argc, argv);
    initGraphics();
    fatInitDefault();
    findAssetRoot();
    ASND_Init();

    char audioPath[384];
    makeAssetPath(audioPath, sizeof(audioPath), "American Dad Intro Audio.wav");
    WavAudio audio;
    audio.load(audioPath);
    ClickSound click;
    click.create();

    Glitch floor = {"Floor Skip", 82.0f / kVideoFps, 82.0f / kVideoFps + 0.20f, 12, 9.3f, nullptr, 2};
    Glitch newspaper = {"Newspaper Skip", 15.4f, 17.2f, 10, 18.67f, nullptr, 3};
    Glitch family = {"Family Skip", 9.45f, 10.15f, 10, 12.27f, nullptr, 3};
    Glitch car = {"Car Skip", 619.0f / kVideoFps, 620.0f / kVideoFps + 0.20f, 10, 26.16f, nullptr, 2};

    Texture floorFrames[2];
    Texture newspaperFrames[3];
    Texture familyFrames[3];
    Texture carFrames[2];
    floor.frames = floorFrames;
    newspaper.frames = newspaperFrames;
    family.frames = familyFrames;
    car.frames = carFrames;
    const int floorSourceFrames[] = {82, 83};
    const int newspaperSourceFrames[] = {479, 480, 481};
    const int familySourceFrames[] = {287, 288, 289};
    const int carSourceFrames[] = {619, 620};
    loadOverlayFrames(floor, "floor_clip", floorSourceFrames, 2);
    loadOverlayFrames(newspaper, "newspaper", newspaperSourceFrames, 3);
    loadOverlayFrames(family, "family", familySourceFrames, 3);
    loadOverlayFrames(car, "car", carSourceFrames, 2);

    VideoFrames video;
    video.openAssets();
    video.seek(0.0f);
    RunState run;
    run.glitches[0] = &floor;
    run.glitches[1] = &newspaper;
    run.glitches[2] = &family;
    run.glitches[3] = &car;
    float lastVideoClock = clockSeconds();

    while (SYS_MainLoop()) {
        float now = clockSeconds();
        InputState input = readInput();
        if (input.quitPressed) {
            audio.stop();
            ASND_End();
            return 0;
        }

        if (!run.playing) {
            beginGraphicsFrame();
            renderMenu(run);
            endGraphicsFrame();
            if (input.startPressed) {
                resetRun(run, video, audio, now);
                lastVideoClock = now;
            }
            continue;
        }

        if (input.restartPressed) {
            resetRun(run, video, audio, now);
            lastVideoClock = now;
            continue;
        }

        beginGraphicsFrame();
        float frameTime = video.time();
        bool jumped = tryGlitch(floor, input.actionHeld, frameTime, now, video, audio, click);
        if (!jumped) jumped = tryGlitch(newspaper, input.actionHeld, frameTime, now, video, audio, click);
        if (!jumped) jumped = tryGlitch(family, input.actionHeld, frameTime, now, video, audio, click);
        if (!jumped) jumped = tryGlitch(car, input.actionHeld, frameTime, now, video, audio, click);

        const Glitch *activeGlitch = nullptr;
        for (Glitch *glitch : run.glitches) {
            if (glitch != nullptr && glitch->active && !glitch->used) {
                activeGlitch = glitch;
                break;
            }
        }
        renderGame(video, activeGlitch, now - run.runStart);
        endGraphicsFrame();

        if (jumped) {
            lastVideoClock = now;
        } else {
            float videoDelta = now - lastVideoClock;
            lastVideoClock = now;
            if (!video.advance(videoDelta)) finishRun(run, video, audio, now);
        }
    }

    audio.stop();
    ASND_End();
    return 0;
}
