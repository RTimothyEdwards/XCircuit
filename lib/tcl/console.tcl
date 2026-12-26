# Commands to run in the console prior to launching the
# slave interpreter for XCircuit
#
# Since the TkCon window is not a necessity in XCircuit, we withdraw it
# but set up commands which can be executed from the slave interpreter
# that can be used to reinstate the console when necessary (such as
# when the "%" key macro is typed).
# (suggested by Joel Kuusk)
#
slave alias xcircuit::consoledown wm withdraw .
slave alias xcircuit::consoleup wm deiconify .
slave alias xcircuit::consoleontop raise .
#
# The setup is that tkcon is the master interpreter and the layout window
# is the slave interpreter.  However, the end-user has the impression that
# tkcon is a subsidiary window of the layout.  Thus, closing the console
# window should pop down the console rather than forcing an immediate and
# irrevocable exit from xcircuit.

wm protocol . WM_DELETE_WINDOW {tkcon slave slave xcircuit::lowerconsole}

# Give the console the same colors as the other windows.

proc xcircuit_consolecolors {panel button active text trough} {
   foreach {pattern color} [list *background $panel *foreground $text \
		*activeBackground $active *activeForeground $text \
		*highlightBackground $panel *troughColor $trough \
		*Scrollbar.background $button] {
      option add $pattern $color startupFile
   }
   set widgets .
   while {[llength $widgets] > 0} {
      set w [lindex $widgets 0]
      set widgets [concat [lrange $widgets 1 end] [winfo children $w]]
      set class [winfo class $w]
      if {$class == "Text"} {
	 catch {$w configure -highlightbackground $panel}
	 continue
      }
      set bg $panel
      if {$class == "Scrollbar"} {set bg $button}
      foreach {opt color} [list -background $bg -foreground $text \
		-activebackground $active -activeforeground $text \
		-highlightbackground $panel -troughcolor $trough] {
	 catch {$w configure $opt $color}
      }
   }
}
slave alias xcircuit::consolecolors xcircuit_consolecolors
