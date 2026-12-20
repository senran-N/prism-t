# 漫画阅读、字体与 JavaScript 图源

用 `start-studio.bat` 打开工作台。直接阅读、管理字体和图源都只需连接 `prismtd`，无需安装 OCR 模型或配置翻译端点。`--demo` 使用合成页面，不连接服务。

## 阅读与翻译

顶栏的「阅读」（`Ctrl+1`）和「翻译」（`Ctrl+2`）可随时切换。阅读页保留搜索结果和目录位置；打开书架中的另一部作品时，翻译页仍保留此前选中的页面和编辑草稿。启动时可用 `--page read` 直接进入书架，或用 `--search "书名"` 直接发起搜索。

书架使用原作缩略图，缺图时显示书名。只有一部作品时，点「开始阅读」或「编辑译文」；多部作品时，点封面阅读，点书名下的铅笔图标进入编辑器。书架会显示上次阅读的页码和进度，也可切换为紧凑列表。

阅读已入库的作品时，点「编辑本页」会在翻译工作台打开当前页。想继续上次的改稿时，点「回工作台」。若两处是同一页，只显示「编辑本页」。

### 多源搜索

1. 点「多源搜索」，在左侧选择范围。初始图源列表为空，只搜索本地书架。通过「图源管理」保存目录或安装自己的插件后，默认同时搜索这些图源。可先选「仅书架」，再逐个勾选允许接收书名的服务。
2. 输入书名并按 Enter。桌面端最多同时查询四个图源，先返回的结果可以立即打开。点来源名称可单独查看；点「浏览全部」进入该源目录并翻页。普通 OPDS、JSON 和直链目录只匹配当前目录页的标题。语言筛选使用章节原文语言。
3. 单个来源失败时点「重试」；「停止」会清除排队请求并忽略在途结果。已发出的网络请求可能持续到返回或超时。修改范围后重新搜索即生效。

### 打开漫画

- **本地图片或归档**：`Ctrl+O`，选择图片、文件夹或 CBZ/ZIP，点「直接阅读」。按文件名自然排序，`2.png` 在 `10.png` 前。选择日漫会默认右起，条漫默认连续滚动。
- **已入库作品**：点击封面或列表中的作品可从上次阅读处继续，或在翻译页按 `R`，可切换原图和已保存的译图。没有成图的页显示原图。未提交的气泡编辑保留在草稿中。
- **在线章节**：在「阅读 → 图源管理」中选择图源和章节，点「开始阅读」。搜索结果中的可读章节也可以直接打开。在当前目录范围内可切换相邻章节，顺序遵循图源返回顺序。要翻译或离线保留，请返回目录单独创建导入任务。

点画面两侧或按左右方向键按阅读方向翻页。`Page Up` / `Page Down` 按页序后退、前进，条漫模式下按屏滚动。点画面中间或按 `H` 收起工具栏，`F11` 切换全屏，`Esc` 返回。点「适宽」填满窗口宽度，`Ctrl+滚轮` 或 `+` / `-` 缩放，拖动画面平移，`0` 复位。拖动底部进度条预览页码，松开后跳页。阅读位置和版式保存在当前电脑的 SDL 用户偏好目录。工作台会在后台保存页码、阅读方向、版式、图层、滚动位置、缩放和适宽设置。无法解析的进度文件将被忽略。演示、无头截图和仅待复核列表不写进度。

「直接阅读」会把选中的文件传给**当前连接的服务**，默认是本机。服务只在内存中暂存压缩数据，按页解码，退出时释放，空闲 30 分钟后回收。远程归档需先下载整个文件。每次最多 256 MiB、10,000 页，单张图片文件最大 40 MiB，像素数最多 64 Mi。普通在线图源按需逐页读取。

## 自定义排版

在「气泡编辑 → 排版与墨色样式」点「导入字体」，可多选单字体 TTF/OTF（每个最多 64 MiB）。字体存入服务数据目录的 `fonts/`，按文件内容去重。用可搜索的下拉框选择字体；字体需要覆盖实际译文及注音。转移作品时在新机器导入同一份字体文件，即可恢复对应名称。请确认字体许可允许你的用途。

横排支持左 / 中 / 右对齐，竖排支持顶 / 中 / 底对齐。字号以 px 指定，字距、行距和列距随字号按 em 缩放。手动字号是排版目标；气泡空间不足时会缩小以保留全文。可直接在译文框换行。选「复制样式」后，可在另一气泡「粘贴样式」，也可应用到本页相同类型的气泡。按 `Ctrl+Enter` 一次提交整页，`Ctrl+Z` 撤销。手动样式不参与整页自动字号协调。

## 写一个图源

打开「阅读 → 图源管理 → 导入 .js 插件」，核对站点列表，点「允许并安装」，再从已保存图源打开。只安装你信任且有权使用的脚本，先检查所有 `@origin`。删除已保存图源也会移除该脚本。

Prism-T 执行 UTF-8 JavaScript，使用独立 QuickJS 实例。每次调用都重新加载脚本，调用间不保留全局变量。现有 Venera 脚本需要将入口和网络调用改写为以下 API。示例中的 `example.org` 需换成你的站点，返回字段按实际数据映射：

```js
// @name 我的书架
// @origin https://example.org
// @origin https://images.example.org
// @profile manga_rtl

const source = {
  home(input, api) { return this.search(input, api); },
  async search({query, offset}, api) {
    const data = await api.json('/books?q=' + encodeURIComponent(query) + '&offset=' + offset);
    return {
      title: '我的书架',
      comics: data.items.map(b => ({id: String(b.id), title: b.name})),
      next_offset: data.more ? offset + data.items.length : 0,
    };
  },
  chapters({id}, api) {
    const list = api.json('/books/' + encodeURIComponent(id));
    return {chapters: list.map(c => ({id: String(c.id), title: c.name}))};
  },
  pages({id}, api) {
    const url = api.resolve('/chapter/' + encodeURIComponent(id));
    const html = api.get(url);
    return {pages: api.select(html, 'main img[src]').map(img => api.resolve(img.attr.src, url)), referer: url};
  },
};
```

- 文件开头连续 `//` 注释声明 `@name`、至少一个 `@origin`，以及可选 `@profile`（`auto`、`comic_ltr`、`manga_rtl`、`webtoon_vertical`）。首个来源是 `api.base`，最多 12 个。来源必须是 HTTPS 协议、主机和可选端口，图片 CDN 也需声明。
- 声明 `const source`。`home`、`pages` 必需，提供作品列表时实现 `chapters`，需要站内搜索时实现 `search`。输入字段为 `action`、`id`、`query`、`language` 和从 0 开始的 `offset`。支持普通函数和 `async` 函数。
- `home`、`search` 可以直接返回 `chapters`。列表每项要有非空字符串 `id` 和 `title`，作品可加 `description` 和 `cover`（须属于声明的 HTTPS 来源），章节可加 `language`。`next_offset` 大于当前偏移时显示下一页。`pages` 返回按阅读顺序排列的非空 URL 数组，`referer` 可省略。每次最多返回 5,000 项。
- `api.get(url)` 返回文本，`api.json(url)` 返回解析后的数据，`api.resolve(url, from = api.base)` 补全相对地址。`api.select(html, selector)` 返回 `{text, attr}` 数组，支持简单 CSS 选择器，如 `#list a[href]`。不执行站点内的 JS。网络函数在插件工作线程同步取值，也能配合 `await` 使用。
- 脚本上限 256 KiB；单次调用最多 8 次 GET、128 次宿主 API 调用、25 秒，单次响应及结果各限 4 MiB。没有浏览器登录态、Node.js、任意请求头或本机文件 API。插件仅可访问声明的来源，跳转和图片请求也受此限制。请勿在脚本内写密钥。