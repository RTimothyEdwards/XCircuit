/*----------------------------------------------------------------------*/
/* asg.c --- Glue code between xcircuit and SPAR			*/
/*----------------------------------------------------------------------*/

#ifdef ASG

#include <stdio.h>
#include <math.h>
#include "externs.h"	 	/* Local ASG definitions */

extern void spar_destructor();
extern void spar_constructor();
extern Globaldata xobjs;
extern XCWindowData *areawin;
extern char *GetCanonicalName(char *);
extern objectptr NameToObject(char *, objinstptr *, Boolean);
extern void asg_make_polygon(XCWindowData *, int, int *, int *);
static labelptr asg_symbol_label(objectptr, u_char, int, int, int, char *);

/* SPAR redefines TOP and RIGHT, so give the xcircuit anchor values	*/
/* different names.							*/
#define ANCHOR_RIGHT 2
#define ANCHOR_TOP 8

extern void asg_make_label(XCWindowData *, u_char, int, int, char *);


/*--------------------------------------------------------------------- */

/*----------------------------------------------------------------------*/
/* Wire cleanup.  SPAR puts corners on one track whenever they share a	*/
/* coordinate, even with a module between them, so its raw output can	*/
/* run through modules and form loops.  Reduce the segments of a net to	*/
/* a tree which avoids all modules.  Coordinates are in SPAR units.	*/
/*----------------------------------------------------------------------*/

static void asg_free_wires(net *n)
{
    if (n->wires != NULL) {
	if (n->wires->seg != NULL) free(n->wires->seg);
	free(n->wires);
	n->wires = NULL;
    }
}

void asg_add_segment(net *n, int x1, int y1, int x2, int y2)
{
    asg_wires *w = n->wires;
    asg_seg *s;

    if ((x1 == x2) && (y1 == y2)) return;
    if (w == NULL) {
	w = n->wires = (asg_wires *)malloc(sizeof(asg_wires));
	w->seg = NULL;
	w->nseg = 0;
    }
    if (w->seg == NULL)
	w->seg = (asg_seg *)malloc(sizeof(asg_seg));
    else
	w->seg = (asg_seg *)realloc(w->seg, (w->nseg + 1) * sizeof(asg_seg));
    s = w->seg + w->nseg++;
    s->x1 = (x1 < x2) ? x1 : x2;
    s->x2 = (x1 < x2) ? x2 : x1;
    s->y1 = (y1 < y2) ? y1 : y2;
    s->y2 = (y1 < y2) ? y2 : y1;
}

static Boolean asg_on_segment(int x, int y, asg_seg *s)
{
    return ((x >= s->x1) && (x <= s->x2) && (y >= s->y1) && (y <= s->y2)) ?
		TRUE : FALSE;
}

static Boolean asg_blocked(asg_seg *s)
{
    mlist *ml;
    module *m;

    for (ml = modules; ml != NULL; ml = ml->next) {
	m = ml->this;
	if ((s->x2 >= m->x_pos) && (s->x1 <= m->x_pos + m->x_size) &&
		(s->y2 >= m->y_pos) && (s->y1 <= m->y_pos + m->y_size))
	    return TRUE;
    }
    return FALSE;
}

static int asg_term_x(term *t)
{
    return t->x_pos + t->mod->x_pos;
}

static int asg_term_y(term *t)
{
    return t->y_pos + t->mod->y_pos;
}

static Boolean asg_term_at(net *n, int x, int y)
{
    tlist *tl;

    for (tl = n->terms; tl != NULL; tl = tl->next)
	if ((asg_term_x(tl->this) == x) && (asg_term_y(tl->this) == y)) return TRUE;
    return FALSE;
}

/* Number of segment ends at a point.  "other" returns the last one found */

static int asg_degree(asg_wires *w, int x, int y, int *other)
{
    int i, count = 0;
    asg_seg *s;

    for (i = 0; i < w->nseg; i++) {
	s = w->seg + i;
	if (((s->x1 == x) && (s->y1 == y)) || ((s->x2 == x) && (s->y2 == y))) {
	    count++;
	    if (other != NULL) *other = i;
	}
    }
    return count;
}

static int asg_seg_order(const void *a, const void *b)
{
    asg_seg *s = (asg_seg *)a, *t = (asg_seg *)b;
    int d = (s->x2 - s->x1 + s->y2 - s->y1) - (t->x2 - t->x1 + t->y2 - t->y1);

    if (d == 0) d = s->x1 - t->x1;
    if (d == 0) d = s->y1 - t->y1;
    if (d == 0) d = s->x2 - t->x2;
    return d;
}

static int asg_int_order(const void *a, const void *b)
{
    return *(int *)a - *(int *)b;
}

/* Find (or add) the point in list "pt" and return its group */

static int asg_group(int *pt, int *grp, int *npt, int x, int y)
{
    int i;

    for (i = 0; i < *npt; i++)
	if ((pt[2 * i] == x) && (pt[2 * i + 1] == y)) return grp[i];
    pt[2 * i] = x;
    pt[2 * i + 1] = y;
    grp[i] = i;
    (*npt)++;
    return i;
}

void asg_clean_wires(net *n)
{
    asg_wires *w = n->wires;
    asg_seg *old, *s, *t;
    tlist *tl;
    int nold, nterm, ncut, npt, i, j, k, g1, g2;
    int *cut, *pt, *grp;
    Boolean horiz, changed;

    if (w == NULL) return;
    old = w->seg;
    nold = w->nseg;
    w->seg = NULL;
    w->nseg = 0;
    nterm = list_length(n->terms);

    /* Split segments wherever they meet each other or a terminal, and	*/
    /* keep only the pieces which are clear of all modules.		*/

    cut = (int *)malloc((2 + 2 * nold + nterm) * sizeof(int));
    for (i = 0; i < nold; i++) {
	s = old + i;
	horiz = (s->y1 == s->y2) ? TRUE : FALSE;
	ncut = 0;
	cut[ncut++] = horiz ? s->x1 : s->y1;
	cut[ncut++] = horiz ? s->x2 : s->y2;
	for (j = 0; j < nold; j++) {
	    t = old + j;
	    if ((t->x2 < s->x1) || (t->x1 > s->x2) || (t->y2 < s->y1) ||
			(t->y1 > s->y2)) continue;
	    k = horiz ? t->x1 : t->y1;
	    if ((k > cut[0]) && (k < cut[1])) cut[ncut++] = k;
	    k = horiz ? t->x2 : t->y2;
	    if ((k > cut[0]) && (k < cut[1])) cut[ncut++] = k;
	}
	for (tl = n->terms; tl != NULL; tl = tl->next)
	    if (asg_on_segment(asg_term_x(tl->this), asg_term_y(tl->this), s))
		cut[ncut++] = horiz ? asg_term_x(tl->this) : asg_term_y(tl->this);
	qsort(cut, ncut, sizeof(int), asg_int_order);
	for (j = 0; j < ncut - 1; j++) {
	    asg_seg piece;
	    piece.x1 = horiz ? cut[j] : s->x1;
	    piece.x2 = horiz ? cut[j + 1] : s->x1;
	    piece.y1 = horiz ? s->y1 : cut[j];
	    piece.y2 = horiz ? s->y1 : cut[j + 1];
	    if (asg_blocked(&piece) == FALSE)
		asg_add_segment(n, piece.x1, piece.y1, piece.x2, piece.y2);
	}
    }
    free(cut);
    free(old);

    /* Build a tree, shortest pieces first, ignoring any that make a loop */

    pt = (int *)malloc(2 * (2 * w->nseg + nterm + 1) * sizeof(int));
    grp = (int *)malloc((2 * w->nseg + nterm + 1) * sizeof(int));
    npt = 0;
    if (w->nseg > 0) qsort(w->seg, w->nseg, sizeof(asg_seg), asg_seg_order);
    for (i = j = 0; i < w->nseg; i++) {
	s = w->seg + i;
	g1 = asg_group(pt, grp, &npt, s->x1, s->y1);
	g2 = asg_group(pt, grp, &npt, s->x2, s->y2);
	if (g1 == g2) continue;
	for (k = 0; k < npt; k++) if (grp[k] == g2) grp[k] = g1;
	w->seg[j++] = *s;
    }
    w->nseg = j;

    /* All terminals must be joined, or else the net is not usable */

    tl = n->terms;
    g1 = asg_group(pt, grp, &npt, asg_term_x(tl->this), asg_term_y(tl->this));
    for (tl = tl->next; tl != NULL; tl = tl->next) {
	g2 = asg_group(pt, grp, &npt, asg_term_x(tl->this), asg_term_y(tl->this));
	if (g1 != g2) break;
    }
    free(pt);
    free(grp);
    if (tl != NULL) {
	asg_free_wires(n);
	return;
    }

    /* Remove dangling ends */

    do {
	changed = FALSE;
	for (i = 0; i < w->nseg; i++) {
	    s = w->seg + i;
	    if (((asg_degree(w, s->x1, s->y1, NULL) == 1) &&
			(asg_term_at(n, s->x1, s->y1) == FALSE)) ||
			((asg_degree(w, s->x2, s->y2, NULL) == 1) &&
			(asg_term_at(n, s->x2, s->y2) == FALSE))) {
		w->seg[i--] = w->seg[--w->nseg];
		changed = TRUE;
	    }
	}
    } while (changed == TRUE);

    /* Join pieces that are in line, except at terminals.  Otherwise the */
    /* joint would look like a corner to another net crossing there.	 */

    for (i = 0; i < w->nseg; i++)
	for (j = 0; j < w->nseg; j++) {
	    s = w->seg + i;
	    t = w->seg + j;
	    if ((i == j) || (s->x2 != t->x1) || (s->y2 != t->y1)) continue;
	    if ((s->x1 == s->x2) != (t->x1 == t->x2)) continue;
	    if (asg_degree(w, s->x2, s->y2, NULL) != 2) continue;
	    if (asg_term_at(n, s->x2, s->y2) == TRUE) continue;
	    s->x2 = t->x2;
	    s->y2 = t->y2;
	    *t = w->seg[--w->nseg];
	    i = -1;			/* Start again */
	    break;
	}
}

/*----------------------------------------------------------------------*/
/* Remove the wires of any net that touches the wires or terminals of	*/
/* another one, so that a routing error can never become a short.	*/
/*----------------------------------------------------------------------*/

static Boolean asg_wires_touch(net *a, net *b)
{
    int i, j;
    asg_seg *s, *t;
    tlist *tl;

    for (i = 0; i < a->wires->nseg; i++) {
	s = a->wires->seg + i;
	for (j = 0; j < b->wires->nseg; j++) {
	    t = b->wires->seg + j;
	    if (asg_on_segment(s->x1, s->y1, t) || asg_on_segment(s->x2, s->y2, t) ||
			asg_on_segment(t->x1, t->y1, s) ||
			asg_on_segment(t->x2, t->y2, s))
		return TRUE;
	}
	for (tl = b->terms; tl != NULL; tl = tl->next)
	    if (asg_on_segment(asg_term_x(tl->this), asg_term_y(tl->this), s))
		return TRUE;
    }
    return FALSE;
}

/* Supply pins, and pins which are connected by name, are not known to	*/
/* the router, so check them separately.  Such a pin is just inside	*/
/* the module from its terminal, and a supply symbol is just outside.	*/

static Boolean asg_wires_touch_pin(net *n, term *t)
{
    int i, dx = 0, dy = 0, x = asg_term_x(t), y = asg_term_y(t);
    asg_seg s;

    if (t->side == LEFT) dx = 1;
    else if (t->side == RIGHT) dx = -1;
    else if (t->side == UP) dy = -1;
    else dy = 1;
    s.x1 = MIN(x - dx, x + dx);
    s.x2 = MAX(x - dx, x + dx);
    s.y1 = MIN(y - dy, y + dy);
    s.y2 = MAX(y - dy, y + dy);

    for (i = 0; i < n->wires->nseg; i++) {
	asg_seg *w = n->wires->seg + i;
	if ((w->x1 <= s.x2) && (w->x2 >= s.x1) && (w->y1 <= s.y2) && (w->y2 >= s.y1))
	    return TRUE;
    }
    return FALSE;
}

void asg_check_wires(nlist *netlist)
{
    nlist *nl, *nl2;
    mlist *ml;
    tlist *tl;

    for (nl = netlist; nl != NULL; nl = nl->next)
	for (ml = modules; ml != NULL; ml = ml->next)
	    for (tl = ml->this->terms; tl != NULL; tl = tl->next) {
		if ((nl->this->wires == NULL) || (tl->this->nt == nl->this)) continue;
		if ((tl->this->nt != NULL) && (tl->this->nt->wires != NULL)) continue;
		if (asg_wires_touch_pin(nl->this, tl->this) == TRUE) {
		    Fprintf(stderr, "Wires of net %s touch pin %s of %s\n",
			nl->this->name, tl->this->pin ? tl->this->pin : "",
			ml->this->name);
		    asg_free_wires(nl->this);
		}
	    }

    for (nl = netlist; nl != NULL; nl = nl->next)
	for (nl2 = netlist; nl2 != NULL; nl2 = nl2->next) {
	    if ((nl == nl2) || (nl->this->wires == NULL) || (nl2->this->wires == NULL))
		continue;
	    if (asg_wires_touch(nl->this, nl2->this) == TRUE) {
		Fprintf(stderr, "Wires of net %s touch net %s\n", nl->this->name,
			nl2->this->name);
		asg_free_wires(nl->this);
	    }
	}
}

/*----------------------------------------------------------------------*/
/* Draw the wires of a net, joined into the longest possible polygons,	*/
/* with a dot wherever three or more wires meet.  Uses up the segments.	*/
/*----------------------------------------------------------------------*/

void asg_draw_wires(XCWindowData *areastruct, net *n)
{
    asg_wires *w = n->wires;
    asg_seg *s;
    int *x, *y, *node;
    int i, k, np, nnode = 0, nx, ny, px, py, count;

    if (w->nseg == 0) return;
    x = (int *)malloc((w->nseg + 1) * sizeof(int));
    y = (int *)malloc((w->nseg + 1) * sizeof(int));
    node = (int *)malloc(4 * w->nseg * sizeof(int));

    /* Wires start and end at terminals and at junctions */

    for (i = 0; i < 2 * w->nseg; i++) {
	s = w->seg + i / 2;
	px = (i & 1) ? s->x2 : s->x1;
	py = (i & 1) ? s->y2 : s->y1;
	for (k = 0; k < nnode; k++)
	    if ((node[2 * k] == px) && (node[2 * k + 1] == py)) break;
	if (k < nnode) continue;
	count = asg_degree(w, px, py, NULL);
	if (asg_term_at(n, px, py) == TRUE) count++;
	else if (count == 2) continue;
	node[2 * nnode] = px;
	node[2 * nnode + 1] = py;
	nnode++;
	if (count > 2) drawdot(ASG_GRID * px, ASG_GRID * py);
    }

    for (i = 0; i < nnode; i++) {
	while (asg_degree(w, node[2 * i], node[2 * i + 1], &k) > 0) {
	    px = node[2 * i];
	    py = node[2 * i + 1];
	    np = 0;
	    x[np] = ASG_GRID * px;
	    y[np++] = ASG_GRID * py;
	    while (TRUE) {
		s = w->seg + k;
		nx = ((s->x1 == px) && (s->y1 == py)) ? s->x2 : s->x1;
		ny = ((s->x1 == px) && (s->y1 == py)) ? s->y2 : s->y1;
		w->seg[k] = w->seg[--w->nseg];
		px = nx;
		py = ny;

		/* Extend the last line if it keeps the same direction */
		if ((np > 1) && (((x[np - 1] == x[np - 2]) && (x[np - 1] == ASG_GRID * px))
			|| ((y[np - 1] == y[np - 2]) && (y[np - 1] == ASG_GRID * py))))
		    np--;
		x[np] = ASG_GRID * px;
		y[np++] = ASG_GRID * py;

		for (count = 0; count < nnode; count++)
		    if ((node[2 * count] == px) && (node[2 * count + 1] == py)) break;
		if (count < nnode) break;
		if (asg_degree(w, px, py, &k) == 0) break;
	    }
	    asg_make_polygon(areastruct, np, x, y);
	}
    }
    free(x);
    free(y);
    free(node);
}

int xc_print_sym(XCWindowData *areastruct, char *sym, char*name,
    int x, int y, int x_dis, int y_dis, int rot)
{
    return 1;
}

/* Set an instance parameter (string type only) */

static void asg_set_instance_param(objinstptr inst, char *key, char *val)
{
   oparamptr ops, newops;
   stringpart *strptr;

   if ((ops = match_param(inst->thisobject, key)) == NULL) return;
   if (ops->type == XC_EXPR) {
      newops = make_new_parameter(key);
      newops->type = XC_EXPR;
      newops->which = ops->which;
      newops->parameter.expr = strdup(val);
      newops->next = inst->params;
      inst->params = newops;
      return;
   }
   if (ops->type == XC_INT || ops->type == XC_FLOAT) {
      newops = make_new_parameter(key);
      newops->type = ops->type;
      newops->which = ops->which;
      if (ops->type == XC_INT) newops->parameter.ivalue = atoi(val);
      else newops->parameter.fvalue = (float)atof(val);
      newops->next = inst->params;
      inst->params = newops;
      return;
   }
   if (ops->type != XC_STRING) return;
   newops = make_new_parameter(key);
   newops->type = XC_STRING;
   newops->which = ops->which;
   newops->parameter.string = NULL;
   strptr = makesegment(&newops->parameter.string, NULL);
   strptr->type = TEXT_STRING;
   strptr->data.string = strdup(val);
   strptr = makesegment(&newops->parameter.string, NULL);
   strptr->type = PARAM_END;
   strptr->data.string = NULL;
   newops->next = inst->params;
   inst->params = newops;
}

void asg_add_param(char *key, char *val)
{
   module *m = curobj_module;
   if (m == NULL || val == NULL || m->nparams >= 8) return;
   m->pkey[m->nparams] = strdup(key);
   m->pval[m->nparams++] = strdup(val);
}

/* Number of characters in the text that the symbol displays, in the	*/
/* longest line								*/

int asg_param_length(module *m)
{
   int i, len = 0, longest = 0;

   for (i = 0; i < m->nparams; i++) {
      if (!strcmp(m->pkey[i], "width") || !strcmp(m->pkey[i], "length") ||
		!strcmp(m->pkey[i], "value") || !strcmp(m->pkey[i], "units")) {
	 len += strlen(m->pval[i]);
	 longest = max(longest, (int)strlen(m->pval[i]));
      }
   }
   if (!strcmp(m->type, "MSFET") || !strcmp(m->type, "PMOS")) return len + 5;
   if (!strcmp(m->type, "NMOS3") || !strcmp(m->type, "PMOS3")) return longest + 2;
   return (len > 0) ? len + 2 : 0;
}

/* Net name at an unconnected pin, reading away from the module */

static void asg_pin_label(XCWindowData *areastruct, int side, int x, int y, char *name)
{
   static int anchors[5] = {
	ANCHOR_RIGHT | NOTLEFT | NOTBOTTOM,		/* LEFT */
	NOTLEFT,					/* UP */
	NOTBOTTOM,					/* RIGHT */
	ANCHOR_TOP | NOTLEFT | NOTBOTTOM,		/* DOWN */
	NORMAL						/* Beside a wire going up */
   };
   labelptr lab = asg_symbol_label(areastruct->topinstance->thisobject, LOCAL,
		x, y, anchors[side], name);
   singlebbox((genericptr *)&lab);
}

/* Supply symbol, on a short wire from the pin.  Returns FALSE if the	*/
/* pin does not point in the right direction for one.			*/

#define SUPPLY_WIRE 32

static Boolean asg_draw_supply(XCWindowData *areastruct, term *t, XPoint *pin)
{
   objectptr sobj;
   objinstptr *newinst;
   int x[2], y[2];

   if (t->nt != NULL) return FALSE;
   if (!((t->type == VDD) && (t->side == UP)) &&
		!((t->type == GND) && (t->side == DOWN))) return FALSE;
   sobj = NameToObject((t->type == VDD) ? "SUPPLY" : "GROUND", NULL, FALSE);
   if (sobj == NULL) return FALSE;

   x[0] = x[1] = pin->x;
   y[0] = pin->y;
   y[1] = pin->y + ((t->type == VDD) ? SUPPLY_WIRE : -SUPPLY_WIRE);
   asg_make_polygon(areastruct, 2, x, y);
   NEW_OBJINST(newinst, areastruct->topinstance->thisobject);
   instancedefaults(*newinst, sobj, x[1], y[1]);
   asg_pin_label(areastruct, (t->type == VDD) ? UP : 4, x[1], y[1], t->name);
   return TRUE;
}

/* Position of terminal t's pin on the page */

static void asg_pin_position(objinstptr inst, term *t, XPoint *p)
{
   XPoint loc;
   loc.x = t->pin_x;
   loc.y = t->pin_y;
   ReferencePosition(inst, &loc, p);
}

static Boolean asg_net_drawn(net *n)
{
   return ((n != NULL) && (n->wires != NULL)) ? TRUE : FALSE;
}

void asg_draw_module(XCWindowData *areastruct, module *m)
{
   objectptr pobj;
   objinstptr pinst, *newinst;
   tlist *tl;
   XPoint pin;
   int i, ox, oy, x[2], y[2];

   pobj = NameToObject(m->type, &pinst, FALSE);
   if (pobj == NULL) {
      Fprintf(stderr, "No library object for %s (%s)\n", m->name, m->type);
      return;
   }
   ox = m->org_x;
   oy = m->org_y;
   NEW_OBJINST(newinst, areastruct->topinstance->thisobject);
   instancedefaults(*newinst, pobj, ASG_GRID * (m->x_pos + ox), ASG_GRID * (m->y_pos + oy));
   (*newinst)->rotation = 90.0 * m->rot;
   if (m->mirror) (*newinst)->scale = -(*newinst)->scale;

   /* Keep the parameter text upright, and clear of the symbol */
   if (m->rot != ZERO) {
      static char *anchor[4] = {"20", "29", "23", "17"};
      static char *angle[4] = {"0", "270", "180", "90"};
      asg_set_instance_param(*newinst, "p_jst", anchor[m->rot]);
      asg_set_instance_param(*newinst, "p_rot", angle[m->rot]);
   }
   for (i = 0; i < m->nparams; i++)
      asg_set_instance_param(*newinst, m->pkey[i], m->pval[i]);
   {
      objinstptr inst = *newinst;
      calcbboxinst(inst);
      for (tl = m->terms; tl != NULL; tl = tl->next) {
	 asg_pin_position(inst, tl->this, &pin);
	 x[0] = pin.x;  y[0] = pin.y;
	 /* The router only avoids terminals that it connects to, so	*/
	 /* anything else is labeled at the pin, inside the module tile */
	 if (!asg_net_drawn(tl->this->nt)) {
	    if (asg_draw_supply(areastruct, tl->this, &pin) == FALSE)
	       asg_pin_label(areastruct, tl->this->side, pin.x, pin.y,
			tl->this->nt ? tl->this->nt->name : tl->this->name);
	    continue;
	 }
	 x[1] = ASG_GRID * (m->x_pos + tl->this->x_pos);
	 y[1] = ASG_GRID * (m->y_pos + tl->this->y_pos);
	 if (x[0] != x[1] && y[0] != y[1])
	    Fprintf(stderr, "ASG: skewed terminal %s on %s: %d %d to %d %d\n",
			tl->this->name, m->name, x[0], y[0], x[1], y[1]);
	 if (x[0] != x[1] || y[0] != y[1])
	    asg_make_polygon(areastruct, 2, x, y);
      }
   }
   incr_changes(areastruct->topinstance->thisobject);
}

/* Label a routed net at its first terminal */

void asg_label_net(XCWindowData *areastruct, net *n)
{
    term *t = n->terms->this;

    asg_make_label(areastruct, LOCAL, ASG_GRID * asg_term_x(t),
		ASG_GRID * asg_term_y(t), n->name);
}

/*----------------------------------------------------------------------*/
/* This function draws the path connecting the object on the screen	*/
/*----------------------------------------------------------------------*/

void asg_make_polygon(XCWindowData *clientData, int npoints, int x[], int y[])
{
   polyptr *newpoly;
   int j;
   
   NEW_POLY(newpoly, clientData->topinstance->thisobject);
   polydefaults(*newpoly, npoints, 0, 0);
   (*newpoly)->style = UNCLOSED;
   for (j = 0; j < npoints; j++) {
      (*newpoly)->points[j].x = x[j];
      (*newpoly)->points[j].y = y[j];
   }
   /* singlebbox((genericptr *)newpoly); */
   incr_changes(clientData->topinstance->thisobject);
}

/*----------------------------------------------------------------------*/
/* This function helps print the label of the object on the screen	*/
/*----------------------------------------------------------------------*/

void asg_make_label(XCWindowData *clientData, u_char dopin, int x, int y, char *data)
{
   labelptr *newlab;
   stringpart *strptr;	

   NEW_LABEL(newlab, clientData->topinstance->thisobject);
   labeldefaults(*newlab, dopin, x, y);
   (*newlab)->scale = 0.7;
	
   // (*newlab)->justify = PINVISIBLE;
   strptr = makesegment(&((*newlab)->string), NULL);
   strptr->type = TEXT_STRING;
   strptr->data.string = strdup(data);
   singlebbox((genericptr *)newlab);
   incr_changes(clientData->topinstance->thisobject);
}

/*----------------------------------------------------------------------*/
/* Hierarchy:  make symbols for subcircuits, and pages to go with them	*/
/*----------------------------------------------------------------------*/


#define SYM_PITCH 32		/* Vertical distance between pins */
#define SYM_STUB 32		/* Length of the line from box to pin */
#define SYM_CHAR 14		/* Approximate character width at text scale 0.7 */

/* Add a part to the end of a label string.  (makesegment() can't be	*/
/* used here, as it looks up parameters in the current page.)		*/

static void asg_add_part(stringpart **head, int type, char *text)
{
    stringpart *part = (stringpart *)malloc(sizeof(stringpart));

    part->type = type;
    part->nextpart = NULL;
    part->data.string = (text == NULL) ? NULL : strdup(text);
    while (*head != NULL) head = &((*head)->nextpart);
    *head = part;
}

static labelptr asg_symbol_label(objectptr obj, u_char pin, int x, int y,
	int anchor, char *text)
{
    labelptr *newlab;

    NEW_LABEL(newlab, obj);
    labeldefaults(*newlab, pin, x, y);
    (*newlab)->anchor = anchor;
    (*newlab)->scale = 0.7;
    if (text != NULL) asg_add_part(&(*newlab)->string, TEXT_STRING, text);
    return *newlab;
}

static void asg_symbol_line(objectptr obj, int x1, int y1, int x2, int y2)
{
    polyptr *newpoly;

    NEW_POLY(newpoly, obj);
    polydefaults(*newpoly, 2, x1, y1);
    (*newpoly)->style = UNCLOSED;
    (*newpoly)->points[1].x = x2;
    (*newpoly)->points[1].y = y2;
}

static void asg_symbol_param(objectptr obj, char *key, char *value)
{
    oparamptr ops = make_new_parameter(key);

    ops->type = XC_STRING;
    ops->which = P_SUBSTRING;
    ops->parameter.string = NULL;
    asg_add_part(&ops->parameter.string, TEXT_STRING, value);
    asg_add_part(&ops->parameter.string, PARAM_END, NULL);
    ops->next = obj->params;
    obj->params = ops;
}

/* Append a list of pin names to a label, using SPICE line continuation */

static void asg_add_pin_text(labelptr lab, char *prefix, int npins, char **pins)
{
    char *text;
    int i, len = 0;

    for (i = 0; i < npins; i++) {
	if (len > 60) {
	    asg_add_part(&lab->string, RETURN, NULL);
	    asg_add_part(&lab->string, TEXT_STRING, "+");
	    len = 0;
	}
	text = (char *)malloc(strlen(pins[i]) + strlen(prefix) + 2);
	sprintf(text, " %s%s", prefix, pins[i]);
	asg_add_part(&lab->string, TEXT_STRING, text);
	len += strlen(text);
	free(text);
    }
}

/* Create a box symbol in the user library.  The first half of the pins	*/
/* go down the left side and the rest go down the right side.  Returns	*/
/* the full name of the new object, which may differ from "name" if	*/
/* there already is an object with that name.				*/

char *asg_make_symbol(char *name, int npins, char **pins)
{
    int libnum = xobjs.numlibs - 1;
    int i, nleft, x, y, w, h, wleft = 0, wright = 0, len;
    objectptr obj;
    objinstptr inst;
    labelptr lab;
    polyptr *box;

    nleft = (npins + 1) / 2;
    for (i = 0; i < npins; i++) {
	len = SYM_CHAR * strlen(pins[i]);
	if (i < nleft) {
	    if (len > wleft) wleft = len;
	}
	else if (len > wright) wright = len;
    }
    w = (wleft + wright + 64) / 2;
    if (w < SYM_CHAR * (int)strlen(name) / 2) w = SYM_CHAR * strlen(name) / 2;
    if (w < 48) w = 48;
    w = 32 * ((w + 31) / 32);
    h = 16 * ((nleft > 0) ? nleft : 1) + 16;
    h = 16 * ((h + 15) / 16);

    obj = (objectptr)malloc(sizeof(object));
    initmem(obj);
    snprintf(obj->name, 79, "::%s", name);
    obj->schemtype = SYMBOL;

    xobjs.userlibs[libnum].library = (objectptr *)
		realloc(xobjs.userlibs[libnum].library,
		(xobjs.userlibs[libnum].number + 1) * sizeof(objectptr));
    xobjs.userlibs[libnum].library[xobjs.userlibs[libnum].number++] = obj;
    checkname(obj);

    asg_symbol_param(obj, "index", "?");

    NEW_POLY(box, obj);
    polydefaults(*box, 4, -w, -h);
    (*box)->style = NORMAL;
    (*box)->points[1].x = -w;
    (*box)->points[1].y = h;
    (*box)->points[2].x = w;
    (*box)->points[2].y = h;
    (*box)->points[3].x = w;
    (*box)->points[3].y = -h;

    for (i = 0; i < npins; i++) {
	y = h - 16 - SYM_PITCH * ((i < nleft) ? i : i - nleft) - 16;
	y = 16 * (int)floor((double)y / 16.0);
	x = (i < nleft) ? -w : w;
	asg_symbol_line(obj, x, y, (i < nleft) ? x - SYM_STUB : x + SYM_STUB, y);
	asg_symbol_label(obj, LOCAL, (i < nleft) ? x - SYM_STUB : x + SYM_STUB, y,
		(i < nleft) ? (ANCHOR_RIGHT | NOTLEFT | NOTBOTTOM) : NOTBOTTOM, pins[i]);
	asg_symbol_label(obj, NORMAL, (i < nleft) ? x + 8 : x - 8, y,
		(i < nleft) ? NOTBOTTOM : (ANCHOR_RIGHT | NOTLEFT | NOTBOTTOM), pins[i]);
    }
    asg_symbol_label(obj, NORMAL, 0, h + 8, NOTLEFT, GetCanonicalName(obj->name));
    lab = asg_symbol_label(obj, NORMAL, 0, -h - 8, NOTLEFT | NOTBOTTOM | ANCHOR_TOP, "X");
    asg_add_part(&lab->string, PARAM_START, "index");

    /* Netlist information */
    lab = asg_symbol_label(obj, INFO, 0, -h - 64, NOTLEFT, "spice:X");
    asg_add_part(&lab->string, PARAM_START, "index");
    asg_add_pin_text(lab, "%p", npins, pins);
    asg_add_part(&lab->string, TEXT_STRING, " %n");

    inst = addtoinstlist(libnum, obj, FALSE);
    calcbbox(inst);
    composelib(LIBRARY + libnum);
    return obj->name;
}

/* Full name of a library object which can represent a subcircuit that	*/
/* the SPICE file does not define, or NULL				*/

char *asg_find_symbol(char *name)
{
    objectptr obj = NameToObject(name, NULL, FALSE);

    return (obj == NULL) ? NULL : obj->name;
}

/* Go to the first blank page, or a new one if there are none, unless	*/
/* "current" is TRUE.  "reserved" is a page to leave alone.		*/

int asg_new_page(int current, int reserved)
{
    int i;

    if (current == FALSE) {
	for (i = 0; i < xobjs.pages; i++) {
	    if (i == reserved) continue;
	    if (xobjs.pagelist[i]->pageinst == NULL) break;
	    if ((xobjs.pagelist[i]->pageinst->thisobject->parts == 0) &&
			(xobjs.pagelist[i]->pageinst->thisobject->symschem == NULL))
		break;
	}
	newpage((short)((i < xobjs.pages) ? i : 255));
    }
    return areawin->page;
}

void asg_goto_page(int page)
{
    if (page != areawin->page) newpage((short)page);
}

/* Place and route the current modules on the current page */

void asg_route_page()
{
    if (modules != NULL) Route(areawin, False);
}

/* Link the current page to its symbol and add the subcircuit header */

void asg_finish_subckt(char *symname, int npins, char **pins)
{
    objectptr page = areawin->topinstance->thisobject;
    objectptr sym = NameToObject(symname, NULL, FALSE);
    labelptr lab;
    int x, y;

    x = 16 * ((page->bbox.lowerleft.x + page->bbox.width / 2) / 16);
    y = 16 * (page->bbox.lowerleft.y / 16) - 96;
    lab = asg_symbol_label(page, INFO, x, y, NOTLEFT, "spice1:.subckt %n");
    asg_add_pin_text(lab, "", npins, pins);
    asg_symbol_label(page, INFO, x, y - 96, NOTLEFT, "spice-1:.ends");
    if ((sym != NULL) && (page->symschem == NULL)) schemassoc(page, sym);
    calcbbox(areawin->topinstance);
    centerview(areawin->topinstance);
    incr_changes(page);
}

/*----------------------------------------------------------------------*/
/* Free memory for SPAR structures					*/
/*----------------------------------------------------------------------*/

void spar_destructor()
{
   /* (Prototype:  leaks the previous design) */
   modules = NULL;
   nets = NULL;
   module_count = node_count = terminal_count = 0;
}

/*----------------------------------------------------------------------*/
/* Generate SPAR structures						*/
/*----------------------------------------------------------------------*/

void spar_constructor()
{
   newnode("$0");
   newnode("$1");
   newnode("_DUMMY_SIGNAL_");
}

#endif /* ASG */
