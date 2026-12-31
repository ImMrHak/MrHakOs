#ifndef PDF_HPP
#define PDF_HPP

#include <stddef.h>
#include <stdint.h>
#include <heap.hpp>

// Reads PDF files and draws their pages (pdf.cpp). Written after ISO 32000. It knows neither
// files nor windows, and treats every document as hostile. It never runs anything a document
// brings along: no JavaScript, no forms that send, no attached programs.

struct Pdf;
struct PdfChar { uint32_t c; int x, y, w, h; };                 // in 1/16 point from the upper left corner of the page
struct PdfLink { int x, y, w, h, page; const char* url; };      // page: -1 none, then url
struct PdfTitle { const char* text; int level, page; };

enum PdfWhy { PDF_OK, PDF_NOT, PDF_DAMAGED, PDF_LOCKED, PDF_UNKNOWN_LOCK, PDF_MEMORY }; // LOCKED: it wants a password, or that one was wrong
Pdf* pdfOpen(const uint8_t* d, size_t n, const char* password, PdfWhy* why); // d has to stay until pdfClose
void pdfClose(Pdf* p);
int pdfPages(Pdf* p);
const char* pdfName(Pdf* p);                                    // its title, "" if it has none
void pdfSize(Pdf* p, int page, int* w, int* h);                 // in 1/16 point, turned as it is shown
// Draws the page onto w * h pixels, 0xFFRRGGBB. `stop` is asked often; true ends it and the result is worth nothing.
// The letters stay valid until the next call; free nothing.
bool pdfDraw(Pdf* p, int page, uint32_t* px, int w, int h, bool (*stop)());
bool pdfRead(Pdf* p, int page, bool (*stop)());                 // only the letters
const PdfChar* pdfChars(Pdf* p, int* n);                        // of the page that was drawn or read last
const PdfLink* pdfLinks(Pdf* p, int page, int* n);
const PdfTitle* pdfTitles(Pdf* p, int* n);                      // the table of contents
int pdfMissing(Pdf* p);                                         // pictures on the last page in a format that is not known

bool pdfGone(Pdf* p);                                           // its reader made a mistake and was closed: nothing more comes

#endif
