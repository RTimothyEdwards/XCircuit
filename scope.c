/*----------------------------------------------------------------------*/
/* scope.c --- An oscilloscope as an xcircuit object			*/
/*									*/
/* A scope is an object which contains					*/
/*									*/
/*	- a frame, which is the bounding box polygon if there is one,	*/
/*	  or else the largest rectangle;				*/
/*	- instances of symbols with an info label that starts with	*/
/*	  "scope:", for each trace, the time axis and the trigger.	*/
/*									*/
/* The Tcl procedures in lib/tcl/scope.tcl decide what the symbols mean	*/
/* and where the data come from.  Here are only the parts of the work	*/
/* that need the elements of an object which is not being edited, or	*/
/* that must be fast.							*/
/*									*/
/* While a scope is running, its traces are only drawn on the screen,	*/
/* in all windows that show the scope.  When it stops, they become	*/
/* polygons in the object.  Their line width is the parameter		*/
/* "p_wid" of the object, which also is how they are found and	*/
/* deleted when the scope starts again.					*/
/*----------------------------------------------------------------------*/

#ifdef TCL_WRAPPER

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <math.h>

#ifndef _MSC_VER
#include <X11/Intrinsic.h>
#include <X11/StringDefs.h>
#endif
#include <tk.h>

#ifndef TCL_SIZE_MAX
typedef int Tcl_Size;
#endif

#include "xcircuit.h"
#include "colordefs.h"
#include "prototypes.h"

extern Display *dpy;
extern XCWindowData *areawin;
extern Globaldata xobjs;
extern int number_colors;
extern Cursor	appcursors[NUM_CURSORS];
extern Tcl_Interp *xcinterp;

extern int GetPositionFromList(Tcl_Interp *, Tcl_Obj *, XPoint *);
extern int SetParameterValue(Tcl_Interp *, oparamptr, Tcl_Obj *);

#define TRACEWIDTH "p_wid"
#define MAXTRACEPOINTS 30000	/* The number is a short integer */

/* The traces that are only on the screen */

typedef struct _livescope {
   objectptr scope;
   polyptr *traces;
   int number;
   struct _livescope *next;
} livescope;

static livescope *livescopes = NULL;

/*----------------------------------------------------------------------*/
/* Is this one of the traces that were made when a scope stopped?	*/
/*----------------------------------------------------------------------*/

static Boolean is_trace(genericptr element)
{
   eparamptr epp;

   if (!IS_POLYGON(element)) return FALSE;
   for (epp = element->passed; epp != NULL; epp = epp->next)
      if (!strcmp(epp->key, TRACEWIDTH)) return TRUE;
   return FALSE;
}

/*----------------------------------------------------------------------*/
/* Get the frame of a scope						*/
/*----------------------------------------------------------------------*/

static Boolean get_frame(objectptr scope, BBox *frame)
{
   genericptr *pgen;
   polyptr poly;
   int i, llx, lly, urx, ury;
   long area, largest = 0;

   for (pgen = scope->plist; pgen < scope->plist + scope->parts; pgen++) {
      if (!IS_POLYGON(*pgen) || is_trace(*pgen)) continue;
      poly = TOPOLY(pgen);
      if (!(poly->style & BBOX) && ((poly->style & UNCLOSED) ||
		poly->number != 4)) continue;
      llx = urx = poly->points[0].x;
      lly = ury = poly->points[0].y;
      for (i = 1; i < poly->number; i++) {
	 llx = min(llx, poly->points[i].x);
	 lly = min(lly, poly->points[i].y);
	 urx = max(urx, poly->points[i].x);
	 ury = max(ury, poly->points[i].y);
      }
      area = (long)(urx - llx) * (long)(ury - lly);
      if (area <= 0) continue;
      if (!(poly->style & BBOX) && area <= largest) continue;
      largest = area;
      frame->lowerleft.x = llx;
      frame->lowerleft.y = lly;
      frame->width = urx - llx;
      frame->height = ury - lly;
      if (poly->style & BBOX) break;
   }
   return (largest > 0) ? TRUE : FALSE;
}

/*----------------------------------------------------------------------*/
/* The info label of an instance that starts with some text, or NULL	*/
/*----------------------------------------------------------------------*/

static labelptr find_label(genericptr element, char *start)
{
   objectptr symbol;
   genericptr *pgen;
   stringpart *part;

   if (!IS_OBJINST(element)) return NULL;
   symbol = TOOBJINST(&element)->thisobject;
   for (pgen = symbol->plist; pgen < symbol->plist + symbol->parts; pgen++) {
      if (!IS_LABEL(*pgen) || TOLABEL(pgen)->pin != INFO) continue;
      for (part = TOLABEL(pgen)->string; part != NULL; part = part->nextpart)
	 if (part->type == TEXT_STRING) {
	    if (!strncmp((char *)part->data.string, start, strlen(start)))
	       return TOLABEL(pgen);
	    break;
	 }
   }
   return NULL;
}

/*----------------------------------------------------------------------*/
/* The info label of an instance that is a part of a scope, or NULL	*/
/*----------------------------------------------------------------------*/

static labelptr scope_label(genericptr element)
{
   return find_label(element, "scope:");
}

/*----------------------------------------------------------------------*/
/* Is there anything on any page that chipmunk can simulate?		*/
/*----------------------------------------------------------------------*/

static Boolean has_circuit(void)
{
   objectptr page;
   int i, j;

   for (i = 0; i < xobjs.pages; i++) {
      if (xobjs.pagelist[i]->pageinst == NULL) continue;
      page = xobjs.pagelist[i]->pageinst->thisobject;
      for (j = 0; j < page->parts; j++)
	 if (find_label(page->plist[j], "chipmunk:") != NULL) return TRUE;
   }
   return FALSE;
}

/*----------------------------------------------------------------------*/
/* The text of a label with the parameters of an instance		*/
/*----------------------------------------------------------------------*/

static Tcl_Obj *label_text(labelptr thislabel, objinstptr thisinst)
{
   stringpart *part;
   Tcl_Obj *text = Tcl_NewObj();

   for (part = thislabel->string; part != NULL;
		part = nextstringpart(part, thisinst)) {
      if (part->type == TEXT_STRING)
	 Tcl_AppendToObj(text, (char *)part->data.string, -1);
      else if (part->type == RETURN)
	 Tcl_AppendToObj(text, "\n", 1);
   }
   return text;
}

/*----------------------------------------------------------------------*/
/* Call a function for each scope that is on any page.  An object with	*/
/* several instances is only used once.  This ends when the function	*/
/* returns TRUE.							*/
/*----------------------------------------------------------------------*/

typedef Boolean (*scopeproc)(objectptr, void *);

static objectptr for_each_scope(scopeproc proc, void *data)
{
   objectptr page, scope, *done;
   objectptr found = NULL;
   genericptr *pgen, *part;
   int i, j, number = 0;

   done = (objectptr *)malloc(sizeof(objectptr));
   for (i = 0; i < xobjs.pages && found == NULL; i++) {
      if (xobjs.pagelist[i]->pageinst == NULL) continue;
      page = xobjs.pagelist[i]->pageinst->thisobject;
      for (pgen = page->plist; pgen < page->plist + page->parts; pgen++) {
	 if (!IS_OBJINST(*pgen)) continue;
	 scope = TOOBJINST(pgen)->thisobject;
	 if (scope->schemtype != NONETWORK) continue;
	 for (j = 0; j < number; j++)
	    if (done[j] == scope) break;
	 if (j < number) continue;
	 for (part = scope->plist; part < scope->plist + scope->parts; part++)
	    if (scope_label(*part) != NULL) break;
	 if (part == scope->plist + scope->parts) continue;

	 done = (objectptr *)realloc(done, (number + 1) * sizeof(objectptr));
	 done[number++] = scope;
	 if ((*proc)(scope, data)) {
	    found = scope;
	    break;
	 }
      }
   }
   free(done);
   return found;
}

/*----------------------------------------------------------------------*/
/* Append the description of a scope to a list:  its handle, name and	*/
/* frame, and the handle, position, color and text of each part		*/
/*----------------------------------------------------------------------*/

static Boolean list_scope(objectptr scope, void *data)
{
   Tcl_Obj *list = (Tcl_Obj *)data;
   Tcl_Obj *entry, *frameobj, *parts, *partobj;
   genericptr *pgen;
   objinstptr inst;
   labelptr info;
   BBox frame;

   if (!get_frame(scope, &frame)) return FALSE;
   entry = Tcl_NewListObj(0, NULL);
   Tcl_ListObjAppendElement(NULL, entry, Tcl_NewHandleObj(scope));
   Tcl_ListObjAppendElement(NULL, entry, Tcl_NewStringObj(scope->name, -1));
   frameobj = Tcl_NewListObj(0, NULL);
   Tcl_ListObjAppendElement(NULL, frameobj,
		Tcl_NewIntObj((int)frame.lowerleft.x));
   Tcl_ListObjAppendElement(NULL, frameobj,
		Tcl_NewIntObj((int)frame.lowerleft.y));
   Tcl_ListObjAppendElement(NULL, frameobj,
		Tcl_NewIntObj((int)frame.lowerleft.x + (int)frame.width));
   Tcl_ListObjAppendElement(NULL, frameobj,
		Tcl_NewIntObj((int)frame.lowerleft.y + (int)frame.height));
   Tcl_ListObjAppendElement(NULL, entry, frameobj);

   parts = Tcl_NewListObj(0, NULL);
   for (pgen = scope->plist; pgen < scope->plist + scope->parts; pgen++) {
      if ((info = scope_label(*pgen)) == NULL) continue;
      inst = TOOBJINST(pgen);
      partobj = Tcl_NewListObj(0, NULL);
      Tcl_ListObjAppendElement(NULL, partobj, Tcl_NewHandleObj(inst));
      Tcl_ListObjAppendElement(NULL, partobj,
		Tcl_NewIntObj((int)inst->position.x));
      Tcl_ListObjAppendElement(NULL, partobj,
		Tcl_NewIntObj((int)inst->position.y));
      Tcl_ListObjAppendElement(NULL, partobj, Tcl_NewIntObj(inst->color));
      Tcl_ListObjAppendElement(NULL, partobj, label_text(info, inst));
      Tcl_ListObjAppendElement(NULL, parts, partobj);
   }
   Tcl_ListObjAppendElement(NULL, entry, parts);
   Tcl_ListObjAppendElement(NULL, list, entry);
   return FALSE;
}

/*----------------------------------------------------------------------*/
/* Find a scope by its handle.  A new one is in a library, but not yet	*/
/* on a page.								*/
/*----------------------------------------------------------------------*/

static Boolean is_scope(objectptr scope, void *data)
{
   return (scope == (objectptr)data) ? TRUE : FALSE;
}

static int get_scope(Tcl_Interp *interp, Tcl_Obj *obj, objectptr *scope)
{
   unsigned long handle;
   int part;

   if (sscanf(Tcl_GetString(obj), "H%lx", &handle) == 1) {
      *scope = for_each_scope(is_scope, (void *)handle);
      if (*scope != NULL) return TCL_OK;
      *scope = (objectptr)handle;
      if (libfindobject(*scope, &part) >= 0 &&
		(*scope)->schemtype == NONETWORK) return TCL_OK;
   }
   Tcl_SetResult(interp, "No such scope", NULL);
   return TCL_ERROR;
}

/*----------------------------------------------------------------------*/
/* Forget the traces on the screen					*/
/*----------------------------------------------------------------------*/

static void free_live(objectptr scope)
{
   livescope **link, *live;
   int i;

   for (link = &livescopes; *link != NULL; link = &(*link)->next)
      if ((*link)->scope == scope) break;
   if (*link == NULL) return;
   live = *link;
   *link = live->next;
   for (i = 0; i < live->number; i++) {
      free(live->traces[i]->points);
      free(live->traces[i]);
   }
   free(live->traces);
   free(live);
}

/*----------------------------------------------------------------------*/
/* Add a point to the last trace on the screen, or start a new trace	*/
/* there.  Points that are the same, or on a line with the last two,	*/
/* are not needed.							*/
/*----------------------------------------------------------------------*/

static void add_point(livescope *live, Boolean start, int color, float width,
	u_short style, int x, int y)
{
   polyptr poly;
   XPoint *last;
   XPoint corner;

   if (!start) {
      poly = live->traces[live->number - 1];
      last = poly->points + poly->number - 1;
      if (last->x == x && last->y == y) return;
      if (poly->number > 1 &&
		((last->x == x && (last - 1)->x == x &&
		(last->y - (last - 1)->y) * (y - last->y) >= 0) ||
		(last->y == y && (last - 1)->y == y &&
		(last->x - (last - 1)->x) * (x - last->x) >= 0))) {
	 last->x = x;
	 last->y = y;
	 return;
      }
      if (poly->number < MAXTRACEPOINTS) {
	 if ((poly->number & (poly->number - 1)) == 0)
	    poly->points = (XPoint *)realloc(poly->points,
			2 * poly->number * sizeof(XPoint));
	 poly->points[poly->number].x = x;
	 poly->points[poly->number++].y = y;
	 return;
      }
      corner = *last;
      add_point(live, TRUE, color, width, style, corner.x, corner.y);
      add_point(live, FALSE, color, width, style, x, y);
      return;
   }

   poly = (polyptr)malloc(sizeof(polygon));
   poly->type = POLYGON;
   poly->color = color;
   poly->passed = NULL;
   poly->style = style;
   poly->width = width;
   poly->cycle = NULL;
   poly->number = 1;
   poly->points = (XPoint *)malloc(sizeof(XPoint));
   poly->points[0].x = x;
   poly->points[0].y = y;
   live->traces = (polyptr *)realloc((char *)live->traces,
		(live->number + 1) * sizeof(polyptr));
   live->traces[live->number++] = poly;
}

/*----------------------------------------------------------------------*/
/* Set the traces of a scope.  Each trace is a list of the color, the	*/
/* position of zero, the height of one unit, the pieces, and optionally	*/
/* the line style ("dotted" or "dashed").  A piece			*/
/* is a list {time value time value ...}, with the time from 0 (left)	*/
/* to 1 (right).  Whatever is above or below the frame is not shown.	*/
/*----------------------------------------------------------------------*/

static int draw_scope(Tcl_Interp *interp, objectptr scope, Tcl_Obj *list)
{
   Tcl_Obj **traces, **trace, **pieces, **data;
   Tcl_Size ntraces, nparts, npieces, ndata, i, j, k;
   livescope *live;
   oparamptr ops;
   BBox frame;
   int color, result = TCL_OK;
   double zero, unit, t, v, x, y, oldx, oldy, low, high, f, g, ex, ey, clip;
   float width = 1.0;
   u_short style;
   Boolean start;

   free_live(scope);
   if (!get_frame(scope, &frame)) return TCL_OK;
   if (Tcl_ListObjGetElements(interp, list, &ntraces, &traces) != TCL_OK)
      return TCL_ERROR;
   if ((ops = match_param(scope, TRACEWIDTH)) != NULL && ops->type == XC_FLOAT)
      width = ops->parameter.fvalue;

   live = (livescope *)malloc(sizeof(livescope));
   live->scope = scope;
   live->traces = (polyptr *)malloc(sizeof(polyptr));
   live->number = 0;
   live->next = livescopes;
   livescopes = live;
   low = frame.lowerleft.y;
   high = low + frame.height;

   for (i = 0; i < ntraces && result == TCL_OK; i++) {
      if (Tcl_ListObjGetElements(interp, traces[i], &nparts, &trace) != TCL_OK)
	 return TCL_ERROR;
      if (nparts != 4 && nparts != 5) {
	 Tcl_SetResult(interp, "A trace is {color zero unit pieces ?style?}", NULL);
	 return TCL_ERROR;
      }
      if (Tcl_GetIntFromObj(interp, trace[0], &color) != TCL_OK ||
		Tcl_GetDoubleFromObj(interp, trace[1], &zero) != TCL_OK ||
		Tcl_GetDoubleFromObj(interp, trace[2], &unit) != TCL_OK ||
		Tcl_ListObjGetElements(interp, trace[3], &npieces, &pieces)
		!= TCL_OK)
	 return TCL_ERROR;
      if (color < DEFAULTCOLOR || color >= number_colors) color = DEFAULTCOLOR;
      style = UNCLOSED;
      if (nparts == 5) {
	 if (!strcmp(Tcl_GetString(trace[4]), "dotted")) style |= DOTTED;
	 else if (!strcmp(Tcl_GetString(trace[4]), "dashed")) style |= DASHED;
      }

      for (j = 0; j < npieces; j++) {
	 if (Tcl_ListObjGetElements(interp, pieces[j], &ndata, &data) != TCL_OK)
	    return TCL_ERROR;
	 start = TRUE;
	 oldx = oldy = 0.0;
	 for (k = 0; k + 1 < ndata; k += 2) {
	    if (Tcl_GetDoubleFromObj(interp, data[k], &t) != TCL_OK ||
			Tcl_GetDoubleFromObj(interp, data[k + 1], &v) != TCL_OK)
	       return TCL_ERROR;
	    x = frame.lowerleft.x + min(1.0, max(0.0, t)) * frame.width;
	    y = zero + v * unit;
	    if (k > 0) {
	       /* The part of the line that is in the frame, from f to g */
	       f = 0.0;
	       g = 1.0;
	       for (clip = low; ; clip = high) {
		  double inside = (clip == low) ? 1.0 : -1.0;
		  double a = (oldy - clip) * inside, b = (y - clip) * inside;
		  if (a < 0.0 && b < 0.0) g = -1.0;
		  else if (a < 0.0) f = max(f, a / (a - b));
		  else if (b < 0.0) g = min(g, a / (a - b));
		  if (clip == high) break;
	       }
	       if (f <= g) {
		  if (start || f > 0.0) {
		     ex = oldx + f * (x - oldx);
		     ey = oldy + f * (y - oldy);
		     add_point(live, TRUE, color, width, style, (int)floor(ex + 0.5),
				(int)floor(ey + 0.5));
		  }
		  ex = oldx + g * (x - oldx);
		  ey = oldy + g * (y - oldy);
		  add_point(live, FALSE, color, width, style, (int)floor(ex + 0.5),
				(int)floor(ey + 0.5));
		  start = (g < 1.0) ? TRUE : FALSE;
	       }
	       else
		  start = TRUE;
	    }
	    oldx = x;
	    oldy = y;
	 }
      }
   }
   return result;
}

/*----------------------------------------------------------------------*/
/* Draw the traces of all running scopes in the current window.  This	*/
/* is called after everything else was drawn.				*/
/*----------------------------------------------------------------------*/

static void draw_live(livescope *live, float width)
{
   int i;

   for (i = 0; i < live->number; i++) {
      if (live->traces[i]->number < 2) continue;
      XTopSetForeground(live->traces[i]->color);
      UDrawPolygon(live->traces[i], width);
   }
}

void drawscopes()
{
   livescope *live;
   genericptr *pgen;
   objinstptr inst;
   float width, instwidth;

   if (livescopes == NULL || areawin->topinstance == NULL) return;
   if (eventmode == CATALOG_MODE) return;
   width = xobjs.pagelist[areawin->page]->wirewidth;

   for (live = livescopes; live != NULL; live = live->next) {
      if (live->scope == topobject) {
	 draw_live(live, width);
	 continue;
      }
      for (pgen = topobject->plist; pgen < topobject->plist + topobject->parts;
		pgen++) {
	 if (!IS_OBJINST(*pgen)) continue;
	 inst = TOOBJINST(pgen);
	 if (inst->thisobject != live->scope || inst->scale == 0.0) continue;

	 /* It is being moved, or it is selected, which is drawn later */
	 if (inst->type & DRAW_HIDE) continue;
	 UPushCTM();
	 UPreMultCTM(DCTM, inst->position, inst->scale, inst->rotation);
	 instwidth = width;
	 if (inst->style & LINE_INVARIANT) instwidth /= fabs(inst->scale);
	 draw_live(live, instwidth);
	 UPopCTM();
      }
   }
}

/*----------------------------------------------------------------------*/
/* Before and after the parts list of a scope is changed:  The undo	*/
/* list and the selections in all windows have positions in this list.	*/
/* Return FALSE if the scope can't be changed now, because somebody is	*/
/* editing something in it.						*/
/*----------------------------------------------------------------------*/

static objectptr selected_object(XCWindowData *window)
{
   if (window->hierstack != NULL)
      return window->hierstack->thisinst->thisobject;
   return (window->topinstance == NULL) ? NULL : window->topinstance->thisobject;
}

/* Many changes in a row count as one, which is after the last of them */

static int batch = 0;
static objectptr batched = NULL;

static void count_change(objectptr scope)
{
   if (batch > 0) batched = scope;
   else incr_changes(scope);
}

static genericptr **begin_change(objectptr scope)
{
   XCWindowData *win;
   Undoptr record;
   genericptr **saved;
   int i, windows = 0;

   for (win = xobjs.windowlist; win != NULL; win = win->next) {
      windows++;
      if (win->topinstance != NULL && win->topinstance->thisobject == scope &&
		win->event_mode != NORMAL_MODE)
	 return NULL;
   }

   for (i = 0; i < 2; i++)
      for (record = (i == 0) ? xobjs.undostack : xobjs.redostack;
		record != NULL; record = record->next)
	 if (record->thisinst != NULL &&
		record->thisinst->thisobject == scope) {
	    flush_undo_stack();
	    break;
	 }

   saved = (genericptr **)malloc(windows * sizeof(genericptr *));
   for (win = xobjs.windowlist, windows = 0; win != NULL;
		win = win->next, windows++) {
      saved[windows] = NULL;
      if (selected_object(win) != scope || win->selects == 0) continue;
      saved[windows] = (genericptr *)malloc(win->selects * sizeof(genericptr));
      for (i = 0; i < win->selects; i++)
	 saved[windows][i] = scope->plist[win->selectlist[i]];
   }
   return saved;
}

/* Compute the bounding boxes of a scope, its instances, and the pages	*/
/* on which they are.							*/

static void scope_bounds(objectptr scope)
{
   objinstptr inst, page;
   liblistptr spec;
   genericptr *pgen;
   Boolean found;
   int i;

   for (i = 0; i < xobjs.numlibs; i++)
      for (spec = xobjs.userlibs[i].instlist; spec != NULL; spec = spec->next)
	 if (spec->thisinst->thisobject == scope)
	    calcbboxvalues(spec->thisinst, NULL);

   for (i = 0; i < xobjs.pages; i++) {
      page = xobjs.pagelist[i]->pageinst;
      if (page == NULL) continue;
      found = FALSE;
      for (pgen = page->thisobject->plist; pgen < page->thisobject->plist +
		page->thisobject->parts; pgen++) {
	 if (!IS_OBJINST(*pgen)) continue;
	 inst = TOOBJINST(pgen);
	 if (inst->thisobject != scope) continue;
	 calcbboxvalues(inst, NULL);
	 found = TRUE;
      }
      if (found) calcbbox(page);
   }
}

static void end_change(objectptr scope, genericptr **saved)
{
   XCWindowData *win;
   int i, j, number, windows = 0;

   for (win = xobjs.windowlist; win != NULL; win = win->next, windows++) {
      if (saved[windows] == NULL) continue;
      number = 0;
      for (i = 0; i < win->selects; i++)
	 for (j = 0; j < scope->parts; j++)
	    if (scope->plist[j] == saved[windows][i]) {
	       win->selectlist[number++] = j;
	       break;
	    }
      win->selects = number;
      if (number == 0) {
	 free(win->selectlist);
	 win->selectlist = NULL;
	 free_stack(&win->hierstack);
      }
      free(saved[windows]);
   }
   free(saved);

   scope_bounds(scope);
   count_change(scope);
   for (win = xobjs.windowlist; win != NULL; win = win->next)
      win->redraw_needed = True;
}

/*----------------------------------------------------------------------*/
/* Delete the polygons that were made when the scope stopped		*/
/*----------------------------------------------------------------------*/

static Boolean thaw_scope(objectptr scope)
{
   genericptr **saved;
   genericptr *old;
   int i, j, number = 0;

   for (i = 0; i < scope->parts; i++)
      if (is_trace(scope->plist[i])) number++;
   if (number == 0) return TRUE;
   if ((saved = begin_change(scope)) == NULL) return FALSE;

   old = (genericptr *)malloc(number * sizeof(genericptr));
   number = 0;
   for (i = j = 0; i < scope->parts; i++) {
      if (is_trace(scope->plist[i]))
	 old[number++] = scope->plist[i];
      else
	 scope->plist[j++] = scope->plist[i];
   }
   scope->parts = j;
   end_change(scope, saved);
   for (i = 0; i < number; i++) {
      free_single(old[i]);
      free(old[i]);
   }
   free(old);
   return TRUE;
}

/*----------------------------------------------------------------------*/
/* Make sure that a scope has the parameter for the width of its traces	*/
/*----------------------------------------------------------------------*/

static void set_width_parameter(objectptr scope)
{
   oparamptr ops;

   if (match_param(scope, TRACEWIDTH) != NULL) return;
   ops = make_new_parameter(TRACEWIDTH);
   ops->type = XC_FLOAT;
   ops->which = P_LINEWIDTH;
   ops->parameter.fvalue = 1.0;
   ops->next = scope->params;
   scope->params = ops;
}

/*----------------------------------------------------------------------*/
/* Make the traces on the screen a part of the object			*/
/*----------------------------------------------------------------------*/

static Boolean freeze_scope(objectptr scope)
{
   livescope *live;
   genericptr **saved;
   polyptr poly;
   int i;

   for (live = livescopes; live != NULL; live = live->next)
      if (live->scope == scope) break;
   if (live == NULL) return TRUE;
   if (!thaw_scope(scope)) return FALSE;
   if ((saved = begin_change(scope)) == NULL) return FALSE;

   set_width_parameter(scope);

   scope->plist = (genericptr *)realloc(scope->plist,
		(scope->parts + live->number + 1) * sizeof(genericptr));
   for (i = 0; i < live->number; i++) {
      poly = live->traces[i];
      if (poly->number < 2) {
	 free(poly->points);
	 free(poly);
	 continue;
      }
      poly->passed = make_new_eparam(TRACEWIDTH);
      scope->plist[scope->parts++] = (genericptr)poly;
   }
   live->number = 0;
   free_live(scope);
   end_change(scope, saved);
   return TRUE;
}

/*----------------------------------------------------------------------*/
/* Make an object for a new scope, with nothing but the frame.  It goes	*/
/* to the user library.  The number at the end of its name is the first	*/
/* one that is not in use.						*/
/*----------------------------------------------------------------------*/

static objectptr new_scope(char *name, int width, int height)
{
   int libnum = USERLIB - LIBRARY;
   Library *lib = xobjs.userlibs + libnum;
   objectptr scope, other;
   polyptr *frame;
   char *colon;
   int i, j, length, number;
   Boolean used;
   oparamptr ops;
   Tcl_Obj *value;

   scope = (objectptr)malloc(sizeof(object));
   initmem(scope);
   lib->library = (objectptr *)realloc(lib->library,
		(lib->number + 1) * sizeof(objectptr));
   lib->library[lib->number++] = scope;

   NEW_POLY(frame, scope);
   polydefaults(*frame, 4, 0, 0);
   (*frame)->style = NORMAL;
   (*frame)->color = DEFAULTCOLOR;
   (*frame)->width = 1.0;
   (*frame)->points[1].y = (*frame)->points[2].y = height;
   (*frame)->points[2].x = (*frame)->points[3].x = width;

   set_width_parameter(scope);
   ops = make_new_parameter("action");
   ops->type = XC_STRING;
   ops->which = P_SUBSTRING;
   ops->parameter.string = NULL;
   ops->next = scope->params;
   scope->params = ops;
   value = Tcl_NewStringObj("passthru xcircuit::scopeclick %h %x %y", -1);
   Tcl_IncrRefCount(value);
   SetParameterValue(xcinterp, ops, value);
   Tcl_DecrRefCount(value);

   /* Count up until there is no object with this name */

   length = strlen(name);
   while (length > 0 && isdigit(name[length - 1])) length--;
   length = min(length, 60);
   number = 0;
   do {
      snprintf(scope->name, 79, "%.*s%d", length, name, ++number);
      used = FALSE;
      for (i = 0; i < xobjs.numlibs && !used; i++)
	 for (j = 0; j < xobjs.userlibs[i].number && !used; j++) {
	    other = xobjs.userlibs[i].library[j];
	    colon = strstr(other->name, "::");
	    if (other != scope && !strcmp(scope->name,
			(colon == NULL) ? other->name : colon + 2)) used = TRUE;
	 }
   } while (used);
   checkname(scope);
   scope->schemtype = NONETWORK;
   scope->hidden = False;
   AddObjectTechnology(scope);
   calcbbox(addtoinstlist(libnum, scope, FALSE));
   composelib(USERLIB);
   return scope;
}

/*----------------------------------------------------------------------*/
/* Add an instance of a symbol to a scope.  Returns its handle.		*/
/*----------------------------------------------------------------------*/

static int add_part(Tcl_Interp *interp, objectptr scope, char *name,
	XPoint *position, int color, double scale)
{
   genericptr **saved;
   objectptr symbol;
   objinstptr libinst, *newinst;

   symbol = NameToObject(name, &libinst, FALSE);
   if (symbol == NULL) {
      Tcl_SetResult(interp, "No such symbol", NULL);
      return TCL_ERROR;
   }
   if ((saved = begin_change(scope)) == NULL) {
      Tcl_SetResult(interp, "The scope is being edited", NULL);
      return TCL_ERROR;
   }
   NEW_OBJINST(newinst, scope);
   instancedefaults(*newinst, symbol, position->x, position->y);
   (*newinst)->color = color;
   (*newinst)->scale = scale;
   calcbboxinst(*newinst);
   end_change(scope, saved);

   /* The last one, because end_change() may run other Tcl commands */
   Tcl_SetObjResult(interp, Tcl_NewHandleObj(scope->plist[scope->parts - 1]));
   return TCL_OK;
}

/*----------------------------------------------------------------------*/
/* Draw a rectangle around a scope.  It is not closed, so that it is not */
/* used as the frame.							*/
/*----------------------------------------------------------------------*/

static int add_box(Tcl_Interp *interp, objectptr scope, Tcl_Obj *corners, int color)
{
   genericptr **saved;
   Tcl_Obj **corner;
   Tcl_Size number;
   XPoint a, b;
   polyptr *box;
   int i;

   if (Tcl_ListObjGetElements(interp, corners, &number, &corner) != TCL_OK)
      return TCL_ERROR;
   if (number != 2) {
      Tcl_SetResult(interp, "A box is a list of two positions", NULL);
      return TCL_ERROR;
   }
   if (GetPositionFromList(interp, corner[0], &a) != TCL_OK ||
		GetPositionFromList(interp, corner[1], &b) != TCL_OK)
      return TCL_ERROR;
   if ((saved = begin_change(scope)) == NULL) {
      Tcl_SetResult(interp, "The scope is being edited", NULL);
      return TCL_ERROR;
   }
   NEW_POLY(box, scope);
   polydefaults(*box, 5, 0, 0);
   (*box)->style = UNCLOSED;
   (*box)->color = color;
   (*box)->width = 1.0;
   for (i = 0; i < 5; i++) {
      (*box)->points[i].x = (i == 1 || i == 2) ? b.x : a.x;
      (*box)->points[i].y = (i == 2 || i == 3) ? b.y : a.y;
   }
   end_change(scope, saved);
   return TCL_OK;
}

/*----------------------------------------------------------------------*/
/* Put a new scope into the middle of the window, where it follows the	*/
/* pointer until a button is pressed.  The pointer goes there, too,	*/
/* because it was in a menu or a dialog window.  Returns the handle.	*/
/*----------------------------------------------------------------------*/

static int place_scope(Tcl_Interp *interp, objectptr scope)
{
   objinstptr libinst, newinst;
   liblistptr spec;
   BBox frame;
   XPoint middle, position;
   int i;

   if (eventmode != NORMAL_MODE) {
      Tcl_SetResult(interp, "Finish what you are drawing first", NULL);
      return TCL_ERROR;
   }
   libinst = NULL;
   for (i = 0; i < xobjs.numlibs; i++)
      for (spec = xobjs.userlibs[i].instlist; spec != NULL; spec = spec->next)
	 if (spec->thisinst->thisobject == scope) libinst = spec->thisinst;
   if (libinst == NULL || !get_frame(scope, &frame)) {
      Tcl_SetResult(interp, "No such scope", NULL);
      return TCL_ERROR;
   }

   unselect_all();
   window_to_user(areawin->width / 2, areawin->height / 2, &middle);
   u2u_snap(&middle);
   position.x = middle.x - frame.lowerleft.x - frame.width / 2;
   position.y = middle.y - frame.lowerleft.y - frame.height / 2;
   u2u_snap(&position);
   newinst = new_objinst(NULL, libinst, position.x, position.y);
   newinst->color = DEFAULTCOLOR;
   singlebbox((genericptr *)&newinst);
   incr_changes(topobject);

   *allocselect() = topobject->parts - 1;
   areawin->save = areawin->origin = middle;
   eventmode = MOVE_MODE;
   reset_cycles();
   if (areawin->area != NULL) {
      user_to_window(middle, &position);
      warppointer(position.x, position.y);
      XDefineCursor(dpy, areawin->window, ARROW);
      move_mode_draw(xcDRAW_INIT, NULL);
      Tk_CreateEventHandler(areawin->area, ButtonMotionMask |
		PointerMotionMask, (Tk_EventProc *)xctk_drag, NULL);
   }
   Tcl_SetObjResult(interp, Tcl_NewHandleObj(newinst));
   return TCL_OK;
}

/*----------------------------------------------------------------------*/
/* Find a part of a scope by its handle					*/
/*----------------------------------------------------------------------*/

static int get_part(Tcl_Interp *interp, objectptr scope, Tcl_Obj *handle,
	objinstptr *inst)
{
   unsigned long address;
   genericptr *pgen;

   if (sscanf(Tcl_GetString(handle), "H%lx", &address) == 1)
      for (pgen = scope->plist; pgen < scope->plist + scope->parts; pgen++)
	 if ((unsigned long)(*pgen) == address && IS_OBJINST(*pgen)) {
	    *inst = TOOBJINST(pgen);
	    return TCL_OK;
	 }
   Tcl_SetResult(interp, "No such part", NULL);
   return TCL_ERROR;
}

/*----------------------------------------------------------------------*/
/* Something has changed in a scope.  Values that are only shown, such	*/
/* as measurements, do not count as changes that must be saved.		*/
/*----------------------------------------------------------------------*/

static void scope_changed(objectptr scope, Boolean save)
{
   XCWindowData *win;

   if (save) count_change(scope);
   for (win = xobjs.windowlist; win != NULL; win = win->next)
      win->redraw_needed = True;
}

/*----------------------------------------------------------------------*/
/* Remove a part from a scope						*/
/*----------------------------------------------------------------------*/

static int remove_part(Tcl_Interp *interp, objectptr scope, objinstptr inst)
{
   genericptr **saved;
   int i, j;

   if ((saved = begin_change(scope)) == NULL) {
      Tcl_SetResult(interp, "The scope is being edited", NULL);
      return TCL_ERROR;
   }
   for (i = j = 0; i < scope->parts; i++)
      if (scope->plist[i] != (genericptr)inst)
	 scope->plist[j++] = scope->plist[i];
   scope->parts = j;
   end_change(scope, saved);
   free_single((genericptr)inst);
   free(inst);
   return TCL_OK;
}

/*----------------------------------------------------------------------*/
/* Drag a part of a scope with the pointer, in one direction and inside	*/
/* of the frame, until the button is released.  Both can disappear	*/
/* meanwhile.  The Tcl procedure "xcircuit::scopes::dragged" is called	*/
/* after each move, with 1 at the end.					*/
/*----------------------------------------------------------------------*/

static struct {
   XCWindowData *window;	/* NULL if nothing is dragged */
   objectptr scope;
   objinstptr part;
   Boolean vertical;
   int x, y;			/* position in the window */
   Boolean pending;
} dragged;

static void drag_event(ClientData, XEvent *);

static void drag_part(ClientData clientData)
{
   Boolean end = (clientData != NULL) ? TRUE : FALSE;
   BBox frame;
   XPoint point;
   int i;

   dragged.pending = FALSE;
   if (dragged.window == NULL) return;

   if (dragged.window == areawin && get_frame(dragged.scope, &frame)) {
      point = action_position(dragged.x, dragged.y);
      for (i = 0; i < dragged.scope->parts; i++)
	 if (dragged.scope->plist[i] == (genericptr)dragged.part) {
	    if (dragged.vertical)
	       dragged.part->position.y = min(max(point.y, frame.lowerleft.y),
			frame.lowerleft.y + (int)frame.height);
	    else
	       dragged.part->position.x = min(max(point.x, frame.lowerleft.x),
			frame.lowerleft.x + (int)frame.width);
	 }
   }
   if (end) scope_bounds(dragged.scope);
   scope_changed(dragged.scope, end);
   if (Tcl_Eval(xcinterp, (end) ? "xcircuit::scopes::dragged 1" :
		"xcircuit::scopes::dragged 0") != TCL_OK)
      Wprintf("%s", Tcl_GetStringResult(xcinterp));
   Tcl_ResetResult(xcinterp);
}

static void end_drag(void)
{
   if (dragged.window == NULL) return;
   Tk_DeleteEventHandler(dragged.window->area, Button1MotionMask |
		ButtonReleaseMask, (Tk_EventProc *)drag_event, NULL);
   Tcl_CancelIdleCall(drag_part, NULL);
   dragged.pending = FALSE;
   dragged.window = NULL;
}

static void drag_event(ClientData clientData, XEvent *event)
{
   XCWindowData *win;
   UNUSED(clientData);

   for (win = xobjs.windowlist; win != NULL; win = win->next)
      if (win == dragged.window) break;
   if (win == NULL || for_each_scope(is_scope, dragged.scope) == NULL) {
      if (win == NULL) dragged.window = NULL; else end_drag();
      return;
   }

   /* Do not check for ButtonRelease, because buttonhandler() makes that	*/
   /* event a KeyRelease.						*/

   if (event->type != MotionNotify) {
      if (dragged.pending) drag_part((ClientData)1);
      else {
	 dragged.x = event->xbutton.x;
	 dragged.y = event->xbutton.y;
	 drag_part((ClientData)1);
      }
      end_drag();
   }
   else {
      dragged.x = event->xmotion.x;
      dragged.y = event->xmotion.y;

      /* There can be many events, but only the last position is needed */
      if (!dragged.pending) {
	 dragged.pending = TRUE;
	 Tcl_DoWhenIdle(drag_part, NULL);
      }
   }
}

static void start_drag(objectptr scope, objinstptr part, Boolean vertical)
{
   end_drag();
   if (areawin->area == NULL) return;
   dragged.window = areawin;
   dragged.scope = scope;
   dragged.part = part;
   dragged.vertical = vertical;
   dragged.pending = FALSE;
   Tk_CreateEventHandler(areawin->area, Button1MotionMask | ButtonReleaseMask,
		(Tk_EventProc *)drag_event, NULL);
}

/*----------------------------------------------------------------------*/
/* The height of a trace that was made when the scope stopped, at some	*/
/* position.  Traces are found by their color.  FALSE if there is none.	*/
/*----------------------------------------------------------------------*/

static Boolean trace_height(objectptr scope, int color, int x, double *height)
{
   polyptr poly;
   XPoint *p;
   int i, j;

   for (i = 0; i < scope->parts; i++) {
      if (!is_trace(scope->plist[i])) continue;
      poly = TOPOLY(scope->plist + i);
      if (poly->color != color) continue;
      for (j = poly->number - 1; j > 0; j--) {
	 p = poly->points + j;
	 if ((p - 1)->x > x || p->x < x) continue;
	 *height = p->y;
	 if (p->x > (p - 1)->x)
	    *height = (p - 1)->y + (double)(p->y - (p - 1)->y) *
			(x - (p - 1)->x) / (p->x - (p - 1)->x);
	 return TRUE;
      }
   }
   return FALSE;
}

/*----------------------------------------------------------------------*/
/* Set a parameter of a part of a scope.  For an expression, the value is */
/* a new expression.							*/
/*----------------------------------------------------------------------*/

static int set_part(Tcl_Interp *interp, objectptr scope, objinstptr inst,
	char *key, Tcl_Obj *value, Boolean save)
{
   oparamptr ops, newops;
   BBox before;
   int result;

   ops = match_param(inst->thisobject, key);
   if (ops == NULL) {
      Tcl_SetResult(interp, "No such parameter", NULL);
      return TCL_ERROR;
   }
   before = inst->bbox;
   copyparams(inst, inst);
   if (match_instance_param(inst, key) == NULL && ops->type == XC_EXPR) {
      newops = make_new_parameter(key);
      newops->type = XC_EXPR;
      newops->which = ops->which;
      newops->parameter.expr = NULL;
      newops->next = inst->params;
      inst->params = newops;
   }
   ops = match_instance_param(inst, key);
   result = SetParameterValue(interp, ops, value);
   resolveparams(inst);
   calcbboxinst(inst);
   if (memcmp(&before, &inst->bbox, sizeof(BBox))) scope_bounds(scope);
   scope_changed(scope, save);
   return result;
}

/*----------------------------------------------------------------------*/
/* The Tcl command "xcircuit::scope"					*/
/*----------------------------------------------------------------------*/

int xctcl_scope(ClientData clientData, Tcl_Interp *interp,
	int objc, Tcl_Obj *const objv[])
{
   static char *subCmds[] = {"add", "batch", "box", "circuit", "drag", "draw", "freeze",
	"height", "list", "move", "new", "place", "remove", "set", "show",
	"thaw", "update", NULL};
   enum SubIdx {AddIdx, BatchIdx, BoxIdx, CircuitIdx, DragIdx, DrawIdx, FreezeIdx, HeightIdx,
	ListIdx, MoveIdx, NewIdx, PlaceIdx, RemoveIdx, SetIdx, ShowIdx, ThawIdx,
	UpdateIdx};
   static int least[] = {5, 3, 5, 2, 5, 4, 3, 5, 2, 5, 5, 3, 4, 6, 6, 3, 2};
   static char *usage[] = {"scope symbol position ?color? ?scale?", "script",
	"scope {position position} color", "",
	"scope part x|y",
	"scope {{color zero unit {{time value ...} ...}} ...}", "scope",
	"scope color x", "", "scope part position ?color?", "name width height",
	"scope", "scope part", "scope part key value", "scope part key value",
	"scope", ""};
   int idx, width, height, color = DEFAULTCOLOR;
   objectptr scope;
   objinstptr part;
   livescope *live, *next;
   double level = 1.0;
   XPoint position;
   Boolean done;
   Tcl_Obj *list;
   UNUSED(clientData);

   if (objc < 2) {
      Tcl_WrongNumArgs(interp, 1, objv, "option ?arg ...?");
      return TCL_ERROR;
   }
   if (Tcl_GetIndexFromObj(interp, objv[1], (const char **)subCmds, "option",
		0, &idx) != TCL_OK)
      return TCL_ERROR;
   if (objc != least[idx] &&
		!((idx == AddIdx || idx == MoveIdx) && objc == 6) &&
		!(idx == AddIdx && objc == 7)) {
      Tcl_WrongNumArgs(interp, 2, objv, usage[idx]);
      return TCL_ERROR;
   }

   switch (idx) {
      case ListIdx:
	 list = Tcl_NewListObj(0, NULL);
	 for (live = livescopes; live != NULL; live = next) {
	    next = live->next;
	    if (for_each_scope(is_scope, live->scope) == NULL)
	       free_live(live->scope);		/* It was deleted */
	 }
	 for_each_scope(list_scope, list);
	 Tcl_SetObjResult(interp, list);
	 return TCL_OK;

      case NewIdx:
	 if (Tcl_GetIntFromObj(interp, objv[3], &width) != TCL_OK ||
		Tcl_GetIntFromObj(interp, objv[4], &height) != TCL_OK)
	    return TCL_ERROR;
	 if (width < 1 || height < 1 || width > 16000 || height > 16000) {
	    Tcl_SetResult(interp, "The size must be from 1 to 16000", NULL);
	    return TCL_ERROR;
	 }
	 scope = new_scope(Tcl_GetString(objv[2]), width, height);
	 list = Tcl_NewListObj(0, NULL);
	 Tcl_ListObjAppendElement(NULL, list, Tcl_NewHandleObj(scope));
	 Tcl_ListObjAppendElement(NULL, list, Tcl_NewStringObj(scope->name, -1));
	 Tcl_SetObjResult(interp, list);
	 return TCL_OK;

      case BatchIdx:
	 batch++;
	 width = Tcl_EvalObjEx(interp, objv[2], 0);
	 if (--batch == 0 && batched != NULL) {
	    scope = batched;
	    batched = NULL;
	    list = Tcl_GetObjResult(interp);	/* This may run Tcl commands */
	    Tcl_IncrRefCount(list);
	    incr_changes(scope);
	    if (width == TCL_OK) Tcl_SetObjResult(interp, list);
	    Tcl_DecrRefCount(list);
	 }
	 return width;

      case CircuitIdx:
	 Tcl_SetObjResult(interp, Tcl_NewBooleanObj(has_circuit()));
	 return TCL_OK;

      case UpdateIdx:
	 drawarea(NULL, NULL, NULL);
	 return TCL_OK;

      case AddIdx:
	 if (get_scope(interp, objv[2], &scope) != TCL_OK) return TCL_ERROR;
	 if (GetPositionFromList(interp, objv[4], &position) != TCL_OK ||
		(objc >= 6 &&
		Tcl_GetIntFromObj(interp, objv[5], &color) != TCL_OK) ||
		(objc == 7 &&
		Tcl_GetDoubleFromObj(interp, objv[6], &level) != TCL_OK))
	    return TCL_ERROR;
	 if (level < 0.01 || level > 100.0) {
	    Tcl_SetResult(interp, "The scale must be from 0.01 to 100", NULL);
	    return TCL_ERROR;
	 }
	 return add_part(interp, scope, Tcl_GetString(objv[3]), &position,
		color, level);
   }

   if (get_scope(interp, objv[2], &scope) != TCL_OK) return TCL_ERROR;
   switch (idx) {
      case DrawIdx:
	 return draw_scope(interp, scope, objv[3]);

      case BoxIdx:
	 if (Tcl_GetIntFromObj(interp, objv[4], &color) != TCL_OK)
	    return TCL_ERROR;
	 return add_box(interp, scope, objv[3], color);

      case PlaceIdx:
	 return place_scope(interp, scope);

      case HeightIdx:
	 if (Tcl_GetIntFromObj(interp, objv[3], &color) != TCL_OK ||
		Tcl_GetIntFromObj(interp, objv[4], &width) != TCL_OK)
	    return TCL_ERROR;
	 if (trace_height(scope, color, width, &level))
	    Tcl_SetObjResult(interp, Tcl_NewDoubleObj(level));
	 return TCL_OK;

      case DragIdx: case MoveIdx: case RemoveIdx: case SetIdx: case ShowIdx:
	 if (get_part(interp, scope, objv[3], &part) != TCL_OK)
	    return TCL_ERROR;
	 break;

      case FreezeIdx:
      case ThawIdx:
	 done = (idx == FreezeIdx) ? freeze_scope(scope) : thaw_scope(scope);
	 Tcl_SetObjResult(interp, Tcl_NewBooleanObj(done));
	 break;
   }
   switch (idx) {
      case SetIdx: case ShowIdx:
	 return set_part(interp, scope, part, Tcl_GetString(objv[4]), objv[5],
		(idx == SetIdx) ? TRUE : FALSE);

      case RemoveIdx:
	 return remove_part(interp, scope, part);

      case DragIdx:
	 start_drag(scope, part, (*Tcl_GetString(objv[4]) == 'y') ? TRUE : FALSE);
	 break;

      case MoveIdx:
	 if (GetPositionFromList(interp, objv[4], &position) != TCL_OK ||
		(objc == 6 &&
		Tcl_GetIntFromObj(interp, objv[5], &color) != TCL_OK))
	    return TCL_ERROR;
	 part->position = position;
	 if (objc == 6) part->color = color;
	 scope_bounds(scope);
	 scope_changed(scope, TRUE);
	 break;
   }
   return TCL_OK;
}

#endif /* TCL_WRAPPER */
