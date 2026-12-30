/* Groups of node kinds, for the total switches of the checker: a switch that
 * classifies a node has no default, so a kind added to NODES fails the build
 * (-Wswitch) until each such switch, or one of these groups, says what it is.
 * A kind joins a group only if the group's sentence is true of it: every
 * switch naming the group then treats it as it treats the others.
 *
 * The arm for the kinds a classifier knows nothing of breaks, and the answer
 * follows the switch: no unreachable code (tcc would want it returned from,
 * coverage would count it). */
#ifndef KINDS_H
#define KINDS_H

/* declarations and written types: never code in a function body (and
 * N__COUNT, which no node is) */
#define NK_DECL                                                                                                   \
	N_ROOT: case N_IMPORT: case N_INCLUDE: case N_LINK: case N_SETTING: case N_CBLOCK: case N_FN: case N_CFN:  \
	case N_CCONST: case N_CTYPE: case N_CONST: case N_PARAM: case N_STRUCT: case N_ENUM: case N_FINIT:        \
	case N_IFACE: case N_TNAME: case N_TCNAME: case N_TPTR: case N_TSLICE: case N_TMAP: case N_TCHAN:         \
	case N_TOPT: case N_TRES: case N_TFN: case N__COUNT

/* statements: they have no value (RETURN, BREAK and CONTINUE also end an arm
 * of an if or match expression, which then gives none; MATCH, which is also
 * an expression, is not here) */
#define NK_STMT                                                                                                   \
	N_BLOCK: case N_LET: case N_ASSIGN: case N_INCDEC: case N_IF: case N_FOR: case N_RETURN: case N_BREAK:     \
	case N_CONTINUE: case N_DEFER: case N_POOL: case N_GROUP: case N_SPAWN: case N_ARM: case N_SELECT

/* a number, char or bool literal: no reference to anything */
#define NK_SCALAR N_INT: case N_FLOAT: case N_CHAR: case N_BOOL

/* text made by interpolation, and its format parts: new, refers to nothing */
#define NK_TEXT N_INTERP: case N_FMT

/* Type kinds, for the classifiers of what a value of a type holds. */

/* a number, bool, decimal or id (or nothing): refers to no memory */
#define TK_PLAIN TY_VOID: case TY_BOOL: case TY_INT: case TY_FLOAT: case TY_DEC: case TY_ID

/* never the type of a stored value: error(...) and none, valid only in return;
 * and a type parameter, in a generic's body (checked, never emitted: each
 * instance is checked with its own types) */
#define TK_ABSTRACT TY_ERROR: case TY_NONE: case TY_PARAM

#endif
