package server

import (
	"context"
	"fmt"
	"os"
	"path/filepath"
	"time"

	"prism-t/internal/config"
	"prism-t/internal/engine"
)

func (m *setupManager) installPythonRuntime(ctx context.Context, seq uint64, cfg config.Config, profile, mirror string) error {
	uv, ok := engine.LocateUV("")
	if !ok {
		return fmt.Errorf("找不到 uv，请使用包含 runtime/uv 的发行包，或将 uv 加入 PATH")
	}
	project, err := filepath.Abs(cfg.EngineDir)
	if err != nil {
		return err
	}
	root, err := filepath.Abs(filepath.Join(cfg.DataDir, "runtime"))
	if err != nil {
		return err
	}
	venv := filepath.Join(root, "profiles", profile)
	if err := os.MkdirAll(filepath.Dir(venv), 0755); err != nil {
		return err
	}
	python := engine.VenvPython(venv)
	run := func(label, program string, args ...string) error {
		m.setRunState(seq, "installing_runtime", label, -1, "")
		err := runSetupCommand(ctx, program, root, cfg.ProxyURL, args, func(elapsed time.Duration, line string) {
			message := label + " · " + formatElapsedClock(elapsed)
			if line != "" {
				message += " · " + line
			}
			m.setRunState(seq, "installing_runtime", message, -1, "")
		})
		if err != nil {
			return fmt.Errorf("%s: %w", label, err)
		}
		return nil
	}
	if info, err := os.Stat(python); err != nil || !info.Mode().IsRegular() {
		if err := run("创建 Python 环境", uv, "venv", "--allow-existing", "--python", ">=3.12,<3.14", venv); err != nil {
			return err
		}
	}
	args := []string{"-I", "-u", filepath.Join(project, "prism_t_engine", "setup_runtime.py"), "--uv", uv, "--project", project,
		"--profile", profile, "--torch-index", resolvePyTorchIndexURL(profile, mirror), "--cache", filepath.Join(root, "cache")}
	if mirror == "cn" {
		args = append(args, "--index", cnPyPIIndex)
	}
	if err := run("准备 "+profile+" 运行时", python, args...); err != nil {
		return err
	}
	if err := run("验证运行时", python, "-I", "-c", "import torch, onnxruntime, rapidocr_onnxruntime; from prism_t_engine.app import app"); err != nil {
		return err
	}
	return ctx.Err()
}

func lockRuntimeDirectory(dataDir string) (*os.File, error) {
	root := filepath.Join(dataDir, "runtime")
	if err := os.MkdirAll(root, 0755); err != nil {
		return nil, err
	}
	f, err := os.OpenFile(filepath.Join(root, "install.lock"), os.O_CREATE|os.O_RDWR, 0600)
	if err != nil {
		return nil, err
	}
	if err := lockAsset(f); err != nil {
		f.Close()
		return nil, fmt.Errorf("cannot lock runtime installation: %w", err)
	}
	return f, nil
}

func selectRuntime(active string, profile []byte) error {
	if profile == nil {
		return os.Remove(active)
	}
	if err := os.WriteFile(active+".tmp", profile, 0644); err != nil {
		return err
	}
	return os.Rename(active+".tmp", active)
}
