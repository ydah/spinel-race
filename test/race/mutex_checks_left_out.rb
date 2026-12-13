# mutex_ok.rb with TSan's mutex checks on: what they report about the
# runtime's locks is left out and does not fail the run (exit 0).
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
