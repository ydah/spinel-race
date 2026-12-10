# Two withdrawals check the balance, then take from it, with no lock: a data
# race, and under some schedules an overdraft.
class Account
  def initialize(balance)
    @balance = balance
  end

  def withdraw(amount)
    if @balance >= amount
      @balance -= amount
    end
  end

  def balance
    @balance
  end
end

acct = Account.new(100)
ts = 2.times.map { Thread.new { acct.withdraw(60) } }
ts.each(&:join)
raise "overdrawn: #{acct.balance}" if acct.balance < 0
puts acct.balance
