# T6: four threads, each 1_000_000 updates of its own object's fields and
# Array: the accesses the detector checks, with nothing shared.
class Acc
  def initialize
    @sum = 0
    @items = []
  end

  def add(i)
    @sum += i
    @items << i if i % 1000 == 0
  end

  def sum
    @sum + @items.size
  end
end

ts = 4.times.map do
  Thread.new do
    a = Acc.new
    1_000_000.times { |i| a.add(i) }
    a.sum
  end
end
puts ts.map(&:value).sum
