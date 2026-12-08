# 快速开始与源码构建

使用 Windows 发行包时，打开 Studio，在欢迎页选择「准备环境」。自动模式沿用已有运行时。首次安装时，检测到 CUDA 驱动就选择 CUDA，其余机器选择 CPU。在设置页可以切换安装配置。

安装中可以取消或退出。下次选择「准备环境」或「继续安装」时，安装器会检查已缓存的模型和 Python 安装包，使用 HTTP Range 从保留的字节继续下载，并在使用完整文件前核对 SHA-256。如果服务端忽略 Range，当前文件从头下载。Python 解释器引导和源码包的隔离构建依赖仍由 uv 管理。

运行时和包缓存位于数据目录的 `runtime/` 下。安装新配置会保留原配置的环境，新解释器通过导入检查后才会被选用。安装页在解析和安装依赖时显示当前步骤，模型有确定文件长度时显示下载百分比。

以下步骤用于从源码搭建工作台。

## 1. 环境要求

| 组件 | 版本要求 | 说明 |
| --- | --- | --- |
| **Go** | `1.25+` | 支持 `CGO_ENABLED=0` 静态构建 |
| **Python** | `3.11+` | 推荐使用 [`uv`](https://docs.astral.sh/uv/) 管理虚拟环境 |
| **C++20 / CMake / Ninja** | CMake `3.24+` | 构建 `desktop/` 原生桌面客户端（依赖同级仓库 `Etch` 与 `Inlay`，Windows 下需 x64 Native Tools / `vcvars64.bat`） |
| **GPU（可选）** | NVIDIA CUDA | 自动检测 CUDA 加速 LaMa 与 ONNX；无 GPU 时自动回退 CPU |

## 2. 安装 Python 算子依赖与模型权重

```bash
# 同步 Python 算子环境（含开发与测试依赖）
uv --directory engine sync --extra dev

# 下载并校验漫画文字分割、背景修复与源字识别权重（约 301 MB）
uv --directory engine run python -m prism_t_engine.models
```

下载器会将模型保存至 `data/models/` 并记录 `*.provenance.json`（含下载 URL 与 SHA-256 哈希）。若缺少权重，引擎会显式报错而不静默降级。

## 3. 构建控制平面与原生桌面客户端

编译纯 Go 控制平面单二进制：

Linux / macOS：
```bash
CGO_ENABLED=0 go build -ldflags="-s -w" -o prismtd ./cmd/prismtd
```

Windows PowerShell：
```powershell
$env:CGO_ENABLED="0"; go build -ldflags="-s -w" -o prismtd.exe ./cmd/prismtd
```

构建 `desktop/` 原生 GPU 桌面客户端（在 Windows x64 Native Tools / `vcvars64.bat` 环境下执行，要求同级目录存在 `../Inlay` 与 `../Etch`）：
```powershell
cmake -S desktop -B desktop/build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build desktop/build
ctest --test-dir desktop/build --output-on-failure
```

## 4. 启动桌面工作台（Desktop Studio）

Windows 下可直接双击仓库根目录的 `start-studio.bat`，或在 PowerShell 中运行：
```powershell
.\scripts\start-studio.ps1
```

启动脚本会检查 `127.0.0.1:3090/api/v1/health`，按需拉起 `prismtd.exe serve --listen 127.0.0.1:3090`，随后启动 `desktop/build/Prism-T.exe`。也可分别手动启动：

```powershell
# 终端 1：启动控制平面（仅提供 HTTP JSON API 与 SSE，不托管静态网页）
.\prismtd.exe serve --listen 127.0.0.1:3090

# 终端 2：启动原生 GPU 桌面客户端
.\desktop\build\Prism-T.exe --server http://127.0.0.1:3090
```

- `Prism-T.exe` 常用参数包括 `--demo`、`--server <url>`、`--token <tok>`、`--headless <png>`、`--dark`/`--light` 与 `--autostart`。
- `prismtd serve` 会自动拉起并监督 `127.0.0.1:18775` 上的 `prism-t-engine` 子进程。访问 `GET /` 返回 `{"service":"Prism-T Control Plane","api":"/api/v1/health"}`。
- 首次启动若未设置 `PRISM_T_ADMIN_TOKEN`，程序会自动生成随机管理员密钥并保存至 `data/admin.key`。
- 可在 Desktop Studio 的设置面板中配置 OpenAI 兼容 LLM 端点、模型、计算设备（`auto` / `cuda` / `cpu` / `dml`）并测试连通性。

### 从在线源导入漫画

打开工作台左栏的「在线源」。可以粘贴阅读页、图片、CBZ、OPDS 目录或 IIIF 图像清单，也可以按书名搜索 MangaDex。MangaDex 的语言筛选对应章节原文，译入语言沿用工作台设置。

1. 选择作品和章节。目录可返回上一级或翻页。只有外部发行商链接、没有可下载页的章节会显示原因。
2. 核对作品名、章节名和页序。有图片列表时，可点「预览首页」查看实际图片。CBZ 在导入时读取页数。
3. 选择「导入并分析」将原图和分析结果写入书架。此操作需要本地算子，无需 LLM。要生成译文，配置好翻译后端后选择「导入并翻译」。下载失败时，可在任务中查看失败页，其他已完成页面保留在书架。

内置的 [xkcd 官方目录](https://xkcd.com/archive/) 按发表时间列出各话，可翻页后选一话导入。也可直接打开 [xkcd《Correlation》](https://xkcd.com/552/) 体验单页导入，或用 [水野年方《新聞小説插絵》卷十二](https://dl.ndl.go.jp/pid/851716) 查看多页插画卷。添加私有书库时，可保存目录地址、阅读格式和访问凭据。

### 定位待复核节点和失败页

气泡编辑器会在本次工作台会话中保留草稿。可以先改几个气泡，切页核对原文，再返回继续编辑。节点旁的 `*` 和书架页上的草稿数量表示还有修改待提交。点击「提交本页修改」或按 `Ctrl+Enter`，会一次保存并重渲当前页的草稿。提交期间可以继续输入，新输入的内容留给下一次提交。退出 Studio 前请提交需要保留的修改。

两个工作台编辑同一页时，后提交的窗口如提示「本页已有其他修改」，会重新载入已保存的页面和画布，并保留本地气泡草稿。核对后再按 `Ctrl+Enter`。如果两边改了同一个气泡的同一字段，再次提交会采用当前输入的值。

在工作台右栏打开「页面质量」，可查看本页记录的受保护像素数、最大通道差值和逐像素一致率。缺少有效测量的旧页会显示「未验证」。在「文字复核」中点击「编辑节点」会打开对应气泡的编辑器，可对照原画检查识别、排版或修补结果。

按 `Ctrl+J` 打开「任务记录」，选择具体任务。「失败」列出失败页的文件名、错误码和原因，「日志」保留该任务的处理消息。已经写入书架的页面可以从「页面」直接打开。

### 从工作台导出

在 Studio 中，「批量导出」会将所选作品已完成的 PNG 按书架顺序写到目标文件夹。「只看待复核」只影响左栏列表。尚未完成的页和下载或写入失败的页分别计数，其他已落盘的页可以继续使用。「CBZ」将已完成页打包，并在结果中显示跳过的页数。

导入本地图像、参考图和 CBZ 时，桌面端分块读取文件。Windows 桌面端单次上传的文件、表单字段及边界合计须小于 4 GiB。仅需 OCR 和去字修复时可选择「导入并分析」。

## 5. 首次命令行测试

### 5.1 纯去字修复与 PSD 导出（无需 LLM）

```bash
./prismtd translate --in ./page_01.png --out ./page_01_clean.psd --analyze-only
```

### 5.2 配置 LLM 执行端到端翻译

```bash
export PRISM_T_LLM_BASE_URL="https://api.example.com/v1"
export PRISM_T_LLM_API_KEY="sk-..."
export PRISM_T_LLM_MODEL="your-vision-model"
export PRISM_T_LLM_VISION="true"

./prismtd translate --in ./raw_pages --out ./out_zh --work "Sample" --stream --resume --continue-on-error
```

## 6. 独立验收脚本

项目在 `scripts/` 下提供独立验收工具（不依赖运行态内部状态）：

```bash
# 导出原图、去字底图、译制合成图、差异图与掩膜外最大像素误差
uv --directory engine run python ../scripts/inspect_result.py --db ../data/prism_t.db --out ./inspect_report

# 独立解码导出的 .psd 图层并校验合成误差与图层顺序
uv run --with psd-tools --with numpy --with pillow python scripts/inspect_psd.py ./page_01.psd
```
