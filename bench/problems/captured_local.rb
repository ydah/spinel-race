# kind: race
# a local captured by the threads' blocks, +=.
THREADS = 2
WORK = 0
$table = Array.new(16, 1)
def noise
  s = 0
  WORK.times { |i| s += $table[i % 16] }
  s
end

count = 0
THREADS.times.map { Thread.new { noise; count += 1 } }.each(&:join)
raise "lost update: #{count}" if count != THREADS
