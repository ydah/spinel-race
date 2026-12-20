# Opposite orders, but the second thread starts after the first is joined:
# the two can never wait for each other. No report.
m1 = Mutex.new
m2 = Mutex.new
t1 = Thread.new { m1.synchronize { m2.synchronize { 1 } } }
t1.join
t2 = Thread.new { m2.synchronize { m1.synchronize { 2 } } }
t2.join
puts "done"
exit 0
