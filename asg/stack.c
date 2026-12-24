/*----------------------------------------------------------------------*/
/* stack.c --- Placement for transistor circuits			*/
/*									*/
/* SPAR's own placer (place.c) arranges modules by signal flow, left to	*/
/* right, which suits logic diagrams.  Transistor circuits are usually	*/
/* drawn by current flow:  devices are upright and stacked in columns	*/
/* from the positive supply down to ground.  This is an alternative to	*/
/* place.c which works that way;  SPAR does the wiring afterward.	*/
/*									*/
/* 1. Each device has a net above it and a net below it.  The longest	*/
/*    path through these gives each device a row.			*/
/* 2. Devices connected end to end form a column.			*/
/* 3. The columns are ordered to reduce the horizontal wire length.	*/
/* 4. Parts between two signal nets (such as a compensation capacitor)	*/
/*    lie on their sides between the columns.				*/
/*----------------------------------------------------------------------*/

#ifdef ASG

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "externs.h"

#define ROW_PITCH 16		/* Vertical distance between rows */
#define COL_GAP 5		/* Horizontal space between modules */
#define ROW_GAP 4		/* Closer than this is in the same row, as	*/
				/* facing pins would leave no room for wires	*/
#define MAX_PASSES 8		/* Limit on column ordering */
#define NAMED_GATES 5		/* Nets with more gates than this are not wired */

/* Approximate sizes of text and supply symbols, in SPAR units */

#define PARAM_WIDTH(n) (1 + (19 * (n) + 15) / 16)
#define LABEL_WIDTH(n) (1 + (14 * (n) + 15) / 16)
#define SUPPLY_HEIGHT 5
#define GROUND_HEIGHT 4

#define KIND_N 0		/* Transistor with current into the top */
#define KIND_P 1		/* Transistor with its source at the top */
#define KIND_TWO 2		/* Two-terminal device */
#define KIND_OTHER 3		/* Anything else */

typedef struct dev_struct {
    module *m;
    int kind;
    term *top, *bot;		/* Terminals above and below */
    int vertical;		/* Part of a current path */
    int row;
    int below, above;		/* Longest path in each direction */
    int visit;
    int group;			/* Connected sideways devices */
    struct dev_struct *up, *down;	/* Neighbors in the same column */
    int col;
} dev;

typedef struct {
    dev *top;			/* Uppermost device */
    int x, width;
} column;

static dev *devs;
static int ndevs;

extern mlist **partitions;
extern int partition_count;
extern int allocate_globals();
extern int asg_param_length(module *);
extern rotate_module();

/*----------------------------------------------------------------------*/

static term *find_pin(module *m, char *pin)
{
    tlist *tl;

    for (tl = m->terms; tl != NULL; tl = tl->next)
	if ((tl->this->pin != NULL) && !strcmp(tl->this->pin, pin)) return tl->this;
    return NULL;
}

/* Fill in the kind of device, and which terminals go up and down */

static void classify(dev *d)
{
    static struct { char *type; int kind; char *top, *bot; } types[] = {
	{"MSFET", KIND_N, "D", "S"}, {"NMOS3", KIND_N, "D", "S"},
	{"PMOS", KIND_P, "S", "D"}, {"PMOS3", KIND_P, "S", "D"},
	{"NPN", KIND_N, "C", "E"}, {"PNP", KIND_P, "E", "C"},
	{"RESTR", KIND_TWO, "1", "2"}, {"CAPC", KIND_TWO, "1", "2"},
	{"INDR", KIND_TWO, "1", "2"}, {"DIODE", KIND_TWO, "P", "M"},
	{"VAMP", KIND_TWO, "P", "M"}, {"IAMP", KIND_TWO, "P", "M"},
	{NULL}
    };
    int i;

    d->kind = KIND_OTHER;
    for (i = 0; types[i].type != NULL; i++)
	if (!strcmp(types[i].type, d->m->type)) {
	    d->top = find_pin(d->m, types[i].top);
	    d->bot = find_pin(d->m, types[i].bot);
	    if ((d->top != NULL) && (d->bot != NULL)) d->kind = types[i].kind;
	    return;
	}
}

#define IS_TRANSISTOR(d) (((d)->kind == KIND_N) || ((d)->kind == KIND_P))
#define SUPPLY(t) (((t)->nt == NULL) && ((t)->type == VDD))
#define GROUND(t) (((t)->nt == NULL) && ((t)->type == GND))

/* True if t is the gate or base of a transistor */

static int is_gate(term *t)
{
    dev *d = devs + t->mod->flag;

    if (!IS_TRANSISTOR(d) || (t->pin == NULL)) return FALSE;
    return (!strcmp(d->m->type, "NPN") || !strcmp(d->m->type, "PNP")) ?
		!strcmp(t->pin, "B") : !strcmp(t->pin, "G");
}

/*----------------------------------------------------------------------*/
/* Module changes that keep the terminals consistent			*/
/*----------------------------------------------------------------------*/

/* Enlarge a module, to keep wires away from the text around it */

static void grow(module *m, int left, int right, int down, int up)
{
    tlist *tl;
    term *t;

    m->org_x += left;
    m->org_y += down;
    m->x_size += left + right;
    m->y_size += down + up;
    for (tl = m->terms; tl != NULL; tl = tl->next) {
	t = tl->this;
	if (t->side == RIGHT) t->x_pos = m->x_size + 1;
	else if (t->side != LEFT) t->x_pos += left;
	if (t->side == UP) t->y_pos = m->y_size + 1;
	else if (t->side != DOWN) t->y_pos += down;
    }
}

static void mirror(module *m)
{
    tlist *tl;

    m->mirror = !m->mirror;
    m->org_x = m->x_size - m->org_x;
    for (tl = m->terms; tl != NULL; tl = tl->next) {
	tl->this->x_pos = m->x_size - tl->this->x_pos;
	if (tl->this->side == LEFT) tl->this->side = RIGHT;
	else if (tl->this->side == RIGHT) tl->this->side = LEFT;
    }
}

/* Leave space for parameter text, net names, and supply symbols */

static void add_margins(dev *d)
{
    module *m = d->m;
    tlist *tl;
    term *t;
    int left = 0, right = 0, up = 0, down = 0, len;

    if (d->kind != KIND_OTHER) {
	len = PARAM_WIDTH(asg_param_length(m));
	if ((m->rot == NINETY) || (m->rot == TWO_SEVENTY)) {
	    if (m->rot == NINETY) down = 3;
	    else up = 3;
	    if (len > m->x_size) left = right = (len - m->x_size + 1) / 2;
	}
	else {
	    if (d->kind == KIND_TWO) len += 2;	/* Text is farther out */
	    if (m->rot == ONE_EIGHTY) left = MAX(0, len - m->org_x);
	    else right = MAX(0, m->org_x + len - m->x_size);
	}
    }
    for (tl = m->terms; tl != NULL; tl = tl->next) {
	t = tl->this;
	if ((t->nt != NULL) && (list_length(t->nt->terms) > 1)) continue;
	len = LABEL_WIDTH(strlen((t->nt != NULL) ? t->nt->name : t->name));
	if (t->side == LEFT) left = MAX(left, len);
	else if (t->side == RIGHT) right = MAX(right, len);
	else if (t->side == UP) up = MAX(up, SUPPLY_HEIGHT);
	else down = MAX(down, GROUND_HEIGHT);
    }
    grow(m, left, right, down, up);
}

/*----------------------------------------------------------------------*/
/* Rows									*/
/*----------------------------------------------------------------------*/

/* Longest path from d in one direction.  Loops are cut where found.	*/

static int path_length(dev *d, int downward)
{
    int *len = downward ? &d->below : &d->above;
    term *t = downward ? d->bot : d->top;
    tlist *tl;
    dev *e;
    int n;

    if (*len >= 0) return *len;
    if (d->visit) return -1;
    d->visit = TRUE;
    n = 0;
    if (t->nt != NULL)
	for (tl = t->nt->terms; tl != NULL; tl = tl->next) {
	    e = devs + tl->this->mod->flag;
	    if ((e == d) || !e->vertical) continue;
	    if (tl->this == (downward ? e->top : e->bot))
		n = MAX(n, 1 + path_length(e, downward));
	}
    d->visit = FALSE;
    *len = n;
    return n;
}

/* Count vertical devices which connect to net n from above and below */

static void count_paths(net *n, int *from_above, int *from_below)
{
    tlist *tl;
    dev *e;

    *from_above = *from_below = 0;
    for (tl = n->terms; tl != NULL; tl = tl->next) {
	e = devs + tl->this->mod->flag;
	if (!e->vertical) continue;
	if (tl->this == e->bot) (*from_above)++;
	else if (tl->this == e->top) (*from_below)++;
    }
}

static void swap_ends(dev *d)
{
    term *t = d->top;

    d->top = d->bot;
    d->bot = t;
    rotate_module(d->m, ONE_EIGHTY);
}

/* Decide which devices are part of a current path.  Two-terminal	*/
/* devices are if they connect to a supply, or continue a path that	*/
/* would otherwise stop.						*/

static void find_vertical(void)
{
    dev *d;
    int changed, ta, tb, ba, bb;

    for (d = devs; d < devs + ndevs; d++) {
	if (IS_TRANSISTOR(d)) d->vertical = TRUE;
	else if (d->kind == KIND_TWO) {
	    if ((d->top->nt == NULL) || (d->bot->nt == NULL)) d->vertical = TRUE;
	    if ((SUPPLY(d->bot) && !SUPPLY(d->top)) ||
			(GROUND(d->top) && !GROUND(d->bot)))
		swap_ends(d);
	}
    }
    do {
	changed = FALSE;
	for (d = devs; d < devs + ndevs; d++) {
	    if ((d->kind != KIND_TWO) || d->vertical) continue;
	    if (!strcmp(d->m->type, "CAPC") || (d->top->nt == d->bot->nt)) continue;
	    count_paths(d->top->nt, &ta, &tb);
	    count_paths(d->bot->nt, &ba, &bb);
	    if ((ta && !tb && !ba) || (bb && !ba && !tb)) d->vertical = TRUE;
	    else if ((ba && !bb && !ta) || (tb && !ta && !bb)) {
		swap_ends(d);
		d->vertical = TRUE;
	    }
	    if (d->vertical) changed = TRUE;
	}
    } while (changed);
}

static void assign_rows(void)
{
    dev *d, *e;
    tlist *tl;
    int i, height = 1, changed, sum, count, g;

    for (d = devs; d < devs + ndevs; d++) d->above = d->below = -1;
    for (d = devs; d < devs + ndevs; d++)
	if (d->vertical)
	    height = MAX(height, path_length(d, TRUE) + path_length(d, FALSE) + 1);

    /* Hang P type devices from the top, and stand N type on the bottom */
    for (d = devs; d < devs + ndevs; d++) {
	if (!d->vertical) continue;
	if ((d->kind == KIND_P) || ((d->kind == KIND_TWO) && SUPPLY(d->top)))
	    d->row = height - 1 - d->above;
	else
	    d->row = d->below;
    }

    /* Correct any that are still out of order */
    for (i = 0, changed = TRUE; changed && (i < height); i++) {
	changed = FALSE;
	for (d = devs; d < devs + ndevs; d++) {
	    if (!d->vertical || (d->bot->nt == NULL)) continue;
	    for (tl = d->bot->nt->terms; tl != NULL; tl = tl->next) {
		e = devs + tl->this->mod->flag;
		if ((e == d) || !e->vertical || (tl->this != e->top)) continue;
		if ((d->row <= e->row) && (e->row + 1 < height)) {
		    d->row = e->row + 1;
		    changed = TRUE;
		}
	    }
	}
    }

    /* Everything else goes to the average row of what it connects to.	*/
    /* Parts in series are kept in the same row.			*/

    for (d = devs; d < devs + ndevs; d++) d->group = d - devs;
    do {
	changed = FALSE;
	for (d = devs; d < devs + ndevs; d++) {
	    if (d->vertical || (d->kind != KIND_TWO)) continue;
	    for (i = 0; i < 2; i++) {
		net *n = (i == 0) ? d->top->nt : d->bot->nt;
		if ((n == NULL) || (list_length(n->terms) != 2)) continue;
		for (tl = n->terms; tl != NULL; tl = tl->next) {
		    e = devs + tl->this->mod->flag;
		    if (e->vertical || (e->kind != KIND_TWO)) continue;
		    if (e->group < d->group) {
			d->group = e->group;
			changed = TRUE;
		    }
		}
	    }
	}
    } while (changed);

    for (g = 0; g < ndevs; g++) {
	sum = count = 0;
	for (d = devs; d < devs + ndevs; d++) {
	    if (d->vertical || (d->group != g)) continue;
	    for (tl = d->m->terms; tl != NULL; tl = tl->next) {
		tlist *tl2;
		if (tl->this->nt == NULL) continue;
		for (tl2 = tl->this->nt->terms; tl2 != NULL; tl2 = tl2->next) {
		    e = devs + tl2->this->mod->flag;
		    if (!e->vertical) continue;
		    sum += 2 * e->row;
		    count++;
		}
	    }
	}
	if (count > 0)
	    for (d = devs; d < devs + ndevs; d++)
		if (!d->vertical && (d->group == g))
		    d->row = (sum + count) / (2 * count);
    }
}

/*----------------------------------------------------------------------*/
/* Columns								*/
/*----------------------------------------------------------------------*/

/* Two transistors on one side of net n, and a single one on the other	*/
/* (a differential pair and its tail, for example)			*/

static int is_fork(net *n)
{
    tlist *tl;
    dev *d;
    int above[2], below[2], i;

    above[0] = above[1] = below[0] = below[1] = 0;
    for (tl = n->terms; tl != NULL; tl = tl->next) {
	d = devs + tl->this->mod->flag;
	if (!IS_TRANSISTOR(d)) continue;
	if (tl->this == d->bot) above[d->kind]++;
	else if (tl->this == d->top) below[d->kind]++;
    }
    for (i = 0; i < 2; i++) {
	if ((above[i] == 2) && (above[1 - i] == 0) && (below[0] + below[1] == 1))
	    return TRUE;
	if ((below[i] == 2) && (below[1 - i] == 0) && (above[0] + above[1] == 1))
	    return TRUE;
    }
    return FALSE;
}

static void join_columns(void)
{
    dev *d, *e, *best;
    tlist *tl;
    int pass;

    /* Transistors have the first choice */
    for (pass = 0; pass < 2; pass++)
	for (d = devs; d < devs + ndevs; d++) {
	    if (!d->vertical || (d->down != NULL) || (d->bot->nt == NULL)) continue;
	    if ((pass == 0) && !IS_TRANSISTOR(d)) continue;
	    if (is_fork(d->bot->nt)) continue;
	    best = NULL;
	    for (tl = d->bot->nt->terms; tl != NULL; tl = tl->next) {
		e = devs + tl->this->mod->flag;
		if (!e->vertical || (tl->this != e->top) || (e->up != NULL)) continue;
		if ((e == d) || (e->row >= d->row)) continue;
		if ((pass == 0) && !IS_TRANSISTOR(e)) continue;
		/* Nets are listed last device first, so take the last one */
		if ((best == NULL) || (e->row >= best->row)) best = e;
	    }
	    if (best != NULL) {
		d->down = best;
		best->up = d;
	    }
	}
}

/* Wire length for a given order, with columns side by side */

static int order_cost(column *cols, int *order, int ncols)
{
    nlist *nl;
    tlist *tl;
    int i, x = 0, lo, hi, cost = 0;

    for (i = 0; i < ncols; i++) {
	cols[order[i]].x = x + cols[order[i]].width / 2;
	x += cols[order[i]].width;
    }
    for (nl = nets; nl != NULL; nl = nl->next) {
	if (nl->this->terms == NULL) continue;
	lo = x;
	hi = 0;
	for (tl = nl->this->terms; tl != NULL; tl = tl->next) {
	    i = cols[devs[tl->this->mod->flag].col].x;
	    lo = MIN(lo, i);
	    hi = MAX(hi, i);
	}
	cost += hi - lo;
    }
    return cost;
}

static void move_item(int *order, int from, int to)
{
    int item = order[from];

    for (; from < to; from++) order[from] = order[from + 1];
    for (; from > to; from--) order[from] = order[from - 1];
    order[to] = item;
}

static void order_columns(column *cols, int *order, int ncols)
{
    int i, j, pass, cost, best, bestj, sum, count, changed = TRUE;
    nlist *nl;
    tlist *tl;

    for (i = 0; i < ncols; i++) order[i] = i;
    best = order_cost(cols, order, ncols);
    for (pass = 0; changed && (pass < MAX_PASSES); pass++) {
	changed = FALSE;
	for (i = 0; i < ncols; i++) {
	    bestj = i;
	    for (j = 0; j < ncols; j++) {
		if (j == i) continue;
		move_item(order, i, j);
		cost = order_cost(cols, order, ncols);
		move_item(order, j, i);
		if (cost < best) {
		    best = cost;
		    bestj = j;
		}
	    }
	    if (bestj != i) {
		move_item(order, i, bestj);
		changed = TRUE;
	    }
	}
    }

    /* Inputs (nets with nothing but gates) should be on the left */
    order_cost(cols, order, ncols);
    sum = count = 0;
    for (nl = nets; nl != NULL; nl = nl->next) {
	for (tl = nl->this->terms; tl != NULL; tl = tl->next)
	    if (!is_gate(tl->this)) break;
	if (tl != NULL) continue;
	for (tl = nl->this->terms; tl != NULL; tl = tl->next) {
	    sum += cols[devs[tl->this->mod->flag].col].x;
	    count++;
	}
    }
    i = order[ncols - 1];
    if ((count > 0) && (2 * sum > count * (cols[i].x + cols[i].width / 2)))
	for (i = 0; i < ncols / 2; i++) {
	    j = order[i];
	    order[i] = order[ncols - 1 - i];
	    order[ncols - 1 - i] = j;
	}
    order_cost(cols, order, ncols);
}

/* Point the gate of each transistor toward what it connects to, and	*/
/* turn sideways parts to match their nets.				*/

static void face_devices(column *cols)
{
    dev *d;
    tlist *tl, *tl2;
    term *g;
    int x, side[2], i, sum, count;

    for (d = devs; d < devs + ndevs; d++) {
	x = cols[d->col].x;
	if (IS_TRANSISTOR(d)) {
	    sum = count = 0;
	    for (tl = d->m->terms; tl != NULL; tl = tl->next) {
		g = tl->this;
		if (!is_gate(g)) continue;
		if (g->nt == NULL) continue;
		for (tl2 = g->nt->terms; tl2 != NULL; tl2 = tl2->next)
		    if (tl2->this->mod != d->m) {
			sum += cols[devs[tl2->this->mod->flag].col].x - x;
			count++;
		    }
	    }
	    if (count == 0) {
		/* Nothing on the gate:  face away from a paired device */
		g = (d->kind == KIND_N) ? d->bot : d->top;
		if ((g->nt != NULL) && is_fork(g->nt))
		    for (tl2 = g->nt->terms; tl2 != NULL; tl2 = tl2->next) {
			dev *e = devs + tl2->this->mod->flag;
			if ((e != d) && (e->kind == d->kind) && (e->row == d->row))
			    sum -= cols[e->col].x - x;
		    }
	    }
	    if (sum > 0) mirror(d->m);
	}
	else if ((d->kind == KIND_TWO) && !d->vertical) {
	    for (i = 0; i < 2; i++) {
		sum = count = 0;
		for (tl = ((i == 0) ? d->top : d->bot)->nt->terms; tl != NULL;
				tl = tl->next)
		    if (tl->this->mod != d->m) {
			sum += cols[devs[tl->this->mod->flag].col].x - x;
			count++;
		    }
		side[i] = (count > 0) ? sum / count : 0;
	    }
	    rotate_module(d->m, (side[0] <= side[1]) ? TWO_SEVENTY : NINETY);
	}
    }
}

/*----------------------------------------------------------------------*/
/* Final positions							*/
/*----------------------------------------------------------------------*/

/* Space needed between the centers of two columns, with "a" on the	*/
/* left, or -1 if they can overlap.					*/

static int column_space(column *a, column *b)
{
    dev *d, *e;
    int space = -1, dy, ey;

    for (d = a->top; d != NULL; d = d->down)
	for (e = b->top; e != NULL; e = e->down) {
	    dy = ROW_PITCH * d->row - d->m->org_y;
	    ey = ROW_PITCH * e->row - e->m->org_y;
	    if ((dy >= ey + e->m->y_size + ROW_GAP) ||
			(ey >= dy + d->m->y_size + ROW_GAP)) continue;
	    space = MAX(space, d->m->x_size - d->m->org_x + COL_GAP + e->m->org_x);
	}
    return space;
}

static void pack_columns(column *cols, int *order, int ncols)
{
    int i, j, k, x, lo, hi, space, sum, count, pass, want, dist, best;
    dev *d;
    tlist *tl;
    term *t;

    /* Columns can share the same space if they use different rows */
    for (i = 0; i < ncols; i++) {
	x = (i > 0) ? cols[order[i - 1]].x : 0;
	for (j = 0; j < i; j++) {
	    space = column_space(cols + order[j], cols + order[i]);
	    if (space >= 0) x = MAX(x, cols[order[j]].x + space);
	}
	cols[order[i]].x = x;
    }

    /* Move columns to the middle of what connects above and below them,	*/
    /* or as near to that as there is room for.				*/

    for (pass = 0; pass < 4; pass++)
	for (i = 0; i < ncols; i++) {
	    column *c = cols + order[i];
	    if (!c->top->vertical) continue;
	    sum = count = 0;
	    for (d = c->top; d != NULL; d = d->down)
		for (j = 0; j < 2; j++) {
		    t = (j == 0) ? d->top : d->bot;
		    if (t->nt == NULL) continue;
		    for (tl = t->nt->terms; tl != NULL; tl = tl->next) {
			dev *e = devs + tl->this->mod->flag;
			if ((e->col == d->col) || !e->vertical) continue;
			if ((tl->this != e->top) && (tl->this != e->bot)) continue;
			if (e->row == d->row) continue;
			sum += cols[e->col].x;
			count++;
		    }
		}
	    if (count == 0) continue;
	    want = (int)floor((double)sum / count + 0.5);
	    best = c->x;
	    dist = abs(want - best);

	    /* Candidates are the wanted position and the edges of others */
	    for (j = -1; j < 2 * ncols; j++) {
		if (j < 0) x = want;
		else {
		    column *o = cols + order[j / 2];
		    if (o == c) continue;
		    space = (j & 1) ? column_space(o, c) : column_space(c, o);
		    if (space < 0) continue;
		    x = (j & 1) ? o->x + space : o->x - space;
		}
		if (abs(want - x) >= dist) continue;
		for (k = 0; k < ncols; k++) {
		    column *o = cols + k;
		    if (o == c) continue;
		    lo = column_space(o, c);
		    if (lo < 0) continue;
		    hi = column_space(c, o);
		    if ((x < o->x + lo) && (x > o->x - hi)) break;
		}
		if (k == ncols) {
		    best = x;
		    dist = abs(want - x);
		}
	    }
	    c->x = best;
	}
}

/*----------------------------------------------------------------------*/
/* Place all modules.  Returns FALSE, having changed nothing, if the	*/
/* circuit is not mainly made of transistors.				*/
/*----------------------------------------------------------------------*/

int stack_placement(void)
{
    mlist *ml;
    nlist *nl;
    tlist *tl;
    dev *d, *e;
    column *cols;
    int *order;
    int i, ncols, transistors = 0, gates, others, width;

    ndevs = list_length(modules);
    devs = (dev *)calloc(ndevs, sizeof(dev));
    for (d = devs, ml = modules; ml != NULL; ml = ml->next, d++) {
	d->m = ml->this;
	classify(d);
	if (IS_TRANSISTOR(d)) transistors++;
    }
    if (3 * transistors < ndevs) {
	free(devs);
	return FALSE;
    }
    for (d = devs; d < devs + ndevs; d++) d->m->flag = d - devs;

    /* Nets that go to many gates are clearer by name than as wires */
    for (nl = nets; nl != NULL; nl = nl->next) {
	gates = others = 0;
	for (tl = nl->this->terms; tl != NULL; tl = tl->next)
	    if (is_gate(tl->this)) gates++;
	    else others++;
	if ((gates > NAMED_GATES) && (others < gates)) nl->this->terms = NULL;
    }

    find_vertical();
    assign_rows();
    join_columns();

    cols = (column *)calloc(ndevs, sizeof(column));
    order = (int *)malloc(ndevs * sizeof(int));
    ncols = 0;
    for (d = devs + ndevs - 1; d >= devs; d--) {	/* Original order */
	if (d->up != NULL) continue;
	width = 0;
	cols[ncols].top = d;
	for (e = d; e != NULL; e = e->down) {
	    e->col = ncols;
	    width = MAX(width, e->m->x_size + COL_GAP + PARAM_WIDTH(
			(e->kind == KIND_OTHER) ? 0 : asg_param_length(e->m)));
	}
	cols[ncols++].width = width;
    }

    order_columns(cols, order, ncols);
    face_devices(cols);
    for (d = devs; d < devs + ndevs; d++) {
	/* Margins are worked out for the direction before mirroring */
	int flip = d->m->mirror;
	if (flip) mirror(d->m);
	add_margins(d);
	if (flip) mirror(d->m);
    }
    pack_columns(cols, order, ncols);

    for (d = devs; d < devs + ndevs; d++) {
	d->m->x_pos = cols[d->col].x - d->m->org_x;
	d->m->y_pos = ROW_PITCH * d->row - d->m->org_y;
	d->m->flag = 0;
	d->m->placed = PLACED;
    }

    /* The router takes everything to be in one partition */
    partition_count = 1;
    allocate_globals(partition_count);
    partitions[0] = modules;

    free(order);
    free(cols);
    free(devs);
    return TRUE;
}

#endif /* ASG */
