#include "gfx/renderer.h"

#include <stb_image.h>
#include <stb_image_write.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace oc {

static uint8_t u8(float v) { return (uint8_t)std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f); }

bool Renderer::init(SDL_Window* window, bool vsync) {
    window_ = window;
    uint32_t flags = SDL_RENDERER_ACCELERATED | SDL_RENDERER_TARGETTEXTURE;
    if (vsync) flags |= SDL_RENDERER_PRESENTVSYNC;
    r_ = SDL_CreateRenderer(window, -1, flags);
    if (!r_) r_ = SDL_CreateRenderer(window, -1, SDL_RENDERER_SOFTWARE | SDL_RENDERER_TARGETTEXTURE);
    if (!r_) {
        std::fprintf(stderr, "[gfx] SDL_CreateRenderer: %s\n", SDL_GetError());
        return false;
    }
    SDL_RendererInfo info;
    if (SDL_GetRendererInfo(r_, &info) == 0) std::printf("[gfx] SDL renderer: %s\n", info.name);
    canvas_ = SDL_CreateTexture(r_, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_TARGET, kCanvasW, kCanvasH);
    if (!canvas_) {
        std::fprintf(stderr, "[gfx] canvas: %s\n", SDL_GetError());
        return false;
    }
    SDL_SetTextureScaleMode(canvas_, SDL_ScaleModeLinear);
    premul_ = SDL_ComposeCustomBlendMode(SDL_BLENDFACTOR_ONE, SDL_BLENDFACTOR_ONE_MINUS_SRC_ALPHA,
                                         SDL_BLENDOPERATION_ADD, SDL_BLENDFACTOR_ONE,
                                         SDL_BLENDFACTOR_ONE_MINUS_SRC_ALPHA, SDL_BLENDOPERATION_ADD);
    const uint8_t white[4] = {255, 255, 255, 255};
    createTexture(1, 1, white, true);  // id 0
    return true;
}

void Renderer::shutdown() {
    for (auto& t : textures_)
        if (t.tex && !t.alias) SDL_DestroyTexture(t.tex);
    textures_.clear();
    if (canvas_) SDL_DestroyTexture(canvas_);
    canvas_ = nullptr;
    if (r_) SDL_DestroyRenderer(r_);
    r_ = nullptr;
}

TextureId Renderer::createTexture(uint32_t w, uint32_t h, const void* rgba, bool nearest) {
    SDL_Texture* t = SDL_CreateTexture(r_, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STATIC, (int)w, (int)h);
    if (!t) {
        std::fprintf(stderr, "[gfx] texture %ux%u: %s\n", w, h, SDL_GetError());
        return 0;
    }
    SDL_UpdateTexture(t, nullptr, rgba, (int)w * 4);
    SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
    SDL_SetTextureScaleMode(t, nearest ? SDL_ScaleModeNearest : SDL_ScaleModeLinear);
    Texture tx;
    tx.tex = t;
    tx.w = w;
    tx.h = h;
    if (rgba) tx.pixels.assign((const uint8_t*)rgba, (const uint8_t*)rgba + (size_t)w * h * 4);
    textures_.push_back(std::move(tx));
    return (TextureId)textures_.size() - 1;
}

TextureId Renderer::loadTexture(const std::string& path, bool nearest, std::string* err) {
    int w, h, n;
    stbi_uc* px = stbi_load(path.c_str(), &w, &h, &n, 4);
    if (!px) {
        if (err) *err = std::string(stbi_failure_reason() ? stbi_failure_reason() : "load failed") + ": " + path;
        return 0;
    }
    TextureId id = createTexture((uint32_t)w, (uint32_t)h, px, nearest);
    stbi_image_free(px);
    return id;
}

void Renderer::textureSize(TextureId id, uint32_t& w, uint32_t& h) const {
    if (id >= textures_.size()) {
        w = h = 0;
        return;
    }
    w = textures_[id].w;
    h = textures_[id].h;
}

bool Renderer::texturePixel(TextureId id, int x, int y, float rgba[4]) const {
    if (id >= textures_.size()) return false;
    const Texture& t = textures_[id];
    if (t.pixels.empty() || x < 0 || y < 0 || x >= (int)t.w || y >= (int)t.h) return false;
    const uint8_t* p = &t.pixels[((size_t)y * t.w + x) * 4];
    for (int i = 0; i < 4; ++i) rgba[i] = p[i] / 255.0f;
    return true;
}

TextureId Renderer::createDynamicTexture(uint32_t w, uint32_t h, bool nearest) {
    SDL_Texture* t = SDL_CreateTexture(r_, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STREAMING, (int)w, (int)h);
    if (!t) return 0;
    SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
    SDL_SetTextureScaleMode(t, nearest ? SDL_ScaleModeNearest : SDL_ScaleModeLinear);
    Texture tx;
    tx.tex = t;
    tx.w = w;
    tx.h = h;
    textures_.push_back(std::move(tx));
    return (TextureId)textures_.size() - 1;
}

void Renderer::updateTexture(TextureId id, const void* rgba) {
    if (id >= textures_.size() || !textures_[id].tex) return;
    flush();
    SDL_UpdateTexture(textures_[id].tex, nullptr, rgba, (int)textures_[id].w * 4);
}

TextureId Renderer::sampledVariant(TextureId base, bool, int wrapU, int wrapV) {
    if (base >= textures_.size()) return base;
    for (TextureId i = 0; i < textures_.size(); ++i) {
        const Texture& t = textures_[i];
        if (t.tex == textures_[base].tex && t.wrapU == wrapU && t.wrapV == wrapV) return i;
    }
    Texture v;
    v.tex = textures_[base].tex;
    v.w = textures_[base].w;
    v.h = textures_[base].h;
    v.wrapU = wrapU;
    v.wrapV = wrapV;
    v.alias = true;
    textures_.push_back(std::move(v));
    return (TextureId)textures_.size() - 1;
}

void Renderer::destroyTexture(TextureId id) {
    if (id == 0 || id >= textures_.size()) return;
    flush();
    SDL_Texture* t = textures_[id].tex;
    if (!t) return;
    for (auto& x : textures_)
        if (x.tex == t) x.tex = nullptr, x.pixels.clear();
    SDL_DestroyTexture(t);
}

TextureId Renderer::createRenderTarget(uint32_t w, uint32_t h, bool nearest) {
    SDL_Texture* t = SDL_CreateTexture(r_, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_TARGET, (int)w, (int)h);
    if (!t) {
        std::fprintf(stderr, "[gfx] render target %ux%u: %s\n", w, h, SDL_GetError());
        return 0;
    }
    SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
    SDL_SetTextureScaleMode(t, nearest ? SDL_ScaleModeNearest : SDL_ScaleModeLinear);
    Texture tx;
    tx.tex = t;
    tx.w = w;
    tx.h = h;
    textures_.push_back(std::move(tx));
    return (TextureId)textures_.size() - 1;
}

void Renderer::setTarget(TextureId id) {
    flush();
    SDL_Texture* t = id && id < textures_.size() && textures_[id].tex ? textures_[id].tex : canvas_;
    SDL_SetRenderTarget(r_, t);
    SDL_RenderSetClipRect(r_, nullptr);
    clipped_ = false;
}

void Renderer::clear(Color c) {
    flush();
    SDL_SetRenderDrawBlendMode(r_, SDL_BLENDMODE_NONE);
    SDL_SetRenderDrawColor(r_, u8(c.r), u8(c.g), u8(c.b), u8(c.a));
    SDL_RenderClear(r_);
}

void Renderer::setClip(const float* r) {
    bool on = r != nullptr;
    SDL_Rect c{};
    if (on) {
        c.x = (int)std::floor(r[0]);
        c.y = (int)std::floor(r[1]);
        c.w = std::max(0, (int)std::ceil(r[2]) - c.x);
        c.h = std::max(0, (int)std::ceil(r[3]) - c.y);
    }
    if (on == clipped_ && (!on || std::memcmp(&c, &clip_, sizeof c) == 0)) return;
    flush();
    clipped_ = on;
    clip_ = c;
    SDL_RenderSetClipRect(r_, on ? &clip_ : nullptr);
}

bool Renderer::beginFrame(Color clear) {
    SDL_SetRenderTarget(r_, canvas_);
    SDL_RenderSetClipRect(r_, nullptr);
    clipped_ = false;
    SDL_SetRenderDrawBlendMode(r_, SDL_BLENDMODE_NONE);
    SDL_SetRenderDrawColor(r_, u8(clear.r), u8(clear.g), u8(clear.b), 255);
    SDL_RenderClear(r_);
    material_ = {};
    return true;
}

void Renderer::applyBlend(SDL_Texture* t) {
    SDL_BlendMode m = batchBlend_ == Blend::Additive        ? SDL_BLENDMODE_ADD
                      : batchBlend_ == Blend::Premultiplied ? premul_
                                                            : SDL_BLENDMODE_BLEND;
    SDL_SetTextureBlendMode(t, m);
}

void Renderer::flush() {
    if (idx_.empty()) return;
    if (batchTex_) applyBlend(batchTex_);
    SDL_RenderGeometry(r_, batchTex_, verts_.data(), (int)verts_.size(), idx_.data(), (int)idx_.size());
    verts_.clear();
    idx_.clear();
}

void Renderer::pushQuad(const Texture& t, const float xy[8], const float uv[8], SDL_Color c) {
    if (t.tex != batchTex_ || material_.blend != batchBlend_ || verts_.size() > 60000) {
        flush();
        batchTex_ = t.tex;
        batchBlend_ = material_.blend;
    }
    int base = (int)verts_.size();
    for (int i = 0; i < 4; ++i) {
        SDL_Vertex v;
        v.position = {xy[i * 2], xy[i * 2 + 1]};
        v.color = c;
        v.tex_coord = {uv[i * 2], uv[i * 2 + 1]};
        verts_.push_back(v);
    }
    for (int k : {0, 1, 2, 0, 2, 3}) idx_.push_back(base + k);
}

// Map a wrapped coordinate in [cell, cell+1] to [0,1].
static float wrapCoord(float v, int cell, int mode) {
    float f = v - (float)cell;
    if (mode == 1 && (cell & 1)) f = 1.0f - f;  // mirrored repeat
    return f;
}

void Renderer::drawCorners(TextureId tex, const float xy[8], const float uv[8], Color color) {
    if (tex >= textures_.size()) return;
    const Texture& t = textures_[tex];
    if (!t.tex) return;
    SDL_Color c{u8(color.r), u8(color.g), u8(color.b), u8(color.a)};
    if (c.a == 0) return;

    float umin = std::min({uv[0], uv[2], uv[4], uv[6]}), umax = std::max({uv[0], uv[2], uv[4], uv[6]});
    float vmin = std::min({uv[1], uv[3], uv[5], uv[7]}), vmax = std::max({uv[1], uv[3], uv[5], uv[7]});
    const float eps = 1e-4f;
    bool needWrap = umin < -eps || vmin < -eps || umax > 1 + eps || vmax > 1 + eps;
    if (!needWrap || tex == 0) {
        float cuv[8];
        for (int i = 0; i < 8; ++i) cuv[i] = std::clamp(uv[i], 0.0f, 1.0f);
        pushQuad(t, xy, cuv, c);
        return;
    }
    if (t.wrapU >= 2 && t.wrapV >= 2) {
        float cuv[8];
        for (int i = 0; i < 8; ++i) cuv[i] = std::clamp(uv[i], 0.0f, 1.0f);
        pushQuad(t, xy, cuv, c);
        return;
    }
    // The quad is a parallelogram: position and UV are both affine in (s, t)
    // with s along TL->TR and t along TL->BL. Split at integer UV lines.
    // UV along s: uv(TR)-uv(TL); along t: uv(BL)-uv(TL).
    float u0 = uv[0], v0 = uv[1];
    float dus = uv[2] - uv[0], dvs = uv[3] - uv[1];
    float dut = uv[6] - uv[0], dvt = uv[7] - uv[1];
    // Only axis-aligned UV mapping is handled (what TextureComponent produces).
    if (std::fabs(dvs) > eps || std::fabs(dut) > eps) {
        float cuv[8];
        for (int i = 0; i < 8; ++i) cuv[i] = std::clamp(uv[i], 0.0f, 1.0f);
        pushQuad(t, xy, cuv, c);
        return;
    }
    auto cuts = [&](float a, float d, int mode, std::vector<float>& out) {
        out = {0.0f, 1.0f};
        if (mode >= 2 || std::fabs(d) < eps) return;
        float lo = std::min(a, a + d), hi = std::max(a, a + d);
        for (float k = std::floor(lo) + 1; k < hi; k += 1) out.push_back((k - a) / d);
        std::sort(out.begin(), out.end());
        if (out.size() > 4096) out = {0.0f, 1.0f};
    };
    std::vector<float> ss, ts;
    cuts(u0, dus, t.wrapU, ss);
    cuts(v0, dvt, t.wrapV, ts);
    auto P = [&](float s, float tt, float& x, float& y) {
        x = xy[0] + (xy[2] - xy[0]) * s + (xy[6] - xy[0]) * tt;
        y = xy[1] + (xy[3] - xy[1]) * s + (xy[7] - xy[1]) * tt;
    };
    for (size_t i = 0; i + 1 < ss.size(); ++i)
        for (size_t j = 0; j + 1 < ts.size(); ++j) {
            float s0 = ss[i], s1 = ss[i + 1], t0 = ts[j], t1 = ts[j + 1];
            float ua = u0 + dus * s0, ub = u0 + dus * s1;
            float va = v0 + dvt * t0, vb = v0 + dvt * t1;
            int cu = (int)std::floor((ua + ub) * 0.5f), cv = (int)std::floor((va + vb) * 0.5f);
            float q[8], quv[8];
            P(s0, t0, q[0], q[1]);
            P(s1, t0, q[2], q[3]);
            P(s1, t1, q[4], q[5]);
            P(s0, t1, q[6], q[7]);
            auto U = [&](float u) { return t.wrapU >= 2 ? std::clamp(u, 0.f, 1.f) : wrapCoord(u, cu, t.wrapU); };
            auto V = [&](float v) { return t.wrapV >= 2 ? std::clamp(v, 0.f, 1.f) : wrapCoord(v, cv, t.wrapV); };
            quv[0] = U(ua), quv[1] = V(va);
            quv[2] = U(ub), quv[3] = V(va);
            quv[4] = U(ub), quv[5] = V(vb);
            quv[6] = U(ua), quv[7] = V(vb);
            pushQuad(t, q, quv, c);
        }
}

void Renderer::drawRect(TextureId tex, float x, float y, float w, float h, Color color, float u0,
                        float v0, float u1, float v1) {
    const float xy[8] = {x, y, x + w, y, x + w, y + h, x, y + h};
    const float uv[8] = {u0, v0, u1, v0, u1, v1, u0, v1};
    drawCorners(tex, xy, uv, color);
}

bool Renderer::readCanvas(std::vector<uint8_t>& rgba) {
    flush();
    SDL_Texture* prev = SDL_GetRenderTarget(r_);
    SDL_SetRenderTarget(r_, canvas_);
    rgba.resize((size_t)kCanvasW * kCanvasH * 4);
    bool ok = SDL_RenderReadPixels(r_, nullptr, SDL_PIXELFORMAT_ABGR8888, rgba.data(), kCanvasW * 4) == 0;
    SDL_SetRenderTarget(r_, prev);
    return ok;
}

void Renderer::endFrame() {
    flush();
    SDL_RenderSetClipRect(r_, nullptr);
    clipped_ = false;
    if (record_) {
        std::vector<uint8_t> px;
        if (readCanvas(px)) std::fwrite(px.data(), 1, px.size(), record_);
        if (onRecorded_) onRecorded_();
    }
    if (!capturePath_.empty()) {
        std::vector<uint8_t> px;
        if (readCanvas(px))
            stbi_write_png(capturePath_.c_str(), kCanvasW, kCanvasH, 4, px.data(), kCanvasW * 4);
        capturePath_.clear();
    }
    SDL_SetRenderTarget(r_, nullptr);
    SDL_SetRenderDrawColor(r_, 0, 0, 0, 255);
    SDL_RenderClear(r_);
    int ww, wh;
    SDL_GetRendererOutputSize(r_, &ww, &wh);
    float scale = std::min((float)ww / kCanvasW, (float)wh / kCanvasH);
    SDL_Rect dst;
    dst.w = (int)std::lround(kCanvasW * scale);
    dst.h = (int)std::lround(kCanvasH * scale);
    dst.x = (ww - dst.w) / 2;
    dst.y = (wh - dst.h) / 2;
    SDL_SetTextureBlendMode(canvas_, SDL_BLENDMODE_NONE);
    SDL_RenderCopy(r_, canvas_, nullptr, &dst);
    SDL_RenderPresent(r_);
}

}  // namespace oc
