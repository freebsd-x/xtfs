/* SPDX-License-Identifier: MIT
 * As much of Windows as winfs.c needs, to test it elsewhere (winfstest.c). Not for real use. */
#ifndef FAKE_WINDOWS_H
#define FAKE_WINDOWS_H
#include <stddef.h>
#include <stdint.h>
#include <string.h>
typedef void VOID, *PVOID, *HANDLE, *HMODULE;
typedef wchar_t WCHAR, *PWSTR, *LPWSTR;      /* (-fshort-wchar) */
typedef uint8_t UINT8, BOOLEAN;
typedef uint16_t UINT16;
typedef uint32_t UINT32, *PUINT32, DWORD, ULONG, *PULONG;
typedef uint64_t UINT64, ULONGLONG;
typedef size_t SIZE_T;
typedef int32_t NTSTATUS, LONG;
typedef int BOOL;
typedef void *PSECURITY_DESCRIPTOR;
typedef int CRITICAL_SECTION;
#define NT_SUCCESS(s) ((s) >= 0)
#define S(x) ((NTSTATUS)x)
#define STATUS_SUCCESS S(0)
#define STATUS_BUFFER_OVERFLOW S(0x80000005)
#define STATUS_INVALID_PARAMETER S(0xC000000D)
#define STATUS_END_OF_FILE S(0xC0000011)
#define STATUS_ACCESS_DENIED S(0xC0000022)
#define STATUS_OBJECT_NAME_INVALID S(0xC0000033)
#define STATUS_OBJECT_NAME_NOT_FOUND S(0xC0000034)
#define STATUS_OBJECT_NAME_COLLISION S(0xC0000035)
#define STATUS_OBJECT_PATH_NOT_FOUND S(0xC000003A)
#define STATUS_DISK_FULL S(0xC000007F)
#define STATUS_INSUFFICIENT_RESOURCES S(0xC000009A)
#define STATUS_MEDIA_WRITE_PROTECTED S(0xC00000A2)
#define STATUS_FILE_IS_A_DIRECTORY S(0xC00000BA)
#define STATUS_DIRECTORY_NOT_EMPTY S(0xC0000101)
#define STATUS_FILE_CORRUPT_ERROR S(0xC0000102)
#define STATUS_NOT_A_DIRECTORY S(0xC0000103)
#define STATUS_IO_DEVICE_ERROR S(0xC0000185)
#define STATUS_FILE_TOO_LARGE S(0xC0000904)
#define FILE_ATTRIBUTE_READONLY 1u
#define FILE_ATTRIBUTE_HIDDEN 2u
#define FILE_ATTRIBUTE_SYSTEM 4u
#define FILE_ATTRIBUTE_DIRECTORY 0x10u
#define FILE_ATTRIBUTE_NORMAL 0x80u
#define INVALID_FILE_ATTRIBUTES 0xFFFFFFFFu
#define FILE_DIRECTORY_FILE 1u
#define MAX_PATH 260
#define CP_UTF8 65001
#define WAIT_TIMEOUT 258u
#define HKEY_LOCAL_MACHINE ((HANDLE)1)
#define RRF_RT_REG_SZ 2
#define LOAD_WITH_ALTERED_SEARCH_PATH 8
LPWSTR CharUpperW(LPWSTR c);
#define WC_ERR_INVALID_CHARS 0x80u
#define ERROR_ACCESS_DENIED 5u
int WideCharToMultiByte(unsigned cp, DWORD flags, const wchar_t *s, int len, char *to, int room, const char *d, BOOL *used);
int MultiByteToWideChar(unsigned cp, DWORD flags, const char *s, int len, wchar_t *to, int room);
ULONGLONG GetTickCount64(void);
DWORD GetLogicalDrives(void);
DWORD WaitForSingleObject(HANDLE h, DWORD ms);
LONG RegGetValueW(HANDLE k, const wchar_t *sub, const wchar_t *name, DWORD flags, DWORD *type, void *to, DWORD *size);
HMODULE LoadLibraryExW(const wchar_t *path, HANDLE h, DWORD flags);
void *GetProcAddress(HMODULE m, const char *name);
#define LocalFree(p) free(p)
#define InitializeCriticalSection(l) (*(l) = 0)
#define EnterCriticalSection(l) (++*(l))
#define LeaveCriticalSection(l) (--*(l))
#endif
