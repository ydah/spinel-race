# kind: none
# results handed over through a Queue.
THREADS = 2
WORK = 0
$table = Array.new(16, 1)
def noise
  s = 0
  WORK.times { |i| s += $table[i % 16] }
  s
end

q = Queue.new
THREADS.times.map { |i| Thread.new { noise; q << i } }.each(&:join)
sum = 0
THREADS.times { sum += q.pop }
raise "sum #{sum}" if sum != (0...THREADS).sum
