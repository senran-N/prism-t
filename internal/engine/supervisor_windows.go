//go:build windows

package engine

import (
	"errors"
	"fmt"
	"os"
	"os/exec"
	"sync/atomic"
	"syscall"
	"unsafe"
)

var (
	kernel32DLL                 = syscall.NewLazyDLL("kernel32.dll")
	procCreateJobObjectW        = kernel32DLL.NewProc("CreateJobObjectW")
	procSetInformationJobObject = kernel32DLL.NewProc("SetInformationJobObject")
	procAssignProcessToJob      = kernel32DLL.NewProc("AssignProcessToJobObject")
	procTerminateJobObject      = kernel32DLL.NewProc("TerminateJobObject")
)

const (
	jobObjectExtendedLimitInformationClass = 9
	jobObjectLimitKillOnJobClose           = 0x00002000
	processSetQuota                        = 0x0100
	processTerminate                       = 0x0001
)

type jobObjectBasicLimitInformation struct {
	PerProcessUserTimeLimit int64
	PerJobUserTimeLimit     int64
	LimitFlags              uint32
	MinimumWorkingSetSize   uintptr
	MaximumWorkingSetSize   uintptr
	ActiveProcessLimit      uint32
	Affinity                uintptr
	PriorityClass           uint32
	SchedulingClass         uint32
}

type ioCounters struct {
	ReadOperationCount  uint64
	WriteOperationCount uint64
	OtherOperationCount uint64
	ReadTransferCount   uint64
	WriteTransferCount  uint64
	OtherTransferCount  uint64
}

type jobObjectExtendedLimitInformation struct {
	BasicLimitInformation jobObjectBasicLimitInformation
	IoInfo                ioCounters
	ProcessMemoryLimit    uintptr
	JobMemoryLimit        uintptr
	PeakProcessMemoryUsed uintptr
	PeakJobMemoryUsed     uintptr
}

// processTree owns a Windows Job Object configured with JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
// so closing the handle (or crashing the parent prismtd process) terminates the entire
// Python/uv child process tree cleanly.
type processTree struct {
	handle   atomic.Uintptr
	assigned atomic.Bool
}

func newProcessTree() (*processTree, error) {
	handle, _, err := procCreateJobObjectW.Call(0, 0)
	if handle == 0 {
		return nil, fmt.Errorf("CreateJobObjectW: %w", err)
	}
	var info jobObjectExtendedLimitInformation
	info.BasicLimitInformation.LimitFlags = jobObjectLimitKillOnJobClose
	r1, _, setErr := procSetInformationJobObject.Call(
		handle,
		jobObjectExtendedLimitInformationClass,
		uintptr(unsafe.Pointer(&info)),
		unsafe.Sizeof(info),
	)
	if r1 == 0 {
		_ = syscall.CloseHandle(syscall.Handle(handle))
		return nil, fmt.Errorf("SetInformationJobObject: %w", setErr)
	}
	pt := &processTree{}
	pt.handle.Store(handle)
	return pt, nil
}

func (p *processTree) Assign(proc *os.Process) error {
	if p == nil || proc == nil || proc.Pid <= 0 {
		return errors.New("invalid process or job object")
	}
	handle := p.handle.Load()
	if handle == 0 {
		return errors.New("job object already closed")
	}
	pHandle, err := syscall.OpenProcess(processSetQuota|processTerminate, false, uint32(proc.Pid))
	if err != nil {
		return fmt.Errorf("OpenProcess(%d): %w", proc.Pid, err)
	}
	defer syscall.CloseHandle(pHandle)

	r1, _, callErr := procAssignProcessToJob.Call(handle, uintptr(pHandle))
	if r1 == 0 {
		return fmt.Errorf("AssignProcessToJobObject(%d): %w", proc.Pid, callErr)
	}
	p.assigned.Store(true)
	return nil
}

// Close terminates all processes in the Job Object and closes the handle.
// It returns true if at least one process had been assigned to the job.
func (p *processTree) Close() bool {
	if p == nil {
		return false
	}
	handle := p.handle.Swap(0)
	if handle == 0 {
		return false
	}
	_, _, _ = procTerminateJobObject.Call(handle, 1)
	_ = syscall.CloseHandle(syscall.Handle(handle))
	return p.assigned.Load()
}

// HideCommandWindow prevents child processes spawned on Windows from flashing a console window.
func HideCommandWindow(cmd *exec.Cmd) {
	if cmd == nil {
		return
	}
	cmd.SysProcAttr = &syscall.SysProcAttr{HideWindow: true}
}
