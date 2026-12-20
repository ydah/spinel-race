# kind: race
# transfers with no lock: the total changes.
THREADS = 2
WORK = 0
$table = Array.new(16, 1)
def noise
  s = 0
  WORK.times { |i| s += $table[i % 16] }
  s
end

class Bank
  def initialize
    @acct = [100, 100, 100]
  end

  def move(from, to, n)
    a = @acct[from]
    b = @acct[to]
    noise
    @acct[from] = a - n
    @acct[to] = b + n
  end

  def total
    @acct.sum
  end
end
bank = Bank.new
THREADS.times.map { |i| Thread.new { bank.move(i % 3, (i + 1) % 3, 10) } }.each(&:join)
raise "total #{bank.total}" if bank.total != 300
