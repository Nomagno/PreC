D			[0-9]
L			[a-zA-Z_]
H			[a-fA-F0-9]
E			([Ee][+-]?{D}+)
P                       ([Pp][+-]?{D}+)

%option yylineno
%option nounput

%{
#include <stdio.h>
#include <stdbool.h>
#include <assert.h>

#define LEX_DEBUG false

// Relative path from the build/ directory
#include "../helpers/prec_ast.h"

#include "prec.tab.h"

int yyerror(const char *s);

void count(void);
void comment(void);

extern char *pretty_filename;

int column = 0;
char *last_preprocessor_file_name = NULL;
int real_line_number = -1;

bool just_newline = false;

bool reached_eof = false;

#define TOKENQ_SIZE 4096
#define PUSH_TOKEN(_token) { tokenq[tokentail] = _token; tokentail += 1; }

#define EMIT_TOKEN() \
if (tokenhead < tokentail) { \
    just_newline = false; \
    if (tokentail - tokenhead == 1) { \
        if (LEX_DEBUG) fprintf(stderr, "%s\n", yytext); \
    } else { \
        if (LEX_DEBUG) fprintf(stderr, "%c\n", tokenq[tokenhead]); \
    } \
    return tokenq[tokenhead++]; \
}

#define RETURN_LAYOUT_BLOCK(_token, _expects_semicolon) \
{ \
    HANDLE_LAYOUT(_token, true); \
    lhead += 1; \
    lstack[lhead] = (column << 2) | ((_expects_semicolon+0)<<1) | 1; \
    PUSH_TOKEN(_token); \
    count(); \
    EMIT_TOKEN(); \
}

#define IS_INITIAL(_x) ((_x) & 0x1)

#define EXPECTS_SEMICOLON(_x) ((_x) & 0x2)

#define EXTRACT_INDENT(_x) ((_x) >> 2)

#define CLOSE_SCOPES(_token) \
{ \
    while (lhead >= 0 && \
            (column < EXTRACT_INDENT(lstack[lhead]))) { \
        PUSH_TOKEN(';'); \
        PUSH_TOKEN('}'); \
        if (EXPECTS_SEMICOLON(lstack[lhead])) \
            PUSH_TOKEN(';'); \
        lhead -= 1; \
        if (LEX_DEBUG) fprintf(stderr, "CLOSING %d, SEMICOLON %d\n", EXTRACT_INDENT(lstack[lhead+1]), EXPECTS_SEMICOLON(lstack[lhead+1])); \
    } \
    if (LEX_DEBUG && lhead >= 0) fprintf(stderr, "STOPPED AT %d, CURRENT INDENT %d\n", EXTRACT_INDENT(lstack[lhead]), column); \
    else if (LEX_DEBUG) fprintf(stderr, "STOPPED AT TOP LEVEL, CURRENT INDENT %d\n", column); \
}

#define HANDLE_LAYOUT(_token, _block_start_keyword) \
if (lhead >= 0) { \
    if (IS_INITIAL(lstack[lhead]) && _token == '{') { \
        lhead -= 1; \
    /*} else if (just_newline && _token != '{' 0 && IS_INITIAL(lstack[lhead]) && column < EXTRACT_INDENT(lstack[lhead])) { \
        PUSH_TOKEN('{'); \
        PUSH_TOKEN('}'); \
        lhead -= 1; \
        CLOSE_SCOPES(_token); \
    } else if (IS_INITIAL(lstack[lhead]) && column > EXTRACT_INDENT(lstack[lhead]) { \*/ \
    } else if (IS_INITIAL(lstack[lhead])) { \
        /*Experiment, 
            the auto-{} insertion
            stuff doesn't seem to make much sense in Pretzy, use a semicolon if you need*/ \
        PUSH_TOKEN('{'); \
        lstack[lhead] = EXPECTS_SEMICOLON(lstack[lhead]); /*Only preserve 'expects semicolon'*/ \
        lstack[lhead] = (column << 2) | lstack[lhead]; \
    } else if (just_newline && column < EXTRACT_INDENT(lstack[lhead])) { \
        PUSH_TOKEN(';'); \
        PUSH_TOKEN('}'); \
        if (EXPECTS_SEMICOLON(lstack[lhead])) \
            PUSH_TOKEN(';'); \
        lhead -= 1; \
        if (LEX_DEBUG) fprintf(stderr, "CLOSING %d, SEMICOLON %d\n", EXTRACT_INDENT(lstack[lhead+1]), EXPECTS_SEMICOLON(lstack[lhead+1])); \
        CLOSE_SCOPES(_token); \
    } else if (_token == ELSE) { \
        CLOSE_SCOPES(_token); \
        PUSH_TOKEN(';'); \
        PUSH_TOKEN('}'); \
        lhead -= 1; \
        if (LEX_DEBUG) fprintf(stderr, "ELSE CLOSING %d\n", EXTRACT_INDENT(lstack[lhead+1])); \
    } else if (just_newline && column == EXTRACT_INDENT(lstack[lhead])) { \
        PUSH_TOKEN(';'); \
    } \
} \
if (just_newline && lhead == -1 && column == 0 && !_block_start_keyword) { \
    PUSH_TOKEN(';'); \
} \

#define RETURN(_token) { HANDLE_LAYOUT(_token, false); PUSH_TOKEN(_token); count(); EMIT_TOKEN(); }

%}

%%
    static int lstack[100];
    static int lhead = -1;
    

    static int tokenq[TOKENQ_SIZE];
    static unsigned tokenhead = 0;
    static unsigned tokentail = 0;

    if (tokenhead >= TOKENQ_SIZE/2) {
        // the contents of lstack are the indent level the block starts at

        // from: https://stackoverflow.com/questions/42434603/how-can-flex-return-multiple-terminals-at-one-time

        // This code will be executed each time `yylex` is called, before
        // any generated code. It may include declarations, even if compiled
        // with C89.

        memmove(tokenq, tokenq+tokenhead, (tokentail-tokenhead)*sizeof(int));
        tokentail = tokentail-tokenhead;
        tokenhead = 0;
    }

    EMIT_TOKEN();

"/*"			{ comment(); }
"//"[^\n]*              { /* consume //-comment */ }


^"#"\ [0-9]+\ \".*\".*[\n] {
    /* See: https://gcc.gnu.org/onlinedocs/cpp/Preprocessor-Output.html */

    char *mystring = strdup(yytext);
    mystring += 2; /*past #, past space*/

    char *mystring_name = NULL;
    int current_line_number = strtol(mystring, &mystring_name, 10);
    mystring_name += 2; /*past space, past quote*/

    int i;
    for (i = 0; mystring_name[i] != '"'; i++) {
        ;
    }
    mystring_name[i] = '\0';
    last_preprocessor_file_name = strdup(mystring_name);

    mystring_name[i] = '"';

    free(mystring-2);

    //printf("Consumed %d, %s;\n", current_line_number, last_preprocessor_file_name);

    if (last_preprocessor_file_name && pretty_filename) {
        if (strcmp(last_preprocessor_file_name, pretty_filename) == 0) {
            real_line_number = current_line_number;
        }
    }
}


"c_include"    { RETURN(C_INCLUDE); }
"c_define"    { RETURN(C_DEFINE); }
"bnot"		    { RETURN(NOT); }
"band"		    { RETURN(AND); }
"bxor"	    	{ RETURN(XOR); }
"bor"    		{ RETURN(OR); }
"break"			{ RETURN(BREAK); }
"fall"			{ RETURN(FALL); }
"case"			{ RETURN(CASE); }
"mut"			{ RETURN(MUT); }
"continue"		{ RETURN(CONTINUE); }
"default"		{ RETURN(DEFAULT); }
"do"			{ RETURN_LAYOUT_BLOCK(DO, false); }
"then"			{ RETURN_LAYOUT_BLOCK(THEN, false); }
"of"			{ RETURN_LAYOUT_BLOCK(OF, false); }
"else"			{ RETURN_LAYOUT_BLOCK(ELSE, false); }
"$"             { RETURN_LAYOUT_BLOCK('$', true); }
":"             { RETURN_LAYOUT_BLOCK(':', false); }
"constdata"		{ RETURN_LAYOUT_BLOCK(CONSTDATA, true); }
"is"		    { RETURN_LAYOUT_BLOCK(IS, true); }
"ifnot"         { RETURN(IFNOT); }
"labels"         { RETURN(LABELS); }
"enum"			{ RETURN(ENUM); }
"inline"		{ RETURN(INLINE); }
"extern"		{ RETURN(EXTERN); }
"for"			{ RETURN(FOR); }
"loop"			{ RETURN(LOOP); }
"goto"			{ RETURN(GOTO); }
"if"			{ RETURN(IF); }
"restrict"		{ RETURN(RESTRICT); }
"return"		{ RETURN(RETURN); }
"as"		    { RETURN(AS); }
"countof"		{ RETURN(COUNTOF); }
"sizeof"		{ RETURN(SIZEOF); }
"tuple"		{ RETURN(TUPLE); }
"typeof"		{ RETURN(TYPEOF); }
"static"		{ RETURN(STATIC); }
"type"		{ RETURN(TYPE); }
"struct"		{ RETURN(STRUCT); }
"unique"		{ RETURN(UNIQUE); }
"local"		    { RETURN(LOCAL); }
"switch"		{ RETURN(SWITCH); }
"extract"		{ RETURN(EXTRACT); }
"t_union"		{ RETURN(T_UNION); }
"union"			{ RETURN(UNION); }
"volatile"		{ RETURN(VOLATILE); }
"while"			{ RETURN(WHILE); }
"bool"			{ RETURN(BOOL); }
"uptr"			{ RETURN(UPTR); }
"iptr"			{ RETURN(IPTR); }
"u8"			{ RETURN(U8); }
"i8"			{ RETURN(I8); }
"u16"			{ RETURN(U16); }
"i16"			{ RETURN(I16); }
"u32"			{ RETURN(U32); }
"i32"			{ RETURN(I32); }
"u64"			{ RETURN(U64); }
"i64"			{ RETURN(I64); }
"f32"			{ RETURN(F32); }
"f64"			{ RETURN(F64); }
"void"			{ RETURN(VOID); }
"Self"			{ RETURN(SELF); }
"VarType"		{ RETURN(VARTYPE); }

{L}({L}|{D})*		{ yylval.identifier=strdup(yytext); RETURN(IDENTIFIER); }

0[xX]{H}+		{ yylval.uint_constant = strtoll(yytext+2, NULL, 16); RETURN(UINT_CONSTANT); }
0[oO][0-7]+	    { yylval.uint_constant = strtoll(yytext+2, NULL, 8);  RETURN(UINT_CONSTANT); }
0[bB][01]+		{ yylval.uint_constant = strtoll(yytext+2, NULL, 2);  RETURN(UINT_CONSTANT); }
\-{D}+        { yylval.int_constant = -strtoll(yytext+1, NULL, 10); RETURN(INT_CONSTANT); }
{D}+        { yylval.int_constant = strtoll(yytext, NULL, 10); RETURN(INT_CONSTANT); }


'(\\.|[^\\'\n])+'	{
    /*TODO: support wide characters*/
    /*L'(\\.|[^\\'\n])+' { ... }*/
                     yylval.int_constant = *(yytext+1); RETURN(INT_CONSTANT); }

\-{D}*"."{D}+{E}?	{ yylval.float_constant = -atof(yytext+1); RETURN(FLOAT_CONSTANT); }
\-{D}+"."{D}*{E}?	{ yylval.float_constant = -atof(yytext+1); RETURN(FLOAT_CONSTANT); }
{D}*"."{D}+{E}?	    { yylval.float_constant = atof(yytext); RETURN(FLOAT_CONSTANT); }
{D}+"."{D}*{E}?	    { yylval.float_constant = atof(yytext); RETURN(FLOAT_CONSTANT); }
0[xX]{H}+{P}	    { yylval.float_constant = atof(yytext); RETURN(FLOAT_CONSTANT); }
0[xX]{H}*"."{H}+{P} { yylval.float_constant = atof(yytext); RETURN(FLOAT_CONSTANT); }
0[xX]{H}+"."{H}*{P} { yylval.float_constant = atof(yytext); RETURN(FLOAT_CONSTANT); }


L?\"(\\.|[^\\"\n])*\"	{ yylval.string_literal=strdup(yytext); RETURN(STRING_LITERAL); }

"..."	{ RETURN(ELLIPSIS); }
">>"	{ RETURN(RIGHT_OP); }
"<<"	{ RETURN(LEFT_OP); }
"->."	{ RETURN(PTR_METHOD_OP); }
"->"	{ RETURN(PTR_OP); }
"&&"	{ RETURN(AND_OP); }
"||"	{ RETURN(OR_OP); }
"<="	{ RETURN(LE_OP); }
">="	{ RETURN(GE_OP); }
"=="	{ RETURN(EQ_OP); }
"!="	{ RETURN(NE_OP); }
";"		{ RETURN(';'); }
("{")	{ RETURN('{'); }
("}")	{ RETURN('}'); }
","		{ RETURN(','); }
"+="	{ RETURN(ASSIGN_ADDITION); }
"="		{ RETURN('='); }
"("		{ RETURN('('); }
")"		{ RETURN(')'); }
("[")	{ RETURN('['); }
("]")	{ RETURN(']'); }
".."	{ RETURN(METHOD_OP); }
"."		{ RETURN('.'); }
"!"		{ RETURN('!'); }
"~"		{ RETURN('~'); }
"-"		{ RETURN('-'); }
"+"		{ RETURN('+'); }
"*"		{ RETURN('*'); }
"@"		{ RETURN('@'); }
"&"		{ RETURN('&'); }
"^"		{ RETURN('^'); }
"/"		{ RETURN('/'); }
"%"		{ RETURN('%'); }
"<"		{ RETURN('<'); }
">"		{ RETURN('>'); }
"?"		{ RETURN('?'); }

[ \t\v\f]		{ count(); }
[\n] {
    column = 0;

    if (last_preprocessor_file_name && pretty_filename) {
        if (strcmp(last_preprocessor_file_name, pretty_filename) == 0) {
            real_line_number += 1;
        }
    }

    just_newline = true;
}

<<EOF>>  {
            if (!reached_eof) {
                reached_eof = true;
                column = 0;
                just_newline = true;
                RETURN(';');
            }

            return 0;
         }

. {
    fprintf(stderr, "UNMATCHED: '%s' (%d)\n", yytext, yyleng);
    abort();
}

%%

int yywrap(void) { return 1; }


void comment(void)
{ char c, prev = 0;
    while ((c = input()) != 0)
    {
        if (c == '/' && prev == '*')
            return;
        prev = c;
    }
    yyerror("unterminated comment");
}

void count(void)
{
    int i;

    for (i = 0; yytext[i] != '\0'; i++)
        if (yytext[i] == '\t')
            column += 8 - (column % 8);
        else
            column++;
}
