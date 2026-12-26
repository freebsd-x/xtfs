/* SPDX-License-Identifier: MIT
 * The shapes of WinFsp's interface that winfs.c uses, written for its test only: the real header
 * comes with https://github.com/winfsp/winfsp. Not laid out as the real one. */
#include <windows.h>
#define FSP_FSCTL_PRODUCT_FULL_REGKEY "Software\\Fake"
#define FSP_FSCTL_PRODUCT_FILE_NAME "fake"
#define FSP_FSCTL_PRODUCT_FILE_ARCH "x"
#define FSP_FSCTL_DISK_DEVICE_NAME "Fake.Disk"
typedef struct {
    UINT32 FileAttributes, ReparseTag;
    UINT64 AllocationSize, FileSize, CreationTime, LastAccessTime, LastWriteTime, ChangeTime, IndexNumber;
    UINT32 HardLinks, EaSize;
} FSP_FSCTL_FILE_INFO;
typedef struct { FSP_FSCTL_FILE_INFO FileInfo; PWSTR NormalizedName; UINT16 NormalizedNameSize; } FSP_FSCTL_OPEN_FILE_INFO;
typedef struct { UINT64 TotalSize, FreeSize; UINT16 VolumeLabelLength; WCHAR VolumeLabel[32]; } FSP_FSCTL_VOLUME_INFO;
typedef struct { UINT16 Size; FSP_FSCTL_FILE_INFO FileInfo; UINT8 Padding[24]; WCHAR FileNameBuf[]; } FSP_FSCTL_DIR_INFO;
typedef struct {
    UINT16 Version, SectorSize, SectorsPerAllocationUnit, MaxComponentLength;
    UINT32 VolumeSerialNumber, FileInfoTimeout;
    UINT32 CasePreservedNames, UnicodeOnDisk, ReadOnlyVolume, PostCleanupWhenModifiedOnly, UmFileContextIsUserContext2;
    WCHAR FileSystemName[16];
} FSP_FSCTL_VOLUME_PARAMS;
typedef struct { int none; } FSP_FSCTL_TRANSACT_REQ, FSP_FSCTL_TRANSACT_RSP;
typedef struct _FSP_FILE_SYSTEM FSP_FILE_SYSTEM;
typedef NTSTATUS FSP_FILE_SYSTEM_OPERATION_GUARD(FSP_FILE_SYSTEM *, FSP_FSCTL_TRANSACT_REQ *, FSP_FSCTL_TRANSACT_RSP *);
enum { FspCleanupDelete = 1 };
typedef struct {
    NTSTATUS (*GetVolumeInfo)(FSP_FILE_SYSTEM *, FSP_FSCTL_VOLUME_INFO *);
    NTSTATUS (*SetVolumeLabel)(FSP_FILE_SYSTEM *, PWSTR, FSP_FSCTL_VOLUME_INFO *);
    NTSTATUS (*GetSecurityByName)(FSP_FILE_SYSTEM *, PWSTR, PUINT32, PSECURITY_DESCRIPTOR, SIZE_T *);
    NTSTATUS (*Create)(FSP_FILE_SYSTEM *, PWSTR, UINT32, UINT32, UINT32, PSECURITY_DESCRIPTOR, UINT64, PVOID *, FSP_FSCTL_FILE_INFO *);
    NTSTATUS (*Open)(FSP_FILE_SYSTEM *, PWSTR, UINT32, UINT32, PVOID *, FSP_FSCTL_FILE_INFO *);
    NTSTATUS (*Overwrite)(FSP_FILE_SYSTEM *, PVOID, UINT32, BOOLEAN, UINT64, FSP_FSCTL_FILE_INFO *);
    VOID (*Cleanup)(FSP_FILE_SYSTEM *, PVOID, PWSTR, ULONG);
    VOID (*Close)(FSP_FILE_SYSTEM *, PVOID);
    NTSTATUS (*Read)(FSP_FILE_SYSTEM *, PVOID, PVOID, UINT64, ULONG, PULONG);
    NTSTATUS (*Write)(FSP_FILE_SYSTEM *, PVOID, PVOID, UINT64, ULONG, BOOLEAN, BOOLEAN, PULONG, FSP_FSCTL_FILE_INFO *);
    NTSTATUS (*Flush)(FSP_FILE_SYSTEM *, PVOID, FSP_FSCTL_FILE_INFO *);
    NTSTATUS (*GetFileInfo)(FSP_FILE_SYSTEM *, PVOID, FSP_FSCTL_FILE_INFO *);
    NTSTATUS (*SetBasicInfo)(FSP_FILE_SYSTEM *, PVOID, UINT32, UINT64, UINT64, UINT64, UINT64, FSP_FSCTL_FILE_INFO *);
    NTSTATUS (*SetFileSize)(FSP_FILE_SYSTEM *, PVOID, UINT64, BOOLEAN, FSP_FSCTL_FILE_INFO *);
    NTSTATUS (*CanDelete)(FSP_FILE_SYSTEM *, PVOID, PWSTR);
    NTSTATUS (*Rename)(FSP_FILE_SYSTEM *, PVOID, PWSTR, PWSTR, BOOLEAN);
    NTSTATUS (*GetSecurity)(FSP_FILE_SYSTEM *, PVOID, PSECURITY_DESCRIPTOR, SIZE_T *);
    NTSTATUS (*ReadDirectory)(FSP_FILE_SYSTEM *, PVOID, PWSTR, PWSTR, PVOID, ULONG, PULONG);
} FSP_FILE_SYSTEM_INTERFACE;
struct _FSP_FILE_SYSTEM { PVOID UserContext; FSP_FILE_SYSTEM_OPERATION_GUARD *EnterOperation, *LeaveOperation; const FSP_FILE_SYSTEM_INTERFACE *Interface; };
static inline FSP_FSCTL_OPEN_FILE_INFO *FspFileSystemGetOpenFileInfo(FSP_FSCTL_FILE_INFO *i) { return (FSP_FSCTL_OPEN_FILE_INFO *)i; }
static inline void FspFileSystemSetOperationGuard(FSP_FILE_SYSTEM *f, FSP_FILE_SYSTEM_OPERATION_GUARD *e, FSP_FILE_SYSTEM_OPERATION_GUARD *l) { f->EnterOperation = e; f->LeaveOperation = l; }
NTSTATUS FspFileSystemCreate(PWSTR, const FSP_FSCTL_VOLUME_PARAMS *, const FSP_FILE_SYSTEM_INTERFACE *, FSP_FILE_SYSTEM **);
VOID FspFileSystemDelete(FSP_FILE_SYSTEM *);
NTSTATUS FspFileSystemSetMountPoint(FSP_FILE_SYSTEM *, PWSTR);
NTSTATUS FspFileSystemStartDispatcher(FSP_FILE_SYSTEM *, ULONG);
VOID FspFileSystemStopDispatcher(FSP_FILE_SYSTEM *);
BOOLEAN FspFileSystemAcquireDirectoryBuffer(PVOID *, BOOLEAN, NTSTATUS *);
BOOLEAN FspFileSystemFillDirectoryBuffer(PVOID *, FSP_FSCTL_DIR_INFO *, NTSTATUS *);
VOID FspFileSystemReleaseDirectoryBuffer(PVOID *);
VOID FspFileSystemReadDirectoryBuffer(PVOID *, PWSTR, PVOID, ULONG, PULONG);
VOID FspFileSystemDeleteDirectoryBuffer(PVOID *);
