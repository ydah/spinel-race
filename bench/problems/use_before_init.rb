# kind: race
# a thread uses an object main has not set yet.
THREADS = 2
WORK = 0
$table = Array.new(16, 1)
def noise
  s = 0
  WORK.times { |i| s += $table[i % 16] }
  s
end

class Holder
  def initialize
    @conn = nil
  end

  def connect
    noise
    @conn = "conn"
  end

  def use
    @conn.size
  end
end
h = Holder.new
ts = (THREADS - 1).times.map { Thread.new { h.use } }
h.connect
ts.each(&:join)
