//go:build !windows

package main

import (
	"fmt"
	"os"
	"strconv"
	"strings"
	"syscall"
)

// memAvailable: /proc/meminfo's MemAvailable in bytes, 0 when it cannot be read.
func memAvailable() int64 {
	text, _ := os.ReadFile("/proc/meminfo")
	for _, line := range strings.Split(string(text), "\n") {
		if f := strings.Fields(line); len(f) >= 2 && f[0] == "MemAvailable:" {
			kb, _ := strconv.ParseInt(f[1], 10, 64)
			return kb << 10
		}
	}
	return 0
}

// generator: CMake's own choice (Makefiles or $CMAKE_GENERATOR).
func generator() []string {
	return nil
}

// programOf is the command line of process pid, "" when it is not running.
func programOf(pid int) string {
	cmdline, _ := os.ReadFile(fmt.Sprintf("/proc/%d/cmdline", pid))
	return string(cmdline)
}

// end asks p to end.
func end(p *os.Process) {
	p.Signal(syscall.SIGTERM)
}
