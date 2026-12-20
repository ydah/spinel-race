# kind: race
# the flag is set before the data: a reader sees the flag and no data.
THREADS = 2
WORK = 0
$table = Array.new(16, 1)
def noise
  s = 0
  WORK.times { |i| s += $table[i % 16] }
  s
end

class Box
  def initialize
    @ready = false
    @data = nil
  end

  def publish
    @ready = true
    noise
    @data = 42
  end

  def read
    @ready ? @data : 0
  end
end
b = Box.new
w = Thread.new { b.publish }
rs = (THREADS - 1).times.map { Thread.new { b.read } }
w.join
raise "saw the flag before the data" if rs.map(&:value).include?(nil)
