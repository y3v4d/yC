#include "debug.h"
#include "lexer.h"

#include <stdio.h>
#include <string.h>

static void print_token_type(tokentype_e type) {
    switch (type) {
    case TOKEN_NONE:
        printf("TOKEN_NONE");
        break;
    case TOKEN_PLUS:
        printf("TOKEN_PLUS");
        break;
    case TOKEN_MINUS:
        printf("TOKEN_MINUS");
        break;
    case TOKEN_STAR:
        printf("TOKEN_STAR");
        break;
    case TOKEN_SLASH:
        printf("TOKEN_SLASH");
        break;
    case TOKEN_NUMBER:
        printf("TOKEN_NUMBER");
        break;
    case TOKEN_ERROR:
        printf("TOKEN_ERROR");
        break;
    case TOKEN_EOF:
        printf("TOKEN_EOF");
        break;
    case TOKEN_LEFT_PAREN:
        printf("TOKEN_LEFT_PAREN");
        break;
    case TOKEN_RIGHT_PAREN:
        printf("TOKEN_RIGHT_PAREN");
        break;
    case TOKEN_I32:
        printf("TOKEN_I32");
        break;
    case TOKEN_I64:
        printf("TOKEN_I64");
        break;
    case TOKEN_F32:
        printf("TOKEN_F32");
        break;
    case TOKEN_F64:
        printf("TOKEN_F64");
        break;
    case TOKEN_IDENTIFIER:
        printf("TOKEN_IDENTIFIER");
        break;
    case TOKEN_EQUAL:
        printf("TOKEN_EQUAL");
        break;
    case TOKEN_SEMICOLON:
        printf("TOKEN_SEMICOLON");
        break;
    case TOKEN_LEFT_BRACE:
        printf("TOKEN_LEFT_BRACE");
        break;
    case TOKEN_RIGHT_BRACE:
        printf("TOKEN_RIGHT_BRACE");
        break;
    case TOKEN_COMMA:
        printf("TOKEN_COMMA");
        break;
    case TOKEN_IF:
        printf("TOKEN_IF");
        break;
    case TOKEN_ELSE:
        printf("TOKEN_ELSE");
        break;
    case TOKEN_BOOL:
        printf("TOKEN_BOOL");
        break;
    case TOKEN_TRUE:
        printf("TOKEN_TRUE");
        break;
    case TOKEN_FALSE:
        printf("TOKEN_FALSE");
        break;
    case TOKEN_AMPERSAND:
        printf("TOKEN_AMPERSAND");
        break;
    case TOKEN_STRUCT:
        printf("TOKEN_STRUCT");
        break;
    case TOKEN_DOT:
        printf("TOKEN_DOT");
        break;
    case TOKEN_VOID:
        printf("TOKEN_VOID");
        break;
    case TOKEN_CHAR_LITERAL:
        printf("TOKEN_CHAR_LITERAL");
        break;
    case TOKEN_STRING_LITERAL:
        printf("TOKEN_STRING_LITERAL");
        break;
    case TOKEN_LBRACKET:
        printf("TOKEN_LBRACKET");
        break;
    case TOKEN_RBRACKET:
        printf("TOKEN_RBRACKET");
        break;
    case TOKEN_WHILE:
        printf("TOKEN_WHILE");
        break;
    case TOKEN_FOR:
        printf("TOKEN_FOR");
        break;
    case TOKEN_BANG:
        printf("TOKEN_BANG");
        break;
    case TOKEN_RETURN:
        printf("TOKEN_RETURN");
        break;
    case TOKEN_SIZEOF:
        printf("TOKEN_SIZEOF");
        break;
    case TOKEN_EQUAL_EQUAL:
        printf("TOKEN_EQUAL_EQUAL");
        break;
    case TOKEN_BANG_EQUAL:
        printf("TOKEN_BANG_EQUAL");
        break;
    case TOKEN_GREATER:
        printf("TOKEN_GREATER");
        break;
    case TOKEN_GREATER_EQUAL:
        printf("TOKEN_GREATER_EQUAL");
        break;
    case TOKEN_LESS:
        printf("TOKEN_LESS");
        break;
    case TOKEN_LESS_EQUAL:
        printf("TOKEN_LESS_EQUAL");
        break;
    case TOKEN_AND:
        printf("TOKEN_AND");
        break;
    case TOKEN_OR:
        printf("TOKEN_OR");
        break;
    case TOKEN_I8:
        printf("TOKEN_I8");
        break;
    case TOKEN_I16:
        printf("TOKEN_I16");
        break;
    case TOKEN_MEM:
        printf("TOKEN_MEM");
        break;
    case TOKEN_ARROW:
        printf("TOKEN_ARROW");
        break;
    case TOKEN_CARET:
        printf("TOKEN_CARET");
        break;
    case TOKEN_BAR:
        printf("TOKEN_BAR");
        break;
    case TOKEN_IMPORT:
        printf("TOKEN_IMPORT");
        break;
    case TOKEN_COLON:
        printf("TOKEN_COLON");
        break;
    case TOKEN_FUN:
        printf("TOKEN_FUN");
        break;
    case TOKEN_PLUS_PLUS:
        printf("TOKEN_PLUS_PLUS");
        break;
    case TOKEN_MINUS_MINUS:
        printf("TOKEN_MINUS_MINUS");
        break;
    case TOKEN_PERCENT:
        printf("TOKEN_PERCENT");
        break;
    case TOKEN_STR:
        printf("TOKEN_STR");
        break;
    case TOKEN_CONST:
        printf("TOKEN_CONST");
        break;
    default:
        printf("UNKNOWN_TOKEN");
        break;
    }
}

void print_token(token_t token) {
    print_token_type(token.type);
    printf(" (line %d): '", token.line);
    for (int i = 0; i < token.length; i++) {
        putchar(token.start[i]);
    }

    printf("'\n");
}
