/*----------------------------------------------------------------------*/
/* maze.c --- Routing							*/
/*									*/
/* Nets are routed one at a time with a maze search over the drawing	*/
/* grid, which sees all of the parts, pins, and wires, and prefers	*/
/* short routes with few bends and crossings.  After all of the nets	*/
/* have been routed, each is tried again, and gets the new route if it	*/
/* is a better one.							*/
/*									*/
/* SPDX-License-Identifier: Apache-2.0					*/
/*----------------------------------------------------------------------*/

#ifdef ASG

#include "asg.h"

#define MAZE_MARGIN	24	/* Space for wires around the drawing */
#define MAZE_PASSES	4
#define MAX_PAIRS	30	/* Most nets for which to try all pairs */
#define MAX_WORK	50000000 /* Limit on the effort to rearrange nets */

/* Costs, in units of wire length */

#define COST_STEP	1
#define COST_BEND	10
#define COST_CROSS	8
#define COST_BOX	2	/* Next to a part */
#define COST_NEAR	3	/* Next to the parallel wire of another net */

/* What is at a grid point */

#define AT_BOX		1	/* Module, or the pin of another net */
#define AT_HORZ		2	/* Horizontal wire of another net */
#define AT_VERT		4	/* Vertical wire of another net */
#define AT_NODE		8	/* Corner, junction, or end of such a wire */
#define AT_EDGE		16	/* Next to a part */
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

static int *stamp;			/* Search in which best[] was set */
static int searches;			/* Number of the current search */
static int *tree;			/* Points of the tree */
static int ntree, maxtree;
static int goalx1, goalx2, goaly1, goaly2;	/* Box around the goals */
static int nnets;
static double work;			/* Total number of states visited */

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
/* Mark the parts and their immediate surroundings			*/
/*----------------------------------------------------------------------*/

static void mark_modules(void)
{
    asg_part *ml;
    asg_part *m;
    int x, y;

    for (ml = asg_parts; ml != NULL; ml = ml->next) {
	m = ml;
	for (y = m->y - 1; y <= m->y + m->h + 1; y++)
	    for (x = m->x - 1; x <= m->x + m->w + 1; x++)
		mark(box, x, y, ((x < m->x) || (y < m->y) ||
			(x > m->x + m->w) || (y > m->y + m->h)) ?
			AT_EDGE : AT_BOX);
    }
    for (x = 0; x < gw; x++) box[x] = box[(gh - 1) * gw + x] = AT_BOX;
    for (y = 0; y < gh; y++) box[y * gw] = box[y * gw + gw - 1] = AT_BOX;
}

/*----------------------------------------------------------------------*/
/* Set up the grid as seen by net "n".  The end of an unconnected pin	*/
/* and the point beyond it are kept clear for its symbol or label.	*/
/*----------------------------------------------------------------------*/

static void mark_others(asg_net *n)
{
    asg_net *nl;
    asg_part *ml;
    asg_pin *tl;
    asg_pin *t;
    asg_wires *w;
    asg_seg *s;
    int i, x, y, dx, dy, horz, vert;

    memcpy(grid, box, gw * gh);

    for (ml = asg_parts; ml != NULL; ml = ml->next)
	for (tl = ml->pins; tl != NULL; tl = tl->next) {
	    t = tl;
	    if (t->net == n) continue;
	    x = t->x + t->part->x;
	    y = t->y + t->part->y;
	    mark(grid, x, y, AT_BOX);
	    if ((t->net != NULL) && (t->net->wires != NULL)) continue;
	    dx = (t->side == SIDE_LEFT) ? 1 : (t->side == SIDE_RIGHT) ? -1 : 0;
	    dy = (dx != 0) ? 0 : (t->side == SIDE_UP) ? -1 : 1;
	    mark(grid, x + dx, y + dy, AT_BOX);
	    mark(grid, x - dx, y - dy, AT_BOX);
	}

    for (nl = asg_nets; nl != NULL; nl = nl->next) {
	w = nl->wires;
	if ((nl == n) || (w == NULL)) continue;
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

static int wire_cost(asg_net *n)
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

#define BEST(st)	((stamp[st] == searches) ? best[st] : COST_NONE)

/* Least possible cost from point p to any goal */

static int to_goal(int p)
{
    int x = p % gw, y = p / gw, d = 0;

    if (x < goalx1) d += goalx1 - x;
    else if (x > goalx2) d += x - goalx2;
    if (y < goaly1) d += goaly1 - y;
    else if (y > goaly2) d += y - goaly2;
    return d * COST_STEP;
}

static void set_state(int state, int cost, int prev)
{
    best[state] = cost;
    stamp[state] = searches;
    from[state] = prev;
    ring_add(cost + to_goal(state / 2), state);
}

static int search(void)
{
    int i, p, q, c, dir, vertical, now, cost, state, here, empty;

    searches++;
    for (i = 0; i < NBUCKETS; i++) ring[i].n = 0;
    now = COST_NONE;
    for (i = 0; i < ntree; i++) {
	p = tree[i];
	/* No junctions on top of the wire of another net */
	if (!(grid[p] & AT_WIRE)) now = MIN(now, to_goal(p));
    }
    if (now == COST_NONE) return -1;

    /* The tree is spread over a range of costs that may not fit in the	*/
    /* ring, so its points are added when the search gets that far.	*/
    /* "waiting" is the lowest of those which have not been added.	*/

    empty = 0;
    {
	int waiting = now, next;

	while (TRUE) {
	    if (now >= waiting) {
		next = COST_NONE;
		for (i = 0; i < ntree; i++) {
		    p = tree[i];
		    if (grid[p] & AT_WIRE) continue;
		    c = to_goal(p);
		    if (c < waiting) continue;
		    if (c < now + NBUCKETS / 2) {
			set_state(2 * p, 0, -1);
			set_state(2 * p + 1, 0, -1);
		    }
		    else next = MIN(next, c);
		}
		waiting = next;
		empty = 0;
	    }
	    if (ring[now % NBUCKETS].n == 0) {
		now++;
		if (++empty < NBUCKETS) continue;
		if (waiting == COST_NONE) return -1;
		now = waiting;
		continue;
	    }
	    empty = 0;
	    here = ring[now % NBUCKETS].state[--ring[now % NBUCKETS].n];
	    p = here / 2;
	    if (now > best[here] + to_goal(p)) continue;
	    work += 1.0;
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
		cost = best[here] + c;
		if (vertical != dir / 2) cost += COST_BEND;
		state = 2 * q + dir / 2;
		if (cost < BEST(state)) set_state(state, cost, here);
	    }
	}
    }
}

static void add_tree(int p)
{
    if (ntree == maxtree) {
	maxtree += 1024;
	tree = (int *)((tree == NULL) ? malloc(maxtree * sizeof(int)) :
		realloc(tree, maxtree * sizeof(int)));
    }
    tree[ntree++] = p;
    grid[p] |= AT_TREE;
}

/*----------------------------------------------------------------------*/
/* Route net "n", which has no wires.  Returns FALSE if not possible.	*/
/*----------------------------------------------------------------------*/

static int route_net(asg_net *n)
{
    asg_pin *tl;
    int state, p, x, y, px, py, goals = 0;

    ntree = 0;

    for (tl = n->pins; tl != NULL; tl = tl->netnext) {
	x = tl->x + tl->part->x;
	y = tl->y + tl->part->y;
	if (!INSIDE(x, y)) return FALSE;
	p = POINT(x, y);
	if (grid[p] & (AT_BOX | AT_WIRE)) return FALSE;
	if (grid[p] & (AT_TREE | AT_GOAL)) continue;
	if (tl == n->pins) add_tree(p);
	else {
	    grid[p] |= AT_GOAL;
	    goals++;
	}
    }

    while (goals > 0) {
	/* Find the box around the terminals which are left */
	goalx1 = goaly1 = 1000000;
	goalx2 = goaly2 = -1;
	for (tl = n->pins; tl != NULL; tl = tl->netnext) {
	    x = tl->x + tl->part->x;
	    y = tl->y + tl->part->y;
	    if (!(grid[POINT(x, y)] & AT_GOAL)) continue;
	    goalx1 = MIN(goalx1, x - gx);
	    goalx2 = MAX(goalx2, x - gx);
	    goaly1 = MIN(goaly1, y - gy);
	    goaly2 = MAX(goaly2, y - gy);
	}
	state = search();
	if (state < 0) return FALSE;

	/* Add the path to the tree, and each straight run to the wires */
	p = state / 2;
	px = p % gw + gx;
	py = p / gw + gy;
	for (; state >= 0; state = from[state]) {
	    p = state / 2;
	    if (grid[p] & AT_GOAL) goals--;
	    grid[p] &= ~AT_GOAL;
	    if (!(grid[p] & AT_TREE)) add_tree(p);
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

static int new_wires(asg_net *n)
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

static int push_aside(asg_net *n)
{
    asg_net *nl, *nl2;
    asg_net *a, *b;
    asg_wires *olda, *oldb;

    for (nl = asg_nets; nl != NULL; nl = nl->next) {
	a = nl;
	if ((a == n) || (a->wires == NULL)) continue;
	if (work > MAX_WORK) return FALSE;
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

    if (nnets > MAX_PAIRS) return FALSE;
    for (nl = asg_nets; nl != NULL; nl = nl->next) {
	a = nl;
	if ((a == n) || (a->wires == NULL)) continue;
	olda = a->wires;
	for (nl2 = nl->next; nl2 != NULL; nl2 = nl2->next) {
	    b = nl2;
	    if ((b == n) || (b->wires == NULL)) continue;
	    if (work > MAX_WORK) return FALSE;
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

/* Half the perimeter of the box around the pins of a net */

static int net_size(asg_net *n)
{
    asg_pin *tl;
    int x, y, x1 = 1000000, x2 = -1000000, y1 = 1000000, y2 = -1000000;

    for (tl = n->pins; tl != NULL; tl = tl->netnext) {
	x = tl->x + tl->part->x;
	y = tl->y + tl->part->y;
	x1 = MIN(x1, x);
	x2 = MAX(x2, x);
	y1 = MIN(y1, y);
	y2 = MAX(y2, y);
    }
    return (n->pins == NULL) ? 0 : x2 - x1 + y2 - y1;
}

static int by_size(const void *a, const void *b)
{
    return net_size(*(asg_net **)a) - net_size(*(asg_net **)b);
}

/* Route all nets.  Nets which already have wires keep them unless there	*/
/* is something better.  If "rearrange" is TRUE then move others out of	*/
/* the way of nets that cannot be routed, which can take a long time.	*/

void asg_route(int rearrange)
{
    asg_net **order;
    asg_net *nl;
    asg_part *ml;
    asg_part *m;
    asg_net *n;
    asg_wires *old;
    int x1, y1, x2, y2, i, pass, cost, changed;

    if (asg_parts == NULL) return;
    x1 = y1 = 1000000;
    x2 = y2 = -1000000;
    for (ml = asg_parts; ml != NULL; ml = ml->next) {
	m = ml;
	x1 = MIN(x1, m->x);
	y1 = MIN(y1, m->y);
	x2 = MAX(x2, m->x + m->w);
	y2 = MAX(y2, m->y + m->h);
    }
    gx = x1 - MAZE_MARGIN;
    gy = y1 - MAZE_MARGIN;
    gw = x2 + MAZE_MARGIN + 1 - gx;
    gh = y2 + MAZE_MARGIN + 1 - gy;

    box = (unsigned char *)calloc(gw * gh, 1);
    grid = (unsigned char *)malloc(gw * gh);
    best = (int *)malloc(2 * gw * gh * sizeof(int));
    from = (int *)malloc(2 * gw * gh * sizeof(int));
    stamp = (int *)calloc(2 * gw * gh, sizeof(int));
    searches = 0;
    work = 0.0;
    tree = NULL;
    maxtree = 0;
    memset(ring, 0, sizeof(ring));
    mark_modules();

    /* Short nets go first, as they have the fewest ways around others */

    for (nnets = 0, nl = asg_nets; nl != NULL; nl = nl->next) nnets++;
    order = (asg_net **)malloc((nnets + 1) * sizeof(asg_net *));
    for (i = 0, nl = asg_nets; nl != NULL; nl = nl->next) order[i++] = nl;
    qsort(order, nnets, sizeof(asg_net *), by_size);

    /* The first pass is only for nets without wires, so that they	*/
    /* have their turn before the space is used by something else.	*/

    for (pass = 0; pass < MAZE_PASSES; pass++) {
	changed = FALSE;
	for (i = 0; i < nnets; i++) {
	    n = order[i];
	    if (asg_net_size(n) < 2) continue;
	    if ((pass == 0) && (n->wires != NULL)) continue;

	    mark_others(n);
	    cost = wire_cost(n);
	    old = n->wires;
	    if (!new_wires(n) && (old == NULL) && (pass > 0) && rearrange)
		push_aside(n);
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

    free(order);
    free(box);
    free(grid);
    free(best);
    free(from);
    free(stamp);
    if (tree != NULL) free(tree);
    for (i = 0; i < NBUCKETS; i++)
	if (ring[i].state != NULL) free(ring[i].state);
}

#endif /* ASG */
