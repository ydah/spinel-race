# kind: race
# push unless include?: a duplicate gets in.
THREADS = 2
WORK = 0
$table = Array.new(16, 1)
def noise
  s = 0
  WORK.times { |i| s += $table[i % 16] }
  s
end

class Registry
  def initialize
    @names = []
  end

  def add(n)
    @names << n unless @names.include?(n)
  end

  def size
    @names.size
  end
end
r = Registry.new
THREADS.times.map { Thread.new { noise; r.add("x") } }.each(&:join)
raise "duplicate: #{r.size}" if r.size != 1
