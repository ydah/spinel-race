# kind: atomicity
# push when the queue is short: it grows past its limit.
THREADS = 2
WORK = 0
$table = Array.new(16, 1)
def noise
  s = 0
  WORK.times { |i| s += $table[i % 16] }
  s
end

q = Queue.new
THREADS.times.map { Thread.new { noise; q.push(1) if q.size < 1 } }.each(&:join)
raise "over the limit: #{q.size}" if q.size > 1
