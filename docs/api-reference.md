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
| `GET /api/v1/health` | 控制平面、算子平面（含硬件设备与模型就绪状态）及 LLM 配置探针 |
| `GET /api/v1/stats` | 已收录作品数、总页数、待复核页数、角色簇数与术语表规模 |
| `GET /api/v1/setup/status` | 返回运行时配置、模型校验结果、安装阶段和可恢复的模型字节数。仅在 `progress_known=true` 时将 `progress` 显示为百分比。 |
| `GET /api/v1/works` | 作品书架列表（含页数、章节数、封面 `cover_page_id` 与待复核计数） |
| `GET /api/v1/pages?work_id={id}&needs_review=1` | 查询作品下所有页面摘要或按待复核状态筛选 |
| `GET /api/v1/pages/{id}/dom` | 获取单页完整 `Comic DOM` JSON（含节点框、译文、样式与诊断指标） |
| `GET /api/v1/pages/{id}/raw` | 下载单页无损原始 PNG |
| `GET /api/v1/pages/{id}/composite` | 查看单页预览。处理中的页面可能返回去字底图或原图。 |
| `GET /api/v1/pages/{id}/composite?download=1` | 下载已完成的 PNG。页面尚未完成时返回 HTTP 409 和错误码 `page_incomplete`。 |
| `GET /api/v1/pages/{id}/export/psd` | 实时编码下载单页原生多图层 `.psd`（`00_Original_Raw` / `01_Restored_Clean_Z0` / `Z1` / `99_Foreground_Occluders_Z2`） |
| `GET /api/v1/works/{id}/export/cbz` | 按阅读顺序打包。默认遇到未完成页返回 409，加 `?skip_incomplete=1` 则导出已完成页。成功响应头 `X-Prism-Exported-Pages`、`X-Prism-Skipped-Pages` 和 `X-Prism-Archive-Entries` 分别给出已导出的书架页数、未完成页数和包内图片数。条漫画布回切后可能产生多张图片。 |
| `GET /api/v1/works/{id}/personas` | 获取作品角色人设簇、双向称谓关系图与术语表 |
| `GET /api/v1/jobs` | 列出当前与近期异步翻译任务快照 |
| `GET /api/v1/jobs/{id}` | 查询指定异步任务的实时进度（下载数、完成页数、阶段与错误信息） |
| `GET /api/v1/events` | Server-Sent Events（`text/event-stream`）实时推送异步任务快照（`event: jobs`，20 秒心跳） |
| `GET /api/v1/sources` | 列出已注册的远程漫画图源 |
| `GET /api/v1/sources/cover?url={url}` | 获取公开封面图片，可用的图像格式由解码器检查。 |

---

## 3. 受保护的写入与工作台接口（需管理员令牌）

| 方法与路径 | 说明 |
| --- | --- |
| `GET /api/v1/admin/auth` | 校验管理员令牌是否有效 |
| `GET /api/v1/settings` | 读取当前运行时配置（计算设备、LLM 端点/模型/推理档位/复核开关，API Key 脱敏返回） |
| `PATCH /api/v1/settings` 或 `POST /api/v1/settings` | 只更新提交的设置。允许显式传入 `false` 或空代理地址。未知字段、越界数值和无效地址返回 HTTP 400。 |
| `POST /api/v1/setup/install` | 启动或继续安装，返回 202。可传 `profile`（auto/cpu/cuda）、`mirror`（official/cn）、`install_runtime`、`download_models`。已有安装任务时返回 409。 |
| `POST /api/v1/setup/cancel` | 停止当前任务，保留已下载的字节和已校验的安装包。 |
| `POST /api/v1/settings/test-llm` | 实时探测当前 LLM 端点连通性与延迟 |
| `POST /api/v1/translate` | `multipart/form-data` 同步上传单图、多图或 `.cbz`（可选 `ref_files`）执行解构/翻译 |
| `POST /api/v1/jobs/translate` | `multipart/form-data` 异步提交批量上传或本地目录图片翻译任务，立即返回 `202 Accepted` 与 `job` ID |
| `POST /api/v1/jobs/source-translate` | 从远程图源、图片直链、归档或公开 WEBTOON 阅读页启动流式译制 |
| `POST /api/v1/jobs/{id}/cancel` | 取消运行中的异步翻译任务 |
| `POST /api/v1/pages/{id}/translate` | 对指定页面重新执行翻译与嵌字 |
| `POST /api/v1/pages/{id}/translate-box` | 对用户在画布上手动框选的单个区域执行定向识别、去字、翻译与嵌字 |
| `POST /api/v1/pages/{id}/rerender` | 提交编辑后的 `Comic DOM` 节点文本/排版/框位置，跳过 OCR 与底图修复即时重排合成 |
| `POST /api/v1/pages/{id}/review` | 将已完成翻译和渲染的页面标记为已审。待翻译页返回 HTTP 409，并保留当前进度。 |
| `DELETE /api/v1/pages/{id}` | 删除单页记录 |
| `PATCH /api/v1/works/{id}` | 重命名作品 |
| `DELETE /api/v1/works/{id}` | 级联删除整部作品及其所有页面、角色与术语记录 |
| `POST /api/v1/works/{id}/glossary` | 新增或更新作品级专有名词及振假名覆盖规则 |
| `POST /api/v1/works/{id}/characters` | 更新角色簇名称、第一人称与口癖风格 |
| `POST /api/v1/works/{id}/relations` | 更新角色间双向称谓与语域规则 |
| `POST /api/v1/sources` | 注册远程漫画图源 |
| `DELETE /api/v1/sources/{id}` | 删除已注册图源 |
| `POST /api/v1/sources/probe` | 打开图源、搜索作品或读取章节目录，返回可继续浏览的条目或可导入的页面。 |
| `POST /api/v1/sources/preview` | 传入 `page` 和可选的 `source_id`，取得该页的 PNG 缩略图。预览只需运行控制平面。 |

### 保存页面与处理冲突

`GET /api/v1/pages/{id}/dom` 在 `dom` 和 `summary` 旁返回字符串 `revision`。编辑页面时保留这个值，向 `POST /api/v1/pages/{id}/rerender` 提交完整的 `dom` 和对应的 `base_revision`。缺少版本返回 HTTP 428。成功后用响应中的新版本继续编辑。

如果其他操作已经改过同一页，服务端返回 HTTP 409 和错误码 `page_conflict`。重新读取页面，在最新内容上应用需要保留的字段后再提交。复核和整页重译也接受 `base_revision`，可用它确保操作针对用户看到的版本。

### 从图源导入章节

1. 向 `POST /api/v1/sources/probe` 发送 `{"kind":"direct","url":"https://xkcd.com/353/"}` 打开链接。搜索 MangaDex 时可传 `{"kind":"mangadex_search","query":"漫画名","language":"en"}`。省略语言会保留所有语言的结果。
2. 根据结果选择条目。MangaDex 作品使用 `kind:"mangadex_chapters"` 和 `manga_id` 打开目录。OPDS 子目录使用 `kind:"opds"` 和该条目的 `url`。MangaDex 和 xkcd 官方目录翻页时，将响应里的 `next_offset` 作为原请求的 `offset`。OPDS 翻页使用 `next_url`。JSON 清单也可直接提供作品的 `chapters` 和章节的 `pages`。
3. 向 `POST /api/v1/sources/preview` 发送带有 `page` 字段的 JSON 对象。将选中的完整页面对象传给 `page`，保留其中的 `url`、`filename` 和图源提供的请求头，例如 `Referer`。
4. 向 `POST /api/v1/jobs/source-translate` 提交 `work_title`、`chapter_title` 和一种章节输入。输入可以是原顺序的 `pages` 数组、`archive_url` 或 `mangadex_chapter_id`。设置 `analyze_only:true` 可只分析和入库。翻译需要已配置的 LLM。接口返回 HTTP 202 与 `job.id`，可通过 `GET /api/v1/jobs/{id}` 跟踪任务。图片列表中有单页不可用时，任务会列出失败页并保留其余已完成页面。

保存过的源可直接用 `{"source_id":7}` 打开。继续浏览、预览和提交任务时都传入同一个 `source_id`，示例中的 7 请替换为创建接口返回的 ID。控制平面保存注册时提供的请求头，只将它们发往与图源基址协议、主机和端口相同的目标。公共 CDN 仍可提供页面图像。导入任务默认沿用该源的 `default_profile`。
