# kind: race
# start when idle: started twice.
THREADS = 2
WORK = 0
$table = Array.new(16, 1)
def noise
  s = 0
  WORK.times { |i| s += $table[i % 16] }
  s
end

class Job
  def initialize
    @state = :idle
    @starts = 0
  end

  def start
    if @state == :idle
      noise
      @state = :running
      @starts += 1
    end
  end

  attr_reader :starts
end
j = Job.new
THREADS.times.map { Thread.new { j.start } }.each(&:join)
raise "started #{j.starts} times" if j.starts != 1
