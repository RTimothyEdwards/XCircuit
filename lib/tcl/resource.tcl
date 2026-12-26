#--------------------------------
# XCircuit Resource setup for TCL
#--------------------------------

# Colors of the windows, menus, and dialogs.  Each palette has a color for:
#
#   panel	windows, frames, labels, and menus
#   button	buttons
#   active	button or menu item under the pointer, and selected text
#   text	text on any of the above, and in lists and entries
#   accent	titles
#   disabled	text of anything that can't be used
#   field	lists and entries
#   trough	background of a scrollbar
#   corner	the button where the scrollbars of the drawing window meet
#   bar		the scrollbars of the drawing window
#
# "xcircuit::palette <name>" changes the palette at any time.  It can be put
# in the .xcircuitrc file.  All the colors of one palette must be different.

namespace eval xcircuit {
   variable palettes
   variable palettename sage

   array set palettes {
      sand {
	 panel #f5f5dc button #ebe5c8 active #dcc9a0 text #5c4326
	 accent #8b2500 disabled #a89f88 field #ffffff trough #e4dbbd
	 bar #d2b48c corner #8c6a42
      }
      linen {
	 panel #faf1e6 button #f1e2d0 active #e6c4a8 text #4a3a30
	 accent #a0401c disabled #b0a295 field #fffefc trough #ead9c6
	 bar #cfa888 corner #9c6248
      }
      wheat {
	 panel #ead9b8 button #dfc99e active #c9a972 text #3f2c16
	 accent #1f3f7f disabled #9c8a68 field #fffdf6 trough #d6c094
	 bar #b8935c corner #7a5528
      }
      sage {
	 panel #f3f2e2 button #e0e6d0 active #bfd0a8 text #37422f
	 accent #7a4a1e disabled #9aa38f field #fffffe trough #d5dec4
	 bar #a3b88a corner #5f7a48
      }
   }
}

# Return a color of the current palette

proc xcircuit::guicolor {role} {
   variable palettes
   variable palettename
   return [dict get $palettes($palettename) $role]
}

# The options that take each color.  A later entry overrides an earlier one.

proc xcircuit::setcoloroptions {} {
   foreach {pattern role} {
	*background			panel
	*foreground			text
	*activeBackground		active
	*activeForeground		text
	*highlightBackground		panel
	*highlightColor			text
	*disabledForeground		disabled
	*selectBackground		active
	*selectForeground		text
	*insertBackground		text
	*troughColor			trough
	*selectColor			field
	*Button.background		button
	*Scrollbar.background		button
	*Entry.background		field
	*disabledBackground		panel
	*readonlyBackground		panel
	*Listbox.background		field
	*Text.background		field
	*Menu.selectColor		text
	*mainarea.sbleft.background	trough
	*mainarea.sbbottom.background	trough
	*mainarea.corner.background	corner
	*listwin.sb.background		trough
	*barcolor			bar
   } {
      option add $pattern [xcircuit::guicolor $role] startupFile
   }
}

# Give the console window the same colors, if there is one

proc xcircuit::colorconsole {} {
   catch {xcircuit::consolecolors [xcircuit::guicolor panel] \
	[xcircuit::guicolor button] [xcircuit::guicolor active] \
	[xcircuit::guicolor text] [xcircuit::guicolor trough]}
}

# Change the palette, including everything that is already on the screen

proc xcircuit::palette {{name {}}} {
   variable palettes
   variable palettename

   if {$name == {}} {return $palettename}
   if {![info exists palettes($name)]} {
      error "Unknown palette \"$name\".  Use one of: [lsort [array names palettes]]"
   }

   # Only replace colors that came from the old palette

   set newcolor [dict create]
   dict for {role value} $palettes($palettename) {
      dict set newcolor $value [dict get $palettes($name) $role]
   }
   set palettename $name
   if {[info commands option] == {}} {return $name}	;# Batch mode
   xcircuit::setcoloroptions

   set widgets .
   while {[llength $widgets] > 0} {
      set w [lindex $widgets 0]
      set widgets [concat [lrange $widgets 1 end] [winfo children $w]]
      if {[catch {$w configure} settings]} continue
      foreach setting $settings {
	 if {[llength $setting] != 5} continue
	 set value [lindex $setting 4]
	 if {[dict exists $newcolor $value]} {
	    $w configure [lindex $setting 0] [dict get $newcolor $value]
	 }
      }
   }

   # The drawing window's scrollbars are drawn by xcircuit

   catch {
      foreach drawing [config windownames] {
	 config database [winfo toplevel $drawing]
      }
      refresh
   }
   xcircuit::colorconsole
   return $name
}

if {[info commands option] != {}} {

   xcircuit::setcoloroptions

   option add *borderwidth 1 startupFile
   option add *font TkDefaultFont startupFile
   option add *menubar*font TkMenuFont startupFile
   option add *librarymenu*font TkMenuFont startupFile
   option add *pagemenu*font TkMenuFont startupFile
   option add *txt*font TkFixedFont startupFile

   option add *xcircuit.width 1200 startupFile
   option add *xcircuit.height 930 startupFile
   option add *xcircuit1.width 900 startupFile
   option add *xcircuit1.height 700 startupFile
   option add *xcircuit2.width 700 startupFile
   option add *xcircuit2.height 500 startupFile
}

# End of Resource configuration file.
