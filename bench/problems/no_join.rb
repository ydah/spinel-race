# kind: race
# main reads a result a thread may not have written yet.
WORK = 0
$table = Array.new(16, 1)
def noise
  s = 0
  WORK.times { |i| s += $table[i % 16] }
  s
end

class Result
  def initialize
    @v = nil
  end

  def compute
    noise
    @v = 1
  end

  attr_reader :v
end
r = Result.new
t = Thread.new { r.compute }
v = r.v
t.join
raise "read before the write" if v.nil?
