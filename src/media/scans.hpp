#pragma once
#include <heap.hpp>
#include <page.hpp>

// Formats in which scanners put pictures into PDF documents. All of them read data from
// strangers, inside the closed program on 64-bit systems.

// Fax, groups 3 and 4 (pdf.cpp): rows of bits. k: below 0 group 4, 0 and above as in PDF. rows 0: until the end.
void faxRows(const uint8_t* d, size_t n, int k, int columns, int rows, bool align, bool blackIs1, Buffer& out);
// JBIG2 (jbig2.cpp): rows of bits, white is 1. shared: symbols that several pages use.
bool jbig2(const uint8_t* shared, size_t sharedLen, const uint8_t* d, size_t n, int w, int h, Buffer& out);
// JPEG 2000 (jpeg2000.cpp): n values of 8 bits for each dot. asStored: numbers of a table, not to be spread to 0..255.
struct Samples { int w, h, n, kind; uint8_t* px; }; // kind: the colours that the file names: 16 sRGB, 17 grey, 18 YCC, 12 CMYK, 0 nothing
bool jpeg2000(const uint8_t* d, size_t n, bool asStored, Samples& out);
