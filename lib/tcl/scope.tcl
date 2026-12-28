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
#   xcircuit::addtraces <nets> ?<scope>?
#				Add traces to a scope, by default the one that
#				is selected or the newest one.
#
# Each scope is an object of its own, which contains these parts:
#
#   the frame		a rectangle, or the bounding box if there is one
#   SCOPETRACE		one for each trace.  "net" is the name of the net,
#			"scale" the voltage of one division, and "offset" the
#			voltage at the height of this part.  "unit" is only
#			shown, such as "A" for a current.  The trace has the
#			color of this part.  It is not shown when the part is
#			above or below the frame.
#   SCOPETIME		"time" is the time of one division
#   SCOPETRIGGER	"state" is 1 while the scope is running.  "mode" is
#			"continuous", or "single" for one sweep.
#
# These are symbols in "scope.lps".  Any other symbol with the same info label
# can be used.  A division is 64 units, as long as the bars of the symbols.
# To change a scope, descend into it, or click on a part in Action mode.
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
   array set recorder {}
   array set sweep {}
   array set traces {}
   array set known {}
   array set parsed {}
}

#----------------------------------------------------------------------
# What the description of a scope means:  a dictionary with the time of a
# sweep, the mode, the handle of the trigger, if it is on, and a list of the
# traces {key net color zero unit}
#----------------------------------------------------------------------

proc xcircuit::scopes::parse {scope} {
   variable division

   lassign $scope handle name frame parts
   lassign $frame llx lly urx ury
   set result [dict create span 0 mode repeat trigger {} on 1 \
		width [expr {$urx - $llx}] traces {}]
   set time 1e-3
   foreach part $parts {
      lassign $part inst x y color text
      set values [dict create net {} scale 5 offset 0 time 1m state 1 \
		mode continuous]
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
	    set scale [xcircuit::chip::value [dict get $values scale]]
	    set offset [xcircuit::chip::value [dict get $values offset]]
	    if {![string is double -strict $scale] || $scale == 0} {
	       set scale 1.0
	    }
	    if {![string is double -strict $offset]} {set offset 0.0}
	    set unit [expr {$division / double($scale)}]
	    dict lappend result traces [list $inst,$net $net $color \
			[expr {$y - $offset * $unit}] $unit]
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
	    if {[string match -nocase s* [dict get $values mode]]} {
	       dict set result mode once
	    }
	 }
      }
   }
   dict set result span [expr {$time * ($urx - $llx) / double($division)}]
   return $result
}

#----------------------------------------------------------------------
# Make the recorder the same as the scope, and get the traces from it
#----------------------------------------------------------------------

proc xcircuit::scopes::record {handle values} {
   variable recorder
   variable sweep
   variable traces
   variable ::xcircuit::chip::names

   set rec $recorder($handle)
   set old $traces($handle)
   set traces($handle) {}
   foreach trace [dict get $values traces] {
      lassign $trace key net
      if {![info exists names($net)]} continue
      if {![dict exists $old $key] || [dict get $old $key] != $names($net)} {
	 chipmunk::record trace $rec $key $names($net)
      }
      dict set traces($handle) $key $names($net)
   }
   dict for {key net} $old {
      if {![dict exists $traces($handle) $key]} {
	 chipmunk::record untrace $rec $key
      }
   }
   set new [list [dict get $values span] [dict get $values mode]]
   if {$new != $sweep($handle)} {
      chipmunk::record start $rec {*}$new
      set sweep($handle) $new
   }
}

proc xcircuit::scopes::draw {handle values} {
   variable recorder

   set list {}
   foreach trace [dict get $values traces] {
      lassign $trace key net color zero unit
      lappend list [list $color $zero $unit [chipmunk::record get \
		$recorder($handle) $key [dict get $values width]]]
   }
   xcircuit::scope draw $handle $list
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

   set present {}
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
   set follow [expr {$position == {}}]
   if {$follow} {set position [join [xcircuit::here]]}
   set inst [xcircuit::instance make $name $position]
   if {[xcircuit::select] > 0} {xcircuit::deselect}
   if {$follow} {
      xcircuit::element $inst select
      xcircuit::move selected
   }
   return $inst
}

#----------------------------------------------------------------------
# For the menu:  ask for the nets
#----------------------------------------------------------------------

proc xcircuit::promptscope {command} {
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
   if {[catch {$command $nets} result]} {xcircuit::chip::message $result}
}

#----------------------------------------------------------------------
# Add traces.  Each one gets its own place, from the top to the bottom, with
# room for 5V.  The colors are readable on a light background.
#----------------------------------------------------------------------

proc xcircuit::addtraces {nets {scope {}}} {
   variable scopes::newest
   variable scopes::division

   set list [xcircuit::scope list]
   if {$scope == {}} {
      if {[xcircuit::select] == 1} {
	 catch {
	    set name [xcircuit::instance [xcircuit::select get] object]
	    foreach one $list {
	       if {[lindex $one 1] == $name} {set scope [lindex $one 0]}
	    }
	 }
      }
      if {$scope == {}} {
	 set scope [lindex $list end 0]
	 foreach one $list {
	    if {[lindex $one 0] == $newest} {set scope $newest}
	 }
      }
      if {$scope == {}} {error "There is no scope on any page"}
   }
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
      set y [expr {$height - 72 * ($number % 6 + 1) - 12 * ($number / 6)}]
      set color [xcircuit::color add [lindex $colors [expr {$number % 6}]]]
      set part [xcircuit::scope add $scope SCOPETRACE [list 0 $y] $color]
      xcircuit::scope set $scope $part net [list [list Text $net]]
      incr number
   }
   return
}
