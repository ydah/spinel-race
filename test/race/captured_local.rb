# Two threads add to a local the block captures, with no lock.
count = 0
ts = 2.times.map do
  Thread.new do
    500.times { count += 1 }
  end
end
ts.each(&:join)
puts count > 0
