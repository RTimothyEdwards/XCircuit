/*----------------------------------------------------------------------*/
/* asg.c --- Automatic schematic generation:  the circuit, and drawing	*/
/* it in xcircuit							*/
/*									*/
/* The netlist reader describes one page of the schematic by calling	*/
/* asg_clear(), then asg_add_device() for each device, each followed by	*/
/* asg_add_pin() and asg_add_param(), and then asg_route_page().	*/
/*									*/
/* SPDX-License-Identifier: Apache-2.0					*/
/*----------------------------------------------------------------------*/

#ifdef ASG

#include "asg.h"

extern Globaldata xobjs;
extern XCWindowData *areawin;
extern char *GetCanonicalName(char *);
extern objectptr NameToObject(char *, objinstptr *, Boolean);
extern void asg_make_polygon(XCWindowData *, int, int *, int *);
static labelptr asg_symbol_label(objectptr, u_char, int, int, int, char *);

#define ANCHOR_RIGHT RIGHT
#define ANCHOR_TOP TOP

/*----------------------------------------------------------------------*/
/* The circuit								*/
/*----------------------------------------------------------------------*/

asg_part *asg_parts = NULL;		/* Last one first */
asg_net *asg_nets = NULL;

static int asg_nparts = 0;
static asg_part *asg_current = NULL;	/* Device being described */

void asg_free_wires(asg_net *n)
{
    if (n->wires != NULL) {
	if (n->wires->seg != NULL) free(n->wires->seg);
	free(n->wires);
	n->wires = NULL;
    }
}

#ifdef TCL_WRAPPER

void *asg_calloc(size_t n, size_t size)
{
    void *p = Tcl_Alloc(n * size);

    memset(p, 0, n * size);
    return p;
}

#endif

/* Remove everything */

void asg_clear(void)
{
    asg_part *m;
    asg_pin *t;
    asg_net *n;
    int i;

    while ((m = asg_parts) != NULL) {
	asg_parts = m->next;
	while ((t = m->pins) != NULL) {
	    m->pins = t->next;
	    free(t->pin);
	    free(t->netname);
	    free(t);
	}
	for (i = 0; i < m->nparams; i++) {
	    free(m->pkey[i]);
	    free(m->pval[i]);
	}
	free(m->name);
	free(m->type);
	free(m);
    }
    while ((n = asg_nets) != NULL) {
	asg_nets = n->next;
	asg_free_wires(n);
	free(n->name);
	free(n);
    }
    asg_nparts = 0;
    asg_current = NULL;
}

/* Recognize supply nets by name.  Returns VDD, GND, or 0.  Allows a	*/
/* prefix "a" or "d" and a short suffix, as in "avdd", "vssd1", "vddh"	*/

int asg_supply_net(char *name)
{
    static struct { char *base; int type; } supplies[] = {
	{"vdd", SUPPLY_HIGH}, {"vcc", SUPPLY_HIGH}, {"vpwr", SUPPLY_HIGH}, {"vpb", SUPPLY_HIGH},
	{"vss", SUPPLY_LOW}, {"gnd", SUPPLY_LOW}, {"vgnd", SUPPLY_LOW}, {"vee", SUPPLY_LOW}, {"vnb", SUPPLY_LOW},
	{NULL, 0}
    };
    int i, len, pass;

    if (!strcmp(name, "0")) return SUPPLY_LOW;
    for (pass = 0; pass < 2; pass++) {
	for (i = 0; supplies[i].base != NULL; i++) {
	    len = strlen(supplies[i].base);
	    if (strncasecmp(name, supplies[i].base, len)) continue;
	    if (strspn(name + len, "0123456789adhiloADHILO_!") == strlen(name + len))
		return supplies[i].type;
	}
	if ((*name == 'a') || (*name == 'd') || (*name == 'A') || (*name == 'D')) name++;
	else break;
    }
    return 0;
}

/* True if a MOSFET bulk connection does not need to be drawn */

int asg_bulk_supply(char *name, int ptype)
{
    return asg_supply_net(name) == (ptype ? SUPPLY_HIGH : SUPPLY_LOW);
}

/* Size a part from the pin positions of the xcircuit object.	*/

static void asg_part_size(asg_part *m, objectptr obj)
{
    genericptr *pgen;
    int x1 = -2, x2 = 2, y1 = -2, y2 = 2, px, py;

    for (pgen = obj->plist; pgen < obj->plist + obj->parts; pgen++) {
	if (IS_LABEL(*pgen) && TOLABEL(pgen)->pin == LOCAL) {
	    px = (int)rint((double)TOLABEL(pgen)->position.x / ASG_GRID);
	    py = (int)rint((double)TOLABEL(pgen)->position.y / ASG_GRID);
	    x1 = MIN(x1, px);  x2 = MAX(x2, px);
	    y1 = MIN(y1, py);  y2 = MAX(y2, py);
	}
	else if (IS_POLYGON(*pgen)) {
	    polyptr poly = TOPOLY(pgen);
	    int i;
	    for (i = 0; i < poly->number; i++) {
		x1 = MIN(x1, (int)floor((double)poly->points[i].x / ASG_GRID));
		x2 = MAX(x2, (int)ceil((double)poly->points[i].x / ASG_GRID));
		y1 = MIN(y1, (int)floor((double)poly->points[i].y / ASG_GRID));
		y2 = MAX(y2, (int)ceil((double)poly->points[i].y / ASG_GRID));
	    }
	}
    }
    m->org_x = -x1;
    m->org_y = -y1;
    m->w = x2 - x1;
    m->h = y2 - y1;
}

/* Add a device, which is drawn with the given xcircuit object */

void asg_add_device(char *name, char *type)
{
    asg_part *m;
    objectptr obj;

    asg_current = NULL;
    m = (asg_part *)calloc(1, sizeof(asg_part));
    m->name = strdup(name);
    m->type = strdup(type);
    obj = NameToObject(type, NULL, FALSE);
    if (obj != NULL) asg_part_size(m, obj);
    m->next = asg_parts;
    asg_parts = m;
    asg_nparts++;
    asg_current = m;
}

/* Give the current device a parameter, if "val" is not NULL */

void asg_add_param(char *key, char *val)
{
    asg_part *m = asg_current;

    if ((m == NULL) || (val == NULL) || (m->nparams >= ASG_MAX_PARAMS)) return;
    m->pkey[m->nparams] = strdup(key);
    m->pval[m->nparams++] = strdup(val);
}

/* Connect a pin of the current device */

void asg_add_pin(char *pin, char *netname)
{
    asg_part *m = asg_current;
    asg_pin *t;
    asg_net *n;
    objinstptr inst;
    int x, y, left, right, up, down;

    if ((m == NULL) || (NameToObject(m->type, &inst, FALSE) == NULL)) return;
    if (NameToPinLocation(inst, pin, &x, &y) < 0) {
	Fprintf(stderr, "Object %s has no pin named %s\n", m->type, pin);
	return;
    }

    t = (asg_pin *)calloc(1, sizeof(asg_pin));
    t->pin = strdup(pin);
    t->netname = strdup(netname);
    t->part = m;
    t->pin_x = x;
    t->pin_y = y;
    t->next = m->pins;
    m->pins = t;

    /* Wires connect at the nearest side of the box */

    t->x = m->org_x + (int)rint((double)x / ASG_GRID);
    t->y = m->org_y + (int)rint((double)y / ASG_GRID);
    left = t->x;
    right = m->w - t->x;
    down = t->y;
    up = m->h - t->y;
    if ((up <= down) && (up <= left) && (up <= right)) {
	t->side = SIDE_UP;
	t->y = m->h + 1;
    }
    else if ((down <= left) && (down <= right)) {
	t->side = SIDE_DOWN;
	t->y = -1;
    }
    else if (left <= right) {
	t->side = SIDE_LEFT;
	t->x = -1;
    }
    else {
	t->side = SIDE_RIGHT;
	t->x = m->w + 1;
    }

    /* Supplies are not wired.  Each pin gets a symbol instead. */

    for (n = asg_nets; n != NULL; n = n->next)
	if (!strcmp(n->name, netname)) break;
    if (n == NULL) {
	n = (asg_net *)calloc(1, sizeof(asg_net));
	n->name = strdup(netname);
	n->next = asg_nets;
	asg_nets = n;
    }
    t->supply = asg_supply_net(netname);
    if (t->supply != SUPPLY_NONE) return;

    t->net = n;
    t->netnext = n->pins;
    n->pins = t;
}

/* The same, for a library object whose pins are only known by their	*/
/* order in its "spice" label						*/

void asg_add_pin_number(int number, char *netname)
{
    objinstptr inst;
    char *pin;

    if ((asg_current == NULL) ||
		(NameToObject(asg_current->type, &inst, FALSE) == NULL)) return;
    pin = parsepininfo(inst, "spice", number);
    if (pin == NULL) pin = defaultpininfo(inst, number);
    if (pin == NULL) return;
    asg_add_pin(pin, netname);
    free(pin);
}

int asg_net_size(asg_net *n)
{
    asg_pin *t;
    int count = 0;

    for (t = n->pins; t != NULL; t = t->netnext) count++;
    return count;
}

/* Turn a part which has not been turned before */

void asg_rotate(asg_part *m, int rot)
{
    asg_pin *t;
    int i, x;

    m->rot = rot;
    for (i = 0; i < rot; i++) {
	/* One quarter turn clockwise */
	for (t = m->pins; t != NULL; t = t->next) {
	    x = t->x;
	    t->x = t->y;
	    t->y = m->w - x;
	    t->side = (t->side + 1) % 4;
	}
	x = m->org_x;
	m->org_x = m->org_y;
	m->org_y = m->w - x;
	x = m->w;
	m->w = m->h;
	m->h = x;
    }
}

/*----------------------------------------------------------------------*/
/* Wire cleanup.  Reduce the segments of a net to a tree which avoids	*/
/* all parts, and join the pieces that are in line.			*/
/*----------------------------------------------------------------------*/

void asg_add_segment(asg_net *n, int x1, int y1, int x2, int y2)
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
    asg_part *ml;
    asg_part *m;

    for (ml = asg_parts; ml != NULL; ml = ml->next) {
	m = ml;
	if ((s->x2 >= m->x) && (s->x1 <= m->x + m->w) &&
		(s->y2 >= m->y) && (s->y1 <= m->y + m->h))
	    return TRUE;
    }
    return FALSE;
}

static int asg_term_x(asg_pin *t)
{
    return t->x + t->part->x;
}

static int asg_term_y(asg_pin *t)
{
    return t->y + t->part->y;
}

static Boolean asg_term_at(asg_net *n, int x, int y)
{
    asg_pin *tl;

    for (tl = n->pins; tl != NULL; tl = tl->netnext)
	if ((asg_term_x(tl) == x) && (asg_term_y(tl) == y)) return TRUE;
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

void asg_clean_wires(asg_net *n)
{
    asg_wires *w = n->wires;
    asg_seg *old, *s, *t;
    asg_pin *tl;
    int nold, nterm, ncut, npt, i, j, k, g1, g2;
    int *cut, *pt, *grp;
    Boolean horiz, changed;

    if (w == NULL) return;
    old = w->seg;
    nold = w->nseg;
    w->seg = NULL;
    w->nseg = 0;
    nterm = asg_net_size(n);

    /* Split segments wherever they meet each other or a terminal, and	*/
    /* keep only the pieces which are clear of all parts.		*/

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
	for (tl = n->pins; tl != NULL; tl = tl->netnext)
	    if (asg_on_segment(asg_term_x(tl), asg_term_y(tl), s))
		cut[ncut++] = horiz ? asg_term_x(tl) : asg_term_y(tl);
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

    tl = n->pins;
    g1 = asg_group(pt, grp, &npt, asg_term_x(tl), asg_term_y(tl));
    for (tl = tl->netnext; tl != NULL; tl = tl->netnext) {
	g2 = asg_group(pt, grp, &npt, asg_term_x(tl), asg_term_y(tl));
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

static Boolean asg_wires_touch(asg_net *a, asg_net *b)
{
    int i, j;
    asg_seg *s, *t;
    asg_pin *tl;

    for (i = 0; i < a->wires->nseg; i++) {
	s = a->wires->seg + i;
	for (j = 0; j < b->wires->nseg; j++) {
	    t = b->wires->seg + j;
	    if (asg_on_segment(s->x1, s->y1, t) || asg_on_segment(s->x2, s->y2, t) ||
			asg_on_segment(t->x1, t->y1, s) ||
			asg_on_segment(t->x2, t->y2, s))
		return TRUE;
	}
	for (tl = b->pins; tl != NULL; tl = tl->netnext)
	    if (asg_on_segment(asg_term_x(tl), asg_term_y(tl), s))
		return TRUE;
    }
    return FALSE;
}

/* Supply pins, and pins which are connected by name, are not known to	*/
/* the router, so check them separately.  Such a pin is just inside	*/
/* the part from its terminal, and a supply symbol is just outside.	*/

static Boolean asg_wires_touch_pin(asg_net *n, asg_pin *t)
{
    int i, dx = 0, dy = 0, x = asg_term_x(t), y = asg_term_y(t);
    asg_seg s;

    if (t->side == SIDE_LEFT) dx = 1;
    else if (t->side == SIDE_RIGHT) dx = -1;
    else if (t->side == SIDE_UP) dy = -1;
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

void asg_check_wires(asg_net *netlist)
{
    asg_net *nl, *nl2;
    asg_part *ml;
    asg_pin *tl;

    for (nl = netlist; nl != NULL; nl = nl->next)
	for (ml = asg_parts; ml != NULL; ml = ml->next)
	    for (tl = ml->pins; tl != NULL; tl = tl->next) {
		if ((nl->wires == NULL) || (tl->net == nl)) continue;
		if ((tl->net != NULL) && (tl->net->wires != NULL)) continue;
		if (asg_wires_touch_pin(nl, tl) == TRUE) {
		    Fprintf(stderr, "Wires of net %s touch pin %s of %s\n",
			nl->name, tl->pin ? tl->pin : "",
			ml->name);
		    asg_free_wires(nl);
		}
	    }

    for (nl = netlist; nl != NULL; nl = nl->next)
	for (nl2 = netlist; nl2 != NULL; nl2 = nl2->next) {
	    if ((nl == nl2) || (nl->wires == NULL) || (nl2->wires == NULL))
		continue;
	    if (asg_wires_touch(nl, nl2) == TRUE) {
		Fprintf(stderr, "Wires of net %s touch net %s\n", nl->name,
			nl2->name);
		asg_free_wires(nl);
	    }
	}
}

/*----------------------------------------------------------------------*/
/* Draw the wires of a net, joined into the longest possible polygons,	*/
/* with a dot wherever three or more wires meet.  Uses up the segments.	*/
/*----------------------------------------------------------------------*/

void asg_draw_wires(XCWindowData *areastruct, asg_net *n)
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

/* Number of characters in the text that the symbol displays, in the	*/
/* longest line								*/

int asg_param_length(asg_part *m)
{
   int i, n, len = 0, wlen = 0;

   for (i = 0; i < m->nparams; i++) {
      n = strlen(m->pval[i]);
      if (!strcmp(m->pkey[i], "width")) wlen = n;
      else if (!strcmp(m->pkey[i], "mult")) len += n + 1;
      else if (!strcmp(m->pkey[i], "length") || !strcmp(m->pkey[i], "value") ||
		!strcmp(m->pkey[i], "units")) len += n;
   }
   if (!strcmp(m->type, "MSFET") || !strcmp(m->type, "PMOS")) return wlen + len + 5;
   if (!strcmp(m->type, "NMOS3") || !strcmp(m->type, "PMOS3")) return max(wlen, len) + 2;
   if (!strcmp(m->type, "RESTR") || !strcmp(m->type, "CAPC")) len += wlen;
   return (len > 0) ? len + 2 : 0;
}

/* Net name at an unconnected pin, reading away from the part */

static void asg_text_label(XCWindowData *areastruct, int side, int x, int y, char *name)
{
   static int anchors[6] = {
	ANCHOR_RIGHT | NOTLEFT | NOTBOTTOM,		/* LEFT */
	NOTLEFT,					/* UP */
	NOTBOTTOM,					/* RIGHT */
	ANCHOR_TOP | NOTLEFT | NOTBOTTOM,		/* DOWN */
	NORMAL,						/* Right of a wire going up */
	ANCHOR_RIGHT | NOTLEFT				/* Left of the same */
   };
   labelptr lab = asg_symbol_label(areastruct->topinstance->thisobject, LOCAL,
		x, y, anchors[side], name);
   singlebbox((genericptr *)&lab);
}

/* The same, with a "circle" symbol between the pin and the label */

static void asg_pin_label(XCWindowData *areastruct, int side, int textside,
	int x, int y, char *name)
{
   static float angle[4] = {180.0, 270.0, 0.0, 90.0};	/* Clockwise */
   objectptr cobj = NameToObject("circle", NULL, FALSE);
   objinstptr *newinst;
   XPoint end, loc;

   loc.x = x;
   loc.y = y;
   if ((cobj != NULL) && (side >= SIDE_LEFT) && (side <= SIDE_DOWN)) {
      NEW_OBJINST(newinst, areastruct->topinstance->thisobject);
      instancedefaults(*newinst, cobj, x, y);
      (*newinst)->rotation = angle[side];
      calcbboxinst(*newinst);
      end.x = 16;		/* The other pin of the circle */
      end.y = 0;
      ReferencePosition(*newinst, &end, &loc);
   }
   asg_text_label(areastruct, textside, loc.x, loc.y, name);
}

/* Supply symbol, on a short wire from the pin.  Returns FALSE if the	*/
/* pin does not point in the right direction for one.			*/

#define SUPPLY_WIRE 32

static Boolean asg_draw_supply(XCWindowData *areastruct, asg_pin *t, int left,
	XPoint *pin)
{
   objectptr sobj;
   objinstptr *newinst;
   int x[2], y[2];

   if (t->net != NULL) return FALSE;
   if (!((t->supply == SUPPLY_HIGH) && (t->side == SIDE_UP)) &&
		!((t->supply == SUPPLY_LOW) && (t->side == SIDE_DOWN))) return FALSE;
   sobj = NameToObject((t->supply == SUPPLY_HIGH) ? "SUPPLY" : "GROUND", NULL, FALSE);
   if (sobj == NULL) return FALSE;

   x[0] = x[1] = pin->x;
   y[0] = pin->y;
   y[1] = pin->y + ((t->supply == SUPPLY_HIGH) ? SUPPLY_WIRE : -SUPPLY_WIRE);
   asg_make_polygon(areastruct, 2, x, y);
   NEW_OBJINST(newinst, areastruct->topinstance->thisobject);
   instancedefaults(*newinst, sobj, x[1], y[1]);
   asg_text_label(areastruct, (t->supply == SUPPLY_HIGH) ? SIDE_UP :
		(left ? 5 : 4), x[1], y[1], t->netname);
   return TRUE;
}

/* Position of terminal t's pin on the page */

static void asg_pin_position(objinstptr inst, asg_pin *t, XPoint *p)
{
   XPoint loc;
   loc.x = t->pin_x;
   loc.y = t->pin_y;
   ReferencePosition(inst, &loc, p);
}

static Boolean asg_net_drawn(asg_net *n)
{
   return ((n != NULL) && (n->wires != NULL)) ? TRUE : FALSE;
}

/* Library symbols place their text with parameters named "p_...".  If	*/
/* the library has a copy of the symbol on its side, then arrange the	*/
/* text in the same way.						*/

static Boolean asg_turn_text(objinstptr inst)
{
    int i;
    liblistptr spec;
    objinstptr linst;
    oparamptr ops, newops;

    if (!strncmp(inst->thisobject->name, "asg_spice::", 11)) return FALSE;
    for (i = 0; i < xobjs.numlibs; i++)
	for (spec = xobjs.userlibs[i].instlist; spec != NULL; spec = spec->next) {
	    linst = spec->thisinst;
	    if (linst->thisobject != inst->thisobject) continue;
	    if ((linst->rotation != 90.0) && (linst->rotation != 270.0)) continue;
	    for (ops = linst->params; ops != NULL; ops = ops->next) {
		if (strncmp(ops->key, "p_", 2)) continue;
		newops = copyparameter(ops);
		newops->next = inst->params;
		inst->params = newops;
	    }
	    return TRUE;
	}
    return FALSE;
}

/* True for a symbol which is not from asg_spice or made by		*/
/* asg_make_symbol()							*/

int asg_is_library(asg_part *m)
{
    return ((strstr(m->type, "::") != NULL) && strncmp(m->type, "::", 2) &&
		strncmp(m->type, "asg_spice::", 11)) ? TRUE : FALSE;
}

/* Symbols made by asg_make_symbol() for which the sides of the pins do	*/
/* not show their direction						*/

static char **asg_undirected = NULL;
static int asg_nundirected = 0;

int asg_is_directed(asg_part *m)
{
    int i;

    for (i = 0; i < asg_nundirected; i++)
	if (!strcmp(m->type, asg_undirected[i])) return FALSE;
    return TRUE;
}

/* Find how far the text of a symbol goes beyond its box, for symbols	*/
/* from other libraries than asg_spice.  Returns FALSE if		*/
/* asg_param_length() should be used.					*/

int asg_text_box(asg_part *m, int *left, int *right, int *down, int *up)
{
    objectptr obj;
    objinstptr inst;
    int i, x1, x2, y1, y2;

    if (!asg_is_library(m)) return FALSE;
    if ((obj = NameToObject(m->type, NULL, FALSE)) == NULL) return FALSE;
    inst = (objinstptr)malloc(sizeof(objinst));
    instancedefaults(inst, obj, 0, 0);
    for (i = 0; i < m->nparams; i++)
	asg_set_instance_param(inst, m->pkey[i], m->pval[i]);
    if ((m->rot == ROT_90) || (m->rot == ROT_270)) asg_turn_text(inst);
    calcbboxinst(inst);
    x1 = inst->bbox.lowerleft.x;
    y1 = inst->bbox.lowerleft.y;
    x2 = x1 + inst->bbox.width;
    y2 = y1 + inst->bbox.height;
    if (m->mirror) {
	i = x1;
	x1 = -x2;
	x2 = -i;
    }
    for (i = 0; i < m->rot; i++) {
	/* One quarter turn clockwise */
	int ox1 = x1, ox2 = x2;
	x1 = y1;
	x2 = y2;
	y1 = -ox2;
	y2 = -ox1;
    }
    x1 = (int)floor((double)x1 / ASG_GRID);
    y1 = (int)floor((double)y1 / ASG_GRID);
    x2 = (int)ceil((double)x2 / ASG_GRID);
    y2 = (int)ceil((double)y2 / ASG_GRID);
    *left = MAX(0, -x1 - m->org_x);
    *down = MAX(0, -y1 - m->org_y);
    *right = MAX(0, m->org_x + x2 - m->w);
    *up = MAX(0, m->org_y + y2 - m->h);
    while (inst->params != NULL) free_instance_param(inst, inst->params);
    free(inst);
    return TRUE;
}

void asg_draw_module(XCWindowData *areastruct, asg_part *m)
{
   objectptr pobj;
   objinstptr pinst, *newinst;
   asg_pin *tl;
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
   instancedefaults(*newinst, pobj, ASG_GRID * (m->x + ox), ASG_GRID * (m->y + oy));
   (*newinst)->rotation = 90.0 * m->rot;
   if (m->mirror) (*newinst)->scale = -(*newinst)->scale;

   /* Keep the parameter text upright, and clear of the symbol */
   if ((m->rot != ROT_0) && !(asg_is_library(m) &&
		((m->rot == ROT_180) || asg_turn_text(*newinst)))) {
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
      for (tl = m->pins; tl != NULL; tl = tl->next) {
	 asg_pin_position(inst, tl, &pin);
	 x[0] = pin.x;  y[0] = pin.y;
	 /* The router only avoids terminals that it connects to, so	*/
	 /* anything else is labeled at the pin, inside the part tile */
	 if (!asg_net_drawn(tl->net)) {
	    /* Library symbols have more text, which may extend below the	*/
	    /* pin, so the name goes on the other side.			*/
	    int below = tl->side;
	    if ((below == SIDE_DOWN) && asg_is_library(m) && (m->rot != ROT_90) &&
			(m->rot != ROT_270))
	       below = m->mirror ? SIDE_RIGHT : SIDE_LEFT;
	    if ((m->rot == ROT_180) && (below != tl->side)) below = SIDE_LEFT;
	    if (asg_draw_supply(areastruct, tl, (below == SIDE_LEFT), &pin) == FALSE)
	       asg_pin_label(areastruct, tl->side, below, pin.x, pin.y,
			tl->net ? tl->net->name : tl->netname);
	    continue;
	 }
	 x[1] = ASG_GRID * (m->x + tl->x);
	 y[1] = ASG_GRID * (m->y + tl->y);
	 if (x[0] != x[1] && y[0] != y[1])
	    Fprintf(stderr, "ASG: skewed terminal %s on %s: %d %d to %d %d\n",
			tl->pin, m->name, x[0], y[0], x[1], y[1]);
	 if (x[0] != x[1] || y[0] != y[1])
	    asg_make_polygon(areastruct, 2, x, y);
      }
   }
   incr_changes(areastruct->topinstance->thisobject);
}

/* Boxes already used by net labels on this page, in grid units */

static asg_seg *asg_labels = NULL;
static int asg_nlabels = 0;

#define ASG_LABEL_WIDTH(n) (1 + (14 * (n) + 15) / 16)

static Boolean asg_overlap(asg_seg *a, int x1, int y1, int x2, int y2)
{
    return ((a->x1 <= x2) && (a->x2 >= x1) && (a->y1 <= y2) && (a->y2 >= y1)) ?
		TRUE : FALSE;
}

/* Count what a label in the given box would be printed on top of */

static int asg_label_cost(asg_seg *box, asg_net *netlist)
{
    asg_net *nl;
    asg_part *ml;
    int i, cost = 0;

    for (ml = asg_parts; ml != NULL; ml = ml->next)
	if (asg_overlap(box, ml->x, ml->y,
		ml->x + ml->w,
		ml->y + ml->h)) cost += 10;
    for (nl = netlist; nl != NULL; nl = nl->next) {
	if (nl->wires == NULL) continue;
	for (i = 0; i < nl->wires->nseg; i++) {
	    asg_seg *s = nl->wires->seg + i;
	    if (asg_overlap(box, s->x1, s->y1, s->x2, s->y2)) cost += 5;
	}
    }
    for (i = 0; i < asg_nlabels; i++) {
	asg_seg *s = asg_labels + i;
	if (asg_overlap(box, s->x1, s->y1, s->x2, s->y2)) cost += 10;
    }
    return cost;
}

/* Label all routed nets.  Each label is at one end of a wire, reading	*/
/* to the left or right of it, wherever there is the most room.  Must	*/
/* be called before asg_draw_wires(), which uses up the wires.		*/

void asg_label_nets(XCWindowData *areastruct, asg_net *netlist)
{
    asg_net *nl;
    asg_net *n;
    asg_seg *s, box, bestbox;
    labelptr lab;
    int i, j, x, y, width, cost, best, bestx, besty, bestleft;

    asg_nlabels = 0;
    for (nl = netlist; nl != NULL; nl = nl->next) {
	n = nl;
	if ((n->wires == NULL) || (n->wires->nseg == 0)) continue;
	width = ASG_LABEL_WIDTH(strlen(n->name));
	best = -1;
	for (i = 0; i < n->wires->nseg; i++) {
	    s = n->wires->seg + i;
	    for (j = 0; j < 4; j++) {
		x = (j & 1) ? s->x2 : s->x1;
		y = (j & 1) ? s->y2 : s->y1;
		/* The text is just above the end of the wire */
		box.x1 = (j & 2) ? x - width : x + 1;
		box.x2 = (j & 2) ? x - 1 : x + width;
		box.y1 = y + 1;
		box.y2 = y + 1;
		cost = 4 * asg_label_cost(&box, netlist);
		if (asg_term_at(n, x, y) == FALSE) cost += 2;
		if (j & 2) cost++;
		if ((best < 0) || (cost < best)) {
		    best = cost;
		    bestx = x;
		    besty = y;
		    bestleft = j & 2;
		    bestbox = box;
		}
	    }
	}
	asg_labels = (asg_seg *)((asg_labels == NULL) ? malloc(sizeof(asg_seg)) :
		realloc(asg_labels, (asg_nlabels + 1) * sizeof(asg_seg)));
	asg_labels[asg_nlabels++] = bestbox;

	lab = asg_symbol_label(areastruct->topinstance->thisobject, LOCAL,
		ASG_GRID * bestx, ASG_GRID * besty,
		bestleft ? (ANCHOR_RIGHT | NOTLEFT) : NORMAL, n->name);
	singlebbox((genericptr *)&lab);
    }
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

/* Create a box symbol in the user library.  Inputs are on the left,	*/
/* outputs on the right, and supplies at the top and bottom.  "dirs" has */
/* the direction of each pin.  Any others go to the side with the fewest */
/* pins.  If there are no inputs or outputs, or "dirs" is NULL, then the */
/* first half of the pins are on the left and the rest on the right.	*/
/* Returns the full name of the new object, which may differ from	*/
/* "name" if there already is an object with that name.			*/

#define SYM_ROW 32		/* Height of a line of text in the box */
#define SYM_WIDTH(s) (SYM_CHAR * (int)strlen(s))
#define SYM_GRID(x) (ASG_GRID * (((x) + ASG_GRID - 1) / ASG_GRID))

char *asg_make_symbol(char *name, int npins, char **pins, char *dirs)
{
    int libnum = xobjs.numlibs - 1;
    int i, x, y, w, h, total, others, len, rows, top, bottom, directed;
    int num[4], wide[4], next[4];
    char *side;
    objectptr obj;
    objinstptr inst;
    labelptr lab;
    polyptr *box;

    /* Find the side for each pin.  Those not known are first marked -1	*/

    side = (char *)malloc(npins + 1);
    for (i = 0; i < 4; i++) num[i] = wide[i] = 0;
    others = 0;
    for (i = 0; i < npins; i++) {
	switch ((dirs == NULL) ? PIN_UNKNOWN : dirs[i]) {
	    case PIN_INPUT: side[i] = SIDE_LEFT; break;
	    case PIN_OUTPUT: side[i] = SIDE_RIGHT; break;
	    case PIN_HIGH: side[i] = SIDE_UP; break;
	    case PIN_LOW: side[i] = SIDE_DOWN; break;
	    default: side[i] = -1; others++; break;
	}
	if (side[i] >= 0) num[(int)side[i]]++;
    }

    /* Sides mean nothing without at least one input and one output */

    directed = (num[SIDE_LEFT] > 0) && (num[SIDE_RIGHT] > 0);

    /* Share out the rest, in order, so that both sides have the same	*/
    /* number of pins if possible.					*/

    total = others + num[SIDE_LEFT] + num[SIDE_RIGHT];
    x = (total + 1) / 2 - num[SIDE_LEFT];
    for (i = 0; i < npins; i++) {
	if (side[i] < 0) {
	    side[i] = (x-- > 0) ? SIDE_LEFT : SIDE_RIGHT;
	    num[(int)side[i]]++;
	}
	y = SYM_WIDTH(pins[i]);
	if ((side[i] == SIDE_LEFT) || (side[i] == SIDE_RIGHT))
	    wide[(int)side[i]] = MAX(wide[(int)side[i]], y);
	else
	    wide[(int)side[i]] += MAX(SYM_GRID(y + 32), 64);
    }

    /* The name is above the pins at the sides, below any supplies.	*/
    /* "w" and "h" are half of the size.				*/

    w = MAX(wide[SIDE_LEFT] + wide[SIDE_RIGHT] + 64, SYM_WIDTH(name) + 32);
    w = MAX(w, MAX(wide[SIDE_UP], wide[SIDE_DOWN]) + 32);
    w = 32 * ((MAX(w, 96) / 2 + 31) / 32);
    rows = MAX(1, MAX(num[SIDE_LEFT], num[SIDE_RIGHT]));
    top = SYM_ROW + ((num[SIDE_UP] > 0) ? SYM_ROW : 0);
    bottom = (num[SIDE_DOWN] > 0) ? 2 * SYM_ROW : 0;
    h = (top + rows * SYM_PITCH + bottom + 16) / 2;
    h = 32 * ((h + 31) / 32);

    obj = (objectptr)malloc(sizeof(object));
    initmem(obj);
    snprintf(obj->name, 79, "::%s", name);
    obj->schemtype = SYMBOL;

    xobjs.userlibs[libnum].library = (objectptr *)
		realloc(xobjs.userlibs[libnum].library,
		(xobjs.userlibs[libnum].number + 1) * sizeof(objectptr));
    xobjs.userlibs[libnum].library[xobjs.userlibs[libnum].number++] = obj;
    checkname(obj);
    if (!directed) {
	asg_undirected = (char **)realloc(asg_undirected,
			(asg_nundirected + 1) * sizeof(char *));
	asg_undirected[asg_nundirected++] = strdup(obj->name);
    }

    asg_symbol_param(obj, "index", "?");
    asg_symbol_param(obj, "mult", "");

    NEW_POLY(box, obj);
    polydefaults(*box, 4, -w, -h);
    (*box)->style = NORMAL;
    (*box)->points[1].x = -w;
    (*box)->points[1].y = h;
    (*box)->points[2].x = w;
    (*box)->points[2].y = h;
    (*box)->points[3].x = w;
    (*box)->points[3].y = -h;

    next[SIDE_LEFT] = next[SIDE_RIGHT] = h - top - SYM_PITCH / 2;
    next[SIDE_UP] = -wide[SIDE_UP] / 2;
    next[SIDE_DOWN] = -wide[SIDE_DOWN] / 2;
    for (i = 0; i < npins; i++) {
	if ((side[i] == SIDE_LEFT) || (side[i] == SIDE_RIGHT)) {
	    int left = (side[i] == SIDE_LEFT);

	    y = next[(int)side[i]];
	    next[(int)side[i]] -= SYM_PITCH;
	    x = left ? -w : w;
	    asg_symbol_line(obj, x, y, left ? x - SYM_STUB : x + SYM_STUB, y);
	    asg_symbol_label(obj, LOCAL, left ? x - SYM_STUB : x + SYM_STUB, y,
		left ? (ANCHOR_RIGHT | NOTLEFT | NOTBOTTOM) : NOTBOTTOM, pins[i]);
	    asg_symbol_label(obj, NORMAL, left ? x + 8 : x - 8, y,
		left ? NOTBOTTOM : (ANCHOR_RIGHT | NOTLEFT | NOTBOTTOM), pins[i]);
	}
	else {
	    int up = (side[i] == SIDE_UP);

	    len = MAX(SYM_GRID(SYM_WIDTH(pins[i]) + 32), 64);
	    x = next[(int)side[i]] + len / 2;
	    next[(int)side[i]] += len;
	    x = ASG_GRID * (int)floor((double)x / ASG_GRID);
	    y = up ? h : -h;
	    asg_symbol_line(obj, x, y, x, up ? y + SYM_STUB : y - SYM_STUB);
	    asg_symbol_label(obj, LOCAL, x, up ? y + SYM_STUB : y - SYM_STUB,
		up ? NOTLEFT : (NOTLEFT | NOTBOTTOM | ANCHOR_TOP), pins[i]);
	    asg_symbol_label(obj, NORMAL, x, up ? y - 8 : y + 8,
		up ? (NOTLEFT | NOTBOTTOM | ANCHOR_TOP) : NOTLEFT, pins[i]);
	}
    }
    free(side);
    asg_symbol_label(obj, NORMAL, 0, h - top + SYM_ROW / 2, NOTLEFT | NOTBOTTOM,
		GetCanonicalName(obj->name));
    if (bottom > 0)
	lab = asg_symbol_label(obj, NORMAL, 0, -h + bottom - SYM_ROW / 2,
		NOTLEFT | NOTBOTTOM, "X");
    else
	lab = asg_symbol_label(obj, NORMAL, 0, -h - 8,
		NOTLEFT | NOTBOTTOM | ANCHOR_TOP, "X");
    asg_add_part(&lab->string, PARAM_START, "index");
    asg_add_part(&lab->string, TEXT_STRING, " ");
    asg_add_part(&lab->string, PARAM_START, "mult");

    /* Netlist information */
    lab = asg_symbol_label(obj, INFO, 0, -h - 64, NOTLEFT, "spice:X");
    asg_add_part(&lab->string, PARAM_START, "index");
    asg_add_pin_text(lab, "%p", npins, pins);
    asg_add_part(&lab->string, TEXT_STRING, " %n ");
    asg_add_part(&lab->string, PARAM_START, "mult");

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

static int asg_start_page = -1;	/* Page for the top level */

int asg_new_page(int current, int reserved)
{
    int i;

    if (current) asg_start_page = areawin->page;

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

/* All pages that were drawn */

static short *asg_pages = NULL;
static int asg_npages = 0;

/* Set the view of the current page */

static void asg_finish_page(void)
{
    int i;

    calcbbox(areawin->topinstance);
    centerview(areawin->topinstance);

    for (i = 0; i < asg_npages; i++)
	if (asg_pages[i] == areawin->page) return;
    asg_pages = (short *)realloc(asg_pages, (asg_npages + 1) * sizeof(short));
    asg_pages[asg_npages++] = areawin->page;
}

void asg_goto_page(int page)
{
    if (page != areawin->page) newpage((short)page);
}

/* Done at the end of an import.  If there are several pages, then they	*/
/* can't be saved as an encapsulated drawing, so scale each one to fit	*/
/* the paper.								*/

void asg_finish_import(void)
{
    int i, page = areawin->page;

    for (i = 0; (asg_npages > 1) && (i < asg_npages); i++) {
	asg_goto_page(asg_pages[i]);
	xobjs.pagelist[asg_pages[i]]->pmode = 3;	/* Full page, auto-fit */
	autoscale(asg_pages[i]);
    }
    asg_goto_page(page);
    if (asg_pages != NULL) free(asg_pages);
    asg_pages = NULL;
    asg_npages = 0;

    while (asg_nundirected > 0) free(asg_undirected[--asg_nundirected]);
    if (asg_undirected != NULL) free(asg_undirected);
    asg_undirected = NULL;
}

/*----------------------------------------------------------------------*/
/* Crossings.  A wire that crosses several others is hard to follow, so	*/
/* it is better to leave it out and give both ends the name of the net.	*/
/*----------------------------------------------------------------------*/

#define CUT_CROSSINGS 3		/* Always cut a wire with this many crossings */
#define CUT_LONG 2		/* The same, for a long wire */
#define CUT_LENGTH 48		/* What is considered to be long */
#define CUT_ROUNDS 3		/* Times to try the whole drawing again */

typedef struct {
    asg_net *net;
    asg_seg *seg;
    int branch;
} asg_branch;

/* Where wires of different nets cross, or FALSE */

static Boolean asg_cross(asg_seg *s, asg_seg *t)
{
    if ((s->x1 == s->x2) == (t->x1 == t->x2)) return FALSE;
    if (s->x1 == s->x2) return asg_cross(t, s);
    return ((t->x1 > s->x1) && (t->x1 < s->x2) && (s->y1 > t->y1) &&
		(s->y1 < t->y2)) ? TRUE : FALSE;
}

/* Divide net "n" into a net for each set of pins that is still joined.	*/
/* They all have the same name.						*/

static void asg_split_net(asg_net *n, asg_branch *b, int nb, char *cut)
{
    asg_pin *t, *u, **pins;
    asg_net *part;
    int *grp, *sgrp;
    int i, j, k, old, npins;
    Boolean changed;

    npins = asg_net_size(n);
    pins = (asg_pin **)malloc(npins * sizeof(asg_pin *));
    grp = (int *)malloc(npins * sizeof(int));
    sgrp = (int *)malloc(nb * sizeof(int));

    /* Number the pieces, and find which one each pin belongs to */

    for (i = 0; i < nb; i++) sgrp[i] = i;
    do {
	changed = FALSE;
	for (i = 0; i < nb; i++) {
	    if ((b[i].net != n) || cut[b[i].branch]) continue;
	    for (j = 0; j < nb; j++) {
		if ((b[j].net != n) || cut[b[j].branch]) continue;
		if (sgrp[j] <= sgrp[i]) continue;
		if (asg_on_segment(b[i].seg->x1, b[i].seg->y1, b[j].seg) ||
			asg_on_segment(b[i].seg->x2, b[i].seg->y2, b[j].seg) ||
			asg_on_segment(b[j].seg->x1, b[j].seg->y1, b[i].seg) ||
			asg_on_segment(b[j].seg->x2, b[j].seg->y2, b[i].seg)) {
		    sgrp[j] = sgrp[i];
		    changed = TRUE;
		}
	    }
	}
    } while (changed == TRUE);
    for (k = 0, t = n->pins; t != NULL; t = t->netnext, k++) {
	pins[k] = t;
	grp[k] = nb + k;		/* On its own */
	for (i = 0; i < nb; i++)
	    if ((b[i].net == n) && !cut[b[i].branch] &&
			asg_on_segment(asg_term_x(t), asg_term_y(t), b[i].seg)) {
		grp[k] = sgrp[i];
		break;
	    }
    }

    /* The first piece keeps the original */

    n->pins = NULL;
    for (k = 0; k < npins; k++) {
	if (grp[k] < 0) continue;
	old = grp[k];
	if (k == 0) part = n;
	else {
	    part = (asg_net *)calloc(1, sizeof(asg_net));
	    part->name = strdup(n->name);
	    part->next = n->next;
	    n->next = part;
	}
	u = NULL;
	for (j = k; j < npins; j++) {
	    if (grp[j] != old) continue;
	    grp[j] = -1;
	    pins[j]->net = part;
	    pins[j]->netnext = NULL;
	    if (u == NULL) part->pins = pins[j];
	    else u->netnext = pins[j];
	    u = pins[j];
	}
    }
    free(pins);
    free(grp);
    free(sgrp);
}

/* Connect any net without wires by name only.  Returns how many.	*/

static int asg_split_unrouted(void)
{
    asg_net *n, *next;
    int count = 0;

    for (n = asg_nets; n != NULL; n = next) {
	next = n->next;
	if ((n->wires != NULL) || (asg_net_size(n) < 2)) continue;
	asg_split_net(n, NULL, 0, NULL);
	count++;
    }
    return count;
}

/* Split up nets to avoid crossings.  Returns the number of wires cut.	*/

static int asg_cut_wires(void)
{
    asg_net *n, *next;
    asg_branch *b;
    asg_seg *s;
    int *count, *length, *pair;
    char *cut;
    int nb = 0, npair = 0, maxpair = 64, ncut = 0, i, j, k, x, y, old, best;

    for (n = asg_nets; n != NULL; n = n->next)
	if (n->wires != NULL) nb += n->wires->nseg;
    if (nb == 0) return 0;
    b = (asg_branch *)malloc(nb * sizeof(asg_branch));
    count = (int *)calloc(nb, sizeof(int));
    length = (int *)calloc(nb, sizeof(int));
    cut = (char *)calloc(nb, sizeof(char));
    pair = (int *)malloc(2 * maxpair * sizeof(int));
    i = 0;
    for (n = asg_nets; n != NULL; n = n->next)
	for (j = 0; (n->wires != NULL) && (j < n->wires->nseg); j++, i++) {
	    b[i].net = n;
	    b[i].seg = n->wires->seg + j;
	    b[i].branch = i;
	}

    /* Segments that meet at a simple corner are on the same branch */

    for (i = 0; i < nb; i++)
	for (k = 0; k < 2; k++) {
	    s = b[i].seg;
	    x = (k == 0) ? s->x1 : s->x2;
	    y = (k == 0) ? s->y1 : s->y2;
	    if (asg_degree(b[i].net->wires, x, y, NULL) != 2) continue;
	    if (asg_term_at(b[i].net, x, y)) continue;
	    for (j = 0; j < nb; j++)
		if ((j != i) && (b[j].net == b[i].net) &&
			(((b[j].seg->x1 == x) && (b[j].seg->y1 == y)) ||
			((b[j].seg->x2 == x) && (b[j].seg->y2 == y)))) break;
	    if ((j == nb) || (b[j].branch == b[i].branch)) continue;
	    old = b[j].branch;
	    for (j = 0; j < nb; j++)
		if (b[j].branch == old) b[j].branch = b[i].branch;
	}

    for (i = 0; i < nb; i++) {
	s = b[i].seg;
	length[b[i].branch] += s->x2 - s->x1 + s->y2 - s->y1;
	for (j = 0; j < i; j++) {
	    if ((b[j].net == b[i].net) || !asg_cross(s, b[j].seg)) continue;
	    if (npair == maxpair) {
		maxpair *= 2;
		pair = (int *)realloc(pair, 2 * maxpair * sizeof(int));
	    }
	    pair[2 * npair] = b[i].branch;
	    pair[2 * npair++ + 1] = b[j].branch;
	    count[b[i].branch]++;
	    count[b[j].branch]++;
	}
    }

    /* Always take the one with the most crossings first */

    while (TRUE) {
	best = -1;
	for (i = 0; i < nb; i++) {
	    if (count[i] < ((length[i] > CUT_LENGTH) ? CUT_LONG : CUT_CROSSINGS))
		continue;
	    if ((best < 0) || (count[i] > count[best]) ||
			((count[i] == count[best]) && (length[i] > length[best])))
		best = i;
	}
	if (best < 0) break;
	cut[best] = TRUE;
	ncut++;
	for (i = 0; i < npair; i++)
	    if ((pair[2 * i] == best) || (pair[2 * i + 1] == best)) {
		count[pair[2 * i]]--;
		count[pair[2 * i + 1]]--;
		pair[2 * i] = pair[2 * npair - 2];
		pair[2 * i + 1] = pair[2 * npair - 1];
		npair--;
		i--;
	    }
    }

    if (ncut > 0)
	for (n = asg_nets; n != NULL; n = next) {
	    next = n->next;
	    for (i = 0; i < nb; i++)
		if ((b[i].net == n) && cut[b[i].branch]) break;
	    if (i < nb) asg_split_net(n, b, nb, cut);
	}
    free(b);
    free(count);
    free(length);
    free(cut);
    free(pair);
    return ncut;
}

/* Place and route the current parts, and draw them on the current page. */
/* Returns FALSE and draws nothing if they do not fit.			*/

static Boolean asg_route_sheet(void)
{
    asg_part *m;
    asg_net *n;
    objectptr page = areawin->topinstance->thisobject;
    int routed = 0, total = 0, i, fits;

    asg_place();
    for (i = 0; ; i++) {
	if ((fits = asg_space()) == FALSE) break;
	asg_route(FALSE);
	if ((i < CUT_ROUNDS) && (asg_cut_wires() > 0)) {
	    for (n = asg_nets; n != NULL; n = n->next) asg_free_wires(n);
	    continue;
	}
	asg_route(TRUE);
	asg_check_wires(asg_nets);

	/* Make room for the labels of any nets that could not be routed */
	if (i > CUT_ROUNDS) break;
	if (asg_split_unrouted() == 0) break;
	for (n = asg_nets; n != NULL; n = n->next) asg_free_wires(n);
	i = CUT_ROUNDS;
    }
    asg_place_done();
    if (fits == FALSE) return FALSE;

    for (m = asg_parts; m != NULL; m = m->next) asg_draw_module(areawin, m);
    asg_label_nets(areawin, asg_nets);
    for (n = asg_nets; n != NULL; n = n->next) {
	if (asg_net_size(n) >= 2) total++;
	if (n->wires == NULL) continue;
	routed++;
	asg_draw_wires(areawin, n);
    }
    Fprintf(stderr, "%d of %d nets routed, others connected by name\n",
		routed, total);
    asg_finish_page();
    incr_changes(page);
    return TRUE;
}

/*----------------------------------------------------------------------*/
/* A circuit which is too large for one page is divided over several.	*/
/* The first is the primary schematic, and the others are secondary	*/
/* schematics.  Nets that go from one page to another are connected by	*/
/* having the same name.						*/
/*----------------------------------------------------------------------*/

typedef struct asg_sheet_s {
    asg_part *parts;
    asg_net *nets;
    int nparts;
    struct asg_sheet_s *next;
} asg_sheet;

/* Divide the current parts, with no more than "limit" on each page.	*/
/* The new pages are put in front of "next".				*/

static asg_sheet *asg_divide(int limit, asg_sheet *next)
{
    asg_sheet *sheets, *sp;
    asg_part *m, *nextpart, **lastpart;
    asg_net *n, *part;
    asg_pin *t, *nextpin, **lastpin;
    int i, nsheets;

    nsheets = asg_split_parts(limit);
    for (i = nsheets - 1; i >= 0; i--) {
	sp = (asg_sheet *)calloc(1, sizeof(asg_sheet));
	sp->next = next;
	next = sheets = sp;

	/* Count the parts, and make a new net for each one on this page */

	for (m = asg_parts; m != NULL; m = m->next)
	    if (m->sheet == i) sp->nparts++;
	for (n = asg_nets; n != NULL; n = n->next) {
	    part = NULL;
	    for (t = n->pins; t != NULL; t = t->netnext) {
		if (t->part->sheet != i) continue;
		if (part == NULL) {
		    part = (asg_net *)calloc(1, sizeof(asg_net));
		    part->name = strdup(n->name);
		    part->next = sp->nets;
		    sp->nets = part;
		}
		t->net = part;
	    }
	}
    }

    /* Now that all pins point to their new nets, make the new lists */

    for (n = asg_nets; n != NULL; n = n->next)
	for (t = n->pins; t != NULL; t = nextpin) {
	    nextpin = t->netnext;
	    t->netnext = NULL;
	    for (lastpin = &t->net->pins; *lastpin != NULL;
			lastpin = &(*lastpin)->netnext);
	    *lastpin = t;
	}
    for (m = asg_parts; m != NULL; m = nextpart) {
	nextpart = m->next;
	m->next = NULL;
	for (sp = sheets, i = 0; i < m->sheet; i++) sp = sp->next;
	for (lastpart = &sp->parts; *lastpart != NULL;
		lastpart = &(*lastpart)->next);
	*lastpart = m;
    }
    asg_parts = NULL;		/* These belong to the new pages now */
    for (n = asg_nets; n != NULL; n = n->next) n->pins = NULL;
    asg_clear();
    return sheets;
}

/* Draw the current circuit, starting on the current page */

void asg_route_page(void)
{
    asg_sheet *sheets, *sp;
    objectptr primary = areawin->topinstance->thisobject, page;
    int first = areawin->page, count = 0, pages, limit;

    if (asg_parts == NULL) return;
    sheets = (asg_sheet *)calloc(1, sizeof(asg_sheet));
    sheets->parts = asg_parts;
    sheets->nets = asg_nets;
    sheets->nparts = asg_nparts;

    while ((sp = sheets) != NULL) {
	asg_parts = sp->parts;
	asg_nets = sp->nets;
	asg_nparts = sp->nparts;
	sheets = sp->next;
	limit = 0;
	if (sp->nparts > ASG_MAX_PARTS) {
	    /* Pages should have about the same number of parts */
	    pages = (sp->nparts + ASG_SPLIT_PARTS - 1) / ASG_SPLIT_PARTS;
	    limit = sp->nparts / pages;
	    limit = MIN(limit + limit / 8 + 1, ASG_MAX_PARTS);
	}
	else {
	    if (count > 0) asg_new_page(FALSE, asg_start_page);
	    if (asg_route_sheet() == FALSE) {
		if (sp->nparts > 1) limit = (sp->nparts + 1) / 2;
		else Fprintf(stderr, "SPICE import failed:  %s is too large for "
			"a page.\n", asg_parts->name);
	    }
	    else if (count++ > 0) {
		page = areawin->topinstance->thisobject;
		page->schemtype = SECONDARY;
		page->symschem = primary;
	    }
	}
	if (limit > 0) sheets = asg_divide(limit, sheets);
	else asg_clear();
	free(sp);
    }
    if (count > 1) {
	Fprintf(stderr, "Circuit is divided over %d pages\n", count);
	asg_goto_page(first);
    }
}


/* Link the current page to its symbol and add the subcircuit header */

/* True if there is a pin label with the given name on the page */

static Boolean asg_pin_on_page(objectptr page, char *name)
{
    genericptr *pgen;

    for (pgen = page->plist; pgen < page->plist + page->parts; pgen++)
	if (IS_LABEL(*pgen) && (TOLABEL(pgen)->pin == LOCAL) &&
		!textcomp(TOLABEL(pgen)->string, name, areawin->topinstance))
	    return TRUE;
    return FALSE;
}

/* Show any ports of the subcircuit which are not in the drawing.  Usually	*/
/* these are supplies used only by the hidden bulk connections.  Without	*/
/* them, the ports of the symbol and the schematic do not agree, and the	*/
/* netlist has the wrong connections.						*/

static void asg_add_missing_ports(objectptr page, int npins, char **pins)
{
    int i, x, y, wx[2], wy[2], type, pageno;
    objectptr sobj, sheet;
    objinstptr *newinst;

    x = 16 * (page->bbox.lowerleft.x / 16) - 96;
    y = 16 * ((page->bbox.lowerleft.y + page->bbox.height) / 16);
    for (i = 0; i < npins; i++) {
	pageno = -1;
	for (sheet = page; sheet != NULL; sheet = next_secondary(page, &pageno))
	    if (asg_pin_on_page(sheet, pins[i])) break;
	if (sheet != NULL) continue;
	type = asg_supply_net(pins[i]);
	sobj = (type == 0) ? NULL :
		NameToObject((type == SUPPLY_HIGH) ? "SUPPLY" : "GROUND", NULL, FALSE);
	wx[0] = wx[1] = x;
	wy[0] = y;
	wy[1] = (type == SUPPLY_LOW) ? y - SUPPLY_WIRE : y + SUPPLY_WIRE;
	asg_make_polygon(areawin, 2, wx, wy);
	if (sobj != NULL) {
	    NEW_OBJINST(newinst, page);
	    instancedefaults(*newinst, sobj, wx[1], wy[1]);
	}
	asg_text_label(areawin, (type == SUPPLY_LOW) ? 4 : SIDE_UP, wx[1], wy[1], pins[i]);
	y -= 128;
    }
}

void asg_finish_subckt(char *symname, int npins, char **pins)
{
    objectptr page = areawin->topinstance->thisobject;
    objectptr sym = NameToObject(symname, NULL, FALSE);
    objectptr sheet;
    labelptr lab;
    int x, y, pageno = -1;

    asg_add_missing_ports(page, npins, pins);
    calcbbox(areawin->topinstance);

    x = 16 * ((page->bbox.lowerleft.x + page->bbox.width / 2) / 16);
    y = 16 * (page->bbox.lowerleft.y / 16) - 96;
    lab = asg_symbol_label(page, INFO, x, y, NOTLEFT, "spice1:.subckt %n");
    asg_add_pin_text(lab, "", npins, pins);
    asg_symbol_label(page, INFO, x, y - 96, NOTLEFT, "spice-1:.ends");
    if ((sym != NULL) && (page->symschem == NULL)) schemassoc(page, sym);
    asg_finish_page();
    incr_changes(page);

    /* Name the other pages after the first */

    for (x = 2; (sheet = next_secondary(page, &pageno)) != NULL; x++) {
	sprintf(sheet->name, "%.70s_%d", page->name, x);
	while (checkpagename(sheet) < 0);
	renamepage(pageno);
    }
}

#endif /* ASG */
