## Process this file with automake to produce Makefile.in

AUTOMAKE_OPTIONS = foreign no-dependencies

EXTRA_DIST =

INCLUDES = -I.. ${INC_SPECS}

# The router is much slower without this
AM_CFLAGS = -O2

SUBDIRS =
SUBLIB =

# Requirements for ASG library
noinst_LIBRARIES = libasg.a

libasg_a_SOURCES = \
   asg.c symbol.c stack.c flow.c maze.c split.c
