#----------------------------------------------------------------------
# chipmunk.tcl
#
# Simulate the schematic with the simulators of chipmunk ("analog" and
# "diglog"), which are in the Tcl package Tclchipmunk.  The simulation
# runs all the time, and the schematic can be edited meanwhile.
#
#   xcircuit::chipload <file>	Load a .lgf file, with the values of the
#				gates
#   xcircuit::chipstart		Simulate the schematic on this page
#   xcircuit::chipstop		Stop the simulation
#   xcircuit::chipset <handle> ?<attribute> <value> ...?
#				Get or set the values of an instance
#
# A symbol is simulated if it has an info label such as
#
#	chipmunk:RESFLOAT 1=%pr.1 2=%pr.2
#
# which gives the kind of gate and the name of each of its pins.  The
# symbols in "lgf.lps" have these labels.
#
# After a change of the schematic, only the differences are sent to the
# simulator.  All other gates and nets keep their state.
#----------------------------------------------------------------------

namespace eval xcircuit::chip {
   variable running 0
   variable top {}		;# Name of the schematic that is simulated
   variable gates		;# Gate in the simulator of each instance
   variable pins		;# Net in the simulator of each "instance,pin"
   variable nets		;# Net in the simulator of each net ID
   variable kinds		;# What each symbol is: {kind {pin name ...}}
   variable values		;# Values given for each instance
   variable names		;# Net in the simulator of each name in SPICE
   variable lastnet 0
   variable lastnames 0		;# When text was drawn, in ms
   variable colors {}
   variable problems {}		;# Pins that can not be connected
   array set gates {}
   array set pins {}
   array set nets {}
   array set names {}
   array set kinds {}
   array set values {}
}

proc xcircuit::chip::message {text} {xcircuit::sim::message $text}

#----------------------------------------------------------------------
# Colors of the wires, from 0V (blue) to Vdd (red)
#----------------------------------------------------------------------

proc xcircuit::chip::color {value} {
   variable colors

   if {$colors == {}} {
      foreach name {#0000d0 #0050e0 #0090d0 #00a8a0 #00a860 #30b000 #80a800
		#b89800 #e07800 #f04800 #f00000} {
	 lappend colors [xcircuit::color add $name]
      }
   }
   if {![string is double -strict $value]} {return -1}
   set i [expr {round($value * 2.0)}]
   return [lindex $colors [expr {max(0, min(10, $i))}]]
}

#----------------------------------------------------------------------
# The text of a label, without fonts etc.
#----------------------------------------------------------------------

proc xcircuit::chip::plain {label} {
   set result {}
   foreach part $label {
      if {[lindex $part 0] == "Text"} {append result [lindex $part 1]}
   }
   return $result
}

#----------------------------------------------------------------------
# Get the circuit of the page from xcircuit.  Subcircuits are expanded.
# Sets the array "found":  For each instance, a list of the kind of gate
# and the pins with their nets.  A net is "<path>:<ID>", or the name of
# a global net.
#----------------------------------------------------------------------

proc xcircuit::chip::getcircuit {} {
   variable kinds
   variable found
   variable topnames

   array unset found
   array unset kinds
   array set result [xcircuit::netlist make -quiet]
   array set globals {}
   set topnames {}
   foreach {name id} $result(globals) {
      set name [plain $name]
      set label $name
      switch -nocase -- $name {
	 vdd {set name Vdd}
	 gnd {set name Gnd}
      }
      set globals($id) $name
      lappend topnames $label $name
   }
   array set circuits {}
   foreach circuit $result(circuit) {
      set name [dict get $circuit name]
      set circuits($name) $circuit
      foreach device [dict get $circuit devices] {
	 foreach label $device {
	    set text [plain $label]
	    if {![string match chipmunk:* $text]} continue
	    set pinlist {}
	    foreach word [lrange [split $text] 1 end] {
	       if {[regexp {^(\d+)=%p(.+)$} $word match number pin]} {
		  lappend pinlist $number $pin
	       }
	    }
	    set kinds($name) [list [string range [lindex [split $text] 0] 9 end] \
			$pinlist]
	 }
      }
   }
   if {![info exists circuits]} {error "There is no circuit on this page."}
   if {[dict exists $circuits($name) nets]} {
      foreach {id label} [dict get $circuits($name) nets] {
	 lappend topnames [plain $label] :$id
      }
   }
   expand circuits globals $name {} {}
   return $name
}

proc xcircuit::chip::expand {circuitsvar globalsvar name path ports} {
   variable kinds
   variable found
   upvar $circuitsvar circuits $globalsvar globals

   set circuit $circuits($name)
   if {![dict exists $circuit calls]} return
   foreach call [dict get $circuit calls] {
      set child [dict get $call name]
      set inst $path[dict get $call handle]
      if {![info exists circuits($child)]} continue
      set connections {}
      if {[dict exists $call ports]} {
	 foreach {port id} [dict get $call ports] {
	    if {[info exists globals($id)]} {
	       set net $globals($id)
	    } elseif {[dict exists $ports $id]} {
	       set net [dict get $ports $id]
	    } else {
	       set net $path:$id
	    }
	    dict set connections $port $net
	 }
      }
      if {[info exists kinds($child)]} {
	 lassign $kinds($child) kind pinlist
	 set names {}
	 catch {set names [dict get $circuits($child) nets]}
	 set byname {}
	 if {[dict exists $circuits($child) ports]} {
	    foreach {port id} [dict get $circuits($child) ports] {
	       if {[dict exists $names $id] && [dict exists $connections $port]} {
		  dict set byname [plain [dict get $names $id]] \
				[dict get $connections $port]
	       }
	    }
	 }
	 set pinnets {}
	 foreach {number pin} $pinlist {
	    if {[dict exists $byname $pin]} {
	       lappend pinnets $number [dict get $byname $pin]
	    }
	 }
	 set found($inst) [list $kind $pinnets]
      } else {
	 # The nets inside are known by the numbers of the subcircuit
	 set inner {}
	 if {[dict exists $circuits($child) ports]} {
	    foreach {port id} [dict get $circuits($child) ports] {
	       if {[dict exists $connections $port]} {
		  dict set inner $id [dict get $connections $port]
	       }
	    }
	 }
	 expand circuits globals $child $inst/ $inner
      }
   }
}

#----------------------------------------------------------------------
# Make the circuit in the simulator the same as the schematic.  The
# numbers of nets are different after each change.  A net keeps its name
# in the simulator, and so its voltage, if most of its pins had it before.
#----------------------------------------------------------------------

proc xcircuit::chip::sync {} {
   variable top
   variable gates
   variable pins
   variable nets
   variable found
   variable values
   variable lastnet
   variable names
   variable topnames
   variable problems

   set top [getcircuit]

   # Find the best net for each one

   array set votes {}
   foreach inst [array names found] {
      foreach {pin net} [lindex $found($inst) 1] {
	 if {[info exists votes($net)]} {
	    if {[info exists pins($inst,$pin)]} {
	       dict incr votes($net) $pins($inst,$pin)
	    }
	 } elseif {[info exists pins($inst,$pin)]} {
	    set votes($net) [dict create $pins($inst,$pin) 1]
	 } else {
	    set votes($net) {}
	 }
      }
   }
   array unset nets
   set ballots {}
   array set taken {Vdd {} Gnd {}}
   foreach net [array names votes] {
      if {![string match *:* $net]} {
	 set nets($net) $net
	 set taken($net) {}
	 continue
      }
      foreach {name number} $votes($net) {
	 lappend ballots [list $number $net $name]
      }
   }
   foreach ballot [lsort -integer -decreasing -index 0 $ballots] {
      lassign $ballot number net name
      if {[info exists nets($net)] || [info exists taken($name)]} continue
      set nets($net) $name
      set taken($name) {}
   }
   foreach net [array names votes] {
      if {![info exists nets($net)]} {set nets($net) net[incr lastnet]}
   }

   array unset names
   foreach {label net} $topnames {
      if {[info exists nets($net)]} {set names($label) $nets($net)}
   }

   # Change the circuit

   set problems {}
   foreach inst [array names gates] {
      if {![info exists found($inst)]} {
	 chipmunk::gate delete $gates($inst)
	 unset gates($inst)
	 array unset pins $inst,*
      }
   }
   foreach inst [array names found] {
      lassign $found($inst) kind pinnets
      if {![info exists gates($inst)]} {
	 if {[catch {chipmunk::gate create $kind} gate]} {
	    append problems "$gate  "
	    continue
	 }
	 set gates($inst) $gate
	 if {[info exists values($inst)]} {
	    foreach {number value} $values($inst) {
	       catch {chipmunk::gate set $gate $number $value}
	    }
	 }
      }
      foreach {pin net} $pinnets {
	 set name $nets($net)
	 if {[info exists pins($inst,$pin)] && $pins($inst,$pin) == $name} {
	    continue
	 }
	 if {[catch {chipmunk::gate connect $gates($inst) $pin $name} result]} {

	    # For example, a digital input at an analog net.  The pin is not
	    # connected to anything.  It is tried again after each change.

	    array unset pins $inst,$pin
	    append problems "$kind:  $result  "
	 } else {
	    set pins($inst,$pin) $name
	 }
      }
   }
}

#----------------------------------------------------------------------
# Show the voltages in the schematic
#----------------------------------------------------------------------

proc xcircuit::chip::show {} {
   variable nets
   variable lastnames
   variable problems

   set glow {}
   foreach {net name} [array get nets] {
      if {[regexp {^:(-?\d+)$} $net match id]} {
	 set value [chipmunk::value $name]
	 if {$value == "x"} continue
	 if {$value == "0" || $value == "1"} {set value [expr {$value * 5}]}
	 set color [color $value]
	 if {$color >= 0} {lappend glow $id $color}
      }
   }
   xcircuit::netlist glow $glow

   # Text is drawn with everything else, which takes longer

   set now [clock milliseconds]
   if {$now - $lastnames > 250} {
      set lastnames $now
      message "Simulating:  [xcircuit::sim::engineering [chipmunk::time]]s\
		$problems"
      xcircuit::refresh
   }
}

#----------------------------------------------------------------------
# Simulate for a short time, and show the result.  A schematic is often not
# complete while it is edited.  Then say why, and keep trying.
#----------------------------------------------------------------------

proc xcircuit::chip::loop {} {
   variable running
   variable top

   if {!$running} return
   set wait 5

   # Do nothing while the user is moving or drawing something.  The
   # simulation goes on with the circuit as it was.

   set quiet [string match normal* [xcircuit::eventmode]]
   if {$quiet && $top != [xcircuit::page label]} {

      # This is another page

      after 200 xcircuit::chip::loop
      return
   }
   if {[catch {
      if {$quiet && ![xcircuit::netlist valid]} {sync}
      chipmunk::runfor 20
      if {$quiet} {show}
   } result]} {
      message $result
      set wait 50
   }
   after $wait xcircuit::chip::loop
}

#----------------------------------------------------------------------

proc xcircuit::chip::init {} {
   foreach dir {/usr/local/lib /usr/lib64 /usr/lib} {
      if {[lsearch $::auto_path $dir] < 0} {lappend ::auto_path $dir}
   }
   package require Tclchipmunk
}

proc xcircuit::chipstart {} {
   variable chip::running
   variable chip::gates
   variable chip::pins

   chip::init
   chipstop
   chipmunk::clear
   array unset gates
   array unset pins
   chip::sync
   set running 1
   after idle xcircuit::chip::loop
   return
}

proc xcircuit::chipstop {} {
   variable chip::running

   set running 0
   after cancel xcircuit::chip::loop
   xcircuit::netlist glow
   return
}

#----------------------------------------------------------------------
# For the menu
#----------------------------------------------------------------------

proc xcircuit::chiptoggle {} {
   if {!$::XCOps(chipmunk)} {
      chipstop
      chip::message "Simulation stopped"
   } elseif {[catch {chipstart} result]} {
      set ::XCOps(chipmunk) false
      chipstop
      chip::message $result
   }
}

proc xcircuit::promptchipload {} {
   set file [tk_getOpenFile -title "Load a chipmunk schematic" \
		-filetypes {{{chipmunk schematics} {.lgf .lfo}} {{All files} *}}]
   if {$file == {}} return
   set ::XCOps(chipmunk) false
   if {[catch {chipload $file} result]} {chip::message $result}
}

#----------------------------------------------------------------------
# Load a .lgf file.  xcircuit reads the drawing, and chipmunk the values
# of the gates.  They are put together by the positions of the gates.
#----------------------------------------------------------------------

proc xcircuit::chipload {file} {
   variable chip::values

   chip::init
   chipstop
   xcircuit::page load $file
   array set places {}

   # A question about an element also selects it, and the parts are those
   # of the selected symbol, if there is one.

   if {[xcircuit::select] > 0} {xcircuit::deselect}
   foreach inst [xcircuit::object parts] {
      if {[xcircuit::element $inst type] != "Object Instance"} continue
      set name [xcircuit::instance $inst object]
      set places([namespace tail $name],[join [xcircuit::instance $inst center]]) \
		$inst
   }
   if {[xcircuit::select] > 0} {xcircuit::deselect}
   chipmunk::load $file
   array unset values
   foreach gate [chipmunk::gates] {
      lassign [chipmunk::gate position $gate] x y
      set kind [chipmunk::gate kind $gate]
      set place $kind,[expr {($x - 3300) * 16}]\ [expr {(3300 - $y) * 16}]
      if {![info exists places($place)]} continue
      set list {}
      set number 0
      foreach label [chipmunk::kind attributes $kind] {
	 incr number
	 lappend list $number [chipmunk::gate get $gate $number]
      }
      set values($places($place)) $list
   }
   chipmunk::clear
   return
}

#----------------------------------------------------------------------
# Get or set values of an instance, also while the simulation is running
#----------------------------------------------------------------------

proc xcircuit::chipset {inst args} {
   variable chip::gates
   variable chip::values

   if {![info exists gates($inst)]} {error "$inst is not simulated"}
   set gate $gates($inst)
   if {$args != {}} {
      chipmunk::gate set $gate {*}$args
      set list {}
      for {set i 1} {$i <= [llength [chipmunk::gate attributes $gate]] / 2} \
		{incr i} {
	 lappend list $i [chipmunk::gate get $gate $i]
      }
      set values($inst) $list
      return
   }
   return [chipmunk::gate attributes $gate]
}

#----------------------------------------------------------------------
# The voltage of the net at a position, for labels in the schematic (see
# xcircuit::simnet)
#----------------------------------------------------------------------

proc xcircuit::chip::netvoltage {position} {
   variable names

   set net [xcircuit::netlist get $position -up -spice -quiet]
   if {![info exists names($net)]} {return -code error {}}
   return [chipmunk::value $names($net)]
}
