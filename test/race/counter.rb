# Four threads add to one counter with nothing around the update.
class Counter
  def initialize
    @count = 0
  end

  def incr
    @count += 1
  end

  def count
    @count
  end
end

c = Counter.new
ts = 4.times.map { Thread.new { 1000.times { c.incr } } }
ts.each(&:join)
puts c.count <= 4000
