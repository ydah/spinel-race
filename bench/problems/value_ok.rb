# kind: none
# results returned by Thread#value.
THREADS = 2
WORK = 0
$table = Array.new(16, 1)
def noise
  s = 0
  WORK.times { |i| s += $table[i % 16] }
  s
end

vs = THREADS.times.map { |i| Thread.new { noise; i * 2 } }.map(&:value)
raise "values #{vs.inspect}" if vs.sum != (0...THREADS).sum * 2
