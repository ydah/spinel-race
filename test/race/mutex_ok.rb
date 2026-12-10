# The counter of counter.rb, updated under a Mutex: no race.
class Counter
  def initialize
    @count = 0
    @lock = Mutex.new
  end

  def incr
    @lock.synchronize { @count += 1 }
  end

  def count
    @count
  end
end

c = Counter.new
ts = 4.times.map { Thread.new { 1000.times { c.incr } } }
ts.each(&:join)
puts c.count
