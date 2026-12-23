#include "panel_controls.h"
#include <cstdio>

namespace prismt {
using namespace panel_controls;

void StudioApp::render_stage_toolbar_() {
    const UiLang lang = state_.ui_lang;
    const uint32_t kBarId = etch::id("prismt_stage_toolbar");
    const etch::Rect prev_b = etch::element_bounds(kBarId);
    const float bar_w = (prev_b.w > 100.0f)
        ? prev_b.w
        : (state_.viewport.x - (state_.left_dock_open ? state_.left_dock_width : 0.0f)
                             - (state_.right_dock_open ? state_.right_dock_width : 0.0f));
    // Reserve a separate row for the view tabs when the docks leave a narrow canvas.
    const bool two_rows = bar_w < 720.0f;
    const bool wide = bar_w >= 1080.0f;
    const bool compact_bar = (bar_w < 880.0f);

    etch::begin_box({
        .id = kBarId,
        .axis = two_rows ? etch::Axis::Col : etch::Axis::Row,
        .width = etch::Sizing::grow(),
        .height = etch::Sizing::fixed(two_rows ? 72.0f : 38.0f),
        .padding = etch::Padding::xy(compact_bar ? 6.0f : 8.0f, two_rows ? 4.0f : 0.0f),
        .gap = two_rows ? 4.0f : compact_bar ? 3.0f : 4.0f,
        .align_y = etch::AlignY::Center,
        .background = palette_.surface,
        .border_color = palette_.border,
        .clip_children = true,
        .border_sides = {0.0f, 0.0f, 0.0f, 1.0f},
    });
    etch::set_a11y_override({
        .element_id = kBarId,
        .role = etch::A11yRole::Toolbar,
        .label = etch::str_lit("Manga Stage Toolbar"),
        .has_role = true,
        .has_label = true,
    });

    const auto begin_row = [&] {
        etch::begin_box({.axis = etch::Axis::Row, .width = etch::Sizing::grow(),
                         .height = etch::Sizing::fixed(30), .gap = bar_w < 420 ? 2.f : 4.f,
                         .align_y = etch::AlignY::Center});
    };
    if (two_rows) begin_row();
    const uint32_t kModeHero = etch::id("prismt_stage_mode_hero");
    const float tab_pad = compact_bar ? 6.0f : 9.0f;
    etch::begin_box({
        .axis = etch::Axis::Row,
        .width = etch::Sizing::fit(),
        .height = etch::Sizing::fixed(32.0f),
        .padding = etch::Padding::all(2.0f),
        .gap = 2.0f,
        .align_y = etch::AlignY::Center,
        .background = palette_.chrome,
        .border_color = palette_.border,
        .border_width = 1.0f,
        .radius = etch::Corners::all(9.0f),
        .continuous_corners = true,
    });
    if (comic_pill_tab(etch::id("prismt_vm_final"), kModeHero, tr(lang, "成图", "Final"), etch::kInvalidIcon,
                       state_.view_mode == StageViewMode::Final, palette_, fonts_, -1, tab_pad)) {
        set_view_mode(StageViewMode::Final);
    }
    etch::set_tooltip(etch::id("prismt_vm_final"), tr(lang, "译文成图 (1)", "Final Composite (1)"));
    if (comic_pill_tab(etch::id("prismt_vm_raw"), kModeHero, tr(lang, "原图", "Raw"), etch::kInvalidIcon,
                       state_.view_mode == StageViewMode::Raw, palette_, fonts_, -1, tab_pad)) {
        set_view_mode(StageViewMode::Raw);
    }
    etch::set_tooltip(etch::id("prismt_vm_raw"), tr(lang, "原始漫画图 (2)", "Original Raw Page (2)"));
    if (comic_pill_tab(etch::id("prismt_vm_clean"), kModeHero, tr(lang, "底图", "Clean"), etch::kInvalidIcon,
                       state_.view_mode == StageViewMode::CleanZ0, palette_, fonts_, -1, tab_pad)) {
        set_view_mode(StageViewMode::CleanZ0);
    }
    etch::set_tooltip(etch::id("prismt_vm_clean"), tr(lang, "去字底图 Z0 (3)", "Clean Z0 Inpainted Plate (3)"));
    if (comic_pill_tab(etch::id("prismt_vm_split"), kModeHero, tr(lang, "斜切", "Split"),
                       compact_bar ? etch::kInvalidIcon : icons_.slash_split,
                       state_.view_mode == StageViewMode::Split, palette_, fonts_, -1, tab_pad)) {
        set_view_mode(StageViewMode::Split);
    }
    etch::set_tooltip(etch::id("prismt_vm_split"), tr(lang, "斜切对比 (4)", "Diagonal Split Compare (4)"));
    if (comic_pill_tab(etch::id("prismt_vm_diff"), kModeHero, tr(lang, "差异", "Diff"), etch::kInvalidIcon,
                       state_.view_mode == StageViewMode::OpticalDiff, palette_, fonts_, -1, tab_pad)) {
        set_view_mode(StageViewMode::OpticalDiff);
    }
    etch::set_tooltip(etch::id("prismt_vm_diff"), tr(lang, "像素差异热力图 (5)", "Optical Diff Heatmap (5)"));
    etch::end_box();

    if (state_.view_mode == StageViewMode::Split) {
        if (compact_chip(etch::id("prismt_slash_deg"), etch::str_lit("10°"), etch::kInvalidIcon,
                         state_.slash_diagonal, palette_.impact, palette_, fonts_, 24.0f,
                         tr_cstr(lang, "切换 10° 斜切对比线", "Toggle 10° diagonal split blade"))) {
            state_.slash_diagonal = !state_.slash_diagonal;
        }
    }

    if (state_.undo_stack.can_undo() || state_.undo_stack.can_redo()) {
        etch::box({.width = etch::Sizing::fixed(1.0f), .height = etch::Sizing::fixed(16.0f), .background = palette_.border});
        if (mini_icon_btn(etch::id("prismt_tb_undo"), icons_.undo,
                          state_.undo_stack.can_undo() ? palette_.ink : palette_.border_strong, palette_,
                          tr_cstr(lang, "撤销 (Ctrl+Z)", "Undo (Ctrl+Z)"))) {
            if (state_.undo_stack.can_undo()) undo_page_edit_();
        }
        if (mini_icon_btn(etch::id("prismt_tb_redo"), icons_.redo,
                          state_.undo_stack.can_redo() ? palette_.ink : palette_.border_strong, palette_,
                          tr_cstr(lang, "重做 (Ctrl+Shift+Z)", "Redo (Ctrl+Shift+Z)"))) {
            if (state_.undo_stack.can_redo()) redo_page_edit_();
        }
    }

    if (two_rows) {
        etch::end_box();
        begin_row();
    } else
        etch::box({.width = etch::Sizing::fixed(1.0f), .height = etch::Sizing::fixed(16.0f), .background = palette_.border});

    if (compact_chip(etch::id("prismt_ov_boxes"), wide ? tr(lang, "气泡框", "Boxes") : etch::Str{}, icons_.layout_grid,
                     state_.show_boxes, palette_.primary, palette_, fonts_, 24.0f,
                     tr_cstr(lang, "显示/隐藏气泡框 (B)", "Toggle Bubble Boxes (B)"))) {
        state_.show_boxes = !state_.show_boxes;
    }
    if (compact_chip(etch::id("prismt_ov_flow"), wide ? tr(lang, "阅读流", "Flow") : etch::Str{}, icons_.flow_dag,
                     state_.show_flow_dag, palette_.impact, palette_, fonts_, 24.0f,
                     tr_cstr(lang, "显示/隐藏阅读顺序流 (F)", "Toggle Reading-Order Flow (F)"))) {
        state_.show_flow_dag = !state_.show_flow_dag;
    }
    if (!state_.pages.empty() && compact_chip(etch::id("reader_start"), compact_bar ? etch::Str{} : tr(lang,"阅读","Read"), icons_.manga_page,
                     false,palette_.primary,palette_,fonts_,24.f,tr_cstr(lang,"沉浸阅读 (R)","Reader (R)"))) open_reader_(false);
    if (compact_chip(etch::id("prismt_ov_loupe"), wide ? tr(lang, "放大镜", "Loupe") : etch::Str{}, icons_.loupe,
                     state_.loupe_enabled, palette_.cyan, palette_, fonts_, 24.0f,
                     tr_cstr(lang, "开启/关闭像素放大镜 (Z)", "Toggle Optical Pixel Loupe (Z)"))) {
        state_.loupe_enabled = !state_.loupe_enabled;
    }
    if (compact_chip(etch::id("prismt_ov_draw"), wide ? tr(lang, "画新框", "New Box") : etch::Str{}, icons_.crosshair,
                     state_.tool == CanvasTool::DrawBox, palette_.amber, palette_, fonts_, 24.0f,
                     tr_cstr(lang, "手动框选新建文本框 (N)", "Draw Manual Text Box (N)"))) {
        state_.tool = (state_.tool == CanvasTool::DrawBox) ? CanvasTool::Select : CanvasTool::DrawBox;
    }

    etch::box({.width = etch::Sizing::grow(), .height = etch::Sizing::fixed(1.0f)});

    if (!compact_bar && mini_icon_btn(etch::id("prismt_zm_out"), icons_.minus, palette_.ink, palette_, tr_cstr(lang, "缩小", "Zoom out"))) {
        canvas_.zoom_by(0.84f);
    }
    char z_buf[16] = {};
    std::snprintf(z_buf, sizeof(z_buf), "%.0f%%", state_.last_canvas_zoom * 100.0f);
    if (compact_chip(etch::id("prismt_zm_fit"), etch::str_cstr(z_buf), etch::kInvalidIcon,
                     false, palette_.primary, palette_, fonts_, 24.0f, tr_cstr(lang, "适应视口 (0)", "Fit page to viewport (0)"))) {
        canvas_.reset_fit();
    }
    if (!compact_bar && mini_icon_btn(etch::id("prismt_zm_in"), icons_.plus, palette_.ink, palette_, tr_cstr(lang, "放大", "Zoom in"))) {
        canvas_.zoom_by(1.18f);
    }

    etch::box({.width = etch::Sizing::fixed(1.0f), .height = etch::Sizing::fixed(16.0f), .background = palette_.border});

    if (mini_icon_btn(etch::id("prismt_pg_prev"), icons_.chevron_left, palette_.ink, palette_, tr_cstr(lang, "上一页 ([)", "Previous page ([)"))) {
        step_page_(-1);
    }
    int cur_page_num = 0;
    for (size_t i = 0u; i < state_.pages.size(); ++i) {
        if (state_.pages[i].id == state_.selected_page_id) {
            cur_page_num = static_cast<int>(i) + 1;
            break;
        }
    }
    char step_buf[24] = {};
    std::snprintf(step_buf, sizeof(step_buf), "%d/%zu", cur_page_num, state_.pages.size());
    etch::text(etch::str_cstr(step_buf), {
        .color = palette_.ink_secondary,
        .font_size_px = 11.0f,
        .font_id = fonts_.mono,
        .wrap = false,
        .opentype_flags = etch::OpenTypeFlag_TabularNums,
    });
    if (mini_icon_btn(etch::id("prismt_pg_next"), icons_.chevron_right, palette_.ink, palette_, tr_cstr(lang, "下一页 (])", "Next page (])"))) {
        step_page_(+1);
    }

    etch::box({.width = etch::Sizing::fixed(1.0f), .height = etch::Sizing::fixed(16.0f), .background = palette_.border});

    if (compact_chip(etch::id("prismt_act_retrans"), wide ? tr(lang, "重译", "Retranslate") : etch::Str{}, icons_.sparkles,
                     state_.retranslate_request != 0, palette_.impact, palette_, fonts_, 24.0f,
                     tr_cstr(lang, "使用 LLM 重新翻译当前页", "Retranslate active page with LLM"))) {
        retranslate_active_page_();
    }
    const auto export_id = etch::id("prismt_export_menu");
    const auto popup = etch::id("prismt_export_options");
    if (compact_chip(export_id, bar_w < 460 ? etch::Str{} : tr(lang, "导出", "Export"), icons_.download,
                     etch::is_popup_open(popup) || state_.exports_in_flight != 0, palette_.primary, palette_, fonts_,
                     26, tr_cstr(lang, "导出页面或作品", "Export page or work")))
        etch::open_popup(popup);
    if (etch::begin_popup({.id = popup, .trigger_id = export_id, .width = etch::Sizing::fixed(246),
                           .background = palette_.surface, .border_color = palette_.border,
                           .attach_to_trigger = true})) {
        const auto item = [&](uint32_t id, etch::Str label, PendingDialogKind kind, bool enabled) {
            if (etch::menu_item({.id = id, .label = label, .disabled = !enabled}))
                start_export_dialog_(kind);
        };
        const bool page = state_.selected_page_id > 0;
        const bool work = state_.selected_work_id > 0;
        item(etch::id("prismt_act_png"), tr(lang, "当前页 · PNG", "Current page · PNG"),
             PendingDialogKind::SaveCompositePng, page);
        item(etch::id("prismt_act_psd"), tr(lang, "分层文件 · PSD", "Layered page · PSD"),
             PendingDialogKind::SavePsd, page);
        etch::menu_separator();
        item(etch::id("prismt_act_cbz"), tr(lang, "整部作品 · CBZ", "Entire work · CBZ"),
             PendingDialogKind::SaveCbz, work);
        item(etch::id("prismt_act_batch"), tr(lang, "批量导出 PNG 到文件夹", "Export PNGs to folder"),
             PendingDialogKind::BatchExportFolder, work);
        etch::end_popup();
    }
    if (two_rows) etch::end_box();
    etch::end_box();
}
} // namespace prismt
