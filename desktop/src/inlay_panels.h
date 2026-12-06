#pragma once

#include "domain.h"
#include "i18n.h"
#include "theme.h"

#include <inlay/inlay.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace prismt {

class StudioInlayPanels {
public:
    StudioInlayPanels() = default;
    ~StudioInlayPanels() noexcept;

    StudioInlayPanels(const StudioInlayPanels&) = delete;
    StudioInlayPanels& operator=(const StudioInlayPanels&) = delete;

    void init(etch::Context* ctx) noexcept;
    void shutdown() noexcept;

    // Rebuilds narrative Markdown (TeX invariants, Mermaid reading-order DAG,
    // character-relation graph, and node audit table) ONLY when content changes.
    void sync_narrative_doc(
        const Work* work,
        const PageDomModel* page,
        const WorkPersonas* personas,
        UiLang lang = UiLang::Zh);

    // Renders the narrative InlayDoc with comic-ink styling matched to `palette`.
    // Pass avail_height == 0 for auto-height layout, or > 0 for fixed scrollable viewport.
    InlayDocResult render_narrative_doc(
        const MangaPalette& palette,
        float avail_width,
        float avail_height = 0.0f) noexcept;

    // Updates QuickJS-NG telemetry surface state JSON ONLY when domain telemetry changes
    // (0 idle JS ticks on unchanged frames). Live Etch FrameStats update the zero-copy native slot.
    void sync_telemetry_state(
        const PageDomModel* page,
        const HealthInfo& health,
        const StoreStats& stats,
        const MangaPalette& palette,
        const etch::FrameStats& frame_stats,
        UiLang lang = UiLang::Zh);

    // Renders the QuickJS-NG TSX Telemetry & Optical Invariants dashboard (including the
    // bound native C++ `<Slot name="gpu-bars" />`) and optional F12 inspector overlay.
    void render_telemetry_surface(
        etch::Context* ctx,
        const MangaPalette& palette,
        const StudioFonts& fonts,
        float avail_width = 0.0f,
        float avail_height = 0.0f) noexcept;

    void set_inspector_open(bool open) noexcept;
    bool inspector_open() const noexcept;

    // Thumbnail LRU cache helpers wrapping InlayImageLoader.
    bool request_thumb_memory(
        const std::string& key,
        const std::vector<uint8_t>& encoded_bytes,
        bool srgb = true) noexcept;
    bool request_thumb_memory(
        const std::string& key,
        const void* data,
        size_t size_bytes,
        bool srgb = true) noexcept;
    uint32_t poll_thumbs(uint32_t max_uploads = 4u) noexcept;
    bool resolve_thumb(const std::string& key, InlayImageResult* out_tex) const noexcept;
    InlayImageLoadStatus thumb_status(const std::string& key) const noexcept;
    uint32_t thumb_epoch() const noexcept;

    // Diagnostic & test inspection accessors.
    InlaySurfaceStats telemetry_stats() const noexcept;
    std::string telemetry_error() const;
    uint32_t narrative_revision() const noexcept;
    uint32_t narrative_block_count() const noexcept;
    InlayDoc* narrative_doc() const noexcept { return narrative_doc_; }
    InlaySurface* telemetry_surface() const noexcept { return telemetry_surface_; }
    InlayImageLoader* thumb_loader() const noexcept { return thumb_loader_; }

private:
    struct GpuSlotSnapshot {
        uint32_t draw_calls = 0u;
        uint32_t prim_count = 0u;
        float arena_kb = 0.0f;
        float frame_ms = 0.0f;
        int unmasked_linf = 0;
        double bit_exact_ratio = 1.0;
        double analyze_ms = 0.0;
        double render_ms = 0.0;
        UiLang ui_lang = UiLang::Zh;
        MangaPalette palette = sakuga_paper_palette();
        StudioFonts fonts = {};
    };

    static void render_gpu_bars_slot_(
        InlaySurface* surface,
        uint32_t element_id,
        float width_px,
        float height_px,
        EtchStr props_json,
        void* user_data) noexcept;

    etch::Context* ctx_ = nullptr;
    InlayDoc* narrative_doc_ = nullptr;
    InlaySurface* telemetry_surface_ = nullptr;
    InlayImageLoader* thumb_loader_ = nullptr;

    std::string last_narrative_md_;
    std::string last_telemetry_json_;
    GpuSlotSnapshot slot_snapshot_ = {};
};

} // namespace prismt
