/* xcircspice.c --- implements routine ReadSpice() for xcircuit
 * SPICE import.
 * Conrad Ziesler, Tim Edwards
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>

#include "debug.h"
#include "scanner.h"
#include "netlist_spice.h"

#ifdef TCL_WRAPPER
#define fprintf tcl_printf
#endif

/*--------------------------------------------------------------*/
/* Get the node name from a node structure.  Netgen may join	*/
/* the names of shorted nets with commas.  In xcircuit, that is	*/
/* a bundle of different nets, so use an underscore instead.	*/
/*--------------------------------------------------------------*/

char *node(node_t n)
{
  char *p;
  for (p = n->str; *p != '\0'; p++)
    if (*p == ',') *p = '_';
  return n->str;
}

/*--------------------------------------------------------------*/
/* Make a pass through the internal representation of the	*/
/* SPICE input file and translate to the internal		*/
/* representation of the schematic generator (see asg.c).	*/
/*--------------------------------------------------------------*/

extern void asg_clear(void);
extern void asg_add_device(char *, char *);
extern void asg_add_pin(char *, char *);
extern void asg_add_pin_number(int, char *);
extern void asg_add_param(char *, char *);
extern void asg_open_library(void);
extern void asg_close_library(void);
extern int asg_library_type(char *, int);
extern int asg_library_multiplies(char *, int);
extern int asg_library_direction(char *, int, int);
extern int asg_add_library_device(char *, char *, int, char **, int, char **, char **);
extern int asg_add_generic_device(char *, int, char *, int, char **, int, char **,
	char **);

/* Parameters:  device index is the name without its leading letter;	*/
/* "36.1fF" is split into value "36.1" and units "f".			*/

static void add_index(char *name)
{
   asg_add_param("index", name + 1);
}

static void add_value(char *str)
{
   char val[64], units[8];
   char *p;
   strtod(str, &p);
   if (p == str || (p - str) > 60) {
      asg_add_param("value", str);
      asg_add_param("units", "");
      return;
   }
   strncpy(val, str, p - str);
   val[p - str] = 0;
   units[0] = 0;
   if (!strncmp(p, "meg", 3)) strcpy(units, "meg");
   else if (*p && strchr("fpnumkgt", *p)) { units[0] = *p; units[1] = 0; }
   asg_add_param("value", val);
   asg_add_param("units", units);
}

/* The parser skips the quote at the start of a value like 'wp*2', but	*/
/* not the one at the end.						*/

static char *card_text(card_t *cp)
{
   return ((cp->val != NULL) && (cp->val[-1] == '\'')) ? cp->val - 1 : cp->val;
}

static char *card_value(card_t *cp, char *key)
{
   for (; cp != NULL; cp = cp->next)
      if (cp->str && cp->val && !strcmp(cp->str, key)) return card_text(cp);
   return NULL;
}

/*--------------------------------------------------------------*/
/* Devices are drawn with symbols from the loaded libraries;	*/
/* see asg/symbol.c.  Those that are written as subcircuits and	*/
/* have no symbol are drawn as boxes.  Those that start with a	*/
/* standard SPICE letter use a symbol for any model or value,	*/
/* from AnalogLib3 or AnalogLib2 if possible.  The library	*/
/* asg_spice has what is missing from those.			*/
/*--------------------------------------------------------------*/

/* The source and drain of a MOSFET can be exchanged, except in the	*/
/* high-voltage types with an extended drain.				*/

static int is_symmetric(char *model)
{
    static char *extended[] = {"20v0", "16v0", "asym", "ldmos", NULL};
    char **ep;

    for (ep = extended; *ep != NULL; ep++)
	if (strstr(model, *ep) != NULL) return 0;
    return 1;
}

extern int asg_bulk_supply(char *, int);

/* Netlists from a layout have the source and drain in any order.  If	*/
/* one of them is the supply, then it is the source.			*/

static void fix_source(int ptype, node_t *nodes, char *model)
{
    node_t drain = nodes[0];

    if (asg_bulk_supply(node(drain), ptype) &&
		!asg_bulk_supply(node(nodes[2]), ptype) && is_symmetric(model)) {
	nodes[0] = nodes[2];
	nodes[2] = drain;
    }
}

/* Add a MOSFET.  The bulk pin is only drawn if it is not connected to	*/
/* the supply that is usual for the type of device.			*/

static void add_mosfet(char *name, int ptype, node_t *nodes)
{
    char *bulk = node(nodes[3]);
    char *drain = node(nodes[0]), *source = node(nodes[2]);

    if (asg_bulk_supply(bulk, ptype)) {
	asg_add_device(name, ptype ? "PMOS3" : "NMOS3");
	asg_add_pin("D", drain);
	asg_add_pin("G", node(nodes[1]));
	asg_add_pin("S", source);
	asg_add_param("bulk", bulk);
    }
    else {
	asg_add_device(name, ptype ? "PMOS" : "MSFET");
	asg_add_pin("D", drain);
	asg_add_pin("G", node(nodes[1]));
	asg_add_pin("S", source);
	asg_add_pin("B", bulk);
    }
}

/* What a device is.  The same as in asg/asg.h */

enum { ASG_NONE = 0, ASG_NMOS, ASG_PMOS, ASG_NPN, ASG_PNP, ASG_OTHER };

static int is_empty(subckt_t *ckt)
{
    return (ckt->nm + ckt->nc + ckt->nr + ckt->nl + ckt->nv + ckt->ni +
		ckt->nx) == 0;
}

/* Get the model name.  If it is followed by a number (the area of a	*/
/* diode or bipolar transistor) then the parser took it for a node.	*/

static char *call_model(x_t *xp, int nodes)
{
    char *sub = xp->rest->str;

    if (!strncmp(xp->deck->card->str, "x~", 2) && (xp->nn > nodes) &&
		(isdigit(*sub) || (*sub == '.'))) return node(xp->nodes[xp->nn - 1]);
    return sub;
}

/* The model name together with the area, if there is one.  Must be freed. */

static char *model_text(x_t *xp, int nodes)
{
    char *model = call_model(xp, nodes), *sub = xp->rest->str, *text;

    text = (char *)malloc(strlen(model) + strlen(sub) + 2);
    strcpy(text, model);
    if (model != sub) {
	strcat(text, " ");
	strcat(text, sub);
    }
    return text;
}

/* Number of nodes, not counting a model which was taken for one */

static int call_nodes(x_t *xp, int nodes)
{
    return (call_model(xp, nodes) == xp->rest->str) ? xp->nn : xp->nn - 1;
}

/* The parser knows diodes and bipolar transistors as subcircuit calls;	*/
/* see read_deck().  Returns the letter "d" or "q", or 0.		*/

static char spice_letter(x_t *xp)
{
    char *name = xp->deck->card->str;

    return strncmp(name, "x~", 2) ? 0 : name[2];
}

/* Find the type of a subcircuit call, or ASG_NONE if it is not a device */
/* with a symbol.  Magic makes cells with names that start with that of	*/
/* a device;  they are defined in the file, and so are not devices.	*/

static int device_type(x_t *xp)
{
    switch (spice_letter(xp)) {
	case 'd': return ASG_OTHER;
	case 'q':
	    return (strstr(call_model(xp, 3), "pnp") != NULL) ? ASG_PNP : ASG_NPN;
    }
    if ((xp->xp != NULL) && !is_empty(xp->xp)) return ASG_NONE;
    return asg_library_type(xp->rest->str, xp->nn);
}

/* Index of a device in a subcircuit call:  "XM3" is drawn as M3 */

static char *call_index(char *name, char letter)
{
    if (*name == 'x') {
	name++;
	if (*name == '~') name++;
	if (*name != letter) return name;
    }
    return name + 1;
}

/* Get the multiplier of a device.  Returns 0 if it is not a number */

static double get_mult(card_t *cp)
{
    char *m = card_value(cp, "m"), *end;
    double value;

    if (m == NULL) return 1.0;
    value = strtod(m, &end);
    return ((end == m) || (*end != 0)) ? 0.0 : value;
}

/* The multiplier is one parameter, "m=4", so that nothing is drawn	*/
/* when it is not needed.						*/

static void add_mult(double mult, card_t *cp)
{
    char text[128];

    if (mult == 1.0) return;
    if (mult == 0.0) snprintf(text, sizeof(text), "m=%s", card_value(cp, "m"));
    else snprintf(text, sizeof(text), "m=%g", mult);
    asg_add_param("mult", text);
}

/* Use a library symbol for a device, if there is one */

#define MAX_LIB_KEYS 32

/* If "type" is not ASG_NONE then a symbol for any model or value will do */

static int add_library_device(char *name, int type, char *model, int nn,
	node_t *nodes, card_t *card, double mult)
{
    char **names, *keys[MAX_LIB_KEYS], *values[MAX_LIB_KEYS], total[32];
    card_t *cp;
    int i, n = 0, result;

    /* The names given to D and Q cards by read_deck() */
    if (!strncmp(name, "x~", 2)) name += 2;

    /* The total multiplier of devices in parallel replaces its own */
    if (mult > 0.0) {
	snprintf(total, sizeof(total), "%g", mult);
	keys[n] = "m";
	values[n++] = total;
    }
    for (cp = card; (cp != NULL) && (n < MAX_LIB_KEYS); cp = cp->next) {
	if ((cp->str == NULL) || (cp->val == NULL)) continue;
	if (!strcmp(cp->str, "mult") || !strcmp(cp->str, "par") ||
			((mult > 0.0) && !strcmp(cp->str, "m")))
	    continue;
	keys[n] = cp->str;
	values[n++] = card_text(cp);
    }
    names = (char **)malloc((nn + 1) * sizeof(char *));
    for (i = 0; i < nn; i++) names[i] = node(nodes[i]);
    result = asg_add_library_device(name, model, nn, names, n, keys, values);
    if (!result && (type != ASG_NONE))
	result = asg_add_generic_device(name, type, model, nn, names, n, keys, values);
    free(names);
    return result;
}

static void add_call(x_t *, double, int);

/* Devices other than transistors which are written as subcircuits, and	*/
/* diodes								*/

static void add_other(x_t *xp, double mult)
{
    char *name = xp->deck->card->str, *text;
    card_t *card = xp->deck->card;

    if (add_library_device(name, ASG_NONE, call_model(xp, 2), call_nodes(xp, 2),
		xp->nodes, card, mult)) return;

    if ((spice_letter(xp) == 'd') && (xp->nn >= 2)) {
	text = model_text(xp, 2);
	if (add_library_device(name, ASG_OTHER, text, 2, xp->nodes, card, mult)) {
	    free(text);
	    return;
	}
	asg_add_device(name, "DIODE");
	asg_add_pin("P", node(xp->nodes[0]));
	asg_add_pin("M", node(xp->nodes[1]));
	asg_add_param("index", call_index(name, 'd'));
	asg_add_param("model", text);
	add_mult(mult, card);
	free(text);
    }
    else
	/* The symbol cannot show all of the parameters */
	add_call(xp, mult, 0);
}

/*--------------------------------------------------------------*/
/* Transistors.  Those which are in parallel and have the same	*/
/* parameters are drawn as one symbol with a multiplier.	*/
/*--------------------------------------------------------------*/

typedef struct {
    char *name;
    int type;			/* ASG_NMOS, ASG_PMOS, ASG_NPN, or ASG_PNP */
    int nn;			/* Number of nodes used, 4 or 3 */
    int nall;			/* Number of nodes in the netlist */
    node_t *nodes;
    char *model;
    char *text;			/* Model and area */
    card_t *card;		/* Where to look for parameters */
    double mult;		/* Total multiplier, 0 if not a number */
    int merged;			/* Is part of another transistor */
    int strip;			/* Drop the array index from the name */
    int spice;			/* Is an "M" or "Q" device */
    x_t *call;			/* The subcircuit call, if it is not */
} tran_t;

/* Parameters that must be the same.  Areas and perimeters are not	*/
/* checked, because they depend on how the layout shares diffusions.	*/

static char *tranparams[] = {"w", "l", "nf", "ng", NULL};

static int same_value(char *a, char *b)
{
    char *enda, *endb;
    double va, vb;

    if ((a == NULL) || (b == NULL)) return a == b;
    if (!strcmp(a, b)) return 1;
    va = strtod(a, &enda);
    vb = strtod(b, &endb);
    return (enda != a) && (endb != b) && (va == vb) && !strcmp(enda, endb);
}

static int is_parallel(tran_t *a, tran_t *b)
{
    int i;

    if ((a->nn != b->nn) || (a->nodes[1] != b->nodes[1])) return 0;
    if ((a->nodes[0] != b->nodes[0]) || (a->nodes[2] != b->nodes[2])) {
	if ((a->nn != 4) || !is_symmetric(a->model) || (a->nodes[0] != b->nodes[2]) ||
		(a->nodes[2] != b->nodes[0])) return 0;
    }
    if (a->nall != b->nall) return 0;
    for (i = 3; i < a->nall; i++)
	if (a->nodes[i] != b->nodes[i]) return 0;
    if ((a->mult == 0.0) || (b->mult == 0.0)) return 0;
    if (strcmp(a->text, b->text)) return 0;
    for (i = 0; tranparams[i] != NULL; i++)
	if (!same_value(card_value(a->card, tranparams[i]),
		card_value(b->card, tranparams[i]))) return 0;
    return 1;
}

/* Length of a device name without an array index such as "[3]" */

static int base_length(char *name)
{
    char *p = strrchr(name, '[');

    return ((p == NULL) || (p == name)) ? strlen(name) : p - name;
}

static void merge_parallel(tran_t *tr, int n)
{
    int i, j, len;

    for (i = 0; i < n; i++) {
	if (tr[i].merged) continue;
	for (j = i + 1; j < n; j++) {
	    if (tr[j].merged || !is_parallel(tr + i, tr + j)) continue;
	    tr[i].mult += tr[j].mult;
	    tr[j].merged = 1;
	}
    }

    /* If all of "M1[3:0]" was combined then call it "M1" */
    for (i = 0; i < n; i++) {
	len = base_length(tr[i].name);
	if (tr[i].merged || (tr[i].name[len] == 0)) continue;
	tr[i].strip = 1;
	for (j = 0; j < n; j++)
	    if ((j != i) && !tr[j].merged && (base_length(tr[j].name) == len) &&
			!strncmp(tr[i].name, tr[j].name, len)) tr[i].strip = 0;
    }
}

static void add_transistor(tran_t *tr)
{
    char *name = strdup(tr->name);

    if (tr->strip) name[base_length(name)] = 0;
    if (tr->nn == 4) fix_source(tr->type == ASG_PMOS, tr->nodes, tr->model);
    if (add_library_device(name, ASG_NONE, tr->model, tr->nall, tr->nodes,
		tr->card, tr->mult) ||
		(tr->spice && add_library_device(name, tr->type, tr->text,
		tr->nall, tr->nodes, tr->card, tr->mult))) {
	free(name);
	return;
    }
    if (!tr->spice) {
	/* The symbol cannot show all of the parameters */
	add_call(tr->call, tr->mult, tr->strip);
	free(name);
	return;
    }
    if (tr->nn == 4)
	add_mosfet(name, tr->type == ASG_PMOS, tr->nodes);
    else {
	asg_add_device(name, (tr->type == ASG_PNP) ? "PNP" : "NPN");
	asg_add_pin("C", node(tr->nodes[0]));
	asg_add_pin("B", node(tr->nodes[1]));
	asg_add_pin("E", node(tr->nodes[2]));
    }

    asg_add_param("index", call_index(name, (tr->nn == 4) ? 'm' : 'q'));
    asg_add_param("model", tr->text);
    asg_add_param("width", card_value(tr->card, "w"));
    asg_add_param("length", card_value(tr->card, "l"));
    add_mult(tr->mult, tr->card);
    free(name);
}

/*--------------------------------------------------------------*/
/* Subcircuits which have already been drawn, in the order that	*/
/* they were finished.						*/
/*--------------------------------------------------------------*/

typedef struct cell_st {
    subckt_t *ckt;
    char *name;			/* Name in the SPICE file */
    char *symbol;		/* Name of the xcircuit object */
    int npins;
    char **pins;
    char *dirs;			/* Direction of each pin;  see below */
    struct cell_st *next;
} cell_t;

extern char *asg_make_symbol(char *, int, char **, char *);
extern void asg_finish_import(void);
extern int asg_supply_net(char *);
extern char *asg_find_symbol(char *);
extern int asg_new_page(int, int);
extern void asg_goto_page(int);
extern void asg_route_page(void);
extern void asg_finish_subckt(char *, int, char **);

static cell_t *cells = NULL;

static cell_t *find_cell(subckt_t *ckt, char *name)
{
    cell_t *cp;

    for (cp = cells; cp != NULL; cp = cp->next)
	if ((ckt != NULL) ? (cp->ckt == ckt) :
		((cp->ckt == NULL) && !strcmp(cp->name, name))) return cp;
    return NULL;
}

/* Record a cell.  "pins" is NULL to number the pins from 1 */

static cell_t *new_cell(subckt_t *ckt, char *name, int npins, node_t *pins)
{
    cell_t *cp = (cell_t *)calloc(1, sizeof(cell_t));
    char number[16];
    int i;

    cp->ckt = ckt;
    cp->name = strdup(name);
    cp->npins = npins;
    cp->pins = (char **)malloc((npins + 1) * sizeof(char *));
    cp->dirs = (char *)calloc(npins + 1, sizeof(char));
    for (i = 0; i < npins; i++) {
	sprintf(number, "%d", i + 1);
	cp->pins[i] = strdup((pins != NULL) ? node(pins[i]) : number);
    }
    cp->next = cells;
    cells = cp;
    return cp;
}

static void free_cells(void)
{
    cell_t *cp;
    int i;

    while ((cp = cells) != NULL) {
	cells = cp->next;
	for (i = 0; i < cp->npins; i++) free(cp->pins[i]);
	free(cp->pins);
	free(cp->dirs);
	free(cp->name);
	free(cp);
    }
}

/* Subcircuit calls in parallel are also combined, if they have the	*/
/* same parameters.  Symbols from a library have no multiplier.		*/

static int same_call(x_t *a, x_t *b)
{
    card_t *ca, *cb;
    int i;

    if (a->nn != b->nn) return 0;
    for (i = 0; i < a->nn; i++)
	if (a->nodes[i] != b->nodes[i]) return 0;
    if (strcmp(a->rest->str, b->rest->str)) return 0;
    if ((get_mult(a->rest) == 0.0) || (get_mult(b->rest) == 0.0)) return 0;
    for (ca = a->rest->next, cb = b->rest->next; ca && cb;
		ca = ca->next, cb = cb->next) {
	if ((ca->str == NULL) || (cb->str == NULL)) return 0;
	if (strcmp(ca->str, cb->str)) return 0;
	if (!strcmp(ca->str, "m")) continue;
	if (!strcmp(ca->str, "ad") || !strcmp(ca->str, "as") ||
		!strcmp(ca->str, "pd") || !strcmp(ca->str, "ps")) continue;
	if ((ca->val == NULL) || (cb->val == NULL)) {
	    if (ca->val != cb->val) return 0;
	}
	else if (strcmp(ca->val, cb->val)) return 0;
    }
    return (ca == NULL) && (cb == NULL);
}

/* Parameters of a subcircuit call are shown below its symbol, together	*/
/* with the multiplier.  Leave out those that only have to do with the	*/
/* layout of a transistor.						*/

static void add_call_params(x_t *xp, double mult)
{
    static char *skip[] = {"m", "mult", "par", "ad", "as", "pd", "ps", "nrd", "nrs",
	"sa", "sb", "sd", NULL};
    char *text, **sp, number[32];
    card_t *cp;
    int len = 64;

    for (cp = xp->rest->next; cp != NULL; cp = cp->next)
	len += strlen(cp->str) + (cp->val ? strlen(cp->val) : 0) + 3;
    text = (char *)malloc(len);
    *text = 0;
    for (cp = xp->rest->next; cp != NULL; cp = cp->next) {
	if (cp->val == NULL) continue;
	for (sp = skip; *sp != NULL; sp++)
	    if (!strcmp(cp->str, *sp)) break;
	if (*sp != NULL) continue;
	if (*text != 0) strcat(text, " ");
	sprintf(text + strlen(text), "%s=%s", cp->str, card_text(cp));
    }
    if (mult != 1.0) {
	if (*text != 0) strcat(text, " ");
	if (mult == 0.0) sprintf(text + strlen(text), "m=%s", card_value(xp->rest, "m"));
	else {
	    snprintf(number, sizeof(number), "m=%g", mult);
	    strcat(text, number);
	}
    }
    if (*text != 0) asg_add_param("mult", text);
    free(text);
}

/* A call to a subcircuit.  "mult" is the total of those in parallel,	*/
/* and "strip" is set to drop the array index from the name.		*/

static void add_call(x_t *xp, double mult, int strip)
{
    cell_t *cp = NULL;
    char *name = xp->deck->card->str, *sub = xp->rest->str, *symbol;
    int i;

    if (strip) {
	name = strdup(name);
	name[base_length(name)] = 0;
    }
    if (xp->xp != NULL) cp = find_cell(xp->xp, NULL);
    if (cp == NULL) {
	/* Not defined in the file:  use a library object or a plain box */
	cp = find_cell(NULL, sub);
	if ((cp == NULL) && ((symbol = asg_find_symbol(sub)) != NULL)) {
	    asg_add_device(name, symbol);
	    for (i = 0; i < xp->nn; i++)
		asg_add_pin_number(i, node(xp->nodes[i]));
	    add_index(name);
	    return;
	}
	if (cp == NULL) {
	    cp = new_cell(NULL, sub, xp->nn, NULL);
	    cp->symbol = asg_make_symbol(sub, cp->npins, cp->pins, NULL);
	}
    }
    if (cp->npins != xp->nn)
	fprintf(stderr, "SPICE import: %s has %d nodes but %s has %d pins\n",
		name, xp->nn, sub, cp->npins);

    asg_add_device(name, cp->symbol);
    for (i = 0; (i < xp->nn) && (i < cp->npins); i++)
	asg_add_pin(cp->pins[i], node(xp->nodes[i]));
    add_index(name);
    add_call_params(xp, mult);
    if (strip) free(name);
}

/* All devices with a library symbol, other than transistors.  Those in	*/
/* parallel are combined if their symbol can show a multiplier.		*/

static void add_others(subckt_t *ckt)
{
    char *merged;
    x_t *xp;
    double mult;
    int i, j;

    merged = (char *)calloc(ckt->nx + 1, 1);
    for (i = 0; i < ckt->nx; i++) {
	xp = &ckt->x[i];
	if (merged[i]) continue;
	if (device_type(xp) != ASG_OTHER) continue;
	mult = get_mult(xp->rest);
	if (asg_library_multiplies(call_model(xp, 2), xp->nn))
	    for (j = i + 1; j < ckt->nx; j++) {
		if (merged[j] || !same_call(xp, &ckt->x[j])) continue;
		mult += get_mult(ckt->x[j].rest);
		merged[j] = 1;
	    }
	add_other(xp, mult);
    }
    free(merged);
}

/* All subcircuit calls of a circuit that are not devices */

static void add_calls(subckt_t *ckt)
{
    double *mult;
    char *merged, *ni, *nj;
    int i, j, len, strip;

    mult = (double *)calloc(ckt->nx + 1, sizeof(double));
    merged = (char *)calloc(ckt->nx + 1, 1);
    for (i = 0; i < ckt->nx; i++) {
	if (device_type(&ckt->x[i]) != ASG_NONE) merged[i] = 1;
	mult[i] = get_mult(ckt->x[i].rest);
    }
    for (i = 0; i < ckt->nx; i++) {
	if (merged[i]) continue;
	/* Library symbols cannot show a multiplier */
	if ((ckt->x[i].xp == NULL) && !find_cell(NULL, ckt->x[i].rest->str) &&
		(asg_find_symbol(ckt->x[i].rest->str) != NULL)) continue;
	for (j = i + 1; j < ckt->nx; j++) {
	    if (merged[j] || !same_call(&ckt->x[i], &ckt->x[j])) continue;
	    mult[i] += mult[j];
	    merged[j] = 1;
	}
    }
    for (i = 0; i < ckt->nx; i++) {
	if (merged[i]) continue;
	ni = ckt->x[i].deck->card->str;
	len = base_length(ni);
	strip = (ni[len] != 0);
	for (j = 0; strip && (j < ckt->nx); j++) {
	    nj = ckt->x[j].deck->card->str;
	    if ((j != i) && !merged[j] && (base_length(nj) == len) &&
			!strncmp(ni, nj, len)) strip = 0;
	}
	add_call(&ckt->x[i], mult[i], strip);
    }
    free(mult);
    free(merged);
}

/*--------------------------------------------------------------*/
/* Standard components with two nodes.  Unless there is a	*/
/* symbol for the model, everything after the nodes other than	*/
/* the multiplier is kept as the value.				*/
/*--------------------------------------------------------------*/

static char *value_text(card_t *card)
{
    card_t *cp;
    char *text;
    int len = 1;

    for (cp = card; cp != NULL; cp = cp->next)
	len += strlen(cp->str) + (cp->val ? strlen(cp->val) + 2 : 0) + 1;
    text = (char *)malloc(len);
    *text = 0;
    for (cp = card; cp != NULL; cp = cp->next) {
	if ((cp->val != NULL) && !strcmp(cp->str, "m")) continue;
	if (*text != 0) strcat(text, " ");
	strcat(text, cp->str);
	if (cp->val != NULL) {
	    strcat(text, "=");
	    strcat(text, card_text(cp));
	}
    }
    return text;
}

static void add_component(deck_t *deck, card_t *card, node_t *nodes, char *symbol,
	char *pin1, char *pin2)
{
    char *name = deck->card->str, *value;
    double mult = get_mult(card);

    if (add_library_device(name, ASG_NONE, card ? card->str : "", 2, nodes, card,
		mult)) return;
    value = value_text(card);
    if (!add_library_device(name, ASG_OTHER, value, 2, nodes, card, mult)) {
	asg_add_device(name, symbol);
	asg_add_pin(pin1, node(nodes[0]));
	asg_add_pin(pin2, node(nodes[1]));
	add_index(name);
	add_value(value);
	add_mult(mult, card);
    }
    free(value);
}

/*--------------------------------------------------------------*/
/* Pass the devices of one circuit to the generator	*/
/*--------------------------------------------------------------*/

static void add_devices(subckt_t *ckt)
{
      int j, n = 0, type;
      tran_t *tran, *tr;

      /* Collect the transistors, and combine those in parallel */
      /* (to be done---use model information to determine if this is a	*/
      /* pMOS or nMOS device).						*/

      tran = (tran_t *)calloc(ckt->nm + ckt->nx + 1, sizeof(tran_t));
      for (j = 0; j < ckt->nm; j++) {
	 tr = tran + n++;
	 tr->name = ckt->m[j].deck->card->str;
	 tr->type = (ckt->m[j].type == 'p') ? ASG_PMOS : ASG_NMOS;
	 tr->spice = 1;
	 tr->nn = tr->nall = 4;
	 tr->nodes = ckt->m[j].nodes;
	 tr->model = ckt->m[j].rest->str;
	 tr->text = strdup(tr->model);
	 tr->card = ckt->m[j].rest;
	 tr->mult = get_mult(tr->card);
      }
      for (j = 0; j < ckt->nx; j++) {
	 type = device_type(&ckt->x[j]);
	 if ((type == ASG_NONE) || (type == ASG_OTHER)) continue;
	 tr = tran + n++;
	 tr->name = ckt->x[j].deck->card->str;
	 tr->type = type;
	 tr->spice = (spice_letter(&ckt->x[j]) != 0);
	 tr->call = &ckt->x[j];
	 tr->nn = ((type == ASG_NPN) || (type == ASG_PNP)) ? 3 : 4;
	 tr->nall = call_nodes(&ckt->x[j], tr->nn);
	 tr->nodes = ckt->x[j].nodes;
	 tr->model = call_model(&ckt->x[j], tr->nn);
	 tr->text = model_text(&ckt->x[j], tr->nn);
	 tr->card = ckt->x[j].deck->card;
	 tr->mult = get_mult(tr->card);
      }
      merge_parallel(tran, n);

      for (tr = tran; tr < tran + n; tr++)
	 if (!tr->merged) add_transistor(tr);
      for (tr = tran; tr < tran + n; tr++) free(tr->text);
      free(tran);

      /* The other standard components */

      for (j = 0; j < ckt->nc; j++)
	 add_component(ckt->c[j].deck, ckt->c[j].rest, ckt->c[j].nodes, "CAPC", "1", "2");
      for (j = 0; j < ckt->nr; j++)
	 add_component(ckt->r[j].deck, ckt->r[j].rest, ckt->r[j].nodes, "RESTR", "1", "2");
      for (j = 0; j < ckt->nl; j++)
	 add_component(ckt->l[j].deck, ckt->l[j].rest, ckt->l[j].nodes, "INDR", "1", "2");
      for (j = 0; j < ckt->nv; j++)
	 add_component(ckt->v[j].deck, ckt->v[j].rest, ckt->v[j].nodes, "VAMP", "P", "M");
      for (j = 0; j < ckt->ni; j++)
	 add_component(ckt->i[j].deck, ckt->i[j].rest, ckt->i[j].nodes, "IAMP", "P", "M");

      /* Subcircuit calls, including other devices with a symbol */
      add_others(ckt);
      add_calls(ckt);
}

/*--------------------------------------------------------------*/
/* Directions of the pins of a subcircuit.  Some netlists have	*/
/* these in comments:  "*.PININFO in:I out:O" is from CDL, and	*/
/* "*.ipin in" and "*.opin out" are from xschem.		*/
/*--------------------------------------------------------------*/

typedef struct declared_st {
    char *cell, *pin;
    char dir;
    struct declared_st *next;
} declared_t;

static declared_t *declared = NULL;

static void free_declared(void)
{
    declared_t *dp;

    while ((dp = declared) != NULL) {
	declared = dp->next;
	free(dp->cell);
	free(dp->pin);
	free(dp);
    }
}

static void declare_pin(char *cell, char *pin, int len, char dir)
{
    declared_t *dp = (declared_t *)calloc(1, sizeof(declared_t));

    dp->cell = strdup(cell);
    dp->pin = (char *)malloc(len + 1);
    strncpy(dp->pin, pin, len);
    dp->pin[len] = 0;
    dp->dir = dir;
    dp->next = declared;
    declared = dp;
}

/* Read directions from one line of the file.  "cell" keeps the name of	*/
/* the current subcircuit, and "more" is set if the line is a list which */
/* may continue on the next one.  Anything that is not a plain input or	*/
/* output is left out, as "inout" pins are often used for all of them.	*/

static void read_directions(char *line, char *cell, int size, int *more)
{
    char *p = line, *q, *colon;
    int list = 0, comment = 0;

    while (isspace(*p)) p++;
    for (; *p == '*'; p++) comment = 1;
    if (!strncasecmp(p, ".subckt", 7) && isspace(p[7])) {
	for (p += 7; isspace(*p); p++);
	for (q = p; (*q != 0) && !isspace(*q) && (q - p < size - 1); q++);
	strncpy(cell, p, q - p);
	cell[q - p] = 0;
	*more = 0;
	return;
    }
    if (!comment) {
	*more = 0;
	return;
    }
    if (*more && (*p == '+')) {
	p++;
	list = 1;
    }
    else if (!strncasecmp(p, ".pininfo", 8)) {
	p += 8;
	list = 1;
    }
    *more = list;
    if (list) {
	while (*p != 0) {
	    while (isspace(*p)) p++;
	    for (q = p, colon = NULL; (*q != 0) && !isspace(*q); q++)
		if (*q == ':') colon = q;
	    if (colon != NULL) {
		if (toupper(colon[1]) == 'I') declare_pin(cell, p, colon - p, 'i');
		else if (toupper(colon[1]) == 'O') declare_pin(cell, p, colon - p, 'o');
	    }
	    p = q;
	}
    }
    else if (!strncasecmp(p, ".ipin", 5) || !strncasecmp(p, ".opin", 5)) {
	char dir = tolower(p[1]);

	for (p += 5; isspace(*p); p++);
	for (q = p; (*q != 0) && !isspace(*q); q++);
	if (q > p) declare_pin(cell, p, q - p, dir);
    }
}

/* What a pin connects to inside of the subcircuit */

typedef struct {
    int in, out;		/* Of a gate or another subcircuit */
    int gate;			/* Gates or bases of transistors */
    int nchan, pchan;		/* Other ends of transistors */
    int diode;			/* Gate and drain of the same transistor */
    int pass;			/* One end of a transmission gate */
    int nbulk, pbulk;
    int apart;			/* Other ends with a separate bulk */
    int through;		/* Transistors between this and another pin */
} uses_t;

static void use_transistor(uses_t *u, node_t net, node_t *nodes, int ptype)
{
    if (nodes[1] == net) u->gate++;
    if ((nodes[0] == net) || (nodes[2] == net)) {
	if (ptype) u->pchan++;
	else u->nchan++;
	if ((nodes[1] == net) && (nodes[0] != nodes[2])) u->diode++;
    }
}

/* Get the nodes of transistor number "j" of a circuit, in the order	*/
/* drain, gate, source, and bulk if there is one.  Returns the type, or	*/
/* ASG_NONE for something else.						*/

static int get_transistor(subckt_t *ckt, int j, node_t **nodes, int *nn)
{
    int type;

    if (j < ckt->nm) {
	*nodes = ckt->m[j].nodes;
	*nn = 4;
	return (ckt->m[j].type == 'p') ? ASG_PMOS : ASG_NMOS;
    }
    j -= ckt->nm;
    type = device_type(&ckt->x[j]);
    if (type == ASG_OTHER) return ASG_NONE;
    *nodes = ckt->x[j].nodes;
    *nn = ((type == ASG_NPN) || (type == ASG_PNP)) ? 3 : 4;
    return (ckt->x[j].nn < *nn) ? ASG_NONE : type;
}

/* True for a pin of the subcircuit that is not a supply */

static int is_signal_pin(subckt_t *ckt, node_t net)
{
    int i;

    for (i = 0; i < ckt->ndefn; i++)
	if (ckt->defn[i] == net) return (asg_supply_net(node(net)) == 0);
    return 0;
}

static void find_uses(subckt_t *ckt, node_t net, uses_t *u)
{
    node_t *nodes, *nodes2;
    x_t *xp;
    cell_t *cp;
    int i, j, k, nn, type, type2, dir;

    memset(u, 0, sizeof(uses_t));
    for (j = 0; j < ckt->nm + ckt->nx; j++) {
	type = get_transistor(ckt, j, &nodes, &nn);
	if (type == ASG_NONE) continue;
	use_transistor(u, net, nodes, (type == ASG_PMOS) || (type == ASG_PNP));
	if (nn == 4) {
	    if (nodes[3] == net) {
		if (type == ASG_PMOS) u->pbulk++;
		else u->nbulk++;
	    }
	    else if ((nodes[0] == net) || (nodes[2] == net)) u->apart++;
	}

	if ((nodes[0] != nodes[2]) && ((nodes[0] == net) || (nodes[2] == net)) &&
		is_signal_pin(ckt, (nodes[0] == net) ? nodes[2] : nodes[0]))
	    u->through++;

	/* Look for the other half of a transmission gate */

	if ((type != ASG_NMOS) || (nodes[0] == nodes[2])) continue;
	if ((nodes[0] != net) && (nodes[2] != net)) continue;
	for (k = 0; k < ckt->nm + ckt->nx; k++) {
	    type2 = get_transistor(ckt, k, &nodes2, &nn);
	    if (type2 != ASG_PMOS) continue;
	    if (((nodes2[0] == nodes[0]) && (nodes2[2] == nodes[2])) ||
			((nodes2[0] == nodes[2]) && (nodes2[2] == nodes[0]))) break;
	}
	if (k < ckt->nm + ckt->nx) u->pass++;
    }
    for (j = 0; j < ckt->nx; j++) {
	xp = &ckt->x[j];
	type = device_type(xp);
	if ((type != ASG_NONE) && (type != ASG_OTHER)) continue;
	cp = ((type == ASG_NONE) && (xp->xp != NULL)) ? find_cell(xp->xp, NULL) : NULL;
	for (i = 0; i < xp->nn; i++) {
	    if (xp->nodes[i] != net) continue;
	    dir = 0;
	    if (type == ASG_OTHER) {
		if (spice_letter(xp) == 0)
		    dir = asg_library_direction(xp->rest->str, xp->nn, i);
	    }
	    else if ((cp != NULL) && (i < cp->npins)) dir = cp->dirs[i];
	    if (dir == 'i') u->in++;
	    else if (dir == 'o') u->out++;
	    else if (dir == 'p') u->pbulk++;
	    else if (dir == 'g') u->nbulk++;
	}
    }
}

/* Find the direction of each pin:  'i' or 'o' for an input or output,	*/
/* 'p' or 'g' for a supply, or 0 if that is not known.			*/

static void find_directions(cell_t *cp)
{
    declared_t *dp;
    uses_t u;
    int i, supply, sense, bulk;

    for (i = 0; i < cp->npins; i++) {
	if ((supply = asg_supply_net(cp->pins[i])) != 0) {
	    cp->dirs[i] = (supply == 1) ? 'g' : 'p';
	    continue;
	}
	for (dp = declared; dp != NULL; dp = dp->next)
	    if (!strcasecmp(dp->cell, cp->name) && !strcasecmp(dp->pin, cp->pins[i]))
		break;
	if (dp != NULL) {
	    cp->dirs[i] = dp->dir;
	    continue;
	}

	find_uses(cp->ckt, cp->ckt->defn[i], &u);
	sense = u.gate + u.in;
	bulk = u.nbulk + u.pbulk;
	if (u.out > 0) cp->dirs[i] = 'o';

	/* A supply connects to the bulk of whatever it connects to */

	else if ((bulk > sense) && (u.apart == 0))
	    cp->dirs[i] = (u.pbulk > 0) ? 'p' : 'g';
	else if (u.nchan + u.pchan == 0) {
	    if (sense > 0) cp->dirs[i] = 'i';
	}

	/* A transmission gate may go either way, but if there are	*/
	/* several then this is probably the output of a multiplexer.	*/

	else if (u.pass > 0) {
	    if ((u.pass > 1) || ((u.nchan > 1) && (u.pchan > 1))) cp->dirs[i] = 'o';
	}
	else if ((u.nchan > 0) && (u.pchan > 0)) cp->dirs[i] = 'o';

	/* The input of a current mirror, or a bias voltage */

	else if ((u.diode > 0) || (sense > u.nchan + u.pchan)) cp->dirs[i] = 'i';

	/* Only switches or an array of transistors, if all go to other pins */

	else if (u.through < u.nchan + u.pchan) cp->dirs[i] = 'o';
    }
}

/*--------------------------------------------------------------*/
/* Draw a subcircuit on its own page, after any that it calls.	*/
/* "last" is the subcircuit to put on the page where the import	*/
/* was started, or NULL.					*/
/*--------------------------------------------------------------*/

static void draw_subckt(subckt_t *ckt, subckt_t *last, int startpage)
{
    cell_t *cp;
    int j;

    if (ckt->flag == -1) return;	/* Already done, or recursive */
    ckt->flag = -1;
    for (j = 0; j < ckt->nx; j++)
	if (ckt->x[j].xp != NULL) draw_subckt(ckt->x[j].xp, last, startpage);

    cp = new_cell(ckt, (char *)ckt->name, ckt->ndefn, ckt->defn);
    find_directions(cp);
    cp->symbol = asg_make_symbol(cp->name, cp->npins, cp->pins, cp->dirs);

    if (ckt == last) asg_goto_page(startpage);
    else asg_new_page(0, startpage);
    fprintf(stderr, "Subcircuit %s:\n", cp->name);
    asg_clear();
    add_devices(ckt);
    asg_route_page();
    asg_finish_subckt(cp->symbol, cp->npins, cp->pins);
}

/* True if any subcircuit in the list, or the top level, calls "ckt" */

static int is_called(subckt_t *ckt, list_t *subckts)
{
    subckt_t **cktpp;
    int i, j;

    list_iterate(subckts, i, cktpp) {
	for (j = 0; j < (*cktpp)->nx; j++)
	    if ((*cktpp)->x[j].xp == ckt) return 1;
    }
    return 0;
}

/* Number of subcircuits used by "ckt", itself included, that have not	*/
/* already been counted.						*/

static int count_cells(subckt_t *ckt)
{
    int j, n = 1;

    if (ckt->flag == -2) return 0;
    ckt->flag = -2;
    for (j = 0; j < ckt->nx; j++)
	if (ckt->x[j].xp != NULL) n += count_cells(ckt->x[j].xp);
    return n;
}

/* Calls to a subcircuit which is defined later in the file have not	*/
/* been linked to it by the parser.					*/

static void link_calls(subckt_t *ckt, list_t *subckts)
{
    subckt_t **cktpp;
    int i, j;

    for (j = 0; j < ckt->nx; j++) {
	if (ckt->x[j].xp != NULL) continue;
	list_iterate(subckts, i, cktpp) {
	    if (!strcmp((char *)(*cktpp)->name, ckt->x[j].rest->str))
		ckt->x[j].xp = *cktpp;
	}
    }
}

void generate_asg(spice_t *spice)
{
    subckt_t **cktpp, *last = NULL;
    list_t subckts;
    int i, j, n, startpage, most = 0;
    subckt_t **cktpp2;

    asg_open_library();
    startpage = asg_new_page(1, -1);
    subckts = spice_list_subckt(spice->ckt);
    link_calls(spice->ckt, &subckts);
    list_iterate(&subckts, i, cktpp) {
	link_calls(*cktpp, &subckts);
    }

    /* If there is nothing at the top level, then show a subcircuit	*/
    /* that is not used by any other one in its place.  If there are	*/
    /* several, take the one with the most below it.			*/
    if (is_empty(spice->ckt)) {
	list_iterate(&subckts, i, cktpp) {
	    if (is_called(*cktpp, &subckts)) continue;
	    list_iterate(&subckts, j, cktpp2) {
		(*cktpp2)->flag = 0;
	    }
	    n = count_cells(*cktpp);
	    if (n > most) {
		most = n;
		last = *cktpp;
	    }
	}
    }
    list_iterate(&subckts, i, cktpp) {
	draw_subckt(*cktpp, last, startpage);
    }

    asg_goto_page(startpage);
    if (!is_empty(spice->ckt)) {
	asg_clear();
	add_devices(spice->ckt);
	asg_route_page();
    }
    else if (last == NULL)
	fprintf(stderr, "No devices found in the SPICE file.\n");
    free_cells();
    asg_finish_import();
    asg_close_library();
}

/*--------------------------------------------------------------*/
/* Top-level call used in xcircuit (files.c) to read in a SPICE */
/* file.							*/
/*--------------------------------------------------------------*/

/* Copy the file without its .control blocks, which hold ngspice	*/
/* commands that would otherwise be taken for devices.  The parser does	*/
/* not know about diodes and bipolar transistors, so "D1" and "Q1" are	*/
/* passed to it as the subcircuit calls "x~D1" and "x~Q1".		*/

static FILE *read_deck(FILE *fp)
{
    FILE *ft = tmpfile();
    char line[1024], cell[256], *p;
    int newline = 1, skip = 0, start = 0, first = 1, endskip, more = 0;

    if (ft == NULL) return NULL;
    cell[0] = 0;
    while (fgets(line, sizeof(line), fp) != NULL) {
	endskip = 0;
	if (newline) {
	    for (p = line; isspace(*p); p++);
	    start = !first;	/* The first line is a title */
	    first = 0;
	    read_directions(line, cell, sizeof(cell), &more);
	    if (!strncasecmp(p, ".control", 8)) skip = 1;
	    else if (!strncasecmp(p, ".endc", 5)) endskip = 1;
	}
	newline = (strchr(line, '\n') != NULL);
	if (!skip && !endskip) {
	    if (start && (*p != 0) && (strchr("dqDQ", *p) != NULL))
		fputs("x~", ft);
	    fputs(line, ft);
	    if (start && isalpha(*p) &&
			(strchr("mcrlvixdqMCRLVIXDQ", *p) == NULL))
		fprintf(stderr, "SPICE import: ignored %s", line);
	}
	start = 0;
	if (endskip) skip = 0;
    }
    rewind(ft);
    return ft;
}

int ReadSpice(FILE *fp)
{
   FILE *ft;
   scanner_t scan;
   spice_t *spice;

   asg_clear();
   scanner_init(&scan);
   ft = read_deck(fp);
   scanner_input_newfp(&scan, (ft != NULL) ? ft : fp);
   spice = spice_new(&scan);
   generate_asg(spice);
   spice_release(spice);
   free_declared();
   if (ft != NULL) fclose(ft);
   return 0;
}

