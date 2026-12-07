//go:build !windows

package server

import (
	"context"
	"os"
	"os/exec"
	"sync"
	"time"
)

var (
	cudaDetectOnce sync.Once
	cudaDetected   bool
)

func detectCUDA() bool {
	cudaDetectOnce.Do(func() {
		if _, err := os.Stat("/dev/nvidiactl"); err == nil {
			cudaDetected = true
			return
		}
		smi, err := exec.LookPath("nvidia-smi")
		if err != nil {
			return
		}
		ctx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
		defer cancel()
		if err := exec.CommandContext(ctx, smi, "-L").Run(); err == nil {
			cudaDetected = true
		}
	})
	return cudaDetected
}
