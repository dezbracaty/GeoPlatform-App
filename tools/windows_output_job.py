"""A Windows Job Object fences every descendant of the registered task."""
import ctypes
from ctypes import wintypes


class BasicLimits(ctypes.Structure):
    _fields_ = [('processTime', ctypes.c_longlong), ('jobTime', ctypes.c_longlong),
                ('flags', wintypes.DWORD), ('minWorkingSet', ctypes.c_size_t),
                ('maxWorkingSet', ctypes.c_size_t), ('processLimit', wintypes.DWORD),
                ('affinity', ctypes.c_size_t), ('priority', wintypes.DWORD),
                ('scheduling', wintypes.DWORD)]


class Limits(ctypes.Structure):
    _fields_ = [('basic', BasicLimits), ('ioCounters', ctypes.c_ulonglong * 6),
                ('memoryLimits', ctypes.c_size_t * 4)]


class Accounting(ctypes.Structure):
    _fields_ = [('times', ctypes.c_longlong * 4), ('pageFaults', wintypes.DWORD),
                ('processes', wintypes.DWORD), ('active', wintypes.DWORD),
                ('terminated', wintypes.DWORD)]


def kernel_api():
    kernel = ctypes.WinDLL('kernel32', use_last_error=True)
    kernel.CreateJobObjectW.argtypes = (wintypes.LPVOID, wintypes.LPCWSTR)
    kernel.CreateJobObjectW.restype = wintypes.HANDLE
    kernel.OpenJobObjectW.argtypes = (wintypes.DWORD, wintypes.BOOL, wintypes.LPCWSTR)
    kernel.OpenJobObjectW.restype = wintypes.HANDLE
    kernel.SetInformationJobObject.argtypes = (wintypes.HANDLE, ctypes.c_int, wintypes.LPVOID, wintypes.DWORD)
    kernel.QueryInformationJobObject.argtypes = (wintypes.HANDLE, ctypes.c_int, wintypes.LPVOID,
                                                  wintypes.DWORD, wintypes.LPVOID)
    kernel.AssignProcessToJobObject.argtypes = (wintypes.HANDLE, wintypes.HANDLE)
    kernel.TerminateJobObject.argtypes = (wintypes.HANDLE, wintypes.UINT)
    kernel.CloseHandle.argtypes = (wintypes.HANDLE,)
    return kernel


def count_active(kernel, handle):
    value = Accounting()
    if not kernel.QueryInformationJobObject(handle, 1, ctypes.byref(value), ctypes.sizeof(value), None):
        raise ctypes.WinError(ctypes.get_last_error())
    return value.active


def active_job(name):
    kernel = kernel_api()
    handle = kernel.OpenJobObjectW(4, False, name)  # JOB_OBJECT_QUERY
    if not handle:
        error = ctypes.get_last_error()
        if error == 2:
            return 0
        raise ctypes.WinError(error)
    try:
        return count_active(kernel, handle)
    finally:
        kernel.CloseHandle(handle)


class TaskJob:
    def __init__(self, name):
        self.kernel = kernel_api()
        self.name = name
        self.handle = None

    def __enter__(self):
        ctypes.set_last_error(0)
        handle = self.kernel.CreateJobObjectW(None, self.name)
        error = ctypes.get_last_error()
        if not handle:
            raise ctypes.WinError(error)
        limits = Limits()
        limits.basic.flags = 0x2000  # JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
        if error == 183 or not self.kernel.SetInformationJobObject(handle, 9, ctypes.byref(limits),
                                                                   ctypes.sizeof(limits)):
            failure = ctypes.WinError(error if error == 183 else ctypes.get_last_error())
            self.kernel.CloseHandle(handle)
            raise failure
        self.handle = handle
        return self

    def admit(self, child):
        # The child blocks on this pipe before loading any job inputs. If this
        # owner dies before assignment, EOF prevents the child from starting.
        try:
            if not self.kernel.AssignProcessToJobObject(self.handle, int(child._handle)):
                raise ctypes.WinError(ctypes.get_last_error())
            child.stdin.write(b'1')
            child.stdin.flush()
        finally:
            child.stdin.close()

    def terminate(self):
        if not self.kernel.TerminateJobObject(self.handle, 1):
            raise ctypes.WinError(ctypes.get_last_error())

    def active(self):
        return count_active(self.kernel, self.handle)

    def __exit__(self, *_):
        self.kernel.CloseHandle(self.handle)
