# kind: race
# peek the top, then pop: two threads take one item.
THREADS = 2
WORK = 0
$table = Array.new(16, 1)
def noise
  s = 0
  WORK.times { |i| s += $table[i % 16] }
  s
end

class Work
  def initialize
    @items = Array.new(THREADS) { |i| i }
  end

  def take
    x = @items.last
    noise
    @items.pop
    x
  end
end
w = Work.new
got = THREADS.times.map { Thread.new { w.take } }.map(&:value)
raise "taken twice: #{got.inspect}" if got.uniq.size != got.size
