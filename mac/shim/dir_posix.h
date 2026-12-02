// mac/shim/dir_posix.h - a folder's entries through <dirent.h>, for ff_posix.cpp (FatFs's DIR and dirent.h's cannot
// share a file)
#pragma once
#include <stdint.h>
#include <time.h>
void* posix_dir_open(const char* path, int* err);
// the next entry ("." and ".." left out): false at the end (*err 0) or on an error (*err errno)
bool posix_dir_next(void* d, char* name, unsigned cap, uint64_t* size, bool* dir, time_t* mtime, int* err);
void posix_dir_close(void* d);
