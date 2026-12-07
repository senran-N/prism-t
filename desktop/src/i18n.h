#pragma once

#include "domain.h"

#include <etch/etch.h>

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace prismt {

enum class UiLang : uint8_t {
    Zh = 0,
    En = 1,
};

template <size_t NZ, size_t NE>
constexpr etch::Str tr(UiLang lang, const char (&zh)[NZ], const char (&en)[NE]) noexcept {
    return (lang == UiLang::Zh)
        ? etch::Str{zh, static_cast<uint32_t>(NZ - 1u), true}
        : etch::Str{en, static_cast<uint32_t>(NE - 1u), true};
}

inline const char* tr_cstr(UiLang lang, const char* zh, const char* en) noexcept {
    return (lang == UiLang::Zh) ? zh : en;
}

inline const char* ui_lang_code(UiLang lang) noexcept {
    return (lang == UiLang::Zh) ? "zh" : "en";
}

inline etch::Str str_sv(std::string_view sv) noexcept {
    return etch::Str{sv.data(), static_cast<uint32_t>(sv.size()), false};
}

inline std::string_view tr_stage(UiLang lang, std::string_view stage) noexcept {
    if (stage.empty()) return (lang == UiLang::Zh) ? "运行中" : "running";
    if (stage == "queued")      return (lang == UiLang::Zh) ? "排队中" : "queued";
    if (stage == "downloading") return (lang == UiLang::Zh) ? "下载中" : "downloading";
    if (stage == "analyzing")   return (lang == UiLang::Zh) ? "视觉分析" : "analyzing";
    if (stage == "translating") return (lang == UiLang::Zh) ? "翻译中" : "translating";
    if (stage == "rendering")   return (lang == UiLang::Zh) ? "排版渲染" : "rendering";
    if (stage == "page_done")   return (lang == UiLang::Zh) ? "已完成" : "done";
    if (stage == "done")        return (lang == UiLang::Zh) ? "已完成" : "done";
    if (stage == "completed")   return (lang == UiLang::Zh) ? "已完成" : "completed";
    if (stage == "running")     return (lang == UiLang::Zh) ? "运行中" : "running";
    if (stage == "failed")      return (lang == UiLang::Zh) ? "失败" : "failed";
    if (stage == "canceled" || stage == "cancelled") return (lang == UiLang::Zh) ? "已取消" : "canceled";
    return stage;
}

inline std::string_view tr_job_status(UiLang lang, std::string_view status) noexcept {
    if (status == "queued")    return (lang == UiLang::Zh) ? "排队中" : "queued";
    if (status == "running")   return (lang == UiLang::Zh) ? "运行中" : "running";
    if (status == "completed") return (lang == UiLang::Zh) ? "已完成" : "completed";
    if (status == "failed")    return (lang == UiLang::Zh) ? "失败" : "failed";
    if (status == "canceled" || status == "cancelled") return (lang == UiLang::Zh) ? "已取消" : "canceled";
    return status;
}

inline std::string_view tr_page_status(UiLang lang, std::string_view status) noexcept {
    if (status.empty() || status == "ready") return (lang == UiLang::Zh) ? "就绪" : "ready";
    if (status == "pending")    return (lang == UiLang::Zh) ? "待处理" : "pending";
    if (status == "analyzed")   return (lang == UiLang::Zh) ? "已分析" : "analyzed";
    if (status == "translated") return (lang == UiLang::Zh) ? "已翻译" : "translated";
    if (status == "reviewed")   return (lang == UiLang::Zh) ? "已审核" : "reviewed";
    if (status == "failed")     return (lang == UiLang::Zh) ? "失败" : "failed";
    return status;
}

inline std::string_view tr_bubble_kind(UiLang lang, std::string_view kind) noexcept {
    if (kind == "speech_oval")      return (lang == UiLang::Zh) ? "对话气泡" : "speech_oval";
    if (kind == "shout_spiky" || kind == "shout_burst") return (lang == UiLang::Zh) ? "呐喊气泡" : "shout_spiky";
    if (kind == "thought_cloud")    return (lang == UiLang::Zh) ? "思考云" : "thought_cloud";
    if (kind == "narration_box")    return (lang == UiLang::Zh) ? "旁白框" : "narration_box";
    if (kind == "floating_sfx" || kind == "free_sfx") return (lang == UiLang::Zh) ? "自由拟声" : "floating_sfx";
    if (kind == "diegetic_surface") return (lang == UiLang::Zh) ? "场景文字" : "diegetic";
    return kind;
}

inline std::string_view tr_bubble_kind_compact(UiLang lang, std::string_view kind) noexcept {
    if (kind == "speech_oval")      return (lang == UiLang::Zh) ? "对话" : "speech";
    if (kind == "shout_spiky" || kind == "shout_burst") return (lang == UiLang::Zh) ? "呐喊" : "shout";
    if (kind == "thought_cloud")    return (lang == UiLang::Zh) ? "思考" : "think";
    if (kind == "narration_box")    return (lang == UiLang::Zh) ? "旁白" : "narr";
    if (kind == "floating_sfx" || kind == "free_sfx") return (lang == UiLang::Zh) ? "拟声" : "sfx";
    if (kind == "diegetic_surface") return (lang == UiLang::Zh) ? "场景" : "scene";
    return kind;
}

inline std::string_view tr_fusion_mode(UiLang lang, std::string_view mode) noexcept {
    if (mode == "standard")         return (lang == UiLang::Zh) ? "标准合成" : "standard";
    if (mode == "clean_interior")   return (lang == UiLang::Zh) ? "纯色内腔" : "clean_interior";
    if (mode == "halftone_backed")  return (lang == UiLang::Zh) ? "网点底图" : "halftone";
    if (mode == "speedline_backed") return (lang == UiLang::Zh) ? "速度线" : "speedline";
    if (mode == "alpha_blended")    return (lang == UiLang::Zh) ? "半透明解混" : "alpha_blend";
    if (mode == "occluded_z2")      return (lang == UiLang::Zh) ? "Z2 遮挡" : "occluded_z2";
    if (mode == "diegetic_planar")  return (lang == UiLang::Zh) ? "透视贴合" : "planar";
    if (mode == "exemplar_stroke")  return (lang == UiLang::Zh) ? "样本补笔" : "exemplar";
    if (mode == "deep_fusion")      return (lang == UiLang::Zh) ? "深度融合" : "deep_fusion";
    return mode;
}

inline std::string_view tr_track(UiLang lang, TextTrack track) noexcept {
    if (track == TextTrack::Aside) return (lang == UiLang::Zh) ? "旁注" : "Aside";
    return (lang == UiLang::Zh) ? "主轨" : "Primary";
}

inline std::string_view short_restoration_label(std::string_view path) noexcept {
    if (path == "structure_tensor_line")    return "tensor_line";
    if (path == "fft_halftone_lattice")     return "fft_halftone";
    if (path == "halftone_fft")             return "fft_halftone";
    if (path == "light_lettering_gradient") return "light_grad";
    if (path == "cross_edition_fusion")     return "cross_fusion";
    if (path == "inverse_alpha_unmix")      return "alpha_unmix";
    if (path == "narrow_slit_pde")          return "slit_pde";
    if (path == "lama_masked")              return "lama";
    if (path == "solid_fill")               return "solid_fill";
    if (path == "flat_fill")                return "flat_fill";
    return path;
}

inline std::string_view tr_format_profile(UiLang lang, std::string_view prof) noexcept {
    if (prof == "auto") return (lang == UiLang::Zh) ? "自动识别" : "auto";
    if (prof == "manga" || prof == "manga_rtl") return (lang == UiLang::Zh) ? "日漫" : "manga";
    if (prof == "webtoon" || prof == "webtoon_vertical") return (lang == UiLang::Zh) ? "条漫" : "webtoon";
    if (prof == "comic" || prof == "comic_ltr") return (lang == UiLang::Zh) ? "美漫" : "comic";
    return prof;
}

inline std::string_view tr_reasoning_effort(UiLang lang, std::string_view eff) noexcept {
    if (eff == "omit" || eff == "none") return (lang == UiLang::Zh) ? "默认关闭" : "Off";
    if (eff == "low")    return (lang == UiLang::Zh) ? "低" : "Low";
    if (eff == "medium") return (lang == UiLang::Zh) ? "中" : "Medium";
    if (eff == "high")   return (lang == UiLang::Zh) ? "高" : "High";
    return eff;
}

inline std::string_view tr_device_option(UiLang lang, std::string_view dev) noexcept {
    if (dev == "auto") return (lang == UiLang::Zh) ? "自动" : "Auto";
    if (dev == "cuda") return "CUDA";
    if (dev == "dml")  return "DirectML";
    if (dev == "cpu")  return "CPU";
    return dev;
}

inline etch::Str tr_font_category(UiLang lang, size_t idx) noexcept {
    switch (idx) {
        case 0u: return tr(lang, "黑体", "Gothic");
        case 1u: return tr(lang, "宋体", "Mincho");
        case 2u: return tr(lang, "圆体", "Rounded");
        case 3u: return tr(lang, "毛笔", "Brush");
        case 4u: return tr(lang, "漫画体", "Comic");
        default: return tr(lang, "黑体", "Gothic");
    }
}

}
