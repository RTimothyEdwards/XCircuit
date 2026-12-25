/*----------------------------------------------------------------------*/
/* symbol.c --- Find the library symbol for a device in a netlist	*/
/*									*/
/* The "spice:" info label of a symbol is the pattern from which the	*/
/* netlister writes a device.  Here it is used in the other direction.	*/
/* For example, the label						*/
/*									*/
/*   spice:<class><index> %pD %pG %pS <subs> pdk__<model> w=<width>	*/
/*									*/
/* where <...> are parameters, shows that the symbol can be used for a	*/
/* device with four nodes, of which the last is not a pin but is kept	*/
/* in a parameter, and that "w" goes to the parameter "width".  If the	*/
/* model is an expression which picks one item of a list, as in		*/
/* "lindex {nfet_01v8 nfet_01v8_lvt} 0", then the symbol can be used	*/
/* for all of the models in the list.					*/
/*									*/
/* If the model is not from a list and has no fixed part, as in	*/
/*									*/
/*   spice:<class><index> %pD %pG %pS <subs> <model> w=<width>		*/
/*   spice:<class><index> %p1 %p2 <value><units>			*/
/*									*/
/* then the symbol can be used for any device with the same first	*/
/* letter.  These are used for the standard SPICE components, if there	*/
/* is no symbol for the specific model.					*/
/*									*/
/* This way everything that is known about a PDK is in its libraries,	*/
/* which must be loaded before reading the netlist.			*/
/*									*/
/* SPDX-License-Identifier: Apache-2.0					*/
/*----------------------------------------------------------------------*/

#ifdef ASG

#include <ctype.h>
#include "asg.h"

extern Globaldata xobjs;
extern char *GetCanonicalName(char *);

#define MAX_NODES 32
#define MAX_KEYS 32

/* Marks around the name of a parameter in the text of a label */

#define PBEGIN '\001'
#define PEND '\002'

typedef struct template_s {
    objectptr obj;
    char *classparam;		/* Parameter with the first letter, or NULL */
    char letter;		/* First letter */
    char *indexparam;		/* Parameter with the rest of the name */
    int nnodes;
    char *node[MAX_NODES];	/* Name of a pin or a parameter */
    char hidden[MAX_NODES];	/* Is a parameter */
    char *prefix;		/* Model name is this ... */
    char *modelparam;		/* ... and one of the choices, if not NULL */
    int nmodels;
    char **models;
    int nkeys;
    char *key[MAX_KEYS];	/* Such as "w" */
    char *param[MAX_KEYS];	/* Such as "width" */
    char *suffix[MAX_KEYS];	/* Units after the parameter, or empty */
    int type;			/* See asg_library_type() */
    int generic;		/* May be used for any model or value */
    char *unitsparam;		/* Parameter for the units of the value */
    struct template_s *next;
} template;

static template *templates = NULL;

/*----------------------------------------------------------------------*/

/* The text of a label, with the names of parameters marked */

static char *label_text(labelptr lab)
{
    stringpart *part;
    char *text = NULL, *add;
    int len = 0, n;

    for (part = lab->string; part != NULL; part = part->nextpart) {
	if (part->type == RETURN) add = " ";
	else if ((part->type == TEXT_STRING) || (part->type == PARAM_START))
	    add = (char *)part->data.string;
	else continue;
	if (add == NULL) continue;
	n = strlen(add);
	text = (text == NULL) ? malloc(n + 3) : realloc(text, len + n + 3);
	if (part->type == PARAM_START) text[len++] = PBEGIN;
	strcpy(text + len, add);
	len += n;
	if (part->type == PARAM_START) text[len++] = PEND;
	text[len] = 0;
    }
    return text;
}

/* If "text" starts with a parameter, return a copy of its name and set	*/
/* "rest" to what comes after it.					*/

static char *get_param_name(char *text, char **rest)
{
    char *end, *name;

    if ((*text != PBEGIN) || ((end = strchr(text, PEND)) == NULL)) return NULL;
    name = strdup(text + 1);
    name[end - text - 1] = 0;
    *rest = end + 1;
    return name;
}

/* Fill in the list of model names that a parameter can have */

static void get_choices(template *t)
{
    oparamptr ops = match_param(t->obj, t->modelparam);
    stringpart *part;
    char *list = NULL, *p, *end;

    if (ops == NULL) return;
    if (ops->type == XC_EXPR) {
	p = strstr(ops->parameter.expr, "lindex {");
	if (p != NULL) list = strdup(p + 8);
	if ((list != NULL) && ((end = strchr(list, '}')) != NULL)) *end = 0;
    }
    else if (ops->type == XC_STRING) {
	for (part = ops->parameter.string; part != NULL; part = part->nextpart)
	    if (part->type == TEXT_STRING) {
		list = strdup((char *)part->data.string);
		break;
	    }
    }
    if (list == NULL) return;
    for (p = strtok(list, " \t\n"); p != NULL; p = strtok(NULL, " \t\n")) {
	t->models = (char **)((t->models == NULL) ? malloc(sizeof(char *)) :
		realloc(t->models, (t->nmodels + 1) * sizeof(char *)));
	t->models[t->nmodels++] = strdup(p);
    }
    free(list);
}

/* Position of a pin of the symbol.  Returns FALSE if there is none. */

static int pin_at(objectptr obj, char *name, int *x, int *y)
{
    genericptr *pgen;

    for (pgen = obj->plist; pgen < obj->plist + obj->parts; pgen++)
	if (IS_LABEL(*pgen) && (TOLABEL(pgen)->pin == LOCAL) &&
		!textcomp(TOLABEL(pgen)->string, name, NULL)) {
	    *x = TOLABEL(pgen)->position.x;
	    *y = TOLABEL(pgen)->position.y;
	    return TRUE;
	}
    return FALSE;
}

/* Decide what a symbol is from the names and positions of its pins */

static int symbol_type(template *t)
{
    int x, y, x2, y2;

    if (pin_at(t->obj, "G", &x, &y) && pin_at(t->obj, "D", &x, &y) &&
		pin_at(t->obj, "S", &x2, &y2))
	return (y2 > y) ? ASG_PMOS : ASG_NMOS;
    if (pin_at(t->obj, "B", &x, &y) && pin_at(t->obj, "C", &x, &y) &&
		pin_at(t->obj, "E", &x2, &y2))
	return (y2 > y) ? ASG_PNP : ASG_NPN;
    return ASG_OTHER;
}

static void free_template(template *t)
{
    int i;

    if (t->classparam) free(t->classparam);
    if (t->indexparam) free(t->indexparam);
    if (t->modelparam) free(t->modelparam);
    if (t->prefix) free(t->prefix);
    if (t->unitsparam) free(t->unitsparam);
    for (i = 0; i < t->nnodes; i++) free(t->node[i]);
    for (i = 0; i < t->nmodels; i++) free(t->models[i]);
    if (t->models) free(t->models);
    for (i = 0; i < t->nkeys; i++) {
	free(t->key[i]);
	free(t->param[i]);
	free(t->suffix[i]);
    }
    free(t);
}

/* Take apart a label.  Returns NULL if it does not describe a device	*/
/* with a model.							*/

static template *read_template(objectptr obj, char *text)
{
    template *t;
    char *p, *word[MAX_NODES + MAX_KEYS + 2], *rest, *eq;
    int i, n = 0, last = 0, used;
    oparamptr ops;

    t = (template *)calloc(1, sizeof(template));
    t->obj = obj;
    for (p = strtok(text, " \t\n"); (p != NULL) && (n < MAX_NODES + MAX_KEYS);
		p = strtok(NULL, " \t\n")) {
	if (!strcmp(p, "+")) continue;
	word[n++] = p;
    }
    if (n < 2) goto bad;

    /* Device name */

    p = word[0];
    if ((t->classparam = get_param_name(p, &rest)) != NULL) p = rest;
    else t->letter = *p++;
    if ((t->indexparam = get_param_name(p, &rest)) == NULL) {
	/* There is only one parameter, which is the whole name */
	if (t->classparam == NULL) goto bad;
	t->indexparam = t->classparam;
	t->classparam = NULL;
    }

    /* The last word without a "=" is the model, and nodes are before it */

    for (i = 1; i < n; i++)
	if (strchr(word[i], '=') == NULL) last = i;
    if ((last < 2) || (last > MAX_NODES)) goto bad;
    for (i = 1; i < last; i++) {
	if (strchr(word[i], '=') != NULL) goto bad;
	if (!strncmp(word[i], "%p", 2)) t->node[t->nnodes] = strdup(word[i] + 2);
	else {
	    t->node[t->nnodes] = get_param_name(word[i], &rest);
	    if (t->node[t->nnodes] == NULL) goto bad;
	    t->hidden[t->nnodes] = TRUE;
	    if (*rest != 0) {
		t->nnodes++;
		goto bad;
	    }
	}
	t->nnodes++;
    }

    /* A model name must have some fixed part, or come from a list.	*/
    /* Otherwise, this is a value, as for a resistor.			*/

    p = strchr(word[last], PBEGIN);
    if (*word[last] == '%') goto bad;
    t->prefix = strdup(word[last]);
    if (p != NULL) {
	t->prefix[p - word[last]] = 0;
	if ((t->modelparam = get_param_name(p, &rest)) == NULL) goto bad;
	if (*t->prefix == 0) {
	    ops = match_param(obj, t->modelparam);
	    if ((ops != NULL) && (ops->type == XC_STRING)) {
		t->generic = TRUE;
		if (*rest != 0) t->unitsparam = get_param_name(rest, &rest);
	    }
	    else if ((ops == NULL) || (ops->type != XC_EXPR)) goto bad;
	}
	if (!t->generic) get_choices(t);
	if ((*rest != 0) || (!t->generic && (t->nmodels == 0))) goto bad;
    }

    for (i = last + 1; i < n; i++) {
	eq = strchr(word[i], '=');
	used = t->nkeys;
	if (used == MAX_KEYS) break;
	if ((t->param[used] = get_param_name(eq + 1, &rest)) == NULL) continue;
	*eq = 0;
	t->key[used] = strdup(word[i]);
	t->suffix[used] = strdup(rest);
	t->nkeys++;
    }
    t->type = symbol_type(t);

    /* The first letter of the device name is the default of a parameter */
    if (t->classparam != NULL) {
	ops = match_param(obj, t->classparam);
	if ((ops != NULL) && (ops->type == XC_STRING) &&
		(ops->parameter.string != NULL) &&
		(ops->parameter.string->type == TEXT_STRING))
	    t->letter = *ops->parameter.string->data.string;
    }
    return t;

bad:
    free_template(t);
    return NULL;
}

/*----------------------------------------------------------------------*/
/* Read the labels of all loaded libraries, and forget them again	*/
/*----------------------------------------------------------------------*/

void asg_close_library(void)
{
    template *t;

    while ((t = templates) != NULL) {
	templates = t->next;
	free_template(t);
    }
}

void asg_open_library(void)
{
    int i, j;
    objectptr obj;
    genericptr *pgen;
    template *t;
    char *text, *p;

    asg_close_library();
    for (i = 0; i < xobjs.numlibs; i++)
	for (j = 0; j < xobjs.userlibs[i].number; j++) {
	    obj = *(xobjs.userlibs[i].library + j);
	    if (!strncmp(obj->name, "asg_spice::", 11)) continue;
	    for (pgen = obj->plist; pgen < obj->plist + obj->parts; pgen++) {
		if (!IS_LABEL(*pgen) || (TOLABEL(pgen)->pin != INFO)) continue;
		text = label_text(TOLABEL(pgen));
		if (text == NULL) continue;

		/* "spice:" or "spice1:", but not "spice@1:" or "spice-1:" */
		p = text;
		if (!strncmp(p, "spice", 5)) {
		    for (p += 5; isdigit(*p); p++);
		    if (*p == ':') {
			t = read_template(obj, p + 1);
			if (t != NULL) {
			    t->next = templates;
			    templates = t;
			}
		    }
		}
		free(text);
	    }
	}
}

/*----------------------------------------------------------------------*/

/* Returns the index of a model name in the template, or -1 */

static int find_model(template *t, char *model)
{
    int i, len = strlen(t->prefix);

    if (strncasecmp(model, t->prefix, len)) return -1;
    if (t->modelparam == NULL) return (model[len] == 0) ? 0 : -1;
    for (i = 0; i < t->nmodels; i++)
	if (!strcasecmp(model + len, t->models[i])) return i;
    return -1;
}

static char *find_key(char *key, int nkeys, char **keys, char **values)
{
    int i;

    for (i = 0; i < nkeys; i++)
	if (!strcasecmp(keys[i], key)) return values[i];
    return NULL;
}

/* "mult" (sky130) and "par" (gf180mcu) repeat the value of "m", for the	*/
/* mismatch model.							*/

#define IS_MULT(k) (!strcasecmp(k, "m") || !strcasecmp(k, "mult") || \
	!strcasecmp(k, "par"))

/* True if all of the parameters can be shown without a conflict.  This	*/
/* is not so if the multiplier has no place, if two keys with different	*/
/* values go to the same parameter, or if an expression would go to a	*/
/* parameter which can only be a number.				*/

static int keys_fit(template *t, int nkeys, char **keys, char **values)
{
    int i, j, has_m = FALSE;
    char *a, *b, *end;
    oparamptr ops;

    for (i = 0; i < t->nkeys; i++) {
	if (!strcasecmp(t->key[i], "m")) has_m = TRUE;
	if ((a = find_key(t->key[i], nkeys, keys, values)) == NULL) continue;
	ops = match_param(t->obj, t->param[i]);
	if ((ops != NULL) && ((ops->type == XC_INT) || (ops->type == XC_FLOAT))) {
	    strtod(a, &end);
	    if ((end == a) || (*end != 0)) return FALSE;
	}
	for (j = 0; j < i; j++) {
	    if (strcmp(t->param[i], t->param[j])) continue;
	    if (IS_MULT(t->key[i]) && IS_MULT(t->key[j])) continue;
	    b = find_key(t->key[j], nkeys, keys, values);
	    if ((b != NULL) && (atof(a) != atof(b))) return FALSE;
	}
    }
    a = find_key("m", nkeys, keys, values);
    return (has_m || (a == NULL) || (atof(a) == 1.0)) ? TRUE : FALSE;
}

/* Find the best symbol.  A symbol which hides some nodes is used if	*/
/* they are supplies, so that nothing is lost by not showing them.	*/

static template *find_template(char *model, int nnodes, char **nodes,
	int nkeys, char **keys, char **values, int *choice)
{
    template *t, *best = NULL;
    int i, k, score, bestscore = 0;

    for (t = templates; t != NULL; t = t->next) {
	if (t->generic || (t->nnodes != nnodes)) continue;
	if ((k = find_model(t, model)) < 0) continue;
	if (!keys_fit(t, nkeys, keys, values)) continue;
	score = 1000;
	for (i = 0; (nodes != NULL) && (i < nnodes); i++) {
	    if (!t->hidden[i]) continue;
	    if ((t->type == ASG_NMOS) || (t->type == ASG_PMOS))
		k = asg_bulk_supply(nodes[i], t->type == ASG_PMOS);
	    else k = (asg_supply_net(nodes[i]) != SUPPLY_NONE);
	    score += k ? 1 : -10;
	}
	if ((best != NULL) && (score <= bestscore)) continue;
	best = t;
	bestscore = score;
	*choice = find_model(t, model);
    }
    return best;
}

/* Type of the device, or ASG_NONE if there is no symbol for it */

int asg_library_type(char *model, int nnodes)
{
    int choice;
    template *t = find_template(model, nnodes, NULL, 0, NULL, NULL, &choice);

    return (t == NULL) ? ASG_NONE : t->type;
}

/* True if the symbol for a model can show a multiplier */

int asg_library_multiplies(char *model, int nnodes)
{
    int i, choice;
    template *t = find_template(model, nnodes, NULL, 0, NULL, NULL, &choice);

    if (t != NULL)
	for (i = 0; i < t->nkeys; i++)
	    if (!strcasecmp(t->key[i], "m")) return TRUE;
    return FALSE;
}

/* Direction of one node of a device, going by the side of the symbol	*/
/* that it is on:  Outputs are on the right.  Returns PIN_UNKNOWN if the */
/* symbol does not have both inputs and outputs, or does not show it.	*/

int asg_library_direction(char *model, int nnodes, int number)
{
    template *t;
    int i, choice, x, y, in = 0, out = 0, result = PIN_UNKNOWN;

    t = find_template(model, nnodes, NULL, 0, NULL, NULL, &choice);
    if ((t == NULL) || (t->type != ASG_OTHER)) return PIN_UNKNOWN;
    for (i = 0; i < nnodes; i++) {
	if (t->hidden[i] || !pin_at(t->obj, t->node[i], &x, &y)) continue;
	if ((x > 0) && (x > abs(y))) out++;
	else in++;
	if (i == number) result = ((x > 0) && (x > abs(y))) ? PIN_OUTPUT : PIN_INPUT;
    }
    return ((in > 0) && (out > 0)) ? result : PIN_UNKNOWN;
}

/* Remove units which the symbol has in its label */

static char *remove_suffix(char *value, char *suffix)
{
    char *copy = strdup(value);
    int n = strlen(copy) - strlen(suffix);

    if ((n > 0) && (*suffix != 0) && !strcasecmp(copy + n, suffix)) copy[n] = 0;
    return copy;
}

/* Find a symbol for any device with the given first letter.  "type" is	*/
/* the type of a transistor.  Every parameter that the symbol writes to	*/
/* the netlist must be known, except those which are normally 1, and	*/
/* all of the hidden nodes must be the usual supply.			*/

static template *find_generic(char letter, int type, int nnodes, char **nodes,
	int nkeys, char **keys, char **values)
{
    template *t, *best = NULL;
    int i, score, bestscore = 0;

    for (t = templates; t != NULL; t = t->next) {
	if (!t->generic || (t->nnodes != nnodes) || (t->type != type)) continue;
	if (toupper(t->letter) != toupper(letter)) continue;
	if (!keys_fit(t, nkeys, keys, values)) continue;
	for (i = 0; i < t->nkeys; i++) {
	    if (IS_MULT(t->key[i]) || !strcasecmp(t->key[i], "nf")) continue;
	    if (find_key(t->key[i], nkeys, keys, values) == NULL) break;
	}
	if (i < t->nkeys) continue;
	for (i = 0; i < nnodes; i++) {
	    if (!t->hidden[i]) continue;
	    if ((type == ASG_NMOS) || (type == ASG_PMOS)) {
		if (!asg_bulk_supply(nodes[i], type == ASG_PMOS)) break;
	    }
	    else if (asg_supply_net(nodes[i]) == SUPPLY_NONE) break;
	}
	if (i < nnodes) continue;

	/* Among equals, take the one which shows the most parameters, and */
	/* then the newest of the standard libraries.			   */
	score = 4 * t->nkeys;
	if (!strncmp(t->obj->name, "analoglib3::", 12)) score += 3;
	else if (strncmp(t->obj->name, "analoglib2::", 12)) score += 2;
	if ((best == NULL) || (score > bestscore)) {
	    best = t;
	    bestscore = score;
	}
    }
    return best;
}

/* Divide a value such as "36.1f" into a number and units */

static void add_value_and_units(template *t, char *value)
{
    static char *units[] = {"meg", "f", "p", "n", "u", "m", "k", "g", "t", NULL};
    char *end, *number;
    int i;

    strtod(value, &end);
    if ((end != value) && (*end != 0))
	for (i = 0; units[i] != NULL; i++)
	    if (!strcasecmp(end, units[i])) {
		number = strdup(value);
		number[end - value] = 0;
		asg_add_param(t->modelparam, number);
		asg_add_param(t->unitsparam, end);
		free(number);
		return;
	    }
    asg_add_param(t->modelparam, value);
    asg_add_param(t->unitsparam, "");
}

/* Add a device with a symbol from a library.  Returns FALSE if there is */
/* none.								*/

static void add_template_device(template *t, char *name, char *model, int choice,
	int nnodes, char **nodes, int nkeys, char **keys, char **values)
{
    oparamptr ops;
    char text[8], *value, *expr;
    int i, j, len;

    asg_add_device(name, t->obj->name);
    if (t->classparam != NULL) {
	sprintf(text, "%c", toupper(*name));
	asg_add_param(t->classparam, text);
	name++;
    }
    else if (toupper(*name) == toupper(t->letter)) name++;
    asg_add_param(t->indexparam, name);

    if (t->unitsparam != NULL) add_value_and_units(t, model);
    else if (t->generic) asg_add_param(t->modelparam, model);
    else if (t->modelparam != NULL) {
	ops = match_param(t->obj, t->modelparam);
	if (ops->type == XC_EXPR) {
	    for (len = 32, i = 0; i < t->nmodels; i++) len += strlen(t->models[i]) + 1;
	    expr = (char *)malloc(len);
	    strcpy(expr, "lindex {");
	    for (i = 0; i < t->nmodels; i++) {
		if (i > 0) strcat(expr, " ");
		strcat(expr, t->models[i]);
	    }
	    sprintf(expr + strlen(expr), "} %d", choice);
	    asg_add_param(t->modelparam, expr);
	    free(expr);
	}
	else asg_add_param(t->modelparam, t->models[choice]);
    }

    for (i = 0; i < nnodes; i++) {
	if (t->hidden[i]) asg_add_param(t->node[i], nodes[i]);
	else asg_add_pin(t->node[i], nodes[i]);
    }

    for (i = 0; i < t->nkeys; i++) {
	if ((value = find_key(t->key[i], nkeys, keys, values)) == NULL) continue;
	ops = match_param(t->obj, t->param[i]);
	if ((ops == NULL) || (ops->type == XC_EXPR)) continue;

	/* "m" has priority over "mult" for the same parameter */
	for (j = 0; j < t->nkeys; j++)
	    if ((j != i) && !strcmp(t->param[i], t->param[j]) &&
			(find_key(t->key[j], nkeys, keys, values) != NULL) &&
			!strcasecmp(t->key[j], "m")) break;
	if (j < t->nkeys) continue;
	value = remove_suffix(value, t->suffix[i]);
	asg_add_param(t->param[i], value);
	free(value);
    }
}

int asg_add_library_device(char *name, char *model, int nnodes, char **nodes,
	int nkeys, char **keys, char **values)
{
    template *t;
    int choice;

    t = find_template(model, nnodes, nodes, nkeys, keys, values, &choice);
    if (t == NULL) return FALSE;
    add_template_device(t, name, model, choice, nnodes, nodes, nkeys, keys, values);
    return TRUE;
}

/* The same for a standard SPICE component of any model or value */

int asg_add_generic_device(char *name, int type, char *model, int nnodes,
	char **nodes, int nkeys, char **keys, char **values)
{
    template *t;

    t = find_generic(*name, type, nnodes, nodes, nkeys, keys, values);
    if (t == NULL) return FALSE;
    add_template_device(t, name, model, 0, nnodes, nodes, nkeys, keys, values);
    return TRUE;
}

#endif /* ASG */
