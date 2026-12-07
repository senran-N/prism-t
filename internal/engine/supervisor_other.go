//go:build !windows

package engine

import (
	"os"
	"os/exec"
)

type processTree struct{}

func newProcessTree() (*processTree, error) { return nil, nil }

func (*processTree) Assign(_ *os.Process) error { return nil }

func (*processTree) Close() bool { return false }

// HideCommandWindow is a no-op on non-Windows platforms.
func HideCommandWindow(_ *exec.Cmd) {}
