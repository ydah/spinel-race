# T6: four threads, each 100_000 Mutex-guarded increments of one field.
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
ts = 4.times.map { Thread.new { 100_000.times { c.incr } } }
ts.each(&:join)
puts c.count
