# Opposite orders, both under one outer Mutex: only one thread is ever in
# either part. No report.
gate = Mutex.new
m1 = Mutex.new
m2 = Mutex.new
t1 = Thread.new { gate.synchronize { m1.synchronize { m2.synchronize { 1 } } } }
t2 = Thread.new { gate.synchronize { m2.synchronize { m1.synchronize { 2 } } } }
t1.join
t2.join
puts "done"
exit 0
