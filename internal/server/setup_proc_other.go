//go:build !windows

package server

import "os"

type setupProcessTree struct{}

func attachSetupProcessTree(_ *os.Process) (*setupProcessTree, error) {
	return nil, nil
}

func (*setupProcessTree) Close() {}

func readSetupProcessWriteBytes(_ *os.Process) (uint64, bool) {
	return 0, false
}
