/*----------------------------------------------------------------------*/
/* rawfile.c --- Read the results of a simulation from an ngspice raw	*/
/*		 file, for the graphs in lib/tcl/graph.tcl		*/
/*									*/
/* Expressions have the form that xschem uses, which is reverse Polish	*/
/* notation, such as "v(a) v(b) - db20()".				*/
/*----------------------------------------------------------------------*/

#ifdef TCL_WRAPPER

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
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
#include "prototypes.h"

#define MAXLINE 4096
#define MAXSTACK 64
#define DEGREES (180.0 / 3.14159265358979323846)

/* A variable of an AC analysis has four columns, of which the first two */
/* are calculated.							*/

enum {MAGNITUDE, PHASE, REAL_PART, IMAG_PART};

typedef struct _rawdata {
   int id;
   char type[80];		/* "tran", "dc", "ac", "op", "noise", ... */
   Boolean is_complex;
   int variables;
   char **name;
   double **real, **imag;	/* Points of each variable */
   int points;			/* Sum of all data sets */
   int sets;
   int *start;			/* First point of each data set */
   Tcl_HashTable table;		/* Column of each name */
   struct _rawdata *next;
} rawdata;

static rawdata *rawlist = NULL;
static int lastid = 0;

/*----------------------------------------------------------------------*/

static void lower_case(char *text)
{
   for (; *text != '\0'; text++) *text = tolower((unsigned char)*text);
}

static double log_10(double value)
{
   return (value > 0.0) ? log10(value) : -35.0;
}

static void add_name(rawdata *raw, char *name, int column)
{
   Tcl_HashEntry *entry;
   int is_new;

   entry = Tcl_CreateHashEntry(&raw->table, name, &is_new);
   if (is_new) Tcl_SetHashValue(entry, (ClientData)(long)column);
}

static void free_raw(rawdata *raw)
{
   int i;

   for (i = 0; i < raw->variables; i++) {
      free(raw->name[i]);
      free(raw->real[i]);
      if (raw->is_complex) free(raw->imag[i]);
   }
   free(raw->name);
   free(raw->real);
   free(raw->imag);
   free(raw->start);
   Tcl_DeleteHashTable(&raw->table);
   free(raw);
}

/*----------------------------------------------------------------------*/
/* Names of the columns in an AC analysis are those that xschem has:	*/
/* "v(out)" is the magnitude, and "ph(out)", "re(out)" and "im(out)" are */
/* the others.								*/
/*----------------------------------------------------------------------*/

static void index_variable(rawdata *raw, int number)
{
   static char *part[] = {"", "ph(", "re(", "im("};
   char *name = raw->name[number], *text;
   int i;

   add_name(raw, name, 4 * number);
   if (!raw->is_complex) return;
   text = (char *)malloc(strlen(name) + 6);
   for (i = PHASE; i <= IMAG_PART; i++) {
      if (!strncmp(name, "v(", 2)) sprintf(text, "%s%s", part[i], name + 2);
      else sprintf(text, "%s%s)", part[i], name);
      add_name(raw, text, 4 * number + i);
   }
   free(text);
}

/*----------------------------------------------------------------------*/
/* Find a column.  Returns -1 if there is none.				*/
/*----------------------------------------------------------------------*/

static int find_column(rawdata *raw, char *name)
{
   static char *form[] = {"%s", "v(%s)", "i(%s)"};
   Tcl_HashEntry *entry = NULL;
   char *lower, *text, *ptr;
   int i;

   if (*name == '\0') return -1;
   lower = strdup(name);
   lower_case(lower);
   for (ptr = lower; *ptr != '\0'; ptr++) if (*ptr == ':') *ptr = '.';
   text = (char *)malloc(strlen(lower) + 4);
   for (i = 0; i < 3 && entry == NULL; i++) {
      sprintf(text, form[i], lower);
      entry = Tcl_FindHashEntry(&raw->table, text);
   }
   if (entry == NULL && !strncmp(lower, "i(v.x", 5)) {
      sprintf(text, "i(%s", lower + 4);
      entry = Tcl_FindHashEntry(&raw->table, text);
   }
   free(text);
   free(lower);
   return (entry == NULL) ? -1 : (int)(long)Tcl_GetHashValue(entry);
}

static double get_value(rawdata *raw, int column, int point)
{
   int number = column / 4;
   double re = raw->real[number][point], im;

   if (!raw->is_complex) return re;
   im = raw->imag[number][point];
   switch (column % 4) {
      case PHASE:
	 return (re == 0.0 && im == 0.0) ? 0.0 : atan2(im, re) * DEGREES;
      case REAL_PART:
	 return re;
      case IMAG_PART:
	 return im;
   }
   if (re == 0.0 && im == 0.0 && number > 0) return 1e-35;	/* for dB */
   return hypot(re, im);
}

/*----------------------------------------------------------------------*/
/* The type of a simulation from its name in the file			*/
/*----------------------------------------------------------------------*/

static void find_type(char *plot, char *wanted, char *type)
{
   static char *known[][2] = {{"transient analysis", "tran"},
	{"dc transfer characteristic", "dc"},
	{"noise spectral density curves", "noise"},
	{"operating point", "op"}, {"integrated noise", "op"},
	{"ac analysis", "ac"}, {"spectrum", "ac"}, {"sp analysis", "ac"},
	{NULL, NULL}};
   char *lower = strdup(plot);
   int i;

   lower_case(lower);
   snprintf(type, 80, "%s", plot);
   for (i = 0; known[i][0] != NULL; i++)
      if (strstr(lower, known[i][0]) != NULL) {
	 strcpy(type, known[i][1]);
	 if (i == 4 && !strcmp(wanted, "noise")) strcpy(type, wanted);
	 break;
      }
   free(lower);
}

/*----------------------------------------------------------------------*/
/* Read the points of one data set.  If the file ends too early, then	*/
/* use what is there.  Returns the number of points.			*/
/*----------------------------------------------------------------------*/

static int read_points(FILE *fp, rawdata *raw, int points, Boolean binary)
{
   int width = raw->variables * (raw->is_complex ? 2 : 1);
   int size = raw->points + points;
   double *row;
   int i, j;

   row = (double *)malloc((width + 1) * sizeof(double));
   for (j = 0; j < raw->variables; j++) {
      raw->real[j] = (double *)realloc(raw->real[j], (size + 1) * sizeof(double));
      if (raw->is_complex)
	 raw->imag[j] = (double *)realloc(raw->imag[j],
			(size + 1) * sizeof(double));
   }
   for (i = 0; i < points; i++) {
      if (binary) {
	 if (fread(row, sizeof(double), width, fp) != (size_t)width) break;
      }
      else {
	 if (fscanf(fp, "%*d") == EOF) break;
	 for (j = 0; j < width; j++) {
	    if (raw->is_complex && (j & 1)) {
	       if (fscanf(fp, " ,%lf", row + j) != 1) break;
	    }
	    else if (fscanf(fp, "%lf", row + j) != 1) break;
	 }
	 if (j < width) break;
      }
      for (j = 0; j < raw->variables; j++) {
	 if (raw->is_complex) {
	    raw->real[j][raw->points + i] = row[2 * j];
	    raw->imag[j][raw->points + i] = row[2 * j + 1];
	 }
	 else
	    raw->real[j][raw->points + i] = row[j];
      }
   }
   free(row);
   return i;
}

static void add_set(rawdata *raw, int start)
{
   raw->start = (int *)realloc(raw->start, (raw->sets + 2) * sizeof(int));
   raw->start[raw->sets++] = start;
   raw->start[raw->sets] = raw->points;
}

/*----------------------------------------------------------------------*/
/* Read a file.  It can have the results of several simulations.  Use	*/
/* those of the given type, or of the first type if it is empty.  Returns */
/* NULL if there are none, and the reason in "error".			*/
/*----------------------------------------------------------------------*/

static rawdata *read_raw(char *filename, char *wanted, char **error)
{
   FILE *fp;
   rawdata *raw;
   char line[MAXLINE], word[MAXLINE], type[80], first[80], *end;
   char **name = NULL;
   int variables = 0, points = 0, i, start, width;
   long size, left;
   Boolean is_complex = FALSE, binary, use;

   if ((fp = fopen(filename, "rb")) == NULL) {
      *error = "The file can't be read";
      return NULL;
   }
   fseek(fp, 0L, SEEK_END);
   size = ftell(fp);
   rewind(fp);

   raw = (rawdata *)malloc(sizeof(rawdata));
   memset(raw, 0, sizeof(rawdata));
   Tcl_InitHashTable(&raw->table, TCL_STRING_KEYS);
   raw->start = (int *)malloc(sizeof(int));
   raw->start[0] = 0;
   snprintf(first, 80, "%s", wanted);
   *type = '\0';
   *error = "There are no results in the file";

   while (fgets(line, MAXLINE, fp) != NULL) {
      for (end = line + strlen(line); end > line && isspace((unsigned char)end[-1]); )
	 *--end = '\0';
      if (!strncmp(line, "Plotname:", 9)) {
	 for (end = line + 9; isspace((unsigned char)*end); end++);
	 find_type(end, wanted, type);
	 is_complex = !strcmp(type, "ac") ? TRUE : FALSE;
      }
      else if (!strncmp(line, "Flags:", 6))
	 is_complex = (strstr(line, "complex") != NULL) ? TRUE : FALSE;
      else if (!strncmp(line, "No. Variables:", 14))
	 variables = atoi(line + 14);
      else if (!strncmp(line, "No. Points:", 11))
	 points = atoi(line + 11);
      else if (!strncmp(line, "Variables:", 10)) {
	 if (variables < 1 || variables > size) break;
	 name = (char **)malloc(variables * sizeof(char *));
	 for (i = 0; i < variables; i++) {
	    if (fgets(line, MAXLINE, fp) == NULL ||
			sscanf(line, "%*d %s", word) != 1) break;
	    lower_case(word);
	    for (end = word; *end != '\0'; end++) if (*end == ':') *end = '.';
	    name[i] = strdup(word);
	 }
	 if (i < variables) {
	    *error = "The file is damaged";
	    while (i > 0) free(name[--i]);
	    free(name);
	    name = NULL;
	    break;
	 }
      }
      else if (!strcmp(line, "Binary:") || !strcmp(line, "Values:")) {
	 if (name == NULL) break;
	 binary = (*line == 'B') ? TRUE : FALSE;
	 left = size - ftell(fp);
	 width = variables * (is_complex ? 2 : 1);

	 /* While ngspice is writing the file, the number is 0 */

	 if (binary && (points <= 0 || points > left / (long)sizeof(double) / width))
	    points = left / (long)sizeof(double) / width;
	 if (!binary && points > left / 2 / width) points = left / 2 / width;
	 points = max(0, points);

	 if (*first == '\0') strcpy(first, type);
	 use = !strcmp(type, first) ? TRUE : FALSE;

	 /* ngspice writes its constants if there was no simulation */

	 if (!strncasecmp(type, "constant", 8)) {
	    use = FALSE;
	    if (!strcmp(first, type)) *first = '\0';
	 }

	 /* All data sets must have the same variables */

	 if (use && raw->name != NULL && (raw->variables != variables ||
			raw->is_complex != is_complex)) use = FALSE;
	 if (use && raw->name == NULL) {
	    raw->name = name;
	    raw->variables = variables;
	    raw->is_complex = is_complex;
	    raw->real = (double **)malloc(variables * sizeof(double *));
	    raw->imag = (double **)malloc(variables * sizeof(double *));
	    for (i = 0; i < variables; i++) {
	       raw->real[i] = (double *)malloc(sizeof(double));
	       raw->imag[i] = is_complex ? (double *)malloc(sizeof(double)) : NULL;
	       index_variable(raw, i);
	    }
	 }
	 else {
	    for (i = 0; i < variables; i++) free(name[i]);
	    free(name);
	 }
	 name = NULL;

	 if (use) {
	    start = raw->points;
	    raw->points += read_points(fp, raw, points, binary);
	    if (raw->points > start) add_set(raw, start);
	 }
	 else if (binary)
	    fseek(fp, (long)points * width * sizeof(double), SEEK_CUR);
	 is_complex = FALSE;
	 points = 0;
      }
   }
   fclose(fp);
   if (name != NULL) {
      for (i = 0; i < variables; i++) free(name[i]);
      free(name);
   }
   if (raw->sets == 0) {
      free_raw(raw);
      return NULL;
   }
   strcpy(raw->type, first);

   /* Several operating points are the same as a DC sweep */

   if (!strcmp(raw->type, "op") && raw->points > 1) {
      strcpy(raw->type, "dc");
      if (raw->sets == raw->points) {
	 raw->sets = 0;
	 add_set(raw, 0);
      }
   }

   /* A DC sweep with two sources has the values of the first one again	*/
   /* for each value of the second one.					*/

   else if (!strcmp(raw->type, "dc")) {
      int *old = raw->start, sets = raw->sets, j;
      double *sweep = raw->real[0];

      raw->start = (int *)malloc(sizeof(int));
      raw->sets = 0;
      for (i = 0; i < sets; i++) {
	 start = old[i];
	 add_set(raw, start);
	 for (j = start + 2; j < old[i + 1]; j++)
	    if (sweep[j] == sweep[start] && j - raw->start[raw->sets - 1] > 1)
	       add_set(raw, j);
      }
      free(old);
   }
   raw->id = ++lastid;
   raw->next = rawlist;
   rawlist = raw;
   return raw;
}

/*----------------------------------------------------------------------*/
/* Expressions								*/
/*----------------------------------------------------------------------*/

/* A number, which may have a unit as in SPICE */

static Boolean get_number(char *text, double *value)
{
   static char unit[] = "tgkmunpfa";
   static double factor[] = {1e12, 1e9, 1e3, 1e-3, 1e-6, 1e-9, 1e-12, 1e-15,
	1e-18};
   char *end, *found;

   *value = strtod(text, &end);
   if (end == text) return FALSE;
   if (!strncasecmp(end, "meg", 3) || *end == 'M') *value *= 1e6;
   else if (*end != '\0' && (found = strchr(unit, tolower(*end))) != NULL)
      *value *= factor[found - unit];
   return TRUE;
}

static double function_1(int op, double x)
{
   switch (op) {
      case 0: return sin(x);
      case 1: return cos(x);
      case 2: return tan(x);
      case 3: return asin(x);
      case 4: return acos(x);
      case 5: return atan(x);
      case 6: return sinh(x);
      case 7: return cosh(x);
      case 8: return tanh(x);
      case 9: return asinh(x);
      case 10: return acosh(x);
      case 11: return atanh(x);
      case 12: return exp(x);
      case 13: return (x > 0.0) ? log(x) : -80.6;
      case 14: return log_10(x);
      case 15: return 20.0 * log_10(x);
      case 16: return fabs(x);
      case 17: return (x > 0.0) ? 1.0 : (x < 0.0) ? -1.0 : 0.0;
      case 18: return sqrt(x);
   }
   return x;
}

static double function_2(int op, double x, double y)
{
   switch (op) {
      case 0: return x + y;
      case 1: return x - y;
      case 2: return x * y;
      case 3: return pow(x, y);
      case 4: return x == y;
      case 5: return x != y;
      case 6: return x > y;
      case 7: return x < y;
      case 8: return x >= y;
      case 9: return x <= y;
      case 10: return max(x, y);
      case 11: return min(x, y);
      case 12: return x * cos(y / DEGREES);
      case 13: return x * sin(y / DEGREES);
   }
   return x;
}

/* Functions that need the other points, too.  "x" is the variable on the */
/* horizontal axis.							*/

enum {AVG, INTEG, DERIV, DERIV0, PREV, CPH};

static void function_all(int op, double *y, double *x, int number)
{
   double sum = 0.0, last = y[0], value, step;
   int i;

   if (op != PREV && op != AVG && op != CPH) y[0] = 0.0;
   for (i = 1; i < number; i++) {
      value = y[i];
      step = x[i] - x[i - 1];
      switch (op) {
	 case AVG: case INTEG:
	    sum += step * (last + value) * 0.5;
	    if (op == INTEG) y[i] = sum;
	    else y[i] = (x[i] != x[0]) ? sum / (x[i] - x[0]) : y[i - 1];
	    break;
	 case DERIV: case DERIV0:
	    y[i] = (step != 0.0) ? (value - last) / step : y[i - 1];
	    break;
	 case PREV:
	    y[i] = last;
	    break;
	 case CPH:
	    y[i] = value - 360.0 * floor((value - y[i - 1]) / 360.0 + 0.5);
	    break;
      }
      last = value;
   }
   if (op == DERIV || op == DERIV0) if (number > 1) y[0] = y[1];
}

/* The value before some time, or the average over that time */

static void function_window(Boolean average, double *y, double *x, double window,
	int number)
{
   double *old = (double *)malloc(number * sizeof(double));
   double sum = 0.0, last = y[0], value;
   int i, j = 0;

   for (i = 0; i < number; i++) {
      value = y[i];
      if (average && i > 0) sum += (x[i] - x[i - 1]) * (last + value) * 0.5;
      last = value;
      old[i] = average ? sum : value;
      if (average) {
	 while (j < i && x[i] - x[j] > window) j++;
	 y[i] = (window != 0.0) ? (sum - old[j]) / window : value;
      }
      else {
	 while (j < i && fabs(x[i] - x[j + 1]) >= window) j++;
	 y[i] = old[j];
      }
   }
   free(old);
}

/*----------------------------------------------------------------------*/
/* Calculate an expression for some points.  Returns the values, or NULL */
/* with the reason in "interp".						*/
/*----------------------------------------------------------------------*/

static double *evaluate(Tcl_Interp *interp, rawdata *raw, char *expr, int sweep,
	int start, int number)
{
   static char *one[] = {"sin()", "cos()", "tan()", "asin()", "acos()", "atan()",
	"sinh()", "cosh()", "tanh()", "asinh()", "acosh()", "atanh()", "exp()",
	"ln()", "log10()", "db20()", "abs()", "sgn()", "sqrt()", NULL};
   static char *two[] = {"+", "-", "*", "**", "==", "!=", ">", "<", ">=", "<=",
	"max()", "min()", "re()", "im()", NULL};
   static char *all[] = {"avg()", "integ()", "deriv()", "deriv0()", "prev()",
	"cph()", NULL};
   double *stack[MAXSTACK], *x, *y, *z, value;
   char *copy = strdup(expr), *word, *next = copy;
   int depth = 0, i, op, column;
   char *error = NULL;

   while (error == NULL) {
      next += strspn(next, " \t\n");
      if (*next == '\0') break;
      word = next;
      next += strcspn(next, " \t\n");
      if (*next != '\0') *next++ = '\0';

      for (op = 0; one[op] != NULL && strcmp(word, one[op]); op++);
      if (one[op] != NULL) {
	 if (depth < 1) {error = "Not enough values before"; break;}
	 y = stack[depth - 1];
	 for (i = 0; i < number; i++) y[i] = function_1(op, y[i]);
	 continue;
      }
      for (op = 0; two[op] != NULL && strcmp(word, two[op]); op++);
      if (two[op] != NULL) {
	 if (depth < 2) {error = "Not enough values before"; break;}
	 y = stack[depth - 2];
	 z = stack[--depth];
	 for (i = 0; i < number; i++) y[i] = function_2(op, y[i], z[i]);
	 free(z);
	 continue;
      }
      for (op = 0; all[op] != NULL && strcmp(word, all[op]); op++);
      if (all[op] != NULL) {
	 if (depth < 1) {error = "Not enough values before"; break;}
	 x = (double *)malloc((number + 1) * sizeof(double));
	 for (i = 0; i < number; i++)
	    x[i] = get_value(raw, (op == DERIV0) ? 0 : sweep, start + i);
	 if (number > 0) function_all(op, stack[depth - 1], x, number);
	 free(x);
	 continue;
      }
      if (!strcmp(word, "/")) {
	 if (depth < 2) {error = "Not enough values before"; break;}
	 y = stack[depth - 2];
	 z = stack[--depth];
	 for (i = 0; i < number; i++) {
	    if (z[i] != 0.0) y[i] /= z[i];
	    else if (y[i] != 0.0 && i > 0) y[i] = y[i - 1];
	    else y[i] = 0.0;
	 }
	 free(z);
	 continue;
      }
      if (!strcmp(word, "del()") || !strcmp(word, "ravg()")) {
	 if (depth < 2) {error = "Not enough values before"; break;}
	 z = stack[--depth];
	 value = (number > 0) ? z[0] : 0.0;
	 free(z);
	 x = (double *)malloc((number + 1) * sizeof(double));
	 for (i = 0; i < number; i++) x[i] = get_value(raw, sweep, start + i);
	 if (number > 0)
	    function_window((*word == 'r') ? TRUE : FALSE, stack[depth - 1], x,
			value, number);
	 free(x);
	 continue;
      }
      if (!strcmp(word, "?")) {			/* X condition Y ? */
	 if (depth < 3) {error = "Not enough values before"; break;}
	 y = stack[depth - 3];
	 for (i = 0; i < number; i++)
	    if (stack[depth - 2][i] == 0.0) y[i] = stack[depth - 1][i];
	 free(stack[--depth]);
	 free(stack[--depth]);
	 continue;
      }
      if (!strcmp(word, "exch()")) {
	 if (depth < 2) {error = "Not enough values before"; break;}
	 y = stack[depth - 1];
	 stack[depth - 1] = stack[depth - 2];
	 stack[depth - 2] = y;
	 continue;
      }

      /* The rest are values */

      if (depth == MAXSTACK) {error = "Too many values before"; break;}
      y = (double *)malloc((number + 1) * sizeof(double));
      stack[depth++] = y;
      if (!strcmp(word, "dup()")) {
	 if (depth < 2) {error = "Not enough values before"; break;}
	 memcpy(y, stack[depth - 2], number * sizeof(double));
      }
      else if (!strcmp(word, "idx()"))
	 for (i = 0; i < number; i++) y[i] = start + i;
      else if ((column = find_column(raw, word)) >= 0)
	 for (i = 0; i < number; i++) y[i] = get_value(raw, column, start + i);
      else if (get_number(word, &value))
	 for (i = 0; i < number; i++) y[i] = value;
      else
	 error = "There are no results for";
   }
   if (error != NULL)
      Tcl_SetObjResult(interp, Tcl_ObjPrintf("%s \"%s\"", error, word));
   else if (depth == 0) {
      error = expr;
      Tcl_SetResult(interp, "The expression is empty", NULL);
   }
   free(copy);
   while (depth > ((error == NULL) ? 1 : 0)) free(stack[--depth]);
   return (error == NULL) ? stack[0] : NULL;
}

/*----------------------------------------------------------------------*/
/* What to look at							*/
/*----------------------------------------------------------------------*/

typedef struct {
   rawdata *raw;
   int sweep;			/* Column on the horizontal axis */
   int set;			/* Number of a data set, or -1 for all */
   double x1, x2;		/* Left and right end of the axis */
   Boolean logx;
} view;

static double get_x(view *v, int point)
{
   double x = get_value(v->raw, v->sweep, point);
   return v->logx ? log_10(x) : x;
}

/* Find the next points of a data set, from "*first" on, which are in the */
/* view, with one more at each end.  Returns the number of them.	*/

static int next_run(view *v, int set, int *first)
{
   double low = min(v->x1, v->x2), high = max(v->x1, v->x2);
   int begin = v->raw->start[set], end = v->raw->start[set + 1], i, count = 0;
   double x, before, after;

   for (i = max(begin, *first); i < end; i++) {
      x = get_x(v, i);
      before = (i > begin) ? get_x(v, i - 1) : x;
      after = (i < end - 1) ? get_x(v, i + 1) : x;
      if (max(max(before, x), after) >= low && min(min(before, x), after) <= high) {
	 if (count++ == 0) *first = i;
      }
      else if (count > 0) break;
   }
   return count;
}

/*----------------------------------------------------------------------*/
/* Pieces of a trace:  a list of the number of the data set and a list	*/
/* {t value t value ...}, where t is from 0 (left) to 1 (right).  If there */
/* are more points than can be seen, then only use the first, last,	*/
/* highest and lowest one in each of the "columns" of the drawing.	*/
/*----------------------------------------------------------------------*/

static void add_pair(Tcl_Obj *list, double t, double value)
{
   Tcl_ListObjAppendElement(NULL, list, Tcl_NewDoubleObj(t));
   Tcl_ListObjAppendElement(NULL, list, Tcl_NewDoubleObj(value));
}

static void end_piece(Tcl_Obj *result, int set, Tcl_Obj **piece)
{
   Tcl_Size length = 0;
   Tcl_Obj *entry;

   if (*piece == NULL) return;
   Tcl_ListObjLength(NULL, *piece, &length);
   if (length > 2) {
      entry = Tcl_NewListObj(0, NULL);
      Tcl_ListObjAppendElement(NULL, entry, Tcl_NewIntObj(set));
      Tcl_ListObjAppendElement(NULL, entry, *piece);
      Tcl_ListObjAppendElement(NULL, result, entry);
   }
   else {
      Tcl_IncrRefCount(*piece);
      Tcl_DecrRefCount(*piece);
   }
   *piece = NULL;
}

typedef struct {
   int column, count;
   double t[4], value[4];	/* first, lowest, highest, last */
} group;

static void end_group(Tcl_Obj *piece, group *g)
{
   int low = (g->t[1] <= g->t[2]) ? 1 : 2;

   if (g->count > 0) add_pair(piece, g->t[0], g->value[0]);
   if (g->count > 2) {
      add_pair(piece, g->t[low], g->value[low]);
      add_pair(piece, g->t[3 - low], g->value[3 - low]);
   }
   if (g->count > 1) add_pair(piece, g->t[3], g->value[3]);
   g->count = 0;
}

static void add_to_group(Tcl_Obj *piece, group *g, int columns, double t,
	double value)
{
   int i, column = (int)floor(t * columns);

   if (g->count > 0 && column != g->column) end_group(piece, g);
   if (g->count++ == 0) {
      g->column = column;
      for (i = 0; i < 4; i++) {
	 g->t[i] = t;
	 g->value[i] = value;
      }
   }
   for (i = 1; i < 4; i++)
      if (i == 3 || (i == 1 && value < g->value[1]) ||
		(i == 2 && value > g->value[2])) {
	 g->t[i] = t;
	 g->value[i] = value;
      }
}

static Tcl_Obj *get_trace(Tcl_Interp *interp, view *v, char *expr, Boolean logy,
	int columns)
{
   Tcl_Obj *result = Tcl_NewListObj(0, NULL), *piece = NULL;
   int set, first, number, i;
   double *y, t, last_t, value, last_value, from, to;
   group g;

   g.count = 0;
   for (set = 0; set < v->raw->sets; set++) {
      if (v->set >= 0 && set != v->set) continue;
      for (first = 0; (number = next_run(v, set, &first)) > 0; first += number) {
	 y = evaluate(interp, v->raw, expr, v->sweep, first, number);
	 if (y == NULL) {
	    Tcl_IncrRefCount(result);
	    Tcl_DecrRefCount(result);
	    return NULL;
	 }
	 last_t = last_value = 0.0;
	 for (i = 0; i < number; i++) {
	    t = (get_x(v, first + i) - v->x1) / (v->x2 - v->x1);
	    value = logy ? log_10(y[i]) : y[i];
	    if (!isfinite(value) || !isfinite(t)) {
	       if (piece != NULL) end_group(piece, &g);
	       end_piece(result, set, &piece);
	       last_t = NAN;
	       continue;
	    }
	    if (i > 0 && isfinite(last_t)) {

	       /* The part of this line that is between 0 and 1 */

	       from = 0.0;
	       to = 1.0;
	       if (t != last_t) {
		  double a = (0.0 - last_t) / (t - last_t);
		  double b = (1.0 - last_t) / (t - last_t);
		  from = max(from, min(a, b));
		  to = min(to, max(a, b));
	       }
	       else if (t < 0.0 || t > 1.0) to = -1.0;
	       if (from <= to) {
		  if (piece == NULL || from > 0.0) {
		     if (piece != NULL) end_group(piece, &g);
		     end_piece(result, set, &piece);
		     piece = Tcl_NewListObj(0, NULL);
		     add_to_group(piece, &g, columns, last_t + from * (t - last_t),
				last_value + from * (value - last_value));
		  }
		  add_to_group(piece, &g, columns, last_t + to * (t - last_t),
				last_value + to * (value - last_value));
	       }
	       if ((from > to || to < 1.0) && piece != NULL) {
		  end_group(piece, &g);
		  end_piece(result, set, &piece);
	       }
	    }
	    last_t = t;
	    last_value = value;
	 }
	 if (piece != NULL) end_group(piece, &g);
	 end_piece(result, set, &piece);
	 free(y);
      }
   }
   return result;
}

/*----------------------------------------------------------------------*/
/* The value of an expression at a position on the axis.  The result is */
/* empty if there is none.						*/
/*----------------------------------------------------------------------*/

static int value_at(Tcl_Interp *interp, view *v, char *expr, double where)
{
   int set, first, number, i;
   double *y, x, last;

   Tcl_ResetResult(interp);
   for (set = 0; set < v->raw->sets; set++) {
      if (v->set >= 0 && set != v->set) continue;
      for (first = 0; (number = next_run(v, set, &first)) > 0; first += number) {
	 y = evaluate(interp, v->raw, expr, v->sweep, first, number);
	 if (y == NULL) return TCL_ERROR;
	 last = get_x(v, first);
	 for (i = 0; i < number; i++) {
	    x = get_x(v, first + i);
	    if ((x == where || (last - where) * (x - where) < 0.0) &&
			(i > 0 || x == where)) {
	       if (x != where)
		  y[i] = y[i - 1] + (y[i] - y[i - 1]) * (where - last) / (x - last);
	       Tcl_SetObjResult(interp, Tcl_NewDoubleObj(y[i]));
	       free(y);
	       return TCL_OK;
	    }
	    last = x;
	 }
	 free(y);
      }
   }
   return TCL_OK;
}

/*----------------------------------------------------------------------*/
/* The lowest and highest value of an expression, or an empty list	*/
/*----------------------------------------------------------------------*/

static int get_range(Tcl_Interp *interp, view *v, char *expr)
{
   int set, first, number, i;
   double *y, low = 0.0, high = 0.0;
   Boolean found = FALSE;
   Tcl_Obj *list;

   for (set = 0; set < v->raw->sets; set++) {
      if (v->set >= 0 && set != v->set) continue;
      for (first = 0; (number = next_run(v, set, &first)) > 0; first += number) {
	 y = evaluate(interp, v->raw, expr, v->sweep, first, number);
	 if (y == NULL) return TCL_ERROR;
	 for (i = 0; i < number; i++) {
	    if (!isfinite(y[i])) continue;
	    low = found ? min(low, y[i]) : y[i];
	    high = found ? max(high, y[i]) : y[i];
	    found = TRUE;
	 }
	 free(y);
      }
   }
   list = Tcl_NewListObj(0, NULL);
   if (found) add_pair(list, low, high);
   Tcl_SetObjResult(interp, list);
   return TCL_OK;
}

/*----------------------------------------------------------------------*/
/* The values of a bus:  a list of {from to text}.  Each bit is 0 below	*/
/* "low", 1 above "high", and "X" in between.				*/
/*----------------------------------------------------------------------*/

static int get_bus(Tcl_Interp *interp, view *v, Tcl_Obj *names, double low,
	double high)
{
   Tcl_Obj **name, *result = Tcl_NewListObj(0, NULL), *entry;
   Tcl_Size bits;
   int *column, digits, set, first, number, i, j, digit;
   char *text, *last;
   double t, from = 0.0, value;
   Boolean unknown;

   if (Tcl_ListObjGetElements(interp, names, &bits, &name) != TCL_OK)
      return TCL_ERROR;
   column = (int *)malloc((bits + 1) * sizeof(int));
   for (i = 0; i < bits; i++)
      column[i] = find_column(v->raw, Tcl_GetString(name[i]));
   digits = (bits + 3) / 4;
   text = (char *)malloc(digits + 1);
   last = (char *)malloc(digits + 1);
   text[digits] = last[digits] = '\0';

   for (set = 0; set < v->raw->sets; set++) {
      if (v->set >= 0 && set != v->set) continue;
      for (first = 0; (number = next_run(v, set, &first)) > 0; first += number) {
	 for (i = 0; i <= number; i++) {
	    t = (get_x(v, first + min(i, number - 1)) - v->x1) / (v->x2 - v->x1);
	    t = min(1.0, max(0.0, t));
	    if (i < number) {
	       digit = 0;
	       unknown = FALSE;
	       for (j = 0; j < bits; j++) {
		  value = (column[j] < 0) ? (low + high) / 2 :
				get_value(v->raw, column[j], first + i);
		  digit = 2 * digit + ((value >= high) ? 1 : 0);
		  if (value > low && value < high) unknown = TRUE;
		  if ((bits - j) % 4 == 1) {
		     text[digits - (bits - j + 3) / 4] = unknown ? 'X' :
				"0123456789ABCDEF"[digit];
		     digit = 0;
		     unknown = FALSE;
		  }
	       }
	    }
	    if (i > 0 && (i == number || strcmp(text, last))) {
	       if (t > from) {
		  entry = Tcl_NewListObj(0, NULL);
		  add_pair(entry, from, t);
		  Tcl_ListObjAppendElement(NULL, entry, Tcl_NewStringObj(last, -1));
		  Tcl_ListObjAppendElement(NULL, result, entry);
	       }
	       from = t;
	    }
	    if (i == 0) from = t;
	    strcpy(last, text);
	 }
      }
   }
   free(column);
   free(text);
   free(last);
   Tcl_SetObjResult(interp, result);
   return TCL_OK;
}

/*----------------------------------------------------------------------*/
/* Add a variable that is calculated from the others, or replace one	*/
/*----------------------------------------------------------------------*/

static int add_variable(Tcl_Interp *interp, rawdata *raw, char *name, char *expr,
	int sweep)
{
   double *values, *y;
   char *lower;
   int set, i, first, column;

   values = (double *)malloc((raw->points + 1) * sizeof(double));
   for (set = 0; set < raw->sets; set++) {
      first = raw->start[set];
      y = evaluate(interp, raw, expr, sweep, first, raw->start[set + 1] - first);
      if (y == NULL) {
	 free(values);
	 return TCL_ERROR;
      }
      memcpy(values + first, y, (raw->start[set + 1] - first) * sizeof(double));
      free(y);
   }

   /* The magnitude would be positive, so refer to the real part */

   lower = strdup(name);
   lower_case(lower);
   column = find_column(raw, lower);
   if (column >= 4) {
      i = column / 4;
      free(raw->real[i]);
      free(lower);
   }
   else {
      i = raw->variables++;
      raw->name = (char **)realloc(raw->name, raw->variables * sizeof(char *));
      raw->real = (double **)realloc(raw->real, raw->variables * sizeof(double *));
      raw->imag = (double **)realloc(raw->imag, raw->variables * sizeof(double *));
      raw->name[i] = lower;
      raw->imag[i] = raw->is_complex ? (double *)malloc((raw->points + 1) *
		sizeof(double)) : NULL;
      add_name(raw, lower, 4 * i + (raw->is_complex ? REAL_PART : 0));
   }
   raw->real[i] = values;
   for (first = 0; first < raw->points && raw->is_complex; first++)
      raw->imag[i][first] = 0.0;
   return TCL_OK;
}

/*----------------------------------------------------------------------*/
/* The Tcl command "xcircuit::rawfile".  A view is a list of the name on */
/* the horizontal axis (empty for the usual one), the number of the data */
/* set (-1 for all), the ends of the axis, and if it is logarithmic.  In */
/* that case the ends are exponents.					*/
/*----------------------------------------------------------------------*/

static int get_view(Tcl_Interp *interp, rawdata *raw, Tcl_Obj *obj, view *v)
{
   Tcl_Obj **item;
   Tcl_Size number;
   char *name;
   int logx;

   if (Tcl_ListObjGetElements(interp, obj, &number, &item) != TCL_OK)
      return TCL_ERROR;
   if (number != 5) {
      Tcl_SetResult(interp, "A view is {sweep set x1 x2 log}", NULL);
      return TCL_ERROR;
   }
   v->raw = raw;
   name = Tcl_GetString(item[0]);
   v->sweep = (*name == '\0') ? 0 : max(0, find_column(raw, name));
   if (Tcl_GetIntFromObj(interp, item[1], &v->set) != TCL_OK ||
	Tcl_GetDoubleFromObj(interp, item[2], &v->x1) != TCL_OK ||
	Tcl_GetDoubleFromObj(interp, item[3], &v->x2) != TCL_OK ||
	Tcl_GetBooleanFromObj(interp, item[4], &logx) != TCL_OK)
      return TCL_ERROR;
   v->logx = logx ? TRUE : FALSE;
   if (v->x1 == v->x2) {
      Tcl_SetResult(interp, "The horizontal axis has no length", NULL);
      return TCL_ERROR;
   }
   return TCL_OK;
}

int xctcl_rawfile(ClientData clientData, Tcl_Interp *interp,
	int objc, Tcl_Obj *const objv[])
{
   static char *subCmds[] = {"add", "bus", "free", "info", "range", "read",
	"trace", "value", NULL};
   enum SubIdx {AddIdx, BusIdx, FreeIdx, InfoIdx, RangeIdx, ReadIdx, TraceIdx,
	ValueIdx};
   static int least[] = {5, 7, 3, 3, 5, 3, 7, 6};
   static char *usage[] = {"id name expression", "id view names low high", "id",
	"id", "id view expression", "file ?type?",
	"id view expression log_y columns", "id view expression x"};
   int idx, id, i, columns, logy;
   rawdata *raw, **link;
   char *error;
   double low, high;
   view v;
   Tcl_Obj *list, *names;
   UNUSED(clientData);

   if (objc < 2) {
      Tcl_WrongNumArgs(interp, 1, objv, "option ?arg ...?");
      return TCL_ERROR;
   }
   if (Tcl_GetIndexFromObj(interp, objv[1], (const char **)subCmds, "option",
		0, &idx) != TCL_OK)
      return TCL_ERROR;
   if (objc != least[idx] && !(idx == ReadIdx && objc == 4)) {
      Tcl_WrongNumArgs(interp, 2, objv, usage[idx]);
      return TCL_ERROR;
   }

   if (idx == ReadIdx) {
      raw = read_raw(Tcl_GetString(objv[2]),
		(objc == 4) ? Tcl_GetString(objv[3]) : "", &error);
      if (raw == NULL) {
	 Tcl_SetResult(interp, error, NULL);
	 return TCL_ERROR;
      }
      Tcl_SetObjResult(interp, Tcl_NewIntObj(raw->id));
      return TCL_OK;
   }

   if (Tcl_GetIntFromObj(interp, objv[2], &id) != TCL_OK) return TCL_ERROR;
   for (link = &rawlist; *link != NULL; link = &(*link)->next)
      if ((*link)->id == id) break;
   if ((raw = *link) == NULL) {
      Tcl_SetResult(interp, "The file is not loaded", NULL);
      return TCL_ERROR;
   }

   switch (idx) {
      case FreeIdx:
	 *link = raw->next;
	 free_raw(raw);
	 return TCL_OK;

      case InfoIdx:			/* type, points, data sets, names */
	 list = Tcl_NewListObj(0, NULL);
	 Tcl_ListObjAppendElement(NULL, list, Tcl_NewStringObj(raw->type, -1));
	 Tcl_ListObjAppendElement(NULL, list, Tcl_NewIntObj(raw->points));
	 Tcl_ListObjAppendElement(NULL, list, Tcl_NewIntObj(raw->sets));
	 names = Tcl_NewListObj(0, NULL);
	 for (i = 0; i < raw->variables; i++)
	    Tcl_ListObjAppendElement(NULL, names,
			Tcl_NewStringObj(raw->name[i], -1));
	 Tcl_ListObjAppendElement(NULL, list, names);
	 Tcl_SetObjResult(interp, list);
	 return TCL_OK;

      case AddIdx:
	 return add_variable(interp, raw, Tcl_GetString(objv[3]),
			Tcl_GetString(objv[4]), 0);
   }

   if (get_view(interp, raw, objv[3], &v) != TCL_OK) return TCL_ERROR;
   switch (idx) {
      case TraceIdx:
	 if (Tcl_GetBooleanFromObj(interp, objv[5], &logy) != TCL_OK ||
		Tcl_GetIntFromObj(interp, objv[6], &columns) != TCL_OK)
	    return TCL_ERROR;
	 list = get_trace(interp, &v, Tcl_GetString(objv[4]),
		logy ? TRUE : FALSE, max(1, columns));
	 if (list == NULL) return TCL_ERROR;
	 Tcl_SetObjResult(interp, list);
	 break;

      case ValueIdx:
	 if (Tcl_GetDoubleFromObj(interp, objv[5], &low) != TCL_OK)
	    return TCL_ERROR;
	 return value_at(interp, &v, Tcl_GetString(objv[4]), low);

      case RangeIdx:
	 return get_range(interp, &v, Tcl_GetString(objv[4]));

      case BusIdx:
	 if (Tcl_GetDoubleFromObj(interp, objv[5], &low) != TCL_OK ||
		Tcl_GetDoubleFromObj(interp, objv[6], &high) != TCL_OK)
	    return TCL_ERROR;
	 return get_bus(interp, &v, objv[4], low, high);
   }
   return TCL_OK;
}

#endif /* TCL_WRAPPER */
