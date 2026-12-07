//go:build windows

package engine

import (
	"os/exec"
	"syscall"
)

// HideCommandWindow prevents child processes spawned on Windows from flashing a console window.
func HideCommandWindow(cmd *exec.Cmd) {
	if cmd == nil {
		return
	}
	cmd.SysProcAttr = &syscall.SysProcAttr{HideWindow: true}
}
