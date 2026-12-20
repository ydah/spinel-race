# kind: none
# producer and consumers over a SizedQueue.
THREADS = 2
WORK = 0
$table = Array.new(16, 1)
def noise
  s = 0
  WORK.times { |i| s += $table[i % 16] }
  s
end

q = SizedQueue.new(1)
cs = THREADS.times.map { Thread.new { noise; q.pop } }
THREADS.times { |i| q.push(i) }
got = cs.map(&:value)
raise "got #{got.inspect}" if got.sort != (0...THREADS).to_a
