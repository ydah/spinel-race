# kind: race
# a global += from THREADS threads.
THREADS = 2
WORK = 0
$table = Array.new(16, 1)
def noise
  s = 0
  WORK.times { |i| s += $table[i % 16] }
  s
end

$n = 0
THREADS.times.map { Thread.new { noise; $n += 1 } }.each(&:join)
raise "lost update: #{$n}" if $n != THREADS
