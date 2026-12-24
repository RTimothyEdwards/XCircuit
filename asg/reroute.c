/*----------------------------------------------------------------------*/
/* reroute.c --- Repair and shorten the wires made by the local router	*/
/*									*/
/* The local router knows nothing about supply pins and pins connected	*/
/* by name, and sometimes gives two nets the same track.  Such nets	*/
/* lose their wires in asg_check_wires().  Here, those nets are routed	*/
/* again with a maze search over the drawing grid, which sees all of	*/
/* the modules, pins, and wires.  Nets which do have wires are also	*/
/* tried again, and get the new route if it is a better one.		*/
/*----------------------------------------------------------------------*/

#ifdef ASG

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "externs.h"

#define MAZE_MARGIN	24	/* Space for wires around the drawing */
#define MAZE_PASSES	4
#define MAX_PAIRS	30	/* Most nets for which to try all pairs */

/* Costs, in units of wire length */

#define COST_STEP	1
#define COST_BEND	10
#define COST_CROSS	8
#define COST_BOX	2	/* Next to a module */
#define COST_NEAR	3	/* Next to the parallel wire of another net */

/* What is at a grid point */

#define AT_BOX		1	/* Module, or the pin of another net */
#define AT_HORZ		2	/* Horizontal wire of another net */
#define AT_VERT		4	/* Vertical wire of another net */
#define AT_NODE		8	/* Corner, junction, or end of such a wire */
#define AT_EDGE		16	/* Next to a module */
#define AT_TREE		32	/* This net */
#define AT_GOAL		64	/* Terminal of this net, still to be reached */

#define AT_WIRE		(AT_HORZ | AT_VERT | AT_NODE)

#define COST_NONE	0x7fffffff

/* No step costs as much as NBUCKETS, so the states waiting to be	*/
/* visited always fit in a ring of buckets, one for each cost.		*/

#define NBUCKETS	32

typedef struct {
    int *state;
    int n, max;
} bucket;

static int gx, gy, gw, gh;		/* Grid origin and size */
static unsigned char *box;		/* Modules only */
static unsigned char *grid;		/* Everything, for the current net */
static int *best;			/* Cost of each state */
static int *from;			/* Previous state */
static bucket ring[NBUCKETS];

#define POINT(x, y)	(((y) - gy) * gw + (x) - gx)
#define INSIDE(x, y)	(((x) >= gx) && ((y) >= gy) && ((x) < gx + gw) && ((y) < gy + gh))

/*----------------------------------------------------------------------*/

static void mark(unsigned char *g, int x, int y, int bits)
{
    if (INSIDE(x, y)) g[POINT(x, y)] |= bits;
}

/*----------------------------------------------------------------------*/

static void ring_add(int cost, int state)
{
    bucket *b = ring + cost % NBUCKETS;

    if (b->n == b->max) {
	b->max = (b->max == 0) ? 256 : 2 * b->max;
	b->state = (int *)realloc(b->state, b->max * sizeof(int));
    }
    b->state[b->n++] = state;
}

/*----------------------------------------------------------------------*/
/* Bend or junction?  Straight joins between collinear pieces are not.	*/
/*----------------------------------------------------------------------*/

static int node_type(asg_wires *w, int x, int y, int *horz, int *vert)
{
    int i;
    asg_seg *s;

    *horz = *vert = 0;
    for (i = 0; i < w->nseg; i++) {
	s = w->seg + i;
	if (((s->x1 == x) && (s->y1 == y)) || ((s->x2 == x) && (s->y2 == y))) {
	    if (s->y1 == s->y2) (*horz)++;
	    else (*vert)++;
	}
    }
    return (((*horz == 2) && (*vert == 0)) || ((*horz == 0) && (*vert == 2))) ?
		FALSE : TRUE;
}

/*----------------------------------------------------------------------*/
/* Mark the modules and their immediate surroundings			*/
/*----------------------------------------------------------------------*/

static void mark_modules(void)
{
    mlist *ml;
    module *m;
    int x, y;

    for (ml = modules; ml != NULL; ml = ml->next) {
	m = ml->this;
	for (y = m->y_pos - 1; y <= m->y_pos + m->y_size + 1; y++)
	    for (x = m->x_pos - 1; x <= m->x_pos + m->x_size + 1; x++)
		mark(box, x, y, ((x < m->x_pos) || (y < m->y_pos) ||
			(x > m->x_pos + m->x_size) || (y > m->y_pos + m->y_size)) ?
			AT_EDGE : AT_BOX);
    }
    for (x = 0; x < gw; x++) box[x] = box[(gh - 1) * gw + x] = AT_BOX;
    for (y = 0; y < gh; y++) box[y * gw] = box[y * gw + gw - 1] = AT_BOX;
}

/*----------------------------------------------------------------------*/
/* Set up the grid as seen by net "n".  The end of an unconnected pin	*/
/* and the point beyond it are kept clear for its symbol or label.	*/
/*----------------------------------------------------------------------*/

static void mark_others(net *n)
{
    nlist *nl;
    mlist *ml;
    tlist *tl;
    term *t;
    asg_wires *w;
    asg_seg *s;
    int i, x, y, dx, dy, horz, vert;

    memcpy(grid, box, gw * gh);

    for (ml = modules; ml != NULL; ml = ml->next)
	for (tl = ml->this->terms; tl != NULL; tl = tl->next) {
	    t = tl->this;
	    if (t->nt == n) continue;
	    x = t->x_pos + t->mod->x_pos;
	    y = t->y_pos + t->mod->y_pos;
	    mark(grid, x, y, AT_BOX);
	    if ((t->nt != NULL) && (t->nt->wires != NULL)) continue;
	    dx = (t->side == LEFT) ? 1 : (t->side == RIGHT) ? -1 : 0;
	    dy = (dx != 0) ? 0 : (t->side == UP) ? -1 : 1;
	    mark(grid, x + dx, y + dy, AT_BOX);
	    mark(grid, x - dx, y - dy, AT_BOX);
	}

    for (nl = nets; nl != NULL; nl = nl->next) {
	w = nl->this->wires;
	if ((nl->this == n) || (w == NULL)) continue;
	for (i = 0; i < w->nseg; i++) {
	    s = w->seg + i;
	    for (x = s->x1; x <= s->x2; x++)
		for (y = s->y1; y <= s->y2; y++)
		    mark(grid, x, y, (s->y1 == s->y2) ? AT_HORZ : AT_VERT);
	    if (node_type(w, s->x1, s->y1, &horz, &vert))
		mark(grid, s->x1, s->y1, AT_NODE);
	    if (node_type(w, s->x2, s->y2, &horz, &vert))
		mark(grid, s->x2, s->y2, AT_NODE);
	}
    }
}

/*----------------------------------------------------------------------*/
/* Cost for a wire to arrive at point p, or -1 if it may not		*/
/*----------------------------------------------------------------------*/

static int step_cost(int p, int vertical)
{
    int cost = COST_STEP;
    int same = vertical ? AT_VERT : AT_HORZ;
    int cross = vertical ? AT_HORZ : AT_VERT;
    int side = vertical ? 1 : gw;

    if (grid[p] & (AT_BOX | AT_NODE | same)) return -1;
    if (grid[p] & cross) cost += COST_CROSS;
    if (grid[p] & AT_EDGE) cost += COST_BOX;
    if ((grid[p - side] | grid[p + side]) & same) cost += COST_NEAR;
    return cost;
}

/*----------------------------------------------------------------------*/
/* Cost of the wires a net has now, on the same terms as the search	*/
/*----------------------------------------------------------------------*/

static int wire_cost(net *n)
{
    asg_wires *w = n->wires;
    asg_seg *s;
    int i, x, y, c, horz, vert, cost = 0, bends = 0;

    if (w == NULL) return COST_NONE;
    for (i = 0; i < w->nseg; i++) {
	s = w->seg + i;
	for (x = s->x1; x <= s->x2; x++)
	    for (y = s->y1; y <= s->y2; y++) {
		if ((x == s->x1) && (y == s->y1)) continue;
		if (!INSIDE(x, y)) return COST_NONE;
		c = step_cost(POINT(x, y), (s->x1 == s->x2) ? TRUE : FALSE);
		if (c < 0) return COST_NONE;
		cost += c;
	    }
	/* Each corner is seen from both of its segments */
	node_type(w, s->x1, s->y1, &horz, &vert);
	if ((horz > 0) && (vert > 0) && (horz + vert == 2)) bends++;
	node_type(w, s->x2, s->y2, &horz, &vert);
	if ((horz > 0) && (vert > 0) && (horz + vert == 2)) bends++;
    }
    return cost + COST_BEND * bends / 2;
}

/*----------------------------------------------------------------------*/
/* Find the cheapest path from the tree to any goal.  A state is a grid	*/
/* point and the direction of arrival.  Returns the last state, or -1.	*/
/*----------------------------------------------------------------------*/

static int search(void)
{
    int i, p, q, c, dir, vertical, now, cost, state, here, empty;

    for (i = 0; i < NBUCKETS; i++) ring[i].n = 0;
    for (p = 0; p < gw * gh; p++) {
	best[2 * p] = best[2 * p + 1] = COST_NONE;
	/* No junctions on top of the wire of another net */
	if ((grid[p] & AT_TREE) && !(grid[p] & AT_WIRE))
	    for (i = 0; i < 2; i++) {
		best[2 * p + i] = 0;
		from[2 * p + i] = -1;
		ring_add(0, 2 * p + i);
	    }
    }

    now = empty = 0;
    while (empty < NBUCKETS) {
	if (ring[now % NBUCKETS].n == 0) {
	    now++;
	    empty++;
	    continue;
	}
	empty = 0;
	here = ring[now % NBUCKETS].state[--ring[now % NBUCKETS].n];
	if (now > best[here]) continue;
	p = here / 2;
	vertical = here % 2;
	if (grid[p] & AT_GOAL) return here;

	for (dir = 0; dir < 4; dir++) {
	    if (vertical != dir / 2) {
		if (grid[p] & AT_WIRE) continue;	/* No corners here, either */
		if (from[here] < 0) continue;	/* Other state does this */
	    }
	    q = p + ((dir / 2) ? gw : 1) * ((dir % 2) ? 1 : -1);
	    if (grid[q] & AT_TREE) continue;
	    c = step_cost(q, dir / 2);
	    if (c < 0) continue;
	    cost = now + c;
	    if (vertical != dir / 2) cost += COST_BEND;
	    state = 2 * q + dir / 2;
	    if (cost < best[state]) {
		best[state] = cost;
		from[state] = here;
		ring_add(cost, state);
	    }
	}
    }
    return -1;
}

/*----------------------------------------------------------------------*/
/* Route net "n", which has no wires.  Returns FALSE if not possible.	*/
/*----------------------------------------------------------------------*/

static int route_net(net *n)
{
    tlist *tl;
    int state, p, x, y, px, py, goals = 0;

    for (tl = n->terms; tl != NULL; tl = tl->next) {
	x = tl->this->x_pos + tl->this->mod->x_pos;
	y = tl->this->y_pos + tl->this->mod->y_pos;
	if (!INSIDE(x, y)) return FALSE;
	p = POINT(x, y);
	if (grid[p] & (AT_BOX | AT_WIRE)) return FALSE;
	if (grid[p] & (AT_TREE | AT_GOAL)) continue;
	if (tl == n->terms) grid[p] |= AT_TREE;
	else {
	    grid[p] |= AT_GOAL;
	    goals++;
	}
    }

    while (goals > 0) {
	state = search();
	if (state < 0) return FALSE;

	/* Add the path to the tree, and each straight run to the wires */
	p = state / 2;
	px = p % gw + gx;
	py = p / gw + gy;
	for (; state >= 0; state = from[state]) {
	    p = state / 2;
	    if (grid[p] & AT_GOAL) goals--;
	    grid[p] = (grid[p] | AT_TREE) & ~AT_GOAL;
	    if ((from[state] < 0) || (state % 2 != from[state] % 2)) {
		/* The wire changes direction at the previous point */
		if (from[state] >= 0) p = from[state] / 2;
		x = p % gw + gx;
		y = p / gw + gy;
		asg_add_segment(n, px, py, x, y);
		px = x;
		py = y;
	    }
	}
    }
    return TRUE;
}

/*----------------------------------------------------------------------*/

static void free_wires(asg_wires *w)
{
    if (w == NULL) return;
    if (w->seg != NULL) free(w->seg);
    free(w);
}

/* Give net "n" new wires, ignoring and forgetting any it had */

static int new_wires(net *n)
{
    int result;

    n->wires = NULL;
    mark_others(n);
    result = route_net(n);
    if (n->wires != NULL) {
	if (result) asg_clean_wires(n);
	else {
	    free_wires(n->wires);
	    n->wires = NULL;
	}
    }
    return (n->wires != NULL) ? TRUE : FALSE;
}

/*----------------------------------------------------------------------*/
/* Net "n" is boxed in by the wires of others.  Take away the wires of	*/
/* another net, route this one, and then route the other again.  If	*/
/* that never works for one net, try all pairs of nets.			*/
/*----------------------------------------------------------------------*/

static int push_aside(net *n)
{
    nlist *nl, *nl2;
    net *a, *b;
    asg_wires *olda, *oldb;

    for (nl = nets; nl != NULL; nl = nl->next) {
	a = nl->this;
	if ((a == n) || (a->wires == NULL)) continue;
	olda = a->wires;
	a->wires = NULL;
	if (new_wires(n)) {
	    if (new_wires(a)) {
		free_wires(olda);
		return TRUE;
	    }
	    free_wires(n->wires);
	    n->wires = NULL;
	}
	a->wires = olda;
    }

    if (list_length(nets) > MAX_PAIRS) return FALSE;
    for (nl = nets; nl != NULL; nl = nl->next) {
	a = nl->this;
	if ((a == n) || (a->wires == NULL)) continue;
	olda = a->wires;
	for (nl2 = nl->next; nl2 != NULL; nl2 = nl2->next) {
	    b = nl2->this;
	    if ((b == n) || (b->wires == NULL)) continue;
	    oldb = b->wires;
	    a->wires = b->wires = NULL;
	    if (new_wires(n) && new_wires(a) && new_wires(b)) {
		free_wires(olda);
		free_wires(oldb);
		return TRUE;
	    }
	    free_wires(n->wires);
	    free_wires(a->wires);
	    n->wires = NULL;
	    a->wires = olda;
	    b->wires = oldb;
	}
    }
    return FALSE;
}

/*----------------------------------------------------------------------*/

void asg_reroute(void)
{
    nlist *nl;
    mlist *ml;
    module *m;
    net *n;
    asg_wires *old;
    int x1, y1, x2, y2, i, pass, cost, changed;

    if (modules == NULL) return;
    x1 = y1 = 1000000;
    x2 = y2 = -1000000;
    for (ml = modules; ml != NULL; ml = ml->next) {
	m = ml->this;
	x1 = MIN(x1, m->x_pos);
	y1 = MIN(y1, m->y_pos);
	x2 = MAX(x2, m->x_pos + m->x_size);
	y2 = MAX(y2, m->y_pos + m->y_size);
    }
    gx = x1 - MAZE_MARGIN;
    gy = y1 - MAZE_MARGIN;
    gw = x2 + MAZE_MARGIN + 1 - gx;
    gh = y2 + MAZE_MARGIN + 1 - gy;

    box = (unsigned char *)calloc(gw * gh, 1);
    grid = (unsigned char *)malloc(gw * gh);
    best = (int *)malloc(2 * gw * gh * sizeof(int));
    from = (int *)malloc(2 * gw * gh * sizeof(int));
    memset(ring, 0, sizeof(ring));
    mark_modules();

    /* The first pass is only for nets without wires, so that they	*/
    /* have their turn before the space is used by something else.	*/

    for (pass = 0; pass < MAZE_PASSES; pass++) {
	changed = FALSE;
	for (nl = nets; nl != NULL; nl = nl->next) {
	    n = nl->this;
	    if (list_length(n->terms) < 2) continue;
	    if ((pass == 0) && (n->wires != NULL)) continue;

	    mark_others(n);
	    cost = wire_cost(n);
	    old = n->wires;
	    if (!new_wires(n) && (old == NULL) && (pass > 0)) push_aside(n);
	    if ((n->wires != NULL) && ((old == NULL) || (wire_cost(n) < cost))) {
		free_wires(old);
		changed = TRUE;
	    }
	    else {
		free_wires(n->wires);
		n->wires = old;
	    }
	}
	if ((pass > 0) && (changed == FALSE)) break;
    }

    free(box);
    free(grid);
    free(best);
    free(from);
    for (i = 0; i < NBUCKETS; i++)
	if (ring[i].state != NULL) free(ring[i].state);
}

#endif /* ASG */
