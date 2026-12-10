# Two threads write one field. Run with SPINEL_WORKERS=1 too: threads that
# share a worker are still unordered.
class Box
  attr_reader :value

  def initialize
    @value = 0
  end

  def put(v)
    @value = v
  end
end

b = Box.new
t1 = Thread.new { b.put(1) }
t2 = Thread.new { b.put(2) }
t1.join
t2.join
puts [1, 2].include?(b.value)
