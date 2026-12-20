# kind: none
# ConditionVariable#wait in a while loop.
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
      @cv.wait(@m) while @items.empty?
      @items.shift
    end
  end
end
b = Buffer.new
cs = THREADS.times.map { Thread.new { noise; b.take } }
THREADS.times { |i| b.put(i) }
got = cs.map(&:value)
raise "got #{got.inspect}" if got.sort != (0...THREADS).to_a
