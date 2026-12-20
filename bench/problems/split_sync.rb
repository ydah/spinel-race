# kind: atomicity
# read in one synchronize, write back in another: an update is lost.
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
    @m = Mutex.new
    @n = 0
  end

  def incr
    v = @m.synchronize { @n }
    noise
    @m.synchronize { @n = v + 1 }
  end

  attr_reader :n
end
c = Counter.new
THREADS.times.map { Thread.new { c.incr } }.each(&:join)
raise "lost update: #{c.n}" if c.n != THREADS
