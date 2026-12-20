# kind: deadlock
# main joins a thread that needs the Mutex main holds.
WORK = 0
$table = Array.new(16, 1)
def noise
  s = 0
  WORK.times { |i| s += $table[i % 16] }
  s
end

m = Mutex.new
started = Queue.new
t = Thread.new { started.pop; noise; m.synchronize { 1 } }
m.synchronize do
  started << 1
  noise
  t.join if t.alive?
end
