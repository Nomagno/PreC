#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <assert.h>
#include <stdbool.h>

#include "prec_ast.h"
#include "prec_transpiler.h"
#include "prec_symbol_table.h"
#include "prec_type_table.h"

// There is a linked list of output buffers, a new one will be inserted if a function
// is translated within a function being translated.
// This is needed exists because preC supports anonymous functions.
// These are translated to a static function declared just before the current definition,
// with a unique name, and a pointer to this function at the usage site.
// When a declaration ends, the buffers are printed, then the linked list is cleared.

// basic pseudocode example:
// f() { x = func(){ B; y = func() { C; } }; A; }

// translation:
// static anon_1() { C; }
// static anon_0() { B; y = anon_1; }
// f() { x = anon_0; A; }


// top-level declarations of function pointers with no qualifiers **MUST** be turned into
// function declarations, or declaration + definition if it's also initialized.
// so rather than the process described above,
// directly translate the type with the variable name as the identifier, then do not print the equals sign, then directly translate the block.
// if there's no block, then insert a semicolon at the end
// if it's a list, then treat it as several different declarations
// thankfully, 'no qualifiers' implies constness in preC, so there is in fact no risk of
// issues with redefinition of symbols.


unsigned global_identifier_counter = 0;
int global_indent_level = 0;
int global_scope_level = 0;
char *current_funname = NULL;
struct Type *current_funtype = NULL;

SymPtr sym_table;
TypeTablePtr type_table;

void check_empty_tables(void) {
    SymPtr sym_table_tmp = sym_table;
    while (sym_table_tmp->next != NULL) {
        //Verify all local symbols where removed
        assert(sym_table_tmp->next->scope_level == 0);
        sym_table_tmp = sym_table_tmp->next;
    }

    TypeTablePtr type_table_tmp = type_table;
    while (type_table_tmp->next != NULL) {
        //Verify all local types were removed
        assert(type_table_tmp->next->scope_level == 0);
        type_table_tmp = type_table_tmp->next;
    }
}

struct BufferList {
    size_t size;
    char *buf;
    struct BufferList *next;
};

struct BufferList *buffer_list;

struct BufferList *current_buffer;

#define SAVE_BUFFER()\
    int saved_indent = global_indent_level; \
    int saved_scope = global_scope_level; \
    global_indent_level = 0; \
    struct BufferList *saved_buffer = current_buffer;

#define RESTORE_BUFFER()\
    current_buffer = saved_buffer; \
    global_indent_level = saved_indent; \
    global_scope_level = saved_scope;

#define ENTER_SCOPE(_source_line)\
    global_scope_level += 1; \
    /*fprintf(stderr, "Entering scope at line %d\n", _source_line);*/

#define EXIT_SCOPE(_source_line)\
    global_scope_level -= 1; \
    /*fprintf(stderr, "Exiting scope at line %d\n", _source_line);*/ \
    assert(global_scope_level >= 0); \
    cull_types(type_table, global_scope_level+1); \
    cull_symbols(sym_table, global_scope_level+1);


#define NEW_REFERENCE(_e, _source) DUP_T(Expr, Unary, .unOp = { .tag = Ref, .e = _e }, .source_line = _source)

#define NEW_CAST(_e, _t, _source) DUP_T(Expr, Cast, .cast = { .type = _t, .e = _e }, .source_line = _source)

#define NEW_COMPOUND_LITERAL(_e, _t, _source)\
    DUP_T(Expr, CompoundLiteral, .compound_literal = {\
        .type = _t, \
        .init = DUP_T(Initializer, Data, \
            .data = DUP((struct InitializerList){ \
                .current = DUP_T(Initializer, Expr, .expr = _e, .source_line = _source), \
                .source_line = _source }), \
            .source_line = _source)}, \
        .source_line = _source)

#define NEW_INT(_x, _source) DUP_T(Expr, Int, .int_num = _x, .source_line = _source)

#define NEW_IDENTIFIER(_id, _source) DUP_T(Expr, Identifier, .identifier = _id, .source_line = _source)

#define NEW_ACCESS(_e, _id, _source) DUP_T(Expr, StructAccess, .struct_access_deref = { .e = _e, .member = _id }, .source_line = _source)

#define WRAP_BLOCK(_b, _source) DUP_T(Statement, Block, .b = _b, .source_line = _source)

#define GROUP(...) __VA_ARGS__

#define QUALIFY(_t, _q, _source)\
{  QualifierBitVector q = _q;\
    if (_t->tag == Qualifier) {\
        q = q | _t->qualifier.qualifiers;\
        _t = _t->qualifier.t;\
    }\
    _t = DUP_T(Type, Qualifier, \
    .qualifier = { \
        .qualifiers = q, \
        .t = _t \
    }, \
    .source_line = _source); \
}

#define DISCARD_QUALIFIERS(_type) do { \
        if (_type && _type->tag == Qualifier) \
            _type = _type->qualifier.t; \
        } \
    while(0)

struct BufferList *create_buffer(void) {
    struct BufferList *retval = calloc(sizeof(struct BufferList), 1);
    retval->next = NULL;
    retval->size = 0;
    retval->buf = NULL;
    return retval;
}


void print_buffer_list(struct BufferList *list) {
    struct BufferList *curr = list;
    while (curr != NULL) {
        char *buf = curr->buf;
        if (buf == NULL)
            buf = "";
        printf("%s\n", buf);
        curr = curr->next;
    }
}

void destroy_buffer_list(struct BufferList *list) {
    struct BufferList *curr = list;
    while (curr != NULL) {
        free(curr->buf);
        struct BufferList *old = curr;
        curr = curr->next;
        free(old);
    }
}

bool dry_run = false;
struct Type *enclosing_constdata_type = NULL;
struct Type *enclosing_var_type = NULL;

bool freeform;

unsigned previous_source_line = 0;

// Indicates the source line, if 0 then there's no source line.
// Set by every call to p_src.
// Consumed by every call to p that follows a newline.
// Calls to p_src that have their source line parameter as -1 do not alter source_line.
unsigned source_line = 0;

// If a newline was just printed, then source_line must be != 0
_Bool newline_just_printed = 0;

extern const char *pretty_filename;
extern const char *filename;
extern bool disable_linetranslation;

#define FILENAME_GRACEFUL ((pretty_filename != NULL) ? pretty_filename : filename)

#define p(...) {\
        if (newline_just_printed) { \
            if (source_line == 0) { \
                fprintf(stderr, "Warning: no source line for: \""); \
                fprintf(stderr, __VA_ARGS__); \
                fprintf(stderr, "\" last known line: %d\n", previous_source_line); \
                newline_just_printed = 0; \
            } else { \
                if (pretty_filename != NULL && disable_linetranslation == false) { \
                    if (current_buffer->size > 0 && current_buffer->buf && current_buffer->buf[current_buffer->size-1] != '\n')\
                        print_buf(current_buffer, "\n"); \
                    char *tmpstr;\
                    asprintf(&tmpstr, "#line %d\n", source_line); \
                    print_buf(current_buffer, tmpstr); \
                    free(tmpstr); \
                } \
                source_line = 0; \
                newline_just_printed = 0; \
                tabs(); \
            } \
        } \
    if (!dry_run) { \
        char *tmpstr;\
        asprintf(&tmpstr, __VA_ARGS__);\
        print_buf(current_buffer, tmpstr); \
        free(tmpstr); \
    }\
}

#define p_src(_source_line, ...) { \
    if (_source_line >= 0) \
        source_line = _source_line; \
    p(__VA_ARGS__); \
}

void print_buf(struct BufferList *x, const char *s) {
    char *oldbuf = x->buf;
    asprintf(&x->buf, "%s%s", (oldbuf == NULL) ? "" : oldbuf, s);
    x->size += strlen(s);
    free(oldbuf);
}

#define set_src(_source_line) { previous_source_line = source_line; source_line = _source_line; }

#define NEWLINE() { if (freeform == false) { p("\n"); newline_just_printed = true; } }

#define INDENT_STR "  "
void tabs(void) {
    if (!dry_run) {
        for (int i = 0; i < global_indent_level; i++) {
            print_buf(current_buffer, INDENT_STR);
        }
    }
}

// t_XXX functions transpile directly to the buffer
// t_str_XXX functions return a transpiled string


// main resource used: http://unixwiz.net/techtips/reading-cdecl.html

// VALUE_IFNOT_TEST(X) only pastes T of no vara
#define VALUE_IFNOT_TEST(...) __VA_ARGS__
#define VALUE_IFNOT_TEST1(...)
#define VALUE_IFNOT(COND, ...) VALUE_IFNOT_TEST ## COND ( __VA_ARGS__ )
#define __VA_ALT__(__x, ...) VALUE_IFNOT(__VA_OPT__(1), __x) __VA_ARGS__


// Returns type the expression reduces to if. If it's not inferrable (unknown symbols), returns NULL
// this is used ONLY for constdata, the rest of the type inference is done by the C compiler.
// Constdata is a PreC typesystem level feature, so we WILL be able to infer a specific struct/union/enum
// type if and only if we have the type in the type table
struct Type *t_expr(struct Expr *x, struct Type *expected_type, bool inline_when_possible);
#define t_expr(_x, _t, ...) t_expr(_x, _t, __VA_ALT__(false, __VA_ARGS__))

bool isBaseType(enum TypeSort x) {
    return x == TypeofExpr
        || x == TypeofType
        || x == Struct
        || x == Tuple
        || x == Union
        || x == TUnion
        || x == Enum
        || x == CType
        || x == f64
        || x == f32
        || x == i64
        || x == u64
        || x == i32
        || x == u32
        || x == i16
        || x == u16
        || x == i8
        || x == u8
        || x == uptr
        || x == iptr
        || x == Bool
        || x == Void
        || x == Self
        || x == VarType
        ;
}

struct Type *getBaseType(struct Type *x) { 
    if (x == NULL)
        return NULL;

    if (isBaseType(x->tag))
        return x;

    switch(x->tag) {
        case Qualifier:
            return getBaseType(x->qualifier.t);
        case Reference:
            return getBaseType(x->reference);
        case Array:
            return getBaseType(x->array.t);
        case FunPointer:
            return NULL;
        case TypeofExpr:
        case TypeofType:
        case Struct:
        case Tuple:
        case Union:
        case TUnion:
        case Enum:
        case CType:
        case f64:
        case f32:
        case i64:
        case u64:
        case i32:
        case u32:
        case i16:
        case u16:
        case i8:
        case u8:
        case iptr:
        case uptr:
        case Void:
        case Bool:
        case Self:
        case VarType:
        default:
            assert(!"Default or base type in getBaseType reached when it should not happen");
            return NULL;
    }

    return NULL;
}

char *t_str_type(struct Type *x, char *identifier, bool fun_pointer_dereferenced);

bool hasConst(QualifierBitVector q) { return (q & Mut) == 0; }
bool hasVolatile(QualifierBitVector q) { return q & Volatile; }
bool hasRestrict(QualifierBitVector q) { return q & Restrict; }

// probably dispatch qualifiers and pointers to one left stack, and
// arrays and functions to another right stack
// in the left stack, right == inner
// in the right stack, left == inner

// a stack might not be the right analogy, what I got told by a friend is this:
// >> Add another layer of parens every time you switch from left to right, always put the basic type on the far left, qualifier placement is finnicky...
// so probably gotta add a marker in the dispatch when this condition happens, to insert parentheses where appropiate (when switching from right to left buffers)

struct TypeBuffer {
    char *buf; // where the full type will be composed, holds the base type too
    size_t size;

    QualifierBitVector base_type_qualifiers;

    enum {Nothing, Left, Right} last_written_to_buffer;

    size_t left_buffer_pos;
    char left_buffer[1024];

    size_t right_buffer_pos;
    char right_buffer[1024];
};

void print_type_buf(struct TypeBuffer *x, const char *s) {
    char *oldbuf = x->buf;
    asprintf(&x->buf, "%s%s", (oldbuf == NULL) ? "" : oldbuf, s);
    x->size += strlen(s);
    free(oldbuf);
}


struct TypeBuffer *new_type_buffer(void) {
    struct TypeBuffer *retval = calloc(sizeof(struct TypeBuffer), 1);
    retval->last_written_to_buffer = Nothing;

    retval->left_buffer_pos = sizeof(retval->left_buffer)/2;
    retval->right_buffer_pos = sizeof(retval->right_buffer)/2;
    return retval;
}

#define p_t(...) {\
    char *tmpstr;\
    asprintf(&tmpstr, __VA_ARGS__);\
    print_type_buf(type_buffer, tmpstr); \
    free(tmpstr); \
}

// arg list is the list of the textual representation of each paramter in the function type
void dispatch_function(struct TypeBuffer *type_buffer, char *arg_list[]) {
    type_buffer->last_written_to_buffer = Right;

    type_buffer->right_buffer_pos -= 1;
    type_buffer->right_buffer[type_buffer->right_buffer_pos] = ')';

    char **begginning = arg_list;

    // We do two passes: one to reserve space, and another to actually copy the arguments
    size_t size = 0;
    while (*arg_list != NULL) {
        size += strlen(*arg_list);

        // Reserve space for ", "
        if (*(arg_list+1) != NULL)
            size += 2;

        arg_list++;
    }
    type_buffer->right_buffer_pos -= size+1;

    // Copy over the parameters
    size_t curr_pos = type_buffer->right_buffer_pos;
    type_buffer->right_buffer[curr_pos] = '(';
    curr_pos += 1;


    arg_list = begginning;

    while (*arg_list != NULL) {
        size_t len = strlen(*arg_list);
        memcpy(type_buffer->right_buffer+curr_pos, *arg_list, len);
        curr_pos += strlen(*arg_list);

        if (*(arg_list+1) != NULL)
            memcpy(type_buffer->right_buffer+curr_pos, ", ", 2);

        curr_pos += 2;
        arg_list++;
    }

}

void dispatch_array(struct TypeBuffer *type_buffer, struct Expr *expression) {
    type_buffer->last_written_to_buffer = Right;

    type_buffer->right_buffer_pos -= 1;
    type_buffer->right_buffer[type_buffer->right_buffer_pos] = ']';

    if (expression != NULL) {
        struct BufferList *saved_buffer = current_buffer;
        current_buffer = create_buffer();

        t_expr(expression, DUP((struct Type) { .tag = u32 }), true /*inline_when_possible*/);

        size_t size = current_buffer->size;
        char *buf = current_buffer->buf;

        type_buffer->right_buffer_pos -= size;
        memcpy(type_buffer->right_buffer+type_buffer->right_buffer_pos, buf, size);

        free(buf);
        free(current_buffer);
        current_buffer = saved_buffer;
    }

    type_buffer->right_buffer_pos -= 1;
    type_buffer->right_buffer[type_buffer->right_buffer_pos] = '[';
}

// Dispatch to left buffer
void dispatch_pointer(struct TypeBuffer *type_buffer) {
    if (type_buffer->last_written_to_buffer == Right) {
        type_buffer->left_buffer_pos -= 2;
        type_buffer->left_buffer[type_buffer->left_buffer_pos] = '(';
        type_buffer->left_buffer[type_buffer->left_buffer_pos+1] = '*';

        type_buffer->right_buffer_pos -= 1;
        type_buffer->right_buffer[type_buffer->right_buffer_pos] = ')';
    } else {
        type_buffer->left_buffer_pos -= 1;
        type_buffer->left_buffer[type_buffer->left_buffer_pos] = '*';
    }
    type_buffer->last_written_to_buffer = Left;
}

void str_insert(char dest[], const char src[], size_t pos) {
    char *buf = calloc(strlen(dest)+strlen(src)+2, 1);
    size_t len = 0;

    strncpy(buf, dest, pos);
    len += pos;
    strncpy(buf+len, src, strlen(src));
    len += strlen(src);
    strncpy(buf+len, dest+pos, strlen(dest)-pos);

    strncpy(dest, buf, strlen(buf));
}

#define LEFT_BUFFER_END (type_buffer->left_buffer+type_buffer->left_buffer_pos)

// How it works: const will always be dispatched unless what is being dispatched is a mut
// a mut cancels a nearby const
void dispatch_qualifiers(struct TypeBuffer *type_buffer, enum TypeSort tag, bool is_const, bool is_restrict, bool is_volatile) {
    if (isBaseType(tag)) {
        if (!is_const)
            type_buffer->base_type_qualifiers |= Mut;
        else
            type_buffer->base_type_qualifiers &= ~Mut;

        if (is_restrict)
            type_buffer->base_type_qualifiers |= Restrict;
        if (is_volatile)
            type_buffer->base_type_qualifiers |= Volatile;
    } else {
        unsigned pos = 0;
        if (type_buffer->left_buffer[type_buffer->left_buffer_pos] == '('
           && type_buffer->left_buffer[type_buffer->left_buffer_pos+1] == '*') {
            pos = 2;
        } else if (type_buffer->left_buffer[type_buffer->left_buffer_pos] == '*') {
            pos = 1;
        } else {
            // No, we don't actually error out, we want to be able to gracefully handle this one as dispatch_qualifiers is used in more places than needed
            // on purpose:

            //fprintf(stderr, "Compiler internal precondition violation: Don't know how to parse this internal type left buffer: %s.\n",
            //    LEFT_BUFFER_END);
            //assert(false);
            return;
        }

        size_t lenconst = strlen("const ");
        const char *cconst = "const ";
        // insert qualifiers
        if (is_const) {
            // If there's already a const, do nothing
            size_t size = strlen(LEFT_BUFFER_END+pos);

            if ((int)size-(int)lenconst >= 0
                && strncmp(LEFT_BUFFER_END+pos, cconst, lenconst) == 0)
            {
                // fprintf(stderr, "keeping const:%s;\n", LEFT_BUFFER_END);
                ;
            } else {
                // fprintf(stderr, "adding const:%s;\n", LEFT_BUFFER_END);
                str_insert(LEFT_BUFFER_END, cconst, pos);
            }
            pos += lenconst;

        } else {
            // If there's a const, remove it
            size_t size = strlen(LEFT_BUFFER_END);

            if ((int)size-(int)lenconst >= 0
                && strncmp(LEFT_BUFFER_END+pos, cconst, lenconst) == 0)
            {
                // fprintf(stderr, "removing const:%s;\n", LEFT_BUFFER_END);
                memmove(LEFT_BUFFER_END+pos, LEFT_BUFFER_END+pos+lenconst, strlen(LEFT_BUFFER_END+pos+lenconst)+1);
            } else {
                // fprintf(stderr, "had to remove a const but none was found:%s;\n", LEFT_BUFFER_END);
            }
        }

        if (is_volatile) {
            str_insert(LEFT_BUFFER_END+pos, "volatile ", pos);
            pos += strlen("volatile ");
        }
        if (is_restrict) {
            str_insert(LEFT_BUFFER_END+pos, "restrict ", pos);
        }
    }
}

char *type_id(struct Type *x) {
    assert(x != NULL);
    switch(x->tag) {
        case Self:
            return type_id(enclosing_constdata_type);
        case VarType:
            return type_id(enclosing_var_type);
        case TypeofType:
        case TypeofExpr:
            assert(!"Typeof not supported for tuples for now");
            break;
        case Tuple: {
            char *retval = NULL;
            //  translate each of the parameters, also applying this as needed:
                // "Like struct members, tuple members must always be implicitly mut"
            struct TypeParamList *node = x->user_defined_type.tuple_members;
            REWIND_LIST(node);
            unsigned counter = 0;
            asprintf(&retval, "__prec_internal_tuple_");

            while (node != NULL) {
                assert(node->param != NULL);

                bool is_impl = node->param->name && strcmp(node->param->name, "__impl__") == 0;
                if (is_impl) {
                    node = node->next;
                    continue;
                }

                char *member_name = node->param->name;
                if (member_name == NULL) {
                    // Unnamed tuple members get the name _0 if in first position, _1 if in second, etc.
                    asprintf(&member_name, "ANON%d", counter);
                }

                QUALIFY(node->param->type, Mut, node->param->type->source_line);

                asprintf(&retval, "%s_%s_%s", retval, type_id(node->param->type), member_name);

                if (node->param->type)
                node = node->next;
                counter += 1;
            }

            asprintf(&retval, "%s__", retval);

            return retval;
        }
        case FunPointer: {
            char *retval = NULL;
            // translate each of the parameters
            asprintf(&retval, "__funptr_");
            asprintf(&retval, "%s_%s", retval, type_id(x->fun_pointer.return_type));

            struct TypeParamList *node = x->fun_pointer.param_list;
            REWIND_LIST(node);

            while (node != NULL) {
                if (node->param == NULL) {
                    asprintf(&retval, "%s_PREC_ELLIPSIS", retval);
                    break;
                }

                char *member_name = node->param->name;
                if (member_name == NULL) {
                    asprintf(&retval, "%s_%s", retval, type_id(node->param->type));
                } else {
                    asprintf(&retval, "%s_%s_%s", retval, type_id(node->param->type), member_name);
                }

                if (node->param->type)
                node = node->next;
            }

            asprintf(&retval, "%s__", retval);

            return retval;
        }
        case Qualifier: {
            char *retval = "";
            if (x->qualifier.qualifiers & Mut) {
                asprintf(&retval, "%smut", retval);
            }
            if (x->qualifier.qualifiers & Volatile) {
                asprintf(&retval, "%svolatile", retval);
            }
            if (x->qualifier.qualifiers & Restrict) {
                asprintf(&retval, "%srestrict", retval);
            }

            char *translated = type_id(x->qualifier.t);
            asprintf(&retval, "%s_%s", retval, translated);
            free(translated);
            return retval;
        }
        case Reference: {
            char *retval = NULL;
            char *translated = type_id(x->reference);
            asprintf(&retval, "ref_%s", translated);
            free(translated);
            return retval;
        }
        case CType: {
            char *retval = NULL;
            asprintf(&retval, "external_%s", x->user_defined_type.tag_name);
            return retval;
        }
        case Struct: {
            char *retval = NULL;
            asprintf(&retval, "struct_%s", x->user_defined_type.tag_name);
            return retval;
        }
        case TUnion: {
            char *retval = NULL;
            asprintf(&retval, "tunion_%s", x->user_defined_type.tag_name);
            return retval;
        }
        case Union: {
            char *retval = NULL;
            asprintf(&retval, "union_%s", x->user_defined_type.tag_name);
            return retval;
        }
        case Enum: {
            char *retval = NULL;
            asprintf(&retval, "enum_%s", x->user_defined_type.tag_name);
            return retval;
        }
        case Array: {
            char *retval = NULL;
            struct Expr *size = x->array.size->expr;
            unsigned array_size = 0;
            while (size->tag == Cast){
                size = size->cast.e;
                if (size->tag == UInt) {
                    array_size = size->uint_num;
                } else if (size->tag == Int) {
                    array_size = size->int_num;
                } else {
                    assert(!"Complex array size expressions not supported yet in tuple type signatures");
                }
            }
            assert(array_size != 0);

            char *translated = type_id(x->array.t);
            asprintf(&retval, "array_%d_%s", array_size, translated);
            free(translated);
            return retval;
        }
        case u8:   return strdup("u8");
        case i8:   return strdup("i8");
        case u16:  return strdup("u16");
        case i16:  return strdup("i16");
        case u32:  return strdup("u32");
        case i32:  return strdup("i32");
        case u64:  return strdup("u64");
        case i64:  return strdup("i64");
        case f32:  return strdup("f32");
        case f64:  return strdup("f64");
        case uptr: return strdup("uptr");
        case iptr: return strdup("iptr");
        case Void: return strdup("void");
        case Bool: return strdup("bool");
        default:
            assert(!"Default in type_id reached when it should not happen");
            return NULL;
    }
}

char *global_tuple_array[1024];

char *register_tuple_if_needed(struct Type *x, bool *had_to_register) {
    assert(x != NULL);

    char *type_identifier = type_id(x);

    int last_free_index = -1;
    bool registered = false;
    for (unsigned i = 0; i < 1024; i++) {
        if (global_tuple_array[i] == NULL) {
            last_free_index = i;
            continue;
        }

        if (strcmp(global_tuple_array[i], type_identifier) == 0) {
            registered = true;
            break;
        }
    }
    *had_to_register = false;
    if (!registered) {
        *had_to_register = true;
        global_tuple_array[last_free_index] = type_identifier;
        // Tuples are lazily created:
        // The first time it's encountered, it is registered as a struct and defined.
        // The name is unique and given by the type_id() function.
        // This gives the effect of all possible tuples appearing to be defined: structural typing.

        //construct a proper regulardata entry for enhanced type inference
        struct DeclarationList *tuple_declaration = NULL;
        {
            struct TypeParamList *node = x->user_defined_type.tuple_members;
            REWIND_LIST(node);
            unsigned counter = 0;
            while (node != NULL) {
                assert(node->param != NULL);
                set_src(node->param->source_line);

                bool is_impl = node->param->name && strcmp(node->param->name, "__impl__") == 0;

                char *member_name = node->param->name;
                if (member_name == NULL) {
                    // Unnamed tuple members get the name _0 if in first position, _1 if in second, etc.
                    asprintf(&member_name, "_%d", counter);
                }

                if (is_impl) {
                    // The "__impl__" variable isn't actually translated, it's only used for its constdata-definition side effects
                    t_str_type(node->param->type, NULL, false);
                } else {
                    struct DeclarationList *to_be_appended =
                        DUP((struct DeclarationList) {
                            .decl = DUP((struct Declaration) {
                                .class = None,
                                .type = node->param->type,
                                DUP((struct VarList){ .source_line = node->param->source_line,
                                    .decl= DUP((struct VarDecl) {
                                                    .name = member_name,
                                                    .val = NULL,
                                                    .source_line = node->param->source_line
                                                })
                                }),
                            }),
                            .prev = tuple_declaration, .next = NULL,
                            .source_line = node->param->source_line,
                            .scope_level = 0
                        });
                    if (tuple_declaration == NULL) {
                        tuple_declaration = to_be_appended;
                    } else {
                        tuple_declaration->next = to_be_appended;
                        tuple_declaration = tuple_declaration->next;
                    }
                    NEWLINE();
                }

                if (node->param->type)
                node = node->next;

                if (!is_impl) {
                    counter += 1;
                }
            }
        }

        push_type(type_table, type_identifier,
                    tuple_declaration, NULL,
                    true /*top_level*/, global_scope_level);

        // We create a new buffer to print the type to,
        // print the code to it, then restore the current buffer.
        SAVE_BUFFER();
        struct BufferList *tmp = buffer_list;

        buffer_list = create_buffer();
        buffer_list->next = tmp;
        current_buffer = buffer_list;

        set_src(x->source_line);
        p("struct %s {", type_identifier);
        NEWLINE();

        global_indent_level += 1;

        struct TypeParamList *node = x->user_defined_type.tuple_members;
        REWIND_LIST(node);
        unsigned counter = 0;
        while (node != NULL) {
            assert(node->param != NULL);
            set_src(node->param->source_line);

            bool is_impl = node->param->name && strcmp(node->param->name, "__impl__") == 0;

            char *member_name = node->param->name;
            if (member_name == NULL) {
                // Unnamed tuple members get the name _0 if in first position, _1 if in second, etc.
                asprintf(&member_name, "_%d", counter);
            }

            if (is_impl) {
                // The "__impl__" variable isn't actually translated, it's only used for its constdata-definition side effects
                t_str_type(node->param->type, NULL, false);
            } else {
                tabs();
                p("%s;", t_str_type(node->param->type, member_name, false));
            }

            NEWLINE();

            if (node->param->type)
            node = node->next;

            if (!is_impl) {
                counter += 1;
            }
        }
        set_src(x->source_line);

        global_indent_level -= 1;
        p("};");
        //NEWLINE();

        RESTORE_BUFFER();
    }

    return type_identifier;
}

void dispatch_constdata(char *type_name, struct DeclarationList *data, bool new_type, bool top_level);

void t_internal_type(struct Type *x, struct TypeBuffer *type_buffer) {
    switch (x->tag) {
    // Compound types: qualifiers, references, function pointers, arrays
    case Self:
        if (enclosing_constdata_type == NULL) {
            fprintf(stderr, "%s:%d:%d: Compiler error: Self type without an enclosing type\n",
                    FILENAME_GRACEFUL, x->source_line, 1);
            exit(1);
        }
        *x = *enclosing_constdata_type;
        t_internal_type(x, type_buffer); 
        break;
    case VarType:
        if (enclosing_var_type == NULL) {
            fprintf(stderr, "%s:%d:%d: Compiler error: VarType type without an enclosing type\n",
                    FILENAME_GRACEFUL, x->source_line, 1);
            exit(1);
        }
        *x = *enclosing_var_type;
        t_internal_type(x, type_buffer); 
        break;
    case Qualifier:
        if (x->qualifier.t->tag == Array) {
            // arrays can't have qualifiers in C, instead apply them to the
            // inner elements
            // u32 [3] mut -> u32 mut [3]
            struct Type curr = *x;
            struct Type *inner_ptr = x->qualifier.t;
            struct Type *inner_inner = inner_ptr->array.t;
            struct Type inner = *x->qualifier.t;
            *x = inner;
            *inner_ptr = curr;
            x->array.t = inner_ptr;
            inner_ptr->qualifier.t = inner_inner;

            // If two qualifier lists exist near each other, merge them
            // u32 mut [3] mut -> u32 mut mut [3] -> u32 mut [3]
            if (inner_ptr->qualifier.t->tag == Qualifier) {
                struct Type *inner = inner_ptr->qualifier.t;
                inner_ptr->qualifier.qualifiers |= inner->qualifier.qualifiers;
                inner_ptr->qualifier.t = inner->qualifier.t;
                free(inner);
            }
            t_internal_type(x, type_buffer);
        } else {
            QualifierBitVector q = x->qualifier.qualifiers;
            t_internal_type(x->qualifier.t, type_buffer);
            dispatch_qualifiers(type_buffer, x->qualifier.t->tag, !(q & Mut), q & Restrict, q & Volatile);
        }
        break;
    case Reference:
        t_internal_type(x->reference, type_buffer);

        dispatch_pointer(type_buffer);
        dispatch_qualifiers(type_buffer, Reference, true, false, false);
        break;
    case Array:
        t_internal_type(x->array.t, type_buffer);

        if (x->array.size == NULL) {
            dispatch_array(type_buffer, NULL);
        } else {
            dispatch_array(type_buffer, x->array.size->expr);
        }
        break;
    case FunPointer:
        unsigned arg_i = 0;
        char *arg_list[65] = {0};
        struct TypeParamList *node = x->fun_pointer.param_list;

        if (node != NULL) {
            REWIND_LIST(node);
            while (node != NULL) {
                // We substract 1 because cell at index 64 will be used for implicit null termination
                if (arg_i >= sizeof(arg_list)/sizeof(char *)-1) {
                    fprintf(stderr, "%s:%d:%d: Compiler error: Function definitions can't have more than 64 arguments (uh, wtf?)\n",
                            FILENAME_GRACEFUL, x->source_line, 1);
                    exit(1);
                }
                arg_list[arg_i] = t_str_type(node->param->type, node->param->name, false);
                node = node->next;
                arg_i += 1;
            }
        }

        dispatch_function(type_buffer, arg_list);

        dispatch_pointer(type_buffer);
        dispatch_qualifiers(type_buffer, FunPointer, true, false, false);

        t_internal_type(x->fun_pointer.return_type, type_buffer);
        break;

    case f64: p_t("double"); break;
    case f32: p_t("float"); break;
    case u64: p_t("uint64_t"); break;
    case i64: p_t("int64_t"); break;
    case u32: p_t("uint32_t"); break;
    case i32: p_t("int32_t"); break;
    case u16: p_t("uint16_t"); break;
    case i16: p_t("int16_t"); break;
    case u8: p_t("uint8_t"); break;
    case i8: p_t("int8_t"); break;
    case uptr: p_t("uintptr_t"); break;
    case iptr: p_t("intptr_t"); break;
    case Void: p_t("void"); break;
    case Bool: p_t("_Bool"); break;
    case TypeofExpr: {
        // TODO: figure out how to reduce these typeofs to the actual type on the compiler side, when possible
        // The issue is ``typeof(some_function_pointer) x'' has to be translated with t_str_type(type, "x", ...), which doesn't play nice with the compiler architecture.
        // The solution is probably to reduce all typeofs on the AST before doing the rest of the translation, as annoying as that is
        p_t("typeof(");

        struct BufferList *saved_buffer = current_buffer;

        current_buffer = &(struct BufferList){ .size = type_buffer->size, .buf = strdup(type_buffer->buf) };

        t_expr(x->typeof_expr, NULL);

        char *oldbuf = type_buffer->buf;
        type_buffer->buf = current_buffer->buf;

        current_buffer = saved_buffer;
        free(oldbuf);

        p_t(")");
        break;
    }
    case TypeofType: {
        // TODO: figure out how to reduce these typeofs to the actual type on the compiler side, when possible
        // The issue is ``typeof(some_abstract_declarator) x'' has to be translated with t_str_type(type, "x", ...), which doesn't play nice with the compiler architecture.
        // The solution is probably to reduce all typeofs on the AST before doing the rest of the translation, as annoying as that is
        p_t("typeof(%s)", t_str_type(x->typeof_type, NULL, false));
        break;
    }
    // User defined types (they can have constdata)
    case CType:
    case Struct:
    case TUnion:
    case Union:
    case Enum:
        if (x->tag == Struct) {
            p_t("struct ");
        } else if (x->tag == TUnion) {
            // Tagged unions are internally structs
            p_t("struct ");
        } else if (x->tag == Union) {
            p_t("union ");
        } else if (x->tag == Enum) {
            p_t("enum ");
        } else if (x->tag == CType) {
            /*Do nothing, the tag name will be printed at the end*/
        }

        if (x->user_defined_type.const_data != NULL) {
            struct Type *saved_enclosing_constdata_type = enclosing_constdata_type;
            enclosing_constdata_type = enclosing_var_type;

            char *name = x->user_defined_type.tag_name;
            if (x->tag == CType) {
                asprintf(&name, "__prec_external_type_%s", x->user_defined_type.tag_name);            
            }
            dispatch_constdata(name, x->user_defined_type.const_data, false /*new_type*/, /*``local constdata'' auto-overrides this to false*/ true /*top_level*/);

            enclosing_constdata_type = saved_enclosing_constdata_type;
        }

        p_t("%s ", x->user_defined_type.tag_name);

        break;
    case Tuple:
        bool had_to_register;
        char *type_identifier = register_tuple_if_needed(x, &had_to_register);
        if (x->user_defined_type.const_data != NULL) {
                struct Type *saved_enclosing_constdata_type = enclosing_constdata_type;
                enclosing_constdata_type = enclosing_var_type;

                dispatch_constdata(type_id(x), x->user_defined_type.const_data, had_to_register /*new_type*/, /*``local constdata'' auto-overrides this to false*/ true /*top_level*/);
            
                enclosing_constdata_type = saved_enclosing_constdata_type;
        }
        p_t("struct %s ", type_identifier);
        break;
    }
    if (isBaseType(x->tag)) {
        /*for base type,s dispatch a const, it will be removed by an outer mut if needed*/
        p_t(" ");
    }
}

// - If identifier is NULL, an abstract generator will be generated.
// - If fun_pointer_dereferenced is true, and the type is a function pointer,
//   then the translation will be done as if it was a function instead of a pointer (no innermost pointer).
char *t_str_type(struct Type *x, char *identifier, bool fun_pointer_dereferenced) {
    if (x == NULL) return "";

    struct TypeBuffer *type_buffer = new_type_buffer();

    if (x->tag == Void) {
        // Void by itself MUST NOT be qualified. Compilers error out.
        // So, we just don't allow this behaviour.
        QUALIFY(x, Mut, x->source_line);
    }

    const char *cconst = "const ";
    const char *cconst_ptr = "*const ";
    size_t lenconst = strlen("const ");

    t_internal_type(x, type_buffer);
    if (!(type_buffer->base_type_qualifiers & Mut)) {
        p_t("%s", cconst);
    }
    if (type_buffer->base_type_qualifiers & Restrict) {
        p_t("restrict ");
    }
    if (type_buffer->base_type_qualifiers & Volatile) {
        p_t("volatile ");
    }

    if (fun_pointer_dereferenced) {
        // To dereference, just remove the innermost pointer, which must always exist for a function pointer
        assert(x->tag == FunPointer);
        size_t size = strlen(LEFT_BUFFER_END);

        assert(((int)type_buffer->left_buffer_pos+(int)size-(int)(lenconst+1)-1) >= 0);
        if (strncmp(LEFT_BUFFER_END+size-(lenconst+1),
                    cconst_ptr,
                    (lenconst+1)) != 0) {
            fprintf(stderr, "%s:%d:%d: Compiler error: Function must be dereferenced but can't:\n",
                    FILENAME_GRACEFUL, x->source_line, 1);
            exit(1);
        }
        memcpy(LEFT_BUFFER_END+size-(lenconst+1), "               ", (lenconst+1));

    }
    p_t("%s", LEFT_BUFFER_END);
    if (identifier != NULL) {
        p_t("%s", identifier);
    }
    p_t("%s", type_buffer->right_buffer+type_buffer->right_buffer_pos);

    char *retval = type_buffer->buf;

    free(type_buffer);
    return retval;
}

/*freeform: no newlines and no indents*/
void t_declaration(struct Declaration *decl, bool freeform, bool top_level, bool comes_from_constdata);
void t_statement(struct Statement *stat);
void t_typedefinition(struct TypeDefinition *tdef, bool top_level);

void t_block(struct Block *b, struct TypeParamList *param_list) {
    if (b == NULL) {
        tabs();
        p("{ }");
        return;
    }

    set_src(b->source_line);
    tabs();
    p("{");
    NEWLINE();

    ENTER_SCOPE(b->source_line);

    global_indent_level += 1;

    // if this block is part of a function, register the parameters in the symbol table
    if (param_list != NULL) {
        REWIND_LIST(param_list);
        while (param_list != NULL) {
            if (param_list->param != NULL && param_list->param->name != NULL) {
                push_symbol(sym_table, param_list->param->name, param_list->param->type, false /*top_level*/, global_scope_level);
            }
            param_list = param_list->next;
        }
    }


    struct BlockList *node = b->contents;
    REWIND_LIST(node);
    while (node != NULL) {
        switch(node->item->tag) {
        case TypeDefinition:
            set_src(node->item->tdef->source_line);
            t_typedefinition(node->item->tdef, false /*top_level*/);


            // purely cosmetic newline
            set_src(node->item->decl->source_line);
            //NEWLINE();
            break;
        case Declaration:
            set_src(node->item->decl->source_line);
            t_declaration(node->item->decl, false, false /*top_level*/, false /*comes_from_constdata*/);


            // purely cosmetic newline
            set_src(node->item->decl->source_line);
            NEWLINE();
            break;
        case Statement:
            set_src(node->item->stat->source_line);
             t_statement(node->item->stat);
            //NEWLINE();
            break;
        }
        node = node->next;
    }

    global_indent_level -= 1;

    set_src(b->source_line);
     tabs();
    p("}");
    NEWLINE();

    EXIT_SCOPE(b->source_line);
}

bool statement_contains_loop(struct Statement *stat) {
    if (!stat) return false;
    switch(stat->tag) {
    case CDefine:
        return false;
    case CInclude:
        return false;
    case Expression:
        return false;
    case Labeled:
        if (!stat->l) return false;
        return statement_contains_loop(stat->l->stat);
    case Block:
        if (!stat->b) return false;
        struct BlockList *b_items = stat->b->contents;
        REWIND_LIST(b_items);
        while (b_items != NULL) {
            if (b_items && b_items->item && b_items->item->tag == Statement) {
                if (statement_contains_loop(b_items->item->stat)) {
                    return true;
                }
            }
            b_items = b_items->next;
        }
        return false;
    case Jump:
        if (!stat->j) return false;
        switch (stat->j->tag) {
        case Loop:
            return true;
        case Return:
        case Continue:
        case Goto:
        case Break:
            return false;
        }
    case Selection:
        if (!stat->s) return false;
        switch (stat->s->tag) {
        case If:
            return statement_contains_loop(stat->s->simple_if.action);
        case IfExtract:
            return statement_contains_loop(stat->s->simple_if.action);
        case IfElse:
            return statement_contains_loop(stat->s->if_else.action_true)
                   || statement_contains_loop(stat->s->if_else.action_false);
        case IfElseExtract:
            return statement_contains_loop(stat->s->if_else.action_true)
                   || statement_contains_loop(stat->s->if_else.action_false);
        case Switch:
            return statement_contains_loop(stat->s->switch_stat.block);
        }
    case Iteration:
        if (!stat->i) return false;
        switch(stat->i->tag) {
        case While:
        case DoWhile:
            return statement_contains_loop(stat->i->while_dowhile_stat.stat);
        case For_Decl:
            return statement_contains_loop(stat->i->for_stat_decl.stat);
        case For_Expr:
            return statement_contains_loop(stat->i->for_stat_expr.stat);
        }
    }
    assert(!"ERROR: Control flow reached end of statement_contains_loop");
}

// The type can be NULL
// It contains information from the type if available for inferrence:
// u32 a = 0; -> t_initializer(0, u32);
// u32 a = {0}; -> t_initializer({0}, u32);
// u32 a = {(u32){0}}; -> t_initializer({t_initializer()}, NULL);
// This is needed to translate function literals, as ${...} by itself can not be compiled
// without a **direct** inferrence type provided, and will result in a compilation error.
// TODO: the named parameters override the names of the type, IF the type is a function pointer type
void t_initializer(struct Initializer *x, struct Type *t, struct TypeParamList *named_parameters) {
    enum InitializerSort tag = x->tag;
    
FunStart:
    switch (tag) {
    case Expr:
    case Data:
        if (tag == Expr && x->expr->tag == CompoundLiteral && x->expr->compound_literal.type == NULL) {
            // Requesting type inference, which is not needed for initializers, so just fall through to data
            x = x->expr->compound_literal.init;
        } else if (tag == Expr) {
            if (x->expr->tag == CompoundLiteral && x->expr->compound_literal.named_parameters != NULL
               && x->expr->compound_literal.init->tag == Code) {
                named_parameters = x->expr->compound_literal.named_parameters;
                tag = Code;
                goto FunStart;
                break;
            }
            t_expr(x->expr, t, true /*inline_when_possible*/);
            break;
        }


        p("{");
        // translate initializer list
        struct InitializerList *node = x->data;
        REWIND_LIST(node);

        while (node != NULL) {
            struct DesignatorList *desig_node = node->designation;
            if (desig_node != NULL) {
                REWIND_LIST(desig_node);
                while (desig_node != NULL) {
                    switch (desig_node->desig->tag) {
                    case Access:
                        p(".%s", desig_node->desig->access);
                        break;
                    case DesignatorIndex:
                        p("[");
                        t_expr(desig_node->desig->index->expr, DUP((struct Type) {.tag = u32}), true /*inline_when_possible*/);
                        p("]");
                        break;
                    }
                    desig_node = desig_node->next;
                }
                p("=");
            }
            t_initializer(node->current, NULL, NULL);
            node = node->next;
            if (node != NULL)
                p(", ");
        }

        p("}");

        break;
    case Code:
        // TODO: make use of the named_parameters parameter to override names <a,b>${return a + b;}
        if (t == NULL) {
            fprintf(stderr, "%s:%d:%d: Compiler error: Function initializer without explicit type\n",
                    FILENAME_GRACEFUL, x->source_line, 1);
            exit(1);
        }

        DISCARD_QUALIFIERS(t);
        if (t->tag != FunPointer) {
            fprintf(stderr, "%s:%d:%d: Compiler error: Explicit type of function initializer must be a function pointer %c\n",
                FILENAME_GRACEFUL, x->source_line, 1, t->tag);
            exit(1);
        }

        if (dry_run)
            return;
        
        // As explanied above, we create a new buffer to print to,
        // print the code to it, then restore the current buffer.
        SAVE_BUFFER();
        struct BufferList *tmp = buffer_list;
        char *saved_funname = current_funname;
        struct Type *saved_funtype = current_funtype;

        buffer_list = create_buffer();
        buffer_list->next = tmp;
        current_buffer = buffer_list;

        /*generate a unique identifier*/
        char *unique_temporary_identifier;
        asprintf(&unique_temporary_identifier, "_prec_anon_%d", global_identifier_counter);
        global_identifier_counter += 1;

        x->code_backchannel = unique_temporary_identifier;
        current_funname = unique_temporary_identifier;
        current_funtype = t;

        if (x->is_inline) {
            p("inline ");
        } else {
            p("static ");
        }

        bool contains_loop = statement_contains_loop(WRAP_BLOCK(x->code, x->source_line));
        if (contains_loop) {
            struct TypeParamList *params = t->fun_pointer.param_list;
            REWIND_LIST(params);
            while (params != NULL) {
                if (params->param != NULL) {
                    /*This is a bit hard to explain, but in order to perform tail recursion,
                     we force the parameters to be mutable. The programmer is expected to know
                     (as explained in the language docs) that top-level constness or arguments
                     disappears as soon as the 'loop' construct appears anywhere in a function*/

                     /*As per the C standard, we are okay to do this because qualifiers
                     do not affect the compatibility of function pointer signatures.*/
                    QUALIFY(params->param->type, Mut, params->param->type->source_line);
                }
                params = params->next;
            }
        }
        
        char *decl = t_str_type(t, unique_temporary_identifier, true /*dereference function pointer*/);
        set_src(x->source_line);
        p("%s", decl);
        // print the code itself

        // save the symbols and types up to the global marker, pop them out of the stack
        SymPtr       tmp_s = new_symbol_table();
        SymPtr s_clone = sym_table;
        while (sym_table->next != NULL) {
            if (sym_table->next->scope_level != 0) {
                SymPtr saved_next = sym_table->next->next;
                SymPtr tmp_tmp_s = tmp_s;
                FORWARD_LIST(tmp_tmp_s);
                tmp_tmp_s->next = sym_table->next;
                tmp_tmp_s->next->next = NULL;
                sym_table->next = saved_next;
            } else {
                sym_table = sym_table->next;
            }
        }
        sym_table = s_clone;

        TypeTablePtr       tmp_t = new_type_table();
        TypeTablePtr t_clone = type_table;
        while (type_table->next != NULL) {
            if (type_table->next->scope_level != 0) {
                TypeTablePtr saved_next = type_table->next->next;
                TypeTablePtr tmp_tmp_t = tmp_t;
                FORWARD_LIST(tmp_tmp_t);
                tmp_tmp_t->next = type_table->next;
                tmp_tmp_t->next->next = NULL;
                type_table->next = saved_next;
            } else {
                type_table = type_table->next;
            }
        }
        type_table = t_clone;

        if (contains_loop) {
            p("{ _prec_function_start:");
        }

        check_empty_tables();
        t_block(x->code, t->fun_pointer.param_list);
        check_empty_tables();

        if (contains_loop) {
            set_src(x->code->source_line);
            p("}");
        }




        // push the saved symbols and types back in
        SymPtr tmp_s_orig = tmp_s;
        FORWARD_LIST(tmp_s);
        tmp_s->next = sym_table->next;
        sym_table->next = tmp_s_orig->next;

        TypeTablePtr tmp_t_orig = tmp_t;
        FORWARD_LIST(tmp_t);
        tmp_t->next = type_table->next;
        type_table->next = tmp_t_orig->next;


        RESTORE_BUFFER();
        current_funname = saved_funname;
        current_funtype = saved_funtype;

        // This will have been set to true by t_block()
        newline_just_printed = false;
        t_expr(
            NEW_REFERENCE(
                NEW_IDENTIFIER(unique_temporary_identifier, x->source_line),
                x->source_line
            ),
            NULL
        );
        break;
    }
}

struct Type *infer_type_funcall(struct Type *t, unsigned position) {
    if (t == NULL)
        return NULL;
    if (t->tag != FunPointer)
        return NULL;

    struct TypeParamList *curr = t->fun_pointer.param_list;
    REWIND_LIST(curr);
    unsigned i = 0;
    while (curr != NULL) {
        // ellipsis ..., not inferrable by definition as we're into variadics territory
        if (curr->param == NULL)
            return NULL;
        if (i == position)
            return curr->param->type;
        curr = curr->next;
        i += 1;
    }
    return NULL;
}

#undef t_expr
#define t_expr(_x, _t, ...) t_expr(_x,_t, __VA_ALT__(inline_when_possible, __VA_ARGS__))
// The expected type is used for type inference, on a best-effort basis
struct Type *t_expr(struct Expr *x, struct Type *expected_type, bool inline_when_possible) {
    struct Type *t;
    struct Type *return_type = NULL;
    switch (x->tag) {
    case SizeofType:
        p("sizeof(");
        p("%s", t_str_type(x->sizeof_countof_type, NULL, false));
        p(")");
        break;
    case CountofType: {
        struct Type *type = x->sizeof_countof_type;
        DISCARD_QUALIFIERS(type);
        if (type == NULL) {
            fprintf(stderr, "%s:%d:%d: Compiler error: Type for countof could not be inferred\n",
                    FILENAME_GRACEFUL, x->source_line, 1);
            exit(1);
        } else if (type->tag != Array) {
            fprintf(stderr, "%s:%d:%d: Compiler error: Type for countof is not an array\n",
                    FILENAME_GRACEFUL, x->source_line, 1);
            exit(1);
        }

        char *type_str = t_str_type(type, false, NULL);
        p("(sizeof(%s)/sizeof((%s){0}[0]))", type_str, type_str);

        break;
    }
    case Unary:
        p("(");
        switch(x->unOp.tag) {
        case Sizeof:
            p("sizeof(");
            t_expr(x->unOp.e, NULL);
            p(")");
            break;
        case Countof: {
            bool saved_dr = dry_run;
            dry_run = true;
            struct Type *expr_type = t_expr(x->unOp.e, NULL);
            dry_run = saved_dr;
            DISCARD_QUALIFIERS(expr_type);
            if (expr_type == NULL) {
                fprintf(stderr, "%s:%d:%d: Compiler error: Type for countof could not be inferred\n",
                        FILENAME_GRACEFUL, x->source_line, 1);
                exit(1);
            } else if (expr_type->tag != Array) {
                fprintf(stderr, "%s:%d:%d: Compiler error: Type for countof is not an array\n",
                        FILENAME_GRACEFUL, x->source_line, 1);
                exit(1);
            }

            char *type_str = t_str_type(expr_type, false, NULL);
            p("(sizeof(%s)/sizeof((%s){0}[0]))", type_str, type_str);

            break;
        }
        case Ref:
            DISCARD_QUALIFIERS(expected_type);
            if (expected_type && expected_type->tag == Reference) {
                expected_type = expected_type->reference;
            }

            p("&");

            t = t_expr(x->unOp.e, expected_type, false /*inline_when_possible*/);
            
            return_type = DUP_T(Type, Reference,
                .reference = t,
                .source_line = (t != NULL) ? t->source_line : x->source_line
            );
            break;
        case Deref:
            if (expected_type) {
                DISCARD_QUALIFIERS(expected_type);
                expected_type = DUP((struct Type){.tag = Reference, .reference = expected_type});
            }

            p("*");

            t = t_expr(x->unOp.e, expected_type);
            DISCARD_QUALIFIERS(t);
            if (t && t->tag == FunPointer) {
                return_type = t;
            } else if (t && t->tag == Reference) {
                return_type = t->reference;
            }
            break;
        case Neg:
            p("-");      t_expr(x->unOp.e, NULL);
            break;
        case Not:
            p("~");      t_expr(x->unOp.e, NULL);
            break;
        case BoolNot:
            p("!");      t_expr(x->unOp.e, NULL);
            break;
        }
        p(")");
        break;
    case Binary:
        p("(");
        switch(x->binOp.tag) {
        case Mul:
            t_expr(x->binOp.e1, NULL); p("*"); t_expr(x->binOp.e2, NULL);
            break;
        case Div:
            t_expr(x->binOp.e1, NULL); p("/"); t_expr(x->binOp.e2, NULL);
            break;
        case Mod:
            t_expr(x->binOp.e1, NULL); p("%c", '%'); t_expr(x->binOp.e2, NULL);
            break;
        case Add:
            struct Type *t1 = t_expr(x->binOp.e1, NULL);
            p("+");
            struct Type *t2 = t_expr(x->binOp.e2, NULL);

            // really approximate pointer arithmetic inference
            DISCARD_QUALIFIERS(t1);
            DISCARD_QUALIFIERS(t2);
            bool t1_ptr = t1 && (t1->tag == Reference || t1->tag == FunPointer);
            bool t2_ptr = t2 && (t2->tag == Reference || t2->tag == FunPointer);
            if (t1_ptr && !t2_ptr)
                return_type = t1;
            else if (t2_ptr && !t1_ptr)
                return_type = t2;

            break;
        case Sub:
            t1 = t_expr(x->binOp.e1, NULL);
            p("-");
            t2 = t_expr(x->binOp.e2, NULL);

            // really approximate pointer arithmetic inference
            DISCARD_QUALIFIERS(t1);
            DISCARD_QUALIFIERS(t2);
            t1_ptr = t1 && (t1->tag == Reference || t1->tag == FunPointer);
            t2_ptr = t2 && (t2->tag == Reference || t2->tag == FunPointer);
            if (t1_ptr && !t2_ptr)
                return_type = t1;
            else if (t2_ptr && !t1_ptr)
                return_type = t2;
            break;
        case And:
            t_expr(x->binOp.e1, NULL); p("&"); t_expr(x->binOp.e2, NULL);
            break;
        case BoolAnd:
            t_expr(x->binOp.e1, NULL); p("&&"); t_expr(x->binOp.e2, NULL);
            break;
        case Or:
            t_expr(x->binOp.e1, NULL); p("|"); t_expr(x->binOp.e2, NULL);
            break;
        case BoolOr:
            t_expr(x->binOp.e1, NULL); p("||"); t_expr(x->binOp.e2, NULL);
            break;
        case Xor:
            t_expr(x->binOp.e1, NULL); p("^"); t_expr(x->binOp.e2, NULL);
            break;
        case LeftShift:
            t_expr(x->binOp.e1, NULL); p("<<"); t_expr(x->binOp.e2, NULL);
            break;
        case RightShift:
            t_expr(x->binOp.e1, NULL); p(">>"); t_expr(x->binOp.e2, NULL);
            break;
        case Less:
            t_expr(x->binOp.e1, NULL); p("<"); t_expr(x->binOp.e2, NULL);
            break;
        case More:
            t_expr(x->binOp.e1, NULL); p(">"); t_expr(x->binOp.e2, NULL);
            break;
        case Equal: {
            bool saved_dr = dry_run;
            dry_run = true;
            struct Type *lhs_type = t_expr(x->binOp.e1, NULL);
            dry_run = saved_dr;

            saved_dr = dry_run;
            dry_run = true;
            struct Type *rhs_type = t_expr(x->binOp.e2, NULL);
            dry_run = saved_dr;

            if (lhs_type != NULL && rhs_type == NULL) {
                t_expr(x->binOp.e1, lhs_type); p("=="); t_expr(x->binOp.e2, lhs_type);
            } else if (lhs_type == NULL && rhs_type != NULL) {
                t_expr(x->binOp.e1, rhs_type); p("=="); t_expr(x->binOp.e2, rhs_type);
            } else {
                t_expr(x->binOp.e1, lhs_type); p("=="); t_expr(x->binOp.e2, rhs_type);
            }
            
            break;
        }
        case MoreEqual:
            t_expr(x->binOp.e1, NULL); p(">="); t_expr(x->binOp.e2, NULL);
            break;
        case LessEqual:
            t_expr(x->binOp.e1, NULL); p("<="); t_expr(x->binOp.e2, NULL);
            break;
        case NotEqual:
            t_expr(x->binOp.e1, NULL); p("!="); t_expr(x->binOp.e2, NULL);
            break;
        case Assign:
            bool saved_dr = dry_run;
            dry_run = true;
            struct Type *lhs_type = t_expr(x->binOp.e1, NULL);
            dry_run = saved_dr;

            bool is_void = lhs_type && (lhs_type->tag == Void || (lhs_type->tag == Qualifier && lhs_type->qualifier.t->tag == Void));
            // Assigning to void vars is a no-op.
            if (!is_void) {
                t_expr(x->binOp.e1, lhs_type);
                p("=");
            }
            return_type = t_expr(x->binOp.e2, lhs_type);
            break;
        case AssignAdd:
            t_expr(x->binOp.e1, NULL);
            p("+=");
            return_type = t_expr(x->binOp.e2, NULL);
            break;
        case Sequence:
            t_expr(x->binOp.e1, NULL);
            p(",");
            return_type = t_expr(x->binOp.e2, expected_type);
            break;
        case Index:
            t = t_expr(x->binOp.e1, NULL);
            DISCARD_QUALIFIERS(t);
            if (t && t->tag == Array) {
                return_type = t->array.t;
            } else if (t && t->tag == Reference) {
                return_type = t->reference;
            }
            p("[");
                t_expr(x->binOp.e2, NULL);
            p("]");
            break;
        }
        p(")");
        break;
    case FunctionCall:
        t = t_expr(x->function_call.callee, DUP((struct Type) { .tag = FunPointer, .fun_pointer = { .return_type = expected_type, .param_list = NULL }}));
        DISCARD_QUALIFIERS(t);
        if (t && t->tag == FunPointer) {
            return_type = t->fun_pointer.return_type;
        }

        struct ArgumentExpressionList *curr = x->function_call.args;
        if (curr == NULL) {
            p("()");
            break;
        }

        p("(");

        REWIND_LIST(curr);

        unsigned i = 0;
        while (curr != NULL) {
            // Infer type at position of call based on the function's type parameter list
            if (t && t->tag == FunPointer) {
                t_expr(curr->expr, infer_type_funcall(t, i));
            } else {
                t_expr(curr->expr, NULL);
            }

            if (curr->next != NULL)
                p(",");
            curr = curr->next;

            i += 1;
        }

        p(")");

        break;
    case String:
        p("%s", x->string);
        break;
    case Identifier:
        if (strcmp(x->identifier, "__recurse") == 0 && current_funname != NULL) {
            p("%s", current_funname);
        } else {
            p("%s", x->identifier);
        }
        // Don't bother with calculating the return type for prec anon stuff, they are not in the symbol table.
        if (strcmp(x->identifier, "_prec_anon") != 0) {
            return_type = fetch_symbol_type(sym_table, x->identifier);
        }
        break;
    case Float:
        p("%lf", x->fp_num);
        break;
    case Int:
        p("%llu", (long long int)x->int_num);
        break;
    case UInt:
        p("%lluU", (long long unsigned)x->uint_num);
        break;
    case Ternary:
        t_expr(x->ternary.cond, NULL);
        p("?");
        t_expr(x->ternary.if_true, expected_type);
        p(":");
        t_expr(x->ternary.if_false, expected_type);
        break;
    case Cast:
        if (dry_run)
            t_str_type(x->cast.type, NULL, false); // just for the side effects

        p("(");
        p("("); p("%s", t_str_type(x->cast.type, NULL, false)); p(")");
        t_expr(x->cast.e, NULL);
        p(")");
        return_type = x->cast.type;
        break;
    case CompoundLiteral:
        p("(");

        p("(");
        if (x->compound_literal.is_static
            && x->compound_literal.init
            && x->compound_literal.init->tag == Data)
                p("static ");

        if (x->compound_literal.type == NULL && !dry_run) {
                if (expected_type == NULL) {
                    fprintf(stderr, "%s:%d:%d: Compiler error: Failed to infer compound literal type\n",
                            FILENAME_GRACEFUL, x->source_line, 1);
                    exit(1);
                }

                if (dry_run)
                    t_str_type(expected_type, NULL, false); // just for the side effects

                p("%s", t_str_type(expected_type, NULL, false));
        } else {
            if (dry_run)
                t_str_type(x->compound_literal.type, NULL, false); // just for the side effects

            p("%s", t_str_type(x->compound_literal.type, NULL, false));
        }
        p(")");

        t_initializer(x->compound_literal.init, (x->compound_literal.type == NULL) ? expected_type : x->compound_literal.type, x->compound_literal.named_parameters);

        p(")");

        return_type = x->compound_literal.type;
        break;
    case StructAccess:
    case StructDeref: {
        // Complete constdata detection using the type table.
        // dry run makes sure that nothing will actually be printed
        // TODO: this is a hack, the proper way is to pass dry run along the whole t_expr call tree
        // and not as a global variable, but it'll do for all cases of the programmer being non-evil for now
        bool saved_dr = dry_run;
        dry_run = true;
        t = t_expr(x->struct_access_deref.e, NULL);
        DISCARD_QUALIFIERS(t);

        bool is_pointer = false;

        if (x->tag == StructDeref) {
            is_pointer = true;

            if (t && t->tag == Reference)
                t = t->reference;
            DISCARD_QUALIFIERS(t);
        } else {
            if (t && t->tag == Reference) {
                t = t->reference;
                is_pointer = true;
            } else {
                is_pointer = false;
            }
            DISCARD_QUALIFIERS(t);
        }

        if (t && t->tag == TUnion) {
            if (strncmp(x->struct_access_deref.member, "_prec_privileged_", strlen("_prec_privileged_")) == 0) {
                x->struct_access_deref.member += strlen("_prec_privileged_");
            } else {
                if (strcmp(x->struct_access_deref.member, "tag") != 0) {
                    fprintf(stderr, "%s:%d:%d: Compiler error: Request for member '%s' on tagged union is illegal. Switch on 'tag', and use the 'case extract([member], [from_var], [to_var]):' construct to get the inner data\n",
                            FILENAME_GRACEFUL, x->source_line, 1, x->struct_access_deref.member);
                    exit(1);
                }
            }
        }

        // if false, we need to perform a real run later
        bool is_constdata_access = false;
        bool constdata_inlined = false;
        struct Expr *constdata_inlined_value = NULL;

        char *type_name = NULL;
        if (t && (t->tag == Struct || t->tag == TUnion || t->tag == Union || t->tag == Enum)) {
            type_name = t->user_defined_type.tag_name;
        } else if (t && t->tag == CType) {
            asprintf(&type_name, "__prec_external_type_%s", t->user_defined_type.tag_name);            
        } else if (t && t->tag == Tuple) {
            type_name = type_id(t);
        }

        if (type_name != NULL) {
            TypeTablePtr entry = fetch_type(type_table, type_name);
            if (entry != NULL) {
                struct DeclarationList *decls = entry->constdata;

                if (decls != NULL)
                    REWIND_LIST(decls);
                while (!is_constdata_access && decls != NULL) {
                    struct VarList *vars = decls->decl->vars;

                    REWIND_LIST(vars);
                    while (!is_constdata_access && vars != NULL) {
                        if (strcmp(vars->decl->name, x->struct_access_deref.member) == 0) {
                            is_constdata_access = true;

                            struct Type *inline_type = decls->decl->type;
                            DISCARD_QUALIFIERS(inline_type);
                            if (inline_when_possible &&
                                (   inline_type->tag == FunPointer
                                 || inline_type->tag == Reference
                                 || isBaseType(inline_type->tag))) {
                                if (vars->decl->val == NULL) {
                                    constdata_inlined = true;
                                    constdata_inlined_value =
                                        NEW_CAST(
                                            NEW_INT(0, x->source_line),
                                            inline_type,
                                            x->source_line
                                        );
                                        return_type = inline_type;
                                } else if (vars->decl->val->tag == Expr) {
                                    constdata_inlined = true;
                                    constdata_inlined_value =
                                        NEW_CAST(
                                            vars->decl->val->expr,
                                            inline_type,
                                            x->source_line
                                        );
                                        return_type = inline_type;
                                } else if (vars->decl->val->tag == Code) {
                                    constdata_inlined = true;
                                    constdata_inlined_value =
                                        NEW_REFERENCE(
                                            NEW_IDENTIFIER(
                                                vars->decl->val->code_backchannel,
                                                x->source_line
                                            ),
                                            x->source_line
                                        );
                                        return_type = inline_type;
                                } else {
                                    // fprintf(stderr, "Debug %c %s\n", vars->decl->val->tag, vars->decl->val->code_backchannel);
                                    // exit(1);
                                }

                            }
                            dry_run = saved_dr;
                        }
                        vars = vars->next;
                    }
                    decls = decls->next;
                }
            }
        }
        dry_run = saved_dr;

        if (is_constdata_access && constdata_inlined) {
            p("(");
            t_expr(constdata_inlined_value, return_type);
            p(")");
        } else if (is_constdata_access && !constdata_inlined) {
            p("_prec_internal_constdata_struct_%s_%s",
                type_name, x->struct_access_deref.member);
            if (type_name != NULL) {
                // complete type inference (pass down the type of the access as return_type)
                // using the type table too

                TypeTablePtr entry = fetch_type(type_table, type_name);

                if (entry != NULL) {
                    struct DeclarationList *decls = entry->constdata;

                    bool found_var = false;

                    if (decls != NULL) {
                        REWIND_LIST(decls);
                        while (!found_var && decls != NULL) {
                            struct Type *type = decls->decl->type;
                            struct VarList *vars = decls->decl->vars;

                            assert(vars != NULL);
                            REWIND_LIST(vars);
                            while (!found_var && vars != NULL) {
                                // fprintf(stderr, "checking %s", vars->decl->name);
                                if (vars->decl->name != NULL && strcmp(vars->decl->name, x->struct_access_deref.member) == 0) {
                                    found_var = true;
                                    // fprintf(stderr, " match %s", t_str_type(type, NULL, false));
                                    return_type = type;
                                }
                                // fprintf(stderr, "\n");

                                vars = vars->next;
                            }
                            decls = decls->next;
                        }
                        // fprintf(stderr, "\n");
                    }
                }
            }
        } else {
            t = t_expr(x->struct_access_deref.e, NULL);

            if (is_pointer && !is_constdata_access) {
                p("->");
            } else {
                p(".");
            }

            if (type_name != NULL) {
                // complete type inference (pass down the type of the access as return_type)
                // using the type table too

                TypeTablePtr entry = fetch_type(type_table, type_name);

                if (entry != NULL) {
                    struct DeclarationList *decls = NULL;
                    if (entry)
                        decls = entry->regulardata;

                    bool found_var = false;

                    if (decls != NULL) {
                        REWIND_LIST(decls);
                        while (!found_var && decls != NULL) {
                            struct Type *type = decls->decl->type;
                            struct VarList *vars = decls->decl->vars;

                            assert(vars != NULL);
                            REWIND_LIST(vars);
                            while (!found_var && vars != NULL) {
                                // fprintf(stderr, "checking %s", vars->decl->name);
                                if (vars->decl->name != NULL && strcmp(vars->decl->name, x->struct_access_deref.member) == 0) {
                                    found_var = true;
                                    // fprintf(stderr, " match %s", t_str_type(type, NULL, false));
                                    return_type = type;
                                }
                                // fprintf(stderr, "\n");

                                vars = vars->next;
                            }
                            decls = decls->next;
                        }
                        // fprintf(stderr, "\n");
                    }
                }
            }

            p("%s", x->struct_access_deref.member);
        }
        break;
    }
    case StructDerefMethod:
    case StructMethod: {
        bool saved_dr = dry_run;
        dry_run = true;
        t = t_expr(x->struct_access_deref.e, NULL);

        struct Type *original_type = t;

        struct Type *original_type_unqualified = t;
        DISCARD_QUALIFIERS(original_type_unqualified);

        DISCARD_QUALIFIERS(t);

        bool is_pointer = false;

        if (x->tag == StructDerefMethod) {
            is_pointer = true;
            
            if (t && t->tag == Reference)
                t = t->reference;
            DISCARD_QUALIFIERS(t);
        } else {
            if (t && t->tag == Reference) {
                t = t->reference;
                is_pointer = true;
            } else {
                is_pointer = false;
            }
            DISCARD_QUALIFIERS(t);
        }


        // if false, we need to perform a real run later
        bool is_constdata_access = false;

        char *type_name = NULL;
        if (t && (t->tag == Struct || t->tag == TUnion || t->tag == Union || t->tag == Enum)) {
            type_name = t->user_defined_type.tag_name;
        } else if (t && t->tag == CType) {
            asprintf(&type_name, "__prec_external_type_%s", t->user_defined_type.tag_name);            
        } else if (t && t->tag == Tuple) {
            type_name = type_id(t);
        }

        struct Type *fun_type = NULL;
        
        if (type_name != NULL) {
            TypeTablePtr entry = fetch_type(type_table, type_name);
            if (entry != NULL) {
                struct DeclarationList *decls = entry->constdata;
                if (decls != NULL)
                    REWIND_LIST(decls);
                while (!is_constdata_access && decls != NULL) {
                    struct VarList *vars = decls->decl->vars;
                    REWIND_LIST(vars);

                    struct Type *decl_type = decls->decl->type;
                    DISCARD_QUALIFIERS(decl_type);

                    while (!is_constdata_access && vars != NULL) {
                        if (strcmp(vars->decl->name, x->struct_access_deref.member) == 0) {
                            is_constdata_access = true;
                            dry_run = saved_dr;
                            p("_prec_internal_constdata_struct_%s_%s",
                                type_name, x->struct_access_deref.member);
                            if (decl_type->tag == FunPointer) {
                                fun_type = decls->decl->type;
                                return_type = decls->decl->type->fun_pointer.return_type;
                            }
                        }
                        vars = vars->next;
                    }
                    decls = decls->next;
                }
            }
        }

        dry_run = saved_dr;
        if (!is_constdata_access) {
            t = t_expr(x->struct_access_deref.e, NULL);

            if (is_pointer) {
                p("->");
            } else {
                p(".");
            }

            if (type_name != NULL) {
                // complete type inference (pass down the type of the access as return_type)
                // using the type table too

                TypeTablePtr entry = fetch_type(type_table, type_name);
                struct DeclarationList *decls = NULL;
                if (entry)
                    decls = entry->regulardata;

                bool found_var = false;

                if (decls != NULL) {
                    REWIND_LIST(decls);
                    while (!found_var && decls != NULL) {
                        struct Type *type = decls->decl->type;
                        struct VarList *vars = decls->decl->vars;

                        assert(vars != NULL);
                        REWIND_LIST(vars);
                        while (!found_var && vars != NULL) {
                            if (vars->decl->name != NULL && strcmp(vars->decl->name, x->struct_access_deref.member) == 0) {
                                found_var = true;
                                return_type = type;
                            }

                            vars = vars->next;
                        }
                        decls = decls->next;
                    }
                }
            }

            p("%s", x->struct_access_deref.member);
        }

        static unsigned exponential_method_evaluation = 0;

        struct ArgumentExpressionList *curr = x->struct_access_deref.method_args;
        p("(");
        struct Expr *e = x->struct_access_deref.e;
        if (!is_pointer) {
            if (e->tag != Identifier) {
                if (exponential_method_evaluation >= 2) {
                    fprintf(stderr, "%s:%d:%d: Compiler error: Fatal: Please don't call so many methods on rvalues (non-variables) at once. Use intermediate variables.\n",
                            FILENAME_GRACEFUL, e->source_line, 1);
                    exit(1);
                }
                
                if (!is_constdata_access && !dry_run) {
                    fprintf(stderr, "%s:%d:%d: Compiler warning: CAREFUL! (level %d) The message receiver will be evaluated twice. Use an intermediate variable to avoid.\n",
                            FILENAME_GRACEFUL, e->source_line, 1, exponential_method_evaluation);
                    exponential_method_evaluation += 1;
                }
                if (original_type != NULL) {
                    // Wrapper struct to be able to take reference to an rvalue
                    p("&(struct { %s; }){", t_str_type(original_type, "x", false ));
                    t_expr(e, original_type);
                    p("}.x");
                } else {
                    p("&(");
                    t_expr(e, original_type);
                    p(")");
                }
            } else {
                p("&(");
                t_expr(e, original_type);
                p(")");
            }
        } else {
            if (e->tag != Identifier) {
                if (exponential_method_evaluation >= 2) {
                    fprintf(stderr, "%s:%d:%d: Compiler error: Fatal: Please don't call so many methods on rvalues (non-variables) at once. Use intermediate variables.\n",
                            FILENAME_GRACEFUL, e->source_line, 1);
                    exit(1);
                }
                if (!is_constdata_access && !(original_type_unqualified != NULL && original_type_unqualified->tag != Reference) && !dry_run) {
                    fprintf(stderr, "%s:%d:%d: Compiler warning: CAREFUL! (level %d) The message receiver will be evaluated twice. Use an intermediate variable to avoid.\n",
                            FILENAME_GRACEFUL, e->source_line, 1, exponential_method_evaluation);
                    exponential_method_evaluation += 1;
                }
            }
            t_expr(e, original_type);
        }
        if (!dry_run && exponential_method_evaluation > 0) {
            exponential_method_evaluation -= 1;
        }

        if (curr != NULL) {
            p(",");

            REWIND_LIST(curr);

            unsigned i = 0;
            while (curr != NULL) {
                // Infer type at position of call based on the function's type parameter list
                if (fun_type && fun_type->tag == FunPointer) {
                    t_expr(curr->expr, infer_type_funcall(fun_type, i + 1));
                } else {
                    t_expr(curr->expr, NULL);
                }

                if (curr->next != NULL)
                    p(",");
                curr = curr->next;

                i += 1;
            }

        }
        p(")");
        break;
        }
    }

    return return_type;
}
#undef t_expr
#define t_expr(_x, _t, ...) t_expr(_x, _t, __VA_ALT__(false, __VA_ARGS__))

bool is_const_expr(struct Expr *x) {
    if (x == NULL)
        return false;

    switch (x->tag) {
    case SizeofType:
        return true;
    case CountofType:
        return true;
    case Unary:
        return is_const_expr(x->unOp.e);
    case Binary:
        return is_const_expr(x->binOp.e1) && is_const_expr(x->binOp.e2);
    case FunctionCall:
        return false;
    case String:
        return false;
    case Identifier:
        return false;
        break;
    case Float:
        return true;
    case Int:
        return true;
    case UInt:
        return true;
    case Ternary:
        return is_const_expr(x->ternary.cond)
            && is_const_expr(x->ternary.if_true)
            && is_const_expr(x->ternary.if_false);
    case Cast:
        return is_const_expr(x->cast.e);
    case CompoundLiteral:
        return false;
    case StructAccess:
        return false;
    case StructDeref:
        return false;
    case StructMethod:
        return false;
    case StructDerefMethod:
        return false;
    default:
        assert(!"Default in is_const_expr reached when it should not happen");
        return false;
    }
}

bool is_const_sized_type(struct Type *x) {
    if (x == NULL)
        assert(!"NULL argument to is_const_sized_type");

    switch (x->tag) {
    case Self:
        return is_const_sized_type(enclosing_constdata_type);
    case VarType:
        return is_const_sized_type(enclosing_var_type);
    case Qualifier:
        return is_const_sized_type(x->qualifier.t);
    case Array:
        if (x->array.size == NULL) {
            return true;
        } else {
            return is_const_sized_type(x->array.t)
                && is_const_expr(x->array.size->expr);
        }
    case Reference:
    case FunPointer:
        return true;
    // Base types
    case CType:
    case f64:
    case f32:
    case u64:
    case i64:
    case u32:
    case i32:
    case u16:
    case i16:
    case u8:
    case i8:
    case uptr:
    case iptr:
    case Void:
    case Bool:
    case Struct:
    case TUnion:
    case Union:
    case Tuple:
    case Enum:
    case TypeofExpr:
        return true;
    case TypeofType:
        return is_const_sized_type(x->typeof_type);
    default:
        assert(!"Default in is_const_sized_type reached when it should not happen");
        return false;
    }
}

bool var_in_list(char *name, struct DeclarationList *data) {
    if (data == NULL)
        return false;

    REWIND_LIST(data);
    while (data != NULL) {
        struct VarList *vars_node = data->decl->vars;
        REWIND_LIST(vars_node);
        if (vars_node == NULL) {
            data = data->next;
            continue;
        }

        while (vars_node != NULL) {
            if (strcmp(name, vars_node->decl->name) == 0) {
                return true;
            }
            vars_node = vars_node->next;
        }

        data = data->next;
    }
    return false;
}

void dispatch_constdata(char *type_name, struct DeclarationList *data, bool new_type, bool top_level) {
    // Create a _prec_internal_constdata_struct_ ## structname _ ## fieldname
    //    const global variable declaration
    //    for each field,
    //    that contains the constdata field, then
    //    set it to be initialized to the proper data.
    // Add the helper annotations for function-valued literals.

    if (dry_run)
        return;

    assert(data != NULL);
    TypeTablePtr entry = fetch_type(type_table, type_name);

    if (entry == NULL) {
        // Dispatch a no-regulardata entry if it doesn't exist.
        // We are presumed to be defining constdata for a C foreign sturct and such.
        // Though I guess it can also be used for defining empty structs that ONLY have constdata :3 
        push_type(type_table, type_name,
                    NULL, NULL,
                    top_level, global_scope_level);
        entry = fetch_type(type_table, type_name);

        // fprintf(stderr, "%s:%d:%d: Compiler error: Attempted to add constdata to nonexistant type %s... what?\n",
        //         FILENAME_GRACEFUL, data->source_line, 1, type_name);
        // exit(1);
    }

    struct DeclarationList *append_to_list = NULL;

    append_to_list = entry->constdata;
    if (append_to_list != NULL)
        FORWARD_LIST(append_to_list);

    REWIND_LIST(data);

    /*If it's a ``local constdata'' block, only create the variables locally*/
    if (data->starts_local_block)
        top_level = false;

    /*If it's a locally-defined struct type, we can not append to its constdata globally*/
    if (entry->top_level == false) {
        top_level = false;
    }

    while (data != NULL) {
        //struct Type *constdata_curr_decl_type = data->decl->type;
        struct VarList *vars_node = data->decl->vars;

        if (vars_node == NULL) {
            data = data->next;
            continue;
        }

        REWIND_LIST(vars_node);
        while (vars_node != NULL) {
            char *name = vars_node->decl->name;

            // The "__impl__" variable isn't actually translated, it's only used for its constdata-definition side effects
            bool is_impl = strcmp(name, "__impl__") == 0;

            if (!is_impl && var_in_list(name, entry->constdata)) {
                // Do not append a variable it is already present

                // If it is declared as 'unique', then error out.
                if (data->unique) {
                    fprintf(stderr, "%s:%d:%d: Compiler error: Attempted to add unique constdata variable %s to type %s but it already existed.\n",
                            FILENAME_GRACEFUL, data->source_line, 1, name, type_name);
                    exit(1);
                }
                vars_node = vars_node->next;
                continue;
            } else if (!is_impl) {
                // Append it
                struct DeclarationList *to_be_appended =
                    DUP((struct DeclarationList) {
                        .decl = DUP((struct Declaration) {
                            .class = None,
                            .type = data->decl->type,
                            DUP((struct VarList){ .source_line = vars_node->source_line,
                                .decl= DUP((struct VarDecl) {
                                                .name = vars_node->decl->name,
                                                .val = vars_node->decl->val,
                                                .source_line = data->source_line
                                            })
                            }),
                        }),
                        .prev = append_to_list, .next = NULL,
                        .source_line = vars_node->source_line,
                        .scope_level = top_level ? 0 : global_scope_level
                    });
                if (append_to_list == NULL) {
                    append_to_list = to_be_appended;
                    entry->constdata = to_be_appended;
                } else {
                    append_to_list->next = to_be_appended;
                    append_to_list = append_to_list->next;
                }
            } else { // is_impl == true
                // The "__impl__" variable isn't actually translated, it's only used for its constdata-definition side effects
                t_str_type(data->decl->type, name, false);
                vars_node = vars_node->next;
                continue;
            }


            // build the top-level declaration
            struct Declaration *constdata_field_decl =
                DUP((struct Declaration){
                    .class = Static,
                    .type = data->decl->type,
                    .source_line = data->source_line
                });
            DISCARD_QUALIFIERS(constdata_field_decl->type);

            char *full_name;
            // add one var
            asprintf(&full_name, "_prec_internal_constdata_struct_%s_%s",
                type_name, vars_node->decl->name);
            constdata_field_decl->vars = DUP((struct VarList){
                .decl = DUP((struct VarDecl) {
                    .name = full_name,
                    .val = vars_node->decl->val,
                    .source_line = data->source_line
                }),
                .prev = NULL,
                .next = NULL,
                .source_line = data->source_line
            });

            if (top_level && new_type) {
                // to translate code like this,
                // the code must be able to access the type we're
                // defining in the first place,
                // because otherwise the ergonomics make no sense.
                // so we defer its translation to AFTER the current type translation
                SAVE_BUFFER();
                struct BufferList *tmp = buffer_list;

                FORWARD_LIST(buffer_list);
                buffer_list->next = create_buffer();
                current_buffer = buffer_list->next;

                t_declaration(constdata_field_decl, false /*freeform*/, true /*top_level*/, true /*comes_from_constdata*/);

                RESTORE_BUFFER();
                buffer_list = tmp;
            } else if (top_level && !new_type) {
                // to translate code like this,
                // the initializers must be able to access
                // the new constdata added to an existing type,
                // because otherwise the ergonomics make no sense.
                // so we make its translation happen BEFORE the type translation
                SAVE_BUFFER();
                struct BufferList *tmp = buffer_list;

                buffer_list = create_buffer();
                buffer_list->next = tmp;
                current_buffer = buffer_list;

                t_declaration(constdata_field_decl, false /*freeform*/, true /*top_level*/, true /*comes_from_constdata*/);

                RESTORE_BUFFER();
            } else {
                t_declaration(constdata_field_decl, false /*freeform*/, false /*top_level*/, true /*comes_from_constdata*/);
            }


            vars_node = vars_node->next;
        }
        data = data->next;
    }
}

struct Type *getTypeFromTypeDefinition(struct TypeDefinition *tdef) {
    switch (tdef->tag) {
    case NewStruct:
        return DUP_T(Type, Struct, .user_defined_type.tag_name = tdef->struct_or_union_def.name, .source_line = tdef->source_line);
    case NewUnion:
        return DUP_T(Type, Union, .user_defined_type.tag_name = tdef->struct_or_union_def.name, .source_line = tdef->source_line);
    case NewTUnion:
        return DUP_T(Type, TUnion, .user_defined_type.tag_name = tdef->struct_or_union_def.name, .source_line = tdef->source_line);
    case NewEnum:
        return DUP_T(Type, Enum, .user_defined_type.tag_name = tdef->enum_def.name, .source_line = tdef->source_line);
    default:
        assert(!"Unknown type definition type");
        return NULL;
    }
}

void t_typedefinition(struct TypeDefinition *tdef, bool top_level) {
    set_src(tdef->source_line);

    char *tunion_tags = NULL;

    struct Type *saved_enclosing_constdata_type = enclosing_constdata_type;
    struct Type *base_type = getTypeFromTypeDefinition(tdef);
    if (base_type) {
        enclosing_constdata_type = base_type;
    }

    switch(tdef->tag) {
    case NewStruct:
    case NewTUnion:
    case NewUnion:
        if (tdef->tag == NewStruct) {
            p("struct %s ", tdef->struct_or_union_def.name);
        } else if (tdef->tag == NewTUnion) {
            p("struct %s { ", tdef->struct_or_union_def.name);
            global_indent_level += 1;
            NEWLINE();
            set_src(tdef->source_line);
            tabs();

            p("union PreCTUnion_%s ", tdef->struct_or_union_def.name);
        } else if (tdef->tag == NewUnion) {
            p("union %s ", tdef->struct_or_union_def.name);
        }

        /*TRANSLATE STRUCT/UNION BLOCK*/
        if (tdef->struct_or_union_def.declarations != NULL) {
            p("{");
            NEWLINE();
            global_indent_level += 1;

            /*Structs and unions can be forward declared:*/

            struct DeclarationList *node = tdef->struct_or_union_def.declarations;
            REWIND_LIST(node);
            while (node != NULL) {
                if (node->decl == NULL) {
                    node = node->next;
                    continue;
                }

                struct VarList *var_node = node->decl->vars;
                REWIND_LIST(var_node);
                while (var_node != NULL) {
                    if (strcmp(var_node->decl->name, "__impl__") == 0) {
                        // The "__impl__" variable isn't actually translated, it's only used for its constdata-definition side effects
                        t_str_type(node->decl->type, var_node->decl->name, false);
                        var_node = var_node->next;
                        continue;
                    }

                    set_src(var_node->source_line);

                    // Struct/union members are always implicitly mut.
                    // This is because the behaviour of const members in C structs is crazy:
                    //    local variables with a type that contains a struct that has ANY const member
                    //    can NEVER be reassigned easily.
                    // So, we just don't allow this behaviour.
                    QUALIFY(node->decl->type, Mut, node->decl->type->source_line);
                    tabs();
                    p("%s", t_str_type(node->decl->type, var_node->decl->name, false));
                    p(";");
                    NEWLINE();

                    if (tunion_tags == NULL) {
                        asprintf(&tunion_tags, "%s_%s", tdef->struct_or_union_def.name, var_node->decl->name);
                    } else {
                        asprintf(&tunion_tags, "%s, %s_%s", tunion_tags, tdef->struct_or_union_def.name, var_node->decl->name);
                    }

                    var_node = var_node->next;
                }


                node = node->next;
            }
            set_src(tdef->source_line);

            global_indent_level -= 1;

            set_src(tdef->source_line);
            tabs();
            p("}");

            if (tdef->tag == NewTUnion) {
                p(" union_data;");
                global_indent_level -= 1;
                NEWLINE();

                set_src(tdef->source_line);
                p("enum PreCTUnion_Tags_%s { %s } tag;", tdef->struct_or_union_def.name, tunion_tags);
                NEWLINE();

                set_src(tdef->source_line);
                tabs();
                p("};");
                set_src(tdef->source_line);
            }
        }
        break;
    case NewEnum:
        p("enum %s ", tdef->enum_def.name);

        /*TRANSLATE ENUM BLOCK*/
        if (tdef->enum_def.values != NULL) {
            p("{");
            NEWLINE()
            global_indent_level += 1;

            struct EnumeratorList *node = tdef->enum_def.values;
            REWIND_LIST(node);
            while (node != NULL) {
                set_src(node->val->source_line);
                tabs();
                p("%s", node->val->name);
                if (node->val->val != NULL) {
                    p("=");
                    t_expr(node->val->val->expr, NULL, true /*inline_when_possible*/);
                }
                if (node->next != NULL)
                    p(",");
                node = node->next;

                NEWLINE();
            }

            global_indent_level -= 1;

            set_src(tdef->source_line);
            tabs();
            p("}");
        }

        set_src(tdef->source_line);

        break;
    }

    set_src(tdef->source_line);

    if (tdef->tag != NewTUnion) {
        p(";");
    }


    if (tdef->tag == NewStruct || tdef->tag == NewTUnion || tdef->tag == NewUnion) {
        struct DeclarationList *node_regulardata = tdef->struct_or_union_def.declarations;
        struct DeclarationList *node_constdata = tdef->struct_or_union_def.const_data;

        if (tdef->struct_or_union_def.name && node_regulardata) {
            // TODO:
            //  If the entry already exists and has null regulardata, we are definitely trying to
            // obscure an external struct type defined in C with constdata defined in PreC.
            // Perhaps error out?
            // TypeTablePtr entry = fetch_type(type_table, type_name);

            push_type(type_table, tdef->struct_or_union_def.name,
                        node_regulardata, NULL,
                        top_level, global_scope_level);

            if (node_constdata != NULL) {
                set_src(node_constdata->source_line);
                dispatch_constdata(tdef->struct_or_union_def.name, node_constdata, true /*new_type*/, top_level);
            }
        }
    } else if (tdef->tag == NewEnum) {
        struct DeclarationList *node_constdata = tdef->enum_def.const_data;

        if (tdef->enum_def.name) {
            // TypeTablePtr entry = fetch_type(type_table, type_name);

            push_type(type_table, tdef->enum_def.name,
                        NULL, NULL,
                        top_level, global_scope_level);

            if (node_constdata != NULL) {
                set_src(node_constdata->source_line);
                dispatch_constdata(tdef->enum_def.name, node_constdata, true /*new_type*/, top_level);
            }
        }
    }

    enclosing_constdata_type = saved_enclosing_constdata_type;
}

/*freeform: no newlines and no indents*/
void t_declaration(struct Declaration *decl, bool freeform, bool top_level, bool comes_from_constdata) {
    set_src(decl->source_line);

    char *storage_class;
    switch (decl->class) {
    case None:
        storage_class = "";
        break;
    case Static:
        storage_class = "static ";
        break;
    case Extern:
        storage_class = "extern ";
        break;
    }

    assert(decl->vars != NULL);


    struct VarList *node = decl->vars;
    REWIND_LIST(node);

    struct Type *saved_enclosing_var_type = enclosing_var_type;
    struct Type *base_type = getBaseType(decl->type);
    if (base_type && base_type->tag == Self) {
        *base_type = *enclosing_constdata_type;
    } else if (base_type && base_type->tag == VarType) {
        *base_type = *enclosing_var_type;
    } else if (base_type) {
        enclosing_var_type = base_type;
    }

    while (node != NULL) {
        if (strcmp(node->decl->name, "__impl__") == 0) {
            // The "__impl__" variable isn't actually translated, it's only used for its constdata-definition side effects
            t_str_type(decl->type, node->decl->name, false);
            node = node->next;
            continue;
        }


        if (!freeform) {
            tabs();
        }
        set_src(node->decl->source_line);

        bool is_void = decl->type->tag == Void || (decl->type->tag == Qualifier && decl->type->qualifier.t->tag == Void);
        bool is_fun_pointer = decl->type->tag == FunPointer;

        if (node->decl->val != NULL) {
            if (top_level && is_fun_pointer && node->decl->val->tag == Code) {
                // top level functions with no qualifiers and a function initializer
                // get implicitly converted to declarations/definitions
                push_symbol(sym_table, node->decl->name, decl->type, top_level, global_scope_level);

                char *saved_funname = current_funname;
                struct Type *saved_funtype = current_funtype;

                current_funname = node->decl->name;
                current_funtype = decl->type;
                node->decl->val->code_backchannel = node->decl->name;

                if (node->decl->val->is_inline) {
                    p("inline ");
                    if (comes_from_constdata && decl->class == Static) {
                        // TODO:
                        // We do this because in a constdata field, it makes significantly more sense for a function to be 'inline'
                        // than for it to be 'static inline', since 'inline' will not compile unless it is actually inlined.
                        // On the other hand this prevents inline constdata methods from being dynamically dispatched altogether.
                        // The 'clean' solution to this is probably to allow some way to emit the method as 'static inline',
                        // however storage classes aren't allowed in constdata field declarations.
                        // However, PreC already limits the ways that you can use inline to encourage only using it when you actually
                        // need inlining and not as a hint. Which is to say, it might be fine to keep as is.
                        
                        storage_class = "";
                    }
                }

                bool contains_loop = false;
                if (node->decl->val->code != NULL) {
                    contains_loop = statement_contains_loop(WRAP_BLOCK(node->decl->val->code, node->decl->val->source_line));
                }

                if (contains_loop) {
                    struct TypeParamList *params = decl->type->fun_pointer.param_list;
                    REWIND_LIST(params);
                    while (params != NULL) {
                        if (params->param != NULL) {
                            /*This is a bit hard to explain, but in order to perform tail recursion,
                             we force the parameters to be mutable. The programmer is expected to know
                             (as explained in the language docs) that top-level constness or arguments
                             disappears as soon as the 'loop' construct appears anywhere in a function*/

                             /*As per the C standard, we are okay to do this because qualifiers
                             do not affect the compatibility of function pointer signatures.*/
                            QUALIFY(params->param->type, Mut, params->param->type->source_line);
                        }
                        params = params->next;
                    }
                }

                p("%s%s", storage_class, t_str_type(decl->type, node->decl->name, true /*dereference_function_pointer*/));

                set_src(node->decl->val->source_line);

                if (contains_loop) {
                    p("{ _prec_function_start:");
                }
                t_block(node->decl->val->code, decl->type->fun_pointer.param_list);
                if (contains_loop) {
                    set_src(node->decl->val->code->source_line);
                    p("}");
                }

                current_funname = saved_funname;
                current_funtype = saved_funtype;
            } else {
                push_symbol(sym_table, node->decl->name, decl->type, top_level, global_scope_level);

                if (is_void) {
                    /*In the case of a void variable, only register the symbol and translate the initializer, not the variable itself*/;
                } else {
                    p("%s%s", storage_class, t_str_type(decl->type, node->decl->name, false));
                    p(" = ");
                }
                set_src(node->decl->val->source_line);
                t_initializer(node->decl->val, decl->type, NULL);

                if (freeform) { p("; "); }
                else          { p(";"); NEWLINE(); }
            }
        } else {
            if (top_level && is_fun_pointer) {
                // top level functions with no qualifiers and a function initializer
                // get implicitly converted to declarations/definitions
                push_symbol(sym_table, node->decl->name, decl->type, top_level, global_scope_level);

                p("%s%s", storage_class, t_str_type(decl->type, node->decl->name, true /*dereference_function_pointer*/));

                if (freeform) { p("; "); }
                else          { p(";"); NEWLINE(); }
            } else {
                push_symbol(sym_table, node->decl->name, decl->type, top_level, global_scope_level);

                if (is_void) {
                    /*In the case of a void variable with no initializer, only register the symbol*/;
                } else {
                    p("%s%s", storage_class, t_str_type(decl->type, node->decl->name, false));

                    // in preC, all non-extern variables are zero-initialized by default if no initializer is specified
                    // Check if it's a VLA (if any of the array types contained within are not 100% constant expressions). If it's the case, do not print the initializer
                    // as it's illegal C99 to initialize a VLA
                    if (decl->class != Extern && is_const_sized_type(decl->type))
                        p(" = {0}");

                    if (freeform) { p("; "); }
                    else          { p(";"); NEWLINE(); }
                }
            }
        }
        node = node->next;
    }

    enclosing_var_type = saved_enclosing_var_type;
}

char *concat(const char *x, const char *y) {
    char *result = malloc(strlen(x) + strlen(y) + 1);
    strcpy(result, x);
    strcat(result, y);
    return result;
}

void t_statement(struct Statement *stat) {
    set_src(stat->source_line);
    switch (stat->tag) {
    case CInclude:
        NEWLINE();
        set_src(stat->source_line);
        p("#include %s", stat->c_include);
        NEWLINE();
        break;
    case CDefine:
        NEWLINE();
        bool saved_freeform = freeform;
        freeform = true;

        p("#define %s", stat->d->macro_name);
        if (stat->d->parameters) {
            p("(")
            struct ArgumentExpressionList *curr = stat->d->parameters;
            REWIND_LIST(curr);
            while (curr != NULL) {
                if (curr->expr == NULL)
                    p("...")
                else if (curr->expr->tag == Identifier)
                    p("%s", curr->expr->identifier);

                if (curr->next != NULL)
                    p(",");
                curr = curr->next;
            }

            p(")");
        }

        p(" ");

        if (stat->d->macro_value) {
            if (stat->d->macro_value->tag == CompoundLiteral) {
                if (stat->d->macro_value->compound_literal.type == NULL
                    && stat->d->macro_value->compound_literal.named_parameters == NULL
                    && !stat->d->macro_value->compound_literal.is_static)
                {
                    if (stat->d->macro_value->compound_literal.init->tag == Code) {
                        t_block(stat->d->macro_value->compound_literal.init->code, NULL);
                    } else if (stat->d->macro_value->compound_literal.init->tag == Data){
                        t_initializer(stat->d->macro_value->compound_literal.init, NULL, NULL);
                    }
                }
            } else {
                t_expr(stat->d->macro_value, NULL, true /*inline_when_possible*/);
            }
        }

        freeform = saved_freeform;
        set_src(stat->source_line);
        NEWLINE();
        break;
    case Block:
        t_block(stat->b, NULL);
        break;
    case Expr:
        tabs();
        if (stat->e != NULL)
            t_expr(stat->e, NULL);
        p(";"); NEWLINE();
        break;
    case Selection:
        switch (stat->s->tag) {
        case If:
            ENTER_SCOPE(stat->source_line);
            if (stat->s->simple_if.decl != NULL) {
                tabs();
                p("{");
                NEWLINE();
                global_indent_level += 1;
                t_declaration(stat->s->simple_if.decl, false, false, false);
            }

            tabs();
            p("if (")
            if (stat->s->simple_if.clause != NULL) {
                t_expr(stat->s->simple_if.clause, NULL);
            } else if (stat->s->simple_if.decl != NULL) {
                // If there's several variables in the declaration, this will always take the last
                // as the clause
                p("%s", stat->s->simple_if.decl->vars->decl->name);
            }
            p(")");
            NEWLINE();


            if (stat->s->simple_if.action->tag == Block) {
                t_statement(stat->s->simple_if.action);
            } else {
                global_indent_level += 1;
                t_statement(stat->s->simple_if.action);
                global_indent_level -= 1;
            }


            if (stat->s->simple_if.decl != NULL) {
                global_indent_level -= 1;
                NEWLINE();
                set_src(stat->s->source_line);

                tabs();
                p("}");
                NEWLINE();
            }

            EXIT_SCOPE(stat->source_line);
            break;
        case IfExtract: {
            bool saved_dr = dry_run;
            dry_run = true;
            struct Type *type_to_extract = t_expr(stat->s->simple_if_extract.from, NULL);
            dry_run = saved_dr;

            DISCARD_QUALIFIERS(type_to_extract);


            bool is_pointer = false;
            bool is_mutable_pointer = false;
            if (type_to_extract != NULL && type_to_extract->tag == Reference) {
                is_pointer = true;
                type_to_extract = type_to_extract->reference;
                if (type_to_extract->tag == Qualifier && (type_to_extract->qualifier.qualifiers & Mut)) {
                    is_mutable_pointer = true;
                }
                DISCARD_QUALIFIERS(type_to_extract);
            }

            if (type_to_extract == NULL || type_to_extract->tag != TUnion) {
                fprintf(stderr, "%s:%d:%d: Compiler error: Type of extract source couldn't"
                                " be determined to be tagged union\n",
                        FILENAME_GRACEFUL, stat->s->simple_if_extract.from->source_line, 1);
                exit(1);
            }

            saved_dr = dry_run;
            dry_run = true;
            struct Expr *e = NEW_ACCESS(stat->s->simple_if_extract.from,
                                       /*we need this prefix because normal user code
                                       can NOT access tagged union fields other than 'tag' directly*/
                                       concat("_prec_privileged_", stat->s->simple_if_extract.tag),
                                       stat->s->simple_if_extract.action->source_line);
            struct Type *type_of_extraction = t_expr(e, NULL);
            dry_run = saved_dr;

            // The difference in typing is simply down to convenience
            if (is_pointer) {
                /*Const pointer to mutable data IF the pointer is mutable, else const pointer to const data.*/
                if (is_mutable_pointer) {
                    QUALIFY(type_of_extraction, Mut, stat->s->simple_if_extract.action->source_line);
                } else {
                    DISCARD_QUALIFIERS(type_of_extraction);
                }
                type_of_extraction = DUP_T(Type, Reference, .reference = type_of_extraction,
                                                            .source_line = stat->s->simple_if_extract.action->source_line);
            } else {
                /*Mutable data*/
                QUALIFY(type_of_extraction, Mut, stat->s->simple_if_extract.action->source_line);
            }


            ENTER_SCOPE(stat->s->simple_if_extract.action->source_line);

            set_src(stat->s->simple_if_extract.action->source_line);
            tabs();
            if (is_pointer) {
                p("if (");
                    t_expr(stat->s->simple_if_extract.from, NULL);
                p("->tag == %s_%s) {",
                    type_to_extract->user_defined_type.tag_name,
                    stat->s->simple_if_extract.tag);
            } else {
                p("if ((");
                    t_expr(stat->s->simple_if_extract.from, NULL);
                p(").tag == %s_%s) {",
                    type_to_extract->user_defined_type.tag_name,
                    stat->s->simple_if_extract.tag);
            }

            push_symbol(sym_table, stat->s->simple_if_extract.to,
                        type_of_extraction,
                        false /*top_level*/,
                        global_scope_level);

            set_src(stat->s->simple_if_extract.action->source_line);
            tabs();
            if (is_pointer) {
                p("%s = &(", t_str_type(type_of_extraction, stat->s->simple_if_extract.to, false));
                    t_expr(stat->s->simple_if_extract.from, NULL);
                p(")->union_data.%s;", stat->s->simple_if_extract.tag);
            } else {
                p("%s = &(", t_str_type(type_of_extraction, stat->s->simple_if_extract.to, false));
                    t_expr(stat->s->simple_if_extract.from, NULL);
                p(").union_data.%s;", stat->s->simple_if_extract.tag);
            }
            NEWLINE();

            if (stat->s->simple_if_extract.action->tag == Block) {
                t_statement(stat->s->simple_if_extract.action);
            } else {
                global_indent_level += 1;
                t_statement(stat->s->simple_if_extract.action);
                global_indent_level -= 1;
            }

            set_src(stat->s->simple_if_extract.action->source_line);
            tabs();
            p("}");
            NEWLINE();
            EXIT_SCOPE(stat->s->simple_if_extract.action_true->source_line);

            break;
        }
        case IfElse:
            if (stat->s->if_else.decl != NULL) {
                tabs();
                p("{");
                NEWLINE();
                ENTER_SCOPE(stat->s->if_else.decl->source_line);
                set_src(stat->s->source_line);

                global_indent_level += 1;
                t_declaration(stat->s->if_else.decl, false, false, false);
            }

            tabs();
            p("if (")
            if (stat->s->if_else.clause != NULL) {
                t_expr(stat->s->if_else.clause, NULL);
            } else if (stat->s->if_else.decl != NULL) {
                // If there's several variables in the declaration, this will always take the last
                // as the clause
                p("%s", stat->s->if_else.decl->vars->decl->name);
            }
            p(")");
            NEWLINE();

            ENTER_SCOPE(stat->s->if_else.action_true->source_line);
            if (stat->s->if_else.action_true->tag == Block) {
                t_statement(stat->s->if_else.action_true);
            } else {
                global_indent_level += 1;
                t_statement(stat->s->if_else.action_true);
                global_indent_level -= 1;
            }
            EXIT_SCOPE(stat->s->if_else.action_true->source_line);

            set_src(stat->s->if_else.action_false->source_line);
            tabs();
            p("else");
            NEWLINE();

            ENTER_SCOPE(stat->s->if_else.action_false->source_line);
            if (stat->s->if_else.action_false->tag == Block ||
                (stat->s->if_else.action_false->tag == Selection &&
                    (stat->s->if_else.action_false->s->tag == If
                    || stat->s->if_else.action_false->s->tag == IfElse))) {
                t_statement(stat->s->if_else.action_false);
            } else {
                global_indent_level += 1;
                t_statement(stat->s->if_else.action_false);
                global_indent_level -= 1;
            }
            EXIT_SCOPE(stat->s->if_else.action_false->source_line);


            if (stat->s->if_else.decl != NULL) {
                global_indent_level -= 1;
                NEWLINE();
                set_src(stat->s->source_line);

                tabs();
                p("}");
                NEWLINE();

                EXIT_SCOPE(stat->s->if_else.decl->source_line);
            }
            break;
        case IfElseExtract:
            bool saved_dr = dry_run;
            dry_run = true;
            struct Type *type_to_extract = t_expr(stat->s->if_else_extract.from, NULL);
            dry_run = saved_dr;

            DISCARD_QUALIFIERS(type_to_extract);


            bool is_pointer = false;
            bool is_mutable_pointer = false;
            if (type_to_extract != NULL && type_to_extract->tag == Reference) {
                is_pointer = true;
                type_to_extract = type_to_extract->reference;
                if (type_to_extract->tag == Qualifier && (type_to_extract->qualifier.qualifiers & Mut)) {
                    is_mutable_pointer = true;
                }
                DISCARD_QUALIFIERS(type_to_extract);
            }

            if (type_to_extract == NULL || type_to_extract->tag != TUnion) {
                fprintf(stderr, "%s:%d:%d: Compiler error: Type of extract source couldn't"
                                " be determined to be tagged union\n",
                        FILENAME_GRACEFUL, stat->s->if_else_extract.from->source_line, 1);
                exit(1);
            }

            saved_dr = dry_run;
            dry_run = true;
            struct Expr *e = NEW_ACCESS(stat->s->if_else_extract.from,
                                       /*we need this prefix because normal user code
                                       can NOT access tagged union fields other than 'tag' directly*/
                                       concat("_prec_privileged_", stat->s->if_else_extract.tag),
                                       stat->s->if_else_extract.action_true->source_line);
            struct Type *type_of_extraction = t_expr(e, NULL);
            dry_run = saved_dr;

            // The difference in typing is simply down to convenience
            if (is_pointer) {
                /*Const pointer to mutable data IF the pointer is mutable, else const pointer to const data.*/
                if (is_mutable_pointer) {
                    QUALIFY(type_of_extraction, Mut, stat->s->if_else_extract.action_true->source_line);
                } else {
                    DISCARD_QUALIFIERS(type_of_extraction);
                }
                type_of_extraction = DUP_T(Type, Reference, .reference = type_of_extraction,
                                                            .source_line = stat->s->if_else_extract.action_true->source_line);
            } else {
                /*Mutable data*/
                QUALIFY(type_of_extraction, Mut, stat->s->if_else_extract.action_true->source_line);
            }


            ENTER_SCOPE(stat->s->if_else_extract.action_true->source_line);

            set_src(stat->s->if_else_extract.action_true->source_line);
            tabs();

            if (is_pointer) {
                p("if (");
                    t_expr(stat->s->if_else_extract.from, NULL);
                p("->tag == %s_%s) {",
                    type_to_extract->user_defined_type.tag_name,
                    stat->s->if_else_extract.tag);
            } else {
                p("if ((");
                    t_expr(stat->s->if_else_extract.from, NULL);
                p(").tag == %s_%s) {",
                    type_to_extract->user_defined_type.tag_name,
                    stat->s->if_else_extract.tag);
            }

            push_symbol(sym_table, stat->s->if_else_extract.to,
                        type_of_extraction,
                        false /*top_level*/,
                        global_scope_level);

            set_src(stat->s->if_else_extract.action_true->source_line);
            tabs();
            if (is_pointer) {
                p("%s = &(", t_str_type(type_of_extraction, stat->s->if_else_extract.to, false));
                    t_expr(stat->s->if_else_extract.from, NULL);
                p(")->union_data.%s;", stat->s->if_else_extract.tag);
            } else {
                p("%s = &(", t_str_type(type_of_extraction, stat->s->if_else_extract.to, false));
                    t_expr(stat->s->if_else_extract.from, NULL);
                p(").union_data.%s;", stat->s->if_else_extract.tag);
            }
            NEWLINE();

            if (stat->s->if_else_extract.action_true->tag == Block) {
                t_statement(stat->s->if_else_extract.action_true);
            } else {
                global_indent_level += 1;
                t_statement(stat->s->if_else_extract.action_true);
                global_indent_level -= 1;
            }

            set_src(stat->s->if_else_extract.action_true->source_line);
            tabs();
            p("}");
            NEWLINE();
            EXIT_SCOPE(stat->s->if_else_extract.action_true->source_line);

            set_src(stat->s->if_else_extract.action_false->source_line);
            tabs();
            p("else");
            NEWLINE();

            ENTER_SCOPE(stat->s->if_else_extract.action_false->source_line);
            if (stat->s->if_else_extract.action_false->tag == Block ||
                (stat->s->if_else_extract.action_false->tag == Selection &&
                    (stat->s->if_else_extract.action_false->s->tag == If
                    || stat->s->if_else_extract.action_false->s->tag == IfElse))) {
                t_statement(stat->s->if_else_extract.action_false);
            } else {
                global_indent_level += 1;
                t_statement(stat->s->if_else_extract.action_false);
                global_indent_level -= 1;
            }
            EXIT_SCOPE(stat->s->if_else.action_false->source_line);
            break;
        case Switch:
            ENTER_SCOPE(stat->source_line);
            if (stat->s->switch_stat.decl != NULL) {
                tabs();
                p("{");
                NEWLINE();
                global_indent_level += 1;
                t_declaration(stat->s->switch_stat.decl, false, false, false);
            }

            tabs();
            p("switch (")
            if (stat->s->switch_stat.clause != NULL) {
                t_expr(stat->s->switch_stat.clause, NULL);
            } else if (stat->s->switch_stat.decl != NULL) {
                // If there's several variables in the declaration, this will always take the last
                // as the clause
                p("%s", stat->s->switch_stat.decl->vars->decl->name);
            }
            p(")");
            NEWLINE();
            if (stat->s->switch_stat.block->tag == Block) {
                t_statement(stat->s->switch_stat.block);
            } else {
                global_indent_level += 1;
                t_statement(stat->s->switch_stat.block);
                global_indent_level -= 1;
            }

            if (stat->s->switch_stat.decl != NULL) {
                global_indent_level -= 1;
                NEWLINE();
                set_src(stat->s->source_line);

                tabs();
                p("}");
                NEWLINE();
            }

            EXIT_SCOPE(stat->source_line);
            break;
        }
        break;
    case Jump:
        switch (stat->j->tag) {
        case Loop:

            struct TypeParamList *signature_params = current_funtype->fun_pointer.param_list;
            struct ArgumentExpressionList *loop_params = stat->j->loop_args;
            REWIND_LIST(signature_params);
            REWIND_LIST(loop_params);
            unsigned i = 0;


            // First assign each argument to a temporary variable, then assign each temporary variable back to the parameter
            // If we didn't do this, this code currently is equivalent to if the loop clause was loop(a*b, a*b)
            // It's the classic problem of: a=b; b=a 
            /*
            i32 (&)(i32 a, i32 b) {
                if (a >= b)
                    return a+b;
                else
                    loop(a*b, a);
            }
            */
            tabs();
            p("{");
            global_indent_level += 1;
            NEWLINE();
            set_src(stat->source_line);

            while (signature_params != NULL && loop_params != NULL) {
                set_src(stat->source_line);
                if (loop_params->expr != NULL && signature_params->param != NULL) {
                    if (signature_params->param->name != NULL) {

                    char *temp_name = NULL;
                    asprintf(&temp_name, "_prec_temporary_%s", signature_params->param->name);
                    
                    struct DeclarationList *decl =
                        DUP((struct DeclarationList) {
                            .decl = DUP((struct Declaration) {
                                .class = None,
                                .type = signature_params->param->type,
                                DUP((struct VarList){ .source_line = stat->source_line,
                                    .decl= DUP((struct VarDecl) {
                                                    .name = temp_name,
                                                    .val = NULL,
                                                    .source_line = stat->source_line
                                                })
                                }),
                            }),
                            .prev = NULL, .next = NULL,
                            .source_line = stat->source_line,
                            .scope_level = 0
                        });

                        t_declaration(decl->decl, false, false /*top_level*/, false /*comes_from_constdata*/); // bobi
                        set_src(stat->source_line);


                        tabs();

                        p("%s = ", temp_name);
                        // Infer type at position of call based on the function's type parameter list
                        if (current_funtype && current_funtype->tag == FunPointer) {
                            t_expr(loop_params->expr, infer_type_funcall(current_funtype, i));
                        } else {
                            t_expr(loop_params->expr, NULL);
                        }

                        p(";");
                        NEWLINE();
                    }
                }

                loop_params = loop_params->next;
                signature_params = signature_params->next;

                i += 1;
            }


            signature_params = current_funtype->fun_pointer.param_list;
            loop_params = stat->j->loop_args;
            REWIND_LIST(signature_params);
            REWIND_LIST(loop_params);
            while (signature_params != NULL && loop_params != NULL) {
                set_src(stat->source_line);
                if (loop_params->expr != NULL && signature_params->param != NULL) {
                    if (signature_params->param->name != NULL) {
                        char *temp_name = NULL;
                        asprintf(&temp_name, "_prec_temporary_%s", signature_params->param->name);

                        tabs();
                        p("%s = %s;", signature_params->param->name, temp_name);
                        NEWLINE();
                    }
                }

                loop_params = loop_params->next;
                signature_params = signature_params->next;
            }
            global_indent_level -= 1;
            set_src(stat->source_line);
            p("}")
            NEWLINE();

            set_src(stat->source_line);
            tabs();
            p("goto _prec_function_start;");
            NEWLINE();
            break;
        case Return:
            bool saved_dr = dry_run;
            struct Type *t = NULL;

            if (stat->j->return_stat.expr != NULL) {
                dry_run = true;
                t = t_expr(stat->j->return_stat.expr, current_funtype->fun_pointer.return_type);
                DISCARD_QUALIFIERS(t);
                dry_run = saved_dr;
            }

            bool is_identifier = stat->j->return_stat.expr != NULL && stat->j->return_stat.expr->tag == Identifier;
            bool is_identifier_reference = stat->j->return_stat.expr != NULL
                                            && stat->j->return_stat.expr->tag == Unary
                                            && stat->j->return_stat.expr->unOp.tag == Ref
                                            && stat->j->return_stat.expr->unOp.e->tag == Identifier;

            if (is_identifier && t && t->tag == Void) {
                // Ignore return of void variable
                tabs();
                p("return;");
                NEWLINE();
            } else if (is_identifier_reference && t && t->tag == Reference
                        && ((t->reference->tag == Qualifier && t->reference->qualifier.t->tag == Void)
                            || (t->reference->tag == Void))
                      )
            {
                // Practical decision: addess of void variable is NULL.
                tabs();
                p("return (void *)0;");
                NEWLINE();
            } else if (t != NULL && t->tag == Void) {
                tabs();
                t_expr(stat->j->return_stat.expr, NULL);
                p(";");

                p("return;");

                NEWLINE();
            } else {
                tabs();
                p("return");

                if (stat->j->return_stat.expr != NULL) {
                    p(" ");
                    t_expr(stat->j->return_stat.expr, current_funtype->fun_pointer.return_type);
                }
                p(";");
                NEWLINE();
            }
            break;
        case Goto:
            tabs();
            p("goto %s;", stat->j->goto_stat.label_name);
            NEWLINE();
            break;
        case Break:
            tabs();
            p("break;")
            NEWLINE();
            break;
        case Continue:
            tabs();
            p("continue;")
            NEWLINE();
            break;
        }
        break;
    case Labeled:
        switch (stat->l->tag) {
        case CaseExtract:
            global_indent_level -= 1;

            struct Type *type_to_extract = fetch_symbol_type(sym_table, stat->l->case_extract.from);
            DISCARD_QUALIFIERS(type_to_extract);


            bool is_pointer = false;
            bool is_mutable_pointer = false;
            if (type_to_extract != NULL && type_to_extract->tag == Reference) {
                is_pointer = true;
                type_to_extract = type_to_extract->reference;
                if (type_to_extract->tag == Qualifier && (type_to_extract->qualifier.qualifiers & Mut)) {
                    is_mutable_pointer = true;
                }
                DISCARD_QUALIFIERS(type_to_extract);
            }

            if (type_to_extract == NULL || type_to_extract->tag != TUnion) {
                fprintf(stderr, "%s:%d:%d: Compiler error: Type of extract source '%s'"
                                "couldn't be determined to be tagged union\n",
                        FILENAME_GRACEFUL, stat->source_line, 1, stat->l->case_extract.from);
                exit(1);
            }

            set_src(stat->source_line);
            tabs();
            p("case %s_%s: {", type_to_extract->user_defined_type.tag_name, stat->l->case_extract.tag);
            NEWLINE();
            global_indent_level += 1;

            ENTER_SCOPE(stat->source_line);


            bool saved_dr = dry_run;
            dry_run = true;
            struct Expr *e = NEW_ACCESS(NEW_IDENTIFIER(stat->l->case_extract.from, stat->source_line),
                                       /*we need this prefix because normal user code can NOT
                                        access tagged union fields other than 'tag' directly*/
                                       concat("_prec_privileged_", stat->l->case_extract.tag),
                                       stat->source_line);
            struct Type *type_of_extraction = t_expr(e, NULL);
            dry_run = saved_dr;

            // The difference in typing is simply down to convenience
            if (is_pointer) {
                /*Const pointer to mutable data IF the pointer is mutable, else const pointer to const data.*/
                if (is_mutable_pointer) {
                    QUALIFY(type_of_extraction, Mut, stat->source_line);
                } else {
                    DISCARD_QUALIFIERS(type_of_extraction);
                }
                type_of_extraction = DUP_T(Type, Reference, .reference = type_of_extraction,
                                                            .source_line = stat->source_line);
            } else {
                /*Mutable data*/
                QUALIFY(type_of_extraction, Mut, stat->source_line);
            }


            push_symbol(sym_table, stat->l->case_extract.to,
                        type_of_extraction,
                        false /*top_level*/,
                        global_scope_level);

            set_src(stat->source_line);
            tabs();
            if (is_pointer) {
                p("%s = &(%s)->union_data.%s;",
                        t_str_type(type_of_extraction, stat->l->case_extract.to, false),
                        stat->l->case_extract.from,
                        stat->l->case_extract.tag);
            } else {
                p("%s = (%s).union_data.%s;",
                        t_str_type(type_of_extraction, stat->l->case_extract.to, false),
                        stat->l->case_extract.from,
                        stat->l->case_extract.tag);
            }

            set_src(stat->source_line);
            NEWLINE();
            set_src(stat->source_line);
            t_statement(stat->l->stat);
            set_src(stat->source_line);
            NEWLINE();

            set_src(stat->source_line);
            tabs();
            p("break;")
            NEWLINE();

            global_indent_level -= 1;

            set_src(stat->source_line);
            tabs();
            p("}");
            NEWLINE();

            global_indent_level += 1;

            set_src(stat->source_line);

            EXIT_SCOPE(stat->source_line);
            break;
        case Case:
            global_indent_level -= 1;

            tabs();
            p("case ");
            t_expr(stat->l->case_expr->expr, NULL, true /*inline_when_possible*/);
            p(":");
            NEWLINE();

            global_indent_level += 1;

            t_statement(stat->l->stat);

            set_src(stat->source_line);
            tabs();
            p("break;")
            NEWLINE();
            break;
        case CaseFall:
            global_indent_level -= 1;

            tabs();
            p("case ");
            t_expr(stat->l->case_expr->expr, NULL, true /*inline_when_possible*/);
            p(":");
            NEWLINE();

            global_indent_level += 1;

            t_statement(stat->l->stat);
            break;
        case Default_Label:
            global_indent_level -= 1;
            tabs();
            p("default:");
            NEWLINE();
            global_indent_level += 1;

            t_statement(stat->l->stat);
            break;
        case Label:
            tabs();
            p("%s:", stat->l->label_name);
            NEWLINE();
            t_statement(stat->l->stat);
            break;
        }
        break;
    case Iteration:
        switch (stat->i->tag) {
        case While:
            ENTER_SCOPE(stat->source_line);
            tabs();
            p("while (");
            t_expr(stat->i->while_dowhile_stat.expr, NULL);
            p(")");
            NEWLINE();
            if (stat->i->while_dowhile_stat.stat->tag == Block) {
                t_statement(stat->i->while_dowhile_stat.stat);
            } else {
                global_indent_level += 1;
                t_statement(stat->i->while_dowhile_stat.stat);
                global_indent_level -= 1;
            }

            EXIT_SCOPE(stat->source_line);
            break;
        case DoWhile:
            ENTER_SCOPE(stat->source_line);
            tabs();
            p("do");
            NEWLINE();
            if (stat->i->while_dowhile_stat.stat->tag == Block) {
                t_statement(stat->i->while_dowhile_stat.stat);
            } else {
                global_indent_level += 1;
                t_statement(stat->i->while_dowhile_stat.stat);
                global_indent_level -= 1;
            }
            tabs();
            p("while (");
            t_expr(stat->i->while_dowhile_stat.expr, NULL);
            p(");");
            NEWLINE();

            EXIT_SCOPE(stat->source_line);
            break;
        case For_Decl:
            ENTER_SCOPE(stat->source_line);
            tabs();
            p("for (");

            struct VarList *vars = stat->i->for_stat_decl.init->vars;
            if (vars != NULL && vars->prev != NULL) {
                fprintf(stderr, "%s:%d:%d: Compiler error: Initializer of for loop can only have one variable.\n"
                                "                If you must have several loop variables, "
                                "please declare them in the outer scope.\n",
                        FILENAME_GRACEFUL, vars->source_line, 1);
                exit(1);
            }

            t_declaration(stat->i->for_stat_decl.init, true /*freeform: no newlines and no indents*/, false /*top_level*/, false /*comes_from_constdata*/);

            if (stat->i->for_stat_decl.clause != NULL)
                t_expr(stat->i->for_stat_decl.clause, NULL);
            p("; ");

            if (stat->i->for_stat_decl.update != NULL)
                t_expr(stat->i->for_stat_decl.update, NULL);

            p(")");

            if (stat->i->for_stat_decl.stat->tag == Block) {
                t_statement(stat->i->for_stat_decl.stat);
            } else {
                global_indent_level += 1;
                t_statement(stat->i->for_stat_decl.stat);
                global_indent_level -= 1;
            }

            EXIT_SCOPE(stat->source_line);
            break;
        case For_Expr:
            ENTER_SCOPE(stat->source_line);
            tabs();
            p("for (");
            t_expr(stat->i->for_stat_expr.init, NULL);
            p("; ");
            t_expr(stat->i->for_stat_expr.clause, NULL);
            p("; ");
            if (stat->i->for_stat_expr.update != NULL)
                t_expr(stat->i->for_stat_expr.update, NULL);

            p(")");

            if (stat->i->for_stat_expr.stat->tag == Block) {
                t_statement(stat->i->for_stat_expr.stat);
            } else {
                global_indent_level += 1;
                t_statement(stat->i->for_stat_expr.stat);
                global_indent_level -= 1;
            }

            EXIT_SCOPE(stat->source_line);
            break;
        }
    }
}

#define RESET_TRANSLATION_DATA()\
    buffer_list = NULL; \
    current_buffer = NULL; \
    global_indent_level = 0; \
    buffer_list = create_buffer(); \
    current_buffer = buffer_list;

#define CLEAR_TRANSLATION_DATA()\
    buffer_list = NULL; \
    current_buffer = NULL; \
    global_indent_level = 0;



void transpile(struct TopLevel *top) {
    printf("#include \"stdint.h\"\n");
    // BIND macro: do not use if you do not have a compiler that supports statement expressions!
    printf("#define LET(_name, _expr, ...) ({ typeof(_expr) _name = _expr; __VA_ARGS__; })\n");
    printf("#define TAG_WRAP(_typename, _fieldname, _value) { .tag = _typename ## _ ##_fieldname, .union_data._fieldname = _value }\n");
    if (pretty_filename != NULL  && disable_linetranslation == false)
        printf("#line 1 \"%s\"\n", pretty_filename);

    sym_table = new_symbol_table();
    type_table = new_type_table();
    struct TopLevel *top_level_list = top;
    REWIND_LIST(top_level_list);
    while (top_level_list != NULL) {
        switch (top_level_list->tag) {
        case Stat:
            RESET_TRANSLATION_DATA();

            set_src(top_level_list->stat->source_line);
            t_statement(top_level_list->stat);
            print_buffer_list(buffer_list);
            destroy_buffer_list(buffer_list);

            CLEAR_TRANSLATION_DATA();
            break;
        case TDef:
            RESET_TRANSLATION_DATA();

            set_src(top_level_list->tdef->source_line);
            
            t_typedefinition(top_level_list->tdef, true /*top_level*/);
            print_buffer_list(buffer_list);
            destroy_buffer_list(buffer_list);

            CLEAR_TRANSLATION_DATA();
            break;
        case Decl:
            RESET_TRANSLATION_DATA();

            set_src(top_level_list->decl->source_line);
            t_declaration(top_level_list->decl, false, true /*top_level*/, false /*comes_from_constdata*/);
            print_buffer_list(buffer_list);
            destroy_buffer_list(buffer_list);

            CLEAR_TRANSLATION_DATA();
            break;
        }
        top_level_list = top_level_list->next;
    }

    check_empty_tables();
}
