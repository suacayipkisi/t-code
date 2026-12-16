package main

import (
	"os"
	"os/exec"
	"path/filepath"
	"syscall"
	"unsafe"
)

var (
	kernel32                   = syscall.NewLazyDLL("kernel32.dll")
	globalMemoryStatusEx       = kernel32.NewProc("GlobalMemoryStatusEx")
	queryFullProcessImageNameW = kernel32.NewProc("QueryFullProcessImageNameW")
)

// memAvailable is the memory free now in bytes (GlobalMemoryStatusEx), 0 when it cannot be read.
func memAvailable() int64 {
	var status struct {
		Length, MemoryLoad                     uint32
		TotalPhys, AvailPhys                   uint64
		TotalPageFile, AvailPageFile           uint64
		TotalVirtual, AvailVirtual, AvailExtra uint64
	}
	status.Length = uint32(unsafe.Sizeof(status))
	if ok, _, _ := globalMemoryStatusEx.Call(uintptr(unsafe.Pointer(&status))); ok == 0 {
		return 0
	}
	return int64(status.AvailPhys)
}

// generator: CMake's own choice on Windows is Visual Studio, whose compiler has no --coverage: Ninja
// or make with GCC or Clang instead, unless $CMAKE_GENERATOR says otherwise.
func generator() []string {
	if os.Getenv("CMAKE_GENERATOR") != "" {
		return nil
	}
	for _, g := range [][2]string{{"ninja", "Ninja"}, {"mingw32-make", "MinGW Makefiles"}, {"make", "MSYS Makefiles"}} {
		if _, err := exec.LookPath(g[0]); err == nil {
			return []string{"-G", g[1]}
		}
	}
	return nil
}

// programOf is the path of process pid's program with '/', "" when it is not running.
func programOf(pid int) string {
	const queryLimitedInformation = 0x1000
	h, err := syscall.OpenProcess(queryLimitedInformation, false, uint32(pid))
	if err != nil {
		return ""
	}
	defer syscall.CloseHandle(h)
	buf := make([]uint16, 1024)
	n := uint32(len(buf))
	if ok, _, _ := queryFullProcessImageNameW.Call(uintptr(h), 0, uintptr(unsafe.Pointer(&buf[0])),
		uintptr(unsafe.Pointer(&n))); ok == 0 {
		return ""
	}
	return filepath.ToSlash(syscall.UTF16ToString(buf[:n]))
}

// end stops p: Windows has no SIGTERM to ask with.
func end(p *os.Process) {
	p.Kill()
}
