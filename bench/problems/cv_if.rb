# kind: atomicity
# ConditionVariable#wait under if, not while: a woken consumer takes from an empty buffer.
THREADS = 2
WORK = 0
$table = Array.new(16, 1)
def noise
  s = 0
  WORK.times { |i| s += $table[i % 16] }
  s
end

class Buffer
  def initialize
    @m = Mutex.new
    @cv = ConditionVariable.new
    @items = []
  end

  def put(x)
    @m.synchronize do
      @items << x
      @cv.signal
    end
  end

  def take
    @m.synchronize do
      @cv.wait(@m) if @items.empty?
      x = @items.shift
      raise "took from an empty buffer" if x.nil?
      x
    end
  end
end
b = Buffer.new
cs = THREADS.times.map { Thread.new { noise; b.take } }
THREADS.times { |i| b.put(i) }
cs.each(&:join)
