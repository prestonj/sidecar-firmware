// mac/shim/dir_posix.cpp - see dir_posix.h
#include "dir_posix.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/stat.h>

void* posix_dir_open(const char* path, int* err) {
  DIR* d = opendir(path);
  *err = d ? 0 : errno;
  return d;
}
bool posix_dir_next(void* h, char* name, unsigned cap, uint64_t* size, bool* dir, time_t* mtime, int* err) {
  DIR* d = (DIR*)h;
  for (;;) {
    errno = 0;
    struct dirent* e = readdir(d);
    if (!e) return *err = errno, false;
    if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
    struct stat st;
    if (fstatat(dirfd(d), e->d_name, &st, 0) != 0) continue;   // gone since the listing
    strncpy(name, e->d_name, cap - 1);
    name[cap - 1] = 0;
    *size = S_ISDIR(st.st_mode) ? 0 : (uint64_t)st.st_size;
    *dir = S_ISDIR(st.st_mode);
    *mtime = st.st_mtime;
    return *err = 0, true;
  }
}
void posix_dir_close(void* h) { closedir((DIR*)h); }
