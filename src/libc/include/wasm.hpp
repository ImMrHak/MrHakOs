#ifndef WASM_HPP
#define WASM_HPP

#include <js.hpp>

// WebAssembly for the pages: see wasm.cpp. The classes that scripts see are in dom/4_window.js;
// they reach this through one tool. Everything a page makes here lives until the page goes.
struct WasmStore;
WasmStore*& wasmOf(Vm& vm);                 // where the page keeps it (dom.cpp); null: not used yet
JsV wasmTool(Vm& vm, Args& a);
void wasmMark(Vm& vm, WasmStore* s);
void wasmDestroy(WasmStore*& s);

#endif
