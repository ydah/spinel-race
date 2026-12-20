# kind: atomicity
# check under the lock, act under it again: overdrawn.
THREADS = 2
WORK = 0
$table = Array.new(16, 1)
def noise
  s = 0
  WORK.times { |i| s += $table[i % 16] }
  s
end

class Account
  def initialize
    @m = Mutex.new
    @balance = 100
  end

  def withdraw(n)
    ok = @m.synchronize { @balance >= n }
    noise
    @m.synchronize { @balance -= n } if ok
  end

  attr_reader :balance
end
a = Account.new
THREADS.times.map { Thread.new { a.withdraw(60) } }.each(&:join)
raise "overdrawn: #{a.balance}" if a.balance < 0
