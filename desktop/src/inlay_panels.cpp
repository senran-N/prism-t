#include "inlay_panels.h"

#include "json.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <numeric>
#include <sstream>
#include <unordered_map>
#include <utility>

namespace prismt {

namespace {

EtchColor to_c_color(etch::Color c) noexcept {
    return EtchColor{c.r, c.g, c.b, c.a};
}

EtchStr to_c_str(const std::string& s) noexcept {
    return EtchStr{s.data(), static_cast<uint32_t>(s.size()), false};
}

etch::Color with_alpha(etch::Color c, uint8_t a) noexcept {
    c.a = a;
    return c;
}

std::string_view utf8_prefix(std::string_view text, size_t max_bytes) {
    size_t end = std::min(text.size(), max_bytes);
    while (end > 0 && end < text.size() && (static_cast<unsigned char>(text[end]) & 0xc0) == 0x80) --end;
    return text.substr(0, end);
}

std::string review_excerpt(std::string_view text) {
    const auto prefix = utf8_prefix(text, 192);
    return prefix.size() < text.size() ? std::string(prefix) + "…" : std::string(prefix);
}

std::string sanitize_mermaid_label(const std::string& raw, size_t max_chars = 22u) {
    std::string out;
    out.reserve(std::min(raw.size(), max_chars));
    for (char ch : utf8_prefix(raw, max_chars)) {
        if (ch == '"' || ch == '[' || ch == ']' || ch == '{' || ch == '}' ||
            ch == '(' || ch == ')' || ch == '|' || ch == ';' || ch == '<' || ch == '>') {
            out.push_back(' ');
        } else if (ch == '\r' || ch == '\n' || ch == '\t') {
            out.push_back(' ');
        } else {
            out.push_back(ch);
        }
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    size_t lead = 0u;
    while (lead < out.size() && out[lead] == ' ') ++lead;
    if (lead > 0u) out.erase(0u, lead);
    return out.empty() ? std::string("node") : out;
}

// Render OCR and translated dialogue literally inside the Markdown dossier.
std::string markdown_text(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    for (char c : raw) {
        if (c == '\r' || c == '\n' || c == '\t') {
            out.push_back(' ');
        } else {
            if (std::string_view("\\`*_[]<>!~$|#").find(c) != std::string_view::npos) out.push_back('\\');
            out.push_back(c);
        }
    }
    return out;
}

std::string format_fixed(double v, int decimals) {
    char buf[48] = {};
    const int n = std::snprintf(buf, sizeof(buf), "%.*f", decimals, v);
    return (n > 0) ? std::string(buf, static_cast<size_t>(n)) : std::string("0");
}

// The host owns drafts and undo. The surface emits stable IDs (never row indices),
// so a newly imported face cannot change the typeface of an open bubble.
constexpr char kTypographyTsx[] = R"TSX(
function render(s) {
  if (!s.faces) return <Col/>;
  const zh = s.lang === 'zh';
  const v = s.orientation === 'vertical';
  const send = (field,value) => action('typography', {node:s.node,field,value});
  const align = [
    {value:'auto',label:zh?'原位':'Auto'},
    {value:'start',label:v?(zh?'顶端':'Top'):(zh?'左侧':'Left')},
    {value:'center',label:zh?'居中':'Center'},
    {value:'end',label:v?(zh?'底端':'Bottom'):(zh?'右侧':'Right')}
  ];
  return <Col width={-1} gap={7}>
    <Row width={-1} gap={6} alignItems="center">
      <Combobox id="typeface" ariaLabel={zh?'字体':'Typeface'} cls="flex-1" value={s.face}
         emptyText={zh?'没有匹配的字体':'No matching fonts'} placeholder={zh?'搜索字体':'Search fonts'} onChange={id=>send('face',id)}>
        {s.faces.map(f=><Option id={'face_'+f.id} key={f.id} label={f.label} value={f.id}/>)}
      </Combobox>
      {s.canImport && <Button id="font_import" size="sm" variant="ghost" onClick={()=>send('import',true)}>{zh?'导入字体':'Import'}</Button>}
    </Row>
    <RadioGroup id="writing" ariaLabel={zh?'书写方向':'Writing direction'} orientation="horizontal" value={s.orientation}
      items={[{value:'vertical',label:zh?'竖排':'Vertical'},{value:'horizontal',label:zh?'横排':'Horizontal'}]}
      onChange={value=>send('orientation',value)}/>
    <ToggleGroup id="alignment" ariaLabel={zh?'对齐方式':'Alignment'} cls="w-full" value={s.align} items={align}
      onChange={value=>send('align',value)}/>
    {['tracking','leading'].map(field=>{
      const track = field === 'tracking';
      const label = track ? (zh?'字距':'Tracking') : v ? (zh?'列距':'Columns') : (zh?'行距':'Leading');
      const reset = track ? -1 : 0;
      const auto = s[field] === reset;
      const val = auto ? (track ? .04 : 1.22) : s[field];
      return <Row key={field} width={-1} alignItems="center" gap={6}>
        <Text>{label}</Text>
        <Slider id={field} ariaLabel={label} size="sm" cls="flex-1" min={track?-.1:.9} max={track?1:3} step={.01}
          showValue={false} value={val} onChange={value=>send(field,Math.round(value*100)/100)}/>
        <Text mono width={72}>{auto ? (zh?'自动':'Auto') : val.toFixed(2)+' em'}</Text>
        <Button id={'reset_'+field} size="sm" variant="ghost" disabled={auto} onClick={()=>send(field,reset)}>{zh?'重置':'Reset'}</Button>
      </Row>;
    })}
  </Col>;
}
)TSX";
constexpr char kQualityTsxScript[] = R"TSX(
function render(s) {
  const zh = s.lang !== 'en';
  const ink = s.dark ? '#F3F1FF' : '#1D1A4A';
  const muted = s.dark ? '#C5C0DE' : '#514D69';
  const paper = s.dark ? '#171432' : '#FFFFFF';
  const border = s.dark ? '#47408C' : '#DCDAF0';
  if (!s.page_id) {
    return <Col width={-1} padding={12}><Text color={muted}>
      {s.loading ? (zh ? '正在读取页面检测结果…' : 'Loading page measurements…')
                 : (zh ? '选择书架中的页面查看检测结果。' : 'Select a page to see its measurements.')}
    </Text></Col>;
  }
  const rows = s.review;
  const offset = s.offset;
  const status = !s.measured ? (zh ? '未验证' : 'Unverified') :
      s.exact ? (zh ? '逐像素一致' : 'Pixel-exact') : (zh ? '检测到差异' : 'Discrepancy');
  return <Scroll id="quality_scroll" width={-1} height={-1}>
    <Col width={-1} padding={10} gap={10}>
      <Text bold color={ink}>{s.filename}</Text>
      <Card width={-1} padding={10} gap={6} bg={paper} borderColor={border} borderWidth={1} radius={8}>
        <Row width={-1} justify="between" alignItems="center">
          <Text bold color={ink}>{zh ? '非掩膜原画' : 'Unmasked artwork'}</Text>
          <Badge variant={!s.measured ? 'outline' : s.exact ? 'success' : 'danger'}>{status}</Badge>
        </Row>
        {s.measured ? <Col gap={4}>
          <Text mono color={muted}>{(zh ? '受保护像素  ' : 'Protected pixels  ') + s.pixels}</Text>
          <Text mono color={muted}>{(zh ? '最大通道差值  ' : 'Max channel difference  ') + s.linf}</Text>
          <Text mono color={muted}>{(zh ? '逐像素一致率  ' : 'Matching pixels  ') + s.ratio}</Text>
        </Col> : <Text color={muted}>{zh ? '没有可核验的受保护像素测量记录。' : 'No verifiable measurement of protected pixels.'}</Text>}
      </Card>
      <Text bold color={ink}>{zh ? '文字复核' : 'Text review'}</Text>
      {s.reviewed && <Text color={muted}>{zh ? '页面已标记为人工已审' : 'Page marked as reviewed'}</Text>}
      <Text color={muted}>{!s.total ? (zh ? '本页没有文字节点。' : 'This page has no text nodes.') :
          s.flagged ? (zh ? s.flagged + ' / ' + s.total + ' 个节点标记为待复核' : s.flagged + ' of ' + s.total + ' nodes flagged') :
                        (zh ? '没有标记为待复核的节点。' : 'No nodes flagged for review.')}</Text>
      {s.flagged > rows.length && <Row gap={6} alignItems="center">
        {offset > 0 && <Button text={zh ? '上一组' : 'Previous'} onClick={() => action('review_group', {page:s.page_id, offset:s.prev})} />}
        <Text mono color={muted}>{(offset + 1) + '–' + (offset + rows.length) + ' / ' + s.flagged}</Text>
        {offset + rows.length < s.flagged && <Button text={zh ? '下一组' : 'Next'} onClick={() => action('review_group', {page:s.page_id, offset:s.next})} />}
      </Row>}
      {rows.map(n =>
        <Card key={n.index} width={-1} padding={8} gap={4} bg={paper} borderColor={border} borderWidth={1} radius={8}>
          <Button id={'review_node_' + n.index} text={(zh ? '编辑节点 #' : 'Edit node #') + n.order}
            onClick={() => action('edit_review_node', {page:s.page_id, node:n.id, index:n.index})} />
          {n.text && <Text color={ink}>{n.text}</Text>}
          {n.reason && <Text color={muted}>{n.reason}</Text>}
        </Card>)}
      {(s.analyze_ms > 0 || s.render_ms > 0) && <Col gap={3}>
        {s.analyze_ms > 0 && <Text mono color={muted}>{(zh ? '分析  ' : 'Analysis  ') + s.analyze_ms.toFixed(1) + ' ms'}</Text>}
        {s.render_ms > 0 && <Text mono color={muted}>{(zh ? '排版  ' : 'Typesetting  ') + s.render_ms.toFixed(1) + ' ms'}</Text>}
      </Col>}
    </Col>
  </Scroll>;
}
)TSX";

}

StudioInlayPanels::~StudioInlayPanels() noexcept {
    shutdown();
}

void StudioInlayPanels::init(etch::Context* ctx, bool eager_quality_surface) noexcept {
    if (!ctx) return;
    ctx_ = ctx;

    if (!narrative_doc_) {
        InlayDocConfig cfg = inlay::doc_config_default();
        narrative_doc_ = inlay::create_doc(ctx, &cfg);
    }

    if (eager_quality_surface) {
        ensure_quality_surface();
    }

    if (!thumb_loader_) {
        InlayImageLoaderDesc ldesc = inlay::image_loader_desc_default();
        ldesc.max_entries = 128u;
        ldesc.max_vram_bytes = 64u * 1024u * 1024u;
        thumb_loader_ = inlay::create_image_loader(ctx, &ldesc);
    }
}

std::vector<JsonValue> StudioInlayPanels::render_typography(const JsonValue& state) {
    if (!type_surface_) {
        auto desc = inlay::surface_desc_default();
        type_surface_ = inlay::create_surface(ctx_, &desc);
        if (!type_surface_)
            return {};
        inlay_surface_bind_action(
            type_surface_, ETCH_STR_LIT("typography"),
            [](InlaySurface*, EtchStr args, void* user) {
                auto* panels = static_cast<StudioInlayPanels*>(user);
                auto event = parse_json(std::string_view(args.chars, args.length));
                if (event.ok)
                    panels->type_events_.push_back(std::move(event.value));
                etch::request_redraw(panels->ctx_);
            },
            this);
        inlay_surface_set_script(type_surface_, {kTypographyTsx, sizeof(kTypographyTsx) - 1, true});
        set_locale(last_locale_);
    }
    auto json = state.dump();
    if (json != last_type_json_ && inlay_surface_set_state_json(type_surface_, to_c_str(json)))
        last_type_json_ = std::move(json);
    auto view = inlay::surface_view_desc_default();
    view.id = etch::id("type_controls");
    view.height_px = 0;
    view.width_px = 0;
    view.fit_height = true;
    inlay::surface_view(type_surface_, &view);
    return std::exchange(type_events_, {});
}

void StudioInlayPanels::ensure_quality_surface() noexcept {
    if (!ctx_ || quality_surface_) return;
    InlaySurfaceDesc sdesc = inlay::surface_desc_default();
    sdesc.disable_jsx = false;
    quality_surface_ = inlay::create_surface(ctx_, &sdesc);
    if (quality_surface_) {
        const EtchStr script_str{
            kQualityTsxScript,
            static_cast<uint32_t>(sizeof(kQualityTsxScript) - 1u),
            true,
        };
        inlay_surface_bind_action(quality_surface_, ETCH_STR_LIT("edit_review_node"),
            [](InlaySurface*, EtchStr args, void* self) {
                const auto parsed = parse_json(std::string_view(args.chars, args.length));
                if (parsed.ok) static_cast<StudioInlayPanels*>(self)->review_selection_ = ReviewNodeSelection{
                    parsed.value.get_string("page"), parsed.value.get_string("node"), parsed.value.get_int("index", -1)};
            }, this);
        inlay_surface_bind_action(quality_surface_, ETCH_STR_LIT("review_group"),
            [](InlaySurface*, EtchStr args, void* self) {
                auto& panels = *static_cast<StudioInlayPanels*>(self);
                const auto parsed = parse_json(std::string_view(args.chars, args.length));
                if (parsed.ok && parsed.value.get_string("page") == std::to_string(panels.quality_page_id_)) {
                    panels.review_offset_ = static_cast<size_t>(std::max(0, parsed.value.get_int("offset")));
                    etch::request_redraw(panels.ctx_);
                }
            }, this);
        inlay_surface_set_script(quality_surface_, script_str);
        set_locale(last_locale_);
        if (!last_quality_json_.empty()) {
            inlay_surface_set_state_json(quality_surface_, to_c_str(last_quality_json_));
        }
    }
}

void StudioInlayPanels::shutdown() noexcept {
    if (type_surface_) inlay_surface_destroy(type_surface_);
    type_surface_=nullptr;
    last_type_json_.clear();
    type_events_.clear();
    if (thumb_loader_) {
        inlay_image_loader_destroy(thumb_loader_);
        thumb_loader_ = nullptr;
    }
    if (quality_surface_) {
        inlay_surface_destroy(quality_surface_);
        quality_surface_ = nullptr;
    }
    if (narrative_doc_) {
        inlay_doc_destroy(narrative_doc_);
        narrative_doc_ = nullptr;
    }
    last_narrative_md_.clear();
    last_quality_json_.clear();
    review_selection_.reset();
    quality_page_id_ = 0;
    review_offset_ = 0;
    ctx_ = nullptr;
}

void StudioInlayPanels::set_locale(UiLang lang) noexcept {
    last_locale_ = lang;
    const bool zh = (lang == UiLang::Zh);
    InlayUiStringsDesc ui = inlay::ui_strings_desc_default();
    if (zh) {
        ui.copy = ETCH_STR_LIT("复制");
        ui.copied = ETCH_STR_LIT("已复制");
        ui.select_placeholder = ETCH_STR_LIT("请选择...");
        ui.menu_label = ETCH_STR_LIT("菜单");
        ui.back_label = ETCH_STR_LIT("返回");
        ui.prev_label = ETCH_STR_LIT("上一页");
        ui.next_label = ETCH_STR_LIT("下一页");
        ui.field_required = ETCH_STR_LIT("此项为必填");
        ui.no_results = ETCH_STR_LIT("暂无结果");
        ui.search_placeholder = ETCH_STR_LIT("搜索...");
        ui.close_label = ETCH_STR_LIT("关闭");
    } else {
        ui.copy = ETCH_STR_LIT("Copy");
        ui.copied = ETCH_STR_LIT("Copied");
        ui.select_placeholder = ETCH_STR_LIT("Select...");
        ui.menu_label = ETCH_STR_LIT("Menu");
        ui.back_label = ETCH_STR_LIT("Back");
        ui.prev_label = ETCH_STR_LIT("Previous");
        ui.next_label = ETCH_STR_LIT("Next");
        ui.field_required = ETCH_STR_LIT("Required");
        ui.no_results = ETCH_STR_LIT("No results");
        ui.search_placeholder = ETCH_STR_LIT("Search...");
        ui.close_label = ETCH_STR_LIT("Close");
    }
    if (narrative_doc_) {
        inlay::doc_set_ui_strings(narrative_doc_, &ui);
    }
    if (type_surface_) {
        inlay::surface_set_locale(type_surface_, zh ? ETCH_STR_LIT("zh-CN") : ETCH_STR_LIT("en-US"));
        inlay::surface_set_ui_strings(type_surface_, &ui);
    }
    if (quality_surface_) {
        inlay::surface_set_locale(quality_surface_, zh ? ETCH_STR_LIT("zh-CN") : ETCH_STR_LIT("en-US"));
        inlay::surface_set_ui_strings(quality_surface_, &ui);
    }
}

void StudioInlayPanels::sync_narrative_doc(
    const Work* work,
    const PageDomModel* page,
    const WorkPersonas* personas,
    UiLang lang)
{
    if (!narrative_doc_) return;

    const bool zh = (lang == UiLang::Zh);
    std::ostringstream md;
    const std::string work_title = (work && !work->title.empty())
        ? work->title
        : (zh ? std::string("Prism-T 光学档案") : std::string("Prism-T Optical Dossier"));
    md << "# " << markdown_text(work_title) << "\n\n";

    if (page) {
        const std::string fname = !page->summary.filename.empty() ? page->summary.filename : "—";
        const std::string profile = !page->format_profile.empty() ? page->format_profile : "—";
        const std::string tlang = !page->target_lang.empty() ? page->target_lang : "—";
        const std::string status(page->summary.status.empty() ? "—" : tr_page_status(lang, page->summary.status));
        if (zh) {
            md << "**页面** `" << fname << "` · `" << page->width << "x" << page->height
               << "` · 版式 `" << profile << "` · 目标 `" << tlang
               << "` · 状态 `" << status << "`\n\n";
        } else {
            md << "**Page** `" << fname << "` · `" << page->width << "x" << page->height
               << "` · Profile `" << profile << "` · Target `" << tlang << "` · Status `" << status << "`\n\n";
        }

        if (personas && !personas->relations.empty()) {
            std::unordered_map<int64_t, std::string> char_names;
            for (const Character& ch : personas->characters) {
                const std::string label = !ch.name_target.empty() ? ch.name_target
                                        : (!ch.name_raw.empty() ? ch.name_raw : ch.cluster_key);
                char_names[ch.id] = sanitize_mermaid_label(label, 18u);
            }
            md << (zh ? "## 角色称谓关系图\n\n" : "## Character Relation Graph\n\n");
            md << "```mermaid\nflowchart LR\n";
            const size_t max_rels = std::min<size_t>(personas->relations.size(), 12u);
            for (size_t r = 0u; r < max_rels; ++r) {
                const CharacterRelation& rel = personas->relations[r];
                const auto it_from = char_names.find(rel.from_char_id);
                const auto it_to = char_names.find(rel.to_char_id);
                const std::string prefix = zh ? "角色 " : "Char ";
                const std::string from_lbl = (it_from != char_names.end()) ? it_from->second : (prefix + std::to_string(rel.from_char_id));
                const std::string to_lbl = (it_to != char_names.end()) ? it_to->second : (prefix + std::to_string(rel.to_char_id));
                const std::string edge_lbl = sanitize_mermaid_label(
                    !rel.honorific_target.empty() ? rel.honorific_target : rel.register_note, 14u);
                md << "C" << rel.from_char_id << "[\"" << from_lbl << "\"]"
                   << " -- \"" << edge_lbl << "\" --> "
                   << "C" << rel.to_char_id << "[\"" << to_lbl << "\"]\n";
            }
            md << "```\n\n";
        }

        md << (zh ? "## 当前页文本节点\n\n" : "## Active Page Nodes\n\n");
        if (page->nodes.empty()) {
            md << (zh ? "_当前页面暂无已检测文本节点。_\n" : "_No detected text nodes on this page._\n");
        } else {
            std::vector<size_t> order(page->nodes.size());
            std::iota(order.begin(), order.end(), 0u);
            std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
                return page->nodes[a].reading_order < page->nodes[b].reading_order;
            });
            for (size_t i : order) {
                const TextNodeView& n = page->nodes[i];
                const int ord = display_reading_order(*page, i);
                md << "**#" << ord << " · " << tr_track(lang, n.track);
                if (n.uncertainty.needs_review) md << (zh ? " · 待复核" : " · Flagged");
                if (n.keep_original) md << (zh ? " · 保留原字" : " · Keep original");
                md << "**\n\n";
                const auto& source = n.source_text.empty() ? n.ocr_text : n.source_text;
                md << (zh ? "原文　" : "Source　") << (source.empty() ? "—" : markdown_text(source)) << "\n\n"
                   << (zh ? "译文　" : "Target　") << (n.target_text.empty() ? "—" : markdown_text(n.target_text)) << "\n\n";
            }
        }
    } else {
        if (zh) {
            md << "尚未加载页面。请在左侧选择漫画页面，或点击「导入漫画」开始处理。\n";
        } else {
            md << "No active page loaded. Select a manga page on the left or click Import Manga to begin.\n";
        }
    }

    const std::string next_md = md.str();
    if (next_md == last_narrative_md_) {
        return;
    }
    last_narrative_md_ = next_md;
    inlay_doc_set_utf8(narrative_doc_, to_c_str(last_narrative_md_));
}

InlayDocResult StudioInlayPanels::render_narrative_doc(
    const MangaPalette& palette,
    float avail_width,
    std::optional<float> fixed_height) noexcept
{
    InlayDocResult res = {};
    if (!narrative_doc_) return res;

    InlayDocStyle st = inlay::doc_style_default();
    st.has_background = true;
    st.background = to_c_color(palette.surface);
    st.text_color = to_c_color(palette.ink);
    st.muted_color = to_c_color(palette.ink_muted);
    st.heading_color = to_c_color(palette.ink);
    st.link_color = to_c_color(palette.impact);
    st.code_bg = to_c_color(palette.chrome);
    st.code_border = to_c_color(palette.border_strong);
    st.code_color = to_c_color(palette.ink);
    st.code_header_bg = to_c_color(palette.subtle_tint);
    st.inline_code_bg = to_c_color(palette.subtle_tint);
    st.inline_code_border = to_c_color(palette.border);
    st.inline_code_color = to_c_color(palette.primary);
    st.quote_bg = to_c_color(palette.chrome);
    st.quote_border = to_c_color(palette.impact);
    st.table_bg = to_c_color(palette.surface);
    st.table_zebra_bg = to_c_color(with_alpha(palette.subtle_tint, palette.dark ? 110u : 150u));
    st.table_header_bg = to_c_color(palette.chrome);
    st.table_header_color = to_c_color(palette.ink);
    st.table_border = to_c_color(palette.border);
    st.highlight_bg = to_c_color(with_alpha(palette.impact, 48u));
    st.selection_color = to_c_color(palette.selection);
    st.font_id = etch::kFontSans;
    st.bold_font_id = etch::kFontBold;
    st.mono_font_id = etch::kFontMono;
    st.line_height_scale = 1.42f;
    st.code_border_width = 1.25f;
    st.quote_border_width = 3.0f;
    st.table_border_width = 1.0f;
    st.alert_colors[0] = to_c_color(palette.primary);
    st.alert_colors[1] = to_c_color(palette.emerald);
    st.alert_colors[2] = to_c_color(palette.impact);
    st.alert_colors[3] = to_c_color(palette.amber);
    st.alert_colors[4] = to_c_color(palette.danger);

    InlayDocViewDesc vd = inlay::doc_view_desc_default();
    vd.id = etch::id("prismt_narrative_inlay_doc");
    vd.width_px = std::max(120.0f, avail_width);
    vd.height_px = (fixed_height && *fixed_height > 0.0f) ? *fixed_height : 0.0f;
    vd.font_size_px = 12.5f;
    vd.block_padding_px = 6.0f;
    vd.block_gap_px = 6.0f;
    vd.table_cell_padding_x = 4.5f;
    vd.table_cell_padding_y = 4.0f;
    vd.table_radius_px = 8.0f;
    vd.hide_code_copy_button = true;
    vd.style = &st;

    return inlay::doc_view(narrative_doc_, &vd);
}

void StudioInlayPanels::sync_quality_state(
    const PageDomModel* page,
    const MangaPalette& palette, UiLang lang, bool loading)
{
    if (!quality_surface_) return;
    JsonValue j = JsonValue::object();
    j.set("dark", palette.dark);
    j.set("lang", ui_lang_code(lang));
    j.set("loading", loading && !page);
    const auto page_id = page ? page->summary.id : 0;
    if (quality_page_id_ != page_id) {
        quality_page_id_ = page_id;
        review_offset_ = 0;
    }
    if (page) {
        j.set("page_id", std::to_string(page->summary.id));
        j.set("filename", page->summary.filename);
        j.set("reviewed", page->summary.status == "reviewed");
        j.set("total", static_cast<int>(page->nodes.size()));
        j.set("analyze_ms", page->metrics.analyze_ms);
        j.set("render_ms", page->metrics.render_ms);
        if (const auto& m = page->metrics.artwork) {
            j.set("measured", true);
            j.set("exact", m->exact());
            j.set("linf", m->max_channel_difference);
            j.set("pixels", std::to_string(m->protected_pixels));
            auto pct = format_fixed(m->exact_ratio * 100, 2);
            j.set("ratio", (pct == "100.00" && m->exact_ratio < 1.0) ? "<100%" : pct + "%");
        }
        std::vector<size_t> flagged;
        for (size_t i = 0; i < page->nodes.size(); ++i)
            if (page->nodes[i].uncertainty.needs_review) flagged.push_back(i);
        std::stable_sort(flagged.begin(), flagged.end(), [&](size_t a, size_t b) {
            return page->nodes[a].reading_order < page->nodes[b].reading_order;
        });
        constexpr size_t group_size = 8;
        review_offset_ = flagged.empty() ? 0 : std::min(review_offset_, (flagged.size()-1) / group_size * group_size);
        j.set("flagged", static_cast<int>(flagged.size()));
        j.set("offset", static_cast<int>(review_offset_));
        j.set("prev", static_cast<int>(review_offset_ >= group_size ? review_offset_ - group_size : 0));
        j.set("next", static_cast<int>(review_offset_ + group_size));
        JsonValue::Array review;
        const size_t end = std::min(flagged.size(), review_offset_ + group_size);
        for (size_t pos = review_offset_; pos < end; ++pos) {
            const auto i = flagged[pos];
            const auto& n = page->nodes[i];
            JsonValue entry = JsonValue::object();
            entry.set("index", static_cast<int>(i));
            entry.set("id", n.id);
            entry.set("order", display_reading_order(*page, i));
            entry.set("text", review_excerpt(n.source_text.empty() ? n.ocr_text : n.source_text));
            std::string reason;
            for (const auto& r : n.uncertainty.reasons) {
                if (!reason.empty()) reason += " · ";
                reason += tr_review_reason(lang, r);
            }
            entry.set("reason", review_excerpt(reason));
            review.push_back(std::move(entry));
        }
        j.set("review", std::move(review));
    }

    const std::string next_json = j.dump(false);
    if (next_json == last_quality_json_) {
        return;
    }
    if (inlay_surface_set_state_json(quality_surface_, to_c_str(next_json))) last_quality_json_ = next_json;
}

std::optional<ReviewNodeSelection> StudioInlayPanels::render_quality_surface(
    etch::Context*,
    const MangaPalette&,
    const StudioFonts&,
    float avail_width,
    float avail_height) noexcept
{
    ensure_quality_surface();
    if (!quality_surface_) return std::nullopt;

    InlaySurfaceViewDesc vd = inlay::surface_view_desc_default();
    vd.id = etch::id("prismt_quality_surface");
    vd.width_px = avail_width;
    vd.height_px = avail_height;
    inlay::surface_view(quality_surface_, &vd);
    return std::exchange(review_selection_, std::nullopt);
}

bool StudioInlayPanels::request_thumb_memory(
    const std::string& key,
    const std::vector<uint8_t>& encoded_bytes,
    bool srgb) noexcept
{
    if (encoded_bytes.empty()) return false;
    return request_thumb_memory(key, encoded_bytes.data(), encoded_bytes.size(), srgb);
}

bool StudioInlayPanels::request_thumb_memory(
    const std::string& key,
    const void* data,
    size_t size_bytes,
    bool srgb) noexcept
{
    if (!thumb_loader_ || key.empty() || !data || size_bytes == 0u) return false;
    return inlay_image_loader_request_memory(thumb_loader_, to_c_str(key), data, size_bytes, srgb);
}

uint32_t StudioInlayPanels::poll_thumbs(uint32_t max_uploads) noexcept {
    if (!thumb_loader_) return 0u;
    return inlay_image_loader_poll(thumb_loader_, max_uploads);
}

bool StudioInlayPanels::resolve_thumb(const std::string& key, InlayImageResult* out_tex) const noexcept {
    if (!thumb_loader_ || key.empty() || !out_tex) return false;
    return inlay_image_loader_resolve(to_c_str(key), out_tex, thumb_loader_);
}

InlayImageLoadStatus StudioInlayPanels::thumb_status(const std::string& key) const noexcept {
    if (!thumb_loader_ || key.empty()) return INLAY_IMAGE_STATUS_IDLE;
    return inlay_image_loader_status(thumb_loader_, to_c_str(key));
}

uint32_t StudioInlayPanels::thumb_epoch() const noexcept {
    return thumb_loader_ ? inlay_image_loader_epoch(thumb_loader_) : 0u;
}

InlaySurfaceStats StudioInlayPanels::quality_stats() const noexcept {
    return quality_surface_ ? inlay_surface_stats(quality_surface_) : InlaySurfaceStats{};
}

std::string StudioInlayPanels::quality_error() const {
    if (!quality_surface_) return {};
    const EtchStr e = inlay_surface_error(quality_surface_);
    return (e.chars && e.length > 0u) ? std::string(e.chars, e.length) : std::string{};
}

uint32_t StudioInlayPanels::narrative_revision() const noexcept {
    return narrative_doc_ ? inlay::doc_revision(narrative_doc_) : 0u;
}

uint32_t StudioInlayPanels::narrative_block_count() const noexcept {
    return narrative_doc_ ? inlay_doc_block_count(narrative_doc_) : 0u;
}

}
