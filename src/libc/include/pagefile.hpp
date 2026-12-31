#ifndef PAGEFILE_HPP
#define PAGEFILE_HPP

#include <heap.hpp>

// Files for the browser. Everything is in memory, like all files.
bool pageRead(const char* path, Buffer& out);
bool pageWrite(const char* path, const Buffer& data);
struct PageFile { char name[128]; uint64_t size; int64_t time; };
int pageFolder(const char* dir, PageFile* out, int most); // its files, the newest first
bool pageThere(const char* path);
bool pageSave(const char* dir, const char* path, const Buffer& data); // makes the folder

#endif
