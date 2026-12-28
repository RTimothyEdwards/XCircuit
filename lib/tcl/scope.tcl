#----------------------------------------------------------------------
# scope.tcl
#
# An oscilloscope as an xcircuit object, for the simulation with chipmunk
# (see chipmunk.tcl).  The parts of it that must be fast are in scope.c.
#
#   xcircuit::newscope ?<nets> ?<position>??
#				Make a scope with traces of these nets.
#				Without a position it follows the cursor
#				until button 1 is pressed.
#   xcircuit::addtraces <nets> ?<scope>? ?<y>?
#				Add traces to a scope, by default the one that
#				is selected, or being edited, or the newest one.
#
# Each scope is an object of its own, which contains these parts:
#
#   the frame		a rectangle, or the bounding box if there is one
#   SCOPETRACE		one for each trace.  "net" is the name of the net,
#			"scale" the value of one division, and "offset" the
#			value at the height of this part.  "unit" is only
#			shown.  If these are "auto", then the unit is that of
#			the net, and the scale is 5V, or for a current the one
#			that fits to the first sweep.  The trace has the
#			color of this part.  It is not shown when the part is
#			above or below the frame.
#   SCOPETIME		"time" is the time of one division
#   SCOPETRIGGER	"state" is 1 while the scope is running.  "mode" is
#			  continuous	   one sweep after the other
#			  single	   one sweep, now
#			  triggered	   each sweep waits until "net" crosses
#					   "level" in the direction "edge"
#			  single triggered the same, but only one sweep
#			  on reset	   a sweep when the time begins at 0
#			Without "net", it is the uppermost trace.
#
# These are symbols in "scope.lps".  Any other symbol with the same info label
# can be used.  A division is 64 units, as long as the bars of the symbols.
# To change a scope, descend into it, or click on a part in Action mode.  A
# click at the left edge of the frame asks for the net of a new trace.
#
# While a scope is running, the traces are only on the screen.  When it stops,
# they become polygons, which can be edited, saved and printed.  They are
# deleted when it starts again.  Their line width is the parameter "p_wid" of the
# scope.
#----------------------------------------------------------------------

namespace eval xcircuit::scopes {
   variable division 64
   variable recorder		;# Recorder of each scope that is running
   variable sweep		;# Time and mode of the recorder
   variable traces		;# Net in the simulator of each trace, as a
				;# dictionary for each scope
   variable known		;# Description of each scope from "scope list"
   variable parsed		;# What it means
   variable newest {}
   variable problems {}
   array set recorder {}
   array set sweep {}
   array set traces {}
   array set known {}
   array set parsed {}
}

#----------------------------------------------------------------------
# What the description of a scope means:  a dictionary with the time of a
# sweep, the mode of the recorder, the net, level and edge that start it (if
# "wait" is 1), the handle of the trigger, if it is on, and a list of traces
# {key handle net color height offset scale unit}
#----------------------------------------------------------------------

proc xcircuit::scopes::parse {scope} {
   variable division

   lassign $scope handle name frame parts
   lassign $frame llx lly urx ury
   set result [dict create span 0 mode repeat wait 0 net {} level 2.5 \
		edge rising trigger {} on 1 width [expr {$urx - $llx}] traces {}]
   set time 1e-3
   set top {}
   foreach part $parts {
      lassign $part inst x y color text
      set values [dict create net {} scale auto unit auto offset 0 time 1m \
		state 1 mode continuous level 2.5 edge rising]
      set lines [split $text \n]
      foreach line [lrange $lines 1 end] {
	 set pos [string first = $line]
	 if {$pos < 1} continue
	 dict set values [string trim [string range $line 0 $pos-1]] \
		[string trim [string range $line $pos+1 end]]
      }
      switch -- [string trim [lindex $lines 0]] {
	 scope:trace {
	    if {$y < $lly || $y > $ury} continue
	    set net [dict get $values net]
	    if {$top == {} || $y > [lindex $top 0]} {set top [list $y $net]}
	    set scale [dict get $values scale]
	    if {$scale != "auto"} {
	       set scale [xcircuit::chip::value $scale]
	       if {![string is double -strict $scale] || $scale == 0} {
		  set scale 1.0
	       }
	    }
	    set offset [xcircuit::chip::value [dict get $values offset]]
	    if {![string is double -strict $offset]} {set offset 0.0}
	    dict lappend result traces [list $inst,$net $inst $net $color $y \
			$offset $scale [dict get $values unit]]
	 }
	 scope:time {
	    set value [xcircuit::chip::value [dict get $values time]]
	    if {[string is double -strict $value] && $value > 0} {
	       set time $value
	    }
	 }
	 scope:trigger {
	    dict set result trigger $inst
	    dict set result on [expr {[dict get $values state] == 1}]
	    switch -glob -nocase -- [dict get $values mode] {
	       single* {dict set result mode once}
	       *reset* {dict set result mode reset}
	    }
	    if {[string match -nocase *triggered* [dict get $values mode]]} {
	       dict set result wait 1
	    }
	    dict set result net [dict get $values net]
	    set level [xcircuit::chip::value [dict get $values level]]
	    if {[string is double -strict $level]} {
	       dict set result level $level
	    }
	    if {[string match -nocase f* [dict get $values edge]]} {
	       dict set result edge falling
	    }
	 }
      }
   }
   if {[dict get $result net] == {}} {
      dict set result net [lindex $top 1]
   }
   dict set result span [expr {$time * ($urx - $llx) / double($division)}]
   return $result
}

#----------------------------------------------------------------------
# What the trigger waits for, as text for its symbol
#----------------------------------------------------------------------

proc xcircuit::triggertext {mode net level edge} {
   if {![string match -nocase *triggered* $mode]} return
   return [string trim "$net $edge, $level"]
}

#----------------------------------------------------------------------
# Make the recorder the same as the scope
#----------------------------------------------------------------------

proc xcircuit::scopes::record {handle values} {
   variable recorder
   variable sweep
   variable traces
   variable problems
   variable ::xcircuit::chip::names

   set rec $recorder($handle)
   set old $traces($handle)
   set traces($handle) {}
   foreach trace [dict get $values traces] {
      lassign $trace key inst net color y offset scale unit
      if {![info exists names($net)]} continue
      if {![dict exists $old $key] || [dict get $old $key] != $names($net)} {
	 chipmunk::record trace $rec $key $names($net)
      }
      dict set traces($handle) $key $names($net)

      # The unit is known when the net is connected

      if {$unit == "auto"} {
	 set unit [chipmunk::unit $names($net)]
	 if {$unit == {}} continue
	 if {$unit == "digital"} {set unit V}
	 setpart $handle $inst unit $unit
      }
      if {$scale == "auto" && $unit != "A"} {setpart $handle $inst scale 5}
   }
   dict for {key net} $old {
      if {![dict exists $traces($handle) $key]} {
	 chipmunk::record untrace $rec $key
      }
   }
   set new [list [dict get $values span] [dict get $values mode]]
   if {[dict get $values wait]} {
      set net [dict get $values net]
      if {[info exists names($net)]} {
	 lappend new $names($net)
      } else {
	 append problems "The trigger needs a net, not \"$net\".  "
	 lappend new {}
      }
      lappend new [dict get $values level] [dict get $values edge]
   }
   if {$new != $sweep($handle)} {
      chipmunk::record start $rec {*}$new
      set sweep($handle) $new
   }
}

proc xcircuit::scopes::setpart {handle inst key text} {
   xcircuit::scope set $handle $inst $key [list [list Text $text]]
}

#----------------------------------------------------------------------
# Draw the traces.  "auto" is the scale at which the highest value is up to
# one division.  It stays the same after the first complete sweep.
#----------------------------------------------------------------------

proc xcircuit::scopes::draw {handle values} {
   variable recorder
   variable division

   set list {}
   foreach trace [dict get $values traces] {
      lassign $trace key inst net color y offset scale unit
      set pieces [chipmunk::record get $recorder($handle) $key \
		[dict get $values width]]
      if {$scale == "auto"} {
	 set scale [fitscale $pieces]
	 if {$scale == {}} continue
	 if {$unit != "auto" && [lindex $pieces end end-1] == 1} {
	    setpart $handle $inst scale [xcircuit::sim::engineering $scale]
	 }
      }
      set unit [expr {$division / double($scale)}]
      lappend list [list $color [expr {$y - $offset * $unit}] $unit $pieces]
   }
   xcircuit::scope draw $handle $list
}

proc xcircuit::scopes::fitscale {pieces} {
   set highest 0
   foreach piece $pieces {
      foreach {time value} $piece {
	 if {abs($value) > $highest} {set highest [expr {abs($value)}]}
      }
   }
   if {$highest < 1e-18} return
   set power [expr {pow(10, floor(log10($highest)))}]
   foreach digit {1 2 5 10} {
      if {$highest <= $digit * $power * 1.05} break
   }
   return [expr {$digit * $power}]
}

#----------------------------------------------------------------------
# Start and stop a scope.  It is tried again later if the scope can't be
# changed at the moment, because somebody is editing it.
#----------------------------------------------------------------------

proc xcircuit::scopes::start {handle} {
   variable recorder
   variable sweep
   variable traces

   if {![xcircuit::scope thaw $handle]} return
   set recorder($handle) [chipmunk::record create]
   set sweep($handle) {}
   set traces($handle) {}
}

proc xcircuit::scopes::stop {handle} {
   variable recorder

   if {![xcircuit::scope freeze $handle]} {return 0}
   catch {chipmunk::record delete $recorder($handle)}
   unset recorder($handle)
   return 1
}

#----------------------------------------------------------------------
# Update all scopes on all pages.  This is called regularly while the
# simulation is running.
#----------------------------------------------------------------------

proc xcircuit::scopes::update {} {
   variable recorder
   variable known
   variable parsed
   variable problems

   set present {}
   set problems {}
   foreach scope [xcircuit::scope list] {
      set handle [lindex $scope 0]
      lappend present $handle
      if {![info exists known($handle)] || $known($handle) ne $scope} {
	 set known($handle) $scope
	 set parsed($handle) [parse $scope]
      }
      set values $parsed($handle)
      if {[dict get $values on]} {
	 if {![info exists recorder($handle)]} {start $handle}
	 if {![info exists recorder($handle)]} continue
	 record $handle $values
	 draw $handle $values

	 # The end of a single sweep

	 if {![chipmunk::record running $recorder($handle)] && [stop $handle]} {
	    set trigger [dict get $values trigger]
	    if {$trigger != {}} {
	       xcircuit::scope set $handle $trigger state 0
	    }
	 }
      } elseif {[info exists recorder($handle)]} {
	 if {[chipmunk::record running $recorder($handle)]} {
	    draw $handle $values
	    chipmunk::record stop $recorder($handle)
	 }
	 stop $handle
      }
   }
   foreach handle [array names known] {
      if {$handle in $present} continue
      if {[info exists recorder($handle)]} {
	 chipmunk::record delete $recorder($handle)
	 unset recorder($handle)
      }
      unset known($handle) parsed($handle)
   }
}

#----------------------------------------------------------------------
# The simulation has ended, but the triggers stay on for the next one
#----------------------------------------------------------------------

proc xcircuit::scopes::finish {} {
   variable recorder

   set again 0
   after cancel xcircuit::scopes::finish
   foreach handle [array names recorder] {
      if {[catch {stop $handle} done]} {
	 unset recorder($handle)		;# It was deleted
      } elseif {!$done} {
	 set again 1
      }
   }
   if {$again} {after 200 xcircuit::scopes::finish}
   xcircuit::scope update
}

#----------------------------------------------------------------------
# Make a new scope
#----------------------------------------------------------------------

proc xcircuit::newscope {{nets {}} {position {}}} {
   variable scopes::newest
   variable scopes::division

   if {[xcircuit::select] > 0} {xcircuit::deselect}
   lassign [xcircuit::scope new scope1 [expr {10 * $division}] \
		[expr {7 * $division}]] newest name
   if {[catch {xcircuit::scope add $newest SCOPETIME {0 -16}}]} {
      xcircuit::library load scope.lps
      xcircuit::scope add $newest SCOPETIME {0 -16}
   }
   xcircuit::scope add $newest SCOPETRIGGER [list [expr {8 * $division}] -36]
   addtraces $nets $newest
   if {$position == {}} {return [xcircuit::scope place $newest]}
   set inst [xcircuit::instance make $name $position]
   if {[xcircuit::select] > 0} {xcircuit::deselect}
   return $inst
}

#----------------------------------------------------------------------
# For the menu:  ask for the nets
#----------------------------------------------------------------------

proc xcircuit::promptscope {what {y {}}} {
   if {$what == "new"} {
      set command xcircuit::newscope
   } elseif {[catch scopes::find scope]} {
      xcircuit::chip::message $scope
      return
   } else {
      set command [list xcircuit::scopes::addto $scope $y]
   }
   askscope $command
}

proc xcircuit::askscope {command} {
   global XCOps

   set XCOps(dialog) scope
   xcircuit::removedialogline textent2 dialog
   .dialog.textent.title.field configure -text \
		"Names of the nets to show, separated by spaces:"
   .dialog.textent.txt delete 0 end
   .dialog.bbar.apply configure -command [list xcircuit::applyscope $command]
   xcircuit::popupdialog
}

proc xcircuit::applyscope {command} {
   set nets [regexp -all -inline {\S+} [.dialog.textent.txt get]]
   if {[catch {{*}$command $nets} result]} {xcircuit::chip::message $result}
}

proc xcircuit::scopes::addto {scope y nets} {xcircuit::addtraces $nets $scope $y}

#----------------------------------------------------------------------
# The scope that is selected, or that is being edited, or the newest one
#----------------------------------------------------------------------

proc xcircuit::scopes::find {} {
   variable newest

   set list [xcircuit::scope list]
   if {$list == {}} {
      error "There is no scope.  Make one with \"New scope\"."
   }
   set result [lindex $list end 0]
   foreach scope $list {
      if {[lindex $scope 0] == $newest} {set result $newest}
   }

   # This is the name of the selected object, if there is one

   if {[catch {xcircuit::object name} name]} {return $result}
   foreach scope $list {
      if {[lindex $scope 1] == [lindex $name 0]} {set result [lindex $scope 0]}
   }
   return $result
}

#----------------------------------------------------------------------
# Action of a scope where it has no part:  at the left edge of the frame, make
# a new trace at this height.  The position is snapped to 1/8 division.
#----------------------------------------------------------------------

proc xcircuit::scopeclick {inst x y} {
   set name [lindex [xcircuit::instance $inst object] 0]
   if {[xcircuit::select] > 0} {xcircuit::deselect}
   foreach scope [xcircuit::scope list] {
      if {[lindex $scope 1] != $name} continue
      lassign [lindex $scope 2] left bottom right top
      if {$y < $bottom || $y > $top || $x > $left + 24} return
      askscope [list xcircuit::scopes::addto [lindex $scope 0] \
		[expr {8 * round($y / 8.0)}]]
      return
   }
}

#----------------------------------------------------------------------
# Action of the trigger
#----------------------------------------------------------------------

proc xcircuit::scopetrigger {inst} {
   variable chip::running

   xcircuit::toggle $inst
   if {$running || [xcircuit::getparam $inst state] != 1} return
   if {[xcircuit::scope circuit]} {
      chip::message "The simulation is not running.  The scope starts with it."
   } else {
      chip::message "There is no circuit to simulate."
   }
}

#----------------------------------------------------------------------
# The scale of a trace as text, for its symbol.  "auto" is not known yet.
#----------------------------------------------------------------------

proc xcircuit::scaletext {scale unit} {
   if {$scale == "auto" || $unit == "auto"} {return $scale}
   return $scale$unit
}

#----------------------------------------------------------------------
# Add traces.  Each one gets its own place, from the top to the bottom, with
# room for 5V.  The colors are readable on a light background.
#----------------------------------------------------------------------

proc xcircuit::addtraces {nets {scope {}} {y {}}} {
   variable scopes::newest
   variable scopes::division

   set list [xcircuit::scope list]
   if {$scope == {}} {set scope [scopes::find]}
   set height [expr {7 * $division}]
   set number 0
   foreach one $list {
      if {[lindex $one 0] != $scope} continue
      lassign [lindex $one 2] llx bottom urx height
      foreach part [lindex $one 3] {
	 if {[string match scope:trace* [lindex $part 4]]} {incr number}
      }
   }
   if {[xcircuit::select] > 0} {xcircuit::deselect}
   set colors {#0000d0 #c00000 #007a00 #b05a00 #8000a0 #006a80}
   foreach net $nets {
      if {$y == {}} {
	 set place [expr {$height - 72 * ($number % 6 + 1) - 12 * ($number / 6)}]
      } else {
	 set place $y
	 incr y -72
      }
      set color [xcircuit::color add [lindex $colors [expr {$number % 6}]]]
      set part [xcircuit::scope add $scope SCOPETRACE [list 0 $place] $color]
      xcircuit::scope set $scope $part net [list [list Text $net]]
      incr number
   }
   xcircuit::scope update
   return
}
