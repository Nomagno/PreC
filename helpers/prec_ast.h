#ifndef _PREC_AST_H
#define _PREC_AST_H

#include <stdint.h>
#include <stdbool.h>
#define C(_c1, _c2) (int16_t)(_c1 << 8 | + _c2)

#define REWIND_LIST(_name) do { while (_name->prev != NULL) { _name = _name->prev; } } while(0)
#define FORWARD_LIST(_name) do { while (_name->next != NULL) { _name = _name->next; } } while(0)

// For bison, set the source line automatically for each struct
#ifdef FROM_BISON
    #define DUP(...) ({typeof(__VA_ARGS__) *tmp;\
                      tmp = malloc(sizeof(__VA_ARGS__));\
                      *tmp = __VA_ARGS__;\
                      tmp->source_line = PREC_LINE_NUMBER;\
                      tmp; })
#else
    #define DUP(...) ({typeof(__VA_ARGS__) *tmp;\
                      tmp = malloc(sizeof(__VA_ARGS__));\
                      *tmp = __VA_ARGS__;\
                      tmp; })
#endif
    #define DUP_T(_type, _tag, ...) DUP((struct _type){.tag = _tag, __VA_ARGS__})

    #define BIN_EXPR(_tag, _arg1, _arg2) DUP_T(Expr, Binary, .binOp = { .tag = _tag, .e1 = _arg1, .e2 = _arg2 });
    #define UN_EXPR(_tag, _arg) DUP_T(Expr, Unary, .unOp = { .tag = _tag, .e = _arg});

enum BinOp {
    Mul='*',
    Div='/',
    Mod='%',
    Add='+',
    Sub='-',
    And='a',
    BoolAnd='A',
    Or='o',
    BoolOr='O',
    Xor='x',
    LeftShift=C('<','<'),
    RightShift=C('>','>'),
    Less='<',
    More='>',
    Equal=C('=','='),
    MoreEqual=C('>','='),
    LessEqual=C('<','='),
    NotEqual=C('!','='),
    Assign='=',
    AssignAdd=C('+','='),
    Sequence=',',
    Index='i',
};

enum UnOp {
    Sizeof='s',
    Countof='C',
    Ref='&',
    Deref='^',
    Neg='~',
    Not='n',
    BoolNot='!',
};

enum ExprType {
    SizeofType='t',
    CountofType='C',
    Unary='u',
    Binary='b',
    FunctionCall='F',
    Identifier='i',
    String='s',
    Ternary='c',
    Float='f',
    Int='d',
    UInt='D',
    Constant='c',
    Cast='<',
    CompoundLiteral='l',
    StructDeref=C('-', '>'),
    StructAccess='.',
    StructDerefMethod=C('M', 'D'),
    StructMethod='M',
};

struct Type;
struct Initializer;

struct Expr {
    enum ExprType tag;
    union {
        struct {
            struct Expr *e;
            char *member;
            struct ArgumentExpressionList *method_args;
        } struct_access_deref;

        struct {
            enum BinOp tag;
            struct Expr *e1;
            struct Expr *e2;
        } binOp;

        struct {
            enum UnOp tag;
            struct Expr *e;
        } unOp;

        struct Type *sizeof_countof_type;

        struct {
            struct Type *type;
            struct Expr *e;
        } cast;

        struct {
            struct Expr *cond;
            struct Expr *if_true;
            struct Expr *if_false;
        } ternary;

        struct {
            struct Expr *callee;
            struct ArgumentExpressionList *args;
        } function_call;

        struct {
            struct Type *type;
            struct TypeParamList *named_parameters;
            struct Initializer *init;
            bool is_static;
        } compound_literal;

        char *string;
        char *identifier;
        double fp_num;
        uintmax_t int_num;
        uintmax_t uint_num;
    };
    unsigned source_line;
};
struct ConstExpr;

struct ArgumentExpressionList {
    struct Expr *expr;
    struct ArgumentExpressionList *prev;
    struct ArgumentExpressionList *next;
    unsigned source_line;
};

struct Designator {
    enum {Access='a', DesignatorIndex='i'} tag;
    union {
        char *access;
        struct ConstExpr *index;
    };
    unsigned source_line;
};

struct DesignatorList {
    struct Designator *desig;
    struct DesignatorList *prev;
    struct DesignatorList *next;
    unsigned source_line;
};

struct InitializerList {
    struct DesignatorList *designation;
    struct Initializer *current;
    struct InitializerList *prev;
    struct InitializerList *next;
    unsigned source_line;
};

struct Initializer {
    enum InitializerSort { Expr='e', Data='d', Code='c' } tag;
    union {
        struct Expr *expr;
        struct InitializerList *data;
        struct Block *code;
    };
    // This backchannel is filled in
    // with the identifier of the anonymous function
    // when a function-valued literal is translated
    char *code_backchannel;
    unsigned source_line;
    bool is_inline;
};

enum TypeSort {
    Self='S',
    VarType='V',
    Qualifier='q',
    Reference='r',
    FunPointer='f',
    Array='a',
    TypeofExpr='t',
    TypeofType='T',
    Struct='s',
    Tuple=C('t','u'),
    Union='u',
    TUnion='U',
    Enum='e',
    CType=C('c','t'),
    f64=C('f',64),
    f32=C('f',32),
    i64=C('i',64),
    u64=C('u',64),
    i32=C('i',32),
    u32=C('u',32),
    i16=C('i',16),
    u16=C('u',16),
    i8=C('i',8),
    u8=C('u',8),
    iptr=C('i','p'),
    uptr=C('u','p'),
    Void='v',
    Bool='b',
};

struct Block;
struct EnumeratorList;
struct TypeParamList;

enum Qualifier {
   Mut = 1 << 0,
   Restrict = 1 << 1,
   Volatile = 1 << 2,
};

typedef uint8_t QualifierBitVector;

struct Type {
    enum TypeSort tag;
    union {
        struct Expr *typeof_expr;

        struct Type *typeof_type;

        struct Type *reference;

        struct {
            QualifierBitVector qualifiers;
            struct Type *t;
        } qualifier;

        struct {
            struct ConstExpr *size;
            struct Type *t;
        } array;

        struct {
            char *tag_name;
            struct DeclarationList *const_data;
        } user_defined_type;

        char *c_type;

        struct {
            struct Type *return_type;
            struct TypeParamList *param_list;
        } fun_pointer;

        struct {
            struct TypeParamList *member_list;
            struct DeclarationList *const_data;
        } tuple;
    };
    unsigned source_line;
};

enum TypeDefinitionSort {
    NewStruct,
    NewUnion,
    NewTUnion,
    NewEnum
};

struct TypeDefinition {
    enum TypeDefinitionSort tag;
    union {
        struct {
            char *name;
            struct DeclarationList *declarations;
            struct DeclarationList *const_data;
        } struct_or_union_def;

        struct {
            char *name;
            struct EnumeratorList *values;
        } enum_def;
    };
    unsigned source_line;
};

struct TypeParam {
    struct Type *type;
    char *name;
    unsigned source_line;
};
struct TypeParamList {
    struct TypeParam *param; // NULL: ellipsis
    struct TypeParamList *prev;
    struct TypeParamList *next;
    unsigned source_line;
};

struct EnumeratorList {
    struct EnumValue *val;
    struct EnumeratorList *prev;
    struct EnumeratorList *next;
    unsigned source_line;
};

struct EnumValue {
    char *name;
    struct ConstExpr *val;
    unsigned source_line;
};


struct ConstExpr {
    struct Expr *expr;
    unsigned source_line;
};


enum StorageClass {
    None='n',
    Static='s',
    Extern='e',
};

struct VarDecl {
    char *name;
    struct Initializer *val;
    unsigned source_line;
};

struct VarList {
    struct VarDecl *decl;
    struct VarList *prev;
    struct VarList *next;
    unsigned source_line;
};

struct Declaration {
    enum StorageClass class;
    struct Type *type;
    struct VarList *vars;
    unsigned source_line;
};

struct DeclarationList {
    struct Declaration *decl;
    struct DeclarationList *prev;
    struct DeclarationList *next;
    unsigned source_line;
    unsigned scope_level;
    bool unique;
    bool starts_local_block;
};

struct Block {
    struct BlockList *contents;
    unsigned source_line;
};

struct BlockList {
    struct BlockItem *item;
    struct BlockList *prev;
    struct BlockList *next;
    unsigned source_line;
};

struct BlockItem {
    enum { Statement='s', Declaration='d', TypeDefinition='t' } tag;
    union {
        struct TypeDefinition *tdef;
        struct Statement *stat;
        struct Declaration *decl;
    };
    unsigned source_line;
};

enum StatementType {
    Labeled='l',
    Block='b',
    Expression='e',
    Selection='s',
    Iteration='i',
    Jump='j',
    CInclude='I',
    CDefine='D',
};

struct Statement {
    enum StatementType tag;
    union {
        struct LabeledStatement *l;
        struct Block *b;
        struct Expr *e; // NULL for ';'
        struct SelectionStatement *s;
        struct IterationStatement *i;
        struct JumpStatement *j;
        char *c_include;
        struct CDefineStatement *d;
    };
    unsigned source_line;
};

struct CDefineStatement {
    struct ArgumentExpressionList *parameters;
    char *macro_name;
    struct Expr *macro_value;
    
    unsigned source_line;
};

struct SelectionStatement {
    enum { If='i', IfElse='e', IfExtract='I', IfElseExtract='E', Switch='s' } tag;
    union {
        struct {
            struct Declaration *decl;
            struct Expr *clause;
            struct Statement *action;
        } simple_if;
        struct {
            char *tag;
            struct Expr *from;
            char *to;

            struct Statement *action;
        } simple_if_extract;
        struct {
            struct Declaration *decl;
            struct Expr *clause;
            struct Statement *action_true;
            struct Statement *action_false;
        } if_else;
        struct {
            char *tag;
            struct Expr *from;
            char *to;

            struct Statement *action_true;
            struct Statement *action_false;
        } if_else_extract;
        struct {
            struct Declaration *decl;
            struct Expr *clause;
            struct Statement *block;
        } switch_stat;
    };
    unsigned source_line;
};

struct JumpStatement {
    enum { Return='r', Continue='c', Goto='g', Break='b', Loop='l'} tag;
    union {
        struct {
            struct Expr* expr;
        } return_stat;
        struct {
            char *label_name;
        } goto_stat;
        struct ArgumentExpressionList *loop_args;
    };
    unsigned source_line;
};

struct LabeledStatement {
    enum { Case='c', CaseExtract='e', CaseFall='f', Default_Label='d', Label='l' } tag;
    char *label_name; // For the Label case
    struct ConstExpr *case_expr; // For the Case case
    struct {
        char *tag;
        char *from;
        char *to;
    } case_extract; // For the Case case
    struct Statement *stat; // For all cases
    unsigned source_line;
};

struct IterationStatement {
    enum { While='w', DoWhile='d', For_Decl='f', For_Expr='F' } tag;
    union {
        struct {
            struct Expr *expr;
            struct Statement *stat;
        } while_dowhile_stat;
        struct {
            struct Declaration *init;
            struct Expr *clause;
            struct Expr *update;
            struct Statement *stat;
        } for_stat_decl;
        struct {
            struct Expr *init;
            struct Expr *clause;
            struct Expr *update;
            struct Statement *stat;
        } for_stat_expr;
    };
    unsigned source_line;
};

// Top level node
struct TopLevel {
    enum {TDef='t', Stat='s', Decl='d'} tag;
    union {
        struct TypeDefinition *tdef;
        struct Statement *stat;
        struct Declaration *decl;
    };
    struct TopLevel *prev;
    struct TopLevel *next;
    unsigned source_line;
};

#endif
