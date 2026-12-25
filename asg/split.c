/*----------------------------------------------------------------------*/
/* split.c --- Divide a large circuit over several pages		*/
/*									*/
/* The pages should have as few nets in common as possible.		*/
/*									*/
/* 1. Each part starts as its own group.  Groups are joined in pairs,	*/
/*    each with the one that it has the most connections to, for as	*/
/*    long as they fit on a page.  A net with few pins counts for more	*/
/*    than one with many, so that transistors in series and matched	*/
/*    pairs stay together.						*/
/* 2. What is left is put together to fill the pages.			*/
/* 3. Parts are moved one at a time to a page where they have more	*/
/*    connections.							*/
/*									*/
/* SPDX-License-Identifier: Apache-2.0					*/
/*----------------------------------------------------------------------*/

#ifdef ASG

#include "asg.h"

#define MAX_PINS 12		/* Ignore nets with more pins than this, as */
				/* they are likely to be connected by name  */
#define MOVE_PASSES 8
#define SCALE 60		/* Weight of a net with two pins */

typedef struct {		/* A net, as a list of the parts on it */
    int *part;
    int nparts;
    int weight;
} hyperedge;

static hyperedge *edges;
static int nedges;
static int nparts;
static int *group;		/* Group of each part */
static int *size;		/* Number of parts in each group */
static int **uses, *nuses;	/* Edges of each part */

/*----------------------------------------------------------------------*/

static void make_edges(void)
{
    asg_part *m;
    asg_net *n;
    asg_pin *t;
    int i, k, count;

    for (count = 0, n = asg_nets; n != NULL; n = n->next) count++;
    edges = (hyperedge *)calloc(count + 1, sizeof(hyperedge));
    uses = (int **)calloc(nparts + 1, sizeof(int *));
    nuses = (int *)calloc(nparts + 1, sizeof(int));
    nedges = 0;
    for (n = asg_nets; n != NULL; n = n->next) {
	hyperedge *e = edges + nedges;

	count = asg_net_size(n);
	if ((count < 2) || (count > MAX_PINS)) continue;
	e->part = (int *)malloc(count * sizeof(int));
	e->nparts = 0;
	for (t = n->pins; t != NULL; t = t->netnext) {
	    for (i = 0; i < e->nparts; i++)
		if (e->part[i] == t->part->index) break;
	    if (i == e->nparts) e->part[e->nparts++] = t->part->index;
	}
	if (e->nparts < 2) {
	    free(e->part);
	    continue;
	}
	e->weight = SCALE / (e->nparts - 1);
	for (i = 0; i < e->nparts; i++) nuses[e->part[i]]++;
	nedges++;
    }
    for (m = asg_parts; m != NULL; m = m->next) {
	uses[m->index] = (int *)malloc((nuses[m->index] + 1) * sizeof(int));
	nuses[m->index] = 0;
    }
    for (k = 0; k < nedges; k++)
	for (i = 0; i < edges[k].nparts; i++)
	    uses[edges[k].part[i]][nuses[edges[k].part[i]]++] = k;
}

static void free_edges(void)
{
    int i;

    for (i = 0; i < nedges; i++) free(edges[i].part);
    for (i = 0; i < nparts; i++) free(uses[i]);
    free(edges);
    free(uses);
    free(nuses);
}

/* Join group "b" to group "a" */

static void join_groups(int a, int b)
{
    int i;

    for (i = 0; i < nparts; i++)
	if (group[i] == b) group[i] = a;
    size[a] += size[b];
    size[b] = 0;
}

/* Join pairs of groups with the strongest connection for their size.	*/
/* "first" and "member" are lists of the parts in each group.  Returns	*/
/* the number of groups joined.						*/

static int join_pairs(int limit, int *weight, int *first, int *member)
{
    char *done;
    int *touched, ntouched, i, j, k, g, h, best, count = 0;
    double score, bestscore;

    done = (char *)calloc(nparts, 1);
    touched = (int *)malloc(nparts * sizeof(int));
    for (g = 0; g < nparts; g++) first[g] = -1;
    for (i = nparts - 1; i >= 0; i--) {
	member[i] = first[group[i]];
	first[group[i]] = i;
    }
    for (g = 0; g < nparts; g++) {
	if ((size[g] == 0) || done[g]) continue;

	/* Add up the connections to all other groups */

	ntouched = 0;
	for (i = first[g]; i >= 0; i = member[i])
	    for (j = 0; j < nuses[i]; j++) {
		hyperedge *e = edges + uses[i][j];

		for (k = 0; k < e->nparts; k++) {
		    h = group[e->part[k]];
		    if (h == g) continue;
		    if (weight[h] == 0) touched[ntouched++] = h;
		    weight[h] += e->weight + 1;
		}
	    }
	best = -1;
	bestscore = 0.0;
	for (j = 0; j < ntouched; j++) {
	    h = touched[j];
	    if (!done[h] && (size[h] > 0) && (size[g] + size[h] <= limit)) {
		score = (double)weight[h] / ((double)size[g] * size[h]);
		if (score > bestscore) {
		    bestscore = score;
		    best = h;
		}
	    }
	    weight[h] = 0;
	}
	if (best < 0) continue;
	done[g] = done[best] = TRUE;

	/* The lists of parts are not changed until the next time */
	for (i = first[best]; i >= 0; i = member[i]) group[i] = g;
	size[g] += size[best];
	size[best] = 0;
	count++;
    }
    free(done);
    free(touched);
    return count;
}

/* Weight of the connections between a part and each group */

static void part_weights(int i, int *weight, int ngroups)
{
    int j, k;

    for (k = 0; k < ngroups; k++) weight[k] = 0;
    for (j = 0; j < nuses[i]; j++) {
	hyperedge *e = edges + uses[i][j];

	for (k = 0; k < e->nparts; k++)
	    if (e->part[k] != i) weight[group[e->part[k]]] += e->weight;
    }
}

/*----------------------------------------------------------------------*/
/* Give each part a page, from 0 up, in "sheet".  Each has no more than	*/
/* "limit" parts.  Returns the number of pages.				*/
/*----------------------------------------------------------------------*/

int asg_split_parts(int limit)
{
    asg_part *m;
    int *weight, *first, *member, *order;
    int i, j, g, h, a, b, ngroups, pass, moved, most;
    double *place;

    for (nparts = 0, m = asg_parts; m != NULL; m = m->next) m->index = nparts++;
    group = (int *)malloc(nparts * sizeof(int));
    size = (int *)malloc(nparts * sizeof(int));
    weight = (int *)calloc(nparts, sizeof(int));
    first = (int *)malloc(nparts * sizeof(int));
    member = (int *)malloc(nparts * sizeof(int));
    for (i = 0; i < nparts; i++) {
	group[i] = i;
	size[i] = 1;
    }
    make_edges();
    while (join_pairs(limit, weight, first, member) > 0);

    /* Fill up the pages, starting with the largest group.  Take what	*/
    /* has the most connections to it, or else the largest that fits.	*/

    for (g = 0; g < nparts; g++) first[g] = FALSE;	/* Finished pages */
    while (TRUE) {
	a = -1;
	for (g = 0; g < nparts; g++)
	    if ((size[g] > 0) && !first[g] && ((a < 0) || (size[g] > size[a]))) a = g;
	if (a < 0) break;
	while (TRUE) {
	    for (g = 0; g < nparts; g++) weight[g] = 0;
	    for (i = 0; i < nedges; i++) {
		for (j = 0; j < edges[i].nparts; j++)
		    if (group[edges[i].part[j]] == a) break;
		if (j == edges[i].nparts) continue;
		for (j = 0; j < edges[i].nparts; j++)
		    weight[group[edges[i].part[j]]] += edges[i].weight;
	    }
	    b = -1;
	    for (g = 0; g < nparts; g++) {
		if ((g == a) || (size[g] == 0) || first[g]) continue;
		if (size[a] + size[g] > limit) continue;
		if ((b < 0) || (weight[g] > weight[b]) ||
			((weight[g] == weight[b]) && (size[g] > size[b]))) b = g;
	    }
	    if (b < 0) break;
	    join_groups(a, b);
	}
	first[a] = TRUE;
    }

    /* Number the pages by where their parts are in the netlist */

    order = (int *)malloc(nparts * sizeof(int));
    place = (double *)calloc(nparts, sizeof(double));
    for (i = 0; i < nparts; i++) place[group[i]] += (double)i / size[group[i]];
    for (ngroups = 0, g = 0; g < nparts; g++) {
	if (size[g] == 0) continue;
	/* The list of parts is in reverse order */
	for (j = ngroups++; (j > 0) && (place[order[j - 1]] < place[g]); j--)
	    order[j] = order[j - 1];
	order[j] = g;
    }
    for (j = 0; j < ngroups; j++) member[order[j]] = j;
    for (i = 0; i < nparts; i++) group[i] = member[group[i]];
    for (j = 0; j < ngroups; j++) size[j] = 0;
    for (i = 0; i < nparts; i++) size[group[i]]++;

    /* Move parts to where they have more connections */

    for (pass = 0, moved = 1; (pass < MOVE_PASSES) && moved; pass++) {
	moved = 0;
	for (i = 0; i < nparts; i++) {
	    g = group[i];
	    if (size[g] == 1) continue;
	    part_weights(i, weight, ngroups);
	    most = g;
	    for (h = 0; h < ngroups; h++)
		if ((size[h] < limit) && (weight[h] > weight[most])) most = h;
	    if (most == g) continue;
	    group[i] = most;
	    size[g]--;
	    size[most]++;
	    moved++;
	}
    }

    for (m = asg_parts; m != NULL; m = m->next) m->sheet = group[m->index];
    free_edges();
    free(group);
    free(size);
    free(weight);
    free(first);
    free(member);
    free(order);
    free(place);
    return ngroups;
}

#endif /* ASG */
