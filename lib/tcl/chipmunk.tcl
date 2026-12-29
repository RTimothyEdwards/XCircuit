#----------------------------------------------------------------------
# chipmunk.tcl
#
# Simulate the schematic with the simulators of chipmunk ("analog" and
# "diglog"), which are in the Tcl package Tclchipmunk.  The simulation
# runs all the time, and the schematic can be edited meanwhile.
#
#   xcircuit::chipload <file>	Load a .lgf file.  This is the same as
#				"page load", with an error if the values of
#				the gates can not be loaded.
#   xcircuit::chipstart		Simulate the schematic on this page
#   xcircuit::chipstop		Stop the simulation
#   xcircuit::chipreset		Begin again at time 0
#   xcircuit::chipset <handle> ?<attribute> <value> ...?
#				Get or set the values of an instance
#
# A symbol is simulated if it has an info label such as
#
#	chipmunk:NFET7T 1=%pG 2=%pD 3=%pS
#	M=1
#	W=6
#	L=4
#
# The first line gives the kind of gate and the name of each of its pins.
# Each other line sets an attribute of the gate.  The values are normally
# parameters, so that each instance has its own.  They can be edited in the
# symbol, in other labels with the same parameter, or in the parameter
# window.  The name of an attribute is the text that chipmunk shows, without
# anything in parentheses, in upper or lower case.  A number at its beginning
# is the number of the attribute, for gates that have a text twice.  "M" is
# the number of equal gates in parallel, and "state" the position of a
# switch, 0 or 1.
#
# Values are written as in SPICE (10k, 2Meg, 0.3p).  "default" is the value
# that chipmunk gives to a new gate, for example from "models.cnf", and "-"
# is no value.  If an attribute has only some possible values, then its
# parameter should be an expression like "lindex {DC Pulse Sine} 0", from which
# the parameter window makes a list.  The symbols in "lgf.lps" have these labels.
#
# After a change of the schematic, only the differences are sent to the
# simulator.  All other gates and nets keep their state.
#----------------------------------------------------------------------

namespace eval xcircuit::chip {
   variable running 0
   variable top {}		;# Name of the schematic that is simulated
   variable gates		;# Gates in the simulator of each instance
   variable pins		;# Net in the simulator of each "instance,pin"
   variable nets		;# Net in the simulator of each net ID
   variable kinds		;# What each symbol is:  {kind {pin name ...}
				;# {attribute value ...}}
   variable numbers		;# Number of each attribute "kind,name"
   variable defaults		;# Values of a new gate of each kind
   variable set			;# Value that was set, of each
				;# "instance,number"
   variable points		;# Number of each position of a pin
   variable placed		;# This number, of each "instance,pin"
   variable initial		;# State of each instance when it was loaded
   variable names		;# Net in the simulator of each name in SPICE
   variable lastnet 0
   variable lastnames 0		;# When text was drawn, in ms
   variable colors {}
   variable problems {}		;# Pins that can not be connected
   variable notice {}
   variable noticeend 0
   array set gates {}
   array set pins {}
   array set nets {}
   array set names {}
   array set kinds {}
   array set numbers {}
   array set defaults {}
   array set set {}
   array set points {}
   array set placed {}
   array set initial {}
}

proc xcircuit::chip::message {text} {xcircuit::sim::message $text}

# A message that is shown for some seconds, also while the simulation is running

proc xcircuit::chip::notice {text} {
   variable notice
   variable noticeend

   set notice "$text  "
   set noticeend [expr {[clock milliseconds] + 5000}]
   message $text
}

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
# The text of a label, without fonts etc.  "params" has the parameters.
#----------------------------------------------------------------------

proc xcircuit::chip::plain {label {params {}}} {
   set result {}
   foreach part $label {
      switch -- [lindex $part 0] {
	 Text {append result [lindex $part 1]}
	 Return {append result \n}
	 Parameter {
	    set key [lindex $part 1]
	    if {![dict exists $params $key]} continue
	    set value [dict get $params $key]

	    # It is a label, or else a number or the result of an expression

	    if {![catch {lindex $value 0 0} type] && $type in {Text Font
			Parameter Return}} {
	       set value [plain $value]
	    }
	    append result $value
	 }
      }
   }
   return $result
}

#----------------------------------------------------------------------
# The lines of an info label:  The kind of gate, a list of the numbers and
# names of the pins, and a list of the attributes and their values
#----------------------------------------------------------------------

proc xcircuit::chip::parse {text} {
   set lines [split $text \n]
   set words [regexp -all -inline {\S+} [lindex $lines 0]]
   set pinlist {}
   foreach word [lrange $words 1 end] {
      if {[regexp {^(\d+)=%p(.+)$} $word match number pin]} {
	 lappend pinlist $number $pin
      }
   }
   set attributes {}
   foreach line [lrange $lines 1 end] {
      set pos [string first = $line]
      if {$pos < 1} continue
      lappend attributes [string trim [string range $line 0 $pos-1]] \
		[string trim [string range $line $pos+1 end]]
   }
   return [list [string range [lindex $words 0] 9 end] $pinlist $attributes]
}

#----------------------------------------------------------------------
# A value as chipmunk needs it.  Units are those of SPICE:  "1M" is 0.001.
#----------------------------------------------------------------------

proc xcircuit::chip::value {text} {
   set text [string trim $text]
   if {$text == "-"} {return {}}
   if {![regexp -nocase {^([-+]?(?:\d+\.?\d*|\.\d+)(?:e[-+]?\d+)?)\s*(\D*)$} \
		$text match number unit]} {
      return $text
   }
   set number [scan $number %f]
   if {$number == round($number) && abs($number) < 1e9} {
      set number [expr {round($number)}]
   }
   foreach {name scale} {meg 1e6 t 1e12 g 1e9 k 1e3 m 1e-3 u 1e-6 \xb5 1e-6
		n 1e-9 p 1e-12 f 1e-15 a 1e-18} {
      if {[string match -nocase $name* $unit]} {
	 return [expr {$number * $scale}]
      }
   }
   return $number
}

#----------------------------------------------------------------------
# Are two values the same?
#----------------------------------------------------------------------

proc xcircuit::chip::same {a b} {
   if {[string is double -strict $a] && [string is double -strict $b]} {
      return [expr {abs($a - $b) <= 1e-9 * abs($a)}]
   }
   return [string equal -nocase $a $b]
}

#----------------------------------------------------------------------
# The number of an attribute of a kind of gate
#----------------------------------------------------------------------

proc xcircuit::chip::attrname {text} {
   regsub -all {\([^)]*\)} $text {} text
   regsub -all {\s+} $text { } text
   return [string tolower [string trim $text { :}]]
}

proc xcircuit::chip::attrnumber {kind name} {
   variable numbers

   if {![info exists numbers($kind,)]} {
      set numbers($kind,) 0
      foreach label [chipmunk::kind attributes $kind] {
	 set number [incr numbers($kind,)]
	 set label [attrname $label]
	 if {![info exists numbers($kind,$label)]} {
	    set numbers($kind,$label) $number
	 }
      }
   }
   if {[regexp {^\d+} $name number]} {return $number}
   set name [attrname $name]
   if {$name == {} || ![info exists numbers($kind,$name)]} {
      error "$kind has no attribute \"$name\""
   }
   return $numbers($kind,$name)
}

#----------------------------------------------------------------------
# Remember the values of a new gate
#----------------------------------------------------------------------

proc xcircuit::chip::getdefaults {kind gate} {
   variable defaults

   if {[info exists defaults($kind)]} return
   set defaults($kind) {}
   for {set i 1} {$i <= [llength [chipmunk::kind attributes $kind]]} {incr i} {
      lappend defaults($kind) [chipmunk::gate get $gate $i]
   }
}

#----------------------------------------------------------------------
# Get the circuit of the page from xcircuit.  Subcircuits are expanded.
# Sets the array "found":  For each instance, a list of the kind of gate,
# the pins with their nets, the attributes with their values, the name of
# the symbol, and the pins with their positions.  A net is "<path>:<ID>", or
# the name of a global net.  A position is "<path>:<x> <y>".
#----------------------------------------------------------------------

proc xcircuit::chip::getcircuit {} {
   variable kinds
   variable found
   variable topnames

   array unset found
   array unset kinds
   if {[catch {xcircuit::netlist make -quiet -top} list]} {
      if {$list == "No netlist."} {
	 set list "There is no circuit to simulate on this page."
      }
      error $list
   }
   array set result $list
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
	    if {[string match chipmunk:* [plain $label]]} {
	       set kinds($name) $label
	    }
	 }
      }
   }
   if {![info exists circuits]} {error "There is no circuit to simulate on this page."}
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
	 set params {}
	 foreach dictionary [list $circuits($child) $call] {
	    if {[dict exists $dictionary parameters]} {
	       set params [dict merge $params [dict get $dictionary parameters]]
	    }
	 }
	 lassign [parse [plain $kinds($child) $params]] kind pinlist attributes
	 set names {}
	 catch {set names [dict get $circuits($child) nets]}
	 set byname {}
	 set positions {}
	 set places {}
	 catch {set positions [dict get $call positions]}
	 if {[dict exists $circuits($child) ports]} {
	    foreach {port id} [dict get $circuits($child) ports] {
	       if {[dict exists $names $id] && [dict exists $positions $port]} {
		  dict set places [plain [dict get $names $id]] \
				$path:[dict get $positions $port]
	       }
	       if {[dict exists $names $id] && [dict exists $connections $port]} {
		  dict set byname [plain [dict get $names $id]] \
				[dict get $connections $port]
	       }
	    }
	 }
	 set pinnets {}
	 set pinplaces {}
	 foreach {number pin} $pinlist {
	    if {[dict exists $places $pin]} {
	       lappend pinplaces $number [dict get $places $pin]
	    }
	    if {[dict exists $byname $pin]} {
	       lappend pinnets $number [dict get $byname $pin]
	    }
	 }
	 set found($inst) [list $kind $pinnets $attributes $child $pinplaces]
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
   variable set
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
      if {![info exists found($inst)]} {removegate $inst}
   }
   foreach inst [array names found] {
      lassign $found($inst) kind pinnets attributes

      # The number of equal gates in parallel

      set number 1
      foreach {name value} $attributes {
	 if {$name != "M"} continue
	 set number [value $value]
	 if {[catch {expr {$number < 1 || $number > 1000 ||
			$number != round($number)}} bad] || $bad} {
	    append problems "$kind:  M must be a number from 1 to 1000  "
	    set number 1
	 }
	 set number [expr {round($number)}]
      }
      if {[info exists gates($inst)] && ([llength $gates($inst)] != $number ||
		[chipmunk::gate kind [lindex $gates($inst) 0]] != $kind)} {
	 removegate $inst
      }

      # Only a new gate has the default values

      foreach {name value} $attributes {
	 if {$value == "default" && [info exists gates($inst)] &&
		![catch {attrnumber $kind $name} index] &&
		[info exists set($inst,$index)] &&
		$set($inst,$index) != "default"} {
	    removegate $inst
	 }
      }

      # A pin was removed from the symbol

      foreach name [array names pins $inst,*] {
	 if {![dict exists $pinnets [lindex [split $name ,] end]]} {
	    removegate $inst
	    break
	 }
      }
      if {![info exists gates($inst)]} {
	 set list {}
	 if {[catch {
	    for {set i 0} {$i < $number} {incr i} {
	       lappend list [chipmunk::gate create $kind]
	    }
	 } result]} {
	    append problems "$result  "
	    continue
	 }
	 set gates($inst) $list
	 getdefaults $kind [lindex $list 0]
	 setinitial $inst
      }
      setattributes $inst $kind $attributes
      place $inst

      foreach {pin net} $pinnets {
	 set name $nets($net)
	 if {[info exists pins($inst,$pin)] && $pins($inst,$pin) == $name} {
	    continue
	 }
	 if {[catch {
	    foreach gate $gates($inst) {chipmunk::gate connect $gate $pin $name}
	 } result]} {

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

proc xcircuit::chip::removegate {inst} {
   variable gates
   variable pins
   variable set
   variable placed

   array unset placed $inst,*
   foreach gate $gates($inst) {chipmunk::gate delete $gate}
   unset gates($inst)
   array unset pins $inst,*
   array unset set $inst,*
}

#----------------------------------------------------------------------
# Tell the simulator which pins touch each other.  Current meters measure
# the pins that they touch.
#----------------------------------------------------------------------

proc xcircuit::chip::place {inst} {
   variable found
   variable gates
   variable points
   variable placed

   foreach {pin position} [lindex $found($inst) 4] {
      if {![info exists points($position)]} {
	 set points($position) [array size points]
      }
      set point $points($position)
      if {[info exists placed($inst,$pin)] && $placed($inst,$pin) == $point} {
	 continue
      }
      foreach gate $gates($inst) {chipmunk::gate place $gate $pin $point}
      set placed($inst,$pin) $point
   }
}

#----------------------------------------------------------------------
# Give a gate from a .lgf file the state that it had when it was saved,
# such as the voltages at its pins
#----------------------------------------------------------------------

proc xcircuit::chip::setinitial {inst} {
   variable gates
   variable initial

   if {![info exists initial($inst)]} return
   foreach {number value} [dict remove $initial($inst) state] {
      foreach gate $gates($inst) {
	 catch {chipmunk::gate set $gate $number $value}
      }
   }
   unset initial($inst)
}

#----------------------------------------------------------------------
# Set the attributes of a gate that are not what they were before.  The
# range of some values depends on others, so those that are refused are
# tried again after the others.
#----------------------------------------------------------------------

proc xcircuit::chip::setattributes {inst kind attributes} {
   variable gates
   variable set
   variable problems

   set again {}
   foreach {name text} $attributes {
      if {$name == "M"} continue
      if {$name == "state"} {
	 if {[catch {
	    foreach gate $gates($inst) {chipmunk::gate state $gate $text}
	 } result]} {
	    append problems "$kind:  $result  "
	 }
	 continue
      }
      if {[catch {attrnumber $kind $name} number]} {
	 append problems "$number  "
	 continue
      }
      if {[info exists set($inst,$number)] && $set($inst,$number) == $text} {
	 continue
      }
      if {$text != "default" && [catch {setvalue $inst $number $text}]} {
	 lappend again $name $number $text
	 array unset set $inst,$number
	 continue
      }
      set set($inst,$number) $text
   }
   foreach {name number text} $again {
      if {[catch {setvalue $inst $number $text}]} {
	 append problems "$kind:  bad value \"$text\" for $name  "
      } else {
	 set set($inst,$number) $text
      }
   }
}

proc xcircuit::chip::setvalue {inst number text} {
   variable gates

   foreach gate $gates($inst) {chipmunk::gate set $gate $number [value $text]}
}

#----------------------------------------------------------------------
# Show the voltages in the schematic
#----------------------------------------------------------------------

proc xcircuit::chip::show {} {
   variable nets
   variable lastnames
   variable problems
   variable notice
   variable noticeend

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
   xcircuit::netlist glow $glow -top

   # Text is drawn with everything else, which takes longer

   set now [clock milliseconds]
   if {$now - $lastnames > 250} {
      set lastnames $now
      if {$now > $noticeend} {set notice {}}
      message "Simulating:  [xcircuit::sim::engineering [chipmunk::time]]s\
		$notice$problems$::xcircuit::scopes::problems"
      xcircuit::refresh all
   }
}

#----------------------------------------------------------------------
# The window that shows the schematic.  It is the one with the focus, if
# that shows it, or {} if there is none.
#----------------------------------------------------------------------

proc xcircuit::chip::window {} {
   variable top

   set focus [xcircuit::config focus]
   if {$top == [xcircuit::page label]} {return $focus}
   set found {}
   foreach window [xcircuit::config windownames] {
      if {$window == $focus} continue
      xcircuit::config focus $window
      if {$top == [xcircuit::page label]} {
	 set found $window
	 break
      }
   }
   xcircuit::config focus $focus
   return $found
}

#----------------------------------------------------------------------
# Simulate for a short time, and show the result.  A schematic is often not
# complete while it is edited.  Then say why, and keep trying.
#----------------------------------------------------------------------

proc xcircuit::chip::loop {} {
   variable running

   if {!$running} return
   set wait 5

   # Do nothing with the drawing while the user is moving or drawing
   # something.  The simulation goes on with the circuit as it was.

   set focus [xcircuit::config focus]
   set window {}
   if {[string match normal* [xcircuit::eventmode]]} {set window [window]}
   if {$window != $focus && $window != {}} {xcircuit::config focus $window}
   if {[catch {
      set quiet [expr {$window != {} &&
		[string match normal* [xcircuit::eventmode]]}]
      if {$quiet && ![xcircuit::netlist valid -top]} {sync}
      chipmunk::runfor 20
      if {[string match normal* [xcircuit::eventmode]]} {xcircuit::scopes::update}
      if {$quiet} {
	 show
      } else {
	 xcircuit::scope update
      }
   } result]} {
      message $result
      set wait 50
   }
   if {$window != $focus && $window != {}} {xcircuit::config focus $focus}
   after $wait xcircuit::chip::loop
}

#----------------------------------------------------------------------

# Find the simulator.  It is normally installed next to xcircuit, or in one of
# the usual places.  For any other one, set the environment variable TCLLIBPATH.

proc xcircuit::chip::addpath {} {
   set dirs {/usr/local/lib /usr/lib64 /usr/lib}
   if {[info exists ::env(XCIRCUIT_LIB_DIR)]} {
      set dirs [linsert $dirs 0 [file dirname $::env(XCIRCUIT_LIB_DIR)]]
   }
   foreach dir $dirs {
      if {[lsearch -exact $::auto_path $dir] < 0} {lappend ::auto_path $dir}
   }
}

proc xcircuit::chip::init {} {
   addpath
   package require Tclchipmunk
}

# Is it installed?  This does not load it.

proc xcircuit::chip::installed {} {
   addpath
   if {[package versions Tclchipmunk] == {}} {
      catch {eval [package unknown] Tclchipmunk}
   }
   return [expr {[package versions Tclchipmunk] != {}}]
}

proc xcircuit::chipstart {} {
   variable chip::running
   variable chip::gates
   variable chip::pins
   variable chip::set
   variable chip::points
   variable chip::placed

   chip::init
   chipstop
   chipmunk::clear
   array unset gates
   array unset scopes::stopped
   array unset pins
   array unset set
   array unset points
   array unset placed
   chip::sync
   set running 1

   # The scopes must be ready before the first time step

   catch {xcircuit::scopes::update}
   after idle xcircuit::chip::loop
   return
}

proc xcircuit::chipstop {} {
   variable chip::running

   set running 0
   after cancel xcircuit::chip::loop
   xcircuit::netlist glow
   xcircuit::scopes::finish
   return
}

# Begin again at time 0

proc xcircuit::chipreset {} {
   variable chip::running

   if {$running} {chipmunk::reset}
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

#----------------------------------------------------------------------
# Load a .lgf file.  xcircuit reads the drawing, and chipmunk the values
# of the gates.  They are put together by the positions of the gates.
#----------------------------------------------------------------------

proc xcircuit::chipload {file} {
   chip::init
   xcircuit::page load $file
   return
}

# Get the values of the gates, after xcircuit has read the drawing.  This is
# called for each .lgf file.  It uses the simulator, which has only one
# circuit, so a simulation stops.

proc xcircuit::chipvalues {file} {
   variable chip::initial
   variable chip::found

   chip::init
   set ::XCOps(chipmunk) false
   chipstop
   chipmunk::clear
   array set places {}

   # A question about an element also selects it, and the parts are those
   # of the selected symbol, if there is one.  Nothing is drawn meanwhile.

   if {[xcircuit::select] > 0} {xcircuit::deselect}
   xcircuit::config suspend true
   set code [catch {
      foreach inst [xcircuit::object parts] {
	 if {[xcircuit::element $inst type] != "Object Instance"} continue
	 set name [xcircuit::instance $inst object]
	 set center [join [xcircuit::instance $inst center]]
	 set places([namespace tail $name],$center) $inst
      }
      if {[xcircuit::select] > 0} {xcircuit::deselect}
   } result options]
   xcircuit::config suspend false
   if {$code} {return -options $options $result}
   chipmunk::load $file
   array unset initial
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
      if {![catch {chipmunk::gate state $gate} state]} {
	 lappend list state $state
      }
      set initial($places($place)) $list
   }
   chipmunk::clear

   # Values which are not those in the library become parameters

   if {[catch chip::getcircuit result]} {
      chip::message $result
      return
   }
   xcircuit::config suspend true
   set code [catch {
      foreach inst [array names initial] {
	 if {[info exists found($inst)]} {chip::setparameters $inst}
      }
   } result options]
   if {[xcircuit::select] > 0} {xcircuit::deselect}
   xcircuit::config suspend false
   if {$code} {return -options $options $result}
   return
}

#----------------------------------------------------------------------
# Set the parameters of an instance to the values in "initial"
#----------------------------------------------------------------------

proc xcircuit::chip::setparameters {inst} {
   variable found
   variable initial
   variable defaults

   lassign $found($inst) kind pinnets attributes symbol
   if {$attributes == {}} return
   if {![info exists defaults($kind)]} {
      set gate [chipmunk::gate create $kind]
      getdefaults $kind $gate
      chipmunk::gate delete $gate
   }
   foreach {name text} $attributes {
      if {$name == "M"} continue
      if {$name == "state"} {
	 if {![same $text [dict get $initial($inst) state]]} {
	    setparameter $inst state [dict get $initial($inst) state]
	 }
	 continue
      }
      set number [attrnumber $kind $name]
      set new [dict get $initial($inst) $number]
      if {$text == "default"} {
	 set old [lindex $defaults($kind) $number-1]
      } else {
	 set old [value $text]
      }
      if {![same $old $new]} {setparameter $inst $name [showvalue $new]}
   }
}

#----------------------------------------------------------------------
# A value as text that is easy to read, if nothing is lost
#----------------------------------------------------------------------

proc xcircuit::chip::showvalue {value} {
   if {$value == {}} {return -}
   set text [xcircuit::sim::engineering $value]
   if {[same [value $text] $value]} {return $text}
   return $value
}

#----------------------------------------------------------------------
# Set the parameter that is the value of an attribute in the info label
#----------------------------------------------------------------------

proc xcircuit::chip::setparameter {inst name text} {
   variable found
   variable kinds

   set label $kinds([lindex $found($inst) 3])
   set line {}
   foreach part [concat $label Return] {
      switch -- [lindex $part 0] {
	 Text {append line [lindex $part 1]}
	 Parameter {
	    if {[string trim $line] == "$name="} {
	       xcircuit::setparam $inst [lindex $part 1] $text
	       return
	    }
	 }
	 Return {set line {}}
      }
   }
   error "\"$name\" is not a parameter"
}

#----------------------------------------------------------------------
# Get or set values of an instance.  They are parameters of the instance, so
# they are saved with the drawing.
#----------------------------------------------------------------------

proc xcircuit::chipset {inst args} {
   variable chip::found

   if {![info exists found($inst)]} {error "$inst is not simulated"}
   set attributes [lindex $found($inst) 2]
   if {$args == {}} {return $attributes}
   foreach {name value} $args {
      foreach {label old} $attributes {
	 if {[string equal -nocase $label $name]} {
	    chip::setparameter $inst $label $value
	    break
	 }
      }
      if {![string equal -nocase $label $name]} {
	 error "There is no attribute \"$name\""
      }
   }
   if {[xcircuit::select] > 0} {xcircuit::deselect}
   return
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

#----------------------------------------------------------------------
# The text of a meter, while its symbol is drawn.  Chipmunk's meters show a
# voltage or a current.  With another simulator it is the voltage at the
# position of the pin.
#----------------------------------------------------------------------

proc xcircuit::chip::meter {} {
   variable gates

   set inst [join [xcircuit::netlist get -handles -quiet] /]
   if {![info exists gates($inst)]} {return -code error {}}
   set gate [lindex $gates($inst) 0]
   set value [chipmunk::gate get $gate "Present Value"]
   if {$value == {}} {return -}
   set value [xcircuit::sim::engineering $value]

   # An ISCOPE has no function, because it is always a current

   if {[catch {chipmunk::gate get $gate "Meter Function"} function] ||
		$function == "Current"} {
      append value A
   }
   return $value
}

proc xcircuit::simmeter {{position {0 0}}} {
   variable chip::running

   if {!$running} {return [simnet $position]}
   if {[catch chip::meter value]} {return -code error {}}
   return $value
}

#----------------------------------------------------------------------
# The digital value (0, 1 or x) of the net at a position, for symbols which
# show it, such as an LED.  It is x if nothing is simulated.
#----------------------------------------------------------------------

proc xcircuit::simlogic {{position {0 0}}} {
   variable chip::running

   if {!$running || [catch {chip::netvoltage $position} value]} {return x}
   return $value
}

#----------------------------------------------------------------------
# Action:  Do what chipmunk does when its gate is touched, such as a PULSE.
# The instance is in the drawing in the window, which may be a subcircuit.
#----------------------------------------------------------------------

proc xcircuit::chiptouch {inst} {
   variable chip::running
   variable chip::gates

   if {!$running} return
   set path [xcircuit::netlist get -handles -quiet]
   set name [join [concat $path $inst] /]
   if {![info exists gates($name)]} return
   foreach gate $gates($name) {chipmunk::gate touch $gate}
}
