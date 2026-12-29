#----------------------------------------------------------------------
# graph.tcl
#
# Graphs of simulation results from an ngspice raw file, as in xschem.  The
# file is read by "rawfile.c".
#
#   xcircuit::newgraph ?<nodes> ?<position>??
#				Make a graph.  Without a position it follows
#				the cursor until button 1 is pressed.
#   xcircuit::loadraw <file> ?<type>?
#				Show the results from a file in the graphs on
#				this page
#   xcircuit::unloadraw		Remove them
#
# A graph is an object like a scope (see scope.tcl), with these parts:
#
#   the frame		the largest rectangle
#   GRAPHAXES		has all settings, with the names that they have in xschem.
#			"x1", "x2", "y1" and "y2" are the ends of the axes, or
#			"auto".  For a logarithmic axis they are exponents.
#   GRAPHNODE		one for each trace, which has the color of this part.
#			"net" is a node, or a name and an expression, such as
#			"gain; v(out) v(in) / db20()", or a bus, such as
#			"data, d3, d2, d1, d0".  After that there can be "%" and
#			the number of a data set, or a file, or both.  A click on
#			its dot turns on one or two level bars.
#   SCOPEBARS, SCOPEBAR, SCOPELEVEL, SCOPEROW
#			the same as in a scope
#   GRAPHXTICK, GRAPHYTICK, GRAPHBUS
#			numbers at the axes and in a bus.  These are made again
#			for each change.
#
# The grid and the traces are polygons, so they are saved and printed with the
# drawing.  They are made again when a setting has changed.
#----------------------------------------------------------------------

namespace eval xcircuit::graphs {
   variable data		;# {id file type} for each graph
   variable files		;# id of each file that is loaded, "file,type"
   variable times		;# When each of these files was changed
   variable drawn		;# Description of each graph when it was drawn
   variable pending {}		;# Waiting to look for changes
   array set data {}
   array set files {}
   array set times {}
   array set drawn {}
   variable original		;# {position attributes} from an xschem file
   array set original {}
}

#----------------------------------------------------------------------
# A number with a unit as in xschem, where "M" is 1e6.  Returns "default" if
# it is not a number.
#----------------------------------------------------------------------

proc xcircuit::graphs::number {text {default {}}} {
   if {![regexp {^\s*([-+]?(?:\d+\.?\d*|\.\d+)(?:[eE][-+]?\d+)?)\s*([a-zA-Z]*)} \
		$text match number unit]} {return $default}
   set number [scan $number %f]
   if {[string match -nocase meg* $unit]} {return [expr {$number * 1e6}]}
   return [expr {$number * [unitscale $unit]}]
}

proc xcircuit::graphs::unitscale {unit} {
   foreach {name scale} {T 1e12 G 1e9 M 1e6 k 1e3 K 1e3 m 1e-3 u 1e-6 n 1e-9
		p 1e-12 f 1e-15 a 1e-18} {
      if {[string index $unit 0] eq $name} {return $scale}
   }
   return 1.0
}

#----------------------------------------------------------------------
# Name, expression, data set, and file of a trace.  For a bus, the expression
# is a list of its bits, and "bus" is 1.  "index" is the number of the trace.
#----------------------------------------------------------------------

proc xcircuit::graphs::parsenode {net {index 0}} {
   set result [dict create index $index name {} expr {} set {} file {} type {} bus 0]
   set net [string trim [string trim $net] \"]
   set full $net
   if {[regexp {^(.*)%([^%]*)$} $net match net rest]} {
      set rest [split [string trim $rest]]
      if {[string is integer -strict [lindex $rest 0]]} {
	 set rest [lassign $rest number]
	 dict set result set $number
      }
      dict set result file [lindex $rest 0]
      dict set result type [lindex $rest 1]
   }
   if {![regexp {^([^;]*);(.*)$} $net match name expr]} {
      set name $full
      set expr $net
      regexp {^([^,]*),(.*)$} $net match name expr
   }
   set expr [string trim $expr]
   if {[string first , $net] >= 0 && ![regexp {\([^)]*,} $net]} {
      dict set result bus 1
      set expr [regexp -all -inline {[^\s,;]+} $expr]
   }
   dict set result name [string trim $name]
   dict set result expr $expr
   return $result
}

#----------------------------------------------------------------------
# Is this description from "scope list" a graph?
#----------------------------------------------------------------------

proc xcircuit::graphs::isgraph {scope} {
   foreach part [lindex $scope 3] {
      if {[string match scope:graph* [lindex $part 4]]} {return 1}
   }
   return 0
}

proc xcircuit::graphs::find {handle} {
   foreach scope [xcircuit::scope list] {
      if {[lindex $scope 0] == $handle && [isgraph $scope]} {return $scope}
   }
   return {}
}

# Handles of the graphs on the current page

proc xcircuit::graphs::onpage {} {
   set result {}
   set names {}
   if {[xcircuit::select] > 0} {xcircuit::deselect}
   foreach part [xcircuit::object [xcircuit::object handle] parts] {
      if {![catch {xcircuit::instance $part object} name]} {
	 lappend names [lindex $name 0]
      }
      if {[xcircuit::select] > 0} {xcircuit::deselect}
   }
   foreach scope [xcircuit::scope list] {
      if {[lindex $scope 1] in $names && [isgraph $scope]} {
	 lappend result [lindex $scope 0]
      }
   }
   return $result
}

#----------------------------------------------------------------------
# The rest of the description of a graph, for "scopes::parse".  "values" are the
# parameters, and "nodes" is a list of {handle x y color net}.
#----------------------------------------------------------------------

proc xcircuit::graphs::complete {handle result values axes nodes} {
   variable data

   lassign [dict get $result frame] left bottom right top
   set id {}
   if {[info exists data($handle)]} {set id [lindex $data($handle) 0]}
   dict set values axes $axes
   dict set values nodes $nodes
   dict set values id $id
   foreach {key default} {dataset -1 divx 5 divy 5 subdivx 0 subdivy 0 ypos1 0
		ypos2 2} {
      dict set values $key [number [dict get $values $key] $default]
   }
   foreach key {logx logy digital rainbow} {
      dict set values $key [expr {[dict get $values $key] == 1}]
   }
   dict set values dataset [expr {int([dict get $values dataset])}]
   if {[dict get $values ypos1] == [dict get $values ypos2]} {
      dict set values ypos2 [expr {[dict get $values ypos1] + 2.0}]
   }

   # The horizontal axis, from the results if it is automatic

   set x1 [number [dict get $values x1]]
   set x2 [number [dict get $values x2]]
   set logx [dict get $values logx]
   if {$x1 == {} || $x2 == {}} {
      lassign {0.0 1e-6} low high
      if {$logx} {lassign {0.0 9.0} low high}
      if {$id != {}} {
	 set name [lindex [dict get $values sweep] 0]
	 if {$name == {}} {set name [lindex [xcircuit::rawfile info $id] 3 0]}
	 catch {
	    lassign [xcircuit::rawfile range $id [list {} -1 -1e300 1e300 0] \
			$name] low high
	    if {$logx} {
	       set low [expr {$low > 0 ? log10($low) : 0.0}]
	       set high [expr {$high > 0 ? log10($high) : $low + 1.0}]
	    }
	 }
      }
      if {$x1 == {}} {set x1 $low}
      if {$x2 == {}} {set x2 $high}
   }
   if {$x1 == $x2} {
      set x2 [expr {$x1 + ($x1 == 0 ? 1e-6 : abs($x1) * 0.1)}]
   }
   dict set values x1 $x1
   dict set values x2 $x2

   # The vertical axis

   set y1 [number [dict get $values y1]]
   set y2 [number [dict get $values y2]]
   if {$y1 == {} || $y2 == {}} {
      set low {}
      set number -1
      foreach node $nodes {
	 incr number
	 if {[catch {
	    set node [parsenode [lindex $node 4] $number]
	    if {[dict get $node bus]} continue
	    lassign [source $handle $values $node] nid view
	    if {$nid == {}} continue
	    lassign [xcircuit::rawfile range $nid $view [dict get $node expr]] a b
	 }] || $a == {}} continue
	 if {$low == {} || $a < $low} {set low $a}
	 if {![info exists high_] || $b > $high_} {set high_ $b}
      }
      if {$low == {}} {
	 lassign {0.0 5.0} low high
	 if {[dict get $values logy]} {lassign {-3.0 3.0} low high}
      } else {
	 set high $high_
	 if {[dict get $values logy]} {
	    set low [expr {$low > 0 ? floor(log10($low)) : -3.0}]
	    set high [expr {$high > 0 ? ceil(log10($high)) : $low + 1.0}]
	 } else {
	    set room [expr {($high - $low) * 0.05}]
	    if {$room == 0} {set room [expr {max(abs($high) * 0.1, 1e-15)}]}
	    set low [expr {$low - $room}]
	    set high [expr {$high + $room}]
	 }
      }
      if {$y1 == {}} {set y1 $low}
      if {$y2 == {}} {set y2 $high}
   }
   if {$y1 == $y2} {set y2 [expr {$y1 + 1.0}]}
   dict set values y1 $y1
   dict set values y2 $y2

   # Where the traces are, in the same way as for a scope

   set height [expr {double($top - $bottom)}]
   set size [expr {$y2 - $y1}]
   set number [llength $nodes]
   set traces {}
   foreach node $nodes {
      lassign $node inst x y color net
      set zero $bottom
      set unit [expr {$height / $size}]
      if {[dict get $values digital]} {
	 set unit [expr {$height * 0.07 / ([dict get $values ypos2] -
			[dict get $values ypos1])}]
	 set zero [expr {$bottom + $height * ($number * 0.1 * $size -
			[dict get $values ypos1]) / ([dict get $values ypos2] -
			[dict get $values ypos1])}]
	 incr number -1
      }
      set unity {}
      lappend traces [list $inst,$net $inst $net $color $zero $y1 \
		[expr {$::xcircuit::scopes::division / $unit}] $unity]
   }
   dict set result traces $traces
   dict set result span [expr {$x2 - $x1}]
   dict set result graph $values
   return $result
}

#----------------------------------------------------------------------
# Where the values of a trace come from:  a list of the id of the file, or {},
# and the view for the "rawfile" command
#----------------------------------------------------------------------

proc xcircuit::graphs::source {handle values node} {
   set id [dict get $values id]
   if {[dict get $node file] != {}} {
      set type [dict get $node type]
      if {$type == {}} {set type [dict get $values sim_type]}
      set id [open [locate [dict get $node file]] $type]
   }
   set set [dict get $node set]
   if {$set == {}} {set set [dict get $values dataset]}

   # There can be a different variable on the horizontal axis for each trace

   set sweep [lindex [dict get $values sweep] [dict get $node index]]
   if {$sweep == {}} {set sweep [lindex [dict get $values sweep] end]}
   return [list $id [list $sweep $set [dict get $values x1] \
		[dict get $values x2] [dict get $values logx]]]
}

#----------------------------------------------------------------------
# Raw files.  "open" returns the id of a file, which is read again if it has
# changed.  An empty type is the first one in the file.
#----------------------------------------------------------------------

proc xcircuit::graphs::open {file type} {
   variable files
   variable times

   set key "$file,$type"
   set time [list [file mtime $file] [file size $file]]
   if {[info exists files($key)] && $times($key) == $time} {return $files($key)}
   if {[catch {xcircuit::rawfile read $file $type} id]} {
      error "$file:  $id"
   }
   if {[info exists files($key)]} {
      replace $files($key) $id
      xcircuit::rawfile free $files($key)
   }
   set files($key) $id
   set times($key) $time
   return $id
}

proc xcircuit::graphs::replace {old new} {
   variable data

   foreach handle [array names data] {
      if {[lindex $data($handle) 0] == $old} {lset data($handle) 0 $new}
   }
}

# Forget all files that no graph uses

proc xcircuit::graphs::cleanup {} {
   variable data
   variable files
   variable times

   set used $::xcircuit::sim::rawid
   foreach handle [array names data] {lappend used [lindex $data($handle) 0]}
   foreach key [array names files] {
      if {$files($key) in $used} continue
      catch {xcircuit::rawfile free $files($key)}
      unset files($key) times($key)
   }
}

#----------------------------------------------------------------------
# Find a raw file.  Drawings refer to the directory where xschem has its
# netlists.  If the file is not there, then look for it next to the drawing.
#----------------------------------------------------------------------

proc xcircuit::graphs::locate {name} {
   set name [xcircuit::xschem::substitute $name]
   set dir [xcircuit::xschem::pagedir]
   set tail [file tail $name]
   set choices [list $name]
   foreach start [list $dir $::xcircuit::xschem::workdir [pwd]] {
      foreach choice [list $name $tail simulations/$tail simulation/$tail] {
	 lappend choices [file join $start $choice]
      }
   }
   foreach choice $choices {
      if {[file isfile $choice]} {return [file normalize $choice]}
   }
   error "There is no file $name"
}

#----------------------------------------------------------------------
# Show the results from a file in the graphs on this page.  A graph which has a
# file of its own uses that one.
#----------------------------------------------------------------------

proc xcircuit::loadraw {name {type {}}} {
   variable graphs::data

   set handles [graphs::onpage]
   if {$handles == {}} {error "There is no graph on this page."}
   set file [graphs::locate $name]
   set id [graphs::open $file $type]
   foreach handle $handles {graphs::attach $handle $file $type}
   graphs::cleanup
   lassign [xcircuit::rawfile info $id] found points sets names
   ::xcircuit::sim::message "Read $points points ($found) of [llength $names] variables\
		from [file tail $file]"
   return
}

proc xcircuit::unloadraw {} {
   variable graphs::data

   foreach handle [graphs::onpage] {
      unset -nocomplain data($handle)
      graphs::redraw $handle
   }
   graphs::cleanup
   xcircuit::scope update
}

# Do all graphs that can use this file have it already?

proc xcircuit::graphs::isloaded {file type} {
   variable data
   variable times

   set count 0
   foreach handle [onpage] {
      if {![info exists data($handle)]} {return 0}
      lassign $data($handle) id name kind
      set key $name,$kind
      if {![info exists times($key)] || $times($key) !=
		[list [file mtime $name] [file size $name]]} {return 0}
      if {$name == $file && $kind == $type} {incr count}
   }
   return [expr {$count > 0}]
}

proc xcircuit::graphs::attach {handle file type} {
   variable data

   set scope [find $handle]
   if {$scope == {}} return
   set values [parameters $scope]
   set own [dict get $values rawfile]
   set owntype [dict get $values sim_type]
   if {$own != {} || $owntype != {}} {set type $owntype}
   if {[catch {
      if {$own != {}} {set file [locate $own]}
      set data($handle) [list [open $file $type] $file $type]
   } message]} {

      # Keep what was drawn, because it may have been saved with the drawing

      ::xcircuit::sim::message $message
      return
   }
   redraw $handle
   xcircuit::scope update
}

# The parameters of a graph as they are, as a dictionary

proc xcircuit::graphs::parameters {scope} {
   foreach part [lindex $scope 3] {
      if {[string match scope:graph* [lindex $part 4]]} {
	 return [::xcircuit::scopes::fields [lindex $part 4]]
      }
   }
   return {}
}

#----------------------------------------------------------------------
# This is evaluated each time that a graph is drawn.  It finds any change of
# the settings, whatever has caused it.
#----------------------------------------------------------------------

proc xcircuit::graphs::watch {} {
   variable pending

   if {$pending == {}} {
      set pending [after idle {after 0 xcircuit::graphs::check}]
   }
   return
}

# What the drawing of a graph depends on.  This does not include its text.

proc xcircuit::graphs::signature {scope} {
   set result [list [lindex $scope 2]]
   foreach part [lindex $scope 3] {
      set text [lindex $part 4]
      if {[string match scope:graph* $text] || [string match scope:node* $text]} {
	 lappend result [list [lindex $part 0] [lindex $part 3] $text]
      }
   }
   return $result
}

proc xcircuit::graphs::check {} {
   variable pending
   variable drawn
   variable data

   set pending {}
   if {![string match normal* [xcircuit::eventmode]]} return
   set present {}
   set changed 0
   foreach scope [xcircuit::scope list] {
      if {![isgraph $scope]} continue
      set handle [lindex $scope 0]
      lappend present $handle
      set new [signature $scope]
      if {![info exists drawn($handle)]} {
	 set drawn($handle) $new		;# It was loaded from a file
      } elseif {$drawn($handle) ne $new} {
	 redraw $handle
	 set changed 1
      }
   }
   foreach handle [array names drawn] {
      if {$handle in $present} continue
      unset drawn($handle)
      unset -nocomplain data($handle) original($handle)
   }
   if {$changed} {xcircuit::scope update}
}

#----------------------------------------------------------------------
# Draw a graph.  If it can't be changed at the moment, because somebody is
# editing it, then it is tried again when it is drawn the next time.
#----------------------------------------------------------------------

proc xcircuit::graphs::redraw {handle} {
   variable drawn

   set scope [find $handle]
   if {$scope == {}} return
   if {[catch {xcircuit::scope batch {drawgraph $scope}} result]} {
      set drawn($handle) {}
      if {$result ne "The scope is being edited"} {
	 set drawn($handle) [signature $scope]
	 ::xcircuit::sim::message "Graph:  $result"
      }
      return
   }
   set drawn($handle) [signature [find $handle]]
}

proc xcircuit::graphs::drawgraph {scope} {
   set handle [lindex $scope 0]
   set values [::xcircuit::scopes::parse $scope]
   lassign [dict get $values frame] left bottom right top
   set graph [dict get $values graph]
   foreach part [lindex $scope 3] {
      if {[string match scope:tick* [lindex $part 4]]} {
	 xcircuit::scope remove $handle [lindex $part 0]
      }
   }
   set size [textsize $graph [expr {$right - $left}] [expr {$top - $bottom}]]
   set list [grid $handle $values $size]
   set problems {}
   set number 0
   foreach node [dict get $graph nodes] trace [dict get $values traces] {
      lassign $node inst x y color net
      lassign $trace key inst net color height offset scale unit
      set parsed [parsenode $net $number]
      incr number
      set name [dict get $parsed name]
      set unity [dict get $graph unity]
      if {$unity != {}} {append name "\[$unity\]"}
      ::xcircuit::scopes::show $handle $inst _name $name
      if {[dict get $graph digital]} {
	 xcircuit::scope move $handle $inst [list \
		[expr {round($left - ($right - $left) * 0.17)}] \
		[expr {round(max($bottom - 300, min($top + 300, $height)))}]]
      }
      if {[catch {
	 lassign [source $handle $graph $parsed] id view
	 if {$id == {}} continue
	 lappend list {*}[curves $handle $values $trace $parsed $id $view $size]
      } message] == 1} {
	 lappend problems $message
      }
   }
   xcircuit::scope draw $handle $list
   if {![xcircuit::scope freeze $handle]} {error "The scope is being edited"}

   # Name of the horizontal axis

   set id [dict get $graph id]
   set text [dict get $graph sweep]
   if {$id != {} && $text == {}} {
      set text [lindex [xcircuit::rawfile info $id] 3 0]
   }
   if {[dict get $graph unitx] != {} && $text != {}} {
      append text "\[[dict get $graph unitx]\]"
   }
   if {$id == {}} {append text " (no data)"}
   ::xcircuit::scopes::show $handle [dict get $graph axes] _text [string trim $text]
   ::xcircuit::scopes::showtable $handle $values
   if {$problems != {}} {::xcircuit::sim::message [join $problems ".  "]}
}

#----------------------------------------------------------------------
# The curves of one trace, for "scope draw"
#----------------------------------------------------------------------

proc xcircuit::graphs::curves {handle values trace node id view size} {
   lassign $trace key inst net color height offset scale unit
   lassign [dict get $values frame] left bottom right top
   set graph [dict get $values graph]
   set unit [expr {$::xcircuit::scopes::division / double($scale)}]
   set zero [expr {$height - $offset * $unit}]
   set result {}

   if {[dict get $node bus]} {
      if {![dict get $graph digital]} return
      set y1 [dict get $graph y1]
      set y2 [dict get $graph y2]
      set slope [expr {4.0 / ($right - $left)}]
      set pieces {}
      foreach part [xcircuit::rawfile bus $id $view [dict get $node expr] \
		[expr {$y1 * 0.8 + $y2 * 0.2}] [expr {$y1 * 0.2 + $y2 * 0.8}]] {
	 lassign $part from to text
	 set middle [expr {($y1 + $y2) / 2.0}]
	 if {$to - $from > 2 * $slope} {
	    set a [expr {$from + $slope}]
	    set b [expr {$to - $slope}]
	    lappend pieces [list $from $middle $a $y2 $b $y2 $to $middle] \
			[list $from $middle $a $y1 $b $y1 $to $middle]
	 } else {
	    lappend pieces [list $from $y1 $from $y2]
	 }
	 set high [expr {abs($unit * ($y2 - $y1))}]
	 set textscale [expr {$high / 45.0}]
	 if {($to - $from) * ($right - $left) >
			[string length $text] * 24 * $textscale} {
	    set part [xcircuit::scope add $handle GRAPHBUS [list \
		[expr {round($left + ($from + $to) / 2 * ($right - $left))}] \
		[expr {round($zero + $middle * $unit)}]] $color $textscale]
	    ::xcircuit::scopes::setpart $handle $part _text $text
	 }
      }
      return [list [list $color $zero $unit $pieces]]
   }

   set logy [expr {[dict get $graph logy] && ![dict get $graph digital]}]
   set pieces [xcircuit::rawfile trace $id $view [dict get $node expr] $logy \
		[expr {($right - $left) / 2}]]
   set mode [dict get $graph mode]
   if {$mode != "Line"} {
      set x0 [expr {-[dict get $graph x1] / double([dict get $graph x2] -
		[dict get $graph x1])}]
      set lines {}
      foreach piece $pieces {
	 foreach {t value} [lindex $piece 1] {
	    if {$mode == "HistoV"} {
	       lappend lines [list $t 0 $t $value]
	    } else {
	       lappend lines [list $x0 $value $t $value]
	    }
	 }
      }
      return [list [list $color $zero $unit $lines]]
   }
   foreach piece $pieces {
      lassign $piece set points
      if {[dict get $graph rainbow]} {
	 set color [xcircuit::color add [nextcolor $set]]
      }
      lappend result [list $color $zero $unit [list $points]]
   }
   return $result
}

proc xcircuit::graphs::nextcolor {number} {
   set colors {#0000d0 #c00000 #007a00 #b05a00 #8000a0 #006a80}
   return [lindex $colors [expr {$number % 6}]]
}

#----------------------------------------------------------------------
# The grid, and the numbers at the axes.  The number of divisions is only a
# proposal.  The distance is 1, 2 or 5 times a power of 10.
#----------------------------------------------------------------------

proc xcircuit::graphs::distance {from to divisions log} {
   set delta [expr {$to - $from}]
   if {$divisions <= 1} {return $delta}
   set delta [expr {$delta / double(int($divisions))}]
   set power [expr {pow(10, floor(log10(abs($delta))))}]
   set size [expr {abs($delta) / $power}]
   if {$log} {
      set size [expr {$size > 2.5 ? 10 : $size > 1.9 ? 5 : $size > 1.4 ? 2 : 1}]
   } else {
      set size [expr {$size > 5.5 ? 10 : $size > 2.2 ? 5 : $size > 1.1 ? 2 : 1}]
   }
   return [expr {$size * $power * ($delta < 0 ? -1 : 1)}]
}

# Returns a list of positions from 0 to 1 with a number, and a list of the
# positions between them

proc xcircuit::graphs::divide {from to divisions between log} {
   set step [distance $from $to $divisions $log]
   set start $from
   if {$divisions > 1} {
      set start [expr {($step < 0 ? ceil($from / $step) : floor($from / $step)) *
			$step}]
   }
   set between [expr {int($between)}]
   set main {}
   set minor {}
   for {set i -1} {$i < 200} {incr i} {
      set value [expr {$start + $i * $step}]
      if {abs($value) < abs($step) * 1e-6} {set value 0.0}
      set position [expr {($value - $from) / ($to - $from)}]
      if {$position > 1.00001} break
      if {$position > -0.00001} {lappend main [list $position $value]}
      for {set k 1} {$k <= $between} {incr k} {
	 set part [expr {$k / ($between + 1.0)}]
	 if {$log} {set part [expr {log10(1 + 9 * $part)}]}
	 set position [expr {($value + $part * $step - $from) / ($to - $from)}]
	 if {$position > 0 && $position < 1} {lappend minor $position}
      }
   }
   return [list $main $minor]
}

# Scale of the text, for the size of the frame

proc xcircuit::graphs::textsize {graph width height} {
   set margin [expr {$height * ([dict get $graph digital] ? 0.14 / 0.804 :
		0.14 / 0.72)}]
   return [expr {max(0.15, min(3.0, $margin * 0.0066))}]
}

proc xcircuit::graphs::grid {handle values size} {
   lassign [dict get $values frame] left bottom right top
   set graph [dict get $values graph]
   set color [xcircuit::color add #aaaaaa]
   set width [expr {$right - $left}]
   set height [expr {$top - $bottom}]
   set dotted {}
   set solid {}

   set log [dict get $graph logx]
   set scale [unitscale [dict get $graph unitx]]
   lassign [divide [dict get $graph x1] [dict get $graph x2] \
		[dict get $graph divx] [dict get $graph subdivx] $log] main minor
   set text [expr {min($size, $width / (130.0 * max(1, [llength $main])))}]
   foreach mark $main {
      lassign $mark t value
      lappend dotted [list $t 0 $t 1]
      if {$log} {set value [expr {pow(10, $value)}]}
      set part [xcircuit::scope add $handle GRAPHXTICK [list \
		[expr {round($left + $t * $width)}] \
		[expr {round($bottom - 8 * $size)}]] -1 $text]
      ::xcircuit::scopes::setpart $handle $part _text \
		[xcircuit::sim::engineering [expr {$value / $scale}]]
   }
   foreach t $minor {lappend dotted [list $t 0 $t 1]}

   if {![dict get $graph digital]} {
      set log [dict get $graph logy]
      set scale [unitscale [dict get $graph unity]]
      set y1 [dict get $graph y1]
      set y2 [dict get $graph y2]
      lassign [divide $y1 $y2 [dict get $graph divy] [dict get $graph subdivy] \
		$log] main minor
      set text [expr {min($size, $height / (36.0 * max(1, [llength $main])),
		$width * 0.0017)}]
      foreach mark $main {
	 lassign $mark t value
	 lappend dotted [list 0 $t 1 $t]
	 if {$log} {set value [expr {pow(10, $value)}]}
	 set part [xcircuit::scope add $handle GRAPHYTICK [list \
		[expr {round($left - 10 * $size)}] \
		[expr {round($bottom + $t * $height)}]] -1 $text]
	 ::xcircuit::scopes::setpart $handle $part _text \
		[xcircuit::sim::engineering [expr {$value / $scale}]]
      }
      foreach t $minor {lappend dotted [list 0 $t 1 $t]}
      set zero [expr {-$y1 / double($y2 - $y1)}]
      if {!$log && $zero > 0 && $zero < 1} {lappend solid [list 0 $zero 1 $zero]}
   }
   set zero [expr {-[dict get $graph x1] / double([dict get $graph x2] -
		[dict get $graph x1])}]
   if {![dict get $graph logx] && $zero > 0 && $zero < 1} {
      lappend solid [list $zero 0 $zero 1]
   }
   return [list [list $color $bottom $height $dotted dotted] \
		[list $color $bottom $height $solid]]
}

#----------------------------------------------------------------------
# Values at the bars of a graph (see "scopes::valueat").  This is "none" for a
# bus, and {} if there is no file, so that the value is measured in the drawing.
#----------------------------------------------------------------------

proc xcircuit::graphs::valueat {handle values trace x} {
   set graph [dict get $values graph]
   set node [parsenode [lindex $trace 2] [traceindex $values $trace]]
   if {[dict get $node bus]} {return none}
   if {[catch {
      lassign [source $handle $graph $node] id view
      if {$id == {}} return
      set value [xcircuit::rawfile value $id $view [dict get $node expr] \
		[position $values $x]]
   }]} return
   return $value
}

proc xcircuit::graphs::traceindex {values trace} {
   return [lsearch -exact -index 1 [dict get $values traces] [lindex $trace 1]]
}

proc xcircuit::graphs::range {handle values trace} {
   set node [parsenode [lindex $trace 2] [traceindex $values $trace]]
   if {[dict get $node bus]} return
   if {[catch {
      lassign [source $handle [dict get $values graph] $node] id view
      set range [xcircuit::rawfile range $id $view [dict get $node expr]]
   }]} return
   return $range
}

# Name and unit of the horizontal axis

proc xcircuit::graphs::axis {values} {
   set graph [dict get $values graph]
   set name [dict get $graph sweep]
   if {$name == {} && [dict get $graph id] != {}} {
      set name [lindex [xcircuit::rawfile info [dict get $graph id]] 3 0]
   }
   switch -glob -- $name {
      time {return {Time s}}
      frequency {return {Freq. Hz}}
      {} {return {X {}}}
   }
   return [list $name {}]
}

proc xcircuit::graphs::axisvalue {values x} {
   set value [position $values $x]
   return [expr {[dict get $values graph logx] ? pow(10, $value) : $value}]
}

# The position on the horizontal axis.  This is an exponent if it is
# logarithmic.

proc xcircuit::graphs::position {values x} {
   lassign [dict get $values frame] left bottom right top
   set graph [dict get $values graph]
   return [expr {[dict get $graph x1] + ($x - $left) * ([dict get $graph x2] -
		[dict get $graph x1]) / double($right - $left)}]
}

#----------------------------------------------------------------------
# Make a graph.  "box" is the rectangle around it, and "settings" a list of
# parameters and values.  Returns its handle, name, and position on the page.
#----------------------------------------------------------------------

proc xcircuit::graphs::make {box settings nodes colors} {
   lassign $box x1 y1 x2 y2
   set width [expr {$x2 - $x1}]
   set height [expr {$y2 - $y1}]
   if {$width < 32 || $height < 32} {error "The graph is too small"}
   set digital [expr {[dict exists $settings digital] &&
		[dict get $settings digital] == 1}]
   set left [expr {round($width * 0.14)}]
   set right [expr {round($width * 0.951)}]
   set bottom [expr {round($height * 0.14)}]
   set top [expr {round($height * ($digital ? 0.944 : 0.86))}]
   if {[xcircuit::select] > 0} {xcircuit::deselect}
   lassign [xcircuit::scope new graph1 [expr {$right - $left}] \
		[expr {$top - $bottom}]] handle name

   # Where the parts are, relative to the frame

   set x1 [expr {$x1 + $left}]
   set y1 [expr {$y1 + $bottom}]
   set color [xcircuit::color add #aaaaaa]
   xcircuit::scope box $handle [list [list -$left -$bottom] \
		[list [expr {$width - $left}] [expr {$height - $bottom}]]] $color
   set size [expr {max(0.15, min(3.0, $height * 0.14 * 0.0066))}]
   set corner [list [expr {4 - $left}] [expr {4 - $bottom}]]
   if {[catch {xcircuit::scope add $handle GRAPHAXES $corner -1 $size} axes]} {
      loadlibrary graph.lps
      set axes [xcircuit::scope add $handle GRAPHAXES $corner -1 $size]
   }
   set position [list [expr {round($right - $left - 100 * $size)}] \
		[expr {round(4 + 20 * $size - $bottom)}]]
   if {[catch {xcircuit::scope add $handle SCOPEBARS $position -1 $size}]} {
      loadlibrary scope.lps
      xcircuit::scope add $handle SCOPEBARS $position -1 $size
   }
   foreach {key value} $settings {setvalue $handle $axes $key $value}

   set number 0
   foreach net $nodes {
      set color [lindex $colors $number]
      if {$color == {}} {set color [xcircuit::color add [nextcolor $number]]}
      addnode $handle $net [list [expr {4 - $left + $number * $width /
		max(4, [llength $nodes])}] [expr {round($height - $bottom -
		32 * $size)}]] $color $size
      incr number
   }
   return [list $handle $name $x1 $y1]
}

# Loading a library makes it the technology for new objects

proc xcircuit::graphs::loadlibrary {name} {
   xcircuit::library load $name
}

proc xcircuit::graphs::addnode {handle net position color size} {
   set part [::xcircuit::scopes::newpart $handle GRAPHNODE $position $color $size]
   ::xcircuit::scopes::setpart $handle $part net $net
   ::xcircuit::scopes::show $handle $part _name [dict get [parsenode $net] name]
   return $part
}

# Set a parameter, which may be a choice between some values

proc xcircuit::graphs::setvalue {handle axes key value} {
   switch -- $key {
      logx - logy - digital - rainbow {set choices {0 1}}
      mode {set choices {Line HistoV HistoH}}
      default {
	 ::xcircuit::scopes::setpart $handle $axes $key $value
	 return
      }
   }
   set index [lsearch -exact $choices $value]
   if {$index >= 0} {
      xcircuit::scope set $handle $axes $key "lindex {$choices} $index"
   }
}

#----------------------------------------------------------------------
# A graph from an xschem file.  "settings" is a list of its attributes, and
# "colors" has the color of each node.
#----------------------------------------------------------------------

proc xcircuit::graphs::import {box attributes colors} {
   set nodes {}
   set settings {}
   set extra {}
   foreach {key value} $attributes {
      switch -exact -- $key {
	 color {}
	 flags {if {$value != "graph"} {lappend extra flags $value}}
	 node {
	    set nodes [splitnodes $value]

	    # Keep Tcl for writing the file again, if it is not changed

	    if {[string match tcleval(* $value]} {lappend extra node $value}
	 }
	 x1 - x2 - y1 - y2 - divx - divy - subdivx - subdivy - logx - logy -
	 unitx - unity - rawfile - sim_type - dataset - mode - rainbow -
	 digital - ypos1 - ypos2 - sweep {
	    if {$key in {unitx unity} && $value == 1} {set value {}}
	    if {$key in {logx logy rainbow digital}} {
	       set value [expr {$value == 1 || $value == "true"}]
	    }
	    if {$value != {}} {dict set settings $key $value}
	 }
	 default {lappend extra $key $value}
      }
   }
   foreach {key value} {x1 0 x2 1e-6 y1 0 y2 5} {
      if {![dict exists $settings $key]} {dict set settings $key $value}
   }
   if {$extra != {}} {dict set settings _extra [encode $extra]}

   # The last color is used for the rest of the nodes

   while {[llength $colors] > 0 && [llength $colors] < [llength $nodes]} {
      lappend colors [lindex $colors end]
   }
   set result [xcircuit::scope batch {make $box $settings $nodes $colors}]
   if {[dict exists $extra autoload] && [dict exists $settings rawfile] &&
		[dict get $extra autoload] in {1 true}} {
      lappend result autoload
   }
   return [join $result]
}

# After the graph is on the page.  Remember what it is, to find any changes when
# the schematic is written again.

proc xcircuit::graphs::imported {handle position autoload} {
   variable original

   load $handle $autoload
   catch {set original($handle) [list $position [export $handle]]}
   return
}

proc xcircuit::graphs::unchanged {handle position} {
   variable original

   if {![info exists original($handle)]} {return 0}
   return [expr {$original($handle) eq [list $position [export $handle]]}]
}

proc xcircuit::graphs::load {handle autoload} {
   if {$autoload == "autoload"} {
      set scope [find $handle]
      set values [parameters $scope]
      if {![catch {locate [dict get $values rawfile]} file]} {
	 attach $handle $file [dict get $values sim_type]
	 return
      }
   }
   redraw $handle
}

# Nodes are separated by white space, but not in quotes

proc xcircuit::graphs::splitnodes {text} {
   if {[string match tcleval(* $text]} {
      set text [xcircuit::xschem::evaluate $text]
   }
   set result {}
   foreach line [regexp -all -inline {(?:"[^"]*"|[^\s"])+} $text] {
      lappend result [regsub -all {\s+} [string map {\" {}} $line] { }]
   }

   return $result
}

# Other attributes, on one line

proc xcircuit::graphs::encode {list} {
   set result {}
   foreach {key value} $list {
      append result " $key=[string map {% %25 { } %20 = %3d "\n" %0a \t %09} $value]"
   }
   return [string trim $result]
}

proc xcircuit::graphs::decode {text} {
   set result {}
   foreach item [regexp -all -inline {\S+} $text] {
      regexp {^([^=]*)=(.*)$} $item match key value
      lappend result $key [string map {%25 % %20 { } %3d = %0a "\n" %09 \t} $value]
   }
   return $result
}

#----------------------------------------------------------------------
# The attributes for an xschem file:  a list of {key value ...}, with the node
# and the color of each trace in "nodes" and "colors" at the end
#----------------------------------------------------------------------

proc xcircuit::graphs::export {handle} {
   set scope [find $handle]
   if {$scope == {}} {error "This is not a graph"}
   set given [parameters $scope]
   set values [::xcircuit::scopes::parse $scope]
   set graph [dict get $values graph]
   set extra [decode [dict get $given _extra]]
   set list {flags graph}
   if {[dict exists $extra flags]} {
      dict set list flags [dict get $extra flags]
      dict unset extra flags
   }
   foreach key {y1 y2 ypos1 ypos2 divy subdivy unity x1 x2 divx subdivx unitx
		dataset logx logy digital rainbow mode sweep rawfile sim_type} {
      set value [string trim [dict get $given $key]]
      if {$key in {x1 x2 y1 y2} && [number $value] == {}} {
	 set value [format %.6g [dict get $graph $key]]
      }
      if {$key in {unitx unity} && $value == {}} {set value 1}
      if {($key in {logx logy digital rainbow} && $value == 0) ||
		$value == {} || ($key == "mode" && $value == "Line")} {
	 if {$key ni {logx logy}} continue
      }
      lappend list $key $value
   }
   set nodes {}
   set plain {}
   set colors {}
   foreach node [dict get $graph nodes] {
      lassign $node inst x y color net
      lappend plain $net
      if {[regexp {[\s;,]} $net]} {set net "\"$net\""}
      lappend nodes $net
      lappend colors $color
   }
   set nodes [join $nodes "\n"]
   if {[dict exists $extra node]} {
      if {[splitnodes [dict get $extra node]] == $plain} {
	 set nodes [dict get $extra node]
      }
      dict unset extra node
   }
   lappend list {*}$extra
   return [list $list $nodes $colors]
}

#----------------------------------------------------------------------
# Make a new graph
#----------------------------------------------------------------------

proc xcircuit::newgraph {{nodes {}} {position {}}} {
   variable ::xcircuit::scopes::newest

   lassign [xcircuit::scope batch {graphs::make {0 0 1280 800} {} $nodes {}}] \
	newest name
   if {$position == {}} {
      xcircuit::scope place $newest
   } else {
      xcircuit::instance make $name $position
      if {[xcircuit::select] > 0} {xcircuit::deselect}
   }
   if {![::xcircuit::sim::refreshgraphs $newest]} {
      set file [xcircuit::xschem::pagename].raw
      if {[catch {graphs::attach $newest [graphs::locate $file] {}}]} {
	 graphs::redraw $newest
      }
   }
   return $newest
}

# For the menu

proc xcircuit::promptgraph {} {
   askscope xcircuit::graphs::asked
}

proc xcircuit::graphs::asked {nets} {
   xcircuit::newgraph $nets
}

proc xcircuit::promptloadraw {} {
   .filelist.bbar.okay configure -command {
      if {[catch {xcircuit::loadraw [.filelist.textent.txt get]} result]} {
	 xcircuit::chip::message $result
      }
      wm withdraw .filelist}
   .filelist.listwin.win configure -data "raw"
   .filelist.textent.title.field configure -text "Select raw file to show:"
   .filelist.textent.txt delete 0 end
   xcircuit::popupfilelist
}

# Add traces to a graph (see "addtraces")

proc xcircuit::graphs::addtraces {scope nets} {
   set handle [lindex $scope 0]
   lassign [lindex $scope 2] left bottom right top
   set values [::xcircuit::scopes::parse $scope]
   set nodes [dict get $values graph nodes]
   set size [textsize [dict get $values graph] [expr {$right - $left}] \
		[expr {$top - $bottom}]]
   set number [llength $nodes]
   foreach net $nets {
      set position [list [expr {4 - round(($right - $left) * 0.17) +
		($number % 4) * ($right - $left) * 5 / 16}] [expr {round($top +
		(6 + 34 * ($number / 4)) * $size)}]]
      set color [xcircuit::color add [nextcolor $number]]
      addnode $handle $net $position $color $size
      incr number
   }
   redraw $handle
   xcircuit::scope update
}

#----------------------------------------------------------------------
# Action of a trace:  a click on its dot is for the level bars
#----------------------------------------------------------------------

proc xcircuit::graphclick {inst x y} {
   if {$x > 22} {
      editparams $inst
      return
   }
   set part [lindex [split $inst /] end]
   if {[xcircuit::select] > 0} {xcircuit::deselect}
   foreach scope [xcircuit::scope list] {
      if {![graphs::isgraph $scope]} continue
      set values [::xcircuit::scopes::parse $scope]
      foreach trace [dict get $values traces] {
	 if {[lindex $trace 1] != $part} continue
	 ::xcircuit::scopes::levelbars [lindex $scope 0] $values $trace
	 ::xcircuit::scopes::showvalues
	 xcircuit::scope update
	 return
      }
   }
}
