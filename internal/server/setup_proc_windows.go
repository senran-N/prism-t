//go:build windows

package server

import (
	"errors"
	"fmt"
	"os"
	"sync/atomic"
	"syscall"
	"unsafe"
)

var (
	setupKernel32DLL                 = syscall.NewLazyDLL("kernel32.dll")
	procSetupCreateJobObjectW        = setupKernel32DLL.NewProc("CreateJobObjectW")
	procSetupSetInformationJobObject = setupKernel32DLL.NewProc("SetInformationJobObject")
	procSetupAssignProcessToJob      = setupKernel32DLL.NewProc("AssignProcessToJobObject")
	procSetupTerminateJobObject      = setupKernel32DLL.NewProc("TerminateJobObject")
	procSetupGetProcessIoCounters    = setupKernel32DLL.NewProc("GetProcessIoCounters")
)

const (
	setupJobObjectExtendedLimitInformationClass = 9
	setupJobObjectLimitKillOnJobClose           = 0x00002000
	setupProcessTerminate                       = 0x0001
	setupProcessSetQuota                        = 0x0100
	setupProcessQueryLimitedInformation         = 0x1000
)

type setupJobObjectBasicLimitInformation struct {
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

type setupIOCounters struct {
	ReadOperationCount  uint64
	WriteOperationCount uint64
	OtherOperationCount uint64
	ReadTransferCount   uint64
	WriteTransferCount  uint64
	OtherTransferCount  uint64
}

type setupJobObjectExtendedLimitInformation struct {
	BasicLimitInformation setupJobObjectBasicLimitInformation
	IoInfo                setupIOCounters
	ProcessMemoryLimit    uintptr
	JobMemoryLimit        uintptr
	PeakProcessMemoryUsed uintptr
	PeakJobMemoryUsed     uintptr
}

// setupProcessTree owns a Windows Job Object configured with JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
// so canceling setup or terminating prismtd immediately terminates uv.exe and all child processes.
type setupProcessTree struct {
	handle atomic.Uintptr
}

func attachSetupProcessTree(proc *os.Process) (*setupProcessTree, error) {
	if proc == nil || proc.Pid <= 0 {
		return nil, errors.New("invalid process")
	}
	handle, _, err := procSetupCreateJobObjectW.Call(0, 0)
	if handle == 0 {
		return nil, fmt.Errorf("CreateJobObjectW: %w", err)
	}

	var info setupJobObjectExtendedLimitInformation
	info.BasicLimitInformation.LimitFlags = setupJobObjectLimitKillOnJobClose
	r1, _, setErr := procSetupSetInformationJobObject.Call(
		handle,
		setupJobObjectExtendedLimitInformationClass,
		uintptr(unsafe.Pointer(&info)),
		unsafe.Sizeof(info),
	)
	if r1 == 0 {
		_ = syscall.CloseHandle(syscall.Handle(handle))
		return nil, fmt.Errorf("SetInformationJobObject: %w", setErr)
	}

	pHandle, openErr := syscall.OpenProcess(setupProcessSetQuota|setupProcessTerminate, false, uint32(proc.Pid))
	if openErr != nil {
		_ = syscall.CloseHandle(syscall.Handle(handle))
		return nil, fmt.Errorf("OpenProcess(%d): %w", proc.Pid, openErr)
	}
	defer syscall.CloseHandle(pHandle)

	r2, _, assignErr := procSetupAssignProcessToJob.Call(handle, uintptr(pHandle))
	if r2 == 0 {
		_ = syscall.CloseHandle(syscall.Handle(handle))
		return nil, fmt.Errorf("AssignProcessToJobObject(%d): %w", proc.Pid, assignErr)
	}

	tree := &setupProcessTree{}
	tree.handle.Store(handle)
	return tree, nil
}

// Close terminates all processes in the Job Object and closes its handle.
func (t *setupProcessTree) Close() {
	if t == nil {
		return
	}
	handle := t.handle.Swap(0)
	if handle == 0 {
		return
	}
	_, _, _ = procSetupTerminateJobObject.Call(handle, 1)
	_ = syscall.CloseHandle(syscall.Handle(handle))
}

func readSetupProcessWriteBytes(proc *os.Process) (uint64, bool) {
	if proc == nil || proc.Pid <= 0 {
		return 0, false
	}
	pHandle, err := syscall.OpenProcess(setupProcessQueryLimitedInformation, false, uint32(proc.Pid))
	if err != nil {
		return 0, false
	}
	defer syscall.CloseHandle(pHandle)

	var counters setupIOCounters
	r1, _, _ := procSetupGetProcessIoCounters.Call(uintptr(pHandle), uintptr(unsafe.Pointer(&counters)))
	if r1 == 0 {
		return 0, false
	}
	return counters.WriteTransferCount, true
}
