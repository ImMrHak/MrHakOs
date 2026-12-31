#pragma once
#include <stddef.h>
#include <stdint.h>

// Letters that are too many for the system to carry: Chinese, Japanese, Korean, and emoji.
// Two fonts are fetched once if the user wants them (src/desktop/more_letters.cpp); this reads
// them. A font may be damaged or made to do harm, so nothing in it is believed.
enum { LETTERS_EAST, LETTERS_EMOJI, LETTER_FONTS };
void lettersUse(int font, const uint8_t* d, size_t n);  // it has to stay; null: none
extern bool g_lettersMissed;                            // one of them was wanted, and is not there

int letterAdvance(uint32_t c);                          // in 1/256 of the size; -1: not in these fonts
typedef void (*LetterContour)(void* to, int n, const int* x, const int* y, const bool* on); // in 1/256 of the size, y upwards
bool letterOutline(uint32_t c, LetterContour draw, void* to);
uint32_t* letterPicture(uint32_t c, int size);          // size x size dots 0xAARRGGBB, for kfree; null: none
inline bool isFlagHalf(uint32_t c) { return c >= 0x1F1E6 && c <= 0x1F1FF; }
inline uint32_t flagOf(uint32_t a, uint32_t b) { return 0x200000 | (a - 0x1F1E6) << 5 | (b - 0x1F1E6); } // two halves as one letter

bool hasPicture(uint32_t c);
inline uint32_t inColour(uint32_t c) { return 0x400000 | c; } // a sign that is also a letter, such as a heart: as a picture

// Where the fonts come from: the kernel, or its call for the closed program.
uint32_t lettersVersion();                              // 0: nothing there; another number: look again
bool lettersData(int font, const uint8_t** d, size_t* n);
void lettersAsk();                                      // asks the user, once
