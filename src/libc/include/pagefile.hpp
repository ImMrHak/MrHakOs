#ifndef PAGEFILE_HPP
#define PAGEFILE_HPP

#include <heap.hpp>

// Files for the browser. Everything is in memory, like all files.
bool pageRead(const char* path, Buffer& out);
bool pageWrite(const char* path, const Buffer& data);
bool pageSave(const char* dir, const char* path, const Buffer& data); // makes the folder

#endif
