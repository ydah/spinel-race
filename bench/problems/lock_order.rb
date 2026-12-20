# kind: deadlock
# two threads take two Mutexes in opposite orders.
WORK = 0
$table = Array.new(16, 1)
def noise
  s = 0
  WORK.times { |i| s += $table[i % 16] }
  s
end

a = Mutex.new
b = Mutex.new
t1 = Thread.new { a.synchronize { noise; b.synchronize { 1 } } }
t2 = Thread.new { b.synchronize { noise; a.synchronize { 1 } } }
t1.join
t2.join
