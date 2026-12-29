# yC - C-like toy language

yC is a toy programming language, similar to C. It features static typing, functions, structs, pointers and flow control. It's primary compilation target is WebAssembly (through WebAssembly text format), but in the future I'm planning to add support for other native architectures.
Both parser and lexer are hand-written, and the compiler is written in C (not self-hosted yet). The language is still in early development, so expect bugs, missing features and often changing syntax.

## Features

A (bit bigger) list of features that yC currently supports:

- **Hand-written Lexer** - tokenizes the input source code
- **Hand-written Parser** - Pratt-parser that generates the WAT output directly (without an AST intermidiate) in a single pass. In some cases temporary in-memory buffers are utilized if it's impossible to generate the code directly due to specific WASM rules (like necessity to declare all locals at the start of the function etc.). 
- **Static typing** - yC is a statically typed language, meaning that types are checked at compile time. Current primitive types are: i8, i16, i32, i64, f32, f64, bool, void (only as a return type for functions), char. Language also supports user-defined types (struct) and pointers, as well as implicit and explicit type casting.
- **Functions** - can be defined and called with parameters
- **Pointers** - variables that store the memory address of another variable. To declare a pointer, use the `*` symbol before the variable name. To dereference a pointer, use the `*` symbol before the pointer variable name. To get the address of a variable, use the `&` symbol before the variable name. There is also support for `->` operator which is a shortcut for dereferncing a struct pointer and accessing it's field at the same time (ex. `obj->a` is the same as `(*obj).a`).
- **Flow control** - if/else if/else statements, for and while loops, and (&&) opertion, or (||) operation, not (!) operation, comparison operators (==, !=, <, >, <=, >=)
- **Structs** - user-defined types that can contain multiple fields and functions. Structs as function parameters currently are supported to be passed by a value (utilizing similar copy mechanism C uses), or by a pointer.
- **Arrays** - Zig-like arrays, with compile known size inlined in the type, whose elements are accessible through pointer arithmetic, ex. `*(p + 1)` or bracket notation `p[1]`. All string literals are arrays. They can be implicitly or explicitly converted to a runtime slice or a pointer.
- **Slices** - Zig-like slices, special kind of struct which holds a pointer and some size. Arrays can be converted to slices and passed around via function arguments. It's the only struct (*currently*) that can be materialized to a scalar (i64). Can be implicitly or explicitly converted to a pointer.
- **Shadow stack** - stack implemented in WebAssembly linear memory, used for storing variables. By default, all function-local primitive type variables are always declared as wasm locals, meaning they can't be addressed. To be able to address a variable, a `mem` prefix can be used, which forces a variable to live on the shadow stack instead. This is done purely because of the single-pass nature of the compiler. Currently, the allocated memory for shadow stack is 4kb and is not configurable. In the future I plan to add support for specifying the size of the shadow stack on compilation time.
- **Variable hoisting** - variables can be declared anywhere in the scope, but they will be always hoisted to the top of the running function. This is done due to necessity because WebAssembly local variables must be declared at the top of the function. Compiler should disallow using variables declared in an inner scope (like if statement) in an outer scope, but that's not fully implemented yet and trying to use such variable might result in undefined behavior.

## Prerequisites

- [Clang](https://releases.llvm.org/download.html) (or other C compiler)
- [CMake](https://cmake.org/download/)
- [Rust](https://www.rust-lang.org/tools/install) for compiling the wasmtime runtime (used to compile wat to wasm)
- [Node.js](https://nodejs.org/en/download) for running the WebAssembly output in a Node.js environment (used by current REPL)

## Building

Build as any other C project with CMake:

```bash
cmake -S . -B build
cmake --build build
```

Or if you're using Zed editor use the prepared cmake configure and build tasks.

## Running

To run the provided REPL, use the following command:

```bash
./build/app
```

Currently REPL requires a full fledged main function with every instruction, so it's easier to write the code in the `main.yc` file and compile it by typing 'l' and Enter in the repl input.

To run the compiler on a source file, use the following command (where <source_file> is a path to the file ending with .yc extension):

```bash
./build/app <path_to_source_file>
```

This will create a .wat and .wasm files in the same directory as source file on successful compilation.

## Running snake example

Snake example is contained in the *examples/snake* directory. To run it, first you need to compile the `snake.yc` file using the command above, then install an `http-server` node package **globally** and run the following command in the *examples/snake* directory:

```bash
http-server -c-1 .
```

Then open the `http://localhost:8080` in your browser and you should see the snake game running.

## Example code

```c
import "core" {
    fun<(i32)> puti;
    fun<(i8)> putc;
}

struct point_t {
    i32 x;
    i64 y;

    fun print {
        puti(self->x);
        puti(self->y);
    }
};

fun<(i8[] slice)> print_slice {
    for(i32 i = 0; i < slice.len; i++) {
        putc(slice[i]);
    }
}

fun main {
    bool is_valid = true;
    point_t p;

    i8[] text_slice = "Hello World!";
    print_slice(text_slice);
    
    p.y = 20;

    if(is_valid) {
        p.x -= p.y++;
    } else {
        p.x = 15;
    }
    
    p.print();
}
```

## Roadmap

- Add better error handling and reporting
- Add support for unsigned integer types (u8, u16, u32, u64)
- Add support for function pointers
- Add support for constructors/destructors for structs (C++ like)
- Add support for file includes and function exports
- Add unit tests for the compiler
- Refactor compilation process to output wasm binary directly
- Add a standard library
- Self-hosting

## References

- [Crafting Interpreters](https://craftinginterpreters.com) - A great book on building your first programming language, teaches all the basic and advanced concepts of programming languages and compilers. Nearly the entire core of the parser implementation is inspiried from this book alone.
- [TinyCC](https://bellard.org/tcc/tcc-doc.html) - A small C compiler, used as a reference for the yC language syntax and semantics.
- [WebAssembly](https://webassembly.org/) - The compilation target of yC, a binary format for the web.
- [WebAssembly MDN Documentation](https://developer.mozilla.org/en-US/docs/WebAssembly) - A great resource for learning about WebAssembly and its features.
- [WebAssembly Specification](https://webassembly.github.io/spec/core/index.html) - Official WebAssembly specification.

## Images

[Snake example 0](examples/snake/screenshot0.png)
[Snake example 1](examples/snake/screenshot1.png)
