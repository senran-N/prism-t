package server

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net/http"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"time"

	engineassets "prism-t/engine"
	"prism-t/internal/apperr"
	"prism-t/internal/config"
	"prism-t/internal/engine"
	"prism-t/internal/version"
)

const (
	setupCanceledMessage = "安装已取消。再次安装会复用已校验的文件，并继续未完成的下载。"

	defaultPyTorchCUDAIndex = "https://download.pytorch.org/whl/cu128"
	defaultPyTorchCPUIndex  = "https://download.pytorch.org/whl/cpu"

	cnPyPIIndex        = "https://pypi.tuna.tsinghua.edu.cn/simple"
	cnPyTorchCUDAIndex = "https://mirrors.nju.edu.cn/pytorch/whl/cu128"
	cnPyTorchCPUIndex  = "https://mirrors.nju.edu.cn/pytorch/whl/cpu"

	officialHFPrefix = "https://huggingface.co/"
	cnHFMirrorPrefix = "https://hf-mirror.com/"
)

type ModelAssetSpec = engineassets.Model

func DefaultModelAssets() []ModelAssetSpec { return engineassets.Models() }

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
	ErrorCode          string             `json:"error_code,omitempty"`
	ProgressKnown      bool               `json:"progress_known"`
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
	done        chan struct{}
	verifyMu    sync.Mutex
	verified    map[string]assetCheck
	errCode     string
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
		info, _ := os.Stat(p)
		avail := m.assetReady(p, spec, info)
		var size, downloaded int64
		if avail {
			size = info.Size()
			downloaded = size
		} else {
			missing = append(missing, spec.Name)
			if part, err := os.Stat(p + ".download"); err == nil && part.Mode().IsRegular() {
				downloaded = part.Size()
			}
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
			DownloadedBytes: downloaded,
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
	errCode := m.errCode
	m.mu.Unlock()

	if !installing {
		if errMsg != "" {
			if stage == "" {
				stage = "failed"
			}
		} else if ready && stage != "canceled" {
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
			if stage != "needs_setup" || message == "" {
				message = "需要初始化本地 Python 运行环境或下载模型权重"
			}
			stage, progress = "needs_setup", -1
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
		Ready:              ready && !installing && stage == "ready",
		Installing:         installing,
		Stage:              stage,
		Message:            message,
		Progress:           max(progress, 0),
		ProgressKnown:      progress >= 0 && (installing || stage == "ready"),
		ErrorCode:          errCode,
		Error:              errMsg,
	}
}

func (m *setupManager) setRunState(seq uint64, stage, message string, progress float64, errMsg string) {
	m.mu.Lock()
	defer m.mu.Unlock()
	if m.runSeq != seq || m.stage == "canceling" {
		return
	}
	if errMsg != "" {
		switch m.stage {
		case "installing_runtime":
			m.errCode = "runtime_install_failed"
		case "downloading_models":
			m.errCode = "model_download_failed"
		case "starting_engine":
			m.errCode = "engine_unavailable"
		default:
			m.errCode = "setup_failed"
		}
	}
	m.stage = stage
	m.message = apperr.SafeMessage(message)
	m.progress = min(progress, 1)
	m.errMsg = apperr.SafeMessage(errMsg)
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

var errSetupBusy = errors.New("another setup operation is still running")

func (m *setupManager) cancelAndWait(ctx context.Context) {
	m.mu.Lock()
	done := m.done
	if m.cancelFn != nil {
		m.stage = "canceling"
		m.message = "正在停止安装…"
		m.cancelFn()
	}
	m.mu.Unlock()

	if done != nil {
		select {
		case <-done:
		case <-ctx.Done():
		}
	}
}

func (m *setupManager) StartInstall(req SetupInstallRequest, cfg config.Config, activate func(context.Context, bool) error) (SetupStatus, error) {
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
	if !installRuntime && !downloadModels {
		return SetupStatus{}, errors.New("select a runtime or models to install")
	}

	ctx, seq, repairRuntime, ok := m.beginRun(context.Background(), "starting", "正在准备初始化本地环境…")
	if !ok {
		return SetupStatus{}, errSetupBusy
	}
	assets := m.assets
	go m.runInstall(ctx, seq, profile, mirror, installRuntime, downloadModels, assets, cfg, repairRuntime, activate)
	return m.progressStatus(cfg), nil
}

func (m *setupManager) beginRun(parent context.Context, stage, message string) (context.Context, uint64, bool, bool) {
	m.mu.Lock()
	defer m.mu.Unlock()
	if m.installing {
		return nil, 0, false, false
	}
	repair := m.errCode == "engine_unavailable" || m.errCode == "runtime_install_failed"
	ctx, cancel := context.WithCancel(parent)
	m.runSeq++
	m.installing, m.done, m.cancelFn = true, make(chan struct{}), cancel
	m.stage, m.message, m.progress, m.errCode, m.errMsg = stage, message, -1, "", ""
	return ctx, m.runSeq, repair, true
}

func (m *setupManager) finishRun(ctx context.Context, seq uint64) {
	m.mu.Lock()
	defer m.mu.Unlock()
	if m.runSeq != seq {
		return
	}
	if ctx.Err() != nil {
		m.stage, m.message, m.errMsg, m.errCode, m.progress = "canceled", setupCanceledMessage, "", "", -1
	}
	m.installing = false
	m.cancelFn()
	m.cancelFn = nil
	close(m.done)
	m.done = nil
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
	repairRuntime bool,
	activate func(context.Context, bool) error,
) {
	defer m.finishRun(ctx, seq)

	if ctx.Err() != nil {
		return
	}

	modelsDir := config.ResolveModelsDir(cfg)
	_, activeProfile, runtimeReady := engine.ResolveEnginePython(cfg.DataDir, cfg.EngineDir)

	installNeeded := installRuntime && (!runtimeReady || (profile != "auto" && profile != activeProfile) || repairRuntime)
	changed := false
	var nextProfile string
	if installNeeded {
		m.setRunState(seq, "installing_runtime", "正在准备 Python 运行环境", -1, "")
		lock, err := lockRuntimeDirectory(cfg.DataDir)
		if err != nil {
			m.setRunState(seq, "failed", "无法锁定运行环境", -1, err.Error())
			return
		}
		defer lock.Close()
		effProfile := profile
		if effProfile == "auto" {
			if activeProfile == "cpu" || activeProfile == "cuda" {
				effProfile = activeProfile
			} else if m.detectCUDFn != nil && m.detectCUDFn() {
				effProfile = "cuda"
			} else {
				effProfile = "cpu"
			}
		}
		changed = true
		if err := m.installPythonRuntime(ctx, seq, cfg, effProfile, mirror); err != nil {
			if ctx.Err() != nil {
				return
			}
			m.setRunState(seq, "failed", "Python 运行环境安装失败", -1, err.Error())
			return
		}
		nextProfile = effProfile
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
			if info, _ := os.Stat(p); !m.assetReady(p, spec, info) {
				pending = append(pending, spec)
			}
		}

		if len(pending) > 0 {
			changed = true
			dlClient := &http.Client{
				Transport: config.NewHTTPTransport(cfg.ProxyURL),
				Timeout:   30 * time.Minute,
			}
			for idx, spec := range pending {
				if ctx.Err() != nil {
					return
				}
				m.setRunState(seq, "downloading_models", fmt.Sprintf("正在下载 %s (%d/%d)...", spec.Label, idx+1, len(pending)), -1, "")
				target := m.modelTargetPath(modelsDir, spec)
				err := downloadAssetWithMirrors(ctx, dlClient, spec, mirror, target, func(written, total int64) {
					if ctx.Err() != nil {
						return
					}
					frac := -1.0
					if total > 0 {
						frac = float64(written) / float64(total)
						if frac > 1 {
							frac = 1
						}
					}
					msg := formatModelDownloadMessage(spec.Label, idx+1, len(pending), written, total)
					m.setRunState(seq, "downloading_models", msg, frac, "")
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

	active := filepath.Join(cfg.DataDir, "runtime", "active-profile")
	var previous []byte
	if nextProfile != "" {
		var err error
		previous, err = os.ReadFile(active)
		if err == nil || os.IsNotExist(err) {
			err = selectRuntime(active, []byte(nextProfile+"\n"))
		}
		if err != nil {
			m.setRunState(seq, "failed", "无法切换运行环境", -1, err.Error())
			return
		}
	}
	_, _, runtimeReady = engine.ResolveEnginePython(cfg.DataDir, cfg.EngineDir)
	if _, missing := m.inspectModels(modelsDir); !runtimeReady || len(missing) > 0 {
		m.setRunState(seq, "needs_setup", "所选步骤已完成，仍有组件待安装", -1, "")
		return
	}
	if activate != nil {
		m.setRunState(seq, "starting_engine", "正在启动本地 prism-t-engine...", -1, "")
		startCtx, cancel := context.WithTimeout(ctx, 90*time.Second)
		err := activate(startCtx, changed)
		cancel()
		if err != nil {
			if nextProfile != "" {
				if restoreErr := selectRuntime(active, previous); restoreErr != nil {
					err = errors.Join(err, fmt.Errorf("restore previous runtime profile: %w", restoreErr))
				}
			}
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

func formatModelDownloadMessage(label string, index, count int, written, total int64) string {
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
	return fmt.Sprintf("%s · %s", prefix, sizePart)
}

func downloadAssetWithMirrors(
	ctx context.Context,
	client *http.Client,
	spec ModelAssetSpec,
	mirror string,
	targetPath string,
	onProgress func(written, total int64),
) error {
	return downloadAsset(ctx, client, spec, resolveModelAssetURLs(spec.URL, mirror), targetPath, onProgress)
}

// progressStatus keeps HTTP probes off the model verifier while the setup
// worker owns it. Only the worker decides when models and runtime are ready.
func (m *setupManager) progressStatus(cfg config.Config) SetupStatus {
	m.mu.Lock()
	if !m.installing {
		m.mu.Unlock()
		return m.Status(cfg)
	}
	defer m.mu.Unlock()
	return SetupStatus{
		AppVersion: version.Version, DataDir: cfg.DataDir, ModelsDir: config.ResolveModelsDir(cfg),
		Installing: true, Stage: m.stage, Message: m.message,
		ProgressKnown: m.progress >= 0, Progress: max(m.progress, 0),
		Error: m.errMsg, ErrorCode: m.errCode,
	}
}

func (s *Server) setupStatus(cfg config.Config) SetupStatus {
	st := s.setup.progressStatus(cfg)
	if sup := s.supervisor(); st.Ready && sup != nil && sup.IsDeferred() {
		st.Ready = false
		st.Stage = "needs_setup"
		st.ProgressKnown = false
		st.Progress = 0
		st.Message = "运行环境和模型文件已就绪，等待启动本地算子"
	}
	return st
}

func (s *Server) handleSetupStatus(w http.ResponseWriter, _ *http.Request) {
	writeJSON(w, http.StatusOK, s.setupStatus(s.currentConfig()))
}

func (s *Server) activateSetupEngine(ctx context.Context, changed bool) error {
	s.settingsMu.Lock()
	defer s.settingsMu.Unlock()
	sup := s.supervisor()
	if sup == nil {
		return nil
	}
	if !changed && !sup.IsDeferred() {
		probe, cancel := context.WithTimeout(ctx, 1200*time.Millisecond)
		defer cancel()
		if _, err := s.client.Health(probe); err == nil {
			return nil
		}
	}
	return sup.StartOrRestart(ctx, s.currentConfig())
}

// StartPreparedEngine leaves setup HTTP available while checking files and warming the operator.
// Missing dependencies are installed only when the user starts setup.
func (s *Server) StartPreparedEngine(parent context.Context) {
	ctx, seq, _, ok := s.setup.beginRun(parent, "starting_engine", "正在检查本地引擎")
	if !ok {
		return
	}
	go func() {
		defer s.setup.finishRun(ctx, seq)
		cfg := s.currentConfig()
		st := s.setup.Status(cfg)
		if !st.RuntimeReady || !st.ModelsReady {
			probe, cancel := context.WithTimeout(ctx, 1200*time.Millisecond)
			_, err := s.client.Health(probe)
			cancel()
			if err != nil {
				s.setup.setRunState(seq, "needs_setup", "需要安装本地运行环境或模型", -1, "")
				return
			}
		}
		if err := s.activateSetupEngine(ctx, false); err != nil {
			s.setup.setRunState(seq, "failed", "本地引擎启动失败", -1, err.Error())
			return
		}
		s.setup.setRunState(seq, "ready", "本地引擎已连接", 1, "")
	}()
}
func (s *Server) StopSetup(ctx context.Context) {
	s.setup.cancelAndWait(ctx)
}

func (s *Server) handleSetupInstall(w http.ResponseWriter, r *http.Request) {
	req := &SetupInstallRequest{}
	if r.Body != nil {
		dec := json.NewDecoder(http.MaxBytesReader(w, r.Body, 1<<20))
		dec.DisallowUnknownFields()
		if err := dec.Decode(&req); err != nil && !errors.Is(err, io.EOF) {
			writeErr(w, http.StatusBadRequest, "invalid setup install JSON: "+err.Error())
			return
		}
		if req == nil || !errors.Is(dec.Decode(&struct{}{}), io.EOF) {
			writeErr(w, http.StatusBadRequest, "setup expects a single JSON object")
			return
		}
	}
	status, err := s.setup.StartInstall(*req, s.currentConfig(), s.activateSetupEngine)
	if errors.Is(err, errSetupBusy) {
		writeErr(w, http.StatusConflict, err.Error())
		return
	}
	if err != nil {
		writeErr(w, http.StatusBadRequest, err.Error())
		return
	}
	writeJSON(w, http.StatusAccepted, status)
}

func (s *Server) handleSetupCancel(w http.ResponseWriter, r *http.Request) {
	s.setup.cancelAndWait(r.Context())
	writeJSON(w, http.StatusOK, s.setupStatus(s.currentConfig()))
}
