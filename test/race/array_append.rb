# Two threads push to one Array with nothing around the push.
class Log
  def initialize
    @lines = []
  end

  def add(s)
    @lines << s
  end

  def size
    @lines.size
  end
end

log = Log.new
ts = 2.times.map { |i| Thread.new { 100.times { |j| log.add("#{i}:#{j}") } } }
ts.each(&:join)
puts log.size <= 200
