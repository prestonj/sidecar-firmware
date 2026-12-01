// mac/shim/ff_posix.cpp - see fatfs/ff.h. Paths "SD:/..." map into the card folder (shim_card_dir, set by rec_mac.cpp
// to sidecar-mac's --card); any other drive is not ready.
#include "fatfs/ff.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>
#include <string>
#include "dir_posix.h"

std::string shim_card_dir;   // the card folder (shim_mac.cpp sets it)

namespace {
bool map(const TCHAR* p, std::string* out) {
  if (strncmp(p, "SD:", 3) != 0) return false;
  *out = shim_card_dir + (p[3] == '/' || !p[3] ? "" : "/") + (p + 3);
  return true;
}
FRESULT from_errno(int e) {
  switch (e) {
    case ENOENT: return FR_NO_FILE;
    case ENOTDIR: return FR_NO_PATH;
    case EEXIST: return FR_EXIST;
    case EACCES: case EPERM: case ENOTEMPTY: return FR_DENIED;
    case EROFS: return FR_WRITE_PROTECTED;
    case EMFILE: case ENFILE: return FR_TOO_MANY_OPEN_FILES;
    default: return FR_DISK_ERR;
  }
}
// a missing parent folder is FatFs's FR_NO_PATH, a missing file FR_NO_FILE
FRESULT missing(const std::string& p) {
  std::string d = p.substr(0, p.find_last_of('/'));
  struct stat st;
  return d.empty() || stat(d.c_str(), &st) == 0 ? FR_NO_FILE : FR_NO_PATH;
}
void fat_time(time_t t, WORD* date, WORD* tm) {
  struct tm l;
  localtime_r(&t, &l);
  *date = (WORD)(((l.tm_year - 80) << 9) | ((l.tm_mon + 1) << 5) | l.tm_mday);
  *tm = (WORD)((l.tm_hour << 11) | (l.tm_min << 5) | (l.tm_sec / 2));
}
}  // namespace

FRESULT f_open(FIL* fp, const TCHAR* path, BYTE mode) {
  std::string p;
  fp->fd = -1;
  if (!map(path, &p)) return FR_NOT_READY;
  int fl = (mode & FA_READ) && (mode & FA_WRITE) ? O_RDWR : (mode & FA_WRITE) ? O_WRONLY : O_RDONLY;
  if (mode & FA_CREATE_ALWAYS) fl |= O_CREAT | O_TRUNC;
  else if (mode & FA_CREATE_NEW) fl |= O_CREAT | O_EXCL;
  else if (mode & FA_OPEN_ALWAYS) fl |= O_CREAT;
  int fd = open(p.c_str(), fl | O_CLOEXEC, 0644);
  if (fd < 0) return errno == ENOENT ? missing(p) : from_errno(errno);
  if ((mode & FA_OPEN_APPEND) == FA_OPEN_APPEND) lseek(fd, 0, SEEK_END);
  fp->fd = fd;
  return FR_OK;
}
FRESULT f_close(FIL* fp) {
  if (fp->fd < 0) return FR_INVALID_OBJECT;
  int r = close(fp->fd);
  fp->fd = -1;
  return r == 0 ? FR_OK : FR_DISK_ERR;
}
FRESULT f_read(FIL* fp, void* buff, UINT btr, UINT* br) {
  UINT d = 0;
  while (d < btr) {
    ssize_t k = read(fp->fd, (char*)buff + d, btr - d);
    if (k < 0 && errno == EINTR) continue;
    if (k < 0) return *br = d, FR_DISK_ERR;
    if (k == 0) break;
    d += (UINT)k;
  }
  return *br = d, FR_OK;
}
FRESULT f_write(FIL* fp, const void* buff, UINT btw, UINT* bw) {
  UINT d = 0;
  while (d < btw) {
    ssize_t k = write(fp->fd, (const char*)buff + d, btw - d);
    if (k < 0 && errno == EINTR) continue;
    if (k <= 0) return *bw = d, FR_DISK_ERR;   // (a full disk: fewer bytes, as FatFs reports it)
    d += (UINT)k;
  }
  return *bw = d, FR_OK;
}
FRESULT f_lseek(FIL* fp, FSIZE_t ofs) { return lseek(fp->fd, (off_t)ofs, SEEK_SET) == (off_t)ofs ? FR_OK : FR_DISK_ERR; }
FRESULT f_truncate(FIL* fp) {
  off_t at = lseek(fp->fd, 0, SEEK_CUR);
  return at >= 0 && ftruncate(fp->fd, at) == 0 ? FR_OK : FR_DISK_ERR;
}
FRESULT f_sync(FIL* fp) { return fsync(fp->fd) == 0 ? FR_OK : FR_DISK_ERR; }
FSIZE_t f_tell(FIL* fp) {
  off_t at = lseek(fp->fd, 0, SEEK_CUR);
  return at < 0 ? 0 : (FSIZE_t)at;
}
FRESULT f_opendir(DIR* dp, const TCHAR* path) {
  std::string p;
  dp->h = nullptr;
  if (!map(path, &p)) return FR_NOT_READY;
  int e;
  dp->h = posix_dir_open(p.c_str(), &e);
  return dp->h ? FR_OK : e == ENOENT || e == ENOTDIR ? FR_NO_PATH : from_errno(e);
}
FRESULT f_closedir(DIR* dp) {
  if (dp->h) posix_dir_close(dp->h);
  dp->h = nullptr;
  return FR_OK;
}
FRESULT f_readdir(DIR* dp, FILINFO* fno) {
  uint64_t size;
  bool dir;
  time_t mt;
  int e;
  memset(fno, 0, sizeof *fno);
  if (!posix_dir_next(dp->h, fno->fname, sizeof fno->fname, &size, &dir, &mt, &e)) return e ? FR_DISK_ERR : FR_OK;   // fname "": the end
  fno->fsize = size;
  fno->fattrib = dir ? AM_DIR : AM_ARC;
  fat_time(mt, &fno->fdate, &fno->ftime);
  return FR_OK;
}
FRESULT f_mkdir(const TCHAR* path) {
  std::string p;
  if (!map(path, &p)) return FR_NOT_READY;
  if (mkdir(p.c_str(), 0755) == 0) return FR_OK;
  return errno == ENOENT ? FR_NO_PATH : from_errno(errno);
}
FRESULT f_unlink(const TCHAR* path) {   // a file, or an empty folder (FatFs's f_unlink takes both)
  std::string p;
  if (!map(path, &p)) return FR_NOT_READY;
  if (remove(p.c_str()) == 0) return FR_OK;
  return errno == ENOENT ? missing(p) : from_errno(errno);
}
FRESULT f_getfree(const TCHAR* path, DWORD* nclst, FATFS** fatfs) {
  static FATFS fs;
  std::string p;
  if (!map(path, &p)) return FR_NOT_READY;
  struct statvfs s;
  if (statvfs(shim_card_dir.c_str(), &s) != 0) return FR_DISK_ERR;
  const uint64_t cl = 64 * 512;   // 32 KB clusters: n_fatent stays in 32 bits up to 128 TB
  fs.csize = 64;
  fs.n_fatent = (DWORD)((uint64_t)s.f_blocks * s.f_frsize / cl + 2);
  *nclst = (DWORD)((uint64_t)s.f_bavail * s.f_frsize / cl);
  *fatfs = &fs;
  return FR_OK;
}
