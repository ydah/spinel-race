# kind: none
# data through a pipe from one thread to another.
WORK = 0
$table = Array.new(16, 1)
def noise
  s = 0
  WORK.times { |i| s += $table[i % 16] }
  s
end

r, w = IO.pipe
t = Thread.new { noise; w.write("hello"); w.close }
s = r.read
t.join
raise "read #{s}" if s != "hello"
