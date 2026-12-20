# kind: none
# every thread takes the two Mutexes in one order.
THREADS = 2
WORK = 0
$table = Array.new(16, 1)
def noise
  s = 0
  WORK.times { |i| s += $table[i % 16] }
  s
end

a = Mutex.new
b = Mutex.new
n = 0
THREADS.times.map { Thread.new { a.synchronize { noise; b.synchronize { n += 1 } } } }.each(&:join)
raise "n #{n}" if n != THREADS
