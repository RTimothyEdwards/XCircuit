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

#define fprintf tcl_printf

/*--------------------------------------------------------------*/
/* Get the node name from a node structure			*/
/*--------------------------------------------------------------*/

char *node(node_t n)
{
  char *p;
  p=n->str;
  return p;
}

/*--------------------------------------------------------------*/
/* Make a pass through the internal representation of the	*/
/* SPICE input file and translate to the internal		*/
/* representation of the SPAR ASG code.				*/
/*--------------------------------------------------------------*/

extern void asg_add_param(char *, char *);
extern void spar_destructor(void);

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

static char *card_value(card_t *cp, char *key)
{
   for (; cp != NULL; cp = cp->next)
      if (cp->str && cp->val && !strcmp(cp->str, key)) return cp->val;
   return NULL;
}

/*--------------------------------------------------------------*/
/* PDK devices are usually subcircuits.  Recognize them by name	*/
/* and draw them with the generic symbols.  The first match in	*/
/* the table is used.  Extra nodes (such as the substrate of a	*/
/* resistor) are not drawn.					*/
/*--------------------------------------------------------------*/

/* Add a MOSFET.  The bulk pin is only drawn if it is not connected to	*/
/* the supply that is usual for the type of device.			*/

extern int asg_bulk_supply(char *, int);

static void add_mosfet(char *name, int ptype, node_t *nodes)
{
    char *bulk = node(nodes[3]);

    if (asg_bulk_supply(bulk, ptype)) {
	AddNTermModule(name, ptype ? "PMOS3" : "NMOS3", 3, "D", node(nodes[0]),
		"G", node(nodes[1]), "S", node(nodes[2]));
	asg_add_param("bulk", bulk);
    }
    else
	AddNTermModule(name, ptype ? "PMOS" : "MSFET", 4, "D", node(nodes[0]),
		"G", node(nodes[1]), "S", node(nodes[2]), "B", bulk);
}

typedef struct {
    char *match;	/* Part of the subcircuit name */
    char *symbol;	/* Object in the asg_spice library */
    char letter;	/* SPICE device type of the symbol */
    int nodes;		/* Number of nodes used */
    char *pins[4];	/* Pin names, in node order */
} pdkmap_t;

static pdkmap_t pdkmap[] = {
    {"nfet",  "MSFET", 'm', 4, {"D", "G", "S", "B"}},
    {"nmos",  "MSFET", 'm', 4, {"D", "G", "S", "B"}},
    {"pfet",  "PMOS",  'm', 4, {"D", "G", "S", "B"}},
    {"pmos",  "PMOS",  'm', 4, {"D", "G", "S", "B"}},
    {"npn",   "NPN",   'q', 3, {"C", "B", "E", NULL}},
    {"pnp",   "PNP",   'q', 3, {"C", "B", "E", NULL}},
    {"diode", "DIODE", 'd', 2, {"P", "M", NULL, NULL}},
    {"cap_",  "CAPC",  'c', 2, {"1", "2", NULL, NULL}},
    {"res_",  "RESTR", 'r', 2, {"1", "2", NULL, NULL}},
    {NULL}
};

/* Known PDK prefixes, so that a user's own "my_nmos_switch" is not matched */

static char *pdkprefix[] = {"sky130_fd_pr__", "sg13_", NULL};

static int add_pdk_device(x_t *xp)
{
    pdkmap_t *pm;
    char *name = xp->deck->card->str, *sub = xp->rest->str;
    char **pre, *base = NULL, *w, *l, size[128];

    for (pre = pdkprefix; *pre != NULL; pre++)
	if (!strncmp(sub, *pre, strlen(*pre))) base = sub + strlen(*pre);
    if (base == NULL) return 0;

    for (pm = pdkmap; pm->match != NULL; pm++)
	if (strstr(base, pm->match) != NULL) break;
    if ((pm->match == NULL) || (xp->nn < pm->nodes)) return 0;

    if (pm->nodes == 4)
	add_mosfet(name, !strcmp(pm->symbol, "PMOS"), xp->nodes);
    else if (pm->nodes == 3)
	AddNTermModule(name, pm->symbol, 3, pm->pins[0], node(xp->nodes[0]),
		pm->pins[1], node(xp->nodes[1]), pm->pins[2], node(xp->nodes[2]));
    else
	AddNTermModule(name, pm->symbol, 2, pm->pins[0], node(xp->nodes[0]),
		pm->pins[1], node(xp->nodes[1]));

    /* "XM3" is drawn as M3 */
    asg_add_param("index", (name[1] == pm->letter) ? name + 2 : name + 1);
    asg_add_param("model", sub);
    w = card_value(xp->deck->card, "w");
    l = card_value(xp->deck->card, "l");
    asg_add_param("width", w);
    asg_add_param("length", l);
    if ((pm->letter == 'r') || (pm->letter == 'c')) {
	snprintf(size, sizeof(size), "%s%s%s", w ? w : "", (w && l) ? "x" : "",
		l ? l : "");
	asg_add_param("value", size);
	asg_add_param("units", "");
    }
    return 1;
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
    struct cell_st *next;
} cell_t;

extern char *asg_make_symbol(char *, int, char **);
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
	free(cp->name);
	free(cp);
    }
}

/* A call to a subcircuit */

static void add_call(x_t *xp)
{
    cell_t *cp = NULL;
    char *name = xp->deck->card->str, *sub = xp->rest->str, *symbol;
    int i;

    if (xp->xp != NULL) cp = find_cell(xp->xp, NULL);
    if (cp == NULL) {
	/* Not defined in the file:  use a library object or a plain box */
	cp = find_cell(NULL, sub);
	if ((cp == NULL) && ((symbol = asg_find_symbol(sub)) != NULL)) {
	    AddNTermModule(name, symbol, 0);
	    for (i = 0; i < xp->nn; i++)
		AddModuleTerm(symbol, node(xp->nodes[i]), i, xp->nn);
	    add_index(name);
	    return;
	}
	if (cp == NULL) {
	    cp = new_cell(NULL, sub, xp->nn, NULL);
	    cp->symbol = asg_make_symbol(sub, cp->npins, cp->pins);
	}
    }
    if (cp->npins != xp->nn)
	fprintf(stderr, "SPICE import: %s has %d nodes but %s has %d pins\n",
		name, xp->nn, sub, cp->npins);

    AddNTermModule(name, cp->symbol, 0);
    for (i = 0; (i < xp->nn) && (i < cp->npins); i++)
	AddModulePin(cp->symbol, cp->pins[i], node(xp->nodes[i]), i, xp->nn);
    add_index(name);
}

/*--------------------------------------------------------------*/
/* Pass the devices of one circuit to SPAR			*/
/*--------------------------------------------------------------*/

static void add_devices(subckt_t *ckt)
{
      int j;

      /* Loop through circuit MOSFET devices */
      /* (to be done---use model information to determine if this is a	*/
      /* pMOS or nMOS device).						*/

      for (j = 0; j < ckt->nm; j++) {

	 add_mosfet(ckt->m[j].deck->card->str, (ckt->m[j].type == 'p'), ckt->m[j].nodes);
	 add_index(ckt->m[j].deck->card->str);
	 asg_add_param("model", ckt->m[j].rest->str);
	 asg_add_param("width", card_value(ckt->m[j].rest, "w"));
	 asg_add_param("length", card_value(ckt->m[j].rest, "l"));
      }

      /* Loop through circuit capacitor devices */
      for(j = 0; j < ckt->nc; j++) {
	 AddNTermModule(ckt->c[j].deck->card->str, "CAPC", 2,
		"1", node(ckt->c[j].nodes[0]),
		"2", node(ckt->c[j].nodes[1]));
	 add_index(ckt->c[j].deck->card->str);
	 add_value(ckt->c[j].rest->str);
      }

      /* Loop through circuit resistor devices */
      for (j = 0; j < ckt->nr; j++)
      {
	 AddNTermModule(ckt->r[j].deck->card->str, "RESTR", 2,
		"1", node(ckt->r[j].nodes[0]),
		"2", node(ckt->r[j].nodes[1]));
	 add_index(ckt->r[j].deck->card->str);
	 add_value(ckt->r[j].rest->str);
      }

      /* Loop through circuit inductor devices */
      for (j = 0; j < ckt->nl; j++)
      {
	 AddNTermModule(ckt->l[j].deck->card->str, "INDR", 2,
		"1", node(ckt->l[j].nodes[0]),
		"2", node(ckt->l[j].nodes[1]));
	 add_index(ckt->l[j].deck->card->str);
	 add_value(ckt->l[j].rest->str);
      }

      /* Loop through circuit voltage sources */
      for (j = 0; j < ckt->nv; j++)
      {
	 AddNTermModule(ckt->v[j].deck->card->str, "VAMP", 2,
		"P", node(ckt->v[j].nodes[0]),
		"M", node(ckt->v[j].nodes[1]));
	 add_index(ckt->v[j].deck->card->str);
	 add_value(ckt->v[j].rest->str);
      }

      /* Loop through circuit current sources */
      for (j = 0; j < ckt->ni; j++)
      {
	 AddNTermModule(ckt->i[j].deck->card->str, "IAMP", 2,
		"P", node(ckt->i[j].nodes[0]),
		"M", node(ckt->i[j].nodes[1]));
	 add_index(ckt->i[j].deck->card->str);
	 add_value(ckt->i[j].rest->str);
      }

      /* Loop through circuit subcircuit calls */
      for (j = 0; j < ckt->nx; j++)
      {
	 if (!add_pdk_device(&ckt->x[j])) add_call(&ckt->x[j]);
      }
}

static int is_empty(subckt_t *ckt)
{
    return (ckt->nm + ckt->nc + ckt->nr + ckt->nl + ckt->nv + ckt->ni +
		ckt->nx) == 0;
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
    cp->symbol = asg_make_symbol(cp->name, cp->npins, cp->pins);

    if (ckt == last) asg_goto_page(startpage);
    else asg_new_page(0, startpage);
    fprintf(stderr, "Subcircuit %s:\n", cp->name);
    spar_destructor();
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

void generate_asg(spice_t *spice)
{
    subckt_t **cktpp, *last = NULL;
    list_t subckts;
    int i, startpage;

    startpage = asg_new_page(1, -1);
    subckts = spice_list_subckt(spice->ckt);

    /* If there is nothing at the top level, then show a subcircuit	*/
    /* that is not used by any other one in its place.			*/
    if (is_empty(spice->ckt)) {
	list_iterate(&subckts, i, cktpp) {
	    if (!is_called(*cktpp, &subckts)) last = *cktpp;
	}
    }
    list_iterate(&subckts, i, cktpp) {
	draw_subckt(*cktpp, last, startpage);
    }

    asg_goto_page(startpage);
    if (!is_empty(spice->ckt)) {
	spar_destructor();
	add_devices(spice->ckt);
	asg_route_page();
    }
    else if (last == NULL)
	fprintf(stderr, "No devices found in the SPICE file.\n");
    free_cells();
}

/*--------------------------------------------------------------*/
/* Top-level call used in xcircuit (files.c) to read in a SPICE */
/* file.							*/
/*--------------------------------------------------------------*/

/* Copy the file without its .control blocks, which hold ngspice	*/
/* commands that would otherwise be taken for devices.		*/

static FILE *strip_control(FILE *fp)
{
    FILE *ft = tmpfile();
    char line[1024], *p;
    int newline = 1, skip = 0, endskip;

    if (ft == NULL) return NULL;
    while (fgets(line, sizeof(line), fp) != NULL) {
	endskip = 0;
	if (newline) {
	    for (p = line; isspace(*p); p++);
	    if (!strncasecmp(p, ".control", 8)) skip = 1;
	    else if (!strncasecmp(p, ".endc", 5)) endskip = 1;
	}
	newline = (strchr(line, '\n') != NULL);
	if (!skip && !endskip) fputs(line, ft);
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

   spar_destructor();
   scanner_init(&scan);
   ft = strip_control(fp);
   scanner_input_newfp(&scan, (ft != NULL) ? ft : fp);
   spice = spice_new(&scan);
   generate_asg(spice);
   spice_release(spice);
   if (ft != NULL) fclose(ft);
   return 0;
}

