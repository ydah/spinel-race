# A thread writes, the main thread reads after join: no race.
class Result
  def initialize
    @value = 0
  end

  def set(v)
    @value = v
  end

  def value
    @value
  end
end

r = Result.new
t = Thread.new { r.set(42) }
t.join
puts r.value
