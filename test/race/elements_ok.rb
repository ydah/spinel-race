# Each thread fills its own element of one Array: no race.
slots = [0, 0, 0, 0]
ts = 4.times.map do |i|
  Thread.new { 100.times { slots[i] += 1 } }
end
ts.each(&:join)
p slots
