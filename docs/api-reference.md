# HTTP API 参考

`prismtd serve` 默认在 `http://127.0.0.1:3090` 提供 HTTP JSON API、SSE 实时任务事件流以及无损图片/导出流，供原生桌面工作台（`prismt-desktop`）与外部脚本调用。服务不托管静态 HTML，访问 `GET /` 返回 `{"service":"Prism-T Control Plane","api":"/api/v1/health"}`。

## 1. 鉴权规则

- **只读浏览与导出接口**：默认可直接在本地访问。
- **写入、翻译、重排、删除与配置接口**：采取 Fail-Closed 策略，必须在请求头携带管理员令牌：
  - `X-Prism-Token: <token>`，或
  - `Authorization: Bearer <token>`
- 令牌来自环境变量 `PRISM_T_ADMIN_TOKEN`，未设置时保存在 `data/admin.key`。

### 错误响应

控制平面和 Python 算子的失败响应都使用 JSON。例如未配置翻译端点时返回 HTTP 422：

```json
{"code":"no_translation_backend","error":"no LLM translation endpoint configured (set PRISM_T_LLM_BASE_URL and PRISM_T_LLM_API_KEY, or pass --analyze-only)"}
```

客户端用 `code` 判断处理方式，向用户显示 `error`。请求参数错误使用 `invalid_request`，资源不存在使用 `not_found`，操作与当前状态冲突使用 `conflict`。本地引擎无法连接时返回 503 / `engine_unavailable`。翻译提供方拒绝请求时通常返回 502 / `upstream_error`，限流返回 429 / `rate_limited`，超时返回 504 / `timeout`。异步翻译任务在快照中使用 `error_code` 和 `error`。

---

## 2. 只读与导出接口

| 方法与路径 | 说明 |
| --- | --- |
| `GET /` | 返回控制平面服务元信息 JSON：`{"service":"Prism-T Control Plane","api":"/api/v1/health"}` |
| `GET /api/v1/health` | 控制平面、算子状态和 LLM 配置（含 `llm_timeout_seconds`、`translation_style` 与 `translation_cache` 命中统计）。算子启动期间 `engine_connected=false`，可查询初始化进度。 |
| `GET /api/v1/translation/styles` | 列出内置翻译风格/语域预设（`natural`、`faithful`、`concise`、`literary`、`colloquial`、`formal`、`technical`）及其说明 |
| `GET /api/v1/stats` | 已收录作品数、总页数、待复核页数、角色簇数与术语表规模 |
| `GET /api/v1/setup/status` | 校验和安装期间返回阶段、消息及进度，结束后返回运行时配置、模型校验结果和可恢复的模型字节数。仅在 `progress_known=true` 时将 `progress` 显示为百分比。 |
| `GET /api/v1/works` | 作品书架列表（含页数、章节数、封面 `cover_page_id` 与待复核计数） |
| `GET /api/v1/pages?work_id={id}&needs_review=1` | 查询作品下所有页面摘要或按待复核状态筛选 |
| `GET /api/v1/pages/{id}/dom` | 获取单页完整 `Comic DOM` JSON（含节点框、译文、样式与诊断指标） |
| `GET /api/v1/pages/{id}/raw` | 下载单页无损原始 PNG |
| `GET /api/v1/pages/{id}/composite` | 查看单页预览。处理中的页面可能返回去字底图或原图。 |
| `GET /api/v1/pages/{id}/composite?download=1` | 下载已完成的 PNG。页面尚未完成时返回 HTTP 409 和错误码 `page_incomplete`。 |
| `GET /api/v1/pages/{id}/export/psd` | 实时编码下载单页原生多图层 `.psd`（`00_Original_Raw` / `01_Restored_Clean_Z0` / `Z1` / `99_Foreground_Occluders_Z2`） |
| `GET /api/v1/works/{id}/export/cbz` | 按阅读顺序打包。默认遇到未完成页返回 409，加 `?skip_incomplete=1` 则导出已完成页。成功响应头 `X-Prism-Exported-Pages`、`X-Prism-Skipped-Pages` 和 `X-Prism-Archive-Entries` 分别给出已导出的书架页数、未完成页数和包内图片数。条漫画布回切后可能产生多张图片。 |
| `GET /api/v1/works/{id}/personas` | 获取作品角色人设簇、双向称谓关系图与术语表 |
| `GET /api/v1/works/{id}/glossary/export?format=json\|csv\|tsv` | 将作品术语表导出为 JSON、CSV 或 TSV |
| `GET /api/v1/pages/{id}/export/script?format=json\|markdown\|tsv` | 按阅读顺序导出单页双语对照脚本（含原文、译文、说话人、角色与源/目标语言） |
| `GET /api/v1/works/{id}/export/script?format=json\|markdown\|tsv` | 按章节与页序导出整部作品的双语对照脚本 |
| `GET /api/v1/jobs` | 返回当前和近期任务的完整快照，字段为 `version`、`jobs` 和 `active`。没有运行中的任务时 `active` 为 `null`。 |
| `GET /api/v1/jobs/{id}` | 查询指定异步任务的实时进度（下载数、完成页数、阶段与错误信息） |
| `GET /api/v1/events` | Server-Sent Events（`text/event-stream`）实时推送异步任务快照（`event: jobs`，20 秒心跳） |
| `GET /api/v1/pages/{id}/thumbnail` | 书架原图缩略图，长边最多 384 像素。 |
| `GET /api/v1/sources` | 仅列出用户添加的图源，空库返回 `{"sources":[]}` |
| `GET /api/v1/sources/cover?url={url}` | 获取公开封面图片，可用的图像格式由解码器检查。 |

---

轮询和 SSE 使用相同的任务快照。客户端丢弃版本号较小的快照，切换服务时清空版本号。慢客户端可能跳过中间版本。每份快照都包含最近 20 个任务及窗口外仍在运行的任务。

`GET /api/v1/health` 的 `engine.layout_cache` 显示缓存条目数、数组占用字节数、容量、命中、未命中、淘汰和超限次数。数组占用不包含正在运行的请求或 Python 对象本身。

## 3. 受保护的写入与工作台接口（需管理员令牌）

| 方法与路径 | 说明 |
| --- | --- |
| `GET /api/v1/admin/auth` | 校验管理员令牌是否有效 |
| `GET /api/v1/settings` | 读取当前运行时配置（计算设备、LLM 端点/模型/推理档位/复核开关，API Key 脱敏返回） |
| `PATCH /api/v1/settings` 或 `POST /api/v1/settings` | 只更新提交的设置。允许显式传入 `false` 或空代理地址。未知字段、越界数值和无效地址返回 HTTP 400。 |
| `POST /api/v1/setup/install` | 启动或继续安装，返回 202。可传 `profile`（auto/cpu/cuda）、`mirror`（official/cn）、`install_runtime`、`download_models`。已有安装任务时返回 409。 |
| `POST /api/v1/setup/cancel` | 停止当前任务，保留已下载的字节和已校验的安装包。 |
| `POST /api/v1/settings/models` | 使用设置草稿查询服务商的 `GET /models`。需管理员令牌。传 `{}` 使用当前配置，也可传 `llm_base_url`、`llm_api_key`、`proxy_url` 或预设；无需模型 ID。只返回去重排序后的 `{"models":["…"]}`，不保存设置。禁止跟随重定向，超时 15 秒，响应上限 4 MiB。 |
| `POST /api/v1/settings/test-llm` | 实时探测当前 LLM 端点连通性与延迟 |
| `POST /api/v1/translate` | `multipart/form-data` 同步上传单图、多图或 `.cbz`（可选 `ref_files`）执行解构/翻译 |
| `POST /api/v1/translate/detect` | 本地零依赖自动识别输入文本的源语言代码（`ja`、`ko`、`zh-Hans`、`zh-Hant`、`en` 等）与置信度 |
| `POST /api/v1/translate/text` | 自由文本或多段批量文本翻译，支持源语言自动识别、风格预设、上下文提示、作品术语表绑定、占位符与代码块保护、LRU+Singleflight 缓存；传 `stream: true` 或 `?stream=1` 时以 SSE（`event: delta` / `event: result`）流式输出 |
| `POST /api/v1/translate/alternatives` | 为源文本生成多条不同语气的备选译文与说明 |
| `POST /api/v1/jobs/translate` | `multipart/form-data` 异步提交批量上传或本地目录图片翻译任务，立即返回 `202 Accepted` 与 `job` ID |
| `POST /api/v1/jobs/source-translate` | 从远程图源、图片直链、归档或通用漫画图集页启动流式译制 |
| `POST /api/v1/jobs/{id}/cancel` | 取消运行中的异步翻译任务 |
| `POST /api/v1/pages/{id}/translate` | 对指定页面重新执行翻译与嵌字 |
| `POST /api/v1/pages/{id}/translate-box` | 对单框执行只读识别与翻译（响应包含 `detected_source_lang`）。读取作品上下文，不写整页检查点、不改变页面版本。客户端收到有效译文后，使用原 `base_revision` 提交 `/rerender`。关闭「结合画面翻译」时返回 422 `vision_required`。 |
| `POST /api/v1/pages/{id}/nodes/{nodeId}/refine` | 结合页面上下文与术语表对指定气泡节点执行指令式改写/润色（返回建议译文，不直接修改页面版本） |
| `POST /api/v1/pages/{id}/nodes/{nodeId}/alternatives` | 结合作品术语表与页面源语言为指定气泡节点生成多条备选译文 |
| `POST /api/v1/pages/{id}/preview` | 只读排版预览。提交完整 `dom`、`base_revision` 和可选 `target_lang`，返回 `image/png`，不更新版本、不调用翻译模型。`X-Prism-Font-Sizes` 是按节点顺序排列的实际字号 JSON 数组，跳过的节点为 0，超过 4096 字节时省略。 |
| `POST /api/v1/pages/{id}/rerender` | 提交编辑后的 `Comic DOM` 节点文本/排版/框位置，跳过 OCR 与底图修复即时重排合成 |
| `POST /api/v1/pages/{id}/review` | 将已完成翻译和渲染的页面标记为已审。待翻译页返回 HTTP 409，并保留当前进度。 |
| `DELETE /api/v1/pages/{id}` | 删除单页记录 |
| `PATCH /api/v1/works/{id}` | 重命名作品 |
| `DELETE /api/v1/works/{id}` | 级联删除整部作品及其所有页面、角色与术语记录 |
| `POST /api/v1/works/{id}/glossary` | 新增或更新作品级专有名词及振假名覆盖规则 |
| `POST /api/v1/works/{id}/glossary/import?format=json\|csv\|tsv&replace=0\|1` | 批量导入作品术语表（支持 JSON/CSV/TSV，默认合并更新，`replace=1` 原子替换并清空翻译缓存） |
| `POST /api/v1/works/{id}/characters` | 更新角色簇名称、第一人称与口癖风格 |
| `POST /api/v1/works/{id}/relations` | 更新角色间双向称谓与语域规则 |
| `GET /api/v1/fonts`、`POST /api/v1/fonts` | 列出字体，或以 multipart 字段 `font` 上传一份 TTF/OTF，返回 `{id,name}`。 |
| `POST /api/v1/sources/plugins` | 正文为 UTF-8 JS 源码，返回图源 ID 与元数据。加 `?inspect=1` 仅解析名称和来源，不执行或安装脚本。[脚本接口](reader-and-sources.md) |
| `POST /api/v1/sources/read` | 请求体同缩略图预览，返回原尺寸 PNG。 |
| `POST /api/v1/reader/books` | multipart 多个 `files`，或 JSON `{archive_url,source_id}`，返回 `{id,count,digest}`。 |
| `GET /api/v1/reader/books/{id}/{index}` | 临时阅读会话中从 0 开始的页号，返回 PNG。 |
| `DELETE /api/v1/reader/books/{id}` | 关闭阅读会话，释放缓存。 |
| `POST /api/v1/sources` | 注册远程漫画图源 |
| `DELETE /api/v1/sources/{id}` | 删除已注册图源 |
| `POST /api/v1/sources/probe` | 打开图源、搜索作品或读取章节目录，返回可继续浏览的条目或可导入的页面。 |
| `POST /api/v1/sources/preview` | 传入 `page` 和可选的 `source_id`，取得该页的 PNG 缩略图。预览只需运行控制平面。 |

### 保存页面与处理冲突

`GET /api/v1/pages/{id}/dom` 在 `dom` 和 `summary` 旁返回字符串 `revision`。编辑页面时保留这个值，向 `POST /api/v1/pages/{id}/rerender` 提交完整的 `dom` 和对应的 `base_revision`。缺少版本返回 HTTP 428。成功后用响应中的新版本继续编辑。

预览使用与提交相同的版本校验。`/preview` 不接受 `mark_reviewed: true`。尚未修复底图的检测页可能返回 HTTP 409 `page_not_restored`。客户端只展示当前页面和当前草稿的最新结果，提交时仍使用原来的 `base_revision`。

如果其他操作已经改过同一页，服务端返回 HTTP 409 和错误码 `page_conflict`。重新读取页面，在最新内容上应用需要保留的字段后再提交。复核和整页重译也接受 `base_revision`，可用它确保操作针对用户看到的版本。

颜色字段 `style.fg_color_rgba` 和 `style.outline_color_rgba` 使用 0–255 的 RGBA 数组。手动设色时设置 `manual_style: true`，并对相应通道设置 `manual_ink: true`（使用所选文字色，不混入原字纹理）或 `manual_outline: true`（保留所选描边色和宽度）。两个通道的 Alpha 分别生效，再乘以整体 `blend_alpha`。预览与提交使用同一套颜色规则。

### 多源搜索

桌面端为每个已选来源独立调用 `POST /api/v1/sources/probe`，最多四个并发请求。未添加图源时只搜索本地书架，不发送探测请求。在线搜索必须指定已保存的 `source_id`，例如 `{"source_id":7,"action":"search","query":"书名"}`。JavaScript 插件调用 `search`，普通目录按当前页的作品或章节标题过滤。翻页时保留搜索参数。

### 从图源导入章节

1. 向 `POST /api/v1/sources/probe` 发送 `{"kind":"direct","url":"https://library.example/volume.cbz"}` 打开用户提供的链接，或用 `{"source_id":7}` 打开已保存的图源。
2. JS 插件使用 `action:"chapters"` 和作品 `id` 打开目录，再用 `action:"pages"` 和章节 `id` 获取页面。翻页时将 `next_offset` 作为原请求的 `offset`。OPDS 子目录使用 `kind:"opds"` 和条目的 `url`，翻页使用 `next_url`。JSON 清单也可直接提供作品的 `chapters` 和章节的 `pages`。
3. 向 `POST /api/v1/sources/preview` 发送带有 `page` 字段的 JSON 对象。将选中的完整页面对象传给 `page`，保留其中的 `url`、`filename` 和图源提供的请求头，例如 `Referer`。
4. 向 `POST /api/v1/jobs/source-translate` 提交 `work_title`、`chapter_title` 和一种章节输入。输入可以是原顺序的 `pages` 数组、`archive_url` 或 `direct_input`。设置 `analyze_only:true` 可只分析和入库。翻译需要已配置的 LLM。接口返回 HTTP 202 与 `job.id`，可通过 `GET /api/v1/jobs/{id}` 跟踪任务。图片列表中有单页不可用时，任务会列出失败页并保留其余已完成页面。

保存过的源可直接用 `{"source_id":7}` 打开。继续浏览、预览和提交任务时都传入同一个 `source_id`，示例中的 7 请替换为创建接口返回的 ID。控制平面保存注册时提供的请求头，只将它们发往与图源基址协议、主机和端口相同的目标。公共 CDN 仍可提供页面图像。导入任务默认沿用该源的 `default_profile`。
