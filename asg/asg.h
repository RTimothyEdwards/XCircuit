/*----------------------------------------------------------------------*/
/* asg.h --- Automatic schematic generation				*/
/*									*/
/* SPDX-License-Identifier: Apache-2.0					*/
/*----------------------------------------------------------------------*/

#ifndef _ASG_H_
#define _ASG_H_

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <math.h>
#include <sys/types.h>

#include <X11/Intrinsic.h>
#include <X11/StringDefs.h>

#ifdef TCL_WRAPPER
#include <tk.h>
#else
#include "Xw/Xw.h"
#endif

#include "xcircuit.h"
#include "prototypes.h"

#ifdef TCL_WRAPPER
  #define fprintf tcl_printf		/* defined by xcircuit */
  /* xcircuit.h redefines malloc() and free() but not calloc() */
  #define calloc(a, b) asg_calloc(a, b)
  extern void *asg_calloc(size_t, size_t);
#endif

#ifndef MAX
#define MAX(a, b) (((a) > (b)) ? (a) : (b))
#endif
#ifndef MIN
#define MIN(a, b) (((a) < (b)) ? (a) : (b))
#endif

/* All positions are in units of one snap space of xcircuit, unless	*/
/* noted otherwise.							*/

#define ASG_GRID 16

/* Most devices to put on one page, and how many to aim for if the	*/
/* circuit is divided over several					*/

#define ASG_MAX_PARTS 256
#define ASG_SPLIT_PARTS 220

/* Sides of a part, going clockwise */

enum { SIDE_LEFT = 0, SIDE_UP, SIDE_RIGHT, SIDE_DOWN };

/* Rotation, clockwise */

enum { ROT_0 = 0, ROT_90, ROT_180, ROT_270 };

/* Supplies */

enum { SUPPLY_NONE = 0, SUPPLY_LOW, SUPPLY_HIGH };

/* Types of symbols in a library */

enum { ASG_NONE = 0, ASG_NMOS, ASG_PMOS, ASG_NPN, ASG_PNP, ASG_OTHER };

/* Directions of the pins of a subcircuit */

#define PIN_UNKNOWN 0
#define PIN_INPUT 'i'
#define PIN_OUTPUT 'o'
#define PIN_HIGH 'p'		/* Positive supply */
#define PIN_LOW 'g'		/* Ground or negative supply */

/* Most parameters for one device */

#define ASG_MAX_PARAMS 24

typedef struct {
    int x1, y1, x2, y2;		/* Always x1 <= x2 and y1 <= y2 */
} asg_seg;

typedef struct {
    asg_seg *seg;
    int nseg;
} asg_wires;

typedef struct asg_part_s asg_part;
typedef struct asg_pin_s asg_pin;
typedef struct asg_net_s asg_net;

/* A device.  Its box is that of the symbol plus space for text */

struct asg_part_s {
    char *name;			/* Name in the netlist */
    char *type;			/* Name of the xcircuit object */
    int index;			/* Used by the placement */
    int flow;			/* Placed by signal flow */
    int flow_index;
    int sheet;			/* Page, if the circuit takes more than one */
    int x, y;			/* Lower left corner */
    int w, h;
    int org_x, org_y;		/* Object origin, from the corner */
    int rot;
    int mirror;			/* Flipped left to right, before rotation */
    int left, right, down, up;	/* Space included in the box for text */
    asg_pin *pins;
    int nparams;		/* xcircuit parameters to set */
    char *pkey[ASG_MAX_PARAMS], *pval[ASG_MAX_PARAMS];
    asg_part *next;
};

/* A pin of a device.  Wires connect just outside of the box. */

struct asg_pin_s {
    char *pin;			/* Name in the xcircuit object */
    char *netname;
    asg_part *part;
    asg_net *net;		/* NULL for a supply */
    int supply;
    int side;
    int x, y;			/* Where wires connect, from the corner */
    int pin_x, pin_y;		/* xcircuit coordinates in the object */
    asg_pin *next;		/* Next on the same part */
    asg_pin *netnext;		/* Next on the same net */
};

struct asg_net_s {
    char *name;
    asg_pin *pins;		/* NULL if connected by name only */
    asg_wires *wires;
    asg_net *next;
};

extern asg_part *asg_parts;
extern asg_net *asg_nets;

/* asg.c:  the circuit */

extern void asg_clear(void);
extern void asg_add_device(char *, char *);
extern void asg_add_pin(char *, char *);
extern void asg_add_pin_number(int, char *);
extern void asg_add_param(char *, char *);
extern int asg_net_size(asg_net *);
extern void asg_rotate(asg_part *, int);
extern int asg_param_length(asg_part *);
extern int asg_is_library(asg_part *);
extern int asg_is_directed(asg_part *);
extern int asg_text_box(asg_part *, int *, int *, int *, int *);
extern int asg_supply_net(char *);
extern int asg_bulk_supply(char *, int);

/* asg.c:  drawing */

extern void asg_free_wires(asg_net *);
extern void asg_add_segment(asg_net *, int, int, int, int);
extern void asg_clean_wires(asg_net *);
extern char *asg_make_symbol(char *, int, char **, char *);
extern void asg_finish_import(void);
extern char *asg_find_symbol(char *);
extern int asg_new_page(int, int);
extern void asg_goto_page(int);
extern void asg_route_page(void);
extern void asg_finish_subckt(char *, int, char **);

/* symbol.c */

extern void asg_open_library(void);
extern void asg_close_library(void);
extern int asg_library_type(char *, int);
extern int asg_library_multiplies(char *, int);
extern int asg_library_direction(char *, int, int);
extern int asg_add_library_device(char *, char *, int, char **, int, char **, char **);
extern int asg_add_generic_device(char *, int, char *, int, char **, int, char **,
	char **);

/* split.c */

extern int asg_split_parts(int);

/* flow.c */

extern int asg_flow_page(int);
extern void asg_flow_place(void);
extern void asg_flow_space(int);
extern void asg_flow_done(void);

/* stack.c and maze.c */

extern void asg_place(void);
extern int asg_space(void);
extern void asg_place_done(void);
extern void asg_route(int);

#endif /* _ASG_H_ */
