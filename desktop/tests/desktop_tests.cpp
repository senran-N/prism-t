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

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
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

// ============================================================================
// 1. RFC-8259 JSON Parser & Serializer Tests
// ============================================================================

void test_json_rfc8259() {
    using namespace prismt;

    // Basic types, escapes, CJK UTF-8, UTF-16 surrogate pair emoji (\uD83C\uDF38 -> U+1F338 cherry blossom).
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

    // Key order preserved: z_key, a_emoji, m_nums, flags, nested.
    const auto& obj = parsed.value.as_object();
    CHECK(obj.size() == 5);
    CHECK(obj[0].first == "z_key");
    CHECK(obj[1].first == "a_emoji");
    CHECK(obj[2].first == "m_nums");
    CHECK(obj[3].first == "flags");
    CHECK(obj[4].first == "nested");

    // Escapes and surrogate pair decoded to exact UTF-8.
    CHECK(parsed.value.get_string("z_key") == "ごめんね、先輩\n\"了解\"\\/\b\f\r\t");
    const std::string expected_emoji = std::string("\xF0\x9F\x8C\xB8") + "桜A";
    CHECK(parsed.value.get_string("a_emoji") == expected_emoji);

    // Numbers & booleans & null.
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

    // Serialization preserves key order and emits exact integers without ".0" for Go compatibility.
    const std::string compact = parsed.value.dump(false);
    const size_t pos_z = compact.find("\"z_key\"");
    const size_t pos_a = compact.find("\"a_emoji\"");
    const size_t pos_m = compact.find("\"m_nums\"");
    CHECK(pos_z != std::string::npos && pos_a != std::string::npos && pos_m != std::string::npos);
    CHECK(pos_z < pos_a && pos_a < pos_m);
    CHECK(compact.find("-42,") != std::string::npos);
    CHECK(compact.find("9007199254740991") != std::string::npos);

    // Roundtrip equality (compact & pretty).
    const auto reparsed = parse_json(compact);
    CHECK(reparsed.ok);
    CHECK(reparsed.value == parsed.value);

    const auto reparsed_pretty = parse_json(parsed.value.dump(true));
    CHECK(reparsed_pretty.ok);
    CHECK(reparsed_pretty.value == parsed.value);

    // Mutating existing key preserves key order.
    JsonValue mutated = parsed.value;
    mutated.set("a_emoji", "updated");
    CHECK(mutated.as_object()[1].first == "a_emoji");
    CHECK(mutated.get_string("a_emoji") == "updated");

    // Strict RFC-8259 malformed inputs must fail with ok == false.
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
        "\"\\uD83C\"",              // lone high surrogate
        "\"\\uDF38\"",              // lone low surrogate
        "\"\\uD83C\\u0041\"",       // high surrogate + non-low surrogate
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

// ============================================================================
// 2. PageDomModel Parsing & Lossless Node Mutation Tests
// ============================================================================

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
    CHECK(model.metrics.unmasked_linf == 0);
    CHECK(model.metrics.deep_fusion_nodes == 1);

    // Mutate node 0 text, style, bbox, and review state.
    TextNodeView edited = model.nodes[0];
    edited.target_text = "学长，请等一下！";
    edited.bbox = {124, 242, 186, 315};
    edited.style.font_category = "mincho";
    edited.style.fg_color_rgba = {29, 26, 74, 255};
    edited.uncertainty.needs_review = false;
    CHECK(model.apply_node_edit(0, edited));

    // Verify mutated fields updated cleanly.
    const JsonValue& raw_n0 = model.raw_dom.at("nodes").at(0);
    CHECK(raw_n0.get_string("target_text") == "学长，请等一下！");
    CHECK(raw_n0.at("bbox").at(0).as_int() == 124);
    CHECK(raw_n0.at("bbox").at(3).as_int() == 315);
    CHECK(raw_n0.at("style").get_string("font_category") == "mincho");
    CHECK(raw_n0.at("style").at("fg_color_rgba").at(2).as_int() == 74);
    CHECK(raw_n0.at("uncertainty").get_bool("needs_review") == false);
    // Stale target_segments cleared because target_text changed.
    CHECK(raw_n0.at("target_segments").is_array() && raw_n0.at("target_segments").empty());

    // CRITICAL lossless invariants: untouched heavy fields remain bit-for-bit identical!
    CHECK(raw_n0.at("patches").get_string("clean_z0_png_b64") == "iVBORw0KGgoAAAANSUhEUgAAAAEAAAAB_CLEAN_Z0");
    CHECK(raw_n0.at("patches").get_string("z2_occluder_mask_png_b64") == "iVBORw0KGgoAAAANSUhEUgAAAAEAAAAB_Z2_MASK");
    CHECK(raw_n0.at("patches").get_string("shading_map_png_b64") == "iVBORw0KGgoAAAANSUhEUgAAAAEAAAAB_SHADING");
    CHECK(raw_n0.at("patches").get_string("render_fingerprint") == "fp_abc123");
    CHECK(raw_n0.at("homography_3x3").at(0).at(2).as_double() == 5.0);
    CHECK(raw_n0.at("source_quadrilaterals").at(0).at(2).at(1).as_int() == 550);
    CHECK(model.raw_dom.at("seam_slices").size() == 2);
    CHECK(model.raw_dom.at("seam_slices").at(1).get_string("filename") == "slice_02.png");
    CHECK(model.metrics.needs_review_nodes == 0);

    // Add manual node & delete node.
    TextNodeView manual;
    manual.id = "manual_box_1";
    manual.bbox = {50, 60, 140, 80};
    manual.source_text = "メモ";
    manual.target_text = "备忘";
    model.add_manual_node(manual);
    CHECK(model.nodes.size() == 3);
    CHECK(model.raw_dom.at("nodes").size() == 3);
    CHECK(model.raw_dom.at("nodes").at(2).get_string("id") == "manual_box_1");

    CHECK(model.delete_node(1));
    CHECK(model.nodes.size() == 2);
    CHECK(model.raw_dom.at("nodes").size() == 2);
    CHECK(model.nodes[1].id == "manual_box_1");

    // Verify rerender payload contract for POST /api/v1/pages/{id}/rerender.
    const JsonValue rerender = model.build_rerender_payload("zh-CN", true);
    CHECK(rerender.get_string("target_lang") == "zh-CN");
    CHECK(rerender.get_bool("mark_reviewed") == true);
    CHECK(rerender.at("dom").at("nodes").size() == 2);
    const std::string dumped = rerender.dump();
    CHECK(dumped.find("[124,242,186,315]") != std::string::npos); // exact ints for Go json.Unmarshal

    // Schema parity: track defaults to "primary" and NodeDraft maps legacy "dialogue" -> "primary" / "aside" -> "aside".
    {
        TextNodeView def_node;
        CHECK(def_node.track == "primary");

        const auto parsed_no_track = parse_json(R"({"id":"n_def","bbox":[0,0,10,10]})");
        CHECK(parsed_no_track.ok);
        CHECK(parse_text_node(parsed_no_track.value).track == "primary");

        PageDomModel track_dom;
        track_dom.raw_dom.set("nodes", JsonValue::array());
        TextNodeView m1;
        m1.id = "m_primary";
        m1.track.clear(); // must default to "primary"
        track_dom.add_manual_node(m1);
        CHECK(track_dom.nodes[0].track == "primary");
        CHECK(track_dom.raw_dom.at("nodes").at(0).get_string("track") == "primary");

        TextNodeView legacy_dlg;
        legacy_dlg.track = "dialogue";
        NodeDraft draft;
        draft.sync_from(1, 0, legacy_dlg);
        CHECK(draft.track_idx == 0);
        draft.apply_to(legacy_dlg);
        CHECK(legacy_dlg.track == "primary");

        TextNodeView aside_node;
        aside_node.track = "aside";
        draft.sync_from(1, 0, aside_node);
        CHECK(draft.track_idx == 1);
        draft.apply_to(aside_node);
        CHECK(aside_node.track == "aside");

        CHECK(track_dom.apply_node_edit(0, aside_node));
        CHECK(track_dom.raw_dom.at("nodes").at(0).get_string("track") == "aside");
        draft.track_idx = 0;
        draft.apply_to(aside_node);
        CHECK(track_dom.apply_node_edit(0, aside_node));
        CHECK(track_dom.raw_dom.at("nodes").at(0).get_string("track") == "primary");
    }

    // 0-based and 1-based reading_order display deduplication.
    {
        PageDomModel zero_based;
        for (int k = 0; k < 6; ++k) {
            TextNodeView n;
            n.id = "z_" + std::to_string(k);
            n.reading_order = k;
            zero_based.nodes.push_back(n);
        }
        for (size_t k = 0; k < 6u; ++k) {
            CHECK(display_reading_order(zero_based, k) == static_cast<int>(k + 1u));
        }

        PageDomModel one_based;
        for (int k = 1; k <= 4; ++k) {
            TextNodeView n;
            n.id = "o_" + std::to_string(k);
            n.reading_order = k;
            one_based.nodes.push_back(n);
        }
        for (size_t k = 0; k < 4u; ++k) {
            CHECK(display_reading_order(one_based, k) == static_cast<int>(k + 1u));
        }

        // Compact restoration labels for narrow 356px Narrative tables.
        CHECK(short_restoration_label("structure_tensor_line") == "tensor_line");
        CHECK(short_restoration_label("fft_halftone_lattice") == "fft_halftone");
        CHECK(short_restoration_label("light_lettering_gradient") == "light_grad");
        CHECK(short_restoration_label("cross_edition_fusion") == "cross_fusion");
        CHECK(short_restoration_label("inverse_alpha_unmix") == "alpha_unmix");
        CHECK(short_restoration_label("narrow_slit_pde") == "slit_pde");
        CHECK(short_restoration_label("lama_masked") == "lama");
    }
}

// ============================================================================
// 3. Real prismtd API Response Fixtures Parsing Tests
// ============================================================================

void test_domain_fixtures() {
    using namespace prismt;

    // HealthInfo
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

    // StoreStats + Works + Pages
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

    // JobSnapshot & SSE jobs envelope
    {
        const auto pj = parse_json(R"({
            "version": 19,
            "jobs": [{
                "id": "job_1733500000_1",
                "version": 19,
                "status": "running",
                "source_kind": "mangadex",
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
        std::vector<JobSnapshot> jobs;
        std::optional<JobSnapshot> active;
        uint64_t ver = 0;
        parse_jobs_response(pj.value, jobs, active, &ver);
        CHECK(ver == 19);
        CHECK(jobs.size() == 1);
        CHECK(jobs[0].id == "job_1733500000_1");
        CHECK(jobs[0].page_ids.size() == 4 && jobs[0].page_ids[3] == 104);
        CHECK(jobs[0].units.size() == 2 && jobs[0].units[1].stage == "translating");
        CHECK(jobs[0].logs.size() == 1 && jobs[0].logs[0].level == "info");
        CHECK(active.has_value() && active->completed_units == 4);
    }

    // RuntimeSettings + SettingsBundle + TestLlmOutcome
    {
        const auto pset = parse_json(R"({
            "settings": {
                "device": "cuda",
                "max_concurrency": 2,
                "target_lang": "zh-CN",
                "llm_base_url": "https://api.example.com/v1",
                "llm_model": "claude-sonnet",
                "llm_reasoning_effort": "low",
                "llm_timeout_seconds": 240,
                "llm_vision": true,
                "llm_source_prepass": true,
                "llm_vision_audit": false,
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
        CHECK(sb.settings.llm_batch_size == 24);
        CHECK(sb.llm_api_key_set && sb.llm_api_key_masked == "****9f2a");
        CHECK(sb.engine_managed);
        CHECK(sb.local_presets.size() == 1 && sb.local_presets[0].supports_vision);

        const auto ptest = parse_json(R"({"ok":true,"latency_ms":642,"model":"gpt-4o","reasoning_effort":"none"})");
        CHECK(ptest.ok);
        const TestLlmOutcome tlo = parse_test_llm_outcome(ptest.value);
        CHECK(tlo.ok && tlo.latency_ms == 642 && tlo.model == "gpt-4o");
    }

    // WorkPersonas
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

    // Sources & BrowseResult & TranslateBoxResult
    {
        const auto psrc = parse_json(R"({
            "sources": [{"id":5,"name":"Local Komga","kind":"opds","base_url":"http://127.0.0.1:25600/opds","headers":{"Authorization":"Basic abc"},"default_profile":"manga_rtl"}],
            "builtin": [{"kind":"mangadex","name":"MangaDex","base_url":"https://api.mangadex.org","description":"v5"}]
        })");
        CHECK(psrc.ok);
        std::vector<ComicSource> srcs;
        std::vector<BuiltinSourceKind> builtins;
        parse_sources_response(psrc.value, srcs, builtins);
        CHECK(srcs.size() == 1 && srcs[0].headers["Authorization"] == "Basic abc");
        CHECK(builtins.size() == 1 && builtins[0].kind == "mangadex");

        const auto pbr = parse_json(R"({
            "kind": "chapters",
            "title": "Sample Manga",
            "source_kind": "mangadex",
            "chapters": [{
                "id": "ch_1",
                "title": "Ch.1 Awakening",
                "chapter_num": "1",
                "language": "ja",
                "page_count": 18,
                "source_kind": "mangadex",
                "url": "https://mangadex.org/chapter/ch_1",
                "pages": [{"index": 0, "filename": "001.jpg", "url": "https://cdn.example/001.jpg"}]
            }]
        })");
        CHECK(pbr.ok);
        const SourceBrowseResult br = parse_source_browse_result(pbr.value);
        CHECK(br.kind == "chapters" && br.chapters.size() == 1 && br.chapters[0].pages.size() == 1);

        const auto pbox = parse_json(R"({"is_text":true,"source_text":"危ない！","target_text":"小心！","target_segments":["小心！"]})");
        CHECK(pbox.ok);
        const TranslateBoxResult tbr = parse_translate_box_result(pbox.value);
        CHECK(tbr.is_text && tbr.source_text == "危ない！" && tbr.target_text == "小心！");
    }
}

// ============================================================================
// 4. Theme, Headless Etch GPU ShaderSurface (Stage + FX), & InlayInbox Tests
// ============================================================================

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

    // Palette & Oklab theme checks.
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

    // Headless Etch GPU context.
    etch::Context* ctx = etch::create_context({.headless = true, .respect_reduced_motion = false});
    CHECK(ctx != nullptr);
    if (!ctx) return;

    etch::set_theme(et_light, ctx);
    const StudioFonts fonts = init_studio_fonts(ctx);
    CHECK(etch::is_font_loaded(ctx, fonts.sans));

    const StudioIcons icons = init_studio_icons(ctx);
    CHECK(icons.prism_logo != etch::kInvalidIcon);
    CHECK(icons.manga_page != etch::kInvalidIcon);
    CHECK(icons.slash_split != etch::kInvalidIcon);
    CHECK(icons.loupe != etch::kInvalidIcon);
    CHECK(icons.spark_vfx != etch::kInvalidIcon);
    CHECK(icons.shield_exact != etch::kInvalidIcon);
    CHECK(icons.layers_z != etch::kInvalidIcon);
    CHECK(icons.flow_dag != etch::kInvalidIcon);
    CHECK(icons.search != etch::kInvalidIcon);
    CHECK(icons.settings != etch::kInvalidIcon);

    // Create BOTH Sakuga GPU shader surfaces.
    const etch::ShaderSurfaceId stage_id = etch::create_shader_surface(ctx, sakuga_stage_shader_desc());
    const etch::ShaderSurfaceId fx_id = etch::create_shader_surface(ctx, sakuga_fx_shader_desc());
    CHECK(stage_id != 0u);
    CHECK(fx_id != 0u);

    // Upload synthetic 64x64 Raw & Composite manga test textures:
    // Left half [0..31]: identical clean paper (#F0EEF8) -> L_inf == 0
    // Right half [32..63]: Raw = paper (#F0EEF8), Composite = bold indigo ink (#1D1A4A) -> L_inf > 0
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

    // Mode 0: Composite — left bright paper, right dark ink.
    PixelCapture cap_comp;
    CHECK(render_stage_mode(0.0f, 0.5f, 0.0f, 0.0f, 0.0f, 1u, cap_comp));
    {
        uint8_t lr, lg, lb, la, rr, rg, rb, ra;
        cap_comp.at(16, 64, lr, lg, lb, la);
        cap_comp.at(110, 64, rr, rg, rb, ra);
        CHECK(lr > 220 && lg > 220 && lb > 220 && la == 255);
        CHECK(rr < 50 && rg < 50 && rb < 100 && ra == 255);
    }

    // Mode 1: Raw — both left & right bright paper.
    PixelCapture cap_raw;
    CHECK(render_stage_mode(1.0f, 0.5f, 0.0f, 0.0f, 0.0f, 2u, cap_raw));
    {
        uint8_t rr, rg, rb, ra;
        cap_raw.at(110, 64, rr, rg, rb, ra);
        CHECK(rr > 220 && rg > 220 && rb > 220 && ra == 255);
    }

    // Mode 2a: Sakuga Split Curtain (no loupe) -> verify glowing blade core right along the diagonal cut!
    PixelCapture cap_blade;
    CHECK(render_stage_mode(2.0f, 0.5f, 0.25f, 0.0f, 0.0f, 30u, cap_blade));
    {
        uint8_t cr, cg, cb, ca;
        cap_blade.at(64, 64, cr, cg, cb, ca);
        CHECK(cr > 235 && cg > 200 && cb > 220 && ca == 255);
    }

    // Mode 2b: Sakuga Split Curtain with diagonal slash + loupe + scan wave -> also write headless PNG!
    const std::string png_path = "prismt_sakuga_stage_check.png";
    PixelCapture cap_split;
    CHECK(render_stage_mode(2.0f, 0.5f, 0.25f, 0.35f, 0.16f, 3u, cap_split, png_path.c_str()));
    {
        std::error_code ec;
        CHECK(std::filesystem::exists(png_path, ec));
        CHECK(std::filesystem::file_size(png_path, ec) > 100u);
        std::filesystem::remove(png_path, ec);

        // Far left is Raw paper, far right is Composite dark ink.
        uint8_t lr, lg, lb, la, rr, rg, rb, ra;
        cap_split.at(8, 64, lr, lg, lb, la);
        cap_split.at(120, 64, rr, rg, rb, ra);
        CHECK(lr > 200 && rr < 60);
    }

    // Mode 3: Optical Diff — unchanged left side dimmed, changed right side vivid magenta/cyan!
    PixelCapture cap_diff;
    CHECK(render_stage_mode(3.0f, 0.5f, 0.0f, 0.0f, 0.0f, 4u, cap_diff));
    {
        uint8_t lr, lg, lb, la, rr, rg, rb, ra;
        cap_diff.at(16, 64, lr, lg, lb, la);
        cap_diff.at(110, 64, rr, rg, rb, ra);
        // Unchanged pixel dimmed well below raw 240.
        CHECK(lr < 190 && lg < 190);
        // Changed pixel lit up strongly in vivid magenta/cyan (far brighter than raw comp's 29).
        CHECK((rr > 140 || rb > 140) && (rr > 80));
    }

    // Sakuga FX shader: idle transparent (all 0) vs active shockwave + speedlines.
    {
        // Idle: all intensities 0 -> pure black over black clear.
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

        // Active FX: shockwave + speedlines + paper halftone -> non-zero glowing pixels!
        etch::begin_frame(ctx, {.viewport_w = kVp, .viewport_h = kVp});
        etch::ShaderSurfaceEvalDesc eval_active = {};
        eval_active.width = kVp;
        eval_active.height = kVp;
        eval_active.revision = 11u;
        eval_active.enabled = true;
        eval_active.params[0] = {0.5f, 0.5f, 0.35f, 1.0f}; // shockwave ring
        eval_active.params[1] = {0.9f, 3.0f, 0.0f, 0.0f};  // magenta speedlines on dark
        eval_active.params[2] = {0.06f, 0.0f, 0.0f, 1.0f}; // subtle paper halftone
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

    // Verify InlayInbox + DaemonBridge cross-thread event delivery + Etch wake_up.
    {
        DaemonBridge bridge("http://127.0.0.1:3090", "test-token");
        bridge.start(ctx, /*enable_sse=*/false);

        std::thread producer([&bridge]() {
            DaemonEvent e1;
            e1.kind = DaemonEventKind::BootstrapLoaded;
            e1.ok = true;
            e1.health.engine_connected = true;
            e1.health.gpu_name = "Test RTX";
            e1.stats.pages = 42;
            bridge.post_event(std::move(e1));

            DaemonEvent e2;
            e2.kind = DaemonEventKind::JobsUpdated;
            e2.ok = true;
            e2.sse_version = 99;
            bridge.post_event(std::move(e2));
        });
        producer.join();

        CHECK(bridge.pending_events() == 2u);
        const auto events = bridge.poll_events(16u);
        CHECK(events.size() == 2u);
        CHECK(events[0].kind == DaemonEventKind::BootstrapLoaded);
        CHECK(events[0].ok && events[0].health.gpu_name == "Test RTX" && events[0].stats.pages == 42);
        CHECK(events[1].kind == DaemonEventKind::JobsUpdated && events[1].sse_version == 99u);
        CHECK(bridge.pending_events() == 0u);

        bridge.stop();
    }

    // Verify local token discovery & HttpClient configuration normalization.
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

// ============================================================================
// 5. SakugaFxEngine + MangaCanvas Stage + Comic UI Headless Visual Test
// ============================================================================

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

    // 1. Trigger CommitImpact -> active immediately; ticking 2.0s settles strictly to inactive (0% idle CPU).
    fx.trigger(SakugaBurstKind::CommitImpact, {640.0f, 360.0f}, {1280.0f, 720.0f}, palette);
    CHECK(fx.is_active());

    for (int step = 0; step < 120; ++step) {
        fx.tick(1.0f / 60.0f, ctx);
    }
    CHECK(!fx.is_active());
    CHECK(fx.shake_offset().x == 0.0f && fx.shake_offset().y == 0.0f);

    // 2. Reduced motion suppresses triggers immediately and keeps is_active() == false.
    fx.set_reduced_motion(true);
    fx.trigger(SakugaBurstKind::CommitImpact, {640.0f, 360.0f}, {1280.0f, 720.0f}, palette);
    CHECK(!fx.is_active());
    fx.trigger(SakugaBurstKind::JobComplete, {640.0f, 360.0f}, {1280.0f, 720.0f}, palette);
    CHECK(!fx.is_active());

    // Re-enable motion and verify toggling reduced_motion mid-burst clears immediately.
    fx.set_reduced_motion(false);
    fx.trigger(SakugaBurstKind::ExportFlash, {640.0f, 360.0f}, {1280.0f, 720.0f}, palette);
    CHECK(fx.is_active());
    fx.set_reduced_motion(true);
    CHECK(!fx.is_active());
    fx.set_reduced_motion(false);

    // 3. MangaCanvas synthetic demo page + Split diagonal + bubble boxes + Flow DAG + active Sakuga burst!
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

    // Trigger a vivid CommitImpact burst right near the split blade and advance 0.14s to peak anime frame!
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

        // Compact Zed/Sakuga top stage bar exercising reusable comic controls.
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

        // Main Manga Stage Canvas (Split diagonal + boxes + Flow DAG + Loupe).
        const MangaCanvasInteraction inter = canvas.render(
            ctx,
            {0.0f, 44.0f, static_cast<float>(kW), static_cast<float>(kH - 44u)},
            &demo_dom,
            /*selected_node_idx=*/0,
            StageViewMode::Split,
            /*slash_diagonal=*/true,
            CanvasTool::Select,
            /*show_boxes=*/true,
            /*show_flow_dag=*/true,
            /*loupe_enabled=*/false,
            /*job_busy=*/false,
            palette,
            fonts,
            icons,
            &fx,
            dt);
        CHECK(inter.current_zoom > 0.2f && inter.current_zoom < 3.0f);

        // Fullscreen Sakuga VFX overlay (shockwave + speedlines + star4/shards + rotated "ドン!").
        fx.render_overlay(ctx, {0.0f, 0.0f, static_cast<float>(kW), static_cast<float>(kH)}, palette, &fonts);

        etch::end_box();
        etch::end_frame(ctx);
    };

    // Frame 1 primes layout bounds; Frame 2 renders with exact solved bounds and captures headless PNG.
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

    // Verify real non-trivial pixel content: dark ink, vivid magenta accents, and crisp paper pixels present.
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

// ============================================================================
// 6. StudioInlayPanels (InlayDoc + InlaySurface TSX + InlayImageLoader) Test
// ============================================================================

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
    CHECK(panels.narrative_doc() != nullptr);
    CHECK(panels.telemetry_surface() != nullptr);
    CHECK(panels.thumb_loader() != nullptr);
    CHECK(panels.telemetry_error().empty());
    CHECK(!panels.telemetry_stats().has_error);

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

    HealthInfo health;
    health.engine_connected = true;
    health.active_device = "cuda:0";
    health.gpu_name = "RTX 4090 (24GB)";
    health.llm_configured = true;
    health.llm_model = "gpt-4.1-mini";

    StoreStats stats;
    stats.works = 4;
    stats.pages = 68;
    stats.needs_review = 3;
    stats.characters = 12;
    stats.glossary_size = 29;

    etch::FrameStats fstats;
    fstats.draw_call_count = 9u;
    fstats.prim_count = 342u;
    fstats.arena_used_bytes = 54u * 1024u;
    fstats.layout_ms = 0.65;
    fstats.gpu_submit_ms = 0.48;

    panels.sync_narrative_doc(&work, &demo_dom, &personas);
    CHECK(panels.narrative_block_count() >= 6u);
    const uint32_t doc_rev_1 = panels.narrative_revision();
    // Unchanged sync must be a strict no-op (revision stays identical).
    panels.sync_narrative_doc(&work, &demo_dom, &personas);
    CHECK(panels.narrative_revision() == doc_rev_1);

    panels.sync_telemetry_state(&demo_dom, health, stats, palette, fstats);
    CHECK(panels.telemetry_error().empty());
    CHECK(!panels.telemetry_stats().has_error);

    constexpr uint32_t kW = 640u;
    constexpr uint32_t kH = 720u;
    auto render_inlay_frame = [&]() {
        etch::begin_frame(ctx, {.viewport_w = kW, .viewport_h = kH, .dt_seconds = 0.016f});
        etch::begin_box({
            .axis = etch::Axis::Row,
            .width = etch::Sizing::fixed(static_cast<float>(kW)),
            .height = etch::Sizing::fixed(static_cast<float>(kH)),
            .background = palette.canvas,
        });

        // Left pane (315px): QuickJS-NG TSX Telemetry & Optical Invariants + Native `<Slot name="gpu-bars" />`.
        etch::begin_box({
            .axis = etch::Axis::Col,
            .width = etch::Sizing::fixed(315.0f),
            .height = etch::Sizing::grow(),
            .background = palette.canvas,
            .border_color = palette.border,
            .border_sides = {0.0f, 1.0f, 0.0f, 0.0f},
        });
        zed_section_header(etch::str_lit("OPTICAL TELEMETRY"), etch::str_lit("TSX + SLOT"), palette, fonts, palette.impact);
        panels.render_telemetry_surface(ctx, palette, fonts, 314.0f, static_cast<float>(kH - 28u));
        etch::end_box();

        // Right pane (325px): Rich Markdown Narrative Dossier (TeX Math + Mermaid DAG + Node Table).
        etch::begin_box({
            .axis = etch::Axis::Col,
            .width = etch::Sizing::grow(),
            .height = etch::Sizing::grow(),
            .background = palette.surface,
        });
        zed_section_header(etch::str_lit("NARRATIVE DOSSIER"), etch::str_lit("INLAY DOC"), palette, fonts, palette.primary);
        panels.render_narrative_doc(palette, 325.0f, static_cast<float>(kH - 28u));
        etch::end_box();

        etch::end_box();
        etch::end_frame(ctx);
    };

    // Frame 1: evaluates initial TSX tree & renders both panels.
    render_inlay_frame();
    const InlaySurfaceStats stats_f1 = panels.telemetry_stats();
    CHECK(!stats_f1.has_error);
    CHECK(panels.telemetry_error().empty());
    CHECK(stats_f1.node_count > 10u);

    // Frame 2 (unchanged domain state, even with varying live Etch FrameStats): MUST run ZERO idle JS ticks!
    fstats.layout_ms = 0.72;
    fstats.prim_count = 358u;
    panels.sync_telemetry_state(&demo_dom, health, stats, palette, fstats);
    render_inlay_frame();
    const InlaySurfaceStats stats_f2 = panels.telemetry_stats();
    CHECK(!stats_f2.has_error);
    CHECK(stats_f2.js_ticks == stats_f1.js_ticks);

    // Render and verify headless PNG for StudioInlayPanels at 640x720.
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

    // Exercise InlayImageLoader thumbnail memory cache using the just-written valid PNG bytes.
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

// ============================================================================
// 7. Full StudioApp Headless Demo, Shortcuts, Command Palette & A11y Test
// ============================================================================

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
    CHECK(app.state().ui_lang == UiLang::Zh); // Default UI language is Chinese!
    CHECK(app.state().works.size() == 3u);
    CHECK(app.state().pages.size() == 4u);
    CHECK(app.state().active_dom.has_value());
    CHECK(app.state().active_dom->nodes.size() == 4u);
    CHECK(app.state().active_dom->nodes[0].track == "primary");
    CHECK(app.state().active_dom->nodes[2].track == "aside");
    CHECK(app.state().active_dom->metrics.unmasked_linf == 0);
    CHECK(app.inlay_panels().telemetry_error().empty());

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

    // Settle initial workspace layout
    for (int i = 0; i < 6; ++i) step_frame();

    // Verify key Studio A11y landmarks exist in Etch A11y tree!
    CHECK(etch::automation_assert_node(ctx, {.role = etch::A11yRole::Window,  .label_contains = etch::str_lit("Prism-T Studio")}));
    CHECK(etch::automation_assert_node(ctx, {.role = etch::A11yRole::Toolbar, .label_contains = etch::str_lit("Studio Title Bar")}));
    CHECK(etch::automation_assert_node(ctx, {.role = etch::A11yRole::Toolbar, .label_contains = etch::str_lit("Manga Stage Toolbar")}));
    CHECK(etch::automation_assert_node(ctx, {.role = etch::A11yRole::Region,  .label_contains = etch::str_lit("Works and Pages Catalog Dock")}));
    CHECK(etch::automation_assert_node(ctx, {.role = etch::A11yRole::Region,  .label_contains = etch::str_lit("Right Inspector Dock")}));
    CHECK(etch::automation_assert_node(ctx, {.role = etch::A11yRole::Status,  .label_contains = etch::str_lit("Studio Telemetry Status Bar")}));

    // Stage view mode keyboard shortcuts ('1', '2', '4', '3')
    step_frame(etch::Mod_None, SDLK_1);
    CHECK(app.state().view_mode == StageViewMode::Final);
    step_frame(etch::Mod_None, SDLK_2);
    CHECK(app.state().view_mode == StageViewMode::Raw);
    step_frame(etch::Mod_None, SDLK_4);
    CHECK(app.state().view_mode == StageViewMode::OpticalDiff);
    step_frame(etch::Mod_None, SDLK_3);
    CHECK(app.state().view_mode == StageViewMode::Split);

    // Ctrl+K opens Command Palette + A11y modal dialog landmark + fuzzy search check
    step_frame(etch::Mod_Primary, SDLK_K);
    CHECK(app.state().active_modal == ActiveModal::CommandPalette);
    step_frame();
    CHECK(etch::automation_assert_node(ctx, {.role = etch::A11yRole::Dialog, .label_contains = etch::str_lit("Command Palette")}));

    // Verify bilingual Command Palette search matches BOTH Chinese and English queries
    {
        auto has_cmd = [](const std::vector<StudioApp::PaletteEntry>& list, uint32_t cid) {
            for (const auto& e : list) {
                if (e.kind == 0u && e.cmd_id == cid) return true;
            }
            return false;
        };
        const auto zh_set = app.query_palette("设置");
        const auto en_set = app.query_palette("settings");
        CHECK(!zh_set.empty() && has_cmd(zh_set, etch::id("prismt.cmd.settings")));
        CHECK(!en_set.empty() && has_cmd(en_set, etch::id("prismt.cmd.settings")));
        CHECK(zh_set[0].title == zh_set[0].title_zh); // Zh active -> displays Chinese title

        const auto zh_exp = app.query_palette("导");
        const auto en_psd = app.query_palette("psd");
        CHECK(has_cmd(zh_exp, etch::id("prismt.cmd.export_psd")));
        CHECK(has_cmd(en_psd, etch::id("prismt.cmd.export_psd")));

        const auto zh_lang = app.query_palette("语言");
        const auto en_lang = app.query_palette("lang");
        CHECK(has_cmd(zh_lang, etch::id("prismt.cmd.toggle_lang")));
        CHECK(has_cmd(en_lang, etch::id("prismt.cmd.toggle_lang")));
    }

    // Escape closes Command Palette cleanly
    step_frame(etch::Mod_None, SDLK_ESCAPE);
    CHECK(app.state().active_modal == ActiveModal::None);

    // Ctrl+Shift+G toggles UI language live (Zh -> En -> Zh) and rebuilds InlayDoc & TSX telemetry cleanly
    const uint32_t rev_zh = app.inlay_panels().narrative_revision();
    step_frame(static_cast<uint16_t>(etch::Mod_Primary | etch::Mod_Shift), SDLK_G);
    CHECK(app.state().ui_lang == UiLang::En);
    step_frame();
    CHECK(app.inlay_panels().narrative_revision() != rev_zh);
    CHECK(app.inlay_panels().telemetry_error().empty());
    {
        const auto en_set = app.query_palette("设置"); // Chinese query still works while in En UI!
        CHECK(!en_set.empty());
        CHECK(en_set[0].title == en_set[0].title_en); // En active -> displays English title
    }
    step_frame(static_cast<uint16_t>(etch::Mod_Primary | etch::Mod_Shift), SDLK_G);
    CHECK(app.state().ui_lang == UiLang::Zh);
    step_frame();
    CHECK(app.inlay_panels().telemetry_error().empty());

    // Ctrl+Shift+L toggles Midnight Ink dark theme and crossfades palette via Oklab
    const uint32_t light_canvas_rgba = app.palette().canvas.pack_rgba8();
    step_frame(static_cast<uint16_t>(etch::Mod_Primary | etch::Mod_Shift), SDLK_L);
    CHECK(app.state().dark_mode);
    for (int i = 0; i < 30; ++i) step_frame();
    CHECK(app.palette().canvas.pack_rgba8() != light_canvas_rgba);

    // Switch back to Paper Light, verify headless pixel capture has non-trivial UI rendering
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

    // Mandatory shutdown order: app before Etch context
    app.shutdown();
    etch::destroy_context(ctx);
    etch::set_current_context(nullptr);
}

} // namespace

int main() {
    test_json_rfc8259();
    test_page_dom_lossless_mutation();
    test_domain_fixtures();
    test_theme_gpu_shaders_and_inbox();
    test_sakuga_vfx_and_canvas_stage();
    test_studio_inlay_panels();
    test_studio_app_end_to_end();

    if (g_failures > 0) {
        std::fprintf(stderr, "desktop_core_tests FAILED with %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("desktop_core_tests PASSED (all suites green)\n");
    return 0;
}
