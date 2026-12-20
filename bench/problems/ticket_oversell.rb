# kind: race
# check the stock, then sell one: oversold.
THREADS = 2
WORK = 0
$table = Array.new(16, 1)
def noise
  s = 0
  WORK.times { |i| s += $table[i % 16] }
  s
end

class Stock
  def initialize
    @left = 1
    @sold = 0
  end

  def sell
    if @left > 0
      noise
      @left -= 1
      @sold += 1
    end
  end

  attr_reader :sold
end
s = Stock.new
THREADS.times.map { Thread.new { s.sell } }.each(&:join)
raise "oversold: #{s.sold}" if s.sold > 1
