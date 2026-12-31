#ifndef JS_TEXT_HPP
#define JS_TEXT_HPP

#include <js.hpp>

// Between js_regex.cpp and js_text.cpp.
enum : uint8_t { RF_GLOBAL = 1, RF_ICASE = 2, RF_LINES = 4, RF_ALL = 8, RF_UNICODE = 16, RF_STICKY = 32, RF_INDICES = 64 };
uint32_t jsLower(uint32_t c);
uint32_t jsUpper(uint32_t c);
bool jsBlank(uint32_t c);
JsV jsRegex(Vm& vm, Str* text, Str* flags);
uint8_t jsRegexFlags(Obj* o);
int jsRegexGroups(Obj* o);          // with the whole match as number 0
bool jsRegexFind(Vm& vm, Obj* o, const Str* s, uint32_t from, bool sticky, int32_t* found);
JsV jsRegexNames(Vm& vm, Obj* o, JsV* values);
JsV jsRegexExec(Vm& vm, JsV re, Str* s);

#endif
