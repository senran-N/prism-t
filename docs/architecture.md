# 系统架构与技术原理

Prism-T 采用「原生 GPU 桌面客户端 + Go 控制平面 + Python 算子平面」三层本地架构，将交互渲染、业务编排与状态持久化、LLM 叙事编译以及重型视觉/数值计算清晰解耦。

## 1. 分层职责边界

```text
+-------------------------------------------------------------------+
| prismt-desktop (C++20, desktop/, Native GPU Studio)               |
|  - Etch (SDL3 GPU D3D12/Vulkan/Metal, HarfBuzz, Slug, HLSL)       |
|  - Inlay (InlayDoc Markdown/TeX/Mermaid, InlaySurface TSX, Inbox) |
+---------------------------------+---------------------------------+
                                  | HTTP JSON API + SSE (127.0.0.1:3090)
                                  v
+---------------------------------+---------------------------------+
| prismtd (Go, CGO_ENABLED=0, :3090)                                |
|  - Archive I/O (dir / .cbz / .zip / PNG / JPEG / WebP / AVIF)     |
|  - SQLite WAL Store (works / pages / characters / glossary)       |
|  - Narrative Compiler (Vision packet / JSON Schema / Audit)       |
|  - Native Binary PSD v1 Writer (PackBits RLE + UTF-16BE luni)     |
|  - Engine Supervisor (auto-spawn / health probe / auto-restart)   |
+---------------------------------+---------------------------------+
                                  | HTTP Loopback (127.0.0.1:18775)
                                  v
+---------------------------------+---------------------------------+
| prism-t-engine (Python, FastAPI, stateless)                       |
|  - /health                                                        |
|  - /v1/check_seam       (Webtoon boundary continuity test)        |
|  - /v1/analyze          (layout detection and layer restoration)  |
|  - /v1/render           (SDF Knuth-Plass typeset + Z0/Z1/Z2 comp) |
+-------------------------------------------------------------------+
```

- **两阶段闭环流水线**：翻译单页时，`prismtd` 先调用 `/v1/analyze?stage=layout` 获取版面与节点框，随后并行发起 `/v1/analyze?stage=restore`（仅传 `layout_token` 复用缓存视觉状态，命中淘汰仅在 `410 Gone` 时回传原图重试）与远端 LLM 视觉翻译；若被叙事拒绝的非文字框与相邻保留节点发生空间重叠，自动触发带 `ExcludeNodeIDs` 的增量去污重修；排版阶段若字号退化超限（`< 0.72 * source_font_size_px`），触发锁定原文的闭环二次压缩重排并在渲染缓存未失效节点上复用既有 `Z1` 图层。
- **毫秒级局部重排**：用户在 Desktop Studio 修改译文、字号或位置时，客户端通过 `prismtd` JSON API 调用 `/v1/render`，复用缓存的 `clean_z0`、`z2_occluder_mask` 与 `shading_map`，不重复执行 OCR 与去字修复。`prismtd` 不托管静态 HTML，`GET /` 仅返回服务元信息 JSON。

## 2. Comic DOM 与三层可逆合成

每页在 SQLite 中以 `PageDOM`（`schema_version = 1`）持久化，包含：

- **`00_Original_Raw`**：无损原始输入图像；
- **`01_Restored_Clean_Z0`**：仅在已记录 `stroke_alpha > 0` 掩膜支持内写回的洁净底图；
- **`02..N_Node_Z1`**：逐节点独立排版渲染的新译文透明图层（附带 `render_fingerprint` 实现未改动节点缓存复用）；
- **`99_Foreground_Occluders_Z2`**：从外部画作连续穿入文字区域的前景遮挡层（如发丝、武器、边框）。

合成严格遵守 **非掩膜原画逐字节无损不变式（`L_inf == 0`）**：对所有 `stroke_alpha == 0` 且 `rendered_z1_alpha == 0` 的像素，最终输出与原始输入保持 `uint8` 逐字节完全一致。

## 3. 视觉与数学算子关键机制

### 3.1 预检与长条漫跨切片缝合
- 使用非重叠二维 Haar 小波高频子带的下四分位 MAD 估计传感器噪声 $\hat{\sigma}_n$，结合 CIE Lab 统计与几何方向自动判定版式（`manga_rtl` / `webtoon_vertical` / `comic_ltr`）。
- 对连续同宽切片边界执行经验分位数连续性检验，自动缝合被物理切分的气泡与文字，渲染后再按原切片偏移无损裁回。

### 3.2 闭式抠图、多层描边回收与振假名剥离
- **完整四周背景环采样**：从扩展页裁图采样多边形完整外周背景，按真实外周亮度与色差显著性判定前景，避免跨「纯黑画框 + 彩色背景」长竖列发生极性反转或丢弃与背景同灰度的彩色字芯。
- **外层描边壳回收（`_recover_outer_outline_shell`）**：以实测笔画半径 Tukey 上界为尺度，联合 Laplace 外背景与最近可见外像素双重对比，并对满足拓扑包绕占比的外层不透明描边（如三层双描边字幕的粗黑外框）做连通回收与 BH-FDR 抗锯齿羽化。
- **汉字—振假名分离**：基于对数面积 2-GMM 与 BIC 模型选择剥离正文与旁注振假名（`ルビ` / `義訓ルビ`），并通过 Bookstein TPS 展平弯曲文本脊线。

### 3.3 多路物理门控 `Z0` 底图修复
- **跨版本无字生肉光流融合**：提供 `--ref` 时以 `CLAHE + SIFT + USAC_MAGSAC` 粗配准叠加稠密 `DIS Optical Flow` 移植真实原画。
- **纯色拉普拉斯调和插值**：纯色气泡直接求解稀疏 Dirichlet 边值方程 $\Delta u = 0$。
- **二维傅里叶晶格网点重构**：以 Fisher's $g$-test 检出周期网点基频并拟合实三角级数相位。
- **Weickert 各向异性扩散 / 双调和方程 / 局部掩膜 LaMa**：在复杂画作上通过隐藏可观测背景环的交叉验证误差择优，仅写回实测掩膜支持。

### 3.4 4D 光学解混与 SDF 排版
- **4D 光学解混与 `Z2` 延拓羽化**：在 sRGB / 线性光双域自适应反演半透明涂层不透明度与前景墨色，利用异质局部条带连通性与外围 1px 软抗锯齿羽化提取 `Z2` 前景遮挡层，并在重排文字超出原掩膜时按连通色容差安全延拓 `Z2`（同时在所有未改写像素严格守恒 `L_inf == 0`）；SFX 采样以 2D 调和扩展保留真实渐变场纹理。
- **气泡测地线 SDF 与无锁多线程排版**：利用彩色分格暗谷补偿切分彩漫分格；对连体多叶气泡在内腔执行规范化测地线 Voronoi 归属划分；对倾斜封闭气泡按主轴旋转对齐求解后逆变换回贴，并对 `1..3` 行弯曲表面支持紧凑裁切 TPS 形变；引擎层使用线程局域 `FT_Face` 与纯数值度量缓存消除渲染锁竞争；修复验证除逐像素 MSE 与 Scharr 梯度差外，并入白化梯度能量守恒约束防止过度模糊。

## 4. 叙事编译与并发因果流式编排

- **SQLite 读写分离与内容寻址去重**：写入连接池限定单连接 `_txlock=immediate` 事务锁，读连接池以多连接 `query_only(1)` 并发服务；所有重型 Base64 掩膜通过独立 `patch_blobs` 表以全长 `blake3` 摘要去重脱水存储，并维护归一化 `page_dialogue_turns` 索引实现毫秒级近期滑动窗口与跨话情景记忆召回，结合严格紧阈值角色重识别与单对假名/译名术语自举回写。
- **严格输出契约与反馈压缩**：使用 Chat Completions SSE 流配合 `response_format.type=json_schema`，按节点 ID 键控输出 `target_segments`，校验数字串、伏字符号串与分段拼接一致性；提供 `CompressShrunkNodes` 锁定 `source_text` 专攻排版超限节点二次精简。
- **三段式因果流式管线**：`TranslatePageStream` 解耦为「Stage A 序贯条漫跨缝聚合（`/v1/check_seam`） -> Stage B 有界并发 `/v1/analyze?stage=layout` + `/v1/analyze?stage=restore` 视觉工人池 -> Stage C 严格按单元因果序串行执行 `CompilePageTranslations`、重叠去污、`/v1/render`、压缩重排、无损重切与即时持久化」，兼具高并发吞吐与跨页对话/术语连续性。
