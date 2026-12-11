# Two threads set a global with nothing ordering them.
ts = 2.times.map { |i| Thread.new { $last = i; nil } }
ts.each(&:join)
puts $last.is_a?(Integer)
