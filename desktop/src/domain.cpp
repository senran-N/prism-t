#include "domain.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace prismt {

namespace {

std::array<int, 4> parse_int4(const JsonValue& j, std::array<int, 4> def) {
    if (!j.is_array()) return def;
    const auto& arr = j.as_array();
    if (arr.size() < 4) return def;
    return {
        arr[0].as_int(def[0]),
        arr[1].as_int(def[1]),
        arr[2].as_int(def[2]),
        arr[3].as_int(def[3]),
    };
}

JsonValue make_int4(const std::array<int, 4>& v) {
    JsonValue::Array arr;
    arr.reserve(4);
    for (int x : v) {
        arr.emplace_back(x);
    }
    return JsonValue(std::move(arr));
}

std::vector<std::string> parse_string_list(const JsonValue& j) {
    std::vector<std::string> out;
    if (!j.is_array()) return out;
    const auto& arr = j.as_array();
    out.reserve(arr.size());
    for (const auto& item : arr) {
        if (item.is_string()) {
            out.push_back(item.as_string_ref());
        }
    }
    return out;
}

JsonValue make_string_list(const std::vector<std::string>& items) {
    JsonValue::Array arr;
    arr.reserve(items.size());
    for (const auto& s : items) {
        arr.emplace_back(s);
    }
    return JsonValue(std::move(arr));
}

std::map<std::string, std::string> parse_string_map(const JsonValue& j) {
    std::map<std::string, std::string> out;
    if (!j.is_object()) return out;
    for (const auto& kv : j.as_object()) {
        if (kv.second.is_string()) {
            out[kv.first] = kv.second.as_string_ref();
        }
    }
    return out;
}

std::vector<RubyPair> parse_ruby_pairs(const JsonValue& j) {
    std::vector<RubyPair> out;
    if (!j.is_array()) return out;
    const auto& arr = j.as_array();
    out.reserve(arr.size());
    for (const auto& item : arr) {
        if (!item.is_object()) continue;
        RubyPair rp;
        rp.base = item.get_string("base");
        rp.ruby = item.get_string("ruby");
        rp.char_start = item.get_int("char_start");
        rp.char_end = item.get_int("char_end");
        out.push_back(std::move(rp));
    }
    return out;
}

JsonValue make_ruby_pairs(const std::vector<RubyPair>& pairs) {
    JsonValue::Array arr;
    arr.reserve(pairs.size());
    for (const auto& rp : pairs) {
        JsonValue o = JsonValue::object();
        o.set("base", rp.base);
        o.set("ruby", rp.ruby);
        o.set("char_start", rp.char_start);
        o.set("char_end", rp.char_end);
        arr.push_back(std::move(o));
    }
    return JsonValue(std::move(arr));
}

StyleSpecView parse_style_spec(const JsonValue& j) {
    StyleSpecView s;
    if (!j.is_object()) return s;
    s.font_id = j.get_string("font_id", s.font_id);
    s.text_align = j.get_string("text_align", s.text_align);
    s.tracking_em = j.get_double("tracking_em", s.tracking_em);
    s.leading_em = j.get_double("leading_em", s.leading_em);
    s.size_override_px = j.get_double("size_override_px", s.size_override_px);
    s.manual_style = j.get_bool("manual_style", s.manual_style);
    s.manual_ink = j.get_bool("manual_ink");
    s.manual_outline = j.get_bool("manual_outline");
    s.orientation = j.get_string("orientation", s.orientation);
    s.font_category = j.get_string("font_category", s.font_category);
    s.stroke_width_px = j.get_double("stroke_width_px", s.stroke_width_px);
    s.stroke_modulation = j.get_double("stroke_modulation", s.stroke_modulation);
    s.tremor_amplitude = j.get_double("tremor_amplitude", s.tremor_amplitude);
    s.slant_deg = j.get_double("slant_deg", s.slant_deg);
    s.fg_color_rgba = parse_int4(j.at("fg_color_rgba"), s.fg_color_rgba);
    s.outline_color_rgba = parse_int4(j.at("outline_color_rgba"), s.outline_color_rgba);
    s.outline_width_px = j.get_double("outline_width_px", s.outline_width_px);
    if (const JsonValue* outer = j.find("outer_outline_color_rgba"); outer && outer->is_array() && outer->size() >= 4) {
        s.outer_outline_color_rgba = parse_int4(*outer, s.outer_outline_color_rgba);
        s.has_outer_outline = true;
    }
    s.outer_outline_width_px = j.get_double("outer_outline_width_px", s.outer_outline_width_px);
    if (s.outer_outline_width_px > 0.0) {
        s.has_outer_outline = true;
    }
    s.blend_alpha = j.get_double("blend_alpha", s.blend_alpha);
    s.blend_mode = j.get_string("blend_mode", s.blend_mode);
    s.ink_density_orig = j.get_double("ink_density_orig", s.ink_density_orig);
    s.hollow_mode = j.get_string("hollow_mode", s.hollow_mode);
    s.weight_scale = j.get_double("weight_scale", s.weight_scale);
    s.font_weight = normalize_font_weight(j.get_int("font_weight", s.font_weight));
    s.source_font_size_px = j.get_double("source_font_size_px", s.source_font_size_px);
    return s;
}

JsonValue serialize_style_spec(const StyleSpecView& s) {
    JsonValue j = JsonValue::object();
    j.set("orientation", s.orientation);
    j.set("font_category", s.font_category);
    j.set("font_id", s.font_id);
    j.set("text_align", s.text_align);
    if (s.tracking_em != -1) j.set("tracking_em", std::clamp(s.tracking_em,-0.1,1.0));
    j.set("leading_em", s.leading_em);
    j.set("size_override_px", s.size_override_px);
    j.set("manual_style", s.manual_style);
    j.set("manual_ink", s.manual_ink);
    j.set("manual_outline", s.manual_outline);
    j.set("stroke_width_px", s.stroke_width_px);
    j.set("stroke_modulation", s.stroke_modulation);
    j.set("tremor_amplitude", s.tremor_amplitude);
    j.set("slant_deg", s.slant_deg);
    j.set("fg_color_rgba", make_int4(s.fg_color_rgba));
    j.set("outline_color_rgba", make_int4(s.outline_color_rgba));
    j.set("outline_width_px", s.outline_width_px);
    if (s.has_outer_outline || s.outer_outline_width_px > 0.0) {
        j.set("outer_outline_color_rgba", make_int4(s.outer_outline_color_rgba));
        j.set("outer_outline_width_px", s.outer_outline_width_px);
    }
    j.set("blend_alpha", s.blend_alpha);
    j.set("blend_mode", s.blend_mode);
    j.set("ink_density_orig", s.ink_density_orig);
    j.set("hollow_mode", s.hollow_mode);
    j.set("weight_scale", s.weight_scale);
    j.set("font_weight", normalize_font_weight(s.font_weight));
    j.set("source_font_size_px", s.source_font_size_px);
    return j;
}

UncertaintyView parse_uncertainty(const JsonValue& j) {
    UncertaintyView u;
    if (!j.is_object()) return u;
    u.score = j.get_double("score", 0.0);
    u.ocr_entropy = j.get_double("ocr_entropy", 0.0);
    u.occlusion_ambiguity = j.get_double("occlusion_ambiguity", 0.0);
    u.restoration_residual = j.get_double("restoration_residual", 0.0);
    if (const JsonValue* v = j.find("source_ink_uncovered_ratio"); v && v->is_number()) {
        u.source_ink_uncovered_ratio = v->as_double();
    }
    if (const JsonValue* v = j.find("source_ink_residual_ratio"); v && v->is_number()) {
        u.source_ink_residual_ratio = v->as_double();
    }
    u.automatic_repair_pixels = j.get_int("automatic_repair_pixels", 0);
    u.reasons = parse_string_list(j.at("reasons"));
    u.needs_review = j.get_bool("needs_review", false);
    return u;
}

SourcePageAsset parse_source_page_asset(const JsonValue& j) {
    SourcePageAsset p;
    if (!j.is_object()) return p;
    p.index = j.get_int("index", 0);
    p.filename = j.get_string("filename");
    p.url = j.get_string("url");
    p.headers = parse_string_map(j.at("headers"));
    return p;
}

void invalidate_stale_target_segments(JsonValue& node_json, TextNodeView& target) {
    target.target_segments.clear();
    node_json.set("target_segments", JsonValue::array());
}

bool has_zero_reading_order(const std::vector<TextNodeView>& nodes) noexcept {
    for (const auto& n : nodes) {
        if (n.reading_order == 0) return true;
    }
    return false;
}

}

HealthInfo parse_health(const JsonValue& j) {
    HealthInfo h;
    if (!j.is_object()) return h;
    h.engine_connected = j.get_bool("engine_connected", false);
    h.version = j.get_string("version");
    h.device = j.get_string("device", "auto");
    h.max_concurrency = j.get_int("max_concurrency", 1);
    h.llm_configured = j.get_bool("llm_configured", false);
    h.llm_model = j.get_string("llm_model");
    h.llm_vision = j.get_bool("llm_vision", false);
    h.llm_timeout_seconds = std::clamp(j.get_int("llm_timeout_seconds", 300), 15, 1800);
    h.llm_reasoning_effort = j.get_string("llm_reasoning_effort", "omit");
    h.default_target_lang = j.get_string("default_target_lang", "zh-CN");
    h.translation_style = j.get_string("translation_style", "natural");
    if (const JsonValue* tc = j.find("translation_cache"); tc && tc->is_object()) {
        h.translation_cache.entries = tc->get_int("entries", 0);
        h.translation_cache.capacity = tc->get_int("capacity", 0);
        h.translation_cache.hits = tc->get_int64("hits", 0);
        h.translation_cache.misses = tc->get_int64("misses", 0);
        h.translation_cache.deduped = tc->get_int64("deduped", 0);
        h.translation_cache.evictions = tc->get_int64("evictions", 0);
    }

    const JsonValue& eng = j.at("engine");
    const JsonValue& hw = eng.at("hardware");
    if (hw.is_object()) {
        h.active_device = hw.get_string("active_device", eng.get_string("device", h.device));
        h.cuda_available = hw.get_bool("cuda_available", false);
        h.gpu_name = hw.get_string("gpu_name");
        h.vram_total_mb = hw.get_int("vram_total_mb", 0);
    } else {
        h.active_device = eng.get_string("device", h.device);
        h.cuda_available = j.get_bool("cuda_available", false);
        h.gpu_name = j.get_string("gpu_name");
        h.vram_total_mb = j.get_int("vram_total_mb", 0);
    }
    return h;
}

StoreStats parse_stats(const JsonValue& j) {
    StoreStats s;
    if (!j.is_object()) return s;
    s.works = j.get_int("works", 0);
    s.pages = j.get_int("pages", 0);
    s.needs_review = j.get_int("needs_review", 0);
    s.characters = j.get_int("characters", 0);
    s.glossary_size = j.get_int("glossary_size", 0);
    return s;
}

Work parse_work(const JsonValue& j) {
    Work w;
    if (!j.is_object()) return w;
    w.id = j.get_int64("id", 0);
    w.title = j.get_string("title");
    w.source_lang = j.get_string("source_lang", "ja");
    w.target_lang = j.get_string("target_lang", "zh-CN");
    w.format_profile = j.get_string("format_profile", "auto");
    w.page_count = j.get_int("page_count", 0);
    w.review_count = j.get_int("review_count", 0);
    w.reviewed_count = j.get_int("reviewed_count", 0);
    w.chapter_count = j.get_int("chapter_count", 0);
    w.cover_page_id = j.get_int64("cover_page_id", 0);
    w.updated_at = j.get_string("updated_at");
    w.created_at = j.get_string("created_at");
    return w;
}

std::vector<Work> parse_works_response(const JsonValue& j) {
    std::vector<Work> out;
    const JsonValue& arr = j.is_array() ? j : j.at("works");
    if (!arr.is_array()) return out;
    out.reserve(arr.size());
    for (const auto& item : arr.as_array()) {
        out.push_back(parse_work(item));
    }
    return out;
}

PageSummary parse_page_summary(const JsonValue& j) {
    PageSummary p;
    if (!j.is_object()) return p;
    p.id = j.get_int64("id", 0);
    p.work_id = j.get_int64("work_id", 0);
    p.chapter_title = j.get_string("chapter_title");
    p.page_index = j.get_int("page_index", 0);
    p.filename = j.get_string("filename");
    p.width = j.get_int("width", 0);
    p.height = j.get_int("height", 0);
    p.format_profile = j.get_string("format_profile");
    p.status = j.get_string("status");
    p.needs_review = j.get_bool("needs_review", false);
    p.total_nodes = j.get_int("total_nodes", 0);
    p.bit_exact_unmasked_ratio = j.get_double("bit_exact_unmasked_ratio", 1.0);
    p.updated_at = j.get_string("updated_at");
    return p;
}

std::vector<PageSummary> parse_pages_response(const JsonValue& j) {
    std::vector<PageSummary> out;
    const JsonValue& arr = j.is_array() ? j : j.at("pages");
    if (!arr.is_array()) return out;
    out.reserve(arr.size());
    for (const auto& item : arr.as_array()) {
        out.push_back(parse_page_summary(item));
    }
    return out;
}

PageMetricsView parse_page_metrics(const JsonValue& j) {
    PageMetricsView m;
    if (!j.is_object()) return m;
    const double linf = j.get_double("unmasked_linf", -1);
    const double pixels = j.get_double("protected_pixels", -1);
    const double ratio = j.get_double("bit_exact_unmasked_ratio", -1);
    if (pixels > 0 && pixels < static_cast<double>(std::numeric_limits<int64_t>::max()) &&
        pixels == std::trunc(pixels) && linf >= 0 && linf <= 255 && linf == std::trunc(linf) &&
        ratio >= 0 && ratio <= 1) {
        m.artwork = ArtworkMeasurement{static_cast<int>(linf), static_cast<int64_t>(pixels), ratio};
    }
    m.total_nodes = j.get_int("total_nodes", 0);
    m.halftone_restored_nodes = j.get_int("halftone_restored_nodes", 0);
    m.deep_fusion_nodes = j.get_int("deep_fusion_nodes", 0);
    m.needs_review_nodes = j.get_int("needs_review_nodes", 0);
    m.analyze_ms = j.get_double("analyze_ms", 0.0);
    m.render_ms = j.get_double("render_ms", 0.0);
    return m;
}

TextNodeView parse_text_node(const JsonValue& j) {
    TextNodeView n;
    if (!j.is_object()) return n;
    n.id = j.get_string("id");
    n.reading_order = j.get_int("reading_order", 0);
    if (const JsonValue* pi = j.find("panel_index"); pi && pi->is_number()) {
        n.panel_index = pi->as_int();
    }
    n.track = parse_text_track(j.get_string("track", "primary"));
    n.bbox = parse_int4(j.at("bbox"), {0, 0, 0, 0});
    n.bubble_kind = j.get_string("bubble_kind");
    n.fusion_mode = j.get_string("fusion_mode");
    n.restoration_path = j.get_string("restoration_path");
    n.speaker_cluster_id = j.get_string("speaker_cluster_id");
    n.source_text = j.get_string("source_text");
    n.ocr_text = j.get_string("ocr_text");
    n.recognition_pending = j.get_bool("recognition_pending");
    n.target_text = j.get_string("target_text");
    n.target_segments = parse_string_list(j.at("target_segments"));
    n.ruby_pairs = parse_ruby_pairs(j.at("ruby_pairs"));
    n.target_ruby_pairs = parse_ruby_pairs(j.at("target_ruby_pairs"));
    n.char_budget_min = j.get_int("char_budget_min", 0);
    n.char_budget_max = j.get_int("char_budget_max", 0);
    n.keep_original = j.get_bool("keep_original", false);
    n.style = parse_style_spec(j.at("style"));
    n.layout_font_size = j.at("layout").get_double("font_size");
    n.uncertainty = parse_uncertainty(j.at("uncertainty"));

    const JsonValue& patches = j.at("patches");
    if (patches.is_object()) {
        if (n.keep_original || !patches.get_bool("render_applied", true)) n.layout_font_size = 0;
        n.has_clean_z0 = !patches.get_string("clean_z0_png_b64").empty();
        n.has_z2_mask = !patches.get_string("z2_occluder_mask_png_b64").empty();
        n.has_rendered_z1 = !patches.get_string("rendered_z1_png_b64").empty();
    }
    return n;
}

PageDomModel PageDomModel::parse_from_page_dom_response(const JsonValue& resp) {
    PageDomModel model;
    if (!resp.is_object()) return model;

    if (const JsonValue* dom_ptr = resp.find("dom"); dom_ptr && dom_ptr->is_object()) {
        model.summary = parse_page_summary(resp.at("summary"));
        model.revision = resp.get_string("revision");
        model.raw_dom = *dom_ptr;
    } else {
        model.raw_dom = resp;
    }

    const JsonValue& d = model.raw_dom;
    model.width = d.get_int("width", model.summary.width);
    model.height = d.get_int("height", model.summary.height);
    model.format_profile = d.get_string("format_profile", model.summary.format_profile);
    model.source_lang = d.get_string("source_lang");
    model.target_lang = d.get_string("target_lang");
    model.is_color = d.get_bool("is_color", false);
    model.is_spread = d.get_bool("is_spread", false);
    model.metrics = parse_page_metrics(d.at("metrics"));

    const JsonValue& nodes_arr = d.at("nodes");
    if (nodes_arr.is_array()) {
        model.nodes.reserve(nodes_arr.size());
        model.metrics.needs_review_nodes = 0;
        std::set<std::string> ids;
        for (const auto& item : nodes_arr.as_array()) {
            model.nodes.push_back(parse_text_node(item));
            const auto& id = model.nodes.back().id;
            if (!id.empty() && !ids.insert(id).second) model.duplicate_node_ids.insert(id);
            if (model.nodes.back().uncertainty.needs_review) ++model.metrics.needs_review_nodes;
            if (model.nodes.back().reading_order == 0) {
                model.zero_based_reading_order = true;
            }
        }
    }
    if (model.metrics.total_nodes == 0 && !model.nodes.empty()) {
        model.metrics.total_nodes = static_cast<int>(model.nodes.size());
    }
    return model;
}

std::string PageDomModel::bubble_key(size_t idx) const {
    const auto& n = nodes[idx];
    if (!n.id.empty() && !duplicate_node_ids.contains(n.id))
        return "id:" + n.id;
    // Older pages can lack IDs or contain duplicate manual IDs. Prefer the original box
    // to the array position, which changes on deletion.
    auto source_box = [&](size_t i) {
        return parse_int4(raw_dom.at("nodes").at(i).at("source_bbox"), nodes[i].bbox);
    };
    const auto box = source_box(idx);
    size_t occurrence = 0;
    for (size_t i = 0; i < idx; ++i)
        if (nodes[i].id == n.id && source_box(i) == box) ++occurrence;
    return "box:" + n.id + "/" + make_int4(box).dump() + "/" + std::to_string(occurrence);
}

bool PageDomModel::apply_node_edit(size_t idx, const TextNodeView& updated) {
    if (idx >= nodes.size()) return false;
    JsonValue* nodes_json = raw_dom.find("nodes");
    if (!nodes_json || !nodes_json->is_array() || idx >= nodes_json->as_array().size()) {
        return false;
    }

    const TextNodeView prev = nodes[idx];
    TextNodeView next = updated;
    JsonValue& nj = nodes_json->as_array()[idx];
    if (!nj.is_object()) return false;

    if (next.id != prev.id) nj.set("id", next.id);
    if (next.reading_order != prev.reading_order) nj.set("reading_order", next.reading_order);
    if (next.panel_index != prev.panel_index) {
        if (next.panel_index.has_value()) {
            nj.set("panel_index", *next.panel_index);
        } else {
            nj.erase("panel_index");
        }
    }
    if (next.track != prev.track) nj.set("track", text_track_wire_name(next.track));
    if (next.bbox != prev.bbox) {
        if (nj.at("source_bbox").size() != 4) nj.set("source_bbox", make_int4(prev.bbox));
        nj.set("bbox", make_int4(next.bbox));
    }
    if (next.bubble_kind != prev.bubble_kind) nj.set("bubble_kind", next.bubble_kind);
    if (next.fusion_mode != prev.fusion_mode) nj.set("fusion_mode", next.fusion_mode);
    if (next.restoration_path != prev.restoration_path) nj.set("restoration_path", next.restoration_path);
    if (next.speaker_cluster_id != prev.speaker_cluster_id) nj.set("speaker_cluster_id", next.speaker_cluster_id);
    if (next.source_text != prev.source_text) nj.set("source_text", next.source_text);
    if (next.ocr_text != prev.ocr_text) nj.set("ocr_text", next.ocr_text);
    if (next.recognition_pending != prev.recognition_pending) nj.set("recognition_pending", next.recognition_pending);

    if (next.target_text != prev.target_text) {
        nj.set("target_text", next.target_text);
        if (next.target_segments == prev.target_segments) {
            invalidate_stale_target_segments(nj, next);
        } else {
            nj.set("target_segments", make_string_list(next.target_segments));
        }
    } else if (next.target_segments != prev.target_segments) {
        nj.set("target_segments", make_string_list(next.target_segments));
    }
    if (next.ruby_pairs != prev.ruby_pairs) {
        nj.set("ruby_pairs", make_ruby_pairs(next.ruby_pairs));
    }
    if (next.target_ruby_pairs != prev.target_ruby_pairs) {
        nj.set("target_ruby_pairs", make_ruby_pairs(next.target_ruby_pairs));
    }
    if (next.char_budget_min != prev.char_budget_min) nj.set("char_budget_min", next.char_budget_min);
    if (next.char_budget_max != prev.char_budget_max) nj.set("char_budget_max", next.char_budget_max);
    if (next.keep_original != prev.keep_original) nj.set("keep_original", next.keep_original);

    next.style.font_weight = normalize_font_weight(next.style.font_weight);
    if (next.style != prev.style) {
        JsonValue* sj = nj.find("style");
        if (!sj || !sj->is_object()) {
            sj = &nj.set("style", JsonValue::object());
        }
        const auto& ps = prev.style;
        const auto& ns = next.style;
        if (ns.font_id != ps.font_id) sj->set("font_id", ns.font_id);
        if (ns.text_align != ps.text_align) sj->set("text_align", ns.text_align);
        if (ns.tracking_em != ps.tracking_em) {
            if (ns.tracking_em == -1)
                sj->erase("tracking_em");
            else
                sj->set("tracking_em", std::clamp(ns.tracking_em, -0.1, 1.0));
        }
        if (ns.leading_em != ps.leading_em) sj->set("leading_em", ns.leading_em);
        if (ns.size_override_px != ps.size_override_px) sj->set("size_override_px", ns.size_override_px);
        if (ns.manual_style != ps.manual_style) sj->set("manual_style", ns.manual_style);
        if (ns.manual_ink != ps.manual_ink) sj->set("manual_ink", ns.manual_ink);
        if (ns.manual_outline != ps.manual_outline) sj->set("manual_outline", ns.manual_outline);
        if (ns.orientation != ps.orientation) sj->set("orientation", ns.orientation);
        if (ns.font_category != ps.font_category) sj->set("font_category", ns.font_category);
        if (ns.stroke_width_px != ps.stroke_width_px) sj->set("stroke_width_px", ns.stroke_width_px);
        if (ns.stroke_modulation != ps.stroke_modulation) sj->set("stroke_modulation", ns.stroke_modulation);
        if (ns.tremor_amplitude != ps.tremor_amplitude) sj->set("tremor_amplitude", ns.tremor_amplitude);
        if (ns.slant_deg != ps.slant_deg) sj->set("slant_deg", ns.slant_deg);
        if (ns.fg_color_rgba != ps.fg_color_rgba) sj->set("fg_color_rgba", make_int4(ns.fg_color_rgba));
        if (ns.outline_color_rgba != ps.outline_color_rgba) sj->set("outline_color_rgba", make_int4(ns.outline_color_rgba));
        if (ns.outline_width_px != ps.outline_width_px) sj->set("outline_width_px", ns.outline_width_px);
        if (ns.has_outer_outline != ps.has_outer_outline || ns.outer_outline_color_rgba != ps.outer_outline_color_rgba) {
            if (ns.has_outer_outline) {
                sj->set("outer_outline_color_rgba", make_int4(ns.outer_outline_color_rgba));
            } else {
                sj->erase("outer_outline_color_rgba");
            }
        }
        if (ns.outer_outline_width_px != ps.outer_outline_width_px) {
            if (ns.outer_outline_width_px > 0.0) {
                sj->set("outer_outline_width_px", ns.outer_outline_width_px);
            } else {
                sj->erase("outer_outline_width_px");
            }
        }
        if (ns.blend_alpha != ps.blend_alpha) sj->set("blend_alpha", ns.blend_alpha);
        if (ns.blend_mode != ps.blend_mode) sj->set("blend_mode", ns.blend_mode);
        if (ns.ink_density_orig != ps.ink_density_orig) sj->set("ink_density_orig", ns.ink_density_orig);
        if (ns.hollow_mode != ps.hollow_mode) sj->set("hollow_mode", ns.hollow_mode);
        if (ns.weight_scale != ps.weight_scale) sj->set("weight_scale", ns.weight_scale);
        if (ns.font_weight != ps.font_weight) sj->set("font_weight", ns.font_weight);
        if (ns.source_font_size_px != ps.source_font_size_px) sj->set("source_font_size_px", ns.source_font_size_px);
    }

    if (next.uncertainty.needs_review != prev.uncertainty.needs_review) {
        JsonValue* uj = nj.find("uncertainty");
        if (!uj || !uj->is_object()) {
            uj = &nj.set("uncertainty", JsonValue::object());
        }
        uj->set("needs_review", next.uncertainty.needs_review);
    }

    next.has_clean_z0 = prev.has_clean_z0;
    next.has_z2_mask = prev.has_z2_mask;
    next.has_rendered_z1 = prev.has_rendered_z1;
    const bool reading_order_changed = (next.reading_order != prev.reading_order);
    nodes[idx] = std::move(next);
    if (reading_order_changed) {
        zero_based_reading_order = has_zero_reading_order(nodes);
    }

    int review_cnt = 0;
    for (const auto& item : nodes) {
        if (item.uncertainty.needs_review) ++review_cnt;
    }
    metrics.needs_review_nodes = review_cnt;
    return true;
}

void PageDomModel::add_manual_node(const TextNodeView& node) {
    TextNodeView added = node;
    added.local_box = true;
    if (added.id.empty()) {
        size_t sequence = nodes.size() + 1;
        do {
            added.id = "manual_" + std::to_string(sequence++);
        } while (std::any_of(nodes.begin(), nodes.end(), [&](const auto& n) { return n.id == added.id; }));
    }
    if (std::any_of(nodes.begin(), nodes.end(), [&](const auto& n) { return n.id == added.id; })) duplicate_node_ids.insert(added.id);
    if (added.reading_order <= 0) {
        added.reading_order = static_cast<int>(nodes.size());
    }
    if (added.bubble_kind.empty()) added.bubble_kind = "speech_oval";

    JsonValue nj = JsonValue::object();
    if (added.panel_index.has_value()) {
        nj.set("panel_index", *added.panel_index);
    }
    nj.set("id", added.id);
    nj.set("reading_order", added.reading_order);
    nj.set("track", text_track_wire_name(added.track));
    nj.set("bbox", make_int4(added.bbox));
    nj.set("bubble_kind", added.bubble_kind);
    nj.set("fusion_mode", added.fusion_mode);
    nj.set("restoration_path", added.restoration_path);
    nj.set("speaker_cluster_id", added.speaker_cluster_id);
    nj.set("source_text", added.source_text);
    nj.set("recognition_pending", added.recognition_pending);
    if (!added.ocr_text.empty()) {
        nj.set("ocr_text", added.ocr_text);
    }
    nj.set("target_text", added.target_text);
    nj.set("target_segments", make_string_list(added.target_segments));
    if (!added.ruby_pairs.empty()) {
        nj.set("ruby_pairs", make_ruby_pairs(added.ruby_pairs));
    }
    if (!added.target_ruby_pairs.empty()) {
        nj.set("target_ruby_pairs", make_ruby_pairs(added.target_ruby_pairs));
    }
    nj.set("char_budget_min", added.char_budget_min);
    nj.set("char_budget_max", added.char_budget_max);
    nj.set("keep_original", added.keep_original);
    added.style.font_weight = normalize_font_weight(added.style.font_weight);
    nj.set("style", serialize_style_spec(added.style));
    nj.set("layout", JsonValue::object());
    nj.set("patches", JsonValue::object());

    JsonValue unc = JsonValue::object();
    unc.set("score", added.uncertainty.score);
    unc.set("needs_review", added.uncertainty.needs_review);
    if (!added.uncertainty.reasons.empty()) {
        unc.set("reasons", make_string_list(added.uncertainty.reasons));
    }
    nj.set("uncertainty", std::move(unc));

    JsonValue* arr = raw_dom.find("nodes");
    if (!arr || !arr->is_array()) {
        arr = &raw_dom.set("nodes", JsonValue::array());
    }
    arr->push_back(std::move(nj));
    nodes.push_back(std::move(added));
    if (nodes.back().reading_order == 0) {
        zero_based_reading_order = true;
    }
    metrics.total_nodes = static_cast<int>(nodes.size());
    if (nodes.back().uncertainty.needs_review) {
        ++metrics.needs_review_nodes;
    }
}

bool PageDomModel::delete_node(size_t idx) {
    if (idx >= nodes.size()) return false;
    JsonValue* arr = raw_dom.find("nodes");
    if (!arr || !arr->is_array() || idx >= arr->as_array().size()) {
        return false;
    }
    arr->as_array().erase(arr->as_array().begin() + static_cast<std::ptrdiff_t>(idx));
    nodes.erase(nodes.begin() + static_cast<std::ptrdiff_t>(idx));
    zero_based_reading_order = has_zero_reading_order(nodes);

    metrics.total_nodes = static_cast<int>(nodes.size());
    int review_cnt = 0;
    for (const auto& item : nodes) {
        if (item.uncertainty.needs_review) ++review_cnt;
    }
    metrics.needs_review_nodes = review_cnt;
    return true;
}

JsonValue PageDomModel::build_rerender_payload(const std::string& target_lang_override, bool mark_reviewed) const {
    JsonValue payload = JsonValue::object();
    payload.set("dom", raw_dom);
    if (!revision.empty()) payload.set("base_revision", revision);
    const std::string lang = !target_lang_override.empty()
                                 ? target_lang_override
                                 : (!target_lang.empty() ? target_lang : std::string("zh-CN"));
    payload.set("target_lang", lang);
    payload.set("mark_reviewed", mark_reviewed);
    return payload;
}

int display_reading_order(const PageDomModel& dom, size_t idx) noexcept {
    if (idx >= dom.nodes.size()) {
        return static_cast<int>(idx + 1u);
    }
    if (dom.zero_based_reading_order) {
        return dom.nodes[idx].reading_order + 1;
    }
    return dom.nodes[idx].reading_order > 0
        ? dom.nodes[idx].reading_order
        : static_cast<int>(idx + 1u);
}

WorkPersonas parse_personas(const JsonValue& j) {
    WorkPersonas wp;
    if (!j.is_object()) return wp;

    if (const JsonValue* chars = j.find("characters"); chars && chars->is_array()) {
        wp.characters.reserve(chars->size());
        for (const auto& item : chars->as_array()) {
            if (!item.is_object()) continue;
            Character c;
            c.id = item.get_int64("id", 0);
            c.work_id = item.get_int64("work_id", 0);
            c.cluster_key = item.get_string("cluster_key");
            c.name_raw = item.get_string("name_raw");
            c.name_target = item.get_string("name_target");
            c.first_person = item.get_string("first_person");
            c.speech_style = item.get_string("speech_style");
            wp.characters.push_back(std::move(c));
        }
    }

    if (const JsonValue* rels = j.find("relations"); rels && rels->is_array()) {
        wp.relations.reserve(rels->size());
        for (const auto& item : rels->as_array()) {
            if (!item.is_object()) continue;
            CharacterRelation r;
            r.work_id = item.get_int64("work_id", 0);
            r.from_char_id = item.get_int64("from_char_id", 0);
            r.to_char_id = item.get_int64("to_char_id", 0);
            r.honorific_target = item.get_string("honorific_target");
            r.register_note = item.get_string("register_note");
            wp.relations.push_back(std::move(r));
        }
    }

    if (const JsonValue* gloss = j.find("glossary"); gloss && gloss->is_array()) {
        wp.glossary.reserve(gloss->size());
        for (const auto& item : gloss->as_array()) {
            if (!item.is_object()) continue;
            GlossaryTerm g;
            g.id = item.get_int64("id", 0);
            g.work_id = item.get_int64("work_id", 0);
            g.source_term = item.get_string("source_term");
            g.target_term = item.get_string("target_term");
            g.ruby_override = item.get_string("ruby_override");
            g.notes = item.get_string("notes");
            wp.glossary.push_back(std::move(g));
        }
    }
    return wp;
}

ComicSource parse_comic_source(const JsonValue& item) {
    ComicSource cs;
    cs.id = item.get_int64("id", 0);
    cs.name = item.get_string("name");
    cs.kind = item.get_string("kind");
    cs.base_url = item.get_string("base_url");
    cs.default_profile = item.get_string("default_profile");
    cs.created_at = item.get_string("created_at");
    return cs;
}

void parse_sources_response(const JsonValue& j,
                            std::vector<ComicSource>& out_sources) {
    out_sources.clear();
    if (!j.is_object()) return;

    if (const JsonValue* srcs = j.find("sources"); srcs && srcs->is_array()) {
        out_sources.reserve(srcs->size());
        for (const auto& item : srcs->as_array()) {
            if (!item.is_object()) continue;
            out_sources.push_back(parse_comic_source(item));
        }
    }
}

static std::vector<SourceChapterEntry> parse_source_chapters(const JsonValue& chapters) {
    std::vector<SourceChapterEntry> result;
    if (!chapters.is_array()) return result;
    result.reserve(chapters.size());
    for (const auto& item : chapters.as_array()) {
        if (!item.is_object()) continue;
        SourceChapterEntry ch;
        ch.id = item.get_string("id");
        ch.title = item.get_string("title");
        ch.chapter_num = item.get_string("chapter_num");
        ch.volume = item.get_string("volume");
        ch.language = item.get_string("language");
        ch.page_count = item.get_int("page_count", 0);
        ch.source_kind = item.get_string("source_kind");
        ch.url = item.get_string("url");
        ch.archive_url = item.get_string("archive_url");
        ch.publish_at = item.get_string("publish_at");
        if (const JsonValue* pgs = item.find("pages"); pgs && pgs->is_array()) {
            ch.pages.reserve(pgs->size());
            for (const auto& pi : pgs->as_array()) {
                ch.pages.push_back(parse_source_page_asset(pi));
            }
        }
        ch.unavailable_reason = item.get_string("unavailable_reason");
        result.push_back(std::move(ch));
    }
    return result;
}

SourceBrowseResult parse_source_browse_result(const JsonValue& j) {
    SourceBrowseResult r;
    if (!j.is_object()) return r;
    r.kind = parse_source_browse_kind(j.get_string("kind"));
    r.title = j.get_string("title");
    r.source_kind = j.get_string("source_kind");
    r.archive_url = j.get_string("archive_url");
    r.next_url = j.get_string("next_url");
    r.next_offset = j.get_int("next_offset", 0);
    r.work_title = j.get_string("work_title");
    r.chapter_title = j.get_string("chapter_title");

    if (const JsonValue* comics = j.find("comics"); comics && comics->is_array()) {
        r.comics.reserve(comics->size());
        for (const auto& item : comics->as_array()) {
            if (!item.is_object()) continue;
            SourceComicEntry c;
            c.id = item.get_string("id");
            c.title = item.get_string("title");
            c.description = item.get_string("description");
            c.cover_url = item.get_string("cover_url");
            c.source_kind = item.get_string("source_kind");
            c.url = item.get_string("url");
            c.format_profile = item.get_string("format_profile");
            c.languages = parse_string_list(item.at("languages"));
            c.tags = parse_string_list(item.at("tags"));
            c.chapters = parse_source_chapters(item.at("chapters"));
            r.comics.push_back(std::move(c));
        }
    }

    r.chapters = parse_source_chapters(j.at("chapters"));

    if (const JsonValue* pages = j.find("pages"); pages && pages->is_array()) {
        r.pages.reserve(pages->size());
        for (const auto& item : pages->as_array()) {
            r.pages.push_back(parse_source_page_asset(item));
        }
    }
    return r;
}

JobSnapshot parse_job_snapshot(const JsonValue& j) {
    JobSnapshot s;
    if (!j.is_object()) return s;
    s.id = j.get_string("id");
    s.version = static_cast<uint64_t>(std::max<int64_t>(0, j.get_int64("version", 0)));
    s.status = j.get_string("status");
    s.cancel_requested = j.get_bool("cancel_requested");
    s.source_kind = j.get_string("source_kind");
    s.work_title = j.get_string("work_title");
    s.chapter_title = j.get_string("chapter_title");
    s.work_id = j.get_int64("work_id", 0);
    s.total_units = j.get_int("total_units", 0);
    s.downloaded_units = j.get_int("downloaded_units", 0);
    s.completed_units = j.get_int("completed_units", 0);
    s.current_stage = j.get_string("current_stage");
    s.current_file = j.get_string("current_file");
    s.message = j.get_string("message");
    s.avg_page_ms = j.get_int64("avg_page_ms", 0);
    s.eta_ms = j.get_int64("eta_ms", 0);
    s.error = j.get_string("error");
    s.error_code = j.get_string("error_code");
    s.started_at = j.get_string("started_at");
    s.updated_at = j.get_string("updated_at");
    s.elapsed_ms = j.get_int64("elapsed_ms", 0);

    if (const JsonValue* pids = j.find("page_ids"); pids && pids->is_array()) {
        s.page_ids.reserve(pids->size());
        for (const auto& v : pids->as_array()) {
            s.page_ids.push_back(v.as_int64(0));
        }
    }

    if (const JsonValue* units = j.find("units"); units && units->is_array()) {
        s.units.reserve(units->size());
        for (const auto& item : units->as_array()) {
            if (!item.is_object()) continue;
            JobUnitState u;
            u.index = item.get_int("index", 0);
            u.filename = item.get_string("filename");
            u.page_id = item.get_int64("page_id", 0);
            u.stage = item.get_string("stage");
            u.updated_at = item.get_string("updated_at");
            u.error = item.get_string("error");
            u.error_code = item.get_string("error_code");
            s.units.push_back(std::move(u));
        }
    }

    if (const JsonValue* logs = j.find("logs"); logs && logs->is_array()) {
        s.logs.reserve(logs->size());
        for (const auto& item : logs->as_array()) {
            if (!item.is_object()) continue;
            JobLogEntry l;
            l.at = item.get_string("at");
            l.stage = item.get_string("stage");
            l.filename = item.get_string("filename");
            l.level = item.get_string("level");
            l.message = item.get_string("message");
            s.logs.push_back(std::move(l));
        }
    }
    return s;
}

std::optional<JobFeed> parse_jobs_response(const JsonValue& j) {
    const auto version = j.get_int64("version");
    const auto& jobs = j.at("jobs");
    const auto* active = j.find("active");
    if (version <= 0 || !jobs.is_array() || !active || (!active->is_null() && !active->is_object()))
        return std::nullopt;
    JobFeed feed;
    feed.version = static_cast<uint64_t>(version);
    feed.jobs.reserve(jobs.size());
    for (const auto& item : jobs.as_array()) {
        if (item.get_string("id").empty()) return std::nullopt;
        feed.jobs.push_back(parse_job_snapshot(item));
    }
    if (active->is_object()) {
        feed.active_job = parse_job_snapshot(*active);
        if (feed.active_job->id.empty()) return std::nullopt;
    }
    return feed;
}

RuntimeSettings parse_runtime_settings(const JsonValue& j) {
    RuntimeSettings s;
    if (!j.is_object()) return s;
    s.device = j.get_string("device", "auto");
    s.max_concurrency = j.get_int("max_concurrency", 1);
    s.llm_max_concurrency = j.get_int("llm_max_concurrency", 8);
    s.target_lang = j.get_string("target_lang", "zh-CN");
    s.proxy_url = j.get_string("proxy_url");
    s.llm_base_url = j.get_string("llm_base_url");
    s.llm_api_key = j.get_string("llm_api_key");
    s.llm_model = j.get_string("llm_model");
    s.llm_reasoning_effort = j.get_string("llm_reasoning_effort", "omit");
    s.llm_timeout_seconds = j.get_int("llm_timeout_seconds", 300);
    s.llm_vision = j.get_bool("llm_vision", false);
    s.llm_source_prepass = j.get_bool("llm_source_prepass", false);
    s.llm_vision_audit = j.get_bool("llm_vision_audit", false);
    s.preserve_art_text = j.get_bool("preserve_art_text", false);
    s.llm_batch_size = j.get_int("llm_batch_size", 32);
    s.translation_style = j.get_string("translation_style", "natural");
    s.translation_context = j.get_string("translation_context");
    s.translation_cache_size = j.get_int("translation_cache_size", 512);
    return s;
}

SettingsBundle parse_settings_bundle(const JsonValue& j) {
    SettingsBundle b;
    if (!j.is_object()) return b;
    b.settings = parse_runtime_settings(j.at("settings"));
    b.llm_api_key_set = j.get_bool("llm_api_key_set", false);
    b.llm_api_key_masked = j.get_string("llm_api_key_masked");
    b.engine_managed = j.get_bool("engine_managed", false);
    b.settings_file = j.get_string("settings_file");
    b.warning = j.get_string("warning");
    b.engine_connected = j.get_bool("engine_connected", false);
    b.llm_configured = j.get_bool("llm_configured", false);

    if (const JsonValue* presets = j.find("local_presets"); presets && presets->is_array()) {
        b.local_presets.reserve(presets->size());
        for (const auto& item : presets->as_array()) {
            if (!item.is_object()) continue;
            ModelPreset p;
            p.provider = item.get_string("provider");
            p.model_id = item.get_string("model_id");
            p.display_name = item.get_string("display_name");
            p.base_url = item.get_string("base_url");
            p.supports_vision = item.get_bool("supports_vision", false);
            p.has_api_key = item.get_bool("has_api_key", false);
            b.local_presets.push_back(std::move(p));
        }
    }
    return b;
}

TestLlmOutcome parse_test_llm_outcome(const JsonValue& j) {
    TestLlmOutcome o;
    if (!j.is_object()) return o;
    o.ok = j.get_bool("ok", false);
    o.latency_ms = j.get_int64("latency_ms", 0);
    o.model = j.get_string("model");
    o.reasoning_effort = j.get_string("reasoning_effort");
    o.error = j.get_string("error");
    return o;
}

static std::string parse_detected_lang_code(const JsonValue& v) {
    if (v.is_string()) return v.as_string();
    if (v.is_object()) return v.get_string("code");
    return {};
}

TranslateBoxResult parse_translate_box_result(const JsonValue& j) {
    TranslateBoxResult r;
    if (!j.is_object()) return r;
    r.is_text = j.get_bool("is_text", false);
    r.source_text = j.get_string("source_text");
    r.target_text = j.get_string("target_text");
    r.target_segments = parse_string_list(j.at("target_segments"));
    r.detected_source_lang = parse_detected_lang_code(j.at("detected_source_lang"));
    return r;
}

NodeRefineResult parse_node_refine_result(const JsonValue& j) {
    NodeRefineResult r;
    if (!j.is_object()) return r;
    r.node_id = j.get_string("node_id");
    r.source_text = j.get_string("source_text");
    r.previous_target_text = j.get_string("previous_target_text");
    r.target_text = j.get_string("target_text");
    r.target_segments = parse_string_list(j.at("target_segments"));
    r.detected_source_lang = parse_detected_lang_code(j.at("detected_source_lang"));
    r.style = j.get_string("style");
    return r;
}

NodeAlternativesResult parse_node_alternatives_result(const JsonValue& j) {
    NodeAlternativesResult r;
    if (!j.is_object()) return r;
    r.detected_source_lang = parse_detected_lang_code(j.at("detected_source_lang"));
    r.target_lang = j.get_string("target_lang");
    r.cached = j.get_bool("cached", false);
    if (const JsonValue* alts = j.find("alternatives"); alts && alts->is_array()) {
        r.alternatives.reserve(alts->size());
        for (const auto& item : alts->as_array()) {
            if (!item.is_object()) continue;
            TranslationAlternative alt;
            alt.text = item.get_string("text");
            alt.tone = item.get_string("tone");
            alt.rationale = item.get_string("rationale");
            if (!alt.text.empty()) {
                r.alternatives.push_back(std::move(alt));
            }
        }
    }
    return r;
}

SetupStatus parse_setup_status(const JsonValue& j) {
    SetupStatus s;
    if (!j.is_object()) return s;
    const JsonValue& obj = (j.find("status") && j.find("status")->is_object()) ? *j.find("status") : j;

    s.runtime_ready = obj.get_bool("runtime_ready", obj.get_bool("engine_ready", false));
    s.models_ready = obj.get_bool("models_ready", false);
    s.uv_available = obj.get_bool("uv_available", false);
    s.cuda_available = obj.get_bool("cuda_available", obj.get_bool("nvidia_gpu_detected", false));
    s.recommended_profile = obj.get_string("recommended_profile", s.cuda_available ? "cuda" : "cpu");
    s.active_profile = obj.get_string("active_profile", obj.get_string("profile"));
    s.data_dir = obj.get_string("data_dir");
    s.models_dir = obj.get_string("models_dir");
    s.python_path = obj.get_string("python_path");
    s.installing = obj.get_bool("installing", obj.get_bool("running", false));
    s.stage = obj.get_string("stage", obj.get_string("current_stage"));
    s.message = obj.get_string("message", obj.get_string("status_message"));
    double prog = obj.get_double("progress", 0.0);
    if (prog > 1.0 && prog <= 100.0) {
        prog /= 100.0;
    }
    s.progress = std::clamp(prog, 0.0, 1.0);
    s.progress_known = obj.get_bool("progress_known", true);
    s.error_code = obj.get_string("error_code");
    s.error = obj.get_string("error", obj.get_string("last_error"));

    if (const JsonValue* models = obj.find("models"); models && models->is_array()) {
        s.models.reserve(models->size());
        bool all_req_ready = true;
        for (const auto& item : models->as_array()) {
            if (!item.is_object()) continue;
            SetupModelStatus m;
            m.id = item.get_string("id", item.get_string("key"));
            const std::string lbl = item.get_string("label");
            m.name = !lbl.empty() ? lbl : item.get_string("name", m.id);
            m.ready = item.get_bool("ready", item.get_bool("available", item.get_bool("installed", item.get_bool("present", false))));
            m.required = item.get_bool("required", true);
            m.size_bytes = item.get_int64("size_bytes", 0);
            m.downloaded_bytes = item.get_int64("downloaded_bytes", 0);
            m.license = item.get_string("license");
            m.path = item.get_string("path");
            if (m.required && !m.ready) {
                all_req_ready = false;
            }
            s.models.push_back(std::move(m));
        }
        if (!obj.find("models_ready")) {
            s.models_ready = all_req_ready;
        }
    }
    s.ready = obj.get_bool("ready", s.runtime_ready && s.models_ready);
    return s;
}

UpdateCheckResult parse_update_check(const JsonValue& j) {
    UpdateCheckResult r;
    r.checked = true;
    if (!j.is_object()) return r;
    r.current_version = j.get_string("current_version");
    r.latest_version = j.get_string("latest_version", j.get_string("tag_name"));
    r.update_available = j.get_bool("update_available", j.get_bool("has_update", false));
    r.release_url = j.get_string("release_url", j.get_string("html_url"));
    r.download_url = j.get_string("download_url", r.release_url);
    r.release_notes = j.get_string("release_notes", j.get_string("body"));
    r.published_at = j.get_string("published_at");
    r.error = j.get_string("error");
    return r;
}

JsonValue serialize_glossary_term(const GlossaryTerm& term) {
    JsonValue j = JsonValue::object();
    if (term.id > 0) j.set("id", term.id);
    if (term.work_id > 0) j.set("work_id", term.work_id);
    j.set("source_term", term.source_term);
    j.set("target_term", term.target_term);
    j.set("ruby_override", term.ruby_override);
    j.set("notes", term.notes);
    return j;
}

JsonValue serialize_character(const Character& ch) {
    JsonValue j = JsonValue::object();
    if (ch.id > 0) j.set("id", ch.id);
    if (ch.work_id > 0) j.set("work_id", ch.work_id);
    j.set("cluster_key", ch.cluster_key);
    j.set("name_raw", ch.name_raw);
    j.set("name_target", ch.name_target);
    j.set("first_person", ch.first_person);
    j.set("speech_style", ch.speech_style);
    return j;
}

JsonValue serialize_relation(const CharacterRelation& rel) {
    JsonValue j = JsonValue::object();
    if (rel.work_id > 0) j.set("work_id", rel.work_id);
    j.set("from_char_id", rel.from_char_id);
    j.set("to_char_id", rel.to_char_id);
    j.set("honorific_target", rel.honorific_target);
    j.set("register_note", rel.register_note);
    return j;
}

JsonValue serialize_source_page(const SourcePageAsset& page) {
    JsonValue item = JsonValue::object();
    item.set("url", page.url);
    item.set("index", page.index);
    item.set("filename", page.filename);
    if (!page.headers.empty()) {
        auto headers = JsonValue::object();
        for (const auto& [name, value] : page.headers) headers.set(name, value);
        item.set("headers", std::move(headers));
    }
    return item;
}

JsonValue serialize_comic_source(const ComicSource& src) {
    JsonValue j = JsonValue::object();
    if (src.id > 0) j.set("id", src.id);
    j.set("name", src.name);
    j.set("kind", src.kind);
    j.set("base_url", src.base_url);
    if (!src.headers.empty()) {
        JsonValue hdrs = JsonValue::object();
        for (const auto& kv : src.headers) {
            hdrs.set(kv.first, kv.second);
        }
        j.set("headers", std::move(hdrs));
    }
    if (!src.default_profile.empty()) {
        j.set("default_profile", src.default_profile);
    }
    return j;
}

}
