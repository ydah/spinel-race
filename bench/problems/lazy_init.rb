# kind: race
# ||= lazy initialization runs twice.
THREADS = 2
WORK = 0
$table = Array.new(16, 1)
def noise
  s = 0
  WORK.times { |i| s += $table[i % 16] }
  s
end

class Config
  def initialize
    @value = nil
    @builds = 0
  end

  def value
    @value ||= build
  end

  def build
    @builds += 1
    "v"
  end

  attr_reader :builds
end
cfg = Config.new
THREADS.times.map { Thread.new { noise; cfg.value } }.each(&:join)
raise "built #{cfg.builds} times" if cfg.builds != 1
