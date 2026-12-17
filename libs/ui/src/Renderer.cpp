#include "rgsdaw/ui/Renderer.h"

#include "../shaders/generated/QuadShaders.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace rgsdaw::ui {

namespace {
constexpr SDL_GPUTextureFormat kCanvasFormat = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;

struct ScreenUniforms {
    float width;
    float height;
    float unused[2];
};
} // namespace

struct Renderer::Impl {
    SDL_GPUDevice* device = nullptr;
    SDL_Window* window = nullptr; // null in offscreen mode
    SDL_GPUGraphicsPipeline* pipeline = nullptr;
    SDL_GPUSampler* sampler = nullptr;
    SDL_GPUTexture* atlasTexture = nullptr;
    SDL_GPUSampler* imageSampler = nullptr;
    SDL_GPUTexture* imageTexture = nullptr;     // 2D array: 1x1x1 until a layer is set
    bool imageFullSize = false;
    std::vector<std::pair<int, std::vector<std::uint8_t>>> pendingImages;
    SDL_GPUTransferBuffer* imageUpload = nullptr;
    int atlasSize = 0;
    std::uint32_t atlasGeneration = ~0u;
    SDL_GPUTexture* canvas = nullptr;
    int canvasWidth = 0;
    int canvasHeight = 0;
    SDL_GPUBuffer* vertexBuffer = nullptr;
    SDL_GPUBuffer* indexBuffer = nullptr;
    std::uint32_t vertexCapacity = 0; // bytes
    std::uint32_t indexCapacity = 0;  // bytes
    SDL_GPUTransferBuffer* upload = nullptr;
    std::uint32_t uploadCapacity = 0;

    ~Impl() {
        if (device == nullptr) {
            return;
        }
        SDL_WaitForGPUIdle(device);
        if (upload) SDL_ReleaseGPUTransferBuffer(device, upload);
        if (vertexBuffer) SDL_ReleaseGPUBuffer(device, vertexBuffer);
        if (indexBuffer) SDL_ReleaseGPUBuffer(device, indexBuffer);
        if (canvas) SDL_ReleaseGPUTexture(device, canvas);
        if (atlasTexture) SDL_ReleaseGPUTexture(device, atlasTexture);
        if (imageTexture) SDL_ReleaseGPUTexture(device, imageTexture);
        if (imageSampler) SDL_ReleaseGPUSampler(device, imageSampler);
        if (imageUpload) SDL_ReleaseGPUTransferBuffer(device, imageUpload);
        if (sampler) SDL_ReleaseGPUSampler(device, sampler);
        if (pipeline) SDL_ReleaseGPUGraphicsPipeline(device, pipeline);
        if (window) SDL_ReleaseWindowFromGPUDevice(device, window);
        SDL_DestroyGPUDevice(device);
    }

    bool Init(std::string& error) {
        device = SDL_CreateGPUDevice(SDL_GPU_SHADERFORMAT_SPIRV | SDL_GPU_SHADERFORMAT_MSL, false, nullptr);
        if (device == nullptr) {
            error = std::string("no usable GPU device: ") + SDL_GetError();
            return false;
        }
        if (window != nullptr && !SDL_ClaimWindowForGPUDevice(device, window)) {
            error = std::string("cannot use the window for GPU drawing: ") + SDL_GetError();
            window = nullptr;
            return false;
        }
        if (window != nullptr) {
            // VSYNC: never draw faster than the screen, and never spin.
            SDL_SetGPUSwapchainParameters(device, window, SDL_GPU_SWAPCHAINCOMPOSITION_SDR,
                                          SDL_GPU_PRESENTMODE_VSYNC);
        }
        return CreatePipeline(error) && CreateSampler(error) && CreateImages(error);
    }

    SDL_GPUShader* MakeShader(SDL_GPUShaderStage stage, std::uint32_t samplers, std::uint32_t uniforms) {
        SDL_GPUShaderCreateInfo info{};
        info.stage = stage;
        info.num_samplers = samplers;
        info.num_uniform_buffers = uniforms;
        const SDL_GPUShaderFormat formats = SDL_GetGPUShaderFormats(device);
        if (formats & SDL_GPU_SHADERFORMAT_SPIRV) {
            info.format = SDL_GPU_SHADERFORMAT_SPIRV;
            info.entrypoint = "main";
            if (stage == SDL_GPU_SHADERSTAGE_VERTEX) {
                info.code = shaders::kQuadVertexSpirv;
                info.code_size = sizeof(shaders::kQuadVertexSpirv);
            } else {
                info.code = shaders::kQuadFragmentSpirv;
                info.code_size = sizeof(shaders::kQuadFragmentSpirv);
            }
        } else if (formats & SDL_GPU_SHADERFORMAT_MSL) {
            info.format = SDL_GPU_SHADERFORMAT_MSL;
            info.entrypoint = stage == SDL_GPU_SHADERSTAGE_VERTEX ? "quad_vertex" : "quad_fragment";
            info.code = reinterpret_cast<const Uint8*>(shaders::kQuadMetalSource);
            info.code_size = sizeof(shaders::kQuadMetalSource) - 1;
        } else {
            return nullptr;
        }
        return SDL_CreateGPUShader(device, &info);
    }

    bool CreatePipeline(std::string& error) {
        SDL_GPUShader* vs = MakeShader(SDL_GPU_SHADERSTAGE_VERTEX, 0, 1);
        SDL_GPUShader* fs = MakeShader(SDL_GPU_SHADERSTAGE_FRAGMENT, 2, 0);
        if (vs == nullptr || fs == nullptr) {
            error = std::string("cannot create UI shaders: ") + SDL_GetError();
            if (vs) SDL_ReleaseGPUShader(device, vs);
            if (fs) SDL_ReleaseGPUShader(device, fs);
            return false;
        }

        SDL_GPUVertexBufferDescription bufferDesc{};
        bufferDesc.slot = 0;
        bufferDesc.pitch = sizeof(Vertex);
        bufferDesc.input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX;

        SDL_GPUVertexAttribute attributes[6]{};
        attributes[0] = {0, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, offsetof(Vertex, x)};
        attributes[1] = {1, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, offsetof(Vertex, u)};
        attributes[2] = {2, 0, SDL_GPU_VERTEXELEMENTFORMAT_UBYTE4_NORM, offsetof(Vertex, r)};
        attributes[3] = {3, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, offsetof(Vertex, lx)};
        attributes[4] = {4, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, offsetof(Vertex, p0)};
        attributes[5] = {5, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT, offsetof(Vertex, kind)};

        SDL_GPUColorTargetDescription target{};
        target.format = kCanvasFormat;
        target.blend_state.enable_blend = true;
        target.blend_state.src_color_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA;
        target.blend_state.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
        target.blend_state.color_blend_op = SDL_GPU_BLENDOP_ADD;
        target.blend_state.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        target.blend_state.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
        target.blend_state.alpha_blend_op = SDL_GPU_BLENDOP_ADD;

        SDL_GPUGraphicsPipelineCreateInfo info{};
        info.vertex_shader = vs;
        info.fragment_shader = fs;
        info.vertex_input_state.vertex_buffer_descriptions = &bufferDesc;
        info.vertex_input_state.num_vertex_buffers = 1;
        info.vertex_input_state.vertex_attributes = attributes;
        info.vertex_input_state.num_vertex_attributes = 6;
        info.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
        info.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
        info.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
        info.target_info.color_target_descriptions = &target;
        info.target_info.num_color_targets = 1;

        pipeline = SDL_CreateGPUGraphicsPipeline(device, &info);
        SDL_ReleaseGPUShader(device, vs);
        SDL_ReleaseGPUShader(device, fs);
        if (pipeline == nullptr) {
            error = std::string("cannot create UI pipeline: ") + SDL_GetError();
            return false;
        }
        return true;
    }

    bool CreateSampler(std::string& error) {
        SDL_GPUSamplerCreateInfo info{};
        info.min_filter = SDL_GPU_FILTER_NEAREST;
        info.mag_filter = SDL_GPU_FILTER_NEAREST;
        info.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_NEAREST;
        info.address_mode_u = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
        info.address_mode_v = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
        info.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
        sampler = SDL_CreateGPUSampler(device, &info);
        if (sampler == nullptr) {
            error = std::string("cannot create sampler: ") + SDL_GetError();
            return false;
        }
        return true;
    }

    SDL_GPUBuffer* GrowBuffer(SDL_GPUBuffer* buffer, std::uint32_t& capacity, std::uint32_t needed,
                              SDL_GPUBufferUsageFlags usage) {
        if (needed <= capacity && buffer != nullptr) {
            return buffer;
        }
        if (buffer != nullptr) {
            SDL_ReleaseGPUBuffer(device, buffer);
        }
        capacity = std::max<std::uint32_t>(needed, std::max<std::uint32_t>(capacity * 2, 64 * 1024));
        SDL_GPUBufferCreateInfo info{};
        info.usage = usage;
        info.size = capacity;
        return SDL_CreateGPUBuffer(device, &info);
    }

    void EnsureUploadCapacity(std::uint32_t needed) {
        if (needed <= uploadCapacity && upload != nullptr) {
            return;
        }
        if (upload != nullptr) {
            SDL_ReleaseGPUTransferBuffer(device, upload);
        }
        uploadCapacity = std::max<std::uint32_t>(needed, std::max<std::uint32_t>(uploadCapacity * 2, 256 * 1024));
        SDL_GPUTransferBufferCreateInfo info{};
        info.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
        info.size = uploadCapacity;
        upload = SDL_CreateGPUTransferBuffer(device, &info);
    }

    void EnsureCanvas(int width, int height) {
        if (canvas != nullptr && width == canvasWidth && height == canvasHeight) {
            return;
        }
        if (canvas != nullptr) {
            SDL_ReleaseGPUTexture(device, canvas);
        }
        SDL_GPUTextureCreateInfo info{};
        info.type = SDL_GPU_TEXTURETYPE_2D;
        info.format = kCanvasFormat;
        info.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
        info.width = static_cast<Uint32>(width);
        info.height = static_cast<Uint32>(height);
        info.layer_count_or_depth = 1;
        info.num_levels = 1;
        canvas = SDL_CreateGPUTexture(device, &info);
        canvasWidth = width;
        canvasHeight = height;
    }

    SDL_GPUTexture* MakeImageTexture(int size, int layers) {
        SDL_GPUTextureCreateInfo info{};
        info.type = SDL_GPU_TEXTURETYPE_2D_ARRAY;
        info.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
        info.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
        info.width = static_cast<Uint32>(size);
        info.height = static_cast<Uint32>(size);
        info.layer_count_or_depth = static_cast<Uint32>(layers);
        info.num_levels = 1;
        return SDL_CreateGPUTexture(device, &info);
    }

    bool CreateImages(std::string& error) {
        SDL_GPUSamplerCreateInfo info{};
        info.min_filter = SDL_GPU_FILTER_LINEAR;
        info.mag_filter = SDL_GPU_FILTER_LINEAR;
        info.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_NEAREST;
        info.address_mode_u = SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
        info.address_mode_v = SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
        info.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
        imageSampler = SDL_CreateGPUSampler(device, &info);
        imageTexture = MakeImageTexture(1, 1);
        if (imageSampler == nullptr || imageTexture == nullptr) {
            error = std::string("cannot create image texture: ") + SDL_GetError();
            return false;
        }
        return true;
    }

    // Uploads pending image layers in their own command buffer.
    void UploadImages() {
        if (pendingImages.empty()) return;
        if (!imageFullSize) {
            SDL_GPUTexture* full = MakeImageTexture(kImageLayerSize, kImageLayers);
            if (full == nullptr) {
                pendingImages.clear();
                return;
            }
            SDL_ReleaseGPUTexture(device, imageTexture);
            imageTexture = full;
            imageFullSize = true;
        }
        constexpr Uint32 kLayerBytes = static_cast<Uint32>(kImageLayerSize) * kImageLayerSize * 4u;
        if (imageUpload == nullptr) {
            SDL_GPUTransferBufferCreateInfo t{};
            t.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
            t.size = kLayerBytes;
            imageUpload = SDL_CreateGPUTransferBuffer(device, &t);
            if (imageUpload == nullptr) return;
        }
        for (auto& [layer, pixels] : pendingImages) {
            auto* mapped = static_cast<std::uint8_t*>(SDL_MapGPUTransferBuffer(device, imageUpload, true));
            if (mapped == nullptr) break;
            std::memcpy(mapped, pixels.data(), kLayerBytes);
            SDL_UnmapGPUTransferBuffer(device, imageUpload);
            SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(device);
            if (cmd == nullptr) break;
            SDL_GPUCopyPass* copy = SDL_BeginGPUCopyPass(cmd);
            SDL_GPUTextureTransferInfo src{};
            src.transfer_buffer = imageUpload;
            src.pixels_per_row = static_cast<Uint32>(kImageLayerSize);
            src.rows_per_layer = static_cast<Uint32>(kImageLayerSize);
            SDL_GPUTextureRegion dst{};
            dst.texture = imageTexture;
            dst.layer = static_cast<Uint32>(layer);
            dst.w = static_cast<Uint32>(kImageLayerSize);
            dst.h = static_cast<Uint32>(kImageLayerSize);
            dst.d = 1;
            SDL_UploadToGPUTexture(copy, &src, &dst, false);
            SDL_EndGPUCopyPass(copy);
            SDL_GPUFence* fence = SDL_SubmitGPUCommandBufferAndAcquireFence(cmd);
            if (fence != nullptr) {
                SDL_WaitForGPUFences(device, true, &fence, 1); // the buffer is reused for the next layer
                SDL_ReleaseGPUFence(device, fence);
            }
        }
        pendingImages.clear();
        SDL_ReleaseGPUTransferBuffer(device, imageUpload); // 4 MB, only needed while switching skins
        imageUpload = nullptr;
    }

    void EnsureAtlasTexture(int size) {
        if (atlasTexture != nullptr && atlasSize == size) {
            return;
        }
        if (atlasTexture != nullptr) {
            SDL_ReleaseGPUTexture(device, atlasTexture);
        }
        SDL_GPUTextureCreateInfo info{};
        info.type = SDL_GPU_TEXTURETYPE_2D;
        info.format = SDL_GPU_TEXTUREFORMAT_R8_UNORM;
        info.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
        info.width = static_cast<Uint32>(size);
        info.height = static_cast<Uint32>(size);
        info.layer_count_or_depth = 1;
        info.num_levels = 1;
        atlasTexture = SDL_CreateGPUTexture(device, &info);
        atlasSize = size;
    }
};

Renderer::Renderer(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
Renderer::~Renderer() = default;

std::unique_ptr<Renderer> Renderer::CreateForWindow(SDL_Window* window, std::string& error) {
    auto impl = std::make_unique<Impl>();
    impl->window = window;
    if (!impl->Init(error)) {
        return nullptr;
    }
    return std::unique_ptr<Renderer>(new Renderer(std::move(impl)));
}

std::unique_ptr<Renderer> Renderer::CreateOffscreen(std::string& error) {
    auto impl = std::make_unique<Impl>();
    if (!impl->Init(error)) {
        return nullptr;
    }
    return std::unique_ptr<Renderer>(new Renderer(std::move(impl)));
}

void Renderer::SetImageLayer(int layer, std::vector<std::uint8_t> rgba) {
    if (layer < 0 || layer >= kImageLayers) return;
    if (rgba.size() != static_cast<std::size_t>(kImageLayerSize) * kImageLayerSize * 4u) return;
    auto& pending = impl_->pendingImages;
    pending.erase(std::remove_if(pending.begin(), pending.end(), [&](const auto& p) { return p.first == layer; }), pending.end());
    pending.emplace_back(layer, std::move(rgba));
}

std::string Renderer::DriverName() const {
    const char* name = SDL_GetGPUDeviceDriver(impl_->device);
    return name != nullptr ? name : "unknown";
}

bool Renderer::Render(const DisplayList& list, GlyphAtlas& atlas, const Rect& damage, int width, int height) {
    return Render(list, atlas, std::vector<Rect>{damage}, width, height);
}

bool Renderer::Render(const DisplayList& list, GlyphAtlas& atlas, const std::vector<Rect>& damageRects, int width, int height) {
    Impl& d = *impl_;
    if (width <= 0 || height <= 0) {
        return false;
    }
    d.EnsureCanvas(width, height);
    d.EnsureAtlasTexture(atlas.Size());
    d.UploadImages();

    // Upload sizes: vertices, indices, and any atlas rows that changed.
    const auto vertexBytes = static_cast<std::uint32_t>(list.Vertices().size() * sizeof(Vertex));
    const auto indexBytes = static_cast<std::uint32_t>(list.Indices().size() * sizeof(std::uint32_t));
    const bool atlasReplaced = d.atlasGeneration != atlas.Generation();
    const int atlasTop = atlasReplaced ? 0 : atlas.DirtyTop();
    const int atlasBottom = atlasReplaced ? atlas.Size() : atlas.DirtyBottom();
    const bool uploadAtlas = atlasReplaced || atlas.Dirty();
    const auto atlasBytes = uploadAtlas ? static_cast<std::uint32_t>((atlasBottom - atlasTop) * atlas.Size()) : 0u;
    const std::uint32_t atlasOffset = (vertexBytes + indexBytes + 15u) & ~15u;
    d.EnsureUploadCapacity(atlasOffset + atlasBytes + 16);

    d.vertexBuffer = d.GrowBuffer(d.vertexBuffer, d.vertexCapacity, std::max(vertexBytes, 1u), SDL_GPU_BUFFERUSAGE_VERTEX);
    d.indexBuffer = d.GrowBuffer(d.indexBuffer, d.indexCapacity, std::max(indexBytes, 1u), SDL_GPU_BUFFERUSAGE_INDEX);

    auto* mapped = static_cast<std::uint8_t*>(SDL_MapGPUTransferBuffer(d.device, d.upload, true));
    if (mapped == nullptr) {
        return false;
    }
    if (vertexBytes > 0) std::memcpy(mapped, list.Vertices().data(), vertexBytes);
    if (indexBytes > 0) std::memcpy(mapped + vertexBytes, list.Indices().data(), indexBytes);
    if (atlasBytes > 0) {
        std::memcpy(mapped + atlasOffset, atlas.Pixels().data() + static_cast<std::size_t>(atlasTop) * static_cast<std::size_t>(atlas.Size()), atlasBytes);
    }
    SDL_UnmapGPUTransferBuffer(d.device, d.upload);

    SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(d.device);
    if (cmd == nullptr) {
        return false;
    }

    SDL_GPUCopyPass* copy = SDL_BeginGPUCopyPass(cmd);
    if (vertexBytes > 0) {
        SDL_GPUTransferBufferLocation src{d.upload, 0};
        SDL_GPUBufferRegion dst{d.vertexBuffer, 0, vertexBytes};
        SDL_UploadToGPUBuffer(copy, &src, &dst, true);
    }
    if (indexBytes > 0) {
        SDL_GPUTransferBufferLocation src{d.upload, vertexBytes};
        SDL_GPUBufferRegion dst{d.indexBuffer, 0, indexBytes};
        SDL_UploadToGPUBuffer(copy, &src, &dst, true);
    }
    if (atlasBytes > 0) {
        SDL_GPUTextureTransferInfo src{};
        src.transfer_buffer = d.upload;
        src.offset = atlasOffset;
        src.pixels_per_row = static_cast<Uint32>(atlas.Size());
        src.rows_per_layer = static_cast<Uint32>(atlasBottom - atlasTop);
        SDL_GPUTextureRegion dst{};
        dst.texture = d.atlasTexture;
        dst.y = static_cast<Uint32>(atlasTop);
        dst.w = static_cast<Uint32>(atlas.Size());
        dst.h = static_cast<Uint32>(atlasBottom - atlasTop);
        dst.d = 1;
        SDL_UploadToGPUTexture(copy, &src, &dst, false);
        atlas.MarkUploaded();
        d.atlasGeneration = atlas.Generation();
    }
    SDL_EndGPUCopyPass(copy);

    // Draw into the canvas, keeping what's there and clipping to each damaged area.
    const Rect screen{0, 0, static_cast<float>(width), static_cast<float>(height)};
    bool anyDamage = false;
    for (const Rect& r : damageRects) anyDamage = anyDamage || !Intersect(r, screen).Empty();
    if (anyDamage && indexBytes > 0) {
        SDL_GPUColorTargetInfo target{};
        target.texture = d.canvas;
        target.load_op = SDL_GPU_LOADOP_LOAD;
        target.store_op = SDL_GPU_STOREOP_STORE;
        SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(cmd, &target, 1, nullptr);
        SDL_BindGPUGraphicsPipeline(pass, d.pipeline);
        const SDL_GPUViewport viewport{0, 0, static_cast<float>(width), static_cast<float>(height), 0, 1};
        SDL_SetGPUViewport(pass, &viewport);
        auto setScissor = [pass](const Rect& r) {
            const SDL_Rect scissor{static_cast<int>(std::floor(r.x)), static_cast<int>(std::floor(r.y)),
                                   std::max(0, static_cast<int>(std::ceil(r.Right()) - std::floor(r.x))),
                                   std::max(0, static_cast<int>(std::ceil(r.Bottom()) - std::floor(r.y)))};
            SDL_SetGPUScissor(pass, &scissor);
        };
        const SDL_GPUBufferBinding vb{d.vertexBuffer, 0};
        SDL_BindGPUVertexBuffers(pass, 0, &vb, 1);
        const SDL_GPUBufferBinding ib{d.indexBuffer, 0};
        SDL_BindGPUIndexBuffer(pass, &ib, SDL_GPU_INDEXELEMENTSIZE_32BIT);
        const SDL_GPUTextureSamplerBinding tex[2] = {{d.atlasTexture, d.sampler}, {d.imageTexture, d.imageSampler}};
        SDL_BindGPUFragmentSamplers(pass, 0, tex, 2);
        const ScreenUniforms uniforms{static_cast<float>(width), static_cast<float>(height), {0, 0}};
        SDL_PushGPUVertexUniformData(cmd, 0, &uniforms, sizeof(uniforms));
        // For each damaged area: one draw per clip range, scissored to
        // (damaged area AND the range's clip rect).
        const auto total = static_cast<std::uint32_t>(list.Indices().size());
        for (const Rect& damage : damageRects) {
            const Rect clip = Intersect(damage, screen);
            if (clip.Empty()) continue;
            std::uint32_t start = 0;
            Rect current = clip;
            auto drawUpTo = [&](std::uint32_t end) {
                if (end > start && !current.Empty()) {
                    setScissor(current);
                    SDL_DrawGPUIndexedPrimitives(pass, end - start, 1, start, 0, 0);
                }
                start = end;
            };
            for (const DisplayList::ClipRange& range : list.Clips()) {
                drawUpTo(std::min(range.firstIndex, total));
                current = range.clipped ? Intersect(clip, range.rect) : clip;
            }
            drawUpTo(total);
        }
        SDL_EndGPURenderPass(pass);
    }

    if (d.window != nullptr) {
        SDL_GPUTexture* swapchain = nullptr;
        Uint32 swapWidth = 0;
        Uint32 swapHeight = 0;
        if (!SDL_WaitAndAcquireGPUSwapchainTexture(cmd, d.window, &swapchain, &swapWidth, &swapHeight) ||
            swapchain == nullptr) {
            SDL_SubmitGPUCommandBuffer(cmd);
            return false;
        }
        SDL_GPUBlitInfo blit{};
        blit.source.texture = d.canvas;
        blit.source.w = static_cast<Uint32>(width);
        blit.source.h = static_cast<Uint32>(height);
        blit.destination.texture = swapchain;
        blit.destination.w = std::min<Uint32>(swapWidth, static_cast<Uint32>(width));
        blit.destination.h = std::min<Uint32>(swapHeight, static_cast<Uint32>(height));
        blit.source.w = blit.destination.w;
        blit.source.h = blit.destination.h;
        blit.load_op = SDL_GPU_LOADOP_DONT_CARE;
        blit.filter = SDL_GPU_FILTER_NEAREST;
        SDL_BlitGPUTexture(cmd, &blit);
    }
    return SDL_SubmitGPUCommandBuffer(cmd);
}

std::vector<std::uint8_t> Renderer::ReadCanvas() {
    Impl& d = *impl_;
    std::vector<std::uint8_t> pixels;
    if (d.canvas == nullptr) {
        return pixels;
    }
    const auto bytes = static_cast<std::uint32_t>(d.canvasWidth * d.canvasHeight * 4);
    SDL_GPUTransferBufferCreateInfo info{};
    info.usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD;
    info.size = bytes;
    SDL_GPUTransferBuffer* download = SDL_CreateGPUTransferBuffer(d.device, &info);

    SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(d.device);
    SDL_GPUCopyPass* copy = SDL_BeginGPUCopyPass(cmd);
    SDL_GPUTextureRegion src{};
    src.texture = d.canvas;
    src.w = static_cast<Uint32>(d.canvasWidth);
    src.h = static_cast<Uint32>(d.canvasHeight);
    src.d = 1;
    SDL_GPUTextureTransferInfo dst{};
    dst.transfer_buffer = download;
    SDL_DownloadFromGPUTexture(copy, &src, &dst);
    SDL_EndGPUCopyPass(copy);
    SDL_GPUFence* fence = SDL_SubmitGPUCommandBufferAndAcquireFence(cmd);
    SDL_WaitForGPUFences(d.device, true, &fence, 1);
    SDL_ReleaseGPUFence(d.device, fence);

    const auto* mapped = static_cast<const std::uint8_t*>(SDL_MapGPUTransferBuffer(d.device, download, false));
    if (mapped != nullptr) {
        pixels.assign(mapped, mapped + bytes);
        SDL_UnmapGPUTransferBuffer(d.device, download);
    }
    SDL_ReleaseGPUTransferBuffer(d.device, download);
    return pixels;
}

} // namespace rgsdaw::ui
