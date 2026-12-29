#include "compiler.h"
#include "debug.h"
#include "lexer.h"

#include <ctype.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define SLICE_STRUCT_IDX 255
#define BUFFER_SIZE 1024 * 1024

typedef struct {
    token_t current;
    token_t previous;

    bool had_error;
} parser_t;

// 32-bit layout for type
// [0..5] - enum type
// [6] - pointer flag
// [7] - absolute flag - frame_index is absolute instead of relative to current
// frame pointer
// [8-31] - data (TYPE_STRUCT, TYPE_FUN - index, other - unspecified)

typedef enum : unsigned long long {
    TYPE_UNKNOWN = 0,
    TYPE_VOID,
    TYPE_BOOL,
    TYPE_I8,
    TYPE_I16,
    TYPE_I32,
    TYPE_I64,
    TYPE_F32,
    TYPE_F64,
    TYPE_STRUCT,
    TYPE_FUN,

    TYPE_ARRAY_FLAG = 0b01000000,
    TYPE_POINTER_FLAG = 0b10000000,

    TYPE_BASE_MASK = 0b00111111,
    TYPE_DATA_MASK = 0xFFFFFF00,

    TYPE_EXTRA_DATA_MASK = 0xFFFFFFFF00000000
} type_e;

typedef enum {
    SFLAG_NONE = 0,
    SFLAG_ABSOLUTE = 1 << 0,
    SFLAG_MEM = 1 << 1,
    SFLAG_PARAM = 1 << 2,
    SFLAG_LAZY = 1 << 3
} symflag_e;

typedef struct {
    int32_t ptr;
    int len;
} slice_t;

typedef union {
    int8_t i8;
    int16_t i16;
    int32_t i32;
    int64_t i64;
    float f32;
    double f64;
    void *ptr;
    slice_t slice;
} const_u;

typedef struct {
    token_t name;
    type_e type;

    symflag_e flags;
    int payload; // address for absolute, frame index for mem (not absolute)

    int depth;
} sym_t;

typedef struct {
    token_t name;
    type_e type;

    int offset;
} fielddef_t;

typedef struct structdef_t {
    token_t name;
    int size;

    fielddef_t *fields;
    int field_count;

    struct structdef_t *base;
} structdef_t;

typedef struct {
    type_e *params;
    int param_count;

    type_e return_type;
} funtype_t;

typedef struct {
    token_t name;
    funtype_t *type;

    bool is_imported;
} fundef_t;

typedef enum {
    VTYPE_UNKNOWN = 0,
    VTYPE_CONST = 0b0001,
    VTYPE_SYM = 0b0010,
    VTYPE_STACK = 0b0100,
    VTYPE_LVALUE = 0b1000,
    VTYPE_FIELD = 0b10000,

    VTYPE_STORAGE = VTYPE_CONST | VTYPE_SYM | VTYPE_STACK
} stackvtype_e;

typedef struct stackv_t {
    stackvtype_e type;
    type_e ctype;

    int offset;

    union {
        const_u c;
        sym_t *sym;
    } as;
} stackv_t;

typedef enum {
    CTYPE_UNKNOWN = 0,
    CTYPE_CONST = 1 << 0,
    CTYPE_UNINITIALIZED = 1 << 1,
    CTYPE_LAZY = 1 << 2
} consttype_e;

typedef struct {
    type_e type;
    consttype_e ctype;

    int offset;

    union {
        const_u c;
        const char *string;
        stackv_t vlazy;
    } as;
} const_t;

typedef struct {
    int offset;
    sym_t *sym;
} fixup_t;

typedef struct {
    char *buffer;
    char *current;

    stackv_t stack[256];
    int stack_count;

    sym_t syms[256];
    int sym_count;

    structdef_t structdefs[256];
    int structdef_count;

    fundef_t fundefs[256];
    int fundef_count;

    funtype_t funtypes[256];
    int funtype_count;

    const_t consts[256];
    int const_count;

    fixup_t fixups[256];
    int fixup_count;

    int data_offset;
    sym_t *frame_ptr;
    int sstack_count;
    int sstack_atleast;

    int scope_depth;
    int loop_counter;
    int return_idx;
    bool no_op;
    bool used_fp;
    bool wrote_default_memory;
} compiler_t;

typedef enum {
    PREC_NONE,
    PREC_ASSIGNMENT, // =
    PREC_AND,        // &&
    PREC_BITWISE,    // & | ^
    PREC_EQUALITY,   // ==
    PREC_COMPARISON, // < > <= >=
    PREC_TERM,       // + -
    PREC_FACTOR,     // * /
    PREC_UNARY,      // - &
    PREC_ACCESS,     // . -> (field access), ++ (postfix)
    PREC_CALL,       // ()
} prec_e;

typedef void (*parsefn_t)();

typedef struct {
    parsefn_t prefix;
    parsefn_t infix;
    prec_e precedence;
} parserule_t;

parser_t parser;
compiler_t compiler;
type_e temp_type[256];
bool temp_bool[256];
token_t temp_token[256];
char temp_buffer[256];
bool last_funtype_named = false;

static parserule_t *get_rule(tokentype_e type);
static void declaration();
static void expression(prec_e precedence);
static void expression_statement();
static bool cast_const(const_u *self, type_e from, type_e to);
static bool write_convert(type_e from, type_e to);

static void compiler_init() {
    compiler.frame_ptr = compiler.syms;

    compiler.buffer = malloc(BUFFER_SIZE);
    compiler.current = compiler.buffer;
    compiler.sym_count = 0;
    compiler.stack_count = 0;
    compiler.scope_depth = 0;
    compiler.no_op = false;
    compiler.used_fp = false;
    compiler.wrote_default_memory = false;

    compiler.const_count = 0;
    compiler.data_offset = 0;
    compiler.loop_counter = 0;
    compiler.sstack_count = 0;
    compiler.fixup_count = 0;
    compiler.return_idx = -1;

    compiler.structdef_count = 0;
    compiler.funtype_count = 0;
    compiler.fundef_count = 0;
}

static void compiler_free() {
    if (compiler.buffer != NULL)
        free(compiler.buffer);
}

static void error(const char *message) {
    fprintf(stderr, "[line %d] Error: %s\n", parser.current.line, message);
    parser.had_error = true;
}

static void advance() {
    parser.previous = parser.current;

    while (true) {
        parser.current = lexer_token();
        if (parser.current.type != TOKEN_ERROR)
            break;

        parser.had_error = true;
    }

#ifdef DEBUG_OUTPUT_TOKEN
    print_token(parser.previous);
#endif
}

static bool check(tokentype_e type) { return parser.current.type == type; }

static bool match(tokentype_e type) {
    if (parser.current.type != type)
        return false;

    advance();
    return true;
}

static void consume(tokentype_e type, const char *message) {
    if (parser.current.type == type) {
        advance();
        return;
    }

    error(message);
}

static type_e create_type(type_e base_type, bool is_pointer, int data) {
    type_e type = base_type & TYPE_BASE_MASK;

    if (is_pointer) {
        type |= TYPE_POINTER_FLAG;
    }

    type |= (data << 8) & TYPE_DATA_MASK;

    return type;
}

static type_e create_slice_type(type_e base_type) {
    return TYPE_STRUCT | (SLICE_STRUCT_IDX << 8) |
           ((base_type << 32) & TYPE_EXTRA_DATA_MASK);
}

static type_e create_array_type(type_e base_type, int size) {
    return (base_type & TYPE_BASE_MASK) | TYPE_ARRAY_FLAG |
           (((uint64_t)size << 32) & TYPE_EXTRA_DATA_MASK);
}

static type_e token_to_type(tokentype_e type, bool is_pointer) {
    type_e base_type;

    switch (type) {
    case TOKEN_I8:
        base_type = TYPE_I8;
        break;
    case TOKEN_I16:
        base_type = TYPE_I16;
        break;
    case TOKEN_I32:
        base_type = TYPE_I32;
        break;
    case TOKEN_I64:
        base_type = TYPE_I64;
        break;
    case TOKEN_F32:
        base_type = TYPE_F32;
        break;
    case TOKEN_F64:
        base_type = TYPE_F64;
        break;
    case TOKEN_BOOL:
        base_type = TYPE_BOOL;
        break;
    case TOKEN_VOID:
        base_type = TYPE_VOID;
        break;
    default:
        return TYPE_UNKNOWN;
    }

    return create_type(base_type, is_pointer, 0);
}

static int create_or_get_funtype(type_e return_type, type_e *params,
                                 int params_count) {
    for (int i = 0; i < compiler.funtype_count; i++) {
        funtype_t *funtype = &compiler.funtypes[i];

        if (funtype->return_type != return_type ||
            funtype->param_count != params_count) {
            continue;
        }

        bool match = true;
        for (int j = 0; j < params_count; j++) {
            if (funtype->params[j] != params[j]) {
                match = false;
                break;
            }
        }

        if (match) {
            return i;
        }
    }

    if (compiler.funtype_count >= 256) {
        error("Exceeded maximum number of function types.");
        return -1;
    }

    funtype_t *new_funtype = &compiler.funtypes[compiler.funtype_count++];
    new_funtype->return_type = return_type;
    new_funtype->param_count = params_count;

    new_funtype->params = malloc(sizeof(type_e) * params_count);
    memcpy(new_funtype->params, params, sizeof(type_e) * params_count);

    return compiler.funtype_count - 1;
}

static bool iss_absolute(sym_t *sym) { return (sym->flags & SFLAG_ABSOLUTE); }
static bool iss_mem(sym_t *sym) { return (sym->flags & SFLAG_MEM); }
static bool iss_param(sym_t *sym) { return (sym->flags & SFLAG_PARAM); }
static bool iss_lazy(sym_t *sym) { return (sym->flags & SFLAG_LAZY); }

static bool is_type(type_e type, type_e check) {
    return (type & TYPE_BASE_MASK) == check;
}

static int get_type_size(type_e type);
static int get_type_data(type_e type) { return (type & TYPE_DATA_MASK) >> 8; }
static int get_array_len(type_e type) {
    return (type & TYPE_EXTRA_DATA_MASK) >> 32;
}

static bool is_pointer(type_e type) { return (type & TYPE_POINTER_FLAG); }
static bool is_array(type_e type) { return (type & TYPE_ARRAY_FLAG); }
static bool is_slice(type_e type) {
    return ((type & TYPE_BASE_MASK) == TYPE_STRUCT) &&
           ((type & TYPE_DATA_MASK) == (SLICE_STRUCT_IDX << 8));
}

static type_e get_generic_type(type_e type) {
    if (is_array(type)) {
        return type & TYPE_BASE_MASK;
    }

    type_e generic = (type & TYPE_EXTRA_DATA_MASK) >> 32;
    if (generic) {
        return generic & TYPE_BASE_MASK;
    }

    return type & TYPE_BASE_MASK;
}

static bool is_struct(type_e type) {
    return is_type(type, TYPE_STRUCT) && !is_pointer(type) && !is_array(type);
}

static bool is_materializable(type_e type) {
    bool isnt = (is_struct(type) && !is_slice(type)) || is_array(type) ||
                is_type(TYPE_FUN, type);

    return !isnt;
}

static bool has_generic_type(type_e type) {
    return !is_array(type) && (type & TYPE_EXTRA_DATA_MASK) != 0;
}

static bool is_wasm_local(sym_t *sym) {
    bool is_mem = iss_mem(sym) || iss_absolute(sym);
    bool is_param_struct = is_struct(sym->type) && iss_param(sym);

    return !is_mem && !is_param_struct;
}

static bool isv_sym(stackvtype_e type) { return (type & VTYPE_SYM); }
static bool isv_const(stackvtype_e type) { return (type & VTYPE_CONST); }
static bool isv_stack(stackvtype_e type) { return (type & VTYPE_STACK); }
static bool isv_lvalue(stackvtype_e type) { return (type & VTYPE_LVALUE); }
static bool isv_field(stackvtype_e type) { return (type & VTYPE_FIELD); }

static int get_type_size(type_e type) {
    if (is_pointer(type)) {
        return 4;
    }

    if (is_array(type)) {
        int array_len = get_array_len(type);
        return array_len * get_type_size(type & ~TYPE_ARRAY_FLAG);
    }

    switch (type & TYPE_BASE_MASK) {
    case TYPE_I8:
    case TYPE_BOOL:
        return 1;
    case TYPE_I16:
        return 2;
    case TYPE_I32:
        return 4;
    case TYPE_I64:
        return 8;
    case TYPE_F32:
        return 4;
    case TYPE_F64:
        return 8;
    case TYPE_FUN:
        return 0;
    case TYPE_STRUCT: {
        int structdef_index = get_type_data(type);
        structdef_t *structdef = &compiler.structdefs[structdef_index];

        return structdef->size;
    }
    default:
        error("Unknown type.");
        return -1;
    }
}

static type_e get_nice_int(int min_size) {
    if (min_size <= 1)
        return TYPE_I8;
    else if (min_size <= 2)
        return TYPE_I16;
    else if (min_size <= 4)
        return TYPE_I32;
    else if (min_size <= 8)
        return TYPE_I64;

    error("Cannot get large enough int type.");
    return TYPE_UNKNOWN;
}

static bool is_int_type(type_e type) {
    return type == TYPE_I8 || type == TYPE_I16 || type == TYPE_I32 ||
           type == TYPE_I64;
}

static bool is_float_type(type_e type) {
    return type == TYPE_F32 || type == TYPE_F64;
}

static bool is_numeric_type(type_e type) {
    return !is_array(type) &&
           (is_int_type(type) || is_float_type(type) || is_pointer(type));
}

static void pop_vstack() {
    if (compiler.stack_count == 0) {
        error("Stack underflow.");
        return;
    }

    compiler.stack_count--;
}

static stackv_t *top_vstack() {
    if (compiler.stack_count == 0) {
        error("Stack underflow.");
        return NULL;
    }

    return &compiler.stack[compiler.stack_count - 1];
}

static stackv_t *second_vstack() {
    if (compiler.stack_count <= 1) {
        error("Stack underflow.");
        return NULL;
    }

    return &compiler.stack[compiler.stack_count - 2];
}

static stackv_t *push_vstack() {
    if (compiler.stack_count >= 256) {
        error("Stack overflow.");
        return NULL;
    }

    return &compiler.stack[compiler.stack_count++];
}

static void dup_vstack() {
    if (compiler.stack_count == 0) {
        error("Stack underflow.");
        return;
    }

    stackv_t *top_stackv = top_vstack();
    stackv_t *dup_stackv = push_vstack();

    *dup_stackv = *top_stackv;
}

static bool convert_to_const(stackv_t *s) {
    if (isv_stack(s->type) || isv_lvalue(s->type)) {
        return false;
    }

    if (isv_const(s->type)) {
        if (isv_field(s->type)) {
            s->type = VTYPE_CONST;
            s->as.c.i32 += s->offset;
            s->offset = 0;
        }

        return true;
    }

    if (isv_sym(s->type) && iss_absolute(s->as.sym) && !iss_lazy(s->as.sym)) {
        s->type = VTYPE_CONST;
        s->as.c.i32 = s->as.sym->payload + s->offset;
        s->offset = 0;

        return true;
    }

    return false;
}

static type_e match_type() {
    token_t current = parser.current;
    bool matched_primitive = false;

    switch (current.type) {
    case TOKEN_VOID:
    case TOKEN_I8:
    case TOKEN_I16:
    case TOKEN_I32:
    case TOKEN_I64:
    case TOKEN_F32:
    case TOKEN_F64:
    case TOKEN_BOOL:
        matched_primitive = true;
        break;
    default:
        matched_primitive = false;
        break;
    }

    structdef_t *structdef = NULL;
    if (!matched_primitive) {
        for (int i = 0; i < compiler.structdef_count; i++) {
            if (compare_tokens(compiler.structdefs[i].name, current)) {
                structdef = &compiler.structdefs[i];
                break;
            }
        }

        if (structdef == NULL) {
            return TYPE_UNKNOWN;
        }
    }

    advance();

    bool is_pointer_type = match(TOKEN_STAR);
    type_e type = matched_primitive
                      ? token_to_type(current.type, is_pointer_type)
                      : create_type(TYPE_STRUCT, is_pointer_type,
                                    structdef - compiler.structdefs);

    if (match(TOKEN_LBRACKET)) {
        if (!check(TOKEN_RBRACKET)) {
            type |= TYPE_ARRAY_FLAG;

            expression(PREC_ASSIGNMENT);

            stackv_t *vtop = top_vstack();
            pop_vstack();

            if (isv_lvalue(vtop->type)) {
                error("Cannot use lvalue for array size.");
                return TYPE_UNKNOWN;
            }

            if (!convert_to_const(vtop)) {
                error("Array size must be a constant "
                      "expression.");
                return TYPE_UNKNOWN;
            }

            if (!is_int_type(vtop->ctype)) {
                error("Array size must be an integer.");
                return TYPE_UNKNOWN;
            }

            if (!cast_const(&vtop->as.c, vtop->ctype, TYPE_I32)) {
                error("Coudln't cast array size.");
                return TYPE_UNKNOWN;
            }

            type |= (long long)(vtop->as.c.i32 & 0xFFFFFFFF) << 32;
        } else {
            type = create_slice_type(type);
        }

        consume(TOKEN_RBRACKET, "Expected ']'.");
    }

    return type;
}

static funtype_t *parse_funtype(structdef_t *base) {
    type_e return_type = TYPE_VOID;
    int param_count = 0;
    int name_count = 0;

    if (base != NULL) {
        temp_bool[param_count] = false;
        temp_type[param_count++] =
            create_type(TYPE_STRUCT, true, base - compiler.structdefs);
        temp_token[name_count++] = (token_t){
            .type = TOKEN_IDENTIFIER,
            .start = "self",
            .length = 4,
            .line = 0,
        };
    }

    if (match(TOKEN_LESS)) {
        if (!check(TOKEN_LEFT_PAREN)) {
            return_type = match_type();

            if (return_type == TYPE_UNKNOWN) {
                error("Expected a return type for function declaration.");
                return NULL;
            } else if (is_array(return_type)) {
                error("Array cannot be a return type.");
                return NULL;
            }

            match(TOKEN_COMMA);
        }

        if (match(TOKEN_LEFT_PAREN)) {
            while (!check(TOKEN_RIGHT_PAREN) && !check(TOKEN_EOF)) {
                if (match(TOKEN_MEM)) {
                    temp_bool[param_count] = true;
                }

                type_e param_type = match_type();
                if (param_type == TYPE_UNKNOWN) {
                    error(
                        "Expected a parameter type for function declaration.");
                    return NULL;
                } else if (is_array(param_type)) {
                    error("Array cannot be a parameter type.");
                    return NULL;
                }

                temp_type[param_count++] = param_type;

                if (match(TOKEN_IDENTIFIER)) {
                    temp_token[name_count++] = parser.previous;
                }

                if (!match(TOKEN_COMMA)) {
                    break;
                }
            }

            consume(TOKEN_RIGHT_PAREN,
                    "Expected ')' after function parameters.");
        }

        consume(TOKEN_GREATER, "Expected '>' after function declaration.");
    }

    last_funtype_named = param_count == name_count;

    int index = create_or_get_funtype(return_type, temp_type, param_count);
    return &compiler.funtypes[index];
}

static bool cast_const(const_u *self, type_e from, type_e to) {
    if (from == to) {
        return true;
    }

    const_u result = {0};

    if (is_pointer(to) && is_pointer(from)) {
        result.i32 = self->i32;
    } else if (is_pointer(to)) {
        if (is_slice(from)) {
            result.i32 = self->slice.ptr;
        } else if (is_array(from)) {
            result.i32 = self->i32;
        } else if (is_type(from, TYPE_I32)) {
            result.i32 = self->i32;
        } else if (is_type(from, TYPE_I64)) {
            result.i32 = self->i64;
        } else if (is_type(from, TYPE_I8) || is_type(from, TYPE_BOOL)) {
            result.i32 = self->i8;
        } else if (is_type(from, TYPE_I16)) {
            result.i32 = self->i16;
        } else if (is_type(from, TYPE_F32)) {
            error("Cannot cast from f32 to pointer.");
            return false;
        } else if (is_type(from, TYPE_F64)) {
            error("Cannot cast from f64 to pointer.");
            return false;
        } else {
            error("Unsupported type for cast_const.");
            return false;
        }
    } else if (is_pointer(from)) {
        if (is_slice(to)) {
            error("Cannot cast from pointer to slice.");
            return false;
        } else if (is_array(to)) {
            error("Cannot cast from pointer to array.");
            return false;
        } else if (is_type(to, TYPE_I32)) {
            result.i32 = self->i32;
        } else if (is_type(to, TYPE_I64)) {
            result.i64 = self->i32;
        } else if (is_type(to, TYPE_I8)) {
            result.i8 = self->i32;
        } else if (is_type(to, TYPE_I16)) {
            result.i16 = self->i32;
        } else if (is_type(to, TYPE_BOOL)) {
            result.i8 = self->i32 != 0;
        } else if (is_type(to, TYPE_F32)) {
            error("Cannot cast from pointer to f32.");
            return false;
        } else if (is_type(to, TYPE_F64)) {
            error("Cannot cast from pointer to f64.");
            return false;
        } else {
            error("Unsupported type for cast_const.");
            return false;
        }
    } else if (is_array(to) && is_array(from)) {
        error("Cannot cast between array types.");
        return false;
    } else if (is_array(to)) {
        error("Cannot cast non-array type to array type.");
        return false;
    } else if (is_array(from)) {
        if (is_slice(to)) {
            result.slice =
                (slice_t){.ptr = self->i32, .len = get_array_len(from)};
        } else if (is_type(to, TYPE_I32)) {
            result.i32 = self->i32;
        } else if (is_type(to, TYPE_I64)) {
            result.i64 = self->i32;
        } else if (is_type(to, TYPE_I8)) {
            result.i8 = self->i32;
        } else if (is_type(to, TYPE_I16)) {
            result.i16 = self->i32;
        } else if (is_type(to, TYPE_BOOL)) {
            result.i8 = self->i32 != 0;
        } else if (is_type(to, TYPE_F32)) {
            error("Cannot cast from pointer to f32.");
            return false;
        } else if (is_type(to, TYPE_F64)) {
            error("Cannot cast from pointer to f64.");
            return false;
        } else {
            error("Unsupported type for cast_const.");
            return false;
        }
    } else if (is_slice(to) && is_slice(from)) {
        result.slice = self->slice;
    } else if (is_slice(to)) {
        error("Cannot cast non-array type to a slice type.");
        return false;
    } else if (is_slice(from)) {
        if (is_type(to, TYPE_I32)) {
            result.i32 = self->slice.ptr;
        } else if (is_type(to, TYPE_I64)) {
            result.i64 = self->slice.ptr;
        } else if (is_type(to, TYPE_I8)) {
            result.i8 = self->slice.ptr;
        } else if (is_type(to, TYPE_I16)) {
            result.i16 = self->slice.ptr;
        } else if (is_type(to, TYPE_BOOL)) {
            result.i8 = self->slice.ptr != 0 && self->slice.len != 0;
        } else if (is_type(to, TYPE_F32)) {
            error("Cannot cast from pointer to f32.");
            return false;
        } else if (is_type(to, TYPE_F64)) {
            error("Cannot cast from pointer to f64.");
            return false;
        } else {
            error("Unsupported type for cast_const.");
            return false;
        }
    } else if (is_type(to, TYPE_I32)) {
        if (is_type(from, TYPE_I32)) {
            result.i32 = self->i32;
        } else if (is_type(from, TYPE_I64)) {
            result.i32 = self->i64;
        } else if (is_type(from, TYPE_I8) || is_type(from, TYPE_BOOL)) {
            result.i32 = self->i8;
        } else if (is_type(from, TYPE_I16)) {
            result.i32 = self->i16;
        } else if (is_type(from, TYPE_F32)) {
            result.i32 = self->f32;
        } else if (is_type(from, TYPE_F64)) {
            result.i32 = self->f64;
        } else {
            error("Unsupported type for cast_const.");
            return false;
        }
    } else if (is_type(to, TYPE_I64)) {
        if (is_type(from, TYPE_I32)) {
            result.i64 = self->i32;
        } else if (is_type(from, TYPE_I8) || is_type(from, TYPE_BOOL)) {
            result.i64 = self->i8;
        } else if (is_type(from, TYPE_I16)) {
            result.i64 = self->i16;
        } else if (is_type(from, TYPE_F32)) {
            result.i64 = self->f32;
        } else if (is_type(from, TYPE_F64)) {
            result.i64 = self->f64;
        } else {
            error("Unsupported type for cast_const.");
            return false;
        }
    } else if (is_type(to, TYPE_I8)) {
        if (is_type(from, TYPE_I32)) {
            result.i8 = self->i32;
        } else if (is_type(from, TYPE_I8) || is_type(from, TYPE_BOOL)) {
            result.i8 = self->i8;
        } else if (is_type(from, TYPE_I16)) {
            result.i8 = self->i16;
        } else if (is_type(from, TYPE_F32)) {
            result.i8 = self->f32;
        } else if (is_type(from, TYPE_F64)) {
            result.i8 = self->f64;
        } else {
            error("Unsupported type for cast_const.");
            return false;
        }
    } else if (is_type(to, TYPE_I16)) {
        if (is_type(from, TYPE_I32)) {
            result.i16 = self->i32;
        } else if (is_type(from, TYPE_I8) || is_type(from, TYPE_BOOL)) {
            result.i16 = self->i8;
        } else if (is_type(from, TYPE_I16)) {
            result.i16 = self->i16;
        } else if (is_type(from, TYPE_F32)) {
            result.i16 = self->f32;
        } else if (is_type(from, TYPE_F64)) {
            result.i16 = self->f64;
        } else {
            error("Unsupported type for cast_const.");
            return false;
        }
    } else if (is_type(to, TYPE_F32)) {
        if (is_type(from, TYPE_I32)) {
            result.f32 = self->i32;
        } else if (is_type(from, TYPE_I64)) {
            result.f32 = self->i64;
        } else if (is_type(from, TYPE_I8) || is_type(from, TYPE_BOOL)) {
            result.f32 = self->i8;
        } else if (is_type(from, TYPE_I16)) {
            result.f32 = self->i16;
        } else if (is_type(from, TYPE_F32)) {
            result.f32 = self->f32;
        } else if (is_type(from, TYPE_F64)) {
            result.f32 = self->f64;
        } else {
            error("Unsupported type for cast_const.");
            return false;
        }
    } else if (is_type(to, TYPE_F64)) {
        if (is_type(from, TYPE_I32)) {
            result.f64 = self->i32;
        } else if (is_type(from, TYPE_I64)) {
            result.f64 = self->i64;
        } else if (is_type(from, TYPE_I8) || is_type(from, TYPE_BOOL)) {
            result.f64 = self->i8;
        } else if (is_type(from, TYPE_I16)) {
            result.f64 = self->i16;
        } else if (is_type(from, TYPE_F32)) {
            result.f64 = self->f32;
        } else if (is_type(from, TYPE_F64)) {
            result.f64 = self->f64;
        } else {
            error("Unsupported type for cast_const.");
            return false;
        }
    } else if (is_type(to, TYPE_BOOL)) {
        if (is_type(from, TYPE_BOOL)) {
            result.i8 = self->i8;
        } else if (is_type(from, TYPE_I32)) {
            result.i8 = self->i32 != 0;
        } else if (is_type(from, TYPE_I64)) {
            result.i8 = self->i64 != 0;
        } else if (is_type(from, TYPE_I8)) {
            result.i8 = self->i8 != 0;
        } else if (is_type(from, TYPE_I16)) {
            result.i8 = self->i16 != 0;
        } else if (is_type(from, TYPE_F32)) {
            result.i8 = self->f32 != 0.0f;
        } else if (is_type(from, TYPE_F64)) {
            result.i8 = self->f64 != 0.0;
        } else {
            error("Unsupported type for cast_const.");
            return false;
        }
    } else {
        error("Unsupported type for cast_const.");
        return false;
    }

    *self = result;
    return true;
}

static void write_string_length(const char *data, int length) {
    if (compiler.no_op) {
        return;
    }

    int size = compiler.current - compiler.buffer;
    if (size + length >= BUFFER_SIZE) {
        error("Buffer overflow.");
        return;
    }

    memcpy(compiler.current, data, length);
    compiler.current += length;
}

static void write_string(const char *data) {
    if (compiler.no_op) {
        return;
    }

    int len = strlen(data);
    write_string_length(data, len);
}

static void write_bytes(const void *data, int bytes) {
    if (compiler.no_op) {
        return;
    }

    int needed = bytes * 3;
    int size = compiler.current - compiler.buffer;

    if (size + needed >= BUFFER_SIZE) {
        error("Buffer overflow.");
        return;
    }

    for (int i = 0; i < bytes; ++i) {
        snprintf(compiler.current, 4, "\\%02x", ((uint8_t *)data)[i]);
        compiler.current += 3;
    }
}

static void write_type(type_e type) {
    if (is_pointer(type)) {
        write_string("i32"); // Representing pointers as i32 in WebAssembly
        return;
    }

    if (is_array(type)) {
        write_string("i32");
        return;
    }

    switch (type & TYPE_BASE_MASK) {
    case TYPE_I8:
    case TYPE_I16:
    case TYPE_BOOL:
    case TYPE_STRUCT:
    case TYPE_I32:
        write_string("i32");
        break;
    case TYPE_I64:
        write_string("i64");
        break;
    case TYPE_F32:
        write_string("f32");
        break;
    case TYPE_F64:
        write_string("f64");
        break;
    default:
        error("Expected a type.");
        break;
    }
}

static void write_token(token_t token) {
    if (compiler.no_op) {
        return;
    }

    for (int i = 0; i < token.length; i++) {
        *compiler.current++ = token.start[i];
    }
}

static void write_int(int32_t value) {
    int s = snprintf(temp_buffer, sizeof(temp_buffer), "%d", value);
    write_string_length(temp_buffer, s);
}

static void write_int64(int64_t value) {
    int s = snprintf(temp_buffer, sizeof(temp_buffer), "%lld", value);
    write_string_length(temp_buffer, s);
}

static void write_float(float value) {
    int s = snprintf(temp_buffer, sizeof(temp_buffer), "%f", value);
    write_string_length(temp_buffer, s);
}

static void write_double(double value) {
    int s = snprintf(temp_buffer, sizeof(temp_buffer), "%f", value);
    write_string_length(temp_buffer, s);
}

static void write_i32_const(int value) {
    write_string("i32.const ");
    write_int(value);
    write_string("\n");
}

static void write_i64_const(int64_t value) {
    write_string("i64.const ");
    write_int64(value);
    write_string("\n");
}

static void write_f32_const(float value) {
    write_string("f32.const ");
    write_float(value);
    write_string("\n");
}

static void write_f64_const(double value) {
    write_string("f64.const ");
    write_double(value);
    write_string("\n");
}

static void write_fixup(sym_t *sym) {
    write_string("i32.const ");

    fixup_t *fixup = &compiler.fixups[compiler.fixup_count++];
    fixup->offset = compiler.current - compiler.buffer;
    fixup->sym = sym;

    write_string("000000000\n");
}

static void write_i32_add(int value) {
    if (value == 0) {
        return;
    }

    write_string("i32.const ");
    write_int(value);
    write_string("\ni32.add\n");
}

static void iwrite_const(type_e type, const_u c) {
    if (is_type(type, TYPE_FUN)) {
        error("Cannot write a function variable.");
        return;
    }

    if (is_pointer(type)) {
        write_i32_const(c.i32);
        return;
    }

    if (is_array(type)) {
        write_i32_const(c.i32);
        return;
    }

    if (is_slice(type)) {
        write_i64_const(c.slice.ptr | ((unsigned long long)c.slice.len << 32));
        return;
    }

    if (is_struct(type)) {
        error("Cannot load a struct variable.");
        return;
    }

    switch (type & TYPE_BASE_MASK) {
    case TYPE_I32:
        write_i32_const(c.i32);
        break;
    case TYPE_I64:
        write_i64_const(c.i64);
        break;
    case TYPE_BOOL:
    case TYPE_I8:
        write_i32_const(c.i8);
        break;
    case TYPE_I16:
        write_i32_const(c.i16);
        break;
    case TYPE_F32:
        write_f32_const(c.f32);
        break;
    case TYPE_F64:
        write_f64_const(c.f64);
        break;
    default:
        error("Expected a primitive type.");
        break;
    }
}

static void iwrite_load(type_e type) {
    if (is_type(type, TYPE_FUN)) {
        error("Cannot load a function variable.");
        return;
    }

    if (is_pointer(type)) {
        write_string("i32.load\n");
        return;
    }

    if (is_array(type)) {
        error("Cannot load an array variable.");
        return;
    }

    if (is_slice(type)) {
        write_string("i64.load\n");
        return;
    }

    if (is_struct(type)) {
        error("Cannot load a struct variable.");
        return;
    }

    write_type(type);
    if (is_type(type, TYPE_BOOL)) {
        write_string(".load8_u\n");
    } else if (is_type(type, TYPE_I8)) {
        write_string(".load8_s\n");
    } else if (is_type(type, TYPE_I16)) {
        write_string(".load16_s\n");
    } else {
        write_string(".load\n");
    }
}

static void iwrite_add(type_e type) {
    write_type(type);
    write_string(".add\n");
}

static void iwrite_sub(type_e type) {
    write_type(type);
    write_string(".sub\n");
}

static void iwrite_mul(type_e type) {
    write_type(type);
    write_string(".mul\n");
}

static void iwrite_and(type_e type) {
    write_type(type);
    write_string(".and\n");
}

static void iwrite_or(type_e type) {
    write_type(type);
    write_string(".or\n");
}

static void iwrite_xor(type_e type) {
    write_type(type);
    write_string(".xor\n");
}

static void iwrite_div(type_e type) {
    write_type(type);

    if (is_type(type, TYPE_I32) || is_type(type, TYPE_I64) ||
        is_type(type, TYPE_I8) || is_type(type, TYPE_I16)) {
        write_string(".div_s\n");
    } else if (is_type(type, TYPE_F32) || is_type(type, TYPE_F64)) {
        write_string(".div\n");
    } else {
        error("Unsupported type for division.");
    }
}

static void iwrite_mod(type_e type) {
    write_type(type);

    if (is_type(type, TYPE_I32) || is_type(type, TYPE_I64) ||
        is_type(type, TYPE_I8) || is_type(type, TYPE_I16)) {
        write_string(".rem_s\n");
    } else {
        error("Unsupported type for modulus.");
    }
}

static void iwrite_negate() { write_string("i32.eqz\n"); }

static void iwrite_call(token_t name) {
    write_string("call $");
    write_token(name);
    write_string("\n");
}

static void iwrite_if() { write_string("(if\n(then\n"); }

static void iwrite_ifr(type_e type) {
    write_string("(if (result ");
    write_type(type);
    write_string(")\n(then\n");
}

static void iwrite_else() { write_string("(else\n"); }

static void iwrite_end() { write_string(")\n"); }

static void iwrite_loop(int index) {
    write_string("(loop $label");
    write_int(index);
    write_string("\n");
}

static void iwrite_block(int index) {
    write_string("(block $label");
    write_int(index);
    write_string("\n");
}

static void iwrite_jmp(int index) {
    write_string("br $label");
    write_int(index);
    write_string("\n");
}

static void iwrite_jmpif(int index) {
    write_string("br_if $label");
    write_int(index);
    write_string("\n");
}

static void iwrite_equal(type_e type) {
    write_type(type);
    write_string(".eq\n");
}

static void iwrite_nequal(type_e type) {
    write_type(type);
    write_string(".ne\n");
}

static void iwrite_greater(type_e type) {
    write_type(type);
    write_string(".gt_s\n");
}

static void iwrite_less(type_e type) {
    write_type(type);
    write_string(".lt_s\n");
}

static void iwrite_greater_equal(type_e type) {
    write_type(type);
    write_string(".ge_s\n");
}

static void iwrite_less_equal(type_e type) {
    write_type(type);
    write_string(".le_s\n");
}

static void iwrite_drop() { write_string("drop\n"); }

static void iwrite_local_get(int i) {
    write_string("local.get $");
    write_int(i);
    write_string("\n");
}

static void iwrite_local_set(int i) {
    write_string("local.set $");
    write_int(i);
    write_string("\n");
}

static void iwrite_local_tee(int i) {
    write_string("local.tee $");
    write_int(i);
    write_string("\n");
}

static void iwrite_store(type_e type, bool is_lvalue) {
    if (is_type(type, TYPE_FUN)) {
        error("Cannot store a function variable.");
        return;
    }

    if (is_pointer(type)) {
        write_string("i32.store\n");
        return;
    }

    if (is_array(type)) {
        int array_len = get_type_size(type);

        write_i32_const(array_len);
        write_string("memory.copy\n");

        return;
    }

    if (is_struct(type)) {
        if (is_lvalue) {
            int size = get_type_size(type);

            write_i32_const(size);
            write_string("memory.copy\n");
        } else if (is_slice(type)) {
            write_string("i64.store\n");
        } else {
            error("Cannot store non-lvalue, non-slice struct.");
            return;
        }
    } else {
        write_type(type);

        if (is_type(type, TYPE_I8) || is_type(type, TYPE_BOOL)) {
            write_string(".store8\n");
        } else if (is_type(type, TYPE_I16)) {
            write_string(".store16\n");
        } else {
            write_string(".store\n");
        }
    }
}

static bool write_convert(type_e from, type_e to) {
    if (from == to) {
        return true;
    }

    if (is_pointer(from) && is_pointer(to)) {
        // no conversion needed
    } else if (is_pointer(from)) {
        if (is_array(to)) {
            error("Cannot convert pointer to an array.");
            return false;
        } else if (is_slice(to)) {
            error("Cannot convert pointer to a slice.");
            return false;
        } else if (is_type(to, TYPE_I32)) {
            // no conversion needed
        } else if (is_type(to, TYPE_I64)) {
            write_string("i64.extend_i32_s\n");
        } else if (is_type(to, TYPE_I8)) {
            write_string("i32.extend8_s\n");
        } else if (is_type(to, TYPE_I16)) {
            write_string("i32.extend16_s\n");
        } else if (is_type(to, TYPE_F32)) {
            error("Cannot convert pointer to f32.");
            return false;
        } else if (is_type(to, TYPE_F64)) {
            error("Cannot convert pointer to f64.");
            return false;
        } else if (is_type(to, TYPE_BOOL)) {
            write_string("i32.const 0\n");
            write_string("i32.ne\n");
        } else {
            error("Unsupported type conversion.");
            return false;
        }
    } else if (is_pointer(to)) {
        if (is_array(from)) {
            // no conversion needed
        } else if (is_slice(from)) {
            write_string("i32.wrap_i64\n");
        } else if (is_type(from, TYPE_I32) || is_type(from, TYPE_I8) ||
                   is_type(from, TYPE_I16) || is_type(from, TYPE_BOOL)) {
            // no conversion needed
        } else if (is_type(from, TYPE_I64)) {
            write_string("i32.wrap_i64\n");
        } else if (is_type(from, TYPE_F32)) {
            error("Cannot convert f32 to pointer.");
            return false;
        } else if (is_type(from, TYPE_F64)) {
            error("Cannot convert f64 to pointer.");
            return false;
        } else {
            error("Unsupported type conversion.");
            return false;
        }
    } else if (is_array(from) && is_array(to)) {
        error("Cannot convert between array with different size.");
        return false;
    } else if (is_array(to)) {
        error("Cannot cast non-array type to array type.");
        return false;
    } else if (is_array(from)) {
        if (is_slice(to)) {
            write_string("i64.extend_i32_u\n");
            write_i64_const((int64_t)get_array_len(from) << 32);
            write_string("i64.or\n");
        } else if (is_type(to, TYPE_I32)) {
            // no conversion needed
        } else if (is_type(to, TYPE_I64)) {
            write_string("i64.extend_i32_s\n");
        } else if (is_type(to, TYPE_I8)) {
            write_string("i32.extend8_s\n");
        } else if (is_type(to, TYPE_I16)) {
            write_string("i32.extend16_s\n");
        } else if (is_type(to, TYPE_F32)) {
            error("Cannot cast array pointer to f32.");
            return false;
        } else if (is_type(to, TYPE_F64)) {
            error("Cannot cast array pointer to f64.");
            return false;
        } else if (is_type(to, TYPE_BOOL)) {
            write_string("i32.const 0\n");
            write_string("i32.ne\n");
        } else {
            error("Unsupported type conversion.");
            return false;
        }
    } else if (is_slice(from) && is_slice(to)) {
        // for now just allow
    } else if (is_slice(to)) {
        error("Cannot convert from non-slice type to slice type.");
        return false;
    } else if (is_slice(from)) {
        if (is_type(to, TYPE_I32)) {
            write_string("i32.wrap_i64\n");
        } else if (is_type(to, TYPE_I16)) {
            write_string("i32.wrap_i64\n");
            write_string("i32.extend16_s\n");
        } else if (is_type(to, TYPE_I8)) {
            write_string("i32.wrap_i64\n");
            write_string("i32.extend8_s\n");
        } else if (is_type(to, TYPE_I64)) {
            // nothing to do
        } else if (is_type(to, TYPE_F32)) {
            error("Cannot cast slice to f32.");
            return false;
        } else if (is_type(to, TYPE_F64)) {
            error("Cannot cast slice to f64.");
            return false;
        } else if (is_type(to, TYPE_BOOL)) {
            write_string("i64.const 0\n");
            write_string("i64.ne\n");
        } else {
            error("Unsupported type conversion.");
            return false;
        }
    } else if (is_type(to, TYPE_I8)) {
        if (is_type(from, TYPE_I32) || is_type(from, TYPE_I16)) {
            write_string("i32.extend8_s\n");
        } else if (is_type(from, TYPE_I64)) {
            write_string("i32.wrap_i64\n");
            write_string("i32.extend8_s\n");
        } else if (is_type(from, TYPE_F32)) {
            write_string("i32.trunc_f32_s\n");
            write_string("i32.extend8_s\n");
        } else if (is_type(from, TYPE_F64)) {
            write_string("i32.trunc_f64_s\n");
            write_string("i32.extend8_s\n");
        } else if (is_type(from, TYPE_BOOL) || is_type(from, TYPE_I8)) {
            // no conversion needed
        } else {
            error("Unsupported type conversion.");
            return false;
        }
    } else if (is_type(to, TYPE_I16)) {
        if (is_type(from, TYPE_I32)) {
            write_string("i32.extend16_s\n");
        } else if (is_type(from, TYPE_I64)) {
            write_string("i32.wrap_i64\n");
            write_string("i32.extend16_s\n");
        } else if (is_type(from, TYPE_F32)) {
            write_string("i32.trunc_f32_s\n");
            write_string("i32.extend16_s\n");
        } else if (is_type(from, TYPE_F64)) {
            write_string("i32.trunc_f64_s\n");
            write_string("i32.extend16_s\n");
        } else if (is_type(from, TYPE_BOOL) || is_type(from, TYPE_I8) ||
                   is_type(from, TYPE_I16)) {
            // no conversion needed
        } else {
            error("Unsupported type conversion.");
            return false;
        }
    } else if (is_type(to, TYPE_I32)) {
        if (is_type(from, TYPE_I32) || is_type(from, TYPE_I8) ||
            is_type(from, TYPE_I16) || is_type(from, TYPE_BOOL)) {
            // no conversion needed
        } else if (is_type(from, TYPE_I64)) {
            write_string("i32.wrap_i64\n");
        } else if (is_type(from, TYPE_F32)) {
            write_string("i32.trunc_f32_s\n");
        } else if (is_type(from, TYPE_F64)) {
            write_string("i32.trunc_f64_s\n");
        } else {
            error("Unsupported type conversion.");
            return false;
        }
    } else if (is_type(to, TYPE_I64)) {
        if (is_type(from, TYPE_I32) || is_type(from, TYPE_I8) ||
            is_type(from, TYPE_I16) || is_type(from, TYPE_BOOL)) {
            write_string("i64.extend_i32_s\n");
        } else if (is_type(from, TYPE_I64)) {
            // no conversion needed
        } else if (is_type(from, TYPE_F32)) {
            write_string("i64.trunc_f32_s\n");
        } else if (is_type(from, TYPE_F64)) {
            write_string("i64.trunc_f64_s\n");
        } else {
            error("Unsupported type conversion.");
            return false;
        }
    } else if (is_type(to, TYPE_F32)) {
        if (is_type(from, TYPE_I32) || is_type(from, TYPE_I8) ||
            is_type(from, TYPE_I16) || is_type(from, TYPE_BOOL)) {
            write_string("f32.convert_i32_s\n");
        } else if (is_type(from, TYPE_I64)) {
            write_string("f32.convert_i64_s\n");
        } else if (is_type(from, TYPE_F32)) {
            // no conversion needed
        } else if (is_type(from, TYPE_F64)) {
            write_string("f32.demote_f64\n");
        } else {
            error("Unsupported type conversion.");
            return false;
        }
    } else if (is_type(to, TYPE_F64)) {
        if (is_type(from, TYPE_I32) || is_type(from, TYPE_I8) ||
            is_type(from, TYPE_I16) || is_type(from, TYPE_BOOL)) {
            write_string("f64.convert_i32_s\n");
        } else if (is_type(from, TYPE_I64)) {
            write_string("f64.convert_i64_s\n");
        } else if (is_type(from, TYPE_F32)) {
            write_string("f64.promote_f32\n");
        } else if (is_type(from, TYPE_F64)) {
            // no conversion needed
        } else {
            error("Unsupported type conversion.");
            return false;
        }
    } else if (is_type(to, TYPE_BOOL)) {
        if (is_type(from, TYPE_I32) || is_type(from, TYPE_I8) ||
            is_type(from, TYPE_I16)) {
            write_string("i32.const 0\n");
            write_string("i32.ne\n");
        } else if (is_type(from, TYPE_I64)) {
            write_string("i64.const 0\n");
            write_string("i64.ne\n");
        } else if (is_type(from, TYPE_F32)) {
            write_string("f32.const 0.0\n");
            write_string("f32.ne\n");
        } else if (is_type(from, TYPE_F64)) {
            write_string("f64.const 0.0\n");
            write_string("f64.ne\n");
        } else if (is_type(from, TYPE_BOOL)) {
            // no conversion needed
        } else {
            error("Unsupported type conversion.");
            return false;
        }
    } else if (is_type(to, TYPE_STRUCT) && is_type(from, TYPE_STRUCT)) {
        structdef_t *to_def = &compiler.structdefs[get_type_data(to)];
        structdef_t *from_def = &compiler.structdefs[get_type_data(from)];

        while (from_def != NULL) {
            if (from_def == to_def) {
                return true;
            }

            from_def = from_def->base;
        }

        error("Cannot convert between unrelated struct types.");
        return false;
    } else {
        error("Unsupported type conversion.");
        return false;
    }

    return true;
}

static void write_default_memory() { write_string("(memory $0 16)\n"); }

static void write_address_sym(sym_t *sym, int offset) {
    if (is_wasm_local(sym)) {
        return;
    }

    if (iss_lazy(sym)) {
        write_fixup(sym);
        return;
    }

    if (iss_absolute(sym)) {
        write_i32_const(sym->payload + offset);
        return;
    }

    if (iss_mem(sym)) {
        write_string("local.get $fp\n");
        offset += sym->payload;
        compiler.used_fp = true;
    } else if (is_struct(sym->type)) { // param struct has address in wasm local
        iwrite_local_get(sym - compiler.frame_ptr);
    }

    if (offset > 0) {
        write_i32_const(offset);
        iwrite_add(TYPE_I32);
    }
}

static void write_load_sym(sym_t *sym, type_e type) {
    if (is_wasm_local(sym)) {
        iwrite_local_get(sym - compiler.frame_ptr);
    } else {
        iwrite_load(type);
    }
}

static void lower_vstack(stackv_t *stackv, type_e to) {
    if (stackv == NULL) {
        stackv = top_vstack();
    }

    type_e from = stackv->ctype;

    if (from == to) {
        return;
    }

    if (is_numeric_type(from)) {
        // nothing to lower
        return;
    }

    if (is_numeric_type(to)) {
        if (is_array(stackv->ctype)) {
            stackv->type &= ~VTYPE_LVALUE;
            stackv->ctype = get_generic_type(stackv->ctype) | TYPE_POINTER_FLAG;
        } else if (is_slice(stackv->ctype)) {
            stackv->ctype = get_generic_type(stackv->ctype) | TYPE_POINTER_FLAG;
        } else if (is_struct(stackv->ctype)) {
            int self_size = get_type_size(stackv->ctype);
            int to_size = get_type_size(to);

            if (self_size >= to_size) {
                stackv->ctype = to;
            } else {
                stackv->ctype = get_nice_int(self_size);
            }
        }
    }
}

// generate store for vstack value
static void store_vstack(stackv_t *vtarget, stackv_t *vtop) {
    if (vtarget == NULL) {
        vtarget = second_vstack();
    }

    if (vtop == NULL) {
        vtop = top_vstack();
    }

    if (vtop->ctype != vtarget->ctype) {
        error("Store vstack type mismatch.");
        return;
    }

    if (isv_sym(vtarget->type)) {
        sym_t *sym = vtarget->as.sym;
        if (is_wasm_local(sym)) {
            iwrite_local_set(sym - compiler.frame_ptr);
            return;
        }
    }

    iwrite_store(vtarget->ctype, isv_lvalue(vtop->type));
}

// materialize vstack value on the wasm stack
static void load_vstack(stackv_t *stackv) {
    if (stackv == NULL) {
        stackv = top_vstack();
    }

    bool cant_materialize = !is_materializable(stackv->ctype);
    if (cant_materialize) {
        stackv->type &= ~VTYPE_LVALUE;
    }

    if (isv_lvalue(stackv->type)) {
        if (isv_sym(stackv->type)) {
            write_address_sym(stackv->as.sym, stackv->offset);
            write_load_sym(stackv->as.sym, stackv->ctype);
        } else if (isv_const(stackv->type)) {
            if (!isv_field(stackv->type)) {
                error("Cannot load lvalue const that isn't a field.");
                return;
            }

            write_i32_const(stackv->as.c.i32 + stackv->offset);
            iwrite_load(stackv->ctype);
        } else if (isv_stack(stackv->type)) {
            write_i32_add(stackv->offset);
            iwrite_load(stackv->ctype);
        }
    } else {
        if (isv_const(stackv->type)) {
            if (isv_field(stackv->type)) {
                write_i32_const(stackv->as.c.i32 + stackv->offset);
            } else {
                iwrite_const(stackv->ctype, stackv->as.c);
            }
        } else if (isv_sym(stackv->type)) {
            if (is_wasm_local(stackv->as.sym)) {
                return;
            }

            write_address_sym(stackv->as.sym, stackv->offset);
        } else if (isv_stack(stackv->type)) {
            write_i32_add(stackv->offset);
        }
    }

    stackv->offset = 0;

    if (!cant_materialize) {
        stackv->type &= ~VTYPE_LVALUE;
    } else {
        stackv->type |= VTYPE_LVALUE;
    }

    stackv->type &= ~VTYPE_STORAGE;
    stackv->type |= VTYPE_STACK;
}

static void loadcast_vstack(stackv_t *vstack, type_e to) {
    if (vstack == NULL) {
        vstack = top_vstack();
    }

    lower_vstack(vstack, to);

    if (isv_const(vstack->type) && !isv_field(vstack->type)) {
        if (!cast_const(&vstack->as.c, vstack->ctype, to)) {
            error("Couldn't cast const variable.");
            return;
        }

        vstack->ctype = to;
    }

    load_vstack(vstack);

    if (isv_stack(vstack->type)) {
        if (!write_convert(vstack->ctype, to)) {
            error("Couldn't cast runtime variable.");
            return;
        }

        if (is_array(vstack->ctype) && is_slice(to)) {
            vstack->type &= ~VTYPE_LVALUE;
        }

        vstack->ctype = to;
    } else {
        error("Couldn't cast this wierd thing.");
    }
}

static const_u get_one_const_for_type(type_e type) {
    const_u c = {0};

    if (is_pointer(type)) {
        c.i32 = get_type_size(type & ~TYPE_POINTER_FLAG);
    } else if (is_type(type, TYPE_I32)) {
        c.i32 = 1;
    } else if (is_type(type, TYPE_I64)) {
        c.i64 = 1;
    } else if (is_type(type, TYPE_I8) || is_type(type, TYPE_BOOL)) {
        c.i8 = 1;
    } else if (is_type(type, TYPE_I16)) {
        c.i16 = 1;
    } else if (is_type(type, TYPE_F32)) {
        c.f32 = 1.0f;
    } else if (is_type(type, TYPE_F64)) {
        c.f64 = 1.0;
    } else {
        error("Unsupported type for constant one.");
    }

    return c;
}

static sym_t *get_temp(type_e type) {
    sym_t *found = NULL;
    int start = compiler.frame_ptr - compiler.syms;
    int end = compiler.sym_count;

    for (int i = start; i < end; i++) {
        sym_t *c = &compiler.syms[i];
        if (c->name.length == 0 && c->type == type) {
            found = c;
            break;
        }
    }

    if (found == NULL) {
        found = &compiler.syms[compiler.sym_count++];
        found->name.start = NULL;
        found->name.length = 0;
        found->type = type;
        found->depth = compiler.scope_depth;
    }

    return found;
}

static void expression(prec_e precedence) {
    advance();
    parsefn_t prefix_rule = get_rule(parser.previous.type)->prefix;
    if (prefix_rule == NULL) {
        error("Expected an expression.");
        return;
    }

    prefix_rule();

    while (precedence <= get_rule(parser.current.type)->precedence) {
        advance();

        parsefn_t infix_rule = get_rule(parser.previous.type)->infix;
        if (infix_rule == NULL) {
            error("Expected an infix operator.");
            return;
        }

        infix_rule();
    }
}

static void number() {
    stackv_t *vresult = push_vstack();
    vresult->type = VTYPE_CONST;
    vresult->offset = 0;

    bool has_decimal = false;
    bool is_binary = false;
    bool is_hex = false;

    for (int i = 0; i < parser.previous.length; i++) {
        if (parser.previous.start[i] == 'x' ||
            parser.previous.start[i] == 'X') {
            is_hex = true;
            break;
        }

        if (parser.previous.start[i] == 'b' ||
            parser.previous.start[i] == 'B') {
            is_binary = true;
            break;
        }

        if (parser.previous.start[i] == '.') {
            has_decimal = true;
            break;
        }
    }

    if (has_decimal) {
        vresult->ctype = TYPE_F64;
        vresult->as.c.f64 = atof(parser.previous.start);

        return;
    }

    long long v = 0;
    bool is_negative = parser.previous.start[0] == '-';

    if (is_hex) {
        for (int i = is_negative ? 3 : 2; i < parser.previous.length; i++) {
            char c = parser.previous.start[i];
            if (c >= '0' && c <= '9') {
                v = (v << 4) | (c - '0');
            } else if (c >= 'a' && c <= 'f') {
                v = (v << 4) | (c - 'a' + 10);
            } else if (c >= 'A' && c <= 'F') {
                v = (v << 4) | (c - 'A' + 10);
            } else {
                error("Invalid hexadecimal literal.");
                return;
            }
        }
    } else if (is_binary) {
        for (int i = is_negative ? 3 : 2; i < parser.previous.length; i++) {
            char c = parser.previous.start[i];
            if (c == '0' || c == '1') {
                v = (v << 1) | (c - '0');
            } else {
                error("Invalid binary literal.");
                return;
            }
        }
    } else {
        v = atoll(is_negative ? parser.previous.start + 1
                              : parser.previous.start);
    }

    v *= (is_negative ? -1 : 1);

    if (v >= INT32_MIN && v <= INT32_MAX) {
        vresult->ctype = TYPE_I32;
        vresult->as.c.i32 = v;
    } else {
        vresult->ctype = TYPE_I64;
        vresult->as.c.i64 = v;
    }
}

static void boolean() {
    stackv_t *vresult = push_vstack();
    vresult->type = VTYPE_CONST;
    vresult->ctype = TYPE_BOOL;
    vresult->offset = 0;

    switch (parser.previous.type) {
    case TOKEN_TRUE:
        vresult->as.c.i8 = 1;
        break;
    case TOKEN_FALSE:
        vresult->as.c.i8 = 0;
        break;
    default:
        error("Expected a boolean literal.");
        break;
    }
}

#define INT_TYPE_TO_FIELD(X)                                                   \
    X(TYPE_I8, i8)                                                             \
    X(TYPE_I16, i16)                                                           \
    X(TYPE_I32, i32)                                                           \
    X(TYPE_I64, i64)

#define TYPE_TO_FIELD(X)                                                       \
    X(TYPE_I8, i8)                                                             \
    X(TYPE_I16, i16)                                                           \
    X(TYPE_I32, i32)                                                           \
    X(TYPE_I64, i64)                                                           \
    X(TYPE_F32, f32)                                                           \
    X(TYPE_F64, f64)

#define ARITH_SWITCH(a, b, r, f)                                               \
    switch (op_type) {                                                         \
    case TOKEN_PLUS:                                                           \
        r.f = a.f + b.f;                                                       \
        break;                                                                 \
    case TOKEN_MINUS:                                                          \
        r.f = a.f - b.f;                                                       \
        break;                                                                 \
    case TOKEN_STAR:                                                           \
        r.f = a.f * b.f;                                                       \
        break;                                                                 \
    case TOKEN_SLASH:                                                          \
        r.f = a.f / b.f;                                                       \
        break;                                                                 \
    default:                                                                   \
        error("Expected an arithmetic operator.");                             \
    }

#define BITWISE_SWITCH(a, b, r, f)                                             \
    switch (op_type) {                                                         \
    case TOKEN_AMPERSAND:                                                      \
        r.f = a.f & b.f;                                                       \
        break;                                                                 \
    case TOKEN_BAR:                                                            \
        r.f = a.f | b.f;                                                       \
        break;                                                                 \
    case TOKEN_CARET:                                                          \
        r.f = a.f ^ b.f;                                                       \
        break;                                                                 \
    case TOKEN_PERCENT:                                                        \
        r.f = a.f % b.f;                                                       \
        break;                                                                 \
    default:                                                                   \
        error("Expected a bitwise operator.");                                 \
    }

// const checks are enough here because vstacks are supposed to be
// materialized so they can only be either const or stack
static void bitwise(stackv_t *a, stackv_t *b, tokentype_e op_type) {
    if (!is_int_type(a->ctype) || !is_int_type(b->ctype)) {
        error("Bitwise operator requires integer types.");
        return;
    }

    if (isv_const(a->type) && isv_const(b->type)) {
        const_u result = {0};

        switch (a->ctype) {
#define X(type, field)                                                         \
    case type:                                                                 \
        BITWISE_SWITCH(a->as.c, b->as.c, result, field);                       \
        break;
            INT_TYPE_TO_FIELD(X)
        default:
            error("Unsupported type for bitwise operation.");
            break;
#undef X
        }

        stackv_t *vresult = push_vstack();
        vresult->type = VTYPE_CONST;
        vresult->ctype = a->ctype;
        vresult->offset = 0;
        vresult->as.c = result;
    } else {
        switch (op_type) {
        case TOKEN_AMPERSAND:
            iwrite_and(a->ctype);
            break;
        case TOKEN_BAR:
            iwrite_or(a->ctype);
            break;
        case TOKEN_CARET:
            iwrite_xor(a->ctype);
            break;
        case TOKEN_PERCENT:
            iwrite_mod(a->ctype);
            break;
        default:
            error("Expected a bitwise operator.");
            break;
        }

        stackv_t *vresult = push_vstack();
        vresult->type = VTYPE_STACK;
        vresult->ctype = a->ctype;
        vresult->offset = 0;
    }
}

// const checks are enough here because vstacks are supposed to be
// materialized so they can only be either const or stack
static void arithmethic(stackv_t *a, stackv_t *b, tokentype_e op_type) {
    if (!is_numeric_type(a->ctype) || !is_numeric_type(b->ctype)) {
        error("Binary operator requires numeric types.");
        return;
    }

    if (!is_pointer(a->ctype) && is_pointer(b->ctype)) {
        error("Pointer arithmetic can only be performed with the pointer as "
              "the first operand.");
        return;
    }

    if (is_pointer(a->ctype) && !is_pointer(b->ctype) &&
        op_type != TOKEN_PLUS && op_type != TOKEN_MINUS) {
        error("Pointer arithmetic can only be performed with '+' or '-' with "
              "a number.");
        return;
    }

    if (is_pointer(a->ctype) && is_pointer(b->ctype) &&
        op_type != TOKEN_MINUS) {
        error("Pointer arithmetic can only be performed with '-' with two "
              "pointers.");
        return;
    }

    if (is_pointer(a->ctype)) {
        if (is_pointer(b->ctype)) {
            type_e atype = a->ctype & ~TYPE_POINTER_FLAG;
            type_e btype = b->ctype & ~TYPE_POINTER_FLAG;
            if (atype != btype) {
                error("Binary operator cannot be applied to two different "
                      "pointer types.");
                return;
            }
        } else if (!is_int_type(b->ctype)) {
            error("Pointer arithmetic can only be performed with integer "
                  "types.");
            return;
        } else {
            if (is_type(b->ctype, TYPE_I64)) {
                error("Pointer arithmetic can not be performed with i64.");
                return;
            }

            int size = get_type_size(a->ctype & TYPE_BASE_MASK);
            if (size > 1) {
                if (isv_const(b->type)) {
                    b->as.c.i32 *= size;
                } else {
                    write_i32_const(size);
                    iwrite_mul(TYPE_I32);
                }
            }
        }
    }

    if (!is_pointer(a->ctype) && !is_pointer(b->ctype) &&
        a->ctype != b->ctype) {
        if (!write_convert(b->ctype, a->ctype)) {
            error("Cannot convert type for binary operation.");
            return;
        }

        b->ctype = a->ctype;
    }

    type_e target_type = a->ctype;

    if (isv_const(a->type) && isv_const(b->type)) {
        const_u result = {0};

        if (is_pointer(a->ctype) && is_pointer(b->ctype)) {
            int size = get_type_size(a->ctype & ~TYPE_POINTER_FLAG);
            result.i32 = (a->as.c.i32 - b->as.c.i32) / size;
        } else if (is_pointer(a->ctype)) {
            if (op_type == TOKEN_PLUS) {
                result.i32 = a->as.c.i32 + b->as.c.i32;
            } else if (op_type == TOKEN_MINUS) {
                result.i32 = a->as.c.i32 - b->as.c.i32;
            }
        } else {
            switch (target_type) {
#define X(type, field)                                                         \
    case type:                                                                 \
        ARITH_SWITCH(a->as.c, b->as.c, result, field);                         \
        break;
                TYPE_TO_FIELD(X)
            default:
                error("Unsupported type for binary operation.");
                break;
#undef X
            }
        }

        stackv_t *vresult = push_vstack();
        vresult->type = VTYPE_CONST;
        vresult->ctype = target_type;
        vresult->offset = 0;
        vresult->as.c = result;
    } else {
        switch (op_type) {
        case TOKEN_PLUS:
            iwrite_add(target_type);
            break;
        case TOKEN_MINUS:
            iwrite_sub(target_type);

            if (is_pointer(a->ctype) && is_pointer(b->ctype)) {
                int size = get_type_size(a->ctype & ~TYPE_POINTER_FLAG);
                if (size > 1) {
                    write_i32_const(size);
                    iwrite_div(TYPE_I32);
                }
            }

            break;
        case TOKEN_STAR:
            iwrite_mul(target_type);
            break;
        case TOKEN_SLASH:
            iwrite_div(target_type);
            break;
        default:
            error("Expected a binary operator.");
            break;
        }

        stackv_t *vresult = push_vstack();
        vresult->type = VTYPE_STACK;
        vresult->ctype = target_type;
        vresult->offset = 0;
    }
}

static void binary() {
    tokentype_e op_type = parser.previous.type;
    prec_e precedence = get_rule(op_type)->precedence;

    stackv_t *a = top_vstack();
    lower_vstack(a, TYPE_POINTER_FLAG);

    stackv_t copy_a = *a;
    char *checkpoint = NULL;
    int last_fixup_count = compiler.fixup_count;

    if (convert_to_const(&copy_a)) {
        checkpoint = compiler.current;
    }

    load_vstack(NULL);
    expression((prec_e)(precedence + 1));

    stackv_t *b = top_vstack();
    lower_vstack(b, TYPE_POINTER_FLAG);

    if (checkpoint && convert_to_const(b)) {
        compiler.current = checkpoint;
        compiler.fixup_count = last_fixup_count;

        *a = copy_a;
    } else {
        if (!is_pointer(a->ctype)) {
            loadcast_vstack(NULL, a->ctype);
        } else {
            load_vstack(NULL);
        }
    }

    pop_vstack();
    pop_vstack();

    if (op_type == TOKEN_AMPERSAND || op_type == TOKEN_BAR ||
        op_type == TOKEN_CARET || op_type == TOKEN_PERCENT) {
        bitwise(a, b, op_type);
    } else {
        arithmethic(a, b, op_type);
    }
}

static void unary() {
    tokentype_e op_type = parser.previous.type;

    expression(PREC_UNARY);
    stackv_t *vtop = top_vstack();

    switch (op_type) {
    case TOKEN_MINUS:
        if (!is_numeric_type(vtop->ctype)) {
            error("Unary '-' operator requires a numeric type.");
            return;
        }

        if (is_pointer(vtop->ctype)) {
            error("Unary '-' operator cannot be applied to pointer types.");
            return;
        }

        const_u c = get_one_const_for_type(vtop->ctype);

        load_vstack(NULL);
        pop_vstack();

        iwrite_const(vtop->ctype, c);
        iwrite_mul(vtop->ctype);
        break;
    case TOKEN_BANG:
        loadcast_vstack(NULL, TYPE_BOOL);
        pop_vstack();

        iwrite_negate();
        break;
    default:
        error("Expected a unary operator.");
        break;
    }

    stackv_t *vresult = push_vstack();
    vresult->type = VTYPE_STACK;
    vresult->ctype = vtop->ctype;
    vresult->offset = 0;
}

static void group() {
    type_e type;

    if ((type = match_type())) { // explicit type casting
        consume(TOKEN_RIGHT_PAREN, "Expected ')' after type.");

        expression(PREC_UNARY);

        stackv_t *vtop = top_vstack();
        if (isv_const(vtop->type) && !isv_field(vtop->type)) {
            if (!cast_const(&vtop->as.c, vtop->ctype, type)) {
                error("Couldn't explicitly convert types.");
                return;
            }
        } else {
            loadcast_vstack(NULL, type);
        }

        vtop->ctype = type;
    } else {
        expression(PREC_ASSIGNMENT);
        consume(TOKEN_RIGHT_PAREN, "Expected ')' after expression.");
    }
}

static void dot() {
    stackv_t *vtop = top_vstack();
    if (!isv_lvalue(vtop->type)) {
        error("Cannot access fields of a non-lvalue.");
        return;
    }

    if (is_array(vtop->ctype)) {
        consume(TOKEN_IDENTIFIER, "Expected field name after '.'.");

        if (!compare_tokens(parser.previous,
                            (token_t){.start = "len", .length = 3})) {
            error("Expected .len after array.");
            return;
        }

        int len = get_type_size(vtop->ctype) /
                  get_type_size(vtop->ctype & TYPE_BASE_MASK);

        vtop->type = VTYPE_CONST;
        vtop->ctype = TYPE_I32;
        vtop->offset = 0;
        vtop->as.c.i32 = len;

        return;
    }

    if (!is_type(vtop->ctype, TYPE_STRUCT)) {
        error("Expected a struct type before '.'.");
        return;
    }

    if (is_pointer(vtop->ctype)) {
        error("Cannot access fields of a pointer to a struct with '.'. Try "
              "'->'.");
        return;
    }

    consume(TOKEN_IDENTIFIER, "Expected field name after '.'.");
    token_t field_name = parser.previous;

    structdef_t *structdef = &compiler.structdefs[get_type_data(vtop->ctype)];
    fielddef_t *field = NULL;
    bool is_generic = has_generic_type(vtop->ctype);

    while (structdef != NULL && field == NULL) {
        for (int i = 0; i < structdef->field_count; i++) {
            if (compare_tokens(structdef->fields[i].name, field_name)) {
                field = &structdef->fields[i];
                break;
            }
        }

        structdef = structdef->base;
    }

    if (field == NULL) {
        error("Undefined field in struct.");
        return;
    }

    vtop->type |= VTYPE_FIELD;

    if (is_generic && is_type(field->type, TYPE_UNKNOWN)) {
        vtop->ctype = field->type | get_generic_type(vtop->ctype);
    } else {
        vtop->ctype = field->type;
    }

    if (!is_type(vtop->ctype, TYPE_FUN)) {
        vtop->offset += field->offset;
    }
}

static void arrow() {
    stackv_t *vtop = top_vstack();
    if (!is_pointer(vtop->ctype)) {
        error("Cannot dereference a non-pointer type.");
        return;
    }

    if (isv_lvalue(vtop->type)) {
        load_vstack(NULL);
    }

    vtop->type |= VTYPE_LVALUE;
    vtop->ctype &= ~TYPE_POINTER_FLAG;

    dot();
}

static void call() {
    stackv_t *vtop = top_vstack();

    if (!is_type(vtop->ctype, TYPE_FUN)) {
        error("Cannot call a non-function variable.");
        return;
    }

    if (!isv_lvalue(vtop->type)) {
        error("Cannot call a non-lvalue function.");
        return;
    }

    if (is_pointer(vtop->ctype)) {
        error("Cannot call a pointer to a function.");
        return;
    }

    fundef_t *fundef = &compiler.fundefs[get_type_data(vtop->ctype)];
    funtype_t *funtype = fundef->type;

    int current_param = 0;
    int additional_stack = 0;

    if (isv_field(vtop->type)) {
        vtop->type &= ~VTYPE_LVALUE;
        load_vstack(vtop);

        current_param++;
    }

    pop_vstack();

    while (!check(TOKEN_RIGHT_PAREN) && parser.current.type != TOKEN_EOF) {
        if (current_param >= funtype->param_count) {
            error("Too many arguments in function call.");
            return;
        }

        type_e param_type = funtype->params[current_param];
        int size = get_type_size(param_type);
        int offset = 0;

        if (is_struct(param_type)) { // prepare for copy
            offset = compiler.sstack_count + additional_stack;

            write_string("local.get $fp\n");
            compiler.used_fp = true;
            if (offset > 0) {
                write_i32_const(offset);
                iwrite_add(TYPE_I32);
            }
        }

        expression(PREC_ASSIGNMENT);
        if (!check(TOKEN_RIGHT_PAREN)) {
            consume(TOKEN_COMMA, "Expected ',' between arguments.");
        }

        loadcast_vstack(NULL, param_type);
        pop_vstack();

        if (is_struct(param_type)) {
            if (is_slice(param_type)) {
                write_string("i64.store\n");
            } else {
                write_i32_const(size);
                write_string("memory.copy\n");
            }

            write_string("local.get $fp\n");
            if (offset > 0) {
                write_i32_const(offset);
                iwrite_add(TYPE_I32);
            }

            additional_stack += size;
        }

        current_param++;
    }

    if (current_param < funtype->param_count) {
        error("Too few arguments in function call.");
        return;
    }

    if (additional_stack > 0) {
        int new_atleast = compiler.sstack_count + additional_stack;
        if (new_atleast > compiler.sstack_atleast) {
            compiler.sstack_atleast = new_atleast;
        }
    }

    stackv_t *vresult = push_vstack();
    vresult->type = VTYPE_STACK;
    vresult->ctype = funtype->return_type;
    vresult->offset = 0;

    if (is_struct(vresult->ctype)) {
        vresult->type |= VTYPE_LVALUE;
    }

    iwrite_call(fundef->name);
    consume(TOKEN_RIGHT_PAREN, "Expected ')' after function call.");
}

static void identifier() {
    sym_t *found = NULL;
    for (int i = compiler.sym_count - 1; i >= 0; --i) {
        if (compiler.syms[i].depth > compiler.scope_depth) {
            continue; // Skip locals that are out of scope
        }

        if (compare_tokens(compiler.syms[i].name, parser.previous)) {
            found = &compiler.syms[i];
            break;
        }
    }

    if (found == NULL) {
        error("Undefined variable.");
        return;
    }

    stackv_t *vresult = push_vstack();
    vresult->type = VTYPE_SYM | VTYPE_LVALUE;
    vresult->ctype = found->type;
    vresult->offset = 0;
    vresult->as.sym = found;
}

static void begin_scope() { compiler.scope_depth++; }

static void end_scope() { compiler.scope_depth--; }

static void block() {
    while (!check(TOKEN_RIGHT_BRACE) && !check(TOKEN_EOF)) {
        declaration();
    }

    consume(TOKEN_RIGHT_BRACE, "Expected '}' after block.");
}

static void address() {
    expression(PREC_UNARY);

    stackv_t *vtop = top_vstack();
    if (!isv_lvalue(vtop->type)) {
        error("Cannot take the address of a non-lvalue.");
        return;
    }

    if (isv_sym(vtop->type)) {
        sym_t *sym = vtop->as.sym;
        if (!iss_mem(sym) && !is_pointer(sym->type)) {
            error("Cannot take the address of a local variable that is not "
                  "on "
                  "the "
                  "stack. Try to add 'mem' keyword to the variable "
                  "declaration.");
            return;
        }
    }

    vtop->type &= ~VTYPE_LVALUE;
    vtop->ctype |= TYPE_POINTER_FLAG;
}

static void dereference() {
    expression(PREC_UNARY);

    stackv_t *vtop = top_vstack();
    lower_vstack(vtop, TYPE_POINTER_FLAG);

    if (!is_pointer(vtop->ctype)) {
        error("Cannot dereference a non-pointer type.");
        return;
    }

    if (isv_lvalue(vtop->type)) {
        load_vstack(NULL);
    }

    vtop->type |= VTYPE_LVALUE;
    vtop->ctype &= ~TYPE_POINTER_FLAG;
}

static void assignment() {
    stackv_t *vtarget = top_vstack();
    if (!isv_lvalue(vtarget->type)) {
        error("Invalid assignment target.");
        return;
    }

    vtarget->type &= ~VTYPE_LVALUE;
    load_vstack(vtarget);

    expression(PREC_ASSIGNMENT);

    loadcast_vstack(NULL, vtarget->ctype);
    store_vstack(NULL, NULL);

    pop_vstack();
    pop_vstack();
}

static void convert_token_assignment_to_binary(tokentype_e *token) {
    switch (*token) {
    case TOKEN_PLUS_EQUAL:
        *token = TOKEN_PLUS;
        break;
    case TOKEN_MINUS_EQUAL:
        *token = TOKEN_MINUS;
        break;
    case TOKEN_STAR_EQUAL:
        *token = TOKEN_STAR;
        break;
    case TOKEN_SLASH_EQUAL:
        *token = TOKEN_SLASH;
        break;
    case TOKEN_AMPERSAND_EQUAL:
        *token = TOKEN_AMPERSAND;
        break;
    case TOKEN_BAR_EQUAL:
        *token = TOKEN_BAR;
        break;
    case TOKEN_CARET_EQUAL:
        *token = TOKEN_CARET;
        break;
    case TOKEN_PERCENT_EQUAL:
        *token = TOKEN_PERCENT;
        break;
    default:
        error("Invalid assignment binary token");
        break;
    }
}

static void assignment_binary() {
    tokentype_e op_type = parser.previous.type;

    stackv_t *vtarget = top_vstack();
    if (!isv_lvalue(vtarget->type)) {
        error("Invalid assignment target.");
        return;
    }

    bool use_temp = isv_stack(vtarget->type);

    if (!use_temp) {
        dup_vstack();
    }

    vtarget->type &= ~VTYPE_LVALUE;
    load_vstack(vtarget);

    if (use_temp) {
        sym_t *temp = get_temp(TYPE_I32);
        iwrite_local_tee(temp - compiler.frame_ptr);
        iwrite_local_get(temp - compiler.frame_ptr);
        iwrite_load(vtarget->ctype);
    } else {
        load_vstack(NULL);
        pop_vstack();
    }

    expression(PREC_ASSIGNMENT);

    stackv_t *vvalue = top_vstack();

    if (!is_pointer(vtarget->ctype)) {
        loadcast_vstack(NULL, vtarget->ctype);
    } else {
        load_vstack(NULL);
    }
    pop_vstack();

    convert_token_assignment_to_binary(&op_type);

    if (op_type == TOKEN_AMPERSAND || op_type == TOKEN_BAR ||
        op_type == TOKEN_CARET || op_type == TOKEN_PERCENT) {
        bitwise(vtarget, vvalue, op_type);
    } else {
        arithmethic(vtarget, vvalue, op_type);
    }

    store_vstack(vtarget, NULL);

    pop_vstack();
    pop_vstack();
}

static void character() {
    stackv_t *vresult = push_vstack();
    vresult->type = VTYPE_CONST;
    vresult->ctype = TYPE_I8;
    vresult->offset = 0;

    char c = parser.previous.start[1];
    if (c == '\\' && parser.previous.length > 2) {
        switch (parser.previous.start[2]) {
        case 'n':
            c = '\n';
            break;
        case 't':
            c = '\t';
            break;
        case 'r':
            c = '\r';
            break;
        case '\\':
            c = '\\';
            break;
        case '\'':
            c = '\'';
            break;
        case '\"':
            c = '\"';
            break;
        case 'x': {
            if (parser.previous.length < 5) {
                error("Invalid hex escape sequence.");
                return;
            }

            char hex[3] = {parser.previous.start[3], parser.previous.start[4],
                           '\0'};
            c = (char)strtol(hex, NULL, 16);
            break;
        }
        default:
            error("Unknown escape sequence.");
            return;
        }
    }

    vresult->as.c.i8 = c;
}

static char *convert_to_data(const char *buffer, int length, int *out_length) {
    char *data = malloc(length + 1);
    int size = 0;

    *out_length = 0;

    for (int i = 0; i < length; i++) {
        char c = buffer[i];
        if (c == '\\' && i + 1 < length) {
            char next = buffer[i + 1];
            if (next == 'x') {
                data[size++] = '\\';

                if (i + 3 < length) {
                    data[size++] = buffer[i + 2];
                    data[size++] = buffer[i + 3];
                    i += 3;
                } else {
                    error("Invalid hex escape sequence.");
                    free(data);
                    return NULL;
                }
            } else if (next == 'n' || next == 't' || next == 'r' ||
                       next == '\\' || next == '\'' || next == '\"') {
                data[size++] = '\\';
                data[size++] = next;
                i++;
            } else {
                error("Unknown escape sequence.");
                free(data);
                return NULL;
            }
        } else if (c == '\n') {
            data[size++] = '\\';
            data[size++] = 'n';
        } else if (c == '\t') {
            data[size++] = '\\';
            data[size++] = 't';
        } else if (c == '\r') {
            data[size++] = '\\';
            data[size++] = 'r';
        } else {
            if (c == '\'' || c == '\"') {
                data[size++] = '\\';
            }
            data[size++] = c;
        }

        *out_length += 1;
    }

    data[size] = '\0';
    *out_length += 1;

    return data;
}

static void string() {
    stackv_t *vresult = push_vstack();
    vresult->type = VTYPE_CONST;
    vresult->offset = 0;

    int size = 0;
    char *data = convert_to_data(parser.previous.start + 1,
                                 parser.previous.length - 2, &size);

    if (data == NULL) {
        error("Failed to convert string literal.");
        return;
    }

    vresult->ctype = create_array_type(TYPE_I8, size);
    vresult->as.c.i32 = 16384 + compiler.data_offset;

    const_t *global = &compiler.consts[compiler.const_count++];
    global->ctype = CTYPE_CONST;
    global->type = vresult->ctype;
    global->offset = compiler.data_offset;
    global->as.c.ptr = (void *)data;

    compiler.data_offset += size;
}

static void bracket() {
    stackv_t *vtop = top_vstack();
    type_e element_type = get_generic_type(vtop->ctype);

    lower_vstack(vtop, TYPE_POINTER_FLAG);

    if (!is_pointer(vtop->ctype)) {
        error("Cannot index a non-pointer type.");
        return;
    }

    load_vstack(NULL);
    pop_vstack();

    expression(PREC_ASSIGNMENT);
    consume(TOKEN_RBRACKET, "Expected ']' after index expression.");

    stackv_t *vindex = top_vstack();
    if (!is_int_type(vindex->ctype)) {
        error("Index must be an integer type.");
        return;
    }

    load_vstack(NULL);
    pop_vstack();

    write_i32_const(get_type_size(element_type));

    iwrite_mul(TYPE_I32);
    iwrite_add(TYPE_I32);

    stackv_t *vresult = push_vstack();
    vresult->type = VTYPE_STACK | VTYPE_LVALUE;
    vresult->ctype = element_type;
    vresult->offset = 0;
}

static void sizeof_prefix() {
    consume(TOKEN_LEFT_PAREN, "Expected '(' after 'sizeof'.");

    type_e type = match_type();
    if (type == TYPE_UNKNOWN) {
        bool last_no_op = compiler.no_op;

        compiler.no_op = true;
        expression(PREC_ASSIGNMENT);
        compiler.no_op = last_no_op;

        stackv_t *vtop = top_vstack();
        pop_vstack();

        type = vtop->ctype;
    }

    int size = get_type_size(type);

    stackv_t *vresult = push_vstack();
    vresult->type = VTYPE_CONST;
    vresult->ctype = TYPE_I32;
    vresult->offset = 0;
    vresult->as.c.i32 = size;

    consume(TOKEN_RIGHT_PAREN, "Expected ')' after 'sizeof'.");
}

static void equality() {
    tokentype_e op_type = parser.previous.type;
    stackv_t *va = top_vstack();

    if (!is_numeric_type(va->ctype)) {
        error("Equality requires numeric operators.");
        return;
    }

    loadcast_vstack(NULL, va->ctype);
    pop_vstack();

    expression(PREC_EQUALITY + 1);

    stackv_t *vb = top_vstack();
    if (!is_numeric_type(vb->ctype)) {
        error("Equality requires numeric operators.");
        return;
    }

    loadcast_vstack(NULL, va->ctype);
    pop_vstack();

    switch (op_type) {
    case TOKEN_EQUAL_EQUAL:
        iwrite_equal(va->ctype);
        break;
    case TOKEN_BANG_EQUAL:
        iwrite_nequal(va->ctype);
        break;
    case TOKEN_GREATER:
        iwrite_greater(va->ctype);
        break;
    case TOKEN_LESS:
        iwrite_less(va->ctype);
        break;
    case TOKEN_GREATER_EQUAL:
        iwrite_greater_equal(va->ctype);
        break;
    case TOKEN_LESS_EQUAL:
        iwrite_less_equal(va->ctype);
        break;
    default:
        error("Expected an equality operator.");
        break;
    }

    stackv_t *vresult = push_vstack();
    vresult->type = VTYPE_STACK;
    vresult->ctype = TYPE_BOOL;
    vresult->offset = 0;
}

static void and() {
    load_vstack(NULL);
    pop_vstack();

    iwrite_ifr(TYPE_BOOL);
    expression(PREC_AND + 1);

    load_vstack(NULL);
    pop_vstack();
    iwrite_end();

    iwrite_else();
    iwrite_const(TYPE_BOOL, (const_u){.i32 = 0});
    iwrite_end();

    iwrite_end();

    stackv_t *vresult = push_vstack();
    vresult->type = VTYPE_STACK;
    vresult->ctype = TYPE_BOOL;
    vresult->offset = 0;
}

static void or() {
    load_vstack(NULL);
    pop_vstack();

    iwrite_ifr(TYPE_BOOL);
    iwrite_const(TYPE_BOOL, (const_u){.i32 = 1});
    iwrite_end();

    iwrite_else();

    expression(PREC_AND + 1);

    load_vstack(NULL);
    pop_vstack();

    iwrite_end();
    iwrite_end();

    stackv_t *vresult = push_vstack();
    vresult->type = VTYPE_STACK;
    vresult->ctype = TYPE_BOOL;
    vresult->offset = 0;
}

// i++ => i; i = i + 1;
// (*p)++ => *p; *p = *p + 1;
// (*(p + 1))++ => *(p + 1); *(p + 1) = *(p + 1) + 1;
static void postfix() {
    tokentype_e op_type = parser.previous.type;

    sym_t *temp = NULL;
    stackv_t *vtop = top_vstack();
    type_e return_type = vtop->ctype;

    if (!is_numeric_type(vtop->ctype)) {
        error("Postfix operator requires a numeric type.");
        return;
    }

    if (!isv_lvalue(vtop->type)) {
        error("Postfix operator requires an lvalue.");
        return;
    }

    dup_vstack();

    vtop->type &= ~VTYPE_LVALUE;
    load_vstack(vtop);

    // if not local, use temp
    if (isv_stack(vtop->type)) {
        temp = get_temp(TYPE_I32);
        iwrite_local_tee(temp - compiler.frame_ptr);
        iwrite_load(vtop->ctype);

        iwrite_local_get(temp - compiler.frame_ptr);
        iwrite_local_get(temp - compiler.frame_ptr);
        iwrite_load(vtop->ctype);
    } else {
        dup_vstack();

        load_vstack(NULL);
        pop_vstack();

        load_vstack(NULL);
    }

    pop_vstack();

    const_u c = get_one_const_for_type(vtop->ctype);

    if (op_type == TOKEN_PLUS_PLUS) {
        iwrite_const(vtop->ctype, c);
        iwrite_add(vtop->ctype);
    } else if (op_type == TOKEN_MINUS_MINUS) {
        iwrite_const(vtop->ctype, c);
        iwrite_sub(vtop->ctype);
    } else {
        error("Unsupported postfix operator.");
        return;
    }

    store_vstack(vtop, vtop);
    pop_vstack();

    stackv_t *vresult = push_vstack();
    vresult->type = VTYPE_STACK;
    vresult->ctype = return_type;
    vresult->offset = 0;
}

// ++i => i = i + 1; i;
// ++*p => *p = *p + 1; *p;
// ++(*(p + 1)) => *(p + 1) = *(p + 1) + 1; *(p + 1);
static void prefix() {
    tokentype_e op_type = parser.previous.type;
    expression(PREC_UNARY);

    sym_t *temp = NULL;
    stackv_t *vtop = top_vstack();
    type_e return_type = vtop->ctype;

    if (!is_numeric_type(vtop->ctype)) {
        error("Prefix operator requires a numeric type.");
        return;
    }

    if (!isv_lvalue(vtop->type)) {
        error("Prefix operator requires an lvalue.");
        return;
    }

    dup_vstack();

    vtop->type &= ~VTYPE_LVALUE;
    load_vstack(vtop);

    // if not local, use temp
    if (isv_stack(vtop->type)) {
        temp = get_temp(TYPE_I32);
        iwrite_local_tee(temp - compiler.frame_ptr);

        iwrite_local_get(temp - compiler.frame_ptr);
        iwrite_load(vtop->ctype);
    } else {
        dup_vstack();

        load_vstack(NULL);
        pop_vstack();
    }

    // +/- 1
    const_u c = get_one_const_for_type(vtop->ctype);

    if (op_type == TOKEN_PLUS_PLUS) {
        iwrite_const(vtop->ctype, c);
        iwrite_add(vtop->ctype);
    } else if (op_type == TOKEN_MINUS_MINUS) {
        iwrite_const(vtop->ctype, c);
        iwrite_sub(vtop->ctype);
    } else {
        error("Unsupported prefix operator.");
        return;
    }

    store_vstack(vtop, vtop);

    if (temp != NULL) {
        iwrite_local_get(temp - compiler.frame_ptr);
        iwrite_load(vtop->ctype);
    } else {
        load_vstack(NULL);
    }

    pop_vstack();
    pop_vstack();

    stackv_t *vresult = push_vstack();
    vresult->type = VTYPE_STACK;
    vresult->ctype = return_type;
    vresult->offset = 0;
}

parserule_t rules[] = {
    [TOKEN_LEFT_PAREN] = {group, call, PREC_CALL},
    [TOKEN_RIGHT_PAREN] = {NULL, NULL, PREC_NONE},
    [TOKEN_NUMBER] = {number, NULL, PREC_NONE},
    [TOKEN_PLUS] = {NULL, binary, PREC_TERM},
    [TOKEN_PLUS_PLUS] = {prefix, postfix, PREC_ACCESS},
    [TOKEN_MINUS_MINUS] = {prefix, postfix, PREC_ACCESS},
    [TOKEN_MINUS] = {unary, binary, PREC_TERM},
    [TOKEN_STAR] = {dereference, binary, PREC_FACTOR},
    [TOKEN_SLASH] = {NULL, binary, PREC_FACTOR},
    [TOKEN_IDENTIFIER] = {identifier, NULL, PREC_NONE},
    [TOKEN_SELF] = {identifier, NULL, PREC_NONE},
    [TOKEN_AMPERSAND] = {address, binary, PREC_BITWISE},
    [TOKEN_I32] = {NULL, NULL, PREC_NONE},
    [TOKEN_I64] = {NULL, NULL, PREC_NONE},
    [TOKEN_F32] = {NULL, NULL, PREC_NONE},
    [TOKEN_F64] = {NULL, NULL, PREC_NONE},
    [TOKEN_IF] = {NULL, NULL, PREC_NONE},
    [TOKEN_ELSE] = {NULL, NULL, PREC_NONE},
    [TOKEN_LEFT_BRACE] = {NULL, NULL, PREC_NONE},
    [TOKEN_RIGHT_BRACE] = {NULL, NULL, PREC_NONE},
    [TOKEN_COMMA] = {NULL, NULL, PREC_NONE},
    [TOKEN_SEMICOLON] = {NULL, NULL, PREC_NONE},
    [TOKEN_EQUAL] = {NULL, assignment, PREC_ASSIGNMENT},
    [TOKEN_ERROR] = {NULL, NULL, PREC_NONE},
    [TOKEN_BOOL] = {NULL, NULL, PREC_NONE},
    [TOKEN_TRUE] = {boolean, NULL, PREC_NONE},
    [TOKEN_FALSE] = {boolean, NULL, PREC_NONE},
    [TOKEN_EOF] = {NULL, NULL, PREC_NONE},
    [TOKEN_STRUCT] = {NULL, NULL, PREC_NONE},
    [TOKEN_DOT] = {NULL, dot, PREC_ACCESS},
    [TOKEN_ARROW] = {NULL, arrow, PREC_ACCESS},
    [TOKEN_CHAR_LITERAL] = {character, NULL, PREC_NONE},
    [TOKEN_STRING_LITERAL] = {string, NULL, PREC_NONE},
    [TOKEN_VOID] = {NULL, NULL, PREC_NONE},
    [TOKEN_LBRACKET] = {NULL, bracket, PREC_ACCESS},
    [TOKEN_RBRACKET] = {NULL, NULL, PREC_NONE},
    [TOKEN_BANG] = {unary, NULL, PREC_UNARY},
    [TOKEN_SIZEOF] = {sizeof_prefix, NULL, PREC_NONE},
    [TOKEN_EQUAL_EQUAL] = {NULL, equality, PREC_EQUALITY},
    [TOKEN_BANG_EQUAL] = {NULL, equality, PREC_EQUALITY},
    [TOKEN_GREATER] = {NULL, equality, PREC_COMPARISON},
    [TOKEN_LESS] = {NULL, equality, PREC_COMPARISON},
    [TOKEN_GREATER_EQUAL] = {NULL, equality, PREC_COMPARISON},
    [TOKEN_LESS_EQUAL] = {NULL, equality, PREC_COMPARISON},
    [TOKEN_AND] = {NULL, and, PREC_AND},
    [TOKEN_OR] = {NULL, or, PREC_AND},
    [TOKEN_BAR] = {NULL, binary, PREC_BITWISE},
    [TOKEN_CARET] = {NULL, binary, PREC_BITWISE},
    [TOKEN_PERCENT] = {NULL, binary, PREC_FACTOR},
    [TOKEN_PLUS_EQUAL] = {NULL, assignment_binary, PREC_ASSIGNMENT},
    [TOKEN_MINUS_EQUAL] = {NULL, assignment_binary, PREC_ASSIGNMENT},
    [TOKEN_STAR_EQUAL] = {NULL, assignment_binary, PREC_ASSIGNMENT},
    [TOKEN_SLASH_EQUAL] = {NULL, assignment_binary, PREC_ASSIGNMENT},
    [TOKEN_AMPERSAND_EQUAL] = {NULL, assignment_binary, PREC_ASSIGNMENT},
    [TOKEN_BAR_EQUAL] = {NULL, assignment_binary, PREC_ASSIGNMENT},
    [TOKEN_CARET_EQUAL] = {NULL, assignment_binary, PREC_ASSIGNMENT},
    [TOKEN_PERCENT_EQUAL] = {NULL, assignment_binary, PREC_ASSIGNMENT},
};

static parserule_t *get_rule(tokentype_e type) { return &rules[type]; }

static void if_statement() {
    consume(TOKEN_LEFT_PAREN, "Expected '(' after 'if'.");
    expression(PREC_ASSIGNMENT);
    consume(TOKEN_RIGHT_PAREN, "Expected ')' after condition.");

    load_vstack(NULL);
    pop_vstack();

    iwrite_if();

    consume(TOKEN_LEFT_BRACE, "Expected '{' after 'if' condition.");

    begin_scope();
    block();
    end_scope();

    iwrite_end();

    bool had_else = false;
    int depth = 0;

    while (match(TOKEN_ELSE)) {
        if (had_else) {
            error("Condition clauses after 'else' are not allowed.");
            return;
        }

        bool is_elseif = false;
        iwrite_else();

        if (match(TOKEN_IF)) {
            is_elseif = true;

            consume(TOKEN_LEFT_PAREN, "Expected '(' after 'else if'.");
            expression(PREC_ASSIGNMENT);
            consume(TOKEN_RIGHT_PAREN,
                    "Expected ')' after 'else if' condition.");

            load_vstack(NULL);
            pop_vstack();

            iwrite_if();

            depth++; // for if
        } else {
            had_else = true;
        }

        consume(TOKEN_LEFT_BRACE, "Expected '{' after 'else if' condition.");

        begin_scope();
        block();
        end_scope();

        if (is_elseif) {
            iwrite_end(); // closes then
        }

        depth++; // for else or elseif
    }

    for (int i = 0; i <= depth; i++) {
        iwrite_end();
    }
}

static void while_statement() {
    int loop_label = compiler.loop_counter++;
    int block_label = compiler.loop_counter++;

    iwrite_loop(loop_label);
    iwrite_block(block_label);

    consume(TOKEN_LEFT_PAREN, "Expected '(' after 'while'.");
    expression(PREC_ASSIGNMENT);
    consume(TOKEN_RIGHT_PAREN, "Expected ')' after condition.");

    load_vstack(NULL);
    pop_vstack();

    iwrite_negate();
    iwrite_jmpif(block_label);

    consume(TOKEN_LEFT_BRACE, "Expected '{' after 'while' condition.");

    begin_scope();
    block();
    end_scope();

    iwrite_jmp(loop_label);
    iwrite_end();
    iwrite_end();
}

static void for_statement() {
    begin_scope();
    consume(TOKEN_LEFT_PAREN, "Expected '(' after 'for'.");

    if (!check(TOKEN_SEMICOLON)) {
        declaration();
    } else {
        advance(); // Consume the semicolon
    }

    int loop_label = compiler.loop_counter++;
    int block_label = compiler.loop_counter++;

    iwrite_loop(loop_label);
    iwrite_block(block_label);

    if (!check(TOKEN_SEMICOLON)) {
        expression(PREC_ASSIGNMENT);

        load_vstack(NULL);
        pop_vstack();

        iwrite_negate();
        iwrite_jmpif(block_label);
    }

    consume(TOKEN_SEMICOLON, "Expected ';' after loop condition.");

    char *inc_code = NULL;
    int inc_code_length = 0;

    if (!check(TOKEN_RIGHT_PAREN)) {
        char *checkpoint = compiler.current;
        expression_statement();

        inc_code_length = compiler.current - checkpoint;
        inc_code = (char *)malloc(inc_code_length);
        if (inc_code == NULL) {
            error("Memory allocation failed for increment code.");
            return;
        }

        memcpy(inc_code, checkpoint, inc_code_length);
        compiler.current = checkpoint;
    }
    consume(TOKEN_RIGHT_PAREN, "Expected ')' after 'for' clauses.");

    consume(TOKEN_LEFT_BRACE, "Expected '{' after 'for' clauses.");
    begin_scope();
    block();
    end_scope();

    if (inc_code_length > 0) {
        memcpy(compiler.current, inc_code, inc_code_length);
        compiler.current += inc_code_length;

        free(inc_code);
    }

    iwrite_jmp(loop_label);
    iwrite_end();
    iwrite_end();

    end_scope();
}

static void named_var(type_e type, bool is_mem) {
    token_t name = parser.previous;
    bool is_top = compiler.scope_depth == 0;

    sym_t *sym = &compiler.syms[compiler.sym_count++];
    sym->name = name;
    sym->type = type;
    sym->flags =
        (is_mem || is_struct(type) || is_array(type)) ? SFLAG_MEM : SFLAG_NONE;
    sym->depth = compiler.scope_depth;

    if (is_top) {
        sym->flags |= SFLAG_ABSOLUTE | SFLAG_MEM;
        sym->payload = 16384 + compiler.data_offset;

        const_t *global_const = &compiler.consts[compiler.const_count++];

        global_const->type = type;
        global_const->ctype = CTYPE_UNINITIALIZED;
        global_const->offset = compiler.data_offset;

        compiler.data_offset += get_type_size(type);

        if (match(TOKEN_EQUAL)) {
            int last_consts = compiler.const_count;

            expression(PREC_ASSIGNMENT);

            stackv_t *vtop = top_vstack();
            pop_vstack();

            if (vtop->ctype == type && compiler.const_count > last_consts) {
                for (int i = 0; i < compiler.const_count - last_consts; i++) {
                    const_t *first = &compiler.consts[last_consts - 1 + i];
                    const_t *second = &compiler.consts[last_consts + i];

                    first->ctype = second->ctype;
                    first->as = second->as;
                }

                compiler.data_offset -= get_type_size(type);
                compiler.const_count -= 1;

                return;
            }

            if (isv_lvalue(vtop->type)) {
                error("Cannot assign an lvalue to a top variable.");
                return;
            }

            if (isv_sym(vtop->type) && iss_lazy(vtop->as.sym)) {
                if (is_array(type)) {
                    error("Cannot assign lazy value to array type.");
                    return;
                }

                global_const->ctype = CTYPE_LAZY;
                global_const->as.vlazy = *vtop;
            } else {
                if (!convert_to_const(vtop)) {
                    error("Top variable initializers must be constant "
                          "expressions.");
                    return;
                }

                global_const->ctype = CTYPE_CONST;
                if (vtop->ctype != type) {
                    if (!cast_const(&vtop->as.c, vtop->ctype, type)) {
                        error("Couldn't cast global variable.");
                        return;
                    }
                }

                global_const->as.c = vtop->as.c;
            }
        }

        return;
    } else if (iss_mem(sym)) {
        sym->payload = compiler.sstack_count;
        compiler.sstack_count += get_type_size(type);
    }

    if (match(TOKEN_EQUAL)) {
        stackv_t *vtarget = push_vstack();
        vtarget->type = VTYPE_SYM | VTYPE_LVALUE;
        vtarget->ctype = sym->type;
        vtarget->offset = 0;
        vtarget->as.sym = sym;

        assignment();
    }
}

static token_t create_struct_func_name(token_t struct_name, token_t func_name) {
    int total_length = struct_name.length + 1 + func_name.length;
    char *combined = (char *)malloc(total_length + 1);
    if (!combined) {
        error("Memory allocation failed for struct function name.");
        return (token_t){.start = NULL, .length = 0};
    }

    memcpy(combined, struct_name.start, struct_name.length);
    combined[struct_name.length] = '_';
    memcpy(combined + struct_name.length + 1, func_name.start,
           func_name.length);
    combined[total_length] = '\0';

    return (token_t){.start = combined, .length = total_length};
}

static void function(token_t name, funtype_t *type, structdef_t *structdef) {
    if (compiler.scope_depth > 0) {
        error("Functions cannot be declared inside other functions or "
              "blocks.");
        return;
    }

    if (type == NULL) {
        error("Function type is NULL.");
        return;
    }

    if (!last_funtype_named) {
        error("Function declaration must have named parameters.");
        return;
    }

    if (structdef == NULL) {
        sym_t *sym = &compiler.syms[compiler.sym_count++];
        sym->name = name;
        sym->type = create_type(TYPE_FUN, false, compiler.fundef_count);
        sym->flags = SFLAG_NONE;
        sym->depth = compiler.scope_depth;
    }

    write_string("(func $");
    write_token(name);
    write_string(" ");

    compiler.sstack_count = 0;
    compiler.sstack_atleast = 0;
    compiler.return_idx = compiler.loop_counter++;
    compiler.used_fp = false;

    int last_fixup_count = compiler.fixup_count;
    int frame_ptr = compiler.sym_count;
    sym_t *last_frame_ptr = compiler.frame_ptr;

    compiler.frame_ptr = &compiler.syms[frame_ptr];

    fundef_t *fundef = &compiler.fundefs[compiler.fundef_count++];
    fundef->name = name;
    fundef->type = type;
    fundef->is_imported = false;

    for (int i = 0; i < type->param_count; ++i) {
        type_e param_type = type->params[i];
        token_t param_name = temp_token[i];
        bool is_mem = temp_bool[i] && !is_struct(param_type);

        write_string("(param $");
        write_int(compiler.sym_count - frame_ptr);
        write_string(" ");
        write_type(param_type);
        write_string(")");

        sym_t *sym = &compiler.syms[compiler.sym_count++];
        sym->name = param_name;
        sym->type = param_type;
        sym->flags = SFLAG_PARAM;
        sym->depth = compiler.scope_depth;

        if (is_mem) {
            sym->flags |= SFLAG_MEM;
            sym->payload = compiler.sstack_count;
            compiler.sstack_count += get_type_size(param_type);
        }
    }

    if (type->return_type != TYPE_VOID) {
        write_string(" (result ");
        write_type(type->return_type);
        write_string(")");
    }

    write_string("\n");
    consume(TOKEN_LEFT_BRACE, "Expected '{' before function body.");

    char *checkpoint = compiler.current;

    begin_scope();
    block();
    end_scope();

    int frame_size = compiler.sstack_count > compiler.sstack_atleast
                         ? compiler.sstack_count
                         : compiler.sstack_atleast;

    int body_count = compiler.current - checkpoint;
    char *scratch = malloc(body_count);
    memcpy(scratch, checkpoint, body_count);

    compiler.current = checkpoint;

    if (frame_size > 0) {
        compiler.used_fp = true;
    }

    if (compiler.used_fp) {
        write_string("(local $fp i32)\n");
    }

    for (int i = frame_ptr; i < compiler.sym_count; i++) {
        sym_t *sym = &compiler.syms[i];

        if (!iss_mem(sym) && !iss_param(sym)) {
            write_string("(local $");
            write_int(i - frame_ptr);
            write_string(" ");
            write_type(sym->type);
            write_string(")\n");
        }
    }

    if (frame_size > 0) {
        write_string("global.get $__sp\n");
        write_i32_const(frame_size);
        write_string("i32.sub\n");
        write_string("local.tee $fp\n");
        write_string("global.set $__sp\n");
    }

    iwrite_block(compiler.return_idx);
    if (type->return_type != TYPE_VOID) {
        write_string("(result ");
        write_type(type->return_type);
        write_string(")\n");
    }

    for (int i = compiler.sym_count - 1; i >= frame_ptr; --i) {
        sym_t *sym = &compiler.syms[i];
        if (iss_mem(sym) && iss_param(sym)) {
            write_string("local.get $fp\n");
            write_i32_add(sym->payload);
            iwrite_local_get(i - frame_ptr);
            iwrite_store(sym->type, is_struct(sym->type));
        }
    }

    int header_size = compiler.current - checkpoint;

    for (int i = last_fixup_count; i < compiler.fixup_count; ++i) {
        fixup_t *fixup = &compiler.fixups[i];
        fixup->offset += header_size;
    }

    memcpy(compiler.current, scratch, body_count);
    free(scratch);

    compiler.current += body_count;

    iwrite_end();

    if (frame_size > 0) {
        write_string("local.get $fp\n");
        write_i32_const(frame_size);
        write_string("i32.add\n");
        write_string("global.set $__sp\n");
    }

    compiler.sym_count = frame_ptr;
    compiler.frame_ptr = last_frame_ptr;
    compiler.used_fp = false;

    write_string(")\n");
}

static void typed_declaration(type_e decl_type, bool is_mem) {
    if (!compiler.wrote_default_memory) {
        write_default_memory();
        compiler.wrote_default_memory = true;
    }

    consume(TOKEN_IDENTIFIER, "Expected variable name.");

    named_var(decl_type, is_mem);
    consume(TOKEN_SEMICOLON, "Expected ';' after declaration.");
}

static void fun_declaration() {
    if (!compiler.wrote_default_memory) {
        write_default_memory();
        compiler.wrote_default_memory = true;
    }

    funtype_t *funtype = parse_funtype(NULL);
    if (funtype == NULL) {
        error("Failed to parse function type.");
        return;
    }

    consume(TOKEN_IDENTIFIER, "Expected function name.");
    token_t func_name = parser.previous;

    if (check(TOKEN_LEFT_BRACE)) {
        if (!last_funtype_named) {
            error("All function declaration parameters must have names.");
            return;
        }

        function(func_name, funtype, NULL);
    } else {
        error("Function variables not supported yet.");
        return;
    }
}

static void mem_declaration() {
    type_e decl_type = match_type();
    if (!decl_type) {
        error("Expected a type for memory declaration.");
        return;
    }

    typed_declaration(decl_type, true);
}

static void struct_declaration() {
    if (compiler.scope_depth > 0) {
        error("Structs cannot be declared inside functions or blocks.");
        return;
    }

    if (!compiler.wrote_default_memory) {
        write_default_memory();
        compiler.wrote_default_memory = true;
    }

    consume(TOKEN_IDENTIFIER, "Expected struct name.");
    token_t struct_name = parser.previous;

    int field_capacity = 0;
    bool had_function = false;

    structdef_t *structdef = &compiler.structdefs[compiler.structdef_count++];
    structdef->name = struct_name;
    structdef->size = 0;
    structdef->fields = NULL;
    structdef->field_count = 0;
    structdef->base = NULL;

    if (match(TOKEN_COLON)) {
        consume(TOKEN_IDENTIFIER, "Expected base struct name after ':'.");
        token_t base_name = parser.previous;

        structdef_t *base_struct = NULL;
        for (int i = 0; i < compiler.structdef_count; i++) {
            if (compare_tokens(compiler.structdefs[i].name, base_name)) {
                base_struct = &compiler.structdefs[i];
                break;
            }
        }

        if (base_struct == NULL) {
            error("Base struct not found.");
            return;
        }

        structdef->base = base_struct;
        structdef->size = base_struct->size;
    }

    consume(TOKEN_LEFT_BRACE, "Expected '{' after struct name.");

    while (!check(TOKEN_RIGHT_BRACE) && !check(TOKEN_EOF)) {
        if (structdef->field_count >= field_capacity) {
            field_capacity = field_capacity < 8 ? 8 : field_capacity * 2;
            structdef->fields =
                realloc(structdef->fields, sizeof(fielddef_t) * field_capacity);
        }

        type_e field_type;
        if ((field_type = match_type())) {
            if (had_function) {
                error("Struct variables cannot be declared after a "
                      "function.");
                return;
            }

            consume(TOKEN_IDENTIFIER, "Expected field name.");

            token_t field_name = parser.previous;

            fielddef_t *field = &structdef->fields[structdef->field_count++];
            field->name = field_name;
            field->type = field_type;
            field->offset = structdef->size;

            structdef->size += get_type_size(field_type);

            consume(TOKEN_SEMICOLON, "Expected ';' after struct field.");
        } else if (match(TOKEN_FUN)) {
            had_function = true;

            funtype_t *funtype = parse_funtype(structdef);
            if (funtype == NULL) {
                error("Failed to parse function type.");
                return;
            }

            consume(TOKEN_IDENTIFIER, "Expected function name.");
            token_t field_name = parser.previous;

            fielddef_t *field = &structdef->fields[structdef->field_count++];
            field->name = field_name;
            field->type = create_type(TYPE_FUN, false, compiler.fundef_count);
            field->offset = 0;

            function(create_struct_func_name(struct_name, field_name), funtype,
                     structdef);
        } else {
            error("Expected a type for struct field.");
            return;
        }
    }

    consume(TOKEN_RIGHT_BRACE, "Expected '}' after struct fields.");
}

static void return_statement() {
    if (compiler.scope_depth == 0) {
        error("Return statement cannot be used outside of a function.");
        return;
    }

    if (match(TOKEN_SEMICOLON)) {
        iwrite_jmp(compiler.return_idx);
        return;
    }

    expression(PREC_ASSIGNMENT);
    consume(TOKEN_SEMICOLON, "Expected ';' after return statement.");

    stackv_t *vtop = top_vstack();
    if (is_struct(vtop->ctype)) {
        vtop->type &= ~VTYPE_LVALUE;
    }

    load_vstack(NULL);
    pop_vstack();

    iwrite_jmp(compiler.return_idx);
}

static void add_import_fn(const char *module, int module_len, const char *name,
                          int name_len, funtype_t *funtype) {
    sym_t *sym = &compiler.syms[compiler.sym_count++];
    sym->name.start = name;
    sym->name.length = name_len;
    sym->type = create_type(TYPE_FUN, false, compiler.fundef_count);
    sym->flags = SFLAG_NONE;
    sym->depth = 0;

    fundef_t *fundef = &compiler.fundefs[compiler.fundef_count++];
    fundef->name.start = name;
    fundef->name.length = name_len;
    fundef->type = funtype;
    fundef->is_imported = true;

    write_string("(import \"");
    write_string_length(module, module_len);
    write_string("\" \"");
    write_string_length(name, name_len);
    write_string("\" (func $");
    write_string_length(name, name_len);
    write_string(" ");

    if (funtype->param_count > 0) {
        write_string("(param");
        for (int i = 0; i < funtype->param_count; i++) {
            write_string(" ");
            write_type(funtype->params[i]);
        }

        write_string(")");
    }

    if (funtype->return_type != TYPE_VOID) {
        write_string(" (result ");
        write_type(funtype->return_type);
        write_string(")");
    }

    write_string("))\n");
}

static void import_statement() {
    if (compiler.wrote_default_memory) {
        error("Import statements can only appear before any declaration.");
        return;
    }

    consume(TOKEN_STRING_LITERAL, "Expected module name after 'import'.");
    token_t module_name = parser.previous;

    consume(TOKEN_LEFT_BRACE, "Expected '{' after module name.");

    while (!check(TOKEN_RIGHT_BRACE) && !check(TOKEN_EOF)) {
        if (!match(TOKEN_FUN)) {
            error("Expected function declaration inside module import.");
            return;
        }

        funtype_t *funtype = parse_funtype(NULL);
        if (funtype == NULL) {
            error("Failed to parse function type.");
            return;
        }

        consume(TOKEN_IDENTIFIER, "Expected function name after type.");
        token_t function_name = parser.previous;

        consume(TOKEN_SEMICOLON, "Expected ';' after function declaration.");

        add_import_fn(module_name.start + 1, module_name.length - 2,
                      function_name.start, function_name.length, funtype);
    }

    consume(TOKEN_RIGHT_BRACE, "Expected '}' after module import.");
}

static void expression_statement() {
    expression(PREC_ASSIGNMENT);

    if (compiler.stack_count > 0) {
        stackv_t *vtop = top_vstack();
        load_vstack(vtop);

        if (isv_stack(vtop->type) && !is_type(vtop->ctype, TYPE_VOID)) {
            iwrite_drop();
        }

        pop_vstack();
    }
}

static void declaration() {
    type_e decl_type;

    if (match(TOKEN_STRUCT)) {
        struct_declaration();
    } else if (match(TOKEN_MEM)) {
        mem_declaration();
    } else if (match(TOKEN_FUN)) {
        fun_declaration();
    } else if ((decl_type = match_type())) {
        typed_declaration(decl_type, false);
    } else {
        if (match(TOKEN_IMPORT)) {
            import_statement();
        } else if (match(TOKEN_IF)) {
            if_statement();
        } else if (match(TOKEN_WHILE)) {
            while_statement();
        } else if (match(TOKEN_FOR)) {
            for_statement();
        } else if (match(TOKEN_RETURN)) {
            return_statement();
        } else {
            expression_statement();
            consume(TOKEN_SEMICOLON,
                    "Expected ';' after expression statement.");
        }
    }
}

static void module() {
    write_string("(module\n");

    sym_t *heap_base_sym = &compiler.syms[compiler.sym_count++];
    heap_base_sym->name.start = "__heap_base";
    heap_base_sym->name.length = 11;
    heap_base_sym->type = TYPE_I8 | TYPE_POINTER_FLAG;
    heap_base_sym->flags = SFLAG_ABSOLUTE | SFLAG_MEM | SFLAG_LAZY;
    heap_base_sym->depth = 0;

    structdef_t *slice_def = &compiler.structdefs[SLICE_STRUCT_IDX];
    slice_def->name =
        (token_t){.start = NULL, .length = 0, .type = TOKEN_NONE, .line = 0};
    slice_def->size = 8;
    slice_def->base = NULL;
    slice_def->field_count = 2;
    slice_def->fields = (fielddef_t *)malloc(sizeof(fielddef_t) * 2);

    fielddef_t *ptr_field = &slice_def->fields[0];
    ptr_field->name = (token_t){
        .start = "ptr", .length = 3, .type = TOKEN_IDENTIFIER, .line = 0};
    ptr_field->type = TYPE_UNKNOWN | TYPE_POINTER_FLAG;
    ptr_field->offset = 0;

    fielddef_t *len_field = &slice_def->fields[1];
    len_field->name = (token_t){
        .start = "len", .length = 3, .type = TOKEN_IDENTIFIER, .line = 0};
    len_field->type = TYPE_I32;
    len_field->offset = 4;

    while (parser.current.type != TOKEN_EOF && !parser.had_error) {
        declaration();
    }

    if (parser.had_error) {
        return;
    }

    heap_base_sym->payload = 16384 + compiler.data_offset;
    heap_base_sym->flags &= ~SFLAG_LAZY;

    for (int i = 0; i < compiler.fixup_count; i++) {
        fixup_t *fixup = &compiler.fixups[i];
        char *buffer = compiler.buffer + fixup->offset;
        sym_t *sym = fixup->sym;

        if (!iss_absolute(sym)) {
            error("Symbol is not absolute and cannot be used in a fixup.");
            continue;
        }

        if (iss_lazy(sym)) {
            error("Symbol is still lazy and cannot be used in a fixup.");
            continue;
        }

        int v = sym->payload;
        char *last = buffer + 8;

        while (v > 0 && last != buffer) {
            int digit = v % 10;
            *last = '0' + digit;
            v /= 10;
            last--;
        }

        if (v > 0) {
            error("Fixup value is too large to fit in the buffer.");
            continue;
        }

        *last = ' ';
        while (last != buffer) {
            last--;
            *last = ' ';
        }
    }

    for (int i = 0; i < compiler.const_count; i++) {
        const_t *const_value = &compiler.consts[i];

        if (const_value->ctype == CTYPE_LAZY) {
            stackv_t *vlazy = &const_value->as.vlazy;
            if (!convert_to_const(vlazy)) {
                error("Lazy constant could not be converted to a constant.");
                continue;
            }

            const_value->ctype = CTYPE_CONST;

            if (vlazy->ctype != const_value->type) {
                const_value->as.c = vlazy->as.c;

                if (!cast_const(&const_value->as.c, vlazy->ctype,
                                const_value->type)) {
                    error("Couldn't cast lazy variable.");
                    return;
                }
            } else {
                const_value->as.c = vlazy->as.c;
            }
        }

        write_string("(data (i32.const ");
        write_int(16384 + const_value->offset);
        write_string(") \"");

        if (const_value->ctype == CTYPE_UNINITIALIZED) {
            int size = get_type_size(const_value->type);
            for (int j = 0; j < size; j++) {
                write_string("\\00");
            }
        } else if (is_array(const_value->type)) {
            const char *str = const_value->as.c.ptr;

            write_string(str);
            write_string("\\00");

            free((void *)str);
        } else if (const_value->ctype != CTYPE_CONST) {
            error("Unsupported constant type for data segment creation.");
            continue;
        } else if (is_pointer(const_value->type)) {
            const_u *c = &const_value->as.c;
            write_bytes(&c->i32, sizeof(c->i32));
        } else if (is_slice(const_value->type)) {
            slice_t *slice = &const_value->as.c.slice;
            write_bytes(&slice->ptr, sizeof(slice->ptr));
            write_bytes(&slice->len, sizeof(slice->len));
        } else if (is_type(const_value->type, TYPE_I32)) {
            const_u *c = &const_value->as.c;
            write_bytes(&c->i32, sizeof(c->i32));
        } else if (is_type(const_value->type, TYPE_I8)) {
            const_u *c = &const_value->as.c;
            write_bytes(&c->i8, sizeof(c->i8));
        } else if (is_type(const_value->type, TYPE_I16)) {
            const_u *c = &const_value->as.c;
            write_bytes(&c->i16, sizeof(c->i16));
        } else if (is_type(const_value->type, TYPE_I64)) {
            const_u *c = &const_value->as.c;
            write_bytes(&c->i64, sizeof(c->i64));
        } else if (is_type(const_value->type, TYPE_F32)) {
            const_u *c = &const_value->as.c;
            write_bytes(&c->f32, sizeof(c->f32));
        } else if (is_type(const_value->type, TYPE_F64)) {
            const_u *c = &const_value->as.c;
            write_bytes(&c->f64, sizeof(c->f64));
        } else if (is_type(const_value->type, TYPE_BOOL)) {
            const_u *c = &const_value->as.c;
            uint8_t v = c->i8 != 0 ? 1 : 0;
            write_bytes(&v, sizeof(v));
        } else {
            error("Unsupported constant type for data segment creation.");
        }

        write_string("\")\n");
    }

    write_string("(global $__sp (mut i32) (i32.const 16384))\n");
    write_string("(global $__heap_base i32 (i32.const ");
    write_int(heap_base_sym->payload);
    write_string("))\n");

    write_string("(export \"memory\" (memory $0))\n");
    for (int i = 0; i < compiler.fundef_count; ++i) {
        fundef_t *def = &compiler.fundefs[i];
        if (def->is_imported) {
            continue;
        }

        write_string("(export \"");
        write_string_length(def->name.start, def->name.length);
        write_string("\" (func $");
        write_string_length(def->name.start, def->name.length);
        write_string("))\n");
    }

    write_string(")");
}

char *compile(const char *source) {
#ifdef DEBUG_COMPILE_TIME
    clock_t now = clock();
#endif

    compiler_free();

    lexer_init(source);
    compiler_init();

    parser.had_error = false;

    advance();
    module();

#ifdef DEBUG_COMPILE_TIME
    now = clock() - now;
    printf("Compilation time: %.2f ms\n",
           (double)now / CLOCKS_PER_SEC * 1000.0);
#endif

    *compiler.current = '\0';
    return parser.had_error ? NULL : compiler.buffer;
}
