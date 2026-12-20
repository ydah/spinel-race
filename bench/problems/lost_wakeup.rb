# kind: deadlock
# signal before wait, with no predicate: the waiter sleeps forever.
WORK = 0
$table = Array.new(16, 1)
def noise
  s = 0
  WORK.times { |i| s += $table[i % 16] }
  s
end

m = Mutex.new
cv = ConditionVariable.new
w = Thread.new { noise; m.synchronize { cv.wait(m) } }
Thread.pass
m.synchronize { cv.signal }
w.join
