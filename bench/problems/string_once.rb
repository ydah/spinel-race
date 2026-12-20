# kind: race
# append to a String when it is empty: appended twice.
THREADS = 2
WORK = 0
$table = Array.new(16, 1)
def noise
  s = 0
  WORK.times { |i| s += $table[i % 16] }
  s
end

class Log
  def initialize
    @s = +""
  end

  def header
    @s << "H" if @s.empty?
  end

  def size
    @s.size
  end
end
l = Log.new
THREADS.times.map { Thread.new { noise; l.header } }.each(&:join)
raise "header twice: #{l.size}" if l.size != 1
