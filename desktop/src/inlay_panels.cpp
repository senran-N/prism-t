#include "inlay_panels.h"

#include "json.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <numeric>
#include <sstream>
#include <unordered_map>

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

std::string sanitize_mermaid_label(const std::string& raw, size_t max_chars = 22u) {
    std::string out;
    out.reserve(std::min(raw.size(), max_chars));
    for (char ch : raw) {
        if (ch == '"' || ch == '[' || ch == ']' || ch == '{' || ch == '}' ||
            ch == '(' || ch == ')' || ch == '|' || ch == ';' || ch == '<' || ch == '>') {
            out.push_back(' ');
        } else if (ch == '\r' || ch == '\n' || ch == '\t') {
            out.push_back(' ');
        } else {
            out.push_back(ch);
        }
        if (out.size() >= max_chars) break;
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    size_t lead = 0u;
    while (lead < out.size() && out[lead] == ' ') ++lead;
    if (lead > 0u) out.erase(0u, lead);
    return out.empty() ? std::string("node") : out;
}

std::string escape_md_cell(const std::string& raw, size_t max_bytes = 36u) {
    std::string out;
    out.reserve(std::min(raw.size(), max_bytes));
    size_t i = 0u;
    while (i < raw.size() && out.size() < max_bytes) {
        const unsigned char ch = static_cast<unsigned char>(raw[i]);
        size_t seq = 1u;
        if ((ch & 0xE0u) == 0xC0u) seq = 2u;
        else if ((ch & 0xF0u) == 0xE0u) seq = 3u;
        else if ((ch & 0xF8u) == 0xF0u) seq = 4u;
        if (i + seq > raw.size()) break;
        if (out.size() + seq > max_bytes) break;

        if (seq == 1u) {
            if (ch == '|') {
                out.append("\\|");
            } else if (ch == '\r' || ch == '\n' || ch == '\t') {
                out.push_back(' ');
            } else {
                out.push_back(static_cast<char>(ch));
            }
        } else {
            out.append(raw, i, seq);
        }
        i += seq;
    }
    if (i < raw.size()) {
        out.append("...");
    }
    return out.empty() ? std::string("-") : out;
}

std::string format_fixed(double v, int decimals) {
    char buf[48] = {};
    const int n = std::snprintf(buf, sizeof(buf), "%.*f", decimals, v);
    return (n > 0) ? std::string(buf, static_cast<size_t>(n)) : std::string("0");
}

constexpr char kQualityTsxScript[] = R"TSX(
function MetricTile({ id, label, value, accent, cardBg, borderCol, inkCol, mutedCol }) {
  return (
    <Box
      id={id}
      axis="column"
      width={-1}
      padding={[8, 10]}
      gap={3}
      bg={cardBg}
      borderColor={borderCol}
      borderWidth={1}
      radius={8}
    >
      <Text fontSize={10} mono color={mutedCol}>{label}</Text>
      <Text fontSize={15} bold mono color={accent || inkCol}>{value}</Text>
    </Box>
  );
}

function render(s) {
  const dark = !!s.dark;
  const zh = (s.lang !== 'en');
  const pageBg     = dark ? '#100E24' : '#F8F7FC';
  const cardBg     = dark ? '#171432' : '#FFFFFF';
  const chromeBg   = dark ? '#1E1A40' : '#F2F0FA';
  const inkCol     = dark ? '#F3F1FF' : '#1D1A4A';
  const mutedCol   = dark ? '#8E89B8' : '#6D689E';
  const borderCol  = dark ? '#2E295E' : '#DCDAF0';
  const strongBd   = dark ? '#47408C' : '#1D1A4A';
  const shadowCol  = dark ? '#070514' : '#C9C3F0';
  const primaryCol = dark ? '#8B80FF' : '#5B50F0';
  const impactCol  = dark ? '#FF6BB0' : '#FF5FA8';
  const cyanCol    = dark ? '#22D3EE' : '#00B4D8';
  const emeraldCol = dark ? '#34D399' : '#10B981';
  const amberCol   = dark ? '#FBBF24' : '#F59E0B';

  const linf = (s.unmasked_linf !== undefined) ? s.unmasked_linf : 0;
  const exactRatio = (s.bit_exact_ratio !== undefined) ? s.bit_exact_ratio : 1.0;
  const exactPct = Math.max(0, Math.min(100, Math.round(exactRatio * 1000) / 10));
  const totalNodes = s.total_nodes || 0;
  const reviewNodes = s.needs_review_nodes || 0;
  const reviewedPct = totalNodes > 0 ? Math.round(((totalNodes - reviewNodes) / totalNodes) * 100) : 100;
  const protectedPx = s.protected_pixels || 0;
  const protectedStr = protectedPx >= 1000000
    ? (protectedPx / 1000000).toFixed(2) + 'M px'
    : (protectedPx >= 1000 ? Math.round(protectedPx / 1000) + 'K px' : String(protectedPx) + ' px');

  const engineOk = !!s.engine_connected;
  const llmOk = !!s.llm_configured;
  const modelsKnown = !!s.setup_loaded;
  const modelsReady = !!s.models_ready;
  const modelsTotal = s.models_total || 0;
  const modelsPresent = s.models_ready_count || 0;
  const gpuLabel = s.gpu_name || s.active_device || (zh ? '自动 / CPU' : 'Auto / CPU');
  const llmLabel = s.llm_model || (zh ? '未配置' : 'Not configured');
  const modelsVal = modelsKnown && modelsTotal > 0
    ? (zh
        ? (String(modelsPresent) + '/' + String(modelsTotal) + (modelsReady ? ' 已就绪' : ' 待补齐'))
        : (String(modelsPresent) + '/' + String(modelsTotal) + (modelsReady ? ' Ready' : ' Missing')))
    : (engineOk ? (zh ? '已就绪' : 'Ready') : (zh ? '待检测' : 'Pending'));

  const linfVariant = (linf === 0) ? 'success' : 'danger';
  const linfLabel = (linf === 0)
    ? (zh ? 'L_inf == 0 零损' : 'L_inf == 0 Exact')
    : ('L_inf = ' + String(linf));

  const worksVal = zh
    ? (String(s.store_works || 0) + ' 部 / ' + String(s.store_pages || 0) + ' 页')
    : (String(s.store_works || 0) + ' / ' + String(s.store_pages || 0) + 'p');
  const lexiconVal = zh
    ? (String(s.store_characters || 0) + ' 人 · ' + String(s.store_glossary || 0) + ' 词')
    : (String(s.store_characters || 0) + 'ch · ' + String(s.store_glossary || 0) + 't');

  return (
    <Col id="quality_root" width={-1} gap={10} padding={10} bg={pageBg}>
      <Card
        id="artwork_seal_card"
        width={-1}
        padding={12}
        gap={10}
        bg={cardBg}
        borderColor={strongBd}
        borderWidth={1.5}
        radius={10}
        shadows={[{ x: 3, y: 3, blur: 0, spread: 0, color: shadowCol }]}
      >
        <Row id="seal_hdr" width={-1} justify="between" alignItems="center" gap={6}>
          <Col gap={2}>
            <Text fontSize={12} bold color={inkCol}>
              {zh ? '原画零损校验' : 'ORIGINAL ARTWORK SEAL'}
            </Text>
            <Text fontSize={10.5} mono color={mutedCol}>
              {(s.page_filename || (zh ? '未选择页面' : 'No page selected')) + ' · ' + (s.format_profile || 'manga_rtl')}
            </Text>
          </Col>
          <Badge id="linf_badge" variant={linfVariant} dot>{linfLabel}</Badge>
        </Row>

        <Row id="seal_body" width={-1} gap={12} alignItems="center">
          <Progress
            id="exact_ring"
            variant="ring"
            value={exactPct}
            min={0}
            max={100}
            width={56}
            height={56}
            thickness={5}
            showPercent
          />
          <Col width={-1} gap={5}>
            <Math id="linf_tex" tex="L_\infty = 0, \quad \rho_{\text{exact}}" fontSize={13} />
            <Text fontSize={11} mono color={mutedCol}>
              {zh
                ? ('受保护 ' + protectedStr + ' · 网点 ' + (s.halftone_nodes || 0) + ' · 融合 ' + (s.deep_fusion_nodes || 0))
                : ('Protected ' + protectedStr + ' · Halftone ' + (s.halftone_nodes || 0) + ' · Fusion ' + (s.deep_fusion_nodes || 0))}
            </Text>
            <Row width={-1} gap={6} alignItems="center">
              <Text fontSize={10.5} mono color={mutedCol}>
                {zh ? '复核进度' : 'Review Progress'}
              </Text>
              <Spacer />
              <Text fontSize={10.5} bold mono color={reviewNodes > 0 ? amberCol : emeraldCol}>
                {totalNodes - reviewNodes}/{totalNodes} ({reviewedPct}%)
              </Text>
            </Row>
            <Progress id="review_bar" value={reviewedPct} min={0} max={100} width={-1} height={6} />
          </Col>
        </Row>
      </Card>

      <Box id="metrics_grid" width={-1} gridCols={2} gap={8}>
        <MetricTile
          id="m_analyze"
          label={zh ? '分析耗时' : 'ANALYZE TIME'}
          value={(s.analyze_ms || 0).toFixed(1) + ' ms'}
          accent={primaryCol}
          cardBg={cardBg}
          borderCol={borderCol}
          inkCol={inkCol}
          mutedCol={mutedCol}
        />
        <MetricTile
          id="m_render"
          label={zh ? '排版耗时' : 'TYPESET TIME'}
          value={(s.render_ms || 0).toFixed(1) + ' ms'}
          accent={impactCol}
          cardBg={cardBg}
          borderCol={borderCol}
          inkCol={inkCol}
          mutedCol={mutedCol}
        />
        <MetricTile
          id="m_works"
          label={zh ? '作品 / 页数' : 'WORKS / PAGES'}
          value={worksVal}
          accent={cyanCol}
          cardBg={cardBg}
          borderCol={borderCol}
          inkCol={inkCol}
          mutedCol={mutedCol}
        />
        <MetricTile
          id="m_lexicon"
          label={zh ? '角色 / 术语' : 'PERSONAS / TERMS'}
          value={lexiconVal}
          accent={emeraldCol}
          cardBg={cardBg}
          borderCol={borderCol}
          inkCol={inkCol}
          mutedCol={mutedCol}
        />
      </Box>

      <Card
        id="engine_status_card"
        width={-1}
        padding={10}
        gap={7}
        bg={chromeBg}
        borderColor={borderCol}
        borderWidth={1}
        radius={8}
      >
        <Text fontSize={11} bold color={inkCol}>
          {zh ? '引擎与模型状态' : 'ENGINE & MODELS'}
        </Text>
        <Row width={-1} gap={6} alignItems="center">
          <Badge variant={engineOk ? 'success' : 'warning'} dot>
            {engineOk ? (zh ? '视觉引擎就绪' : 'Engine Ready') : (zh ? '引擎待机' : 'Engine Standby')}
          </Badge>
          <Badge variant={llmOk ? 'info' : 'outline'}>
            {llmOk ? (zh ? '翻译模型就绪' : 'LLM Ready') : (zh ? '未配模型' : 'No LLM')}
          </Badge>
        </Row>
        <Divider />
        <Row width={-1} justify="between">
          <Text fontSize={10.5} mono color={mutedCol}>{zh ? '计算设备' : 'Compute Device'}</Text>
          <Text fontSize={10.5} mono color={inkCol}>{gpuLabel}</Text>
        </Row>
        <Row width={-1} justify="between">
          <Text fontSize={10.5} mono color={mutedCol}>{zh ? '翻译模型' : 'Active LLM'}</Text>
          <Text fontSize={10.5} mono color={inkCol}>{llmLabel}</Text>
        </Row>
        <Row width={-1} justify="between">
          <Text fontSize={10.5} mono color={mutedCol}>{zh ? '视觉模型' : 'Visual Models'}</Text>
          <Text fontSize={10.5} mono color={modelsKnown && !modelsReady ? amberCol : inkCol}>{modelsVal}</Text>
        </Row>
      </Card>
    </Col>
  );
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
        inlay_surface_set_script(quality_surface_, script_str);
        set_locale(last_locale_);
        if (!last_quality_json_.empty()) {
            inlay_surface_set_state_json(quality_surface_, to_c_str(last_quality_json_));
        }
    }
}

void StudioInlayPanels::shutdown() noexcept {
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
    md << "# " << work_title << "\n\n";

    if (page) {
        const std::string fname = !page->summary.filename.empty() ? page->summary.filename : "active_page.png";
        const std::string profile = !page->format_profile.empty() ? page->format_profile : "manga_rtl";
        const std::string tlang = !page->target_lang.empty() ? page->target_lang : "zh-CN";
        const std::string status(tr_page_status(lang, page->summary.status));
        if (zh) {
            md << "**页面** `" << fname << "` · `" << page->width << "x" << page->height
               << "` · 版式 `" << profile << "` · 目标 `" << tlang
               << "` · 状态 `" << status << "`\n\n";
            md << "## 光学不变量\n\n";
            md << "非掩膜原画逐像素零损约束 $L_\\infty = " << page->metrics.unmasked_linf
               << "$，精确保留率 $\\rho_{\\text{exact}} = " << format_fixed(page->metrics.bit_exact_unmasked_ratio * 100.0, 2)
               << "\\%$，共保护 `" << page->metrics.protected_pixels << "` 个原画像素。\n\n";
        } else {
            md << "**Page** `" << fname << "` · `" << page->width << "x" << page->height
               << "` · Profile `" << profile << "` · Target `" << tlang
               << "` · Status `" << status << "`\n\n";
            md << "## Optical Invariants\n\n";
            md << "Bit-exact non-masked preservation enforces $L_\\infty = " << page->metrics.unmasked_linf
               << "$ with ratio $\\rho_{\\text{exact}} = " << format_fixed(page->metrics.bit_exact_unmasked_ratio * 100.0, 2)
               << "\\%$ across `" << page->metrics.protected_pixels << "` protected artwork pixels.\n\n";
        }

        md << "$$\n";
        md << "L_\\infty = \\max_{p \\notin M} |I_{\\text{out}}(p) - I_{\\text{raw}}(p)| = "
           << page->metrics.unmasked_linf << ", \\quad \\rho_{\\text{exact}} = "
           << format_fixed(page->metrics.bit_exact_unmasked_ratio, 4) << "\n";
        md << "$$\n\n";

        md << "> [!NOTE]\n";
        if (zh) {
            md << "> **修复与耗时统计：** 共 `" << page->nodes.size()
               << "` 节点 · 网点 FFT `" << page->metrics.halftone_restored_nodes
               << "` · 深度融合 `" << page->metrics.deep_fusion_nodes
               << "` · 待复核 `" << page->metrics.needs_review_nodes
               << "` · 分析 `" << format_fixed(page->metrics.analyze_ms, 1)
               << " ms` · 渲染 `" << format_fixed(page->metrics.render_ms, 1) << " ms`\n\n";
        } else {
            md << "> **Restoration Breakdown:** Total `" << page->nodes.size()
               << "` nodes · Halftone FFT `" << page->metrics.halftone_restored_nodes
               << "` · Deep Fusion `" << page->metrics.deep_fusion_nodes
               << "` · Needs Review `" << page->metrics.needs_review_nodes
               << "` · Analyze `" << format_fixed(page->metrics.analyze_ms, 1)
               << " ms` · Render `" << format_fixed(page->metrics.render_ms, 1) << " ms`\n\n";
        }

        if (!page->nodes.empty()) {
            std::vector<size_t> order(page->nodes.size());
            std::iota(order.begin(), order.end(), 0u);
            std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
                return page->nodes[a].reading_order < page->nodes[b].reading_order;
            });

            auto compact_kind = [&](const TextNodeView& n) -> std::string {
                if (!n.bubble_kind.empty()) {
                    return sanitize_mermaid_label(std::string(tr_bubble_kind_compact(lang, n.bubble_kind)), 12u);
                }
                return sanitize_mermaid_label(std::string(tr_track(lang, n.track)), 12u);
            };

            md << (zh ? "## 阅读顺序 DAG\n\n" : "## Reading-Order DAG\n\n");
            md << "```mermaid\nflowchart LR\n";
            const size_t max_dag_nodes = std::min<size_t>(order.size(), 12u);
            for (size_t k = 0u; k < max_dag_nodes; ++k) {
                const TextNodeView& n = page->nodes[order[k]];
                const int ord = display_reading_order(*page, order[k]);
                md << "N" << (k + 1u) << "[\"#" << ord << " " << compact_kind(n) << "\"]\n";
            }
            for (size_t k = 0u; k + 1u < max_dag_nodes; ++k) {
                md << "N" << (k + 1u) << " --> N" << (k + 2u) << "\n";
            }
            md << "```\n\n";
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
            if (zh) {
                md << "| # | 轨道 | 修复 | 复核 | 译文 |\n";
            } else {
                md << "| # | Track | Restore | Rev | Target |\n";
            }
            md << "| --- | --- | --- | --- | --- |\n";
            for (size_t i = 0u; i < page->nodes.size(); ++i) {
                const TextNodeView& n = page->nodes[i];
                const int ord = display_reading_order(*page, i);
                const std::string raw_rest = !n.restoration_path.empty() ? n.restoration_path : n.fusion_mode;
                const std::string rest(short_restoration_label(raw_rest));
                const std::string trk(tr_track(lang, n.track));
                const char* rev = n.uncertainty.needs_review
                    ? (zh ? "待审" : "REV")
                    : (n.keep_original ? (zh ? "原图" : "RAW") : (zh ? "通过" : "OK"));
                const std::string text_preview = !n.target_text.empty() ? n.target_text : n.source_text;
                md << "| " << ord
                   << " | " << escape_md_cell(trk, 10u)
                   << " | " << escape_md_cell(rest, 14u)
                   << " | **" << rev << "**"
                   << " | " << escape_md_cell(text_preview, 15u) << " |\n";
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
    const HealthInfo& health,
    const StoreStats& stats,
    const SetupStatus& setup,
    bool setup_loaded,
    const MangaPalette& palette,
    UiLang lang)
{
    if (!quality_surface_) return;

    JsonValue j = JsonValue::object();
    j.set("dark", palette.dark);
    j.set("lang", ui_lang_code(lang));
    if (page) {
        j.set("page_filename", page->summary.filename);
        j.set("format_profile", page->format_profile);
        j.set("unmasked_linf", page->metrics.unmasked_linf);
        j.set("protected_pixels", page->metrics.protected_pixels);
        j.set("bit_exact_ratio", page->metrics.bit_exact_unmasked_ratio);
        j.set("total_nodes", static_cast<int>(page->nodes.size()));
        j.set("halftone_nodes", page->metrics.halftone_restored_nodes);
        j.set("deep_fusion_nodes", page->metrics.deep_fusion_nodes);
        j.set("needs_review_nodes", page->metrics.needs_review_nodes);
        j.set("analyze_ms", page->metrics.analyze_ms);
        j.set("render_ms", page->metrics.render_ms);
    } else {
        j.set("page_filename", "");
        j.set("format_profile", "manga_rtl");
        j.set("unmasked_linf", 0);
        j.set("protected_pixels", 0);
        j.set("bit_exact_ratio", 1.0);
        j.set("total_nodes", 0);
        j.set("halftone_nodes", 0);
        j.set("deep_fusion_nodes", 0);
        j.set("needs_review_nodes", 0);
        j.set("analyze_ms", 0.0);
        j.set("render_ms", 0.0);
    }
    j.set("engine_connected", health.engine_connected);
    j.set("llm_configured", health.llm_configured);
    j.set("gpu_name", health.gpu_name);
    j.set("active_device", health.active_device);
    j.set("llm_model", health.llm_model);
    j.set("setup_loaded", setup_loaded);
    j.set("models_ready", setup.models_ready);
    j.set("models_total", static_cast<int>(setup.models.size()));
    j.set("models_ready_count", setup.ready_model_count());
    j.set("store_works", stats.works);
    j.set("store_pages", stats.pages);
    j.set("store_characters", stats.characters);
    j.set("store_glossary", stats.glossary_size);

    const std::string next_json = j.dump(false);
    if (next_json == last_quality_json_) {
        return;
    }
    last_quality_json_ = next_json;
    inlay_surface_set_state_json(quality_surface_, to_c_str(last_quality_json_));
}

void StudioInlayPanels::render_quality_surface(
    etch::Context*,
    const MangaPalette&,
    const StudioFonts&,
    float avail_width,
    float avail_height) noexcept
{
    ensure_quality_surface();
    if (!quality_surface_) return;

    InlaySurfaceViewDesc vd = inlay::surface_view_desc_default();
    vd.id = etch::id("prismt_quality_surface");
    vd.width_px = avail_width;
    vd.height_px = avail_height;
    inlay::surface_view(quality_surface_, &vd);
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
