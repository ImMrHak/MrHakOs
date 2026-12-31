# JavaScript engine

From the text of a script to its result: `js_parse` makes a tree, `js_compile` makes bytecode of it, `js_vm` runs that.

**Start reading at** `js.hpp`, then `js_parse.cpp`.

| File | What it does |
|---|---|
| `js_parse.cpp` | Text to a tree |
| `js_compile.cpp` | The tree to bytecode |
| `js_vm.cpp` | Runs it: values, objects, memory |
| `js_lib.cpp` | Object, Array, Map, JSON, Proxy and more |
| `js_num.cpp` | Numbers and Math |
| `js_text.cpp`, `js_regex.cpp` | Strings and regular expressions |
| `js_async.cpp` | Promises, generators, modules |
| `js_data.cpp` | Date, typed arrays, Intl |

## Good to know

The language is ECMAScript 2024: [tc39.es/ecma262](https://tc39.es/ecma262/). These files use floating point, which the rest of the kernel may not.

---
[All folders](../../README.md) · [Architecture](../../../docs/ARCHITECTURE.md)
