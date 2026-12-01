// mac/shim/fatfs/ff.h - the part of FatFs's API rec_pi.cpp uses, over the Mac's files (ff_posix.cpp). "SD:/x" is the
// card folder's x (sidecar-mac --card); the Pi's other volumes ("USB:" ...) are never mounted on the Mac. No f_expand
// (FF_USE_EXPAND 0): the recorder then reserves no space up front, as on a Pi tree built without it (rec_pi.cpp).
#pragma once
#include <stdint.h>
typedef unsigned UINT;
typedef uint8_t BYTE;
typedef uint16_t WORD;
typedef uint32_t DWORD;
typedef uint64_t FSIZE_t;
typedef char TCHAR;
#define FF_MAX_SS 512
#define FF_USE_EXPAND 0
typedef enum {
  FR_OK = 0, FR_DISK_ERR, FR_INT_ERR, FR_NOT_READY, FR_NO_FILE, FR_NO_PATH, FR_INVALID_NAME, FR_DENIED, FR_EXIST,
  FR_INVALID_OBJECT, FR_WRITE_PROTECTED, FR_INVALID_DRIVE, FR_NOT_ENABLED, FR_NO_FILESYSTEM, FR_MKFS_ABORTED,
  FR_TIMEOUT, FR_LOCKED, FR_NOT_ENOUGH_CORE, FR_TOO_MANY_OPEN_FILES, FR_INVALID_PARAMETER
} FRESULT;
#define FA_READ 0x01
#define FA_WRITE 0x02
#define FA_OPEN_EXISTING 0x00
#define FA_CREATE_NEW 0x04
#define FA_CREATE_ALWAYS 0x08
#define FA_OPEN_ALWAYS 0x10
#define FA_OPEN_APPEND 0x30
#define AM_RDO 0x01
#define AM_HID 0x02
#define AM_DIR 0x10
#define AM_ARC 0x20
typedef struct { int fd; } FIL;
typedef struct { void* h; } DIR;
typedef struct { FSIZE_t fsize; WORD fdate, ftime; BYTE fattrib; char fname[256]; } FILINFO;
typedef struct { WORD csize; DWORD n_fatent; } FATFS;   // clusters of csize 512-byte sectors (f_getfree's figures)
FRESULT f_open(FIL* fp, const TCHAR* path, BYTE mode);
FRESULT f_close(FIL* fp);
FRESULT f_read(FIL* fp, void* buff, UINT btr, UINT* br);
FRESULT f_write(FIL* fp, const void* buff, UINT btw, UINT* bw);
FRESULT f_lseek(FIL* fp, FSIZE_t ofs);
FRESULT f_truncate(FIL* fp);
FRESULT f_sync(FIL* fp);
FSIZE_t f_tell(FIL* fp);
FRESULT f_opendir(DIR* dp, const TCHAR* path);
FRESULT f_closedir(DIR* dp);
FRESULT f_readdir(DIR* dp, FILINFO* fno);
FRESULT f_mkdir(const TCHAR* path);
FRESULT f_unlink(const TCHAR* path);
FRESULT f_getfree(const TCHAR* path, DWORD* nclst, FATFS** fatfs);
