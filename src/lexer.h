#ifndef yc_lexer_c
#define yc_lexer_c

#include <stdbool.h>

typedef enum {
    TOKEN_NONE,
    TOKEN_LEFT_PAREN, TOKEN_RIGHT_PAREN,
    TOKEN_LEFT_BRACE, TOKEN_RIGHT_BRACE,
    TOKEN_PLUS, TOKEN_PLUS_PLUS, TOKEN_MINUS, TOKEN_MINUS_MINUS, TOKEN_STAR, TOKEN_SLASH,
    TOKEN_AMPERSAND, TOKEN_BAR, TOKEN_DOT, TOKEN_BANG, TOKEN_CARET, TOKEN_PERCENT,
    TOKEN_EQUAL, TOKEN_COLON, TOKEN_SEMICOLON, TOKEN_COMMA,
    TOKEN_EQUAL_EQUAL, TOKEN_BANG_EQUAL, TOKEN_GREATER, TOKEN_GREATER_EQUAL, TOKEN_LESS, TOKEN_LESS_EQUAL,
    TOKEN_AND, TOKEN_OR,
    TOKEN_NUMBER, TOKEN_TRUE, TOKEN_FALSE,
    TOKEN_IDENTIFIER, TOKEN_MEM,
    TOKEN_IF, TOKEN_ELSE,
    TOKEN_STRUCT, TOKEN_SELF,
    TOKEN_CHAR_LITERAL, TOKEN_STRING_LITERAL,
    TOKEN_LBRACKET, TOKEN_RBRACKET,
    TOKEN_ARROW,
    TOKEN_IMPORT, TOKEN_FUN,
    TOKEN_VOID, TOKEN_BOOL, TOKEN_I8, TOKEN_I16, TOKEN_I32, TOKEN_I64, TOKEN_F32, TOKEN_F64,
    TOKEN_WHILE, TOKEN_FOR, TOKEN_RETURN, TOKEN_SIZEOF,
    TOKEN_ERROR, TOKEN_EOF,
} tokentype_e;

typedef struct {
    const char *start;
    const char *current;

    int line;
} lexer_t;

typedef struct {
    tokentype_e type;
    const char* start;
    int length;
    int line;
} token_t;

void lexer_init(const char *source);
token_t lexer_token();

bool compare_tokens(token_t self, token_t other);

#endif
