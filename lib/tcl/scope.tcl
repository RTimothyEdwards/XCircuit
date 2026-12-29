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
#			above or below the frame.  A click on its dot turns on
#			one or two level bars for this trace.
#   SCOPETIME		"time" is the time of one division
#   SCOPETRIGGER	"state" is 1 while the scope is running.  "mode" is
#			  continuous	   one sweep after the other
#			  single	   one sweep, now
#			  triggered	   each sweep waits until "net" crosses
#					   "level" in the direction "edge"
#			  single triggered the same, but only one sweep
#			  on reset	   a sweep when the time begins at 0
#			Without "net", it is the uppermost trace.  The light
#			is off while the trigger waits.
#   SCOPEBARS		button for no, one or two time bars
#   SCOPEBAR		a time bar
#   SCOPELEVEL		a level bar, which shows the value of the trace "net"
#			at its height.  The first one begins at the highest
#			value of the trace, and the second one at the lowest.
#   SCOPEROW		one row of the table with the values at the bars.
#			The rows are made and deleted with the bars.
#
# These are symbols in "scope.lps".  Any other symbol with the same info label
# can be used.  A division is 64 units, as long as the bars of the symbols.
# To change a scope, descend into it, or click on a part in Action mode.  A
# click at the left edge of the frame asks for the net of a new trace.  A click
# elsewhere in the frame moves the nearest time bar there, or, if there is
# none, the nearest level bar.  The bars can also be dragged.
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
   variable stopped		;# Recorder of each scope that has stopped,
				;# which still has the values
   variable shown		;# Text that is shown, "part,key"
   variable lastshown 0		;# When the values were shown, in ms
   variable begun		;# Number of sweeps, and when the last one was
				;# seen (in ms), of each scope that is running
   array set begun {}
   array set stopped {}
   array set shown {}
   array set recorder {}
   array set sweep {}
   array set traces {}
   array set known {}
   array set parsed {}
}

#----------------------------------------------------------------------
# What the description of a scope means:  a dictionary with the time of a
# sweep, the mode of the recorder, the net, level and edge that start it (if
# "wait" is 1), the handle of the trigger, if it is on, a list of traces
# {key handle net color height offset scale unit}, a list of time bars {name
# handle x y}, a list of level bars {name handle x y net color}, a list of the rows of
# the table {-y handle x color}, and the frame
#----------------------------------------------------------------------

proc xcircuit::scopes::fields {text} {
   set values {}
   foreach line [lrange [split $text \n] 1 end] {
      set pos [string first = $line]
      if {$pos < 1} continue
      dict set values [string trim [string range $line 0 $pos-1]] \
		[string trim [string range $line $pos+1 end]]
   }
   return $values
}

proc xcircuit::scopes::parse {scope} {
   variable division

   lassign $scope handle name frame parts
   lassign $frame llx lly urx ury
   set result [dict create span 0 mode repeat wait 0 net {} level 2.5 \
		edge rising trigger {} on 1 width [expr {$urx - $llx}] traces {} \
		bars {} levels {} rows {} frame $frame]
   set time 1e-3
   set top {}
   set nodes {}
   foreach part $parts {
      lassign $part inst x y color text
      set values [dict merge [dict create net {} scale auto unit auto offset 0 \
		time 1m state 1 mode continuous level 2.5 edge rising name {}] \
		[fields $text]]
      switch -- [string trim [lindex [split $text \n] 0]] {
	 scope:graph {
	    set graph $values
	    set axes $inst
	 }
	 scope:node {
	    lappend nodes [list $inst $x $y $color [dict get $values net]]
	 }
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
	 scope:bar {
	    dict lappend result bars [list [dict get $values name] $inst $x $y]
	 }
	 scope:level {
	    dict lappend result levels [list [dict get $values name] $inst $x \
			$y [dict get $values net] $color]
	 }
	 scope:row {dict lappend result rows [list [expr {-$y}] $inst $x $color]}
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
   foreach key {bars levels} {
      dict set result $key [lsort -index 0 [dict get $result $key]]
   }
   dict set result rows [lsort -integer -index 0 [dict get $result rows]]
   dict set result span [expr {$time * ($urx - $llx) / double($division)}]
   if {[info exists graph]} {
      return [xcircuit::graphs::complete $handle $result $graph $axes $nodes]
   }
   return $result
}

#----------------------------------------------------------------------
# What the trigger waits for, as text for its symbol
#----------------------------------------------------------------------

proc xcircuit::triggertext {mode net level edge {status {}}} {
   if {[string match -nocase *triggered* $mode]} {
      set status [string trim "$net $edge, $level   $status"]
   }
   return $status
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
   forget $handle
   set recorder($handle) [chipmunk::record create]
   set sweep($handle) {}
   set traces($handle) {}
}

proc xcircuit::scopes::stop {handle} {
   variable recorder
   variable begun
   variable stopped

   if {![xcircuit::scope freeze $handle]} {return 0}
   forget $handle
   unset -nocomplain begun($handle)
   catch {
      foreach scope [xcircuit::scope list] {
	 if {[lindex $scope 0] == $handle} {
	    showtrigger $handle [parse $scope]
	 }
      }
   }
   set stopped($handle) $recorder($handle)
   unset recorder($handle)
   return 1
}

# The light of the trigger is off while the recorder waits for the next sweep.
# With many triggers it does not flicker, because it stays on for half a second.

proc xcircuit::scopes::showtrigger {handle values} {
   variable recorder
   variable begun

   set trigger [dict get $values trigger]
   if {$trigger == {}} return
   set active 1
   if {[info exists recorder($handle)] &&
		[chipmunk::record running $recorder($handle)]} {
      lassign [chipmunk::record state $recorder($handle)] number waiting
      set now [clock milliseconds]
      if {![info exists begun($handle)]} {
	 set begun($handle) [list 0 0]
      }
      if {$number != [lindex $begun($handle) 0]} {
	 set begun($handle) [list $number $now]
      }
      if {$waiting && $now - [lindex $begun($handle) 1] > 500} {set active 0}
   }
   show $handle $trigger _active $active
   show $handle $trigger _status [expr {$active ? {} : "waiting"}]
}

proc xcircuit::scopes::forget {handle} {
   variable stopped

   if {![info exists stopped($handle)]} return
   catch {chipmunk::record delete $stopped($handle)}
   unset stopped($handle)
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
      if {[xcircuit::graphs::isgraph $scope]} continue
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
	 showtrigger $handle $values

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
   showvalues 250
   foreach handle [array names known] {
      if {$handle in $present} continue
      forget $handle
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
   lassign [xcircuit::scope new scope1 [expr {20 * $division}] \
		[expr {14 * $division}]] newest name
   if {[catch {xcircuit::scope add $newest SCOPETIME {0 -16}}]} {
      xcircuit::library load scope.lps
      xcircuit::scope add $newest SCOPETIME {0 -16}
   }
   xcircuit::scope add $newest SCOPEBARS {180 -36}
   xcircuit::scope add $newest SCOPETRIGGER [list [expr {18 * $division}] -36]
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
# Action of a scope where it has no part.  At the left edge of the frame, make
# a new trace at this height, which is snapped to 1/8 division.  Elsewhere in
# the frame, move a bar.
#----------------------------------------------------------------------

proc xcircuit::scopeclick {inst x y} {
   set name [lindex [xcircuit::instance $inst object] 0]
   if {[xcircuit::select] > 0} {xcircuit::deselect}
   foreach scope [xcircuit::scope list] {
      if {[lindex $scope 1] != $name} continue
      set handle [lindex $scope 0]
      lassign [lindex $scope 2] left bottom right top
      if {$y < $bottom || $y > $top || $x > $right} return
      if {$x > $left + 24} {
	 scopes::movebar $handle [scopes::parse $scope] $x $y
      } else {
	 askscope [list xcircuit::scopes::addto $handle \
		[expr {8 * round($y / 8.0)}]]
      }
      return
   }
}

proc xcircuit::scopes::movebar {handle values x y} {
   set bars [dict get $values bars]
   set levels [dict get $values levels]
   if {$bars != {}} {
      lassign [nearest $bars 2 $x] name bar oldx oldy
      xcircuit::scope move $handle $bar [list $x $oldy]
      xcircuit::scope drag $handle $bar x
   } elseif {$levels != {}} {
      lassign [nearest $levels 3 $y] name bar oldx oldy
      xcircuit::scope move $handle $bar [list $oldx $y]
      xcircuit::scope drag $handle $bar y
   } else {
      xcircuit::chip::notice "Turn on time bars, or level bars at the dot of a trace, to measure."
      return
   }
   showvalues
   xcircuit::scope update
}

proc xcircuit::scopes::nearest {list index position} {
   set best {}
   foreach item $list {
      set distance [expr {abs([lindex $item $index] - $position)}]
      if {$best == {} || $distance < $least} {
	 set best $item
	 set least $distance
      }
   }
   return $best
}

#----------------------------------------------------------------------
# Action of a trace:  A click on its dot is for the level bars.  Elsewhere,
# show the parameters.
#----------------------------------------------------------------------

proc xcircuit::traceclick {inst x y} {
   if {abs($x + 16) > 14 || abs($y - 32) > 14} {
      editparams $inst
      return
   }
   set part [lindex [split $inst /] end]
   if {[xcircuit::select] > 0} {xcircuit::deselect}
   foreach scope [xcircuit::scope list] {
      set values [scopes::parse $scope]
      foreach trace [dict get $values traces] {
	 if {[lindex $trace 1] != $part} continue
	 scopes::levelbars [lindex $scope 0] $values $trace
	 scopes::showvalues
	 xcircuit::scope update
	 return
      }
   }
}

#----------------------------------------------------------------------
# Action of a bar
#----------------------------------------------------------------------

proc xcircuit::scopedrag {inst} {
   set bar [lindex [split $inst /] end]
   foreach scope [xcircuit::scope list] {
      foreach part [lindex $scope 3] {
	 if {[lindex $part 0] != $bar} continue
	 xcircuit::scope drag [lindex $scope 0] $bar \
		[expr {[string match scope:bar* [lindex $part 4]] ? "x" : "y"}]
	 return
      }
   }
}

# This is called while it is dragged, and at the end

proc xcircuit::scopes::dragged {end} {
   showvalues
   xcircuit::scope update
}

# A new part, for which nothing is shown yet

proc xcircuit::scopes::newpart {handle symbol position {color -1} {scale 1}} {
   variable shown

   set inst [xcircuit::scope add $handle $symbol $position $color $scale]
   array unset shown $inst,*
   return $inst
}

#----------------------------------------------------------------------
# Action of the button for time bars:  one more bar, or none after two
#----------------------------------------------------------------------

proc xcircuit::scopebars {inst} {
   set button [lindex [split $inst /] end]
   if {[xcircuit::select] > 0} {xcircuit::deselect}
   foreach scope [xcircuit::scope list] {
      foreach part [lindex $scope 3] {
	 if {[lindex $part 0] != $button} continue
	 set handle [lindex $scope 0]
	 set values [scopes::parse $scope]
	 scopes::setpart $handle $button _count \
			[scopes::timebars $handle $values]
	 scopes::showvalues
	 xcircuit::scope update
	 return
      }
   }
}

proc xcircuit::scopes::timebars {handle values} {
   set bars [dict get $values bars]
   lassign [dict get $values frame] left bottom right top
   set count [llength $bars]
   if {$count >= 2} {
      foreach bar $bars {xcircuit::scope remove $handle [lindex $bar 1]}
      return 0
   }
   set name [expr {[lindex $bars 0 0] == "A" ? "B" : "A"}]
   set x [expr {$left + ($right - $left) * ($name == "A" ? 1 : 2) / 3}]
   set bar [newpart $handle SCOPEBAR [list $x $top] -1 [partsize $values]]
   setpart $handle $bar name $name
   return [incr count]
}

# The same for the level bars of one trace.  The first one begins at its highest
# value, and the second one at the lowest.

proc xcircuit::scopes::levelbars {handle values trace} {
   lassign $trace key inst net color height offset scale unit
   lassign [dict get $values frame] left bottom right top
   set bars [lsearch -all -inline -exact -index 4 [dict get $values levels] $net]
   if {[llength $bars] >= 2} {
      foreach bar $bars {xcircuit::scope remove $handle [lindex $bar 1]}
      return
   }
   set name [expr {[lindex $bars 0 0] == "1" ? 2 : 1}]
   set y [expr {$name == 1 ? $height + 64 : $height}]
   set range [range $handle $values $trace]
   if {$range != {} && $scale != "auto"} {
      set y [expr {round([toheight $trace [lindex $range $name-1] \
		[islog $values]])}]
   }
   set y [expr {max($bottom, min($top, $y))}]
   set bar [newpart $handle SCOPELEVEL [list $right $y] $color \
		[partsize $values]]
   setpart $handle $bar name $name
   setpart $handle $bar net $net
}

# The highest and the lowest value of a trace, or {}

proc xcircuit::scopes::range {handle values trace} {
   variable recorder
   variable stopped

   lassign [dict get $values frame] left bottom right top
   set list {}
   if {[dict exists $values graph]} {
      set list [xcircuit::graphs::range $handle $values $trace]
   }
   foreach array {recorder stopped} {
      if {[info exists ${array}($handle)] && $list == {}} {
	 catch {
	    foreach piece [chipmunk::record get [set ${array}($handle)] \
			[lindex $trace 0] 500] {
	       foreach {time value} $piece {lappend list $value}
	    }
	 }
      }
   }
   if {$list == {}} {
      for {set x $left} {$x <= $right} {incr x 8} {
	 set value [valueat $handle $values $trace $x]
	 if {$value != {}} {lappend list $value}
      }
   }
   if {$list == {}} return
   set list [lsort -real $list]
   return [list [lindex $list end] [lindex $list 0]]
}

#----------------------------------------------------------------------
# The value of a trace at the position x, or {} if there is none.  It comes
# from the simulator.  If the drawing was loaded from a file, it is measured on
# the drawn trace.
#----------------------------------------------------------------------

proc xcircuit::scopes::valueat {handle values trace x} {
   variable recorder
   variable stopped
   variable division

   lassign $trace key inst net color height offset scale unit
   lassign [dict get $values frame] left bottom right top
   set position [expr {($x - $left) / double($right - $left)}]
   if {[dict exists $values graph]} {
      set value [xcircuit::graphs::valueat $handle $values $trace $x]
      if {$value == "none"} return
      if {$value != {}} {return $value}
   }
   foreach list {recorder stopped} {
      if {[info exists ${list}($handle)]} {
	 if {![catch {chipmunk::record value [set ${list}($handle)] $key \
			$position} value]} {return $value}
      }
   }
   set y [xcircuit::scope height $handle $color $x]
   if {$y == {} || $scale == "auto"} return
   return [tovalue $trace $y [islog $values]]
}

proc xcircuit::scopes::tovalue {trace y {log 0}} {
   variable division

   lassign $trace key inst net color height offset scale unit
   set value [expr {$offset + ($y - $height) * $scale / double($division)}]
   return [expr {$log ? pow(10, $value) : $value}]
}

# Only graphs can have a logarithmic axis

proc xcircuit::scopes::islog {values} {
   return [expr {[dict exists $values graph] && [dict get $values graph logy] &&
		![dict get $values graph digital]}]
}

proc xcircuit::scopes::toheight {trace value {log 0}} {
   variable division

   lassign $trace key inst net color height offset scale unit
   if {$log} {set value [expr {log10(max($value, 1e-35))}]}
   return [expr {$height + ($value - $offset) * $division / double($scale)}]
}

#----------------------------------------------------------------------
# Show the values at the bars, if this was not done in the last "interval" ms.
# This is only text, which does not count as a change of the drawing.
#----------------------------------------------------------------------

proc xcircuit::scopes::showvalues {{interval 0}} {
   variable lastshown

   set now [clock milliseconds]
   if {$now - $lastshown < $interval} return
   set lastshown $now
   foreach scope [xcircuit::scope list] {
      set values [parse $scope]

      # The scope may be edited at the moment.  Then try it again later.

      catch {showtable [lindex $scope 0] $values}
   }
}

proc xcircuit::scopes::showtable {handle values} {
   lassign [dict get $values frame] left bottom right top
   set bars [lrange [dict get $values bars] 0 1]
   set levels [dict get $values levels]
   set size [partsize $values]
   set table {}

   # The bars are as long as the frame, and at its edge

   foreach bar [dict get $values bars] {
      lassign $bar name inst x y
      if {$y != $top} {xcircuit::scope move $handle $inst [list $x $top]}
      shownumber $handle $inst p_yps [expr {round(($bottom - $top) / $size)}]
   }
   foreach bar [dict get $values levels] {
      lassign $bar name inst x y
      if {$x != $right} {xcircuit::scope move $handle $inst [list $right $y]}
      shownumber $handle $inst p_xps [expr {round(($left - $right) / $size)}]
   }
   if {$bars != {}} {
      set names {}
      set times {}
      set axis Time
      set second s
      if {[dict exists $values graph]} {
	 lassign [xcircuit::graphs::axis $values] axis second
	 if {[string length $axis] > 9} {set axis Sweep}
      }
      foreach bar $bars {
	 lassign $bar name inst x
	 lappend names $name
	 if {[dict exists $values graph]} {
	    lappend times [xcircuit::graphs::axisvalue $values $x]
	 } else {
	    lappend times [expr {($x - $left) * [dict get $values span] /
			double($right - $left)}]
	 }
      }
      set difference {}
      if {[llength $bars] == 2} {
	 lappend names [lindex $names 1]-[lindex $names 0]
	 set time [expr {[lindex $times 1] - [lindex $times 0]}]
	 set difference [quantity $time $second]
	 if {$time != 0 && $second == "s"} {
	    append difference " ([quantity [expr {abs(1.0 / $time)}] Hz])"
	 }
      }
      lappend table [list -1 {} {*}$names]
      lappend table [list -1 $axis [quantity [lindex $times 0] $second] \
		[quantity [lindex $times 1] $second] $difference]
      foreach trace [dict get $values traces] {
	 lassign $trace key inst net color height offset scale unit
	 set measured {}
	 foreach bar $bars {
	    lappend measured [valueat $handle $values $trace [lindex $bar 2]]
	 }
	 lassign $measured a b
	 set difference {}
	 if {$a != {} && $b != {}} {
	    set difference [quantity [expr {$b - $a}] $unit]
	 }
	 lappend table [list $color [shortname $values $net] [quantity $a $unit] \
		[quantity $b $unit] $difference]
      }
   }

   # The level bars show their own values.  The table shows the difference if a
   # trace has two of them.  Bars of traces that are gone are deleted.

   set differences {}
   foreach trace [dict get $values traces] {
      lassign $trace key inst net color height offset scale unit
      set measured {}
      set rest {}
      foreach bar $levels {
	 if {[lindex $bar 4] != $net} {
	    lappend rest $bar
	    continue
	 }
	 lassign $bar name part x y barnet barcolor
	 if {$barcolor != $color} {
	    xcircuit::scope move $handle $part [list $x $y] $color
	 }
	 set value {}
	 if {$scale != "auto"} {
	    set value [tovalue $trace $y [islog $values]]
	 }
	 show $handle $part _value [quantity $value $unit]
	 lappend measured $value
      }
      set levels $rest
      show $handle $inst _levels [llength $measured]
      if {[llength $measured] != 2 || {} in $measured} continue
      lassign $measured a b
      lappend differences [list $color [shortname $values $net] [quantity $a $unit] \
		[quantity $b $unit] [quantity [expr {$a - $b}] $unit]]
   }
   foreach bar $levels {xcircuit::scope remove $handle [lindex $bar 1]}
   if {$differences != {}} {
      lappend table {-1 Level 1 2 1-2} {*}$differences
   }
   showrows $handle $values $table
}

# The scale of bars and text, which is 1 for a scope

proc xcircuit::scopes::partsize {values} {
   if {![dict exists $values graph]} {return 1.0}
   lassign [dict get $values frame] left bottom right top
   return [xcircuit::graphs::textsize [dict get $values graph] \
		[expr {$right - $left}] [expr {$top - $bottom}]]
}

proc xcircuit::scopes::shortname {values net} {
   if {![dict exists $values graph]} {return $net}
   return [dict get [xcircuit::graphs::parsenode $net] name]
}

# Make as many rows as there are in the table, and set their text

proc xcircuit::scopes::showrows {handle values table} {
   lassign [dict get $values frame] left bottom right top
   set rows [dict get $values rows]
   set size [partsize $values]
   set start [list $left [expr {$bottom - 130}]]
   if {[dict exists $values graph]} {

      # There can be something below a graph, so it is inside of the frame

      set start [list [expr {round($left + 12 * $size)}] \
		[expr {round($top - 24 * $size)}]]
   }
   while {[llength $rows] > [llength $table]} {
      xcircuit::scope remove $handle [lindex $rows end 1]
      set rows [lrange $rows 0 end-1]
   }
   foreach line $table {
      lassign $line color name a b difference
      if {$rows != {}} {
	 set rows [lassign $rows row]
	 lassign $row y inst x oldcolor
	 set y [expr {-$y}]
	 if {$oldcolor != $color} {
	    xcircuit::scope move $handle $inst [list $x $y] $color
	 }
      } else {
	 if {[info exists y]} {
	    set y [expr {round($y - ($size == 1 ? 26 : 30 * $size))}]
	 } else {
	    lassign $start x y
	 }
	 set inst [newpart $handle SCOPEROW [list $x $y] $color $size]
      }
      foreach key {name a b difference} {show $handle $inst _$key [set $key]}
   }
}

proc xcircuit::scopes::show {handle inst key text} {
   variable shown

   if {[info exists shown($inst,$key)] && $shown($inst,$key) eq $text} return
   xcircuit::scope show $handle $inst $key [list [list Text $text]]
   set shown($inst,$key) $text
}

proc xcircuit::scopes::shownumber {handle inst key number} {
   variable shown

   if {[info exists shown($inst,$key)] && $shown($inst,$key) == $number} return
   xcircuit::scope show $handle $inst $key $number
   set shown($inst,$key) $number
}

proc xcircuit::scopes::quantity {value unit} {
   if {$value == {}} return
   if {$unit == "auto"} {set unit {}}
   return [xcircuit::sim::engineering $value]$unit
}

#----------------------------------------------------------------------
# Action of the trigger.  A click on the text below the button shows the
# parameters, such as the mode.
#----------------------------------------------------------------------

proc xcircuit::scopetrigger {inst {x 0} {y 0}} {
   variable chip::running

   if {$y < -22} {
      editparams $inst
      return
   }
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
# Add traces.  Each one gets its own place, from the top to the bottom.  When
# these are used up, there are places between them.  The colors are readable on
# a light background.
#----------------------------------------------------------------------

proc xcircuit::addtraces {nets {scope {}} {y {}}} {
   variable scopes::newest
   variable scopes::division

   set list [xcircuit::scope list]
   if {$scope == {}} {set scope [scopes::find]}
   foreach one $list {
      if {[lindex $one 0] == $scope && [graphs::isgraph $one]} {
	 return [graphs::addtraces $one $nets]
      }
   }
   set height [expr {14 * $division}]
   set bottom 0
   set number 0
   foreach one $list {
      if {[lindex $one 0] != $scope} continue
      lassign [lindex $one 2] llx bottom urx height
      foreach part [lindex $one 3] {
	 if {[string match scope:trace* [lindex $part 4]]} {incr number}
      }
   }
   if {[xcircuit::select] > 0} {xcircuit::deselect}
   set places [expr {max(1, ($height - $bottom) / 144)}]
   set colors {#0000d0 #c00000 #007a00 #b05a00 #8000a0 #006a80}
   foreach net $nets {
      if {$y == {}} {
	 set turn [expr {$number / $places}]
	 set place [expr {$height - 72 - 144 * ($number % $places) -
			72 * ($turn % 2) - 12 * ($turn / 2)}]
      } else {
	 set place $y
	 incr y -72
      }
      set color [xcircuit::color add [lindex $colors [expr {$number % 6}]]]
      set part [scopes::newpart $scope SCOPETRACE [list 0 $place] $color]
      xcircuit::scope set $scope $part net [list [list Text $net]]
      incr number
   }
   xcircuit::scope update
   return
}
