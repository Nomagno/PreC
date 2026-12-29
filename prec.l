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
%}

%%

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


"c_include"    { count(); return(C_INCLUDE); }
"c_define"    { count(); return(C_DEFINE); }
"bnot"		    { count(); return(NOT); }
"band"		    { count(); return(AND); }
"bxor"	    	{ count(); return(XOR); }
"bor"    		{ count(); return(OR); }
"break"			{ count(); return(BREAK); }
"fall"			{ count(); return(FALL); }
"case"			{ count(); return(CASE); }
"mut"			{ count(); return(MUT); }
"continue"		{ count(); return(CONTINUE); }
"default"		{ count(); return(DEFAULT); }
"do"			{ count(); return(DO); }
"then"			{ count(); return(THEN); }
"else"			{ count(); return(ELSE); }
"enum"			{ count(); return(ENUM); }
"inline"		{ count(); return(INLINE); }
"extern"		{ count(); return(EXTERN); }
"for"			{ count(); return(FOR); }
"loop"			{ count(); return(LOOP); }
"goto"			{ count(); return(GOTO); }
"if"			{ count(); return(IF); }
"restrict"		{ count(); return(RESTRICT); }
"return"		{ count(); return(RETURN); }
"as"		    { count(); return(AS); }
"countof"		{ count(); return(COUNTOF); }
"sizeof"		{ count(); return(SIZEOF); }
"tuple"		{ count(); return(TUPLE); }
"typeof"		{ count(); return(TYPEOF); }
"static"		{ count(); return(STATIC); }
"type"		{ count(); return(TYPE); }
"struct"		{ count(); return(STRUCT); }
"constdata"		{ count(); return(CONSTDATA); }
"unique"		{ count(); return(UNIQUE); }
"local"		    { count(); return(LOCAL); }
"switch"		{ count(); return(SWITCH); }
"extract"		{ count(); return(EXTRACT); }
"t_union"		{ count(); return(T_UNION); }
"union"			{ count(); return(UNION); }
"volatile"		{ count(); return(VOLATILE); }
"while"			{ count(); return(WHILE); }
"bool"			{ count(); return(BOOL); }
"uptr"			{ count(); return(UPTR); }
"iptr"			{ count(); return(IPTR); }
"u8"			{ count(); return(U8); }
"i8"			{ count(); return(I8); }
"u16"			{ count(); return(U16); }
"i16"			{ count(); return(I16); }
"u32"			{ count(); return(U32); }
"i32"			{ count(); return(I32); }
"u64"			{ count(); return(U64); }
"i64"			{ count(); return(I64); }
"f32"			{ count(); return(F32); }
"f64"			{ count(); return(F64); }
"void"			{ count(); return(VOID); }
"Self"			{ count(); return(SELF); }
"VarType"		{ count(); return(VARTYPE); }

{L}({L}|{D})*		{ count(); yylval.identifier=strdup(yytext); return(IDENTIFIER); }

0[xX]{H}+		{ count(); yylval.uint_constant = strtoll(yytext+2, NULL, 16); return(UINT_CONSTANT); }
0[oO][0-7]+	    { count(); yylval.uint_constant = strtoll(yytext+2, NULL, 8);  return(UINT_CONSTANT); }
0[bB][01]+		{ count(); yylval.uint_constant = strtoll(yytext+2, NULL, 2);  return(UINT_CONSTANT); }
\-{D}+        { count(); yylval.int_constant = -strtoll(yytext+1, NULL, 10); return(INT_CONSTANT); }
{D}+        { count(); yylval.int_constant = strtoll(yytext, NULL, 10); return(INT_CONSTANT); }


'(\\.|[^\\'\n])+'	{
    /*TODO: support wide characters*/
    /*L'(\\.|[^\\'\n])+' { ... }*/
                     count(); yylval.int_constant = *(yytext+1); return(INT_CONSTANT); }

{D}*"."{D}+{E}?	    { count(); yylval.float_constant = atof(yytext); return(FLOAT_CONSTANT); }
{D}+"."{D}*{E}?	    { count(); yylval.float_constant = atof(yytext); return(FLOAT_CONSTANT); }
0[xX]{H}+{P}	    { count(); yylval.float_constant = atof(yytext); return(FLOAT_CONSTANT); }
0[xX]{H}*"."{H}+{P} { count(); yylval.float_constant = atof(yytext); return(FLOAT_CONSTANT); }
0[xX]{H}+"."{H}*{P} { count(); yylval.float_constant = atof(yytext); return(FLOAT_CONSTANT); }


L?\"(\\.|[^\\"\n])*\"	{ count(); yylval.string_literal=strdup(yytext); return(STRING_LITERAL); }

"..."	{ count(); return(ELLIPSIS); }
">>"	{ count(); return(RIGHT_OP); }
"<<"	{ count(); return(LEFT_OP); }
"->."	{ count(); return(PTR_METHOD_OP); }
"->"	{ count(); return(PTR_OP); }
"&&"	{ count(); return(AND_OP); }
"||"	{ count(); return(OR_OP); }
"<="	{ count(); return(LE_OP); }
">="	{ count(); return(GE_OP); }
"=="	{ count(); return(EQ_OP); }
"!="	{ count(); return(NE_OP); }
";"		{ count(); return(';'); }
("{")	{ count(); return('{'); }
("}")	{ count(); return('}'); }
","		{ count(); return(','); }
":"		{ count(); return(':'); }
"+="	{ count(); return(ASSIGN_ADDITION); }
"="		{ count(); return('='); }
"("		{ count(); return('('); }
")"		{ count(); return(')'); }
("[")	{ count(); return('['); }
("]")	{ count(); return(']'); }
"$"		{ count(); return('$'); }
".."	{ count(); return(METHOD_OP); }
"."		{ count(); return('.'); }
"!"		{ count(); return('!'); }
"~"		{ count(); return('~'); }
"-"		{ count(); return('-'); }
"+"		{ count(); return('+'); }
"*"		{ count(); return('*'); }
"@"		{ count(); return('@'); }
"&"		{ count(); return('&'); }
"^"		{ count(); return('^'); }
"/"		{ count(); return('/'); }
"%"		{ count(); return('%'); }
"<"		{ count(); return('<'); }
">"		{ count(); return('>'); }
"?"		{ count(); return('?'); }

[ \t\v\f]		{ count(); }
[\n] {
    column = 0;

    if (last_preprocessor_file_name && pretty_filename) {
        if (strcmp(last_preprocessor_file_name, pretty_filename) == 0) {
            real_line_number += 1;
        }
    }
}

.			{ /* Add code to complain about unmatched characters */ }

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
