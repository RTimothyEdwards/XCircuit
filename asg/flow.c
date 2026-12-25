/*----------------------------------------------------------------------*/
/* flow.c --- Placement of parts by signal flow				*/
/*									*/
/* Logic circuits are usually drawn with signals going from left to	*/
/* right.  Nothing in a library says that a symbol is a logic gate, so	*/
/* that is found from the way it is drawn:  Outputs are on the right,	*/
/* and all other signal pins are inputs.				*/
/*									*/
/* 1. Each part gets a layer, which is after those that drive it.	*/
/*    Feedback is ignored.						*/
/* 2. A wire which passes by a layer has a place reserved there.	*/
/* 3. The order in each layer is chosen to reduce crossings.		*/
/* 4. Parts move up or down to make the wires straight.			*/
/* 5. Groups of parts with no wires between them are placed side by	*/
/*    side.								*/
/*									*/
/* SPDX-License-Identifier: Apache-2.0					*/
/*----------------------------------------------------------------------*/

#ifdef ASG

#include "asg.h"

#define PART_GAP 3		/* Vertical space between parts */
#define WIRE_GAP 1		/* Vertical space next to a wire */
#define LAYER_GAP 3		/* Horizontal space, not including wires */
#define MAX_TRACKS 20		/* Limit on space for wires */
#define GROUP_GAP 6		/* Space between groups */
#define ORDER_PASSES 16
#define ALIGN_PASSES 6
#define WRAP_WIDTH 400		/* Leave anything narrower than this alone */
#define ASPECT 2		/* Approximate width / height of the result */

typedef struct {
    asg_part *m;		/* NULL for a wire passing by */
    asg_pin *src;		/* What drives the wire, if so */
    int group;
    int layer;
    int pos;			/* Order in the layer, from the top */
    double key;
    int w, h;
    int y;			/* Lower edge */
    int want;
    int visit;
} node;

typedef struct {		/* A connection between adjacent layers */
    int a, b;			/* Nodes */
    asg_pin *src, *dst;		/* "dst" is NULL if "b" is a wire */
} flink;

static node *nodes = NULL;
static flink *flinks = NULL;
static int nnodes, nparts, maxnodes, nflinks, maxflinks, ngroups;

static int *topo, ntopo;	/* Parts, with drivers after what they drive */

/* The nodes of the group being worked on, by layer and position */

static int **layers, *layer_size, nlayers;

/*----------------------------------------------------------------------*/

#define IS_OUTPUT(t) ((t)->side == SIDE_RIGHT)

/* Wires are not drawn to nets without a pin list */

#define WIRED(t) (((t)->net != NULL) && ((t)->net->pins != NULL))

/*----------------------------------------------------------------------*/
/* Decide if the page is one to be placed by signal flow.  The parts to	*/
/* be considered are those with the "flow" flag set.  "others" is the	*/
/* number of other parts.  Clears the flags if the answer is no.	*/
/*----------------------------------------------------------------------*/

int asg_flow_page(int others)
{
    asg_part *m;
    asg_net *n;
    asg_pin *t;
    int in, out, directed = 0, good = 0, bad = 0;

    for (m = asg_parts; m != NULL; m = m->next) {
	if (!m->flow) continue;
	in = out = 0;
	for (t = m->pins; t != NULL; t = t->next) {
	    if (t->net == NULL) continue;
	    if (IS_OUTPUT(t)) out++;
	    else in++;
	}
	/* Boxes made for subcircuits may not have known directions */
	if (!asg_is_directed(m)) others++;
	else if ((in > 0) && (out > 0)) directed++;

	/* Anything else has no direction, such as a tap or antenna cell */
    }

    /* Nets should have one output each.  If not, then the sides of the	*/
    /* symbols do not have the expected meaning.			*/

    for (n = asg_nets; n != NULL; n = n->next) {
	in = out = 0;
	for (t = n->pins; t != NULL; t = t->netnext) {
	    if (!t->part->flow || !asg_is_directed(t->part)) break;
	    if (IS_OUTPUT(t)) out++;
	    else in++;
	}
	if ((t != NULL) || (in + out < 2)) continue;
	if (out == 1) good++;
	else if (out > 1) bad++;
    }
    if ((directed > others) && ((bad == 0) || (good > 2 * bad))) return TRUE;

    for (m = asg_parts; m != NULL; m = m->next) m->flow = FALSE;
    return FALSE;
}

/*----------------------------------------------------------------------*/

static int new_node(asg_part *m, asg_pin *src, int group, int layer)
{
    node *p;

    if (nnodes == maxnodes) {
	maxnodes = 2 * maxnodes + 64;
	nodes = (node *)realloc(nodes, maxnodes * sizeof(node));
    }
    p = nodes + nnodes;
    memset(p, 0, sizeof(node));
    p->m = m;
    p->src = src;
    p->group = group;
    p->layer = layer;
    return nnodes++;
}

static void new_link(int a, int b, asg_pin *src, asg_pin *dst)
{
    if (nflinks == maxflinks) {
	maxflinks = 2 * maxflinks + 64;
	flinks = (flink *)realloc(flinks, maxflinks * sizeof(flink));
    }
    flinks[nflinks].a = a;
    flinks[nflinks].b = b;
    flinks[nflinks].src = src;
    flinks[nflinks++].dst = dst;
}

/* Parts are in the order of the list, so "flow_index" is the node */

#define NODE(t) ((t)->part->flow_index)

/* Visit everything driven by a part.  Wires that lead back to a part	*/
/* which is still being visited are feedback, and marked by having their */
/* driver later in the list.						*/

static void visit_part(int i)
{
    asg_pin *t, *u;

    nodes[i].visit = 1;
    for (t = nodes[i].m->pins; t != NULL; t = t->next) {
	if (!IS_OUTPUT(t) || !WIRED(t)) continue;
	for (u = t->net->pins; u != NULL; u = u->netnext)
	    if (u->part->flow && !IS_OUTPUT(u) && (nodes[NODE(u)].visit == 0))
		visit_part(NODE(u));
    }
    nodes[i].key = ntopo;	/* Position in the list */
    topo[ntopo++] = i;
}

/* Give each part a layer */

static void find_layers(void)
{
    asg_pin *t, *u;
    int i, j, k, pass, low, in, out;

    /* Start from the parts that nothing else on the page drives */

    topo = (int *)malloc((nparts + 1) * sizeof(int));
    ntopo = 0;
    for (pass = 0; pass < 2; pass++)
	for (i = 0; i < nparts; i++) {
	    if (nodes[i].visit) continue;
	    in = 0;
	    for (t = nodes[i].m->pins; (pass == 0) && (t != NULL); t = t->next) {
		if (IS_OUTPUT(t) || !WIRED(t)) continue;
		for (u = t->net->pins; u != NULL; u = u->netnext)
		    if (u->part->flow && IS_OUTPUT(u)) in++;
	    }
	    if (in == 0) visit_part(i);
	}

    for (k = ntopo - 1; k >= 0; k--) {
	i = topo[k];
	for (t = nodes[i].m->pins; t != NULL; t = t->next) {
	    if (!IS_OUTPUT(t) || !WIRED(t)) continue;
	    for (u = t->net->pins; u != NULL; u = u->netnext) {
		j = NODE(u);
		if (!u->part->flow || IS_OUTPUT(u)) continue;
		if (nodes[j].key < nodes[i].key)
		    nodes[j].layer = MAX(nodes[j].layer, nodes[i].layer + 1);
	    }
	}
    }

    /* Move parts nearer to what they drive if that makes less wire */

    for (k = 0; k < ntopo; k++) {
	i = topo[k];
	low = -1;
	in = out = 0;
	for (t = nodes[i].m->pins; t != NULL; t = t->next) {
	    if (!WIRED(t)) continue;
	    for (u = t->net->pins; u != NULL; u = u->netnext) {
		if (!u->part->flow || (IS_OUTPUT(u) == IS_OUTPUT(t))) continue;
		j = NODE(u);
		if (IS_OUTPUT(t) && (nodes[j].key < nodes[i].key)) {
		    if ((low < 0) || (nodes[j].layer < low)) low = nodes[j].layer;
		    out = 1;
		}
		else if (!IS_OUTPUT(t) && (nodes[j].key > nodes[i].key)) in++;
	    }
	}
	if ((out > in) && (low > 0)) nodes[i].layer = low - 1;
    }
    free(topo);
}

/* Number the groups of connected parts */

static void find_groups(void)
{
    asg_net *n;
    asg_pin *t;
    int i, a, b, *map;

    for (i = 0; i < nparts; i++) nodes[i].group = i;
    for (n = asg_nets; n != NULL; n = n->next) {
	a = -1;
	for (t = n->pins; t != NULL; t = t->netnext) {
	    if (!t->part->flow) continue;
	    b = nodes[NODE(t)].group;
	    if (a < 0) a = b;
	    if (a == b) continue;
	    for (i = 0; i < nparts; i++)
		if (nodes[i].group == b) nodes[i].group = a;
	}
    }
    map = (int *)malloc((nparts + 1) * sizeof(int));
    for (i = 0; i < nparts; i++) map[i] = -1;
    ngroups = 0;
    for (i = 0; i < nparts; i++) {
	a = nodes[i].group;
	if (map[a] < 0) map[a] = ngroups++;
	nodes[i].group = map[a];
    }
    free(map);

    /* The first layer of each group is 0 */
    for (a = 0; a < ngroups; a++) {
	b = nparts;
	for (i = 0; i < nparts; i++)
	    if (nodes[i].group == a) b = MIN(b, nodes[i].layer);
	for (i = 0; i < nparts; i++)
	    if (nodes[i].group == a) nodes[i].layer -= b;
    }
}

/* Make all connections, and reserve space for wires passing by a layer */

static void find_links(void)
{
    asg_pin *t, *u;
    int i, k, last, *chain;

    chain = (int *)malloc((nparts + 2) * sizeof(int));
    for (i = 0; i < nparts; i++)
	for (t = nodes[i].m->pins; t != NULL; t = t->next) {
	    if (!IS_OUTPUT(t) || !WIRED(t)) continue;
	    last = nodes[i].layer;
	    for (u = t->net->pins; u != NULL; u = u->netnext)
		if (u->part->flow && !IS_OUTPUT(u))
		    last = MAX(last, nodes[NODE(u)].layer);
	    chain[nodes[i].layer] = i;
	    for (k = nodes[i].layer + 1; k < last; k++) {
		chain[k] = new_node(NULL, t, nodes[i].group, k);
		new_link(chain[k - 1], chain[k], t, NULL);
	    }
	    for (u = t->net->pins; u != NULL; u = u->netnext) {
		if (!u->part->flow || IS_OUTPUT(u)) continue;
		k = nodes[NODE(u)].layer;
		if (k > nodes[i].layer) new_link(chain[k - 1], NODE(u), t, u);
	    }
	}
    free(chain);
}

/*----------------------------------------------------------------------*/
/* Layers of one group							*/
/*----------------------------------------------------------------------*/

static int by_key(const void *a, const void *b)
{
    node *p = nodes + *(int *)a, *q = nodes + *(int *)b;

    if (p->key != q->key) return (p->key < q->key) ? -1 : 1;
    if (p->pos != q->pos) return p->pos - q->pos;
    return *(int *)a - *(int *)b;
}

static void number_layer(int k)
{
    int i;

    for (i = 0; i < layer_size[k]; i++) nodes[layers[k][i]].pos = i;
}

static void open_group(int group)
{
    int i, k;

    nlayers = 0;
    for (i = 0; i < nnodes; i++)
	if (nodes[i].group == group) nlayers = MAX(nlayers, nodes[i].layer + 1);
    layers = (int **)calloc(nlayers, sizeof(int *));
    layer_size = (int *)calloc(nlayers, sizeof(int));
    for (i = 0; i < nnodes; i++)
	if (nodes[i].group == group) layer_size[nodes[i].layer]++;
    for (k = 0; k < nlayers; k++) {
	layers[k] = (int *)malloc((layer_size[k] + 1) * sizeof(int));
	layer_size[k] = 0;
    }
    for (i = 0; i < nnodes; i++)
	if (nodes[i].group == group) {
	    k = nodes[i].layer;
	    layers[k][layer_size[k]++] = i;
	}
}

static void close_group(void)
{
    int k;

    for (k = 0; k < nlayers; k++) free(layers[k]);
    free(layers);
    free(layer_size);
}

/* Where a connection meets a node, for comparing the order from the top */

static double link_place(int i, asg_pin *t)
{
    if ((nodes[i].m == NULL) || (t == NULL)) return nodes[i].pos + 0.5;
    return nodes[i].pos + 0.9 - 0.8 * t->y / MAX(1, nodes[i].m->h);
}

/* Number of crossings between connections in the current group */

static int count_crossings(int group)
{
    double *p, *q;
    int *k, i, j, n = 0, count = 0;

    p = (double *)malloc((nflinks + 1) * sizeof(double));
    q = (double *)malloc((nflinks + 1) * sizeof(double));
    k = (int *)malloc((nflinks + 1) * sizeof(int));
    for (i = 0; i < nflinks; i++) {
	if (nodes[flinks[i].a].group != group) continue;
	k[n] = nodes[flinks[i].a].layer;
	p[n] = link_place(flinks[i].a, flinks[i].src);
	q[n] = link_place(flinks[i].b, flinks[i].dst);
	for (j = 0; j < n; j++)
	    if ((k[j] == k[n]) && ((p[j] - p[n]) * (q[j] - q[n]) < 0)) count++;
	n++;
    }
    free(p);
    free(q);
    free(k);
    return count;
}

static void order_group(int group)
{
    double *sum;
    int *count, *best, i, j, k, pass, cost, bestcost;

    open_group(group);
    for (k = 0; k < nlayers; k++) number_layer(k);
    sum = (double *)malloc(nnodes * sizeof(double));
    count = (int *)malloc(nnodes * sizeof(int));
    best = (int *)malloc(nnodes * sizeof(int));
    for (i = 0; i < nnodes; i++) best[i] = nodes[i].pos;
    bestcost = count_crossings(group);

    for (pass = 0; (pass < ORDER_PASSES) && (bestcost > 0); pass++) {
	for (j = 1; j < nlayers; j++) {
	    k = (pass & 1) ? nlayers - 1 - j : j;
	    for (i = 0; i < nnodes; i++) sum[i] = count[i] = 0;
	    for (i = 0; i < nflinks; i++) {
		if (!(pass & 1) && (nodes[flinks[i].b].layer == k)) {
		    sum[flinks[i].b] += link_place(flinks[i].a, flinks[i].src);
		    count[flinks[i].b]++;
		}
		else if ((pass & 1) && (nodes[flinks[i].a].layer == k)) {
		    sum[flinks[i].a] += link_place(flinks[i].b, flinks[i].dst);
		    count[flinks[i].a]++;
		}
	    }
	    for (i = 0; i < layer_size[k]; i++) {
		node *p = nodes + layers[k][i];
		p->key = (count[layers[k][i]] > 0) ?
			sum[layers[k][i]] / count[layers[k][i]] : p->pos + 0.5;
	    }
	    qsort(layers[k], layer_size[k], sizeof(int), by_key);
	    number_layer(k);
	}
	cost = count_crossings(group);
	if (cost < bestcost) {
	    bestcost = cost;
	    for (i = 0; i < nnodes; i++) best[i] = nodes[i].pos;
	}
    }
    for (i = 0; i < nnodes; i++)
	if (nodes[i].group == group) nodes[i].pos = best[i];
    free(sum);
    free(count);
    free(best);
    close_group();
}

/*----------------------------------------------------------------------*/
/* Positions								*/
/*----------------------------------------------------------------------*/

/* True if a connection is still a wire.  Nets may have been split up	*/
/* since the layers were made.						*/

static int is_live(asg_pin *src, asg_pin *dst, int layer)
{
    asg_pin *u;

    if (dst != NULL) return (src->net == dst->net) ? TRUE : FALSE;
    for (u = src->net->pins; u != NULL; u = u->netnext)
	if (u->part->flow && !IS_OUTPUT(u) && (nodes[NODE(u)].layer > layer))
	    return TRUE;
    return FALSE;
}

static int link_live(flink *f)
{
    return is_live(f->src, f->dst, nodes[f->b].layer);
}

/* Height of a connection above the lower edge of a node */

#define PIN_Y(i, t) (((nodes[i].m == NULL) || ((t) == NULL)) ? 0 : (t)->y)

static int link_rise(flink *f)
{
    return nodes[f->b].y + PIN_Y(f->b, f->dst) - nodes[f->a].y - PIN_Y(f->a, f->src);
}

static int by_value(const void *a, const void *b)
{
    return *(int *)a - *(int *)b;
}

static int median(int *v, int n, int *work)
{
    memcpy(work, v, n * sizeof(int));
    qsort(work, n, sizeof(int), by_value);
    return work[(n - 1) / 2];
}

static int node_gap(node *upper, node *lower)
{
    if ((upper->m != NULL) && (lower->m != NULL)) return PART_GAP;
    return WIRE_GAP;
}

/* Put each node of a layer as near as possible to where it is wanted,	*/
/* without changing the order.  Nodes that would overlap are joined into	*/
/* a block, which goes to the median of where its nodes want to be.	*/

static void settle_layer(int k)
{
    int n = layer_size[k], i, nb = 0, *z, *space, *start, *value, *work;

    if (n == 0) return;
    z = (int *)malloc(n * sizeof(int));
    space = (int *)malloc(n * sizeof(int));
    start = (int *)malloc((n + 1) * sizeof(int));
    value = (int *)malloc(n * sizeof(int));
    work = (int *)malloc(n * sizeof(int));

    for (i = 0; i < n; i++) {
	node *p = nodes + layers[k][i];
	space[i] = (i == 0) ? 0 : space[i - 1] + nodes[layers[k][i - 1]].h +
		node_gap(nodes + layers[k][i - 1], p);
	z[i] = -(p->want + p->h) - space[i];
	start[nb] = i;
	value[nb++] = z[i];
	while ((nb > 1) && (value[nb - 2] > value[nb - 1])) {
	    nb--;
	    value[nb - 1] = median(z + start[nb - 1], i + 1 - start[nb - 1], work);
	}
    }
    start[nb] = n;
    for (i = 0; i < nb; i++) {
	int j;

	for (j = start[i]; j < start[i + 1]; j++) {
	    node *p = nodes + layers[k][j];
	    p->y = -(value[i] + space[j]) - p->h;
	}
    }
    free(z);
    free(space);
    free(start);
    free(value);
    free(work);
}

/* Find the vertical positions in the current group */

static void align_group(int group)
{
    int *v, *work, *best, i, j, k, n, pass, cost, bestcost = -1;

    v = (int *)malloc((2 * nflinks + 1) * sizeof(int));
    work = (int *)malloc((2 * nflinks + 1) * sizeof(int));
    best = (int *)malloc(nnodes * sizeof(int));

    /* Start with everything stacked up around the center line */
    for (k = 0; k < nlayers; k++) {
	n = 0;
	for (i = 0; i < layer_size[k]; i++) n += nodes[layers[k][i]].h + PART_GAP;
	n /= 2;
	for (i = 0; i < layer_size[k]; i++) {
	    n -= nodes[layers[k][i]].h + PART_GAP;
	    nodes[layers[k][i]].y = n;
	}
    }

    for (pass = 0; pass < ALIGN_PASSES; pass++) {
	int back = pass & 1, both = (pass >= 2);

	for (j = 0; j < nlayers; j++) {
	    k = back ? nlayers - 1 - j : j;
	    for (i = 0; i < layer_size[k]; i++) {
		int self = layers[k][i], e;
		n = 0;
		for (e = 0; e < nflinks; e++) {
		    flink *f = flinks + e;
		    if ((f->a != self) && (f->b != self)) continue;
		    if (!link_live(f)) continue;
		    if ((f->b == self) && (!back || both))
			v[n++] = nodes[self].y - link_rise(f);
		    else if ((f->a == self) && (back || both))
			v[n++] = nodes[self].y + link_rise(f);
		}
		nodes[self].want = (n > 0) ? median(v, n, work) : nodes[self].y;
	    }
	    settle_layer(k);
	}
	cost = 0;
	for (i = 0; i < nflinks; i++)
	    if ((nodes[flinks[i].a].group == group) && link_live(flinks + i))
		cost += 2 * abs(link_rise(flinks + i)) + (link_rise(flinks + i) != 0);
	if ((bestcost < 0) || (cost < bestcost)) {
	    bestcost = cost;
	    for (i = 0; i < nnodes; i++) best[i] = nodes[i].y;
	}
    }
    for (i = 0; i < nnodes; i++)
	if (nodes[i].group == group) nodes[i].y = best[i];
    free(v);
    free(work);
    free(best);
}

/* Horizontal space needed for wires between layer k and the next */

static int count_tracks(int group, int k)
{
    int i, j, count = 0;

    for (i = 0; i < nflinks; i++) {
	flink *f = flinks + i;
	if ((nodes[f->a].layer != k) || (nodes[f->a].group != group)) continue;
	if (!link_live(f) || (link_rise(f) == 0)) continue;
	for (j = 0; j < i; j++)
	    if ((flinks[j].src == f->src) && (nodes[flinks[j].a].layer == k) &&
			link_live(flinks + j) && (link_rise(flinks + j) != 0)) break;
	if (j == i) count++;
    }
    return MIN(count, MAX_TRACKS);
}

/* Place one group with its lower left corner at (0, 0).  A long one is	*/
/* broken up into rows.							*/

static void place_group(int group, int *width, int *height)
{
    asg_part *m;
    int i, k, x, first, last, left, right, y1, y2, base = 0, limit;
    int *offset, *total;

    open_group(group);
    for (k = 0; k < nlayers; k++)
	for (i = 0; i < layer_size[k]; i++)
	    nodes[layers[k][i]].key = nodes[layers[k][i]].pos;
    for (k = 0; k < nlayers; k++)
	qsort(layers[k], layer_size[k], sizeof(int), by_key);
    align_group(group);

    /* Origins of the parts in one layer line up */

    offset = (int *)calloc(nlayers + 1, sizeof(int));
    total = (int *)calloc(nlayers + 1, sizeof(int));
    y1 = 100000;
    y2 = -100000;
    for (x = 0, k = 0; k < nlayers; k++) {
	left = right = 0;
	for (i = 0; i < layer_size[k]; i++) {
	    if ((m = nodes[layers[k][i]].m) == NULL) continue;
	    left = MAX(left, m->org_x);
	    right = MAX(right, m->w - m->org_x);
	    y1 = MIN(y1, nodes[layers[k][i]].y);
	    y2 = MAX(y2, nodes[layers[k][i]].y + m->h);
	}
	offset[k] = left;
	total[k] = left + right + LAYER_GAP + count_tracks(group, k);
	x += total[k];
    }

    limit = x;
    if (x > WRAP_WIDTH) {
	for (i = 1; x > ASPECT * (y2 - y1 + GROUP_GAP) * i * i; i++);
	while ((i > 1) && (x / i < WRAP_WIDTH / 2)) i--;

	/* Allow for the rows not coming out even */
	if (i > 1) {
	    limit = 0;
	    for (k = 0; k < nlayers; k++) limit = MAX(limit, total[k]);
	    limit = x / i + limit / 2 + 1;
	}
    }

    *width = 0;
    for (first = 0; first < nlayers; first = last) {
	x = 0;
	y1 = 100000;
	y2 = -100000;
	for (last = first; last < nlayers; last++) {
	    if ((last > first) && (x + total[last] > limit)) break;
	    for (i = 0; i < layer_size[last]; i++) {
		node *p = nodes + layers[last][i];
		if (p->m == NULL) continue;
		p->m->x = x + offset[last] - p->m->org_x;
		y1 = MIN(y1, p->y);
		y2 = MAX(y2, p->y + p->h);
	    }
	    x += total[last];
	}
	*width = MAX(*width, x);
	if (first > 0) base -= GROUP_GAP;
	base -= y2 - y1;
	for (k = first; k < last; k++)
	    for (i = 0; i < layer_size[k]; i++) {
		node *p = nodes + layers[k][i];
		if (p->m != NULL) p->m->y = p->y - y1 + base;
	    }
    }
    *height = -base;
    for (i = 0; i < nparts; i++)
	if (nodes[i].group == group) nodes[i].m->y -= base;
    free(offset);
    free(total);
    close_group();
}

/*----------------------------------------------------------------------*/
/* Work out the layer and order of all parts with the "flow" flag	*/
/*----------------------------------------------------------------------*/

void asg_flow_place(void)
{
    asg_part *m;
    int i;

    nnodes = nflinks = 0;
    for (m = asg_parts; m != NULL; m = m->next)
	if (m->flow) m->flow_index = new_node(m, NULL, 0, 0);
    nparts = nnodes;
    if (nparts == 0) return;

    find_layers();
    find_groups();
    find_links();
    for (i = 0; i < ngroups; i++) order_group(i);
}

/* Find the positions, with everything above "bottom".  May be called	*/
/* again after nets have been split up.					*/

void asg_flow_space(int bottom)
{
    int i, j, k, x, y, high, area = 0, limit = 0, *w, *h, *order;

    if (nparts == 0) return;
    for (i = 0; i < nnodes; i++) {
	nodes[i].w = (nodes[i].m != NULL) ? nodes[i].m->w : 0;
	nodes[i].h = (nodes[i].m != NULL) ? nodes[i].m->h : 0;
    }

    /* Groups are placed in rows, with the tallest first */

    w = (int *)malloc(ngroups * sizeof(int));
    h = (int *)malloc(ngroups * sizeof(int));
    order = (int *)malloc(ngroups * sizeof(int));
    for (i = 0; i < ngroups; i++) {
	place_group(i, w + i, h + i);
	area += (w[i] + GROUP_GAP) * (h[i] + GROUP_GAP);
	limit = MAX(limit, w[i]);
	for (j = i; (j > 0) && (h[order[j - 1]] < h[i]); j--)
	    order[j] = order[j - 1];
	order[j] = i;
    }
    limit = MAX(limit, (int)sqrt((double)ASPECT * area));

    /* Go down from the top and then move everything into place */

    x = y = high = 0;
    for (j = 0; j < ngroups; j++) {
	i = order[j];
	if ((x > 0) && (x + w[i] > limit)) {
	    x = 0;
	    y -= high + GROUP_GAP;
	    high = 0;
	}
	high = MAX(high, h[i]);
	for (k = 0; k < nparts; k++)
	    if (nodes[k].group == i) {
		nodes[k].m->x += x;
		nodes[k].m->y += y - h[i];
	    }
	x += w[i] + GROUP_GAP;
    }
    y -= high;
    for (k = 0; k < nparts; k++) nodes[k].m->y += bottom - y;
    free(w);
    free(h);
    free(order);
}

void asg_flow_done(void)
{
    if (nodes != NULL) free(nodes);
    if (flinks != NULL) free(flinks);
    nodes = NULL;
    flinks = NULL;
    nnodes = nparts = maxnodes = nflinks = maxflinks = 0;
}

#endif /* ASG */
