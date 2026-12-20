# Two threads take two Mutexes in opposite orders. A Queue keeps them apart
# in this run, so it does not hang, but the lock-order engine sees the
# cycle: a potential deadlock, reported, not failed (not confirmed).
class Account
  attr_reader :lock

  def initialize
    @lock = Mutex.new
    @balance = 100
  end

  def take(n)
    @balance -= n
  end

  def give(n)
    @balance += n
  end
end

def transfer(from, to, n)
  from.lock.synchronize do
    to.lock.synchronize do
      from.take(n)
      to.give(n)
    end
  end
end

a = Account.new
b = Account.new
turn = Queue.new
t1 = Thread.new { transfer(a, b, 10); turn << :done }
t2 = Thread.new { turn.pop; transfer(b, a, 20) }
t1.join
t2.join
puts "done"
exit 0
