# A deposit reads the balance in one critical section and writes it back in
# another: no data race, but a deposit of another thread in between is
# lost. The atomicity engine reports it (not confirmed: not failed).
class Bank
  def initialize
    @lock = Mutex.new
    @balance = 0
  end

  def deposit(n)
    b = @lock.synchronize { @balance }
    @lock.synchronize { @balance = b + n }
  end

  def balance
    @lock.synchronize { @balance }
  end
end

bank = Bank.new
ts = 2.times.map { Thread.new { 10.times { bank.deposit(1) } } }
ts.each(&:join)
puts bank.balance <= 20
exit 0
