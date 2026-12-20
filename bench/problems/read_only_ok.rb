# kind: none
# threads only read a table built before they start.
THREADS = 2
WORK = 0
$table = Array.new(16, 1)
def noise
  s = 0
  WORK.times { |i| s += $table[i % 16] }
  s
end

TABLE = (0...32).to_a
vs = THREADS.times.map { Thread.new { noise; TABLE.sum } }.map(&:value)
raise "sums #{vs.inspect}" if vs.uniq != [TABLE.sum]
