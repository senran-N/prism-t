#pragma once

#include "domain.h"
#include "i18n.h"
#include "theme.h"

#include <inlay/inlay.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace prismt {

struct ReviewNodeSelection {
    std::string page_id;
    std::string node_id;
    int index = -1;
};

class StudioInlayPanels {
public:
    StudioInlayPanels() = default;
    ~StudioInlayPanels() noexcept;

    StudioInlayPanels(const StudioInlayPanels&) = delete;
    StudioInlayPanels& operator=(const StudioInlayPanels&) = delete;

    void init(etch::Context* ctx, bool eager_quality_surface = true) noexcept;
    InlaySurface* type_surface() const noexcept {return type_surface_;}
    std::vector<JsonValue> render_typography(const JsonValue& state);
    void ensure_quality_surface() noexcept;
    void shutdown() noexcept;
    void set_locale(UiLang lang) noexcept;

    void sync_narrative_doc(
        const Work* work,
        const PageDomModel* page,
        const WorkPersonas* personas,
        UiLang lang = UiLang::Zh);

    InlayDocResult render_narrative_doc(
        const MangaPalette& palette,
        float avail_width,
        std::optional<float> fixed_height = std::nullopt) noexcept;

    void sync_quality_state(
        const PageDomModel* page,
        const MangaPalette& palette,
        UiLang lang = UiLang::Zh, bool loading = false);

    std::optional<ReviewNodeSelection> render_quality_surface(
        etch::Context* ctx,
        const MangaPalette& palette,
        const StudioFonts& fonts,
        float avail_width = 0.0f,
        float avail_height = 0.0f) noexcept;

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

    InlaySurfaceStats quality_stats() const noexcept;
    std::string quality_error() const;
    uint32_t narrative_revision() const noexcept;
    uint32_t narrative_block_count() const noexcept;
    InlayDoc* narrative_doc() const noexcept { return narrative_doc_; }
    InlaySurface* quality_surface() const noexcept { return quality_surface_; }
    InlayImageLoader* thumb_loader() const noexcept { return thumb_loader_; }

private:
    etch::Context* ctx_ = nullptr;
    InlayDoc* narrative_doc_ = nullptr;
    InlaySurface* type_surface_ = nullptr;
    std::string last_type_json_;
    std::vector<JsonValue> type_events_;
    InlaySurface* quality_surface_ = nullptr;
    InlayImageLoader* thumb_loader_ = nullptr;
    UiLang last_locale_ = UiLang::Zh;

    std::string last_narrative_md_;
    std::string last_quality_json_;
    std::optional<ReviewNodeSelection> review_selection_;
    int64_t quality_page_id_ = 0;
    size_t review_offset_ = 0;
};

}
