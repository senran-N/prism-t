<p align="center">
  <img src="assets/prism-t-256.png" width="96" height="96" alt="Prism-T logo" />
</p>

<h1 align="center">Prism-T</h1>

<p align="center">
  中文 | <a href="README_EN.md">English</a>
</p>

<p align="center">
  <a href="https://github.com/senran-N/prism-t/releases/tag/v0.2.0"><img src="https://img.shields.io/badge/Release-v0.2.0-5B50F0?style=flat-square" alt="Release v0.2.0" /></a>
  <a href="LICENSE"><img src="https://img.shields.io/badge/License-GPL--3.0-10B981?style=flat-square" alt="License GPL-3.0" /></a>
  <img src="https://img.shields.io/badge/Platform-Windows%20x64-00B4D8?style=flat-square" alt="Platform Windows x64" />
  <a href="https://linux.do/"><img src="https://img.shields.io/badge/Community-LINUX%20DO-1D1A4A?style=flat-square" alt="LINUX DO Community" /></a>
</p>

Prism-T 是一个面向日式漫画、彩色长条漫（Webtoon）与横排美漫的本地优先翻译与嵌字工具链。系统以可逆的 `Comic DOM` 组织页面：独立保存 `Z0` 洁净底图、`Z1` 译文排版层与 `Z2` 前景穿字遮挡层，在非掩膜原画区域严格保持逐字节无损（`L_inf == 0`），配套基于 GPU 渲染的原生桌面工作台（Desktop Studio）以及多图层 `.psd` / `.cbz` 导出。

---

## 核心特性

- **[阅读与翻译](docs/reader-and-sources.md)**：顶栏切换「阅读」和「翻译」（`Ctrl+1` / `Ctrl+2`）。阅读页可从书架打开作品，或并行搜索自己添加的图源。`Ctrl+O` 打开本地图片、文件夹或 CBZ/ZIP。支持单页、双页和条漫连续滚动。首次使用时仅搜索本地书架，可在「阅读 → 图源管理」保存目录或导入自己的 JavaScript 插件。翻译页支持导入 TTF/OTF 与整页复用排版。

- **无损预检与长条漫无缝缝合**
  - 基于二维 Haar 小波下四分位 MAD 估计图像噪声基准 $\hat{\sigma}_n$，结合 CIE Lab 统计与几何方向分布自动判定版式（`manga_rtl`、`webtoon_vertical`、`comic_ltr`）。
  - 对长条漫切片边界执行连续性检验，自动缝合跨切片气泡与文字，完成渲染后按原切片偏移无损裁回。

- **闭式笔画抠图与多层描边擦除**
  - 结合 Comic Text Detector 神经分割、扩展四周背景环色差显著性提取与拓扑包绕检验，分离字芯、内描边与外层粗描边（含跨纯黑画框与彩色背景的双描边文字）。
  - 基于 2-GMM 与 BIC 准则剥离正文汉字与振假名（`ルビ` / `義訓ルビ`），并通过 Bookstein 薄板样条（TPS）展平弯曲文本脊线。

- **物理门控多路底图修复（`Z0` Clean-Plate）与 4D 光学合成**
  - 路由调度跨版本无字生肉光流融合（`CLAHE + SIFT + USAC_MAGSAC + DIS`）、纯色气泡拉普拉斯调和插值、二维傅里叶晶格网点重构（Fisher's $g$-test）、Weickert 各向异性扩散与原生 FFT 局部掩膜 LaMa 修复（在快速 CPU 路径之后按需延迟调用）。
  - 仅在已记录的文字掩膜内写回修复像素，绝不将整页送入 VAE 或扩散重编码器。
  - 支持半透明涂层逆解混、`Z2` 前景穿字提层回压与局部漫反射照度分解（`Albedo × Shading`）。

- **字形字重自标定、气泡 SDF 排版与无损保留原图**
  - 计算气泡内腔精确欧氏距离场（SDF），以广义 Knuth-Plass 动态规划贴合气泡轮廓折行，内置中日文避头尾禁则（JIS X 4051 / GB/T 15834）、竖排强调引号（`〝...〟`）、双字纵中横（`??`、`!?`、`!!`）与 `義訓ルビ` 双层排版。
  - 基于源字 Coarea 笔画宽度与目标可变字体曲线反求连续 OpenType 字重（`100..900` `wght`），并通过拓扑孔洞填充分离字芯与外描边颜色，避免深色背景颜色反转。
  - 内置 Unicode 规范汉字异体等价表（`hanzi_variants.txt`），对中文目标下已可读的纯汉字表面文字（如 `第13話`）及浏览器界面噪点自动跳过擦除与重排，并支持 `keep_original` 逐节点无损保留原图（`L_inf == 0`）。

- **上下文叙事编译器与并行流式续译**
  - 支持视觉模式（整页标注概览 + 原尺寸节点图集）与纯文本 OCR 模式，严格校验 JSON Schema 结构化输出、数字串与伏字符号守恒。
  - 内置跨章节角色人设状态机（64 维外观聚类、双向称谓关系图）、专有名词术语表、跨节点分句续接拓扑、可选推理强度（`PRISM_T_LLM_REASONING_EFFORT`）与整页视觉二审（`PRISM_T_LLM_VISION_AUDIT`）。
  - 支持目录流式断点续译（`--stream --resume --continue-on-error`）、单页算子并行与多页并发（`PRISM_T_CONCURRENCY`），逐页原子落盘并写入本地 SQLite WAL 数据库。

- **原生 GPU 桌面工作台（`Prism-T.exe`）与多形态导出**
  - 基于 C++20、`Etch 0.3.1`、`Inlay 0.3.1` 与 `SDL3` 构建，显窗后提交可绘制帧、后台非阻塞托管 `prismtd.exe` 生命周期与 Windows Job Object 退出回收。
  - 提供作品书架、文件夹 / `.cbz` 拖入导入与实时预览、原图 / 成图 / 去字底图（`Z0`）/ 斜切幕帘 / 像素差异视图、撤销重做、气泡检查器（「保留原图」开关、字号与连续字重滑块、颜色原色保留、阅读顺序微调）、4 标签设置与内置主流大模型预设、应用内环境与模型一键部署（支持实时字节进度、取消回收与国内镜像加速）以及更新检查。
  - 原生纯 Go 实现 Adobe Photoshop `.psd` v1 编码（PackBits RLE + UTF-16BE `8BIMluni` 图层名），固定分层为 `00_Original_Raw` -> `01_Restored_Clean_Z0` -> `02..N_Node_Z1` -> `99_Foreground_Occluders_Z2`，同时支持单页 PNG、整部批量图片目录与 `.cbz` 导出。

### 适用边界与非目标

- **诚实翻译后端边界**：Prism-T 绝不内置硬编码译文词表或伪造离线假译文（`hanzi_variants.txt` 仅用于单字繁简/新旧字形等价跳过判断，不参与语义翻译）。端到端翻译需配置支持严格 JSON Schema（`response_format.type=json_schema`）的 OpenAI 兼容 Chat Completions 端点；未配置端点时可使用 `--analyze-only` 执行视觉解构、去字修复与分层 `.psd` 导出。
- **单节点本地架构**：状态存储基于单机 SQLite WAL（`prism_t.db`），算子平面运行于本地回环 `127.0.0.1:18775`，面向单机工作站设计。
- **自动化质量边界**：极细手写拟声词漏检、极端复杂遮挡与高度依赖语境的文学润色，仍可在 Desktop Studio 或导出的分层 `.psd` 中进一步精修。

---

## 系统架构

```text
[CLI / Prism-T Desktop] ---> prismtd (Go, CGO_ENABLED=0, :3090) ---> SQLite WAL (prism_t.db)
                              |---> OpenAI-Compatible LLM Endpoint (Narrative Compiler & Audit)
                              |---> Native Multi-Layer PSD v1 & Seamless CBZ Exporter
                              |
                              v  HTTP loopback (127.0.0.1:18775, auto-supervised)
                        prism-t-engine (Python, FastAPI / SciPy / OpenCV / ONNX / PyTorch)
                              |---> Scale-Invariant Preprocessor & Webtoon Seam Stitcher
                              |---> CTD + Closed-Form Matting + Outer-Rim Shell Recovery + TPS OCR
                              |---> Multi-Path Z0 Clean-Plate Solver (Flow / Laplace / FFT / PDE / LaMa)
                              +---> 4D Optical Unmixing (Alpha / Z2 / Shading) + SDF Knuth-Plass Typesetter
```

---

## 下载与快速开始

### Windows 桌面版（推荐）

前往 [GitHub Releases (`v0.2.0`)](https://github.com/senran-N/prism-t/releases/tag/v0.2.0) 下载发布包：

| 文件 | 说明 |
| --- | --- |
| `Prism-T-0.2.0-Setup.exe` | Windows 10/11 (x64) 安装包（简中 / 英文向导，内置 MSVC 运行库与独立 `uv.exe`） |
| `Prism-T-0.2.0-win64-portable.zip` | 绿色便携包（解压后直接运行 `Prism-T.exe`） |
| `SHA256SUMS.txt` | 发布包 SHA-256 校验值 |

首次运行步骤：

1. 安装并启动 **Prism-T**。应用自动在后台托管 `prismtd.exe`，用户数据与模型保存在 `%LOCALAPPDATA%\Prism-T`。
2. 在欢迎页或 **设置** 中点击 **一键初始化**，自动创建隔离 Python 运行环境（支持 NVIDIA CUDA 或 CPU 模式）并下载经 SHA-256 校验的视觉模型权重。国内网络可勾选 **国内镜像**（清华 TUNA PyPI、南京大学 PyTorch 与 HF-Mirror）加速。
3. 在 **设置 -> 翻译与模型** 中选择内置大模型预设并填入 API 密钥（可选配置 HTTP / SOCKS5 代理），拖入漫画目录或 `.cbz` 即可开始翻译。

### 翻译当前页

从书架点 **编辑译文**，或在阅读器点 **编辑本页**。右侧显示已译框数。选择一个气泡点 **识别当前框**，也可以点 **补译剩余 N 框**。补译会跳过已有译文及设为保留原图的框，按阅读顺序逐框保存。遇到失败会停在对应框；如果提示草稿已保留，核对后按 `Ctrl+Enter` 提交，避免再次请求模型。草稿保存在当前桌面会话，关闭前请确认保存成功。

视觉识字需要支持图片的模型，并开启 **结合画面翻译**。识字和补译会向所配置的服务发送图像上下文。查看整页译文按 `1`，斜切对比按 `4`。

### 预览气泡排版

在右侧修改译文、字号、字距或行距时，画布会切到成图，先用桌面字体在文字框内显示估算效果。停下后，**排版预览** 会显示正式引擎处理过的字体、折行、描边和遮挡。底图尚未修复时无法精排。预览不会调用翻译模型，也不会保存页面。

字号是目标值。若显示 **已缩至 13 px**，说明引擎为了让文字放得下而缩小了字号。可以缩短译文或减小间距，再看实际字号。点 **看已存** / **看草稿** 对比，或点 **还原样式** 只撤回当前框的样式，保留改过的译文。确认后按 `Ctrl+Enter` 提交本页所有草稿。

### 自定义文字色和描边色

在气泡编辑器中选择 **文字色** 或 **描边色**。拖动右侧彩条选色相，在左侧色盘里调饱和度和明度。也可以输入 `#RRGGBB`、`#RRGGBBAA`，或分别填写 R、G、B、A（0–255）。文字和描边各有独立的不透明度，最上面的整体不透明度会同时影响两者。选中已关闭的描边并调色时，编辑器会先开启 1 px 描边，之后可以继续调宽度。

点 **吸管** 可以在原图上查看光标位置的色值，单击取色，按 `Esc` 取消。**原色** 恢复当前通道上次保存的颜色。色盘下方保留了预设色。点 **存色** 可在本次会话中跨气泡复用自选颜色，右键移除。

### 桌面端常用快捷键

| 快捷键 | 功能 |
| --- | --- |
| `R` / `Esc` | 打开阅读器 / 返回工作台（`H` 隐藏工具栏，`F11` 全屏） |
| `1` / `2` / `3` / `4` / `5` | 切换视图：成图 / 原图 / 去字底图 (`Z0`) / 斜切对比 / 像素差异 (`L_inf`) |
| `B` / `F` / `Z` / `N` / `0` | 气泡框 / 阅读顺序流 / 光学放大镜 / 手动框选新节点 / 画面适应视口 |
| `[` / `]` | 上一页 / 下一页 |
| `Ctrl+Enter` | 提交本页气泡草稿并重渲 `Z1` |
| `Ctrl+Z` / `Ctrl+Shift+Z` (`Ctrl+Y`) | 撤销 / 重做页面编辑 |
| `Ctrl+O` / `Ctrl+,` / `Ctrl+K` | 导入漫画 / 打开设置 / 打开命令面板 |
| `Ctrl+B` / `Ctrl+I` / `Ctrl+J` | 折叠或展开左侧目录 / 右侧检查器 / 任务日志抽屉 |
| `Ctrl+Shift+G` / `Ctrl+Shift+L` | 切换简体中文与英文 / 切换浅色作画纸与午夜墨黑主题 |

---

## 从源码构建

环境要求：**Go 1.25+**、**Python 3.11+**（含 [`uv`](https://docs.astral.sh/uv/)）、**C++20 工具链**（CMake 3.24+、Ninja、Windows x64 Native Tools / `vcvars64.bat` 与同级仓库 `Etch 0.3.1` / `Inlay 0.3.1`）。编译 Windows 安装程序另需 Inno Setup 7。

```powershell
# 1. 安装 Python 视觉与数学算子依赖
uv --directory engine sync --extra dev

# 2. 下载漫画文字分割、背景修复与日文源字识别权重（含 SHA-256 校验）
uv --directory engine run python -m prism_t_engine.models

# 3. 编译纯 Go 零 CGO 控制平面单二进制
$env:CGO_ENABLED="0"; go build -ldflags="-s -w" -o prismtd.exe ./cmd/prismtd

# 4. 构建桌面客户端（在 Windows x64 Native Tools / vcvars64.bat 环境下执行）
cmake -S desktop -B desktop/build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build desktop/build

# 5. 运行桌面端（自动托管本地 prismtd.exe），或构建 0.2.0 发布安装包
.\desktop\build\Prism-T.exe
.\scripts\build-release.ps1 -Version 0.2.0
```

> Linux / macOS 下编译控制平面请使用 `CGO_ENABLED=0 go build -ldflags="-s -w" -o prismtd ./cmd/prismtd`。首次启动若未设置 `PRISM_T_ADMIN_TOKEN`，管理员令牌将自动生成于用户数据目录的 `admin.key`。

### 常用命令行操作

```powershell
# 纯视觉解构、去字修复与分层 .psd 导出（无需配置 LLM）
./prismtd.exe translate --in ./page_01.png --out ./page_01_layered.psd --analyze-only

# 配置 OpenAI 兼容端点后执行端到端翻译（支持单图、目录、.cbz/.zip 与 --ref 无字生肉）
$env:PRISM_T_LLM_BASE_URL="https://your-openai-compatible-endpoint/v1"
$env:PRISM_T_LLM_API_KEY="your-api-key"
$env:PRISM_T_LLM_MODEL="your-vision-model"
$env:PRISM_T_LLM_VISION="true"
./prismtd.exe translate --in ./raw_chapter.cbz --out ./zh_cn.cbz --work "Sample Manga" --chapter "第01话" --lang zh-CN

# 大批量图片目录流式并发断点续译（恒定内存、逐页原子落盘并同步写入本地数据库）
$env:PRISM_T_CONCURRENCY="4"
$env:PRISM_T_LLM_REASONING_EFFORT="low"
$env:PRISM_T_LLM_VISION_AUDIT="true"
./prismtd.exe translate --in ./raw_pages --out ./out_zh --work "Sample Manga" --stream --resume --continue-on-error

# 复用已保存的去字底图重试翻译或仅重新排版
./prismtd.exe retry --page-id 1 --out ./retry --psd
./prismtd.exe retry --work-id 1 --out ./retry-work --retranslate

# 导出单页分层 .psd、整部作品 .cbz 或管理术语表
./prismtd.exe export --page-id 1 --out ./page_01.psd
./prismtd.exe export --work-id 1 --out ./work_01.cbz
./prismtd.exe glossary --work "Sample Manga" --import ./glossary_terms.json
./prismtd.exe stats
```

---

## 开发者文档

详细文档位于 [`docs/`](docs/) 目录，版本变更记录见 [CHANGELOG.md](CHANGELOG.md)：

- **[快速开始与源码构建](docs/getting-started.md)**：环境准备、模型下载校验、CUDA/CPU 配置与首次运行
- **[系统架构与技术原理](docs/architecture.md)**：原生桌面、控制平面与算子分层职责、`Comic DOM` 分层、去字修复与排版原理
- **[CLI 与配置参考](docs/cli-and-configuration.md)**：全部子命令参数、流式断点续译与 `PRISM_T_*` 环境变量对照表
- **[HTTP API 参考](docs/api-reference.md)**：控制平面与 Desktop Studio 接口、鉴权机制、异步任务、SSE 事件流与多格式导出协议

---

## 仓库目录结构

```text
.
├── assets/              # 多分辨率应用图标（prism-t.ico / PNG）
├── cmd/prismtd/         # CLI 入口（serve, translate, retry, export, glossary, stats）
├── internal/
│   ├── archive/         # 目录、.cbz/.zip 自然序读取（含 AVIF/WebP 支持）与条漫切片缝合
│   ├── config/          # 环境变量、CLI 标志、运行时配置与管理员密钥
│   ├── dom/             # Comic DOM 结构与渲染/识别进度契约
│   ├── engine/          # prism-t-engine 客户端、子进程守护监督与流式并发编排器
│   ├── narrative/       # 叙事编译器、分句拓扑、汉字异体跳过与结构化 JSON Schema 校验
│   ├── psd/             # 纯 Go 原生 Photoshop .psd v1 编码器（PackBits RLE + UTF-16BE）
│   ├── server/          # HTTP JSON API、鉴权、异步任务队列、安装管理、SSE 事件流与图源代理
│   ├── source/          # 远程漫画图源客户端
│   ├── store/           # SQLite WAL 存储（作品、页面、角色人设簇、称谓图与术语表）
│   └── version/         # 构建版本元数据
├── engine/              # Python 视觉与数学算子服务（FastAPI / SciPy / OpenCV / ONNX / PyTorch）
├── desktop/             # C++20 原生 GPU 桌面工作台（Etch + Inlay + 自定义 HLSL 着色器）
├── packaging/windows/   # Inno Setup 7 Windows 安装程序脚本（prism-t.iss）
├── scripts/             # 发布打包（build-release.ps1）、启动脚本与基准验证工具
├── docs/                # 开发者文档
├── CHANGELOG.md         # 版本变更日志
└── start-studio.bat     # Windows 桌面工作台源码一键启动入口
```

---

## 测试验证

```bash
# Go 静态检查、单元测试与路由/编排集成测试
CGO_ENABLED=0 go vet ./...
CGO_ENABLED=0 go test -count=1 ./...

# Python 算子平面数学不变量与排版测试
uv --directory engine run pytest -q

# 原生桌面客户端构建与单元测试
cmake --build desktop/build --target prismt-desktop prismt_desktop_tests
ctest --test-dir desktop/build --output-on-failure
```

---

## 社区与开源致谢

### 社区认可

本项目积极参与并认可 [LINUX DO 社区](https://linux.do/)。

<a href="https://linux.do/">
  <img src="https://ld.xh.do/ld-badge.svg" alt="认可 LINUX DO 社区" width="280" />
</a>

### 模型与基础组件致谢

模型权重按需下载至本地用户数据目录，不随代码仓库分发，下载器会记录来源 URL 与 SHA-256 校验信息：

- [Comic Text Detector](https://github.com/dmMaze/comic-text-detector)（漫画文字检测与分割）
- [AnimeMangaInpainting](https://huggingface.co/dreMaz/AnimeMangaInpainting)（基于 [LaMa](https://github.com/advimman/lama) 的漫画背景修复模型）
- [manga-ocr-nar-small](https://huggingface.co/muscgab/manga-ocr-nar-small)（日文源字识别 ONNX 权重，其权重受 CC BY-NC-SA 4.0 许可约束，详见下载目录 `NOTICE`）

桌面界面与基础组件：`Etch 0.3.1`、`Inlay 0.3.1`、`SDL3`、`HarfBuzz`、`SQLite`。

---

## 参与贡献与安全反馈

- 贡献流程与代码规范请参阅 [CONTRIBUTING.md](CONTRIBUTING.md)。
- 安全边界说明与漏洞报告方式请参阅 [SECURITY.md](SECURITY.md)。

## 许可证

本项目源代码基于 [GNU General Public License v3.0](LICENSE) 开源。
