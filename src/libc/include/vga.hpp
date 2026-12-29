#ifndef _LIBC_VGA_H
#define _LIBC_VGA_H

#include <stddef.h>
#include <stdint.h>

// The characters of one terminal and the lines that scrolled off it.
struct Grid {
    int x, y;
    uint32_t attribute;
    bool cursor;
    int viewBack;                       // lines the view is scrolled back
    uint32_t* live;                     // character | fg << 16 | bg << 24
    uint32_t* history;
    int historyLines, historyNext, historyCount;
    int64_t scrolled;                   // lines that ever scrolled off
    int64_t markFrom, markTo;           // selected cells: line * 1024 + column, line counted from the first ever
    bool marked;
    int top, bottom;                    // lines that scroll; bottom 0: all of them
    uint32_t* aside;                    // the text behind a full-screen program
    int asideX, asideY;
};
struct Rect { int x, y, w, h; };
struct Glass { uintptr_t base; uint32_t pitch, height, colour; uint8_t bytes; }; // the framebuffer itself; colour as it wants it

// The text screen: a grid of cells kept in RAM and drawn on a linear
// framebuffer at the panel's own resolution, or on the VGA text buffer when
// there is none. Everything changes the grid; flush() draws what differs.
class Vga {
public:
    explicit Vga(Grid* first);
    // Use a framebuffer. redAt/blueAt: bit positions of those colours.
    void init_fb(uintptr_t addr, uint32_t pitch, uint32_t width, uint32_t height, uint8_t bpp, uint8_t redAt, uint8_t blueAt);

    int columns() const { return cols; }
    int lines() const { return rows; }
    // Several terminals: writing goes to the selected grid, the front one shows.
    bool addGrid(Grid* q);              // false: out of memory
    void removeGrid(Grid* q);
    void select(Grid* q) { g = q; }
    void show(Grid* q) { front = q; repaint(); } // null: none
    void setArea(const Rect& r);        // where the text goes, in pixels
    const Rect& textArea() const { return area; }
    void text(const Rect& r);           // draw the text there again, now
    // While something lies above the text, changes are not drawn on the glass:
    // this is called with the place, to put the picture together again. Or null.
    void (*covered)(const Rect& r);
    bool cellAt(int px, int py, int* col, int* row) const;
    int64_t markAt(int col, int row) const { return (front->scrolled + row - front->viewBack) * 1024 + col; }
    uint32_t markedCell(int64_t mark) const; // 0: no longer there
    Glass glass(uint32_t rgb) const { return {reinterpret_cast<uintptr_t>(base), pitch, height, base ? device(rgb) : 0, bytes}; }
    bool graphical() const { return base != nullptr; }
    uint32_t pixelWidth() const { return width; }
    uint32_t pixelHeight() const { return height; }
    bool zoom(int step);                // larger or smaller letters; 0 = the usual size

    void clear();
    void putChar(uint32_t c);           // a Unicode character, or \n \r \b \t
    void erase(int fromX, int fromY, int toX, int toY); // up to, not including, the end
    // For full-screen programs.
    void region(int top, int bottom) { g->top = top; g->bottom = bottom; }
    void shift(int from, int to, int n);    // move the lines [from, to) down by n; negative: up
    void shiftCells(int n);                 // the rest of the line to the right by n; negative: left
    void lineUp() { if (g->y == g->top) shift(g->top, g->bottom ? g->bottom : rows, 1); else if (g->y) g->y--; dirty = true; }
    void other(bool on);                    // the second screen, which leaves the text alone
    void calm() { other(false); g->top = g->bottom = 0; g->cursor = true; dirty = true; }
    int get_x() const { return g->x; }
    int get_y() const { return g->y; }
    void set_xy(int x, int y);
    void set_color(uint8_t fg, uint8_t bg) { g->attribute = static_cast<uint32_t>(fg) << 16 | static_cast<uint32_t>(bg) << 24; } // 256-colour numbers
    void set_cursor_enabled(bool on) { g->cursor = on; dirty = true; }
    // Look back through lines that scrolled off (positive = further back).
    // Printing returns to the live screen by itself.
    void view(int lines);
    void endView() { if (g->viewBack) { g->viewBack = 0; dirty = true; } }
    int viewed() const { return front ? front->viewBack : 0; }
    int kept() const { return front ? front->historyCount : 0; }

    void flush();
    bool dirty;

    // Drawing for the boot animation, in pixels.
    void fill(int px, int py, int w, int h, uint32_t rgb);
    void pixel(int px, int py, uint32_t rgb);
    void blend(int px, int py, uint32_t rgb, int alpha); // alpha 0-255
    void blit(int px, int py, int w, int h, const uint32_t* from, int stride);
    // A finished picture onto the glass, with the pointer in it at that place. It is drawn
    // into the picture, which must stay as it is until gpuWait(): the graphics card may copy it.
    void send(const Rect& r, uint32_t* from, int stride, int px, int py);
    int letterWidth() const { return cellW; } // of the terminal
    int letterHeight() const { return cellH; }
    void letter(int px, int py, uint32_t c, uint32_t rgb); // one of those, anywhere, into memory
    void repaint();                     // forget what is on the glass
    void setClip(const Rect& r) { clip = r; }
    const Rect& clipped() const { return clip; }
    // Draw into memory (0x00RRGGBB, as large as the screen) instead; null: on the glass.
    void setCanvas(uint32_t* to) { canvas = to; }

    // The mouse pointer. It lies above everything; lift it before drawing.
    void movePointer(int px, int py);
    void lift();
    void drop();
    bool pointerOn;

private:
    volatile uint8_t* base;
    uint32_t pitch, width, height;
    uint8_t bytes, redShift, blueShift;
    int cols, rows;
    int fontIndex, cellW, cellH, scale, originX, originY;
    Rect area, clip;
    uint32_t* canvas;
    Grid *g, *front;
    Grid* grids[8];
    uint32_t* shown;

    int pointerX, pointerY;
    bool pointerDrawn;
    uint32_t under[24 * 38];

    void useFont(int index);
    int usualFont() const;
    bool resize(int newCols, int newRows);
    void scroll();
    const uint32_t* lineAt(const Grid* q, int row) const; // negative: that many lines back
    uint32_t cellNow(const uint32_t* line, int row, int col) const;
    void draw(int col, int row, uint32_t cell);
    uint32_t device(uint32_t rgb) const;
    uint32_t read(int px, int py) const;
};

#endif
