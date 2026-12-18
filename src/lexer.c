#include "lexer.h"
#include <ctype.h>
#include <stdbool.h>
#include <string.h>

lexer_t lexer;

void lexer_init(const char *source) {
    lexer.start = source;
    lexer.current = source;
    lexer.line = 1;
}

static bool is_digit(char c) { return c >= '0' && c <= '9'; }
static bool is_alpha(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}
static bool is_at_end() { return *lexer.current == '\0'; }
static char advance() { return *lexer.current++; }
static char peek() { return *lexer.current; }
static char peek_next() {
    if (is_at_end())
        return '\0';

    return *(lexer.current + 1);
}

static tokentype_e check_keyword(int start, int length, const char *rest,
                                 tokentype_e type) {
    if (lexer.current - lexer.start == start + length &&
        memcmp(lexer.start + start, rest, length) == 0) {
        return type;
    }

    return TOKEN_IDENTIFIER;
}

static void skip_whitespace() {
    while (true) {
        char c = peek();
        switch (c) {
        case ' ':
        case '\r':
        case '\t':
            advance();
            break;
        case '\n':
            lexer.line++;
            advance();
            break;
        default:
            return;
        }
    }
}

static token_t token_create(tokentype_e type) {
    token_t token;

    token.type = type;
    token.start = lexer.start;
    token.length = (int)(lexer.current - lexer.start);
    token.line = lexer.line;

    return token;
}

static token_t token_number() {
    if (peek() == '0' && (peek_next() == 'b' || peek_next() == 'B')) {
        advance();
        advance();

        while (peek() == '0' || peek() == '1') {
            advance();
        }

        return token_create(TOKEN_NUMBER);
    }

    if (peek() == '0' && (peek_next() == 'x' || peek_next() == 'X')) {
        advance();
        advance();

        while (is_digit(peek()) || (peek() >= 'a' && peek() <= 'f') ||
               (peek() >= 'A' && peek() <= 'F')) {
            advance();
        }

        return token_create(TOKEN_NUMBER);
    }

    while (is_digit(peek())) {
        advance();
    }

    if (peek() == '.' && is_digit(peek_next())) {
        advance(); // consume the '.'

        while (is_digit(peek())) {
            advance();
        }
    }

    return token_create(TOKEN_NUMBER);
}

static bool consume_character() {
    if (is_at_end()) {
        return false;
    }

    if (peek() == '\n') {
        lexer.line++;
        advance();
    } else if (peek() == '\\') {
        advance();

        if (peek() == 'n' || peek() == 't' || peek() == 'r' || peek() == '\\' ||
            peek() == '\'' || peek() == '"') {
            advance();
        } else if (peek() == 'x') {
            advance();
            if (isxdigit(peek()) && isxdigit(peek_next())) {
                advance();
                advance();
            } else {
                return false;
            }
        } else {
            return false;
        }
    } else {
        advance();
    }

    return true;
}

static token_t token_character() {
    if (!consume_character()) {
        return token_create(TOKEN_ERROR);
    }

    if (is_at_end() || peek() != '\'') {
        return token_create(TOKEN_ERROR);
    }

    advance(); // consume the closing '
    return token_create(TOKEN_CHAR_LITERAL);
}

static token_t token_string() {
    while (peek() != '"' && !is_at_end()) {
        if (!consume_character()) {
            return token_create(TOKEN_ERROR);
        }
    }

    if (is_at_end()) {
        return token_create(TOKEN_ERROR);
    }

    advance(); // Consume the closing "
    return token_create(TOKEN_STRING_LITERAL);
}

static tokentype_e identifier_type() {
    switch (lexer.start[0]) {
    case 'i':
        if (lexer.current - lexer.start > 1) {
            switch (lexer.start[1]) {
            case 'f':
                return check_keyword(2, 0, "", TOKEN_IF);
            case '3':
                return check_keyword(2, 1, "2", TOKEN_I32);
            case '6':
                return check_keyword(2, 1, "4", TOKEN_I64);
            case '8':
                return check_keyword(2, 0, "", TOKEN_I8);
            case '1':
                return check_keyword(2, 1, "6", TOKEN_I16);
            case 'm':
                return check_keyword(2, 4, "port", TOKEN_IMPORT);
            }
        }

        return TOKEN_IDENTIFIER;
    case 'f':
        if (lexer.current - lexer.start > 1) {
            switch (lexer.start[1]) {
            case 'a':
                return check_keyword(2, 3, "lse", TOKEN_FALSE);
            case '3':
                return check_keyword(2, 1, "2", TOKEN_F32);
            case '6':
                return check_keyword(2, 1, "4", TOKEN_F64);
            case 'o':
                return check_keyword(2, 1, "r", TOKEN_FOR);
            case 'u':
                return check_keyword(2, 1, "n", TOKEN_FUN);
            }
        }

        return TOKEN_IDENTIFIER;
    case 't':
        return check_keyword(1, 3, "rue", TOKEN_TRUE);
    case 'e':
        return check_keyword(1, 3, "lse", TOKEN_ELSE);
    case 'b':
        return check_keyword(1, 3, "ool", TOKEN_BOOL);
    case 's':
        if (lexer.current - lexer.start == 3) {
            return check_keyword(1, 2, "tr", TOKEN_STR);
        }

        if (lexer.current - lexer.start > 1) {
            switch (lexer.start[1]) {
            case 't':
                return check_keyword(2, 4, "ruct", TOKEN_STRUCT);
            case 'i':
                return check_keyword(2, 4, "zeof", TOKEN_SIZEOF);
            case 'e':
                return check_keyword(2, 2, "lf", TOKEN_SELF);
            }
        }

        return TOKEN_IDENTIFIER;
    case 'v':
        return check_keyword(1, 3, "oid", TOKEN_VOID);
    case 'w':
        return check_keyword(1, 4, "hile", TOKEN_WHILE);
    case 'r':
        return check_keyword(1, 5, "eturn", TOKEN_RETURN);
    case 'm':
        return check_keyword(1, 2, "em", TOKEN_MEM);
    case 'c':
        if (lexer.current - lexer.start > 1) {
            return check_keyword(1, 4, "onst", TOKEN_CONST);
        }

        return TOKEN_IDENTIFIER;
    default:
        return TOKEN_IDENTIFIER;
    }
}

static token_t token_identifier() {
    while (is_alpha(peek()) || is_digit(peek())) {
        advance();
    }

    return token_create(identifier_type());
}

bool compare_tokens(token_t self, token_t other) {
    return self.length == other.length &&
           strncmp(self.start, other.start, other.length) == 0;
}

token_t lexer_token() {
    skip_whitespace();
    lexer.start = lexer.current;

    if (is_at_end())
        return token_create(TOKEN_EOF);

    char c = peek();
    if (is_digit(c)) {
        return token_number();
    } else if (is_alpha(c)) {
        return token_identifier();
    }

    c = advance();

    switch (c) {
    case '+':
        if (peek() == '+') {
            advance();
            return token_create(TOKEN_PLUS_PLUS);
        } else if (peek() == '=') {
            advance();
            return token_create(TOKEN_PLUS_EQUAL);
        }

        return token_create(TOKEN_PLUS);
    case '-':
        if (is_digit(peek())) {
            return token_number();
        } else if (peek() == '>') {
            advance();
            return token_create(TOKEN_ARROW);
        } else if (peek() == '-') {
            advance();
            return token_create(TOKEN_MINUS_MINUS);
        } else if (peek() == '=') {
            advance();
            return token_create(TOKEN_MINUS_EQUAL);
        }

        return token_create(TOKEN_MINUS);
    case '*':
        if (peek() == '=') {
            advance();
            return token_create(TOKEN_STAR_EQUAL);
        }

        return token_create(TOKEN_STAR);
    case '/': {
        if (peek() == '=') {
            advance();
            return token_create(TOKEN_SLASH_EQUAL);
        }

        if (peek() == '/') {
            while (peek() != '\n' && !is_at_end()) {
                advance();
            }

            return lexer_token();
        }

        if (peek() == '*') {
            advance(); // consume the '*'
            while (true) {
                if (is_at_end()) {
                    return token_create(TOKEN_ERROR);
                }

                if (peek() == '*' && peek_next() == '/') {
                    advance(); // consume the '*'
                    advance(); // consume the '/'
                    break;
                }

                if (peek() == '\n') {
                    lexer.line++;
                }

                advance();
            }

            return lexer_token();
        }

        return token_create(TOKEN_SLASH);
    }
    case '(':
        return token_create(TOKEN_LEFT_PAREN);
    case ')':
        return token_create(TOKEN_RIGHT_PAREN);
    case '=':
        if (peek() == '=') {
            advance();
            return token_create(TOKEN_EQUAL_EQUAL);
        } else {
            return token_create(TOKEN_EQUAL);
        }
    case ';':
        return token_create(TOKEN_SEMICOLON);
    case '{':
        return token_create(TOKEN_LEFT_BRACE);
    case '}':
        return token_create(TOKEN_RIGHT_BRACE);
    case ',':
        return token_create(TOKEN_COMMA);
    case '&': {
        if (peek() == '=') {
            advance();
            return token_create(TOKEN_AMPERSAND_EQUAL);
        } else if (peek() == '&') {
            advance();
            return token_create(TOKEN_AND);
        } else {
            return token_create(TOKEN_AMPERSAND);
        }
    }
    case '.':
        return token_create(TOKEN_DOT);
    case '[':
        return token_create(TOKEN_LBRACKET);
    case ']':
        return token_create(TOKEN_RBRACKET);
    case '!':
        if (peek() == '=') {
            advance();
            return token_create(TOKEN_BANG_EQUAL);
        } else {
            return token_create(TOKEN_BANG);
        }
    case '"':
        return token_string();
    case '\'':
        return token_character();
    case '>':
        if (peek() == '=') {
            advance();
            return token_create(TOKEN_GREATER_EQUAL);
        } else {
            return token_create(TOKEN_GREATER);
        }
    case '<':
        if (peek() == '=') {
            advance();
            return token_create(TOKEN_LESS_EQUAL);
        } else {
            return token_create(TOKEN_LESS);
        }
    case '|':
        if (peek() == '=') {
            advance();
            return token_create(TOKEN_BAR_EQUAL);
        } else if (peek() == '|') {
            advance();
            return token_create(TOKEN_OR);
        } else {
            return token_create(TOKEN_BAR);
        }
    case '^':
        if (peek() == '=') {
            advance();
            return token_create(TOKEN_CARET_EQUAL);
        }

        return token_create(TOKEN_CARET);
    case ':':
        return token_create(TOKEN_COLON);
    case '%':
        if (peek() == '=') {
            advance();
            return token_create(TOKEN_PERCENT_EQUAL);
        }

        return token_create(TOKEN_PERCENT);
    default:
        return token_create(TOKEN_ERROR);
    }
}
