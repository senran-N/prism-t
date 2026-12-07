//go:build windows

package engine

import (
	"bufio"
	"fmt"
	"os"
	"os/exec"
	"strconv"
	"strings"
	"syscall"
	"testing"
	"time"
)

func TestJobObjectHelperProcess(t *testing.T) {
	role := os.Getenv("PRISM_T_JOB_TEST_ROLE")
	if role == "" {
		return
	}
	switch role {
	case "grandchild":
		time.Sleep(30 * time.Second)
		os.Exit(0)
	case "child":
		// Wait until parent signals that this process has been assigned to the Job Object.
		_, _ = bufio.NewReader(os.Stdin).ReadString('\n')
		exe, err := os.Executable()
		if err != nil {
			os.Exit(2)
		}
		grand := exec.Command(exe, "-test.run=^TestJobObjectHelperProcess$")
		grand.Env = append(os.Environ(), "PRISM_T_JOB_TEST_ROLE=grandchild")
		HideCommandWindow(grand)
		if err := grand.Start(); err != nil {
			os.Exit(3)
		}
		fmt.Println(grand.Process.Pid)
		time.Sleep(30 * time.Second)
		os.Exit(0)
	}
}

func TestWindowsJobObjectTerminatesChildAndGrandchildTree(t *testing.T) {
	exe, err := os.Executable()
	if err != nil {
		t.Fatal(err)
	}
	job, err := newProcessTree()
	if err != nil {
		t.Fatalf("newProcessTree: %v", err)
	}

	cmd := exec.Command(exe, "-test.run=^TestJobObjectHelperProcess$")
	cmd.Env = append(os.Environ(), "PRISM_T_JOB_TEST_ROLE=child")
	HideCommandWindow(cmd)
	stdin, err := cmd.StdinPipe()
	if err != nil {
		job.Close()
		t.Fatal(err)
	}
	stdout, err := cmd.StdoutPipe()
	if err != nil {
		job.Close()
		t.Fatal(err)
	}
	if err := cmd.Start(); err != nil {
		job.Close()
		t.Fatal(err)
	}
	if err := job.Assign(cmd.Process); err != nil {
		_ = cmd.Process.Kill()
		job.Close()
		t.Fatalf("job.Assign: %v", err)
	}
	_, _ = stdin.Write([]byte("go\n"))
	_ = stdin.Close()

	line, err := bufio.NewReader(stdout).ReadString('\n')
	if err != nil {
		killEngineProcess(cmd, job)
		t.Fatalf("read grandchild pid: %v", err)
	}
	grandPID, err := strconv.Atoi(strings.TrimSpace(line))
	if err != nil || grandPID <= 0 {
		killEngineProcess(cmd, job)
		t.Fatalf("invalid grandchild pid %q: %v", line, err)
	}

	grandHandle, err := syscall.OpenProcess(syscall.SYNCHRONIZE, false, uint32(grandPID))
	if err != nil {
		killEngineProcess(cmd, job)
		t.Fatalf("OpenProcess grandchild %d: %v", grandPID, err)
	}
	defer syscall.CloseHandle(grandHandle)

	if ev, wErr := syscall.WaitForSingleObject(grandHandle, 0); wErr != nil || ev != syscall.WAIT_TIMEOUT {
		killEngineProcess(cmd, job)
		t.Fatalf("expected grandchild %d alive before Stop, got ev=%d err=%v", grandPID, ev, wErr)
	}

	sup := &Supervisor{
		managed: true,
		cmd:     cmd,
		job:     job,
	}
	sup.Stop()

	ev, wErr := syscall.WaitForSingleObject(grandHandle, 3000)
	if wErr != nil || ev != syscall.WAIT_OBJECT_0 {
		t.Fatalf("grandchild %d survived Supervisor.Stop (ev=%d err=%v)", grandPID, ev, wErr)
	}
	_ = cmd.Wait()
}
