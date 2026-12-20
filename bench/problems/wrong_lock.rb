# kind: race
# two threads guard one counter with two different Mutexes.
THREADS = 2
WORK = 0
$table = Array.new(16, 1)
def noise
  s = 0
  WORK.times { |i| s += $table[i % 16] }
  s
end

class Counter
  def initialize
    @n = 0
  end

  def incr(m)
    m.synchronize do
      v = @n
      noise
      @n = v + 1
    end
  end

  attr_reader :n
end
c = Counter.new
THREADS.times.map { Thread.new { c.incr(Mutex.new) } }.each(&:join)
raise "lost update: #{c.n}" if c.n != THREADS
