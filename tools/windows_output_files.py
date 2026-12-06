"""Reclaim a Windows task directory through handles that prohibit path swaps."""
import ctypes
from ctypes import wintypes
import os
import stat


class FileInformation(ctypes.Structure):
    _fields_ = [('attributes', wintypes.DWORD), ('created', wintypes.FILETIME),
                ('accessed', wintypes.FILETIME), ('written', wintypes.FILETIME),
                ('volume', wintypes.DWORD), ('sizeHigh', wintypes.DWORD),
                ('sizeLow', wintypes.DWORD), ('links', wintypes.DWORD),
                ('indexHigh', wintypes.DWORD), ('indexLow', wintypes.DWORD)]


def reclaim_tree(path, expected):
    kernel = ctypes.WinDLL('kernel32', use_last_error=True)
    kernel.CreateFileW.argtypes = (wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD,
                                  wintypes.LPVOID, wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE)
    kernel.CreateFileW.restype = wintypes.HANDLE
    kernel.GetFileInformationByHandle.argtypes = (wintypes.HANDLE, ctypes.POINTER(FileInformation))
    kernel.SetFileInformationByHandle.argtypes = (wintypes.HANDLE, ctypes.c_int, wintypes.LPVOID, wintypes.DWORD)
    kernel.CloseHandle.argtypes = (wintypes.HANDLE,)
    invalid = ctypes.c_void_p(-1).value

    def dispose(entry, expected_identity, volume=None):
        # OPEN_REPARSE_POINT | BACKUP_SEMANTICS. Omitting FILE_SHARE_DELETE
        # prevents renaming this entry while we descend through it.
        path = str(entry)
        long_path = '\\\\?\\UNC\\' + path[2:] if path.startswith('\\\\') else '\\\\?\\' + path
        handle = kernel.CreateFileW(long_path, 0x10080, 0x3, None, 3, 0x02200000, None)
        if handle == invalid:
            raise ctypes.WinError(ctypes.get_last_error())
        try:
            info = FileInformation()
            if not kernel.GetFileInformationByHandle(handle, ctypes.byref(info)):
                raise ctypes.WinError(ctypes.get_last_error())
            current = entry.lstat()
            if ([current.st_dev, current.st_ino] != expected_identity or
                    info.attributes & stat.FILE_ATTRIBUTE_REPARSE_POINT or
                    volume is not None and info.volume != volume):
                raise ValueError(f'Re-directed or replaced work entry: {entry}')
            if info.attributes & stat.FILE_ATTRIBUTE_DIRECTORY:
                with os.scandir(entry) as entries:
                    children = [entry / child.name for child in entries]
                for child in children:
                    child_identity = child.lstat()
                    dispose(child, [child_identity.st_dev, child_identity.st_ino], info.volume)
            elif info.links != 1 or not stat.S_ISREG(current.st_mode):
                raise ValueError(f'Unexpected shared or special work entry: {entry}')
            flags = wintypes.DWORD(0x13)  # DELETE | POSIX_SEMANTICS | IGNORE_READONLY_ATTRIBUTE
            if not kernel.SetFileInformationByHandle(handle, 21, ctypes.byref(flags), ctypes.sizeof(flags)):
                raise ctypes.WinError(ctypes.get_last_error())
        finally:
            kernel.CloseHandle(handle)

    dispose(path, expected)
