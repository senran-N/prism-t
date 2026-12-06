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

float clampf(float v, float lo, float hi) noexcept {
    return (v < lo) ? lo : ((v > hi) ? hi : v);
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
        // Respect UTF-8 scalar boundary when truncating.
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

// Declarative QuickJS-NG TSX Telemetry & Optical Invariants Surface.
// Zero timers & zero polling: renders purely when host pushes changed JSON state!
constexpr char kTelemetryTsxScript[] = R"TSX(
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
  const gpuLabel = s.gpu_name || s.active_device || (zh ? 'CPU / 自动' : 'CPU / Auto');
  const llmLabel = s.llm_model || (zh ? '未配置' : 'Unconfigured');
  const linfVariant = (linf === 0) ? 'success' : 'danger';
  const linfLabel = (linf === 0)
    ? (zh ? 'L_inf == 0 零损' : 'L_inf == 0 SEALED')
    : ('L_inf = ' + String(linf));

  const worksVal = zh
    ? (String(s.store_works || 0) + ' 部 / ' + String(s.store_pages || 0) + ' 页')
    : (String(s.store_works || 0) + ' / ' + String(s.store_pages || 0) + 'p');
  const lexiconVal = zh
    ? (String(s.store_characters || 0) + ' 人 · ' + String(s.store_glossary || 0) + ' 词')
    : (String(s.store_characters || 0) + 'ch · ' + String(s.store_glossary || 0) + 't');

  return (
    <Col id="telemetry_root" width={-1} gap={10} padding={10} bg={pageBg}>
      <Card
        id="optical_seal_card"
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
              {zh ? '光学不变量封装' : 'OPTICAL INVARIANT SEAL'}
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
                : ('Protected: ' + protectedStr + ' · Halftone: ' + (s.halftone_nodes || 0) + ' · Fusion: ' + (s.deep_fusion_nodes || 0))}
            </Text>
            <Row width={-1} gap={6} alignItems="center">
              <Text fontSize={10.5} mono color={mutedCol}>
                {zh ? '复核通过率' : 'Review Clear'}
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
          label={zh ? '分析耗时' : 'ANALYZE PASS'}
          value={(s.analyze_ms || 0).toFixed(1) + ' ms'}
          accent={primaryCol}
          cardBg={cardBg}
          borderCol={borderCol}
          inkCol={inkCol}
          mutedCol={mutedCol}
        />
        <MetricTile
          id="m_render"
          label={zh ? '排版渲染' : 'TYPESET RENDER'}
          value={(s.render_ms || 0).toFixed(1) + ' ms'}
          accent={impactCol}
          cardBg={cardBg}
          borderCol={borderCol}
          inkCol={inkCol}
          mutedCol={mutedCol}
        />
        <MetricTile
          id="m_works"
          label={zh ? '作品库' : 'ARCHIVE WORKS'}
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
        id="gpu_slot_card"
        width={-1}
        padding={10}
        gap={6}
        bg={cardBg}
        borderColor={strongBd}
        borderWidth={1.5}
        radius={10}
        shadows={[{ x: 3, y: 3, blur: 0, spread: 0, color: shadowCol }]}
      >
        <Slot id="gpu_bars_native" name="gpu-bars" width={-1} height={94} />
      </Card>

      <Card
        id="engine_status_card"
        width={-1}
        padding={10}
        gap={6}
        bg={chromeBg}
        borderColor={borderCol}
        borderWidth={1}
        radius={8}
      >
        <Text fontSize={11} bold color={inkCol}>
          {zh ? '运行平面' : 'RUNTIME PLANES'}
        </Text>
        <Row width={-1} gap={6} alignItems="center">
          <Badge variant={engineOk ? 'success' : 'warning'} dot>
            {engineOk ? (zh ? '算子在线' : 'ENGINE ONLINE') : (zh ? '演示 / 离线' : 'DEMO / OFFLINE')}
          </Badge>
          <Badge variant={llmOk ? 'info' : 'outline'}>
            {llmOk ? (zh ? 'LLM 就绪' : 'LLM READY') : (zh ? '未配 LLM' : 'NO LLM')}
          </Badge>
        </Row>
        <Divider />
        <Row width={-1} justify="between">
          <Text fontSize={10.5} mono color={mutedCol}>{zh ? '计算设备' : 'Device'}</Text>
          <Text fontSize={10.5} mono color={inkCol}>{gpuLabel}</Text>
        </Row>
        <Row width={-1} justify="between">
          <Text fontSize={10.5} mono color={mutedCol}>{zh ? '当前模型' : 'Model'}</Text>
          <Text fontSize={10.5} mono color={inkCol}>{llmLabel}</Text>
        </Row>
      </Card>
    </Col>
  );
}
)TSX";

} // namespace

// ============================================================================
// StudioInlayPanels Lifecycle
// ============================================================================

StudioInlayPanels::~StudioInlayPanels() noexcept {
    shutdown();
}

void StudioInlayPanels::init(etch::Context* ctx) noexcept {
    if (!ctx) return;
    ctx_ = ctx;

    if (!narrative_doc_) {
        InlayDocConfig cfg = inlay::doc_config_default();
        narrative_doc_ = inlay::create_doc(ctx, &cfg);
    }

    if (!telemetry_surface_) {
        InlaySurfaceDesc sdesc = inlay::surface_desc_default();
        sdesc.disable_jsx = false;
        telemetry_surface_ = inlay::create_surface(ctx, &sdesc);
        if (telemetry_surface_) {
            inlay::surface_bind_slot(
                telemetry_surface_,
                ETCH_STR_LIT("gpu-bars"),
                &StudioInlayPanels::render_gpu_bars_slot_,
                this);
            const EtchStr script_str{
                kTelemetryTsxScript,
                static_cast<uint32_t>(sizeof(kTelemetryTsxScript) - 1u),
                true,
            };
            inlay_surface_set_script(telemetry_surface_, script_str);
        }
    }

    if (!thumb_loader_) {
        InlayImageLoaderDesc ldesc = inlay::image_loader_desc_default();
        ldesc.max_entries = 128u;
        ldesc.max_vram_bytes = 64u * 1024u * 1024u;
        thumb_loader_ = inlay::create_image_loader(ctx, &ldesc);
    }
}

void StudioInlayPanels::shutdown() noexcept {
    if (thumb_loader_) {
        inlay_image_loader_destroy(thumb_loader_);
        thumb_loader_ = nullptr;
    }
    if (telemetry_surface_) {
        inlay_surface_destroy(telemetry_surface_);
        telemetry_surface_ = nullptr;
    }
    if (narrative_doc_) {
        inlay_doc_destroy(narrative_doc_);
        narrative_doc_ = nullptr;
    }
    last_narrative_md_.clear();
    last_telemetry_json_.clear();
    ctx_ = nullptr;
}

// ============================================================================
// Narrative InlayDoc (TeX Math + Mermaid Reading-Order DAG + Node Table)
// ============================================================================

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

        // Live Mermaid flowchart LR of page reading-order DAG.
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

        // Character-relation graph when relations exist.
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

        // Structured Markdown table of active page nodes & review flags.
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
                    : (zh ? "通过" : "OK");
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
            md << "尚未加载页面。请在左侧选择漫画页面，或运行 `--demo` 查看光学不变量（$L_\\infty = 0$）与阅读顺序图谱。\n";
        } else {
            md << "No active page loaded. Select a manga page or run `--demo` to inspect optical invariants ($L_\\infty = 0$) and reading-order DAGs.\n";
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
    float avail_height) noexcept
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
    vd.height_px = (avail_height > 0.0f) ? avail_height : 0.0f;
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

// ============================================================================
// Telemetry QuickJS-NG InlaySurface + Zero-Copy Native `<Slot name="gpu-bars" />`
// ============================================================================

void StudioInlayPanels::sync_telemetry_state(
    const PageDomModel* page,
    const HealthInfo& health,
    const StoreStats& stats,
    const MangaPalette& palette,
    const etch::FrameStats& frame_stats,
    UiLang lang)
{
    // Always update zero-copy native slot snapshot (0 JS ticks!).
    slot_snapshot_.draw_calls = frame_stats.draw_call_count;
    slot_snapshot_.prim_count = frame_stats.prim_count;
    slot_snapshot_.arena_kb = static_cast<float>(frame_stats.arena_used_bytes) / 1024.0f;
    slot_snapshot_.frame_ms = static_cast<float>(frame_stats.layout_ms + frame_stats.gpu_submit_ms);
    slot_snapshot_.ui_lang = lang;
    slot_snapshot_.palette = palette;
    if (page) {
        slot_snapshot_.unmasked_linf = page->metrics.unmasked_linf;
        slot_snapshot_.bit_exact_ratio = page->metrics.bit_exact_unmasked_ratio;
        slot_snapshot_.analyze_ms = page->metrics.analyze_ms;
        slot_snapshot_.render_ms = page->metrics.render_ms;
    } else {
        slot_snapshot_.unmasked_linf = 0;
        slot_snapshot_.bit_exact_ratio = 1.0;
        slot_snapshot_.analyze_ms = 0.0;
        slot_snapshot_.render_ms = 0.0;
    }

    if (!telemetry_surface_) return;

    // Build deterministic domain-only JSON so unchanged frames produce identical JSON
    // and execute STRICTLY ZERO QuickJS-NG ticks!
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
    j.set("store_works", stats.works);
    j.set("store_pages", stats.pages);
    j.set("store_characters", stats.characters);
    j.set("store_glossary", stats.glossary_size);

    const std::string next_json = j.dump(false);
    if (next_json == last_telemetry_json_) {
        return;
    }
    last_telemetry_json_ = next_json;
    inlay_surface_set_state_json(telemetry_surface_, to_c_str(last_telemetry_json_));
}

void StudioInlayPanels::render_gpu_bars_slot_(
    InlaySurface* /*surface*/,
    uint32_t /*element_id*/,
    float width_px,
    float height_px,
    EtchStr /*props_json*/,
    void* user_data) noexcept
{
    auto* self = static_cast<StudioInlayPanels*>(user_data);
    if (!self) return;
    const GpuSlotSnapshot& snap = self->slot_snapshot_;
    const MangaPalette& p = snap.palette;
    const StudioFonts& f = snap.fonts;

    const float w = (width_px > 40.0f) ? width_px : 260.0f;
    const float h = (height_px > 40.0f) ? height_px : 94.0f;

    etch::begin_box({
        .axis = etch::Axis::Col,
        .width = etch::Sizing::grow(),
        .height = etch::Sizing::fixed(h),
    });

    // Header row: native Etch GPU telemetry + bit-exact shield indicator.
    const UiLang lang = snap.ui_lang;
    etch::draw_text({
        .text = tr(lang, "零拷贝 GPU 插槽", "ETCH GPU SLOT · ZERO-COPY"),
        .pos = {0.0f, 7.0f},
        .font_id = f.bold,
        .size = 10.5f,
        .color = p.ink,
        .align_x = etch::AlignX::Left,
        .align_y = etch::AlignY::Center,
    });

    const bool sealed = (snap.unmasked_linf == 0);
    const etch::Color seal_col = sealed ? p.emerald : p.danger;
    const etch::Str seal_txt = sealed
        ? tr(lang, "L_inf == 0 通过", "L_inf == 0 OK")
        : tr(lang, "L_inf 越界", "L_inf VIOLATION");
    const etch::Vec2 seal_sz = etch::measure_text(seal_txt, f.mono, 9.5f);
    const float seal_w = std::clamp(seal_sz.x + 16.0f, 92.0f, std::max(96.0f, w * 0.56f));
    etch::draw_rect({
        .rect = {w - seal_w, 0.0f, seal_w, 17.0f},
        .fill = with_alpha(seal_col, p.dark ? 48u : 32u),
        .radius = etch::Corners::all(8.5f),
        .border_color = seal_col,
        .border_width = 1.0f,
    });
    etch::draw_text({
        .text = seal_txt,
        .pos = {w - seal_w * 0.5f, 8.5f},
        .font_id = f.mono,
        .size = 9.5f,
        .color = seal_col,
        .align_x = etch::AlignX::Center,
        .align_y = etch::AlignY::Center,
    });

    const uint16_t label_font = (lang == UiLang::Zh) ? f.sans : f.mono;
    auto draw_bar = [&](float y, etch::Str label, const char* val, float frac, etch::Color fill_col) noexcept {
        etch::draw_text({
            .text = label,
            .pos = {0.0f, y},
            .font_id = label_font,
            .size = 10.0f,
            .color = p.ink_muted,
            .align_x = etch::AlignX::Left,
            .align_y = etch::AlignY::Top,
        });
        etch::draw_text({
            .text = etch::str_cstr(val),
            .pos = {w, y},
            .font_id = f.mono,
            .size = 10.0f,
            .color = p.ink,
            .align_x = etch::AlignX::Right,
            .align_y = etch::AlignY::Top,
        });
        const float bar_y = y + 13.5f;
        const float bar_h = 6.0f;
        etch::draw_rect({
            .rect = {0.0f, bar_y, w, bar_h},
            .fill = p.chrome,
            .radius = etch::Corners::all(3.0f),
            .border_color = p.border,
            .border_width = 0.75f,
        });
        const float fill_w = std::max(4.0f, w * clampf(frac, 0.0f, 1.0f));
        etch::draw_rect({
            .rect = {0.0f, bar_y, fill_w, bar_h},
            .fill = fill_col,
            .radius = etch::Corners::all(3.0f),
        });
    };

    char dc_buf[64] = {};
    if (lang == UiLang::Zh) {
        std::snprintf(dc_buf, sizeof(dc_buf), "%u 批次 · %u 图元", snap.draw_calls, snap.prim_count);
    } else {
        std::snprintf(dc_buf, sizeof(dc_buf), "%u DC · %u prims", snap.draw_calls, snap.prim_count);
    }
    draw_bar(22.0f, tr(lang, "绘制批次", "DRAW BATCH"), dc_buf, static_cast<float>(snap.prim_count) / 1024.0f, p.primary);

    char arena_buf[48] = {};
    std::snprintf(arena_buf, sizeof(arena_buf), "%.1f KB", snap.arena_kb);
    draw_bar(46.0f, tr(lang, "帧内存池", "FRAME ARENA"), arena_buf, snap.arena_kb / 256.0f, p.cyan);

    char ms_buf[64] = {};
    if (lang == UiLang::Zh) {
        std::snprintf(ms_buf, sizeof(ms_buf), "%.2f ms 界面 · %.1f ms Z1", snap.frame_ms, snap.render_ms);
    } else {
        std::snprintf(ms_buf, sizeof(ms_buf), "%.2f ms UI · %.1f ms Z1", snap.frame_ms, snap.render_ms);
    }
    draw_bar(70.0f, tr(lang, "帧延迟", "LATENCY"), ms_buf, snap.frame_ms / 16.67f, p.impact);

    etch::end_box();
}

void StudioInlayPanels::render_telemetry_surface(
    etch::Context* /*ctx*/,
    const MangaPalette& palette,
    const StudioFonts& fonts,
    float avail_width,
    float avail_height) noexcept
{
    if (!telemetry_surface_) return;
    slot_snapshot_.palette = palette;
    slot_snapshot_.fonts = fonts;

    InlaySurfaceViewDesc vd = inlay::surface_view_desc_default();
    vd.id = etch::id("prismt_telemetry_inlay_surface");
    vd.width_px = avail_width;
    vd.height_px = avail_height;
    inlay::surface_view(telemetry_surface_, &vd);

    if (inlay::surface_inspector_open(telemetry_surface_)) {
        inlay::surface_inspector_overlay(telemetry_surface_, 340.0f);
    }
}

void StudioInlayPanels::set_inspector_open(bool open) noexcept {
    if (telemetry_surface_) {
        inlay::surface_set_inspector_open(telemetry_surface_, open);
    }
}

bool StudioInlayPanels::inspector_open() const noexcept {
    return telemetry_surface_ ? inlay::surface_inspector_open(telemetry_surface_) : false;
}

// ============================================================================
// Thumbnail Async Cache Helpers (InlayImageLoader)
// ============================================================================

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

// ============================================================================
// Diagnostic Accessors
// ============================================================================

InlaySurfaceStats StudioInlayPanels::telemetry_stats() const noexcept {
    return telemetry_surface_ ? inlay_surface_stats(telemetry_surface_) : InlaySurfaceStats{};
}

std::string StudioInlayPanels::telemetry_error() const {
    if (!telemetry_surface_) return {};
    const EtchStr e = inlay_surface_error(telemetry_surface_);
    return (e.chars && e.length > 0u) ? std::string(e.chars, e.length) : std::string{};
}

uint32_t StudioInlayPanels::narrative_revision() const noexcept {
    return narrative_doc_ ? inlay::doc_revision(narrative_doc_) : 0u;
}

uint32_t StudioInlayPanels::narrative_block_count() const noexcept {
    return narrative_doc_ ? inlay_doc_block_count(narrative_doc_) : 0u;
}

} // namespace prismt
