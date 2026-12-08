//go:build !windows

package server

import (
	"os"
	"os/exec"
	"syscall"
)

type setupProcessTree struct{ pgid int }

func attachSetupProcessTree(p *os.Process) (*setupProcessTree, error) {
	return &setupProcessTree{pgid: p.Pid}, nil
}

func (t *setupProcessTree) Close() { _ = syscall.Kill(-t.pgid, syscall.SIGKILL) }

func configureSetupProcessGroup(cmd *exec.Cmd) {
	cmd.SysProcAttr = &syscall.SysProcAttr{Setpgid: true}
}
