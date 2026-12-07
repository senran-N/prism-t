//go:build windows

package server

import (
	"os"
	"path/filepath"
	"sync"
	"syscall"
)

var (
	cudaDetectOnce sync.Once
	cudaDetected   bool
)

// detectCUDA checks for the Windows NVIDIA CUDA driver DLL (nvcuda.dll)
// without spawning any external process or flashing a console window.
func detectCUDA() bool {
	cudaDetectOnce.Do(func() {
		if err := syscall.NewLazyDLL("nvcuda.dll").Load(); err == nil {
			cudaDetected = true
			return
		}
		sysRoot := os.Getenv("SystemRoot")
		if sysRoot == "" {
			sysRoot = `C:\Windows`
		}
		if info, err := os.Stat(filepath.Join(sysRoot, "System32", "nvcuda.dll")); err == nil && !info.IsDir() {
			cudaDetected = true
		}
	})
	return cudaDetected
}
