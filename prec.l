D			[0-9]
L			[a-zA-Z_]
H			[a-fA-F0-9]
E			([Ee][+-]?{D}+)
P                       ([Pp][+-]?{D}+)

%option yylineno
%option nounput

%{
#include <stdio.h>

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

#define TOKENQ_SIZE 4096
#define PUSHTOKEN(_token) { tokenq[tokentail] = _token; tokentail += 1; }
#define RETURN(_token) {  PUSHTOKEN(_token); RETURN_TOKEN();  }
#define RETURN_LAYOUT_BLOCK(_token) { PUSHTOKEN(_token); RETURN_TOKEN(); }
#define RETURN_TOKEN() if (tokenhead != tokentail) { return tokenq[tokenhead++]; }

%}

%%
    static int tokenq[TOKENQ_SIZE];
    static unsigned tokenhead = 0;
    static unsigned tokentail = 0;

    fprintf(stderr, "%d %d\n", tokenhead, tokentail);

    if (tokenhead >= TOKENQ_SIZE/2) {
        // from: https://stackoverflow.com/questions/42434603/how-can-flex-return-multiple-terminals-at-one-time

        // This code will be executed each time `yylex` is called, before
        // any generated code. It may include declarations, even if compiled
        // with C89.

        memmove(tokenq, tokenq+tokenhead, (tokentail-tokenhead)*sizeof(int));
        tokentail = tokentail-tokenhead;
        tokenhead = 0;
    }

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


"c_include"    { count(); RETURN(C_INCLUDE); }
"c_define"    { count(); RETURN(C_DEFINE); }
"bnot"		    { count(); RETURN(NOT); }
"band"		    { count(); RETURN(AND); }
"bxor"	    	{ count(); RETURN(XOR); }
"bor"    		{ count(); RETURN(OR); }
"break"			{ count(); RETURN(BREAK); }
"fall"			{ count(); RETURN(FALL); }
"case"			{ count(); RETURN(CASE); }
"mut"			{ count(); RETURN(MUT); }
"continue"		{ count(); RETURN(CONTINUE); }
"default"		{ count(); RETURN_LAYOUT_BLOCK(DEFAULT); }
"do"			{ count(); RETURN_LAYOUT_BLOCK(DO); }
"then"			{ count(); RETURN_LAYOUT_BLOCK(THEN); }
"else"			{ count(); RETURN_LAYOUT_BLOCK(ELSE); }
"enum"			{ count(); RETURN(ENUM); }
"inline"		{ count(); RETURN(INLINE); }
"extern"		{ count(); RETURN(EXTERN); }
"for"			{ count(); RETURN(FOR); }
"loop"			{ count(); RETURN(LOOP); }
"goto"			{ count(); RETURN(GOTO); }
"if"			{ count(); RETURN(IF); }
"restrict"		{ count(); RETURN(RESTRICT); }
"return"		{ count(); RETURN(RETURN); }
"as"		    { count(); RETURN(AS); }
"countof"		{ count(); RETURN(COUNTOF); }
"sizeof"		{ count(); RETURN(SIZEOF); }
"tuple"		{ count(); RETURN(TUPLE); }
"typeof"		{ count(); RETURN(TYPEOF); }
"static"		{ count(); RETURN(STATIC); }
"type"		{ count(); RETURN(TYPE); }
"struct"		{ count(); RETURN(STRUCT); }
"constdata"		{ count(); RETURN(CONSTDATA); }
"unique"		{ count(); RETURN(UNIQUE); }
"local"		    { count(); RETURN(LOCAL); }
"switch"		{ count(); RETURN(SWITCH); }
"extract"		{ count(); RETURN(EXTRACT); }
"t_union"		{ count(); RETURN(T_UNION); }
"union"			{ count(); RETURN(UNION); }
"volatile"		{ count(); RETURN(VOLATILE); }
"while"			{ count(); RETURN(WHILE); }
"bool"			{ count(); RETURN(BOOL); }
"uptr"			{ count(); RETURN(UPTR); }
"iptr"			{ count(); RETURN(IPTR); }
"u8"			{ count(); RETURN(U8); }
"i8"			{ count(); RETURN(I8); }
"u16"			{ count(); RETURN(U16); }
"i16"			{ count(); RETURN(I16); }
"u32"			{ count(); RETURN(U32); }
"i32"			{ count(); RETURN(I32); }
"u64"			{ count(); RETURN(U64); }
"i64"			{ count(); RETURN(I64); }
"f32"			{ count(); RETURN(F32); }
"f64"			{ count(); RETURN(F64); }
"void"			{ count(); RETURN(VOID); }
"Self"			{ count(); RETURN(SELF); }
"VarType"		{ count(); RETURN(VARTYPE); }

{L}({L}|{D})*		{ count(); yylval.identifier=strdup(yytext); RETURN(IDENTIFIER); }

0[xX]{H}+		{ count(); yylval.uint_constant = strtoll(yytext+2, NULL, 16); RETURN(UINT_CONSTANT); }
0[oO][0-7]+	    { count(); yylval.uint_constant = strtoll(yytext+2, NULL, 8);  RETURN(UINT_CONSTANT); }
0[bB][01]+		{ count(); yylval.uint_constant = strtoll(yytext+2, NULL, 2);  RETURN(UINT_CONSTANT); }
\-{D}+        { count(); yylval.int_constant = -strtoll(yytext+1, NULL, 10); RETURN(INT_CONSTANT); }
{D}+        { count(); yylval.int_constant = strtoll(yytext, NULL, 10); RETURN(INT_CONSTANT); }


'(\\.|[^\\'\n])+'	{
    /*TODO: support wide characters*/
    /*L'(\\.|[^\\'\n])+' { ... }*/
                     count(); yylval.int_constant = *(yytext+1); RETURN(INT_CONSTANT); }

{D}*"."{D}+{E}?	    { count(); yylval.float_constant = atof(yytext); RETURN(FLOAT_CONSTANT); }
{D}+"."{D}*{E}?	    { count(); yylval.float_constant = atof(yytext); RETURN(FLOAT_CONSTANT); }
0[xX]{H}+{P}	    { count(); yylval.float_constant = atof(yytext); RETURN(FLOAT_CONSTANT); }
0[xX]{H}*"."{H}+{P} { count(); yylval.float_constant = atof(yytext); RETURN(FLOAT_CONSTANT); }
0[xX]{H}+"."{H}*{P} { count(); yylval.float_constant = atof(yytext); RETURN(FLOAT_CONSTANT); }


L?\"(\\.|[^\\"\n])*\"	{ count(); yylval.string_literal=strdup(yytext); RETURN(STRING_LITERAL); }

"..."	{ count(); RETURN(ELLIPSIS); }
">>"	{ count(); RETURN(RIGHT_OP); }
"<<"	{ count(); RETURN(LEFT_OP); }
"->."	{ count(); RETURN(PTR_METHOD_OP); }
"->"	{ count(); RETURN(PTR_OP); }
"&&"	{ count(); RETURN(AND_OP); }
"||"	{ count(); RETURN(OR_OP); }
"<="	{ count(); RETURN(LE_OP); }
">="	{ count(); RETURN(GE_OP); }
"=="	{ count(); RETURN(EQ_OP); }
"!="	{ count(); RETURN(NE_OP); }
";"		{ count(); RETURN(';'); }
("{")	{ count(); RETURN('{'); }
("}")	{ count(); RETURN('}'); }
","		{ count(); RETURN(','); }
":"		{ count(); RETURN(':'); }
"+="	{ count(); RETURN(ASSIGN_ADDITION); }
"="		{ count(); RETURN('='); }
"("		{ count(); RETURN('('); }
")"		{ count(); RETURN(')'); }
("[")	{ count(); RETURN('['); }
("]")	{ count(); RETURN(']'); }
"$"		{ count(); RETURN('$'); }
".."	{ count(); RETURN(METHOD_OP); }
"."		{ count(); RETURN('.'); }
"!"		{ count(); RETURN('!'); }
"~"		{ count(); RETURN('~'); }
"-"		{ count(); RETURN('-'); }
"+"		{ count(); RETURN('+'); }
"*"		{ count(); RETURN('*'); }
"@"		{ count(); RETURN('@'); }
"&"		{ count(); RETURN('&'); }
"^"		{ count(); RETURN('^'); }
"/"		{ count(); RETURN('/'); }
"%"		{ count(); RETURN('%'); }
"<"		{ count(); RETURN('<'); }
">"		{ count(); RETURN('>'); }
"?"		{ count(); RETURN('?'); }

[ \t\v\f]		{ count(); }
[\n] {
    column = 0;

    if (last_preprocessor_file_name && pretty_filename) {
        if (strcmp(last_preprocessor_file_name, pretty_filename) == 0) {
            real_line_number += 1;
        }
    }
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
