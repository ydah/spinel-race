# kind: race
# check the balance, then withdraw: overdrawn.
THREADS = 2
WORK = 0
$table = Array.new(16, 1)
def noise
  s = 0
  WORK.times { |i| s += $table[i % 16] }
  s
end

class Account
  def initialize(b)
    @balance = b
  end

  def withdraw(n)
    noise
    @balance -= n if @balance >= n
  end

  attr_reader :balance
end
a = Account.new(100)
THREADS.times.map { Thread.new { a.withdraw(60) } }.each(&:join)
raise "overdrawn: #{a.balance}" if a.balance < 0
