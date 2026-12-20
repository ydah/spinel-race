# kind: atomicity
# SCTBench twostage: two locked stages; a reader sees the first stage and not the second.
THREADS = 2
WORK = 0
$table = Array.new(16, 1)
def noise
  s = 0
  WORK.times { |i| s += $table[i % 16] }
  s
end

class Data
  def initialize
    @m1 = Mutex.new
    @m2 = Mutex.new
    @d1 = 0
    @d2 = 0
  end

  def write
    @m1.synchronize { @d1 = 1 }
    noise
    @m2.synchronize { @d2 = @d1 + 1 }
  end

  def read
    d1 = @m1.synchronize { @d1 }
    d2 = @m2.synchronize { @d2 }
    raise "stage two missing" if d1 == 1 && d2 != 2
  end
end
d = Data.new
ws = (THREADS - 1).times.map { Thread.new { d.write } }
r = Thread.new { d.read }
ws.each(&:join)
r.join
