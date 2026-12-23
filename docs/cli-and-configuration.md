# CLI 与配置参考

`prismtd` 是 Prism-T 的控制平面与 CLI 单二进制入口，涵盖本地 HTTP JSON API 服务、批量翻译、断点续译、分层导出、术语管理与统计查询。交互式桌面工作台由 `desktop/build/Prism-T.exe` 与启动脚本 `start-studio.bat` / `scripts/start-studio.ps1` 提供。

## 1. 子命令总览

```text
prismtd <command> [flags]
```

| 子命令 | 说明 |
| --- | --- |
| `serve` | 启动控制平面 HTTP JSON API 与本地 `prism-t-engine` 守护监督器 |
| `translate` | 翻译单图、图片目录、条漫切片目录或 `.cbz` / `.zip` 归档 |
| `retry` | 复用数据库中已保存的视觉分析与去字底图，重新翻译或重新排版渲染 |
| `export` | 将数据库中的单页或整部作品导出为原生多图层 `.psd` 或 `.cbz` |
| `glossary` | 导入或查看作品级专有名词与双关振假名术语表 |
| `stats` | 输出当前数据库的作品、页面、待复核队列、角色簇与术语统计 |

---

## 2. 子命令详细标志

### `prismtd serve`

| 标志 | 默认值 | 说明 |
| --- | --- | --- |
| `--listen` | `127.0.0.1:3090` | HTTP 监听地址 |
| `--engine-url` | `http://127.0.0.1:18775` | 本地算子服务 URL |
| `--engine-dir` | `engine` | Python 算子目录路径 |
| `--db` | `data/prism_t.db` | SQLite WAL 数据库路径 |
| `--device` | `auto` | 计算设备（`auto`、`cpu`、`gpu`、`cuda`、`dml`） |
| `--llm-url` | 环境变量 | OpenAI 兼容 LLM Base URL |
| `--llm-model` | 环境变量 | LLM 模型标识 |

`prismtd serve` 仅提供 HTTP JSON API、SSE 事件流与二进制图像/归档接口，不托管静态网页；访问 `GET /` 返回 `{"service":"Prism-T Control Plane","api":"/api/v1/health"}`。

### `prismtd translate`

| 标志 | 默认值 | 说明 |
| --- | --- | --- |
| `--in` | （必填） | 输入图片、图片目录或 `.cbz` / `.zip` 归档 |
| `--ref` | `""` | 可选无字/异语种参考版路径（用于跨版本光流底图融合） |
| `--out` | `""` | 输出路径（`.cbz`、单页 `.psd` 或输出目录；留空则仅写入数据库） |
| `--work` | `Default Work` | 作品名（写入角色人设与术语库） |
| `--chapter` | `Chapter 1` | 章节名 |
| `--profile` | `auto` | 版式配置（`auto`、`manga_rtl`、`webtoon_vertical`、`comic_ltr`） |
| `--lang` | `zh-CN` | 目标语言（如 `zh-CN`、`zh-TW`、`en`、`ko`） |
| `--style` | `natural` | 翻译风格/语域预设（`natural`、`faithful`、`concise`、`literary`、`colloquial`、`formal`、`technical`） |
| `--context` | `""` | 可选作品/场景/领域上下文提示，用于引导术语与语气选择 |
| `--analyze-only` | `false` | 仅执行去字修复与版面反编译，不调用 LLM |
| `--psd` | `false` | 输出目录模式下同步为每页生成分层 `.psd` |
| `--stream` | `false` | 目录流式逐页翻译，恒定内存并逐页立即原子写盘 |
| `--resume` | `false` | 断点续译（自动启用 `--stream`）：按原图哈希匹配已保存的画布，续跑未完成阶段，并重新导出成品 |
| `--continue-on-error` | `false` | 流式模式下单页失败不中断整批，`<out>/_failed_pages.jsonl` 记录本次运行的失败明细 |
| `--preserve-art-text` | `false` | 视觉翻译时保留人物皮肤纹身、服饰印花、半透明印章等装饰性图案文字不擦除不重绘，保护画面美感 |
| `--device` | `auto` | 计算设备（`auto`、`cpu`、`gpu`、`cuda`、`dml`） |
| `--db` / `--engine-url` / `--engine-dir` / `--llm-url` / `--llm-model` | 同环境变量 | 覆盖默认路径与后端配置 |

### `prismtd retry`

| 标志 | 默认值 | 说明 |
| --- | --- | --- |
| `--page-id` | `0` | 重试指定单页（与 `--work-id` 二选一） |
| `--work-id` | `0` | 按阅读顺序恢复整部作品所有已存页面 |
| `--out` | （必填） | 输出目录 |
| `--lang` | `zh-CN` | 目标语言 |
| `--psd` | `false` | 同步导出分层 `.psd` |
| `--retranslate` | `false` | 即使该页已存在完成译文，仍显式重新请求 LLM 翻译 |
| `--db` | `data/prism_t.db` | SQLite 数据库路径 |

翻译或嵌字中断时，数据库保留已完成的去字底图和已校验译文。再次运行目录任务时，`--resume` 会按原图哈希匹配单页和拼接画布。单页或归档任务可使用 `retry --page-id` 或 `retry --work-id`。导出接口会报告缺少成品的页面，`--analyze-only` 生成的分析底图可以单独导出。

### `prismtd export` / `glossary` / `stats`

- `prismtd export --page-id <ID> --out ./page.psd`：导出单页原生多图层 `.psd`。
- `prismtd export --work-id <ID> --out ./work.cbz`（或传目录路径批量导出 `.psd`）。
- `prismtd glossary --work "<作品名>" [--import ./terms.json] [--export ./terms.csv] [--format json|csv|tsv] [--replace]`：支持 JSON（数组或 `{"terms":[...]}`）、CSV、TSV 导入导出；默认合并更新，传 `--replace` 原子替换该作品全部术语。
- `prismtd stats [--db ./data/prism_t.db]`：输出 JSON 统计摘要。

---

## 3. 原生桌面工作台（`prismt-desktop` 与启动脚本）

Windows 下可通过 `start-studio.bat` 或 `scripts/start-studio.ps1` 启动桌面工作台。脚本默认探测 `127.0.0.1:3090/api/v1/health`，必要时自动拉起 `prismtd.exe serve --listen 127.0.0.1:3090`，再启动 `desktop/build/Prism-T.exe`（支持 `-ListenAddr`、`-SkipDaemon` 并将剩余参数透传给桌面客户端）。

`Prism-T.exe` 支持以下命令行标志：

| 标志 | 默认值 | 说明 |
| --- | --- | --- |
| `--server` | `http://127.0.0.1:3090` | 控制平面 URL |
| `--token` | 仅本地服务自动读取 `PRISM_T_ADMIN_TOKEN` 或 `data/admin.key` | 管理员令牌覆盖 |
| `--demo` | `false` | 启动合成光学演示工作区（不依赖后端） |
| `--headless` | `""` | 离屏渲染输出 PNG 路径后退出 |
| `--width` / `--height` | `1440` / `900` | 视口宽高（像素） |
| `--lang` | `zh` | 桌面工作台界面语言（`zh` 简体中文 / `en` 英文，界面内可点击标题栏 `中/EN` 按钮或按 `Ctrl+Shift+G` 实时切换） |
| `--dark` / `--light` | `--light` | 初始主题（默认 `--light` Sakuga Paper） |
| `--view` | `final` | 舞台视图模式（`final`、`raw`、`clean`、`split`、`diff`） |
| `--tab` | `bubble` | 右侧检查器页签（`bubble`、`narrative`、`telemetry`） |
| `--page` | `translate` | 启动页面：`read`（书架）或 `translate`（翻译） |
| `--search` | 无 | 在书架和用户已添加的图源中并行搜索书名；未添加图源时只查书架 |
| `--reader` | 关闭 | 直接阅读当前作品 |
| `--left-tab` | `works` | 翻译侧栏 `works` / `pages`；`sources` 打开阅读页的图源管理 |
| `--palette` / `--jobs` / `--burst` | `false` | 启动时打开命令面板、打开任务/SSE 抽屉或触发 Sakuga VFX 爆发帧 |
| `--autostart` | `false` | 本地 `prismtd.exe` 未监听时由桌面客户端自动拉起 |
| `--renderer` | 自动选择 | 强制 SDL3 GPU 后端（`vulkan`、`direct3d12`、`metal`） |

---

## 4. 环境变量参考

`serve`、`translate` 和 `retry` 先读取环境变量，再应用数据目录下 `settings.json` 中保存的字段。显式命令行参数优先。工作台只保存实际修改的字段，修改目标语言不会把环境变量中的模型密钥写入文件。更换模型接口地址时，请提供新地址的密钥，或选择含凭证的本地模型预设。

| 环境变量 | 默认值 | 说明 |
| --- | --- | --- |
| `PRISM_T_LISTEN` | `127.0.0.1:3090` | HTTP 服务监听地址 |
| `PRISM_T_ENGINE_URL` | `http://127.0.0.1:18775` | 本地算子平面地址 |
| `PRISM_T_ENGINE_DIR` | `engine` | Python 算子工程目录 |
| `PRISM_T_DATA_DIR` | `data` | 数据与密钥目录 |
| `PRISM_T_DB_PATH` | `data/prism_t.db` | SQLite WAL 数据库路径 |
| `PRISM_T_ADMIN_TOKEN` | 自动生成至 `data/admin.key` | 管理接口鉴权令牌 |
| `PRISM_T_CORS_ORIGINS` | `""`（同源） | 逗号分隔的允许跨域源白名单 |
| `PRISM_T_AUTO_ENGINE` | `true` | 是否由 `prismtd` 自动拉起并监督 `prism-t-engine` |
| `PRISM_T_DEVICE` | `auto` | 计算设备（`auto` / `cpu` / `gpu` / `cuda` / `dml`） |
| `PRISM_T_TARGET_LANG` | `zh-CN` | 默认目标语言 |
| `PRISM_T_TRANSLATION_STYLE` | `natural` | 默认翻译风格预设（`natural`、`faithful`、`concise`、`literary`、`colloquial`、`formal`、`technical`） |
| `PRISM_T_TRANSLATION_CONTEXT` | `""` | 默认领域/作品背景上下文提示（最多 2000 字符） |
| `PRISM_T_TRANSLATION_CACHE_SIZE` | `512` | 文本翻译/改写/备选译文的 LRU 缓存容量（`0` 表示禁用，最大 `10000`） |
| `PRISM_T_LLM_BASE_URL` | `""` | OpenAI 兼容 Chat Completions Base URL |
| `PRISM_T_LLM_API_KEY` | `""` | LLM API 密钥 |
| `PRISM_T_LLM_MODEL` | `gpt-4o-mini` | LLM 模型名称 |
| `PRISM_T_LLM_VISION` | `false` | 设为 `true` 启用整页+节点图集视觉翻译模式 |
| `PRISM_T_PRESERVE_ART_TEXT` | `false` | 设为 `true` 保留人物身体纹身/服饰印花/半透明印章等装饰性图案文字原画不改动 |
| `PRISM_T_LLM_REASONING_EFFORT` | `none` | 推理档位（如 `none`、`low`、`medium`、`high`、`auto`） |
| `PRISM_T_LLM_VISION_AUDIT` | `false` | 设为 `true` 启用整页第二遍视觉语义复核 |
| `PRISM_T_LLM_SOURCE_PREPASS` | `false` | 设为 `true` 启用独立的纯源文预转录通道 |
| `PRISM_T_LLM_TIMEOUT_SECONDS` | `300` | 单次 LLM 流式请求超时时间（秒） |
| `PRISM_T_LLM_BATCH_SIZE` | `32` | 单次翻译请求包含的最大节点数，遇到请求过大、超时或响应截断时自动缩批 |
| `PRISM_T_SOURCE_LINES_PER_REQUEST` | `24` | 密集节点预转录单批最大行数 |
| `PRISM_T_SKIP_SOURCE_OCR` | `false` | 视觉模式下设为 `true` 跳过本地逐行 `source_readings` 识别，显著降低 `DetectLayout` 耗时与显存占用 |
| `PRISM_T_CONCURRENCY` | `1` | 并发处理页数（目录流式翻译推荐 `4`–`8`） |
