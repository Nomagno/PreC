%expect 5
// We expect exactly 5 conflicts for the following reason:
// Traditionally, in C, there is ONE shift/reduct conflict that appears in the grammar
// this conflict is between IF and IF-ELSE, and the correct behaviour is to always shift,
// which coincides with YACC/Bison's default behaviour. So we indicate that we expect ONE conflict.
// In PreC, however, the C29 feature allowing to declare variables inside statements is added, plus tagged union extraction.
// this makes it so that there are FIVE variants of an if statement, rather than one (and the corresponding if-else variants):
// - if (expr) x else y;
// - if (decl) x else y;
// - if (decl;) x else y;
// - if (decl; expr) x else y;
// - if extract(tag, from, to) x else y;
// So we indicate that we expect FIVE conflicts.

%{
    #define _GNU_SOURCE
    #include <stdio.h>
    #include <stdlib.h>
    #include <stdbool.h>

    #define FROM_BISON

    // Relative path from the build/ directory
    #include "../helpers/prec_ast.h"
    #include "../helpers/prec_transpiler.h"

    int yyerror(const char *s);
    int yylex(void);
    extern int yylineno;
    extern int pretty_lineno;

    extern char *filename;
    extern char *pretty_filename;

    extern int real_line_number;
    #define PREC_LINE_NUMBER ((real_line_number >= 0) ? real_line_number : yylineno)

%}

%union {
    struct TopLevel *top_level;
    struct TypeDefinition *type_definition;
    struct Declaration *declaration;
    struct DeclarationList *declaration_list;
    struct VarList *var_list;
    struct VarDecl *var_decl;

    struct Expr *expression;
    struct ConstExpr *const_expression;

    struct Statement *stat;
    struct SelectionStatement *selection_stat;
    struct LabeledStatement *labeled_stat;
    struct IterationStatement *iteration_stat;
    struct JumpStatement *jump_stat;
    struct CDefineStatement *c_define_stat;

    struct Block *block;
    struct BlockList *block_list;
    struct BlockItem *block_item;

    struct EnumValue *enum_val;
    struct EnumeratorList *enum_list;

    struct ArgumentExpressionList *arg_list;
    struct TypeParamList *type_param_list;
    struct TypeParam *type_param;

    struct Type *type;

    struct DesignatorList *designator_list;
    struct Designator *designator;
    struct InitializerList *initializer_list;
    struct Initializer *initializer;

    enum StorageClass storage_class;
    enum Qualifier qualifier;

    char *identifier;
    char *string_literal;
    double float_constant;
    uintmax_t int_constant;
    uintmax_t uint_constant;
}

%type <expression> primary_expression postfix_expression unary_expression cast_expression
%type <expression> arithmetic_expression conditional_expression
%type <expression> assignment_expression non_comma_expression expression

%type <const_expression> constant_expression

%type <var_decl> id_decl
%type <var_list> var_list
%type <type_definition> type_definition
%type <declaration> declaration
%type <declaration_list> struct_declaration_list constdata_block

%type <initializer> initializer compound_literal_initializer
%type <initializer_list> initializer_list
%type <designator_list> designation designator_list
%type <designator> designator

%type <stat> statement
%type <expression> expression_statement
%type <jump_stat> jump_statement
%type <iteration_stat> iteration_statement
%type <labeled_stat> labeled_statement
%type <labeled_stat> labeled_statement_switch
%type <selection_stat> selection_statement
%type <identifier> c_include_statement
%type <c_define_stat> c_define_statement

%type <arg_list> argument_expression_list

%type <block> compound_statement
%type <block_list> labeled_statement_list
%type <block_list> block_item_list
%type <block_item> block_item

%type <storage_class> storage_class
%type <type> type regular_type concrete_type base_type user_defined_type
%type <qualifier> type_qualifier
%type <type_param_list> parameter_type_list parameter_list parameter_mandatory_name_type_list parameter_mandatory_name_list
%type <type_param> parameter_declaration parameter_mandatory_name_declaration
%type <enum_list> enumerator_list
%type <enum_val> enumerator

%type <top_level> top_level_item top_level translation_unit;

%type <string_literal> string_literal_list

%token <float_constant> FLOAT_CONSTANT
%token <int_constant> INT_CONSTANT
%token <uint_constant> UINT_CONSTANT
%token <identifier> IDENTIFIER
%token <string_literal> STRING_LITERAL
%token SIZEOF COUNTOF TYPEOF TYPE TUPLE
%token PTR_METHOD_OP METHOD_OP PTR_OP LEFT_OP RIGHT_OP LE_OP GE_OP EQ_OP NE_OP
%token AND_OP OR_OP

%token INLINE EXTERN STATIC RESTRICT MUT VOLATILE
%token BOOL UPTR IPTR U8 I8 U16 I16 U32 I32 U64 I64 F32 F64 VOID SELF VARTYPE
%token EXTRACT STRUCT UNION T_UNION ENUM CONSTDATA UNIQUE LOCAL
%token ELLIPSIS
%token C_INCLUDE C_DEFINE

%token ASSIGN_ADDITION

%left LOWEST_LEFT_PRECEDENCE
%left OR_OP
%left AND_OP
%left OR
%left XOR
%left AND
%left EQ_OP NE_OP
%left LE_OP '<' '>' GE_OP
%left LEFT_OP RIGHT_OP
%left '+' '-'
%left '*' '/' '%'
%left AS
%right '&' '^' '!' '~' NOT

%token CASE DEFAULT IF ELSE SWITCH WHILE DO FOR GOTO LOOP CONTINUE BREAK FALL RETURN

%start top_level

%%

primary_expression
	: IDENTIFIER
	    { $$ = DUP_T(Expr, Identifier, .identifier = $1); }
	| INT_CONSTANT
	    { $$ = DUP_T(Expr, Int, .int_num = $1); }
	| UINT_CONSTANT
	    { $$ = DUP_T(Expr, UInt, .uint_num = $1); }
	| FLOAT_CONSTANT
	    { $$ = DUP_T(Expr, Float, .fp_num = $1); }
	| string_literal_list
	    { $$ = DUP_T(Expr, String, .string = $1); }
	| '(' expression ')'
	    { $$ = $2; }
	;

string_literal_list
    : STRING_LITERAL
      { $$ = $1; }
    | string_literal_list STRING_LITERAL
      { asprintf(&$$, "%s%s", $1, $2); free($1); free($2); }
    ;

postfix_expression
	: primary_expression
	    { $$ = $1; }
	| postfix_expression '[' expression ']'
	    { $$ = BIN_EXPR(Index, $1, $3) }
	| postfix_expression '(' ')'
	    { $$ = DUP_T(Expr, FunctionCall, .function_call = { .callee = $1, .args = NULL}); }
	| postfix_expression '(' argument_expression_list ')'
	    { $$ = DUP_T(Expr, FunctionCall, .function_call = { .callee = $1, .args = $3}); }
	| postfix_expression '(' argument_expression_list ',' ')'
	    { $$ = DUP_T(Expr, FunctionCall, .function_call = { .callee = $1, .args = $3}); }
	| postfix_expression '.' IDENTIFIER
	    { $$ = DUP_T(Expr, StructAccess, .struct_access_deref = { .e = $1, .member = $3}); }
	| postfix_expression PTR_OP IDENTIFIER
	    { $$ = DUP_T(Expr, StructDeref, .struct_access_deref = { .e = $1, .member = $3}); }
	| postfix_expression METHOD_OP IDENTIFIER '(' ')'
	    { $$ = DUP_T(Expr, StructMethod, .struct_access_deref = { .e = $1, .member = $3, .method_args = NULL}); }
	| postfix_expression METHOD_OP IDENTIFIER '(' argument_expression_list ')'
	    { $$ = DUP_T(Expr, StructMethod, .struct_access_deref = { .e = $1, .member = $3, .method_args = $5}); }
	| postfix_expression PTR_METHOD_OP IDENTIFIER '(' ')'
	    { $$ = DUP_T(Expr, StructDerefMethod, .struct_access_deref = { .e = $1, .member = $3, .method_args = NULL}); }
	| postfix_expression PTR_METHOD_OP IDENTIFIER '(' argument_expression_list ')'
	    { $$ = DUP_T(Expr, StructDerefMethod, .struct_access_deref = { .e = $1, .member = $3, .method_args = $5}); }
	| '<' type '>' compound_literal_initializer
	    { $$ = DUP_T(Expr, CompoundLiteral, .compound_literal = { .type = $2, .init = $4 } ); }
	| '<' parameter_mandatory_name_type_list '>' compound_literal_initializer
	    { $$ = DUP_T(Expr, CompoundLiteral, .compound_literal = { .named_parameters = $2, .init = $4 } ); }
	| STATIC '<' type '>' compound_literal_initializer
	    { $$ = DUP_T(Expr, CompoundLiteral, .compound_literal = { .type = $3, .init = $5, .is_static = true } ); }
	| STATIC '<' parameter_mandatory_name_type_list '>' compound_literal_initializer
	    { $$ = DUP_T(Expr, CompoundLiteral, .compound_literal = { .named_parameters = $3, .init = $5, .is_static = true } ); }
	;

argument_expression_list
	: assignment_expression
	    { $$ = DUP((struct ArgumentExpressionList){ .expr = $1, .next = NULL }); }
	| argument_expression_list ',' assignment_expression
	    { $1->next = DUP((struct ArgumentExpressionList){ .expr = $3, .prev = $1, .next = NULL }); $$ = $1->next; }
	;

unary_expression
	: postfix_expression
	    { $$ = $1; }
	| NOT cast_expression
	    { $$ = UN_EXPR(Not, $2); }
	| '&' cast_expression
	    { $$ = UN_EXPR(Ref, $2); }
	| '^' cast_expression
	    { $$ = UN_EXPR(Deref, $2); }
	| '~' cast_expression
	    { $$ = UN_EXPR(Neg, $2); }
	| '!' cast_expression
	    { $$ = UN_EXPR(BoolNot, $2); }
	| SIZEOF '(' expression ')'
	    { $$ = UN_EXPR(Sizeof, $3); }
	| SIZEOF '(' type ')'
	    { $$ = DUP_T(Expr, SizeofType, .sizeof_countof_type = $3); }
	| COUNTOF '(' expression ')'
	    { $$ = UN_EXPR(Countof, $3); }
	| COUNTOF '(' type ')'
	    { $$ = DUP_T(Expr, CountofType, .sizeof_countof_type = $3); }
	;

cast_expression
	: unary_expression
	    { $$ = $1; }
	| '<' type '>' cast_expression
	    { $$ = DUP_T(Expr, Cast, .cast = { .type = $2, .e = $4 }); }
	| cast_expression AS type
	    { $$ = DUP_T(Expr, Cast, .cast = { .type = $3, .e = $1 }); }
	;

arithmetic_expression
    : cast_expression
	    { $$ = $1; }
    | arithmetic_expression '*' arithmetic_expression
	    { $$ = BIN_EXPR(Mul, $1, $3) }
    | arithmetic_expression '/' arithmetic_expression
	    { $$ = BIN_EXPR(Div, $1, $3) }
    | arithmetic_expression '%' arithmetic_expression
	    { $$ = BIN_EXPR(Mod, $1, $3) }
    | arithmetic_expression '+' arithmetic_expression
	    { $$ = BIN_EXPR(Add, $1, $3) }
    | arithmetic_expression '-' arithmetic_expression
	    { $$ = BIN_EXPR(Sub, $1, $3) }
    | arithmetic_expression LEFT_OP arithmetic_expression
	    { $$ = BIN_EXPR(LeftShift, $1, $3) }
    | arithmetic_expression RIGHT_OP arithmetic_expression
	    { $$ = BIN_EXPR(RightShift, $1, $3) }
    | arithmetic_expression '<' arithmetic_expression
	    { $$ = BIN_EXPR(Less, $1, $3) }
    | arithmetic_expression '>' arithmetic_expression
	    { $$ = BIN_EXPR(More, $1, $3) }
    | arithmetic_expression LE_OP arithmetic_expression
	    { $$ = BIN_EXPR(LessEqual, $1, $3) }
    | arithmetic_expression GE_OP arithmetic_expression
	    { $$ = BIN_EXPR(MoreEqual, $1, $3) }
    | arithmetic_expression EQ_OP arithmetic_expression
	    { $$ = BIN_EXPR(Equal, $1, $3) }
    | arithmetic_expression NE_OP arithmetic_expression
	    { $$ = BIN_EXPR(NotEqual, $1, $3) }
    | arithmetic_expression AND arithmetic_expression
	    { $$ = BIN_EXPR(And, $1, $3) }
    | arithmetic_expression XOR arithmetic_expression
	    { $$ = BIN_EXPR(Xor, $1, $3) }
    | arithmetic_expression OR arithmetic_expression
	    { $$ = BIN_EXPR(Or, $1, $3) }
    | arithmetic_expression AND_OP arithmetic_expression
	    { $$ = BIN_EXPR(BoolAnd, $1, $3) }
    | arithmetic_expression OR_OP arithmetic_expression
	    { $$ = BIN_EXPR(BoolOr, $1, $3) }
    ;

conditional_expression
	: arithmetic_expression
	    { $$ = $1; }
	| arithmetic_expression '?' expression ':' arithmetic_expression
	    { $$ = DUP_T(Expr, Ternary, .ternary = { .cond = $1, .if_true = $3, .if_false = $5 }); }
	;

/*Missing: check it's actually constant lol*/
constant_expression
    : conditional_expression
	    { $$ = DUP((struct ConstExpr){ .expr = $1 }); }
    ;

assignment_expression
	: conditional_expression
	    { $$ = $1; }
	| unary_expression ASSIGN_ADDITION assignment_expression
	    { $$ = BIN_EXPR(AssignAdd, $1, $3) }
	| unary_expression '=' assignment_expression
	    { $$ = BIN_EXPR(Assign, $1, $3) }
	;

non_comma_expression
    : assignment_expression
    ;

expression
	: non_comma_expression
	    { $$ = $1; }
	| expression ',' non_comma_expression
	    { $$ = BIN_EXPR(Sequence, $1, $3) }
	;



declaration
    : type var_list
        { $$ = DUP((struct Declaration) { .class = None, .type = $1, .vars = $2 }); }
    | type var_list ','
        { $$ = DUP((struct Declaration) { .class = None, .type = $1, .vars = $2 }); }
    ;

var_list
    : id_decl
        { $$ = DUP((struct VarList){ .decl = $1, .next = NULL}); }
    | var_list ',' id_decl
        { $1->next = DUP((struct VarList){ .decl = $3, .prev = $1, .next = NULL }); $$ = $1->next; }
    ;

id_decl
    : IDENTIFIER
        { $$ = DUP((struct VarDecl){ .name = $1, .val = NULL}); }
    | IDENTIFIER '=' initializer
        { $$ = DUP((struct VarDecl){ .name = $1, .val = $3}); }
    ;

initializer
    : assignment_expression
        { $$ = DUP_T(Initializer, Expr, .expr = $1); }
    | compound_literal_initializer
        { $$ = $1; }
    ;

compound_literal_initializer
    : '{' initializer_list '}'
        { $$ = DUP_T(Initializer, Data, .data = $2); }
    | '{' initializer_list ',' '}'
        { $$ = DUP_T(Initializer, Data, .data = $2); }
    | '$' compound_statement
        { $$ = DUP_T(Initializer, Code, .code = $2); }
    | INLINE '$' compound_statement
        { $$ = DUP_T(Initializer, Code, .code = $3, .is_inline = true); }
    ;

initializer_list
	: initializer
        { $$ = DUP((struct InitializerList){ .designation = NULL, .current = $1, .next = NULL}); }
	| designation initializer
        { $$ = DUP((struct InitializerList){ .designation = $1, .current = $2, .next = NULL}); }
	| initializer_list ',' initializer
        { $1->next = DUP((struct InitializerList){ .designation = NULL, .current = $3, .prev = $1, .next = NULL}); $$ = $1->next; }
	| initializer_list ',' designation initializer
        { $1->next = DUP((struct InitializerList){ .designation = $3, .current = $4, .prev = $1, .next = NULL}); $$ = $1->next; }
	;

designation
	: designator_list '='
	    { $$ = $1; }
	;

designator_list
	: designator
	    { $$ = DUP((struct DesignatorList){ .desig = $1, .next = NULL }); }
	| designator_list designator
	    { $1->next = DUP((struct DesignatorList){ .desig = $2, .prev = $1, .next = NULL }); $$ = $1->next; }
	;

designator
	: '[' constant_expression ']'
	    { $$ = DUP_T(Designator, DesignatorIndex, .index = $2); }
	| '.' IDENTIFIER
	    { $$ = DUP_T(Designator, Access, .access = $2); }
	;

storage_class
    : EXTERN
        { $$ = Extern; }
    | STATIC
        { $$ = Static; }
    ;

type
    : regular_type
        { $$ = $1; }
    | type_qualifier type
        {
            // Two qualifiers together get squashed into a qualifier bit vector
            if ($2->tag == Qualifier) {
                $$ = $2;
                $$->qualifier.qualifiers |= $1;
            } else {
                $$ = DUP_T(Type, Qualifier, .qualifier = { .qualifiers = $1, .t = $2});
            }
        }
    ;

regular_type
    : '(' regular_type ')'
	    { $$ = $2; }
    | concrete_type
	    { $$ = $1; }
    | regular_type type_qualifier
        {
            // Two qualifiers together get squashed into a qualifier bit vector
            if ($1->tag == Qualifier) {
                $$ = $1;
                $$->qualifier.qualifiers |= $2;
            } else {
                $$ = DUP_T(Type, Qualifier, .qualifier = { .qualifiers = $2, .t = $1});
            }
        }
    ;

concrete_type
    : base_type
    | TYPEOF '(' expression ')'
        { $$ = DUP_T(Type, TypeofExpr, .typeof_expr = $3); }
    | TYPEOF '(' type ')'
        { $$ = DUP_T(Type, TypeofType, .typeof_type = $3); }
    | regular_type '&'
        { $$ = DUP_T(Type, Reference, .reference = $1); }
    | regular_type '[' ']'
        { $$ = DUP_T(Type, Array, .array = { .size = NULL, .t = $1}); }
    | regular_type '[' constant_expression ']'
        { $$ = DUP_T(Type, Array, .array = { .size = $3, .t = $1}); }
    | regular_type '(' '&' ')' '(' parameter_type_list ')'
        { $$ = DUP_T(Type, FunPointer, .fun_pointer = { .return_type = $1, .param_list = $6}); }
    ;


type_qualifier
	: MUT
	    { $$ = Mut; }
	| RESTRICT
	    { $$ = Restrict; }
	| VOLATILE
	    { $$ = Volatile; }
	;

base_type
	: VOID
	    { $$ = DUP_T(Type, Void); }
	| SELF
	    { $$ = DUP_T(Type, Self); }
	| VARTYPE
	    { $$ = DUP_T(Type, VarType); }
	| BOOL
	    { $$ = DUP_T(Type, Bool); }
	| UPTR
	    { $$ = DUP_T(Type, uptr); }
	| IPTR 
	    { $$ = DUP_T(Type, iptr); }
	| U8
	    { $$ = DUP_T(Type, u8); }
	| I8 
	    { $$ = DUP_T(Type, i8); }
    | U16 
	    { $$ = DUP_T(Type, u16); }
    | I16 
	    { $$ = DUP_T(Type, i16); }
    | U32 
	    { $$ = DUP_T(Type, u32); }
    | I32 
	    { $$ = DUP_T(Type, i32); }
    | U64 
	    { $$ = DUP_T(Type, u64); }
    | I64 
	    { $$ = DUP_T(Type, i64); }
    | F32 
	    { $$ = DUP_T(Type, f32); }
    | F64
	    { $$ = DUP_T(Type, f64); }
    | user_defined_type
        { $$ = $1; }
    | user_defined_type constdata_block
        { $$ = $1; $$->user_defined_type.const_data = $2; }
	;

user_defined_type
    : '@' IDENTIFIER
        { $$ = DUP_T(Type, CType, .user_defined_type = { .tag_name = $2 }); }
    | TUPLE '(' parameter_type_list ')'
        { $$ = DUP_T(Type, Tuple, .user_defined_type = { .tuple_members = $3 }); }
    | STRUCT IDENTIFIER
	    { $$ = DUP_T(Type, Struct, .user_defined_type = { .tag_name = $2 }); }
    | T_UNION  IDENTIFIER
	    { $$ = DUP_T(Type, TUnion, .user_defined_type = { .tag_name = $2 }); }
    | UNION IDENTIFIER
	    { $$ = DUP_T(Type, Union, .user_defined_type = { .tag_name = $2 }); }
    | ENUM  IDENTIFIER
	    { $$ = DUP_T(Type, Enum, .user_defined_type = { .tag_name = $2 }); }
    ;

parameter_type_list
	:
	    { $$ = NULL; }
	| parameter_list
	    { $$ = $1; }
	| parameter_list ','
	    { $$ = $1; }
	| parameter_list ',' ELLIPSIS
	    { $1->next = DUP((struct TypeParamList){ .param = NULL, .prev = $1, .next = NULL }); $$ = $1->next; }
	| parameter_list ',' ELLIPSIS ','
	    { $1->next = DUP((struct TypeParamList){ .param = NULL, .prev = $1, .next = NULL }); $$ = $1->next; }
	;

parameter_list
	: parameter_declaration
	    { $$ = DUP((struct TypeParamList){ .param = $1, .next = NULL }); }
	| parameter_list ',' parameter_declaration
	    { $1->next = DUP((struct TypeParamList){ .param = $3, .prev = $1, .next = NULL }); $$ = $1->next; }
	;

parameter_declaration
	: type
	    { $$ = DUP((struct TypeParam) { .type = $1, .name = NULL }); }
	| type IDENTIFIER
	    { $$ = DUP((struct TypeParam) { .type = $1, .name = $2 }); }
	;

parameter_mandatory_name_type_list
	:
	    { $$ = NULL; }
	| parameter_mandatory_name_list
	    { $$ = $1; }
	| parameter_mandatory_name_list ','
	    { $$ = $1; }
	| parameter_mandatory_name_list ',' ELLIPSIS
	    { $1->next = DUP((struct TypeParamList){ .param = NULL, .prev = $1, .next = NULL }); $$ = $1->next; }
	| parameter_mandatory_name_list ',' ELLIPSIS ','
	    { $1->next = DUP((struct TypeParamList){ .param = NULL, .prev = $1, .next = NULL }); $$ = $1->next; }
	;

parameter_mandatory_name_list
	: parameter_mandatory_name_declaration
	    { $$ = DUP((struct TypeParamList){ .param = $1, .next = NULL }); }
	| parameter_mandatory_name_list ',' parameter_mandatory_name_declaration
	    { $1->next = DUP((struct TypeParamList){ .param = $3, .prev = $1, .next = NULL }); $$ = $1->next; }
	;

parameter_mandatory_name_declaration
	: type IDENTIFIER
	    { $$ = DUP((struct TypeParam) { .type = $1, .name = $2 }); }
	| IDENTIFIER
	    { $$ = DUP((struct TypeParam) { .type = NULL, .name = $1 }); }
	;

type_definition
    : TYPE STRUCT IDENTIFIER '=' '{' struct_declaration_list '}' ';'
        { $$ = DUP_T(TypeDefinition, NewStruct, .struct_or_union_def = { .name = $3, .declarations = $6 }); }
    | TYPE STRUCT IDENTIFIER '=' '{' struct_declaration_list '}' constdata_block ';'
        { $$ = DUP_T(TypeDefinition, NewStruct, .struct_or_union_def = { .name = $3, .declarations = $6, .const_data = $8  }); }
    | TYPE UNION IDENTIFIER  '=' '{' struct_declaration_list '}' ';'
        { $$ = DUP_T(TypeDefinition, NewUnion, .struct_or_union_def = { .name = $3, .declarations = $6 }); }
    | TYPE T_UNION IDENTIFIER  '=' '{' struct_declaration_list '}' ';'
        { $$ = DUP_T(TypeDefinition, NewTUnion, .struct_or_union_def = { .name = $3, .declarations = $6 }); }
    | TYPE T_UNION IDENTIFIER '=' '{' struct_declaration_list '}' constdata_block ';'
        { $$ = DUP_T(TypeDefinition, NewTUnion, .struct_or_union_def = { .name = $3, .declarations = $6, .const_data = $8  }); }
    | TYPE ENUM IDENTIFIER   '=' '{' enumerator_list '}' ';'
        { $$ = DUP_T(TypeDefinition, NewEnum, .enum_def = { .name = $3, .values = $6 }); }
    | TYPE ENUM IDENTIFIER   '=' '{' enumerator_list ',' '}' ';'
        { $$ = DUP_T(TypeDefinition, NewEnum, .enum_def = { .name = $3, .values = $6 }); }
    | TYPE ENUM IDENTIFIER   '=' '{' enumerator_list '}' constdata_block ';'
        { $$ = DUP_T(TypeDefinition, NewEnum, .enum_def = { .name = $3, .values = $6, .const_data = $8 }); }
    | TYPE ENUM IDENTIFIER   '=' '{' enumerator_list ',' '}' constdata_block ';'
        { $$ = DUP_T(TypeDefinition, NewEnum, .enum_def = { .name = $3, .values = $6, .const_data = $9 }); }
    ;

constdata_block
    : CONSTDATA '{' struct_declaration_list '}'
        { $$ = $3; }
    | LOCAL CONSTDATA '{' struct_declaration_list '}'
        { $$ = $4; while ($$->prev != NULL) { $$ = $$->prev; }     $$->starts_local_block = true; while ($$->next != NULL) { $$ = $$->next; }  }
    ;

struct_declaration_list
	: declaration ';'
	    { $$ = DUP((struct DeclarationList){ .decl = $1, .next = NULL }); }
	| struct_declaration_list declaration ';'
	    { $1->next = DUP((struct DeclarationList){ .decl = $2, .prev = $1, .next = NULL }); $$ = $1->next; }
	| UNIQUE declaration ';'
	    { $$ = DUP((struct DeclarationList){ .decl = $2, .next = NULL, .unique = true }); }
	| struct_declaration_list UNIQUE declaration ';'
	    { $1->next = DUP((struct DeclarationList){ .decl = $3, .prev = $1, .next = NULL, .unique = true }); $$ = $1->next; }
	| struct_declaration_list ';'
	    { $$ = $1; }
	;

enumerator_list
	: enumerator
	   { $$ = DUP((struct EnumeratorList){ .val = $1, .next = NULL }); }
	| enumerator_list ',' enumerator
	   { $1->next = DUP((struct EnumeratorList){ .val = $3, .prev = $1, .next = NULL }); $$ = $1->next; }
	;

enumerator
	: IDENTIFIER
	    { $$ = DUP((struct EnumValue) { .name = $1, .val = NULL }); }
	| IDENTIFIER '=' constant_expression
	    { $$ = DUP((struct EnumValue) { .name = $1, .val = $3 }); }
	;

statement
	: labeled_statement
	    { $$ = DUP_T(Statement, Labeled, .l = $1); }
	| compound_statement
	    { $$ = DUP_T(Statement, Block, .b = $1); }
	| expression_statement
	    { $$ = DUP_T(Statement, Expression, .e = $1); }
	| selection_statement
	    { $$ = DUP_T(Statement, Selection, .s = $1); }
	| iteration_statement
	    { $$ = DUP_T(Statement, Iteration, .i = $1); }
	| jump_statement
	    { $$ = DUP_T(Statement, Jump, .j = $1); }
	| c_include_statement
	    { $$ = DUP_T(Statement, CInclude, .c_include = $1); }
	| c_define_statement
	    { $$ = DUP_T(Statement, CDefine, .d = $1); }
	;

c_include_statement
    : C_INCLUDE STRING_LITERAL
	    { $$ = $2; }
	;

c_define_statement
    : C_DEFINE IDENTIFIER ':' expression ';'
        {$$ = DUP((struct CDefineStatement){ .parameters = NULL, .macro_name = $2, .macro_value = $4});}
    | C_DEFINE IDENTIFIER '(' argument_expression_list ')' ':' expression ';'
        {$$ = DUP((struct CDefineStatement){ .parameters = $4, .macro_name = $2, .macro_value = $7});}
    ;


labeled_statement_list
	: labeled_statement
	    { $$ =
	        DUP(
	            (struct BlockList){
	                .item = DUP_T(BlockItem, Statement,
	                    .stat = DUP_T(Statement, Labeled, .l = $1)
	                ),
	                .next = NULL
	            }
	        );
	    }
	| labeled_statement_list labeled_statement
	    { $1->next = DUP((struct BlockList){ .item = DUP_T(BlockItem, Statement, .stat = DUP_T(Statement, Labeled, .l = $2)), .prev = $1, .next = NULL }); $$ = $1->next; }
	| labeled_statement_switch
	    { $$ =
	        DUP(
	            (struct BlockList){
	                .item = DUP_T(BlockItem, Statement,
	                    .stat = DUP_T(Statement, Labeled, .l = $1)
	                ),
	                .next = NULL
	            }
	        );
	    }
	| labeled_statement_list labeled_statement_switch
	    { $1->next = DUP((struct BlockList){ .item = DUP_T(BlockItem, Statement, .stat = DUP_T(Statement, Labeled, .l = $2)), .prev = $1, .next = NULL }); $$ = $1->next; }
	;

labeled_statement
	: IDENTIFIER ':' statement
	    { $$ = DUP_T(LabeledStatement, Label, .label_name = $1, .stat = $3); }
	| DEFAULT ':' statement
	    { $$ = DUP_T(LabeledStatement, Default_Label, .stat = $3); }
	;

labeled_statement_switch
	: CASE constant_expression ':' statement
	    { $$ = DUP_T(LabeledStatement, Case, .case_expr = $2, .stat = $4); }
	| CASE EXTRACT '(' IDENTIFIER ',' IDENTIFIER ',' IDENTIFIER ')' ':' statement
	    { $$ = DUP_T(LabeledStatement, CaseExtract, .case_extract = { .tag = $4, .from = $6, .to = $8 }, .stat = $11); }
	| CASE constant_expression ':' statement FALL ';'
	    { $$ = DUP_T(LabeledStatement, CaseFall, .case_expr = $2, .stat = $4); }
	;

compound_statement
	: '{' '}'
	    { $$ = NULL; }
	| '{' block_item_list '}'
	    { $$ = DUP((struct Block){ .contents = $2 }); }
	;

block_item_list
	: block_item
	    { $$ = DUP((struct BlockList){ .item = $1, .next = NULL }); }
	| block_item_list block_item
	    { $1->next = DUP((struct BlockList){ .item = $2, .prev = $1, .next = NULL }); $$ = $1->next; }
	;

block_item
	: type_definition 
	    { $$ = DUP_T(BlockItem, TypeDefinition, .tdef = $1); }
	| storage_class declaration ';'
	    { $$ = DUP_T(BlockItem, Declaration, .decl = $2); $$->decl->class = $1; }
	| declaration ';'
	    { $$ = DUP_T(BlockItem, Declaration, .decl = $1); }
	| statement
	    { $$ = DUP_T(BlockItem, Statement, .stat = $1); }
	;

expression_statement
	: ';'
	    { $$ = NULL; }
	| expression ';'
	    { $$ = $1; }
	;

selection_statement
	: IF '(' declaration ')' statement
	    { $$ = DUP_T(SelectionStatement, If, .simple_if = { .decl = $3, .action = $5 }); }
	| IF EXTRACT '(' IDENTIFIER ',' expression ',' IDENTIFIER ')' statement
	    { $$ = DUP_T(SelectionStatement, IfExtract, .simple_if_extract = { .tag = $4,
	                                                                       .from = $6,
	                                                                       .to = $8,
	                                                                       .action = $10 }); }
	| IF '(' declaration ';' ')' statement
	    { $$ = DUP_T(SelectionStatement, If, .simple_if = { .decl = $3, .action = $6 }); }
	| IF '(' declaration ';' expression ')' statement
	    { $$ = DUP_T(SelectionStatement, If, .simple_if = { .decl = $3, .clause = $5, .action = $7 }); }
	| IF '(' expression ')' statement
	    { $$ = DUP_T(SelectionStatement, If, .simple_if = { .clause = $3, .action = $5 }); }
	| IF '(' declaration ')' statement ELSE statement
	    { $$ = DUP_T(SelectionStatement, IfElse, .if_else = { .decl = $3, .action_true = $5, .action_false = $7 }); }
	| IF EXTRACT '(' IDENTIFIER ',' expression ',' IDENTIFIER ')' statement ELSE statement
	    { $$ = DUP_T(SelectionStatement, IfElseExtract, .if_else_extract = { .tag = $4,
	                                                                       .from = $6,
	                                                                       .to = $8,
	                                                                       .action_true = $10,
	                                                                       .action_false = $12 }); }
	| IF '(' declaration ';' ')' statement ELSE statement
	    { $$ = DUP_T(SelectionStatement, IfElse, .if_else = { .decl = $3, .action_true = $6, .action_false = $8 }); }
	| IF '(' declaration ';' expression ')' statement ELSE statement
	    { $$ = DUP_T(SelectionStatement, IfElse, .if_else = { .decl = $3, .clause = $5, .action_true = $7, .action_false = $9 }); }
	| IF '(' expression ')' statement ELSE statement
	    { $$ = DUP_T(SelectionStatement, IfElse, .if_else = { .clause = $3, .action_true = $5, .action_false = $7 }); }
	| SWITCH '(' declaration ')' '{' labeled_statement_list '}'
	    { $$ =
	        DUP_T(SelectionStatement, Switch,
	            .switch_stat = {
	                .decl = $3,
	                .block = DUP_T(Statement, Block, .b = DUP((struct Block){ .contents = $6 }))
	            }
	        );
	     }
	| SWITCH '(' declaration ';' ')' '{' labeled_statement_list '}'
	    { $$ = DUP_T(SelectionStatement, Switch, .switch_stat = { .decl = $3, .block = DUP_T(Statement, Block, .b = DUP((struct Block){ .contents = $7 })) }); }
	| SWITCH '(' declaration ';' expression ')' '{' labeled_statement_list '}'
	    { $$ = DUP_T(SelectionStatement, Switch, .switch_stat = { .decl = $3, .clause = $5, .block = DUP_T(Statement, Block, .b = DUP((struct Block){ .contents = $8 })) }); }
	| SWITCH '(' expression ')' '{' labeled_statement_list '}'
	    { $$ = DUP_T(SelectionStatement, Switch, .switch_stat = { .clause = $3, .block = DUP_T(Statement, Block, .b = DUP((struct Block){ .contents = $6 })) }); }
	;

iteration_statement
	: WHILE '(' expression ')' statement
	    { $$ = DUP_T(IterationStatement, While, .while_dowhile_stat = { .expr = $3, .stat = $5 }); }
	| DO statement WHILE '(' expression ')' ';'
	    { $$ = DUP_T(IterationStatement, DoWhile, .while_dowhile_stat = { .expr = $5, .stat = $2 }); }
	| FOR '(' expression_statement expression_statement ')' statement
	    { $$ = DUP_T(IterationStatement, For_Expr, .for_stat_expr = { .init = $3, .clause = $4, .stat = $6 }); }
	
	| FOR '(' expression_statement expression_statement expression ')' statement
	    { $$ = DUP_T(IterationStatement, For_Expr, .for_stat_expr = { .init = $3, .clause = $4, .update = $5, .stat = $7 }); }
	| FOR '(' declaration ';' expression_statement ')' statement
	    { $$ = DUP_T(IterationStatement, For_Decl, .for_stat_decl = { .init = $3, .clause = $5, .stat = $7 }); }
	| FOR '(' declaration ';' expression_statement expression ')' statement
	    { $$ = DUP_T(IterationStatement, For_Decl, .for_stat_decl = { .init = $3, .clause = $5, .update = $6, .stat = $8 }); }
	;

jump_statement
	: GOTO IDENTIFIER ';'
	    { $$ = DUP_T(JumpStatement, Goto, .goto_stat = { .label_name = $2 }); }
	| CONTINUE ';'
	    { $$ = DUP_T(JumpStatement, Continue); }
	| BREAK ';'
	    { $$ = DUP_T(JumpStatement, Break); }
	| RETURN ';'
	    { $$ = DUP_T(JumpStatement, Return, .return_stat = { .expr = NULL }); }
	| RETURN expression ';'
	    { $$ = DUP_T(JumpStatement, Return, .return_stat = { .expr = $2 }); }
	| LOOP '(' ')' ';'
	    { $$ = DUP_T(JumpStatement, Loop, .loop_args = NULL); }
	| LOOP '(' argument_expression_list ')' ';'
	    { $$ = DUP_T(JumpStatement, Loop, .loop_args = $3); }
	;

top_level_item
	: type_definition
	    { $$ = DUP_T(TopLevel, TDef, .tdef = $1, .next = NULL); }
	| statement
	    { $$ = DUP_T(TopLevel, Stat, .stat = $1, .next = NULL); }
	| storage_class declaration ';'
	    { $$ = DUP_T(TopLevel, Decl, .decl = $2, .next = NULL); $$->decl->class = $1; }
	| declaration ';'
	    { $$ = DUP_T(TopLevel, Decl, .decl = $1, .next = NULL); }
    ;

translation_unit
	: top_level_item
	    { $$ = $1; }
	| translation_unit top_level_item
	    { $1->next = $2; $$ = $1->next; $$->prev = $1; }
	;

top_level
    : translation_unit
        { transpile($1); }

%%
extern char yytext[];
extern int column;

int yyerror(const char *s)
{
	fflush(stdout);

    FILE *local_file = fopen(filename, "r");
    unsigned count = 0;
    if (local_file != NULL) {
        char line[1024];
        while (fgets(line, sizeof(line), local_file) != NULL) {
            if ((PREC_LINE_NUMBER == 0 && count == 0) || (PREC_LINE_NUMBER > 0 && count == PREC_LINE_NUMBER-1) || (PREC_LINE_NUMBER > 1 && count == PREC_LINE_NUMBER-2)) {
                fprintf(stderr, "%s", line);
                count += 1;
            } else {
                count += 1;
            }
        }
        fclose(local_file);
    }
	fprintf(stderr, "%*s\n", column, "^");
    fprintf(stderr, "%s:%d:%d: Error near indicated line: %s\n", filename, PREC_LINE_NUMBER, column+1, s);
	return 1;
}
