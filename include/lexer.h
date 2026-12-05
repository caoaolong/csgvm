#ifndef LEXER_H
#define LEXER_H

typedef enum {
    TK_IDENT,
    TK_NUMBER,
    TK_LITERAL,
    TK_SYMBOL,
    TK_EOF
} TokenKind;

typedef struct {
    TokenKind kind;
    char *text;   /* owned by the token list */
    int line;     /* 1-based */
    int col;      /* 1-based */
} Token;

typedef struct {
    Token *items;
    int count;
} TokenList;

/* Tokenize `src`. Returns 0 on success, -1 on a lexical error (already reported). */
int lex_source(const char *src, const char *src_name, TokenList *out);
void lex_free(TokenList *list);
const char *lex_kind_name(TokenKind kind);

#endif
