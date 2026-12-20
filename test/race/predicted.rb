# A writes @x, then a critical section on m. B, later (the sleep orders
# them in time only), a critical section on m, then reads @x. In this run
# the Mutex orders the write before the read, so happens-before sees no
# race; the two critical sections touch nothing in common, so B's could
# have come first, and then the write and the read race. Prediction (WCP)
# finds it from the trace of this run.
class Box
  def initialize
    @x = 0
    @y = 0
    @z = 0
    @m = Mutex.new
  end

  def a
    @x = 1
    @m.synchronize { @y = 1 }
  end

  def b
    @m.synchronize { @z = 1 }
    @x
  end
end

box = Box.new
ta = Thread.new { box.a }
tb = Thread.new { sleep 0.1; box.b }
ta.join
p tb.value
exit 0
