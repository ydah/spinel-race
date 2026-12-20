# kind: race
# check a Hash key, then compute and store it: computed twice.
THREADS = 2
WORK = 0
$table = Array.new(16, 1)
def noise
  s = 0
  WORK.times { |i| s += $table[i % 16] }
  s
end

class Cache
  def initialize
    @h = {}
    @computed = 0
  end

  def get(k)
    return @h[k] if @h.key?(k)
    @computed += 1
    @h[k] = k * 2
  end

  attr_reader :computed
end
c = Cache.new
THREADS.times.map { Thread.new { noise; c.get(1) } }.each(&:join)
raise "computed #{c.computed} times" if c.computed != 1
