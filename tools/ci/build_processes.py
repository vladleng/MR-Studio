"""Safe inspection and termination of a build's own process tree (Windows only).

Local CI records the root PID of every stage it starts and only ever stops that
tree. There is deliberately no API here for stopping processes by image name.
"""

import ctypes
import os
import subprocess
import time
from ctypes import wintypes

PROCESS_QUERY_LIMITED_INFORMATION = 0x1000
SYNCHRONIZE = 0x00100000
STILL_ACTIVE = 259
TH32CS_SNAPPROCESS = 0x00000002
INVALID_HANDLE_VALUE = ctypes.c_void_p(-1).value
MAX_PATH = 260

if os.name == 'nt':
    _kernel32 = ctypes.WinDLL('kernel32', use_last_error=True)

    class _PROCESSENTRY32W(ctypes.Structure):
        _fields_ = [
            ('dwSize', wintypes.DWORD),
            ('cntUsage', wintypes.DWORD),
            ('th32ProcessID', wintypes.DWORD),
            ('th32DefaultHeapID', ctypes.c_void_p),
            ('th32ModuleID', wintypes.DWORD),
            ('cntThreads', wintypes.DWORD),
            ('th32ParentProcessID', wintypes.DWORD),
            ('pcPriClassBase', ctypes.c_long),
            ('dwFlags', wintypes.DWORD),
            ('szExeFile', wintypes.WCHAR * MAX_PATH),
        ]

    class _FILETIME(ctypes.Structure):
        _fields_ = [('dwLowDateTime', wintypes.DWORD), ('dwHighDateTime', wintypes.DWORD)]

    _kernel32.CreateToolhelp32Snapshot.restype = ctypes.c_void_p
    _kernel32.CreateToolhelp32Snapshot.argtypes = [wintypes.DWORD, wintypes.DWORD]
    _kernel32.Process32FirstW.argtypes = [ctypes.c_void_p, ctypes.POINTER(_PROCESSENTRY32W)]
    _kernel32.Process32NextW.argtypes = [ctypes.c_void_p, ctypes.POINTER(_PROCESSENTRY32W)]
    _kernel32.CloseHandle.argtypes = [ctypes.c_void_p]
    _kernel32.OpenProcess.restype = ctypes.c_void_p
    _kernel32.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
    _kernel32.GetExitCodeProcess.argtypes = [ctypes.c_void_p, ctypes.POINTER(wintypes.DWORD)]
    _kernel32.GetProcessTimes.argtypes = [ctypes.c_void_p, ctypes.POINTER(_FILETIME),
                                          ctypes.POINTER(_FILETIME), ctypes.POINTER(_FILETIME),
                                          ctypes.POINTER(_FILETIME)]


def _require_windows():
    if os.name != 'nt':
        raise RuntimeError('Build process control requires Windows.')


def snapshot():
    """Return {pid: (exe name, parent pid)} for every visible process."""
    _require_windows()
    handle = _kernel32.CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0)
    if handle in (None, 0, INVALID_HANDLE_VALUE):
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        entry = _PROCESSENTRY32W()
        entry.dwSize = ctypes.sizeof(entry)
        table = {}
        ok = _kernel32.Process32FirstW(handle, ctypes.byref(entry))
        while ok:
            table[int(entry.th32ProcessID)] = (entry.szExeFile, int(entry.th32ParentProcessID))
            ok = _kernel32.Process32NextW(handle, ctypes.byref(entry))
        return table
    finally:
        _kernel32.CloseHandle(handle)


def descendants(root_pid):
    """Return every descendant PID of root_pid (children, grandchildren, ...)."""
    table = snapshot()
    children = {}
    for pid, (_, parent) in table.items():
        children.setdefault(parent, []).append(pid)
    found, pending = [], [int(root_pid)]
    while pending:
        for child in children.get(pending.pop(), ()):
            if child not in found:
                found.append(child)
                pending.append(child)
    return found


def alive(pid):
    _require_windows()
    handle = _kernel32.OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, False, int(pid))
    if not handle:
        return False
    try:
        code = wintypes.DWORD()
        if not _kernel32.GetExitCodeProcess(handle, ctypes.byref(code)):
            return False
        return code.value == STILL_ACTIVE
    finally:
        _kernel32.CloseHandle(handle)


def cpu_seconds(pid):
    """Total CPU time used by a process (0.0 when it is gone or unreadable)."""
    _require_windows()
    handle = _kernel32.OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, False, int(pid))
    if not handle:
        return 0.0
    try:
        created, exited, kernel, user = (_FILETIME() for _ in range(4))
        if not _kernel32.GetProcessTimes(handle, ctypes.byref(created), ctypes.byref(exited),
                                         ctypes.byref(kernel), ctypes.byref(user)):
            return 0.0
        ticks = ((kernel.dwHighDateTime << 32) | kernel.dwLowDateTime) + \
                ((user.dwHighDateTime << 32) | user.dwLowDateTime)
        return ticks / 10_000_000
    finally:
        _kernel32.CloseHandle(handle)


def tree_activity(root_pid, interval=0.8):
    """Sample the CPU usage of root_pid and its descendants over a short interval."""
    _require_windows()
    root_pid = int(root_pid)
    table = snapshot()
    pids = [root_pid] + descendants(root_pid)
    names = sorted({table[pid][0] for pid in pids if pid in table})
    before = {pid: cpu_seconds(pid) for pid in pids}
    time.sleep(interval)
    after = {pid: cpu_seconds(pid) for pid in pids if alive(pid)}
    delta = sum(max(0.0, after[pid] - before.get(pid, 0.0)) for pid in after)
    return {'active': delta > 0.005, 'processes': len(after), 'cpu_seconds': round(delta, 3),
            'names': names, 'root_pid': root_pid}


def stop_tree(root_pid, force=False):
    """Stop only root_pid's own process tree; refuse while it is still working."""
    _require_windows()
    root_pid = int(root_pid)
    if not alive(root_pid):
        return {'stopped': False, 'reason': 'process already exited', 'root_pid': root_pid}
    activity = tree_activity(root_pid)
    if activity['active'] and not force:
        raise RuntimeError(
            f"Process tree {root_pid} is still active ({activity['cpu_seconds']}s CPU over the sample, "
            f"{activity['processes']} processes). Re-run with --force only if the build is known stuck.")
    result = subprocess.run(['taskkill', '/PID', str(root_pid), '/T', '/F'],
                            capture_output=True, text=True, check=False)
    if result.returncode:
        raise RuntimeError((result.stderr or result.stdout).strip() or 'taskkill failed')
    return {'stopped': True, 'root_pid': root_pid, 'processes': activity['processes'],
            'cpu_seconds': activity['cpu_seconds']}
