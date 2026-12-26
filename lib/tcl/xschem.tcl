#----------------------------------------------------------------------
# xschem.tcl --- Support for reading and writing xschem schematics
#
# The rest of it is in "xschem.c".  These procedures take care of
# the parts of an xschem drawing that depend on Tcl:  Finding symbols by
# way of the "xschemrc" file, attributes that are in "tcleval(...)", and
# attributes that are in "expr(...)".
#----------------------------------------------------------------------

namespace eval xcircuit::xschem {
   variable paths {}		;# Where to search for symbols
   variable rcused {}		;# The file that the paths came from
   variable child {}		;# Interpreter for xschemrc and tcleval
   variable workdir {}		;# Directory of the schematic
   variable exporting 0		;# Set while writing a file
}

#----------------------------------------------------------------------
# Execute a script file in the child interpreter, one command at a time.
# An xschemrc file may use parts of xschem that do not exist here, and
# that should not stop the rest of it from being used.
#----------------------------------------------------------------------

proc xcircuit::xschem::runscript {filename} {
   variable child

   if {[catch {open $filename r} fd]} return
   set script [read $fd]
   close $fd
   $child eval [list info script $filename]
   set command {}
   foreach line [split $script "\n"] {
      append command $line "\n"
      if {[info complete $command]} {
	 catch {$child eval $command}
	 set command {}
      }
   }
}

#----------------------------------------------------------------------
# Find the directory with the xschem distribution
#----------------------------------------------------------------------

proc xcircuit::xschem::sharedir {} {
   set choices {}
   catch {lappend choices $::env(XSCHEM_SHAREDIR)}
   foreach prog [auto_execok xschem] {
      set dir [file dirname [file dirname [file normalize $prog]]]
      lappend choices [file join $dir share xschem]
   }
   lappend choices /usr/local/share/xschem /usr/share/xschem
   foreach dir $choices {
      if {[file isdirectory [file join $dir xschem_library]]} {return $dir}
   }
   return [lindex $choices end]
}

#----------------------------------------------------------------------
# Find the xschemrc file for a schematic.  Look in its directory and the
# ones above it, including any subdirectory "xschem".  If there is none,
# then use the one for the PDK in the environment variables.
#----------------------------------------------------------------------

proc xcircuit::xschem::findrc {dir} {
   for {set i 0} {$i < 4} {incr i} {
      foreach name {xschemrc xschem/xschemrc} {
	 set rcfile [file join $dir $name]
	 if {[file isfile $rcfile]} {return $rcfile}
      }
      set parent [file dirname $dir]
      if {$parent == $dir || $parent == [file normalize ~]} break
      set dir $parent
   }
   if {![catch {set rcfile [file join $::env(PDK_ROOT) $::env(PDK) libs.tech \
		xschem xschemrc]}]} {
      if {[file isfile $rcfile]} {return $rcfile}
   }
   return {}
}

#----------------------------------------------------------------------
# Make a new child interpreter, with substitutes for the parts of xschem
# that are used in "xschemrc" files and in attributes.
#----------------------------------------------------------------------

proc xcircuit::xschem::newchild {} {
   variable child

   if {$child != {}} {catch {interp delete $child}}
   set child [interp create]
   $child eval [list set XSCHEM_SHAREDIR [sharedir]]
   $child eval [list set USER_CONF_DIR [file join [file normalize ~] .xschem]]
   $child eval {
      set XSCHEM_LIBRARY_PATH {}
      set OS Unix
      set tcl_files {}
      set lvs_ignore 0
      proc puts {args} {}
      proc exit {args} {}
      set schname {}
      proc xschem {args} {
	 if {$args == "get schname"} {return $::schname}
	 if {$args == "get current_dirname"} {return [file dirname $::schname]}
      }
      proc set_ne {name value} {
	 upvar #0 $name var
	 if {![info exists var]} {set var $value}
      }
      proc rel_sym_path {name args} {return $name}
      proc sim_is_ngspice {} {return 1}
      proc sim_is_xyce {} {return 0}

      # Evaluate an expression, or return it as it is if that fails

      proc ev_format {format text} {
	 if {[catch {uplevel #0 [list expr $text]} result]} {return $text}
	 if {[catch {format $format $result} text]} {return $result}
	 return $text
      }
      proc ev {args} {ev_format %.4g [join $args]}
      proc ev7 {args} {ev_format %.7g [join $args]}
      proc ev0 {args} {
	 set result [ev_format %.4g [join $args]]
	 return [expr {[string is double -strict $result] ? $result : 0}]
      }
   }
   interp alias $child abs_sym_path {} xcircuit::xschem::find

   # Results of a simulation (see "ngspice.tcl")

   $child eval {namespace eval ngspice {}}
   interp alias $child ngspice::get_node {} xcircuit::sim::node
   interp alias $child ngspice::get_voltage {} xcircuit::sim::childvoltage
   interp alias $child ngspice::get_current {} xcircuit::sim::childcurrent
   interp alias $child to_eng {} xcircuit::sim::engineering
}

#----------------------------------------------------------------------
# Get ready to read the schematic or symbol "filename"
#----------------------------------------------------------------------

proc xcircuit::xschem::start {filename} {
   variable paths
   variable rcused
   variable child

   set filename [file normalize $filename]
   set dir [file dirname $filename]
   set rcfile [findrc $dir]
   set rcused $rcfile
   set share [sharedir]

   variable workdir

   newchild
   set workdir $dir

   # Paths in the file may be relative to where it is

   set startdir [pwd]
   set savepwd {}
   catch {set savepwd $::env(PWD)}
   set rcdir $dir
   runscript [file join $share xschemrc]
   if {$rcfile != {}} {
      set rcdir [file dirname $rcfile]
      set ::env(PWD) $rcdir
      catch {cd $rcdir}
      runscript $rcfile
      foreach script [$child eval {set tcl_files}] {
	 if {[file tail $script] != "ngspice_backannotate.tcl"} {
	    runscript [file join $rcdir $script]
	 }
      }
   }
   if {$savepwd != {}} {set ::env(PWD) $savepwd}
   cd $startdir

   set paths {}
   foreach path [split [$child eval {set XSCHEM_LIBRARY_PATH}] ":"] {
      if {$path == {}} continue
      set path [file normalize [file join $rcdir $path]]
      if {[lsearch -exact $paths $path] < 0} {lappend paths $path}
   }
   foreach path [list [file join $share xschem_library devices] \
		[file join $share xschem_library] $rcdir $dir] {
      if {[lsearch -exact $paths $path] < 0} {lappend paths $path}
   }

}

#----------------------------------------------------------------------
# Set the name of the schematic that is being read
#----------------------------------------------------------------------

proc xcircuit::xschem::schematic {filename} {
   variable child

   $child eval [list set schname [file normalize $filename]]
   return
}

#----------------------------------------------------------------------
# Find a file by the name that is given to it in a schematic, where
# "dir" is the directory containing that schematic.  Returns an empty
# string if there is no such file.
#----------------------------------------------------------------------

proc xcircuit::xschem::find {name {dir {}} args} {
   variable paths
   variable child
   variable rcused
   variable exporting

   if {$name == {} || [regexp {^https?://} $name]} {return {}}
   if {[file pathtype $name] == "absolute"} {
      return [expr {[file isfile $name] ? $name : {}}]
   }
   set choices [concat $paths [list $dir]]
   if {[string match "./*" $name] && $dir != {}} {set choices [list $dir]}
   foreach path $choices {
      if {$path == {}} continue
      set filename [file join $path $name]
      if {[file isfile $filename]} {return [file normalize $filename]}
   }

   # If it is not in any of those, then find a PDK which has the file.  That
   # would not help xschem to find it when writing a file.

   if {$exporting && $rcused != {}} {return {}}

   set root /usr/share/pdk
   catch {set root $::env(PDK_ROOT)}
   foreach rcfile [lsort [glob -nocomplain \
		[file join $root * libs.tech xschem xschemrc]]] {
      set path [file dirname $rcfile]
      if {[file isfile [file join $path $name]]} {
	 if {$rcused == {}} {
	    $child eval [list set PDK_ROOT $root]
	    $child eval [list set PDK [lindex [file split $path] end-2]]
	    set rcused $rcfile
	 }
	 lappend paths $path
	 return [file join $path $name]
      }
   }
   return {}
}

#----------------------------------------------------------------------
# Get the value of an attribute that is in "tcleval(...)".  Without
# xschem there may be things that can't be evaluated.  In that case,
# return the text by itself.
#----------------------------------------------------------------------

proc xcircuit::xschem::evaluate {text {path {}}} {
   variable child
   variable workdir

   regsub {^\s*tcleval\(} $text {} text
   regsub {\)\s*$} $text {} text
   if {$child == {}} newchild
   set savepwd {}
   catch {set savepwd $::env(PWD)}
   if {$workdir != {}} {set ::env(PWD) $workdir}
   $child eval [list set path $path]	;# Used to show simulation results
   if {[catch {$child eval [list subst $text]} result]} {
      set result [subst -nocommands -novariables $text]
   }
   if {$savepwd != {}} {set ::env(PWD) $savepwd}
   return $result
}

#----------------------------------------------------------------------
# Get the numeric value of an expression from xschem.  Values may have
# SPICE units.  Unlike Tcl, dividing two integers does not round off.
#----------------------------------------------------------------------

proc xcircuit::xschem::calc {text} {
   set units {t e12 g e9 meg e6 k e3 m e-3 u e-6 n e-9 p e-12 f e-15 a e-18}
   set result {}
   set number {^(\d+\.?\d*|\.\d+)(e[-+]?\d+)?([a-z]*)}
   while {$text != {}} {
      if {[regexp -nocase {^[a-z_]\w*} $text word]} {
	 append result $word
	 set text [string range $text [string length $word] end]
      } elseif {[regexp -nocase $number $text match value exp unit]} {
	 set text [string range $text [string length $match] end]
	 if {[string first . $value] < 0} {append value .0}
	 if {$unit != {}} {
	    set unit [string tolower $unit]
	    foreach {name mult} $units {
	       if {[string first $name $unit] == 0 && \
			!($name == "m" && [string first meg $unit] == 0)} {
		  set value "($value$exp*1$mult)"
		  set exp {}
		  break
	       }
	    }
	 }
	 append result $value $exp
      } else {
	 append result [string index $text 0]
	 set text [string range $text 1 end]
      }
   }
   return [format %.6g [expr $result]]
}

#----------------------------------------------------------------------
# Evaluate every "expr(...)" in a string, or the whole string if it is
# "tcleval(...)".  This is used by the expression parameters of symbols
# that were read from xschem.  If the expression contains anything but
# numbers, such as the name of a parameter of the subcircuit, then it is
# left to be evaluated by SPICE.
#----------------------------------------------------------------------

proc xcircuit::xsexpr {text} {
   regsub -all {@\w+(?![\w.\[]) ?} $text {} text		;# There are no such parameters
   if {[string match "tcleval(*" $text]} {
      return [xcircuit::xschem::evaluate $text]
   }
   set result {}
   while {[set start [string first "expr(" $text]] >= 0} {
      append result [string range $text 0 $start-1]
      set depth 1
      set end [set first [expr {$start + 5}]]
      for {} {$end < [string length $text]} {incr end} {
	 set char [string index $text $end]
	 if {$char == "("} {incr depth}
	 if {$char == ")"} {if {[incr depth -1] == 0} break}
      }
      set body [string trim [string range $text $first $end-1]]
      set body [string trim [string trim $body \"]]

      # The whole expression is normally in quotes.  A value inside of it
      # may have its own, as in '0.29 / 'wp*2'', and needs parentheses.

      if {[regexp {^'([^']*|[^']*[-+*/(,]\s*'.*)'$} $body match inner]} {
	 set body [string trim $inner]
      }
      regsub -all {'\s*([\w.]*)\s*'} $body {\1} body
      regsub -all {'([^']*)'} $body {(\1)} body
      if {[catch {xcircuit::xschem::calc $body} value]} {
	 set value '[string map {' {}} $body]'
      }
      append result $value
      set text [string range $text $end+1 end]
   }
   append result $text
   return $result
}

#----------------------------------------------------------------------
# Decode an image from xschem, and write it to a temporary file in PPM
# format.  Returns the name of the file, or an empty string if the image
# can't be read.  Tk reads PNG images.  Without Tk, or for a JPEG image,
# try to use the program "convert" from ImageMagick.
#----------------------------------------------------------------------

proc xcircuit::xschem::image {data} {
   if {[catch {binary decode base64 $data} bytes]} {return {}}
   set filename [tempfile]
   if {![catch {
      set photo [image create photo -data $bytes]
      $photo write $filename -format ppm -background white
      image delete $photo
   }]} {return $filename}
   foreach prog {magick convert} {
      if {[auto_execok $prog] == {}} continue
      if {![catch {
	 set fd [open "| $prog - -background white -flatten -depth 8 ppm:$filename" w]
	 fconfigure $fd -translation binary
	 puts -nonewline $fd $bytes
	 close $fd
      }]} {return $filename}
   }
   file delete $filename
   return {}
}

#----------------------------------------------------------------------
# Writing xschem files:  Use the xschemrc file of the directory that the
# file is in, because that is where xschem will look for symbols.  At the
# end, return a message if that file is somewhere else.
#----------------------------------------------------------------------

proc xcircuit::xschem::startexport {dir} {
   variable paths
   variable rcused
   variable child
   variable workdir
   variable saved
   variable exporting

   set exporting 1
   set saved [list $paths $rcused $child $workdir]
   set child {}
   start [file join $dir none.sch]
   return
}

proc xcircuit::xschem::endexport {dir} {
   variable paths
   variable rcused
   variable child
   variable workdir
   variable saved
   variable exporting

   set exporting 0
   catch {interp delete $child}
   set rcfile $rcused
   lassign $saved paths rcused child workdir

   # xschem reads the xschemrc file in the directory where it is started

   if {$rcfile == {} || [file dirname $rcfile] == $dir} {return {}}
   return "To open it in xschem, use:  cd $dir ; xschem --rcfile $rcfile"
}

#----------------------------------------------------------------------
# Get the full name of a schematic to write, without the extension
#----------------------------------------------------------------------

proc xcircuit::xschem::exportname {filename} {
   set filename [file normalize $filename]
   if {[file extension $filename] == ".sch"} {
      set filename [file rootname $filename]
   }
   if {![file isdirectory [file dirname $filename]]} {
      error "There is no directory [file dirname $filename]"
   }
   return $filename
}

#----------------------------------------------------------------------
# Find an xschem symbol for an object from an xcircuit library.  The name
# is "<library>::<device>", where the library may also be the directory
# that has the symbols of a PDK.  "generic" and the other libraries of
# xcircuit do not have the same names of devices as xschem does.
#----------------------------------------------------------------------

proc xcircuit::xschem::finddevice {name dir} {
   if {![regexp {^(.*)::(.*)$} $name match library device]} {return {}}
   if {$library == {}} {return {}}
   foreach choice [list $library/$device.sym $device.sym] {
      if {[find $choice $dir] != {}} {return $choice}
   }
   return {}
}

#----------------------------------------------------------------------
# Images, which are in base64 encoding
#----------------------------------------------------------------------

proc xcircuit::xschem::tempfile {} {
   set fd [file tempfile filename xcircuit.ppm]
   close $fd
   return $filename
}

proc xcircuit::xschem::encode {filename} {
   if {[catch {
      set photo [image create photo -file $filename]
      set bytes [$photo data -format png]
      image delete $photo
   }]} {
      set bytes {}
      foreach prog {magick convert} {
	 if {[auto_execok $prog] == {}} continue
	 if {![catch {
	    set fd [open "| $prog ppm:$filename png:-" r]
	    fconfigure $fd -translation binary
	    set bytes [read $fd]
	    close $fd
	 }]} break
      }
   }
   return [binary encode base64 $bytes]
}
