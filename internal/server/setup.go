package server

import (
	"bytes"
	"context"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net/http"
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
	"strconv"
	"strings"
	"sync"
	"time"

	"prism-t/internal/config"
	"prism-t/internal/engine"
	"prism-t/internal/version"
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
	InstallRuntime *bool  `json:"install_runtime"`
	DownloadModels *bool  `json:"download_models"`
}

type setupManager struct {
	mu          sync.Mutex
	assets      []ModelAssetSpec
	installing  bool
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

func (m *setupManager) setState(stage, message string, progress float64, errMsg string) {
	m.mu.Lock()
	defer m.mu.Unlock()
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
	m.installing = true
	m.stage = "starting"
	m.message = "正在准备初始化本地环境..."
	m.progress = 0.01
	m.errMsg = ""
	assets := make([]ModelAssetSpec, len(m.assets))
	copy(assets, m.assets)
	m.mu.Unlock()

	go m.runInstall(profile, installRuntime, downloadModels, assets, cfg, sup)
	return m.Status(cfg), nil
}

func (m *setupManager) runInstall(
	profile string,
	installRuntime bool,
	downloadModels bool,
	assets []ModelAssetSpec,
	cfg config.Config,
	sup *engine.Supervisor,
) {
	defer func() {
		m.mu.Lock()
		m.installing = false
		m.mu.Unlock()
	}()

	ctx := context.Background()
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
		if err := m.installPythonRuntime(ctx, cfg, effProfile); err != nil {
			m.setState("failed", "Python 运行环境安装失败", -1, err.Error())
			return
		}
		modelBaseProgress = 0.45
	}

	if downloadModels {
		if err := os.MkdirAll(modelsDir, 0o755); err != nil {
			m.setState("failed", "创建模型目录失败", -1, err.Error())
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
				itemStart := modelBaseProgress + float64(idx)*perItem
				m.setState("downloading_models", fmt.Sprintf("正在下载 %s (%d/%d)...", spec.Label, idx+1, len(pending)), itemStart, "")
				target := m.modelTargetPath(modelsDir, spec)
				err := DownloadAndVerifyAsset(ctx, dlClient, spec, target, func(written, total int64) {
					frac := 0.0
					if total > 0 {
						frac = float64(written) / float64(total)
						if frac > 1 {
							frac = 1
						}
					}
					m.setState("downloading_models", fmt.Sprintf("正在下载 %s (%d/%d)...", spec.Label, idx+1, len(pending)), itemStart+frac*perItem, "")
				})
				if err != nil {
					m.setState("failed", fmt.Sprintf("下载模型 %s 失败", spec.Name), -1, err.Error())
					return
				}
			}
		}
	}

	if sup != nil {
		m.setState("starting_engine", "正在启动本地 prism-t-engine...", 0.94, "")
		startCtx, cancel := context.WithTimeout(ctx, 90*time.Second)
		err := sup.StartOrRestart(startCtx, cfg)
		cancel()
		if err != nil && !errors.Is(err, engine.ErrExternalEngineNotManaged) {
			m.setState("failed", "启动本地计算引擎失败", -1, err.Error())
			return
		}
	}

	m.setState("ready", "本地运行环境与模型已就绪", 1.0, "")
}

func (m *setupManager) installPythonRuntime(ctx context.Context, cfg config.Config, profile string) error {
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

	m.setState("installing_runtime", "正在创建 Python 3.12 独立运行环境...", 0.08, "")
	if err := runUVCommand(ctx, uvBin, absDataDir, cfg.ProxyURL, "venv", "--python", "3.12", "--clear", venvDir); err != nil {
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

	if profile == "cuda" {
		m.setState("installing_runtime", "正在安装 CUDA 推理依赖 (onnxruntime-gpu)...", 0.18, "")
		overrideFile := filepath.Join(runtimeDir, "uv-cuda-overrides.txt")
		if err := os.WriteFile(overrideFile, []byte("onnxruntime; sys_platform == 'never'\n"), 0o644); err != nil {
			return fmt.Errorf("write cuda overrides: %w", err)
		}
		args := append([]string{"pip", "install", "--python", venvPy, "--overrides", overrideFile}, baseDeps...)
		args = append(args, "onnxruntime-gpu>=1.20.0,<1.27.0")
		if err := runUVCommand(ctx, uvBin, absDataDir, cfg.ProxyURL, args...); err != nil {
			return fmt.Errorf("install CUDA base dependencies: %w", err)
		}
		m.setState("installing_runtime", "正在安装 PyTorch CUDA (cu128)...", 0.30, "")
		if err := runUVCommand(ctx, uvBin, absDataDir, cfg.ProxyURL,
			"pip", "install", "--python", venvPy,
			"--index-url", "https://download.pytorch.org/whl/cu128",
			"torch>=2.9.0",
		); err != nil {
			return fmt.Errorf("install PyTorch cu128: %w", err)
		}
	} else {
		m.setState("installing_runtime", "正在安装 CPU 推理依赖 (onnxruntime)...", 0.18, "")
		args := append([]string{"pip", "install", "--python", venvPy}, baseDeps...)
		args = append(args, "onnxruntime>=1.20.0,<1.27.0")
		if err := runUVCommand(ctx, uvBin, absDataDir, cfg.ProxyURL, args...); err != nil {
			return fmt.Errorf("install CPU base dependencies: %w", err)
		}
		m.setState("installing_runtime", "正在安装 PyTorch CPU...", 0.30, "")
		if err := runUVCommand(ctx, uvBin, absDataDir, cfg.ProxyURL,
			"pip", "install", "--python", venvPy,
			"--index-url", "https://download.pytorch.org/whl/cpu",
			"torch>=2.9.0",
		); err != nil {
			return fmt.Errorf("install PyTorch CPU: %w", err)
		}
	}

	m.setState("installing_runtime", "正在安装 prism-t-engine 算子包...", 0.40, "")
	if err := runUVCommand(ctx, uvBin, absDataDir, cfg.ProxyURL, "pip", "install", "--python", venvPy, "--no-deps", absEngineDir); err != nil {
		return fmt.Errorf("install prism-t-engine package: %w", err)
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

func runUVCommand(ctx context.Context, uvBin, workDir, proxyURL string, args ...string) error {
	cmd := exec.CommandContext(ctx, uvBin, args...)
	cmd.Dir = workDir
	cmd.Env = withProxyEnv(os.Environ(), proxyURL)
	engine.HideCommandWindow(cmd)
	var out bytes.Buffer
	cmd.Stdout = &out
	cmd.Stderr = &out
	if err := cmd.Run(); err != nil {
		tail := strings.TrimSpace(out.String())
		if len(tail) > 1200 {
			tail = tail[len(tail)-1200:]
		}
		if tail != "" {
			return fmt.Errorf("%w: %s", err, tail)
		}
		return err
	}
	return nil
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
			if onProgress != nil && (written-lastReport >= 256*1024 || rErr == io.EOF) {
				lastReport = written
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

func (s *Server) handleUpdateCheck(w http.ResponseWriter, r *http.Request) {
	cfg := s.currentConfig()
	s.setup.mu.Lock()
	apiURL := s.setup.updateAPI
	s.setup.mu.Unlock()
	res := CheckLatestRelease(r.Context(), apiURL, version.Version, cfg.ProxyURL)
	writeJSON(w, http.StatusOK, res)
}
