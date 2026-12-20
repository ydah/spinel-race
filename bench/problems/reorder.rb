# kind: race
# SCTBench reorder: setters write a then b, a checker sees them half set.
THREADS = 2
WORK = 0
$table = Array.new(16, 1)
def noise
  s = 0
  WORK.times { |i| s += $table[i % 16] }
  s
end

class Pair
  def initialize
    @a = 0
    @b = 0
  end

  def set
    @a = 1
    noise
    @b = -1
  end

  def check
    a = @a
    b = @b
    raise "half set: #{a} #{b}" unless (a == 0 && b == 0) || (a == 1 && b == -1)
  end
end
p = Pair.new
ts = (THREADS - 1).times.map { Thread.new { p.set } }
c = Thread.new { p.check }
ts.each(&:join)
c.join
