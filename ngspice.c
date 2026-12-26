/*----------------------------------------------------------------------*/
/* ngspice.c --- Handling of background ngspice process.		*/
/* Copyright (c) 2004  Tim Edwards, MultiGiG, Inc.			*/
/* These routines work only if ngspice is on the system.		*/
/*									*/
/* ngspice runs as a separate process, with a pipe in each direction.	*/
/* The output from ngspice is read by the event loop as it arrives, so	*/
/* xcircuit never has to wait for a simulation, and ngspice never has	*/
/* to wait for xcircuit to make room in the pipe.			*/
/*									*/
/* Every command is followed by an "echo" command with a number.  When	*/
/* the number comes back, the command is done.  The prompt can't be	*/
/* used for this:  ngspice does not write one until it has read the	*/
/* first command, and it can be anywhere in the output.			*/
/*----------------------------------------------------------------------*/

/* #define SPICE_DEBUG */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _MSC_VER
#include <unistd.h>
#endif
#include <time.h>
#ifndef _MSC_VER
#include <sys/wait.h>   /* for waitpid() */
#include <sys/time.h>
#include <ctype.h>
#endif
#include <sys/types.h>
#include <signal.h>
#include <fcntl.h>
#include <errno.h>
#ifndef _MSC_VER
#include <poll.h>
#endif

/* This code should be able to run without requiring Tcl-based XCircuit	*/
/* but this has not been worked out, so instead it is just disabled.	*/

#ifdef TCL_WRAPPER

/*----------------------------------------------------------------------*/
/* Local includes							*/
/*----------------------------------------------------------------------*/

#include <tk.h>

#ifndef _MSC_VER
#include <X11/Intrinsic.h>
#include <X11/StringDefs.h>
#endif

#include "colordefs.h"
#include "xcircuit.h"

/*----------------------------------------------------------------------*/
/* Function prototype declarations					*/
/*----------------------------------------------------------------------*/
#include "prototypes.h"

/*------------------------------------------------------------------------*/
/* External Variable definitions                                          */
/*------------------------------------------------------------------------*/

extern char _STR2[STRSIZE], _STR[STRSIZE];
extern Globaldata xobjs;
extern XCWindowData *areawin;
extern Display *dpy;
extern int number_colors;
extern colorindex *colorlist;
extern Cursor appcursors[NUM_CURSORS];
extern Tcl_Interp *xcinterp;

int spice_state;	/* Track state of the simulator */

#define SPICE_INIT 0	/* Initial state; ngspice interpreter is idle.	*/
#define SPICE_BUSY 1	/* Simulation in progress; ngspice is busy.	*/
#define SPICE_READY 2	/* Simulation at break; ngspice is waiting for	*/
			/* "resume".					*/

/* Time limits, in milliseconds */

#define SPICE_TIMEOUT	2000	/* For a command which is not a simulation */
#define BREAK_TIMEOUT	5000	/* For a simulation to be interrupted	*/
#define LOAD_TIMEOUT	10000	/* For reading a netlist		*/

/* What is written by the "echo" command that ends each command */

#define SPICE_MARK	"xcircuit-end"

#ifndef CONST84
#define CONST84
#endif

/*------------------------------------------------------*/
/* Global variable definitions				*/
/*------------------------------------------------------*/

#ifndef _MSC_VER
pid_t spiceproc = -1;	   	/* ngspice process	*/
#else
HANDLE spiceproc = INVALID_HANDLE_VALUE;
#endif

int   pipeRead = -1, pipeWrite = -1;	/* I/O pipe pair for ngspice	*/

static char *spiceout = NULL;	/* Output which was not used yet	*/
static int spicelen = 0;	/* Number of characters in it		*/
static int lastmark = 0;	/* Number of the last command		*/
static int busymark = 0;	/* Number of the command in progress	*/
static char *spicelog = NULL;	/* Output of the last simulation	*/
static double spicetime = 0;	/* Progress of the simulation		*/
static Boolean spicepaused = FALSE;	/* Simulation can be resumed	*/
static Tcl_Obj *spicenotify = NULL;	/* Command to run when it ends	*/

#define MAX_OUTPUT 1000000	/* Forget older output if there is more	*/

static Tcl_Obj *spicemonitor = NULL;	/* Command to show the output	*/
static char *monitortext = NULL;	/* Output which was not shown yet */
static char *monitorline = NULL;	/* Unfinished line of output	*/

static void spice_ended(int);
static void spice_handler(ClientData, int);

/*------------------------------------------------------*/
/* Start a ngspice process and arrange the I/O pipes  	*/
/* (Commented lines cause ngspice to relay its stderr 	*/
/* to xcircuit's stderr)				*/
/*							*/
/* Return codes:					*/
/*   0	success						*/
/*  -1	failed---ngspice exited with error condition	*/
/*  -2	exec failed---e.g., unable to find ngspice	*/
/*   1	ngspice is already running			*/
/*------------------------------------------------------*/

#ifdef _MSC_VER

int start_spice()
{
   STARTUPINFO st_info;
   PROCESS_INFORMATION pr_info;
   SECURITY_ATTRIBUTES attr;
   HANDLE child_stdin, child_stdout, tmp;
   char cmd[4096];

   attr.nLength = sizeof(SECURITY_ATTRIBUTES);
   attr.lpSecurityDescriptor = NULL;
   attr.bInheritHandle = FALSE;

   if (!CreatePipe(&tmp, &child_stdout, &attr, 0))
      goto spice_error;

   SetHandleInformation(tmp, HANDLE_FLAG_INHERIT, 0);
   pipeRead = _open_osfhandle(tmp, _O_RDONLY);
   if (!CreatePipe(&child_stdin, &tmp, &attr, 0))
		goto spice_error;
   SetHandleInformation(tmp, HANDLE_FLAG_INHERIT, 0);
   pipeWrite = _open_osfhandle(tmp, _O_WRONLY);

   ZeroMemory(&pr_info, sizeof(PROCESS_INFORMATION));
   ZeroMemory(&st_info, sizeof(STARTUPINFO));
   st_info.cb = sizeof(STARTUPINFO);
   st_info.dwFlags = STARTF_USESTDHANDLES;
   st_info.hStdError = st_info.hStdOutput = child_stdout;
   st_info.hStdInput = child_stdin;

   snprintf(cmd, 4095, "%s -p", SPICE_EXEC);
   if (CreateProcess(NULL, cmd, NULL, NULL, TRUE, 0, NULL, NULL,
		&st_info, &pr_info) == 0)
      goto spice_error;

   CloseHandle(pr_info.hThread);
   spiceproc = pr_info.hProcess;
   return 0;

spice_error:
   Fprintf(stderr, "Exec of ngspice failed\n");
   return -2;
}

#else /* ! MSC_VER */

int start_spice()
{
    int from_spice[2], to_spice[2], status[2], error = 0, fd;
    long maxfd;

    if (spiceproc > 0) return 1;	/* spice is already running */

    if (pipe(from_spice) < 0) return -1;
    if (pipe(to_spice) < 0) {
	close(from_spice[0]);
	close(from_spice[1]);
	return -1;
    }

    /* This one closes by itself if the program can be run.  If not,	*/
    /* then the reason is written to it.				*/

    if (pipe(status) < 0) {
	close(from_spice[0]);
	close(from_spice[1]);
	close(to_spice[0]);
	close(to_spice[1]);
	return -1;
    }
    fcntl(status[1], F_SETFD, FD_CLOEXEC);

    spiceproc = fork();
    if (spiceproc == 0) {		/* child process (ngspice) */
	dup2(to_spice[0], STDIN_FILENO);
	dup2(from_spice[1], STDOUT_FILENO);
	dup2(from_spice[1], STDERR_FILENO);

	/* Don't keep anything else open.  In particular, if ngspice	*/
	/* had the other ends of the pipes, then it would not notice	*/
	/* when xcircuit is gone.					*/

	maxfd = sysconf(_SC_OPEN_MAX);
	if (maxfd < 0 || maxfd > 1024) maxfd = 1024;
	for (fd = STDERR_FILENO + 1; fd < maxfd; fd++)
	    if (fd != status[1]) close(fd);

	/* A control-C in the terminal is not for ngspice */

	setpgid(0, 0);
	signal(SIGPIPE, SIG_DFL);
	signal(SIGINT, SIG_DFL);

	/* Force interactive mode with "-p".  Otherwise, ngspice will	*/
	/* detect that the pipe is not a terminal and switch to batch-	*/
	/* processing mode.						*/

	execlp(SPICE_EXEC, "ngspice", "-p", (char *)NULL);
	error = errno;
	if (write(status[1], &error, sizeof(int)) < 0) _exit(2);
	_exit(1);
    }

    close(from_spice[1]);
    close(to_spice[0]);
    close(status[1]);

    if (spiceproc > 0 && read(status[0], &error, sizeof(int)) == sizeof(int)) {
	waitpid(spiceproc, NULL, 0);
	spiceproc = -1;
    }
    close(status[0]);

    if (spiceproc < 0) {
	close(from_spice[0]);
	close(to_spice[1]);
	return (error == 0) ? -1 : -2;
    }

    pipeRead = from_spice[0];
    pipeWrite = to_spice[1];
    fcntl(pipeRead, F_SETFL, O_NONBLOCK);
    fcntl(pipeRead, F_SETFD, FD_CLOEXEC);
    fcntl(pipeWrite, F_SETFL, O_NONBLOCK);
    fcntl(pipeWrite, F_SETFD, FD_CLOEXEC);
    Tcl_CreateFileHandler(pipeRead, TCL_READABLE, spice_handler, NULL);
    spicelen = 0;
    busymark = 0;
    spicepaused = FALSE;
    return 0;			/* success */
}

#endif /* ! MSC_VER */

/*------------------------------------------------------*/
/* Wait until a pipe can be read or written, at most	*/
/* "timeout" milliseconds.  Returns TRUE if it is ready. */
/*------------------------------------------------------*/

static Boolean spice_ready(int fd, Boolean writing, int timeout)
{
#ifdef _MSC_VER
   return TRUE;
#else
   struct pollfd pfd;
   int result;

   pfd.fd = fd;
   pfd.events = writing ? POLLOUT : POLLIN;
   do {
      result = poll(&pfd, 1, timeout);
   } while (result < 0 && errno == EINTR);
   return (result > 0) ? TRUE : FALSE;
#endif
}

/*------------------------------------------------------*/
/* Send text to the ngspice simulator, followed by the	*/
/* command that marks the end of it.  Returns the	*/
/* number of the mark, or -1 if ngspice is not there.	*/
/*------------------------------------------------------*/

int send_to_spice(char *text)
{
   char *command, *ptr;
   int left, n;

   if (pipeWrite < 0) return -1;

   command = (char *)malloc(strlen(text) + 60);
   sprintf(command, "%s\necho " SPICE_MARK " %d\n", text, ++lastmark);

#ifdef SPICE_DEBUG
   fprintf(stdout, "to ngspice: %s\n", text);
#endif

   for (ptr = command, left = strlen(command); left > 0; ptr += n, left -= n) {
      n = write(pipeWrite, ptr, left);
      if (n < 0) {
	 n = 0;
	 if (errno == EINTR) continue;
	 if ((errno == EAGAIN || errno == EWOULDBLOCK) &&
			spice_ready(pipeWrite, TRUE, SPICE_TIMEOUT)) continue;
	 free(command);
	 return -1;
      }
   }
   free(command);
   return lastmark;
}

/*------------------------------------------------------*/
/* Pass output on to the Tcl command that was given to	*/
/* "spice monitor", so that it can be shown.  This is	*/
/* never done while xcircuit is in the middle of	*/
/* something, such as drawing.				*/
/*------------------------------------------------------*/

static void show_output(ClientData clientdata)
{
   Tcl_Obj *command, *text;
   UNUSED(clientdata);

   if (monitortext == NULL) return;
   text = Tcl_NewStringObj(monitortext, -1);
   free(monitortext);
   monitortext = NULL;
   if (spicemonitor == NULL) {
      Tcl_DecrRefCount(text);
      return;
   }
   command = Tcl_DuplicateObj(spicemonitor);
   Tcl_IncrRefCount(command);
   if (Tcl_ListObjAppendElement(xcinterp, command, text) == TCL_OK)
      if (Tcl_EvalObjEx(xcinterp, command, TCL_EVAL_GLOBAL) != TCL_OK)
	 Tcl_BackgroundError(xcinterp);
   Tcl_DecrRefCount(command);
}

/*------------------------------------------------------*/
/* Collect output from a simulation for the monitor.	*/
/* Only whole lines are used.  These end with a return	*/
/* instead of a newline if the next one is meant to be	*/
/* written over it.  Of those, only the last one is	*/
/* kept.						*/
/*------------------------------------------------------*/

static void monitor_output(char *text)
{
   char *end, *line, *last, save;
   int length;

   if (spicemonitor == NULL || spice_state != SPICE_BUSY) {
      if (monitorline != NULL) free(monitorline);
      monitorline = NULL;
      return;
   }

   while (*text != '\0') {
      end = text + strcspn(text, "\r\n");
      if (*end != '\0') end++;
      save = *end;
      *end = '\0';
      length = (monitorline == NULL) ? 0 : strlen(monitorline);
      monitorline = (char *)realloc(monitorline, length + strlen(text) + 1);
      strcpy(monitorline + length, text);
      *end = save;
      text = end;

      length = strlen(monitorline);
      if (monitorline[length - 1] != '\r' && monitorline[length - 1] != '\n')
	 break;

      /* The marks are not of any interest */

      line = monitorline;
      monitorline = NULL;
      if (strstr(line, SPICE_MARK) == NULL) {
	 if (monitortext == NULL) monitortext = strdup("");
	 length = strlen(monitortext);

	 /* Remove a line that would be written over */

	 if (length > 0 && monitortext[length - 1] == '\r') {
	    for (last = monitortext + length - 1; last > monitortext &&
			*(last - 1) != '\n' && *(last - 1) != '\r'; last--);
	    length = (int)(last - monitortext);
	 }
	 monitortext = (char *)realloc(monitortext, length + strlen(line) + 1);
	 strcpy(monitortext + length, line);
	 Tcl_CancelIdleCall(show_output, NULL);
	 Tcl_DoWhenIdle(show_output, NULL);
      }
      free(line);
   }
}

/*------------------------------------------------------*/
/* Add what ngspice has written to "spiceout".  This	*/
/* does not wait.  Returns FALSE if ngspice has exited.	*/
/*------------------------------------------------------*/

static Boolean read_from_spice()
{
   static char buffer[16384];
   char *ptr, *end;
   int n;

   if (pipeRead < 0) return FALSE;

   while (1) {
      n = read(pipeRead, buffer, sizeof(buffer) - 1);
      if (n < 0 && errno == EINTR) continue;
      if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return TRUE;
      if (n <= 0) return FALSE;

      if (spicelen > MAX_OUTPUT) {
	 memmove(spiceout, spiceout + spicelen - MAX_OUTPUT / 2, MAX_OUTPUT / 2);
	 spicelen = MAX_OUTPUT / 2;
      }
      spiceout = (char *)realloc(spiceout, spicelen + n + 1);
      for (ptr = buffer; ptr < buffer + n; ptr++)
	 if (*ptr != '\0') spiceout[spicelen++] = *ptr;
      spiceout[spicelen] = '\0';
      buffer[n] = '\0';
      monitor_output(buffer);

      /* While a simulation is running, it reports the progress on a	*/
      /* line that keeps being overwritten.  Only the last one matters.	*/

      while ((end = strrchr(spiceout, '\r')) != NULL) {
	 *end = '\0';
	 for (ptr = end; ptr > spiceout && *(ptr - 1) != '\r' &&
			*(ptr - 1) != '\n'; ptr--);
	 if (strstr(ptr, "Reference value") != NULL && strchr(ptr, ':') != NULL)
	    spicetime = atof(strchr(ptr, ':') + 1);
	 while (ptr > spiceout && *(ptr - 1) != '\n') ptr--;
	 memmove(ptr, end + 1, spiceout + spicelen - end);
	 spicelen -= (int)(end + 1 - ptr);
      }
   }
}

/*------------------------------------------------------*/
/* Check if "ptr" is where the output of a command	*/
/* starts.  Normally ngspice repeats every command, so	*/
/* that is at the start of a line.  But it stops doing	*/
/* that after some errors, and then the output comes	*/
/* right after the prompt.				*/
/*------------------------------------------------------*/

static Boolean is_output(char *start, char *ptr)
{
   if (ptr == start || *(ptr - 1) == '\n') return TRUE;
   return (ptr > start + 1 && *(ptr - 1) == ' ' && *(ptr - 2) == '>') ? TRUE : FALSE;
}

/*------------------------------------------------------*/
/* Take the output up to mark number "mark" out of	*/
/* "spiceout".  Returns an allocated string, or NULL if	*/
/* the mark has not been seen yet.			*/
/*							*/
/* Lines with the prompt are left out, if those are the	*/
/* commands.  Otherwise only the prompt is left out.	*/
/*------------------------------------------------------*/

static char *take_output(int mark)
{
   char text[40], *found, *next, *line, *end, *result, *out;
   int length;
   Boolean repeated;

   if (spicelen == 0) return NULL;

   sprintf(text, SPICE_MARK " %d\n", mark);
   length = strlen(text);
   for (found = spiceout; (found = strstr(found, text)) != NULL; found++)
      if (is_output(spiceout, found)) break;
   if (found == NULL) return NULL;
   repeated = (found == spiceout || *(found - 1) == '\n') ? TRUE : FALSE;

   result = out = (char *)malloc(found - spiceout + 1);
   for (line = spiceout; line < found; line = next) {
      end = strchr(line, '\n');
      next = (end == NULL || end >= found) ? found : end + 1;
      if (!strncmp(line, "echo " SPICE_MARK, strlen("echo " SPICE_MARK)))
	 continue;
      if (!strncmp(line, "ngspice ", 8)) {
	 if (repeated) continue;
	 while (!strncmp(line, "ngspice ", 8) &&
			(end = strstr(line, "-> ")) != NULL && end < next)
	    line = end + 3;
	 if (line > found) break;
      }
      memcpy(out, line, next - line);
      out += next - line;
   }
   *out = '\0';

   next = found + length;
   spicelen -= (int)(next - spiceout);
   memmove(spiceout, next, spicelen + 1);
   return result;
}

/*------------------------------------------------------*/
/* Call the Tcl command that was given to "spice	*/
/* notify".  "clientdata" is a reason: "done", "paused",	*/
/* or "exit".						*/
/*------------------------------------------------------*/

static void notify_spice(ClientData clientdata)
{
   Tcl_Obj *command;

   if (spicenotify == NULL) return;
   command = Tcl_DuplicateObj(spicenotify);
   Tcl_IncrRefCount(command);
   if (Tcl_ListObjAppendElement(xcinterp, command,
		Tcl_NewStringObj((char *)clientdata, -1)) == TCL_OK)
      if (Tcl_EvalObjEx(xcinterp, command, TCL_EVAL_GLOBAL) != TCL_OK)
	 Tcl_BackgroundError(xcinterp);
   Tcl_DecrRefCount(command);
}

/*------------------------------------------------------*/
/* See if the simulation in progress has ended.		*/
/*------------------------------------------------------*/

static Boolean check_finished()
{
   char *output;

   if (spice_state != SPICE_BUSY) return TRUE;
   if ((output = take_output(busymark)) == NULL) return FALSE;

   if (spicelog != NULL) free(spicelog);
   spicelog = output;
   spicepaused = (strstr(output, "simulation interrupted") != NULL) ? TRUE : FALSE;
   spice_state = SPICE_READY;
   Tcl_DoWhenIdle(notify_spice, (ClientData)(spicepaused ? "paused" : "done"));
   return TRUE;
}

/*------------------------------------------------------*/
/* Event handler for output from ngspice		*/
/*------------------------------------------------------*/

static void spice_handler(ClientData clientdata, int mask)
{
   UNUSED(clientdata);
   UNUSED(mask);

   if (!read_from_spice()) {
      check_finished();
      spice_ended(FALSE);
   }
   else
      check_finished();
}

/*------------------------------------------------------*/
/* Wait for the end of command number "mark", but no	*/
/* longer than "timeout" milliseconds.  Returns the	*/
/* output as an allocated string, or NULL.		*/
/*------------------------------------------------------*/

static char *wait_for_output(int mark, int timeout)
{
   Tcl_Time now, end;
   char *output;
   int left;
   Boolean alive;

   Tcl_GetTime(&end);
   end.sec += timeout / 1000;
   end.usec += (timeout % 1000) * 1000;

   while (1) {
      alive = read_from_spice();
      if ((output = take_output(mark)) != NULL) return output;
      if (!alive) {
	 spice_ended(FALSE);
	 return NULL;
      }
      Tcl_GetTime(&now);
      left = (int)(end.sec - now.sec) * 1000 + (int)(end.usec - now.usec) / 1000;
      if (left <= 0) return NULL;
      spice_ready(pipeRead, FALSE, left);
   }
}

/*------------------------------------------------------*/
/* Wait for the simulation in progress.  Returns TRUE	*/
/* if it has ended, or FALSE after "timeout"		*/
/* milliseconds.					*/
/*------------------------------------------------------*/

static Boolean wait_for_spice(int timeout)
{
   Tcl_Time now, end;
   int left;

   Tcl_GetTime(&end);
   end.sec += timeout / 1000;
   end.usec += (timeout % 1000) * 1000;

   while (spice_state == SPICE_BUSY) {
      if (!read_from_spice()) {
	 check_finished();
	 spice_ended(FALSE);
	 break;
      }
      if (check_finished()) break;
      Tcl_GetTime(&now);
      left = (int)(end.sec - now.sec) * 1000 + (int)(end.usec - now.usec) / 1000;
      if (left <= 0) return FALSE;
      spice_ready(pipeRead, FALSE, left);
   }
   return TRUE;
}

/*------------------------------------------------------*/
/* Start a command that may take a long time		*/
/*------------------------------------------------------*/

static int simulate_spice(char *command)
{
   if ((busymark = send_to_spice(command)) < 0) {
      spice_ended(FALSE);
      return -1;
   }
   spice_state = SPICE_BUSY;
   spicepaused = FALSE;
   return 0;
}

/*------------------------------------------------------*/
/* Send break (ctrl-c) to the ngspice simulator		*/
/* Return 0 on success, -1 if ngspice did not stop	*/
/* within the timeout period.				*/
/*------------------------------------------------------*/

int break_spice(Tcl_Interp *interp)
{
   if (spice_state != SPICE_BUSY) return 0;	/* Nothing to interrupt */

   /* It may have finished in the meantime */

   if (!read_from_spice()) {
      check_finished();
      spice_ended(FALSE);
      return 0;
   }
   if (check_finished()) return 0;

#ifdef _MSC_VER
   Tcl_SetResult(interp, "The simulation can't be interrupted", NULL);
   return -1;
#else
   kill(spiceproc, SIGINT);
   if (!wait_for_spice(BREAK_TIMEOUT)) {
      Tcl_SetResult(interp, "ngspice did not stop", NULL);
      return -1;
   }
   return 0;
#endif
}

/*------------------------------------------------------*/
/* Clean up after the ngspice process has ended by	*/
/* itself, or end it if "force" is TRUE.		*/
/*------------------------------------------------------*/

static void spice_ended(int force)
{
   Boolean running;

#ifdef _MSC_VER
   running = (spiceproc != INVALID_HANDLE_VALUE) ? TRUE : FALSE;
   if (running) TerminateProcess(spiceproc, -1);
   spiceproc = INVALID_HANDLE_VALUE;
#else
   running = (spiceproc > 0) ? TRUE : FALSE;
   if (pipeRead >= 0) Tcl_DeleteFileHandler(pipeRead);
   if (running) {
      kill(spiceproc, SIGKILL);
      waitpid(spiceproc, NULL, 0);
   }
   spiceproc = -1;
#endif
   if (pipeRead >= 0) close(pipeRead);
   if (pipeWrite >= 0) close(pipeWrite);
   pipeRead = pipeWrite = -1;

   /* If it was in the middle of something, keep the reason */

   if (spice_state == SPICE_BUSY && spicelen > 0) {
      if (spicelog != NULL) free(spicelog);
      spicelog = strdup(spiceout);
   }
   spicelen = 0;
   if (monitorline != NULL) free(monitorline);
   monitorline = NULL;
   spice_state = SPICE_INIT;
   spicepaused = FALSE;
   Tcl_CancelIdleCall(notify_spice, (ClientData)"done");
   Tcl_CancelIdleCall(notify_spice, (ClientData)"paused");
   if (running && !force) Tcl_DoWhenIdle(notify_spice, (ClientData)"exit");
}

/*------------------------------------------------------*/
/* Exit ngspice. . . not so gently			*/
/*------------------------------------------------------*/

int exit_spice()
{
#ifdef _MSC_VER
   if (spiceproc == INVALID_HANDLE_VALUE) return -1;	/* ngspice not running */
#else
   if (spiceproc < 0) return -1;	/* ngspice not running */
#endif
   spice_ended(TRUE);
   return 0;
}

/*------------------------------------------------------*/
/* Send a command and return the output, which is an	*/
/* allocated string.  If a simulation is running, then	*/
/* it is interrupted.  Returns NULL and sets the Tcl	*/
/* result if there was an error.			*/
/*------------------------------------------------------*/

static char *ask_spice(Tcl_Interp *interp, char *command)
{
   char *output = NULL;
   int mark;

   if (break_spice(interp) < 0) return NULL;
   if (spice_state == SPICE_INIT) {
      Tcl_SetResult(interp, "ngspice is not running", NULL);
      return NULL;
   }
   if ((mark = send_to_spice(command)) >= 0)
      output = wait_for_output(mark, SPICE_TIMEOUT);

   if (output == NULL) {

      /* If it takes too long, then treat it like a simulation.  The	*/
      /* output is discarded when it finally arrives.			*/

      if (spice_state != SPICE_INIT && mark >= 0) {
	 busymark = mark;
	 spice_state = SPICE_BUSY;
	 Tcl_SetResult(interp, "No answer from ngspice", NULL);
      }
      else {
	 spice_ended(FALSE);
	 Tcl_SetResult(interp, "ngspice has exited", NULL);
      }
   }
   return output;
}

/*------------------------------------------------------*/
/* Get the value of an expression.  In the result of a	*/
/* sweep, or a transient or AC analysis, this is the	*/
/* last one.  Returns an allocated string, which is	*/
/* empty if there is no such value.			*/
/*------------------------------------------------------*/

#define SPICE_VALUE "xcircuit_value"

static char *spice_value(Tcl_Interp *interp, char *expr)
{
   char *command, *output, *value, *end;

   command = (char *)malloc(strlen(expr) + 250);
   sprintf(command, "let " SPICE_VALUE " = %s\n"
		"if length(" SPICE_VALUE ") > 1\n"
		"let " SPICE_VALUE " = " SPICE_VALUE "[length(" SPICE_VALUE ") - 1]\n"
		"end\nprint " SPICE_VALUE "\nunlet " SPICE_VALUE, expr);
   output = ask_spice(interp, command);
   free(command);
   if (output == NULL) return NULL;

   /* The commands may be repeated in the output, so use the last line */

   value = NULL;
   for (end = output; (end = strstr(end, SPICE_VALUE " = ")) != NULL; end++)
      if (is_output(output, end)) value = end;

   if (value == NULL)
      *output = '\0';
   else {
      value += strlen(SPICE_VALUE " = ");
      if ((end = strchr(value, '\n')) != NULL) *end = '\0';
      memmove(output, value, strlen(value) + 1);
   }
   return output;
}

/*------------------------------------------------------*/
/* Run ngspice, and set it up.  Returns a Tcl result.	*/
/*------------------------------------------------------*/

static int launch_spice(Tcl_Interp *interp)
{
   char *output;

   if (spice_state != SPICE_INIT) return TCL_OK;

   if (start_spice() != 0) {
      Tcl_SetResult(interp, "unable to run ngspice", NULL);
      return TCL_ERROR;
   }

   /* Don't stop to ask questions, and use a known prompt */

   spice_state = SPICE_READY;
   output = ask_spice(interp, "set nomoremode\nset noaskquit\n"
		"set prompt=\"ngspice ! -> \"");
   if (output == NULL) {
      exit_spice();
      Tcl_SetResult(interp, "ngspice does not respond", NULL);
      return TCL_ERROR;
   }
   free(output);
   return TCL_OK;
}

/*------------------------------------------------------*/
/* Spice command					*/
/*							*/
/* Run the ngspice simulator from the tcl command line.	*/
/* ngspice runs as a separate process, and sends and	*/
/* receives through the "spice" command in Tcl-XCircuit. */
/*							*/
/*   start [<file>]	Run ngspice, and read a netlist.	*/
/*			The default is <page name>.spc	*/
/*   source <file>	Read another netlist		*/
/*   run		Start the simulation		*/
/*   break		Interrupt the simulation	*/
/*   resume		Continue the simulation		*/
/*   wait [<seconds>]	Wait for the simulation to end	*/
/*   status		"init" if ngspice is not running, */
/*			"busy", or "ready"		*/
/*   progress		Time reached by the simulation	*/
/*   send <command>	Return the output of a command	*/
/*   print <variable>	Return the last value		*/
/*   value <expression>	The same, but don't interrupt a	*/
/*			simulation, and it is not an	*/
/*			error if there is no value	*/
/*   command <command>	Start any command that may take	*/
/*			long, the same way as "run"	*/
/*   monitor [<command>] Command to show the output from */
/*			simulations.  The text is added	*/
/*			to it.				*/
/*   get		Output of the last simulation	*/
/*   flush		Discard that			*/
/*   notify [<command>]	Command to run when a simulation */
/*			ends, with "done", "paused", or	*/
/*			"exit" added to it		*/
/*   exit		End ngspice			*/
/*------------------------------------------------------*/

int xctcl_spice(ClientData clientData, Tcl_Interp *interp, 
        int objc, Tcl_Obj *CONST objv[])
{
   int result, idx;
   char *msg, *command;
   double seconds;
   Tcl_Obj **callback;

   static char *subCmds[] = {
	"start", "send", "get", "break", "resume", "status",
	"flush", "exit", "run", "print", "source", "wait",
	"value", "notify", "progress", "command", "monitor", NULL
   };
   enum SubIdx {
	StartIdx, SendIdx, GetIdx, BreakIdx, ResumeIdx, StatusIdx,
	FlushIdx, ExitIdx, RunIdx, PrintIdx, SourceIdx, WaitIdx,
	ValueIdx, NotifyIdx, ProgressIdx, CommandIdx, MonitorIdx
   };

   if (objc == 1 || objc > 3) {
      Tcl_WrongNumArgs(interp, 1, objv, "option ?arg ...?");
      return TCL_ERROR;
   }
   else if ((result = Tcl_GetIndexFromObj(interp, objv[1],
	(CONST84 char **)subCmds,
        "option", 0, &idx)) != TCL_OK) {
      return result;
   }

   switch(idx) {
      case StartIdx:
	 if (spice_state != SPICE_INIT) {
	    Tcl_SetResult(interp, "ngspice process already running", NULL);
	    return TCL_ERROR;
	 }
	 if (launch_spice(interp) != TCL_OK) return TCL_ERROR;
	 /* drop through */

      case SourceIdx:
	 if (idx == SourceIdx) {
	    if (objc != 3) {
	       Tcl_WrongNumArgs(interp, 2, objv, "filename");
	       return TCL_ERROR;
	    }
	    if (launch_spice(interp) != TCL_OK) return TCL_ERROR;
	    if (break_spice(interp) < 0) return TCL_ERROR;
	 }

	 if (objc == 3) {
	    msg = Tcl_GetString(objv[2]);
	    command = (char *)malloc(strlen(msg) + 10);
	    sprintf(command, "source %s", msg);
	 }
	 else {
	    command = (char *)malloc(strlen(topobject->name) + 15);
	    sprintf(command, "source %s.spc", topobject->name);
	 }
	 result = simulate_spice(command);
	 free(command);
	 if (result < 0) {
	    Tcl_SetResult(interp, "ngspice has exited", NULL);
	    return TCL_ERROR;
	 }

	 /* Normally this is finished right away.  But the netlist may	*/
	 /* have its own commands to run simulations.			*/

	 if (idx == StartIdx) wait_for_spice(LOAD_TIMEOUT);
	 break;

      case RunIdx:
      case ResumeIdx:
	 if (spice_state != SPICE_READY) {
	    Tcl_SetResult(interp, "Spice process busy or nonexistant", NULL);
	    return TCL_ERROR;
	 }
	 if (idx == RunIdx) spicetime = 0;
	 if (simulate_spice((idx == RunIdx) ? "run" : "resume") < 0) {
	    Tcl_SetResult(interp, "ngspice has exited", NULL);
	    return TCL_ERROR;
	 }
	 break;

      case WaitIdx:
	 seconds = 1e6;
	 if (objc == 3 && Tcl_GetDoubleFromObj(interp, objv[2], &seconds) != TCL_OK)
	    return TCL_ERROR;
	 seconds = max(0.0, min(seconds, 1e6));
	 Tcl_SetObjResult(interp, Tcl_NewBooleanObj(
			wait_for_spice((int)(seconds * 1000))));
	 break;

      case SendIdx:
	 /* Allow commands in INIT mode, because they may come from */
	 /* parameterized labels.  No output will be generated.	    */
	 if (spice_state == SPICE_INIT) break;
	 if (objc == 2) break;

	 /* Prevent execution of "run" and "resume" using this	*/
	 /* method, so we keep control over the output and the	*/
	 /* state of the simulator.				*/

	 msg = Tcl_GetString(objv[2]);
	 while (isspace(*msg)) msg++;
	 if (!strncmp(msg, "run", 3) || !strncmp(msg, "resume", 6)) {
	    Tcl_SetResult(interp, "Do not use \"send\" with "
			"\"run\" or \"resume\"\n", NULL);
	    return TCL_ERROR;
	 }
	 if ((msg = ask_spice(interp, msg)) == NULL) return TCL_ERROR;
	 Tcl_SetObjResult(interp, Tcl_NewStringObj(msg, -1));
	 free(msg);
	 break;

      case FlushIdx:
	 if (spicelog != NULL) free(spicelog);
	 spicelog = NULL;
	 break;

      case GetIdx:
	 if (spicelog != NULL)
	    Tcl_SetObjResult(interp, Tcl_NewStringObj(spicelog, -1));
	 break;

      case BreakIdx:
	 if (break_spice(interp) < 0) return TCL_ERROR;
	 if (spice_state == SPICE_INIT) break;

	 /* Return the number of time steps */

	 if ((msg = spice_value(interp, "length(time)")) == NULL) return TCL_ERROR;
	 Tcl_SetObjResult(interp, Tcl_NewStringObj(msg, -1));
	 free(msg);
	 break;

      case PrintIdx:
      case ValueIdx:
	 /* Allow command in INIT mode, because it may come from */
	 /* parameterized labels.  No output will be generated.	 */
	 if (spice_state == SPICE_INIT) break;
	 if (idx == ValueIdx && spice_state == SPICE_BUSY) break;
	 if (objc == 2) break;

	 if ((msg = spice_value(interp, Tcl_GetString(objv[2]))) == NULL) {
	    if (idx == PrintIdx) return TCL_ERROR;
	    Tcl_ResetResult(interp);
	    break;
	 }
	 Tcl_SetObjResult(interp, Tcl_NewStringObj(msg, -1));
	 free(msg);
	 break;

      case StatusIdx:
	 switch(spice_state) {
	    case SPICE_INIT:
	       Tcl_SetResult(interp, "init", NULL);
	       break;
	    case SPICE_BUSY:
	       Tcl_SetResult(interp, "busy", NULL);
	       break;
	    case SPICE_READY:
	       Tcl_SetResult(interp, "ready", NULL);
	       break;
	 }
	 break;

      case ProgressIdx:
	 Tcl_SetObjResult(interp, Tcl_NewDoubleObj(spicetime));
	 break;

      case CommandIdx:
	 if (objc != 3) {
	    Tcl_WrongNumArgs(interp, 2, objv, "command");
	    return TCL_ERROR;
	 }
	 if (spice_state != SPICE_READY) {
	    Tcl_SetResult(interp, "Spice process busy or nonexistant", NULL);
	    return TCL_ERROR;
	 }
	 if (simulate_spice(Tcl_GetString(objv[2])) < 0) {
	    Tcl_SetResult(interp, "ngspice has exited", NULL);
	    return TCL_ERROR;
	 }
	 break;

      case NotifyIdx:
      case MonitorIdx:
	 callback = (idx == NotifyIdx) ? &spicenotify : &spicemonitor;
	 if (objc == 2) {
	    if (*callback != NULL) Tcl_SetObjResult(interp, *callback);
	    break;
	 }
	 if (*callback != NULL) Tcl_DecrRefCount(*callback);
	 *callback = NULL;
	 if (*Tcl_GetString(objv[2]) != '\0') {
	    *callback = objv[2];
	    Tcl_IncrRefCount(*callback);
	 }
	 break;

      case ExitIdx:
	 exit_spice();
	 break;
   }
   return XcTagCallback(interp, objc, objv);
}

#endif /* TCL_WRAPPER */
/*----------------------------------------------------------------------*/
