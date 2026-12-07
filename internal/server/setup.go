package server

import (
	"context"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"math"
	"net/http"
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
	"strconv"
	"strings"
	"sync"
	"time"
	"unicode/utf8"

	"prism-t/internal/config"
	"prism-t/internal/engine"
	"prism-t/internal/version"
)

const (
	setupCanceledMessage   = "已取消环境初始化，可切换网络节点/镜像或改选 CPU 模式后重试"
	setupSlowNetworkSuffix = "（当前网络较慢，可切换节点或勾选国内镜像重试）"

	defaultPyTorchCUDAIndex = "https://download.pytorch.org/whl/cu128"
	defaultPyTorchCPUIndex  = "https://download.pytorch.org/whl/cpu"

	cnPyPIIndex        = "https://pypi.tuna.tsinghua.edu.cn/simple"
	cnPyTorchCUDAIndex = "https://mirrors.nju.edu.cn/pytorch/whl/cu128"
	cnPyTorchCPUIndex  = "https://mirrors.nju.edu.cn/pytorch/whl/cpu"

	officialHFPrefix = "https://huggingface.co/"
	cnHFMirrorPrefix = "https://hf-mirror.com/"
)

// ModelAssetSpec mirrors engine/prism_t_engine/models.py ASSETS and ASSET_DIGESTS.
type ModelAssetSpec struct {
	Name     string
	Label    string
	Filename string
	URL      string
	SHA256   string
}

// DefaultModelAssets returns the exact pinned model manifest required by prism-t-engine.
func DefaultModelAssets() []ModelAssetSpec {
	return []ModelAssetSpec{
		{
			Name:     "comic_text",
			Label:    "Comic Text Detector (ONNX)",
			Filename: "comictextdetector.onnx",
			URL:      "https://github.com/zyddnys/manga-image-translator/releases/download/beta-0.2.1/comictextdetector.pt.onnx",
			SHA256:   "",
		},
		{
			Name:     "lama",
			Label:    "Anime/Manga Big-LaMa Inpainter",
			Filename: "anime-manga-big-lama.pt",
			URL:      "https://github.com/Sanster/models/releases/download/AnimeMangaInpainting/anime-manga-big-lama.pt",
			SHA256:   "479d3afdcb7ed2fd944ed4ebcc39ca45b33491f0f2e43eb1000bd623cfb41823",
		},
		{
			Name:     "source_ocr",
			Label:    "Manga OCR NAR Small (ONNX)",
			Filename: "manga_ocr_nar_small/onnx/mangaocr_nar_small_fp32.onnx",
			URL:      "https://huggingface.co/muscgab/manga-ocr-nar-small/resolve/81ff4f3313263d1da349946a9dd20d14e0fb0e66/onnx/mangaocr_nar_small_fp32.onnx",
			SHA256:   "5ee628dfd40c59c522022d87c31f8f903104198877b9ba4cf795603dc540dcf5",
		},
		{
			Name:     "source_vocabulary",
			Label:    "Manga OCR Vocabulary",
			Filename: "manga_ocr_nar_small/nar_vocabulary_6817.json",
			URL:      "https://huggingface.co/muscgab/manga-ocr-nar-small/resolve/81ff4f3313263d1da349946a9dd20d14e0fb0e66/nar_vocabulary_6817.json",
			SHA256:   "9f1059427b54216c869dbf1244157f86bef74b1a0061c46a6001402c6f0c1dbf",
		},
		{
			Name:     "source_license",
			Label:    "Manga OCR Model License",
			Filename: "manga_ocr_nar_small/LICENSE_MODEL",
			URL:      "https://huggingface.co/muscgab/manga-ocr-nar-small/resolve/81ff4f3313263d1da349946a9dd20d14e0fb0e66/LICENSE_MODEL",
			SHA256:   "e66c269d4819aaab34b49ef5220c4ddab6756f21bb5180761a4eb8561f2b7bbd",
		},
		{
			Name:     "source_notice",
			Label:    "Manga OCR Notice",
			Filename: "manga_ocr_nar_small/NOTICE.md",
			URL:      "https://huggingface.co/muscgab/manga-ocr-nar-small/resolve/81ff4f3313263d1da349946a9dd20d14e0fb0e66/NOTICE.md",
			SHA256:   "2ac6cbd920832dd5c7038866a3e36c4bb9174d074c2a492ba0e5165948cd173f",
		},
	}
}

type SetupModelStatus struct {
	ID              string `json:"id"`
	Name            string `json:"name"`
	Label           string `json:"label"`
	Filename        string `json:"filename"`
	Available       bool   `json:"available"`
	Ready           bool   `json:"ready"`
	Required        bool   `json:"required"`
	Bytes           int64  `json:"bytes"`
	SizeBytes       int64  `json:"size_bytes"`
	DownloadedBytes int64  `json:"downloaded_bytes"`
	Path            string `json:"path"`
}

type SetupStatus struct {
	AppVersion         string             `json:"app_version"`
	DataDir            string             `json:"data_dir"`
	ModelsDir          string             `json:"models_dir"`
	RuntimeReady       bool               `json:"runtime_ready"`
	ModelsReady        bool               `json:"models_ready"`
	RuntimeProfile     string             `json:"runtime_profile"`
	ActiveProfile      string             `json:"active_profile"`
	RecommendedProfile string             `json:"recommended_profile"`
	RuntimePython      string             `json:"runtime_python"`
	PythonPath         string             `json:"python_path"`
	UVAvailable        bool               `json:"uv_available"`
	CUDADetected       bool               `json:"cuda_detected"`
	CUDAAvailable      bool               `json:"cuda_available"`
	Models             []SetupModelStatus `json:"models"`
	MissingModels      []string           `json:"missing_models"`
	Ready              bool               `json:"ready"`
	Installing         bool               `json:"installing"`
	Stage              string             `json:"stage"`
	Message            string             `json:"message"`
	Progress           float64            `json:"progress"`
	Error              string             `json:"error"`
}

type SetupInstallRequest struct {
	Profile        string `json:"profile"`
	Mirror         string `json:"mirror"`
	InstallRuntime *bool  `json:"install_runtime"`
	DownloadModels *bool  `json:"download_models"`
}

type setupManager struct {
	mu          sync.Mutex
	assets      []ModelAssetSpec
	installing  bool
	runSeq      uint64
	cancelFn    context.CancelFunc
	stage       string
	message     string
	progress    float64
	errMsg      string
	updateAPI   string
	detectCUDFn func() bool
}

func newSetupManager() *setupManager {
	return &setupManager{
		assets:      DefaultModelAssets(),
		updateAPI:   version.LatestReleaseAPI,
		detectCUDFn: detectCUDA,
	}
}

func (m *setupManager) modelTargetPath(modelsDir string, spec ModelAssetSpec) string {
	envKey := "PRISM_T_" + strings.ToUpper(spec.Name) + "_MODEL"
	if override := strings.TrimSpace(os.Getenv(envKey)); override != "" {
		return override
	}
	return filepath.Join(modelsDir, filepath.FromSlash(spec.Filename))
}

func (m *setupManager) inspectModels(modelsDir string) ([]SetupModelStatus, []string) {
	m.mu.Lock()
	assets := make([]ModelAssetSpec, len(m.assets))
	copy(assets, m.assets)
	m.mu.Unlock()

	statuses := make([]SetupModelStatus, 0, len(assets))
	missing := make([]string, 0)
	for _, spec := range assets {
		p := m.modelTargetPath(modelsDir, spec)
		info, err := os.Stat(p)
		avail := err == nil && !info.IsDir() && info.Size() > 0
		var size int64
		if avail {
			size = info.Size()
		} else {
			missing = append(missing, spec.Name)
		}
		statuses = append(statuses, SetupModelStatus{
			ID:              spec.Name,
			Name:            spec.Name,
			Label:           spec.Label,
			Filename:        spec.Filename,
			Available:       avail,
			Ready:           avail,
			Required:        true,
			Bytes:           size,
			SizeBytes:       size,
			DownloadedBytes: size,
			Path:            p,
		})
	}
	return statuses, missing
}

func (m *setupManager) Status(cfg config.Config) SetupStatus {
	modelsDir := config.ResolveModelsDir(cfg)
	pyPath, pyProfile, runtimeReady := engine.ResolveEnginePython(cfg.DataDir, cfg.EngineDir)
	_, uvAvail := engine.LocateUV("")
	cuda := false
	if m.detectCUDFn != nil {
		cuda = m.detectCUDFn()
	}
	models, missing := m.inspectModels(modelsDir)
	ready := runtimeReady && len(missing) == 0

	m.mu.Lock()
	installing := m.installing
	stage := m.stage
	message := m.message
	progress := m.progress
	errMsg := m.errMsg
	m.mu.Unlock()

	if !installing {
		if errMsg != "" {
			if stage == "" {
				stage = "failed"
			}
		} else if ready {
			stage = "ready"
			if message == "" {
				message = "本地运行环境与模型已就绪"
			}
			progress = 1.0
		} else if stage == "canceled" {
			if message == "" {
				message = setupCanceledMessage
			}
		} else {
			stage = "needs_setup"
			if message == "" {
				message = "需要初始化本地 Python 运行环境或下载模型权重"
			}
		}
	}

	recommendedProfile := "cpu"
	if cuda {
		recommendedProfile = "cuda"
	}
	return SetupStatus{
		AppVersion:         version.Version,
		DataDir:            cfg.DataDir,
		ModelsDir:          modelsDir,
		RuntimeReady:       runtimeReady,
		ModelsReady:        len(missing) == 0,
		RuntimeProfile:     pyProfile,
		ActiveProfile:      pyProfile,
		RecommendedProfile: recommendedProfile,
		RuntimePython:      pyPath,
		PythonPath:         pyPath,
		UVAvailable:        uvAvail,
		CUDADetected:       cuda,
		CUDAAvailable:      cuda,
		Models:             models,
		MissingModels:      missing,
		Ready:              ready,
		Installing:         installing,
		Stage:              stage,
		Message:            message,
		Progress:           progress,
		Error:              errMsg,
	}
}

func (m *setupManager) setRunState(seq uint64, stage, message string, progress float64, errMsg string) {
	m.mu.Lock()
	defer m.mu.Unlock()
	if m.runSeq != seq {
		return
	}
	m.stage = stage
	m.message = message
	if progress >= 0 {
		if progress > 1 {
			progress = 1
		}
		m.progress = progress
	}
	m.errMsg = errMsg
}

func normalizeSetupMirror(raw string) (string, error) {
	mirror := strings.ToLower(strings.TrimSpace(raw))
	if mirror == "" {
		mirror = "official"
	}
	switch mirror {
	case "official", "cn":
		return mirror, nil
	default:
		return "", fmt.Errorf("invalid mirror %q (valid: official, cn)", raw)
	}
}

func resolvePyPIIndexArgs(mirror string) []string {
	if mirror == "cn" {
		return []string{"--default-index", cnPyPIIndex}
	}
	return nil
}

func resolvePyTorchIndexURL(profile, mirror string) string {
	if override := strings.TrimSpace(os.Getenv("PRISM_T_PYTORCH_INDEX_URL")); override != "" {
		return override
	}
	if mirror == "cn" {
		if profile == "cuda" {
			return cnPyTorchCUDAIndex
		}
		return cnPyTorchCPUIndex
	}
	if profile == "cuda" {
		return defaultPyTorchCUDAIndex
	}
	return defaultPyTorchCPUIndex
}

func resolveModelAssetURLs(rawURL, mirror string) []string {
	if mirror == "cn" && strings.HasPrefix(rawURL, officialHFPrefix) {
		rewritten := cnHFMirrorPrefix + strings.TrimPrefix(rawURL, officialHFPrefix)
		return []string{rewritten, rawURL}
	}
	return []string{rawURL}
}

func (m *setupManager) CancelInstall(cfg config.Config) SetupStatus {
	m.mu.Lock()
	cancel := m.cancelFn
	if m.installing || cancel != nil {
		m.runSeq++
		m.cancelFn = nil
		m.installing = false
		m.stage = "canceled"
		m.message = setupCanceledMessage
		m.errMsg = ""
	}
	m.mu.Unlock()

	if cancel != nil {
		cancel()
	}
	return m.Status(cfg)
}

func (m *setupManager) StartInstall(req SetupInstallRequest, cfg config.Config, sup *engine.Supervisor) (SetupStatus, error) {
	profile := strings.ToLower(strings.TrimSpace(req.Profile))
	if profile == "" {
		profile = "auto"
	}
	switch profile {
	case "auto", "cpu", "cuda":
	default:
		return SetupStatus{}, fmt.Errorf("invalid profile %q (valid: auto, cpu, cuda)", req.Profile)
	}
	mirror, err := normalizeSetupMirror(req.Mirror)
	if err != nil {
		return SetupStatus{}, err
	}
	installRuntime := true
	if req.InstallRuntime != nil {
		installRuntime = *req.InstallRuntime
	}
	downloadModels := true
	if req.DownloadModels != nil {
		downloadModels = *req.DownloadModels
	}

	m.mu.Lock()
	if m.installing {
		m.mu.Unlock()
		return m.Status(cfg), nil
	}
	ctx, cancel := context.WithCancel(context.Background())
	m.runSeq++
	seq := m.runSeq
	m.installing = true
	m.cancelFn = cancel
	m.stage = "starting"
	m.message = "正在准备初始化本地环境..."
	m.progress = 0.01
	m.errMsg = ""
	assets := make([]ModelAssetSpec, len(m.assets))
	copy(assets, m.assets)
	m.mu.Unlock()

	go m.runInstall(ctx, seq, profile, mirror, installRuntime, downloadModels, assets, cfg, sup)
	return m.Status(cfg), nil
}

func (m *setupManager) runInstall(
	ctx context.Context,
	seq uint64,
	profile string,
	mirror string,
	installRuntime bool,
	downloadModels bool,
	assets []ModelAssetSpec,
	cfg config.Config,
	sup *engine.Supervisor,
) {
	defer func() {
		m.mu.Lock()
		if m.runSeq == seq {
			m.installing = false
			m.cancelFn = nil
		}
		m.mu.Unlock()
	}()

	if ctx.Err() != nil {
		return
	}

	modelsDir := config.ResolveModelsDir(cfg)
	_, _, runtimeReady := engine.ResolveEnginePython(cfg.DataDir, cfg.EngineDir)

	modelBaseProgress := 0.05
	if installRuntime && !runtimeReady {
		effProfile := profile
		if effProfile == "auto" {
			if m.detectCUDFn != nil && m.detectCUDFn() {
				effProfile = "cuda"
			} else {
				effProfile = "cpu"
			}
		}
		if err := m.installPythonRuntime(ctx, seq, cfg, effProfile, mirror); err != nil {
			if ctx.Err() != nil {
				return
			}
			m.setRunState(seq, "failed", "Python 运行环境安装失败", -1, err.Error())
			return
		}
		modelBaseProgress = 0.45
	}

	if ctx.Err() != nil {
		return
	}

	if downloadModels {
		if err := os.MkdirAll(modelsDir, 0o755); err != nil {
			if ctx.Err() != nil {
				return
			}
			m.setRunState(seq, "failed", "创建模型目录失败", -1, err.Error())
			return
		}
		var pending []ModelAssetSpec
		for _, spec := range assets {
			p := m.modelTargetPath(modelsDir, spec)
			if info, err := os.Stat(p); err != nil || info.IsDir() || info.Size() == 0 {
				pending = append(pending, spec)
			}
		}

		if len(pending) > 0 {
			dlClient := &http.Client{
				Transport: config.NewHTTPTransport(cfg.ProxyURL),
				Timeout:   30 * time.Minute,
			}
			span := 0.90 - modelBaseProgress
			perItem := span / float64(len(pending))
			for idx, spec := range pending {
				if ctx.Err() != nil {
					return
				}
				itemStart := modelBaseProgress + float64(idx)*perItem
				m.setRunState(seq, "downloading_models", fmt.Sprintf("正在下载 %s (%d/%d)...", spec.Label, idx+1, len(pending)), itemStart, "")
				target := m.modelTargetPath(modelsDir, spec)
				err := downloadAssetWithMirrors(ctx, dlClient, spec, mirror, target, func(written, total int64, elapsed time.Duration) {
					if ctx.Err() != nil {
						return
					}
					frac := 0.0
					if total > 0 {
						frac = float64(written) / float64(total)
						if frac > 1 {
							frac = 1
						}
					}
					msg := formatModelDownloadMessage(spec.Label, idx+1, len(pending), written, total, elapsed)
					m.setRunState(seq, "downloading_models", msg, itemStart+frac*perItem, "")
				})
				if err != nil {
					if ctx.Err() != nil {
						return
					}
					m.setRunState(seq, "failed", fmt.Sprintf("下载模型 %s 失败", spec.Name), -1, err.Error())
					return
				}
			}
		}
	}

	if ctx.Err() != nil {
		return
	}

	if sup != nil {
		m.setRunState(seq, "starting_engine", "正在启动本地 prism-t-engine...", 0.94, "")
		startCtx, cancel := context.WithTimeout(ctx, 90*time.Second)
		err := sup.StartOrRestart(startCtx, cfg)
		cancel()
		if err != nil && !errors.Is(err, engine.ErrExternalEngineNotManaged) {
			if ctx.Err() != nil {
				return
			}
			m.setRunState(seq, "failed", "启动本地计算引擎失败", -1, err.Error())
			return
		}
	}

	if ctx.Err() != nil {
		return
	}
	m.setRunState(seq, "ready", "本地运行环境与模型已就绪", 1.0, "")
}

type uvInstallStep struct {
	label         string
	startProg     float64
	endProg       float64
	expectedBytes uint64
	args          []string
}

func (m *setupManager) runUVStep(ctx context.Context, seq uint64, uvBin, workDir, proxyURL string, step uvInstallStep) error {
	if ctx.Err() != nil {
		return ctx.Err()
	}
	m.setRunState(seq, "installing_runtime", step.label+"...", step.startProg, "")
	slowTicks := 0
	err := runUVCommandWithProgress(ctx, uvBin, workDir, proxyURL, step.args, func(writtenBytes uint64, rateBps float64, elapsed time.Duration, lastLine string) {
		if ctx.Err() != nil {
			return
		}
		if rateBps < 20*1024 {
			slowTicks++
		} else {
			slowTicks = 0
		}
		slow := elapsed > 25*time.Second && rateBps < 20*1024 && slowTicks >= 15
		prog := computeUVStepProgress(step.startProg, step.endProg, writtenBytes, step.expectedBytes, elapsed)
		msg := formatUVProgressMessage(step.label, writtenBytes, rateBps, elapsed, lastLine, slow)
		m.setRunState(seq, "installing_runtime", msg, prog, "")
	})
	if err != nil {
		return err
	}
	if ctx.Err() == nil {
		m.setRunState(seq, "installing_runtime", step.label+" 完成", step.endProg, "")
	}
	return nil
}

func (m *setupManager) installPythonRuntime(ctx context.Context, seq uint64, cfg config.Config, profile, mirror string) error {
	uvBin, ok := engine.LocateUV("")
	if !ok {
		return errors.New("uv executable not found (expected bundled runtime/uv.exe or uv in PATH)")
	}
	absDataDir, err := filepath.Abs(cfg.DataDir)
	if err != nil {
		return err
	}
	absEngineDir, err := filepath.Abs(cfg.EngineDir)
	if err != nil {
		return err
	}
	runtimeDir := filepath.Join(absDataDir, "runtime")
	venvDir := filepath.Join(runtimeDir, "venv")
	if err := os.MkdirAll(runtimeDir, 0o755); err != nil {
		return fmt.Errorf("create runtime dir: %w", err)
	}

	// Mark runtime as in-progress so any crash mid-install is detected on next startup/retry.
	installingMarker := filepath.Join(runtimeDir, ".installing")
	if err := os.WriteFile(installingMarker, []byte(profile+"\n"), 0o644); err != nil {
		return fmt.Errorf("write runtime marker: %w", err)
	}

	venvPy := filepath.Join(venvDir, "bin", "python")
	if runtime.GOOS == "windows" {
		venvPy = filepath.Join(venvDir, "Scripts", "python.exe")
	}

	if err := m.runUVStep(ctx, seq, uvBin, absDataDir, cfg.ProxyURL, uvInstallStep{
		label:         "正在创建 Python 运行环境",
		startProg:     0.06,
		endProg:       0.10,
		expectedBytes: 60 * 1024 * 1024,
		args:          []string{"venv", "--python", ">=3.12,<3.14", "--clear", venvDir},
	}); err != nil {
		return fmt.Errorf("uv venv failed: %w", err)
	}

	baseDeps := []string{
		"fastapi>=0.115.0",
		"uvicorn>=0.32.0",
		"numpy>=2.0.0",
		"scipy>=1.14.0",
		"opencv-python-headless>=4.10.0",
		"pillow>=11.0.0",
		"fonttools>=4.55.0",
		"pydantic>=2.9.0",
		"rapidocr-onnxruntime>=1.4.0",
	}
	pypiIndexArgs := resolvePyPIIndexArgs(mirror)
	pytorchIndexURL := resolvePyTorchIndexURL(profile, mirror)

	if profile == "cuda" {
		overrideFile := filepath.Join(runtimeDir, "uv-cuda-overrides.txt")
		if err := os.WriteFile(overrideFile, []byte("onnxruntime; sys_platform == 'never'\n"), 0o644); err != nil {
			return fmt.Errorf("write cuda overrides: %w", err)
		}
		args := []string{"pip", "install", "--python", venvPy, "--overrides", overrideFile}
		args = append(args, pypiIndexArgs...)
		args = append(args, baseDeps...)
		args = append(args, "onnxruntime-gpu>=1.20.0,<1.27.0")
		if err := m.runUVStep(ctx, seq, uvBin, absDataDir, cfg.ProxyURL, uvInstallStep{
			label:         "正在安装 CUDA 推理依赖 (onnxruntime-gpu)",
			startProg:     0.10,
			endProg:       0.22,
			expectedBytes: 450 * 1024 * 1024,
			args:          args,
		}); err != nil {
			return fmt.Errorf("install CUDA base dependencies: %w", err)
		}

		if err := m.runUVStep(ctx, seq, uvBin, absDataDir, cfg.ProxyURL, uvInstallStep{
			label:         "正在安装 PyTorch CUDA (cu128)",
			startProg:     0.22,
			endProg:       0.41,
			expectedBytes: 2850 * 1024 * 1024,
			args: []string{
				"pip", "install", "--python", venvPy,
				"--index-url", pytorchIndexURL,
				"torch>=2.9.0",
			},
		}); err != nil {
			return fmt.Errorf("install PyTorch cu128: %w", err)
		}
	} else {
		args := []string{"pip", "install", "--python", venvPy}
		args = append(args, pypiIndexArgs...)
		args = append(args, baseDeps...)
		args = append(args, "onnxruntime>=1.20.0,<1.27.0")
		if err := m.runUVStep(ctx, seq, uvBin, absDataDir, cfg.ProxyURL, uvInstallStep{
			label:         "正在安装 CPU 推理依赖 (onnxruntime)",
			startProg:     0.10,
			endProg:       0.22,
			expectedBytes: 180 * 1024 * 1024,
			args:          args,
		}); err != nil {
			return fmt.Errorf("install CPU base dependencies: %w", err)
		}

		if err := m.runUVStep(ctx, seq, uvBin, absDataDir, cfg.ProxyURL, uvInstallStep{
			label:         "正在安装 PyTorch CPU",
			startProg:     0.22,
			endProg:       0.41,
			expectedBytes: 260 * 1024 * 1024,
			args: []string{
				"pip", "install", "--python", venvPy,
				"--index-url", pytorchIndexURL,
				"torch>=2.9.0",
			},
		}); err != nil {
			return fmt.Errorf("install PyTorch CPU: %w", err)
		}
	}

	engineArgs := []string{"pip", "install", "--python", venvPy, "--no-deps"}
	engineArgs = append(engineArgs, pypiIndexArgs...)
	engineArgs = append(engineArgs, absEngineDir)
	if err := m.runUVStep(ctx, seq, uvBin, absDataDir, cfg.ProxyURL, uvInstallStep{
		label:         "正在安装 prism-t-engine 算子包",
		startProg:     0.41,
		endProg:       0.45,
		expectedBytes: 25 * 1024 * 1024,
		args:          engineArgs,
	}); err != nil {
		return fmt.Errorf("install prism-t-engine package: %w", err)
	}

	if ctx.Err() != nil {
		return ctx.Err()
	}

	profilePath := filepath.Join(runtimeDir, "profile.txt")
	tmpProfile := profilePath + ".tmp"
	if err := os.WriteFile(tmpProfile, []byte(profile+"\n"), 0o644); err != nil {
		return fmt.Errorf("write profile.txt: %w", err)
	}
	if err := os.Rename(tmpProfile, profilePath); err != nil {
		_ = os.Remove(tmpProfile)
		return fmt.Errorf("commit profile.txt: %w", err)
	}
	_ = os.Remove(installingMarker)
	return nil
}

type uvProgressCallback func(writtenBytes uint64, rateBps float64, elapsed time.Duration, lastLine string)

type uvOutputTracker struct {
	mu       sync.Mutex
	maxTail  int
	tail     []byte
	lineBuf  []byte
	lastLine string
}

func newUVOutputTracker(maxTail int) *uvOutputTracker {
	if maxTail <= 0 {
		maxTail = 1200
	}
	return &uvOutputTracker{maxTail: maxTail}
}

func (t *uvOutputTracker) Write(p []byte) (int, error) {
	t.mu.Lock()
	defer t.mu.Unlock()

	t.tail = append(t.tail, p...)
	keepLimit := t.maxTail * 3
	if len(t.tail) > keepLimit {
		t.tail = append([]byte(nil), t.tail[len(t.tail)-(t.maxTail*2):]...)
	}

	for _, b := range p {
		if b == '\n' || b == '\r' {
			if cleaned := sanitizeProgressLine(string(t.lineBuf), 120); cleaned != "" {
				t.lastLine = cleaned
			}
			t.lineBuf = t.lineBuf[:0]
			continue
		}
		if len(t.lineBuf) < 512 {
			t.lineBuf = append(t.lineBuf, b)
		}
	}
	return len(p), nil
}

func (t *uvOutputTracker) LastLine() string {
	t.mu.Lock()
	defer t.mu.Unlock()
	if t.lastLine != "" {
		return t.lastLine
	}
	return sanitizeProgressLine(string(t.lineBuf), 120)
}

func (t *uvOutputTracker) Tail() string {
	t.mu.Lock()
	defer t.mu.Unlock()
	raw := strings.TrimSpace(stripANSI(string(t.tail)))
	if len(raw) <= t.maxTail {
		return raw
	}
	cut := raw[len(raw)-t.maxTail:]
	for len(cut) > 0 && !utf8.RuneStart(cut[0]) {
		cut = cut[1:]
	}
	return strings.TrimSpace(cut)
}

func stripANSI(s string) string {
	if !strings.ContainsRune(s, '\x1b') {
		return s
	}
	var b strings.Builder
	b.Grow(len(s))
	for i := 0; i < len(s); i++ {
		if s[i] == '\x1b' {
			if i+1 < len(s) && s[i+1] == '[' {
				i += 2
				for i < len(s) && !((s[i] >= 'A' && s[i] <= 'Z') || (s[i] >= 'a' && s[i] <= 'z')) {
					i++
				}
				continue
			}
			if i+1 < len(s) {
				i++
			}
			continue
		}
		b.WriteByte(s[i])
	}
	return b.String()
}

func sanitizeProgressLine(s string, maxRunes int) string {
	cleaned := strings.Join(strings.Fields(stripANSI(s)), " ")
	if cleaned == "" || maxRunes <= 0 {
		return cleaned
	}
	runes := []rune(cleaned)
	if len(runes) <= maxRunes {
		return cleaned
	}
	if maxRunes <= 3 {
		return string(runes[:maxRunes])
	}
	return string(runes[:maxRunes-3]) + "..."
}

func runUVCommandWithProgress(
	ctx context.Context,
	uvBin, workDir, proxyURL string,
	args []string,
	onProgress uvProgressCallback,
) error {
	if ctx.Err() != nil {
		return ctx.Err()
	}

	cmd := exec.CommandContext(ctx, uvBin, args...)
	cmd.Dir = workDir
	cmd.Env = withProxyEnv(os.Environ(), proxyURL)
	engine.HideCommandWindow(cmd)

	tracker := newUVOutputTracker(1200)
	cmd.Stdout = tracker
	cmd.Stderr = tracker

	if err := cmd.Start(); err != nil {
		return err
	}

	proc := cmd.Process
	tree, _ := attachSetupProcessTree(proc)
	defer tree.Close()

	waitDone := make(chan struct{})
	cancelDone := make(chan struct{})
	go func() {
		defer close(cancelDone)
		select {
		case <-ctx.Done():
			tree.Close()
		case <-waitDone:
		}
	}()

	tickerDone := make(chan struct{})
	go func() {
		defer close(tickerDone)
		if onProgress == nil {
			return
		}
		start := time.Now()
		lastTick := start
		var maxWritten uint64
		var prevWritten uint64
		var smoothedRate float64
		hasRate := false

		ticker := time.NewTicker(1 * time.Second)
		defer ticker.Stop()

		for {
			select {
			case <-waitDone:
				return
			case <-ctx.Done():
				return
			case now := <-ticker.C:
				if ctx.Err() != nil {
					return
				}
				dt := now.Sub(lastTick).Seconds()
				if dt <= 0 {
					dt = 1
				}
				lastTick = now

				if w, ok := readSetupProcessWriteBytes(proc); ok && w > maxWritten {
					maxWritten = w
				}
				delta := float64(maxWritten - prevWritten)
				prevWritten = maxWritten
				instRate := delta / dt
				if !hasRate {
					smoothedRate = instRate
					hasRate = true
				} else {
					smoothedRate = 0.45*instRate + 0.55*smoothedRate
				}
				if smoothedRate < 10 {
					smoothedRate = 0
				}
				onProgress(maxWritten, smoothedRate, now.Sub(start), tracker.LastLine())
			}
		}
	}()

	waitErr := cmd.Wait()
	close(waitDone)
	<-tickerDone
	<-cancelDone

	if waitErr != nil {
		if ctx.Err() != nil {
			return ctx.Err()
		}
		tail := tracker.Tail()
		if tail != "" {
			return fmt.Errorf("%w: %s", waitErr, tail)
		}
		return waitErr
	}
	return nil
}

func computeUVStepProgress(startProg, endProg float64, writtenBytes, expectedBytes uint64, elapsed time.Duration) float64 {
	if endProg <= startProg {
		return startProg
	}
	maxProg := endProg - 0.01
	if maxProg < startProg {
		maxProg = startProg
	}
	var byteFrac float64
	if writtenBytes > 0 && expectedBytes > 0 {
		ratio := float64(writtenBytes) / float64(expectedBytes)
		byteFrac = 1.0 - math.Exp(-1.6*ratio)
	}
	var timeFrac float64
	if elapsed > 0 {
		timeFrac = 0.15 * (1.0 - math.Exp(-elapsed.Seconds()/30.0))
	}
	frac := math.Max(byteFrac, timeFrac)
	if frac < 0 {
		frac = 0
	}
	if frac > 1 {
		frac = 1
	}
	prog := startProg + frac*(endProg-startProg)
	if prog > maxProg {
		prog = maxProg
	}
	if prog < startProg {
		prog = startProg
	}
	return prog
}

func formatByteSize(b uint64) string {
	const (
		kb = 1024
		mb = 1024 * kb
		gb = 1024 * mb
	)
	switch {
	case b >= gb:
		return fmt.Sprintf("%.2f GB", float64(b)/float64(gb))
	case b >= mb:
		return fmt.Sprintf("%.1f MB", float64(b)/float64(mb))
	case b >= kb:
		return fmt.Sprintf("%.0f KB", float64(b)/float64(kb))
	default:
		return fmt.Sprintf("%d B", b)
	}
}

func formatTransferRate(bps float64) string {
	const (
		kb = 1024.0
		mb = 1024.0 * kb
	)
	switch {
	case bps >= mb:
		return fmt.Sprintf("%.1f MB/s", bps/mb)
	case bps >= kb:
		return fmt.Sprintf("%.0f KB/s", bps/kb)
	case bps > 0:
		return fmt.Sprintf("%.0f B/s", bps)
	default:
		return "0 KB/s"
	}
}

func formatElapsedClock(d time.Duration) string {
	if d < 0 {
		d = 0
	}
	totalSec := int(d.Seconds())
	if totalSec >= 3600 {
		return fmt.Sprintf("%02d:%02d:%02d", totalSec/3600, (totalSec%3600)/60, totalSec%60)
	}
	return fmt.Sprintf("%02d:%02d", totalSec/60, totalSec%60)
}

func formatUVProgressMessage(stepLabel string, writtenBytes uint64, rateBps float64, elapsed time.Duration, lastLine string, slowNetwork bool) string {
	var msg string
	if writtenBytes > 0 {
		msg = fmt.Sprintf("%s · 已写入 %s · %s · 已用 %s",
			stepLabel,
			formatByteSize(writtenBytes),
			formatTransferRate(rateBps),
			formatElapsedClock(elapsed),
		)
	} else {
		phase := "正在解析依赖..."
		if cleaned := sanitizeProgressLine(lastLine, 48); cleaned != "" {
			phase = cleaned
		}
		msg = fmt.Sprintf("%s · %s · 已用 %s", stepLabel, phase, formatElapsedClock(elapsed))
	}
	if slowNetwork {
		msg += setupSlowNetworkSuffix
	}
	return msg
}

func formatModelDownloadMessage(label string, index, count int, written, total int64, elapsed time.Duration) string {
	prefix := fmt.Sprintf("正在下载 %s (%d/%d)", label, index, count)
	if written <= 0 {
		return prefix + "..."
	}
	const mb = 1024 * 1024
	var sizePart string
	if total > 0 {
		if total >= mb || written >= mb {
			sizePart = fmt.Sprintf("%.1f / %.1f MB", float64(written)/float64(mb), float64(total)/float64(mb))
		} else {
			sizePart = fmt.Sprintf("%s / %s", formatByteSize(uint64(written)), formatByteSize(uint64(total)))
		}
	} else {
		sizePart = formatByteSize(uint64(written))
	}
	secs := elapsed.Seconds()
	if secs >= 0.05 {
		rate := float64(written) / secs
		return fmt.Sprintf("%s · %s · %s", prefix, sizePart, formatTransferRate(rate))
	}
	return fmt.Sprintf("%s · %s", prefix, sizePart)
}

func downloadAssetWithMirrors(
	ctx context.Context,
	client *http.Client,
	spec ModelAssetSpec,
	mirror string,
	targetPath string,
	onProgress func(written, total int64, elapsed time.Duration),
) error {
	urls := resolveModelAssetURLs(spec.URL, mirror)
	var lastErr error
	for _, candidateURL := range urls {
		if ctx.Err() != nil {
			return ctx.Err()
		}
		trySpec := spec
		trySpec.URL = candidateURL
		dlStart := time.Now()
		err := DownloadAndVerifyAsset(ctx, client, trySpec, targetPath, func(written, total int64) {
			if onProgress != nil {
				onProgress(written, total, time.Since(dlStart))
			}
		})
		if err == nil {
			return nil
		}
		lastErr = err
		if ctx.Err() != nil {
			return ctx.Err()
		}
	}
	return lastErr
}

func withProxyEnv(base []string, proxyURL string) []string {
	p := strings.TrimSpace(proxyURL)
	if p == "" {
		return base
	}
	out := make([]string, 0, len(base)+6)
	for _, kv := range base {
		upper := strings.ToUpper(kv)
		if strings.HasPrefix(upper, "HTTP_PROXY=") ||
			strings.HasPrefix(upper, "HTTPS_PROXY=") ||
			strings.HasPrefix(upper, "ALL_PROXY=") {
			continue
		}
		out = append(out, kv)
	}
	out = append(out,
		"HTTP_PROXY="+p,
		"HTTPS_PROXY="+p,
		"ALL_PROXY="+p,
		"http_proxy="+p,
		"https_proxy="+p,
		"all_proxy="+p,
	)
	return out
}

// DownloadAndVerifyAsset streams spec.URL into targetPath+".download", computes SHA-256 on the fly,
// verifies against spec.SHA256 (when non-empty), atomically renames into targetPath, and writes
// targetPath+".provenance.json".
func DownloadAndVerifyAsset(
	ctx context.Context,
	client *http.Client,
	spec ModelAssetSpec,
	targetPath string,
	onProgress func(written, total int64),
) error {
	if err := os.MkdirAll(filepath.Dir(targetPath), 0o755); err != nil {
		return fmt.Errorf("mkdir model dir: %w", err)
	}
	if client == nil {
		client = &http.Client{Timeout: 30 * time.Minute}
	}

	req, err := http.NewRequestWithContext(ctx, http.MethodGet, spec.URL, nil)
	if err != nil {
		return err
	}
	req.Header.Set("User-Agent", fmt.Sprintf("%s/%s", version.ProductName, version.Version))

	resp, err := client.Do(req)
	if err != nil {
		return err
	}
	defer resp.Body.Close()
	if resp.StatusCode != http.StatusOK {
		return fmt.Errorf("download %s: HTTP %d", spec.Name, resp.StatusCode)
	}

	partialPath := targetPath + ".download"
	outFile, err := os.OpenFile(partialPath, os.O_CREATE|os.O_TRUNC|os.O_WRONLY, 0o644)
	if err != nil {
		return fmt.Errorf("open temp download file: %w", err)
	}
	cleanupPartial := func() {
		_ = outFile.Close()
		_ = os.Remove(partialPath)
	}

	hasher := sha256.New()
	buf := make([]byte, 256*1024)
	var written int64
	total := resp.ContentLength
	var lastReport int64
	lastReportTime := time.Now()
	for {
		n, rErr := resp.Body.Read(buf)
		if n > 0 {
			chunk := buf[:n]
			if _, wErr := outFile.Write(chunk); wErr != nil {
				cleanupPartial()
				return fmt.Errorf("write %s: %w", spec.Name, wErr)
			}
			_, _ = hasher.Write(chunk)
			written += int64(n)
			now := time.Now()
			if onProgress != nil && (written-lastReport >= 256*1024 || now.Sub(lastReportTime) >= 500*time.Millisecond || rErr == io.EOF) {
				lastReport = written
				lastReportTime = now
				onProgress(written, total)
			}
		}
		if rErr != nil {
			if errors.Is(rErr, io.EOF) {
				break
			}
			cleanupPartial()
			return fmt.Errorf("read %s: %w", spec.Name, rErr)
		}
	}
	if err := outFile.Close(); err != nil {
		_ = os.Remove(partialPath)
		return err
	}

	digest := hex.EncodeToString(hasher.Sum(nil))
	if expected := strings.ToLower(strings.TrimSpace(spec.SHA256)); expected != "" && digest != expected {
		_ = os.Remove(partialPath)
		return fmt.Errorf("%s: sha256 mismatch (got %s, want %s)", spec.Name, digest, expected)
	}

	if err := os.Rename(partialPath, targetPath); err != nil {
		_ = os.Remove(partialPath)
		return fmt.Errorf("commit %s: %w", spec.Name, err)
	}

	prov := map[string]any{
		"name":   spec.Name,
		"source": spec.URL,
		"sha256": digest,
		"bytes":  written,
	}
	provBytes, err := json.MarshalIndent(prov, "", "  ")
	if err == nil {
		provBytes = append(provBytes, '\n')
		provPath := targetPath + ".provenance.json"
		tmpProv := provPath + ".tmp"
		if os.WriteFile(tmpProv, provBytes, 0o644) == nil {
			if os.Rename(tmpProv, provPath) != nil {
				_ = os.Remove(tmpProv)
			}
		}
	}
	return nil
}

// ==================== Update Checker & SemVer Comparison ====================

type UpdateCheckResult struct {
	CurrentVersion string `json:"current_version"`
	LatestVersion  string `json:"latest_version"`
	HasUpdate      bool   `json:"has_update"`
	ReleaseURL     string `json:"release_url"`
	RepoURL        string `json:"repo_url"`
	ReleaseNotes   string `json:"release_notes"`
	PublishedAt    string `json:"published_at,omitempty"`
	Error          string `json:"error,omitempty"`
}

type parsedSemVer struct {
	major int
	minor int
	patch int
	pre   string
}

func parseSemVer(raw string) (parsedSemVer, bool) {
	s := strings.TrimSpace(raw)
	s = strings.TrimPrefix(strings.TrimPrefix(s, "v"), "V")
	if s == "" {
		return parsedSemVer{}, false
	}
	if plus := strings.IndexByte(s, '+'); plus >= 0 {
		s = s[:plus]
	}
	var pre string
	if dash := strings.IndexByte(s, '-'); dash >= 0 {
		pre = s[dash+1:]
		s = s[:dash]
	}
	parts := strings.Split(s, ".")
	if len(parts) == 0 || len(parts) > 3 {
		return parsedSemVer{}, false
	}
	nums := [3]int{}
	for i, p := range parts {
		n, err := strconv.Atoi(p)
		if err != nil || n < 0 {
			return parsedSemVer{}, false
		}
		nums[i] = n
	}
	return parsedSemVer{major: nums[0], minor: nums[1], patch: nums[2], pre: pre}, true
}

// CompareSemVer compares two SemVer strings, returning -1 if a < b, 0 if a == b, +1 if a > b.
func CompareSemVer(a, b string) int {
	va, okA := parseSemVer(a)
	vb, okB := parseSemVer(b)
	if !okA || !okB {
		sa := strings.TrimPrefix(strings.TrimPrefix(strings.TrimSpace(a), "v"), "V")
		sb := strings.TrimPrefix(strings.TrimPrefix(strings.TrimSpace(b), "v"), "V")
		return strings.Compare(sa, sb)
	}
	if va.major != vb.major {
		if va.major < vb.major {
			return -1
		}
		return 1
	}
	if va.minor != vb.minor {
		if va.minor < vb.minor {
			return -1
		}
		return 1
	}
	if va.patch != vb.patch {
		if va.patch < vb.patch {
			return -1
		}
		return 1
	}
	// Release without pre-release tag takes precedence over pre-release (SemVer 2.0.0 §11).
	if va.pre == vb.pre {
		return 0
	}
	if va.pre == "" {
		return 1
	}
	if vb.pre == "" {
		return -1
	}
	ap := strings.Split(va.pre, ".")
	bp := strings.Split(vb.pre, ".")
	for i := 0; i < len(ap) && i < len(bp); i++ {
		if ap[i] == bp[i] {
			continue
		}
		an, errA := strconv.Atoi(ap[i])
		bn, errB := strconv.Atoi(bp[i])
		switch {
		case errA == nil && errB == nil:
			if an < bn {
				return -1
			}
			return 1
		case errA == nil && errB != nil:
			return -1
		case errA != nil && errB == nil:
			return 1
		default:
			return strings.Compare(ap[i], bp[i])
		}
	}
	if len(ap) < len(bp) {
		return -1
	}
	if len(ap) > len(bp) {
		return 1
	}
	return 0
}

// HasNewerVersion returns true strictly when latest is a higher SemVer than current.
func HasNewerVersion(current, latest string) bool {
	if strings.TrimSpace(latest) == "" {
		return false
	}
	return CompareSemVer(latest, current) > 0
}

// CheckLatestRelease queries the GitHub Releases API (with an 8s timeout and optional proxy)
// and never fails catastrophically on offline/404 responses.
func CheckLatestRelease(ctx context.Context, apiURL, currentVersion, proxyURL string) UpdateCheckResult {
	res := UpdateCheckResult{
		CurrentVersion: currentVersion,
		LatestVersion:  currentVersion,
		HasUpdate:      false,
		ReleaseURL:     version.ReleasesURL,
		RepoURL:        version.RepoURL,
	}
	if strings.TrimSpace(apiURL) == "" {
		apiURL = version.LatestReleaseAPI
	}
	checkCtx, cancel := context.WithTimeout(ctx, 8*time.Second)
	defer cancel()

	client := &http.Client{
		Transport: config.NewHTTPTransport(proxyURL),
		Timeout:   8 * time.Second,
	}
	req, err := http.NewRequestWithContext(checkCtx, http.MethodGet, apiURL, nil)
	if err != nil {
		res.Error = fmt.Sprintf("invalid update check URL: %v", err)
		return res
	}
	req.Header.Set("Accept", "application/vnd.github+json")
	req.Header.Set("User-Agent", fmt.Sprintf("%s/%s", version.ProductName, currentVersion))

	resp, err := client.Do(req)
	if err != nil {
		res.Error = fmt.Sprintf("unable to reach release server: %v", err)
		return res
	}
	defer resp.Body.Close()

	if resp.StatusCode == http.StatusNotFound {
		res.Error = "no published GitHub release found yet"
		return res
	}
	if resp.StatusCode != http.StatusOK {
		res.Error = fmt.Sprintf("release server returned HTTP %d", resp.StatusCode)
		return res
	}

	var payload struct {
		TagName     string `json:"tag_name"`
		HTMLURL     string `json:"html_url"`
		Body        string `json:"body"`
		PublishedAt string `json:"published_at"`
	}
	if err := json.NewDecoder(io.LimitReader(resp.Body, 2<<20)).Decode(&payload); err != nil {
		res.Error = fmt.Sprintf("failed to parse release response: %v", err)
		return res
	}

	latest := strings.TrimPrefix(strings.TrimPrefix(strings.TrimSpace(payload.TagName), "v"), "V")
	if latest != "" {
		res.LatestVersion = latest
		res.HasUpdate = HasNewerVersion(currentVersion, latest)
	}
	if u := strings.TrimSpace(payload.HTMLURL); u != "" {
		res.ReleaseURL = u
	}
	res.ReleaseNotes = strings.TrimSpace(payload.Body)
	res.PublishedAt = strings.TrimSpace(payload.PublishedAt)
	return res
}

// ==================== HTTP Handlers ====================

func (s *Server) handleSetupStatus(w http.ResponseWriter, _ *http.Request) {
	writeJSON(w, http.StatusOK, s.setup.Status(s.currentConfig()))
}

func (s *Server) handleSetupInstall(w http.ResponseWriter, r *http.Request) {
	var req SetupInstallRequest
	if r.Body != nil {
		if err := json.NewDecoder(io.LimitReader(r.Body, 1<<20)).Decode(&req); err != nil && !errors.Is(err, io.EOF) {
			writeErr(w, http.StatusBadRequest, "invalid setup install JSON: "+err.Error())
			return
		}
	}
	status, err := s.setup.StartInstall(req, s.currentConfig(), s.supervisor())
	if err != nil {
		writeErr(w, http.StatusBadRequest, err.Error())
		return
	}
	writeJSON(w, http.StatusAccepted, status)
}

func (s *Server) handleSetupCancel(w http.ResponseWriter, _ *http.Request) {
	writeJSON(w, http.StatusOK, s.setup.CancelInstall(s.currentConfig()))
}

func (s *Server) handleUpdateCheck(w http.ResponseWriter, r *http.Request) {
	cfg := s.currentConfig()
	s.setup.mu.Lock()
	apiURL := s.setup.updateAPI
	s.setup.mu.Unlock()
	res := CheckLatestRelease(r.Context(), apiURL, version.Version, cfg.ProxyURL)
	writeJSON(w, http.StatusOK, res)
}
