#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#endif

#include "daemon_bridge.h"
#include "domain.h"
#include "http_client.h"
#include "i18n.h"
#include "inlay_panels.h"
#include "json.h"
#include "manga_canvas.h"
#include "studio_app.h"
#include "theme.h"
#include "vfx.h"

#include <SDL3/SDL_keycode.h>

#include <atomic>
#include <chrono>
#include <source_location>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

int g_failures = 0;

void check_impl(bool cond, const char* expr, int line) {
    if (!cond) {
        std::fprintf(stderr, "[FAIL] line %d: %s\n", line, expr);
        ++g_failures;
    }
}

#define CHECK(expr) check_impl(static_cast<bool>(expr), #expr, __LINE__)

void test_json_rfc8259() {
    using namespace prismt;

    const std::string sample = R"({
        "z_key": "ごめんね、先輩\n\"了解\"\\/\b\f\r\t",
        "a_emoji": "\uD83C\uDF38桜\u0041",
        "m_nums": [0, -42, 3.14159, 1.5e2, -2.5e-2, 9007199254740991],
        "flags": [true, false, null],
        "nested": {"zh": "中文拟声词：轰隆隆", "empty_arr": [], "empty_obj": {}}
    })";

    const auto parsed = parse_json(sample);
    CHECK(parsed.ok);
    CHECK(parsed.value.is_object());

    const auto& obj = parsed.value.as_object();
    CHECK(obj.size() == 5);
    CHECK(obj[0].first == "z_key");
    CHECK(obj[1].first == "a_emoji");
    CHECK(obj[2].first == "m_nums");
    CHECK(obj[3].first == "flags");
    CHECK(obj[4].first == "nested");

    CHECK(parsed.value.get_string("z_key") == "ごめんね、先輩\n\"了解\"\\/\b\f\r\t");
    const std::string expected_emoji = std::string("\xF0\x9F\x8C\xB8") + "桜A";
    CHECK(parsed.value.get_string("a_emoji") == expected_emoji);

    const auto& nums = parsed.value.at("m_nums");
    CHECK(nums.is_array() && nums.size() == 6);
    CHECK(nums.at(0).as_int() == 0);
    CHECK(nums.at(1).as_int() == -42);
    CHECK(std::abs(nums.at(2).as_double() - 3.14159) < 1e-9);
    CHECK(nums.at(3).as_int() == 150);
    CHECK(std::abs(nums.at(4).as_double() - (-0.025)) < 1e-9);
    CHECK(nums.at(5).as_int64() == 9007199254740991LL);

    const auto& flags = parsed.value.at("flags");
    CHECK(flags.at(0).is_bool() && flags.at(0).as_bool() == true);
    CHECK(flags.at(1).is_bool() && flags.at(1).as_bool() == false);
    CHECK(flags.at(2).is_null());

    const std::string compact = parsed.value.dump(false);
    const size_t pos_z = compact.find("\"z_key\"");
    const size_t pos_a = compact.find("\"a_emoji\"");
    const size_t pos_m = compact.find("\"m_nums\"");
    CHECK(pos_z != std::string::npos && pos_a != std::string::npos && pos_m != std::string::npos);
    CHECK(pos_z < pos_a && pos_a < pos_m);
    CHECK(compact.find("-42,") != std::string::npos);
    CHECK(compact.find("9007199254740991") != std::string::npos);

    const auto reparsed = parse_json(compact);
    CHECK(reparsed.ok);
    CHECK(reparsed.value == parsed.value);

    const auto reparsed_pretty = parse_json(parsed.value.dump(true));
    CHECK(reparsed_pretty.ok);
    CHECK(reparsed_pretty.value == parsed.value);

    JsonValue mutated = parsed.value;
    mutated.set("a_emoji", "updated");
    CHECK(mutated.as_object()[1].first == "a_emoji");
    CHECK(mutated.get_string("a_emoji") == "updated");

    const char* bad_inputs[] = {
        "",
        "   ",
        "{",
        "[1, 2,]",
        "{\"a\": 1,}",
        "01",
        "-01",
        "1.",
        "1e",
        "\"raw\nnewline\"",
        "\"\\x41\"",
        "\"\\uD83C\"",
        "\"\\uDF38\"",
        "\"\\uD83C\\u0041\"",
        "{} trailing",
        "tru",
        "nul",
        "undefined",
    };
    for (const char* bad : bad_inputs) {
        const auto res = parse_json(bad);
        CHECK(!res.ok);
        CHECK(!res.error.empty());
    }
}

void test_page_dom_lossless_mutation() {
    using namespace prismt;

    const std::string fixture = R"({
        "summary": {
            "id": 77,
            "work_id": 9,
            "chapter_title": "第1話",
            "page_index": 3,
            "filename": "004.png",
            "width": 1200,
            "height": 1800,
            "format_profile": "manga_rtl",
            "status": "translated",
            "needs_review": true,
            "total_nodes": 2,
            "bit_exact_unmasked_ratio": 1.0,
            "updated_at": "2026-12-06T12:00:00Z"
        },
        "dom": {
            "schema_version": 1,
            "width": 1200,
            "height": 1800,
            "format_profile": "manga_rtl",
            "target_lang": "zh-CN",
            "is_color": false,
            "is_spread": false,
            "seam_slices": [
                {"index": 0, "y_offset": 0, "height": 900, "filename": "slice_01.png"},
                {"index": 1, "y_offset": 900, "height": 900, "filename": "slice_02.png"}
            ],
            "nodes": [
                {
                    "id": "node_001",
                    "reading_order": 1,
                    "panel_index": 0,
                    "track": "dialogue",
                    "bbox": [120, 240, 180, 310],
                    "bubble_kind": "speech_oval",
                    "fusion_mode": "standard",
                    "restoration_path": "halftone_fft",
                    "speaker_cluster_id": "spk_0",
                    "source_text": "先輩、待って！",
                    "ocr_text": "先輩、待って！",
                    "target_text": "前辈，等等！",
                    "target_segments": ["前辈，", "等等！"],
                    "ruby_pairs": [{"base": "先輩", "ruby": "せんぱい", "char_start": 0, "char_end": 2}],
                    "char_budget_min": 4,
                    "char_budget_max": 12,
                    "homography_3x3": [[1.0, 0.02, 5.0], [-0.01, 1.0, 3.0], [0.0, 0.0, 1.0]],
                    "source_quadrilaterals": [[[120, 240], [300, 240], [300, 550], [120, 550]]],
                    "style": {
                        "orientation": "vertical",
                        "font_category": "gothic",
                        "stroke_width_px": 2.4,
                        "fg_color_rgba": [12, 12, 18, 255],
                        "outline_color_rgba": [255, 255, 255, 255],
                        "outline_width_px": 1.5,
                        "blend_alpha": 1.0,
                        "blend_mode": "normal",
                        "weight_scale": 1.0,
                        "source_font_size_px": 28.0
                    },
                    "patches": {
                        "roi": [110, 230, 200, 330],
                        "clean_z0_png_b64": "iVBORw0KGgoAAAANSUhEUgAAAAEAAAAB_CLEAN_Z0",
                        "z2_occluder_mask_png_b64": "iVBORw0KGgoAAAANSUhEUgAAAAEAAAAB_Z2_MASK",
                        "shading_map_png_b64": "iVBORw0KGgoAAAANSUhEUgAAAAEAAAAB_SHADING",
                        "rendered_z1_png_b64": "iVBORw0KGgoAAAANSUhEUgAAAAEAAAAB_Z1_TEXT",
                        "render_fingerprint": "fp_abc123"
                    },
                    "uncertainty": {
                        "score": 0.42,
                        "ocr_entropy": 0.12,
                        "occlusion_ambiguity": 0.05,
                        "restoration_residual": 0.03,
                        "source_ink_uncovered_ratio": 0.0,
                        "automatic_repair_pixels": 12,
                        "reasons": ["budget_tight"],
                        "needs_review": true
                    }
                },
                {
                    "id": "node_002",
                    "reading_order": 2,
                    "track": "sfx",
                    "bbox": [600, 700, 220, 140],
                    "bubble_kind": "free_sfx",
                    "fusion_mode": "deep_fusion",
                    "restoration_path": "exemplar",
                    "source_text": "ドゴォン",
                    "target_text": "轰隆",
                    "patches": {
                        "clean_z0_png_b64": "CLEAN_Z0_NODE2"
                    },
                    "uncertainty": {
                        "score": 0.1,
                        "needs_review": false
                    }
                }
            ],
            "metrics": {
                "unmasked_linf": 0,
                "protected_pixels": 2100000,
                "bit_exact_unmasked_ratio": 1.0,
                "total_nodes": 2,
                "halftone_restored_nodes": 1,
                "deep_fusion_nodes": 1,
                "needs_review_nodes": 1,
                "analyze_ms": 420.5,
                "render_ms": 18.2
            }
        }
    })";

    const auto parsed = parse_json(fixture);
    CHECK(parsed.ok);

    PageDomModel model = PageDomModel::parse_from_page_dom_response(parsed.value);
    CHECK(model.summary.id == 77);
    CHECK(model.summary.work_id == 9);
    CHECK(model.width == 1200 && model.height == 1800);
    CHECK(model.format_profile == "manga_rtl");
    CHECK(model.target_lang == "zh-CN");
    CHECK(model.nodes.size() == 2);
    CHECK(model.nodes[0].id == "node_001");
    CHECK(model.nodes[0].panel_index.has_value() && *model.nodes[0].panel_index == 0);
    CHECK(model.nodes[0].has_clean_z0);
    CHECK(model.nodes[0].has_z2_mask);
    CHECK(model.nodes[0].has_rendered_z1);
    CHECK(model.nodes[0].ruby_pairs.size() == 1 && model.nodes[0].ruby_pairs[0].ruby == "せんぱい");
    CHECK(model.metrics.artwork && model.metrics.artwork->exact());
    CHECK(model.metrics.deep_fusion_nodes == 1);

    TextNodeView edited = model.nodes[0];
    edited.target_text = "学长，请等一下！";
    edited.bbox = {124, 242, 186, 315};
    edited.style.font_category = "mincho";
    edited.style.fg_color_rgba = {29, 26, 74, 255};
    edited.uncertainty.needs_review = false;
    CHECK(model.apply_node_edit(0, edited));

    const JsonValue& raw_n0 = model.raw_dom.at("nodes").at(0);
    CHECK(raw_n0.get_string("target_text") == "学长，请等一下！");
    CHECK(raw_n0.at("bbox").at(0).as_int() == 124);
    CHECK(raw_n0.at("bbox").at(3).as_int() == 315);
    CHECK(raw_n0.at("source_bbox").at(0).as_int() == 120);
    CHECK(raw_n0.at("source_bbox").at(3).as_int() == 310);
    CHECK(raw_n0.at("style").get_string("font_category") == "mincho");
    CHECK(raw_n0.at("style").at("fg_color_rgba").at(2).as_int() == 74);
    CHECK(raw_n0.at("uncertainty").get_bool("needs_review") == false);
    CHECK(raw_n0.at("target_segments").is_array() && raw_n0.at("target_segments").empty());

    CHECK(raw_n0.at("patches").get_string("clean_z0_png_b64") == "iVBORw0KGgoAAAANSUhEUgAAAAEAAAAB_CLEAN_Z0");
    CHECK(raw_n0.at("patches").get_string("z2_occluder_mask_png_b64") == "iVBORw0KGgoAAAANSUhEUgAAAAEAAAAB_Z2_MASK");
    CHECK(raw_n0.at("patches").get_string("shading_map_png_b64") == "iVBORw0KGgoAAAANSUhEUgAAAAEAAAAB_SHADING");
    CHECK(raw_n0.at("patches").get_string("render_fingerprint") == "fp_abc123");
    CHECK(raw_n0.at("homography_3x3").at(0).at(2).as_double() == 5.0);
    CHECK(raw_n0.at("source_quadrilaterals").at(0).at(2).at(1).as_int() == 550);
    CHECK(model.raw_dom.at("seam_slices").size() == 2);
    CHECK(model.raw_dom.at("seam_slices").at(1).get_string("filename") == "slice_02.png");
    CHECK(model.metrics.needs_review_nodes == 0);

    TextNodeView manual;
    manual.id = "manual_box_1";
    manual.bbox = {50, 60, 140, 80};
    manual.source_text = "メモ";
    manual.target_text = "备忘";
    model.add_manual_node(manual);
    CHECK(model.nodes.size() == 3);
    CHECK(model.raw_dom.at("nodes").size() == 3);
    CHECK(model.raw_dom.at("nodes").at(2).get_string("id") == "manual_box_1");
    const auto& hand_drawn = model.raw_dom.at("nodes").at(2);
    CHECK(hand_drawn.get_string("fusion_mode") == "clean_interior");
    CHECK(hand_drawn.get_string("restoration_path") == "solid_fill");
    CHECK(hand_drawn.at("style").get_string("hollow_mode") == "solid");

    CHECK(model.delete_node(1));
    CHECK(model.nodes.size() == 2);
    CHECK(model.raw_dom.at("nodes").size() == 2);
    CHECK(model.nodes[1].id == "manual_box_1");

    const JsonValue rerender = model.build_rerender_payload("zh-CN", true);
    CHECK(rerender.get_string("target_lang") == "zh-CN");
    CHECK(rerender.get_bool("mark_reviewed") == true);
    CHECK(rerender.at("dom").at("nodes").size() == 2);
    const std::string dumped = rerender.dump();
    CHECK(dumped.find("[124,242,186,315]") != std::string::npos);

    {
        TextNodeView def_node;
        CHECK(def_node.track == TextTrack::Primary);
        CHECK(parse_text_track("primary") == TextTrack::Primary);
        CHECK(parse_text_track("dialogue") == TextTrack::Primary);
        CHECK(parse_text_track("aside") == TextTrack::Aside);
        CHECK(std::string_view(text_track_wire_name(TextTrack::Primary)) == "primary");
        CHECK(std::string_view(text_track_wire_name(TextTrack::Aside)) == "aside");

        const auto parsed_no_track = parse_json(R"({"id":"n_def","bbox":[0,0,10,10]})");
        CHECK(parsed_no_track.ok);
        CHECK(parse_text_node(parsed_no_track.value).track == TextTrack::Primary);

        const auto parsed_legacy_dlg = parse_json(R"({"id":"n_dlg","track":"dialogue","bbox":[0,0,10,10]})");
        CHECK(parsed_legacy_dlg.ok);
        CHECK(parse_text_node(parsed_legacy_dlg.value).track == TextTrack::Primary);

        const auto parsed_aside = parse_json(R"({"id":"n_asd","track":"aside","bbox":[0,0,10,10]})");
        CHECK(parsed_aside.ok);
        CHECK(parse_text_node(parsed_aside.value).track == TextTrack::Aside);

        PageDomModel track_dom;
        track_dom.raw_dom.set("nodes", JsonValue::array());
        TextNodeView m1;
        m1.id = "m_primary";
        track_dom.add_manual_node(m1);
        CHECK(track_dom.nodes[0].track == TextTrack::Primary);
        CHECK(track_dom.raw_dom.at("nodes").at(0).get_string("track") == "primary");

        TextNodeView legacy_dlg = parse_text_node(parsed_legacy_dlg.value);
        NodeDraft draft;
        draft.sync_from(1, 0, legacy_dlg);
        CHECK(draft.track == TextTrack::Primary);
        { BubbleEdits changes; draft.record_changes(changes); changes.apply_to(legacy_dlg); }
        CHECK(legacy_dlg.track == TextTrack::Primary);

        TextNodeView aside_node;
        aside_node.track = TextTrack::Aside;
        draft.sync_from(1, 0, aside_node);
        CHECK(draft.track == TextTrack::Aside);
        { BubbleEdits changes; draft.record_changes(changes); changes.apply_to(aside_node); }
        CHECK(aside_node.track == TextTrack::Aside);

        CHECK(track_dom.apply_node_edit(0, aside_node));
        CHECK(track_dom.raw_dom.at("nodes").at(0).get_string("track") == "aside");
        draft.track = TextTrack::Primary;
        { BubbleEdits changes; draft.record_changes(changes); changes.apply_to(aside_node); }
        CHECK(track_dom.apply_node_edit(0, aside_node));
        CHECK(track_dom.raw_dom.at("nodes").at(0).get_string("track") == "primary");
    }

    {
        const auto zero_json = parse_json(R"({"nodes":[
            {"id":"z_0","reading_order":0},{"id":"z_1","reading_order":1},{"id":"z_2","reading_order":2},
            {"id":"z_3","reading_order":3},{"id":"z_4","reading_order":4},{"id":"z_5","reading_order":5}
        ]})");
        CHECK(zero_json.ok);
        const PageDomModel zero_based = PageDomModel::parse_from_page_dom_response(zero_json.value);
        CHECK(zero_based.zero_based_reading_order);
        for (size_t k = 0; k < 6u; ++k) {
            CHECK(display_reading_order(zero_based, k) == static_cast<int>(k + 1u));
        }

        const auto one_json = parse_json(R"({"nodes":[
            {"id":"o_1","reading_order":1},{"id":"o_2","reading_order":2},
            {"id":"o_3","reading_order":3},{"id":"o_4","reading_order":4}
        ]})");
        CHECK(one_json.ok);
        const PageDomModel one_based = PageDomModel::parse_from_page_dom_response(one_json.value);
        CHECK(!one_based.zero_based_reading_order);
        for (size_t k = 0; k < 4u; ++k) {
            CHECK(display_reading_order(one_based, k) == static_cast<int>(k + 1u));
        }

        CHECK(short_restoration_label("structure_tensor_line") == "tensor_line");
        CHECK(short_restoration_label("fft_halftone_lattice") == "fft_halftone");
        CHECK(short_restoration_label("light_lettering_gradient") == "light_grad");
        CHECK(short_restoration_label("cross_edition_fusion") == "cross_fusion");
        CHECK(short_restoration_label("inverse_alpha_unmix") == "alpha_unmix");
        CHECK(short_restoration_label("narrow_slit_pde") == "slit_pde");
        CHECK(short_restoration_label("lama_masked") == "lama");
    }
}

void test_domain_fixtures() {
    using namespace prismt;

    {
        const auto p = parse_json(R"({
            "status": "ok",
            "engine_connected": true,
            "engine": {
                "status": "ok",
                "device": "cuda",
                "hardware": {
                    "configured_device": "auto",
                    "active_device": "cuda:0",
                    "cuda_available": true,
                    "gpu_name": "NVIDIA GeForce RTX 4090",
                    "vram_total_mb": 24564
                }
            },
            "device": "auto",
            "max_concurrency": 3,
            "llm_configured": true,
            "llm_model": "gpt-4.1",
            "llm_vision": true,
            "llm_reasoning_effort": "medium",
            "default_target_lang": "zh-CN"
        })");
        CHECK(p.ok);
        const HealthInfo h = parse_health(p.value);
        CHECK(h.engine_connected);
        CHECK(h.device == "auto");
        CHECK(h.active_device == "cuda:0");
        CHECK(h.max_concurrency == 3);
        CHECK(h.llm_configured);
        CHECK(h.llm_model == "gpt-4.1");
        CHECK(h.llm_vision);
        CHECK(h.llm_reasoning_effort == "medium");
        CHECK(h.default_target_lang == "zh-CN");
        CHECK(h.gpu_name == "NVIDIA GeForce RTX 4090");
        CHECK(h.vram_total_mb == 24564);
        CHECK(h.cuda_available);
    }

    {
        const auto ps = parse_json(R"({"works":4,"pages":128,"needs_review":7,"characters":15,"glossary_size":42})");
        CHECK(ps.ok);
        const StoreStats st = parse_stats(ps.value);
        CHECK(st.works == 4 && st.pages == 128 && st.needs_review == 7 && st.characters == 15 && st.glossary_size == 42);

        const auto pw = parse_json(R"({"works":[{
            "id":11,"title":"葬送のフリーレン","source_lang":"ja","target_lang":"zh-CN",
            "format_profile":"manga_rtl","page_count":24,"review_count":2,"reviewed_count":22,
            "chapter_count":2,"cover_page_id":101,"updated_at":"2026-12-06T09:00:00Z","created_at":"2026-12-01T00:00:00Z"
        }]})");
        CHECK(pw.ok);
        const auto works = parse_works_response(pw.value);
        CHECK(works.size() == 1);
        CHECK(works[0].id == 11 && works[0].title == "葬送のフリーレン" && works[0].cover_page_id == 101);

        const auto pp = parse_json(R"({"pages":[{
            "id":101,"work_id":11,"chapter_title":"Ch.1","page_index":0,"filename":"001.png",
            "width":1100,"height":1600,"format_profile":"manga_rtl","status":"reviewed",
            "needs_review":false,"total_nodes":6,"bit_exact_unmasked_ratio":1.0,"updated_at":"2026-12-06T09:00:00Z"
        }]})");
        CHECK(pp.ok);
        const auto pages = parse_pages_response(pp.value);
        CHECK(pages.size() == 1 && pages[0].id == 101 && pages[0].status == "reviewed");
    }

    {
        const auto pj = parse_json(R"({
            "version": 19,
            "jobs": [{
                "id": "job_1733500000_1",
                "version": 19,
                "status": "running",
                "source_kind": "plugin",
                "work_title": "Sakuga Test",
                "chapter_title": "Ch.01",
                "work_id": 11,
                "total_units": 12,
                "downloaded_units": 6,
                "completed_units": 4,
                "current_stage": "translating",
                "current_file": "005.png",
                "message": "正在编译叙事上下文",
                "page_ids": [101, 102, 103, 104],
                "units": [
                    {"index": 0, "filename": "001.png", "page_id": 101, "stage": "page_done", "updated_at": "2026-12-06T10:00:00Z"},
                    {"index": 4, "filename": "005.png", "stage": "translating", "updated_at": "2026-12-06T10:00:12Z"}
                ],
                "logs": [
                    {"at": "10:00:12", "stage": "translating", "filename": "005.png", "level": "info", "message": "batch 1/2"}
                ],
                "avg_page_ms": 2300,
                "eta_ms": 18400,
                "elapsed_ms": 9200
            }],
            "active": {
                "id": "job_1733500000_1",
                "version": 19,
                "status": "running",
                "work_title": "Sakuga Test",
                "total_units": 12,
                "completed_units": 4
            }
        })");
        CHECK(pj.ok);
        const auto feed = parse_jobs_response(pj.value);
        CHECK(feed.has_value());
        if (!feed) return;
        const auto& active = feed->active_job;
        const auto ver = feed->version;
        const auto& jobs = feed->jobs;
        CHECK(!parse_jobs_response(parse_json(R"({"jobs":[],"active":null})").value));
        CHECK(!parse_jobs_response(parse_json(R"({"version":1,"active":null})").value));
        CHECK(ver == 19);
        CHECK(jobs.size() == 1);
        CHECK(jobs[0].id == "job_1733500000_1");
        CHECK(jobs[0].page_ids.size() == 4 && jobs[0].page_ids[3] == 104);
        CHECK(jobs[0].units.size() == 2 && jobs[0].units[1].stage == "translating");
        CHECK(jobs[0].logs.size() == 1 && jobs[0].logs[0].level == "info");
        CHECK(active.has_value() && active->completed_units == 4);
    }

    {
        const auto pset = parse_json(R"({
            "settings": {
                "device": "cuda",
                "max_concurrency": 2,
                "llm_max_concurrency": 12,
                "target_lang": "zh-CN",
                "proxy_url": "http://127.0.0.1:7890",
                "llm_base_url": "https://api.example.com/v1",
                "llm_model": "claude-sonnet",
                "llm_reasoning_effort": "low",
                "llm_timeout_seconds": 240,
                "llm_vision": true,
                "llm_source_prepass": true,
                "llm_vision_audit": false,
                "preserve_art_text": true,
                "llm_batch_size": 24
            },
            "llm_api_key_set": true,
            "llm_api_key_masked": "****9f2a",
            "engine_managed": true,
            "settings_file": "data/settings.json",
            "local_presets": [{
                "provider": "openai",
                "model_id": "gpt-4o",
                "display_name": "GPT-4o Vision",
                "base_url": "https://api.openai.com/v1",
                "supports_vision": true,
                "has_api_key": true
            }]
        })");
        CHECK(pset.ok);
        const SettingsBundle sb = parse_settings_bundle(pset.value);
        CHECK(sb.settings.device == "cuda");
        CHECK(sb.settings.max_concurrency == 2);
        CHECK(sb.settings.llm_max_concurrency == 12);
        CHECK(sb.settings.preserve_art_text == true);
        CHECK(sb.settings.llm_timeout_seconds == 240);
        CHECK(sb.settings.proxy_url == "http://127.0.0.1:7890");
        CHECK(sb.settings.llm_batch_size == 24);
        CHECK(sb.llm_api_key_set && sb.llm_api_key_masked == "****9f2a");
        CHECK(sb.engine_managed);
        CHECK(sb.local_presets.size() == 1 && sb.local_presets[0].supports_vision);

        SettingsDraft sd;
        sd.sync_from_bundle(sb);
        CHECK(sd.llm_max_concurrency == 12);
        CHECK(sd.preserve_art_text == true);
        CHECK(sd.timeout_s == 240);
        const JsonValue spayload = sd.build_payload();
        CHECK(spayload.as_object().empty());
        sd.llm_vision = !sb.settings.llm_vision;
        CHECK(sd.build_payload().as_object().size() == 1);
        CHECK(sd.build_payload().get_bool("llm_vision") == !sb.settings.llm_vision);

        // Clamping checks on SettingsDraft
        SettingsBundle legacy_sb = sb;
        legacy_sb.settings.llm_max_concurrency = 0;
        legacy_sb.settings.preserve_art_text = false;
        sd.sync_from_bundle(legacy_sb);
        CHECK(sd.llm_max_concurrency == 8);
        CHECK(sd.preserve_art_text == false);
        sd.llm_max_concurrency = 99;
        CHECK(sd.build_payload().get_int("llm_max_concurrency") == 16);
        sd.llm_max_concurrency = -3;
        CHECK(sd.build_payload().get_int("llm_max_concurrency") == 1);

        const auto ptest = parse_json(R"({"ok":true,"latency_ms":642,"model":"gpt-4o","reasoning_effort":"none"})");
        CHECK(ptest.ok);
        const TestLlmOutcome tlo = parse_test_llm_outcome(ptest.value);
        CHECK(tlo.ok && tlo.latency_ms == 642 && tlo.model == "gpt-4o");
    }

    {
        // SetupStatus and UpdateCheckResult JSON parsing
        const auto psetup = parse_json(R"JSON({
            "ready": false,
            "runtime_ready": true,
            "models_ready": false,
            "uv_available": true,
            "cuda_available": true,
            "recommended_profile": "cuda",
            "installing": true,
            "stage": "downloading_models",
            "message": "Downloading LaMa weights...",
            "progress": 65.0,
            "models": [
                {"id": "comic_text", "name": "comic_text", "label": "Comic Text Detector (ONNX)", "ready": true, "required": true, "size_bytes": 96000000},
                {"id": "lama", "name": "lama", "label": "Anime/Manga Big-LaMa Inpainter", "ready": false, "required": true, "size_bytes": 205000000},
                {"id": "source_ocr", "name": "source_ocr", "label": "Manga OCR NAR Small (ONNX)", "ready": true, "required": true, "size_bytes": 180000000}
            ]
        })JSON");
        CHECK(psetup.ok);
        const SetupStatus ss = parse_setup_status(psetup.value);
        CHECK(!ss.ready);
        CHECK(ss.runtime_ready);
        CHECK(!ss.models_ready);
        CHECK(ss.cuda_available);
        CHECK(ss.recommended_profile == "cuda");
        CHECK(ss.installing);
        CHECK(std::abs(ss.progress - 0.65) < 1e-6);
        CHECK(ss.models.size() == 3u);
        CHECK(ss.models[0].name == "Comic Text Detector (ONNX)");
        CHECK(ss.ready_model_count() == 2);
        CHECK(ss.missing_required_model_count() == 1);

        const auto pupd = parse_json(R"JSON({
            "current_version": "0.1.0",
            "latest_version": "0.2.0",
            "has_update": true,
            "release_url": "https://github.com/senran-N/prism-t/releases/tag/v0.2.0",
            "repo_url": "https://github.com/senran-N/prism-t",
            "release_notes": "New release"
        })JSON");
        CHECK(pupd.ok);
        const UpdateCheckResult uc = parse_update_check(pupd.value);
        CHECK(uc.checked);
        CHECK(uc.current_version == "0.1.0");
        CHECK(uc.latest_version == "0.2.0");
        CHECK(uc.update_available);
        CHECK(uc.release_url.find("/releases/tag/v0.2.0") != std::string::npos);

        CHECK(is_local_server_url("http://127.0.0.1:3090"));
        CHECK(is_local_server_url("http://localhost:3090/api"));
        CHECK(is_local_server_url("http://[::1]:3090"));
        CHECK(!is_local_server_url("https://api.example.com:3090"));
        CHECK(!is_local_server_url("http://localhost:3090@example.com"));
        CHECK(!is_local_server_url("http://[::1]@example.com"));
        CHECK(is_local_server_url("http://[::1]"));
    }

    {
        // Color preservation, comic_sans font category, bubble kind, and DomUndoStack tests
        TextNodeView custom;
        custom.id = "node_color_test";
        custom.bubble_kind = "shout_spiky";
        custom.target_text = "原始台词";
        custom.style.font_category = "comic_sans";
        custom.style.source_font_size_px = 34.0;
        custom.style.fg_color_rgba = {42, 18, 95, 255};
        custom.style.outline_color_rgba = {240, 210, 120, 255};

        NodeDraft draft;
        draft.sync_from(99, 0, custom);
        CHECK(draft.fg_color_preset == -1);
        CHECK(draft.outline_color_preset == -1);
        CHECK(draft.font_category_idx == 4);
        CHECK(draft.bubble_kind_idx == 1);
        CHECK(std::abs(draft.source_font_size_px - 34.0f) < 1e-4f);

        copy_str_to_buf("修改后的台词", draft.target_text.data(), draft.target_text.size());
        TextNodeView out_node = custom;
        { BubbleEdits changes; draft.record_changes(changes); changes.apply_to(out_node); }
        CHECK(out_node.target_text == "修改后的台词");
        CHECK(out_node.style.fg_color_rgba == (std::array<int, 4>{42, 18, 95, 255}));
        CHECK(out_node.style.outline_color_rgba == (std::array<int, 4>{240, 210, 120, 255}));
        CHECK(out_node.style.font_category == "comic_sans");
        CHECK(out_node.bubble_kind == "shout_spiky");
        CHECK(std::abs(out_node.style.source_font_size_px - 34.0) < 1e-4);

        // Show the matching preset, retaining legacy metadata until the user changes it.
        TextNodeView legacy_comic = custom;
        legacy_comic.style.font_category = "comic";
        draft.sync_from(99, 0, legacy_comic);
        CHECK(draft.font_category_idx == 4);
        { BubbleEdits changes; draft.record_changes(changes); changes.apply_to(legacy_comic); }
        CHECK(legacy_comic.style.font_category == "comic");

        TextNodeView retained = custom;
        retained.target_text = std::string(4094, 'A') + "长尾台词";
        retained.speaker_cluster_id = std::string(200, 's');
        retained.bubble_kind = "custom_caption";
        retained.style.font_category = "handwritten_custom";
        retained.style.outline_width_px = 19.125;
        draft.sync_from(99, 0, retained);
        CHECK(std::string(draft.target_text.data()) == retained.target_text);
        draft.keep_original = true;
        BubbleEdits changes;
        CHECK(draft.record_changes(changes));
        auto edited = retained;
        changes.apply_to(edited);
        CHECK(edited.keep_original && edited.target_text == retained.target_text && edited.speaker_cluster_id == retained.speaker_cluster_id);
        CHECK(edited.style == retained.style && edited.bubble_kind == retained.bubble_kind);
        // An independently changed field from a new server snapshot survives replay of the local patch.
        edited.target_text = "server update";
        changes.apply_to(edited);
        CHECK(edited.target_text == "server update");
        PageDomModel manual_page;
        manual_page.add_manual_node({});
        manual_page.add_manual_node({});
        manual_page.delete_node(0);
        manual_page.add_manual_node({});
        CHECK(manual_page.nodes[0].id != manual_page.nodes[1].id);

        // DomUndoStack push / undo / redo / cap
        DomUndoStack stack;
        PageDomModel cur = MangaCanvas::make_demo_dom();
        int sel = 0;
        CHECK(!stack.can_undo() && !stack.can_redo());

        stack.push(cur, sel);
        cur.nodes[0].target_text = "编辑一次";
        sel = 1;
        stack.push(cur, sel);
        cur.nodes[0].target_text = "编辑两次";
        sel = 2;

        CHECK(stack.can_undo() && !stack.can_redo());
        CHECK(stack.undo(cur, sel));
        CHECK(cur.nodes[0].target_text == "编辑一次" && sel == 1);
        CHECK(stack.can_undo() && stack.can_redo());

        CHECK(stack.undo(cur, sel));
        CHECK(cur.nodes[0].target_text == "今夜，斩断这道边界！" && sel == 0);
        CHECK(!stack.can_undo() && stack.can_redo());

        CHECK(stack.redo(cur, sel));
        CHECK(cur.nodes[0].target_text == "编辑一次" && sel == 1);

        // New push clears redo branch
        stack.push(cur, sel);
        CHECK(!stack.can_redo());

        // Depth cap check
        for (int k = 0; k < 40; ++k) {
            stack.push(cur, k % 4);
        }
        CHECK(stack.undo_stack.size() == DomUndoStack::kMaxDepth);
        stack.clear();
        CHECK(!stack.can_undo() && !stack.can_redo());
    }

    {
        const auto pper = parse_json(R"({
            "characters": [{"id":1,"work_id":11,"cluster_key":"spk_0","name_raw":"フリーレン","name_target":"芙莉莲","first_person":"私","speech_style":"淡然"}],
            "relations": [{"work_id":11,"from_char_id":1,"to_char_id":2,"honorific_target":"菲伦","register_note":"师徒"}],
            "glossary": [{"id":3,"work_id":11,"source_term":"ゾルトラーク","target_term":"一般攻击魔法","ruby_override":"杀人之魔法","notes":"魔族魔法"}]
        })");
        CHECK(pper.ok);
        const WorkPersonas wp = parse_personas(pper.value);
        CHECK(wp.characters.size() == 1 && wp.characters[0].name_target == "芙莉莲");
        CHECK(wp.relations.size() == 1 && wp.relations[0].honorific_target == "菲伦");
        CHECK(wp.glossary.size() == 1 && wp.glossary[0].target_term == "一般攻击魔法");
    }

    {
        const auto psrc = parse_json(R"({
            "sources": [{"id":5,"name":"Local Komga","kind":"opds","base_url":"http://127.0.0.1:25600/opds","headers":{"Authorization":"Basic abc"},"default_profile":"manga_rtl"}]
        })");
        CHECK(psrc.ok);
        std::vector<ComicSource> srcs;
        parse_sources_response(psrc.value, srcs);
        CHECK(srcs.size() == 1 && srcs[0].id == 5 && srcs[0].headers.empty());

        const auto pbr = parse_json(R"({
            "kind": "chapters",
            "title": "Sample Manga",
            "source_kind": "plugin",
            "chapters": [{
                "id": "ch_1",
                "title": "Ch.1 Awakening",
                "chapter_num": "1",
                "language": "ja",
                "page_count": 18,
                "source_kind": "plugin",
                "url": "https://library.example/chapter/ch_1",
                "pages": [{"index": 0, "filename": "001.jpg", "url": "https://cdn.example/001.jpg"}]
            }]
        })");
        CHECK(pbr.ok);
        const SourceBrowseResult br = parse_source_browse_result(pbr.value);
        CHECK(br.kind == SourceBrowseKind::Chapters && br.chapters.size() == 1 && br.chapters[0].pages.size() == 1);

        const auto pbox = parse_json(R"({"is_text":true,"source_text":"危ない！","target_text":"小心！","target_segments":["小心！"]})");
        CHECK(pbox.ok);
        const TranslateBoxResult tbr = parse_translate_box_result(pbox.value);
        CHECK(tbr.is_text && tbr.source_text == "危ない！" && tbr.target_text == "小心！");
        StagedBubble moved;
        moved.in_flight.vision = tbr;
        moved.in_flight.vision->bbox = {10, 12, 14, 16};
        moved.finish(false);
        TextNodeView different;
        different.bbox = {13, 12, 14, 16};
        moved.apply_to(different);
        CHECK(different.source_text.empty() && different.target_text.empty());
        different.bbox = {10, 12, 14, 16};
        moved.apply_to(different);
        CHECK(different.target_text == tbr.target_text);
    }
}

struct PixelCapture {
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<uint8_t> rgba;

    void at(uint32_t x, uint32_t y, uint8_t& r, uint8_t& g, uint8_t& b, uint8_t& a) const {
        const size_t idx = (static_cast<size_t>(y) * width + x) * 4u;
        r = rgba[idx + 0];
        g = rgba[idx + 1];
        b = rgba[idx + 2];
        a = rgba[idx + 3];
    }
};

bool capture_callback(const uint8_t* rgba, uint32_t w, uint32_t h, uint32_t pitch, void* ud) {
    auto* cap = static_cast<PixelCapture*>(ud);
    cap->width = w;
    cap->height = h;
    cap->rgba.resize(static_cast<size_t>(w) * h * 4u);
    for (uint32_t y = 0; y < h; ++y) {
        std::memcpy(cap->rgba.data() + static_cast<size_t>(y) * w * 4u, rgba + static_cast<size_t>(y) * pitch, w * 4u);
    }
    return true;
}

void test_theme_gpu_shaders_and_inbox() {
    using namespace prismt;

    const MangaPalette light = sakuga_paper_palette();
    const MangaPalette dark = midnight_ink_palette();
    CHECK(!light.dark && dark.dark);
    CHECK(light.canvas.pack_rgba8() == etch::Color::rgb_hex(0xF8F7FC).pack_rgba8());
    CHECK(light.ink.pack_rgba8() == etch::Color::rgb_hex(0x1D1A4A).pack_rgba8());
    CHECK(light.impact.pack_rgba8() == etch::Color::rgb_hex(0xFF5FA8).pack_rgba8());
    CHECK(dark.canvas.pack_rgba8() == etch::Color::rgb_hex(0x100E24).pack_rgba8());
    CHECK(dark.primary.pack_rgba8() == etch::Color::rgb_hex(0x8B80FF).pack_rgba8());

    const MangaPalette mid = lerp_palette(light, dark, 0.5f);
    CHECK(mid.canvas.pack_rgba8() != light.canvas.pack_rgba8());
    CHECK(mid.canvas.pack_rgba8() != dark.canvas.pack_rgba8());

    const etch::Theme et_light = to_etch_theme(light);
    CHECK(et_light.focus_ring.pack_rgba8() == light.impact.pack_rgba8());
    CHECK(et_light.bg_surface.pack_rgba8() == light.surface.pack_rgba8());

    const ComicCardShadows shadows = comic_card_shadows(light, 1.0f);
    CHECK(shadows.count == 2);
    CHECK(shadows.layers[0].blur_px == 0.0f && shadows.layers[0].offset.x == 4.0f);

    etch::BoxDesc elev_box = {};
    apply_studio_elevation(elev_box, light, 1.0f);
    CHECK(elev_box.shadow_count == 2u);
    CHECK(elev_box.shadows[0].blur_px > 0.0f && elev_box.shadows[1].blur_px > elev_box.shadows[0].blur_px);
    apply_studio_elevation(elev_box, light, 0.0f);
    CHECK(elev_box.shadow_count == 0u);

    etch::Context* ctx = etch::create_context({.headless = true, .respect_reduced_motion = false});
    CHECK(ctx != nullptr);
    if (!ctx) return;

    etch::set_theme(et_light, ctx);
    const StudioFonts fonts = init_studio_fonts(ctx);
    CHECK(etch::is_font_loaded(ctx, fonts.sans));

    const StudioIcons icons = init_studio_icons(ctx);
    CHECK(icons.prism_logo != etch::kInvalidSprite);
    const auto logo_size = etch::sprite_size(ctx, icons.prism_logo);
    CHECK(logo_size.x == logo_size.y && logo_size.x >= 52.0f);
    CHECK(icons.manga_page != etch::kInvalidIcon);
    CHECK(icons.slash_split != etch::kInvalidIcon);
    CHECK(icons.loupe != etch::kInvalidIcon);
    CHECK(icons.spark_vfx != etch::kInvalidIcon);
    CHECK(icons.shield_exact != etch::kInvalidIcon);
    CHECK(icons.layers_z != etch::kInvalidIcon);
    CHECK(icons.flow_dag != etch::kInvalidIcon);
    CHECK(icons.search != etch::kInvalidIcon);
    CHECK(icons.settings != etch::kInvalidIcon);

    const etch::ShaderSurfaceId stage_id = etch::create_shader_surface(ctx, sakuga_stage_shader_desc());
    const etch::ShaderSurfaceId fx_id = etch::create_shader_surface(ctx, sakuga_fx_shader_desc());
    CHECK(stage_id != 0u);
    CHECK(fx_id != 0u);

    constexpr uint32_t kTexSize = 64u;
    std::vector<uint8_t> raw_px(kTexSize * kTexSize * 4u);
    std::vector<uint8_t> comp_px(kTexSize * kTexSize * 4u);
    for (uint32_t y = 0; y < kTexSize; ++y) {
        for (uint32_t x = 0; x < kTexSize; ++x) {
            const size_t idx = (static_cast<size_t>(y) * kTexSize + x) * 4u;
            raw_px[idx + 0] = 240; raw_px[idx + 1] = 238; raw_px[idx + 2] = 248; raw_px[idx + 3] = 255;
            if (x < kTexSize / 2u) {
                comp_px[idx + 0] = 240; comp_px[idx + 1] = 238; comp_px[idx + 2] = 248; comp_px[idx + 3] = 255;
            } else {
                comp_px[idx + 0] = 29; comp_px[idx + 1] = 26; comp_px[idx + 2] = 74; comp_px[idx + 3] = 255;
            }
        }
    }

    etch::LoadedTexture raw_tex = etch::create_texture_rgba(ctx, {
        .rgba_pixels = raw_px.data(), .width = kTexSize, .height = kTexSize, .srgb = true, .debug_name = "test_raw",
    });
    etch::LoadedTexture comp_tex = etch::create_texture_rgba(ctx, {
        .rgba_pixels = comp_px.data(), .width = kTexSize, .height = kTexSize, .srgb = true, .debug_name = "test_comp",
    });
    CHECK(static_cast<bool>(raw_tex));
    CHECK(static_cast<bool>(comp_tex));
    CHECK(etch::flush_texture_uploads(ctx));

    constexpr uint32_t kVp = 128u;
    auto render_stage_mode = [&](float mode, float split_pos, float tilt, float scan, float loupe_r, uint64_t rev,
                                 PixelCapture& out_cap, const char* png_out = nullptr) -> bool {
        etch::begin_frame(ctx, {.viewport_w = kVp, .viewport_h = kVp});
        etch::ShaderSurfaceEvalDesc eval = {};
        eval.width = kVp;
        eval.height = kVp;
        eval.revision = rev;
        eval.enabled = true;
        eval.textures[0] = raw_tex.texture;
        eval.textures[1] = comp_tex.texture;
        eval.params[0] = {mode, split_pos, tilt, scan};
        eval.params[1] = {0.50f, 0.50f, loupe_r, 2.5f};
        eval.params[2] = {1.0f, 0.85f, 0.35f, 1.0f};
        eval.params[3] = {1.0f, 1.0f, 0.0f, 0.0f};
        SDL_GPUTexture* out_tex = etch::eval_shader_surface(ctx, stage_id, eval);
        if (!out_tex) {
            etch::end_frame(ctx);
            return false;
        }
        etch::begin_box({.width = etch::Sizing::fixed(static_cast<float>(kVp)),
                         .height = etch::Sizing::fixed(static_cast<float>(kVp))});
        etch::draw_image({.texture = out_tex, .rect = {0.0f, 0.0f, static_cast<float>(kVp), static_cast<float>(kVp)}});
        etch::end_box();
        etch::end_frame(ctx);

        bool ok = etch::render_headless_pixels(ctx, {
            .frame_width = kVp, .frame_height = kVp,
            .clear_color = etch::Color::black(),
            .receive = capture_callback, .user_data = &out_cap,
        });
        if (ok && png_out) {
            ok &= etch::render_headless_png(ctx, kVp, kVp, png_out, etch::Color::black());
        }
        return ok;
    };

    PixelCapture cap_comp;
    CHECK(render_stage_mode(0.0f, 0.5f, 0.0f, 0.0f, 0.0f, 1u, cap_comp));
    {
        uint8_t lr, lg, lb, la, rr, rg, rb, ra;
        cap_comp.at(16, 64, lr, lg, lb, la);
        cap_comp.at(110, 64, rr, rg, rb, ra);
        CHECK(lr > 220 && lg > 220 && lb > 220 && la == 255);
        CHECK(rr < 50 && rg < 50 && rb < 100 && ra == 255);
    }

    PixelCapture cap_raw;
    CHECK(render_stage_mode(1.0f, 0.5f, 0.0f, 0.0f, 0.0f, 2u, cap_raw));
    {
        uint8_t rr, rg, rb, ra;
        cap_raw.at(110, 64, rr, rg, rb, ra);
        CHECK(rr > 220 && rg > 220 && rb > 220 && ra == 255);
    }

    PixelCapture cap_blade;
    CHECK(render_stage_mode(2.0f, 0.5f, 0.25f, 0.0f, 0.0f, 30u, cap_blade));
    {
        uint8_t cr, cg, cb, ca;
        cap_blade.at(64, 64, cr, cg, cb, ca);
        CHECK(cr > 235 && cg > 200 && cb > 220 && ca == 255);
    }

    const std::string png_path = "prismt_sakuga_stage_check.png";
    PixelCapture cap_split;
    CHECK(render_stage_mode(2.0f, 0.5f, 0.25f, 0.35f, 0.16f, 3u, cap_split, png_path.c_str()));
    {
        std::error_code ec;
        CHECK(std::filesystem::exists(png_path, ec));
        CHECK(std::filesystem::file_size(png_path, ec) > 100u);
        std::filesystem::remove(png_path, ec);

        uint8_t lr, lg, lb, la, rr, rg, rb, ra;
        cap_split.at(8, 64, lr, lg, lb, la);
        cap_split.at(120, 64, rr, rg, rb, ra);
        CHECK(lr > 200 && rr < 60);
    }

    PixelCapture cap_diff;
    CHECK(render_stage_mode(3.0f, 0.5f, 0.0f, 0.0f, 0.0f, 4u, cap_diff));
    {
        uint8_t lr, lg, lb, la, rr, rg, rb, ra;
        cap_diff.at(16, 64, lr, lg, lb, la);
        cap_diff.at(110, 64, rr, rg, rb, ra);
        CHECK(lr < 190 && lg < 190);
        CHECK((rr > 140 || rb > 140) && (rr > 80));
    }

    {
        etch::begin_frame(ctx, {.viewport_w = kVp, .viewport_h = kVp});
        etch::ShaderSurfaceEvalDesc eval_idle = {};
        eval_idle.width = kVp;
        eval_idle.height = kVp;
        eval_idle.revision = 10u;
        eval_idle.enabled = true;
        SDL_GPUTexture* fx_idle = etch::eval_shader_surface(ctx, fx_id, eval_idle);
        CHECK(fx_idle != nullptr);
        etch::begin_box({.width = etch::Sizing::fixed(static_cast<float>(kVp)),
                         .height = etch::Sizing::fixed(static_cast<float>(kVp))});
        etch::draw_image({.texture = fx_idle, .rect = {0, 0, static_cast<float>(kVp), static_cast<float>(kVp)}});
        etch::end_box();
        etch::end_frame(ctx);

        PixelCapture cap_idle;
        CHECK(etch::render_headless_pixels(ctx, {
            .frame_width = kVp, .frame_height = kVp,
            .clear_color = etch::Color::black(),
            .receive = capture_callback, .user_data = &cap_idle,
        }));
        uint64_t idle_sum = 0;
        for (size_t i = 0; i < cap_idle.rgba.size(); i += 4) {
            idle_sum += cap_idle.rgba[i] + cap_idle.rgba[i + 1] + cap_idle.rgba[i + 2];
        }
        CHECK(idle_sum == 0u);

        etch::begin_frame(ctx, {.viewport_w = kVp, .viewport_h = kVp});
        etch::ShaderSurfaceEvalDesc eval_active = {};
        eval_active.width = kVp;
        eval_active.height = kVp;
        eval_active.revision = 11u;
        eval_active.enabled = true;
        eval_active.params[0] = {0.5f, 0.5f, 0.35f, 1.0f};
        eval_active.params[1] = {0.9f, 3.0f, 0.0f, 0.0f};
        eval_active.params[2] = {0.06f, 0.0f, 0.0f, 1.0f};
        SDL_GPUTexture* fx_active = etch::eval_shader_surface(ctx, fx_id, eval_active);
        CHECK(fx_active != nullptr);
        etch::begin_box({.width = etch::Sizing::fixed(static_cast<float>(kVp)),
                         .height = etch::Sizing::fixed(static_cast<float>(kVp))});
        etch::draw_image({.texture = fx_active, .rect = {0, 0, static_cast<float>(kVp), static_cast<float>(kVp)}});
        etch::end_box();
        etch::end_frame(ctx);

        PixelCapture cap_active;
        CHECK(etch::render_headless_pixels(ctx, {
            .frame_width = kVp, .frame_height = kVp,
            .clear_color = etch::Color::black(),
            .receive = capture_callback, .user_data = &cap_active,
        }));
        uint64_t active_nonzero = 0;
        for (size_t i = 0; i < cap_active.rgba.size(); i += 4) {
            if (cap_active.rgba[i] > 10 || cap_active.rgba[i + 1] > 10 || cap_active.rgba[i + 2] > 10) {
                ++active_nonzero;
            }
        }
        CHECK(active_nonzero > 100u);
    }

    {
        DaemonBridge bridge("http://127.0.0.1:3090", "test-token");
        bridge.start(ctx, false);

        std::thread producer([&bridge]() {
            DaemonEvent e1;
            e1.ok = true;
            auto& p1 = e1.payload.emplace<BootstrapLoadedPayload>();
            p1.health.engine_connected = true;
            p1.health.gpu_name = "Test RTX";
            p1.stats.pages = 42;
            bridge.post_event(std::move(e1));

            DaemonEvent e2;
            e2.ok = true;
            auto& p2 = e2.payload.emplace<JobFeed>();
            p2.version = 99;
            bridge.post_event(std::move(e2));
        });
        producer.join();

        CHECK(bridge.pending_events() == 2u);
        const auto events = bridge.poll_events(16u);
        CHECK(events.size() == 2u);
        const auto* b0 = std::get_if<BootstrapLoadedPayload>(&events[0].payload);
        CHECK(b0 != nullptr && events[0].ok && b0->health.gpu_name == "Test RTX" && b0->stats.pages == 42);
        const auto* j1 = std::get_if<JobFeed>(&events[1].payload);
        CHECK(j1 != nullptr && j1->version == 99u);
        CHECK(bridge.pending_events() == 0u);

        MultipartFile mf_path;
        mf_path.source = std::filesystem::path("sample.png");
        CHECK(std::holds_alternative<std::filesystem::path>(mf_path.source));
        MultipartFile mf_bytes;
        mf_bytes.source = std::vector<uint8_t>{0x89u, 0x50u, 0x4Eu, 0x47u};
        CHECK(std::holds_alternative<std::vector<uint8_t>>(mf_bytes.source));

        bridge.stop();
    }

    {
        const auto tmp_dir = std::filesystem::temp_directory_path() / "prismt_token_test";
        std::error_code ec;
        std::filesystem::create_directories(tmp_dir / "data", ec);
        {
            std::ofstream ofs(tmp_dir / "data" / "admin.key", std::ios::binary | std::ios::trunc);
            ofs << "  unit2_test_admin_token_9876543210 \r\n";
        }
        if (!std::getenv("PRISM_T_ADMIN_TOKEN")) {
            CHECK(discover_local_admin_token(tmp_dir.string()) == "unit2_test_admin_token_9876543210");
        }
        std::filesystem::remove_all(tmp_dir, ec);

        HttpClient hc("http://127.0.0.1:3090///", "  tok_abc  ");
        CHECK(hc.base_url() == "http://127.0.0.1:3090");
        CHECK(hc.admin_token() == "tok_abc");
    }

    etch::destroy_texture(ctx, &raw_tex);
    etch::destroy_texture(ctx, &comp_tex);
    etch::destroy_shader_surface(ctx, stage_id);
    etch::destroy_shader_surface(ctx, fx_id);
    etch::destroy_context(ctx);
    etch::set_current_context(nullptr);
}

std::string build_artifact_path(const char* filename) {
#ifdef PRISMT_BUILD_DIR
    return (std::filesystem::path(PRISMT_BUILD_DIR) / filename).string();
#else
    return std::string(filename);
#endif
}

void test_sakuga_vfx_and_canvas_stage() {
    using namespace prismt;

    etch::Context* ctx = etch::create_context({.headless = true, .respect_reduced_motion = false});
    CHECK(ctx != nullptr);
    if (!ctx) return;

    const MangaPalette palette = sakuga_paper_palette();
    etch::set_theme(to_etch_theme(palette), ctx);
    const StudioFonts fonts = init_studio_fonts(ctx);
    const StudioIcons icons = init_studio_icons(ctx);

    SakugaFxEngine fx;
    fx.init(ctx);
    CHECK(fx.enabled());
    CHECK(!fx.is_active());

    fx.trigger(SakugaBurstKind::CommitImpact, {640.0f, 360.0f}, {1280.0f, 720.0f}, palette);
    CHECK(fx.is_active());

    for (int step = 0; step < 120; ++step) {
        fx.tick(1.0f / 60.0f, ctx);
    }
    CHECK(!fx.is_active());
    CHECK(fx.shake_offset().x == 0.0f && fx.shake_offset().y == 0.0f);

    fx.set_reduced_motion(true);
    fx.trigger(SakugaBurstKind::CommitImpact, {640.0f, 360.0f}, {1280.0f, 720.0f}, palette);
    CHECK(!fx.is_active());
    fx.trigger(SakugaBurstKind::JobComplete, {640.0f, 360.0f}, {1280.0f, 720.0f}, palette);
    CHECK(!fx.is_active());

    fx.set_reduced_motion(false);
    fx.trigger(SakugaBurstKind::ExportFlash, {640.0f, 360.0f}, {1280.0f, 720.0f}, palette);
    CHECK(fx.is_active());
    fx.set_reduced_motion(true);
    CHECK(!fx.is_active());
    fx.set_reduced_motion(false);

    MangaCanvas canvas;
    canvas.init(ctx);
    canvas.set_synthetic_demo_page(ctx);
    CHECK(canvas.has_images());
    CHECK(canvas.page_width() == 768u && canvas.page_height() == 1080u);

    const PageDomModel demo_dom = MangaCanvas::make_demo_dom();
    CHECK(demo_dom.nodes.size() == 4u);
    canvas.set_split_pos(0.50f);
    canvas.trigger_scan_sweep();
    canvas.trigger_border_flash();

    fx.trigger(SakugaBurstKind::CommitImpact, {640.0f, 355.0f}, {1280.0f, 720.0f}, palette, "ドン!");
    for (int i = 0; i < 8; ++i) {
        fx.tick(1.0f / 60.0f, ctx);
    }
    CHECK(fx.is_active());

    constexpr uint32_t kW = 1280u;
    constexpr uint32_t kH = 720u;
    auto build_stage_frame = [&](float dt) {
        etch::begin_frame(ctx, {
            .viewport_w = kW,
            .viewport_h = kH,
            .dt_seconds = dt,
            .pointer_pos = {680.0f, 290.0f},
        });
        etch::begin_box({
            .axis = etch::Axis::Col,
            .width = etch::Sizing::fixed(static_cast<float>(kW)),
            .height = etch::Sizing::fixed(static_cast<float>(kH)),
            .background = palette.canvas,
        });

        etch::begin_box({
            .axis = etch::Axis::Row,
            .width = etch::Sizing::grow(),
            .height = etch::Sizing::fixed(44.0f),
            .padding = etch::Padding::xy(14.0f, 0.0f),
            .gap = 8.0f,
            .align_y = etch::AlignY::Center,
            .background = palette.surface,
            .border_color = palette.border,
            .border_sides = {0.0f, 0.0f, 0.0f, 1.0f},
        });
        const uint32_t tab_hero = etch::id("test_stage_mode_hero");
        comic_pill_tab(etch::id("t_final"), tab_hero, etch::str_lit("Final"), icons.manga_page, false, palette, fonts);
        comic_pill_tab(etch::id("t_raw"), tab_hero, etch::str_lit("Raw"), icons.eye, false, palette, fonts);
        comic_pill_tab(etch::id("t_split"), tab_hero, etch::str_lit("Sakuga Split"), icons.slash_split, true, palette, fonts, 4);
        comic_pill_tab(etch::id("t_diff"), tab_hero, etch::str_lit("Optical Diff"), icons.shield_exact, false, palette, fonts);
        etch::box({.width = etch::Sizing::grow(), .height = etch::Sizing::fixed(1.0f)});
        comic_badge(etch::str_lit("L_inf == 0"), palette.subtle_tint, palette.emerald, palette.emerald, fonts, icons.shield_exact);
        comic_button(etch::id("b_rerender"), etch::str_lit("Rerender Z1"), icons.spark_vfx,
                     ComicBtnStyle::Primary, palette, fonts, &fx, {static_cast<float>(kW), static_cast<float>(kH)},
                     false, 30.0f, etch::str_lit("Ctrl+R"));
        comic_button(etch::id("b_export"), etch::str_lit("Export PSD"), icons.download,
                     ComicBtnStyle::Secondary, palette, fonts, &fx, {static_cast<float>(kW), static_cast<float>(kH)});
        etch::end_box();

        const MangaCanvasInteraction inter = canvas.render({
            .ctx = ctx,
            .viewport_hint = {0.0f, 44.0f, static_cast<float>(kW), static_cast<float>(kH - 44u)},
            .dom = &demo_dom,
            .selected_node_idx = 0,
            .view_mode = StageViewMode::Split,
            .slash_diagonal = true,
            .tool = CanvasTool::Select,
            .show_boxes = true,
            .show_flow_dag = true,
            .loupe_enabled = false,
            .job_busy = false,
            .palette = palette,
            .fonts = fonts,
            .icons = icons,
            .fx = &fx,
            .dt = dt,
        });
        CHECK(inter.current_zoom > 0.2f && inter.current_zoom < 3.0f);

        fx.render_overlay(ctx, {0.0f, 0.0f, static_cast<float>(kW), static_cast<float>(kH)}, palette, &fonts);

        etch::end_box();
        etch::end_frame(ctx);
    };

    build_stage_frame(0.016f);
    build_stage_frame(0.016f);

    const std::string canvas_png = build_artifact_path("canvas-stage-check.png");
    PixelCapture cap;
    CHECK(etch::render_headless_pixels(ctx, {
        .frame_width = kW,
        .frame_height = kH,
        .clear_color = palette.canvas,
        .receive = capture_callback,
        .user_data = &cap,
    }));
    CHECK(etch::render_headless_png(ctx, kW, kH, canvas_png.c_str(), palette.canvas));

    std::error_code ec;
    CHECK(std::filesystem::exists(canvas_png, ec));
    CHECK(std::filesystem::file_size(canvas_png, ec) > 8000u);

    uint64_t dark_ink_px = 0u;
    uint64_t vivid_accent_px = 0u;
    uint64_t bright_paper_px = 0u;
    for (size_t i = 0u; i < cap.rgba.size(); i += 4u) {
        const uint8_t r = cap.rgba[i + 0];
        const uint8_t g = cap.rgba[i + 1];
        const uint8_t b = cap.rgba[i + 2];
        if (r < 65 && g < 65 && b < 110) ++dark_ink_px;
        if (r > 190 && b > 120 && r > static_cast<int>(g) + 45) ++vivid_accent_px;
        if (r > 235 && g > 235 && b > 240) ++bright_paper_px;
    }
    CHECK(dark_ink_px > 4000u);
    CHECK(vivid_accent_px > 500u);
    CHECK(bright_paper_px > 20000u);

    canvas.shutdown(ctx);
    fx.shutdown(ctx);
    etch::destroy_context(ctx);
    etch::set_current_context(nullptr);
}

void test_studio_inlay_panels() {
    using namespace prismt;

    etch::Context* ctx = etch::create_context({.headless = true, .respect_reduced_motion = false});
    CHECK(ctx != nullptr);
    if (!ctx) return;

    const MangaPalette palette = sakuga_paper_palette();
    etch::set_theme(to_etch_theme(palette), ctx);
    const StudioFonts fonts = init_studio_fonts(ctx);

    StudioInlayPanels panels;
    panels.init(ctx);
    panels.set_locale(UiLang::Zh);
    CHECK(panels.narrative_doc() != nullptr);
    CHECK(panels.quality_surface() != nullptr);
    CHECK(panels.thumb_loader() != nullptr);
    CHECK(panels.quality_error().empty());
    CHECK(!panels.quality_stats().has_error);

    Work work;
    work.id = 1;
    work.title = "プリズム戦線 · Prism Frontline";
    work.source_lang = "ja";
    work.target_lang = "zh-CN";
    work.format_profile = "manga_rtl";
    work.page_count = 12;

    const PageDomModel demo_dom = MangaCanvas::make_demo_dom();

    WorkPersonas personas;
    personas.characters = {
        {.id = 1, .work_id = 1, .cluster_key = "spk_0", .name_raw = "アキラ", .name_target = "明", .first_person = "俺"},
        {.id = 2, .work_id = 1, .cluster_key = "spk_1", .name_raw = "ユナ", .name_target = "由奈", .first_person = "私"},
    };
    personas.relations = {
        {.work_id = 1, .from_char_id = 2, .to_char_id = 1, .honorific_target = "前辈", .register_note = "搭档"},
    };

    panels.sync_narrative_doc(&work, &demo_dom, &personas);
    CHECK(panels.narrative_block_count() >= 6u);
    const uint32_t doc_rev_1 = panels.narrative_revision();
    panels.sync_narrative_doc(&work, &demo_dom, &personas);
    CHECK(panels.narrative_revision() == doc_rev_1);

    auto unfinished = demo_dom;
    unfinished.nodes[0].source_text = "Only *source*";
    unfinished.nodes[0].target_text.clear();
    std::reverse(unfinished.nodes.begin(), unfinished.nodes.end());
    panels.sync_narrative_doc(&work, &unfinished, &personas, UiLang::En);
    const auto document = inlay_doc_source(panels.narrative_doc());
    const std::string_view markdown(document.chars, document.length);
    CHECK(markdown.find("Source　Only \\*source\\*") != markdown.npos);
    CHECK(markdown.find("Target　—") != markdown.npos);
    CHECK(markdown.find("**#1") < markdown.find("**#4"));
    panels.sync_narrative_doc(&work, &demo_dom, &personas);
    panels.sync_quality_state(&demo_dom, palette);
    CHECK(panels.quality_error().empty());
    CHECK(!panels.quality_stats().has_error);

    constexpr uint32_t kW = 640u;
    constexpr uint32_t kH = 720u;
    auto render_inlay_frame = [&](etch::Vec2 pointer = {NAN,NAN}, bool down = false) {
        etch::begin_frame(ctx, {.viewport_w = kW, .viewport_h = kH, .dt_seconds = 0.016f, .pointer_pos = pointer, .pointer_down = down});
        etch::begin_box({
            .axis = etch::Axis::Row,
            .width = etch::Sizing::fixed(static_cast<float>(kW)),
            .height = etch::Sizing::fixed(static_cast<float>(kH)),
            .background = palette.canvas,
        });

        etch::begin_box({
            .axis = etch::Axis::Col,
            .width = etch::Sizing::fixed(315.0f),
            .height = etch::Sizing::grow(),
            .background = palette.canvas,
            .border_color = palette.border,
            .border_sides = {0.0f, 1.0f, 0.0f, 0.0f},
        });
        zed_section_header(etch::str_lit("PAGE QUALITY"), {}, palette, fonts, palette.impact);
        panels.render_quality_surface(ctx, palette, fonts, 314.0f, static_cast<float>(kH - 28u));
        etch::end_box();

        etch::begin_box({
            .axis = etch::Axis::Col,
            .width = etch::Sizing::grow(),
            .height = etch::Sizing::grow(),
            .background = palette.surface,
        });
        zed_section_header(etch::str_lit("NARRATIVE DOSSIER"), etch::str_lit("LEXICON"), palette, fonts, palette.primary);
        panels.render_narrative_doc(palette, 325.0f, static_cast<float>(kH - 28u));
        etch::end_box();

        etch::end_box();
        etch::end_frame(ctx);
    };

    render_inlay_frame();
    const InlaySurfaceStats stats_f1 = panels.quality_stats();
    CHECK(!stats_f1.has_error);
    CHECK(panels.quality_error().empty());
    CHECK(stats_f1.node_count > 10u);

    // Unchanged domain state must execute zero extra JS ticks
    panels.sync_quality_state(&demo_dom, palette);
    render_inlay_frame();
    const InlaySurfaceStats stats_f2 = panels.quality_stats();
    CHECK(!stats_f2.has_error);
    CHECK(stats_f2.js_ticks == stats_f1.js_ticks);

    // Inspect the actual surface tree after each input, including legacy records and an empty page.
    auto quality_text = [&] {
        uint32_t count = 0;
        const auto* nodes = inlay_surface_nodes(panels.quality_surface(), &count);
        std::string text;
        for (uint32_t i = 0; i < count; ++i) if (nodes[i].text.chars) {
            text.append(nodes[i].text.chars, nodes[i].text.length);
            text += '\n';
        }
        return text;
    };
    CHECK(quality_text().find("逐像素一致") != std::string::npos);
    panels.sync_quality_state(nullptr, palette);
    render_inlay_frame();
    CHECK(quality_text().find("选择书架中的页面") != std::string::npos);
    CHECK(quality_text().find("100%") == std::string::npos);
    for (auto input : {"{}", R"({"unmasked_linf":0,"bit_exact_unmasked_ratio":1})",
                       R"({"protected_pixels":0,"unmasked_linf":0,"bit_exact_unmasked_ratio":1})",
                       R"({"protected_pixels":4,"unmasked_linf":0.2,"bit_exact_unmasked_ratio":1})"}) {
        PageDomModel legacy;
        legacy.summary.id = 19;
        legacy.metrics = parse_page_metrics(parse_json(input).value);
        panels.sync_quality_state(&legacy, palette);
        render_inlay_frame();
        CHECK(!legacy.metrics.artwork);
        CHECK(quality_text().find("未验证") != std::string::npos);
        CHECK(quality_text().find("本页没有文字节点") != std::string::npos);
    }
    auto changed = demo_dom;
    changed.metrics.artwork = ArtworkMeasurement{1, 2000000, 0.9999995};
    panels.sync_quality_state(&changed, palette, UiLang::En);
    render_inlay_frame();
    CHECK(quality_text().find("Discrepancy") != std::string::npos);
    CHECK(quality_text().find("<100%") != std::string::npos);
    auto many = demo_dom;
    many.nodes.resize(12);
    for (size_t i = 0; i < many.nodes.size(); ++i) {
        many.nodes[i].reading_order = static_cast<int>(i+1);
        many.nodes[i].uncertainty.needs_review = true;
    }
    panels.sync_quality_state(&many, palette, UiLang::En);
    render_inlay_frame();
    render_inlay_frame();
    CHECK(quality_text().find("1–8 / 12") != std::string::npos);
    uint32_t next_group = 0;
    CHECK(etch::automation_find_nodes(ctx, {.role = etch::A11yRole::Button, .label_contains = etch::str_lit("Next")}, &next_group, 1) == 1);
    if (next_group) {
        const auto b = etch::element_bounds(next_group);
        const etch::Vec2 pos{b.x+b.w/2, b.y+b.h/2};
        render_inlay_frame(pos); render_inlay_frame(pos,true); render_inlay_frame(pos);
        panels.sync_quality_state(&many, palette, UiLang::En);
        render_inlay_frame();
        CHECK(quality_text().find("9–12 / 12") != std::string::npos);
        CHECK(quality_text().find("Edit node #12") != std::string::npos);
    }
    panels.sync_quality_state(&demo_dom, palette);
    render_inlay_frame();

    const std::string inlay_png = build_artifact_path("inlay-panels-check.png");
    PixelCapture cap;
    CHECK(etch::render_headless_pixels(ctx, {
        .frame_width = kW,
        .frame_height = kH,
        .clear_color = palette.canvas,
        .receive = capture_callback,
        .user_data = &cap,
    }));
    CHECK(etch::render_headless_png(ctx, kW, kH, inlay_png.c_str(), palette.canvas));

    std::error_code ec;
    CHECK(std::filesystem::exists(inlay_png, ec));
    CHECK(std::filesystem::file_size(inlay_png, ec) > 8000u);

    uint64_t dark_text_px = 0u;
    uint64_t colored_accent_px = 0u;
    for (size_t i = 0u; i < cap.rgba.size(); i += 4u) {
        const uint8_t r = cap.rgba[i + 0];
        const uint8_t g = cap.rgba[i + 1];
        const uint8_t b = cap.rgba[i + 2];
        if (r < 90 && g < 90 && b < 130) ++dark_text_px;
        if (std::abs(static_cast<int>(r) - static_cast<int>(g)) > 40 ||
            std::abs(static_cast<int>(b) - static_cast<int>(g)) > 40) {
            ++colored_accent_px;
        }
    }
    CHECK(dark_text_px > 2000u);
    CHECK(colored_accent_px > 2500u);

    {
        std::ifstream ifs(inlay_png, std::ios::binary);
        std::vector<uint8_t> png_bytes((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
        CHECK(!png_bytes.empty());
        CHECK(panels.request_thumb_memory("page:101", png_bytes, true));
        bool resolved = false;
        InlayImageResult img_res = {};
        for (int tries = 0; tries < 50 && !resolved; ++tries) {
            panels.poll_thumbs(4u);
            if (panels.resolve_thumb("page:101", &img_res)) {
                resolved = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        CHECK(resolved);
        CHECK(img_res.texture != nullptr && img_res.width_px == static_cast<float>(kW));
        CHECK(panels.thumb_status("page:101") == INLAY_IMAGE_STATUS_READY);
    }

    panels.shutdown();
    etch::destroy_context(ctx);
    etch::set_current_context(nullptr);
}

void test_reading_progress() {
    using namespace prismt;
    const auto dir = build_artifact_path("reading-progress-test");
    std::filesystem::create_directories(dir);
    ReaderState reader;
    reader.pages.resize(20);
    {
        ReadingProgress progress(dir);
        progress.resume(reader, "library/test");
        reader.mode = ReaderMode::Strip;
        reader.offset = .375f;
        reader.zoom = 1.5f;
        reader.fit_width = reader.raw = true;
        for (int i = 0; i < reader.count(); ++i) {
            reader.index = i;
            progress.save(reader);
        }
        CHECK(progress.bookmark("library/test", 20) == 20);
        CHECK(progress.flush());
        reader.index = 6;
        progress.save(reader);
    }
    ReadingProgress reopened(dir);
    ReaderState next;
    next.pages.resize(20);
    reopened.resume(next, "library/test");
    CHECK(next.index == 6 && next.mode == ReaderMode::Strip && next.offset == .375f);
    CHECK(next.zoom == 1.5f && next.fit_width && next.raw);
    CHECK(reopened.bookmark("library/test", 6) == 0);
    std::ofstream(next.progress_path) << "4 1 1 0 0.1 1.0 0\n";
    CHECK(reopened.bookmark("library/test", 20) == 5);
    std::ofstream(next.progress_path) << "4 1 1 0 0.1 1.0";
    CHECK(reopened.bookmark("library/test", 20) == 0);
    std::filesystem::remove_all(dir);
}

void test_studio_app_end_to_end() {
    using namespace prismt;

    etch::Context* ctx = etch::create_context({
        .max_prims_per_frame = 4096u,
        .headless = true,
        .respect_reduced_motion = false,
    });
    CHECK(ctx != nullptr);
    if (!ctx) return;

    LaunchOptions opts;
    opts.demo_mode = true;
    opts.dark_mode = false;
    opts.initial_view = StageViewMode::Split;
    opts.initial_right_tab = RightDockTab::Bubble;
    opts.width = 1440u;
    opts.height = 900u;

    StudioApp app;
    app.init(ctx, nullptr, opts);

    CHECK(app.state().demo_mode);
    CHECK(app.state().ui_lang == UiLang::Zh);
    CHECK(app.state().works.size() == 3u);
    CHECK(app.state().pages.size() == 4u);
    CHECK(app.state().active_dom.has_value());
    CHECK(app.state().active_dom->nodes.size() == 4u);
    CHECK(app.state().active_dom->nodes[0].track == TextTrack::Primary);
    CHECK(app.state().active_dom->nodes[2].track == TextTrack::Aside);
    CHECK(app.state().active_dom->metrics.artwork && app.state().active_dom->metrics.artwork->exact());
    CHECK(app.inlay_panels().quality_error().empty());

    // Verify framework debug commands are absent from command catalog and 0.1.0 commands exist
    {
        bool has_debug_hud = false;
        bool has_about = false;
        bool has_update = false;
        bool has_undo = false;
        bool has_redo = false;
        bool has_clean_view = false;
        bool has_batch_export = false;
        for (const auto& cmd : StudioApp::command_catalog()) {
            const std::string_view name(cmd.name);
            if (name == "debug.inspector") has_debug_hud = true;
            if (name == "about.open") has_about = true;
            if (name == "update.check") has_update = true;
            if (name == "edit.undo") has_undo = true;
            if (name == "edit.redo") has_redo = true;
            if (name == "stage.view_clean") has_clean_view = true;
            if (name == "export.batch_png") has_batch_export = true;
        }
        CHECK(!has_debug_hud);
        CHECK(has_about);
        CHECK(has_update);
        CHECK(has_undo);
        CHECK(has_redo);
        CHECK(has_clean_view);
        CHECK(has_batch_export);
    }

    constexpr uint32_t kW = 1440u;
    constexpr uint32_t kH = 900u;
    const etch::Vec2 vp{static_cast<float>(kW), static_cast<float>(kH)};
    const float dt = 1.0f / 60.0f;

    auto step_frame = [&](uint16_t mods = etch::Mod_None, uint32_t key = 0u) {
        etch::begin_frame(ctx, {
            .viewport_w = kW,
            .viewport_h = kH,
            .dt_seconds = dt,
            .key_mods = mods,
            .key_pressed_code = key,
        });
        app.tick_and_render(dt, vp);
        etch::end_frame(ctx);
    };

    for (int i = 0; i < 6; ++i) step_frame();

    CHECK(etch::automation_assert_node(ctx, {.role = etch::A11yRole::Window,  .label_contains = etch::str_lit("Prism-T Studio")}));
    CHECK(etch::automation_assert_node(ctx, {.role = etch::A11yRole::Toolbar, .label_contains = etch::str_lit("Studio Title Bar")}));
    CHECK(etch::automation_assert_node(ctx, {.role = etch::A11yRole::Toolbar, .label_contains = etch::str_lit("Manga Stage Toolbar")}));
    CHECK(etch::automation_assert_node(ctx, {.role = etch::A11yRole::Region,  .label_contains = etch::str_lit("Works and Pages Catalog Dock")}));
    CHECK(etch::automation_assert_node(ctx, {.role = etch::A11yRole::Region,  .label_contains = etch::str_lit("Right Inspector Dock")}));
    CHECK(etch::automation_assert_node(ctx, {.role = etch::A11yRole::Status,  .label_contains = etch::str_lit("Studio Status Bar")}));

    step_frame(etch::Mod_None, SDLK_1);
    CHECK(app.state().view_mode == StageViewMode::Final);
    step_frame(etch::Mod_None, SDLK_2);
    CHECK(app.state().view_mode == StageViewMode::Raw);
    step_frame(etch::Mod_None, SDLK_3);
    CHECK(app.state().view_mode == StageViewMode::CleanZ0);
    step_frame(etch::Mod_None, SDLK_5);
    CHECK(app.state().view_mode == StageViewMode::OpticalDiff);
    step_frame(etch::Mod_None, SDLK_4);
    CHECK(app.state().view_mode == StageViewMode::Split);

    // About modal & Quality tab rendering verification
    app.open_modal(ActiveModal::About);
    for (int i = 0; i < 4; ++i) step_frame();
    CHECK(etch::automation_assert_node(ctx, {.role = etch::A11yRole::Dialog, .label_contains = etch::str_lit("About Prism-T")}));
    step_frame(etch::Mod_None, SDLK_ESCAPE);
    CHECK(app.state().active_modal == ActiveModal::None);

    app.open_modal(ActiveModal::Settings);
    for (int i = 0; i < 4; ++i) step_frame();
    CHECK(etch::automation_assert_node(ctx, {.role = etch::A11yRole::Dialog, .label_contains = etch::str_lit("Studio and LLM Settings")}));
    step_frame(etch::Mod_None, SDLK_ESCAPE);
    CHECK(app.state().active_modal == ActiveModal::None);

    app.state().right_tab = RightDockTab::Quality;
    for (int i = 0; i < 4; ++i) step_frame();
    CHECK(app.inlay_panels().quality_error().empty());
    uint32_t review_button = 0;
    CHECK(etch::automation_find_nodes(ctx, {.role = etch::A11yRole::Button, .label_contains = etch::str_lit("编辑节点 #")},
                                      &review_button, 1) == 1);
    const auto pointer_frame = [&](etch::Vec2 where, bool down) {
        etch::begin_frame(ctx, {.viewport_w = kW, .viewport_h = kH, .dt_seconds = dt,
                                .pointer_pos = where, .pointer_down = down});
        app.tick_and_render(dt, vp);
        etch::end_frame(ctx);
    };
    const auto click_id = [&](uint32_t id) {
        step_frame();
        const auto b = etch::element_bounds(id);
        CHECK(b.w > 1 && b.h > 1);
        const etch::Vec2 center{b.x + b.w * 0.5f, b.y + b.h * 0.5f};
        pointer_frame(center, false);
        pointer_frame(center, true);
        pointer_frame(center, false);
        step_frame();
    };
    if (review_button) click_id(review_button);
    CHECK(app.state().right_tab == RightDockTab::Bubble);
    CHECK(app.state().selected_node_idx >= 0 &&
          app.state().active_dom->nodes[app.state().selected_node_idx].uncertainty.needs_review);

    // Inspect a failed historical job while a different job is active.
    auto& st = app.state();
    const auto job_fixture = parse_json(R"({"id":"job_old","status":"failed","work_id":1,
        "work_title":"Old chapter","error_code":"batch_failed","error":"Partially imported",
        "units":[{"index":16,"filename":"seventeen.png","stage":"failed","error_code":"source_not_found","error":"missing page 17"}],
        "logs":[{"at":"11:00","level":"err","filename":"seventeen.png","message":"download returned 404"}]})");
    auto historical = parse_job_snapshot(job_fixture.value);
    CHECK(historical.error_code == "batch_failed" && historical.units.back().error_code == "source_not_found");
    for (int i = 0; i < 16; ++i) historical.units.insert(historical.units.end()-1,
        JobUnitState{.index=i,.filename="ok.png",.page_id=101,.stage="page_done"});
    st.jobs.push_back(std::move(historical));
    st.jobs_drawer_open = true;
    st.jobs_drawer_height = 310;
    click_id(etch::id("job_old", etch::id("prismt_job_history")));
    CHECK(st.inspected_job_id == "job_old" && st.job_detail_tab == JobDetailTab::Failures);
    CHECK(etch::automation_assert_node(ctx, {.label_contains = etch::str_lit("[source_not_found] missing page 17")}));
    CHECK(etch::element_bounds(etch::id("prismt_job_cancel")).w == 0);
    std::reverse(st.jobs.begin(), st.jobs.end());
    click_id(etch::id("prismt_job_logs"));
    CHECK(etch::automation_assert_node(ctx, {.label_contains = etch::str_lit("download returned 404")}));
    click_id(etch::id("prismt_job_pages"));
    click_id(etch::id("prismt_job_next"));
    CHECK(etch::automation_assert_node(ctx, {.label_contains = etch::str_lit("seventeen.png")}));
    click_id(etch::id("prismt_job_prev"));
    const uint32_t body_id = etch::id_index(etch::id("job_old", etch::id("prismt_job_body")), static_cast<uint32_t>(JobDetailTab::Pages));
    click_id(etch::id_index(body_id, 0));
    CHECK(st.left_tab == LeftDockTab::Pages && st.selected_page_id == 101);
    st.jobs_drawer_open = false;
    app.state().right_tab = RightDockTab::Bubble;

    step_frame(etch::Mod_Primary, SDLK_K);
    CHECK(app.state().active_modal == ActiveModal::CommandPalette);
    step_frame();
    CHECK(etch::automation_assert_node(ctx, {.role = etch::A11yRole::Dialog, .label_contains = etch::str_lit("Command Palette")}));

    {
        auto has_cmd = [](const std::vector<StudioApp::PaletteEntry>& list, uint32_t cid) {
            for (const auto& e : list) {
                if (e.kind == PaletteEntryKind::Command && e.cmd_id == cid) return true;
            }
            return false;
        };
        const auto zh_set = app.query_palette("设置");
        const auto en_set = app.query_palette("settings");
        CHECK(!zh_set.empty() && has_cmd(zh_set, etch::id("prismt.cmd.settings")));
        CHECK(!en_set.empty() && has_cmd(en_set, etch::id("prismt.cmd.settings")));
        CHECK(zh_set[0].title == zh_set[0].title_zh);

        const auto zh_exp = app.query_palette("导");
        const auto en_psd = app.query_palette("psd");
        CHECK(has_cmd(zh_exp, etch::id("prismt.cmd.export_psd")));
        CHECK(has_cmd(en_psd, etch::id("prismt.cmd.export_psd")));

        const auto zh_lang = app.query_palette("语言");
        const auto en_lang = app.query_palette("lang");
        CHECK(has_cmd(zh_lang, etch::id("prismt.cmd.toggle_lang")));
        CHECK(has_cmd(en_lang, etch::id("prismt.cmd.toggle_lang")));
    }

    step_frame(etch::Mod_None, SDLK_ESCAPE);
    CHECK(app.state().active_modal == ActiveModal::None);

    const uint32_t rev_zh = app.inlay_panels().narrative_revision();
    step_frame(static_cast<uint16_t>(etch::Mod_Primary | etch::Mod_Shift), SDLK_G);
    CHECK(app.state().ui_lang == UiLang::En);
    step_frame();
    CHECK(app.inlay_panels().narrative_revision() != rev_zh);
    CHECK(app.inlay_panels().quality_error().empty());
    {
        const auto en_set = app.query_palette("设置");
        CHECK(!en_set.empty());
        CHECK(en_set[0].title == en_set[0].title_en);
    }
    step_frame(static_cast<uint16_t>(etch::Mod_Primary | etch::Mod_Shift), SDLK_G);
    CHECK(app.state().ui_lang == UiLang::Zh);
    step_frame();
    CHECK(app.inlay_panels().quality_error().empty());

    const uint32_t light_canvas_rgba = app.palette().canvas.pack_rgba8();
    step_frame(static_cast<uint16_t>(etch::Mod_Primary | etch::Mod_Shift), SDLK_L);
    CHECK(app.state().dark_mode);
    for (int i = 0; i < 30; ++i) step_frame();
    CHECK(app.palette().canvas.pack_rgba8() != light_canvas_rgba);

    step_frame(static_cast<uint16_t>(etch::Mod_Primary | etch::Mod_Shift), SDLK_L);
    CHECK(!app.state().dark_mode);
    for (int i = 0; i < 30; ++i) step_frame();

    PixelCapture cap;
    CHECK(etch::render_headless_pixels(ctx, {
        .frame_width = kW,
        .frame_height = kH,
        .clear_color = app.palette().canvas,
        .receive = capture_callback,
        .user_data = &cap,
    }));
    CHECK(cap.width == kW && cap.height == kH);
    uint64_t dark_ink_px = 0u;
    uint64_t bright_paper_px = 0u;
    for (size_t i = 0u; i < cap.rgba.size(); i += 4u) {
        if (cap.rgba[i] < 70 && cap.rgba[i + 1] < 70 && cap.rgba[i + 2] < 120) ++dark_ink_px;
        if (cap.rgba[i] > 235 && cap.rgba[i + 1] > 235 && cap.rgba[i + 2] > 240) ++bright_paper_px;
    }
    CHECK(dark_ink_px > 6000u);
    CHECK(bright_paper_px > 50000u);

    app.state().left_dock_open = app.state().right_dock_open = true;
    app.state().jobs_drawer_open = false;
    app.state().view_mode = StageViewMode::Split;
    for (const auto lang : {UiLang::Zh, UiLang::En}) {
        app.set_language(lang, false);
        for (uint32_t width : {1024u, 1366u, 1440u, 1920u}) {
            for (int i = 0; i < 4; ++i) {
                etch::begin_frame(ctx, {.viewport_w = width, .viewport_h = 640, .dt_seconds = dt});
                app.tick_and_render(dt, {float(width), 640.f});
                etch::end_frame(ctx);
            }
            const auto bar = etch::element_bounds(etch::id("prismt_stage_toolbar"));
            float right = bar.x;
            for (auto name : {"prismt_vm_final", "prismt_vm_raw", "prismt_vm_clean", "prismt_vm_split", "prismt_vm_diff"}) {
                const auto tab = etch::element_bounds(etch::id(name));
                CHECK(tab.w >= 28 && tab.x >= right && tab.x + tab.w <= bar.x + bar.w);
                right = tab.x + tab.w;
            }
            const auto button = etch::element_bounds(etch::id("prismt_export_menu"));
            CHECK(button.w >= 22 && button.x + button.w <= bar.x + bar.w);
        }
    }
    for (int i = 0; i < 4; ++i) step_frame();
    click_id(etch::id("prismt_export_menu"));
    for (auto name : {"prismt_act_png", "prismt_act_psd", "prismt_act_cbz", "prismt_act_batch"})
        CHECK(etch::element_bounds(etch::id(name)).w > 100);
    step_frame(etch::Mod_None, SDLK_ESCAPE);

    app.shutdown();
    etch::destroy_context(ctx);
    etch::set_current_context(nullptr);
}

double srgb_u8_to_linear(uint8_t c8) noexcept {
    const double c = static_cast<double>(c8) / 255.0;
    return (c <= 0.04045) ? (c / 12.92) : std::pow((c + 0.055) / 1.055, 2.4);
}

double wcag_contrast_ratio(etch::Color a, etch::Color b) noexcept {
    auto lum = [](etch::Color col) noexcept -> double {
        return 0.2126 * srgb_u8_to_linear(col.r) +
               0.7152 * srgb_u8_to_linear(col.g) +
               0.0722 * srgb_u8_to_linear(col.b);
    };
    const double la = lum(a);
    const double lb = lum(b);
    const double hi = (la > lb) ? la : lb;
    const double lo = (la > lb) ? lb : la;
    return (hi + 0.05) / (lo + 0.05);
}

void test_tooltip_wcag_contrast_and_render() {
    using namespace prismt;

    const etch::Theme et_light = to_etch_theme(sakuga_paper_palette());
    const etch::Theme et_dark = to_etch_theme(midnight_ink_palette());

    const double light_ratio = wcag_contrast_ratio(et_light.bg_tooltip, et_light.text_primary);
    const double dark_ratio = wcag_contrast_ratio(et_dark.bg_tooltip, et_dark.text_primary);
    std::printf("[tooltip-contrast] light=%.2f dark=%.2f\n", light_ratio, dark_ratio);
    CHECK(light_ratio >= 4.5);
    CHECK(dark_ratio >= 4.5);

    etch::Context* ctx = etch::create_context({.headless = true, .respect_reduced_motion = false});
    CHECK(ctx != nullptr);
    if (!ctx) return;

    const MangaPalette light = sakuga_paper_palette();
    etch::set_theme(et_light, ctx);
    const StudioFonts fonts = init_studio_fonts(ctx);
    const StudioIcons icons = init_studio_icons(ctx);

    constexpr uint32_t kW = 480u;
    constexpr uint32_t kH = 220u;
    const uint32_t kBtnId = etch::id("test_tooltip_hover_btn");

    for (int f = 0; f < 6; ++f) {
        etch::begin_frame(ctx, {
            .viewport_w = kW,
            .viewport_h = kH,
            .dt_seconds = 0.20f,
            .pointer_pos = {240.0f, 44.0f},
        });
        etch::begin_box({
            .axis = etch::Axis::Col,
            .width = etch::Sizing::fixed(static_cast<float>(kW)),
            .height = etch::Sizing::fixed(static_cast<float>(kH)),
            .padding = {.top = 24.0f},
            .align_x = etch::AlignX::Center,
            .background = light.canvas,
        });
        etch::begin_box({
            .id = kBtnId,
            .axis = etch::Axis::Row,
            .width = etch::Sizing::fixed(160.0f),
            .height = etch::Sizing::fixed(36.0f),
            .gap = 6.0f,
            .align_x = etch::AlignX::Center,
            .align_y = etch::AlignY::Center,
            .background = light.surface,
            .border_color = light.border_strong,
            .border_width = 1.5f,
            .radius = etch::Corners::all(8.0f),
        });
        if (icons.settings != etch::kInvalidIcon) {
            etch::icon({.icon_id = icons.settings, .size_px = 14.0f, .color = light.ink});
        }
        etch::text(etch::str_lit("Settings"), {.color = light.ink, .font_size_px = 12.5f, .font_id = fonts.bold});
        etch::end_box();
        etch::set_tooltip(kBtnId, etch::str_lit("工作室与模型设置 (Ctrl+,)"));
        etch::end_box();
        etch::end_frame(ctx);
    }

    etch::A11yNode tip_node = {};
    CHECK(etch::automation_assert_node(ctx, {
        .role = etch::A11yRole::Tooltip,
        .label_contains = etch::str_lit("Ctrl+,"),
    }, &tip_node));

    const etch::Rect tip_bounds = tip_node.bounds;
    CHECK(tip_bounds.w > 40.0f && tip_bounds.h > 14.0f);
    PixelCapture cap;
    CHECK(etch::render_headless_pixels(ctx, {
        .frame_width = kW,
        .frame_height = kH,
        .clear_color = light.canvas,
        .receive = capture_callback,
        .user_data = &cap,
    }));
    const std::string tip_png = build_artifact_path("tooltip-light-check.png");
    CHECK(etch::render_headless_png(ctx, kW, kH, tip_png.c_str(), light.canvas));

    // Sample strictly inside the tooltip interior (inset by 3px from borders)
    const uint32_t x0 = static_cast<uint32_t>(std::clamp(tip_bounds.x + 3.0f, 0.0f, static_cast<float>(kW - 1u)));
    const uint32_t y0 = static_cast<uint32_t>(std::clamp(tip_bounds.y + 3.0f, 0.0f, static_cast<float>(kH - 1u)));
    const uint32_t x1 = static_cast<uint32_t>(std::clamp(tip_bounds.x + tip_bounds.w - 3.0f, 0.0f, static_cast<float>(kW)));
    const uint32_t y1 = static_cast<uint32_t>(std::clamp(tip_bounds.y + tip_bounds.h - 3.0f, 0.0f, static_cast<float>(kH)));

    uint64_t bright_bg_px = 0u;
    uint64_t dark_text_px = 0u;
    for (uint32_t y = y0; y < y1; ++y) {
        for (uint32_t x = x0; x < x1; ++x) {
            uint8_t r = 0, g = 0, b = 0, a = 0;
            cap.at(x, y, r, g, b, a);
            if (r > 245 && g > 245 && b > 245) ++bright_bg_px;
            if (r < 85 && g < 85 && b < 130) ++dark_text_px;
        }
    }
    std::printf("[tooltip-render] rect=(%.0f,%.0f,%.0f,%.0f) bright_bg=%llu dark_text=%llu\n",
                tip_bounds.x, tip_bounds.y, tip_bounds.w, tip_bounds.h,
                static_cast<unsigned long long>(bright_bg_px),
                static_cast<unsigned long long>(dark_text_px));
    CHECK(bright_bg_px > 400u);
    CHECK(dark_text_px > 40u);

    etch::destroy_context(ctx);
    etch::set_current_context(nullptr);
}

#ifdef _WIN32
void test_winhttp_sse_small_frame_delivery() {
    using namespace prismt;

    WSADATA wsa = {};
    CHECK(WSAStartup(MAKEWORD(2, 2), &wsa) == 0);

    SOCKET listen_sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    CHECK(listen_sock != INVALID_SOCKET);
    if (listen_sock == INVALID_SOCKET) {
        WSACleanup();
        return;
    }

    sockaddr_in addr = {};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    CHECK(bind(listen_sock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
    CHECK(listen(listen_sock, 4) == 0);

    sockaddr_in bound = {};
    int bound_len = sizeof(bound);
    CHECK(getsockname(listen_sock, reinterpret_cast<sockaddr*>(&bound), &bound_len) == 0);
    const uint16_t port = ntohs(bound.sin_port);

    std::atomic<bool> server_release{false};
    std::thread server_thread([listen_sock, &server_release]() {
        SOCKET client = accept(listen_sock, nullptr, nullptr);
        if (client != INVALID_SOCKET) {
            std::string req_buf;
            char tmp[1024];
            while (req_buf.find("\r\n\r\n") == std::string::npos) {
                const int n = recv(client, tmp, sizeof(tmp), 0);
                if (n <= 0) break;
                req_buf.append(tmp, static_cast<size_t>(n));
            }

            const std::string headers =
                "HTTP/1.1 200 OK\r\n"
                "Content-Type: text/event-stream\r\n"
                "Cache-Control: no-cache, no-transform\r\n"
                "Transfer-Encoding: chunked\r\n"
                "Connection: keep-alive\r\n\r\n";
            send(client, headers.data(), static_cast<int>(headers.size()), 0);

            const std::string sse_payload =
                "event: jobs\n"
                "data: {\"version\":7,\"jobs\":[{\"id\":\"job_sse_1\",\"status\":\"running\",\"work_title\":\"Test\",\"completed_units\":1,\"total_units\":2}],\"active\":{\"id\":\"job_sse_1\",\"status\":\"running\"}}\n\n";
            char chunk_hdr[32] = {};
            std::snprintf(chunk_hdr, sizeof(chunk_hdr), "%zx\r\n", sse_payload.size());
            const std::string chunk = std::string(chunk_hdr) + sse_payload + "\r\n";
            send(client, chunk.data(), static_cast<int>(chunk.size()), 0);

            // Keep socket open WITHOUT closing or sending terminal 0-chunk!
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(4);
            while (!server_release.load(std::memory_order_acquire) &&
                   std::chrono::steady_clock::now() < deadline) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            closesocket(client);
        }
        closesocket(listen_sock);
    });

    HttpClient hc("http://127.0.0.1:" + std::to_string(port), {});
    std::atomic<bool> stop_flag{false};
    std::mutex mu;
    std::condition_variable cv;
    bool got_frame = false;
    SseFrame received;
    const auto t0 = std::chrono::steady_clock::now();
    int64_t elapsed_ms = -1;

    std::thread sse_thread([&]() {
        hc.stream_sse(
            "/api/v1/events",
            stop_flag,
            [&](const SseFrame& f) {
                std::lock_guard<std::mutex> lk(mu);
                if (!got_frame) {
                    got_frame = true;
                    received = f;
                    elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - t0).count();
                    cv.notify_all();
                }
            });
    });

    {
        std::unique_lock<std::mutex> lk(mu);
        cv.wait_for(lk, std::chrono::milliseconds(1000), [&]() { return got_frame; });
    }

    stop_flag.store(true, std::memory_order_release);
    hc.cancel_sse();
    server_release.store(true, std::memory_order_release);

    sse_thread.join();
    server_thread.join();
    WSACleanup();

    std::printf("[sse-small-frame] got_frame=%d elapsed_ms=%lld bytes=%zu\n",
                got_frame ? 1 : 0, static_cast<long long>(elapsed_ms), received.data.size());
    CHECK(got_frame);
    CHECK(elapsed_ms >= 0 && elapsed_ms < 1000);
    CHECK(received.event == "jobs");
    const auto parsed = parse_json(received.data);
    CHECK(parsed.ok);
    if (parsed.ok) {
        const auto feed = parse_jobs_response(parsed.value);
        CHECK(feed.has_value());
        if (!feed) return;
        const auto& active = feed->active_job;
        const auto ver = feed->version;
        CHECK(ver == 7u);
        CHECK(active.has_value() && active->id == "job_sse_1");
    }
}
#endif

void test_canvas_busy_scope_for_active_job() {
    using namespace prismt;

    StudioState st;
    CHECK(!is_canvas_busy_for_active_job(st));

    // Active job for work 22 while viewing unrelated work 3 -> false
    JobSnapshot job;
    job.id = "job_w22";
    job.status = "running";
    job.work_id = 22;
    job.units = {
        JobUnitState{.index = 0, .filename = "001.png", .page_id = 655, .stage = "page_done"},
        JobUnitState{.index = 1, .filename = "002.png", .page_id = 656, .stage = "translating"},
    };
    st.active_job = job;
    st.selected_work_id = 3;
    st.selected_page_id = 101;
    CHECK(!is_canvas_busy_for_active_job(st));

    // Queued job for unrelated work 3 -> false
    st.active_job->status = "queued";
    CHECK(!is_canvas_busy_for_active_job(st));
    st.active_job->status = "running";

    // Previewing the active job's imported image -> true even before work_id matches
    st.active_job->work_id = 0;
    st.previewing_job_id = "job_w22";
    CHECK(is_canvas_busy_for_active_job(st));

    // Previewing a different job ID -> false
    st.previewing_job_id = "job_other";
    CHECK(!is_canvas_busy_for_active_job(st));

    // Active job for work 22 while viewing already-completed page 655 -> false
    st.clear_preview();
    st.active_job->work_id = 22;
    st.selected_work_id = 22;
    st.selected_page_id = 655;
    CHECK(!is_canvas_busy_for_active_job(st));

    // Active job for work 22 while viewing in-progress page 656 -> true
    st.selected_page_id = 656;
    CHECK(is_canvas_busy_for_active_job(st));

    // Active job for work 22 while no page selected yet (selected_page_id == 0) -> true
    st.selected_page_id = 0;
    CHECK(is_canvas_busy_for_active_job(st));

    // Completed job -> false
    st.active_job->status = "completed";
    CHECK(!is_canvas_busy_for_active_job(st));
}

void test_import_preview_and_completion_flow() {
    using namespace prismt;

    etch::Context* ctx = etch::create_context({
        .max_prims_per_frame = 4096u,
        .headless = true,
        .respect_reduced_motion = false,
    });
    CHECK(ctx != nullptr);
    if (!ctx) return;

    // 1. Generate a solid vibrant teal test PNG via Etch headless render
    const auto tmp_dir = std::filesystem::temp_directory_path() / "prismt_import_preview_test";
    std::error_code ec;
    std::filesystem::create_directories(tmp_dir, ec);
    const std::filesystem::path sample_png_path = tmp_dir / "new_import_01.png";
    const std::filesystem::path sample_cbz_path = tmp_dir / "archive_01.cbz";
    {
        etch::begin_frame(ctx, {.viewport_w = 96u, .viewport_h = 128u});
        etch::begin_box({
            .width = etch::Sizing::fixed(96.0f),
            .height = etch::Sizing::fixed(128.0f),
            .background = etch::Color::rgb_hex(0x00B4D8),
        });
        etch::end_box();
        etch::end_frame(ctx);
        CHECK(etch::render_headless_png(ctx, 96u, 128u, sample_png_path.string().c_str(), etch::Color::rgb_hex(0x00B4D8)));
        std::ofstream cbz_ofs(sample_cbz_path, std::ios::binary | std::ios::trunc);
        cbz_ofs << "PK\x03\x04dummycbz";
    }

    std::vector<uint8_t> sample_png_bytes;
    {
        std::ifstream ifs(sample_png_path, std::ios::binary);
        sample_png_bytes.assign(std::istreambuf_iterator<char>(ifs), std::istreambuf_iterator<char>());
    }
    CHECK(!sample_png_bytes.empty());

    // 2. Verify MangaCanvas renders raw-only preview cleanly with zero checkerboard fallback
    {
        const MangaPalette pal = sakuga_paper_palette();
        etch::set_theme(to_etch_theme(pal), ctx);
        const StudioFonts fonts = init_studio_fonts(ctx);
        const StudioIcons icons = init_studio_icons(ctx);

        MangaCanvas raw_canvas;
        raw_canvas.init(ctx);
        CHECK(raw_canvas.set_page_images(ctx, sample_png_bytes, {}, {}));
        CHECK(raw_canvas.has_images());
        CHECK(raw_canvas.page_width() == 96u && raw_canvas.page_height() == 128u);

        for (int f = 0; f < 3; ++f) {
            etch::begin_frame(ctx, {.viewport_w = 320u, .viewport_h = 320u, .dt_seconds = 0.016f});
            raw_canvas.render({
                .ctx = ctx,
                .viewport_hint = {0.0f, 0.0f, 320.0f, 320.0f},
                .dom = nullptr,
                .selected_node_idx = -1,
                .view_mode = StageViewMode::Raw,
                .slash_diagonal = true,
                .tool = CanvasTool::Select,
                .show_boxes = false,
                .show_flow_dag = false,
                .loupe_enabled = false,
                .job_busy = false,
                .palette = pal,
                .fonts = fonts,
                .icons = icons,
                .fx = nullptr,
                .dt = 0.016f,
            });
            etch::end_frame(ctx);
        }
        PixelCapture cap;
        CHECK(etch::render_headless_pixels(ctx, {
            .frame_width = 320u, .frame_height = 320u,
            .clear_color = pal.canvas,
            .receive = capture_callback, .user_data = &cap,
        }));
        uint8_t cr = 0, cg = 0, cb = 0, ca = 0;
        cap.at(160u, 160u, cr, cg, cb, ca);
        CHECK(cr < 35 && cg > 150 && cb > 180 && ca == 255);
        raw_canvas.shutdown(ctx);
    }

#ifdef _WIN32
    // 3. Verify DaemonBridge::start_translate_job populates preview_image_bytes for images and omits for CBZ
    {
        WSADATA wsa = {};
        CHECK(WSAStartup(MAKEWORD(2, 2), &wsa) == 0);
        SOCKET listen_sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        CHECK(listen_sock != INVALID_SOCKET);
        sockaddr_in addr = {};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        CHECK(bind(listen_sock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
        CHECK(listen(listen_sock, 4) == 0);
        sockaddr_in bound = {};
        int bound_len = sizeof(bound);
        CHECK(getsockname(listen_sock, reinterpret_cast<sockaddr*>(&bound), &bound_len) == 0);
        const uint16_t port = ntohs(bound.sin_port);

        std::thread mock_http([listen_sock]() {
            for (int req_i = 0; req_i < 2; ++req_i) {
                SOCKET client = accept(listen_sock, nullptr, nullptr);
                if (client == INVALID_SOCKET) break;
                std::string req;
                char buf[4096];
                size_t content_len = 0u;
                size_t hdr_end = std::string::npos;
                for (;;) {
                    const int n = recv(client, buf, sizeof(buf), 0);
                    if (n <= 0) break;
                    req.append(buf, static_cast<size_t>(n));
                    if (hdr_end == std::string::npos) {
                        hdr_end = req.find("\r\n\r\n");
                        if (hdr_end != std::string::npos) {
                            const size_t cl_pos = req.find("Content-Length:");
                            if (cl_pos != std::string::npos && cl_pos < hdr_end) {
                                content_len = static_cast<size_t>(std::strtoull(req.c_str() + cl_pos + 15, nullptr, 10));
                            }
                        }
                    }
                    if (hdr_end != std::string::npos && req.size() >= hdr_end + 4u + content_len) {
                        break;
                    }
                }
                const std::string body =
                    (req_i == 0)
                        ? R"({"job":{"id":"job_img_1","status":"running","work_title":"Imported Img","chapter_title":"Ch.1","total_units":1,"completed_units":0}})"
                        : R"({"job":{"id":"job_cbz_2","status":"running","work_title":"Imported CBZ","chapter_title":"Ch.1","total_units":5,"completed_units":0}})";
                const std::string resp =
                    "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " +
                    std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
                send(client, resp.data(), static_cast<int>(resp.size()), 0);
                closesocket(client);
            }
            closesocket(listen_sock);
        });

        DaemonBridge bridge("http://127.0.0.1:" + std::to_string(port), {});
        bridge.start(ctx, false);

        bridge.start_translate_job({sample_png_path.string()}, {}, "Imported Img", "Ch.1", "auto", "zh-CN", false);
        bridge.start_translate_job({sample_cbz_path.string()}, {}, "Imported CBZ", "Ch.1", "auto", "zh-CN", false);

        std::vector<DaemonEvent> got;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (got.size() < 2u && std::chrono::steady_clock::now() < deadline) {
            auto batch = bridge.poll_events(8u);
            for (auto& e : batch) got.push_back(std::move(e));
            if (got.size() < 2u) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }

        bridge.stop();
        mock_http.join();
        WSACleanup();

        CHECK(got.size() == 2u);
        if (got.size() == 2u) {
            const auto* p0 = std::get_if<JobStartedPayload>(&got[0].payload);
            CHECK(got[0].ok && p0 != nullptr);
            if (p0) {
                CHECK(p0->job.id == "job_img_1");
                CHECK(p0->preview_filename == "new_import_01.png");
                CHECK(p0->preview_image_bytes == sample_png_bytes);
            }
            const auto* p1 = std::get_if<JobStartedPayload>(&got[1].payload);
            CHECK(got[1].ok && p1 != nullptr);
            if (p1) {
                CHECK(p1->job.id == "job_cbz_2");
                CHECK(p1->preview_image_bytes.empty());
                CHECK(p1->preview_filename.empty());
            }
        }
    }
#endif

    // 4. Verify StudioApp end-to-end preview -> live page_done -> completed & failure flows
    {
        LaunchOptions opts;
        opts.demo_mode = true;
        opts.width = 1280u;
        opts.height = 800u;

        StudioApp app;
        app.init(ctx, nullptr, opts);

        const etch::Vec2 vp{1280.0f, 800.0f};
        auto step_frame = [&]() {
            etch::begin_frame(ctx, {.viewport_w = 1280u, .viewport_h = 800u, .dt_seconds = 1.0f / 60.0f});
            app.tick_and_render(1.0f / 60.0f, vp);
            etch::end_frame(ctx);
        };
        step_frame();

        // Simulate user having Needs-Review filter active on unrelated work #3
        app.state().selected_work_id = 3;
        app.state().selected_page_id = 301;
        app.state().pages_review_only = true;
        app.state().left_tab = LeftDockTab::Works;

        // Post JobStartedPayload with preview image bytes
        {
            DaemonEvent ev;
            ev.ok = true;
            auto& p = ev.payload.emplace<JobStartedPayload>();
            p.job.id = "job_imp_99";
            p.job.status = "running";
            p.job.work_title = "新导入漫画";
            p.job.chapter_title = "Ch.01";
            p.job.total_units = 2;
            p.preview_image_bytes = sample_png_bytes;
            p.preview_filename = "new_import_01.png";
            app.bridge().post_event(std::move(ev));
        }
        step_frame();

        CHECK(app.state().previewing_job_id == "job_imp_99");
        CHECK(app.state().previewing_work_title == "新导入漫画");
        CHECK(app.state().previewing_filename == "new_import_01.png");
        CHECK(app.state().view_mode == StageViewMode::Raw);
        CHECK(!app.state().active_dom.has_value());
        CHECK(app.state().selected_page_id == 0);
        CHECK(app.canvas().has_images());
        CHECK(app.canvas().page_width() == 96u && app.canvas().page_height() == 128u);
        CHECK(is_canvas_busy_for_active_job(app.state()));

        // Failed JobFeed (e.g. fallback poll transient error) must NOT wipe active_job or preview
        {
            DaemonEvent ev;
            ev.ok = false;
            ev.error = "transient timeout";
            ev.payload.emplace<JobFeed>();
            app.bridge().post_event(std::move(ev));
        }
        step_frame();
        CHECK(app.state().active_job.has_value() && app.state().active_job->id == "job_imp_99");
        CHECK(app.state().previewing_job_id == "job_imp_99");

        // Stale PagesLoadedPayload from old work #3 must NOT clobber the active preview
        {
            DaemonEvent ev;
            ev.ok = true;
            auto& p = ev.payload.emplace<PagesLoadedPayload>();
            p.work_id = 3;
            p.pages = {PageSummary{.id = 301, .work_id = 3, .filename = "old_301.png"}};
            app.bridge().post_event(std::move(ev));
        }
        step_frame();
        CHECK(app.state().previewing_job_id == "job_imp_99");
        CHECK(app.state().selected_page_id == 0);

        // Live read-while-translating: first unit finishes while second is still running
        {
            DaemonEvent ev;
            ev.ok = true;
            auto& p = ev.payload.emplace<JobFeed>();
            JobSnapshot running;
            p.version = 10;
            running.id = "job_imp_99";
            running.status = "running";
            running.work_id = 22;
            running.work_title = "新导入漫画";
            running.total_units = 2;
            running.completed_units = 1;
            running.units = {
                JobUnitState{.index = 0, .filename = "new_import_01.png", .page_id = 701, .stage = "page_done"},
                JobUnitState{.index = 1, .filename = "new_import_02.png", .page_id = 702, .stage = "translating"},
            };
            p.active_job = running;
            p.jobs = {running};
            app.bridge().post_event(std::move(ev));
        }
        step_frame();
        CHECK(app.state().previewing_job_id.empty());
        CHECK(app.state().last_auto_loaded_page_id == 701);
        CHECK(app.state().selected_work_id == 22);
        CHECK(app.state().selected_page_id == 701);
        CHECK(!app.state().pages_review_only);
        CHECK(app.state().left_tab == LeftDockTab::Pages);
        CHECK(app.state().view_mode == StageViewMode::Final);
        CHECK(!is_canvas_busy_for_active_job(app.state()));

        // Job completes -> forces review filter off, switches to Pages tab & selects page_ids[0] in Final mode
        app.state().pages_review_only = true;
        app.state().left_tab = LeftDockTab::Works;
        app.state().view_mode = StageViewMode::Raw;
        {
            DaemonEvent ev;
            ev.ok = true;
            auto& p = ev.payload.emplace<JobFeed>();
            JobSnapshot done;
            p.version = 11;
            done.id = "job_imp_99";
            done.status = "completed";
            done.work_id = 22;
            done.work_title = "新导入漫画";
            done.total_units = 2;
            done.completed_units = 2;
            done.page_ids = {701, 702};
            p.jobs = {done};
            p.active_job = std::nullopt;
            app.bridge().post_event(std::move(ev));
        }
        step_frame();
        CHECK(app.state().previewing_job_id.empty());
        CHECK(!app.state().pages_review_only);
        CHECK(app.state().selected_work_id == 22);
        CHECK(app.state().left_tab == LeftDockTab::Pages);
        CHECK(app.state().selected_page_id == 701);
        CHECK(app.state().view_mode == StageViewMode::Final);

        // Failed job while previewing clears preview state cleanly
        {
            DaemonEvent start_ev;
            start_ev.ok = true;
            auto& p = start_ev.payload.emplace<JobStartedPayload>();
            p.job.id = "job_fail_1";
            p.job.status = "running";
            p.job.work_title = "Bad Job";
            p.preview_image_bytes = sample_png_bytes;
            p.preview_filename = "new_import_01.png";
            app.bridge().post_event(std::move(start_ev));
        }
        step_frame();
        CHECK(app.state().previewing_job_id == "job_fail_1");
        {
            DaemonEvent fail_ev;
            fail_ev.ok = true;
            auto& p = fail_ev.payload.emplace<JobFeed>();
            JobSnapshot failed;
            p.version = 13;
            failed.id = "job_fail_1";
            failed.status = "failed";
            failed.error = "simulated failure";
            p.jobs = {failed};
            p.active_job = std::nullopt;
            app.bridge().post_event(std::move(fail_ev));
        }
        step_frame();
        CHECK(app.state().previewing_job_id.empty());

        app.shutdown();
    }

    std::filesystem::remove_all(tmp_dir, ec);
    etch::destroy_context(ctx);
    etch::set_current_context(nullptr);
}

void test_studio_state_catalog_sync_units() {
    using namespace prismt;

    // 1. sync_page_summary_into_catalog: found in pages, idempotent, and round-trip back to needs_review
    {
        StudioState st;
        st.stats = StoreStats{.works = 2, .pages = 10, .needs_review = 3, .characters = 4, .glossary_size = 5};
        st.works = {
            Work{.id = 7, .title = "Work Seven", .page_count = 6, .review_count = 2, .reviewed_count = 4},
            Work{.id = 8, .title = "Work Eight", .page_count = 4, .review_count = 1, .reviewed_count = 3},
        };
        st.pages = {
            PageSummary{.id = 41, .work_id = 7, .filename = "001.png", .status = "translated", .needs_review = true, .total_nodes = 3, .bit_exact_unmasked_ratio = 0.99},
            PageSummary{.id = 42, .work_id = 7, .filename = "002.png", .status = "translated", .needs_review = true, .total_nodes = 5, .bit_exact_unmasked_ratio = 1.0},
        };
        PageDomModel dom;
        dom.summary = st.pages[1];
        st.active_dom = dom;
        st.selected_work_id = 7;
        st.selected_page_id = 42;

        PageSummary reviewed = st.pages[1];
        reviewed.status = "reviewed";
        reviewed.needs_review = false;
        reviewed.total_nodes = 6;
        reviewed.bit_exact_unmasked_ratio = 1.0;
        reviewed.updated_at = "2026-12-07T09:15:00Z";

        st.sync_page_summary_into_catalog(reviewed);
        CHECK(st.pages[1].status == "reviewed");
        CHECK(!st.pages[1].needs_review);
        CHECK(st.pages[1].total_nodes == 6);
        CHECK(st.pages[1].updated_at == "2026-12-07T09:15:00Z");
        CHECK(st.works[0].review_count == 1);
        CHECK(st.works[0].reviewed_count == 5);
        CHECK(st.stats.needs_review == 2);
        CHECK(st.active_dom->summary.status == "reviewed");
        CHECK(!st.active_dom->summary.needs_review);

        // Idempotent second call must NOT double-decrement or double-increment
        st.sync_page_summary_into_catalog(reviewed);
        CHECK(st.works[0].review_count == 1);
        CHECK(st.works[0].reviewed_count == 5);
        CHECK(st.stats.needs_review == 2);

        // Transitioning back to needs_review=true reconciles counts in reverse
        PageSummary retranslated = reviewed;
        retranslated.status = "translated";
        retranslated.needs_review = true;
        st.sync_page_summary_into_catalog(retranslated);
        CHECK(st.pages[1].status == "translated");
        CHECK(st.pages[1].needs_review);
        CHECK(st.works[0].review_count == 2);
        CHECK(st.works[0].reviewed_count == 4);
        CHECK(st.stats.needs_review == 3);
        CHECK(st.active_dom->summary.needs_review);
    }

    // 2. sync_page_summary_into_catalog when page is NOT in state.pages (e.g. hidden by pages_review_only)
    {
        StudioState st;
        st.stats = StoreStats{.works = 1, .pages = 5, .needs_review = 1};
        st.works = {Work{.id = 7, .title = "Filtered Work", .page_count = 5, .review_count = 1, .reviewed_count = 4}};
        st.pages.clear();
        PageDomModel dom;
        dom.summary = PageSummary{.id = 99, .work_id = 7, .filename = "009.png", .status = "translated", .needs_review = true};
        st.active_dom = dom;

        PageSummary reviewed = dom.summary;
        reviewed.status = "reviewed";
        reviewed.needs_review = false;
        st.sync_page_summary_into_catalog(reviewed);

        CHECK(st.works[0].review_count == 0);
        CHECK(st.works[0].reviewed_count == 5);
        CHECK(st.stats.needs_review == 0);
        CHECK(st.active_dom->summary.status == "reviewed");
        CHECK(!st.active_dom->summary.needs_review);
    }

    // 3. mark_active_page_reviewed_optimistic clears ALL nodes + raw_dom + metrics + summary + catalog
    {
        const auto parsed = parse_json(R"({
            "summary": {
                "id": 55, "work_id": 12, "filename": "055.png",
                "status": "translated", "needs_review": true, "total_nodes": 2
            },
            "dom": {
                "width": 800, "height": 1200,
                "nodes": [
                    {"id": "n1", "bbox": [10, 10, 50, 50], "uncertainty": {"score": 0.7, "needs_review": true}},
                    {"id": "n2", "bbox": [70, 70, 50, 50], "uncertainty": {"score": 0.6, "needs_review": true}}
                ],
                "metrics": {"total_nodes": 2, "needs_review_nodes": 2, "unmasked_linf": 0}
            }
        })");
        CHECK(parsed.ok);

        StudioState st;
        st.stats = StoreStats{.works = 1, .pages = 3, .needs_review = 2};
        st.works = {Work{.id = 12, .title = "Optimistic", .page_count = 3, .review_count = 2, .reviewed_count = 1}};
        st.active_dom = PageDomModel::parse_from_page_dom_response(parsed.value);
        st.pages = {st.active_dom->summary};
        st.selected_work_id = 12;
        st.selected_page_id = 55;

        st.mark_active_page_reviewed_optimistic();
        CHECK(st.active_dom->nodes[0].uncertainty.needs_review == false);
        CHECK(st.active_dom->nodes[1].uncertainty.needs_review == false);
        CHECK(st.active_dom->raw_dom.at("nodes").at(0).at("uncertainty").get_bool("needs_review") == false);
        CHECK(st.active_dom->raw_dom.at("nodes").at(1).at("uncertainty").get_bool("needs_review") == false);
        CHECK(st.active_dom->metrics.needs_review_nodes == 0);
        CHECK(st.active_dom->raw_dom.at("metrics").get_int("needs_review_nodes", -1) == 0);
        CHECK(st.active_dom->summary.status == "reviewed");
        CHECK(!st.active_dom->summary.needs_review);
        CHECK(st.pages[0].status == "reviewed");
        CHECK(!st.pages[0].needs_review);
        CHECK(st.works[0].review_count == 1);
        CHECK(st.works[0].reviewed_count == 2);
        CHECK(st.stats.needs_review == 1);

        // Idempotent second call must not double-decrement
        st.mark_active_page_reviewed_optimistic();
        CHECK(st.works[0].review_count == 1);
        CHECK(st.works[0].reviewed_count == 2);
        CHECK(st.stats.needs_review == 1);
    }

    // 4. remove_page_from_catalog and remove_work_from_catalog clamp >= 0 and stay idempotent
    {
        StudioState st;
        st.stats = StoreStats{.works = 1, .pages = 1, .needs_review = 0};
        st.works = {Work{.id = 20, .title = "Zero Clamp", .page_count = 1, .review_count = 0, .reviewed_count = 0}};
        st.pages = {
            PageSummary{.id = 201, .work_id = 20, .filename = "a.png", .status = "reviewed", .needs_review = true},
            PageSummary{.id = 202, .work_id = 20, .filename = "b.png", .status = "reviewed", .needs_review = false},
        };
        st.selected_work_id = 20;
        st.selected_page_id = 201;

        st.remove_page_from_catalog(201);
        CHECK(st.pages.size() == 1u && st.pages[0].id == 202);
        CHECK(st.selected_page_id == 0);
        CHECK(st.works[0].page_count == 0);
        CHECK(st.works[0].review_count == 0);
        CHECK(st.works[0].reviewed_count == 0);
        CHECK(st.stats.pages == 0);
        CHECK(st.stats.needs_review == 0);

        // Removing again or removing second page must never underflow below 0
        st.remove_page_from_catalog(201);
        st.remove_page_from_catalog(202);
        CHECK(st.pages.empty());
        CHECK(st.works[0].page_count == 0);
        CHECK(st.works[0].reviewed_count == 0);
        CHECK(st.stats.pages == 0);

        // Work removal clamps stats cleanly and clears selected work
        st.works = {
            Work{.id = 30, .title = "W30", .page_count = 10, .review_count = 4},
            Work{.id = 31, .title = "W31", .page_count = 2, .review_count = 1},
        };
        st.stats = StoreStats{.works = 1, .pages = 3, .needs_review = 2};
        st.selected_work_id = 30;
        st.remove_work_from_catalog(30);
        CHECK(st.works.size() == 1u && st.works[0].id == 31);
        CHECK(st.selected_work_id == 0);
        CHECK(st.stats.works == 0);
        CHECK(st.stats.pages == 0);
        CHECK(st.stats.needs_review == 0);
        st.remove_work_from_catalog(30);
        CHECK(st.works.size() == 1u);
    }
}

#ifdef _WIN32
void test_daemon_bridge_mark_page_reviewed() {
    using namespace prismt;

    WSADATA wsa = {};
    CHECK(WSAStartup(MAKEWORD(2, 2), &wsa) == 0);
    SOCKET listen_sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    CHECK(listen_sock != INVALID_SOCKET);
    if (listen_sock == INVALID_SOCKET) {
        WSACleanup();
        return;
    }

    sockaddr_in addr = {};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    CHECK(bind(listen_sock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
    CHECK(listen(listen_sock, 4) == 0);
    sockaddr_in bound = {};
    int bound_len = sizeof(bound);
    CHECK(getsockname(listen_sock, reinterpret_cast<sockaddr*>(&bound), &bound_len) == 0);
    const uint16_t port = ntohs(bound.sin_port);

    std::mutex req_mu;
    std::vector<std::string> captured_reqs;

    std::thread mock_http([listen_sock, &req_mu, &captured_reqs]() {
        for (int req_i = 0; req_i < 3; ++req_i) {
            SOCKET client = accept(listen_sock, nullptr, nullptr);
            if (client == INVALID_SOCKET) break;
            std::string req;
            char buf[4096];
            size_t content_len = 0u;
            size_t hdr_end = std::string::npos;
            for (;;) {
                const int n = recv(client, buf, sizeof(buf), 0);
                if (n <= 0) break;
                req.append(buf, static_cast<size_t>(n));
                if (hdr_end == std::string::npos) {
                    hdr_end = req.find("\r\n\r\n");
                    if (hdr_end != std::string::npos) {
                        const size_t cl_pos = req.find("Content-Length:");
                        if (cl_pos != std::string::npos && cl_pos < hdr_end) {
                            content_len = static_cast<size_t>(std::strtoull(req.c_str() + cl_pos + 15, nullptr, 10));
                        }
                    }
                }
                if (hdr_end != std::string::npos && req.size() >= hdr_end + 4u + content_len) {
                    break;
                }
            }
            {
                std::lock_guard<std::mutex> lk(req_mu);
                captured_reqs.push_back(req);
            }
            std::string resp;
            if (req.find("POST /api/v1/pages/42/review ") == 0u) {
                const std::string body = R"({
                    "summary": {
                        "id": 42, "work_id": 7, "chapter_title": "Ch.02",
                        "page_index": 3, "filename": "004.png",
                        "width": 800, "height": 1200, "format_profile": "manga_rtl",
                        "status": "reviewed", "needs_review": false, "total_nodes": 2,
                        "bit_exact_unmasked_ratio": 1.0, "updated_at": "2026-12-07T09:10:00Z"
                    },
                    "dom": {
                        "width": 800, "height": 1200, "format_profile": "manga_rtl", "target_lang": "zh-CN",
                        "nodes": [
                            {"id": "n1", "bbox": [10, 10, 80, 80], "uncertainty": {"needs_review": false}},
                            {"id": "n2", "bbox": [100, 100, 80, 80], "uncertainty": {"needs_review": false}}
                        ],
                        "metrics": {"unmasked_linf": 0, "total_nodes": 2, "needs_review_nodes": 0, "bit_exact_unmasked_ratio": 1.0}
                    }
                })";
                resp = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " +
                       std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
            } else if (req.find("POST /api/v1/pages/44/review ") == 0u) {
                const std::string body = R"({"code":"conflict","error":"translation is incomplete"})";
                resp = "HTTP/1.1 409 Conflict\r\nContent-Type: application/json\r\nContent-Length: " +
                       std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
            } else {
                const std::string body = R"({"error":"db locked"})";
                resp = "HTTP/1.1 500 Internal Server Error\r\nContent-Type: application/json\r\nContent-Length: " +
                       std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
            }
            send(client, resp.data(), static_cast<int>(resp.size()), 0);
            closesocket(client);
        }
        closesocket(listen_sock);
    });

    DaemonBridge bridge("http://127.0.0.1:" + std::to_string(port), "rev_tok_123");
    bridge.start(nullptr, false);

    PageDomModel reviewed_page;
    reviewed_page.revision = "review-version";
    for (const auto id : {42, 43, 44}) {
        reviewed_page.summary.id = id;
        bridge.save_page(reviewed_page, true, true);
    }

    std::vector<DaemonEvent> got;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (got.size() < 3u && std::chrono::steady_clock::now() < deadline) {
        auto batch = bridge.poll_events(8u);
        for (auto& e : batch) got.push_back(std::move(e));
        if (got.size() < 3u) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    bridge.stop();
    mock_http.join();
    WSACleanup();

    CHECK(captured_reqs.size() == 3u);
    if (captured_reqs.size() == 3u) {
        CHECK(captured_reqs[0].find("POST /api/v1/pages/42/review ") == 0u);
        CHECK(captured_reqs[0].find("rev_tok_123") != std::string::npos);
        const auto request = parse_json(captured_reqs[0].substr(captured_reqs[0].find("\r\n\r\n") + 4));
        CHECK(request.ok && request.value.get_bool("reviewed"));
        CHECK(request.value.get_string("base_revision") == "review-version");
        CHECK(captured_reqs[1].find("POST /api/v1/pages/43/review ") == 0u);
    }

    CHECK(got.size() == 3u);
    if (got.size() == 3u) {
        const auto* p0 = std::get_if<PageRerenderedPayload>(&got[0].payload);
        CHECK(got[0].ok && p0 != nullptr);
        if (p0) {
            CHECK(p0->review_only);
            CHECK(p0->page_id == 42);
            CHECK(p0->work_id == 7);
            CHECK(p0->dom_model.summary.status == "reviewed");
            CHECK(!p0->dom_model.summary.needs_review);
            CHECK(p0->dom_model.metrics.needs_review_nodes == 0);
        }
        CHECK(!got[2].ok && got[2].error == "[conflict] translation is incomplete");
        const auto* p1 = std::get_if<PageRerenderedPayload>(&got[1].payload);
        CHECK(!got[1].ok && p1 != nullptr);
        if (p1) {
            CHECK(p1->review_only);
            CHECK(p1->page_id == 43);
            CHECK(got[1].error == "db locked");
        }
    }
}
#endif

void test_studio_app_catalog_sync_behavior() {
    using namespace prismt;

    etch::Context* ctx = etch::create_context({
        .max_prims_per_frame = 4096u,
        .headless = true,
        .respect_reduced_motion = false,
    });
    CHECK(ctx != nullptr);
    if (!ctx) return;

    LaunchOptions opts;
    opts.demo_mode = true;
    opts.width = 1280u;
    opts.height = 800u;

    StudioApp app;
    app.init(ctx, nullptr, opts);

    const etch::Vec2 vp{1280.0f, 800.0f};
    auto step_frame = [&]() {
        etch::begin_frame(ctx, {.viewport_w = 1280u, .viewport_h = 800u, .dt_seconds = 1.0f / 60.0f});
        app.tick_and_render(1.0f / 60.0f, vp);
        etch::end_frame(ctx);
    };
    step_frame();

    // Baseline demo state: work #1 has review_count=1, reviewed_count=17; page #101 needs_review=true; stats.needs_review=2
    CHECK(app.state().works[0].id == 1);
    CHECK(app.state().works[0].review_count == 1);
    CHECK(app.state().works[0].reviewed_count == 17);
    CHECK(app.state().pages[0].id == 101 && app.state().pages[0].needs_review);
    CHECK(app.state().stats.needs_review == 2);

    // 1. PageRerenderedPayload (review_only) marking page #101 reviewed must sync pages, works, stats, toast, and active_dom immediately
    {
        DaemonEvent ev;
        ev.ok = true;
        auto& p = ev.payload.emplace<PageRerenderedPayload>();
        p.page_id = 101;
        p.work_id = 1;
        p.review_only = true;
        p.dom_model = *app.state().active_dom;
        p.dom_model.summary.status = "reviewed";
        p.dom_model.summary.needs_review = false;
        p.dom_model.summary.updated_at = "2026-12-07T09:00:00Z";
        p.dom_model.metrics.needs_review_nodes = 0;
        for (auto& n : p.dom_model.nodes) n.uncertainty.needs_review = false;
        app.bridge().post_event(std::move(ev));
    }
    step_frame();
    CHECK(app.state().pages[0].status == "reviewed");
    CHECK(!app.state().pages[0].needs_review);
    CHECK(app.state().works[0].review_count == 0);
    CHECK(app.state().works[0].reviewed_count == 18);
    CHECK(app.state().stats.needs_review == 1);
    CHECK(app.state().active_dom->summary.status == "reviewed");
    CHECK(!app.state().toasts.empty() && app.state().toasts.back().title == "已标记已审");

    // Exercise reviewed UI states in Left Dock Pages (all + review_only) and Right Dock Bubble tab
    app.state().left_tab = LeftDockTab::Pages;
    app.state().right_tab = RightDockTab::Bubble;
    app.state().pages_review_only = false;
    step_frame();
    app.state().pages_review_only = true;
    step_frame();
    app.state().pages_review_only = false;

    // 2. PageRetranslatedPayload flipping page #101 back to needs_review=true must sync catalog back
    {
        DaemonEvent ev;
        ev.ok = true;
        auto& p = ev.payload.emplace<PageRetranslatedPayload>();
        p.page_id = 101;
        p.work_id = 1;
        p.dom_model = *app.state().active_dom;
        p.dom_model.summary.status = "translated";
        p.dom_model.summary.needs_review = true;
        p.dom_model.metrics.needs_review_nodes = 2;
        app.bridge().post_event(std::move(ev));
    }
    step_frame();
    CHECK(app.state().pages[0].status == "translated");
    CHECK(app.state().pages[0].needs_review);
    CHECK(app.state().works[0].review_count == 1);
    CHECK(app.state().works[0].reviewed_count == 17);
    CHECK(app.state().stats.needs_review == 2);

    // 3. PageDetailsLoadedPayload with reviewed summary must sync catalog too
    {
        DaemonEvent ev;
        ev.ok = true;
        auto& p = ev.payload.emplace<PageDetailsLoadedPayload>();
        p.page_id = 101;
        p.work_id = 1;
        p.dom_model = *app.state().active_dom;
        p.dom_model.summary.status = "reviewed";
        p.dom_model.summary.needs_review = false;
        p.dom_model.metrics.needs_review_nodes = 0;
        app.bridge().post_event(std::move(ev));
    }
    step_frame();
    CHECK(app.state().pages[0].status == "reviewed");
    CHECK(!app.state().pages[0].needs_review);
    CHECK(app.state().works[0].review_count == 0);
    CHECK(app.state().works[0].reviewed_count == 18);
    CHECK(app.state().stats.needs_review == 1);

    // 4. WorkRenamedPayload updates title and refreshes narrative dossier immediately
    {
        const uint32_t rev_before = app.inlay_panels().narrative_revision();
        DaemonEvent ev;
        ev.ok = true;
        auto& p = ev.payload.emplace<WorkRenamedPayload>();
        p.work_id = 1;
        p.work.id = 1;
        p.work.title = "棱镜战线 · 重制版";
        app.bridge().post_event(std::move(ev));
        step_frame();
        CHECK(app.state().works[0].title == "棱镜战线 · 重制版");
        CHECK(app.inlay_panels().narrative_revision() != rev_before);
    }

    // 5. PersonasUpdatedPayload immediately reconciles stats.characters & stats.glossary_size
    {
        const int before_chars = app.state().stats.characters;
        const int before_gloss = app.state().stats.glossary_size;
        DaemonEvent ev;
        ev.ok = true;
        auto& p = ev.payload.emplace<PersonasUpdatedPayload>();
        p.work_id = 1;
        p.personas = app.state().personas;
        p.personas->characters.push_back(Character{.id = 99, .work_id = 1, .name_raw = "シン", .name_target = "真"});
        p.personas->glossary.push_back(GlossaryTerm{.id = 99, .work_id = 1, .source_term = "光輪", .target_term = "光轮"});
        app.bridge().post_event(std::move(ev));
        step_frame();
        CHECK(app.state().stats.characters == before_chars + 1);
        CHECK(app.state().stats.glossary_size == before_gloss + 1);
        DaemonEvent incomplete;
        incomplete.ok = true;
        incomplete.payload.emplace<PersonasUpdatedPayload>().work_id = 1;
        app.bridge().post_event(std::move(incomplete));
        step_frame();
        CHECK(app.state().stats.glossary_size == before_gloss + 1);
        CHECK(!app.state().personas.glossary.empty());
    }

    // 6. PageDeletedPayload immediately updates pages, work counts, and stats without waiting for refetch
    {
        const size_t before_pages = app.state().pages.size();
        const int before_work_pages = app.state().works[0].page_count;
        const int before_stats_pages = app.state().stats.pages;
        DaemonEvent ev;
        ev.ok = true;
        auto& p = ev.payload.emplace<PageDeletedPayload>();
        p.page_id = 104;
        p.work_id = 1;
        app.bridge().post_event(std::move(ev));
        step_frame();
        CHECK(app.state().pages.size() == before_pages - 1u);
        CHECK(app.state().works[0].page_count == before_work_pages - 1);
        CHECK(app.state().stats.pages == before_stats_pages - 1);
    }

    // 7. WorkDeletedPayload immediately removes work and decrements stats without waiting for bootstrap
    {
        const size_t before_works = app.state().works.size();
        const int before_stats_works = app.state().stats.works;
        const int before_stats_pages = app.state().stats.pages;
        const int before_stats_rev = app.state().stats.needs_review;
        DaemonEvent ev;
        ev.ok = true;
        auto& p = ev.payload.emplace<WorkDeletedPayload>();
        p.work_id = 2; // page_count=16, review_count=1
        app.bridge().post_event(std::move(ev));
        step_frame();
        CHECK(app.state().works.size() == before_works - 1u);
        CHECK(app.state().stats.works == before_stats_works - 1);
        CHECK(app.state().stats.pages == before_stats_pages - 16);
        CHECK(app.state().stats.needs_review == before_stats_rev - 1);
    }

    app.shutdown();

#ifdef _WIN32
    // 8. Live-mode end-to-end: fast /review click, dirty /rerender click, no-selection /review click,
    //    HTTP 500 optimistic revert, and running-job completed_units catalog refresh
    {
        WSADATA wsa = {};
        CHECK(WSAStartup(MAKEWORD(2, 2), &wsa) == 0);
        SOCKET listen_sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        CHECK(listen_sock != INVALID_SOCKET);
        sockaddr_in addr = {};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        CHECK(bind(listen_sock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
        CHECK(listen(listen_sock, 16) == 0);
        sockaddr_in bound = {};
        int bound_len = sizeof(bound);
        CHECK(getsockname(listen_sock, reinterpret_cast<sockaddr*>(&bound), &bound_len) == 0);
        const uint16_t port = ntohs(bound.sin_port);

        std::atomic<bool> stop_srv{false};
        std::atomic<bool> fail_review{false};
        std::atomic<int> pages_hits{0};
        std::atomic<int> health_hits{0};
        std::atomic<int> dom_hits{0};
        std::atomic<int> review_hits{0};
        std::atomic<int> rerender_hits{0};
        std::atomic<bool> hold_reads{false}, hold_vision{false};
        std::atomic<bool> echo_edits{false}, reject_edit{false};
        std::atomic<bool> peer_edit{false}, no_text{false}, fail_composite{false}, omit_translation{false};
        std::atomic<int> ocr_hits{0}, fail_ocr_at{-1};
        std::atomic<int> clean_hits{0}, held_reads{0}, preview_hits{0}, last_size{0};
        std::atomic<bool> hold_preview{false}, latest_spacing{false}, fail_preview{false};
        std::thread srv([&]() {
            const std::string page_one("\x89\x50\x4e\x47\x0d\x0a\x1a\x0a\x00\x00\x00\x0d\x49\x48\x44\x52\x00\x00\x00\x03\x00\x00\x00\x02\x08\x00\x00\x00\x00\xb8\x1f\x39\xc6\x00\x00\x00\x0b\x49\x44\x41\x54\x78\x9c\x63\x60\x80\x00\x00\x00\x08\x00\x01\xb7\x58\x73\x95\x00\x00\x00\x00\x49\x45\x4e\x44\xae\x42\x60\x82", 68);
            const std::string page_two("\x89\x50\x4e\x47\x0d\x0a\x1a\x0a\x00\x00\x00\x0d\x49\x48\x44\x52\x00\x00\x00\x04\x00\x00\x00\x03\x08\x00\x00\x00\x00\x91\x9f\xf1\x1a\x00\x00\x00\x0b\x49\x44\x41\x54\x78\x9c\x63\x60\x40\x01\x00\x00\x0f\x00\x01\xb5\x56\x29\x3e\x00\x00\x00\x00\x49\x45\x4e\x44\xae\x42\x60\x82", 68);
            std::vector<std::pair<SOCKET, std::string>> held;
            std::string stored_page;
            int revision = 0;
            u_long nonblock = 1;
            ioctlsocket(listen_sock, FIONBIO, &nonblock);
            while (!stop_srv.load(std::memory_order_acquire)) {
                if (!hold_reads && !hold_vision && !hold_preview && !held.empty()) {
                    for (auto& [socket, response] : held) {
                        send(socket, response.data(), static_cast<int>(response.size()), 0);
                        closesocket(socket);
                    }
                    held.clear();
                }
                SOCKET client = accept(listen_sock, nullptr, nullptr);
                if (client == INVALID_SOCKET) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                    continue;
                }
                u_long blocking = 0;
                ioctlsocket(client, FIONBIO, &blocking);
                std::string req;
                char buf[4096];
                size_t content_len = 0u;
                size_t hdr_end = std::string::npos;
                for (;;) {
                    const int n = recv(client, buf, sizeof(buf), 0);
                    if (n <= 0) break;
                    req.append(buf, static_cast<size_t>(n));
                    if (hdr_end == std::string::npos) {
                        hdr_end = req.find("\r\n\r\n");
                        if (hdr_end != std::string::npos) {
                            const size_t cl_pos = req.find("Content-Length:");
                            if (cl_pos != std::string::npos && cl_pos < hdr_end) {
                                content_len = static_cast<size_t>(std::strtoull(req.c_str() + cl_pos + 15, nullptr, 10));
                            }
                        }
                    }
                    if (hdr_end != std::string::npos && req.size() >= hdr_end + 4u + content_len) {
                        break;
                    }
                }
                std::string status_line = "HTTP/1.1 200 OK";
                std::string body = "{}";
                if (req.find("GET /api/v1/health") == 0u) {
                    health_hits.fetch_add(1, std::memory_order_relaxed);
                    body = R"({"status":"ok","engine_connected":true})";
                } else if (req.find("GET /api/v1/pages?work_id=22") == 0u) {
                    pages_hits.fetch_add(1, std::memory_order_relaxed);
                    body = R"({"pages":[{"id":701,"work_id":22,"filename":"001.png","status":"translated","needs_review":true,"total_nodes":2,"bit_exact_unmasked_ratio":1.0},{"id":702,"work_id":22,"filename":"002.png","status":"reviewed","needs_review":false,"total_nodes":1,"bit_exact_unmasked_ratio":1.0}]})";
                } else if (req.find("GET /api/v1/pages/701/dom") == 0u) {
                    dom_hits.fetch_add(1, std::memory_order_relaxed);
                    body = R"({"summary":{"id":701,"work_id":22,"filename":"001.png","status":"translated","needs_review":true,"total_nodes":2,"bit_exact_unmasked_ratio":1.0},"dom":{"width":800,"height":1200,"format_profile":"manga_rtl","target_lang":"zh-CN","nodes":[{"id":"n1","reading_order":1,"bbox":[10,10,80,80],"target_text":"原文1","uncertainty":{"needs_review":true}},{"id":"n2","reading_order":2,"bbox":[100,100,80,80],"recognition_pending":true,"target_text":"原文2","uncertainty":{"needs_review":true}}],"metrics":{"unmasked_linf":0,"total_nodes":2,"needs_review_nodes":2,"bit_exact_unmasked_ratio":1.0}}})";
                    auto page = parse_json(stored_page.empty() ? body : stored_page).value;
                    page.set("revision", std::to_string(revision));
                    body = page.dump();
                } else if (req.starts_with("GET /api/v1/pages/702/dom ")) {
                    body = R"({"summary":{"id":702,"work_id":22,"filename":"002.png"},"dom":{"width":4,"height":3,"nodes":[]}})";
                } else if (req.starts_with("GET /api/v1/pages/701/") || req.starts_with("GET /api/v1/pages/702/")) {
                    if (req.find("/clean ") != std::string::npos) ++clean_hits;
                    body = req.starts_with("GET /api/v1/pages/702/") ? page_two : page_one;
                    if (req.starts_with("GET /api/v1/pages/701/composite ") && fail_composite.exchange(false))
                        status_line = "HTTP/1.1 503 Unavailable";
                } else if (req.find("POST /api/v1/pages/701/review") == 0u) {
                    review_hits.fetch_add(1, std::memory_order_relaxed);
                    if (fail_review.load(std::memory_order_acquire)) {
                        status_line = "HTTP/1.1 500 Internal Server Error";
                        body = R"({"error":"simulated review write failure"})";
                    } else {
                        body = R"({"summary":{"id":701,"work_id":22,"filename":"001.png","status":"reviewed","needs_review":false,"total_nodes":2,"bit_exact_unmasked_ratio":1.0},"dom":{"width":800,"height":1200,"format_profile":"manga_rtl","target_lang":"zh-CN","nodes":[{"id":"n1","reading_order":1,"bbox":[10,10,80,80],"target_text":"原文1","uncertainty":{"needs_review":false}},{"id":"n2","reading_order":2,"bbox":[100,100,80,80],"target_text":"原文2","uncertainty":{"needs_review":false}}],"metrics":{"unmasked_linf":0,"total_nodes":2,"needs_review_nodes":0,"bit_exact_unmasked_ratio":1.0}}})";
                    }
                } else if (req.starts_with("POST /api/v1/pages/701/preview ")) {
                    const auto data = parse_json(req.substr(hdr_end + 4)).value;
                    const auto& style = data.at("dom").at("nodes").as_array()[0].at("style");
                    last_size = int(style.get_double("size_override_px"));
                    latest_spacing = std::abs(style.get_double("tracking_em") - .15) < 1e-5 &&
                                     std::abs(style.get_double("leading_em") - 1.6) < 1e-5;
                    status_line += last_size == 51 ? "\r\nX-Prism-Font-Sizes: [13,21]" : "\r\nX-Prism-Font-Sizes: [29,21]";
                    body = page_one;
                    if (fail_preview.exchange(false)) {
                        status_line = "HTTP/1.1 503 Unavailable";
                        body = R"({"error":"Preview unavailable"})";
                    }
                    ++preview_hits;
                } else if (req.starts_with("POST /api/v1/pages/701/translate-box ")) {
                    if (++ocr_hits == fail_ocr_at) {
                        status_line = "HTTP/1.1 502 Bad Gateway";
                        body = R"({"error":"recognizer unavailable"})";
                    } else body = no_text ? R"({"is_text":false})" : R"({"is_text":true,"source_text":"Recognized","target_text":"Vision result","target_segments":["Vision","result"]})";
                } else if (req.find("POST /api/v1/pages/701/rerender") == 0u) {
                    rerender_hits.fetch_add(1, std::memory_order_relaxed);
                    body = R"({"summary":{"id":701,"work_id":22,"filename":"001.png","status":"reviewed","needs_review":false,"total_nodes":2,"bit_exact_unmasked_ratio":1.0},"dom":{"width":800,"height":1200,"format_profile":"manga_rtl","target_lang":"zh-CN","nodes":[{"id":"n1","reading_order":1,"bbox":[10,10,80,80],"target_text":"改稿后","uncertainty":{"needs_review":false}},{"id":"n2","reading_order":2,"bbox":[100,100,80,80],"target_text":"原文2","uncertainty":{"needs_review":false}}],"metrics":{"unmasked_linf":0,"total_nodes":2,"needs_review_nodes":0,"render_ms":12.4,"bit_exact_unmasked_ratio":1.0}}})";
                    if (echo_edits) {
                        const auto submitted = parse_json(req.substr(hdr_end + 4)).value;
                        if (peer_edit.exchange(false)) {
                            auto changed = parse_json(stored_page).value;
                            changed.find("dom")->find("nodes")->as_array()[0].set("target_text", "peer edit");
                            changed.set("revision", std::to_string(++revision));
                            stored_page = changed.dump();
                        }
                        if (submitted.get_string("base_revision") != std::to_string(revision)) {
                            status_line = "HTTP/1.1 409 Conflict";
                            body = R"({"code":"page_conflict","error":"Page changed elsewhere"})";
                        } else if (reject_edit) {
                            status_line = "HTTP/1.1 503 Unavailable";
                            body = R"({"error":"renderer unavailable"})";
                        } else {
                            auto saved = parse_json(body).value;
                            saved.set("dom", submitted.at("dom"));
                            if (omit_translation.exchange(false))
                                saved.find("dom")->find("nodes")->as_array()[6].set("target_text", "");
                            saved.set("revision", std::to_string(++revision));
                            body = stored_page = saved.dump();
                        }
                    }
                } else if (req.find("GET /api/v1/works/22/personas") == 0u) {
                    body = R"({"characters":[],"relations":[],"glossary":[]})";
                } else if (req.find("GET /api/v1/works") == 0u) {
                    body = R"({"works":[{"id":22,"title":"Live Job Work","page_count":2,"cover_page_id":701,"review_count":1,"reviewed_count":1}]})";
                } else if (req.find("GET /api/v1/stats") == 0u) {
                    body = R"({"works":1,"pages":2,"needs_review":1})";
                } else if (req.find("GET /api/v1/jobs") == 0u) {
                    body = R"({"version":1,"jobs":[],"active":null})";
                } else if (req.find("GET /api/v1/sources") == 0u) {
                    body = R"({"sources":[]})";
                } else if (req.find("GET /api/v1/setup/status") == 0u) {
                    body = R"({"ready":true,"runtime_ready":true,"models_ready":true})";
                }
                const std::string resp =
                    status_line + "\r\nContent-Type: application/json\r\nContent-Length: " +
                    std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
                if ((hold_preview && req.starts_with("POST /api/v1/pages/701/preview ")) ||
                    (hold_vision && req.starts_with("POST /api/v1/pages/701/translate-box ")) ||
                    (hold_reads && (req.starts_with("GET /api/v1/pages/701/clean ") ||
                                   req.starts_with("GET /api/v1/pages/702/dom ") || req.starts_with("POST /api/v1/pages/701/rerender ")))) {
                    held.emplace_back(client, resp);
                    ++held_reads;
                    continue;
                }
                send(client, resp.data(), static_cast<int>(resp.size()), 0);
                closesocket(client);
            }
            for (auto& pending : held) closesocket(pending.first);
            closesocket(listen_sock);
        });

        constexpr uint32_t kLiveW = 1440u;
        constexpr uint32_t kLiveH = 1100u;
        const etch::Vec2 live_vp{static_cast<float>(kLiveW), static_cast<float>(kLiveH)};

        LaunchOptions live_opts;
        live_opts.demo_mode = false;
        live_opts.server_url = "http://127.0.0.1:" + std::to_string(port);
        live_opts.width = kLiveW;
        live_opts.height = kLiveH;

        StudioApp live_app;
        live_app.init(ctx, nullptr, live_opts);
        auto step_live = [&](etch::Vec2 ptr = {NAN, NAN}, bool down = false) {
            etch::begin_frame(ctx, {
                .viewport_w = kLiveW,
                .viewport_h = kLiveH,
                .dt_seconds = 1.0f / 60.0f,
                .pointer_pos = ptr,
                .pointer_down = down,
            });
            live_app.tick_and_render(1.0f / 60.0f, live_vp);
            etch::end_frame(ctx);
        };
        auto click_element = [&](uint32_t elem_id) {
            step_live();
            const etch::Rect b = etch::element_bounds(elem_id);
            CHECK(b.w > 10.0f && b.h > 10.0f);
            const etch::Vec2 center{b.x + b.w * 0.5f, b.y + b.h * 0.5f};
            step_live(center, false);
            step_live(center, true);
            step_live(center, false);
        };

        // Drain initial startup bootstrap -> auto-selects work 22 -> fetches pages -> loads page 701
        const auto boot_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(4);
        while ((!live_app.state().active_dom.has_value() || live_app.state().pages.empty()) &&
               std::chrono::steady_clock::now() < boot_deadline) {
            step_live();
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        step_live();
        CHECK(live_app.state().active_dom.has_value());
        CHECK(live_app.state().selected_page_id == 701);
        CHECK(live_app.state().pages[0].needs_review);
        CHECK(live_app.state().works[0].review_count == 1);
        CHECK(live_app.state().stats.needs_review == 1);
        CHECK(etch::automation_assert_node(ctx, {.label_contains = etch::str_lit("标记已审")}));

        // 8a. Click "标记已审" with clean draft -> fast /review path (zero /rerender), immediate optimistic sync, UI flips to "已审核"
        click_element(etch::id("prismt_btn_mark_rev"));
        CHECK(live_app.state().active_dom->summary.status == "reviewed");
        CHECK(!live_app.state().active_dom->summary.needs_review);
        CHECK(live_app.state().active_dom->metrics.needs_review_nodes == 0);
        CHECK(live_app.state().pages[0].status == "reviewed");
        CHECK(!live_app.state().pages[0].needs_review);
        CHECK(live_app.state().works[0].review_count == 0);
        CHECK(live_app.state().works[0].reviewed_count == 2);
        CHECK(live_app.state().stats.needs_review == 0);

        const auto rev_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while ((review_hits.load() < 1 || live_app.state().writing_page()) &&
               std::chrono::steady_clock::now() < rev_deadline) {
            step_live();
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        step_live();
        CHECK(review_hits.load() == 1);
        CHECK(rerender_hits.load() == 0);
        CHECK(etch::automation_assert_node(ctx, {.label_contains = etch::str_lit("已审核")}));

        // 8b. Reset page 701 to needs_review=true with NO selected node (selected_node_idx = -1) -> clicking "标记已审" STILL uses fast /review!
        live_app.state().selected_node_idx = -1;
        {
            PageSummary unrev = live_app.state().active_dom->summary;
            unrev.status = "translated";
            unrev.needs_review = true;
            live_app.state().sync_page_summary_into_catalog(unrev);
            live_app.state().active_dom->metrics.needs_review_nodes = 1;
            live_app.state().node_draft.dirty = false;
        }
        click_element(etch::id("prismt_btn_mark_rev"));
        const auto rev2_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while ((review_hits.load() < 2 || live_app.state().writing_page()) &&
               std::chrono::steady_clock::now() < rev2_deadline) {
            step_live();
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(review_hits.load() == 2);
        CHECK(rerender_hits.load() == 0);

        // 8c. Dirty draft + click "标记已审" -> takes full /rerender path (NOT /review)
        live_app.state().selected_node_idx = 0;
        step_live();
        copy_str_to_buf("改稿后", live_app.state().node_draft.target_text.data(), live_app.state().node_draft.target_text.size());
        live_app.state().node_draft.dirty = true;
        click_element(etch::id("prismt_btn_mark_rev"));
        const auto rerender_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while ((rerender_hits.load() < 1 || live_app.state().writing_page()) &&
               std::chrono::steady_clock::now() < rerender_deadline) {
            step_live();
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(rerender_hits.load() == 1);
        CHECK(review_hits.load() == 2);

        // 8d. HTTP 500 on /review triggers fetch_page_details + fetch_pages + refresh_bootstrap to revert optimistic state
        {
            PageSummary unrev = live_app.state().active_dom->summary;
            unrev.status = "translated";
            unrev.needs_review = true;
            live_app.state().sync_page_summary_into_catalog(unrev);
            live_app.state().active_dom->metrics.needs_review_nodes = 2;
            live_app.state().node_draft.dirty = false;
        }
        const int dom_before_err = dom_hits.load();
        const int pages_before_err = pages_hits.load();
        const int health_before_err = health_hits.load();
        fail_review.store(true, std::memory_order_release);
        click_element(etch::id("prismt_btn_mark_rev"));
        const auto revert_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while ((dom_hits.load() <= dom_before_err ||
                pages_hits.load() <= pages_before_err ||
                health_hits.load() <= health_before_err ||
                !live_app.state().pages[0].needs_review) &&
               std::chrono::steady_clock::now() < revert_deadline) {
            step_live();
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        step_live();
        fail_review.store(false, std::memory_order_release);
        CHECK(dom_hits.load() > dom_before_err);
        CHECK(pages_hits.load() > pages_before_err);
        CHECK(health_hits.load() > health_before_err);
        CHECK(live_app.state().pages[0].needs_review);
        CHECK(live_app.state().works[0].review_count == 1);

        // 8e. Running job completed_units advancement triggers fetch_pages + refresh_bootstrap
        const int baseline_health = health_hits.load();
        const int baseline_pages = pages_hits.load();

        live_app.state().selected_work_id = 22;
        live_app.state().clear_preview();
        live_app.state().last_active_job_id = "job_multi_22";
        live_app.state().last_active_job_status = "running";
        live_app.state().last_active_job_completed_units = 1;

        {
            DaemonEvent ev;
            ev.ok = true;
            auto& p = ev.payload.emplace<JobFeed>();
            JobSnapshot running;
            p.version = 2;
            running.id = "job_multi_22";
            running.status = "running";
            running.work_id = 22;
            running.total_units = 4;
            running.completed_units = 2;
            p.active_job = running;
            p.jobs = {running};
            live_app.bridge().post_event(std::move(ev));
        }

        const auto sync_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while ((health_hits.load() <= baseline_health || pages_hits.load() <= baseline_pages) &&
               std::chrono::steady_clock::now() < sync_deadline) {
            step_live();
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(live_app.state().last_active_job_completed_units == 2);
        CHECK(health_hits.load() > baseline_health);
        CHECK(pages_hits.load() > baseline_pages);

        // A late poll and a partial bootstrap must not replace a newer job feed or empty the catalog.
        const auto work_count = live_app.state().works.size();
        DaemonEvent late;
        late.ok = true;
        late.payload.emplace<JobFeed>().version = 1;
        live_app.bridge().post_event(std::move(late));
        DaemonEvent partial;
        partial.ok = true;
        auto& refresh = partial.payload.emplace<BootstrapLoadedPayload>();
        refresh.feed.emplace().version = 1;
        live_app.bridge().post_event(std::move(partial));
        step_live();
        CHECK(live_app.state().works.size() == work_count);
        CHECK(live_app.state().last_active_job_completed_units == 2);
        CHECK(live_app.state().active_job && live_app.state().active_job->id == "job_multi_22");

        // Delay the old clean plate and the new editor DOM independently of the new page image.
        auto until = [&](auto ready, std::source_location site = std::source_location::current()) {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(4);
            while (!ready() && std::chrono::steady_clock::now() < deadline) {
                step_live();
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            if (!ready()) {
                const auto& s = live_app.state();
                std::fprintf(stderr, "[FAIL] wait at %u: page=%lld node=%d vision=%u save=%u drafts=%zu reads=%d writes=%d\n",
                             site.line(), static_cast<long long>(s.selected_page_id), s.selected_node_idx,
                             s.vision.request, s.vision.save, s.unsaved_bubbles(701), dom_hits.load(), rerender_hits.load());
                check_impl(false, "expected UI state before timeout", static_cast<int>(site.line()));
            }
        };
        CHECK(clean_hits == 0); // Final needs only the composite.
        CHECK(live_app.state().view_mode == StageViewMode::Final);
        live_app.state().left_tab = LeftDockTab::Pages;
        hold_reads = true;
        live_app.set_view_mode(StageViewMode::CleanZ0);
        until([&] { return held_reads == 1; });
        const auto stale_image_id = live_app.state().page_image_request;
        live_app.set_view_mode(StageViewMode::Final);
        click_element(etch::id_index(etch::id("prismt_page_row"), 702));
        CHECK(live_app.state().selected_page_id == 702);
        CHECK(!live_app.state().active_dom && live_app.state().selected_node_idx == -1);
        until([&] { return held_reads == 2 && live_app.canvas().page_width() == 4 &&
                           !live_app.state().page_image_request; });
        CHECK(!live_app.state().active_dom);
        CHECK(!live_app.canvas().has_layer(PageImageLayer::Clean));
        const auto stale_detail_id = live_app.state().page_detail_request;
        click_element(etch::id_index(etch::id("prismt_page_row"), 701));
        click_element(etch::id_index(etch::id("prismt_page_row"), 702));
        DaemonEvent stale_detail;
        stale_detail.request_id = stale_detail_id;
        stale_detail.ok = true;
        stale_detail.payload.emplace<PageDetailsLoadedPayload>().page_id = 702;
        live_app.bridge().post_event(std::move(stale_detail));
        DaemonEvent stale_image;
        stale_image.request_id = stale_image_id;
        stale_image.error = "obsolete image failure";
        stale_image.payload.emplace<PageImageLoadedPayload>().page_id = 701;
        live_app.bridge().post_event(std::move(stale_image));
        until([&] { return !live_app.state().page_image_request && live_app.canvas().page_width() == 4; });
        CHECK(!live_app.state().active_dom && live_app.state().page_image_error.empty());
        hold_reads = false;
        until([&] { return live_app.state().active_dom && live_app.state().active_dom->summary.id == 702; });
        CHECK(live_app.canvas().page_width() == 4 && !live_app.canvas().has_layer(PageImageLayer::Clean));

        echo_edits = true;
        auto& st = live_app.state();
        auto page = [&](int id) {
            click_element(etch::id_index(etch::id("prismt_page_row"), id));
            until([&] { return st.active_dom && st.active_dom->summary.id == id; });
        };
        auto node = [&](int index) { click_element(etch::id_index(etch::id("prismt_nchip"), index)); };
        auto type = [&](const char* text) {
            CHECK(etch::perform_a11y_action(st.node_draft.input_id(), etch::A11yAction::SetValue,
                                            0, etch::str_cstr(text), ctx));
            step_live();
            CHECK(std::string(st.node_draft.target_text.data()) == text);
        };
        auto commit = [&] {
            etch::begin_frame(ctx, {.viewport_w=kLiveW,.viewport_h=kLiveH,.dt_seconds=1.f/60,
                                    .key_mods=etch::Mod_Primary,.key_pressed_code=SDLK_RETURN});
            live_app.tick_and_render(1.f/60, live_vp);
            etch::end_frame(ctx);
            step_live();
        };
        st.right_tab = RightDockTab::Bubble;
        const int writes_before = rerender_hits.load();
        page(701);
        // A burst of changes schedules one render. Keep its reply in flight while
        // the next gesture changes both tracking and size, then release it late.
        node(0);
        auto& form = st.node_draft;
        const auto saved_texture = live_app.canvas().reader_texture(false).texture;
        const auto old_revision = st.active_dom->revision;
        const auto old_text = st.active_dom->nodes[0].target_text;
        st.active_dom->width = 3; st.active_dom->height = 2; // match the fixture PNG
        hold_preview = true;
        type("first draft");
        for (int k = 1; k <= 12; ++k) {
            form.size_override_px = float(20 + k);
            form.dirty = true;
            step_live();
        }
        CHECK(form.dirty && st.active_dom->nodes[0].style.size_override_px == 0);
        until([&]{ return preview_hits == 1; });
        CHECK(last_size == 32);
        form.size_override_px = 51;
        form.tracking_em = .15f;
        form.leading_em = 1.6f;
        step_live();
        hold_preview = false;
        until([&]{ return preview_hits == 2 && live_app.canvas().has_preview(); });
        CHECK(last_size == 51 && latest_spacing && form.dirty);
        CHECK(etch::automation_assert_node(ctx, {.label_contains = etch::str_lit("缩至 13 px")}));
        CHECK(st.active_dom->revision == old_revision && st.active_dom->nodes[0].target_text == old_text);
        CHECK(live_app.canvas().reader_texture(false).texture == saved_texture && rerender_hits == writes_before);
        click_element(etch::id("preview_compare")); step_live();
        CHECK(etch::automation_assert_node(ctx, {.label_contains = etch::str_lit("看草稿")}));
        click_element(etch::id("preview_compare"));
        fail_preview = true;
        form.size_override_px = 42;
        step_live();
        until([&]{ return preview_hits == 3 && etch::element_bounds(etch::id("preview_retry")).w > 0; });
        CHECK(!live_app.canvas().has_preview() && form.dirty && form.size_override_px == 42);
        click_element(etch::id("preview_retry"));
        until([&]{ return preview_hits == 4 && live_app.canvas().has_preview(); });
        CHECK(last_size == 42 && rerender_hits == writes_before);
        click_element(etch::id("preview_restore_style")); step_live();
        CHECK(form.size_override_px == 0 && form.tracking_em == -1 && form.leading_em == 0);
        CHECK(std::string(form.target_text.data()) == "first draft" && st.unsaved_bubbles(701) == 1);
        hold_preview = true;
        until([&]{ return preview_hits == 5; });
        page(702);
        hold_preview = false;
        step_live();
        CHECK(!live_app.canvas().has_preview() && rerender_hits == writes_before);
        page(701);
        node(1); type("second draft"); node(0);
        CHECK(std::string(st.node_draft.target_text.data()) == "first draft");
        page(702); page(701); node(1);
        CHECK(std::string(st.node_draft.target_text.data()) == "second draft");
        CHECK(st.unsaved_bubbles(701) == 2 && rerender_hits == writes_before);

        const int held_before = held_reads.load();
        hold_reads = true;
        commit();
        until([&] { return held_reads > held_before; });
        type("typed while saving");
        hold_reads = false;
        until([&] { return !st.writing_page(); });
        CHECK(st.selected_node_idx == 1 && std::string(st.node_draft.target_text.data()) == "typed while saving");
        CHECK(st.unsaved_bubbles(701) == 1);
        CHECK(st.active_dom->nodes[0].target_text == "first draft" && st.active_dom->nodes[1].target_text == "second draft");

        reject_edit = true;
        const int details_before = dom_hits.load();
        commit();
        until([&] { return dom_hits > details_before && !st.writing_page() && st.active_dom->nodes[1].target_text == "second draft"; });
        CHECK(st.unsaved_bubbles(701) == 1 && std::string(st.node_draft.target_text.data()) == "typed while saving");
        reject_edit = false;
        commit();
        until([&] { return !st.writing_page() && st.active_dom->nodes[1].target_text == "typed while saving"; });
        CHECK(st.unsaved_bubbles(701) == 0);
        CHECK(rerender_hits == writes_before + 3);
        page(702); page(701);
        CHECK(st.active_dom->nodes[0].target_text == "first draft" && st.active_dom->nodes[1].target_text == "typed while saving");

        node(1); type("my correction"); peer_edit = true;
        commit();
        until([&] { return !st.writing_page() && st.active_dom->nodes[0].target_text == "peer edit"; });
        CHECK(st.unsaved_bubbles(701) == 1 && std::string(st.node_draft.target_text.data()) == "my correction");
        commit();
        until([&] { return !st.writing_page() && !st.unsaved_bubbles(701); });
        page(702); page(701);
        CHECK(st.active_dom->nodes[0].target_text == "peer edit" && st.active_dom->nodes[1].target_text == "my correction");

        // Two saves queued in this window use consecutive acknowledged revisions.
        node(1); type("queued one");
        const int before_queue = held_reads.load();
        hold_reads = true;
        commit();
        until([&] { return held_reads > before_queue; });
        type("queued two"); commit();
        hold_reads = false;
        until([&] { return !st.writing_page() && !st.unsaved_bubbles(701); });
        page(702); page(701);
        CHECK(st.active_dom->nodes[0].target_text == "peer edit" && st.active_dom->nodes[1].target_text == "queued two");

        // A version conflict must retain the OCR source and segment boundaries for manual retry.
        node(1);
        const int old_reads = dom_hits.load();
        const int old_writes = rerender_hits.load();
        peer_edit = true;
        click_element(etch::id("prismt_btn_vision_ocr"));
        until([&] { return dom_hits > old_reads && !st.busy_translate_box() && !st.writing_page() &&
                           st.active_dom->nodes[1].target_text == "queued two"; });
        CHECK(st.unsaved_bubbles(701) == 1);
        CHECK(st.node_draft.baseline.source_text == "Recognized");
        CHECK(std::string(st.node_draft.target_text.data()) == "Vision result");
        commit();
        until([&] { return !st.writing_page() && !st.unsaved_bubbles(701); });
        page(702); page(701); node(1);
        CHECK(rerender_hits == old_writes + 2);
        CHECK(st.active_dom->nodes[0].target_text == "peer edit");
        CHECK(st.active_dom->nodes[1].source_text == "Recognized");
        CHECK(st.active_dom->nodes[1].target_text == "Vision result");
        CHECK(st.active_dom->nodes[1].target_segments.size() == 2);
        CHECK(!st.active_dom->raw_dom.at("nodes").at(1).get_bool("recognition_pending", true));
        no_text = true;
        click_element(etch::id("prismt_btn_vision_ocr"));
        until([&] { return !st.busy_translate_box(); });
        CHECK(st.active_dom->nodes[1].target_text == "Vision result" && rerender_hits == old_writes + 2);
        no_text = false;
        type("manual correction");
        click_element(etch::id("prismt_btn_vision_ocr"));
        until([&] { return !st.busy_translate_box(); });
        CHECK(std::string(st.node_draft.target_text.data()) == "manual correction");
        CHECK(st.unsaved_bubbles(701) == 1 && rerender_hits == old_writes + 2);

        // A partial page opens on a translation. Fill only empty boxes, one acknowledged revision at a time.
        commit();
        until([&] { return !st.writing_page() && !st.unsaved_bubbles(701); });
        auto add_box = [&](int x, bool keep = false) {
            TextNodeView blank;
            blank.bbox = {x, 5, 24, 75};
            blank.reading_order = static_cast<int>(st.active_dom->nodes.size() + 1);
            blank.recognition_pending = true;
            blank.keep_original = keep;
            st.active_dom->add_manual_node(blank);
        };
        add_box(210); add_box(310, true); add_box(410);
        const auto before_fill = rerender_hits.load();
        const auto before_ocr = ocr_hits.load();
        live_app.set_view_mode(StageViewMode::Raw);
        fail_ocr_at = before_ocr + 2;
        fail_composite = true;
        click_element(etch::id("vision_fill"));
        until([&] { return !st.busy_translate_box() && !st.writing_page() && !st.page_image_request; });
        CHECK(st.view_mode == StageViewMode::Final && live_app.canvas().has_layer(PageImageLayer::Composite));
        CHECK(!fail_composite && st.page_image_error.empty());
        CHECK(st.selected_node_idx == 4 && rerender_hits == before_fill + 1 && ocr_hits == before_ocr + 2);
        CHECK(st.active_dom->nodes.size() == 5);
        if (st.active_dom->nodes.size() == 5) {
            CHECK(st.active_dom->nodes[0].target_text == "peer edit");
            CHECK(st.active_dom->nodes[1].target_text == "manual correction");
            CHECK(st.active_dom->nodes[2].target_text == "Vision result");
            CHECK(st.active_dom->nodes[3].keep_original && st.active_dom->nodes[3].target_text.empty());
            CHECK(st.active_dom->nodes[4].target_text.empty());
            click_element(etch::id("vision_fill"));
            until([&] { return !st.busy_translate_box() && !st.writing_page(); });
            CHECK(rerender_hits == before_fill + 2 && ocr_hits == before_ocr + 3);
            CHECK(st.active_dom->nodes[4].target_text == "Vision result");
        }
        // Cancel after the current box and keep a later edit while its save is in flight.
        add_box(510); add_box(610);
        const auto held_at = held_reads.load();
        hold_reads = true;
        click_element(etch::id("vision_fill"));
        until([&] { return held_reads > held_at; });
        click_element(etch::id("vision_stop"));
        type("typed during OCR save");
        hold_reads = false;
        until([&] { return !st.busy_translate_box() && !st.writing_page(); });
        CHECK(std::string(st.node_draft.target_text.data()) == "typed during OCR save");
        CHECK(st.unsaved_bubbles(701) == 1 && ocr_hits == before_ocr + 4);
        commit();
        until([&] { return !st.writing_page() && !st.unsaved_bubbles(701); });
        add_box(710);
        node(7);
        reject_edit = true;
        const auto before_load = dom_hits.load();
        click_element(etch::id("prismt_btn_vision_ocr"));
        until([&] { return dom_hits > before_load && !st.writing_page() && !st.busy_translate_box() &&
                           st.active_dom->nodes.back().target_text.empty(); });
        CHECK(st.selected_node_idx == 7 && st.unsaved_bubbles(701) == 1);
        CHECK(std::string(st.node_draft.target_text.data()) == "Vision result");
        reject_edit = false;
        commit();
        until([&] { return !st.writing_page() && !st.unsaved_bubbles(701); });
        page(702); page(701);
        CHECK(st.active_dom->nodes.size() == 8 && st.active_dom->nodes.back().target_text == "Vision result");

        // A malformed success receipt must leave the draft available for explicit retry.
        node(6);
        const int before_receipt = dom_hits.load();
        omit_translation = true;
        click_element(etch::id("vision_fill"));
        until([&] { return dom_hits > before_receipt && !st.busy_translate_box() && !st.writing_page() &&
                           st.active_dom->nodes[6].target_text.empty(); });
        CHECK(st.unsaved_bubbles(701) == 1 && st.selected_node_idx == 6);
        CHECK(std::string(st.node_draft.target_text.data()) == "Vision result");
        commit();
        until([&] { return !st.writing_page() && !st.unsaved_bubbles(701); });
        CHECK(st.active_dom->nodes[6].target_text == "Vision result");

        // A stalled vision provider must not block navigation or write into a later selection.
        const int before_slow = ocr_hits.load();
        const int writes_before_switch = rerender_hits.load();
        hold_vision = true;
        click_element(etch::id("prismt_btn_vision_ocr"));
        until([&] { return ocr_hits > before_slow; });
        page(702);
        CHECK(!st.busy_translate_box());
        hold_vision = false;
        page(701);
        CHECK(rerender_hits == writes_before_switch);
        click_element(etch::id("workspace_read"));
        click_element(etch::id("shelf_read"));
        until([&] { return live_app.reader().active; });
        click_element(etch::id("reader_next"));
        CHECK(live_app.reader().index == 1);
        click_element(etch::id("reader_edit_current"));
        until([&] { return st.page == StudioPage::Translate && st.active_dom && st.active_dom->summary.id == 702; });
        CHECK(st.view_mode == StageViewMode::Final && !live_app.reader().active);
        click_element(etch::id("workspace_read"));
        click_element(etch::id_index(etch::id("shelf_edit"), 22));
        until([&] { return st.page == StudioPage::Translate && st.active_dom && st.active_dom->summary.id == 701; });

        live_app.shutdown();
        stop_srv.store(true, std::memory_order_release);
        srv.join();
        WSACleanup();
    }
#endif

    etch::destroy_context(ctx);
    etch::set_current_context(nullptr);
}

void test_shelf_layout_and_progress() {
    using namespace prismt;
    auto* ctx = etch::create_context({.headless = true, .respect_reduced_motion = true});
    CHECK(ctx != nullptr);
    if (!ctx) return;
    StudioApp app;
    LaunchOptions options;
    options.demo_mode = true;
    options.initial_page = StudioPage::Read;
    app.init(ctx, nullptr, options);
    auto& state = app.state();
    state.reading.bookmarks[1] = 9;
    for (int i = 4; i <= 160; ++i) {
        auto copy = state.works[size_t(i) % 3];
        copy.id = i;
        if (i == 4) copy.title = std::string(220, 'W');
        state.works.push_back(std::move(copy));
    }
    auto step = [&](etch::Vec2 ptr = {NAN, NAN}, bool down = false) {
        etch::begin_frame(ctx, {.viewport_w = 1024, .viewport_h = 640, .dt_seconds = 1.f / 60,
                                .pointer_pos = ptr, .pointer_down = down});
        app.tick_and_render(1.f / 60, {1024, 640});
        etch::end_frame(ctx);
    };
    auto click = [&](uint32_t id) {
        const auto b = etch::element_bounds(id);
        CHECK(b.w > 0 && b.h > 0);
        const etch::Vec2 point{b.x + b.w / 2, b.y + b.h / 2};
        step(point); step(point, true); step(point); step();
    };
    const auto book = [](int i) { return etch::id_index(etch::id("shelf_work"), uint32_t(i)); };
    for (int i = 0; i < 5; ++i) step();
    auto first = etch::element_bounds(book(1));
    auto fourth = etch::element_bounds(book(4));
    auto fifth = etch::element_bounds(book(5));
    CHECK(first.w >= 200 && first.h > 280 && first.y + first.h < 640);
    CHECK(fourth.x + fourth.w <= 1024 && fourth.y == first.y);
    CHECK(fifth.y > first.y + first.h && etch::element_bounds(book(160)).w == 0);
    CHECK(etch::render_headless_png(ctx, 1024, 640, build_artifact_path("shelf-check.png").c_str(), app.palette().canvas));
    click(etch::id("shelf_layout"));
    CHECK(state.reading.compact_list && etch::element_bounds(book(1)).h < first.h);
    click(etch::id("shelf_layout"));
    CHECK(!state.reading.compact_list && state.reading.bookmarks.at(1) == 9);
    etch::begin_frame(ctx, {.viewport_w = 1024, .viewport_h = 640, .dt_seconds = 1.f / 60});
    etch::set_virtual_list_scroll_offset(etch::id("reading_books"), 3500);
    app.tick_and_render(1.f / 60, {1024, 640});
    etch::end_frame(ctx);
    step(); step();
    CHECK(etch::element_bounds(book(1)).w == 0);
    app.shutdown();
    etch::destroy_context(ctx);
    etch::set_current_context(nullptr);
}

void test_settings_modal_tabs_and_controls() {
    using namespace prismt;

    etch::Context* ctx = etch::create_context({
        .max_prims_per_frame = 4096u,
        .headless = true,
        .respect_reduced_motion = true,
    });
    CHECK(ctx != nullptr);
    if (!ctx) return;

    constexpr uint32_t kW = 1440u;
    constexpr uint32_t kH = 900u;
    const etch::Vec2 vp{static_cast<float>(kW), static_cast<float>(kH)};

    LaunchOptions opts;
    opts.demo_mode = true;
    opts.initial_modal = ActiveModal::Settings;
    opts.width = kW;
    opts.height = kH;

    StudioApp app;
    app.init(ctx, nullptr, opts);

    auto step = [&](etch::Vec2 ptr = {NAN, NAN}, bool down = false) {
        etch::begin_frame(ctx, {
            .viewport_w = kW,
            .viewport_h = kH,
            .dt_seconds = 1.0f / 60.0f,
            .pointer_pos = ptr,
            .pointer_down = down,
        });
        app.tick_and_render(1.0f / 60.0f, vp);
        etch::end_frame(ctx);
    };
    auto click_id = [&](uint32_t elem_id) {
        step();
        const etch::Rect b = etch::element_bounds(elem_id);
        CHECK(b.w > 8.0f && b.h > 8.0f);
        const etch::Vec2 center{b.x + b.w * 0.5f, b.y + b.h * 0.5f};
        step(center, false);
        step(center, true);
        step(center, false);
        step();
    };

    for (int i = 0; i < 16; ++i) step();
    CHECK(app.state().active_modal == ActiveModal::Settings);
    CHECK(app.state().settings_draft.active_tab == SettingsTab::Model);
    CHECK(etch::element_bounds(etch::id("prismt_set_llm_url")).w > 100.0f);
    CHECK(etch::element_bounds(etch::id("prismt_set_preserve_art")).h > 10.0f);

    auto& settings = app.state().settings_draft;
    CHECK(etch::element_bounds(etch::id("models_fetch")).w > 60);
    auto send_ids = [&](uint32_t request) {
        DaemonEvent event;
        event.ok = true;
        event.request_id = request;
        event.payload.emplace<ModelsListedPayload>().ids = {"provider/text", "provider/Vision"};
        app.bridge().post_event(std::move(event));
        step();
    };
    settings.catalog.request = 50;
    settings.connection_changed();
    send_ids(50);
    CHECK(!settings.catalog.loaded);
    settings.catalog.request = 51;
    send_ids(51);
    CHECK(settings.catalog.open && settings.catalog.ids.size() == 2);
    step();
    copy_str_to_buf("vision", settings.catalog.query, sizeof(settings.catalog.query));
    settings.catalog.indexed = false;
    step();
    CHECK(settings.catalog.matches.size() == 1);
    click_id(etch::id_index(etch::id("model_option"), 1));
    CHECK(!settings.catalog.open && std::string_view(settings.llm_model) == "provider/Vision");
    settings.preset_idx = 0;
    CHECK(settings.build_payload().get_string("preset_model") == "gpt-4.1-mini");
    CHECK(settings.build_payload().get_string("llm_model") == "provider/Vision");

    // Tab 1: Performance & Concurrency
    click_id(etch::id("prismt_set_nav_perf"));
    CHECK(app.state().settings_draft.active_tab == SettingsTab::Performance);
    CHECK(etch::element_bounds(etch::id("prismt_conc_inc")).w > 10.0f);
    CHECK(etch::element_bounds(etch::id("prismt_llm_conc_inc")).w > 10.0f);
    CHECK(etch::element_bounds(etch::id("prismt_set_batch")).w > 100.0f);
    CHECK(etch::element_bounds(etch::id("prismt_set_timeout")).w > 100.0f);
    const int before_llm_conc = app.state().settings_draft.llm_max_concurrency;
    click_id(etch::id("prismt_llm_conc_inc"));
    CHECK(app.state().settings_draft.llm_max_concurrency == before_llm_conc + 1);
    click_id(etch::id_index(etch::id("prismt_set_timeout_pre"), 2u)); // 300s
    CHECK(app.state().settings_draft.timeout_s == 300);

    // Tab 2: Appearance & General
    click_id(etch::id("prismt_set_nav_general"));
    CHECK(app.state().settings_draft.active_tab == SettingsTab::General);
    CHECK(etch::element_bounds(etch::id("prismt_set_lang_zh")).w > 30.0f);
    CHECK(etch::element_bounds(etch::id("prismt_set_lang")).w > 100.0f);
    click_id(etch::id_index(etch::id("prismt_set_tlang_pre"), 1u)); // en
    CHECK(std::string_view(app.state().settings_draft.target_lang) == "en");

    // Tab 3: Network & Service (proxy + service URL always visible)
    click_id(etch::id("prismt_set_nav_network"));
    CHECK(app.state().settings_draft.active_tab == SettingsTab::Network);
    CHECK(etch::element_bounds(etch::id("prismt_set_proxy")).w > 100.0f);
    CHECK(etch::element_bounds(etch::id("prismt_set_url")).w > 100.0f);
    CHECK(etch::element_bounds(etch::id("prismt_set_reconn")).w > 60.0f);

    // Back to Tab 0: Model
    click_id(etch::id("prismt_set_nav_model"));
    CHECK(app.state().settings_draft.active_tab == SettingsTab::Model);

    app.shutdown();
    etch::destroy_context(ctx);
    etch::set_current_context(nullptr);
}

#ifdef _WIN32
struct JsonLoopback {
    uint16_t port = 0;
    std::vector<std::string> requests;
    std::thread worker;

    explicit JsonLoopback(std::vector<std::string> responses, bool raw_http = false, bool barrier = false) {
        WSADATA wsa = {};
        CHECK(WSAStartup(MAKEWORD(2, 2), &wsa) == 0);
        SOCKET listen_sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        CHECK(listen_sock != INVALID_SOCKET);
        if (listen_sock == INVALID_SOCKET) {
            return;
        }

        sockaddr_in addr = {};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        CHECK(bind(listen_sock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
        CHECK(listen(listen_sock, 4) == 0);
        sockaddr_in bound = {};
        int bound_len = sizeof(bound);
        CHECK(getsockname(listen_sock, reinterpret_cast<sockaddr*>(&bound), &bound_len) == 0);
        port = ntohs(bound.sin_port);

        worker = std::thread([this, listen_sock, raw_http, barrier, responses = std::move(responses)]() {
            SOCKET held = INVALID_SOCKET;
            std::string held_resp;
            for (const auto& body : responses) {
                fd_set readable;
                FD_ZERO(&readable);
                FD_SET(listen_sock, &readable);
                timeval timeout{5, 0};
                if (select(0, &readable, nullptr, nullptr, &timeout) <= 0)
                    break;
                SOCKET client = accept(listen_sock, nullptr, nullptr);
                if (client == INVALID_SOCKET)
                    break;
                std::string req;
                char buf[4096];
                size_t content_len = 0u;
                size_t hdr_end = std::string::npos;
                for (;;) {
                    const int n = recv(client, buf, sizeof(buf), 0);
                    if (n <= 0)
                        break;
                    req.append(buf, static_cast<size_t>(n));
                    if (hdr_end == std::string::npos) {
                        hdr_end = req.find("\r\n\r\n");
                        if (hdr_end != std::string::npos) {
                            const size_t cl_pos = req.find("Content-Length:");
                            if (cl_pos != std::string::npos && cl_pos < hdr_end) {
                                content_len = static_cast<size_t>(std::strtoull(req.c_str() + cl_pos + 15, nullptr, 10));
                            }
                        }
                    }
                    if (hdr_end != std::string::npos && req.size() >= hdr_end + 4u + content_len) {
                        break;
                    }
                }
                requests.push_back(std::move(req));
                const std::string content_type = body.starts_with("\x89PNG") ? "image/png" : "application/json";
                const std::string resp = raw_http ? body :
                    "HTTP/1.1 200 OK\r\nContent-Type: " + content_type + "\r\nContent-Length: " +
                    std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
                if (barrier && requests.size() == 1) {
                    held = client;
                    held_resp = resp;
                    continue;
                }
                size_t sent = 0;
                while (sent < resp.size()) {
                    const int n = send(client, resp.data() + sent, static_cast<int>(resp.size() - sent), 0);
                    if (n <= 0)
                        break;
                    sent += static_cast<size_t>(n);
                }
                closesocket(client);
            }
            if (held != INVALID_SOCKET) {
                send(held, held_resp.data(), int(held_resp.size()), 0);
                closesocket(held);
            }
            closesocket(listen_sock);
        });
    }
    std::string url() const { return "http://127.0.0.1:" + std::to_string(port); }
    void finish() { if (worker.joinable()) worker.join(); }
    ~JsonLoopback() { finish(); WSACleanup(); }
};

void test_model_discovery_bridge() {
    using namespace prismt;
    JsonLoopback server({R"({"models":["vision/a","text/b"]})", R"({"other":[]})"});
    DaemonBridge bridge(server.url(), "test-token");
    bridge.start(nullptr, false);
    JsonValue draft = JsonValue::object();
    draft.set("llm_base_url", "https://example.invalid/v1");
    const auto first = bridge.list_models(draft);
    bridge.list_models(draft);
    server.finish();
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (bridge.pending_events() < 2 && std::chrono::steady_clock::now() < until)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    auto events = bridge.poll_events();
    bridge.stop();
    CHECK(server.requests.size() == 2 && server.requests.front().starts_with("POST /api/v1/settings/models "));
    CHECK(events.size() == 2);
    if (events.size() == 2) {
        CHECK(events[0].ok && events[0].request_id == first && !events[1].ok);
        auto* models = std::get_if<ModelsListedPayload>(&events[0].payload);
        CHECK(models && models->ids.size() == 2 && models->ids.front() == "vision/a");
    }
}

void test_endpoint_switch_discards_old_work() {
    using namespace prismt;
    JsonLoopback next({R"({"version":3,"jobs":[],"active":null})"});
    DaemonBridge bridge("http://127.0.0.1:1", "original");
    bridge.delete_work(23);
    bridge.set_endpoint(next.url(), "new-token");
    bridge.start(nullptr, false);
    bridge.fetch_jobs();
    next.finish();
    bridge.stop();
    CHECK(next.requests.size() == 1);
    if (!next.requests.empty()) {
        CHECK(next.requests.front().starts_with("GET /api/v1/jobs "));
        CHECK(next.requests.front().find("original") == std::string::npos);
    }
    DaemonBridge replies;
    replies.post_event(DaemonEvent{});
    replies.set_endpoint(next.url(), "new-token");
    const auto id = replies.post_event(DaemonEvent{});
    const auto events = replies.poll_events();
    CHECK(events.size() == 1 && events.front().request_id == id);
}

void test_export_files_and_partial_work() {
    using namespace prismt;
    // Keep the supplied bytes opaque. The export transport must retain them exactly.
    const std::string png = std::string("\x89PNG\r\n\x1a\n", 8) + std::string(180000, 'x');
    const auto wire = [](const char* status, const std::string& data, const std::string& extra = "") {
        return "HTTP/1.1 " + std::string(status) + "\r\nConnection: close\r\n" + extra +
               "Content-Length: " + std::to_string(data.size()) + "\r\n\r\n" + data;
    };
    const std::string zip("PK\3\4archive", 11);
    JsonLoopback fixture({
        wire("200 OK", R"({"pages":[{"id":41,"work_id":4,"filename":"one.jpg"},{"id":42,"work_id":4,"filename":"two.jpg"},{"id":43,"work_id":4,"filename":"three.jpg"},{"id":44,"work_id":4,"filename":"four.jpg"}]})"),
        wire("200 OK", png), wire("409 Conflict", R"({"code":"page_incomplete","error":"not finished"})"),
        wire("503 Unavailable", R"({"code":"upstream_error","error":"interrupted"})"), wire("200 OK", png),
        "HTTP/1.1 200 OK\r\nContent-Length: 10000\r\nConnection: close\r\n\r\n" + png.substr(0,32),
        wire("200 OK","<html>error</html>"),
        wire("200 OK",zip,"X-Prism-Skipped-Pages: 1\r\nX-Prism-Exported-Pages: 3\r\nX-Prism-Archive-Entries: 5\r\n")
    }, true);
    const auto dir = std::filesystem::temp_directory_path() / ("prism-export-test-" + std::to_string(fixture.port) +
                                                               "-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    CHECK(std::filesystem::create_directory(dir));
    const auto path = [](const std::filesystem::path& p) { const auto u=p.u8string(); return std::string(u.begin(),u.end()); };
    const auto bytes = [](const std::filesystem::path& p) {
        std::ifstream in(p,std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), {});
    };
    const auto original = dir / "prior.png";
    { std::ofstream file(original,std::ios::binary); file << "existing result"; }
    DaemonBridge bridge(fixture.url());
    bridge.start(nullptr,false);
    bridge.batch_export_work_pngs(4,path(dir));
    bridge.export_file("/cut",path(original),"PNG");
    bridge.export_file("/wrong-format",path(original),"PNG");
    bridge.export_file("/book",path(dir/"work.cbz"),"CBZ");
    std::vector<DaemonEvent> got;
    const auto end = std::chrono::steady_clock::now()+std::chrono::seconds(12);
    while (got.size()<4 && std::chrono::steady_clock::now()<end) {
        for (auto& event:bridge.poll_events(8)) got.push_back(std::move(event));
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    bridge.stop(); fixture.finish();
    CHECK(got.size()==4 && fixture.requests.size()==8);
    if (got.size()==4) {
        const auto& batch=std::get<BatchExportedPayload>(got[0].payload);
        CHECK(!got[0].ok && batch.exported_count==2 && batch.skipped_count==1 && batch.failed_count==1);
        CHECK(got[0].error.find("three.jpg")!=std::string::npos && got[0].error.find("upstream_error")!=std::string::npos);
        CHECK(!got[1].ok && !got[2].ok && got[3].ok);
        const auto& cbz=std::get<FileExportedPayload>(got[3].payload);
        CHECK(cbz.exported_pages==3 && cbz.skipped_pages==1 && cbz.archive_entries==5);
    }
    if (!fixture.requests.empty()) CHECK(fixture.requests[0].starts_with("GET /api/v1/pages?work_id=4 HTTP/"));
    CHECK(bytes(dir/"001_one.png")==png && bytes(dir/"004_four.png")==png);
    CHECK(bytes(original)=="existing result" && bytes(dir/"work.cbz")==zip);
    CHECK(std::distance(std::filesystem::directory_iterator(dir),std::filesystem::directory_iterator{})==4);
    for (const char* filename:{"001_one.png","004_four.png","prior.png","work.cbz"}) std::filesystem::remove(dir/filename);
    std::error_code cleanup;
    CHECK(std::filesystem::remove(dir, cleanup));
}

void test_daemon_bridge_setup_mirror_and_cancel() {
    using namespace prismt;

    JsonLoopback fixture({
        R"({"ready":false,"runtime_ready":false,"models_ready":false,"installing":true,"stage":"runtime","message":"已写入 1.03 GB · 2.4 MB/s · 已用 04:12","progress":0.42})",
        R"({"ready":false,"runtime_ready":false,"models_ready":false,"installing":false,"stage":"canceled","message":"已取消初始化任务","progress":0.42})"
    });

    DaemonBridge bridge(fixture.url(), "setup_tok_789");
    bridge.start(nullptr, false);

    bridge.start_setup_install("cuda", true, true, "cn");
    bridge.cancel_setup_install();

    std::vector<DaemonEvent> got;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (got.size() < 2u && std::chrono::steady_clock::now() < deadline) {
        auto batch = bridge.poll_events(8u);
        for (auto& e : batch) got.push_back(std::move(e));
        if (got.size() < 2u) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    bridge.stop();
    fixture.finish();
    const auto& captured_reqs = fixture.requests;

    CHECK(captured_reqs.size() == 2u);
    if (captured_reqs.size() == 2u) {
        CHECK(captured_reqs[0].find("POST /api/v1/setup/install ") == 0u);
        CHECK(captured_reqs[0].find("setup_tok_789") != std::string::npos);
        CHECK(captured_reqs[0].find(R"("mirror":"cn")") != std::string::npos);
        const size_t body0_pos = captured_reqs[0].find("\r\n\r\n");
        if (body0_pos != std::string::npos) {
            const auto parsed_body = parse_json(captured_reqs[0].substr(body0_pos + 4u));
            CHECK(parsed_body.ok);
            if (parsed_body.ok) {
                CHECK(parsed_body.value.get_string("profile") == "cuda");
                CHECK(parsed_body.value.get_bool("install_runtime", false));
                CHECK(parsed_body.value.get_bool("download_models", false));
                CHECK(parsed_body.value.get_string("mirror") == "cn");
            }
        }

        CHECK(captured_reqs[1].find("POST /api/v1/setup/cancel ") == 0u);
        CHECK(captured_reqs[1].find("setup_tok_789") != std::string::npos);
        CHECK(captured_reqs[1].find("{}") != std::string::npos);
    }

    CHECK(got.size() == 2u);
    if (got.size() == 2u) {
        const auto* p0 = std::get_if<SetupStatusLoadedPayload>(&got[0].payload);
        CHECK(got[0].ok && p0 != nullptr);
        if (p0) {
            CHECK(p0->from_install_start);
            CHECK(!p0->from_install_cancel);
            CHECK(p0->status.installing);
            CHECK(p0->status.stage == "runtime");
            CHECK(std::fabs(p0->status.progress - 0.42) < 1e-6);
            CHECK(p0->status.message == "已写入 1.03 GB · 2.4 MB/s · 已用 04:12");
        }

        const auto* p1 = std::get_if<SetupStatusLoadedPayload>(&got[1].payload);
        CHECK(got[1].ok && p1 != nullptr);
        if (p1) {
            CHECK(!p1->from_install_start);
            CHECK(p1->from_install_cancel);
            CHECK(!p1->status.installing);
            CHECK(p1->status.stage == "canceled");
            CHECK(p1->status.message == "已取消初始化任务");
        }
    }
}
#endif

#ifdef _WIN32
void test_source_catalog_to_analysis_job() {
    using namespace prismt;
    const std::string catalog = R"({"kind":"comics","source_kind":"json_manifest","title":"Library","comics":[{
            "title":"Ink studies","source_kind":"json_manifest","chapters":[{"title":"Issue two","source_kind":"json_manifest",
            "pages":[{"index":0,"filename":"cover.png","url":"https://lib.test/9"},
                     {"index":1,"filename":"page.png","url":"https://lib.test/2","headers":{"Referer":"https://lib.test/book"}}]}]}]})";
    const std::string preview_png("\x89\x50\x4e\x47\x0d\x0a\x1a\x0a\x00\x00\x00\x0d\x49\x48\x44\x52\x00\x00\x00\x03\x00\x00\x00\x02\x08\x02\x00\x00\x00\x12\x16\xf1\x4d\x00\x00\x00\x14\x49\x44\x41\x54\x78\x9c\x63\xec\x31\xe2\x62\x00\x03\x26\x08\xc5\xc0\xc0\x00\x00\x0e\xce\x00\xcc\xf8\xcd\xc2\xca\x00\x00\x00\x00\x49\x45\x4e\x44\xae\x42\x60\x82", 77);
    etch::Context* ctx = etch::create_context({.max_prims_per_frame = 4096u, .headless = true, .respect_reduced_motion = true});
    CHECK(ctx != nullptr);
    if (!ctx) return;
    constexpr uint32_t kW=1440, kH=900;
    const etch::Vec2 vp{static_cast<float>(kW), static_cast<float>(kH)};
    LaunchOptions opts;
    opts.demo_mode = true;
    opts.width = kW;
    opts.height = kH;
    StudioApp app;
    app.init(ctx, nullptr, opts);
    JsonLoopback fixture({
        R"({"kind":"comics","source_kind":"plugin","title":"Search","comics":[{"id":"book-id","title":"Atlas","source_kind":"plugin"}]})",
        R"({"kind":"chapters","source_kind":"plugin","title":"Atlas","chapters":[],"next_offset":96})",
        R"({"kind":"chapters","source_kind":"plugin","title":"Atlas","chapters":[]})",
        R"({"id":41,"name":"Shelf","kind":"direct_urls","base_url":"https://lib.test/catalog","default_profile":"comic_ltr"})",
        catalog, catalog, preview_png, preview_png, preview_png,
        R"({"job":{"id":"source-import","status":"queued","work_title":"Ink studies","chapter_title":"Issue two"}})"
    });
    app.bridge().set_endpoint(fixture.url(), "source-test-token");
    app.bridge().start(ctx, false);
    auto& state = app.state();
    state.demo_mode = false;
    state.headless_mode = true;
    state.daemon_online = true;
    state.health.engine_connected = true;
    state.health.llm_configured = false;
    state.active_job.reset();
    state.page = StudioPage::Read;
    state.reading.tab = ReadingTab::Sources;
    state.works.clear();
    state.sources.clear();
    auto step = [&](etch::Vec2 ptr = {NAN, NAN}, bool down = false, etch::Vec2 scroll = {}) {
        etch::begin_frame(ctx, {
                                   .viewport_w = kW,
                                   .viewport_h = kH,
                                   .dt_seconds = 1.0f / 60.0f,
                                   .pointer_pos = ptr,
                                   .pointer_down = down,
                                   .scroll_delta = scroll,
                               });
        app.tick_and_render(1.0f / 60.0f, vp);
        etch::end_frame(ctx);
    };
    auto click_id = [&](uint32_t elem_id) {
        step();
        const etch::Rect b = etch::element_bounds(elem_id);
        CHECK(b.w > 8.0f && b.h > 8.0f);
        const etch::Vec2 center{b.x + b.w * 0.5f, b.y + b.h * 0.5f};
        step(center, false);
        step(center, true);
        step(center, false);
        step();
    };

    auto& sd = state.source_draft;
    auto wait_for_probe = [&]() {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (sd.probe_request && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            step();
        }
        CHECK(sd.probe_request == 0);
    };
    click_id(etch::id("prismt_src_search"));
    copy_str_to_buf("Local", sd.query, sizeof(sd.query));
    click_id(etch::id("reading_search_go"));
    CHECK(state.reading.query == "Local" && state.reading.groups.empty());
    state.sources = {{.id = 7, .name = "Library", .kind = "plugin"}};
    copy_str_to_buf("Atlas", sd.query, sizeof(sd.query));
    click_id(etch::id("reading_search_go"));
    const auto search_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!state.reading.groups.empty() && state.reading.groups[0].request &&
           std::chrono::steady_clock::now() < search_deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        step();
    }
    CHECK(state.reading.groups.size() == 1 && state.reading.groups[0].size() == 1);
    click_id(etch::id("saved_7", etch::id("group_action")));
    click_id(etch::id_index(etch::id("prismt_src_comic"), 0));
    wait_for_probe();
    click_id(etch::id("prismt_src_next"));
    wait_for_probe();
    CHECK(sd.path.size() == 3);
    for (int page = 0; page < 3; ++page) click_id(etch::id("prismt_src_back"));
    state.sources.clear();
    click_id(etch::id("prismt_src_links"));
    copy_str_to_buf("https://lib.test/catalog", sd.link, sizeof(sd.link));
    click_id(etch::id("prismt_src_bookmark"));
    copy_str_to_buf("Shelf", sd.bookmark_name, sizeof(sd.bookmark_name));
    copy_str_to_buf("Bearer fixture-token", sd.authorization, sizeof(sd.authorization));
    for (size_t i = 0; i < kFormatProfiles.size(); ++i) {
        if (std::string_view(kFormatProfiles[i]) == "comic_ltr") click_id(etch::id_index(etch::id("prismt_src_profile"), static_cast<uint32_t>(i)));
    }
    click_id(etch::id("prismt_src_save"));
    const auto saved_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (sd.save_request && std::chrono::steady_clock::now() < saved_deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        step();
    }
    wait_for_probe();
    CHECK(sd.path.size() == 1 && sd.path.back().source_id == 41);
    CHECK(state.sources.size() == 1 && state.sources.front().headers.empty() && sd.authorization[0] == 0);
    click_id(etch::id("prismt_src_back"));
    click_id(etch::id_index(etch::id("prismt_src_saved"), 41));
    wait_for_probe();
    CHECK(sd.path.size()==1 && sd.path.back().result.comics.size()==1);
    CHECK(etch::element_bounds(etch::id("reading_hub")).w>1000);
    click_id(etch::id_index(etch::id("prismt_src_comic"),0));
    CHECK(sd.path.size()==2 && sd.path.back().result.chapters.size()==1);
    click_id(etch::id_index(etch::id("prismt_src_entry"),0));
    CHECK(sd.path.size()==3 && sd.path.back().result.pages.size()==2);
    click_id(etch::id("prismt_src_back"));
    CHECK(sd.path.size()==2);
    click_id(etch::id_index(etch::id("prismt_src_entry"),0));
    CHECK(std::string(sd.work_title)=="Ink studies");
    CHECK(std::string(sd.chapter_title)=="Issue two");
    CHECK(etch::element_bounds(etch::id("prismt_src_translate")).w==0.0f);
    click_id(etch::id("prismt_src_preview"));
    InlayImageResult thumb = {};
    const auto preview_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!sd.path.empty() && std::chrono::steady_clock::now() < preview_deadline) {
        if (app.inlay_panels().resolve_thumb(sd.path.back().preview_key, &thumb)) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        step();
    }
    CHECK(thumb.width_px == 3 && thumb.height_px == 2 && thumb.texture);
    click_id(etch::id("reader_online"));
    CHECK(app.reader().active && app.reader().online && app.reader().count() == 2);
    const auto read_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    auto loaded = [&]() {
        for (const auto& [_, frame] : app.reader().frames)
            if (frame.tiles.empty())
                return false;
        return app.reader().frames.size() == 2;
    };
    while (!loaded() && std::chrono::steady_clock::now() < read_deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        step();
    }
    CHECK(loaded());
    click_id(etch::id("reader_fit"));
    CHECK(app.reader().fit_width);
    click_id(etch::id("reader_double"));
    CHECK(app.reader().mode == ReaderMode::Spread);
    click_id(etch::id("reader_strip"));
    CHECK(app.reader().mode == ReaderMode::Strip);
    click_id(etch::id("reader_next"));
    CHECK(app.reader().index == 1);
    click_id(etch::id("reader_exit"));
    CHECK(!app.reader().active && app.reader().frames.empty() && sd.path.size()==3);
    click_id(etch::id("read_import_options"));
    click_id(etch::id("prismt_src_analyze"));
    fixture.finish();
    // The socket can close before the worker posts its job-started event.
    const auto job_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (sd.job_request && std::chrono::steady_clock::now() < job_deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        step();
    }
    CHECK(!sd.job_request && state.active_job && state.page == StudioPage::Translate);
    click_id(etch::id("workspace_read"));
    CHECK(state.page == StudioPage::Read);
    CHECK(fixture.requests.size() == 10);
    if (fixture.requests.size() == 10) {
        CHECK(fixture.requests[0].find(R"("source_id":7)") != std::string::npos);
        CHECK(fixture.requests[0].find(R"("action":"search")") != std::string::npos);
        const auto& lookup = fixture.requests[1];
        CHECK(lookup.find(R"("action":"chapters")") != std::string::npos);
        CHECK(lookup.find(R"("id":"book-id")") != std::string::npos);
        CHECK(lookup.find(R"("query")") == std::string::npos);
        CHECK(fixture.requests[2].find(R"("offset":96)") != std::string::npos);
        CHECK(fixture.requests[3].starts_with("POST /api/v1/sources "));
        CHECK(fixture.requests[3].find("Bearer fixture-token") != std::string::npos);
        CHECK(fixture.requests[4].find("Bearer fixture-token") == std::string::npos);
        const auto& probe = fixture.requests[5];
        const auto& preview = fixture.requests[6];
        CHECK(preview.starts_with("POST /api/v1/sources/preview "));
        const auto preview_body = parse_json(preview.substr(preview.find("\r\n\r\n")+4));
        CHECK(preview_body.value.get_int64("source_id") == 41);
        CHECK(preview_body.value.at("page").get_string("url") == "https://lib.test/9");
        for (int n:{7,8}) CHECK(fixture.requests[n].starts_with("POST /api/v1/sources/read "));
        const auto& job = fixture.requests[9];
        CHECK(probe.starts_with("POST /api/v1/sources/probe "));
        CHECK(job.starts_with("POST /api/v1/jobs/source-translate "));
        CHECK(probe.find(R"("source_id":41)")!=std::string::npos);
        const auto payload = parse_json(job.substr(job.find("\r\n\r\n")+4));
        CHECK(payload.ok);
        CHECK(payload.value.get_bool("analyze_only"));
        CHECK(payload.value.get_int("source_id")==41);
        CHECK(payload.value.get_string("work_title")=="Ink studies");
        CHECK(payload.value.get_string("chapter_title")=="Issue two");
        CHECK(payload.value.get_string("format_profile")=="comic_ltr");
        const auto& pages = payload.value.at("pages");
        CHECK(pages.size()==2 && pages.at(size_t{0}).get_string("url")=="https://lib.test/9");
        CHECK(pages.at(size_t{1}).at("headers").get_string("Referer")=="https://lib.test/book");
    }
    DaemonEvent stale;
    stale.ok = true;
    stale.request_id = 0xffffu;
    stale.payload.emplace<SourceProbedPayload>().browse_result.title="Late result";
    app.bridge().post_event(std::move(stale));
    step();
    CHECK(!sd.path.empty() && sd.path.back().label=="Issue two");
    // A JS source can provide a large chapter list directly. Only visible rows
    // should have layout boxes; navigation must keep the source and chapter IDs.
    SourceView plugin;
    plugin.source_id = 77;
    plugin.label = "Plugin";
    plugin.request = JsonValue::object({{"source_id", 77}});
    plugin.result.kind = SourceBrowseKind::Chapters;
    plugin.result.source_kind = "plugin";
    for (int n = 0; n < 5000; ++n)
        plugin.result.chapters.push_back(
            {.id = std::to_string(n), .title = "Chapter " + std::to_string(n), .source_kind = "plugin"});
    sd.path.clear();
    sd.path.push_back(std::move(plugin));
    state.active_job.reset();
    state.page = StudioPage::Read;
    state.reading.tab=ReadingTab::Sources;
    step();
    step();
    CHECK(etch::element_bounds(etch::id_index(etch::id("prismt_src_entry"), 4999)).w == 0);
    // A 4 x 8200 lossless grayscale PNG exercises the boundary between GPU tiles.
    const std::string strip_png(
        "\x89\x50\x4e\x47\x0d\x0a\x1a\x0a\x00\x00\x00\x0d\x49\x48\x44\x52\x00\x00\x00\x04\x00\x00\x20\x08\x08\x00"
        "\x00\x00\x00\x34\xe5\x38\x45\x00\x00\x00\x3e\x49\x44\x41\x54\x78\x9c\xed\xc1\x01\x01\x00\x00\x00\x82\x20"
        "\xff\xaf\x6e\x48\x40\x01\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00"
        "\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\xc0\x8f\x01\xa0\x28\x00\x01\x89"
        "\xf9\x37\x47\x00\x00\x00\x00\x49\x45\x4e\x44\xae\x42\x60\x82",
        119);
    JsonLoopback chapter_api(
        {R"({"kind":"pages","source_kind":"plugin","pages":[{"url":"https://lib.test/first.png"}]})", strip_png});
    app.bridge().set_endpoint(chapter_api.url(), "source-test-token");
    click_id(etch::id_index(etch::id("prismt_src_entry"), 0));
    wait_for_probe();
    click_id(etch::id("reader_online"));
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (app.reader().active && std::chrono::steady_clock::now() < until &&
           (app.reader().frames.empty() || app.reader().frames.begin()->second.request)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        step();
    }
    CHECK(app.reader().mode == ReaderMode::Strip && !app.reader().frames.empty() &&
          app.reader().frames.begin()->second.tiles.size() == 3);
    step({700, 400}, false, {0, -1});
    step();
    CHECK(app.reader().offset > 0);
    click_id(etch::id("reader_exit"));
    chapter_api.finish();
    CHECK(chapter_api.requests.size() == 2);
    if (!chapter_api.requests.empty()) {
        const auto& req = chapter_api.requests[0];
        const auto body = parse_json(req.substr(req.find("\r\n\r\n") + 4)).value;
        CHECK(body.get_int("source_id") == 77 && body.get_string("action") == "pages" &&
              body.get_string("id") == "0");
    }
    CHECK(sd.path.size() == 2 && sd.path.back().chapter_index == 0 && sd.path.back().result.pages.size() == 1);
    // Preview the exact bytes that will be installed. Installation requires a
    // second, explicit click, and does not reopen the original file.
    sd.path.clear();
    sd.show_bookmark = false;
    sd.link[0] = 0;
    state.active_job.reset();
    JsonLoopback extensions({R"({"name":"Tiny","origins":["https://lib.test","https://images.test"]})",
                             R"({"id":99,"name":"Tiny","kind":"plugin","base_url":"https://lib.test/"})",
                             R"({"id":"ABCDE","digest":"example","count":1})", preview_png, "{}"});
    app.bridge().set_endpoint(extensions.url(), "source-test-token");
    const auto temp =
        std::filesystem::temp_directory_path() / ("prism-source-" + std::to_string(extensions.port) + ".js");
    const auto path_utf8 = temp.u8string();
    const std::string path(path_utf8.begin(), path_utf8.end());
    std::ofstream(temp) << "// @name Tiny\n// @origin https://lib.test\n// @origin https://images.test\nconst "
                           "source={home(){},pages(){}};";
    sd.save_request = app.bridge().inspect_plugin(path);
    const auto wait_for_update = [&]() {
        const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (sd.save_request && std::chrono::steady_clock::now() < limit) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            step();
        }
        CHECK(!sd.save_request);
    };
    wait_for_update();
    CHECK(sd.plugin_origins.size() == 2 && !sd.pending_script.empty());
    std::ofstream(temp) << "changed";
    click_id(etch::id("src_js_accept"));
    wait_for_update();
    CHECK(sd.pending_script.empty() && !state.sources.empty() && state.sources.front().id == 99);
    app.open_modal(ActiveModal::ImportTranslate);
    const auto image_path = temp.parent_path() / (temp.stem().string() + ".png");
    std::ofstream(image_path, std::ios::binary).write(preview_png.data(), preview_png.size());
    const auto image_utf8 = image_path.u8string();
    state.import_draft.files = {"translation-only.png"};
    state.file_draft().files = {std::string(image_utf8.begin(), image_utf8.end())};
    step();
    step();
    click_id(etch::id("imp_read"));
    const auto book_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < book_deadline &&
           (app.reader().frames.empty() || app.reader().frames.begin()->second.request)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        step();
    }
    CHECK(app.reader().book == "ABCDE" && app.reader().count() == 1 && !app.reader().frames.empty() &&
          !app.reader().frames.begin()->second.tiles.empty());
    click_id(etch::id("reader_exit"));
    CHECK(state.import_draft.files.size() == 1 && state.import_draft.files[0] == "translation-only.png");
    extensions.finish();
    std::filesystem::remove(temp);
    std::filesystem::remove(image_path);
    CHECK(extensions.requests.size() == 5);
    if (extensions.requests.size() == 5) {
        CHECK(extensions.requests[0].starts_with("POST /api/v1/sources/plugins?inspect=1 "));
        CHECK(extensions.requests[1].starts_with("POST /api/v1/sources/plugins "));
        CHECK(extensions.requests[1].find("const source") != std::string::npos);
        CHECK(extensions.requests[2].starts_with("POST /api/v1/reader/books "));
        CHECK(extensions.requests[3].starts_with("GET /api/v1/reader/books/ABCDE/0 "));
        CHECK(extensions.requests[4].starts_with("DELETE /api/v1/reader/books/ABCDE "));
    }
    // The mock withholds the first response until the second request arrives.
    // A serial implementation cannot complete both within this test's deadline.
    sd.path.clear();
    state.sources.clear();
    state.works.clear();
    state.reading.disabled_sources.clear();
    state.sources = {{.id = 101, .name = "First", .kind = "plugin"}, {.id = 102, .name = "Second", .kind = "opds"}};
    JsonLoopback parallel({R"({"kind":"comics","comics":[{"id":"a","title":"Newest","source_kind":"plugin"}]})",
                           R"({"error":"offline"})"},
                          false, true);
    app.bridge().set_endpoint(parallel.url(), "source-test-token");
    copy_str_to_buf("Parallel", sd.query, sizeof(sd.query));
    const auto original_page = state.selected_page_id;
    click_id(etch::id("reading_search_go"));
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    auto& groups = state.reading.groups;
    while (groups.size() == 2 && (groups[0].request || groups[1].request) &&
           std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        step();
    }
    CHECK(groups.size() == 2 && !groups[0].request && !groups[1].request);
    if (groups.size() == 2) {
        CHECK(groups[0].size() + groups[1].size() == 1);
        CHECK(groups[0].error.empty() != groups[1].error.empty());
    }
    parallel.finish();
    CHECK(parallel.requests.size() == 2);
    if (parallel.requests.size() == 2) {
        const auto combined = parallel.requests[0] + parallel.requests[1];
        CHECK(combined.find(R"("source_id":101)") != std::string::npos);
        CHECK(combined.find(R"("source_id":102)") != std::string::npos);
    }
    if (groups.size() == 2) {
        const int failed = groups[0].error.empty() ? 1 : 0;
        auto& group = groups[failed];
        JsonLoopback retry(
            {R"({"kind":"chapters","chapters":[{"title":"Retry hit","pages":[{"url":"https://lib.test/retry.png"}]}]})",
             preview_png});
        app.bridge().set_endpoint(retry.url(), "source-test-token");
        click_id(etch::id(group.key.c_str(), etch::id("provider_filter")));
        CHECK(state.reading.filter == group.key);
        click_id(etch::id(group.key.c_str(), etch::id("group_action")));
        const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (group.request && std::chrono::steady_clock::now() < limit) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            step();
        }
        CHECK(group.error.empty() && group.size() == 1 && groups[1 - failed].size() == 1);
        click_id(etch::id_index(etch::id(group.key.c_str(), etch::id("search_hit")), 0));
        CHECK(app.reader().active && app.reader().online && app.reader().count() == 1);
        click_id(etch::id("reader_exit"));
        retry.finish();
        CHECK(retry.requests.size() == 2 && retry.requests[0].find("Parallel") != std::string::npos &&
              retry.requests[1].starts_with("POST /api/v1/sources/read "));
        click_id(etch::id("prismt_src_back"));
        click_id(etch::id("prismt_src_back"));
        CHECK(sd.path.empty() && state.reading.filter == group.key);
    }
    click_id(etch::id("workspace_translate"));
    CHECK(state.page == StudioPage::Translate && state.selected_page_id == original_page);
    state.selected_node_idx = 0;
    step();
    CHECK(state.active_dom.has_value());
    if (state.active_dom)
        state.undo_stack.push(*state.active_dom, 0);
    state.node_draft.target_text = {'D', 'r', 'a', 'f', 't', 0};
    state.node_draft.dirty = true;
    click_id(etch::id("workspace_read"));
    CHECK(state.page == StudioPage::Read && state.reading.query == "Parallel" && groups.size() == 2);
    DaemonEvent old;
    old.ok = true;
    old.request_id = 0xffff;
    auto& obsolete = old.payload.emplace<SourceProbedPayload>();
    obsolete.search = true;
    obsolete.browse_result.title = "Obsolete";
    app.bridge().post_event(std::move(old));
    step();
    for (const auto& group : groups)
        CHECK(group.view.result.title != "Obsolete");
    const auto original_work = state.selected_work_id;
    const auto original_count = state.pages.size();
    JsonLoopback shelf(
        {R"({"pages":[{"id":1729,"work_id":42,"filename":"chapter.png","chapter_title":"Other","format_profile":"comic_ltr"}]})",
         preview_png});
    app.bridge().set_endpoint(shelf.url(), "source-test-token");
    state.works.push_back({.id = 42, .title = "Other title", .page_count = 1});
    click_id(etch::id("read_shelf"));
    click_id(etch::id_index(etch::id("shelf_work"), 42));
    const auto until_read = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < until_read &&
           (!app.reader().active || app.reader().frames.empty() || app.reader().frames.begin()->second.request)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        step();
    }
    CHECK(app.reader().active && app.reader().work_id == 42 && app.reader().count() == 1 &&
          app.reader().pages.front().library_id == 1729);
    click_id(etch::id("reader_translate"));
    CHECK(!app.reader().active && state.page == StudioPage::Translate);
    CHECK(state.selected_page_id == original_page && state.selected_work_id == original_work &&
          state.pages.size() == original_count);
    CHECK(state.undo_stack.can_undo() && state.unsaved_bubbles(original_page) == 1 &&
          std::string(state.node_draft.target_text.data()) == "Draft");
    shelf.finish();
    CHECK(shelf.requests.size() == 2 && shelf.requests.front().starts_with("GET /api/v1/pages?work_id=42 "));
    // Exercise the live settings UI against an isolated provider catalog.
    JsonLoopback models({R"({"models":["atlas-chat","atlas-vision","reader-ocr","studio/translate"]})"});
    app.bridge().set_endpoint(models.url(), "model-test-token");
    state.settings_draft.llm_model[0] = 0;
    state.active_modal = ActiveModal::Settings;
    for (int i = 0; i < 12; ++i) step();
    click_id(etch::id("models_fetch"));
    const auto models_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (state.settings_draft.catalog.request && std::chrono::steady_clock::now() < models_deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        step();
    }
    models.finish();
    CHECK(models.requests.size() == 1 && models.requests.front().starts_with("POST /api/v1/settings/models "));
    CHECK(state.settings_draft.catalog.open && state.settings_draft.catalog.ids.size() == 4);
    if (state.settings_draft.catalog.open) {
        step();
        CHECK(etch::render_headless_png(ctx, kW, kH, build_artifact_path("model-selection.png").c_str(), app.palette().canvas));
        click_id(etch::id_index(etch::id("model_option"), 1));
        CHECK(std::string_view(state.settings_draft.llm_model) == "atlas-vision");
    }
    app.shutdown();
    etch::destroy_context(ctx);
    etch::set_current_context(nullptr);
}
#endif

void test_setup_ux_welcome_and_settings_controls() {
    using namespace prismt;

    etch::Context* ctx = etch::create_context({
        .max_prims_per_frame = 4096u,
        .headless = true,
        .respect_reduced_motion = true,
    });
    CHECK(ctx != nullptr);
    if (!ctx) return;

    constexpr uint32_t kW = 1440u;
    constexpr uint32_t kH = 900u;
    const etch::Vec2 vp{static_cast<float>(kW), static_cast<float>(kH)};

    LaunchOptions opts;
    opts.demo_mode = true;
    opts.width = kW;
    opts.height = kH;

    StudioApp app;
    app.init(ctx, nullptr, opts);

    auto step = [&](etch::Vec2 ptr = {NAN, NAN}, bool down = false, etch::Vec2 scroll = {}) {
        etch::begin_frame(ctx, {
            .viewport_w = kW,
            .viewport_h = kH,
            .dt_seconds = 1.0f / 60.0f,
            .pointer_pos = ptr,
            .pointer_down = down,
            .scroll_delta = scroll,
        });
        app.tick_and_render(1.0f / 60.0f, vp);
        etch::end_frame(ctx);
    };
    auto click_id = [&](uint32_t elem_id) {
        step();
        const etch::Rect b = etch::element_bounds(elem_id);
        CHECK(b.w > 8.0f && b.h > 8.0f);
        const etch::Vec2 center{b.x + b.w * 0.5f, b.y + b.h * 0.5f};
        step(center, false);
        step(center, true);
        step(center, false);
        step();
    };

    // Put studio into Welcome + First-Run Setup state (online daemon, setup not ready)
    app.state().demo_mode = false;
    app.state().daemon_online = true;
    app.state().setup_loaded = true;
    app.state().setup_status.ready = false;
    app.state().setup_status.runtime_ready = false;
    app.state().setup_status.models_ready = false;
    app.state().setup_status.installing = false;
    app.state().works.clear();
    app.state().pages.clear();
    app.state().active_dom.reset();
    app.state().selected_work_id = 0;
    app.state().selected_page_id = 0;
    app.canvas().clear_images(ctx);
    CHECK(!app.state().setup_use_cn_mirror);

    // 1. Welcome screen idle: toggle CN mirror chip and verify Start button renders
    step();
    CHECK(etch::element_bounds(etch::id("prismt_wel_setup_go")).w > 40.0f);
    click_id(etch::id("prismt_wel_mirror"));
    CHECK(app.state().setup_use_cn_mirror);

    // 2. Welcome screen installing: progress bar + % + Cancel button without overlap (Zh & En)
    app.state().setup_status.installing = true;
    app.state().setup_was_installing = true;
    app.state().setup_status.progress = 0.64;
    app.state().setup_status.message = "已写入 1.03 GB · 2.4 MB/s · 已用 04:12";
    step();
    const etch::Rect wel_bar = etch::element_bounds(etch::id("prismt_wel_setup_bar"));
    const etch::Rect wel_cancel = etch::element_bounds(etch::id("prismt_wel_setup_cancel"));
    CHECK(wel_bar.w > 40.0f && wel_bar.h >= 5.0f);
    CHECK(wel_cancel.w > 30.0f && wel_cancel.h >= 24.0f);
    CHECK(wel_bar.x + wel_bar.w < wel_cancel.x);
    app.state().setup_status.progress_known = false;
    step();
    CHECK(etch::element_bounds(etch::id("prismt_wel_setup_bar")).w == 0.0f);
    CHECK(etch::element_bounds(etch::id("prismt_wel_setup_cancel")).w > 30.0f);
    app.state().setup_status.progress_known = true;


    // 3. Explicit cancel response event -> clean Info toast (not Error) + canceled hint state
    app.state().toasts.clear();
    {
        DaemonEvent ev;
        ev.ok = true;
        auto& p = ev.payload.emplace<SetupStatusLoadedPayload>();
        p.from_install_cancel = true;
        p.status.ready = false;
        p.status.installing = false;
        p.status.stage = "canceled";
        p.status.message = "用户已取消初始化";
        app.bridge().post_event(std::move(ev));
    }
    step();
    CHECK(!app.state().setup_status.installing);
    CHECK(app.state().setup_status.stage == "canceled");
    CHECK(!app.state().toasts.empty());
    if (!app.state().toasts.empty()) {
        CHECK(app.state().toasts.back().level == ToastLevel::Info);
        CHECK(app.state().toasts.back().title == "已取消初始化");
        CHECK(app.state().toasts.back().detail == "用户已取消初始化");
    }

    // 4. Polling transition prev_installing -> !installing && stage == "canceled" -> clean Info toast (not Error)
    app.state().toasts.clear();
    app.state().setup_status.installing = true;
    app.state().setup_was_installing = true;
    {
        DaemonEvent ev;
        ev.ok = true;
        auto& p = ev.payload.emplace<SetupStatusLoadedPayload>();
        p.from_install_cancel = false;
        p.status.ready = false;
        p.status.installing = false;
        p.status.stage = "canceled";
        p.status.message = "初始化流程已中止";
        p.status.error = "context canceled";
        app.bridge().post_event(std::move(ev));
    }
    step();
    CHECK(!app.state().setup_status.installing);
    CHECK(!app.state().toasts.empty());
    if (!app.state().toasts.empty()) {
        CHECK(app.state().toasts.back().level == ToastLevel::Info);
        CHECK(app.state().toasts.back().title == "已取消初始化");
    }

    // 5. Settings -> Performance Card 3: scroll down into view, toggle CN mirror sync, verify installing row
    app.state().active_modal = ActiveModal::Settings;
    app.state().settings_draft.active_tab = SettingsTab::Performance;
    app.state().setup_status.installing = false;
    app.state().setup_status.error.clear();
    for (int i = 0; i < 12; ++i) step();
    const uint32_t perf_body_id = etch::id_index(etch::id("prismt_set_body"), static_cast<uint32_t>(SettingsTab::Performance));
    const etch::Rect perf_body = etch::element_bounds(perf_body_id);
    CHECK(perf_body.w > 200.0f && perf_body.h > 200.0f);
    const etch::Vec2 perf_mid{perf_body.x + perf_body.w * 0.5f, perf_body.y + perf_body.h * 0.5f};
    for (int i = 0; i < 12; ++i) {
        step(perf_mid, false, {0.0f, -8.0f});
    }
    step(perf_mid, false);
    const etch::Rect mirror_b = etch::element_bounds(etch::id("prismt_set_setup_mirror"));
    CHECK(mirror_b.y >= perf_body.y && mirror_b.y + mirror_b.h <= perf_body.y + perf_body.h);
    CHECK(app.state().setup_use_cn_mirror);
    click_id(etch::id("prismt_set_setup_mirror"));
    CHECK(!app.state().setup_use_cn_mirror);
    CHECK(etch::element_bounds(etch::id("prismt_set_setup_go")).w > 60.0f);

    app.state().setup_status.installing = true;
    app.state().setup_status.progress = 0.78;
    app.state().setup_status.message = "已写入 1.85 GB · 5.1 MB/s · 已用 02:08";
    step();
    const etch::Rect set_bar = etch::element_bounds(etch::id("prismt_set_setup_bar"));
    const etch::Rect set_cancel = etch::element_bounds(etch::id("prismt_set_setup_cancel"));
    CHECK(set_bar.w > 40.0f && set_bar.h >= 5.0f);
    CHECK(set_cancel.w > 40.0f && set_cancel.h >= 24.0f);
    CHECK(set_bar.x + set_bar.w < set_cancel.x);

    app.shutdown();
    etch::destroy_context(ctx);
    etch::set_current_context(nullptr);
}

void test_keep_original_and_font_weight_controls() {
    using namespace prismt;

    CHECK(normalize_font_weight(-10) == 0);
    CHECK(normalize_font_weight(0) == 0);
    CHECK(normalize_font_weight(80) == 0);
    CHECK(normalize_font_weight(99) == 0);
    CHECK(normalize_font_weight(100) == 100);
    CHECK(normalize_font_weight(645) == 640);
    CHECK(normalize_font_weight(650) == 660);
    CHECK(normalize_font_weight(980) == 900);

    const std::string dom_json = R"({
        "summary": {"id": 88, "work_id": 1, "filename": "p1.png", "width": 800, "height": 1200},
        "dom": {
            "width": 800,
            "height": 1200,
            "target_lang": "zh-CN",
            "nodes": [
                {
                    "id": "node_001",
                    "reading_order": 1,
                    "bbox": [40, 50, 120, 80],
                    "source_text": "第13話",
                    "target_text": "第13话",
                    "keep_original": true,
                    "style": {
                        "orientation": "horizontal",
                        "font_category": "gothic_bold",
                        "font_weight": 760,
                        "source_font_size_px": 30.0
                    },
                    "patches": {
                        "clean_z0_png_b64": "KEEP_ME_Z0",
                        "render_fingerprint": "orig_fp"
                    }
                }
            ]
        }
    })";
    const auto parsed = parse_json(dom_json);
    CHECK(parsed.ok);
    PageDomModel model = PageDomModel::parse_from_page_dom_response(parsed.value);
    CHECK(model.nodes.size() == 1u);
    CHECK(model.nodes[0].keep_original == true);
    CHECK(model.nodes[0].style.font_weight == 760);

    NodeDraft draft;
    draft.sync_from(88, 0, model.nodes[0]);
    CHECK(draft.keep_original == true);
    CHECK(draft.font_weight == 760);

    draft.keep_original = false;
    draft.font_weight = 640;
    TextNodeView updated = model.nodes[0];
    { BubbleEdits changes; draft.record_changes(changes); changes.apply_to(updated); }
    CHECK(updated.keep_original == false);
    CHECK(updated.style.font_weight == 640);
    CHECK(model.apply_node_edit(0, updated));

    const JsonValue& raw0 = model.raw_dom.at("nodes").at(0);
    CHECK(raw0.get_bool("keep_original", true) == false);
    CHECK(raw0.at("style").get_int("font_weight", -1) == 640);
    CHECK(raw0.at("patches").get_string("clean_z0_png_b64") == "KEEP_ME_Z0");

    // Auto font_weight (0) round-trip and manual node serialization
    draft.sync_from(88, 0, model.nodes[0]);
    draft.font_weight = 0;
    draft.keep_original = true;
    { BubbleEdits changes; draft.record_changes(changes); changes.apply_to(updated); }
    CHECK(model.apply_node_edit(0, updated));
    CHECK(model.raw_dom.at("nodes").at(0).get_bool("keep_original", false) == true);
    CHECK(model.raw_dom.at("nodes").at(0).at("style").get_int("font_weight", -1) == 0);

    TextNodeView manual;
    manual.id = "manual_keep";
    manual.bbox = {10, 10, 80, 40};
    manual.keep_original = true;
    manual.style.font_weight = 820;
    model.add_manual_node(manual);
    CHECK(model.raw_dom.at("nodes").at(1).get_bool("keep_original", false) == true);
    CHECK(model.raw_dom.at("nodes").at(1).at("style").get_int("font_weight", -1) == 820);

    // Live headless StudioApp UI interaction for keep_original toggle & font_weight Auto reset
    etch::Context* ctx = etch::create_context({
        .max_prims_per_frame = 4096u,
        .headless = true,
        .respect_reduced_motion = false,
    });
    CHECK(ctx != nullptr);
    if (!ctx) return;

    constexpr uint32_t kW = 1440u;
    constexpr uint32_t kH = 900u;
    const etch::Vec2 vp{static_cast<float>(kW), static_cast<float>(kH)};

    LaunchOptions opts;
    opts.demo_mode = true;
    opts.initial_right_tab = RightDockTab::Bubble;
    opts.width = kW;
    opts.height = kH;

    StudioApp app;
    app.init(ctx, nullptr, opts);

    auto step = [&](etch::Vec2 ptr = {NAN, NAN}, bool down = false, uint16_t mods = etch::Mod_None, uint32_t key = 0u) {
        etch::begin_frame(ctx, {
            .viewport_w = kW,
            .viewport_h = kH,
            .dt_seconds = 1.0f / 60.0f,
            .pointer_pos = ptr,
            .pointer_down = down,
            .key_mods = mods,
            .key_pressed_code = key,
        });
        app.tick_and_render(1.0f / 60.0f, vp);
        etch::end_frame(ctx);
    };
    auto click_id = [&](uint32_t elem_id) {
        step();
        const etch::Rect b = etch::element_bounds(elem_id);
        CHECK(b.w > 8.0f && b.h > 8.0f);
        const etch::Vec2 center{b.x + b.w * 0.5f, b.y + b.h * 0.5f};
        step(center, false);
        step(center, true);
        step(center, false);
        step();
    };

    // Start with explicit weight on node 0 so Auto reset chip renders alongside weight slider
    app.state().node_draft.font_weight = 720;
    app.state().node_draft.keep_original = false;
    step();

    const etch::Rect keep_btn = etch::element_bounds(etch::id("prismt_keep_original_tog"));
    const etch::Rect fw_sl = etch::element_bounds(etch::id("prismt_sl_fweight"));
    const etch::Rect fw_auto = etch::element_bounds(etch::id("prismt_fweight_auto"));
    CHECK(keep_btn.w > 60.0f && keep_btn.h >= 22.0f);
    CHECK(fw_sl.w > 60.0f && fw_sl.h >= 22.0f);
    CHECK(fw_auto.w > 24.0f && fw_auto.h >= 20.0f);
    CHECK(fw_sl.x + fw_sl.w <= fw_auto.x + 1.0f);

    // Toggle Keep Original ON and commit via Ctrl+Enter
    click_id(etch::id("prismt_keep_original_tog"));
    CHECK(app.state().node_draft.keep_original == true);
    CHECK(app.state().node_draft.dirty == true);

    step({NAN, NAN}, false, etch::Mod_Primary, SDLK_RETURN);
    step();
    CHECK(app.state().active_dom->nodes[0].keep_original == true);
    CHECK(app.state().active_dom->nodes[0].style.font_weight == 720);
    CHECK(app.state().active_dom->raw_dom.at("nodes").at(0).get_bool("keep_original", false) == true);
    CHECK(app.state().active_dom->raw_dom.at("nodes").at(0).at("style").get_int("font_weight", -1) == 720);

    // Bring the size control into view in the inspector (the preview and save actions stay pinned).
    const auto scroll = etch::id("prismt_bubble_scroll");
    etch::scroll_into_view(scroll, etch::id("prismt_fweight_auto"), 20.f);
    step();
    const auto rail = etch::element_bounds(etch::id("prismt_sl_fsize"));
    CHECK(rail.w > 80);
    step({rail.x + rail.w / 4, rail.y + rail.h - 9}, true);
    const auto grabbed = app.state().node_draft.size_override_px;
    step({rail.x + rail.w / 2, rail.y + rail.h - 9}, true);
    CHECK(grabbed > 0 && app.state().node_draft.size_override_px > grabbed);
    step({rail.x + rail.w / 2, rail.y + rail.h - 9}, false);
    click_id(etch::id("preview_restore_style"));
    CHECK(app.state().node_draft.size_override_px == app.state().active_dom->nodes[0].style.size_override_px);
    click_id(etch::id("prismt_fweight_auto"));
    CHECK(app.state().node_draft.font_weight == 0);
    CHECK(app.state().node_draft.dirty == true);

    step({NAN, NAN}, false, etch::Mod_Primary, SDLK_RETURN);
    step();
    CHECK(app.state().active_dom->nodes[0].style.font_weight == 0);
    CHECK(app.state().active_dom->raw_dom.at("nodes").at(0).at("style").get_int("font_weight", -1) == 0);

    // Free color controls share the draft, and never mutate the saved page before commit.
    etch::scroll_into_view(scroll, etch::id("ink_alpha"), 44.f);
    step(); step();
    const auto original_ink = app.state().active_dom->nodes[0].style.fg_color_rgba;
    auto& draft_color = app.state().node_draft;
    const auto pad = etch::element_bounds(etch::id("ink_sv"));
    CHECK(pad.w > 120 && pad.h > 100);
    step({pad.x + pad.w * .25f, pad.y + pad.h * .3f}, true);
    const auto color_a = draft_color.fg_rgba;
    step({pad.x + pad.w * .75f, pad.y + pad.h * .7f}, true);
    CHECK(draft_color.fg_rgba != color_a && draft_color.dirty);
    step({pad.x + pad.w * .75f, pad.y + pad.h * .7f}, false);
    const auto set_input = [&](uint32_t id, const char* value) {
        CHECK(etch::perform_a11y_action(id, etch::A11yAction::SetValue, 0, etch::str_cstr(value), ctx));
        step(); step();
    };
    const auto fill = etch::id("fill", draft_color.input_id());
    set_input(etch::id("ink_hex", fill), "#118CDD80");
    CHECK(draft_color.fg_rgba == (std::array<int,4>{17,140,221,128}));
    set_input(etch::id("ink_hex", fill), "#NOTHEX");
    CHECK(draft_color.fg_rgba == (std::array<int,4>{17,140,221,128}));
    const auto red = etch::id_index(etch::id("ink_channel", fill), 0);
    set_input(red, "999");
    CHECK(draft_color.fg_rgba[0] == 17);
    set_input(red, "43");
    CHECK(draft_color.fg_rgba[0] == 43);
    etch::scroll_into_view(scroll, etch::id("ink_pin"), 30.f);
    step(); click_id(etch::id("ink_pin"));
    click_id(etch::id("ink_outline"));
    const auto favorite = etch::id_index(etch::id("ink_swatch"), 0);
    etch::scroll_into_view(scroll, favorite, 12.f);
    step(); click_id(favorite);
    CHECK(draft_color.outline_rgba == draft_color.fg_rgba);
    const auto stroke = etch::id("stroke", draft_color.input_id());
    set_input(etch::id("ink_hex", stroke), "ff996640");
    CHECK(draft_color.outline_rgba == (std::array<int,4>{255,153,102,64}));
    CHECK(draft_color.fg_rgba == (std::array<int,4>{43,140,221,128}));
    CHECK(app.state().active_dom->nodes[0].style.fg_color_rgba == original_ink);
    step({NAN, NAN}, false, etch::Mod_Primary, SDLK_RETURN);
    step();
    const auto& colors = app.state().active_dom->raw_dom.at("nodes").at(0).at("style");
    CHECK(colors.get_bool("manual_ink") && colors.get_bool("manual_outline"));
    CHECK(colors.at("fg_color_rgba").at(3).as_int() == 128 && colors.at("outline_color_rgba").at(3).as_int() == 64);
    etch::set_scroll_offset(scroll, {});
    step();
    auto* surface = app.inlay_panels().type_surface();
    CHECK(surface && !inlay_surface_stats(surface).has_error);
    const std::string face(64, 'a');
    app.state().imported_fonts.push_back({face, "Test Face"});
    step();
    const auto press_control = [&](etch::A11yRole role, std::string_view label) {
        for (const auto& item : etch::frame_a11y_nodes(ctx)) {
            if (item.role != role ||
                (!label.empty() && std::string_view(item.label.chars, item.label.length) != label))
                continue;
            click_id(item.id);
            return true;
        }
        return false;
    };
    CHECK(press_control(etch::A11yRole::Radio, "横排"));
    CHECK(press_control(etch::A11yRole::Button, "右侧"));
    CHECK(press_control(etch::A11yRole::ComboBox, {}));
    step({NAN, NAN}, false, etch::Mod_None, SDLK_HOME);
    step();
    CHECK(press_control(etch::A11yRole::ListItem, "Test Face"));
    CHECK(app.state().node_draft.font_id == face && app.state().node_draft.text_align == "end");
    CHECK(press_control(etch::A11yRole::Slider, "字距"));
    CHECK(app.state().node_draft.tracking_em >= 0);
    CHECK(press_control(etch::A11yRole::Slider, "行距"));
    CHECK(app.state().node_draft.leading_em > 0);
    app.state().node_draft.size_override_px = 36;
    app.state().node_draft.tracking_em = 0;
    app.state().node_draft.leading_em = 1.5f;
    const auto measured = app.state().active_dom->nodes[0].style.source_font_size_px;
    step({NAN, NAN}, false, etch::Mod_Primary, SDLK_RETURN);
    step();
    const auto& styled = app.state().active_dom->nodes[0].style;
    CHECK(styled.manual_style && styled.size_override_px == 36 && styled.source_font_size_px == measured);
    CHECK(styled.font_id == face && styled.text_align == "end" && styled.tracking_em == 0 &&
          styled.leading_em == 1.5);
    CHECK(app.state().active_dom->raw_dom.at("nodes").at(0).at("style").get_string("font_id") == face);
    step({NAN, NAN}, false, etch::Mod_None, SDLK_R);
    step();
    CHECK(app.reader().active && app.reader().count() > 1);
    step({NAN, NAN}, false, etch::Mod_None, SDLK_PAGEDOWN);
    step();
    CHECK(app.reader().index == 1);
    step({NAN, NAN}, false, etch::Mod_None, SDLK_ESCAPE);
    step();
    CHECK(!app.reader().active && app.state().node_draft.font_id == face);
    app.shutdown();
    etch::destroy_context(ctx);
    etch::set_current_context(nullptr);
}

void test_startup_nonblocking_probe_and_lazy_quality() {
    using namespace prismt;

    // 1. Closed loopback port probe must fail fast (< 400 ms) instead of blocking ~2s in WinHTTP.
    const auto t0 = std::chrono::steady_clock::now();
    const bool listening = is_daemon_listening("http://127.0.0.1:39099", 80);
    const auto probe_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::steady_clock::now() - t0)
                              .count();
    CHECK(!listening);
    CHECK(probe_ms < 400);
    std::printf("[startup_bench] closed_port_probe_ms=%lld\n", static_cast<long long>(probe_ms));

    // 2. StudioApp::init must not block on daemon probe and must defer Quality QuickJS surface
    //    until RightDockTab::Quality is opened.
    etch::Context* ctx = etch::create_context({
        .max_prims_per_frame = 4096u,
        .headless = true,
        .respect_reduced_motion = false,
    });
    CHECK(ctx != nullptr);
    if (!ctx) return;

    LaunchOptions opts;
    opts.demo_mode = false;
    opts.autostart_daemon = true;
    opts.server_url = "http://127.0.0.1:39099";
    opts.repo_root = "Z:/nonexistent_prismt_test_dir";
    opts.initial_right_tab = RightDockTab::Bubble;
    opts.width = 1280u;
    opts.height = 800u;

    StudioApp app;
    const auto ti0 = std::chrono::steady_clock::now();
    app.init(ctx, nullptr, opts);
    const auto init_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - ti0)
                             .count();
    CHECK(init_ms < 1500);
    std::printf("[startup_bench] studio_init_nonblocking_ms=%lld\n", static_cast<long long>(init_ms));
    CHECK(app.state().daemon_launching);
    CHECK(app.inlay_panels().quality_surface() == nullptr);
    CHECK(app.inlay_panels().quality_error().empty());

    const etch::Vec2 vp{1280.0f, 800.0f};
    auto step_frame = [&]() {
        etch::begin_frame(ctx, {.viewport_w = 1280u, .viewport_h = 800u, .dt_seconds = 1.0f / 60.0f});
        app.tick_and_render(1.0f / 60.0f, vp);
        etch::end_frame(ctx);
    };
    step_frame();
    CHECK(app.inlay_panels().quality_surface() == nullptr);

    // Switching to Quality tab lazily initializes and renders the Inlay surface without error.
    app.state().right_tab = RightDockTab::Quality;
    step_frame();
    CHECK(app.inlay_panels().quality_surface() != nullptr);
    CHECK(app.inlay_panels().quality_error().empty());

    // LocalDaemonReadyPayload failure cleanly clears launching flag and records error.
    {
        DaemonEvent fail_ev;
        fail_ev.ok = false;
        fail_ev.error = "simulated missing daemon";
        fail_ev.payload.emplace<LocalDaemonReadyPayload>();
        app.bridge().post_event(std::move(fail_ev));
    }
    step_frame();
    CHECK(!app.state().daemon_launching);
    CHECK(app.state().daemon_launch_failed);
    CHECK(app.state().daemon_launch_error == "simulated missing daemon");

    app.shutdown();
    etch::destroy_context(ctx);
    etch::set_current_context(nullptr);
}

void test_translation_upgrade_controls_and_parsers() {
    using namespace prismt;
    // 1. HealthInfo with translation_style & translation_cache
    {
        auto j = parse_json(R"({
            "status":"ok",
            "version":"0.2.0",
            "translation_style":"colloquial",
            "translation_cache":{"entries":42,"capacity":512,"hits":120,"misses":18}
        })");
        CHECK(j.ok && j.error.empty());
        HealthInfo h = parse_health(j.value);
        CHECK(h.version == "0.2.0");
        CHECK(h.translation_style == "colloquial");
        CHECK(h.translation_cache.entries == 42);
        CHECK(h.translation_cache.capacity == 512);
        CHECK(h.translation_cache.hits == 120);
        CHECK(h.translation_cache.misses == 18);
    }

    // 2. RuntimeSettings & SettingsDraft diffing for translation_style, translation_context, translation_cache_size
    {
        auto j = parse_json(R"({
            "target_lang":"zh-CN",
            "translation_style":"literary",
            "translation_context":"Fantasy light novel adaptation",
            "translation_cache_size":1024
        })");
        CHECK(j.ok && j.error.empty());
        RuntimeSettings rs = parse_runtime_settings(j.value);
        CHECK(rs.translation_style == "literary");
        CHECK(rs.translation_context == "Fantasy light novel adaptation");
        CHECK(rs.translation_cache_size == 1024);

        SettingsBundle bundle;
        bundle.settings = rs;
        SettingsDraft sd;
        sd.sync_from_bundle(bundle);
        CHECK(sd.translation_style_idx == 3); // literary
        CHECK(std::string(sd.translation_context) == "Fantasy light novel adaptation");
        CHECK(sd.translation_cache_size == 1024);

        JsonValue unchanged = sd.build_payload();
        CHECK(unchanged.find("translation_style") == nullptr);
        CHECK(unchanged.find("translation_context") == nullptr);
        CHECK(unchanged.find("translation_cache_size") == nullptr);

        sd.translation_style_idx = 2; // concise
        copy_str_to_buf("Keep honorifics intact", sd.translation_context, sizeof(sd.translation_context));
        sd.translation_cache_size = 2048;

        JsonValue changed = sd.build_payload();
        CHECK(changed.get_string("translation_style") == "concise");
        CHECK(changed.get_string("translation_context") == "Keep honorifics intact");
        CHECK(changed.get_int("translation_cache_size") == 2048);
    }

    // 3. PageDomModel source_lang & TranslateBoxResult detected_source_lang (object & string)
    {
        auto pj = parse_json(R"({
            "summary":{"id":10,"work_id":1,"filename":"001.png"},
            "dom":{"schema_version":1,"source_lang":"ko","target_lang":"zh-CN","width":800,"height":1200,"nodes":[]}
        })");
        CHECK(pj.ok && pj.error.empty());
        PageDomModel dom = PageDomModel::parse_from_page_dom_response(pj.value);
        CHECK(dom.source_lang == "ko");

        auto bj1 = parse_json(R"({
            "source_text":"안녕",
            "target_text":"你好",
            "detected_source_lang":{"code":"ko","name":"Korean","confidence":0.98,"script":"Hangul"}
        })");
        CHECK(bj1.ok);
        TranslateBoxResult br1 = parse_translate_box_result(bj1.value);
        CHECK(br1.detected_source_lang == "ko");

        auto bj2 = parse_json(R"({
            "source_text":"Bonjour",
            "target_text":"你好",
            "detected_source_lang":"fr"
        })");
        CHECK(bj2.ok);
        TranslateBoxResult br2 = parse_translate_box_result(bj2.value);
        CHECK(br2.detected_source_lang == "fr");
    }

    // 4. NodeRefineResult & NodeAlternativesResult parsers
    {
        auto rj = parse_json(R"({
            "node_id":"n_01",
            "source_text":"もう限界だ！",
            "previous_target_text":"我已经到极限了！",
            "target_text":"撑不住了！",
            "target_segments":["撑不住了！"],
            "detected_source_lang":{"code":"ja","name":"Japanese","confidence":0.99},
            "style":"concise"
        })");
        CHECK(rj.ok && rj.error.empty());
        NodeRefineResult rr = parse_node_refine_result(rj.value);
        CHECK(rr.node_id == "n_01");
        CHECK(rr.target_text == "撑不住了！");
        CHECK(rr.target_segments.size() == 1u && rr.target_segments[0] == "撑不住了！");
        CHECK(rr.detected_source_lang == "ja");
        CHECK(rr.style == "concise");

        auto aj = parse_json(R"({
            "detected_source_lang":{"code":"ja","name":"Japanese","confidence":0.99},
            "target_lang":"zh-CN",
            "cached":true,
            "alternatives":[
                {"text":"撑不住了！","tone":"concise","rationale":"Fits tight vertical bubble"},
                {"text":"快到极限了！","tone":"natural","rationale":"Balanced dramatic tone"}
            ]
        })");
        CHECK(aj.ok && aj.error.empty());
        NodeAlternativesResult ar = parse_node_alternatives_result(aj.value);
        CHECK(ar.detected_source_lang == "ja");
        CHECK(ar.target_lang == "zh-CN");
        CHECK(ar.cached);
        CHECK(ar.alternatives.size() == 2u);
        CHECK(ar.alternatives[0].text == "撑不住了！");
        CHECK(ar.alternatives[0].tone == "concise");
        CHECK(ar.alternatives[1].rationale == "Balanced dramatic tone");
    }

    // 5. Headless StudioApp UI & daemon event integration for refine/alternatives & settings tabs
    {
        etch::Context* ctx = etch::create_context({
            .max_prims_per_frame = 4096u,
            .headless = true,
            .respect_reduced_motion = false,
        });
        CHECK(ctx != nullptr);
        if (!ctx) return;

        LaunchOptions opts;
        opts.demo_mode = true;
        opts.autostart_daemon = false;
        opts.width = 1280u;
        opts.height = 800u;

        StudioApp app;
        app.init(ctx, nullptr, opts);

        const etch::Vec2 vp{1280.0f, 800.0f};
        auto step_frame = [&]() {
            etch::begin_frame(ctx, {.viewport_w = 1280u, .viewport_h = 800u, .dt_seconds = 1.0f / 60.0f});
            app.tick_and_render(1.0f / 60.0f, vp);
            etch::end_frame(ctx);
        };

        step_frame();
        CHECK(app.state().active_dom.has_value());
        CHECK(app.state().active_dom->source_lang == "ja");
        CHECK(app.state().health.translation_style == "natural");
        CHECK(app.state().health.translation_cache.capacity == 512);

        // Render Settings -> General and Settings -> Performance with new translation controls
        app.state().active_modal = ActiveModal::Settings;
        app.state().settings_draft.active_tab = SettingsTab::General;
        step_frame();
        app.state().settings_draft.active_tab = SettingsTab::Performance;
        step_frame();
        app.state().active_modal = ActiveModal::None;

        // Simulate NodeAlternativesPayload and NodeRefinedPayload for selected bubble
        const int64_t page_id = app.state().active_dom->summary.id;
        const std::string node_id = app.state().active_dom->nodes[0].id;
        app.state().selected_node_idx = 0;
        app.state().right_tab = RightDockTab::Bubble;
        app.state().node_assist.reset_for_node(page_id, node_id);
        app.state().node_assist.open = true;
        app.state().node_assist.alternatives_request = 77u;

        {
            DaemonEvent ev;
            ev.ok = true;
            ev.request_id = 77u;
            auto& p = ev.payload.emplace<NodeAlternativesPayload>();
            p.page_id = page_id;
            p.node_id = node_id;
            p.result.detected_source_lang = "ja";
            p.result.target_lang = "zh-CN";
            p.result.alternatives = {
                TranslationAlternative{.text = "快停下！", .tone = "concise", .rationale = "Short and urgent"},
                TranslationAlternative{.text = "快住手吧！", .tone = "colloquial", .rationale = "Natural spoken"},
            };
            app.bridge().post_event(std::move(ev));
        }
        step_frame();
        CHECK(app.state().node_assist.alternatives_request == 0u);
        CHECK(app.state().node_assist.alternatives.size() == 2u);
        CHECK(app.state().node_assist.detected_source_lang == "ja");

        app.state().node_assist.refine_request = 88u;
        {
            DaemonEvent ev;
            ev.ok = true;
            ev.request_id = 88u;
            auto& p = ev.payload.emplace<NodeRefinedPayload>();
            p.page_id = page_id;
            p.node_id = node_id;
            p.result.node_id = node_id;
            p.result.target_text = "别动，快停下！";
            p.result.detected_source_lang = "ja";
            p.result.style = "concise";
            app.bridge().post_event(std::move(ev));
        }
        step_frame();
        CHECK(app.state().node_assist.refine_request == 0u);
        CHECK(std::string(app.state().node_draft.target_text.data()) == "别动，快停下！");
        CHECK(app.state().node_draft.dirty);

        app.shutdown();
        etch::destroy_context(ctx);
        etch::set_current_context(nullptr);
    }
}

}

int main() {
    test_json_rfc8259();
    test_page_dom_lossless_mutation();
    test_domain_fixtures();
    test_theme_gpu_shaders_and_inbox();
    test_sakuga_vfx_and_canvas_stage();
    test_studio_inlay_panels();
    test_reading_progress();
    test_studio_app_end_to_end();
    test_tooltip_wcag_contrast_and_render();
#ifdef _WIN32
    test_winhttp_sse_small_frame_delivery();
#endif
    test_canvas_busy_scope_for_active_job();
    test_import_preview_and_completion_flow();
    test_studio_state_catalog_sync_units();
#ifdef _WIN32
    test_daemon_bridge_mark_page_reviewed();
    test_model_discovery_bridge();
    test_endpoint_switch_discards_old_work();
    test_export_files_and_partial_work();
    test_daemon_bridge_setup_mirror_and_cancel();
    test_source_catalog_to_analysis_job();
#endif
    test_studio_app_catalog_sync_behavior();
    test_shelf_layout_and_progress();
    test_settings_modal_tabs_and_controls();
    test_setup_ux_welcome_and_settings_controls();
    test_keep_original_and_font_weight_controls();
    test_startup_nonblocking_probe_and_lazy_quality();
    test_translation_upgrade_controls_and_parsers();

    if (g_failures > 0) {
        std::fprintf(stderr, "desktop_core_tests FAILED with %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("desktop_core_tests PASSED (all suites green)\n");
    return 0;
}
