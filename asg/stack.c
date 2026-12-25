/*----------------------------------------------------------------------*/
/* stack.c --- Placement of devices					*/
/*									*/
/* Transistor circuits are usually drawn by current flow:  devices are	*/
/* upright and stacked in columns from the positive supply down to	*/
/* ground.								*/
/*									*/
/* 1. Each device has a net above it and a net below it.  The longest	*/
/*    path through these gives each device a row.			*/
/* 2. Devices connected end to end form a column.			*/
/* 3. The columns are ordered to reduce the horizontal wire length.	*/
/* 4. Matched pairs (differential pairs, current mirrors, cascodes, and	*/
/*    cross-coupled devices) are kept in the same row, with the halves	*/
/*    of the circuit arranged as mirror images.				*/
/* 5. Parts between two signal nets (such as a compensation capacitor)	*/
/*    lie on their sides between the columns.  So do the transistors of	*/
/*    transmission gates, and those which set the hysteresis of a	*/
/*    Schmitt trigger, as their wires are then straight.		*/
/*									*/
/* SPDX-License-Identifier: Apache-2.0					*/
/*----------------------------------------------------------------------*/

#ifdef ASG

#include "asg.h"

#define ROW_PITCH 16		/* Vertical distance between rows */
#define ROW_Y(d) (ROW_PITCH * (d)->row + ((d)->half ? ROW_PITCH / 2 : 0))
#define COL_GAP 5		/* Horizontal space between parts */
#define ROW_GAP 4		/* Closer than this is in the same row, as	*/
				/* facing pins would leave no room for wires	*/
#define MAX_PASSES 8		/* Limit on column ordering */
#define MAX_BRIDGES 4		/* Limit on rows added for parts across a pair */
#define NAMED_GATES 5		/* Nets with more gates than this are not wired */
#define NAMED_PINS 10		/* The same, for pins of boxes and logic gates */

/* Approximate sizes of text and supply symbols, in grid units */

#define PARAM_WIDTH(n) (1 + (19 * (n) + 15) / 16)
#define LABEL_WIDTH(n) (1 + (14 * (n) + 15) / 16)
#define SUPPLY_HEIGHT 5
#define GROUND_HEIGHT 4

#define KIND_N 0		/* Transistor with current into the top */
#define KIND_P 1		/* Transistor with its source at the top */
#define KIND_TWO 2		/* Two-terminal device */
#define KIND_OTHER 3		/* Anything else */

#define PAIR_CROSS 1		/* Each gate connects to the other's drain */
#define PAIR_DIFF 2		/* Shared source, separate gates */
#define PAIR_CASCODE 3		/* Shared gate, in series with another pair */
#define PAIR_MIRROR 4		/* Shared gate and source, one gate to drain */

#define SYMMETRIC(d) (((d)->pair != NULL) && ((d)->pair_type != PAIR_MIRROR))

typedef struct dev_struct {
    asg_part *m;
    int kind;
    asg_pin *top, *bot;		/* Terminals above and below */
    asg_pin *gate;		/* Gate or base of a transistor */
    int vertical;		/* Part of a current path */
    int sideways;		/* Transistor which lies on its side */
    int gate_up;		/* Direction of the gate, if so */
    struct dev_struct *beside;	/* Upright device at its source */
    int row;
    int half;			/* Lies between "row" and the one above */
    int below, above;		/* Longest path in each direction */
    int visit;
    int group;			/* Connected sideways devices */
    struct dev_struct *pair;	/* Matching device */
    int pair_type;
    struct dev_struct *bridge;	/* Lies between this device and its pair */
    struct dev_struct *up, *down;	/* Neighbors in the same column */
    int col;
} dev;

typedef struct {
    dev *top;			/* Uppermost device */
    int x, width;
} column;

/* Parts placed by signal flow are at the end of the list, and not	*/
/* counted in "ndevs".							*/

static dev *devs;
static int ndevs, nall;

/*----------------------------------------------------------------------*/

static asg_pin *find_pin(asg_part *m, char *pin)
{
    asg_pin *tl;

    for (tl = m->pins; tl != NULL; tl = tl->next)
	if ((tl->pin != NULL) && !strcmp(tl->pin, pin)) return tl;
    return NULL;
}

/* Fill in the kind of device, and which terminals go up and down.  This	*/
/* is found from the names and positions of the pins of the symbol.	*/

static void classify(dev *d)
{
    asg_pin *t, *high = NULL, *low = NULL;
    int npins = 0;

    d->kind = KIND_OTHER;
    for (t = d->m->pins; t != NULL; t = t->next) npins++;
    if ((npins > 4) || !strncmp(d->m->type, "::", 2)) return;	/* Box */

    if ((d->gate = find_pin(d->m, "G")) != NULL) {
	high = find_pin(d->m, "D");
	low = find_pin(d->m, "S");
    }
    else if ((d->gate = find_pin(d->m, "B")) != NULL) {
	high = find_pin(d->m, "C");
	low = find_pin(d->m, "E");
    }
    if ((high != NULL) && (low != NULL)) {
	d->kind = (high->pin_y > low->pin_y) ? KIND_N : KIND_P;
	d->top = (d->kind == KIND_N) ? high : low;
	d->bot = (d->kind == KIND_N) ? low : high;
	return;
    }
    d->gate = NULL;

    /* A two-terminal device has pins directly above and below the	*/
    /* origin, and may have others to the side.				*/
    high = low = NULL;
    for (t = d->m->pins; t != NULL; t = t->next) {
	if (t->pin_x != 0) continue;
	if (t->pin_y > 0) high = t;
	else if (t->pin_y < 0) low = t;
    }
    if ((high == NULL) || (low == NULL)) return;
    d->kind = KIND_TWO;
    d->top = high;
    d->bot = low;
}

/* True if no DC current goes through the device */

static int is_capacitor(dev *d)
{
    char *p;

    for (p = d->m->type; *p != 0; p++)
	if (!strncasecmp(p, "cap", 3)) return TRUE;
    return FALSE;
}

#define IS_TRANSISTOR(d) (((d)->kind == KIND_N) || ((d)->kind == KIND_P))
#define SUPPLY(t) (((t)->net == NULL) && ((t)->supply == SUPPLY_HIGH))
#define GROUND(t) (((t)->net == NULL) && ((t)->supply == SUPPLY_LOW))

/* True if t is the gate or base of a transistor */

static int is_gate(asg_pin *t)
{
    dev *d = devs + t->part->index;

    return (IS_TRANSISTOR(d) && (t == d->gate)) ? TRUE : FALSE;
}

/*----------------------------------------------------------------------*/
/* Module changes that keep the terminals consistent			*/
/*----------------------------------------------------------------------*/

/* Enlarge a part, to keep wires away from the text around it */

static void grow(asg_part *m, int left, int right, int down, int up)
{
    asg_pin *tl;
    asg_pin *t;

    m->org_x += left;
    m->org_y += down;
    m->left = left;
    m->right = right;
    m->down = down;
    m->up = up;
    m->w += left + right;
    m->h += down + up;
    for (tl = m->pins; tl != NULL; tl = tl->next) {
	t = tl;
	if (t->side == SIDE_RIGHT) t->x = m->w + 1;
	else if (t->side != SIDE_LEFT) t->x += left;
	if (t->side == SIDE_UP) t->y = m->h + 1;
	else if (t->side != SIDE_DOWN) t->y += down;
    }
}

static void mirror(asg_part *m)
{
    asg_pin *tl;

    m->mirror = !m->mirror;
    m->org_x = m->w - m->org_x;
    for (tl = m->pins; tl != NULL; tl = tl->next) {
	tl->x = m->w - tl->x;
	if (tl->side == SIDE_LEFT) tl->side = SIDE_RIGHT;
	else if (tl->side == SIDE_RIGHT) tl->side = SIDE_LEFT;
    }
}

/* Leave space for parameter text, net names, and supply symbols */

static void add_margins(dev *d)
{
    asg_part *m = d->m;
    asg_pin *tl;
    asg_pin *t;
    int left = 0, right = 0, up = 0, down = 0, len;
    int i, wires[4];

    if (asg_text_box(m, &left, &right, &down, &up));
    else if (d->kind != KIND_OTHER) {
	len = PARAM_WIDTH(asg_param_length(m));
	if ((m->rot == ROT_90) || (m->rot == ROT_270)) {
	    /* Text is on the side away from the gate */
	    i = (d->kind == KIND_TWO) ? 3 : 5;
	    if ((m->rot == ROT_90) != m->mirror) down = i;
	    else up = i;
	    if (len > m->w) left = right = (len - m->w + 1) / 2;
	}
	else {
	    if (d->kind == KIND_TWO) len += 2;	/* Text is farther out */
	    if (m->rot == ROT_180) left = MAX(0, len - m->org_x);
	    else right = MAX(0, m->org_x + len - m->w);
	}
    }
    wires[0] = wires[1] = wires[2] = wires[3] = 0;
    for (tl = m->pins; tl != NULL; tl = tl->next) {
	t = tl;
	if ((t->net != NULL) && (asg_net_size(t->net) > 1)) {
	    wires[t->side]++;
	    continue;
	}
	/* Includes the circle between the pin and the label */
	len = 1 + LABEL_WIDTH(strlen((t->net != NULL) ? t->net->name : t->netname));
	if (t->side == SIDE_LEFT) left = MAX(left, len);
	else if (t->side == SIDE_RIGHT) right = MAX(right, len);
	else if (t->side == SIDE_UP) up = MAX(up, SUPPLY_HEIGHT);
	else down = MAX(down, GROUND_HEIGHT);
    }

    /* Each wire from a symbol with many pins needs its own track */
    if (d->kind == KIND_OTHER) {
	if (wires[SIDE_LEFT] > 1) left = MAX(left, wires[SIDE_LEFT]);
	if (wires[SIDE_RIGHT] > 1) right = MAX(right, wires[SIDE_RIGHT]);
    }
    grow(m, left, right, down, up);
}

/*----------------------------------------------------------------------*/
/* Matched pairs							*/
/*----------------------------------------------------------------------*/

static asg_pin *gate_of(dev *d)
{
    asg_pin *tl;

    for (tl = d->m->pins; tl != NULL; tl = tl->next)
	if (is_gate(tl)) return tl;
    return NULL;
}

#define SOURCE(d) (((d)->kind == KIND_N) ? (d)->bot : (d)->top)
#define DRAIN(d) (((d)->kind == KIND_N) ? (d)->top : (d)->bot)

/* True if two terminals are on the same net or the same supply */

static int same_net(asg_pin *a, asg_pin *b)
{
    if (a->net != b->net) return FALSE;
    if (a->net != NULL) return TRUE;
    return !strcmp(a->netname, b->netname) ? TRUE : FALSE;
}

/* True if both devices are the same type and size */

static int same_size(dev *a, dev *b)
{
    int i;

    if (strcmp(a->m->type, b->m->type)) return FALSE;
    if (a->m->nparams != b->m->nparams) return FALSE;
    for (i = 0; i < a->m->nparams; i++)
	if (!strcmp(a->m->pkey[i], "index")) continue;	/* Device number */
	else if (strcmp(a->m->pkey[i], b->m->pkey[i]) ||
			strcmp(a->m->pval[i], b->m->pval[i])) return FALSE;
    return TRUE;
}

/* Decide if a and b make a pair of the given type */

static int is_pair(dev *a, dev *b, int type)
{
    asg_pin *ga = gate_of(a), *gb = gate_of(b);
    dev *c;
    asg_pin *tl;
    int i;

    if ((ga == NULL) || (gb == NULL)) return FALSE;

    /* An input that goes to only one gate has a name but no net */
    if (((ga->net == NULL) || (gb->net == NULL)) && (type != PAIR_DIFF))
	if ((type != PAIR_CASCODE) || !same_net(ga, gb)) return FALSE;

    switch (type) {
	case PAIR_CROSS:
	    return ((ga->net != gb->net) && (ga->net == DRAIN(b)->net) &&
			(gb->net == DRAIN(a)->net)) ? TRUE : FALSE;

	case PAIR_DIFF:
	    if ((SOURCE(a)->net == NULL) || (SOURCE(a)->net != SOURCE(b)->net))
		return FALSE;
	    if (same_net(ga, gb) || same_net(DRAIN(a), DRAIN(b))) return FALSE;
	    if (!same_size(a, b)) return FALSE;
	    /* There should be no third one */
	    for (tl = SOURCE(a)->net->pins; tl != NULL; tl = tl->netnext) {
		c = devs + tl->part->index;
		if ((c != a) && (c != b) && (c->kind == a->kind) &&
			(tl == SOURCE(c))) return FALSE;
	    }
	    return TRUE;

	case PAIR_CASCODE:
	    /* Matching devices with either end connected to another pair */
	    if (!same_size(a, b) || same_net(DRAIN(a), DRAIN(b))) return FALSE;
	    if (!same_net(ga, gb) && ((ga->net != DRAIN(a)->net) ||
			(gb->net != DRAIN(b)->net))) return FALSE;
	    for (i = 0; i < 2; i++) {
		asg_pin *ta = (i == 0) ? SOURCE(a) : DRAIN(a);
		asg_pin *tb = (i == 0) ? SOURCE(b) : DRAIN(b);
		if ((ta->net == NULL) || (tb->net == NULL) || (ta->net == tb->net))
		    continue;
		for (tl = ta->net->pins; tl != NULL; tl = tl->netnext) {
		    c = devs + tl->part->index;
		    if ((c == a) || !SYMMETRIC(c) || (c->pair == b)) continue;
		    if ((tl == SOURCE(c)) && (SOURCE(c->pair)->net == tb->net))
			return TRUE;
		    if ((tl == DRAIN(c)) && (DRAIN(c->pair)->net == tb->net))
			return TRUE;
		}
	    }
	    return FALSE;

	case PAIR_MIRROR:
	    if ((ga->net != gb->net) || strcmp(a->m->type, b->m->type)) return FALSE;
	    if (!same_net(SOURCE(a), SOURCE(b)) && (SOURCE(a)->net == NULL) &&
			(SOURCE(b)->net == NULL)) return FALSE;
	    return ((ga->net == DRAIN(a)->net) != (gb->net == DRAIN(b)->net)) ?
			TRUE : FALSE;
    }
    return FALSE;
}

/* Find transistors that are better on their sides */

static void find_sideways(void)
{
    dev *d, *e, *f;
    asg_net *x;

    for (d = devs; d < devs + ndevs; d++) {
	if (!IS_TRANSISTOR(d) || d->sideways || (gate_of(d) == NULL)) continue;

	/* A transmission gate has one of each type between two nets */
	if ((d->kind == KIND_P) && (d->top->net != NULL) && (d->bot->net != NULL) &&
			(d->top->net != d->bot->net))
	    for (e = devs; e < devs + ndevs; e++) {
		if ((e->kind != KIND_N) || e->sideways || (gate_of(e) == NULL)) continue;
		if (same_net(gate_of(d), gate_of(e))) continue;
		if (((d->top->net != e->top->net) || (d->bot->net != e->bot->net)) &&
			((d->top->net != e->bot->net) || (d->bot->net != e->top->net)))
		    continue;
		d->sideways = e->sideways = d->gate_up = TRUE;
		d->down = e;
		e->up = d;
		break;
	    }

	/* Hysteresis:  the source is in the middle of two in series, the	*/
	/* gate is on the output, and the drain is on the opposite supply.	*/
	x = SOURCE(d)->net;
	if (d->sideways || (x == NULL) || (gate_of(d)->net == NULL)) continue;
	if (!((d->kind == KIND_N) ? SUPPLY(DRAIN(d)) : GROUND(DRAIN(d)))) continue;
	for (e = devs; e < devs + ndevs; e++) {
	    if ((e == d) || (e->kind != d->kind) || (gate_of(e) == NULL)) continue;
	    if ((SOURCE(e)->net != x) || (DRAIN(e)->net != gate_of(d)->net)) continue;
	    for (f = devs; f < devs + ndevs; f++)
		if ((f->kind == d->kind) && (f != d) && (DRAIN(f)->net == x)) break;
	    if (f == devs + ndevs) continue;
	    d->sideways = TRUE;
	    d->gate_up = (d->kind == KIND_N);
	    d->beside = e;
	    break;
	}
    }
}

static void find_pairs(void)
{
    static int types[] = {PAIR_CROSS, PAIR_DIFF, PAIR_CASCODE, PAIR_MIRROR};
    dev *a, *b;
    int i, changed;

    for (i = 0; i < 4; i++)
	do {
	    changed = FALSE;
	    for (a = devs; a < devs + ndevs; a++) {
		if (!IS_TRANSISTOR(a) || a->sideways || (a->pair != NULL)) continue;
		for (b = a + 1; b < devs + ndevs; b++) {
		    if ((b->kind != a->kind) || b->sideways || (b->pair != NULL)) continue;
		    if (!is_pair(a, b, types[i])) continue;
		    a->pair = b;
		    b->pair = a;
		    a->pair_type = b->pair_type = types[i];
		    changed = TRUE;
		    break;
		}
	    }
	/* Each pair found can lead to more cascodes and loads */
	} while (changed && (types[i] == PAIR_CASCODE));
}

/*----------------------------------------------------------------------*/
/* Rows									*/
/*----------------------------------------------------------------------*/

/* Longest path from d in one direction.  Loops are cut where found.	*/

static int path_length(dev *d, int downward)
{
    int *len = downward ? &d->below : &d->above;
    asg_pin *t = downward ? d->bot : d->top;
    asg_pin *tl;
    dev *e;
    int n;

    if (*len >= 0) return *len;
    if (d->visit) return -1;
    d->visit = TRUE;
    n = 0;
    if (t->net != NULL)
	for (tl = t->net->pins; tl != NULL; tl = tl->netnext) {
	    e = devs + tl->part->index;
	    if ((e == d) || !e->vertical) continue;
	    if (tl == (downward ? e->top : e->bot))
		n = MAX(n, 1 + path_length(e, downward));
	}
    d->visit = FALSE;
    *len = n;
    return n;
}

/* Count vertical devices which connect to net n from above and below */

static void count_paths(asg_net *n, int *from_above, int *from_below)
{
    asg_pin *tl;
    dev *e;

    *from_above = *from_below = 0;
    for (tl = n->pins; tl != NULL; tl = tl->netnext) {
	e = devs + tl->part->index;
	if (!e->vertical) continue;
	if (tl == e->bot) (*from_above)++;
	else if (tl == e->top) (*from_below)++;
    }
}

static void swap_ends(dev *d)
{
    asg_pin *t = d->top;

    d->top = d->bot;
    d->bot = t;
    asg_rotate(d->m, ROT_180);

    /* Flip rather than turn a library symbol, to keep its text on the	*/
    /* same side.							*/
    if (asg_is_library(d->m)) mirror(d->m);
}

/* Decide which devices are part of a current path.  Two-terminal	*/
/* devices are if they connect to a supply, or continue a path that	*/
/* would otherwise stop.						*/

static void find_vertical(void)
{
    dev *d;
    int changed, ta, tb, ba, bb;

    for (d = devs; d < devs + ndevs; d++) {
	if (IS_TRANSISTOR(d)) d->vertical = !d->sideways;
	else if (d->kind == KIND_TWO) {
	    if ((d->top->net == NULL) || (d->bot->net == NULL)) d->vertical = TRUE;
	    if ((SUPPLY(d->bot) && !SUPPLY(d->top)) ||
			(GROUND(d->top) && !GROUND(d->bot)))
		swap_ends(d);
	}
    }
    do {
	changed = FALSE;
	for (d = devs; d < devs + ndevs; d++) {
	    if ((d->kind != KIND_TWO) || d->vertical) continue;
	    if (is_capacitor(d) || (d->top->net == d->bot->net)) continue;
	    count_paths(d->top->net, &ta, &tb);
	    count_paths(d->bot->net, &ba, &bb);
	    if ((ta && !tb && !ba) || (bb && !ba && !tb)) d->vertical = TRUE;
	    else if ((ba && !bb && !ta) || (tb && !ta && !bb)) {
		swap_ends(d);
		d->vertical = TRUE;
	    }
	    if (d->vertical) changed = TRUE;
	}
    } while (changed);
}

/* True if d would still be between the devices above and below it */

static int row_fits(dev *d, int row)
{
    asg_pin *tl;
    dev *e;

    if (d->top->net != NULL)
	for (tl = d->top->net->pins; tl != NULL; tl = tl->netnext) {
	    e = devs + tl->part->index;
	    if ((e != d) && e->vertical && (tl == e->bot) && (e->row <= row))
		return FALSE;
	}
    if (d->bot->net != NULL)
	for (tl = d->bot->net->pins; tl != NULL; tl = tl->netnext) {
	    e = devs + tl->part->index;
	    if ((e != d) && e->vertical && (tl == e->top) && (e->row >= row))
		return FALSE;
	}
    return TRUE;
}

/* Put both halves of each pair in the same row, if there is room */

static void align_pairs(void)
{
    dev *d;
    int changed, pass;

    for (pass = 0, changed = TRUE; changed && (pass < MAX_PASSES); pass++) {
	changed = FALSE;
	for (d = devs; d < devs + ndevs; d++) {
	    if ((d->pair == NULL) || (d->row == d->pair->row)) continue;
	    if (row_fits(d, d->pair->row)) {
		d->row = d->pair->row;
		changed = TRUE;
	    }
	}
    }
}

/* A capacitor to a supply, or anything else in parallel with a current	*/
/* path, goes beside what it is parallel to, not down at the ground row.	*/

static void place_shunts(void)
{
    dev *d, *e;
    asg_pin *t;
    asg_pin *tl;
    int grounded, beside, next;

    for (d = devs; d < devs + ndevs; d++) {
	if ((d->kind != KIND_TWO) || !d->vertical) continue;
	if ((d->top->net == NULL) == (d->bot->net == NULL)) continue;
	grounded = (d->bot->net == NULL) ? TRUE : FALSE;
	t = grounded ? d->top : d->bot;

	beside = next = -1;
	for (tl = t->net->pins; tl != NULL; tl = tl->netnext) {
	    e = devs + tl->part->index;
	    if ((e == d) || !IS_TRANSISTOR(e)) continue;
	    if (tl == (grounded ? e->top : e->bot)) {
		if ((beside < 0) || (grounded == (e->row > beside)))
		    beside = e->row;
	    }
	    else if (tl == (grounded ? e->bot : e->top)) {
		if ((next < 0) || (grounded == (e->row < next)))
		    next = e->row;
	    }
	}
	if (beside >= 0)
	    d->row = beside;
	else if ((next >= 0) && is_capacitor(d))
	    d->row = MAX(0, grounded ? next - 1 : next + 1);
    }
}

/* Find parts connected across the two halves of a pair, such as the	*/
/* tank circuit of an oscillator.  Each gets a new row of its own, next	*/
/* to the pair, so that it fits between the two halves.			*/

static void place_bridges(void)
{
    dev *d, *e;
    int i, row, count = 0;

    for (d = devs; d < devs + ndevs; d++) {
	if ((d->kind != KIND_TWO) || d->vertical) continue;
	if (count == MAX_BRIDGES) break;
	for (e = devs; e < devs + ndevs; e++) {
	    if (!SYMMETRIC(e) || (e->row != e->pair->row)) continue;
	    for (i = 0; i < 2; i++)
		if ((d->top->net == ((i == 0) ? e->top : e->bot)->net) &&
			(d->bot->net == ((i == 0) ? e->pair->top : e->pair->bot)->net))
		    break;
	    if (i < 2) break;
	}
	if (e == devs + ndevs) continue;

	d->bridge = e;
	row = (i == 0) ? e->row + 1 : e->row;
	for (e = devs; e < devs + ndevs; e++)
	    if ((e != d) && (e->row >= row)) e->row++;
	d->row = row;
	count++;
    }
}

static void assign_rows(void)
{
    dev *d, *e;
    asg_pin *tl;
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
	    if (!d->vertical || (d->bot->net == NULL)) continue;
	    for (tl = d->bot->net->pins; tl != NULL; tl = tl->netnext) {
		e = devs + tl->part->index;
		if ((e == d) || !e->vertical || (tl != e->top)) continue;
		if ((d->row <= e->row) && (e->row + 1 < height)) {
		    d->row = e->row + 1;
		    changed = TRUE;
		}
	    }
	}
    }

    align_pairs();
    place_shunts();

    /* Everything else goes to the average row of what it connects to.	*/
    /* Parts in series are kept in the same row.			*/

    for (d = devs; d < devs + ndevs; d++) d->group = d - devs;
    do {
	changed = FALSE;
	for (d = devs; d < devs + ndevs; d++) {
	    if (d->vertical || (d->kind != KIND_TWO)) continue;
	    for (i = 0; i < 2; i++) {
		asg_net *n = (i == 0) ? d->top->net : d->bot->net;
		if ((n == NULL) || (asg_net_size(n) != 2)) continue;
		for (tl = n->pins; tl != NULL; tl = tl->netnext) {
		    e = devs + tl->part->index;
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
	    for (tl = d->m->pins; tl != NULL; tl = tl->next) {
		asg_pin *tl2;
		if (tl->net == NULL) continue;
		for (tl2 = tl->net->pins; tl2 != NULL; tl2 = tl2->netnext) {
		    e = devs + tl2->part->index;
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

    /* Transistors on their sides */
    for (d = devs; d < devs + ndevs; d++) {
	if (!d->sideways) continue;
	if (d->down != NULL) d->row = d->down->row + 1;
	else if (d->beside != NULL) {
	    d->row = d->beside->row - ((d->kind == KIND_N) ? 1 : 0);
	    d->half = TRUE;
	}
    }

    place_bridges();
}

/*----------------------------------------------------------------------*/
/* Columns								*/
/*----------------------------------------------------------------------*/

/* Two transistors on one side of net n, and a single one on the other	*/
/* (a differential pair and its tail, for example)			*/

static int is_fork(asg_net *n)
{
    asg_pin *tl;
    dev *d;
    int above[2], below[2], i;

    above[0] = above[1] = below[0] = below[1] = 0;
    for (tl = n->pins; tl != NULL; tl = tl->netnext) {
	d = devs + tl->part->index;
	if (!IS_TRANSISTOR(d) || d->sideways) continue;
	if (tl == d->bot) above[d->kind]++;
	else if (tl == d->top) below[d->kind]++;
    }
    for (i = 0; i < 2; i++) {
	if ((above[i] == 2) && (above[1 - i] == 0) && (below[0] + below[1] == 1))
	    return TRUE;
	if ((below[i] == 2) && (below[1 - i] == 0) && (above[0] + above[1] == 1))
	    return TRUE;
    }
    return FALSE;
}

/* How well does device e go directly below d? */

#define MAX_SCORE 7

static int stack_score(dev *d, dev *e)
{
    asg_pin *gd, *ge;
    int score = 0;

    if (!IS_TRANSISTOR(d) || !IS_TRANSISTOR(e)) return 0;
    gd = gate_of(d);
    ge = gate_of(e);

    /* An inverter, or half of one */
    if ((d->kind != e->kind) && (gd != NULL) && (ge != NULL) &&
		(gd->net != NULL) && (gd->net == ge->net)) score += 4;

    /* Matching stacks on both sides */
    if ((d->pair != NULL) && (e->pair != NULL) && (d->pair != e) &&
		(d->pair->bot->net != NULL) && (d->pair->bot->net == e->pair->top->net))
	score += 2;

    /* A path which starts at a supply */
    if ((d->top->net == NULL) || (d->up != NULL)) score++;
    return score;
}

static void join_columns(void)
{
    dev *d, *e, *best;
    asg_pin *tl;
    int pass, score, bestscore;

    /* The best matches have the first choice, then other transistors,	*/
    /* and then everything else.					*/
    for (pass = MAX_SCORE; pass >= -1; pass--)
	for (d = devs; d < devs + ndevs; d++) {
	    if (!d->vertical || (d->down != NULL) || (d->bot->net == NULL)) continue;
	    if ((pass >= 0) && !IS_TRANSISTOR(d)) continue;
	    if (is_fork(d->bot->net)) continue;
	    best = NULL;
	    bestscore = 0;
	    for (tl = d->bot->net->pins; tl != NULL; tl = tl->netnext) {
		e = devs + tl->part->index;
		if (!e->vertical || (tl != e->top) || (e->up != NULL)) continue;
		if ((e == d) || (e->row >= d->row)) continue;
		if ((pass >= 0) && !IS_TRANSISTOR(e)) continue;
		score = stack_score(d, e);
		if (score < pass) continue;
		/* Nets are listed last device first, so take the last one */
		if ((best == NULL) || (score > bestscore) ||
			((score == bestscore) && (e->row >= best->row))) {
		    best = e;
		    bestscore = score;
		}
	    }
	    if (best != NULL) {
		d->down = best;
		best->up = d;
	    }
	}
}

/* Find pairs which are connected to each other on both sides */

typedef struct {
    dev *a, *b;
} pairlink;

static pairlink *links;
static int nlinks;

static void link_pairs(void)
{
    dev *a, *b;
    int i;
    asg_pin *ta[2], *tb[2];

    links = NULL;
    nlinks = 0;
    for (a = devs; a < devs + ndevs; a++) {
	if (!SYMMETRIC(a) || (a->pair < a)) continue;
	for (b = devs; b < devs + ndevs; b++) {
	    /* Look at b and b->pair both, but each link only once */
	    if (!SYMMETRIC(b) || (b == a) || (b == a->pair)) continue;
	    if (MIN(b, b->pair) < a) continue;
	    ta[0] = a->top; ta[1] = a->bot;
	    tb[0] = b->top; tb[1] = b->bot;
	    for (i = 0; i < 4; i++) {
		asg_pin *t = ta[i / 2], *u = tb[i % 2];
		asg_pin *tp = (i / 2) ? a->pair->bot : a->pair->top;
		asg_pin *up = (i % 2) ? b->pair->bot : b->pair->top;
		if ((t->net != NULL) && (t->net == u->net) && (tp->net == up->net)) break;
	    }
	    if (i == 4) continue;
	    links = (pairlink *)((links == NULL) ? malloc(sizeof(pairlink)) :
			realloc(links, (nlinks + 1) * sizeof(pairlink)));
	    links[nlinks].a = a;
	    links[nlinks++].b = b;
	}
    }
}

/* Horizontal wire length and lack of symmetry, for columns in place */

static int place_cost(column *cols)
{
    asg_net *nl;
    asg_pin *tl;
    int i, lo, hi, cost = 0, off;

    for (nl = asg_nets; nl != NULL; nl = nl->next) {
	if (nl->pins == NULL) continue;
	lo = hi = cols[devs[nl->pins->part->index].col].x;
	for (tl = nl->pins; tl != NULL; tl = tl->netnext) {
	    i = cols[devs[tl->part->index].col].x;
	    lo = MIN(lo, i);
	    hi = MAX(hi, i);
	}
	cost += hi - lo;
    }

    /* Connected pairs should have the same center line.  "off" is twice	*/
    /* the distance between the center lines.				*/
    for (i = 0; i < nlinks; i++) {
	off = cols[links[i].a->col].x + cols[links[i].a->pair->col].x -
		cols[links[i].b->col].x - cols[links[i].b->pair->col].x;
	cost += 2 * abs(off);
    }
    return cost;
}

/* The same for a given order, with columns side by side */

static int order_cost(column *cols, int *order, int ncols)
{
    int i, x = 0;

    for (i = 0; i < ncols; i++) {
	cols[order[i]].x = x + cols[order[i]].width / 2;
	x += cols[order[i]].width;
    }
    return place_cost(cols);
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
    asg_net *nl;
    asg_pin *tl;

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
    for (nl = asg_nets; nl != NULL; nl = nl->next) {
	for (tl = nl->pins; tl != NULL; tl = tl->netnext)
	    if (!is_gate(tl)) break;
	if (tl != NULL) continue;
	for (tl = nl->pins; tl != NULL; tl = tl->netnext) {
	    sum += cols[devs[tl->part->index].col].x;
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

/* Put a transistor on its side, with its top end to the left or right */

static void lay_down(dev *d, int top_left)
{
    if (d->gate_up == top_left) mirror(d->m);
    asg_rotate(d->m, top_left ? ROT_270 : ROT_90);
}

/* Point the gate of each transistor toward what it connects to, and	*/
/* turn sideways parts to match their nets.				*/

static void face_devices(column *cols)
{
    dev *d;
    asg_pin *tl, *tl2;
    asg_pin *g;
    int x, side[2], i, sum, count;

    for (d = devs; d < devs + ndevs; d++) {
	x = cols[d->col].x;
	if (d->sideways) {
	    /* The top half of a transmission gate decides for both */
	    if (d->up != NULL) continue;
	    for (i = 0; i < 2; i++) {
		g = (i == 0) ? d->top : d->bot;
		sum = count = 0;
		if (g->net != NULL)
		    for (tl = g->net->pins; tl != NULL; tl = tl->netnext) {
			if (devs[tl->part->index].col == d->col) continue;
			sum += cols[devs[tl->part->index].col].x - x;
			count++;
		    }
		side[i] = (count > 0) ? sum / count : 0;
	    }
	    if ((d->top->net == NULL) || (d->bot->net == NULL)) {
		/* The supply is on the far side */
		i = (d->top->net == NULL) ? 0 : 1;
		side[i] = -side[1 - i];
	    }
	    i = (side[0] <= side[1]);
	    lay_down(d, i);
	    if (d->down != NULL)
		lay_down(d->down, (d->down->top->net == d->top->net) ? i : !i);
	}
	else if (d->bridge != NULL) {
	    /* Each end is on the same side as its half of the pair */
	    i = (d->top->net == d->bridge->top->net) || (d->top->net == d->bridge->bot->net);
	    side[0] = cols[(i ? d->bridge : d->bridge->pair)->col].x;
	    side[1] = cols[(i ? d->bridge->pair : d->bridge)->col].x;
	    asg_rotate(d->m, (side[0] <= side[1]) ? ROT_270 : ROT_90);
	}
	else if (IS_TRANSISTOR(d) && SYMMETRIC(d) && (d->pair->col != d->col)) {
	    /* Inputs of a differential pair are on the outside.  Gates	*/
	    /* that are connected face each other.			*/
	    sum = cols[d->pair->col].x - x;
	    if (d->pair_type == PAIR_DIFF) sum = -sum;
	    if (sum > 0) mirror(d->m);
	}
	else if (IS_TRANSISTOR(d)) {
	    sum = count = 0;
	    for (tl = d->m->pins; tl != NULL; tl = tl->next) {
		g = tl;
		if (!is_gate(g)) continue;
		if (g->net == NULL) continue;
		for (tl2 = g->net->pins; tl2 != NULL; tl2 = tl2->netnext)
		    if (tl2->part != d->m) {
			sum += cols[devs[tl2->part->index].col].x - x;
			count++;
		    }
	    }
	    if (count == 0) {
		/* Nothing on the gate:  face away from a paired device */
		g = (d->kind == KIND_N) ? d->bot : d->top;
		if ((g->net != NULL) && is_fork(g->net))
		    for (tl2 = g->net->pins; tl2 != NULL; tl2 = tl2->netnext) {
			dev *e = devs + tl2->part->index;
			if ((e != d) && (e->kind == d->kind) && (e->row == d->row))
			    sum -= cols[e->col].x - x;
		    }
	    }
	    if (sum > 0) mirror(d->m);
	}
	else if ((d->kind == KIND_TWO) && !d->vertical) {
	    for (i = 0; i < 2; i++) {
		sum = count = 0;
		for (tl = ((i == 0) ? d->top : d->bot)->net->pins; tl != NULL;
				tl = tl->netnext)
		    if (tl->part != d->m) {
			sum += cols[devs[tl->part->index].col].x - x;
			count++;
		    }
		side[i] = (count > 0) ? sum / count : 0;
	    }
	    asg_rotate(d->m, (side[0] <= side[1]) ? ROT_270 : ROT_90);
	}
    }
}

/*----------------------------------------------------------------------*/
/* Final positions							*/
/*----------------------------------------------------------------------*/

/* Space needed between the centers of two columns, with "a" on the	*/
/* left, or -1 if they can overlap.					*/

static int column_space(column *cols, column *a, column *b)
{
    dev *d, *e;
    int space = -1, dy, ey;

    for (d = a->top; d != NULL; d = d->down)
	for (e = b->top; e != NULL; e = e->down) {
	    dy = ROW_Y(d) - d->m->org_y;
	    ey = ROW_Y(e) - e->m->org_y;
	    if ((dy >= ey + e->m->h + ROW_GAP) ||
			(ey >= dy + d->m->h + ROW_GAP)) continue;
	    space = MAX(space, d->m->w - d->m->org_x + COL_GAP + e->m->org_x);
	}

    /* Leave room for a part that lies between two halves of a pair */
    for (d = devs; d < devs + ndevs; d++) {
	if ((e = d->bridge) == NULL) continue;
	if (((cols[e->col].top == a->top) && (cols[e->pair->col].top == b->top)) ||
		((cols[e->col].top == b->top) && (cols[e->pair->col].top == a->top)))
	    space = MAX(space, 2 * MAX(d->m->org_x, d->m->w - d->m->org_x) + 4);
    }
    return space;
}

static void pack_columns(column *cols, int *order, int ncols)
{
    int i, j, k, x, lo, hi, space, sum, count, pass, want, dist, best, cost;
    dev *d;
    asg_pin *tl;
    asg_pin *t;

    /* Columns can share the same space if they use different rows */
    for (i = 0; i < ncols; i++) {
	x = (i > 0) ? cols[order[i - 1]].x : 0;
	for (j = 0; j < i; j++) {
	    space = column_space(cols, cols + order[j], cols + order[i]);
	    if (space >= 0) x = MAX(x, cols[order[j]].x + space);
	}
	cols[order[i]].x = x;
    }

    /* Move columns to the middle of what connects above and below them,	*/
    /* or as near to that as there is room for.				*/

    for (pass = 0; pass < 4; pass++)
	for (i = 0; i < ncols; i++) {
	    column *c = cols + order[i];
	    if (!c->top->vertical && (c->top->bridge == NULL)) continue;
	    sum = count = 0;
	    if (c->top->bridge != NULL) {
		sum = cols[c->top->bridge->col].x + cols[c->top->bridge->pair->col].x;
		count = 2;
	    }
	    else for (d = c->top; d != NULL; d = d->down)
		for (j = 0; j < 2; j++) {
		    t = (j == 0) ? d->top : d->bot;
		    if (t->net == NULL) continue;
		    for (tl = t->net->pins; tl != NULL; tl = tl->netnext) {
			dev *e = devs + tl->part->index;
			if ((e->col == d->col) || !e->vertical) continue;
			if ((tl != e->top) && (tl != e->bot)) continue;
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
		    space = (j & 1) ? column_space(cols, o, c) : column_space(cols, c, o);
		    if (space < 0) continue;
		    x = (j & 1) ? o->x + space : o->x - space;
		}
		if (abs(want - x) >= dist) continue;
		for (k = 0; k < ncols; k++) {
		    column *o = cols + k;
		    if (o == c) continue;
		    lo = column_space(cols, o, c);
		    if (lo < 0) continue;
		    hi = column_space(cols, c, o);
		    if ((x < o->x + lo) && (x > o->x - hi)) break;
		}
		if (k == ncols) {
		    best = x;
		    dist = abs(want - x);
		}
	    }
	    if (best == c->x) continue;

	    /* Moving half of a pair can spoil the symmetry, so it must be */
	    /* worth it.						   */
	    for (d = c->top; d != NULL; d = d->down)
		if (SYMMETRIC(d) && (d->pair->col != d->col)) break;
	    x = c->x;
	    cost = (d != NULL) ? place_cost(cols) : 0;
	    c->x = best;
	    if ((d != NULL) && (place_cost(cols) >= cost)) c->x = x;
	}
}

#define ROUTE_MARGIN 24		/* Space for wires around the drawing */

/*----------------------------------------------------------------------*/
/* Break up a very wide placement into banks, one above the other.	*/
/* Besides being hard to read, a wide drawing can run past the limits	*/
/* of xcircuit's 16-bit coordinates.  Parts in the same column stay	*/
/* together.								*/
/*----------------------------------------------------------------------*/

#define FOLD_WIDTH 600		/* Leave anything narrower than this alone */
#define FOLD_ASPECT 3		/* Approximate width / height of the result */
#define FOLD_GAP 16		/* Space between banks */

static void fold_placement(void)
{
    asg_part *m;
    int x1 = 100000, x2 = -100000, y1 = 100000, y2 = -100000;
    int width, height, banks, bank;

    for (m = asg_parts; m != NULL; m = m->next) {
	if (m->flow) continue;
	x1 = MIN(x1, m->x + m->org_x);
	x2 = MAX(x2, m->x + m->org_x);
	y1 = MIN(y1, m->y);
	y2 = MAX(y2, m->y + m->h);
    }
    width = x2 - x1 + 1;
    height = y2 - y1 + FOLD_GAP;
    if (width <= FOLD_WIDTH) return;

    for (banks = 1; width > FOLD_ASPECT * height * banks * banks; banks++);
    width = (width + banks - 1) / banks;
    for (m = asg_parts; m != NULL; m = m->next) {
	if (m->flow) continue;
	bank = (m->x + m->org_x - x1) / width;
	m->x -= bank * width;
	m->y -= bank * height;
    }
}

/*----------------------------------------------------------------------*/
/* Keep the drawing within xcircuit's 16-bit coordinates.  A large one	*/
/* is centered on the origin to make use of the whole range.  Returns	*/
/* FALSE if it is still too large.					*/
/*----------------------------------------------------------------------*/

#define COORD_LIMIT (32000 / ASG_GRID - 2 * ROUTE_MARGIN)

static int fit_coordinates(void)
{
    asg_part *m;
    int x1 = 100000, x2 = -100000, y1 = 100000, y2 = -100000;

    for (m = asg_parts; m != NULL; m = m->next) {
	x1 = MIN(x1, m->x);
	x2 = MAX(x2, m->x + m->w);
	y1 = MIN(y1, m->y);
	y2 = MAX(y2, m->y + m->h);
    }
    if ((x1 > -COORD_LIMIT) && (x2 < COORD_LIMIT) &&
		(y1 > -COORD_LIMIT) && (y2 < COORD_LIMIT)) return TRUE;
    if ((x2 - x1 >= 2 * COORD_LIMIT) || (y2 - y1 >= 2 * COORD_LIMIT)) return FALSE;
    for (m = asg_parts; m != NULL; m = m->next) {
	m->x -= (x1 + x2) / 2;
	m->y -= (y1 + y2) / 2;
    }
    return TRUE;
}

/*----------------------------------------------------------------------*/
/* Placement is done in two steps.  asg_place() works out which column	*/
/* and row each part is in and which way it faces.  asg_space() then	*/
/* finds the positions, and may be called again after nets have been	*/
/* split up, which changes the space needed for labels.			*/
/*----------------------------------------------------------------------*/

/*----------------------------------------------------------------------*/
/* Take the pins of parts which are placed by signal flow off of all	*/
/* nets, so that the rest can be placed as if those did not exist, and	*/
/* put them back afterward.						*/
/*----------------------------------------------------------------------*/

static asg_pin **hidden_pins = NULL;

static void hide_flow_pins(void)
{
    asg_net *n;
    asg_pin *t, *next, **keep, **hide;
    int i = 0;

    if (ndevs == nall) return;
    for (n = asg_nets; n != NULL; n = n->next) i++;
    hidden_pins = (asg_pin **)calloc(i + 1, sizeof(asg_pin *));
    for (i = 0, n = asg_nets; n != NULL; n = n->next, i++) {
	t = n->pins;
	keep = &n->pins;
	hide = &hidden_pins[i];
	for (; t != NULL; t = next) {
	    next = t->netnext;
	    if (t->part->flow) {
		*hide = t;
		hide = &t->netnext;
	    }
	    else {
		*keep = t;
		keep = &t->netnext;
	    }
	}
	*keep = *hide = NULL;
    }
}

static void restore_flow_pins(void)
{
    asg_net *n;
    asg_pin **last;
    int i;

    if (hidden_pins == NULL) return;
    for (i = 0, n = asg_nets; n != NULL; n = n->next, i++) {
	for (last = &n->pins; *last != NULL; last = &(*last)->netnext);
	*last = hidden_pins[i];
    }
    free(hidden_pins);
    hidden_pins = NULL;
}

static column *columns = NULL;
static int *column_order = NULL;
static int ncolumns;

void asg_place(void)
{
    asg_part *m;
    asg_net *n;
    asg_pin *t;
    dev *d, *e;
    dev tmp;
    int gates, others, boxed, width, i;

    nall = 0;
    for (m = asg_parts; m != NULL; m = m->next) nall++;
    devs = (dev *)calloc(nall, sizeof(dev));
    others = 0;
    for (d = devs, m = asg_parts; m != NULL; m = m->next, d++) {
	d->m = m;
	classify(d);
	m->flow = (d->kind == KIND_OTHER) ? TRUE : FALSE;
	if (!m->flow) others++;
    }

    /* If this is a logic circuit, then only the transistors and	*/
    /* two-terminal devices are placed here.				*/

    ndevs = nall;
    if (asg_flow_page(others)) {
	for (ndevs = 0, i = 0; i < nall; i++) {
	    if (devs[i].m->flow) continue;
	    tmp = devs[i];
	    devs[i] = devs[ndevs];
	    devs[ndevs++] = tmp;
	}
    }
    for (d = devs; d < devs + nall; d++) d->m->index = d - devs;

    /* Nets that go to many gates are clearer by name than as wires */
    for (n = asg_nets; n != NULL; n = n->next) {
	gates = others = boxed = 0;
	for (t = n->pins; t != NULL; t = t->netnext) {
	    if (is_gate(t) || (t->part->flow && (t->side != SIDE_RIGHT))) gates++;
	    else others++;
	    if (devs[t->part->index].kind == KIND_OTHER) boxed++;
	}
	if (((gates > NAMED_GATES) && (others < gates)) || (boxed > NAMED_PINS))
	    n->pins = NULL;
    }

    asg_flow_place();
    if (ndevs == 0) return;
    hide_flow_pins();

    find_sideways();
    find_vertical();
    find_pairs();
    assign_rows();
    join_columns();
    link_pairs();

    columns = (column *)calloc(ndevs, sizeof(column));
    column_order = (int *)malloc(ndevs * sizeof(int));
    ncolumns = 0;
    for (d = devs + ndevs - 1; d >= devs; d--) {	/* Original order */
	if (d->up != NULL) continue;
	width = 0;
	columns[ncolumns].top = d;
	for (e = d; e != NULL; e = e->down) {
	    e->col = ncolumns;
	    width = MAX(width, e->m->w + COL_GAP + PARAM_WIDTH(
			(e->kind == KIND_OTHER) ? 0 : asg_param_length(e->m)));
	}
	/* A part between two halves of a pair has a row to itself */
	if (d->bridge != NULL) width = 0;
	columns[ncolumns++].width = width;
    }

    order_columns(columns, column_order, ncolumns);
    face_devices(columns);
    restore_flow_pins();
}

/* Returns FALSE if the parts do not fit on a page */

int asg_space(void)
{
    dev *d;
    asg_part *m;
    asg_pin *t;
    int flip, right, up, top;

    for (d = devs; d < devs + nall; d++) {
	m = d->m;
	/* Margins are worked out for the direction before mirroring */
	flip = (m->rot == ROT_0) ? m->mirror : FALSE;
	if (flip) mirror(m);

	/* Remove any margins from the last time */
	if (m->left || m->right || m->down || m->up) {
	    right = m->w - m->right;
	    up = m->h - m->up;
	    for (t = m->pins; t != NULL; t = t->next) {
		if (t->side == SIDE_RIGHT) t->x = right - m->left + 1;
		else if (t->side != SIDE_LEFT) t->x -= m->left;
		if (t->side == SIDE_UP) t->y = up - m->down + 1;
		else if (t->side != SIDE_DOWN) t->y -= m->down;
	    }
	    m->org_x -= m->left;
	    m->org_y -= m->down;
	    m->w = right - m->left;
	    m->h = up - m->down;
	}
	add_margins(d);
	if (flip) mirror(m);
    }
    top = 0;
    if (ndevs > 0) {
	hide_flow_pins();
	pack_columns(columns, column_order, ncolumns);
	restore_flow_pins();

	for (d = devs; d < devs + ndevs; d++) {
	    d->m->x = columns[d->col].x - d->m->org_x;
	    d->m->y = ROW_Y(d) - d->m->org_y;
	}
	fold_placement();
	top = -100000;
	for (d = devs; d < devs + ndevs; d++)
	    top = MAX(top, d->m->y + d->m->h + FOLD_GAP);
    }
    asg_flow_space(top);
    return fit_coordinates();
}

void asg_place_done(void)
{
    if (links != NULL) free(links);
    links = NULL;
    if (column_order != NULL) free(column_order);
    if (columns != NULL) free(columns);
    column_order = NULL;
    columns = NULL;
    free(devs);
    asg_flow_done();
}

#endif /* ASG */
