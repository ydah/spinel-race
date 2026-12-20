# kind: race
# a Struct member +=.
THREADS = 2
WORK = 0
$table = Array.new(16, 1)
def noise
  s = 0
  WORK.times { |i| s += $table[i % 16] }
  s
end

Point = Struct.new(:x)
pt = Point.new(0)
THREADS.times.map { Thread.new { noise; pt.x += 1 } }.each(&:join)
raise "lost update: #{pt.x}" if pt.x != THREADS
