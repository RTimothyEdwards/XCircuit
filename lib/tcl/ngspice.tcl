#----------------------------------------------------------------------
# ngspice.tcl
#
# Run the ngspice simulator in the background, and show the results in
# the schematic.  This uses the "spice" command (see "ngspice.c").
#
#   xcircuit::simulate		Write a netlist and simulate it
#   xcircuit::simulate -live	The same, and show the values changing
#				while a transient simulation is running
#   xcircuit::simstop		Stop the simulation
#   xcircuit::simclear		Stop, and remove the values
#
# Values are shown by labels with an expression parameter, using one of
# these.  They are evaluated every time that the label is drawn.
#
#   xcircuit::simvalue <expr>	 Any expression, such as "v(out)"
#   xcircuit::simnet ?{x y}?	 Voltage of the net at a position in the
#				 symbol containing the label.  The
#				 default is the origin of the symbol.
#
# For anything that is not possible with these, "spice send {<command>}"
# returns the output of any ngspice command.
#----------------------------------------------------------------------

namespace eval xcircuit::sim {
   variable top {}		;# Name of the schematic that was simulated
   variable stage idle		;# "idle", "source", "run", or "command"
   variable maxlines 5000	;# Lines to keep in the output window
   variable history {}		;# Commands typed in the output window
   variable histpos 0
   variable needrun 0		;# Is a "run" command needed?
   variable live 0		;# Show values while running
   variable interval 500	;# Time between updates, in milliseconds
   variable timer {}
   variable clear 0		;# Values were removed
   variable tempfile {}
   variable rawid {}		;# File with an operating point, for "annotate"
   variable values		;# Values which are already known
   array set values {}
}

#----------------------------------------------------------------------
# The simulators that are installed:  a list with "ngspice" and "chipmunk",
# or one or none of them.  This is looked up once.
#----------------------------------------------------------------------

proc xcircuit::simulators {} {
   variable simulators

   if {![info exists simulators]} {
      set simulators {}
      if {[info exists ::XCIRCUIT_SPICE] &&
		[auto_execok $::XCIRCUIT_SPICE] != {}} {
	 lappend simulators ngspice
      }
      if {![catch xcircuit::chip::installed found] && $found} {
	 lappend simulators chipmunk
      }
   }
   return $simulators
}

#----------------------------------------------------------------------
# Tell the user something
#----------------------------------------------------------------------

proc xcircuit::sim::message {text} {
   if {[catch {
      ${::XCOps(focus)}.infobar.message2 configure -text $text
   }]} {
      puts stdout $text
   }
}

#----------------------------------------------------------------------
# A window for the output of ngspice.  Commands can be typed into it.
#----------------------------------------------------------------------

proc xcircuit::sim::makewindow {} {
   if {[info commands toplevel] == {}} {return 0}	;# Batch mode
   if {[winfo exists .ngspice]} {return 1}

   toplevel .ngspice
   wm title .ngspice "ngspice"
   wm protocol .ngspice WM_DELETE_WINDOW {wm withdraw .ngspice}

   frame .ngspice.top
   text .ngspice.top.text -width 90 -height 24 -wrap none -font {Courier 11} \
	-fg black -state disabled \
	-yscrollcommand {.ngspice.top.vscroll set}
   scrollbar .ngspice.top.vscroll -command {.ngspice.top.text yview}
   pack .ngspice.top.vscroll -side right -fill y
   pack .ngspice.top.text -side left -fill both -expand true
   .ngspice.top.text tag configure command -foreground blue
   .ngspice.top.text tag configure error -foreground red

   frame .ngspice.bottom
   label .ngspice.bottom.prompt -text "ngspice ->"
   entry .ngspice.bottom.entry -font {Courier 11}
   button .ngspice.bottom.stop -text "Stop" -command {xcircuit::simstop}
   button .ngspice.bottom.clear -text "Clear" -command \
	{xcircuit::sim::clearwindow}
   button .ngspice.bottom.close -text "Close" -command {wm withdraw .ngspice}
   pack .ngspice.bottom.close .ngspice.bottom.clear .ngspice.bottom.stop \
	-side right -padx 4
   pack .ngspice.bottom.prompt -side left -padx 4
   pack .ngspice.bottom.entry -side left -fill x -expand true

   pack .ngspice.bottom -side bottom -fill x -pady 4
   pack .ngspice.top -side top -fill both -expand true

   bind .ngspice.bottom.entry <Return> {xcircuit::sim::entercommand}
   bind .ngspice.bottom.entry <Up> {xcircuit::sim::recall -1}
   bind .ngspice.bottom.entry <Down> {xcircuit::sim::recall 1}
   bind .ngspice.bottom.entry <Control-c> {xcircuit::simstop ; break}
   return 1
}

# Show or hide the window, according to the setting in the menu

proc xcircuit::sim::showwindow {} {
   if {![info exists ::XCOps(simwindow)] || !$::XCOps(simwindow)} {
      catch {wm withdraw .ngspice}
      return
   }
   if {![makewindow]} return
   if {[wm state .ngspice] == "withdrawn"} {wm deiconify .ngspice}
}

proc xcircuit::sim::clearwindow {} {
   catch {
      .ngspice.top.text configure -state normal
      .ngspice.top.text delete 1.0 end
      .ngspice.top.text configure -state disabled
   }
}

#----------------------------------------------------------------------
# Add output to the window.  A line ending with a return instead of a
# newline is written over by the next one.  ngspice uses this to show how
# far it is.  In batch mode, the output goes to the terminal, which knows
# what to do with a return.
#----------------------------------------------------------------------

proc xcircuit::sim::output {text {tag {}}} {
   variable live
   variable maxlines
   variable history

   # Showing live values interrupts the simulation many times.  Leave
   # out what ngspice says about that.

   if {$live} {
      regsub -all -line {^(ngspice \d+ -> .*|\s*Interrupted once.*|doAnalyses:.*|(run )?simulation interrupted|)\n} \
		$text {} text
      if {$text == {}} return
   }

   if {![makewindow]} {
      puts -nonewline stdout $text
      flush stdout
      return
   }

   set w .ngspice.top.text
   set atend [expr {[lindex [$w yview] 1] >= 0.999}]
   $w configure -state normal
   while {[regexp {^([^\r\n]*)([\r\n])(.*)$} $text match line end text]} {

      # The mark "progress" is at the start of a line to be written over

      if {[lsearch [$w mark names] progress] >= 0} {
	 $w delete progress "end - 1 chars"
	 $w mark unset progress
      }
      set linetag $tag
      if {[regexp {^ngspice \d+ -> } $line] || \
		($line != {} && $line == [lindex $history end])} {
	 set linetag command
      }
      if {[regexp -nocase {^\s*(fatal )?error|aborted} $line]} {
	 set linetag error
      }
      if {$end == "\r"} {
	 $w mark set progress "end - 1 chars"
	 $w mark gravity progress left
	 $w insert end $line $linetag
      } else {
	 $w insert end "$line\n" $linetag
      }
   }
   set extra [expr {int([$w index end]) - $maxlines}]
   if {$extra > 0} {$w delete 1.0 "$extra.0"}
   $w configure -state disabled

   # Keep the last line in view, unless the user is looking at others

   if {$atend} {$w see end}
}

#----------------------------------------------------------------------
# Handle a command that was typed into the window
#----------------------------------------------------------------------

proc xcircuit::sim::entercommand {} {
   variable history
   variable histpos
   variable stage

   set command [string trim [.ngspice.bottom.entry get]]
   if {$command == {}} return
   if {[spice status] == "busy"} {
      output "(The simulation is running.  Use \"Stop\" to interrupt it.)\n" error
      return
   }
   .ngspice.bottom.entry delete 0 end
   lappend history $command
   set histpos [llength $history]

   if {[spice status] == "init"} {
      output "(ngspice is not running.  Simulate a schematic first.)\n" error
      return
   }
   set stage command
   if {[catch {spice command $command} result]} {
      set stage idle
      output "$result\n" error
   }
}

proc xcircuit::sim::recall {step} {
   variable history
   variable histpos

   set histpos [expr {max(0, min([llength $history], $histpos + $step))}]
   .ngspice.bottom.entry delete 0 end
   .ngspice.bottom.entry insert 0 [lindex $history $histpos]
}

#----------------------------------------------------------------------
# Make a copy of a netlist that is suitable for running from xcircuit.
#
# - A testbench often has a "quit" command, for use in batch mode.  That
#   would end ngspice before there is a chance to look at the results.
# - If there is no analysis at all, find the operating point.
# - If specific values are saved, then ngspice leaves out all the others.
#
# Sets "needrun" if the netlist does not run the simulation by itself.
#----------------------------------------------------------------------

proc xcircuit::sim::prepare {infile outfile} {
   variable needrun

   set fd [open $infile r]
   set lines [split [read $fd] "\n"]
   close $fd

   set control 0
   set hascontrol 0
   set hasanalysis 0
   set hassave 0
   set depth 0
   set devices 0
   set output {}
   foreach line $lines {
      set word [string tolower [lindex [split [string trim $line]] 0]]
      switch -glob -- $word {
	 .control {set control 1 ; set hascontrol 1}
	 .endc {set control 0}
	 quit - exit {
	    if {$control} {set line "* $line"}
	 }
	 .op - .tran - .dc - .ac - .noise - .tf - .pz - .sens - .disto - .pss - .sp {
	    set hasanalysis 1
	 }
	 .save - .probe {set hassave 1}
	 .subckt {incr depth}
	 .ends {incr depth -1}
	 {[a-z]*} {if {$depth == 0 && !$control} {incr devices}}
	 .end {continue}
      }
      lappend output $line
   }
   if {$devices == 0 && !$hascontrol} {
      error "There is no circuit at the top level.  A subcircuit has to be\
		part of a circuit to be simulated."
   }
   if {!$hasanalysis && !$hascontrol} {lappend output ".op"}
   if {$hassave} {lappend output ".save all"}
   lappend output ".end"

   set fd [open $outfile w]
   puts $fd [join $output "\n"]
   close $fd
   set needrun [expr {!$hascontrol}]
}

#----------------------------------------------------------------------
# Simulate the schematic on the current page
#----------------------------------------------------------------------

proc xcircuit::simulate {{option {}}} {
   variable sim::top
   variable sim::stage
   variable sim::live
   variable sim::clear
   variable sim::tempfile

   # Stop the previous one, if there is any.  Always use a new ngspice
   # process.  It reads the file ".spiceinit" only when it starts, and it
   # would also keep the results of every simulation in memory.

   xcircuit::simstop
   spice exit
   variable sim::rawid
   set rawid {}

   # In a subcircuit, simulate the circuit that it was reached from

   set result {}
   catch {xcircuit::netlist update}
   if {[catch {set result [xcircuit::netlist get -path]}] || $result == {}} {
      error "This page is not a schematic that can be simulated."
   }
   if {[lindex $result 0] != {}} {
      error "Go to the top level of the circuit to simulate it."
   }
   set top [lindex $result 1]
   set live [expr {$option == "-live"}]
   set clear 0

   xcircuit::netlist write spice spc
   set name [lindex [split $top :] 0]
   set tempfile "[string map {{ } _} $name]_sim.spc"
   sim::prepare ${name}.spc $tempfile	;# (This may be an error)

   spice notify xcircuit::sim::notify
   spice monitor xcircuit::sim::output
   sim::clearwindow
   sim::showwindow
   set stage source
   sim::message "Simulating $top"
   if {[catch {spice source $tempfile} message]} {
      set stage idle
      error $message
   }
   return
}

#----------------------------------------------------------------------

proc xcircuit::simstop {} {
   variable sim::stage
   variable sim::live
   variable sim::timer

   set live 0
   after cancel $timer
   if {[spice status] == "busy"} {
      if {[catch {spice break}]} {spice exit}
   }
   if {$stage != "idle"} {
      set stage idle
      sim::update
      sim::message "Simulation stopped"
   }
   sim::cleanup
}

#----------------------------------------------------------------------

proc xcircuit::simclear {} {
   variable sim::clear

   variable sim::rawid

   xcircuit::simstop
   spice exit
   set rawid {}
   set clear 1
   sim::update
}

#----------------------------------------------------------------------

proc xcircuit::sim::cleanup {} {
   variable tempfile

   if {$tempfile != {}} {catch {file delete $tempfile}}
   set tempfile {}
}

#----------------------------------------------------------------------
# Draw everything again with the current values
#----------------------------------------------------------------------

proc xcircuit::sim::update {} {
   variable values

   array unset values
   catch {xcircuit::refresh}
}

#----------------------------------------------------------------------
# After an error, tell the user if there is no ".spiceinit" file.  Many
# PDKs do not work without the settings in it.
#----------------------------------------------------------------------

proc xcircuit::sim::initnote {} {
   foreach dir [list [pwd] ~] {
      foreach name {.spiceinit spice.rc} {
	 if {[file exists [file join $dir $name]]} return
      }
   }
   puts stderr "ngspice:  Note that there is no \".spiceinit\" file in [pwd]\
		or in the home directory.  The PDK may need one."
}

#----------------------------------------------------------------------
# This is called when ngspice has finished something.  "reason" is
# "done", "paused" if it was interrupted, or "exit" if it has ended.
#----------------------------------------------------------------------

proc xcircuit::sim::notify {reason} {
   variable stage
   variable needrun
   variable live
   variable interval
   variable timer
   variable top

   if {$stage == "idle"} return
   if {$reason == "paused"} return	;# See "liveupdate"

   # A command typed by the user may have changed any of the values

   if {$stage == "command" && $reason != "exit"} {
      set stage idle
      update
      return
   }

   # Show any errors

   set errors 0
   foreach line [split [spice get] "\n"] {
      if {[regexp -nocase {^\s*(fatal )?error|aborted|can't find|could ?n.t find|no such file|unknown sub} \
		$line]} {
	 puts stderr "ngspice:  [string trim $line]"
	 incr errors
      }
   }

   if {$reason == "exit"} {
      after cancel $timer
      set stage idle
      cleanup
      initnote
      message "ngspice has exited.  See the console for errors."
      return
   }

   if {$stage == "source"} {
      cleanup
      if {$needrun && $errors == 0} {
	 set stage run
	 spice run
	 if {$live} {
	    set timer [after $interval xcircuit::sim::liveupdate]
	 }
	 return
      }
   }

   after cancel $timer
   set stage idle
   refreshgraphs
   update
   if {$errors > 0} {
      initnote
      message "Simulation of $top had errors.  See the console."
   } else {
      message "Simulation of $top is done"
   }
}

#----------------------------------------------------------------------
# Show the results of ngspice in the graphs of the schematic that was simulated,
# or in one new graph.  Returns 0 if there are none.
#----------------------------------------------------------------------

proc xcircuit::sim::refreshgraphs {{handle {}}} {
   variable top

   if {[spice status] == "ready"} {catch {xcircuit::netlist update}}
   if {[spice status] != "ready" ||
		[catch {xcircuit::netlist get -path} result] ||
		[lindex $result 1] != $top} {return 0}
   set handles $handle
   if {$handle == {}} {set handles [xcircuit::graphs::onpage]}
   if {$handles == {}} {return 0}
   if {[catch {
      close [file tempfile filename xcircuit.raw]
      spice send "set filetype=binary"
      spice send "write $filename"
      foreach one $handles {xcircuit::graphs::attach $one $filename {}}
   } message]} {
      message $message
      set filename {}
   }
   catch {file delete $filename}
   xcircuit::graphs::cleanup
   return 1
}

#----------------------------------------------------------------------
# Show the operating point from a raw file in the schematic
#----------------------------------------------------------------------

proc xcircuit::sim::annotatefile {file} {
   variable rawid
   variable top
   variable clear

   set id [xcircuit::rawfile read $file op]
   xcircuit::simstop
   spice exit
   if {$rawid != {}} {catch {xcircuit::rawfile free $rawid}}
   set rawid $id
   catch {xcircuit::netlist update}
   set top [lindex [xcircuit::netlist get -path] 1]
   set clear 0
   update
}

#----------------------------------------------------------------------
# Interrupt the simulation for a moment to get values from it
#----------------------------------------------------------------------

proc xcircuit::sim::liveupdate {} {
   variable stage
   variable live
   variable interval
   variable timer
   variable top

   if {$stage != "run" || !$live} return
   if {[catch {spice break}]} return
   if {[spice status] != "ready"} return

   # If it finished just now, then "notify" does the rest

   if {[string first "interrupted" [spice get]] < 0} return

   update
   message "Simulating $top:  [engineering [spice progress]]s"
   spice resume
   set timer [after $interval xcircuit::sim::liveupdate]
}

#----------------------------------------------------------------------
# Use the units of SPICE for a number, with four digits
#----------------------------------------------------------------------

proc xcircuit::sim::engineering {value} {
   if {![string is double -strict $value]} {return $value}
   set size [expr {abs($value)}]
   if {$size < 1e-21} {return 0}
   foreach {scale unit} {1e12 T 1e9 G 1e6 Meg 1e3 k 1 {} 1e-3 m 1e-6 u 1e-9 n
		1e-12 p 1e-15 f 1e-18 a 1e-21 z} {
      if {$size >= 0.99995 * $scale} break
   }
   return "[format %.4g [expr {$value / $scale}]]$unit"
}

#----------------------------------------------------------------------
# Get a value from ngspice, as a number.
#
# If there are no results for the drawing that is on the screen, this
# is an error.  Then xcircuit keeps what was in the label, so the last
# values stay in the drawing, and are saved with it.
#----------------------------------------------------------------------

proc xcircuit::sim::number {expr} {
   variable values
   variable top

   set expr [string trim $expr]
   if {[info exists values($expr)]} {return $values($expr)}

   variable rawid
   if {$rawid != {}} {
      set name $expr
      regexp {^@.*$} $expr name
      set view {{} -1 -1e300 1e300 0}
      if {[catch {xcircuit::rawfile range $rawid $view $name} value] &&
		[catch {xcircuit::rawfile range $rawid $view "i($name)"} value]} {
	 return -code error {}
      }
      set values($expr) [lindex $value 0]
      return $values($expr)
   }
   if {[spice status] != "ready"} {return -code error {}}
   set value [string trim [spice value $expr]]

   # The result of an AC analysis has a real and an imaginary part.
   # Use the magnitude.

   if {[regexp {^([^,]+),\s*([^,]+)$} $value match re im]} {
      catch {set value [expr {hypot($re, $im)}]}
   }
   set values($expr) $value
   return $value
}

#----------------------------------------------------------------------
# Is the drawing part of the circuit that was simulated?  Returns the
# path of the subcircuit that it is, such as "x1.x2.".
#----------------------------------------------------------------------

proc xcircuit::sim::path {} {
   variable top

   if {[catch {set result [xcircuit::netlist get -up -path -quiet]}]} {
      return -code error {}
   }
   if {$result == {} || [lindex $result 1] != $top} {return -code error {}}
   return [lindex $result 0]
}

#----------------------------------------------------------------------

proc xcircuit::simvalue {expr} {
   if {$sim::clear} return
   if {[catch {sim::path}] || [catch {sim::number $expr} value]} {
      return -code error {}
   }
   return [sim::engineering $value]
}

#----------------------------------------------------------------------

proc xcircuit::sim::netvoltage {position} {
   path
   if {[catch {set net [eval xcircuit::netlist get [list $position] -up -spice \
		-quiet]}]} {
      return -code error {}
   }
   if {[llength $net] != 1} {return -code error {}}
   if {[string tolower $net] == "gnd" || $net == "0"} {return 0}
   return [number "v($net)"]
}

proc xcircuit::simnet {{position {0 0}}} {
   if {$chip::running} {
      if {[catch {chip::netvoltage $position} value]} {return -code error {}}
      return [sim::engineering $value]
   }
   if {$sim::clear} return
   if {[catch {sim::netvoltage $position} value]} {return -code error {}}
   return [sim::engineering $value]
}

#----------------------------------------------------------------------
# Name in ngspice of the current through a device
#----------------------------------------------------------------------

proc xcircuit::sim::current {name} {
   set path [string tolower [path]]
   set name [string tolower $name]
   set type [string index $name 0]
   if {$path != {}} {set name "$type.$path$name"}
   switch -- $type {
      v - e - h - l - b {return "i($name)"}
      i {return "@$name\[current\]"}
      d - m {return "@$name\[id\]"}
      q {return "@$name\[ic\]"}
   }
   return "@$name\[i\]"
}

#----------------------------------------------------------------------
# Get a value using the kind of name that xschem uses.  It puts the
# parameters of devices in "i()" or "v()".
#----------------------------------------------------------------------

proc xcircuit::sim::node {name} {
   regexp -nocase {^\s*[iv]\((@.*)\)\s*$} $name match name
   return [number [string tolower $name]]
}

proc xcircuit::sim::childvoltage {net} {return [number "v([path]$net)"]}
proc xcircuit::sim::childcurrent {name} {return [number [current $name]]}

#----------------------------------------------------------------------
# Show text from an xschem symbol which has values from a simulation in
# it.  All special characters in the text are encoded as "%<hex>", so
# that xcircuit does not try to read them as something else.  "pins" is
# the positions of the pins, and "params" is a list of names and values.
# The name of the device is the values of "class" and "index".
#----------------------------------------------------------------------

proc xcircuit::xsannotate {text pins params} {
   if {$sim::clear} return
   if {[catch {sim::annotate $text $pins $params} result]} {return -code error {}}
   return $result
}

proc xcircuit::sim::annotate {text pins params} {
   set text [subst -nocommands -novariables \
		[regsub -all {%([0-9a-f][0-9a-f])} $text {\\x\1}]]
   set path [string tolower [path]]
   array set param $params
   set param(name) "$param(class)$param(index)"
   set param(path) $path
   set command [regexp {^\s*tcleval\(} $text]

   set result {}
   while {[regexp -indices {@} $text where]} {
      set start [lindex $where 0]
      set before [string range $text 0 $start-1]
      set text [string range $text $start+1 end]

      # An escaped character is part of the text

      if {[string index $before end] == "\\"} {
	 append result [string range $before 0 end-1] "\x01"
	 continue
      }
      append result $before
      regexp {^(#\w+:)?\w*} $text word
      set text [string range $text [string length $word] end]
      if {[string index $text 0] == "\\"} {set text [string range $text 1 end]}

      if {[regexp {^#(\w+):spice_get_voltage$} $word match pin]} {
	 append result [netvoltage [lindex $pins $pin]]
      } elseif {$word == "spice_get_voltage"} {
	 set value [netvoltage [lindex $pins 0]]
	 append result [expr {$command ? $value : [engineering $value]}]
      } elseif {$word == "spice_get_diff_voltage"} {
	 set value [expr {[netvoltage [lindex $pins 0]] -
			[netvoltage [lindex $pins 1]]}]
	 append result [expr {$command ? $value : [engineering $value]}]
      } elseif {$word == "spice_get_current"} {
	 set value [number [current $param(name)]]
	 append result [expr {$command ? $value : [engineering $value]}]
      } elseif {$word == "spice_get_node"} {

	 # The rest is the name of what to get

	 append result "\x02"
      } elseif {[info exists param($word)]} {
	 append result $param($word)
      }
   }
   append result $text
   set result [string map [list "\x01" "@"] $result]

   if {[regexp {^([^\x02]*)\x02\s*(\S+)(.*)$} $result match before name after]} {
      regsub -all {\\(.)} $name {\1} name
      set value [node $name]
      if {$value == {}} return
      set result "$before[expr {$command ? $value : [engineering $value]}]$after"
   }
   if {$command} {
      set result [xcircuit::xschem::evaluate $result $path]
   }
   return $result
}

#----------------------------------------------------------------------
# These were the names of the commands before there was a menu for them
#----------------------------------------------------------------------

proc startspice {} {xcircuit::simulate -live}
proc stopspice {} {xcircuit::simstop}
