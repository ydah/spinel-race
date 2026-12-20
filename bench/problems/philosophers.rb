# kind: deadlock
# THREADS philosophers each take the left fork, then the right.
THREADS = 2
WORK = 0
$table = Array.new(16, 1)
def noise
  s = 0
  WORK.times { |i| s += $table[i % 16] }
  s
end

forks = Array.new(THREADS) { Mutex.new }
THREADS.times.map do |i|
  Thread.new do
    forks[i].synchronize do
      noise
      forks[(i + 1) % THREADS].synchronize { i }
    end
  end
end.each(&:join)
