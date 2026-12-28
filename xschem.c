/*----------------------------------------------------------------------*/
/* xschem.c --- Read and write schematics and symbols for xschem	*/
/*									*/
/* An xschem symbol becomes an object in the user library.  Its "format" */
/* attribute, which is the pattern for the SPICE netlist, becomes a	*/
/* "spice:" info label, and the attributes in its "template" become the	*/
/* parameters of the object.  A schematic becomes a page.  Symbols that	*/
/* have a schematic of their own are linked to another page.		*/
/*									*/
/* Finding files and evaluating Tcl attributes is done by the procedures */
/* in the file "xschem.tcl".						*/
/*									*/
/* SPDX-License-Identifier: Apache-2.0					*/
/*----------------------------------------------------------------------*/

#if defined(TCL_WRAPPER) && !defined(HAVE_PYTHON)

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <math.h>

#include <tk.h>

#ifndef _MSC_VER
#include <X11/Intrinsic.h>
#include <X11/StringDefs.h>
#include <unistd.h>
#endif

#ifndef TCL_SIZE_MAX
typedef int Tcl_Size;
#endif

#include "xcircuit.h"
#include "colordefs.h"
#include "prototypes.h"

extern Tcl_Interp *xcinterp;
extern XCWindowData *areawin;
extern Globaldata xobjs;
extern fontinfo *fonts;
extern short fontcount;
extern colorindex *colorlist;
extern Display *dpy;
extern int number_colors;

/* The grid of 10 units in xschem becomes 16 units in xcircuit.  Text	*/
/* is scaled to be about the same width.				*/

#define XS_SCALE 1.6
#define XS_TEXT 1.75
#define XS_LIMIT 30000		/* Largest coordinate to use on a page */

#define PIN_LAYER 5		/* Boxes on this layer are pins */

/*----------------------------------------------------------------------*/
/* Contents of a file							*/
/*----------------------------------------------------------------------*/

/* Attributes, given as "name=value" */

typedef struct _attrib {
    char *key;
    char *value;
    struct _attrib *next;
} attrib;

/* One line, box, wire, symbol instance, etc. */

typedef struct {
    char type;			/* Letter at the start of the record	*/
    int layer;
    int number;			/* Number of values in "v"		*/
    double *v;			/* Coordinates				*/
    int rot, flip;
    char *text;			/* Text, or the name of a symbol	*/
    attrib *attr;
    struct _xsfile *embedded;	/* Symbol that is defined in place	*/
} record;

typedef struct _xsfile {
    record *rec;
    int number;
    char *global;		/* Attributes of a symbol		*/
    char *spice;		/* Text to add to a SPICE netlist	*/
    Boolean has_version;
} xsfile;

/* A pin of a symbol */

typedef struct {
    char *name;
    double x, y;
    int order;
    Boolean ignore;
    char dir;			/* 'i', 'o', or 'b' (both)		*/
} sympin;

/* A symbol, as used in one or more schematics */

enum symclass {SYM_DEVICE, SYM_LABEL, SYM_PORT, SYM_NOCONN, SYM_COMMANDS,
	SYM_TAP, SYM_IGNORE, SYM_MISSING};

typedef struct _xssymbol {
    char *key;			/* File name and alternate schematic	*/
    char *ref;			/* Name that a schematic uses for it	*/
    char *filename;		/* Or NULL if it is embedded		*/
    int class;
    char name[80];		/* Name of the subcircuit		*/
    objectptr obj;		/* Or NULL if there is nothing to draw	*/
    attrib *global;
    attrib *templ;
    char *format;
    char *schematic;		/* File name, or NULL			*/
    char *definition;		/* Text defining the subcircuit		*/
    sympin *pin;
    int npins;
    char prefix;		/* First letter of the device name	*/
    char dir;			/* Direction of a port, as for a pin	*/
    Boolean probe;		/* Only shows simulation results	*/
    Boolean netlisted;
    Boolean loaded;		/* Its schematic has been read		*/
    Boolean separate;		/* Its schematic is not a subcircuit	*/
    char **globalnet;		/* Names of the global nets in it	*/
    int nglobals;
    struct _xssymbol **uses;	/* Subcircuits in its schematic		*/
    int nuses;
    Boolean visited;
    struct _xssymbol *next;
} xssymbol;

/* Symbols already read are kept, so that schematics which are read one	*/
/* after another share the same symbols.				*/

static xssymbol *symbols = NULL;

/* When writing a file, symbols are read only to compare them with the	*/
/* ones in the drawing, so they don't go into a library.		*/

static Boolean comparing = FALSE;

/* Things that were left out, for a summary at the end */

static int num_graphs, num_images, num_missing, num_shorted, num_pages;

/* Forward declaration */

static xssymbol *get_symbol(char *, char *, attrib *, xsfile *);

/* There is no Tcl version of calloc() to go with Tcl's free() */

static void *xs_calloc(int number, int size)
{
    void *new = (void *)malloc(number * size);

    memset(new, 0, number * size);
    return new;
}

/*----------------------------------------------------------------------*/
/* Attributes								*/
/*----------------------------------------------------------------------*/

static char *get_attrib(attrib *list, char *key)
{
    for (; list != NULL; list = list->next)
	if (!strcmp(list->key, key)) return list->value;
    return NULL;
}

static Boolean attrib_is(attrib *list, char *key, char *value)
{
    char *found = get_attrib(list, key);

    return (found != NULL && !strcmp(found, value)) ? TRUE : FALSE;
}

static void free_attribs(attrib *list)
{
    attrib *next;

    for (; list != NULL; list = next) {
	next = list->next;
	free(list->key);
	free(list->value);
	free(list);
    }
}

static Boolean is_space(char c)
{
    return (isspace(c) || c == ';') ? TRUE : FALSE;
}

/* Separate a string into attributes.  Values containing spaces are in	*/
/* quotes.  A backslash makes the next character part of the value.	*/

static attrib *parse_attribs(char *text)
{
    attrib *list = NULL, **last = &list, *new;
    char *key, *value, *out;
    Boolean quoted;

    if (text == NULL) return NULL;

    while (1) {
	while (is_space(*text)) text++;
	if (*text == '\0') break;

	key = out = strdup(text);
	while (*text != '\0' && *text != '=' && !is_space(*text)) {
	    if (*text != '"' && *text != '\\') *out++ = *text;
	    text++;
	}
	*out = '\0';
	while (is_space(*text)) text++;
	if (*text != '=') {
	    free(key);		/* No value */
	    continue;
	}
	text++;
	while (is_space(*text)) text++;

	value = out = strdup(text);
	for (quoted = FALSE; *text != '\0'; text++) {
	    if (*text == '\\' && *(text + 1) != '\0')
		*out++ = *++text;
	    else if (*text == '"')
		quoted = !quoted;
	    else if (!quoted && is_space(*text))
		break;
	    else
		*out++ = *text;
	}
	*out = '\0';

	if (get_attrib(list, key) != NULL) {	/* Only the first one counts */
	    free(key);
	    free(value);
	    continue;
	}
	new = (attrib *)malloc(sizeof(attrib));
	new->key = key;
	new->value = value;
	new->next = NULL;
	*last = new;
	last = &new->next;
    }
    return list;
}

/* Add one to the end of a string, in the same format */

static void add_attrib(char **text, char *key, char *value)
{
    int len = (*text == NULL) ? 0 : strlen(*text);
    char *out, *p;
    Boolean quoted = (*value == '\0') ? TRUE : FALSE;

    for (p = value; *p != '\0'; p++)
	if (!isalnum(*p) && strchr("_.:/+-@$%*#()'[],<>!?", *p) == NULL)
	    quoted = TRUE;

    *text = (char *)realloc(*text, len + strlen(key) + 2 * strlen(value) + 5);
    out = *text + len;
    if (len > 0) *out++ = (strlen(value) > 30) ? '\n' : ' ';
    out += sprintf(out, "%s=", key);
    if (quoted) *out++ = '"';
    for (p = value; *p != '\0'; p++) {
	if (*p == '"' || *p == '\\') *out++ = '\\';
	*out++ = *p;
    }
    if (quoted) *out++ = '"';
    *out = '\0';
}

/*----------------------------------------------------------------------*/
/* Calls to procedures in xschem.tcl.  Returns an allocated string, or	*/
/* NULL if there was an error or the result is an empty string.		*/
/*----------------------------------------------------------------------*/

static char *call_tcl3(char *proc, char *arg1, char *arg2, char *arg3)
{
    Tcl_Obj *objv[4];
    char *result = NULL;
    int i, objc = 0;

    objv[objc++] = Tcl_NewStringObj(proc, -1);
    if (arg1 != NULL) objv[objc++] = Tcl_NewStringObj(arg1, -1);
    if (arg2 != NULL) objv[objc++] = Tcl_NewStringObj(arg2, -1);
    if (arg3 != NULL) objv[objc++] = Tcl_NewStringObj(arg3, -1);
    for (i = 0; i < objc; i++) Tcl_IncrRefCount(objv[i]);

    if (Tcl_EvalObjv(xcinterp, objc, objv, TCL_EVAL_GLOBAL) != TCL_OK)
	Fprintf(stderr, "Error:  %s\n", Tcl_GetStringResult(xcinterp));
    else if (*Tcl_GetStringResult(xcinterp) != '\0')
	result = strdup(Tcl_GetStringResult(xcinterp));

    for (i = 0; i < objc; i++) Tcl_DecrRefCount(objv[i]);
    Tcl_ResetResult(xcinterp);
    return result;
}

static char *call_tcl(char *proc, char *arg1, char *arg2)
{
    return call_tcl3(proc, arg1, arg2, NULL);
}

/* Return a copy of an attribute value, after evaluating any Tcl */

static char *evaluate(char *text)
{
    char *result;

    if (text == NULL) return NULL;
    if (strncmp(text, "tcleval(", 8)) return strdup(text);
    result = call_tcl("xcircuit::xschem::evaluate", text, NULL);
    return (result == NULL) ? strdup("") : result;
}

/*----------------------------------------------------------------------*/
/* Read a file								*/
/*----------------------------------------------------------------------*/

/* Get a string in braces, and move "pos" to the end of it */

static char *read_braces(char **pos)
{
    char *text = *pos, *string, *out;
    int depth = 0;

    while (isspace(*text)) text++;
    if (*text != '{') return strdup("");
    string = out = (char *)malloc(strlen(text) + 1);
    for (; *text != '\0'; text++) {
	if (*text == '\\' && *(text + 1) != '\0')
	    *out++ = *++text;
	else if (*text == '{') {
	    if (depth++ > 0) *out++ = '{';
	}
	else if (*text == '}') {
	    if (--depth == 0) {
		text++;
		break;
	    }
	    *out++ = '}';
	}
	else
	    *out++ = *text;
    }
    *out = '\0';
    *pos = text;
    return (char *)realloc(string, strlen(string) + 1);
}

static double read_number(char **pos)
{
    char *end;
    double value = strtod(*pos, &end);

    *pos = end;
    return value;
}

static void read_values(record *rec, char **pos, int number)
{
    int i;

    rec->number = number;
    rec->v = (double *)malloc(max(1, number) * sizeof(double));
    for (i = 0; i < number; i++) rec->v[i] = read_number(pos);
}

static void free_file(xsfile *file)
{
    int i;

    for (i = 0; i < file->number; i++) {
	if (file->rec[i].v != NULL) free(file->rec[i].v);
	if (file->rec[i].text != NULL) free(file->rec[i].text);
	free_attribs(file->rec[i].attr);
	if (file->rec[i].embedded != NULL) free_file(file->rec[i].embedded);
    }
    if (file->rec != NULL) free(file->rec);
    if (file->global != NULL) free(file->global);
    if (file->spice != NULL) free(file->spice);
    free(file);
}

/* Read records up to the end of the string, or the end of an embedded	*/
/* symbol.								*/

static xsfile *read_records(char **pos)
{
    xsfile *file = (xsfile *)xs_calloc(1, sizeof(xsfile));
    record *rec, newrec;
    char *text = *pos, *string, type;
    Boolean keep;
    int n;

    while (*text != '\0') {
	while (isspace(*text)) text++;
	if (*text == '\0') break;
	type = *text++;
	if (type == ']') break;

	memset(&newrec, 0, sizeof(record));
	newrec.type = type;
	keep = TRUE;

	switch (type) {
	    case 'K': case 'G': case 'S': case 'V': case 'E': case 'F': case 'v':
		string = read_braces(&text);
		if (type == 'v') file->has_version = TRUE;
		/* Older files have the symbol attributes in 'G' */
		if ((type == 'K' || (type == 'G' && file->global == NULL)) &&
			strspn(string, " \t\n") < strlen(string)) {
		    if (file->global != NULL) free(file->global);
		    file->global = string;
		}
		else if (type == 'S' && file->spice == NULL)
		    file->spice = string;
		else
		    free(string);
		keep = FALSE;
		break;
	    case 'L': case 'B':
		newrec.layer = (int)read_number(&text);
		read_values(&newrec, &text, 4);
		break;
	    case 'P':
		newrec.layer = (int)read_number(&text);
		n = (int)read_number(&text);
		read_values(&newrec, &text, 2 * max(0, n));
		break;
	    case 'A':
		newrec.layer = (int)read_number(&text);
		read_values(&newrec, &text, 5);
		break;
	    case 'N':
		read_values(&newrec, &text, 4);
		break;
	    case 'T':
		newrec.text = read_braces(&text);
		read_values(&newrec, &text, 6);
		newrec.rot = (int)newrec.v[2];
		newrec.flip = (int)newrec.v[3];
		break;
	    case 'C':
		newrec.text = read_braces(&text);
		read_values(&newrec, &text, 4);
		newrec.rot = (int)newrec.v[2];
		newrec.flip = (int)newrec.v[3];
		break;
	    case '[':
		if (file->number > 0 && file->rec[file->number - 1].type == 'C' &&
				file->rec[file->number - 1].embedded == NULL)
		    file->rec[file->number - 1].embedded = read_records(&text);
		else
		    free_file(read_records(&text));
		keep = FALSE;
		break;
	    default:
		while (*text != '\0' && *text != '\n') text++;
		keep = FALSE;
		break;
	}
	if (!keep) continue;

	string = read_braces(&text);
	newrec.attr = parse_attribs(string);
	free(string);

	if (file->number % 64 == 0)
	    file->rec = (record *)realloc(file->rec, (file->number + 64) *
			sizeof(record));
	rec = file->rec + file->number++;
	*rec = newrec;
    }
    *pos = text;
    return file;
}

/* Returns NULL if this is not an xschem file */

static xsfile *read_file(char *filename)
{
    FILE *fp;
    xsfile *file = NULL;
    char *text, *pos;
    long size;

    if ((fp = fopen(filename, "r")) == NULL) return NULL;
    fseek(fp, 0L, SEEK_END);
    size = ftell(fp);
    rewind(fp);
    if (size > 0) {
	text = (char *)malloc(size + 1);
	size = fread(text, 1, size, fp);
	text[size] = '\0';
	for (pos = text; isspace(*pos); pos++);
	file = read_records(&pos);
	free(text);

	/* The version is usually, but not always, at the start of the file */

	if (file->number == 0 && file->global == NULL && !file->has_version) {
	    free_file(file);
	    file = NULL;
	}
    }
    fclose(fp);
    return file;
}

/*----------------------------------------------------------------------*/
/* Create labels							*/
/*----------------------------------------------------------------------*/

static short to_xc(double value)
{
    return (short)lround(value * XS_SCALE);
}

/* Add a part to the end of a string.  Any text is copied. */

static void add_part(stringpart **head, int type, char *text)
{
    stringpart *part = (stringpart *)malloc(sizeof(stringpart));

    part->type = type;
    part->nextpart = NULL;
    part->data.string = (text == NULL) ? NULL : strdup(text);
    while (*head != NULL) head = &((*head)->nextpart);
    *head = part;
}

/* Add text which may have more than one line.  For an info label, a	*/
/* percent sign is an escape character, so it must be doubled.		*/

static void add_text(stringpart **head, char *text, Boolean info)
{
    char *buffer = (char *)malloc(2 * strlen(text) + 1), *out = buffer;

    for (; ; text++) {
	if (*text == '\n' || *text == '\0') {
	    *out = '\0';
	    if (out > buffer) add_part(head, TEXT_STRING, buffer);
	    if (*text == '\0') break;
	    add_part(head, RETURN, NULL);
	    out = buffer;
	}
	else if (*text == '\t')
	    *out++ = ' ';
	else if (*text != '\r') {
	    if (*text == '%' && info) *out++ = '%';
	    *out++ = *text;
	}
    }
    free(buffer);
}

static labelptr xs_label(objectptr obj, u_char pin, int x, int y, int anchor,
	double scale)
{
    labelptr *newlab;

    NEW_LABEL(newlab, obj);
    labeldefaults(*newlab, pin, x, y);
    (*newlab)->anchor = anchor;
    (*newlab)->scale = scale;
    if (pin == NORMAL) (*newlab)->color = DEFAULTCOLOR;
    return *newlab;
}

static void set_font(labelptr lab, char *family)
{
    int i;

    for (i = 0; i < fontcount; i++)
	if (!strcmp(fonts[i].family, family)) break;
    if (i == fontcount) {
	if (loadfontfile(family) < 0) return;
	for (i = 0; i < fontcount; i++)
	    if (!strcmp(fonts[i].family, family)) break;
	if (i == fontcount) return;
    }
    lab->string->data.font = i;
}

/* Find how to anchor text which xschem draws from the top left corner,	*/
/* and then flips and rotates.  Text that is drawn vertically is always	*/
/* read from the bottom to the top.  Returns the angle.			*/

static float place_text(record *rec, int *anchor)
{
    int x = rec->flip ? -1 : 1, y = 1, tmp, i, along, up;

    /* Direction from the origin to the center of the text, where "y"	*/
    /* goes down							*/

    for (i = 0; i < (rec->rot & 3); i++) {
	tmp = x;
	x = -y;
	y = tmp;
    }
    along = (rec->rot & 1) ? -y : x;
    up = (rec->rot & 1) ? -x : -y;

    *anchor = FLIPINV;
    if (attrib_is(rec->attr, "hcenter", "true")) *anchor |= NOTLEFT;
    else if (along < 0) *anchor |= NOTLEFT | RIGHT;
    if (attrib_is(rec->attr, "vcenter", "true")) *anchor |= NOTBOTTOM;
    else if (up < 0) *anchor |= NOTBOTTOM | TOP;
    return (rec->rot & 1) ? 270.0 : 0.0;
}

/*----------------------------------------------------------------------*/
/* Parameters								*/
/*----------------------------------------------------------------------*/

/* The two parts of a device name:  The first letter, and the rest	*/

#define KEY_CLASS "class"
#define KEY_INDEX "index"

/* Name of the parameter for an attribute, or NULL if it isn't one */

static char *param_key(char *key)
{
    if (!strcmp(key, "name")) return NULL;
    if (!strcmp(key, KEY_CLASS)) return "xschem_class";
    if (!strcmp(key, KEY_INDEX)) return "xschem_index";
    return key;
}

/* Make a string which can be used as the value of a parameter */

static stringpart *param_string(char *value)
{
    stringpart *string = NULL;

    add_text(&string, value, FALSE);
    if (string == NULL) add_part(&string, TEXT_STRING, "");
    add_part(&string, PARAM_END, NULL);
    return string;
}

/* Make a Tcl expression from a value which refers to other parameters.	*/
/* The names of parameters must be separated from what comes after.	*/

/* "@" may also be the start of the name of a value in ngspice, such as	*/
/* "@m.xm1.m0[gm]" or "@r1[i]", which is not a parameter.		*/

static Boolean is_param_name(char *text)
{
    if (*text++ != '@') return FALSE;
    while (isalnum(*text) || *text == '_') text++;
    return (*text != '.' && *text != '[') ? TRUE : FALSE;
}

static char *param_expr(char *value)
{
    char *expr = (char *)malloc(2 * strlen(value) + 32), *out;

    strcpy(expr, "xcircuit::xsexpr {");
    out = expr + strlen(expr);
    while (*value != '\0') {
	if (is_param_name(value)) {
	    *out++ = *value++;
	    while (isalnum(*value) || *value == '_') *out++ = *value++;
	    if (*value != '\0' && !isspace(*value)) *out++ = ' ';
	}
	else
	    *out++ = *value++;
    }
    strcpy(out, "}");
    return expr;
}

static Boolean is_expression(char *value)
{
    if (strstr(value, "expr(") != NULL) return TRUE;
    for (; (value = strchr(value, '@')) != NULL; value++)
	if (is_param_name(value)) return TRUE;
    return FALSE;
}

/* Create a parameter with the value of an attribute.  If "is_expr" is	*/
/* TRUE then make an expression, whether it is needed or not.		*/

static oparamptr new_param(char *key, char *value, Boolean is_expr)
{
    oparamptr ops = make_new_parameter(key);
    char *text;

    /* Tcl which refers to other parameters has to be evaluated later */

    text = (strchr(value, '@') != NULL) ? strdup(value) : evaluate(value);

    ops->next = NULL;
    if (is_expr || is_expression(text)) {
	ops->type = XC_EXPR;
	ops->which = P_SUBSTRING;
	ops->parameter.expr = param_expr(text);
    }
    else {
	ops->type = XC_STRING;
	ops->which = P_SUBSTRING;
	ops->parameter.string = param_string(text);
    }
    free(text);
    return ops;
}

/* Add a parameter to an object, unless it already has it */

static void add_param(objectptr obj, char *key, char *value)
{
    oparamptr *last;

    for (last = &obj->params; *last != NULL; last = &(*last)->next)
	if (!strcmp((*last)->key, key)) return;
    *last = new_param(key, value, FALSE);
}

/* Add a parameter with a value that is used as it is.  These are only	*/
/* needed to write the drawing as an xschem file again.			*/

#define KEY_SYMBOL "xschem_symbol"	/* Name of the symbol		*/
#define KEY_FILE "xschem_file"		/* File that it came from	*/
#define KEY_EXTRA "xschem_extra"	/* Attributes with no other use	*/

static oparamptr plain_param(char *key, char *value)
{
    oparamptr ops = make_new_parameter(key);

    ops->type = XC_STRING;
    ops->which = P_SUBSTRING;
    ops->parameter.string = param_string(value);
    ops->next = NULL;
    return ops;
}

static void add_inst_param(objinstptr inst, char *key, char *value)
{
    oparamptr ops, def = match_param(inst->thisobject, key);

    if (def == NULL) return;
    if (def->type == XC_STRING && !is_expression(value) &&
		!textcomp(unlinkparam(def->parameter.string), value, NULL)) return;

    /* An expression can only be replaced by another expression */
    ops = new_param(key, value, (def->type == XC_EXPR) ? TRUE : FALSE);
    ops->next = inst->params;
    inst->params = ops;
}

/* Add an existing parameter to a string */

static void add_param_ref(stringpart **head, char *key)
{
    add_part(head, PARAM_START, key);
}

/*----------------------------------------------------------------------*/
/* Convert a "format" attribute, or the text that is displayed on a	*/
/* symbol, into a string.  Words that start with "@" are replaced:	*/
/*									*/
/*   @name			Name of the device			*/
/*   @pinlist			All pins				*/
/*   @@<name> or @#<number>	One pin					*/
/*   @symname			Name of the symbol			*/
/*   @<attribute>		Parameter				*/
/*									*/
/* The word ends at a space, another "@", or a backslash.  "info" is	*/
/* TRUE for netlist information, which is the only place where the name	*/
/* of a net can be used.						*/
/*----------------------------------------------------------------------*/

/* Add the name of a pin.  In an info label, it ends at a space, so if	*/
/* something else comes "next" then it must be in quotes.		*/

static void add_pin(stringpart **head, xssymbol *sym, int n, char *next)
{
    char **name, *text;
    int i, number;

    if (sym->pin[n].ignore) return;
    name = expandbundle(sym->pin[n].name, &number);
    for (i = 0; i < number; i++) {
	text = (char *)malloc(strlen(name[i]) + 8);
	if (i == number - 1 && *next != '\0' && !isspace(*next))
	    sprintf(text, "%%p\"%s\"", name[i]);
	else
	    sprintf(text, "%s%%p%s", (i > 0) ? " " : "", name[i]);
	add_part(head, TEXT_STRING, text);
	free(text);
    }
    freebundle(name, number);
}

static void add_format(stringpart **head, char *text, xssymbol *sym, Boolean info)
{
    char *buffer = (char *)malloc(strlen(text) + 1), *out = buffer;
    char *word, *end, *key, *value, save;
    int i, j;
    Boolean first;

    while (*text != '\0') {
	if (*text == '\\') {
	    if (*(++text) != '\0') {
		if (*text != '\n') *out++ = *text;
		text++;
	    }
	    continue;
	}
	if ((*text != '@' && *text != '%') || (*text == '%' &&
			!isalpha(*(text + 1)) && *(text + 1) != '_')) {
	    *out++ = *text++;
	    continue;
	}

	/* Get the word */

	save = *text;
	for (end = text + 1; *end == '@'; end++);
	if (!strncmp(end, "tcleval(", 8) && (key = strrchr(end, ')')) != NULL)
	    end = key + 1;
	while (*end != '\0' && !is_space(*end) && *end != '@' && *end != '%' &&
			*end != '\\') end++;
	word = strdup(text);
	word[end - text] = '\0';
	text = end;
	if (*text == '\\' && *(text + 1) != '\n') text++;

	*out = '\0';
	if (*buffer != '\0') add_text(head, buffer, info);
	out = buffer;
	*buffer = '\0';

	key = word + 1;
	if (!strcmp(key, "name")) {
	    add_param_ref(head, KEY_CLASS);
	    add_param_ref(head, KEY_INDEX);
	}
	else if (!strcmp(key, "symname"))
	    add_text(head, sym->name, info);
	else if (!strncmp(key, "tcleval(", 8)) {
	    value = evaluate(key);
	    add_text(head, value, info);
	    free(value);
	}
	else if (!strcmp(key, "pinlist")) {
	    if (info) {
		first = TRUE;
		for (i = 0; i < sym->npins; i++) {
		    for (j = 0; j < i; j++)
			if (!strcmp(sym->pin[i].name, sym->pin[j].name)) break;
		    if (j < i || sym->pin[i].ignore) continue;
		    if (!first) add_part(head, TEXT_STRING, " ");
		    first = FALSE;
		    add_pin(head, sym, i, (i == sym->npins - 1) ? text : " ");
		}
	    }
	}
	else if (*key == '@' || *key == '#') {
	    if ((value = strchr(key, ':')) != NULL) *value++ = '\0';
	    if (info && (value == NULL || !strcmp(value, "net_name"))) {
		for (i = 0; i < sym->npins; i++)
		    if (!strcmp(sym->pin[i].name, key + 1)) break;
		if (i == sym->npins && *key == '#') i = atoi(key + 1);
		if (i >= 0 && i < sym->npins) add_pin(head, sym, i, text);
	    }
	}
	else {
	    /* Anything after the name which can't be part of it is text */

	    value = strdup(key);
	    i = strlen(key);
	    while (match_param(sym->obj, param_key(key)) == NULL && i > 1 &&
			!isalnum(key[i - 1]) && key[i - 1] != '_')
		key[--i] = '\0';
	    if (match_param(sym->obj, param_key(key)) != NULL) {
		add_param_ref(head, param_key(key));
		if (value[i] != '\0') add_text(head, value + i, info);
	    }
	    else if (save == '%')
		add_text(head, value, info);
	    free(value);
	}
	free(word);
    }
    *out = '\0';
    if (*buffer != '\0') add_text(head, buffer, info);
    free(buffer);
}

/* Do the same with plain text, using the values of one instance */

static char *substitute(char *text, xssymbol *sym, attrib *attr)
{
    char *result = strdup(""), *key, *end, *value;
    int len = 0, n;

    while (*text != '\0') {
	value = NULL;
	if (*text == '\\' && *(text + 1) != '\0') text++;
	else if (*text == '@') {
	    for (end = text + 1; isalnum(*end) || *end == '_'; end++);
	    if (end > text + 1) {
		key = strdup(text + 1);
		key[end - text - 1] = '\0';
		value = get_attrib(attr, key);
		if (value == NULL) value = get_attrib(sym->templ, key);
		if (value == NULL && !strcmp(key, "symname")) value = sym->name;
		if (value == NULL && !strcmp(key, "schname"))
		    value = "tcleval([file rootname [file tail [xschem get schname]]])";
		value = (value == NULL) ? strdup("") : evaluate(value);
		free(key);
		text = end;
		if (*text == '\\') text++;
	    }
	}
	n = (value == NULL) ? 1 : strlen(value);
	result = (char *)realloc(result, len + n + 1);
	if (value != NULL) {
	    strcpy(result + len, value);
	    free(value);
	}
	else
	    result[len] = *text++;
	len += n;
	result[len] = '\0';
    }
    value = evaluate(result);
    free(result);
    return value;
}

/*----------------------------------------------------------------------*/
/* Drawing								*/
/*----------------------------------------------------------------------*/

/* Create a polygon.  On a schematic page, an open polygon is a wire	*/
/* unless it is part of a path, so use a path for any other lines.	*/

static void xs_polygon(objectptr obj, XPoint *points, int number, u_short style,
	float width, int color, Boolean in_path)
{
    polyptr *newpoly, poly;
    pathptr *newpath;

    if (in_path && (style & UNCLOSED)) {
	NEW_PATH(newpath, obj);
	pathdefaults(*newpath, 0, 0);
	(*newpath)->style = style;
	(*newpath)->width = width;
	(*newpath)->color = color;
	(*newpath)->parts = 1;
	(*newpath)->plist = (genericptr *)malloc(sizeof(genericptr));
	poly = (polyptr)malloc(sizeof(polygon));
	poly->type = POLYGON;
	*((*newpath)->plist) = (genericptr)poly;
    }
    else {
	NEW_POLY(newpoly, obj);
	poly = *newpoly;
    }
    polydefaults(poly, number, 0, 0);
    poly->style = style;
    poly->width = in_path ? 1.0 : width;
    poly->color = color;
    memcpy(poly->points, points, number * sizeof(XPoint));
}

/* Colors of the layers, which are the ones that xschem has for a light	*/
/* background, or close to it.  Layer 3 is for text, which is drawn in	*/
/* the default color.							*/

#define NUM_LAYERS 22
#define TEXT_LAYER 3
#define DRAW_LAYER 4		/* Anything that is not a wire or text */

static char *layer_name[NUM_LAYERS] = {"#ffffff", "#0044ee", "#aaaaaa", NULL,
	"#229900", "#bb2200", "#00ccee", "#ff0000", "#888800", "#00aaaa",
	"#880088", "#00aa00", "#0000cc", "#666600", "#557755", "#ee6633",
	"#7ccc40", "#00ccaa", "#ce0097", "#d2d46b", "#ef6158", "#fdb200"};

/* Fill of each layer, where xschem has a pattern.  0 is no fill, 8 is	*/
/* solid, and the others are stipple patterns from light to dark.	*/

static u_char layer_fill[NUM_LAYERS] = {8, 8, 0, 2, 8, 8, 1, 1, 1, 1, 8, 1, 1,
	2, 0, 1, 1, 0, 4, 0, 0, 0};

static int layer_color(int layer)
{
    if (layer < 0 || layer >= NUM_LAYERS || layer_name[layer] == NULL)
	return DEFAULTCOLOR;
    return addnewcolorentry(xc_alloccolor(layer_name[layer]));
}

/* Style of a filled box, polygon, or arc.  "use_color" is FALSE for the */
/* symbol of a component, which is drawn in one color and without any	*/
/* patterns, so that text which is inside of it can be read.  Only boxes */
/* are filled if there is no "fill" attribute.				*/

static u_short fill_style(record *rec, Boolean use_color)
{
    char *fill = get_attrib(rec->attr, "fill");
    int level;

    if (fill != NULL && !strcmp(fill, "full")) return FILLED | FILLSOLID;
    if (fill == NULL && (rec->type != 'B' || !use_color)) return 0;
    if (fill != NULL && (!strcmp(fill, "false") || !strcmp(fill, "0"))) return 0;
    if (!use_color) return (rec->type == 'B') ? 0 : (FILLED | FILLSOLID);
    if (rec->layer < 0 || rec->layer >= NUM_LAYERS) return 0;
    level = layer_fill[rec->layer];
    return (level == 0) ? 0 : (FILLED | ((level - 1) * STIP0));
}

/* Draw a polygon with the attribute "bezier".  Each point other than	*/
/* the ends is the control point of a quadratic curve, and the curves	*/
/* meet halfway between them.						*/

static void draw_bezier(objectptr obj, record *rec, double dx, double dy,
	u_short style, int color)
{
    pathptr *newpath;
    splineptr curve;
    double p[3][2];
    int i, j, k, n = rec->number / 2;

    NEW_PATH(newpath, obj);
    pathdefaults(*newpath, 0, 0);
    (*newpath)->style = style;
    (*newpath)->width = 1.0;
    (*newpath)->color = color;
    (*newpath)->plist = (genericptr *)malloc((n - 2) * sizeof(genericptr));

    for (i = 0; i < n - 2; i++) {
	for (k = 0; k < 2; k++) {
	    for (j = 0; j < 3; j++) p[j][k] = rec->v[2 * (i + j) + k];
	    if (i > 0) p[0][k] = (p[0][k] + p[1][k]) / 2;
	    if (i < n - 3) p[2][k] = (p[1][k] + p[2][k]) / 2;
	}
	curve = (splineptr)malloc(sizeof(spline));
	curve->type = SPLINE;
	splinedefaults(curve, 0, 0);
	curve->style = style;
	curve->width = 1.0;
	curve->color = color;
	for (j = 0; j < 4; j++) {
	    double x, y;

	    if (j == 0 || j == 3) {
		x = p[j ? 2 : 0][0];
		y = p[j ? 2 : 0][1];
	    }
	    else {
		x = (p[(j == 1) ? 0 : 2][0] + 2 * p[1][0]) / 3;
		y = (p[(j == 1) ? 0 : 2][1] + 2 * p[1][1]) / 3;
	    }
	    curve->ctrl[j].x = to_xc(x + dx);
	    curve->ctrl[j].y = to_xc(-y + dy);
	}
	calcspline(curve);
	*((*newpath)->plist + i) = (genericptr)curve;
    }
    (*newpath)->parts = n - 2;
}

/* Draw an image, which is a box with the contents of an image file in	*/
/* an attribute.  Returns FALSE if it can't be read.			*/

static Boolean draw_image(objectptr obj, record *rec, double dx, double dy)
{
    static int number = 0;
    char *data = get_attrib(rec->attr, "image_data"), *filename, name[32];
    graphicptr *gp;
    Imagedata *iptr;
    FILE *fp;
    int width, height, x, y, rgb[3];

    if (data == NULL) return FALSE;
#ifndef HAVE_CAIRO
    if (dpy == NULL) return FALSE;
#endif
    filename = call_tcl("xcircuit::xschem::image", data, NULL);
    if (filename == NULL) return FALSE;
    fp = fopen(filename, "r");
    if (fp != NULL) unlink(filename);
    free(filename);
    if (fp == NULL) return FALSE;
    if (fscanf(fp, "P6 %d %d 255", &width, &height) != 2 || width < 1 ||
		height < 1 || width > 10000 || height > 10000) {
	fclose(fp);
	return FALSE;
    }
    fgetc(fp);

    sprintf(name, "xschem_image%d", ++number);
    iptr = addnewimage(name, width, height);
    for (y = 0; y < height; y++)
	for (x = 0; x < width; x++) {
	    rgb[0] = fgetc(fp);
	    rgb[1] = fgetc(fp);
	    rgb[2] = fgetc(fp);
	    xcImagePutPixel(iptr->image, x, y, rgb[0], rgb[1], rgb[2]);
	}
    fclose(fp);
    iptr->refcount++;

    NEW_GRAPHIC(gp, obj);
    if (strstr(get_attrib(rec->attr, "flags"), "unscaled")) {
	(*gp)->position.x = to_xc(rec->v[0] + width / 2.0 + dx);
	(*gp)->position.y = to_xc(-rec->v[1] - height / 2.0 + dy);
	(*gp)->scale = XS_SCALE;
    }
    else {
	(*gp)->position.x = to_xc((rec->v[0] + rec->v[2]) / 2 + dx);
	(*gp)->position.y = to_xc(-(rec->v[1] + rec->v[3]) / 2 + dy);
	(*gp)->scale = fabs(rec->v[2] - rec->v[0]) * XS_SCALE / width;
    }
    (*gp)->rotation = 0.0;
    (*gp)->color = DEFAULTCOLOR;
    (*gp)->passed = NULL;
    (*gp)->source = iptr->image;
#ifndef HAVE_CAIRO
    (*gp)->target = NULL;
    (*gp)->trot = 0.0;
    (*gp)->tscale = 0;
    (*gp)->clipmask = (Pixmap)NULL;
#endif
    return TRUE;
}

/* A line, or a wire, of two points */

typedef struct {
    XPoint p[2];
    int layer;
    float width;
    u_short style;
    Boolean used;
} segment;

static Boolean same_point(XPoint *a, XPoint *b)
{
    return (a->x == b->x && a->y == b->y) ? TRUE : FALSE;
}

/* Find the only other segment with an end at "point".  Returns -1 if	*/
/* there is none, or there is more than one.				*/

static int next_segment(segment *seg, int number, int from, XPoint *point)
{
    int i, found = -1;

    for (i = 0; i < number; i++) {
	if (i == from || seg[i].layer != seg[from].layer ||
		seg[i].width != seg[from].width || seg[i].style != seg[from].style)
	    continue;
	if (!same_point(&seg[i].p[0], point) && !same_point(&seg[i].p[1], point))
	    continue;
	if (found >= 0) return -1;
	found = i;
    }
    return (found >= 0 && !seg[found].used) ? found : -1;
}

/* Join segments into polygons with as many points as possible */

static void draw_segments(objectptr obj, segment *seg, int number, Boolean in_path,
	Boolean use_color)
{
    XPoint *points = (XPoint *)malloc((number + 2) * sizeof(XPoint));
    XPoint *last, tmp;
    long cross;
    int i, j, k, n, pass;

    for (i = 0; i < number; i++) {
	if (seg[i].used) continue;
	seg[i].used = TRUE;
	points[0] = seg[i].p[0];
	points[1] = seg[i].p[1];
	n = 2;

	/* Extend from one end, then turn it around and do the other */

	for (pass = 0; pass < 2; pass++) {
	    j = i;
	    while (1) {
		last = points + n - 1;
		if ((k = next_segment(seg, number, j, last)) < 0) break;
		seg[k].used = TRUE;
		tmp = seg[k].p[same_point(&seg[k].p[0], last) ? 1 : 0];

		/* Leave out a point in the middle of a straight line */

		cross = (long)(last->x - points[n - 2].x) * (tmp.y - last->y) -
			(long)(last->y - points[n - 2].y) * (tmp.x - last->x);
		if (cross == 0 && (long)(last->x - points[n - 2].x) *
			(tmp.x - last->x) + (long)(last->y - points[n - 2].y) *
			(tmp.y - last->y) > 0)
		    n--;
		points[n++] = tmp;
		j = k;
	    }
	    for (j = 0; j < n / 2; j++) {
		tmp = points[j];
		points[j] = points[n - 1 - j];
		points[n - 1 - j] = tmp;
	    }
	}
	xs_polygon(obj, points, n, seg[i].style, seg[i].width,
		use_color ? layer_color(seg[i].layer) : DEFAULTCOLOR, in_path);
    }
    free(points);
}

/* A graph of simulation results becomes an object (see lib/tcl/graph.tcl) */

static Boolean draw_graph(objectptr obj, record *rec, double dx, double dy)
{
    objinstptr *newinst;
    attrib *attr;
    Tcl_Obj *box, *list, *colors;
    unsigned long handle;
    char *result, *value, *end, autoload[10], position[30];
    int x, y, n, number;
    Boolean okay = FALSE;

    if (comparing) return TRUE;		/* See same_schematic() */

    box = Tcl_NewListObj(0, NULL);
    Tcl_ListObjAppendElement(NULL, box,
	Tcl_NewIntObj(to_xc(min(rec->v[0], rec->v[2]) + dx)));
    Tcl_ListObjAppendElement(NULL, box,
	Tcl_NewIntObj(to_xc(-max(rec->v[1], rec->v[3]) + dy)));
    Tcl_ListObjAppendElement(NULL, box,
	Tcl_NewIntObj(to_xc(max(rec->v[0], rec->v[2]) + dx)));
    Tcl_ListObjAppendElement(NULL, box,
	Tcl_NewIntObj(to_xc(-min(rec->v[1], rec->v[3]) + dy)));
    list = Tcl_NewListObj(0, NULL);
    colors = Tcl_NewListObj(0, NULL);
    for (attr = rec->attr; attr != NULL; attr = attr->next) {
	Tcl_ListObjAppendElement(NULL, list, Tcl_NewStringObj(attr->key, -1));
	value = attr->value;
	Tcl_ListObjAppendElement(NULL, list, Tcl_NewStringObj(value, -1));
	if (!strcmp(attr->key, "color"))
	    for (end = value; (n = strtol(end, &result, 10)), result != end;
			end = result)
		Tcl_ListObjAppendElement(NULL, colors,
			Tcl_NewIntObj(layer_color(n)));
    }
    Tcl_IncrRefCount(box);
    Tcl_IncrRefCount(list);
    Tcl_IncrRefCount(colors);
    result = call_tcl3("xcircuit::graphs::import", Tcl_GetString(box),
		Tcl_GetString(list), Tcl_GetString(colors));
    Tcl_DecrRefCount(box);
    Tcl_DecrRefCount(list);
    Tcl_DecrRefCount(colors);
    if (result == NULL) return FALSE;

    *autoload = '\0';
    number = sscanf(result, "H%lx %*s %d %d %9s", &handle, &x, &y, autoload);
    if (number >= 3) {
	NEW_OBJINST(newinst, obj);
	instancedefaults(*newinst, (objectptr)handle, x, y);
	(*newinst)->color = DEFAULTCOLOR;
	(*newinst)->style |= INST_NONETLIST;
	calcbboxinst(*newinst);
	*strchr(result, ' ') = '\0';
	sprintf(position, "%d %d", x, y);
	free(call_tcl3("xcircuit::graphs::imported", result, position, autoload));
	okay = TRUE;
    }
    free(result);
    return okay;
}

/* Draw the lines, boxes, polygons and arcs in a file.  "dx" and "dy"	*/
/* are added to all coordinates.  Colors are only used if "use_color" is */
/* TRUE.  Returns the number of items drawn.				*/

static int draw_graphics(objectptr obj, xsfile *file, double dx, double dy,
	Boolean is_page, Boolean use_color)
{
    segment *seg;
    record *rec;
    XPoint *points, box[4];
    arcptr *newarc;
    u_short style;
    char *flags;
    int i, j, n, color, nseg = 0, count = 0;

    seg = (segment *)malloc((file->number + 1) * sizeof(segment));

    for (i = 0; i < file->number; i++) {
	rec = file->rec + i;
	if (strchr("LBPA", rec->type) == NULL) continue;
	if (attrib_is(rec->attr, "symbol_ignore", "true") && !is_page) continue;
	if (rec->type == 'B' && rec->layer == PIN_LAYER &&
			get_attrib(rec->attr, "name") != NULL) continue;
	flags = get_attrib(rec->attr, "flags");
	if (flags != NULL && strstr(flags, "image")) {
	    if (draw_image(obj, rec, dx, dy)) count++;
	    else num_images++;
	    continue;
	}
	if (flags != NULL && strstr(flags, "graph")) {
	    if (is_page && draw_graph(obj, rec, dx, dy)) count++;
	    else num_graphs++;
	    continue;
	}
	count++;
	color = use_color ? layer_color(rec->layer) : DEFAULTCOLOR;
	style = (get_attrib(rec->attr, "dash") != NULL &&
		atoi(get_attrib(rec->attr, "dash")) > 0) ? DASHED : NORMAL;

	switch (rec->type) {
	    case 'L':
		seg[nseg].p[0].x = to_xc(rec->v[0] + dx);
		seg[nseg].p[0].y = to_xc(-rec->v[1] + dy);
		seg[nseg].p[1].x = to_xc(rec->v[2] + dx);
		seg[nseg].p[1].y = to_xc(-rec->v[3] + dy);
		seg[nseg].layer = rec->layer;
		seg[nseg].width = 1.0;
		seg[nseg].style = style | UNCLOSED;
		seg[nseg].used = FALSE;
		if (!same_point(&seg[nseg].p[0], &seg[nseg].p[1])) nseg++;
		break;
	    case 'B':
		box[0].x = box[1].x = to_xc(rec->v[0] + dx);
		box[2].x = box[3].x = to_xc(rec->v[2] + dx);
		box[0].y = box[3].y = to_xc(-rec->v[1] + dy);
		box[1].y = box[2].y = to_xc(-rec->v[3] + dy);
		style |= fill_style(rec, use_color);
		xs_polygon(obj, box, 4, style, 1.0, color, is_page);
		break;
	    case 'P':
		n = rec->number / 2;
		if (n < 2) break;
		if (n > 2 && (attrib_is(rec->attr, "bezier", "1") ||
			attrib_is(rec->attr, "bezier", "true"))) {
		    if (rec->v[0] != rec->v[2 * n - 2] ||
				rec->v[1] != rec->v[2 * n - 1])
			style |= UNCLOSED;
		    else
			style |= fill_style(rec, use_color);
		    draw_bezier(obj, rec, dx, dy, style, color);
		    break;
		}
		points = (XPoint *)malloc(n * sizeof(XPoint));
		for (j = 0; j < n; j++) {
		    points[j].x = to_xc(rec->v[2 * j] + dx);
		    points[j].y = to_xc(-rec->v[2 * j + 1] + dy);
		}
		if (n > 3 && same_point(points, points + n - 1)) {
		    n--;
		    style |= fill_style(rec, use_color);
		}
		else
		    style |= UNCLOSED;
		xs_polygon(obj, points, n, style, 1.0, color, is_page);
		free(points);
		break;
	    case 'A':
		NEW_ARC(newarc, obj);
		arcdefaults(*newarc, to_xc(rec->v[0] + dx), to_xc(-rec->v[1] + dy));
		(*newarc)->radius = (*newarc)->yaxis = abs(to_xc(rec->v[2]));
		(*newarc)->angle1 = rec->v[3];
		(*newarc)->angle2 = rec->v[3] + rec->v[4];
		if (rec->v[4] >= 360.0) {
		    (*newarc)->angle1 = 0;
		    (*newarc)->angle2 = 360;
		    style |= fill_style(rec, use_color);
		}
		else
		    style |= UNCLOSED;
		(*newarc)->style = style;
		(*newarc)->width = 1.0;
		(*newarc)->color = color;
		calcarc(*newarc);
		break;
	}
    }
    draw_segments(obj, seg, nseg, is_page, use_color);
    free(seg);
    return count;
}

/*----------------------------------------------------------------------*/
/* Symbols								*/
/*----------------------------------------------------------------------*/

/* Set "name" to the last part of a file name, without the extension */

static void cell_name(char *name, char *filename)
{
    char *start = strrchr(filename, '/'), *dot;

    snprintf(name, 80, "%.75s", (start == NULL) ? filename : start + 1);
    dot = strrchr(name, '.');
    if (dot != NULL && (!strcmp(dot, ".sym") || !strcmp(dot, ".sch"))) *dot = '\0';
}

static Boolean is_true(char *value)
{
    return (value != NULL && (!strcasecmp(value, "true") || !strcmp(value, "1") ||
		!strcmp(value, "open"))) ? TRUE : FALSE;
}

/* Get the pins, in the order that they are in the netlist */

static int compare_pins(const void *a, const void *b)
{
    return ((sympin *)a)->order - ((sympin *)b)->order;
}

static void get_pins(xssymbol *sym, xsfile *file)
{
    record *rec;
    sympin *pin;
    char *name, *order;
    Boolean ordered = TRUE;
    int i;

    for (i = 0; i < file->number; i++) {
	rec = file->rec + i;
	if (rec->type != 'B' || rec->layer != PIN_LAYER) continue;
	if ((name = get_attrib(rec->attr, "name")) == NULL) continue;
	sym->pin = (sympin *)realloc(sym->pin, (sym->npins + 1) * sizeof(sympin));
	pin = sym->pin + sym->npins++;
	pin->name = evaluate(name);
	pin->x = (rec->v[0] + rec->v[2]) / 2;
	pin->y = (rec->v[1] + rec->v[3]) / 2;
	order = get_attrib(rec->attr, "dir");
	pin->dir = (order == NULL) ? 'b' : !strcmp(order, "in") ? 'i' :
		!strcmp(order, "out") ? 'o' : 'b';
	pin->ignore = is_true(get_attrib(rec->attr, "spice_ignore"));
	order = get_attrib(rec->attr, "sim_pinnumber");
	pin->order = (order == NULL) ? 0 : atoi(order);
	if (order == NULL) ordered = FALSE;
    }
    if (ordered && sym->npins > 1)
	qsort(sym->pin, sym->npins, sizeof(sympin), compare_pins);
}

/* Things that are shown in xschem from the results of a simulation, or	*/
/* which are normally hidden						*/

static Boolean is_annotation(record *rec)
{
    char *hide = get_attrib(rec->attr, "hide");

    if (hide != NULL && strcmp(hide, "false")) return TRUE;
    if (strstr(rec->text, "spice_get") != NULL) return TRUE;
    if (strstr(rec->text, "tcleval(") != NULL) return TRUE;
    if (strstr(rec->text, "expr_eng") != NULL) return TRUE;
    if (strstr(rec->text, ":net_name") != NULL) return TRUE;
    if (strstr(rec->text, ":pinnumber") != NULL) return TRUE;
    if (strstr(rec->text, "resolved_net") != NULL) return TRUE;
    return FALSE;
}

/* Text that shows the result of a simulation */

static Boolean is_result(xssymbol *sym, record *rec)
{
    char *hide = get_attrib(rec->attr, "hide");

    if (hide != NULL && strcmp(hide, "false")) return FALSE;
    if (sym->class != SYM_DEVICE) return FALSE;
    if (strstr(rec->text, "[xschem ") != NULL) return FALSE;
    if (strstr(rec->text, "spice_get") != NULL) return TRUE;
    if (strstr(rec->text, "ngspice::") != NULL) return TRUE;
    return (sym->probe && strstr(rec->text, "tcleval(") != NULL) ? TRUE : FALSE;
}

/* Make an expression for it.  All of the work is done by the procedure	*/
/* "xsannotate", which needs the text, the positions of the pins, and	*/
/* the values of the parameters.  The text is encoded, because it is	*/
/* not in the form of an xcircuit expression.				*/

static char *result_expr(xssymbol *sym, char *text)
{
    oparamptr ops;
    char *expr, *out;
    int i, size;

    size = 3 * strlen(text) + 100 + 20 * sym->npins;
    for (ops = sym->obj->params; ops != NULL; ops = ops->next)
	size += 2 * strlen(ops->key) + 6;
    expr = out = (char *)malloc(size);

    out += sprintf(out, "xcircuit::xsannotate ");
    for (; *text != '\0'; text++) {
	if (isalnum(*text) || *text == '_') *out++ = *text;
	else out += sprintf(out, "%%%02x", (u_char)*text);
    }
    out += sprintf(out, " {");
    for (i = 0; i < sym->npins; i++)
	out += sprintf(out, "{%d %d} ", to_xc(sym->pin[i].x), to_xc(-sym->pin[i].y));
    out += sprintf(out, "} {");
    for (ops = sym->obj->params; ops != NULL; ops = ops->next)
	if (strncmp(ops->key, "xschem_", 7))
	    out += sprintf(out, "%s {@%s} ", ops->key, ops->key);
    sprintf(out, "}");
    return expr;
}

/* Which way is a pin from the center of a symbol?  Returns the anchor	*/
/* for a label that is outside of it.					*/

static int pin_anchor(int x, int y, int cx, int cy, int w, int h)
{
    double rx = (double)(x - cx) / max(1, w), ry = (double)(y - cy) / max(1, h);

    if (fabs(rx) >= fabs(ry))
	return (rx < 0) ? (RIGHT | NOTLEFT | NOTBOTTOM) : NOTBOTTOM;
    return (ry < 0) ? (NOTLEFT | NOTBOTTOM | TOP) : NOTLEFT;
}

/* Remove a label that turned out to have nothing in it */

static void remove_if_empty(objectptr obj, labelptr lab)
{
    if (lab->string->nextpart != NULL) return;
    freelabel(lab->string);
    free(lab);
    obj->parts--;
}

/* Find the user library */

static int user_library(void)
{
    return xobjs.numlibs - 1;
}

static void add_to_library(objectptr obj)
{
    int libnum = user_library();

    xobjs.userlibs[libnum].library = (objectptr *)
		realloc(xobjs.userlibs[libnum].library,
		(xobjs.userlibs[libnum].number + 1) * sizeof(objectptr));
    xobjs.userlibs[libnum].library[xobjs.userlibs[libnum].number++] = obj;
    checkname(obj);
}

static oparamptr plain_param(char *key, char *value);
static void add_action(xssymbol *sym);

/* Make parameters for all attributes that the symbol has a use for */

static void make_params(xssymbol *sym, xsfile *file)
{
    attrib *attr;
    char *text, *name, *key, *end, prefix[2];
    int i;

    /* The device name is in two parts, with the default of "?" for the	*/
    /* second one, so that a new device gets a number automatically.	*/

    name = get_attrib(sym->templ, "name");
    sym->prefix = (name != NULL && isalpha(*name)) ? *name : 'X';
    prefix[0] = sym->prefix;
    prefix[1] = '\0';
    add_param(sym->obj, KEY_CLASS, prefix);
    add_param(sym->obj, KEY_INDEX, "?");

    /* Everything that is used by the format or shown in the symbol.	*/
    /* The first pass looks at the format.				*/

    for (i = -1; i < file->number; i++) {
	if (i < 0) text = sym->format;
	else if (file->rec[i].type != 'T' || (is_annotation(file->rec + i) &&
			!is_result(sym, file->rec + i))) continue;
	else text = file->rec[i].text;
	if (text == NULL) continue;

	while ((text = strchr(text, '@')) != NULL) {
	    if (text[1] == '@' || text[1] == '#') {
		text += 2;
		continue;
	    }
	    key = strdup(text + 1);
	    for (end = key; isalnum(*end) || *end == '_'; end++);
	    *end = '\0';
	    text += 1 + strlen(key);
	    if (*key != '\0' && strcmp(key, "symname") && strcmp(key, "pinlist") &&
			strcmp(key, "path") && strcmp(key, "tcleval") &&
			param_key(key) != NULL) {
		name = get_attrib(sym->templ, key);
		if (!strcmp(key, "savecurrent"))
		    add_param(sym->obj, key, "");
		else if (name != NULL || i < 0)
		    add_param(sym->obj, param_key(key), (name == NULL) ? "" : name);
	    }
	    free(key);
	}
    }

    /* The rest of the template, except for what only has a meaning to	*/
    /* xschem								*/

    if (sym->netlisted)
	for (attr = sym->templ; attr != NULL; attr = attr->next)
	    if (param_key(attr->key) != NULL)
		add_param(sym->obj, param_key(attr->key), attr->value);

    text = get_attrib(sym->global, "type");
    if ((text != NULL && !strcmp(text, "launcher")) ||
		get_attrib(sym->templ, "tclcommand") != NULL ||
		get_attrib(sym->templ, "url") != NULL)
	add_action(sym);
    if (sym->separate)
	add_param(sym->obj, "action", "xcircuit::xschem::descend %h");

    /* Attributes that refer to others need those, too */

    for (i = 0; i < 2; i++)
	for (attr = sym->templ; attr != NULL; attr = attr->next) {
	    if (param_key(attr->key) == NULL ||
			match_param(sym->obj, param_key(attr->key)) == NULL) continue;
	    for (text = attr->value; (text = strchr(text, '@')) != NULL; ) {
		key = strdup(++text);
		for (end = key; isalnum(*end) || *end == '_'; end++);
		*end = '\0';
		name = get_attrib(sym->templ, key);
		if (name != NULL && param_key(key) != NULL)
		    add_param(sym->obj, param_key(key), name);
		free(key);
	    }
	}
}

/* Some elements do something when they are clicked on, such as a	*/
/* "launcher" symbol.  This is Tcl in "tclcommand", or a file or address */
/* in "url".  xschem only uses those of the instance, not of the symbol.	*/

static Boolean is_command(char *key)
{
    return (!strcmp(key, "tclcommand") || !strcmp(key, "url")) ? TRUE : FALSE;
}

static void add_action(xssymbol *sym)
{
    static char *keys[] = {"tclcommand", "url", "action"};
    oparamptr *last;
    int i;

    for (i = 0; i < 3; i++) {
	if (match_param(sym->obj, keys[i]) != NULL) continue;
	for (last = &sym->obj->params; *last != NULL; last = &(*last)->next);
	*last = plain_param(keys[i], (i == 2) ? "xcircuit::xschem::launch %h" : "");
    }
}

/* Is it one word, which may be a parameter or a pin? */

static Boolean is_word(char *text)
{
    return (*text == '@' && strlen(text) > 1 &&
		strcspn(text, " \t\n[]{}()+-*/") == strlen(text)) ? TRUE : FALSE;
}

/* If the format is in "tcleval(...)" then each command in brackets has	*/
/* to be evaluated.  If it uses the value of a parameter, then it needs	*/
/* to be an expression in the symbol.					*/

static void convert_commands(xssymbol *sym)
{
    char *format = sym->format, *pos, *out, *end, *command, *value, key[20];
    int depth, len, number = 0;

    if (format == NULL || strncmp(format, "tcleval(", 8)) return;
    pos = format + 8;
    if ((end = strrchr(pos, ')')) != NULL) *end = '\0';
    out = strdup("");
    len = 0;

    while (*pos != '\0') {
	command = NULL;
	if (*pos == '[') {
	    for (depth = 0, end = pos; *end != '\0'; end++) {
		if (*end == '[') depth++;
		else if (*end == ']' && --depth == 0) break;
	    }
	    if (*end != '\0') {
		command = (char *)malloc(end - pos + 20);
		sprintf(command, "tcleval(%.*s)", (int)(end - pos + 1), pos);
		pos = end + 1;
	    }
	}
	if (command == NULL) {
	    value = (char *)malloc(2);
	    value[0] = *pos++;
	    value[1] = '\0';
	}
	else
	    value = evaluate(command);

	if (command != NULL && strchr(command, '@') != NULL && !is_word(value)) {
	    free(value);
	    sprintf(key, "xschem_command%d", ++number);
	    add_param(sym->obj, key, command);
	    value = (char *)malloc(strlen(key) + 3);
	    sprintf(value, "@%s\\", key);
	}
	if (command != NULL) free(command);
	out = (char *)realloc(out, len + strlen(value) + 1);
	strcpy(out + len, value);
	len += strlen(value);
	free(value);
    }
    free(sym->format);
    sym->format = out;
}

/* Draw a symbol */

static void make_symbol(xssymbol *sym, xsfile *file, char *dir)
{
    objectptr obj;
    objinstptr inst;
    record *rec;
    labelptr lab;
    float angle;
    char *text, key[20];
    int i, x, y, anchor, count, nexpr = 0;
    int left = 32000, right = -32000, bottom = 32000, top = -32000;

    obj = (objectptr)malloc(sizeof(object));
    initmem(obj);
    snprintf(obj->name, 79, "::%.75s", sym->name);
    obj->schemtype = (sym->class == SYM_NOCONN) ? TRIVIAL : SYMBOL;
    sym->obj = obj;

    if (sym->filename != NULL) {
	obj->params = plain_param(KEY_SYMBOL, sym->ref);
	obj->params->next = plain_param(KEY_FILE, sym->filename);
	if (sym->class == SYM_DEVICE)
	    obj->params->next->next = plain_param(KEY_EXTRA, "");
    }

    /* A symbol without pins is not a component, so it keeps its colors */

    count = draw_graphics(obj, file, 0, 0, FALSE, (sym->npins == 0) ? TRUE : FALSE);

    if (sym->class == SYM_DEVICE) {
	make_params(sym, file);
	convert_commands(sym);

	for (i = 0; i < file->number; i++) {
	    rec = file->rec + i;
	    if (rec->type != 'T' || (is_annotation(rec) && !is_result(sym, rec)))
		continue;
	    angle = place_text(rec, &anchor);
	    lab = xs_label(obj, NORMAL, to_xc(rec->v[0]), to_xc(-rec->v[1]),
			anchor, rec->v[5] * XS_TEXT);
	    lab->rotation = angle;
	    text = get_attrib(rec->attr, "layer");
	    if (sym->npins == 0 && text != NULL) lab->color = layer_color(atoi(text));
	    if (is_result(sym, rec)) {
		oparamptr *last;

		sprintf(key, "xschem_result%d", ++nexpr);
		for (last = &obj->params; *last != NULL; last = &(*last)->next);
		*last = make_new_parameter(key);
		(*last)->type = XC_EXPR;
		(*last)->which = P_SUBSTRING;
		(*last)->parameter.expr = result_expr(sym, rec->text);
		(*last)->next = NULL;
		add_param_ref(&lab->string, key);
		text = get_attrib(rec->attr, "layer");
		if (text != NULL) lab->color = layer_color(atoi(text));
	    }
	    else if (strstr(rec->text, "expr(") != NULL) {
		sprintf(key, "xschem_expr%d", ++nexpr);
		add_param(obj, key, rec->text);
		add_param_ref(&lab->string, key);
	    }
	    else
		add_format(&lab->string, rec->text, sym, FALSE);
	    remove_if_empty(obj, lab);
	    count++;
	}
    }
    else {
	/* The name of the net is put on the page, not in the symbol */
	for (i = 0; i < file->number; i++) {
	    rec = file->rec + i;
	    if (rec->type != 'T' || is_annotation(rec) ||
			strchr(rec->text, '@') != NULL) continue;
	    angle = place_text(rec, &anchor);
	    lab = xs_label(obj, NORMAL, to_xc(rec->v[0]), to_xc(-rec->v[1]),
			anchor, rec->v[5] * XS_TEXT);
	    lab->rotation = angle;
	    add_text(&lab->string, rec->text, FALSE);
	    remove_if_empty(obj, lab);
	    count++;
	}
	if (count == 0) {
	    reset(obj, DESTROY);
	    free(obj);
	    sym->obj = NULL;
	    return;
	}
    }
    UNUSED(dir);

    /* Size of the drawing, not including pins */

    for (i = 0; i < sym->npins; i++) {
	x = to_xc(sym->pin[i].x);
	y = to_xc(-sym->pin[i].y);
	left = min(left, x);
	right = max(right, x);
	bottom = min(bottom, y);
	top = max(top, y);
    }

    if (sym->class == SYM_DEVICE || sym->class == SYM_NOCONN) {
	for (i = 0; i < sym->npins; i++) {
	    x = to_xc(sym->pin[i].x);
	    y = to_xc(-sym->pin[i].y);
	    anchor = pin_anchor(x, y, (left + right) / 2, (top + bottom) / 2,
			right - left, top - bottom);
	    lab = xs_label(obj, LOCAL, x, y, anchor, 0.5);
	    add_part(&lab->string, TEXT_STRING, sym->pin[i].name);
	}

	if (sym->format != NULL && sym->class == SYM_DEVICE) {
	    if (sym->npins == 0) left = right = bottom = 0;
	    text = sym->format + strspn(sym->format, " \t\n");
	    text = strdup(text);
	    for (i = strlen(text); i > 0 && isspace(text[i - 1]); text[--i] = '\0');
	    lab = xs_label(obj, INFO, (left + right) / 2, bottom - 96,
			NOTLEFT | NOTBOTTOM | TOP, 0.5);
	    add_part(&lab->string, TEXT_STRING, "spice:");
	    add_format(&lab->string, text, sym, TRUE);
	    free(text);
	}
    }

    if (comparing) return;
    add_to_library(obj);
    inst = addtoinstlist(user_library(), obj, FALSE);
    calcbbox(inst);
}

/* Check that the objects of the symbols are still there, and forget	*/
/* the ones that are not.						*/

static void check_symbols(void)
{
    xssymbol *sym;
    int i, j;

    for (sym = symbols; sym != NULL; sym = sym->next) {
	if (sym->obj == NULL || sym->key[0] == '\0') continue;
	for (i = 0; i < xobjs.numlibs; i++) {
	    for (j = 0; j < xobjs.userlibs[i].number; j++)
		if (xobjs.userlibs[i].library[j] == sym->obj) break;
	    if (j < xobjs.userlibs[i].number) break;
	}
	if (i == xobjs.numlibs || strstr(sym->obj->name, sym->name) == NULL)
	    sym->key[0] = '\0';
	else if (sym->loaded && (sym->obj->symschem == NULL ||
			is_page(sym->obj->symschem) < 0))
	    sym->loaded = FALSE;
    }
}

/* Get the name of a schematic from the attribute "schematic".  Returns	*/
/* NULL if there is none, or if it depends on something in xschem that	*/
/* does not exist here.							*/

static char *alternate_schematic(attrib *attr, char *name)
{
    xssymbol sym;
    char *value, *text = get_attrib(attr, "schematic");

    if (text == NULL) return NULL;
    memset(&sym, 0, sizeof(xssymbol));
    snprintf(sym.name, 80, "%s", name);
    value = substitute(text, &sym, NULL);
    if (*value != '\0' && strcmp(value, "ignore") && strpbrk(value, "[(") == NULL)
	return value;
    free(value);
    return NULL;
}

/* Is a schematic something of its own, such as a testbench?  In a list	*/
/* of testbenches, each one is often a symbol without pins, which is only */
/* there to open the schematic.  If the schematic has no ports either,	*/
/* then no signal can go in or out.  Only when it uses global nets it may */
/* be a real subcircuit, unless it has its own commands for the simulator. */

static Boolean is_separate(char *filename)
{
    xsfile *file = read_file(filename), *symfile;
    record *rec;
    attrib *attr;
    char *dir, *name, *found, *type, *net;
    int i;
    Boolean has_port = FALSE, has_commands = FALSE, has_global = FALSE;

    if (file == NULL) return FALSE;
    dir = strdup(filename);
    if ((name = strrchr(dir, '/')) != NULL) *name = '\0';

    for (i = 0; i < file->number && !has_port; i++) {
	rec = file->rec + i;
	if (rec->type != 'C') continue;
	symfile = rec->embedded;
	if (symfile == NULL) {
	    name = evaluate(rec->text);
	    found = call_tcl("xcircuit::xschem::find", name, dir);
	    free(name);
	    if (found == NULL) continue;
	    if (strstr(found, ".sch") == NULL) symfile = read_file(found);
	    free(found);
	    if (symfile == NULL) continue;
	}
	attr = parse_attribs(symfile->global);
	type = get_attrib(attr, "type");
	if (type != NULL) {
	    if (!strcmp(type, "ipin") || !strcmp(type, "opin") ||
			!strcmp(type, "iopin"))
		has_port = TRUE;
	    else if (!strcmp(type, "netlist_commands") &&
			!attrib_is(rec->attr, "only_toplevel", "false"))
		has_commands = TRUE;
	    else if (!strcmp(type, "label")) {
		net = get_attrib(rec->attr, "global");
		if (net == NULL) net = get_attrib(attr, "global");
		if (is_true(net)) {
		    net = get_attrib(rec->attr, "lab");
		    if (net == NULL || (strcmp(net, "0") && strcasecmp(net, "gnd")))
			has_global = TRUE;
		}
	    }
	}
	free_attribs(attr);
	if (rec->embedded == NULL) free_file(symfile);
    }
    free(dir);
    free_file(file);
    return (!has_port && (has_commands || !has_global)) ? TRUE : FALSE;
}

/* Find a symbol, or read it if this is the first time it is used.	*/
/* "attr" is the attributes of the instance, which may say that it uses	*/
/* another schematic than other instances of the same symbol.		*/

static xssymbol *get_symbol(char *ref, char *dir, attrib *attr, xsfile *embedded)
{
    xssymbol *sym;
    xsfile *file = embedded;
    char *filename, *key, *value, *type, *alternate, *dot, *subdir, name[80];

    cell_name(name, ref);
    alternate = alternate_schematic(attr, name);

    if (!strncmp(ref, "tcleval(", 8)) {	/* The symbol depends on Tcl */
	value = evaluate(ref);
	sym = get_symbol(value, dir, attr, embedded);
	free(value);
	if (alternate != NULL) free(alternate);
	return sym;
    }

    if (embedded != NULL)
	filename = strdup(ref);
    else {
	filename = call_tcl("xcircuit::xschem::find", ref, dir);
	if (filename == NULL && strrchr(ref, '.') == NULL) {
	    value = (char *)malloc(strlen(ref) + 5);
	    sprintf(value, "%s.sym", ref);
	    filename = call_tcl("xcircuit::xschem::find", value, dir);
	    free(value);
	}
    }
    value = (filename == NULL) ? ref : filename;
    key = (char *)malloc(strlen(value) + ((alternate == NULL) ? 0 :
		strlen(alternate)) + 2);
    sprintf(key, "%s|%s", value, (alternate == NULL) ? "" : alternate);

    /* An instance may also have its own format */

    value = get_attrib(attr, "format");
    if (value != NULL) {
	key = (char *)realloc(key, strlen(key) + strlen(value) + 2);
	strcat(key, "|");
	strcat(key, value);
    }

    for (sym = symbols; sym != NULL; sym = sym->next)
	if (!strcmp(sym->key, key)) break;
    if (sym != NULL) {
	free(key);
	if (filename != NULL) free(filename);
	if (alternate != NULL) free(alternate);
	return sym;
    }

    sym = (xssymbol *)xs_calloc(1, sizeof(xssymbol));
    sym->key = key;
    sym->next = symbols;
    symbols = sym;
    strcpy(sym->name, name);
    sym->ref = strdup(ref);
    if (embedded == NULL && filename != NULL) sym->filename = strdup(filename);

    if (file == NULL && filename != NULL && strstr(filename, ".sch") == NULL)
	file = read_file(filename);
    if (file == NULL) {
	if (!comparing)
	    Fprintf(stderr, "Warning:  xschem symbol \"%s\" was not found\n", ref);
	sym->class = SYM_MISSING;
	if (filename != NULL) free(filename);
	if (alternate != NULL) free(alternate);
	return sym;
    }

    sym->global = parse_attribs(file->global);
    sym->templ = parse_attribs(get_attrib(sym->global, "template"));
    sym->format = get_attrib(attr, "format");
    if (sym->format == NULL) sym->format = get_attrib(sym->global, "format");
    if (sym->format != NULL) sym->format = strdup(sym->format);
    if (sym->format != NULL && strspn(sym->format, " \t\n") == strlen(sym->format)) {
	free(sym->format);
	sym->format = NULL;
    }
    get_pins(sym, file);

    type = evaluate(get_attrib(sym->global, "type"));
    if (type == NULL) type = strdup("");
    sym->probe = (!strcmp(type, "probe") || !strcmp(type, "ngprobe")) ? TRUE : FALSE;
    sym->class = SYM_DEVICE;
    if (!strcmp(type, "ipin") || !strcmp(type, "opin") || !strcmp(type, "iopin"))
	sym->class = SYM_PORT;
    else if (!strcmp(type, "label")) sym->class = SYM_LABEL;
    else if (!strcmp(type, "noconn")) sym->class = SYM_NOCONN;
    else if (!strcmp(type, "netlist_commands")) sym->class = SYM_COMMANDS;
    else if (!strcmp(type, "bus_tap")) sym->class = SYM_TAP;
    else if (!strcmp(type, "launcher") && sym->format != NULL) {
	free(sym->format);		/* Only comments in the netlist */
	sym->format = NULL;
    }
    if (!strcmp(type, "ipin")) sym->dir = 'i';
    else sym->dir = !strcmp(type, "opin") ? 'o' : 'b';
    if ((sym->class == SYM_PORT || sym->class == SYM_LABEL) && sym->npins == 0)
	sym->class = SYM_IGNORE;
    if (sym->class == SYM_TAP && sym->npins != 2) sym->class = SYM_IGNORE;

    /* Is there a schematic for it? */

    sym->definition = evaluate(get_attrib(sym->global, "spice_sym_def"));
    if (sym->definition != NULL && *sym->definition == '\0') {
	free(sym->definition);
	sym->definition = NULL;
    }
    if (!strcmp(type, "subcircuit") && sym->definition == NULL && embedded == NULL &&
		!is_true(get_attrib(sym->global, "spice_primitive")) &&
		!is_true(get_attrib(sym->global, "spice_stop"))) {
	if (alternate != NULL) {
	    cell_name(sym->name, alternate);	/* Without any extension */
	    if ((dot = strrchr(sym->name, '.')) != NULL) *dot = '\0';
	}
	else if (!attrib_is(sym->global, "default_schematic", "ignore")) {
	    alternate = alternate_schematic(sym->global, name);
	    if (alternate == NULL) {
		alternate = strdup(filename);
		dot = strrchr(alternate, '.');
		if (dot != NULL) strcpy(dot, ".sch");
	    }
	}
	if (alternate != NULL) {
	    subdir = strdup(filename);
	    if ((dot = strrchr(subdir, '/')) != NULL) *dot = '\0';
	    sym->schematic = call_tcl("xcircuit::xschem::find", alternate, subdir);

	    /* If there is no such file, then it is another name for the	*/
	    /* subcircuit in the usual one.					*/

	    if (sym->schematic == NULL) {
		value = (char *)malloc(strlen(filename) + 5);
		strcpy(value, filename);
		dot = strrchr(value, '.');
		strcpy((dot != NULL) ? dot : value + strlen(value), ".sch");
		sym->schematic = call_tcl("xcircuit::xschem::find", value, subdir);
		free(value);
	    }
	    free(subdir);
	}
	sym->netlisted = (sym->schematic != NULL) ? TRUE : FALSE;
	if (sym->netlisted && sym->npins == 0 && is_separate(sym->schematic)) {
	    sym->separate = TRUE;
	    if (sym->format != NULL) free(sym->format);
	    sym->format = NULL;
	}
    }

    if (sym->class == SYM_DEVICE || sym->class == SYM_LABEL ||
		sym->class == SYM_NOCONN)
	make_symbol(sym, file, dir);

    if (embedded == NULL) free_file(file);
    free(type);
    if (filename != NULL) free(filename);
    if (alternate != NULL) free(alternate);
    return sym;
}

/*----------------------------------------------------------------------*/
/* Schematics								*/
/*----------------------------------------------------------------------*/

/* Location in a symbol to a location on the page, as used by xschem */

static void instance_point(record *rec, double x, double y, double *rx, double *ry)
{
    double tmp;
    int i;

    if (rec->flip) x = -x;
    for (i = 0; i < (rec->rot & 3); i++) {
	tmp = x;
	x = -y;
	y = tmp;
    }
    *rx = rec->v[0] + x;
    *ry = rec->v[1] + y;
}

/* Text for the netlist, and where to draw it */

typedef struct {
    objectptr page;
    double dx, dy;		/* Added to all coordinates */
    int below;			/* Position for text not shown in xschem */
    int number;			/* Order of info labels */
    char **global;		/* Names of the global nets */
    int nglobals;
    Boolean is_top;
} sheet;

/* Add an info label.  If "x" and "y" are NULL, then put it below the	*/
/* drawing.								*/

static void add_info(sheet *sh, char *prefix, char *text, int *x, int *y,
	double scale)
{
    objectptr page = sh->page;
    labelptr lab;
    char *copy, *ptr;
    int lines = 1;

    text += strspn(text, " \t");
    while (*text == '\n') text += 1 + strspn(text + 1, " \t");
    if (*text == '\0') return;
    copy = strdup(text);
    for (ptr = copy + strlen(copy); ptr > copy && isspace(*(ptr - 1)); *(--ptr) = '\0');
    for (ptr = copy; *ptr != '\0'; ptr++) if (*ptr == '\n') lines++;

    lab = xs_label(page, INFO, (x == NULL) ? 0 : *x, (y == NULL) ? sh->below : *y,
		NOTBOTTOM | TOP, scale);
    set_font(lab, "Courier");
    add_part(&lab->string, TEXT_STRING, prefix);
    add_text(&lab->string, copy, TRUE);
    if (y == NULL) sh->below -= (int)((lines + 1) * 40 * scale);
    free(copy);
}

/* Is a point on a wire? */

static Boolean on_wire(record *rec, double x, double y)
{
    double length = hypot(rec->v[2] - rec->v[0], rec->v[3] - rec->v[1]);
    double sum = hypot(x - rec->v[0], y - rec->v[1]) +
		hypot(x - rec->v[2], y - rec->v[3]);

    return (sum - length < 0.01) ? TRUE : FALSE;
}

/* Number the nets, by finding which wires touch each other.  "net" has	*/
/* one value for each record in the file.  Records other than wires get	*/
/* the value -1.							*/

static int *number_nets(xsfile *file)
{
    int *net = (int *)malloc((file->number + 1) * sizeof(int));
    int *wire = (int *)malloc((file->number + 1) * sizeof(int));
    record *a, *b;
    int i, j, k, old, new, nwires = 0;

    for (i = 0; i < file->number; i++) {
	net[i] = -1;
	if (file->rec[i].type != 'N') continue;
	net[i] = i;
	a = file->rec + i;
	for (j = 0; j < nwires; j++) {
	    if (net[wire[j]] == net[i]) continue;
	    b = file->rec + wire[j];
	    if (on_wire(a, b->v[0], b->v[1]) || on_wire(a, b->v[2], b->v[3]) ||
			on_wire(b, a->v[0], a->v[1]) || on_wire(b, a->v[2], a->v[3])) {
		old = net[i];
		new = net[wire[j]];
		net[i] = new;
		for (k = 0; k < nwires; k++)
		    if (net[wire[k]] == old) net[wire[k]] = new;
	    }
	}
	wire[nwires++] = i;
    }
    free(wire);
    return net;
}

/* Return the number of the net at a point, or -1 if there is no wire */

static int net_at(xsfile *file, int *net, double x, double y)
{
    int i;

    for (i = 0; i < file->number; i++)
	if (net[i] >= 0 && on_wire(file->rec + i, x, y)) return net[i];
    return -1;
}

/* A pin or a label, and the net that it is on */

typedef struct {
    double x, y;
    int net;
    int size;			/* Size of a bus pin, or 0 for a label	*/
    char *name;			/* Name of the net, for a label		*/
} netpin;

/* Find the nets of all pins and labels.  "number" is set to the size of */
/* the list.								*/

static netpin *find_net_pins(xsfile *file, xssymbol **symlist, int *number)
{
    int *net = number_nets(file);
    netpin *pins = NULL, *pin;
    xssymbol *sym;
    record *rec;
    char *name, **bits;
    int i, j;

    *number = 0;
    for (i = 0; i < file->number; i++) {
	rec = file->rec + i;
	if (rec->type != 'C' || (sym = symlist[i]) == NULL) continue;
	if (sym->class != SYM_LABEL && sym->class != SYM_PORT &&
			sym->class != SYM_DEVICE) continue;
	for (j = 0; j < sym->npins; j++) {
	    pins = (netpin *)realloc(pins, (*number + 1) * sizeof(netpin));
	    pin = pins + (*number)++;
	    instance_point(rec, sym->pin[j].x, sym->pin[j].y, &pin->x, &pin->y);
	    pin->net = net_at(file, net, pin->x, pin->y);
	    pin->size = 0;
	    pin->name = NULL;
	    if (sym->class == SYM_DEVICE) {
		bits = expandbundle(sym->pin[j].name, &pin->size);
		freebundle(bits, pin->size);
		name = get_attrib(rec->attr, "name");
		if (name != NULL && strpbrk(name, "[,*") != NULL) pin->size = 1;
	    }
	    else {
		pin->name = get_attrib(rec->attr, "lab");
		break;
	    }
	}
    }
    free(net);
    return pins;
}

/* Is a pin at this point, or on the net that is there? */

static Boolean connected(netpin *pin, double x, double y, int net)
{
    if (net >= 0) return (pin->net == net) ? TRUE : FALSE;
    return (fabs(pin->x - x) < 0.01 && fabs(pin->y - y) < 0.01) ? TRUE : FALSE;
}

/* Find the name of the net at a point */

static char *net_name_at(xsfile *file, netpin *pins, int number, double x, double y)
{
    int *net = number_nets(file);
    int i, netnum = net_at(file, net, x, y);

    free(net);
    for (i = 0; i < number; i++)
	if (pins[i].name != NULL && connected(pins + i, x, y, netnum))
	    return pins[i].name;
    return NULL;
}

/* In xcircuit, a name without brackets on a wire which only connects to */
/* the bus pins of symbols is the name of the whole bus.  In xschem, it	*/
/* is a single wire that connects to every pin of the bus.  Return the	*/
/* size of the smallest bus pin on the net of a label at this point, or	*/
/* 1 if there are any other pins on the net or there are no pins at all. */

static int bus_size_at(netpin *pins, int number, double x, double y)
{
    int i, netnum = -1, size = 0;

    for (i = 0; i < number; i++)
	if (pins[i].size == 0 && connected(pins + i, x, y, -1)) {
	    netnum = pins[i].net;
	    break;
	}
    for (i = 0; i < number; i++) {
	if (pins[i].size == 0 || !connected(pins + i, x, y, netnum)) continue;
	if (pins[i].size == 1) return 1;
	if (size == 0 || pins[i].size < size) size = pins[i].size;
    }
    return max(1, size);
}

/* Put the name of a net at a pin.  "rec" is the instance of the symbol	*/
/* for the label, and "file" is the contents of that symbol, which shows */
/* where the text goes.  A port of the schematic has a circle.		*/

static void draw_net_label(sheet *sh, record *rec, double x, double y, char *name,
	double textx, double texty, int rot, double scale, Boolean circle,
	Boolean global)
{
    static float angle[4] = {180.0, 270.0, 0.0, 90.0};
    objectptr cobj;
    objinstptr *newinst;
    labelptr lab;
    int anchor = 0, side, px = to_xc(x + sh->dx), py = to_xc(-y + sh->dy);
    double cx, cy;

    /* Direction to the center of the text, where "y" goes down */

    instance_point(rec, textx, texty, &cx, &cy);
    cx -= x;
    cy -= y;
    if (rec->rot & 1) rot++;

    if (circle && (cobj = NameToObject("circle", NULL, FALSE)) != NULL) {
	scale = max(scale, 0.7);	/* Smaller text is too close to it */
	if (rot & 1) side = (cy < 0) ? 1 : 3;
	else side = (cx < 0) ? 0 : 2;
	NEW_OBJINST(newinst, sh->page);
	instancedefaults(*newinst, cobj, px, py);
	(*newinst)->rotation = angle[side];
	(*newinst)->color = DEFAULTCOLOR;
	if (side == 0) px -= 16;
	else if (side == 1) py += 16;
	else if (side == 2) px += 16;
	else py -= 16;
    }

    if (rot & 1) {
	/* Reads from the bottom to the top */
	if (cy > 0) anchor |= RIGHT | NOTLEFT;
	if (fabs(cx) < 5) anchor |= NOTBOTTOM;
	else if (cx > 0) anchor |= NOTBOTTOM | TOP;
    }
    else {
	if (cx < 0) anchor |= RIGHT | NOTLEFT;
	if (fabs(cy) < 5) anchor |= NOTBOTTOM;
	else if (cy > 0) anchor |= NOTBOTTOM | TOP;
    }
    lab = xs_label(sh->page, global ? GLOBAL : LOCAL, px, py, anchor, scale);
    if (rot & 1) lab->rotation = 270.0;
    add_part(&lab->string, TEXT_STRING, name);
}

/* Where the text "@lab" of a symbol is.  The position is the center of	*/
/* a line of text that is long enough to show which way it goes.	*/

typedef struct {
    double x, y, scale;
    int rot;
} labelspot;

static void find_label_text(xssymbol *sym, char *dir, xsfile *embedded,
	labelspot *spot)
{
    xsfile *file = embedded;
    record *rec;
    char *filename;
    double along, across, tmp;
    int i, j;

    spot->x = (sym->class == SYM_PORT) ? -20 : 0;
    spot->y = 0;
    spot->rot = 0;
    spot->scale = 0.33;

    if (file == NULL) {
	filename = strdup(sym->key);
	*strchr(filename, '|') = '\0';
	file = read_file(filename);
	free(filename);
	if (file == NULL) return;
    }
    for (i = 0; i < file->number; i++) {
	rec = file->rec + i;
	if (rec->type != 'T' || strcmp(rec->text, "@lab")) continue;
	along = rec->flip ? -40 : 40;
	across = 24.0 * rec->v[5];
	if (attrib_is(rec->attr, "vcenter", "true")) across = 0;
	for (j = 0; j < (rec->rot & 3); j++) {
	    tmp = along;
	    along = -across;
	    across = tmp;
	}
	spot->x = rec->v[0] + along - sym->pin[0].x;
	spot->y = rec->v[1] + across - sym->pin[0].y;
	spot->rot = rec->rot;
	spot->scale = rec->v[5];
	break;
    }
    UNUSED(dir);
    if (embedded == NULL) free_file(file);
}

static Boolean is_global(sheet *sh, char *name)
{
    int i;

    for (i = 0; i < sh->nglobals; i++)
	if (!strcmp(sh->global[i], name)) return TRUE;
    return FALSE;
}

/* Remove the first letter of a device name from each name in a bundle	*/
/* of devices.  It is in a separate parameter.				*/

static char *name_index(char *name)
{
    char *index = (char *)malloc(strlen(name) + 1), *out = index;
    char letter = *name;
    int depth = 0;
    Boolean start = TRUE;

    for (; *name != '\0'; name++) {
	if (start && *name == letter) {
	    start = FALSE;
	    continue;
	}
	start = FALSE;
	if (*name == '[') depth++;
	else if (*name == ']') depth--;
	else if (*name == ',' && depth == 0) start = TRUE;
	*out++ = *name;
    }
    *out = '\0';
    return index;
}

/* Place a symbol, and set its parameters */

static void draw_instance(sheet *sh, record *rec, xssymbol *sym)
{
    objinstptr *newinst, inst;
    oparamptr ops;
    attrib *attr;
    char *name, *value, *key, *ptr, letter[2], *extra = NULL;

    if (sym->obj == NULL) return;
    NEW_OBJINST(newinst, sh->page);
    inst = *newinst;
    instancedefaults(inst, sym->obj, to_xc(rec->v[0] + sh->dx),
		to_xc(-rec->v[1] + sh->dy));
    inst->rotation = 90.0 * (rec->rot & 3);
    inst->scale = rec->flip ? -1.0 : 1.0;
    inst->color = DEFAULTCOLOR;
    if (sym->class != SYM_DEVICE) {
	if (sym->class != SYM_NOCONN) inst->style |= INST_NONETLIST;
	return;
    }
    if (sym->format == NULL || (!sh->is_top &&
		is_true(get_attrib(rec->attr, "only_toplevel"))))
	inst->style |= INST_NONETLIST;

    name = evaluate(get_attrib(rec->attr, "name"));
    if (name == NULL || *name == '\0') {
	if (name != NULL) free(name);
	name = get_attrib(sym->templ, "name");
	name = strdup((name == NULL) ? "" : name);
    }

    for (attr = rec->attr; attr != NULL; attr = attr->next) {
	key = param_key(attr->key);
	if (key == NULL) continue;
	if (!strcmp(key, "savecurrent")) continue;
	if (is_command(key)) {
	    if (*attr->value == '\0') continue;
	    add_action(sym);
	    ops = plain_param(key, attr->value);
	    ops->next = inst->params;
	    inst->params = ops;
	}
	else if (match_param(sym->obj, key) != NULL)
	    add_inst_param(inst, key, attr->value);

	/* xschem only uses this one if it is in the instance */

	if (match_param(sym->obj, key) == NULL || !strcmp(key, "device_model"))
	    add_attrib(&extra, attr->key, attr->value);
    }
    if (extra != NULL) {
	if (match_param(sym->obj, KEY_EXTRA) != NULL) {
	    ops = plain_param(KEY_EXTRA, extra);
	    ops->next = inst->params;
	    inst->params = ops;
	}
	free(extra);
    }

    /* This one adds another line to the netlist */

    value = get_attrib(rec->attr, "savecurrent");
    if (value == NULL) value = get_attrib(sym->templ, "savecurrent");
    if (is_true(value)) {
	value = (char *)malloc(strlen(name) + 16);
	sprintf(value, "\n.save i(%s)", name);
	for (ptr = value; *ptr != '\0'; ptr++) *ptr = tolower(*ptr);
	add_inst_param(inst, "savecurrent", value);
	free(value);
    }

    if (*name != '\0') {
	letter[0] = *name;
	letter[1] = '\0';
	add_inst_param(inst, KEY_CLASS, letter);
	value = name_index(name);
	add_inst_param(inst, KEY_INDEX, value);
	free(value);
    }
    free(name);

    value = evaluate(get_attrib(rec->attr, "spice_ignore"));
    if (value == NULL) value = evaluate(get_attrib(sym->global, "spice_ignore"));
    if (value != NULL) {
	if (is_true(value) || !strcmp(value, "short")) inst->style |= INST_NONETLIST;
	free(value);
    }
}

/* Which way each port goes is not shown in xcircuit.  Remember it, in	*/
/* case the schematic is written as an xschem file again.		*/

typedef struct _portdir {
    objectptr page;
    char *name;
    char dir;
    struct _portdir *next;
} portdir;

static portdir *ports = NULL;

static void save_direction(objectptr page, char *name, char dir)
{
    portdir *port;

    for (port = ports; port != NULL; port = port->next)
	if (port->page == page && !strcmp(port->name, name)) break;
    if (port == NULL) {
	port = (portdir *)malloc(sizeof(portdir));
	port->page = page;
	port->name = strdup(name);
	port->next = ports;
	ports = port;
    }
    port->dir = dir;
}

/* Draw a dot where three or more wires meet */

static void draw_dots(objectptr page, segment *seg, int number)
{
    objectptr dotobj = finddot();
    objinstptr *newinst;
    XPoint *point;
    long cross;
    int i, j, k, count;

    if (dotobj == NULL) return;
    for (i = 0; i < 2 * number; i++) {
	point = &seg[i / 2].p[i % 2];
	for (j = 0; j < i; j++)			/* Seen this one before */
	    if (same_point(&seg[j / 2].p[j % 2], point)) break;
	if (j < i) continue;
	for (count = k = 0; k < number; k++) {
	    XPoint *a = &seg[k].p[0], *b = &seg[k].p[1];
	    if (same_point(a, point) || same_point(b, point)) count++;
	    else if (point->x >= min(a->x, b->x) && point->x <= max(a->x, b->x) &&
			point->y >= min(a->y, b->y) && point->y <= max(a->y, b->y)) {
		cross = (long)(b->x - a->x) * (point->y - a->y) -
			(long)(b->y - a->y) * (point->x - a->x);
		if (cross == 0) count += 2;
	    }
	}
	if (count >= 3) {
	    NEW_OBJINST(newinst, page);
	    instancedefaults(*newinst, dotobj, point->x, point->y);
	    (*newinst)->color = DEFAULTCOLOR;
	}
    }
}

/* Find where to put the origin, so that the drawing fits into the range */
/* of coordinates.  Returns FALSE if it is too big.			*/

static Boolean find_origin(xsfile *file, double *dx, double *dy, int *below)
{
    record *rec;
    double left = 1e9, right = -1e9, top = -1e9, bottom = 1e9, x, y;
    int i, j, n;

    for (i = 0; i < file->number; i++) {
	rec = file->rec + i;
	if (strchr("LBPNTC", rec->type) == NULL) continue;
	n = (rec->type == 'T' || rec->type == 'C') ? 1 : rec->number / 2;
	for (j = 0; j < n; j++) {
	    x = rec->v[2 * j];
	    y = -rec->v[2 * j + 1];
	    left = min(left, x);
	    right = max(right, x);
	    bottom = min(bottom, y);
	    top = max(top, y);
	}
    }
    *dx = *dy = 0;
    *below = 0;
    if (left > right) return TRUE;
    if (max(right - left, top - bottom) * XS_SCALE > 2 * XS_LIMIT) return FALSE;
    if (max(-left, right) * XS_SCALE > XS_LIMIT)
	*dx = -10 * floor((left + right) / 20);
    if (max(-bottom, top) * XS_SCALE > XS_LIMIT)
	*dy = -10 * floor((bottom + top) / 20);
    *below = to_xc(bottom + *dy) - 200;
    return TRUE;
}

/* The line that starts the definition of a subcircuit.  This has pins	*/
/* and parameters in the same order as the call.			*/

static char *subckt_line(xssymbol *sym)
{
    char *line = (char *)malloc(1), *format, *end, *key, **name, *extra, *text;
    attrib *attr;
    int i, j, k, number, len = 0, column = 0;

#define ADD_WORD(word) { \
	int n = strlen(word); \
	line = (char *)realloc(line, len + n + 5); \
	if (column > 0 && column + n > 72) { \
	    strcpy(line + len, "\n+"); \
	    len += 2; \
	    column = 0; \
	} \
	sprintf(line + len, "%s%s", (len > 0) ? " " : "", word); \
	len += strlen(line + len); \
	column += n + 1; \
    }

    ADD_WORD(".subckt");
    ADD_WORD(sym->name);

    extra = get_attrib(sym->global, "extra");
    for (format = sym->format; format != NULL && *format != '\0'; ) {
	if (*format == '\\' && *(format + 1) != '\0') {
	    format += 2;
	    continue;
	}
	if (*format != '@') {
	    format++;
	    continue;
	}
	for (end = format + 1; *end == '@'; end++);
	for (; *end != '\0' && !is_space(*end) && *end != '@' && *end != '%' &&
		*end != '\\'; end++);
	key = strdup(format + 1);
	key[end - format - 1] = '\0';
	format = end;
	if (!strcmp(key, "symname")) {
	    free(key);
	    break;
	}
	if (!strcmp(key, "pinlist") || *key == '@' || *key == '#') {
	    for (i = 0; i < sym->npins; i++) {
		if (sym->pin[i].ignore) continue;
		if (*key == '@' && strcmp(sym->pin[i].name, key + 1)) continue;
		if (*key == '#' && atoi(key + 1) != i &&
				strcmp(sym->pin[i].name, key + 1)) continue;
		for (j = 0; j < i; j++)
		    if (!strcmp(sym->pin[i].name, sym->pin[j].name)) break;
		if (j < i) continue;
		name = expandbundle(sym->pin[i].name, &number);
		for (k = 0; k < number; k++) ADD_WORD(name[k]);
		freebundle(name, number);
	    }
	}
	else if (strcmp(key, "name") && strcmp(key, "spiceprefix") &&
			(*end == '\0' || is_space(*end) || *end == '@'))
	    ADD_WORD(key);
	free(key);
    }

    for (attr = sym->templ; attr != NULL; attr = attr->next) {
	if (!strcmp(attr->key, "name") || !strcmp(attr->key, "spiceprefix")) continue;
	if (!strcmp(attr->key, "m")) continue;	/* SPICE has this for any call */
	if (extra != NULL && strstr(extra, attr->key) != NULL) continue;
	text = (char *)malloc(strlen(attr->key) + strlen(attr->value) + 2);
	sprintf(text, "%s=%s", attr->key, attr->value);
	ADD_WORD(text);
	free(text);
    }
    return line;
}

/* Text of the netlist commands that is in an instance */

static void draw_commands(sheet *sh, record *rec, xssymbol *sym)
{
    char prefix[20], *format, *text, *place, *shown;
    int x, y;
    Boolean visible;

    format = get_attrib(rec->attr, "format");
    if (format == NULL) format = sym->format;
    if (format == NULL) format = "@value";
    text = substitute(format, sym, rec->attr);

    /* This word is also replaced in the text itself, if it uses Tcl */

    while (strstr(format, "tcleval(") != NULL &&
		(place = strstr(text, "@schname")) != NULL) {
	char *name = evaluate(
		"tcleval([file rootname [file tail [xschem get schname]]])");
	char *rest = place + 8;

	if (*rest == '\\') rest++;
	*place = '\0';
	shown = (char *)malloc(strlen(text) + strlen(name) + strlen(rest) + 1);
	sprintf(shown, "%s%s%s", text, name, rest);
	free(name);
	free(text);
	text = shown;
    }
    x = to_xc(rec->v[0] + sh->dx);
    y = to_xc(-rec->v[1] + sh->dy);

    /* Text is not meant for the netlist if it is disabled, or if it is	*/
    /* only for the top level of a circuit.				*/

    shown = evaluate(get_attrib(rec->attr, "spice_ignore"));
    if ((is_true(get_attrib(rec->attr, "only_toplevel")) && !sh->is_top) ||
		is_true(shown)) {
	labelptr lab = xs_label(sh->page, NORMAL, x, y, NOTBOTTOM | TOP, 0.4);
	set_font(lab, "Courier");
	add_text(&lab->string, text, FALSE);
	remove_if_empty(sh->page, lab);
    }
    else {
	place = get_attrib(rec->attr, "place");
	if (place == NULL) place = get_attrib(sym->global, "place");
	if (place != NULL && !strcmp(place, "header")) strcpy(prefix, "spice@:");
	else if (place != NULL && !strcmp(place, "end"))
	    sprintf(prefix, "spice-%d:", ++sh->number);
	else
	    sprintf(prefix, "spice%d:", ++sh->number);

	/* If xschem does not show the text, then there may not be any	*/
	/* room for it where the symbol is.				*/

	visible = (strstr(sym->name, "shown") != NULL &&
			strstr(sym->name, "not_shown") == NULL) ? TRUE : FALSE;
	add_info(sh, prefix, text, visible ? &x : NULL, visible ? &y : NULL, 0.45);
    }
    if (shown != NULL) free(shown);
    free(text);
}

static void add_name(char ***list, int *number, char *name)
{
    int i;

    for (i = 0; i < *number; i++)
	if (!strcmp((*list)[i], name)) return;
    *list = (char **)realloc(*list, (*number + 1) * sizeof(char *));
    (*list)[(*number)++] = strdup(name);
}

/* Draw the schematic in "file" on a page.  If "parent" is not NULL then */
/* it is the symbol that this is the schematic of.			*/

/* Add the global nets of a schematic and its subcircuits to a list	*/

static void find_globals(xssymbol *sym, char ***list, int *number)
{
    int i;

    if (sym->visited) return;
    sym->visited = TRUE;
    for (i = 0; i < sym->nglobals; i++) add_name(list, number, sym->globalnet[i]);
    for (i = 0; i < sym->nuses; i++)
	if (!sym->uses[i]->separate) find_globals(sym->uses[i], list, number);
}

static void free_names(char ***list, int *number)
{
    while (*number > 0) free((*list)[--(*number)]);
    if (*list != NULL) free(*list);
    *list = NULL;
}

/* "info" gets the names of the global nets, and the subcircuits.  It is */
/* also the symbol, unless this is the schematic that the user has asked */
/* for.									*/

static Boolean draw_schematic(objectptr page, xsfile *file, char *filename,
	xssymbol *parent, xssymbol *info)
{
    sheet sh;
    record *rec;
    xssymbol *sym, **symlist;
    segment *seg;
    labelptr lab;
    labelspot spot;
    char *dir, *text, *name, *value, **models = NULL;
    double x, y, px, py;
    float angle;
    int i, j, anchor, nseg = 0, nmodels = 0, npins = 0;
    netpin *pins;
    Boolean has_bus = FALSE;

    memset(&sh, 0, sizeof(sheet));
    sh.page = page;
    if (parent != NULL && parent->separate) parent = NULL;
    sh.is_top = (parent == NULL) ? TRUE : FALSE;
    free_names(&info->globalnet, &info->nglobals);
    info->nuses = 0;
    info->uses = (xssymbol **)realloc(info->uses,
		(file->number + 1) * sizeof(xssymbol *));
    sh.number = 1;
    if (!find_origin(file, &sh.dx, &sh.dy, &sh.below)) {
	Wprintf("Schematic %s is too large for a page.", filename);
	return FALSE;
    }

    dir = strdup(filename);
    if ((text = strrchr(dir, '/')) != NULL) *text = '\0';
    else strcpy(dir, ".");

    free(call_tcl("xcircuit::xschem::schematic", filename, NULL));
    symlist = (xssymbol **)xs_calloc(file->number + 1, sizeof(xssymbol *));
    for (i = 0; i < file->number; i++) {
	rec = file->rec + i;
	if (rec->type != 'C') continue;
	sym = symlist[i] = get_symbol(rec->text, dir, rec->attr, rec->embedded);
	if (sym->class == SYM_MISSING) num_missing++;
	if (sym->netlisted) info->uses[info->nuses++] = sym;
	for (j = 0; j < sym->npins; j++)
	    if (strpbrk(sym->pin[j].name, "[,*") != NULL) has_bus = TRUE;
	if (sym->class == SYM_TAP) has_bus = TRUE;
	if (sym->class == SYM_LABEL && (is_true(get_attrib(rec->attr, "global")) ||
		(get_attrib(rec->attr, "global") == NULL &&
		is_true(get_attrib(sym->global, "global"))))) {
	    name = get_attrib(rec->attr, "lab");
	    if (name == NULL) name = get_attrib(sym->templ, "lab");
	    if (name != NULL && *name != '\0') {
		value = evaluate(name);
		add_name(&sh.global, &sh.nglobals, value);
		if (strcmp(value, "0")) add_name(&info->globalnet, &info->nglobals, value);
		free(value);
	    }
	}
    }

    draw_graphics(sh.page, file, sh.dx, sh.dy, TRUE, TRUE);

    /* Text */

    for (i = 0; i < file->number; i++) {
	rec = file->rec + i;
	if (rec->type != 'T' || is_annotation(rec)) continue;
	angle = place_text(rec, &anchor);
	lab = xs_label(sh.page, NORMAL, to_xc(rec->v[0] + sh.dx),
		to_xc(-rec->v[1] + sh.dy), anchor, rec->v[5] * XS_TEXT);
	lab->rotation = angle;
	name = get_attrib(rec->attr, "layer");
	if (name != NULL) lab->color = layer_color(atoi(name));
	name = get_attrib(rec->attr, "font");
	if (name != NULL && !strncmp(name, "Mono", 4)) set_font(lab, "Courier");
	add_text(&lab->string, rec->text, FALSE);
	remove_if_empty(sh.page, lab);
    }

    /* Wires.  If the pins of a symbol are to be shorted together, then	*/
    /* add wires between them.						*/

    seg = (segment *)malloc((file->number + 1) * sizeof(segment));
    for (i = 0; i < file->number; i++) {
	rec = file->rec + i;
	if (rec->type != 'N') continue;
	seg[nseg].p[0].x = to_xc(rec->v[0] + sh.dx);
	seg[nseg].p[0].y = to_xc(-rec->v[1] + sh.dy);
	seg[nseg].p[1].x = to_xc(rec->v[2] + sh.dx);
	seg[nseg].p[1].y = to_xc(-rec->v[3] + sh.dy);
	seg[nseg].layer = 0;
	seg[nseg].width = attrib_is(rec->attr, "bus", "true") ? 3.0 : 1.0;
	seg[nseg].style = UNCLOSED;
	seg[nseg].used = FALSE;
	if (!same_point(&seg[nseg].p[0], &seg[nseg].p[1])) nseg++;
    }
    draw_dots(sh.page, seg, nseg);
    draw_segments(sh.page, seg, nseg, FALSE, FALSE);
    free(seg);

    /* Symbols and net names */

    pins = has_bus ? find_net_pins(file, symlist, &npins) : NULL;

    for (i = 0; i < file->number; i++) {
	if ((sym = symlist[i]) == NULL) continue;
	rec = file->rec + i;

	switch (sym->class) {
	    case SYM_DEVICE:
		draw_instance(&sh, rec, sym);
		value = evaluate(get_attrib(rec->attr, "spice_ignore"));
		if (value == NULL)
		    value = evaluate(get_attrib(sym->global, "spice_ignore"));
		if (value != NULL && !strcmp(value, "short")) {
		    num_shorted++;
		    for (j = 0; j < sym->npins; j++) {
			XPoint ends[2];
			instance_point(rec, sym->pin[j].x, sym->pin[j].y, &px, &py);
			ends[1].x = to_xc(px + sh.dx);
			ends[1].y = to_xc(-py + sh.dy);
			if (j > 0) xs_polygon(sh.page, ends, 2, UNCLOSED, 1.0,
				layer_color(PIN_LAYER), FALSE);
			ends[0] = ends[1];
		    }
		}
		if (value != NULL) free(value);

		text = get_attrib(rec->attr, "device_model");
		if (text == NULL || *text == '\0')
		    text = get_attrib(sym->global, "device_model");
		if (text != NULL) {
		    value = substitute(text, sym, rec->attr);
		    j = nmodels;
		    add_name(&models, &nmodels, value);
		    if (nmodels > j) {
			char prefix[20];
			sprintf(prefix, "spice%d:", ++sh.number);
			add_info(&sh, prefix, value, NULL, NULL, 0.45);
		    }
		    free(value);
		}
		break;

	    case SYM_LABEL: case SYM_PORT:
		draw_instance(&sh, rec, sym);
		name = get_attrib(rec->attr, "lab");
		if (name == NULL) name = get_attrib(sym->templ, "lab");
		if (name == NULL || *name == '\0') break;
		value = evaluate(name);
		if (sym->class == SYM_PORT && !comparing)
		    save_direction(sh.page, value, sym->dir);
		find_label_text(sym, dir, rec->embedded, &spot);
		instance_point(rec, sym->pin[0].x, sym->pin[0].y, &x, &y);
		if (has_bus && strpbrk(value, "[,*") == NULL &&
			!is_global(&sh, value) &&
			(j = bus_size_at(pins, npins, x, y)) > 1) {
		    text = (char *)malloc(strlen(value) + 12);
		    sprintf(text, "%d*%s", j, value);
		    free(value);
		    value = text;
		}
		draw_net_label(&sh, rec, x, y, value,
			spot.x + sym->pin[0].x, spot.y + sym->pin[0].y,
			spot.rot, spot.scale * XS_TEXT,
			(sym->class == SYM_PORT) ? TRUE : FALSE,
			is_global(&sh, value));
		free(value);
		break;

	    case SYM_TAP:
		/* Pins are the wire and the bus, in that order.  The	*/
		/* name of the wire is that of the bus with other	*/
		/* numbers in the brackets.				*/

		instance_point(rec, sym->pin[1].x, sym->pin[1].y, &x, &y);
		instance_point(rec, sym->pin[0].x, sym->pin[0].y, &px, &py);
		xs_polygon(sh.page, (XPoint []){{to_xc(x + sh.dx), to_xc(-y + sh.dy)},
			{to_xc(px + sh.dx), to_xc(-py + sh.dy)}}, 2, UNCLOSED, 1.0,
			DEFAULTCOLOR, TRUE);
		value = net_name_at(file, pins, npins, x, y);
		name = get_attrib(rec->attr, "lab");
		if (name == NULL) name = get_attrib(sym->templ, "lab");
		if (name == NULL) break;
		if (value == NULL) break;
		text = (char *)malloc(strlen(name) + strlen(value) + 1);
		strcpy(text, value);
		if (strchr(text, '[') != NULL) *strchr(text, '[') = '\0';
		strcat(text, name);
		draw_net_label(&sh, rec, px, py, text, sym->pin[0].x + 40,
			sym->pin[0].y, 0, 0.27 * XS_TEXT, FALSE, FALSE);
		free(text);
		break;

	    case SYM_NOCONN:

		/* This says that a pin is meant to be open, which has	*/
		/* no use in xcircuit.  But if it is on an array or a	*/
		/* bus and is not an array itself, then it connects all	*/
		/* of the pins to a single wire.			*/

		name = get_attrib(rec->attr, "name");
		if (name != NULL) {
		    char **names = expandbundle(name, &j);
		    freebundle(names, j);
		    if (j > 1) break;
		}
		draw_instance(&sh, rec, sym);
		break;

	    case SYM_COMMANDS:
		draw_commands(&sh, rec, sym);
		break;
	}
    }

    if (pins != NULL) free(pins);

    if (file->spice != NULL) {
	char prefix[20];
	sprintf(prefix, "spice%d:", ++sh.number);
	add_info(&sh, prefix, file->spice, NULL, NULL, 0.45);
    }

    /* Text for symbols that are defined by something other than a schematic */

    for (i = 0; i < file->number; i++) {
	if ((sym = symlist[i]) == NULL || sym->definition == NULL) continue;
	j = nmodels;
	add_name(&models, &nmodels, sym->definition);
	if (nmodels > j) {
	    char prefix[20];
	    sprintf(prefix, "spice%d:", ++sh.number);
	    add_info(&sh, prefix, sym->definition, NULL, NULL, 0.45);
	}
    }

    if (parent != NULL) {
	text = subckt_line(parent);
	add_info(&sh, "spice1:", text, NULL, NULL, 0.45);
	add_info(&sh, "spice-1:", ".ends", NULL, NULL, 0.45);
	free(text);
    }

    while (nmodels > 0) free(models[--nmodels]);
    if (models != NULL) free(models);
    while (sh.nglobals > 0) free(sh.global[--sh.nglobals]);
    if (sh.global != NULL) free(sh.global);
    free(symlist);
    free(dir);
    return TRUE;
}

/* Go to the first blank page, or make a new one.  Page "reserved" is	*/
/* left alone.								*/

void go_to_blank_page(int reserved)
{
    objectptr pageobj;
    int i;

    for (i = 0; i < xobjs.pages; i++) {
	if (i == reserved) continue;
	if (xobjs.pagelist[i]->pageinst == NULL) break;
	pageobj = xobjs.pagelist[i]->pageinst->thisobject;
	if (pageobj->parts == 0 && pageobj->symschem == NULL) break;
    }
    newpage((short)((i < xobjs.pages) ? i : 255));
}

static void finish_page(char *name)
{
    if (name != NULL) {
	snprintf(topobject->name, 79, "%.75s", name);
	while (checkpagename(topobject) < 0);
    }
    renamepage(areawin->page);
    calcbbox(areawin->topinstance);
    centerview(areawin->topinstance);
    incr_changes(topobject);
}

/*----------------------------------------------------------------------*/
/* Read an xschem schematic, and the schematics of all of its		*/
/* subcircuits, or a single symbol.  Returns FALSE if the file could not */
/* be read.								*/
/*----------------------------------------------------------------------*/

static Boolean import_file(char *filename)
{
    xsfile *file;
    xssymbol *sym, top, **pagesym = NULL;
    objinstptr *newinst;
    char *path, name[80], *dir;
    short *pages = NULL;
    int startpage = areawin->page, i, n;
    Boolean is_symbol, result = TRUE;

    path = strdup(filename);
    if (strlen(path) < STRSIZE) {	/* Home directory and variables */
	path = (char *)realloc(path, STRSIZE);
	xc_tilde_expand(path, STRSIZE - 1);
	while (xc_variable_expand(path, STRSIZE - 1));
    }

    num_graphs = num_images = num_missing = num_shorted = num_pages = 0;
    free(call_tcl("xcircuit::xschem::start", path, NULL));
    check_symbols();

    is_symbol = (strlen(path) > 4 && !strcmp(path + strlen(path) - 4, ".sym")) ?
		TRUE : FALSE;

    file = read_file(path);
    if (file != NULL && !file->has_version && !is_symbol) {
	free_file(file);
	file = NULL;
    }
    if (file == NULL) {
	Wprintf("File \"%s\" is not an xschem file, or can't be read.", path);
	free(path);
	return FALSE;
    }
    areawin->buschar = '[';
    cell_name(name, path);

    if (is_symbol) {
	free_file(file);
	dir = call_tcl("file", "dirname", path);
	sym = get_symbol(path, dir, NULL, NULL);
	if (dir != NULL) free(dir);
	if (sym->obj != NULL) {
	    NEW_OBJINST(newinst, topobject);
	    instancedefaults(*newinst, sym->obj, 0, 0);
	    calcbboxinst(*newinst);
	    finish_page(NULL);
	    composelib(LIBRARY + user_library());
	}
	else
	    Wprintf("Symbol %s has nothing to draw.", name);
	free(path);
	return TRUE;
    }

    if (topobject->parts > 0 || topobject->symschem != NULL) {
	go_to_blank_page(-1);
	startpage = areawin->page;
    }

    memset(&top, 0, sizeof(xssymbol));
    if (draw_schematic(topobject, file, path, NULL, &top)) {
	finish_page(name);
	pages = (short *)malloc(sizeof(short));
	pagesym = (xssymbol **)malloc(sizeof(xssymbol *));
	pagesym[num_pages] = &top;
	pages[num_pages++] = startpage;

	/* Subcircuits.  Each may add more symbols to the list. */

	while (1) {
	    xsfile *subfile;

	    for (sym = symbols; sym != NULL; sym = sym->next)
		if (sym->key[0] != '\0' && sym->netlisted && !sym->loaded &&
				sym->obj != NULL) break;
	    if (sym == NULL) break;
	    sym->loaded = TRUE;
	    if ((subfile = read_file(sym->schematic)) == NULL) continue;
	    go_to_blank_page(startpage);
	    if (draw_schematic(topobject, subfile, sym->schematic, sym, sym)) {
		schemassoc(topobject, sym->obj);
		finish_page(NULL);
		pages = (short *)realloc(pages, (num_pages + 1) * sizeof(short));
		pagesym = (xssymbol **)realloc(pagesym,
			(num_pages + 1) * sizeof(xssymbol *));
		pagesym[num_pages] = sym;
		pages[num_pages++] = areawin->page;
	    }
	    free_file(subfile);
	}

	/* Each schematic that can be simulated needs a list of the global	*/
	/* nets, in itself and in all of its subcircuits.			*/

	for (n = 0; n < num_pages; n++) {
	    sheet sh;
	    char *text, **globals = NULL;
	    int len = 0, num_globals = 0;

	    if (n > 0 && !pagesym[n]->separate) continue;
	    for (sym = symbols; sym != NULL; sym = sym->next) sym->visited = FALSE;
	    find_globals(pagesym[n], &globals, &num_globals);
	    if (num_globals == 0) continue;
	    newpage(pages[n]);
	    memset(&sh, 0, sizeof(sheet));
	    sh.page = topobject;
	    sh.below = topobject->bbox.lowerleft.y - 64;
	    for (i = 0; i < num_globals; i++) len += strlen(globals[i]) + 9;
	    text = (char *)malloc(len + 1);
	    for (*text = '\0', i = 0; i < num_globals; i++)
		sprintf(text + strlen(text), "%s.GLOBAL %s", (i > 0) ? "\n" : "",
			globals[i]);
	    add_info(&sh, "spice@:", text, NULL, NULL, 0.45);
	    free(text);
	    free_names(&globals, &num_globals);
	    finish_page(NULL);
	}
	newpage(startpage);
    }
    else
	result = FALSE;
    free_names(&top.globalnet, &top.nglobals);
    if (top.uses != NULL) free(top.uses);
    if (pagesym != NULL) free(pagesym);

    /* More than one page can't be saved as an encapsulated drawing, so	*/
    /* scale each one to fit the paper.					*/

    for (i = 0; i < num_pages && num_pages > 1; i++) {
	newpage(pages[i]);
	xobjs.pagelist[pages[i]]->pmode = 3;
	autoscale(pages[i]);
    }
    if (num_pages > 1) newpage(startpage);
    if (pages != NULL) free(pages);
    composelib(LIBRARY + user_library());

    if (num_graphs > 0)
	Fprintf(stdout, "Left out %d waveform graph%s.\n", num_graphs,
		(num_graphs > 1) ? "s" : "");
    if (num_images > 0)
	Fprintf(stdout, "Left out %d image%s that could not be read.\n", num_images,
		(num_images > 1) ? "s" : "");
    if (num_missing > 0)
	Fprintf(stdout, "Left out %d symbol%s that could not be found.\n",
		num_missing, (num_missing > 1) ? "s" : "");
    if (result)
	Wprintf("Read xschem schematic %s, %d page%s.", name, num_pages,
		(num_pages == 1) ? "" : "s");
    free_file(file);
    free(path);
    return result;
}

/* Do not draw each page while reading, or save a backup of what is only	*/
/* half finished.							*/

Boolean importxschem(char *filename)
{
    signed char suspend = xobjs.suspend;
    Boolean result;

    if (suspend < 0) xobjs.suspend = 0;
    free(call_tcl("xcircuit::xschem::setreading", "1", NULL));
    result = import_file(filename);
    free(call_tcl("xcircuit::xschem::setreading", "0", NULL));
    if (suspend < 0) {
	xobjs.suspend = -1;
	drawarea(NULL, NULL, NULL);
    }
    return result;
}

/*----------------------------------------------------------------------*/
/* Write a schematic for xschem						*/
/*									*/
/* A page becomes a ".sch" file.  A symbol that was read from xschem and */
/* has not been changed is used again.  Otherwise, a ".sym" file is	*/
/* written next to the schematic.  Anything that has no use in a circuit */
/* is drawn on the page itself, because it can have any angle or scale	*/
/* that way.								*/
/*----------------------------------------------------------------------*/

/* A string that grows as needed */

typedef struct {
    char *text;
    int len, size;
} textbuf;

static void put_text(textbuf *buf, char *text, int len)
{
    if (len < 0) len = strlen(text);
    if (buf->len + len + 1 > buf->size) {
	buf->size = 2 * (buf->len + len) + 64;
	buf->text = (char *)realloc(buf->text, buf->size);
    }
    memcpy(buf->text + buf->len, text, len);
    buf->len += len;
    buf->text[buf->len] = '\0';
}

/* The string becomes the property of the caller */

static char *take_text(textbuf *buf)
{
    char *text = (buf->text == NULL) ? strdup("") : buf->text;

    memset(buf, 0, sizeof(textbuf));
    return text;
}

/* Location on an object to location on the page, as in UPreMultCTM() */

typedef struct {
    double a, b, c, d, e, f;
} affine;

static affine place_object(affine *m, XPoint position, double scale, double angle)
{
    double sine = sin(angle * RADFAC), cosine = cos(angle * RADFAC);
    double size = fabs(scale);
    affine new;

    new.a = m->a * scale * cosine - m->b * scale * sine;
    new.b = m->a * size * sine + m->b * size * cosine;
    new.c = m->a * position.x + m->b * position.y + m->c;
    new.d = m->d * scale * cosine - m->e * scale * sine;
    new.e = m->d * size * sine + m->e * size * cosine;
    new.f = m->d * position.x + m->e * position.y + m->f;
    return new;
}

/* The opposite of to_xc().  Coordinates in xschem are nearly always	*/
/* integers, and those give back the original value.			*/

static double from_xc(double value)
{
    double whole;

    value = floor(value + 0.5);
    whole = floor(value / XS_SCALE + 0.5);
    return (lround(whole * XS_SCALE) == lround(value)) ? whole : value / XS_SCALE;
}

static void xs_point(affine *m, double x, double y, double *rx, double *ry)
{
    *rx = from_xc(m->a * x + m->b * y + m->c);
    *ry = -from_xc(m->d * x + m->e * y + m->f);
    if (*ry == 0) *ry = 0;		/* Not "-0" */
}

/* A symbol that is used by the drawing */

typedef struct _symref {
    objectptr obj;
    double scale;
    char *variant;		/* Numeric parameters which change it	*/
    char *format;		/* Format, if it belongs to an instance	*/
    char *ref;			/* Name to use in the schematic		*/
    char name[80];		/* Name of the files, if any		*/
    xssymbol *sym;		/* Original symbol, or NULL		*/
    Boolean copied;		/* The symbol is in the same directory	*/
    Boolean write_sch;		/* Its schematic has to be written	*/
    Boolean written;
    struct _symref *next;
} symref;

/* A port which has not been written yet */

typedef struct {
    char *name;
    char dir;
    double x, y, dx, dy;
} portplace;

/* What is being written */

typedef struct {
    FILE *fp;
    char *dir;			/* Directory of the file		*/
    symref *refs;
    char **names;		/* Device names used in this schematic	*/
    int number;
    char **ports;		/* Names of the ports in this schematic	*/
    int nports;
    portplace *places;		/* Ports to write at the end		*/
    int nplaces;
    objectptr page;		/* The schematic that is written	*/
    Boolean keep_order;		/* Ports are in the right order		*/
    int code, labels;		/* For the names of these symbols	*/
    int nrotated, nscaled, nimages, nsheets, nsymbols;
} outfile;

static symref *find_ref(outfile *, objinstptr);

/*----------------------------------------------------------------------*/
/* Text and parameters							*/
/*----------------------------------------------------------------------*/

/* Write a string in braces */

static void write_braces(FILE *fp, char *text)
{
    fputc('{', fp);
    for (; text != NULL && *text != '\0'; text++) {
	if (*text == '\\' || *text == '{' || *text == '}') fputc('\\', fp);
	fputc(*text, fp);
    }
    fputc('}', fp);
}

/* Characters that are not ASCII are written in UTF-8.  Those in the	*/
/* symbol font are written as the name of the letter.			*/

static void put_char(textbuf *buf, u_char c, Boolean is_symbol)
{
    static char *greek[] = {"Alpha", "Beta", "Chi", "Delta", "Epsilon", "Phi",
	"Gamma", "Eta", "Iota", "theta", "Kappa", "Lambda", "Mu", "Nu", "Omicron",
	"Pi", "Theta", "Rho", "Sigma", "Tau", "Upsilon", "sigma", "Omega", "Xi",
	"Psi", "Zeta"};
    char text[12];

    if (is_symbol && isalpha(c) && c < 128) {
	/* Units are the most common use of these two */
	if (c == 'm') strcpy(text, "u");
	else if (c == 'W') strcpy(text, "Ohm");
	else {
	    strcpy(text, greek[toupper(c) - 'A']);
	    if (islower(c)) *text = tolower(*text);
	}
    }
    else if (c < 128) sprintf(text, "%c", c);
    else if (is_symbol) strcpy(text, "?");
    else sprintf(text, "%c%c", 0xc0 | (c >> 6), 0x80 | (c & 0x3f));
    put_text(buf, text, -1);
}

/* Get plain text from a string.  For a drawing, "inst" gives the values */
/* of the parameters.  If "keys" is TRUE then put in "@{name}" for each	*/
/* parameter instead.							*/

static void string_text(textbuf *buf, stringpart *string, objinstptr inst,
	Boolean keys)
{
    stringpart *part = string;
    char *text;
    Boolean is_symbol = FALSE;

    while (part != NULL) {
	switch (part->type) {
	    case TEXT_STRING:
		for (text = part->data.string; text != NULL && *text != '\0'; text++)
		    put_char(buf, (u_char)*text, is_symbol);
		break;
	    case FONT_NAME:
		is_symbol = (part->data.font < fontcount &&
			!strcmp(fonts[part->data.font].family, "Symbol")) ? TRUE : FALSE;
		break;
	    case SUBSCRIPT: case SUPERSCRIPT:
		if (part->nextpart == NULL || part->nextpart->type != TEXT_STRING ||
			part->nextpart->data.string == NULL ||
			*part->nextpart->data.string != areawin->buschar)
		    put_text(buf, (part->type == SUBSCRIPT) ? "_" : "^", 1);
		break;
	    case RETURN:
		put_text(buf, "\n", 1);
		break;
	    case TABFORWARD:
		put_text(buf, " ", 1);
		break;
	    case PARAM_START:
		if (keys) {
		    put_text(buf, "@{", 2);
		    put_text(buf, part->data.string, -1);
		    put_text(buf, "}", 1);
		}
		break;
	}
	part = keys ? part->nextpart : nextstringpart(part, inst);
    }
}

static char *plain_text(stringpart *string, objinstptr inst, Boolean keys)
{
    textbuf buf;

    memset(&buf, 0, sizeof(textbuf));
    string_text(&buf, string, inst, keys);
    return take_text(&buf);
}

/* The value of a parameter as text */

static char *param_text(objinstptr inst, oparamptr ops)
{
    char *text;

    switch (ops->type) {
	case XC_STRING:
	    return plain_text(unlinkparam(ops->parameter.string), inst, FALSE);
	case XC_EXPR:
	    text = evaluate_expr(inst->thisobject, ops, inst);
	    return (text == NULL) ? strdup("") : text;
    }
    text = (char *)malloc(30);
    if (ops->type == XC_INT) sprintf(text, "%d", ops->parameter.ivalue);
    else sprintf(text, "%g", ops->parameter.fvalue);
    return text;
}

/* The value of a parameter of a symbol that was made from an xschem	*/
/* symbol.  An expression is returned as it was in the xschem file.	*/

static char *original_text(objinstptr inst, char *key)
{
    oparamptr def = match_param(inst->thisobject, key);
    oparamptr ops = match_instance_param(inst, key);
    char *text, *start = "xcircuit::xsexpr {";

    if (def == NULL) return NULL;
    if (ops == NULL) ops = def;
    else if (def->type == XC_EXPR && ops->type == XC_STRING)
	ops = def;		/* This is only the last result */

    if (ops->type == XC_EXPR && !strncmp(ops->parameter.expr, start, strlen(start))) {
	text = strdup(ops->parameter.expr + strlen(start));
	if (*text != '\0') text[strlen(text) - 1] = '\0';
	return text;
    }
    return param_text(inst, ops);
}

static char *object_param(objectptr obj, char *key)
{
    oparamptr ops = match_param(obj, key);

    if (ops == NULL || ops->type != XC_STRING) return NULL;
    return plain_text(unlinkparam(ops->parameter.string), NULL, TRUE);
}

/* Name of an object without the name of its library */

static char *bare_name(objectptr obj)
{
    char *name = strstr(obj->name, "::");

    return (name == NULL) ? obj->name : name + 2;
}

/* If this is a label for the SPICE netlist, return the text after the	*/
/* colon.  "order" is set to its place in the netlist, where 0 is the	*/
/* start of the file.							*/

static char *spice_text(labelptr lab, char *text, int *order)
{
    char *end;

    if (lab->pin != INFO || strncmp(text, "spice", 5)) return NULL;
    text += 5;
    *order = 1;
    if (*text == '@') {
	*order = 0;
	for (text++; isdigit(*text); text++);
    }
    else if (*text == '-' || isdigit(*text)) {
	*order = strtol(text, &end, 10);
	text = end;
    }
    return (*text == ':') ? text + 1 : NULL;
}

/* Text for the start of the netlist.  "%F" and a file name puts in the	*/
/* contents of the file, for which there is ".include" in SPICE.	*/
/* Otherwise, a percent sign is doubled.  Returns an allocated string.	*/

static char *header_text(char *text)
{
    char *result, *out, *file, name[STRSIZE];

    if ((file = strstr(text, "%F")) != NULL || (file = strstr(text, "%f")) != NULL) {
	file += 2 + strspn(file + 2, " \"");
	snprintf(name, STRSIZE, "%.*s", (int)strcspn(file, " \"\n"), file);
	xc_tilde_expand(name, STRSIZE - 1);
	while (xc_variable_expand(name, STRSIZE - 1));
	result = (char *)malloc(strlen(name) + 10);
	sprintf(result, ".include %s", name);
	return result;
    }
    result = out = (char *)malloc(strlen(text) + 1);
    for (; *text != '\0'; text++) {
	if (*text == '%' && *(text + 1) == '%') text++;
	*out++ = *text;
    }
    *out = '\0';
    return result;
}

/*----------------------------------------------------------------------*/
/* Drawing								*/
/*----------------------------------------------------------------------*/

/* The layer with the color which is the most like this one */

static int color_layer(int color, int layer)
{
    int i, best = layer;
    unsigned int rgb;
    double r, g, b, diff, least = 1e30;

    if (color == DEFAULTCOLOR || color < 0 || color >= number_colors) return layer;
    for (i = 0; i < NUM_LAYERS; i++) {
	if (layer_name[i] == NULL) continue;
	sscanf(layer_name[i] + 1, "%x", &rgb);
	r = (rgb >> 16) - (colorlist[color].color.red >> 8);
	g = ((rgb >> 8) & 0xff) - (colorlist[color].color.green >> 8);
	b = (rgb & 0xff) - (colorlist[color].color.blue >> 8);
	diff = r * r + g * g + b * b;
	if (diff < least) {
	    least = diff;
	    best = i;
	}
    }

    /* Black, and close to it, is the default color */

    if (colorlist[color].color.red + colorlist[color].color.green +
		colorlist[color].color.blue < 0x3000) return layer;
    return best;
}

/* Write the attributes for a style */

static void write_style(FILE *fp, int layer, u_short style, Boolean is_box,
	Boolean bezier)
{
    char *space = "";
    int level;

    fputc('{', fp);
    if (!(style & UNCLOSED) && (style & FILLED)) {
	level = 1 + ((style & FILLSOLID) / STIP0);
	fprintf(fp, "fill=%s", (level > 5 || layer_fill[layer] == 0) ?
		((level > 2) ? "full" : "false") : (level == 8) ? "full" : "true");
	space = " ";
    }
    else if (is_box) {
	fprintf(fp, "fill=false");
	space = " ";
    }
    if (style & (DASHED | DOTTED)) {
	fprintf(fp, "%sdash=%d", space, (style & DOTTED) ? 2 : 5);
	space = " ";
    }
    if (bezier) fprintf(fp, "%sbezier=true", space);
    fprintf(fp, "}\n");
}

/* Write a line, box, or polygon.  "p" has "n" points, and a closed	*/
/* polygon must have room for one more.					*/

static void write_points(outfile *out, double (*p)[2], int n, int layer,
	u_short style, Boolean bezier)
{
    Boolean is_box = FALSE;
    int i;

    if (n < 2) return;
    if (style & UNCLOSED) {
	if (n == 2) {
	    fprintf(out->fp, "L %d %.10g %.10g %.10g %.10g ", layer,
			p[0][0], p[0][1], p[1][0], p[1][1]);
	    write_style(out->fp, layer, style, FALSE, FALSE);
	    return;
	}
    }
    else {
	if (n == 4 && !bezier)
	    is_box = ((p[0][0] == p[1][0] && p[1][1] == p[2][1] &&
			p[2][0] == p[3][0] && p[3][1] == p[0][1]) ||
			(p[0][1] == p[1][1] && p[1][0] == p[2][0] &&
			p[2][1] == p[3][1] && p[3][0] == p[0][0])) ? TRUE : FALSE;
	if (is_box) {
	    fprintf(out->fp, "B %d %.10g %.10g %.10g %.10g ", layer,
			min(p[0][0], p[2][0]), min(p[0][1], p[2][1]),
			max(p[0][0], p[2][0]), max(p[0][1], p[2][1]));
	    write_style(out->fp, layer, style, TRUE, FALSE);
	    return;
	}
	if (p[0][0] != p[n - 1][0] || p[0][1] != p[n - 1][1]) {
	    p[n][0] = p[0][0];
	    p[n][1] = p[0][1];
	    n++;
	}
    }
    fprintf(out->fp, "P %d %d ", layer, n);
    for (i = 0; i < n; i++) fprintf(out->fp, "%.10g %.10g ", p[i][0], p[i][1]);
    write_style(out->fp, layer, style, FALSE, bezier);
}

/* Write text.  The box around the text is on one side of the point, or */
/* centered on it, as given by the anchor.  In xschem, text can be read	*/
/* either from left to right or from bottom to top.			*/

static void write_text(outfile *out, affine *m, labelptr lab, char *text, int layer)
{
    affine place = place_object(m, lab->position, lab->scale, lab->rotation);
    double x, y, size, along, up, ux, uy, vx, vy, bx, by;
    int rot, flip, i, tx, ty, tmp;
    Boolean mono = FALSE, vertical;
    stringpart *part;

    if (*text == '\0') return;
    xs_point(m, lab->position.x, lab->position.y, &x, &y);
    size = sqrt(fabs(place.a * place.e - place.b * place.d)) / XS_TEXT;

    /* Direction in which the text goes, and the direction up from it */

    vertical = (fabs(place.d) > fabs(place.a)) ? TRUE : FALSE;
    ux = uy = vx = vy = 0;
    if (vertical) {
	uy = (place.d > 0) ? 1 : -1;
	vx = (place.b > 0) ? 1 : -1;
    }
    else {
	ux = (place.a > 0) ? 1 : -1;
	vy = (place.e > 0) ? 1 : -1;
    }
    if (min(fabs(place.a), fabs(place.d)) > 0.02 * size * XS_TEXT) out->nrotated++;

    /* Center of the box, on the page */

    along = (lab->anchor & RIGHT) ? -1 : (lab->anchor & NOTLEFT) ? 0 : 1;
    up = (lab->anchor & TOP) ? -1 : (lab->anchor & NOTBOTTOM) ? 0 : 1;
    bx = along * ux + up * vx;
    by = along * uy + up * vy;
    along = vertical ? by : bx;
    up = vertical ? -bx : by;

    /* Find the transformation that place_text() makes this from */

    for (i = 0; i < 8; i++) {
	rot = i & 3;
	flip = i >> 2;
	tx = flip ? -1 : 1;
	ty = 1;
	for (tmp = 0; tmp < rot; tmp++) {
	    int save = tx;
	    tx = -ty;
	    ty = save;
	}
	if ((rot & 1) != vertical) continue;
	if (((vertical ? -ty : tx) < 0) != (along < 0)) continue;
	if (((vertical ? -tx : -ty) > 0) != (up > 0)) continue;
	break;
    }

    fprintf(out->fp, "T ");
    write_braces(out->fp, text);
    fprintf(out->fp, " %.10g %.10g %d %d %.4g %.4g {", x, y, rot, flip, size, size);
    for (part = lab->string; part != NULL; part = part->nextpart)
	if (part->type == FONT_NAME) {
	    if (part->data.font < fontcount &&
			!strncmp(fonts[part->data.font].family, "Courier", 7))
		mono = TRUE;
	    break;
	}
    text = "";
    if (along == 0) { fprintf(out->fp, "hcenter=true"); text = " "; }
    if (up == 0) { fprintf(out->fp, "%svcenter=true", text); text = " "; }
    if (layer != TEXT_LAYER) { fprintf(out->fp, "%slayer=%d", text, layer); text = " "; }
    if (mono) fprintf(out->fp, "%sfont=Monospace", text);
    fprintf(out->fp, "}\n");
}

/* Write an image.  The image has to be upright. */

static void write_image(outfile *out, affine *m, graphicptr gp)
{
    affine place = place_object(m, gp->position, gp->scale, gp->rotation);
    double x, y, w, h;
    char *filename, *data;
    u_char r, g, b;
    FILE *fp;
    int i, j, width, height;

    for (i = 0; i < xobjs.images; i++)
	if (xobjs.imagelist[i].image == gp->source) break;
    width = xcImageGetWidth(gp->source);
    height = xcImageGetHeight(gp->source);
    if (place.a <= 0 || place.e <= 0 || fabs(place.b) > 0.01 * place.a ||
		(i < xobjs.images && xobjs.imagelist[i].filename != NULL &&
		!strncmp(xobjs.imagelist[i].filename, "gradient", 8))) {
	out->nimages++;
	return;
    }

    filename = call_tcl("xcircuit::xschem::tempfile", NULL, NULL);
    if (filename == NULL || (fp = fopen(filename, "w")) == NULL) {
	if (filename != NULL) free(filename);
	out->nimages++;
	return;
    }
    fprintf(fp, "P6\n%d %d\n255\n", width, height);
    for (j = 0; j < height; j++)
	for (i = 0; i < width; i++) {
	    xcImageGetPixel(gp->source, i, j, &r, &g, &b);
	    fputc(r, fp);
	    fputc(g, fp);
	    fputc(b, fp);
	}
    fclose(fp);
    data = call_tcl("xcircuit::xschem::encode", filename, NULL);
    unlink(filename);
    free(filename);
    if (data == NULL) {
	out->nimages++;
	return;
    }
    w = place.a * width / 2;
    h = place.e * height / 2;
    x = from_xc(place.c - w);
    y = -from_xc(place.f + h);
    fprintf(out->fp, "B 2 %.10g %.10g %.10g %.10g {flags=image image_data=%s}\n",
		x, y, x + from_xc(2 * w), y + from_xc(2 * h), data);
    free(data);
}

/* If every part of a path is a curve that came from a quadratic curve,	*/
/* and they meet halfway between the control points, then return the	*/
/* number of points in the control polygon.  Otherwise, return 0.	*/

static int find_bezier(pathptr path, affine *m, double (*p)[2])
{
    splineptr curve;
    double c[4][2], q[2], end[2] = {0, 0}, x, y;
    int i, j, k;

    for (i = 0; i < path->parts; i++) {
	if (ELEMENTTYPE(*(path->plist + i)) != SPLINE) return 0;
	curve = TOSPLINE(path->plist + i);
	for (j = 0; j < 4; j++) {
	    c[j][0] = curve->ctrl[j].x;
	    c[j][1] = curve->ctrl[j].y;
	}
	for (k = 0; k < 2; k++) {
	    x = (3 * c[1][k] - c[0][k]) / 2;
	    y = (3 * c[2][k] - c[3][k]) / 2;
	    if (fabs(x - y) > 3) return 0;
	    q[k] = (x + y) / 2;
	    if (i > 0 && fabs(end[k] - c[0][k]) > 1) return 0;
	}
	if (i == 0) xs_point(m, c[0][0], c[0][1], &p[0][0], &p[0][1]);
	xs_point(m, q[0], q[1], &p[i + 1][0], &p[i + 1][1]);
	if (i > 0) {
	    xs_point(m, c[0][0], c[0][1], &x, &y);
	    if (fabs((p[i][0] + p[i + 1][0]) / 2 - x) > 2 ||
			fabs((p[i][1] + p[i + 1][1]) / 2 - y) > 2) return 0;
	}
	end[0] = c[3][0];
	end[1] = c[3][1];
    }
    xs_point(m, end[0], end[1], &p[i + 1][0], &p[i + 1][1]);
    return path->parts + 2;
}

/* Add the points of a polygon, arc, or curve to a list.  Returns the	*/
/* new number of points.						*/

#define CURVE_POINTS 12

static int add_points(genericptr elem, affine *m, double (*p)[2], int n)
{
    double x, y, t, u, start, step;
    int i, count;
    polyptr poly;
    splineptr curve;
    arcptr arcp;

#define ADD_POINT(px, py) { \
	xs_point(m, px, py, &p[n][0], &p[n][1]); \
	if (n == 0 || p[n][0] != p[n - 1][0] || p[n][1] != p[n - 1][1]) n++; \
    }

    switch (ELEMENTTYPE(elem)) {
	case POLYGON:
	    poly = TOPOLY(&elem);
	    for (i = 0; i < poly->number; i++)
		ADD_POINT(poly->points[i].x, poly->points[i].y);
	    break;
	case SPLINE:
	    curve = TOSPLINE(&elem);
	    for (i = 0; i <= CURVE_POINTS; i++) {
		t = (double)i / CURVE_POINTS;
		u = 1 - t;
		x = u * u * u * curve->ctrl[0].x + 3 * u * u * t * curve->ctrl[1].x +
			3 * u * t * t * curve->ctrl[2].x + t * t * t * curve->ctrl[3].x;
		y = u * u * u * curve->ctrl[0].y + 3 * u * u * t * curve->ctrl[1].y +
			3 * u * t * t * curve->ctrl[2].y + t * t * t * curve->ctrl[3].y;
		ADD_POINT(x, y);
	    }
	    break;
	case ARC:
	    arcp = TOARC(&elem);
	    count = 4 * CURVE_POINTS;
	    start = arcp->angle1;
	    step = (arcp->angle2 - arcp->angle1) / count;
	    for (i = 0; i <= count; i++) {
		t = (start + i * step) * RADFAC;
		ADD_POINT(arcp->position.x + abs(arcp->radius) * cos(t),
			arcp->position.y + arcp->yaxis * sin(t));
	    }
	    break;
    }
    return n;
}

static int count_points(genericptr elem)
{
    if (ELEMENTTYPE(elem) == POLYGON) return TOPOLY(&elem)->number;
    return 4 * CURVE_POINTS + 1;
}

/* Draw one element that is not a part of the circuit.  "color" is used	*/
/* for elements that have no color of their own.			*/

static void write_element(outfile *out, genericptr elem, affine *m, int color,
	objinstptr parent)
{
    double (*p)[2], x, y, x1, y1, radius, angle, sweep;
    pathptr path;
    arcptr arcp;
    labelptr lab;
    objinstptr inst;
    genericptr *gen;
    affine place;
    u_short style;
    char *text;
    int i, n, layer;

    if (elem->color != DEFAULTCOLOR) color = elem->color;
    layer = color_layer(color, DRAW_LAYER);

    switch (ELEMENTTYPE(elem)) {
	case POLYGON: case SPLINE:
	    style = (ELEMENTTYPE(elem) == POLYGON) ? TOPOLY(&elem)->style :
			TOSPLINE(&elem)->style;
	    if (style & (BBOX | CLIPMASK)) break;
	    p = (double (*)[2])malloc((count_points(elem) + 2) * sizeof(*p));
	    n = add_points(elem, m, p, 0);
	    write_points(out, p, n, layer, style, FALSE);
	    free(p);
	    break;

	case ARC:
	    arcp = TOARC(&elem);
	    if (arcp->style & (BBOX | CLIPMASK)) break;
	    if (abs(arcp->radius) != arcp->yaxis) {
		p = (double (*)[2])malloc((count_points(elem) + 2) * sizeof(*p));
		n = add_points(elem, m, p, 0);
		write_points(out, p, n, layer, arcp->style, FALSE);
		free(p);
		break;
	    }
	    xs_point(m, arcp->position.x, arcp->position.y, &x, &y);
	    radius = abs(arcp->radius) * sqrt(fabs(m->a * m->e - m->b * m->d));
	    sweep = arcp->angle2 - arcp->angle1;
	    angle = ((m->a * m->e - m->b * m->d < 0) ? arcp->angle2 : arcp->angle1)
			* RADFAC;
	    x1 = m->a * cos(angle) + m->b * sin(angle);
	    y1 = m->d * cos(angle) + m->e * sin(angle);
	    angle = floor(atan2(y1, x1) * INVRFAC * 1000 + 0.5) / 1000;
	    if (angle < 0) angle += 360;
	    if (sweep >= 360) {
		angle = 0;
		sweep = 360;
	    }
	    fprintf(out->fp, "A %d %.10g %.10g %.10g %.10g %.10g ", layer, x, y,
			from_xc(radius), angle, sweep);
	    write_style(out->fp, layer, arcp->style | ((sweep < 360) ? UNCLOSED : 0),
			FALSE, FALSE);
	    break;

	case PATH:
	    path = TOPATH(&elem);
	    if (path->style & (BBOX | CLIPMASK)) break;
	    for (n = 0, i = 0; i < path->parts; i++)
		n += count_points(*(path->plist + i));
	    p = (double (*)[2])malloc((n + 3) * sizeof(*p));
	    if ((n = find_bezier(path, m, p)) > 0)
		write_points(out, p, n, layer, path->style, TRUE);
	    else {
		for (n = 0, i = 0; i < path->parts; i++)
		    n = add_points(*(path->plist + i), m, p, n);
		write_points(out, p, n, layer, path->style, FALSE);
	    }
	    free(p);
	    break;

	case LABEL:
	    lab = TOLABEL(&elem);
	    if (lab->pin != NORMAL) break;
	    text = plain_text(lab->string, parent, FALSE);
	    write_text(out, m, lab, text, color_layer(color, TEXT_LAYER));
	    free(text);
	    break;

	case GRAPHIC:
	    write_image(out, m, TOGRAPHIC(&elem));
	    break;

	case OBJINST:
	    inst = TOOBJINST(&elem);
	    place = place_object(m, inst->position, inst->scale, inst->rotation);
	    psubstitute(inst);
	    for (gen = inst->thisobject->plist; gen < inst->thisobject->plist +
			inst->thisobject->parts; gen++)
		write_element(out, *gen, &place, color, inst);
	    break;
    }
}

/*----------------------------------------------------------------------*/
/* Compare a drawing with the original					*/
/*----------------------------------------------------------------------*/

static Boolean same_text(char *a, char *b)
{
    Boolean result = (a != NULL && b != NULL) ? (!strcmp(a, b) ? TRUE : FALSE) :
		((a == b) ? TRUE : FALSE);

    if (a != NULL) free(a);
    if (b != NULL) free(b);
    return result;
}

static Boolean is_result_key(char *key)
{
    return (!strncmp(key, "xschem_result", 13) || !strcmp(key, KEY_FILE)) ?
		TRUE : FALSE;
}

static Boolean same_instance(objinstptr a, objinstptr b)
{
    oparamptr ops;

    if (a->rotation != b->rotation || fabs(a->scale - b->scale) > 0.001) return FALSE;
    if ((a->style ^ b->style) & INST_NONETLIST) return FALSE;

    /* More than one name may lead to the same file */

    if (!same_text(object_param(a->thisobject, KEY_FILE),
		object_param(b->thisobject, KEY_FILE)) &&
		!same_text(object_param(a->thisobject, KEY_SYMBOL),
		object_param(b->thisobject, KEY_SYMBOL))) return FALSE;
    if (match_param(a->thisobject, KEY_SYMBOL) == NULL &&
		strcmp(bare_name(a->thisobject), bare_name(b->thisobject))) return FALSE;
    for (ops = a->thisobject->params; ops != NULL; ops = ops->next) {
	if (is_result_key(ops->key) || !strcmp(ops->key, KEY_SYMBOL)) continue;
	if (!same_text(original_text(a, ops->key), original_text(b, ops->key)))
	    return FALSE;
    }
    return TRUE;
}

static Boolean same_element(genericptr a, genericptr b)
{
    int i;

#define SAME(type, field) (type(&a)->field == type(&b)->field)
#define NEAR(type, field) (fabs(type(&a)->field - type(&b)->field) < 0.002)

    if (ELEMENTTYPE(a) != ELEMENTTYPE(b)) return FALSE;
    if (ELEMENTTYPE(a) != OBJINST && color_layer(a->color, -1) !=
		color_layer(b->color, -1)) return FALSE;

    switch (ELEMENTTYPE(a)) {
	case POLYGON:
	    if (!SAME(TOPOLY, number) || !SAME(TOPOLY, style) ||
			!NEAR(TOPOLY, width)) return FALSE;
	    for (i = 0; i < TOPOLY(&a)->number; i++)
		if (!same_point(TOPOLY(&a)->points + i, TOPOLY(&b)->points + i))
		    return FALSE;
	    return TRUE;
	case ARC:
	    return (SAME(TOARC, position.x) && SAME(TOARC, position.y) &&
			SAME(TOARC, style) && NEAR(TOARC, width) &&
			SAME(TOARC, radius) && SAME(TOARC, yaxis) &&
			NEAR(TOARC, angle1) && NEAR(TOARC, angle2)) ? TRUE : FALSE;
	case SPLINE:
	    for (i = 0; i < 4; i++)
		if (!same_point(TOSPLINE(&a)->ctrl + i, TOSPLINE(&b)->ctrl + i))
		    return FALSE;
	    return TRUE;
	case PATH:
	    if (!SAME(TOPATH, parts) || !SAME(TOPATH, style) ||
			!NEAR(TOPATH, width)) return FALSE;
	    for (i = 0; i < TOPATH(&a)->parts; i++) {
		genericptr pa = *(TOPATH(&a)->plist + i), pb = *(TOPATH(&b)->plist + i);

		/* The path has the style of all of its parts */
		if (ELEMENTTYPE(pa) != ELEMENTTYPE(pb)) return FALSE;
		if (ELEMENTTYPE(pa) == POLYGON) {
		    int j;
		    if (TOPOLY(&pa)->number != TOPOLY(&pb)->number) return FALSE;
		    for (j = 0; j < TOPOLY(&pa)->number; j++)
			if (!same_point(TOPOLY(&pa)->points + j, TOPOLY(&pb)->points + j))
			    return FALSE;
		}
		else if (!same_element(pa, pb)) return FALSE;
	    }
	    return TRUE;
	case LABEL:
	    if (!SAME(TOLABEL, position.x) || !SAME(TOLABEL, position.y) ||
			!SAME(TOLABEL, pin) || !SAME(TOLABEL, anchor) ||
			!NEAR(TOLABEL, scale) || !SAME(TOLABEL, rotation)) return FALSE;
	    return same_text(plain_text(TOLABEL(&a)->string, NULL, TRUE),
			plain_text(TOLABEL(&b)->string, NULL, TRUE));
	case GRAPHIC:
	    return (SAME(TOGRAPHIC, position.x) && SAME(TOGRAPHIC, position.y) &&
			NEAR(TOGRAPHIC, scale) && SAME(TOGRAPHIC, rotation)) ?
			TRUE : FALSE;
	case OBJINST:
	    if (!SAME(TOOBJINST, position.x) || !SAME(TOOBJINST, position.y))
		return FALSE;
	    return same_instance(TOOBJINST(&a), TOOBJINST(&b));
    }
    return TRUE;
}

/* Making a netlist adds temporary labels for nets without a name.  They */
/* are not drawn or saved, and are known by not having a font.		*/

static Boolean is_temporary(genericptr elem)
{
    return (IS_LABEL(elem) && TOLABEL(&elem)->pin != NORMAL &&
		TOLABEL(&elem)->string != NULL &&
		TOLABEL(&elem)->string->type == TEXT_STRING) ? TRUE : FALSE;
}

static Boolean is_page_only(genericptr elem);

static Boolean same_object(objectptr a, objectptr b)
{
    oparamptr ops, other;
    int i, j;

    for (ops = a->params; ops != NULL; ops = ops->next) {
	if (is_result_key(ops->key) || !strcmp(ops->key, KEY_SYMBOL)) continue;
	other = match_param(b, ops->key);
	if (other == NULL || other->type != ops->type) return FALSE;
	if (ops->type == XC_STRING) {
	    if (!same_text(plain_text(unlinkparam(ops->parameter.string), NULL, TRUE),
			plain_text(unlinkparam(other->parameter.string), NULL, TRUE))) return FALSE;
	}
	else if (ops->type == XC_EXPR && strcmp(ops->parameter.expr,
			other->parameter.expr)) return FALSE;
    }
    for (i = j = 0; ; i++, j++) {
	while (i < a->parts && (is_temporary(*(a->plist + i)) ||
			is_page_only(*(a->plist + i)))) i++;
	while (j < b->parts && (is_temporary(*(b->plist + j)) ||
			is_page_only(*(b->plist + j)))) j++;
	if (i >= a->parts || j >= b->parts) break;
	if (!same_element(*(a->plist + i), *(b->plist + j))) return FALSE;
    }
    return (i >= a->parts && j >= b->parts) ? TRUE : FALSE;
}

/* Is this a graph? */

static Boolean is_graph(genericptr elem)
{
    objectptr obj;
    genericptr *gen;

    if (!IS_OBJINST(elem)) return FALSE;
    obj = TOOBJINST(&elem)->thisobject;
    if (obj->schemtype != NONETWORK) return FALSE;
    for (gen = obj->plist; gen < obj->plist + obj->parts; gen++)
	if (IS_OBJINST(*gen) && !strcmp(bare_name(TOOBJINST(gen)->thisobject),
		"GRAPHAXES")) return TRUE;
    return FALSE;
}

/* Things on a page that are not in a drawing which is made to compare it: */
/* A graph is not made again, because that would need another object, and */
/* the list of the global nets is only on the page.			*/

static Boolean is_page_only(genericptr elem)
{
    char *text;
    Boolean result;

    if (is_graph(elem)) return TRUE;
    if (!IS_LABEL(elem) || TOLABEL(&elem)->pin != INFO) return FALSE;
    text = plain_text(TOLABEL(&elem)->string, NULL, FALSE);
    result = !strncmp(text, "spice@:.GLOBAL ", 15) ? TRUE : FALSE;
    free(text);
    return result;
}

/* Does the page have the same graphs as the file? */

static Boolean same_graphs(xsfile *file, objectptr page)
{
    genericptr *gen;
    objinstptr inst;
    char handle[40], position[30], *flags, *result;
    int i, number = 0;

    for (i = 0; i < file->number; i++) {
	flags = get_attrib(file->rec[i].attr, "flags");
	if (file->rec[i].type == 'B' && flags != NULL &&
			strstr(flags, "graph") != NULL) number++;
    }
    for (gen = page->plist; gen < page->plist + page->parts; gen++) {
	if (!is_graph(*gen)) continue;
	inst = TOOBJINST(gen);
	if (inst->scale != 1.0 || inst->rotation != 0.0) return FALSE;
	sprintf(handle, "H%08lX", (unsigned long)inst->thisobject);
	sprintf(position, "%d %d", inst->position.x, inst->position.y);
	result = call_tcl("xcircuit::graphs::unchanged", handle, position);
	i = (result != NULL && !strcmp(result, "1")) ? 1 : 0;
	if (result != NULL) free(result);
	if (i == 0) return FALSE;
	number--;
    }
    return (number == 0) ? TRUE : FALSE;
}

/* Does the schematic of this symbol still have the same contents? */

static Boolean same_schematic(xssymbol *sym, objectptr page)
{
    xsfile *file;
    objectptr original;
    Boolean result = FALSE;

    if (sym->schematic == NULL || (file = read_file(sym->schematic)) == NULL)
	return FALSE;
    original = (objectptr)malloc(sizeof(object));
    initmem(original);
    if (draw_schematic(original, file, sym->schematic, sym, sym))
	result = same_object(original, page) && same_graphs(file, page);
    reset(original, DESTROY);
    free(original);
    free_file(file);
    return result;
}

/*----------------------------------------------------------------------*/
/* Symbols								*/
/*----------------------------------------------------------------------*/

/* Is there anything in an object that is of use to a netlist? */

static Boolean is_component(objectptr obj)
{
    genericptr *gen;
    char *text;
    int order;
    Boolean result;

    if (match_param(obj, KEY_SYMBOL) != NULL) return TRUE;
    if (obj->schemtype == NONETWORK || obj->schemtype == GLYPH) return FALSE;
    if (obj->symschem != NULL) return TRUE;
    for (gen = obj->plist; gen < obj->plist + obj->parts; gen++) {
	if (!IS_LABEL(*gen)) continue;
	if (TOLABEL(gen)->pin == GLOBAL) return TRUE;
	if (TOLABEL(gen)->pin == LOCAL && obj->schemtype != TRIVIAL) return TRUE;
	if (TOLABEL(gen)->pin == INFO) {
	    text = plain_text(TOLABEL(gen)->string, NULL, TRUE);
	    result = (spice_text(TOLABEL(gen), text, &order) != NULL) ? TRUE : FALSE;
	    free(text);
	    if (result) return TRUE;
	}
    }
    return FALSE;
}

/* Replace any characters that would be a problem in the name of a file */

static void file_name(char *out, char *name)
{
    int i;

    for (i = 0; name[i] != '\0' && i < 70; i++)
	out[i] = (isalnum(name[i]) || strchr("_-.+", name[i])) ? name[i] : '_';
    out[i] = '\0';
}

/* Open a file in the directory of the schematic.  If there is one	*/
/* already, then it is kept with "~" added to its name.			*/

static FILE *open_file(outfile *out, char *name, char *extension)
{
    char *path = (char *)malloc(strlen(out->dir) + strlen(name) +
		strlen(extension) + 3);
    char *backup;
    FILE *fp;

    sprintf(path, "%s/%s%s", out->dir, name, extension);
    backup = (char *)malloc(strlen(path) + 2);
    sprintf(backup, "%s~", path);
    rename(path, backup);
    fp = fopen(path, "w");
    if (fp == NULL) {
	Fprintf(stderr, "Error:  Cannot write file %s\n", path);
	rename(backup, path);
    }
    free(backup);
    free(path);
    return fp;
}

/* A name with parentheses or another character for a bus.  Names that	*/
/* start with "#" are only for nets without a name, and any other use of */
/* them makes xschem crash.						*/

static void bus_name(char *name)
{
    char close;

    if (*name == '#') *name = '_';
    if (areawin->buschar == '[' || areawin->buschar == '\0') return;
    close = (areawin->buschar == '(') ? ')' : (areawin->buschar == '{') ? '}' :
		(areawin->buschar == '<') ? '>' : areawin->buschar;
    if (strchr(name, areawin->buschar) == NULL) return;
    for (; *name != '\0'; name++) {
	if (*name == areawin->buschar) *name = '[';
	else if (*name == close) *name = ']';
    }
}

/* Convert the text of a label in a symbol, with parameters as "@{name}", */
/* into a "format" attribute or into text that is shown on the symbol.	*/
/* This is the opposite of add_format().  The device name is given by	*/
/* two parameters, or by the letter and "%i".  Names of the parameters	*/
/* are added to "keys".							*/

static void convert_format(textbuf *buf, char *text, Boolean is_format,
	char ***keys, int *nkeys)
{
    char *end, *key;
    int start = buf->len;

    /* A word that ends here needs a separator before some characters */

#define END_WORD(next) \
	if (next != '\0' && !isspace(next) && next != '@') put_text(buf, "\\", 1)

    while (*text != '\0') {
	if (!strncmp(text, "@{", 2) && (end = strchr(text, '}')) != NULL) {
	    key = strdup(text + 2);
	    key[end - text - 2] = '\0';
	    text = end + 1;
	    if (!strcmp(key, "class"));
	    else if (!strcmp(key, "index") || !strcmp(key, "idx")) {
		while (buf->len > start && isalnum(buf->text[buf->len - 1]))
		    buf->len--;
		put_text(buf, "@name", 5);
		END_WORD(*text);
	    }
	    else {
		add_name(keys, nkeys, key);
		put_text(buf, "@", 1);
		put_text(buf, key, -1);
		END_WORD(*text);
	    }
	    free(key);
	}
	else if (*text == '%' && is_format) {
	    text++;
	    switch (*text) {
		case 'p': case 'v':
		    text += 2;
		    if (*(text - 2) == 'v') put_text(buf, "@", 1);
		    else put_text(buf, "@@", 2);
		    text--;
		    if (*text == '"') {
			end = strchr(++text, '"');
			if (end == NULL) end = text + strlen(text);
		    }
		    else
			for (end = text; *end != '\0' && !isspace(*end); end++);
		    put_text(buf, text, end - text);
		    text = (*end == '"') ? end + 1 : end;
		    END_WORD(*text);
		    break;
		case 'i':
		    while (buf->len > start && isalnum(buf->text[buf->len - 1]))
			buf->len--;
		    put_text(buf, "@name", 5);
		    text++;
		    END_WORD(*text);
		    break;
		case 'n': case 'N':
		    put_text(buf, "@symname", 8);
		    text++;
		    END_WORD(*text);
		    break;
		case 'r':
		    put_text(buf, "\n", 1);
		    text++;
		    break;
		case 't':
		    put_text(buf, "\t", 1);
		    text++;
		    break;
		case '\0':
		    break;
		default:
		    put_text(buf, text++, 1);
		    break;
	    }
	}
	else {
	    if (*text == '@' || *text == '\\' || (is_format && *text == '"'))
		put_text(buf, "\\", 1);
	    put_text(buf, text++, 1);
	}
    }
}

/* The first letters of a device name, from the netlist format */

static void device_prefix(objectptr obj, char *prefix)
{
    genericptr *gen;
    char *text, *start;
    int i, order;

    strcpy(prefix, "X");
    text = object_param(obj, KEY_CLASS);
    if (text != NULL && *text != '\0') {
	snprintf(prefix, 10, "%s", text);
	free(text);
	return;
    }
    if (text != NULL) free(text);
    for (gen = obj->plist; gen < obj->plist + obj->parts; gen++) {
	if (!IS_LABEL(*gen) || TOLABEL(gen)->pin != INFO) continue;
	text = plain_text(TOLABEL(gen)->string, NULL, TRUE);
	start = spice_text(TOLABEL(gen), text, &order);
	if (start != NULL && isalpha(*start)) {
	    for (i = 0; i < 9 && isalpha(start[i]); i++) prefix[i] = start[i];
	    prefix[i] = '\0';
	}
	free(text);
    }
}

/* Is this parameter in the line that defines the subcircuit? */

static Boolean is_subckt_param(objectptr page, char *key)
{
    genericptr *gen;
    char *text, *start;
    int order, len = strlen(key);
    Boolean result = FALSE;

    for (gen = page->plist; gen < page->plist + page->parts && !result; gen++) {
	if (!IS_LABEL(*gen) || TOLABEL(gen)->pin != INFO) continue;
	text = plain_text(TOLABEL(gen)->string, NULL, TRUE);
	start = spice_text(TOLABEL(gen), text, &order);
	if (start != NULL && !strncasecmp(start, ".subckt", 7))
	    while ((start = strstr(start + 1, key)) != NULL)
		if (isspace(*(start - 1)) && start[len] == '=') {
		    result = TRUE;
		    break;
		}
	free(text);
    }
    return result;
}

/* Write a symbol for an object.  "inst" is one instance of it, which	*/
/* has the numeric parameters.						*/

static Boolean write_symbol(outfile *out, symref *ref, objinstptr inst)
{
    outfile symout;
    objectptr obj = ref->obj;
    genericptr *gen;
    labelptr lab;
    textbuf format, hidden, shown;
    affine m = {ref->scale, 0, 0, 0, ref->scale, 0};
    char *text, *start, *type, **keys = NULL, prefix[10];
    char *template = NULL, *global = NULL, *model = NULL, *extra;
    double x, y;
    int i, order, pass, nkeys = 0, npins = 0, best, last;

    symout = *out;
    if ((symout.fp = open_file(out, ref->name, ".sym")) == NULL) return FALSE;
    memset(&format, 0, sizeof(textbuf));
    memset(&hidden, 0, sizeof(textbuf));

    /* Join the netlist formats, in order */

    for (last = 0; ; last = best) {
	best = 0x7fffffff;
	for (pass = 0; pass < 2; pass++)
	    for (gen = obj->plist; gen < obj->plist + obj->parts; gen++) {
		if (!IS_LABEL(*gen) || TOLABEL(gen)->pin != INFO) continue;
		text = plain_text(TOLABEL(gen)->string, NULL, TRUE);
		start = spice_text(TOLABEL(gen), text, &order);
		if (start != NULL && order == 0 && last == 0 && pass == 0) {
		    if (model == NULL) model = header_text(start);
		}
		else if (start != NULL && order > 0) {
		    if (pass == 0) {
			if (order > last && order < best) best = order;
		    }
		    else if (order == best) {
			if (format.len > 0) put_text(&format, "\n", 1);
			convert_format(&format, start, TRUE, &keys, &nkeys);
		    }
		}
		free(text);
	    }
	if (best == 0x7fffffff) break;
    }

    for (gen = obj->plist; gen < obj->plist + obj->parts; gen++) {
	if (!IS_LABEL(*gen)) continue;
	lab = TOLABEL(gen);
	if (lab->pin == GLOBAL && global == NULL)
	    global = plain_text(lab->string, inst, FALSE);
	else if (lab->pin == LOCAL)
	    npins++;
	else if (lab->pin == NORMAL) {
	    memset(&shown, 0, sizeof(textbuf));
	    text = plain_text(lab->string, NULL, TRUE);
	    convert_format(&shown, text, FALSE, &keys, &nkeys);
	    free(text);
	    if (shown.text != NULL) free(shown.text);
	}
    }

    /* A symbol for power or ground only names the net */

    device_prefix(obj, prefix);
    if (global != NULL && npins == 0 && format.len == 0) {
	bus_name(global);
	type = "label";
	if (format.text != NULL) free(format.text);
	memset(&format, 0, sizeof(textbuf));
	put_text(&format, "*.alias @lab", -1);
	add_attrib(&template, "name", "l1");
	add_attrib(&template, "lab", global);
	npins = -1;
    }
    else {
	type = (obj->symschem != NULL) ? "subcircuit" : "primitive";
	if (format.len == 0) put_text(&format, "@name @pinlist @symname", -1);
	strcat(prefix, "1");
	add_attrib(&template, "name", prefix);
	for (i = 0; i < nkeys; i++) {
	    oparamptr ops = match_param(obj, keys[i]);
	    if (ops == NULL) continue;
	    text = param_text(inst, ops);
	    add_attrib(&template, keys[i], text);
	    free(text);

	    /* The definition of a subcircuit has only those parameters	*/
	    /* that are in the text of its schematic.			*/

	    if (obj->symschem == NULL || !is_subckt_param(obj->symschem, keys[i])) {
		if (hidden.len > 0) put_text(&hidden, " ", 1);
		put_text(&hidden, keys[i], -1);
	    }
	}
    }

    extra = NULL;
    add_attrib(&extra, "type", type);
    if (npins < 0) add_attrib(&extra, "global", "true");
    text = take_text(&format);
    add_attrib(&extra, "format", text);
    free(text);
    add_attrib(&extra, "template", template);
    free(template);
    if (hidden.len > 0 && obj->symschem != NULL)
	add_attrib(&extra, "extra", hidden.text);
    if (hidden.text != NULL) free(hidden.text);
    if (model != NULL) {
	add_attrib(&extra, "device_model", model);
	free(model);
    }

    fprintf(symout.fp, "v {xschem version=3.4.6 file_version=1.2}\nG {}\nK ");
    write_braces(symout.fp, extra);
    free(extra);
    fprintf(symout.fp, "\nV {}\nS {}\nE {}\n");

    /* Pins, and then everything else */

    psubstitute(inst);
    for (gen = obj->plist; gen < obj->plist + obj->parts; gen++) {
	if (!IS_LABEL(*gen)) continue;
	lab = TOLABEL(gen);
	if (lab->pin != ((npins < 0) ? GLOBAL : LOCAL)) continue;
	xs_point(&m, lab->position.x, lab->position.y, &x, &y);
	text = plain_text(lab->string, inst, FALSE);
	bus_name(text);
	extra = NULL;
	add_attrib(&extra, "name", (npins < 0) ? "p" : text);
	add_attrib(&extra, "dir", "inout");
	fprintf(symout.fp, "B %d %.10g %.10g %.10g %.10g ", PIN_LAYER,
		x - 2.5, y - 2.5, x + 2.5, y + 2.5);
	write_braces(symout.fp, extra);
	fputc('\n', symout.fp);
	free(extra);
	free(text);
    }

    for (gen = obj->plist; gen < obj->plist + obj->parts; gen++) {
	if (IS_LABEL(*gen)) {
	    lab = TOLABEL(gen);
	    if (lab->pin != NORMAL) continue;
	    memset(&shown, 0, sizeof(textbuf));
	    text = plain_text(lab->string, NULL, TRUE);
	    convert_format(&shown, text, FALSE, &keys, &nkeys);
	    free(text);
	    text = take_text(&shown);
	    write_text(&symout, &m, lab, text, color_layer(lab->color, TEXT_LAYER));
	    free(text);
	}
	else
	    write_element(&symout, *gen, &m, DEFAULTCOLOR, inst);
    }
    fclose(symout.fp);
    out->nrotated = symout.nrotated;
    out->nimages = symout.nimages;
    out->nsymbols++;

    while (nkeys > 0) free(keys[--nkeys]);
    if (keys != NULL) free(keys);
    if (global != NULL) free(global);
    return TRUE;
}

/* Copy the file of a symbol */

static Boolean copy_symbol(outfile *out, symref *ref, char *filename)
{
    FILE *fpin, *fpout;
    char *text;
    long size;

    if ((fpin = fopen(filename, "r")) == NULL) return FALSE;
    fseek(fpin, 0L, SEEK_END);
    size = ftell(fpin);
    rewind(fpin);
    text = (char *)malloc(size + 1);
    size = fread(text, 1, size, fpin);
    fclose(fpin);
    fpout = open_file(out, ref->name, ".sym");
    if (fpout != NULL) {
	fwrite(text, 1, size, fpout);
	fclose(fpout);
	out->nsymbols++;
    }
    free(text);
    return (fpout == NULL) ? FALSE : TRUE;
}

/* Name to use for a symbol in the same directory as the schematic */

static void local_name(outfile *out, symref *ref)
{
    char *found, *name = (char *)malloc(strlen(ref->name) + 7);
    char *path = (char *)malloc(strlen(out->dir) + strlen(ref->name) + 6);

    sprintf(name, "%s.sym", ref->name);
    sprintf(path, "%s/%s", out->dir, name);
    found = call_tcl("xcircuit::xschem::find", name, out->dir);
    if (found != NULL && strcmp(found, path)) sprintf(name, "./%s.sym", ref->name);
    if (found != NULL) free(found);
    free(path);
    ref->ref = name;
    ref->copied = TRUE;
}

/* Does an xschem symbol have the same pins in the same places? */

static Boolean same_pins(xssymbol *sym, objectptr obj)
{
    genericptr *gen;
    char *name;
    int i, npins = 0;

    for (gen = obj->plist; gen < obj->plist + obj->parts; gen++) {
	if (!IS_LABEL(*gen) || TOLABEL(gen)->pin != LOCAL) continue;
	npins++;
	name = plain_text(TOLABEL(gen)->string, NULL, TRUE);
	for (i = 0; i < sym->npins; i++)
	    if (!strcmp(name, sym->pin[i].name) &&
			to_xc(sym->pin[i].x) == TOLABEL(gen)->position.x &&
			to_xc(-sym->pin[i].y) == TOLABEL(gen)->position.y) break;
	free(name);
	if (i == sym->npins) return FALSE;
    }
    return (npins == sym->npins && npins > 0) ? TRUE : FALSE;
}

/* Is a parameter part of the text in an object? */

static Boolean in_text(objectptr obj, char *key)
{
    genericptr *gen;
    stringpart *part;

    for (gen = obj->plist; gen < obj->plist + obj->parts; gen++) {
	if (!IS_LABEL(*gen)) continue;
	for (part = TOLABEL(gen)->string; part != NULL; part = part->nextpart)
	    if (part->type == PARAM_START && !strcmp(part->data.string, key))
		return TRUE;
    }
    return FALSE;
}

/* A symbol may look different for each value of its numeric parameters */

static char *numeric_params(objinstptr inst)
{
    oparamptr ops, def;
    char *text = NULL, value[30];

    for (def = inst->thisobject->params; def != NULL; def = def->next) {
	if (def->type != XC_INT && def->type != XC_FLOAT) continue;
	if (in_text(inst->thisobject, def->key)) continue;
	ops = find_param(inst, def->key);
	if (ops->type != XC_INT && ops->type != XC_FLOAT) continue;
	sprintf(value, "%g", (ops->type == XC_INT) ? (double)ops->parameter.ivalue :
		(double)ops->parameter.fvalue);
	add_attrib(&text, def->key, value);
    }
    return (text == NULL) ? strdup("") : text;
}

static Boolean has_edits(outfile *out, objectptr page)
{
    genericptr *gen;
    symref *ref;

    for (gen = page->plist; gen < page->plist + page->parts; gen++)
	if (IS_OBJINST(*gen) && is_component(TOOBJINST(gen)->thisobject)) {
	    ref = find_ref(out, TOOBJINST(gen));
	    if (ref != NULL && ref->copied) return TRUE;
	}
    return FALSE;
}

/* Find the xschem symbol to use for an instance, and write it if there	*/
/* isn't one already.							*/

static symref *find_ref(outfile *out, objinstptr inst)
{
    objectptr obj = inst->thisobject;
    symref *ref, *other;
    xssymbol *sym;
    char *variant = numeric_params(inst), *name, *found, *text, *format = NULL;
    attrib *attr = NULL;
    double scale = fabs(inst->scale);
    int i;

    if (match_param(obj, KEY_SYMBOL) != NULL) {
	text = original_text(inst, KEY_EXTRA);
	if (text != NULL) {
	    attr = parse_attribs(text);
	    free(text);
	}
	text = get_attrib(attr, "format");
	if (text != NULL) format = strdup(text);
	scale = 1.0;
    }
    for (ref = out->refs; ref != NULL; ref = ref->next)
	if (ref->obj == obj && fabs(ref->scale - scale) < 0.001 &&
		!strcmp(ref->variant, variant)) {
	    free(variant);
	    free_attribs(attr);
	    if (format != NULL) free(format);
	    return ref;
	}

    ref = (symref *)xs_calloc(1, sizeof(symref));
    ref->obj = obj;
    ref->scale = scale;
    ref->variant = variant;
    ref->format = format;
    ref->next = out->refs;
    out->refs = ref;

    /* A symbol from xschem that has not been changed */

    name = object_param(obj, KEY_SYMBOL);
    if (name != NULL) {
	found = call_tcl("xcircuit::xschem::find", name, out->dir);
	if (found != NULL) {
	    sym = get_symbol(name, out->dir, attr, NULL);
	    if (sym->obj != NULL && same_object(obj, sym->obj)) {
		ref->sym = sym;
		ref->ref = strdup(name);
		strcpy(ref->name, sym->name);
		if (obj->symschem != NULL &&
			(!same_schematic(sym, obj->symschem) ||
			has_edits(out, obj->symschem))) {
		    ref->write_sch = TRUE;
		    text = ref->ref;
		    if (copy_symbol(out, ref, found)) {
			local_name(out, ref);
			free(text);
		    }
		}
	    }
	    free(found);
	}
	if (ref->sym == NULL) {
	    found = object_param(obj, KEY_FILE);
	    if (found != NULL && (text = call_tcl("xcircuit::xschem::find", found,
			NULL)) != NULL) {
		sym = get_symbol(found, out->dir, attr, NULL);
		if (sym->obj != NULL && same_object(obj, sym->obj)) {
		    ref->sym = sym;
		    strcpy(ref->name, sym->name);
		    if (obj->symschem != NULL) ref->write_sch = TRUE;
		    if (copy_symbol(out, ref, found)) local_name(out, ref);
		}
		free(text);
	    }
	    if (found != NULL) free(found);
	}
	free(name);
    }
    free_attribs(attr);
    if (ref->sym != NULL) return ref;

    /* A symbol from xschem that can take its place */

    file_name(ref->name, bare_name(obj));
    if (obj->symschem == NULL && scale == 1.0 && match_param(obj, KEY_SYMBOL) == NULL) {
	found = call_tcl("xcircuit::xschem::finddevice", obj->name, out->dir);
	if (found != NULL) {
	    sym = get_symbol(found, out->dir, NULL, NULL);
	    if (sym->class == SYM_DEVICE && sym->format != NULL &&
			same_pins(sym, obj)) {
		ref->sym = sym;
		ref->ref = found;
		return ref;
	    }
	    free(found);
	}
    }

    /* Write a new one, with a different name from the others */

    text = strdup(ref->name);
    for (i = 2; ; i++) {
	for (other = out->refs; other != NULL; other = other->next)
	    if (other != ref && !strcasecmp(other->name, ref->name)) break;
	if (other == NULL) break;
	snprintf(ref->name, 80, "%s_%d", text, i);
    }
    free(text);
    ref->write_sch = (obj->symschem != NULL) ? TRUE : FALSE;
    write_symbol(out, ref, inst);
    local_name(out, ref);
    return ref;
}

/*----------------------------------------------------------------------*/
/* Schematics								*/
/*----------------------------------------------------------------------*/

/* Put back the letter of each device in a bundle of devices.  This is	*/
/* the opposite of name_index().					*/

static char *device_name(char *letter, char *index)
{
    textbuf buf;
    int depth = 0;

    memset(&buf, 0, sizeof(textbuf));
    put_text(&buf, letter, -1);
    for (; *index != '\0'; index++) {
	put_text(&buf, index, 1);
	if (*index == '[') depth++;
	else if (*index == ']') depth--;
	else if (*index == ',' && depth == 0) put_text(&buf, letter, -1);
    }
    return take_text(&buf);
}

/* Get the name of a device, or NULL if it doesn't have a number yet */

static char *instance_name(objinstptr inst)
{
    char prefix[10], *key = "index", *index, *name, *class;
    oparamptr ops;

    if (match_param(inst->thisobject, key) == NULL) key = "idx";
    if (match_param(inst->thisobject, key) == NULL) return NULL;
    ops = find_param(inst, key);
    index = param_text(inst, ops);
    if (!strcmp(index, "?")) {
	free(index);
	return NULL;
    }
    if (match_param(inst->thisobject, KEY_CLASS) != NULL)
	class = param_text(inst, find_param(inst, KEY_CLASS));
    else {
	device_prefix(inst->thisobject, prefix);
	class = strdup(prefix);
    }
    name = device_name(class, index);
    free(class);
    free(index);
    return name;
}

/* Make a name that is not in use */

static char *new_name(outfile *out, objinstptr inst)
{
    char prefix[10], *name = (char *)malloc(24);
    int i, j;

    device_prefix(inst->thisobject, prefix);
    for (i = 1; ; i++) {
	sprintf(name, "%s%d", prefix, i);
	for (j = 0; j < out->number; j++)
	    if (!strcasecmp(out->names[j], name)) break;
	if (j == out->number) break;
    }
    add_name(&out->names, &out->number, name);
    return name;
}

static void write_instance(outfile *out, char *ref, double x, double y, int rot,
	int flip, char *attr)
{
    fprintf(out->fp, "C ");
    write_braces(out->fp, ref);
    fprintf(out->fp, " %.10g %.10g %d %d ", x, y, rot, flip);
    write_braces(out->fp, attr);
    fputc('\n', out->fp);
}

/* Write the name of a net above or below a wire.  Without any rotation,	*/
/* the text of the symbol "lab_wire" is above the wire and to the left.	*/

static void write_wire_name(outfile *out, labelptr lab, affine *m, double x, double y,
	char *name, Boolean global)
{
    affine place = place_object(m, lab->position, 1.0, lab->rotation);
    char *attr = NULL, number[20];
    double along, up, dx, dy;
    int i, j, tx, ty, tmp;

    /* Direction to the center of the text, where "dy" goes down */

    along = (lab->anchor & RIGHT) ? -1 : 1;
    up = (lab->anchor & TOP) ? -1 : 1;
    dx = place.a * along + place.b * up;
    dy = -(place.d * along + place.e * up);

    for (i = (fabs(place.d) > fabs(place.a)) ? 1 : 0; i < 8; i += 2) {
	tx = (i & 4) ? 1 : -1;
	ty = -1;
	for (j = 0; j < (i & 3); j++) {
	    tmp = tx;
	    tx = -ty;
	    ty = tmp;
	}
	if ((tx < 0) == (dx < 0) && (ty < 0) == (dy < 0)) break;
    }
    sprintf(number, "l%d", ++out->labels);
    add_attrib(&attr, "name", number);
    add_attrib(&attr, "sig_type", "std_logic");
    add_attrib(&attr, "lab", name);
    if (global) add_attrib(&attr, "global", "true");
    write_instance(out, "devices/lab_wire.sym", x, y, i & 3, i >> 2, attr);
    free(attr);
}

/* Write a symbol that names a net.  The text goes to the side given by	*/
/* "dx" and "dy", where "dy" goes down.					*/

static void write_net_name(outfile *out, char *ref, int text_side, double x, double y,
	double dx, double dy, char *name, Boolean global)
{
    char *attr = NULL, number[20];
    int rot, flip = 0;

    /* The text of the symbol is to the left (-1) or right (1) */

    if (fabs(dx) >= fabs(dy)) {
	rot = 0;
	flip = ((dx < 0) == (text_side < 0)) ? 0 : 1;
    }
    else
	rot = ((dy < 0) == (text_side < 0)) ? 1 : 3;

    sprintf(number, "%s%d", (text_side == -1) ? "l" : "p", ++out->labels);
    add_attrib(&attr, "name", number);
    if (!strcmp(ref, "devices/lab_pin.sym"))
	add_attrib(&attr, "sig_type", "std_logic");
    add_attrib(&attr, "lab", name);
    if (global) add_attrib(&attr, "global", "true");
    write_instance(out, ref, x, y, rot, flip, attr);
    free(attr);
}

/* Find the position of a name in the ".subckt" line of a schematic, or	*/
/* among the pins ("%pname") in the netlist format of its symbol.	*/
/* Returns -1 if it is not there.					*/

static int port_order(objectptr obj, char *name)
{
    genericptr *gen;
    char *text, *word, *end, *pin;
    int count, result = -1;
    Boolean is_line;

    if (obj == NULL) return -1;
    for (gen = obj->plist; gen < obj->plist + obj->parts && result < 0; gen++) {
	if (!IS_LABEL(*gen) || TOLABEL(gen)->pin != INFO) continue;
	text = plain_text(TOLABEL(gen)->string, NULL, FALSE);
	word = strstr(text, ".subckt");
	is_line = (word != NULL) ? TRUE : FALSE;
	if (!is_line) word = text;

	for (count = 0; *word != '\0' && result < 0; count++) {
	    while (isspace(*word)) word++;
	    if (is_line)
		for (end = word; *end != '\0' && !isspace(*end); end++);
	    else {
		if ((word = strstr(word, "%p")) == NULL) break;
		word += 2;
		if (*word == '"') {
		    end = strchr(++word, '"');
		    if (end == NULL) end = word + strlen(word);
		}
		else
		    for (end = word; *end != '\0' && !isspace(*end); end++);
	    }
	    pin = strdup(word);
	    pin[end - word] = '\0';
	    bus_name(pin);
	    if (!strcmp(pin, name)) result = count;
	    free(pin);
	    word = end;
	}
	free(text);
    }
    return result;
}

static void write_pin(outfile *out, char dir, double x, double y, double dx,
	double dy, char *name)
{
    if (dir == 'i')
	write_net_name(out, "devices/ipin.sym", -1, x, y, dx, dy, name, FALSE);
    else
	write_net_name(out, (dir == 'o') ? "devices/opin.sym" : "devices/iopin.sym",
		1, x, y, dx, dy, name, FALSE);
}

/* Write a port, or save it to be written in order.  The order of the ports */
/* in an xschem netlist is the order in the file, unless there is a symbol. */
/* Where the order is not known, or the symbol is from xschem, write it now, */
/* because a net with two names gets the one which is first in the file.    */

static void write_port(outfile *out, char dir, double x, double y, double dx,
	double dy, char *name)
{
    portplace *place;

    if (out->keep_order || (port_order(out->page, name) < 0 &&
		port_order(out->page->symschem, name) < 0)) {
	write_pin(out, dir, x, y, dx, dy, name);
	return;
    }
    if (out->nplaces == 0)
	out->places = (portplace *)malloc(sizeof(portplace));
    else
	out->places = (portplace *)realloc(out->places,
		(out->nplaces + 1) * sizeof(portplace));
    place = out->places + out->nplaces++;
    place->name = strdup(name);
    place->dir = dir;
    place->x = x;
    place->y = y;
    place->dx = dx;
    place->dy = dy;
}

/* Write the ports in the order that they have in a netlist from xcircuit */

static void write_all_ports(outfile *out)
{
    portplace *place, *next;
    int i, j, order, best;

    for (i = 0; i < out->nplaces; i++) {
	next = NULL;
	best = -1;
	for (j = 0; j < out->nplaces; j++) {
	    place = out->places + j;
	    if (place->name == NULL) continue;
	    order = port_order(out->page, place->name);
	    if (order < 0) order = port_order(out->page->symschem, place->name);
	    if (next == NULL || (order >= 0 && (best < 0 || order < best))) {
		next = place;
		best = order;
	    }
	}
	write_pin(out, next->dir, next->x, next->y, next->dx, next->dy,
			next->name);
	free(next->name);
	next->name = NULL;
    }
    if (out->nplaces > 0) free(out->places);
    out->places = NULL;
    out->nplaces = 0;
}

static void write_wire(outfile *out, double x1, double y1, double x2, double y2,
	Boolean is_bus)
{
    if (x1 == x2 && y1 == y2) return;
    fprintf(out->fp, "N %.10g %.10g %.10g %.10g {%s}\n", x1, y1, x2, y2,
		is_bus ? "bus=true" : "");
}

/* In xcircuit, a dot connects two wires that cross.  In xschem, one of	*/
/* the wires has to end there, so divide the wire at each dot.		*/

static void write_split_wire(outfile *out, double x1, double y1, double x2,
	double y2, Boolean is_bus, double (*dots)[2], int ndots)
{
    double length = hypot(x2 - x1, y2 - y1), dist, nearest = length;
    int i, next = -1;

    for (i = 0; i < ndots; i++) {
	dist = hypot(dots[i][0] - x1, dots[i][1] - y1);
	if (dist < 0.01 || dist >= nearest - 0.01) continue;
	if (dist + hypot(dots[i][0] - x2, dots[i][1] - y2) - length > 0.01) continue;
	nearest = dist;
	next = i;
    }
    if (next < 0)
	write_wire(out, x1, y1, x2, y2, is_bus);
    else {
	write_wire(out, x1, y1, dots[next][0], dots[next][1], is_bus);
	write_split_wire(out, dots[next][0], dots[next][1], x2, y2, is_bus,
			dots, ndots);
    }
}

/* Find a label for a net at a point on the page */

static int label_at(objectptr page, Boolean *used, affine *m, double px, double py)
{
    double x, y;
    int i;
    labelptr lab;

    for (i = 0; i < page->parts; i++) {
	if (used[i] || !IS_LABEL(*(page->plist + i))) continue;
	lab = TOLABEL(page->plist + i);
	if (lab->pin != LOCAL && lab->pin != GLOBAL) continue;
	xs_point(m, lab->position.x, lab->position.y, &x, &y);
	if (fabs(x - px) < 0.7 && fabs(y - py) < 0.7) return i;
    }
    return -1;
}

/* Write an instance that is part of the circuit */

static void write_device(outfile *out, objectptr page, Boolean *used,
	objinstptr inst, affine *m, char ***models, int *nmodels)
{
    symref *ref = find_ref(out, inst);
    objectptr obj = inst->thisobject;
    genericptr *gen;
    attrib *list, *next;
    oparamptr ops;
    affine actual;
    affine size = {ref->scale, 0, 0, 0, ref->scale, 0};
    record rec;
    double x, y, px, py, qx, qy, v[2];
    char *name, *text, *attr = NULL;
    int i, rot, flip = (inst->scale < 0) ? 1 : 0;
    Boolean original = (match_param(obj, KEY_SYMBOL) != NULL) ? TRUE : FALSE;

    xs_point(m, inst->position.x, inst->position.y, &x, &y);
    rot = (int)floor(inst->rotation / 90.0 + 0.5);
    if (fabs(inst->rotation - 90.0 * rot) > 0.5) out->nrotated++;
    rot &= 3;
    if (fabs(fabs(inst->scale) - ref->scale) > 0.001) out->nscaled++;

    memset(&rec, 0, sizeof(record));	/* For instance_point() */
    rec.v = v;
    v[0] = x;
    v[1] = y;
    rec.rot = rot;
    rec.flip = flip;

    /* Attributes */

    if (ref->sym != NULL && ref->sym->class != SYM_DEVICE) {
	name = (char *)malloc(20);
	sprintf(name, "l%d", ++out->labels);
	add_attrib(&attr, "name", name);
	free(name);
	if (ref->sym->class == SYM_LABEL && ref->sym->npins > 0) {
	    instance_point(&rec, ref->sym->pin[0].x, ref->sym->pin[0].y, &px, &py);
	    if ((i = label_at(page, used, m, px, py)) >= 0) {
		used[i] = TRUE;
		text = plain_text(TOLABEL(page->plist + i)->string, NULL, FALSE);
		add_attrib(&attr, "lab", text);
		free(text);
	    }
	}
    }
    else {
	name = instance_name(inst);
	if (name == NULL) name = new_name(out, inst);
	add_attrib(&attr, "name", name);
	free(name);

	list = NULL;
	if (original) {
	    text = original_text(inst, KEY_EXTRA);
	    list = parse_attribs(text);
	    if (text != NULL) free(text);
	}
	for (ops = obj->params; ops != NULL; ops = ops->next) {
	    char *key = ops->key;

	    if (!strcmp(key, KEY_CLASS) || !strcmp(key, "index") || !strcmp(key, "idx"))
		continue;
	    if (!strcmp(key, "xschem_class")) key = KEY_CLASS;
	    else if (!strcmp(key, "xschem_index")) key = KEY_INDEX;
	    else if (!strncmp(key, "xschem_", 7)) continue;
	    else if (!strcmp(key, "action") && original) continue;
	    if ((ops->type == XC_INT || ops->type == XC_FLOAT) &&
			!in_text(obj, ops->key)) continue;
	    if (original) {
		text = original_text(inst, ops->key);
		if (!strcmp(key, "savecurrent")) {
		    if (*text != '\0') add_attrib(&attr, key, "true");
		    else if (is_true(get_attrib(ref->sym ? ref->sym->templ : NULL, key)))
			add_attrib(&attr, key, "false");
		}
		else if (match_instance_param(inst, ops->key) != NULL ||
			(ops->type == XC_STRING && *text != '\0' &&
			strcmp(key, "device_model")))
		    add_attrib(&attr, key, text);
	    }
	    else {
		text = param_text(inst, find_param(inst, ops->key));
		add_attrib(&attr, key, text);
	    }
	    free(text);
	}

	/* Text which xschem adds to the netlist for this symbol */

	if (ref->sym != NULL) {
	    attrib *full = parse_attribs(attr);
	    text = get_attrib(list, "device_model");
	    if (text == NULL || *text == '\0')
		text = get_attrib(ref->sym->global, "device_model");
	    if (text != NULL) {
		text = substitute(text, ref->sym, full);
		add_name(models, nmodels, text);
		free(text);
	    }
	    free_attribs(full);
	    if (ref->sym->definition != NULL)
		add_name(models, nmodels, ref->sym->definition);
	}

	for (next = list; next != NULL; next = next->next) {
	    if (!strcmp(next->key, "device_model") &&
			match_instance_param(inst, next->key) != NULL) continue;
	    if (!strcmp(next->key, "spice_ignore") && is_true(next->value) &&
			!(inst->style & INST_NONETLIST)) continue;
	    add_attrib(&attr, next->key, next->value);
	}
	if ((inst->style & INST_NONETLIST) &&
			get_attrib(list, "spice_ignore") == NULL &&
			!is_true(get_attrib(list, "only_toplevel")) &&
			(ref->sym == NULL || (ref->sym->format != NULL &&
			get_attrib(ref->sym->global, "spice_ignore") == NULL)))
	    add_attrib(&attr, "spice_ignore", "true");
	free_attribs(list);
    }
    write_instance(out, ref->ref, x, y, rot, flip, attr);
    free(attr);

    /* If a pin is not where it is in xcircuit, add a wire between them */

    actual = place_object(m, inst->position, inst->scale, inst->rotation);
    psubstitute(inst);
    for (gen = obj->plist; gen < obj->plist + obj->parts; gen++) {
	labelptr lab;

	if (!IS_LABEL(*gen)) continue;
	lab = TOLABEL(gen);
	if (lab->pin != LOCAL && lab->pin != GLOBAL) continue;
	xs_point(&actual, lab->position.x, lab->position.y, &px, &py);
	xs_point(&size, lab->position.x, lab->position.y, &qx, &qy);
	if (ref->sym != NULL) {
	    for (i = 0; i < ref->sym->npins; i++)
		if (to_xc(ref->sym->pin[i].x) == lab->position.x &&
			to_xc(-ref->sym->pin[i].y) == lab->position.y) break;
	    if (i == ref->sym->npins) continue;
	    qx = ref->sym->pin[i].x;
	    qy = ref->sym->pin[i].y;
	}
	instance_point(&rec, qx, qy, &qx, &qy);
	write_wire(out, px, py, qx, qy, FALSE);
    }
}

/* Direction of a port, from when it was read, or else from the pins of the symbol for the schematic */

static char port_direction(objectptr page, xssymbol *sym, char *name)
{
    portdir *port;
    int i;

    for (port = ports; port != NULL; port = port->next)
	if (port->page == page && !strcmp(port->name, name)) return port->dir;
    if (sym != NULL)
	for (i = 0; i < sym->npins; i++)
	    if (!strcmp(sym->pin[i].name, name)) return sym->pin[i].dir;
    return 'b';
}

/* Is this the name of a port?  If the page has no symbol, then anything */
/* that looks like a port is one.					*/

static Boolean is_port(objectptr page, objectptr symobj, char *name)
{
    genericptr *gen;
    portdir *port;
    char *pin;
    Boolean result = FALSE;

    if (symobj == NULL) return TRUE;
    for (port = ports; port != NULL; port = port->next)
	if (port->page == page && !strcmp(port->name, name)) return TRUE;
    for (gen = symobj->plist; gen < symobj->plist + symobj->parts && !result; gen++) {
	if (!IS_LABEL(*gen) || TOLABEL(gen)->pin != LOCAL) continue;
	pin = plain_text(TOLABEL(gen)->string, NULL, TRUE);
	bus_name(pin);
	if (!strcmp(pin, name)) result = TRUE;
	free(pin);
    }
    return result;
}

/* Only the first label with the name of a port is a port.  Returns TRUE */
/* if there was one already.						*/

static Boolean has_port(outfile *out, char *name)
{
    int number = out->nports;

    add_name(&out->ports, &out->nports, name);
    return (number == out->nports) ? TRUE : FALSE;
}

/* Which side of its position is a label on?  "dy" goes down. */

static void label_side(labelptr lab, affine *m, double *dx, double *dy)
{
    affine place = place_object(m, lab->position, 1.0, lab->rotation);
    double along = (lab->anchor & RIGHT) ? -1 : (lab->anchor & NOTLEFT) ? 0.1 : 1;

    *dx = place.a * along;
    *dy = -place.d * along;
}

/* Is this text only a list of global nets? */

static Boolean is_global_list(char *text)
{
    while (*text != '\0') {
	while (isspace(*text)) text++;
	if (*text == '\0') return TRUE;
	if (strncasecmp(text, ".global", 7)) return FALSE;
	while (*text != '\0' && *text != '\n') text++;
    }
    return TRUE;
}

typedef struct {
    char *text;
    double x, y;
    int order, index;
} codeblock;

static int compare_code(const void *a, const void *b)
{
    codeblock *ca = (codeblock *)a, *cb = (codeblock *)b;

    if (ca->order != cb->order) return (ca->order < cb->order) ? -1 : 1;
    return ca->index - cb->index;
}

/* Write everything on one page.  "sym" is the original symbol for the	*/
/* schematic, or NULL.							*/

/* Write a graph.  Returns FALSE if the object is not one, or if it can't be */
/* one in xschem because it is rotated.					*/

static Boolean write_graph(outfile *out, affine *m, objinstptr inst)
{
    objectptr obj = inst->thisobject;
    genericptr *gen;
    polyptr box = NULL;
    affine place;
    double x1, y1, x2, y2;
    char handle[40], *result, *attr = NULL, *layers;
    const char **part, **item;
    Tcl_Size nparts, nitems, i;
    Boolean okay = FALSE;

    if (!is_graph((genericptr)inst) || inst->scale <= 0 ||
		fabs(inst->rotation) > 0.5) return FALSE;
    for (gen = obj->plist; gen < obj->plist + obj->parts; gen++)
	if (IS_POLYGON(*gen) && TOPOLY(gen)->number == 5 &&
		(TOPOLY(gen)->style & UNCLOSED) && (*gen)->passed == NULL)
	    box = TOPOLY(gen);

    sprintf(handle, "H%08lX", (unsigned long)obj);
    result = call_tcl("xcircuit::graphs::export", handle, NULL);
    if (result == NULL) return FALSE;
    if (Tcl_SplitList(xcinterp, result, &nparts, &part) == TCL_OK) {
	if (nparts == 3 && Tcl_SplitList(xcinterp, part[0], &nitems, &item)
			== TCL_OK) {
	    for (i = 0; i + 1 < nitems; i += 2)
		add_attrib(&attr, (char *)item[i], (char *)item[i + 1]);
	    Tcl_Free((char *)item);
	    add_attrib(&attr, "node", (char *)part[1]);
	    if (Tcl_SplitList(xcinterp, part[2], &nitems, &item) == TCL_OK) {
		layers = (char *)malloc(4 * nitems + 1);
		*layers = '\0';
		for (i = 0; i < nitems; i++)
		    sprintf(layers + strlen(layers), "%s%d", (i > 0) ? " " : "",
				color_layer(atoi(item[i]), DRAW_LAYER));
		add_attrib(&attr, "color", layers);
		free(layers);
		Tcl_Free((char *)item);
	    }
	    place = place_object(m, inst->position, inst->scale, inst->rotation);
	    if (box != NULL) {
		xs_point(&place, box->points[0].x, box->points[0].y, &x1, &y1);
		xs_point(&place, box->points[2].x, box->points[2].y, &x2, &y2);
	    }
	    else {
		xs_point(&place, obj->bbox.lowerleft.x, obj->bbox.lowerleft.y,
			&x1, &y1);
		xs_point(&place, obj->bbox.lowerleft.x + obj->bbox.width,
			obj->bbox.lowerleft.y + obj->bbox.height, &x2, &y2);
	    }
	    fprintf(out->fp, "B 2 %.10g %.10g %.10g %.10g ",
			floor(min(x1, x2) + 0.5), floor(min(y1, y2) + 0.5),
			floor(max(x1, x2) + 0.5), floor(max(y1, y2) + 0.5));
	    write_braces(out->fp, attr);
	    fputc('\n', out->fp);
	    free(attr);
	    okay = TRUE;
	}
	Tcl_Free((char *)part);
    }
    free(result);
    return okay;
}

static void write_page(outfile *out, objinstptr pageinst, affine *m, xssymbol *sym,
	objectptr symobj)
{
    objectptr page = pageinst->thisobject, dot = finddot(), obj;
    objinstptr inst;
    labelptr lab;
    codeblock *code = NULL;
    affine place;
    Boolean *used, is_bus;
    double x, y, x1, y1, dx, dy, (*dots)[2];
    char *text, *start, *attr, number[20], **models = NULL;
    int i, j, k, ndots = 0, ncode = 0, nmodels = 0;

    used = (Boolean *)xs_calloc(page->parts + 1, sizeof(Boolean));
    psubstitute(pageinst);

    for (i = 0; i < page->parts; i++)
	if (is_temporary(*(page->plist + i))) used[i] = TRUE;

    dots = (double (*)[2])malloc((page->parts + 1) * sizeof(*dots));
    for (i = 0; i < page->parts; i++) {
	if (!IS_OBJINST(*(page->plist + i))) continue;
	inst = TOOBJINST(page->plist + i);
	if (inst->thisobject != dot) continue;
	used[i] = TRUE;
	xs_point(m, inst->position.x, inst->position.y, &dots[ndots][0],
		&dots[ndots][1]);
	ndots++;
    }

    /* Wires */

    for (i = 0; i < page->parts; i++) {
	polyptr poly;

	if (!IS_POLYGON(*(page->plist + i))) continue;
	poly = TOPOLY(page->plist + i);
	if (nonnetwork(poly)) continue;
	used[i] = TRUE;
	is_bus = (poly->width > 2.5) ? TRUE : FALSE;
	for (j = 0; j < poly->number; j++) {
	    xs_point(m, poly->points[j].x, poly->points[j].y, &x, &y);
	    if (j > 0) write_split_wire(out, x1, y1, x, y, is_bus, dots, ndots);
	    x1 = x;
	    y1 = y;
	}
    }

    free(dots);

    /* Devices, and circles for the ports */

    for (i = 0; i < page->parts; i++) {
	if (used[i] || !IS_OBJINST(*(page->plist + i))) continue;
	inst = TOOBJINST(page->plist + i);
	obj = inst->thisobject;
	if (is_component(obj)) {
	    used[i] = TRUE;
	    write_device(out, page, used, inst, m, &models, &nmodels);
	    psubstitute(pageinst);
	}
	else if (!strcmp(bare_name(obj), "circle")) {
	    place = place_object(m, inst->position, inst->scale, inst->rotation);
	    xs_point(&place, 0, 0, &x, &y);
	    xs_point(&place, 16, 0, &x1, &y1);
	    if ((k = label_at(page, used, m, x1, y1)) < 0 ||
			TOLABEL(page->plist + k)->pin != LOCAL) continue;
	    used[i] = used[k] = TRUE;
	    text = plain_text(TOLABEL(page->plist + k)->string, pageinst, FALSE);
	    bus_name(text);
	    if (is_port(page, symobj, text) && !has_port(out, text))
		write_port(out, port_direction(page, sym, text), x, y, x1 - x,
			y1 - y, text);
	    else
		write_net_name(out, "devices/lab_pin.sym", -1, x, y, x1 - x, y1 - y,
			text, FALSE);
	    free(text);
	}
	else if (obj->schemtype == TRIVIAL) {

	    /* Pins with the same name are connected through the symbol */

	    place = place_object(m, inst->position, inst->scale, inst->rotation);
	    for (j = 0; j < obj->parts; j++) {
		if (!IS_LABEL(*(obj->plist + j)) ||
			TOLABEL(obj->plist + j)->pin != LOCAL) continue;
		lab = TOLABEL(obj->plist + j);
		xs_point(&place, lab->position.x, lab->position.y, &x, &y);
		for (k = j + 1; k < obj->parts; k++) {
		    labelptr other = TOLABEL(obj->plist + k);

		    if (!IS_LABEL(*(obj->plist + k)) || other->pin != LOCAL) continue;
		    if (stringcomp(lab->string, other->string)) continue;
		    xs_point(&place, other->position.x, other->position.y, &x1, &y1);
		    write_wire(out, x, y, x1, y1, FALSE);
		    break;
		}
	    }
	}
    }

    /* Names of nets.  If the page has a symbol, then one of the labels	*/
    /* with the name of each pin is the port.				*/

    for (i = 0; i < page->parts; i++) {
	if (used[i] || !IS_LABEL(*(page->plist + i))) continue;
	lab = TOLABEL(page->plist + i);
	if (lab->pin != LOCAL && lab->pin != GLOBAL) continue;
	used[i] = TRUE;
	text = plain_text(lab->string, pageinst, FALSE);
	bus_name(text);
	xs_point(m, lab->position.x, lab->position.y, &x, &y);
	label_side(lab, m, &dx, &dy);

	if (symobj != NULL && lab->pin == LOCAL && is_port(page, symobj, text) &&
			!has_port(out, text))
	    write_port(out, port_direction(page, sym, text), x, y, dx, dy, text);
	else if (!(lab->anchor & NOTBOTTOM) || (lab->anchor & TOP))
	    write_wire_name(out, lab, m, x, y, text,
			(lab->pin == GLOBAL) ? TRUE : FALSE);
	else
	    write_net_name(out, "devices/lab_pin.sym", -1, x, y, dx, dy, text,
			(lab->pin == GLOBAL) ? TRUE : FALSE);
	free(text);
    }

    /* Text for the netlist */

    for (i = 0; i < page->parts; i++) {
	int order;

	if (used[i] || !IS_LABEL(*(page->plist + i))) continue;
	lab = TOLABEL(page->plist + i);
	if (lab->pin != INFO) continue;
	used[i] = TRUE;
	text = plain_text(lab->string, pageinst, FALSE);
	start = spice_text(lab, text, &order);
	xs_point(m, lab->position.x, lab->position.y, &x, &y);
	if (start == NULL) {
	    write_text(out, m, lab, text, 14);
	    free(text);
	    continue;
	}
	start = header_text(start);
	for (j = 0; j < nmodels; j++) {
	    char *model = models[j];

	    model += strspn(model, " \t\n");
	    k = strlen(start);
	    if (!strncmp(start, model, k) && strspn(model + k, " \t\n") ==
			strlen(model + k)) break;
	}

	/* The lines around a subcircuit are not needed, but the text may */
	/* also be the definition of another one.			*/

	if ((symobj != NULL && ((!strncasecmp(start, ".subckt", 7) &&
			strstr(start, "\n.ends") == NULL) ||
			(!strncasecmp(start, ".ends", 5) && strchr(start, '\n') == NULL)))
			|| is_global_list(start) || j < nmodels) {
	    free(start);
	    free(text);
	    continue;
	}
	code = (codeblock *)realloc(code, (ncode + 1) * sizeof(codeblock));
	code[ncode].text = start;
	code[ncode].x = x;
	code[ncode].y = y;
	code[ncode].order = (order < 0) ? 100000 - order : order;
	code[ncode].index = ncode;
	ncode++;
	free(text);
    }
    if (ncode > 1) qsort(code, ncode, sizeof(codeblock), compare_code);
    for (i = 0; i < ncode; i++) {
	attr = NULL;
	sprintf(number, "s%d", ++out->code);
	add_attrib(&attr, "name", number);
	add_attrib(&attr, "only_toplevel", (sym != NULL && sym->separate) ?
			"true" : "false");
	if (code[i].order == 0) add_attrib(&attr, "place", "header");
	else if (code[i].order > 100000) add_attrib(&attr, "place", "end");
	add_attrib(&attr, "value", code[i].text);
	write_instance(out, "devices/code_shown.sym", code[i].x, code[i].y, 0, 0, attr);
	free(attr);
	free(code[i].text);
    }
    if (code != NULL) free(code);

    /* Everything else */

    for (i = 0; i < page->parts; i++)
	if (!used[i]) {
	    if (IS_OBJINST(*(page->plist + i)) &&
			write_graph(out, m, TOOBJINST(page->plist + i))) continue;
	    write_element(out, *(page->plist + i), m, DEFAULTCOLOR, pageinst);
	    if (IS_OBJINST(*(page->plist + i))) psubstitute(pageinst);
	}

    while (nmodels > 0) free(models[--nmodels]);
    if (models != NULL) free(models);
    free(used);
}

/* Write a schematic, with all of its sheets below each other */

static Boolean write_schematic(outfile *out, objectptr page, char *name,
	xssymbol *sym)
{
    affine m = {1, 0, 0, 0, 1, 0};
    objinstptr pageinst;
    objectptr sheet;
    genericptr *gen;
    char *text;
    int i, j;

    if ((out->fp = open_file(out, name, ".sch")) == NULL) return FALSE;
    out->nsheets++;
    fprintf(out->fp, "v {xschem version=3.4.6 file_version=1.2}\n"
		"G {}\nK {}\nV {}\nS {}\nE {}\n");
    out->code = out->labels = 0;

    /* Find all device names in use before making any new ones */

    for (i = -1; i < xobjs.pages; i++) {
	if (i < 0) sheet = page;
	else {
	    if (xobjs.pagelist[i]->pageinst == NULL) continue;
	    sheet = xobjs.pagelist[i]->pageinst->thisobject;
	    if (sheet->schemtype != SECONDARY || sheet->symschem != page) continue;
	}
	for (gen = sheet->plist; gen < sheet->plist + sheet->parts; gen++)
	    if (IS_OBJINST(*gen) && (text = instance_name(TOOBJINST(gen))) != NULL) {
		add_name(&out->names, &out->number, text);
		free(text);
	    }
    }

    j = is_page(page);
    if (j < 0) return FALSE;
    out->page = page;
    out->keep_order = (sym != NULL) ? TRUE : FALSE;
    write_page(out, xobjs.pagelist[j]->pageinst, &m, sym, page->symschem);
    m.f = page->bbox.lowerleft.y;
    for (i = 0; i < xobjs.pages; i++) {
	if ((pageinst = xobjs.pagelist[i]->pageinst) == NULL) continue;
	sheet = pageinst->thisobject;
	if (sheet->schemtype != SECONDARY || sheet->symschem != page) continue;
	m.c = page->bbox.lowerleft.x - sheet->bbox.lowerleft.x;
	m.f -= sheet->bbox.lowerleft.y + sheet->bbox.height + 320;
	m.c = 16 * floor(m.c / 16);
	m.f = 16 * floor(m.f / 16);
	write_page(out, pageinst, &m, sym, page->symschem);
	m.f += sheet->bbox.lowerleft.y;
    }
    write_all_ports(out);
    fclose(out->fp);

    while (out->number > 0) free(out->names[--out->number]);
    if (out->names != NULL) free(out->names);
    out->names = NULL;
    while (out->nports > 0) free(out->ports[--out->nports]);
    if (out->ports != NULL) free(out->ports);
    out->ports = NULL;
    return TRUE;
}

static void free_symbol(xssymbol *sym)
{
    int i;

    free_names(&sym->globalnet, &sym->nglobals);
    if (sym->uses != NULL) free(sym->uses);
    free(sym->key);
    if (sym->ref != NULL) free(sym->ref);
    if (sym->filename != NULL) free(sym->filename);
    if (sym->obj != NULL) {
	reset(sym->obj, DESTROY);
	free(sym->obj);
    }
    free_attribs(sym->global);
    free_attribs(sym->templ);
    if (sym->format != NULL) free(sym->format);
    if (sym->schematic != NULL) free(sym->schematic);
    if (sym->definition != NULL) free(sym->definition);
    for (i = 0; i < sym->npins; i++) free(sym->pin[i].name);
    if (sym->pin != NULL) free(sym->pin);
    free(sym);
}

/* Write the schematic on the current page, and those of its subcircuits */
/* which are not in xschem already.  Returns FALSE if there was an error. */

Boolean exportxschem(char *filename)
{
    outfile out;
    objectptr page = topobject;
    xssymbol *saved, *sym = NULL;
    symref *ref;
    Boolean result;
    char *path, *name;

    if (is_page(page) < 0) {
	Wprintf("Only a page can be written as an xschem schematic.");
	return FALSE;
    }
    if (page->schemtype == SECONDARY && page->symschem != NULL) page = page->symschem;

    path = call_tcl("xcircuit::xschem::exportname", filename, NULL);
    if (path == NULL) return FALSE;
    memset(&out, 0, sizeof(outfile));
    out.dir = path;
    name = strrchr(path, '/');
    *name++ = '\0';

    saved = symbols;
    symbols = NULL;
    comparing = TRUE;
    free(call_tcl("xcircuit::xschem::startexport", path, NULL));

    /* The symbol for this schematic says which way the ports go */

    if (page->symschem != NULL && match_param(page->symschem, KEY_FILE) != NULL) {
	char *file = object_param(page->symschem, KEY_FILE);
	sym = get_symbol(file, out.dir, NULL, NULL);
	free(file);
    }
    else {
	char *file = (char *)malloc(strlen(name) + 5);
	char *found;

	sprintf(file, "%s.sym", name);
	found = call_tcl("xcircuit::xschem::find", file, out.dir);
	if (found != NULL) {
	    sym = get_symbol(found, out.dir, NULL, NULL);
	    free(found);
	}
	free(file);
    }

    result = write_schematic(&out, page, name, sym);
    while (result) {
	for (ref = out.refs; ref != NULL; ref = ref->next)
	    if (ref->write_sch && !ref->written) break;
	if (ref == NULL) break;
	ref->written = TRUE;
	if (ref->obj->symschem != page || strcmp(ref->name, name))
	    result = write_schematic(&out, ref->obj->symschem, ref->name, ref->sym);
    }

    comparing = FALSE;
    path = call_tcl("xcircuit::xschem::endexport", out.dir, NULL);
    if (path != NULL) {
	if (result) Fprintf(stdout, "%s\n", path);
	free(path);
    }
    while (symbols != NULL) {
	sym = symbols;
	symbols = sym->next;
	free_symbol(sym);
    }
    symbols = saved;
    while (out.refs != NULL) {
	ref = out.refs;
	out.refs = ref->next;
	free(ref->variant);
	if (ref->format != NULL) free(ref->format);
	if (ref->ref != NULL) free(ref->ref);
	free(ref);
    }

    if (out.nrotated > 0)
	Fprintf(stderr, "Warning:  %d item%s turned to the nearest 90 degrees.\n",
		out.nrotated, (out.nrotated > 1) ? "s were" : " was");
    if (out.nscaled > 0)
	Fprintf(stderr, "Warning:  %d xschem symbol%s drawn at the original size.\n",
		out.nscaled, (out.nscaled > 1) ? "s were" : " was");
    if (out.nimages > 0)
	Fprintf(stderr, "Warning:  Left out %d gradient%s or rotated image%s.\n",
		out.nimages, (out.nimages > 1) ? "s" : "", (out.nimages > 1) ? "s" : "");
    if (result)
	Wprintf("Wrote xschem schematic %s.sch, with %d subcircuit%s and %d symbol%s.",
		name, out.nsheets - 1, (out.nsheets == 2) ? "" : "s",
		out.nsymbols, (out.nsymbols == 1) ? "" : "s");
    else
	Wprintf("Could not write xschem schematic %s.sch", name);
    free(out.dir);
    return result;
}

#endif /* TCL_WRAPPER && !HAVE_PYTHON */
