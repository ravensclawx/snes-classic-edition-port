#pragma once
// 2D renderer on SDL2's SDL_Renderer. Everything is drawn into a fixed
// 1280x720 canvas (the NES Classic's output) that is aspect-fit into the
// window. Quads are arbitrary (affine) and drawn with SDL_RenderGeometry;
// texture repeat is done by splitting a quad at whole-UV boundaries, because
// SDL_Renderer has no wrapping samplers.
#include <SDL.h>

#include <functional>

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace oc {

constexpr uint32_t kCanvasW = 1280;
constexpr uint32_t kCanvasH = 720;

using TextureId = uint32_t;  // 0 is a 1x1 white texture

struct Color {
    float r = 1, g = 1, b = 1, a = 1;
};

enum class Blend : uint8_t { Alpha, Additive, Premultiplied };
struct Material {
    Blend blend = Blend::Alpha;
};

class Renderer {
public:
    bool init(SDL_Window* window, bool vsync);
    void shutdown();

    TextureId createTexture(uint32_t w, uint32_t h, const void* rgba, bool nearest = false);
    TextureId loadTexture(const std::string& path, bool nearest = false, std::string* err = nullptr);
    void textureSize(TextureId id, uint32_t& w, uint32_t& h) const;
    // Pixel of a loaded image (RGBA 0..1); false if out of range / not kept.
    bool texturePixel(TextureId id, int x, int y, float rgba[4]) const;
    // Pixels change every frame (emulator screens): RGBA8888 w*h*4, packed.
    TextureId createDynamicTexture(uint32_t w, uint32_t h, bool nearest = true);
    void updateTexture(TextureId id, const void* rgba);
    // The same image drawn with other wrap modes (0 repeat, 1 mirrored repeat,
    // 2 clamp); shares the base texture.
    TextureId sampledVariant(TextureId base, bool nearest, int wrapU, int wrapV);
    void destroyTexture(TextureId id);
    // Offscreen targets (render-target cameras): draw into one with setTarget,
    // then use it as a texture. setTarget(0) goes back to the canvas.
    TextureId createRenderTarget(uint32_t w, uint32_t h, bool nearest = true);
    void setTarget(TextureId id);
    void clear(Color c);

    void setMaterial(const Material& m) { material_ = m; }
    // Draws after this are cut to the rect (x0, y0, x1, y1 in canvas pixels); nullptr: no cut.
    void setClip(const float* r);

    bool beginFrame(Color clear);
    // Arbitrary quad in canvas pixels: corners TL, TR, BR, BL with matching UVs.
    void drawCorners(TextureId tex, const float xy[8], const float uv[8], Color color);
    // Axis-aligned helper.
    void drawRect(TextureId tex, float x, float y, float w, float h, Color color,
                  float u0 = 0, float v0 = 0, float u1 = 1, float v1 = 1);
    void endFrame();

    // Save the next finished canvas as a PNG.
    void captureNextFrame(const std::string& path) { capturePath_ = path; }
    // Write every finished canvas (raw RGBA) to a pipe, e.g. into ffmpeg.
    void recordTo(FILE* pipe) { record_ = pipe; }
    void onRecordedFrame(std::function<void()> f) { onRecorded_ = std::move(f); }
    // Canvas pixels of the last finished frame (RGBA), for suspend thumbnails.
    bool readCanvas(std::vector<uint8_t>& rgba);

    SDL_Renderer* sdl() { return r_; }

private:
    FILE* record_ = nullptr;
    std::function<void()> onRecorded_;
    struct Texture {
        SDL_Texture* tex = nullptr;
        uint32_t w = 0, h = 0;
        int wrapU = 0, wrapV = 0;
        bool alias = false;
        std::vector<uint8_t> pixels;  // kept for getPixel on loaded images
    };
    void flush();
    void pushQuad(const Texture& t, const float xy[8], const float uv[8], SDL_Color c);
    void applyBlend(SDL_Texture* t);

    SDL_Window* window_ = nullptr;
    SDL_Renderer* r_ = nullptr;
    SDL_Texture* canvas_ = nullptr;
    std::vector<Texture> textures_;
    Material material_;
    bool clipped_ = false;
    SDL_Rect clip_{};

    std::vector<SDL_Vertex> verts_;
    std::vector<int> idx_;
    SDL_Texture* batchTex_ = nullptr;
    Blend batchBlend_ = Blend::Alpha;
    SDL_BlendMode premul_ = SDL_BLENDMODE_INVALID;

    std::string capturePath_;
};

}  // namespace oc
