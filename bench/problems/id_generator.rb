# kind: race
# read the next id, then store it plus one: two threads get one id.
THREADS = 2
WORK = 0
$table = Array.new(16, 1)
def noise
  s = 0
  WORK.times { |i| s += $table[i % 16] }
  s
end

class Ids
  def initialize
    @next = 0
  end

  def take
    id = @next
    noise
    @next = id + 1
    id
  end
end
ids = Ids.new
got = THREADS.times.map { Thread.new { ids.take } }.map(&:value)
raise "duplicate id: #{got.inspect}" if got.uniq.size != got.size
