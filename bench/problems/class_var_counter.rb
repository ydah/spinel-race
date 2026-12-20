# kind: race
# a class variable += from THREADS threads.
THREADS = 2
WORK = 0
$table = Array.new(16, 1)
def noise
  s = 0
  WORK.times { |i| s += $table[i % 16] }
  s
end

class Stats
  @@hits = 0
  def self.hit
    noise
    @@hits += 1
  end

  def self.hits
    @@hits
  end
end
THREADS.times.map { Thread.new { Stats.hit } }.each(&:join)
raise "lost update: #{Stats.hits}" if Stats.hits != THREADS
